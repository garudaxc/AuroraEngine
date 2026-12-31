"""Record device-wide GPU telemetry beside an already running Android workload.

Uses adb, the device's Perfetto and Python's standard library. No app launch,
layer injection, clock changes, or device-side trace files. Timing data here
must not be attributed to an individual application, frame or draw.

If GPU counters aren't registered on arm64, this tries the vendor library via
a temporary helper built with the project NDK. AURORA_ANDROID_GPU_PRODUCER=0
disables that step. Perfetto and sysfs also work without an NDK.
"""
import argparse
import base64
from collections import Counter, defaultdict
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
import json
import math
import os
from pathlib import Path
import re
import shutil
from statistics import fmean, median
import struct
import subprocess
import tempfile
import time
import uuid


_ROOT = Path(__file__).resolve().parents[2]
_PROBE_SOURCE = Path(__file__).with_name("native") / "android_gpu_producer.cpp"
_ERRORS = (OSError, subprocess.SubprocessError, RuntimeError, ValueError, struct.error)


def _stats(values):
    values = sorted(values)
    if not values:
        return dict(count=0, min=None, p50=None, p95=None, max=None, mean=None)
    return dict(count=len(values), min=values[0], p50=median(values),
                p95=values[math.ceil(.95 * len(values)) - 1], max=values[-1], mean=fmean(values))


def _adb(serial, *args, data=None, timeout=10):
    result = subprocess.run(["adb", "-s", serial, *args], input=data, capture_output=True,
                            timeout=timeout)
    if result.returncode:
        raise RuntimeError(result.stderr.decode(errors="replace").strip()[:500] or
                           f"adb exited with code {result.returncode}")
    return result.stdout


def _clang():
    props = {}
    local = _ROOT / "android/local.properties"
    if local.is_file():
        for line in local.read_text(encoding="utf-8").splitlines():
            key, _, value = line.partition("=")
            props[key.strip()] = value.strip().replace("\\:", ":").replace("\\\\", "\\")
    roots = [props.get("ndk.dir"), os.getenv("ANDROID_NDK_HOME"), os.getenv("ANDROID_NDK"),
             os.getenv("NDK_ROOT")]
    for sdk in (props.get("sdk.dir"), os.getenv("ANDROID_SDK_ROOT"), os.getenv("ANDROID_HOME")):
        if sdk:
            roots.extend(sorted((Path(sdk) / "ndk").glob("*"), reverse=True))
    pattern = "*/bin/clang.exe" if os.name == "nt" else "*/bin/clang"
    for root in filter(None, roots):
        for compiler in (Path(root) / "toolchains/llvm/prebuilt").glob(pattern):
            if compiler.is_file():
                return compiler
    raise FileNotFoundError("Set ndk.dir in android/local.properties or ANDROID_NDK_HOME")


def _build_probe(target):
    proc = subprocess.run([str(_clang()), "--target=aarch64-linux-android28", "-std=c++17",
                           "-Wall", "-Wextra", "-Os", "-fPIE", "-pie", "-fno-exceptions",
                           "-fno-rtti", str(_PROBE_SOURCE), "-ldl", "-o", str(target)],
                          capture_output=True, timeout=45)
    if proc.returncode:
        raise RuntimeError(proc.stderr.decode(errors="replace")[:600])


def _has_counters(sources):
    return any(name == "gpu.counters" or name.startswith("gpu.counters.") for name in sources)


