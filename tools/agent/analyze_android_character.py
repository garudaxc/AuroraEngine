"""Run baseline hotspot capture, hardware trace and presentation stats on a CharacterSample Release APK."""
from __future__ import annotations

import argparse
from contextlib import contextmanager
import hashlib
import json
from pathlib import Path
import re
import shlex
import time

import benchmark_android_present as present
import profile_android_character as profile
from aurora_client import AndroidAdbSession
from verify_android_character import DeviceClient, DT, PACKAGE, SOCKET, mobile_settings, require


SCENES = ("outdoor-lighting", "night-lighting")


def image_diff(ref, test):
    """Compare packed RGB at the same checkpoint. Count pixels once, not channels."""
    w, h, a = ref
    b = test[2]
    if ref[:2] != test[:2] or not w or not h or len(a) != w * h * 3 or len(b) != len(a):
        raise ValueError("Invalid RGB input or mismatched dimensions")
    changed = largest = total = above = 0
    if a != b:
        for i in range(0, len(a), 3):
            dr, dg, db = (abs(a[i] - b[i]), abs(a[i+1] - b[i+1]), abs(a[i+2] - b[i+2]))
            delta = max(dr, dg, db)
            changed += delta > 0
            above += delta > 4
            largest = max(largest, delta)
            total += dr + dg + db
    return dict(pixel_count=w*h, changed_pixels=changed, above_4=above,
                max_channel_delta=largest, mae=total / len(a))


class BaselinePlan:
    """Measure the unmodified scene across repeated A/A windows and rank GPU hotspots."""

    def __init__(self, apk_hash=None, baseline_windows=2):
        self.apk_hash = apk_hash
        self.baseline_windows = baseline_windows
        self.phase = "baseline"

    def prepare(self, c, original, report):
        if self.apk_hash:
            require(report.get("apk_sha256") == self.apk_hash, "Installed APK differs from --apk")

    def windows(self, report):
        self.phase = "baseline"
        for _ in range(self.baseline_windows):
            yield "default", {}
        runs = report["runs"]
        if not runs:
            return
        # Rank by mean of the baseline window medians, avoiding double counting nested CPU scopes.
        keys = set.intersection(*(set(r["metrics"]) for r in runs))
        spans = {k[7:]: sum(r["metrics"][k]["median_ms"] for r in runs) / len(runs)
                 for k in keys if k.startswith("passes/")}
        ranked = sorted(spans, key=lambda k: (-spans[k], k))
        buckets = {}
        for r in runs:
            count = r.get("coverage", {}).get("count") or 0
            if not count:
                continue
            for name, total in (r.get("material_bindings") or {}).items():
                buckets[name] = buckets.get(name, 0.0) + total / count
        buckets = {name: total / len(runs) for name, total in sorted(buckets.items())}
        report["hotspots"] = dict(
            top_passes=ranked[:5],
            top_pass_ms={k: spans[k] for k in ranked[:5]},
            material_buckets=buckets,
        )

    def check_view(self, c, directory, report, pipeline):
        # All refreshes, exact readbacks and PNGs happen before warm-up.
        camera = c.camera_frustum(detail="full")["result"]
        demo = c.request("demo.status")["result"]
        require(demo["id"] == report["scene"] and demo["view"] == report["view"], demo)
        matrix = camera["view_projection"]
        require(len(matrix) == 16 and matrix == report.setdefault("view_projection", matrix),
                "Camera changed between measurement windows")
        if not report["runs"]:
            report["pipeline"] = pipeline
            batches = c.render_culling(detail="full")["result"]
            while "next_offset" in batches:
                offset = batches.pop("next_offset")
                page = c.render_culling(offset=offset, detail="full")["result"]
                batches["batches"].extend(page["batches"])
                if "next_offset" in page:
                    require(page["next_offset"] > offset, "Stale batch page")
                    batches["next_offset"] = page["next_offset"]
            batches["count"] = len(batches.get("batches", []))
            write(directory.parent / "culling.json", batches)

    def record(self, run, rows, reference, shot):
        run.update(phase=self.phase, image_diff=image_diff(reference, shot))
        run["frame_counts"] = {k: sum(f[k] for f in rows) / len(rows)
                               for k in ("draw_calls", "indirect_draws", "triangles", "compute_dispatches")}
        for f in rows:
            require(f["gpu_status"] == "ready" and not any(f[k] for k in
                    ("gpu_dropped", "material_dropped", "cpu_dropped")), "Incomplete profiler frame")


def write(path, data):
    path.write_text(json.dumps(data, ensure_ascii=False, indent=2, allow_nan=False), encoding="utf8")


@contextmanager
def render_stage_layer(session, enabled):
    """Use Android's declared profiling layer only for this app and this trace."""
    def shell(*args):
        return session._run_adb("shell", *args).stdout.strip()

    def read(key):
        return shell("settings", "get", "global", key)

    layer = shell("getprop", "graphics.gpu.profiler.vulkan_layer_apk") if enabled else ""
    if not re.fullmatch(r"[A-Za-z0-9_.]+", layer):
        yield {"enabled": False, "reason": "No system producer layer selected"}
        return
    enable = "enable_gpu_debug_layers"
    wanted = {"gpu_debug_app": PACKAGE, "gpu_debug_layer_app": layer,
              "gpu_debug_layers": "VkRenderStagesProducer", enable: "1"}
    previous = {key: read(key) for key in wanted}
    if previous[enable] not in ("null", "0"):
        yield {"enabled": False, "reason": "An existing GPU debug session was left intact"}
        return
    # Enable last and disable first. Record every attempted write so exceptions
    # on partial setup cannot strand another application's debug target.
    changed = []
    info = dict(enabled=True, package=layer)
    try:
        for key, value in wanted.items():
            if value != previous[key]:
                changed.append(key)
                shell("settings", "put", "global", key, value)
                require(read(key) == value, f"Cannot configure {key}")
        yield info
    finally:
        errors = []
        for key in reversed(changed):
            try:
                before = previous[key]
                if before == "null":
                    shell("settings", "delete", "global", key)
                else:
                    shell("settings", "put", "global", key, shlex.quote(before))
                require(read(key) == before, f"Failed to restore {key}")
            except Exception as exc:
                errors.append(str(exc))
        require(not errors, errors)
        info["restored"] = True


