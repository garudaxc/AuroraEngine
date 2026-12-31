"""Offline tests for Android telemetry. All ADB input here is synthetic."""
import base64
import json
import os
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch

with patch.object(sys, "path", [str(Path(__file__).resolve().parents[1]), *sys.path]):
    import android_gpu_trace as gpu


def varint(number):
    encoded = bytearray()
    while number >= 128:
        encoded.append((number & 127) | 128)
        number >>= 7
    return bytes(encoded) + bytes([number])


def field(key, value):
    if isinstance(value, int):
        return varint(key * 8) + varint(value)
    if isinstance(value, float):
        return varint(key * 8 + 1) + struct.pack("<d", value)
    return varint(key * 8 + 2) + varint(len(value)) + value


def source(name, descriptor=b""):
    return field(2, field(1, field(1, name) + field(5, descriptor)))


SAMPLES = """model SM-test
gpu Adreno
freq /sys/class/devfreq/abc.kgsl-3d0/cur_freq
busy /sys/class/kgsl/kgsl-3d0/gpu_busy_percentage
policies /a/policy0/scaling_cur_freq /a/policy4/scaling_cur_freq
sample 401.0 257000000 0 1400000 800000
sample 401.1 499200000 100 1800000 1200000
"""


class AndroidGpuTraceTests(unittest.TestCase):
    def test_never_starts_a_second_producer_or_probes_when_discovery_failed(self):
        with patch.object(gpu, "_adb") as adb:
            for state, sources in (({}, {}), ({"data_sources": []}, {"gpu.counters.mali": {}})):
                with gpu._producer("phone", 1, Path("."), state, sources) as found:
                    self.assertEqual(found, sources)
            with patch.dict(os.environ, AURORA_ANDROID_GPU_PRODUCER="0"):
                with gpu._producer("phone", 1, Path("."), {"data_sources": []}, {}) as found:
                    self.assertFalse(found)
            adb.assert_not_called()

    def test_producer_owns_only_its_temporary_file_and_always_stops(self):
        calls = []
        queries = 0

        def adb(serial, *args, **kwargs):
            nonlocal queries
            self.assertEqual(serial, "phone")
            calls.append(args)
            if args[0] == "exec-out":
                queries += 1
                return source(b"linux.ftrace") + (source(b"gpu.counters") if queries > 1 else b"")
            if args[:2] == ("shell", "-T"):
                return b"arm64-v8a\r\navailable\r\n"
            return b""

        state = {"data_sources": ["linux.ftrace"], "warnings": []}
        with tempfile.TemporaryDirectory() as tmp, patch.object(gpu, "_ROOT", Path(tmp)), \
                patch.object(gpu, "_adb", adb), patch.object(gpu, "_build_probe"), \
                patch.dict(os.environ, AURORA_ANDROID_GPU_PRODUCER="1"), \
                patch.object(gpu.subprocess, "Popen") as spawn, patch.object(gpu.time, "sleep"):
            child = spawn.return_value
            child.poll.return_value = None
            child.returncode = 0
            with self.assertRaisesRegex(RuntimeError, "sample aborted"):
                with gpu._producer("phone", 2.3, Path(tmp), state, {"linux.ftrace": {}}) as found:
                    self.assertIn("gpu.counters", found)
                    raise RuntimeError("sample aborted")
            folder = next(c[-1] for c in calls if c[:2] == ("shell", "mkdir"))
            self.assertRegex(folder, r"^/data/local/tmp/aurora_gpu_[a-f0-9]{32}$")
            self.assertEqual(spawn.call_args.args[0][-3:], ["exec", folder + "/probe", "33"])
            child.communicate.assert_called_once_with(b"\n", timeout=4)
            self.assertEqual(calls[-2:], [("shell", "rm", "-f", folder + "/probe"),
                                         ("shell", "rmdir", folder)])
            self.assertTrue(state["producer"]["cleaned"])
            self.assertEqual(state["producer"]["state"], "registered")
            self.assertFalse(state["warnings"])

    def test_producer_skips_when_counter_service_appears_during_compile(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(gpu, "_ROOT", Path(tmp)), \
                patch.dict(os.environ, AURORA_ANDROID_GPU_PRODUCER="1"), \
                patch.object(gpu, "_build_probe"), patch.object(gpu, "_adb") as adb:
            adb.side_effect = [b"arm64-v8a\navailable\n", source(b"gpu.counters")]
            state = {"data_sources": ["linux.ftrace"], "warnings": []}
            with gpu._producer("phone", 2, Path(tmp), state, {}) as sources:
                self.assertIn("gpu.counters", sources)
            self.assertEqual(adb.call_count, 2)

    def test_descriptor_and_suffixed_producers(self):
        spec = field(1, field(1, 300) + field(2, b"Texture reads"))
        state = (field(5, b"v99") + source(b"gpu.counters.adreno", spec) +
                 source(b"gpu.renderstages.adreno") + source(b"unrelated"))
        version, sources = gpu._sources(state)
        self.assertEqual(version, "v99")
        config = gpu._config(sources, 1.25)
        self.assertIn('name: "gpu.renderstages.adreno"', config)
        self.assertIn('name: "gpu.counters.adreno"', config)
        self.assertIn("duration_ms: 1250", config)
        self.assertIn("counter_ids: 300", config)
        self.assertNotIn("unrelated", config)
        self.assertNotIn("fix_gpu_clock", config)
        event = field(2, field(1, 300) + field(2, 123))
        result, warnings = gpu._trace_summary(field(1, field(52, event)), sources)
        self.assertEqual(result["gpu_counters"]["Texture reads"]["mean"], 123)
        self.assertFalse(warnings)

    def test_counter_doubles_stage_identity_and_reset(self):
        spec = field(1, field(1, 1) + field(2, b"Active"))
        intern = (field(24, field(1, 5) + field(2, b"Render")) +
                  field(47, field(1, 4) + field(2, spec)))
        sample = field(4, 4) + field(2, field(1, 1) + field(3, 25.5))
        stage = field(53, field(14, 5) + field(2, 125000))
        raw = (field(1, field(12, intern)) + field(1, field(52, sample)) +
               field(1, stage) + field(1, field(13, 1) + stage))
        result, _ = gpu._trace_summary(raw, {})
        self.assertEqual(result["gpu_counters"]["Active"]["p95"], 25.5)
        self.assertEqual(result["gpu_render_stages"], {"Render": 1, "stage_5": 1})
        self.assertEqual(result["gpu_render_stage_ms"]["Render"]["p50"], .125)

    def test_legacy_stages_and_ftrace_loss(self):
        specs = field(7, field(3, field(1, b"Surface")))
        raw = (field(1, field(53, specs)) +
               field(1, field(53, field(4, 0) + field(2, 100))) +
               field(1, field(1, field(2, field(332, b"")) + field(3, 1))))
        result, warnings = gpu._trace_summary(raw, {})
        self.assertEqual(result["gpu_render_stages"], {"Surface": 1})
        self.assertEqual(result["frequency_change_events"], {"gpu": 1})
        self.assertIn("lost", warnings[0])

    def test_adreno_context_only_update_keeps_stage_table_local(self):
        def event(payload, seq=3, gpu_id=0, machine=0):
            return field(1, field(10, seq) + field(98, machine) +
                         field(53, field(11, gpu_id) + payload))

        def descriptions(*names):
            return field(7, b"".join(field(3, field(1, name)) for name in names))

        context = field(7, field(1, field(1, 123) + field(2, 405)))
        elapsed = field(4, 1) + field(2, 1000000)
        trace = (event(descriptions(b"Surface", b"Render")) +
                 event(descriptions(b"Other", b"Binning"), seq=7) +
                 event(elapsed + context) + event(elapsed) +
                 event(elapsed + context, seq=7) + event(elapsed, gpu_id=2) +
                 event(elapsed, machine=2) + event(descriptions(b"X", b"Dispatch")) +
                 event(elapsed) + field(1, field(10, 3) + field(98, 0) + field(13, 1)) +
                 event(elapsed))
        result, _ = gpu._trace_summary(trace, {})
        self.assertEqual(result["gpu_render_stages"],
                         {"Render": 2, "Binning": 1, "stage_1": 3, "Dispatch": 1})
        self.assertEqual(result["gpu_render_stage_ms"]["Render"]["p50"], 1)

    def test_counter_descriptor_units_are_preserved_without_rescaling(self):
        descriptor = (field(1, 145) + field(2, b"Read Total") + field(3, b"Vendor note") +
                      field(7, 7) + field(8, varint(22)))
        data = field(1, field(1, descriptor)) + field(2, field(1, 145) + field(3, 1234.5))
        result, _ = gpu._trace_summary(field(1, field(52, data)), {})
        self.assertEqual(result["gpu_counter_metadata"]["Read Total"],
                         dict(counter_id=145, numerator=["B"], denominator=["s"], description="Vendor note"))
        self.assertEqual(result["gpu_counters"]["Read Total"]["p50"], 1234.5)

    def test_sysfs_mixed_units_and_absent_samples(self):
        info, rows = gpu._samples(SAMPLES)
        self.assertEqual(info["gpu_frequency_mhz"]["p95"], 499.2)
        self.assertEqual(info["gpu_busy_pct"]["p50"], 50)
        self.assertEqual(info["cpu_frequency_mhz"]["policy4"]["min"], 800)
        self.assertEqual(rows[1]["uptime_s"], 401.1)
        alt = SAMPLES.replace("cur_freq", "clock_mhz").replace("257000000 0", "257 0/0")
        alt = alt.replace("499200000 100", "- 50/200")
        info, _ = gpu._samples(alt)
        self.assertEqual(info["gpu_frequency_mhz"]["count"], 1)
        self.assertEqual(info["gpu_frequency_mhz"]["p50"], 257)
        self.assertEqual(info["gpu_busy_pct"]["count"], 1)
        self.assertEqual(info["gpu_busy_pct"]["p50"], 25)

    def test_real_trace_bytes_persist_when_only_frequency_sources_exist(self):
        raw = field(1, field(1, field(2, field(11, b"\r\n"))))

        def adb(serial, *args, **kwargs):
            self.assertEqual(serial, "selected")
            if args[0] == "exec-out":
                return source(b"linux.ftrace")
            if "perfetto --txt" in args[-1]:
                self.assertIn(b"power/gpu_frequency", kwargs["data"])
                return base64.b64encode(raw) + b"\r\n"
            return SAMPLES.encode()

        with tempfile.TemporaryDirectory() as temp, patch.object(gpu, "_adb", adb):
            root = Path(temp)
            report = gpu.collect_gpu_trace("selected", root, 0.2)
            self.assertEqual(report, json.loads((root / "summary.json").read_text(encoding="utf-8")))
            self.assertEqual((root / report["trace_file"]).read_bytes(), raw)
            self.assertEqual(report["frequency_change_events"], {"cpu": 1})
            self.assertEqual(report["status"], "partial")
            self.assertEqual(report["scope"], "device")
            self.assertFalse(report["gpu_counters"])
            self.assertEqual(report["gpu_busy_pct"]["count"], 2)
            self.assertTrue(any("gpu.renderstages" in issue for issue in report["warnings"]))

    def test_unavailable_is_not_zero(self):
        with tempfile.TemporaryDirectory() as temp, patch.object(gpu, "_adb", side_effect=OSError("offline")):
            result = gpu.collect_gpu_trace("missing", Path(temp), 1)
            self.assertEqual(result["status"], "unavailable")
            self.assertIsNone(result["trace_file"])
            self.assertIsNone(result["gpu_frequency_mhz"]["p50"])
            self.assertTrue(any("offline" in issue for issue in result["warnings"]))

    def test_rollover_and_corrupt_packets_do_not_discard_sysfs(self):
        rollover = field(1, field(35, field(1, field(13, 32768))))
        _, issues = gpu._trace_summary(rollover, {})
        self.assertTrue(any("overrun" in issue for issue in issues))
        with tempfile.TemporaryDirectory() as temp, patch.object(gpu, "_poll", return_value=SAMPLES), \
                patch.object(gpu, "_adb", return_value=source(b"linux.ftrace")), \
                patch.object(gpu, "_capture", return_value=b"\n\x04x"):
            result = gpu.collect_gpu_trace("selected", Path(temp), 1)
            self.assertEqual(result["status"], "partial")
            self.assertEqual(result["gpu_busy_pct"]["p50"], 50)
            self.assertTrue(any("Truncated" in issue for issue in result["warnings"]))

    def test_invalid_input_and_truncation(self):
        for seconds in [0, float("inf"), float("nan"), -1]:
            with self.assertRaises(ValueError):
                gpu.collect_gpu_trace("device", Path("."), seconds)
        for raw in [b"", b"\x00", b"\n\xff", b"\n\x04a", b"\x80" * 12]:
            with self.assertRaises(ValueError):
                gpu._trace_summary(raw, {})


if __name__ == "__main__":
    unittest.main()