@contextmanager
def _producer(serial, seconds, out_dir, result, sources):
    """Only start our own short-lived producer if no other one is registered."""
    info = result["producer"] = {"state": "not_needed"}
    if "data_sources" not in result or _has_counters(sources):
        info["state"] = "existing" if _has_counters(sources) else "discovery_failed"
        yield sources
        return
    if os.getenv("AURORA_ANDROID_GPU_PRODUCER", "1") == "0":
        info["state"] = "disabled"
        yield sources
        return
    folder = "/data/local/tmp/aurora_gpu_" + uuid.uuid4().hex
    remote = folder + "/probe"
    created = False
    process = None
    try:
        try:
            probe = _adb(serial, "shell", "-T",
                         "getprop ro.product.cpu.abi; if [ -r /vendor/lib64/libgpudataproducer.so ]; "
                         "then echo available; fi")
            if probe.split() != [b"arm64-v8a", b"available"]:
                info["state"] = "unsupported_abi_or_missing_library"
            else:
                intermediate = _ROOT / "intermediate/android"
                intermediate.mkdir(parents=True, exist_ok=True)
                with tempfile.TemporaryDirectory(prefix="gpu_probe_", dir=intermediate) as tmp:
                    binary = Path(tmp) / "probe"
                    _build_probe(binary)
                    # Another profiler could have registered while clang was running.
                    _, sources = _sources(_adb(serial, "exec-out", "perfetto", "--query-raw"))
                    if _has_counters(sources):
                        info["state"] = "existing"
                    else:
                        _adb(serial, "shell", "mkdir", "-m", "700", folder)
                        created = True
                        _adb(serial, "push", str(binary), remote)
                        _adb(serial, "shell", "chmod", "700", remote)
                if created:
                    info.update(state="starting", log_file="producer.log")
                    with (out_dir / info["log_file"]).open("wb") as log:
                        process = subprocess.Popen(["adb", "-s", serial, "shell", "-T", "exec",
                                                    remote, str(math.ceil(seconds) + 30)],
                                                   stdin=subprocess.PIPE, stdout=log, stderr=subprocess.STDOUT)
                    deadline = time.monotonic() + 3
                    while time.monotonic() < deadline and process.poll() is None:
                        time.sleep(.20)
                        _, sources = _sources(_adb(serial, "exec-out", "perfetto", "--query-raw", timeout=3))
                        if _has_counters(sources):
                            break
                    info["state"] = "registered" if _has_counters(sources) else "not_registered"
                    if info["state"] == "not_registered":
                        result["warnings"].append("No gpu.counters after vendor start, see producer.log")
        except _ERRORS as exc:
            info["state"] = "failed"
            result["warnings"].append(f"Optional GPU producer: {exc}")
        result["data_sources"] = sorted(sources)
        yield sources
    finally:
        if process is not None:
            try:
                try:
                    process.communicate(b"\n", timeout=4)
                except subprocess.TimeoutExpired:
                    # This handle belongs to our local adb client. No remote PID lookup.
                    process.kill()
                    process.wait(timeout=4)
                    result["warnings"].append("Producer stop timed out, device watchdog still applies")
            except (OSError, subprocess.SubprocessError) as exc:
                result["warnings"].append(f"Producer shutdown: {exc}")
            info["exit_code"] = process.returncode
            if process.returncode:
                result["warnings"].append(f"Producer exited with code {process.returncode}")
        if created:
            try:
                _adb(serial, "shell", "rm", "-f", remote)
                _adb(serial, "shell", "rmdir", folder)
                info["cleaned"] = True
            except _ERRORS as exc:
                info.update(cleaned=False, remote_folder=folder)
                result["warnings"].append(f"Probe cleanup failed for {folder}: {exc}")


# Small wire reader for the fields of uncompressed Perfetto traces requested
# below. Field numbers are from google/perfetto/protos/perfetto/{common,trace}.
# Retain the original trace for full analysis with the official trace processor.
def _varint(data, i):
    value = 0
    for shift in range(0, 70, 7):
        if i >= len(data):
            break
        byte = data[i]
        i += 1
        value |= (byte & 127) << shift
        if byte < 128:
            return value, i
    raise ValueError("Invalid protobuf varint")


def _fields(data):
    i = 0
    while i < len(data):
        tag, i = _varint(data, i)
        field, wire = divmod(tag, 8)
        if not field or wire not in (0, 1, 2, 5):
            raise ValueError("Invalid protobuf field")
        if wire == 0:
            value, i = _varint(data, i)
        else:
            if wire == 2:
                size, i = _varint(data, i)
            else:
                size = 8 if wire == 1 else 4
            if size > len(data) - i:
                raise ValueError("Truncated protobuf field")
            value = data[i:i + size]
            i += size
        yield field, value