def hardware(serial, scene, view, seconds, folder, expected_apk, *, enable_layer=False):
    """Observe the running app separately from both step timings and clean presentation."""
    session = AndroidAdbSession(serial=serial, package=PACKAGE, socket_name=SOCKET,
                                demo=scene, clear_logs=False, startup_timeout_s=150)
    with render_stage_layer(session, enable_layer) as layer:
        try:
            with session:
                trace = trace_active_app(session, scene, view, seconds, folder, expected_apk)
        finally:
            session._run_adb("shell", "am", "force-stop", PACKAGE, check=False)
    trace["layer"] = layer
    write(folder / "summary.json", trace)
    return trace["status"]


def trace_active_app(session, scene, view, seconds, folder, expected_apk):
    from android_gpu_trace import collect_gpu_trace
    c = DeviceClient(session)
    c.pause()
    mobile_settings(c)
    facts = profile.device_facts(session)
    if expected_apk:
        require(facts.get("apk_sha256") == expected_apk, "Package changed before trace")
    c.request("demo.view", {"index": view})
    c.cvar_set("prof.Enabled", False)
    c.step(12, DT)
    c.resume()
    time.sleep(2)
    first = c.status()["result"]["simulation"]["frame_index"]
    try:
        trace = collect_gpu_trace(session.serial, folder, seconds)
    finally:
        c.pause()
    last = c.status()["result"]["simulation"]["frame_index"]
    pid = session._run_adb("shell", "pidof", PACKAGE).stdout.strip()
    require(pid.isdigit(), "App exited during hardware capture")
    log = session._run_adb("logcat", "-d", "--pid", pid).stdout
    (folder / "logcat.txt").write_text(log, encoding="utf8")
    errors = c.logs(since_seq=0, min_severity="error", limit=50)["result"]
    trace.update(facts, scene=scene, view=view, frames_advanced=last-first, errors=errors,
                 validation_errors=log.count("Validation Error"))
    write(folder / "summary.json", trace)
    require(last > first and not errors["count"] and not trace["validation_errors"], str(folder))
    return trace


def analyze(args):
    from android_analysis_report import build_report
    root = args.out_dir.resolve()
    apk_hash = hashlib.sha256(args.apk.read_bytes()).hexdigest() if args.apk else None
    root.mkdir(parents=True, exist_ok=True)
    if any(root.iterdir()):
        raise ValueError(f"Choose an empty output directory to keep prior evidence: {root}")
    scenes = (args.scenario,) if args.scenario else SCENES
    result = dict(passed=False, scenarios={}, apk_sha256=apk_hash,
                  options={k: v for k, v in vars(args).items() if k not in ("apk", "out_dir", "serial")})
    try:
        for scene in scenes:
            view = profile.VIEWS[scene]
            case = f"{scene}-{view}"
            status = result["scenarios"][case] = {}
            inputs = argparse.Namespace(**{**vars(args), "view": view, "mode": "passes",
                                          "out_dir": root / "captures"})
            run = profile.run(inputs, scene, plan=BaselinePlan(apk_hash))
            status["capture"] = run["passed"]
            status["hotspots"] = run.get("hotspots")
            status["hardware"] = hardware(args.serial, scene, view, args.trace_seconds,
                                          root / "hardware" / case, run.get("apk_sha256"),
                                          enable_layer=args.vendor_layer)
            for camera, index, seconds in (("fixed", view, args.seconds), ("orbit", 0, args.orbit_seconds)):
                folder = root / "present" / case / "default" / camera
                present.run(args.serial, scene, index, seconds, folder)
                status[f"default_{camera}"] = True
            write(root / "suite.json", result)
        result["passed"] = True
    except Exception as exc:
        result["error"] = str(exc)
        raise
    finally:
        write(root / "suite.json", result)
        build_report(root, timeline=result["passed"])
    print(root / "index.html")


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--serial", required=True)
    p.add_argument("--apk", type=Path, help="Require the installed base APK to match this file")
    p.add_argument("--scenario", choices=SCENES)
    p.add_argument("--out-dir", type=Path, required=True)
    p.add_argument("--warmup", type=int, default=12)
    p.add_argument("--frames", type=int, default=60)
    p.add_argument("--probe-check", action="store_true")
    p.add_argument("--vendor-layer", action="store_true",
                   help="Temporarily enable the system render-stage layer for this app during hardware tracing")
    p.add_argument("--seconds", type=float, default=20)
    p.add_argument("--orbit-seconds", type=float, default=12)
    p.add_argument("--trace-seconds", type=float, default=10)
    args = p.parse_args()
    if not (1 <= args.frames <= 256 and 0 <= args.warmup <= 120):
        p.error("Use 1..256 frames and 0..120 warmup frames")
    if not all(2 <= n <= 600 for n in (args.seconds, args.orbit_seconds, args.trace_seconds)):
        p.error("Durations must be 2..600 seconds")
    analyze(args)