def _units(fields, key):
    # GpuCounterDescriptor.MeasureUnit in protocol order. A missing numerator
    # means the quantity is specified by the vendor's counter name.
    units = ("none bit kbit Mbit Gbit Tbit Pbit B kB MB GB TB PB Hz kHz MHz GHz THz PHz "
             "ns us ms s min h vertex pixel triangle mW W kW J V A degC degF K % primitive "
             "fragment instruction cycle").split()
    result = []
    for number, value in fields:
        if number != key:
            continue
        if isinstance(value, int):
            result.append(value)
        else:  # Packed repeated enum.
            i = 0
            while i < len(value):
                item, i = _varint(value, i)
                result.append(item)
    return [units[i] if i < len(units) else f"unit_{i}" for i in result]


def _specs(descriptor, metadata=None):
    specs = {}
    for field, raw in _fields(descriptor):
        if field == 1:  # GpuCounterDescriptor.specs
            fields = list(_fields(raw))
            spec = dict(fields)
            if 1 in spec:
                specs[spec[1]] = spec.get(2, b"").decode(errors="replace") or f"counter_{spec[1]}"
                if metadata is not None:
                    metadata[specs[spec[1]]] = dict(counter_id=spec[1], numerator=_units(fields, 7),
                                                    denominator=_units(fields, 8),
                                                    description=spec.get(3, b"").decode(errors="replace"))
    return specs


def _sources(raw):
    """Read TracingServiceState from perfetto --query-raw, including vendor suffixes."""
    names = {}
    version = None
    for field, data in _fields(raw):
        if field == 5 and isinstance(data, bytes):
            version = data.decode(errors="replace")
        if field == 2 and isinstance(data, bytes):
            desc = dict(_fields(dict(_fields(data)).get(1, b"")))
            name = desc.get(1, b"").decode(errors="replace")
            if name:
                names.setdefault(name, {}).update(_specs(desc.get(5, b"")))
    if not names:
        raise ValueError("Perfetto query returned no registered data sources")
    return version, names


def _config(sources, seconds):
    lines = ["buffers { size_kb: 16384 }", f"duration_ms: {round(seconds * 1000)}"]
    if "linux.ftrace" in sources:
        lines.append('data_sources { config { name: "linux.ftrace" ftrace_config { '
                     'ftrace_events: "power/cpu_frequency" ftrace_events: "power/gpu_frequency" '
                     'ftrace_events: "kgsl/kgsl_gpu_frequency" } } }')
    for name, specs in sources.items():
        if not re.fullmatch(r"gpu\.(counters|renderstages)(\.[\w.-]+)?", name):
            continue
        extra = ""
        if name.startswith("gpu.counters"):
            ids = " ".join(f"counter_ids: {i}" for i in sorted(specs))
            extra = "gpu_counter_config { counter_period_ns: 10000000 " + ids + " }"
        lines.append(f'data_sources {{ config {{ name: "{name}" {extra} }} }}')
    if len(lines) == 2:
        raise ValueError("No GPU or frequency data source available")
    return "\n".join(lines) + "\n"


def _trace_summary(raw, sources):
    counters = defaultdict(list)
    metadata = {}
    stages = defaultdict(list)
    freq_events = Counter()
    warnings = set()
    sequences = defaultdict(dict)
    descriptors = [specs for name, specs in sources.items() if name.startswith("gpu.counters")]
    packet_count = 0
    for field, data in _fields(raw):
        if field != 1:
            continue
        packet_count += 1
        packet = dict(_fields(data))
        if 50 in packet or 133 in packet:
            raise ValueError("Unexpected compressed Perfetto packet")
        seq = sequences[packet.get(98), packet.get(10)]  # machine + trusted packet sequence
        if packet.get(13, 0) & 1 or packet.get(41):
            seq.clear()
        for key, item in _fields(packet.get(12, b"")):  # InternedData
            if key in (24, 47):
                entry = dict(_fields(item))
                value = entry.get(2, b"")
                seq[key, entry.get(1)] = (_specs(value, metadata) if key == 47 else value.decode(errors="replace"))
        for key, item in _fields(packet.get(1, b"")):  # FtraceEventBundle
            if key == 3 and item:
                warnings.add("Perfetto ftrace events were lost")
            if key == 2:
                for event, _ in _fields(item):
                    if event in (11, 332, 509):
                        freq_events[{11: "cpu", 332: "gpu", 509: "kgsl_gpu"}[event]] += 1
        for key, item in _fields(packet.get(34, b"")):
            if key in (6, 7):
                warnings.add("Unavailable ftrace event: " + item.decode(errors="replace"))
        for key, item in _fields(packet.get(35, b"")):  # TraceStats.buffer_stats
            if key == 1 and any(v for k, v in _fields(item) if k in (3, 13, 22)):
                warnings.add("Perfetto buffer overrun, repeat with a shorter window")
        if 52 in packet:  # GpuCounterEvent
            event = dict(_fields(packet[52]))
            if 1 in event:
                seq["specs"] = _specs(event[1], metadata)
            specs = seq.get((47, event.get(4))) or seq.get("specs")
            if not specs:
                specs = descriptors[0] if len(descriptors) == 1 else {}
            for key, item in _fields(packet[52]):
                if key != 2:
                    continue
                sample = dict(_fields(item))
                if 1 not in sample or (2 not in sample and 3 not in sample):
                    continue
                value = sample[2] if 2 in sample else struct.unpack("<d", sample[3])[0]
                if 2 in sample and value >= (1 << 63):
                    value -= 1 << 64
                if math.isfinite(value):
                    label = specs.get(sample[1], f"counter_{sample[1]}")
                    if event.get(3):
                        label = f"gpu{event[3]}/{label}"
                    counters[label].append(value)
        if 53 in packet:  # GpuRenderStageEvent, including legacy specifications.
            stage = dict(_fields(packet[53]))
            table = ("stages", stage.get(11, 0))
            if 7 in stage:
                # Adreno v15 updates context_spec during rendering. These
                # packets omit stage descriptions and retain the prior table.
                labels = [dict(_fields(v)).get(1, b"").decode(errors="replace")
                          for k, v in _fields(stage[7]) if k == 3]
                if labels:
                    seq[table] = labels
            if 2 not in stage:
                continue
            names = seq.get(table, [])
            index = stage.get(4, -1)
            name = seq.get((24, stage[14])) if 14 in stage else (
                names[index] if 0 <= index < len(names) else None)
            name = name or stage.get(17, b"").decode(errors="replace")
            stages[name or f"stage_{stage.get(14, index)}"].append(stage[2] * 1e-6)
    if not packet_count:
        raise ValueError("Perfetto returned an empty trace")
    # Overlapping and nested stage durations must never be summed as frame time.
    return dict(trace_packets=packet_count, gpu_render_stages={k: len(v) for k, v in stages.items()},
                gpu_render_stage_ms={k: _stats(v) for k, v in stages.items()},
                gpu_counters={name: _stats(values) for name, values in counters.items()},
                gpu_counter_metadata=metadata,
                frequency_change_events=dict(freq_events)), sorted(warnings)


def _capture(serial, config, seconds):
    # Windows "adb shell" converts LF to CRLF, including inside binary output.
    # Keep stderr and exit codes separate and armor stdout only.
    raw = _adb(serial, "shell", "-T", "set -o pipefail; perfetto --txt -c - -o - | base64",
               data=config.encode(), timeout=seconds + 20)
    return base64.b64decode(b"".join(raw.split()), validate=True)


_SAMPLE = r"""
kgsl=/sys/class/kgsl/kgsl-3d0
echo model $(getprop ro.product.model)
echo gpu $(cat $kgsl/gpu_model 2>/dev/null)
freq= busy= policies=
for f in /sys/class/devfreq/*kgsl-3d0/cur_freq $kgsl/devfreq/cur_freq $kgsl/gpuclk $kgsl/clock_mhz /sys/kernel/gpu/gpu_clock; do
    if read -r value rest 2>/dev/null < "$f"; then freq=$f; break; fi
done
for f in $kgsl/gpu_busy_percentage /sys/kernel/gpu/gpu_busy $kgsl/gpubusy; do
    if read -r value rest 2>/dev/null < "$f"; then busy=$f; break; fi
done
for f in /sys/devices/system/cpu/cpufreq/policy*/scaling_cur_freq; do
    if read -r value rest 2>/dev/null < "$f"; then policies="$policies $f"; fi
done
echo freq "$freq"
echo busy "$busy"
echo policies $policies
end=0
remaining=SAMPLE_LIMIT
while [ "$remaining" -gt 0 ]; do
    remaining=$((remaining-1))
    read -r now rest < /proc/uptime || break
    ticks=$((10#${now%.*}${now#*.}))
    if [ "$end" -eq 0 ]; then end=$((ticks+DURATION_CS)); fi
    if [ "$ticks" -ge "$end" ]; then break; fi
    row="sample $now"
    for f in "$freq" "$busy" $policies; do
        if [ -n "$f" ] && read -r value rest 2>/dev/null < "$f"; then
            if [ "$f" = "$kgsl/gpubusy" ]; then value="$value/$rest"; fi
            row="$row $value"
        else
            row="$row -"
        fi
    done
    echo "$row"
    sleep 0.1
done
"""


def _poll(serial, seconds):
    script = (_SAMPLE.replace("DURATION_CS", str(round(seconds * 100)))
              .replace("SAMPLE_LIMIT", str(math.ceil(seconds * 10))))
    return _adb(serial, "shell", "-T", script, timeout=seconds * 1.25 + 10).decode(errors="replace")


def _samples(text):
    meta = {}
    columns = defaultdict(list)
    rows = []
    for line in text.splitlines():
        key, _, data = line.strip().partition(" ")
        if not key:
            continue
        if key != "sample":
            meta[key] = data
            continue
        if not {"model", "gpu", "freq", "busy", "policies"}.issubset(meta):
            raise ValueError("Incomplete sysfs discovery")
        policies = [Path(p).parent.name for p in meta["policies"].split()]
        fields = data.split()
        if len(fields) != 3 + len(policies):
            raise ValueError("Incomplete sysfs sample")
        row = {"uptime_s": float(fields[0])}
        for name, raw in zip(["gpu_frequency_mhz", "gpu_busy_pct", *policies], fields[1:]):
            if raw == "-":
                continue
            try:
                if name == "gpu_busy_pct" and "/" in raw:
                    busy, total = map(float, raw.split("/"))
                    if total <= 0:
                        continue
                    value = 100 * busy / total
                else:
                    value = float(raw.rstrip("%"))
            except ValueError:
                # A temporarily unavailable policy must not erase other samples.
                continue
            if not math.isfinite(value) or value < 0 or (name == "gpu_busy_pct" and value > 100):
                continue
            if name == "gpu_frequency_mhz":
                if meta["freq"].endswith(("/cur_freq", "/gpuclk")):
                    value /= 1e6
            elif name.startswith("policy"):
                value /= 1000
            row[name] = value
            columns[name].append(value)
        rows.append(row)
    if not rows:
        raise ValueError("No readable sysfs samples")
    return dict(model=meta["model"], gpu=meta["gpu"] or None,
                sysfs_paths={k: meta[k] for k in ("freq", "busy", "policies")},
                gpu_frequency_mhz=_stats(columns["gpu_frequency_mhz"]),
                gpu_busy_pct=_stats(columns["gpu_busy_pct"]),
                cpu_frequency_mhz={k: _stats(v) for k, v in columns.items() if k.startswith("policy")},
                sample_count=len(rows), sample_span_s=round(rows[-1]["uptime_s"] - rows[0]["uptime_s"], 3)), rows


def collect_gpu_trace(serial: str, out_dir: Path, seconds: float) -> dict:
    if not serial or not 0.1 <= seconds <= 600:
        raise ValueError("Select one device and a capture duration from 0.1 to 600 seconds")
    out_dir = Path(out_dir)
    out_dir.mkdir(exist_ok=True, parents=True)
    warnings = []
    result = dict(serial=serial, scope="device", seconds=seconds, model=None, gpu=None,
                  gpu_frequency_mhz=_stats([]), gpu_busy_pct=_stats([]), cpu_frequency_mhz={},
                  gpu_counters={}, gpu_render_stages={}, gpu_render_stage_ms={}, trace_file=None, samples_file=None,
                  host_tools={tool: shutil.which(tool) for tool in ("gapit", "trace_processor_shell", "android")},
                  warnings=warnings)
    errors = _ERRORS + (TypeError, AttributeError)  # Unsupported producer wire types.
    try:
        version, sources = _sources(_adb(serial, "exec-out", "perfetto", "--query-raw"))
        result.update(perfetto_version=version, data_sources=sorted(sources))
    except errors as exc:
        warnings.append(f"Perfetto discovery: {exc}")
        sources = {"linux.ftrace": {}}
    with _producer(serial, seconds, out_dir, result, sources) as sources, ThreadPoolExecutor(max_workers=1) as pool:
        sampled = pool.submit(_poll, serial, seconds)
        try:
            config = _config(sources, seconds)
            (out_dir / "config.pbtxt").write_text(config, encoding="utf-8")
            raw = _capture(serial, config, seconds)
            trace = out_dir / "gpu.perfetto-trace"
            if raw:
                trace.write_bytes(raw)
                result.update(trace_file=trace.name, trace_bytes=len(raw))
            summary, issues = _trace_summary(raw, sources)
            result.update(summary)
            warnings.extend(issues)
        except errors as exc:
            warnings.append(f"Perfetto capture or decode: {exc}")
        try:
            info, rows = _samples(sampled.result())
            samples = out_dir / "samples.json"
            samples.write_text(json.dumps(rows, indent=2), encoding="utf-8")
            result.update(info, samples_file=samples.name)
        except errors as exc:
            warnings.append(f"sysfs sampling: {exc}")
    for field in ("gpu_frequency_mhz", "gpu_busy_pct"):
        if not result[field]["count"]:
            warnings.append(f"No readable sysfs samples for {field}")
        elif result[field]["count"] < result["sample_count"]:
            warnings.append(f"Missing some sysfs samples for {field}")
    if not result["cpu_frequency_mhz"]:
        warnings.append("No readable CPU frequency policies")
    elif any(stats["count"] < result["sample_count"] for stats in result["cpu_frequency_mhz"].values()):
        warnings.append("Missing some CPU frequency samples")
    for field, source in (("gpu_render_stages", "gpu.renderstages"), ("gpu_counters", "gpu.counters")):
        if not result[field]:
            registered = any(k == source or k.startswith(source + ".") for k in sources)
            if not registered:
                message = " not registered at discovery" if "data_sources" in result else " discovery failed"
            else:
                message = " yielded no decoded samples"
            warnings.append(source + message)
    # A trace with CPU frequency events alone is not evidence of GPU profiling.
    result["gpu_sources"] = [
        source for source, present in (
            ("sysfs.frequency", result["gpu_frequency_mhz"]["count"]),
            ("sysfs.busy", result["gpu_busy_pct"]["count"]),
            ("perfetto.counters", result["gpu_counters"]),
            ("perfetto.renderstages", result["gpu_render_stages"]),
        ) if present
    ]
    available = bool(result["gpu_sources"])
    result["status"] = "unavailable" if not available else ("partial" if warnings else "ok")
    (out_dir / "summary.json").write_text(json.dumps(result, indent=2), encoding="utf-8")
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial", required=True)
    parser.add_argument("--out-dir", required=True, type=Path)
    parser.add_argument("--seconds", type=float, default=10)
    args = parser.parse_args()
    report = collect_gpu_trace(args.serial, args.out_dir, args.seconds)
    print(json.dumps(report, indent=2))
    raise SystemExit(1 if report["status"] == "unavailable" else 0)
