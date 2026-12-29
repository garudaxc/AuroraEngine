"""Source-frame GPU/CPU capture and reproducible same-APK mobile A/B runs."""
from __future__ import annotations

import argparse
from collections import Counter, defaultdict
import json
import math
import re
from pathlib import Path
import time

from aurora_client import AndroidAdbSession, decode_png_rgb
from verify_android_character import (DeviceClient, DT, PACKAGE, SOCKET, QUALITY_VARIANTS,
                                      _summary, mobile_settings, require, validate_light_budget)

VIEWS = {"outdoor-lighting": 1, "night-lighting": 2, "projectors": 1, "ocean": 1}
OCEAN_VARIANTS = {
    "sky": {"r.Ocean.Enabled": False},
    "full": {"r.Ocean.Performance": 0},
    "performance": {"r.Ocean.Performance": 1},
    "with_bloom": {"r.Ocean.Performance": 1, "r.Ocean.PerformanceSkipBloom": False},
    "flat": {"r.Ocean.Performance": 0, "r.Ocean.Probe": 1},
    "grid16": {"r.Ocean.Performance": 0, "r.Ocean.Probe": 2},
    "no_cloud": {"r.Ocean.Performance": 0, "r.Ocean.Probe": 3},
    "no_foam": {"r.Ocean.Performance": 0, "r.Ocean.Probe": 4},
    "frozen": {"r.Ocean.Performance": 0, "r.Ocean.Probe": 5},
}


def variant(label, installed):
    overrides = OCEAN_VARIANTS if "r.Ocean.Enabled" in installed else QUALITY_VARIANTS
    return {**installed, **({} if label == "default" else overrides[label])}


def capture_frames(c, count, warmup, mode):
    """Retrieve ordered records only after stepping. Never step to drain the query queue."""
    cap = c.capture_start(count, warmup=warmup, mode=mode)["result"]["capture_id"]
    try:
        remaining = count + warmup
        while remaining:
            steps = min(remaining, 20)
            c.step(steps, DT)
            remaining -= steps
    finally:
        c.capture_stop(cap)
    records = []
    deadline = time.monotonic() + 1.0
    while True:
        coverage = c.capture_read(cap, detail="summary")["result"]
        require(coverage["capture_id"] == cap, coverage)
        if not coverage["pending"] or time.monotonic() >= deadline:
            break
        time.sleep(0.01)
    while len(records) < coverage["count"]:
        page = c.capture_read(cap, offset=len(records))["result"]
        require(page["capture_id"] == cap and page["frames"] and
                len(records) + len(page["frames"]) <= coverage["count"], page)
        records.extend(page["frames"])
    return coverage, records


def summarize(records):
    """Keep per-frame sums per label. CPU scopes and GPU spans may overlap."""
    metrics = defaultdict(list)
    materials = Counter()
    for frame in records:
        metrics["frame_ms"].append(frame["frame_time_ms"])
        if frame["gpu_status"] == "ready":
            metrics["scene_gpu_ms"].append(frame["scene_gpu_ms"])
        for field in ("cpu", "passes"):
            total = Counter()
            incomplete = set()
            for span in frame[field]:
                if span["ms"] is not None:
                    total[span["name"]] += span["ms"]
                else:
                    incomplete.add(span["name"])
            for name, ms in total.items():
                if name not in incomplete:
                    metrics[field + "/" + name].append(ms)
        materials.update(frame["material_bindings"])
    result = {}
    for name, samples in metrics.items():
        result[name] = dict(_summary(samples), max_ms=max(samples),
                            p99_ms=sorted(samples)[math.ceil(.99 * len(samples))-1] if len(samples) >= 100 else None,
                            over_budget_fraction=sum(value > 1000 / 30 for value in samples) / len(samples))
    return result, dict(materials)


def device_facts(session):
    def shell(*args):
        return session._run_adb("shell", *args, check=False).stdout.strip()
    facts = {"device_model": shell("getprop", "ro.product.model"),
             "android_release": shell("getprop", "ro.build.version.release")}
    # On split installations the digest describes the base package only.
    paths = shell("pm", "path", PACKAGE).splitlines()
    path = next((v[8:] for v in paths if v.startswith("package:") and v.endswith("/base.apk")), "")
    if path and re.fullmatch(r"[/A-Za-z0-9._=+~-]+", path):
        digest = shell("sha256sum", path).split()
        if digest and re.fullmatch(r"[a-fA-F0-9]{64}", digest[0]):
            facts["apk_sha256"] = digest[0].lower()
    return facts


def probe_check(client, count, warmup):
    """Compare identical stepped workloads with just the new collector toggled.

    Keep the existing profiler enabled in all windows. The legacy timing API
    provides a host wall time even when no source-frame capture is running.
    """
    windows = []
    for mode in ("off", "frame", "passes", "frame", "off"):
        client.checkpoint_restore("profile-probe")
        client.render_refresh()
        cap = None
        try:
            if mode != "off":
                cap = client.capture_start(count, warmup=warmup, mode=mode)["result"]["capture_id"]
            if warmup:
                client.step(warmup, DT)
            times = []
            while len(times) < count:
                n = min(20, count - len(times))
                batch = client.step(n, DT, timings=True)["result"]["frame_timings"]
                require(len(batch) == n, "Incomplete timing window")
                times.extend(row["frame_time_ms"] for row in batch)
        finally:
            if cap is not None:
                client.capture_stop(cap)
        if cap is not None:
            coverage = client.capture_read(cap, detail="summary")["result"]
            require(coverage["capture_id"] == cap and coverage["gpu_valid"] == count
                    and not coverage["gpu_dropped"], coverage)
        windows.append(dict(mode=mode, wall_ms=_summary(times), samples=times))
    return windows


def run(args, scene):
    view = args.view if args.view is not None else VIEWS[scene]
    root = args.out_dir / f"{scene}-{view}"
    root.mkdir(exist_ok=True, parents=True)
    session = AndroidAdbSession(serial=args.serial, package=PACKAGE, socket_name=SOCKET,
                                demo=scene, clear_logs=False, startup_timeout_s=150)
    report = {"scene": scene, "view": view, "mode": args.mode, "runs": []}
    try:
        with session:
            c = DeviceClient(session)
            c.pause()
            c.step(3, DT)
            report.update(device_facts(session))
            report["host"] = host = c.status()["result"]["host"]
            require(min(host["width"], host["height"]) == 1080, host)
            report["config"] = mobile_settings(c)
            original = {k: item["value"] for k, item in report["config"].items()}
            original["prof.Enabled"] = c.cvar_describe("prof.Enabled")["result"]["value"]
            if scene == "ocean":
                for name in ("r.Ocean.Enabled", "r.Ocean.Performance", "r.Ocean.Probe"):
                    original[name] = c.cvar_describe(name)["result"]["value"]
                c.scene_set("/Ocean", components={"Ocean": {"preset": args.sea_state}})
                report["sea_state"] = args.sea_state
            current = original.copy()
            c.checkpoint_save("profile")
            reference = None
            try:
                for index, label in enumerate(args.variants.split(",")):
                    settings = variant(label, original)
                    settings["prof.Enabled"] = True
                    for name, value in settings.items():
                        if value != current[name]:
                            c.cvar_set(name, value)
                            actual = c.cvar_describe(name)["result"]["value"]
                            current[name] = actual
                            require(actual == value, (name, value, actual))
                    c.checkpoint_restore("profile")
                    if scene != "projectors":
                        c.request("demo.view", {"index": view})
                    if scene == "ocean" and args.coverage:
                        # A 55-degree vertical FOV. Choose pitch to place the mathematical
                        # horizon at the desired scan line. Real coverage varies with waves.
                        angle = math.tan(math.radians(55/2)) * (1 - args.coverage / 50)
                        c.scene_set("/MainCamera", transform={"position": [0, 0, 6.8],
                                    "look_at": [9, 32, 6.8 + math.hypot(9, 32)*angle]},
                                    components={"Camera": {"fov_deg": 55}})
                        report["target_coverage_pct"] = args.coverage
                    c.render_refresh()
                    pipeline = c.render_stats(detail="full")["result"]["pipeline"]
                    fp = pipeline["forward_plus"]
                    if scene == "ocean":
                        ocean = pipeline.get("ocean", {})
                        if label == "sky":
                            require(not ocean.get("active"), pipeline)
                        else:
                            fast = settings["r.Ocean.Performance"] != 0
                            require(ocean.get("active") and ocean["performance"] == fast
                                    and ocean["probe"] == settings["r.Ocean.Probe"]
                                    and ocean["preset"] == args.sea_state and ocean["detail_loaded"], ocean)
                            require(ocean["waves"]["bands"] == (2 if fast else 3), ocean)
                    else:
                        validate_light_budget(fp, settings)
                    if scene == "outdoor-lighting":
                        require(pipeline["csm"]["pcf_samples"] == settings["r.Shadow.Directional.PcfSamples"],
                                pipeline["csm"])
                    if scene == "night-lighting" and view == 2:
                        require(fp["local_count"] == 128, fp)
                    directory = root / f"{index:02d}-{label}"
                    directory.mkdir(exist_ok=True)
                    c.screenshot(directory / "frame.png", include_ui=False)
                    shot = decode_png_rgb(directory / "frame.png")
                    if reference is None:
                        reference = shot
                    battery = session._run_adb("shell", "dumpsys", "battery").stdout.splitlines()
                    temperature = next((int(l.split(":")[1]) / 10 for l in battery if "temperature:" in l), None)
                    if args.probe_check and index == 0:
                        c.checkpoint_save("profile-probe")
                        report["probe"] = probe_check(c, args.frames, args.warmup)
                        c.checkpoint_restore("profile-probe")
                        c.render_refresh()
                    coverage, rows = capture_frames(c, args.frames, args.warmup, args.mode)
                    (directory / "frames.json").write_text(json.dumps(rows, indent=1), encoding="utf8")
                    memory = session._run_adb("shell", "dumpsys", "meminfo", PACKAGE, check=False).stdout
                    (directory / "meminfo.txt").write_text(memory, encoding="utf8")
                    pss = re.search(r"TOTAL PSS:\s*(\d+)", memory)
                    stats, materials = summarize(rows)
                    run = dict(variant=label, path=directory.name, settings=settings, battery_c=temperature,
                               identical=shot == reference, forward_plus=fp, coverage=coverage,
                               metrics=stats, material_bindings=materials)
                    run["pss_kib"] = int(pss[1]) if pss else None
                    if scene == "ocean":
                        run["ocean"] = ocean
                    report["runs"].append(run)
                    require(len(rows) == args.frames and coverage["gpu_valid"] == args.frames, coverage)
                    require(all(r["kind"] == "step" for r in rows), "Unexpected diagnostic frames")
                    require(all(b["host_frame_id"] == a["host_frame_id"] + 1 and
                                b["profiler_frame_index"] == a["profiler_frame_index"] + 1
                                for a, b in zip(rows, rows[1:])), "Frame gap")
                    if args.mode == "passes":
                        require(coverage["frames_with_passes"] == len(rows) and not coverage["gpu_dropped"]
                                and all(s["ms"] is not None for r in rows for s in r["passes"]), coverage)
                    print(scene, view, label, "GPU", stats["scene_gpu_ms"], "wall", stats["frame_ms"],
                          "same" if run["identical"] else "changed", flush=True)
                    (root / "report.json").write_text(json.dumps(report, indent=2), encoding="utf8")
            finally:
                for k, v in original.items():
                    if current[k] != v:
                        c.cvar_set(k, v)
            report["errors"] = c.logs(min_severity="error", limit=50)["result"]
            pid = session._run_adb("shell", "pidof", PACKAGE).stdout.strip()
            require(pid.isdigit(), "CharacterSample exited")
            log = session._run_adb("logcat", "-d", "--pid", pid).stdout
            (root / "logcat.txt").write_text(log, encoding="utf8")
            require(not report["errors"]["count"] and "Validation Error" not in log, report["errors"])
            report["passed"] = True
    finally:
        (root / "report.json").write_text(json.dumps(report, indent=2), encoding="utf8")
        session._run_adb("shell", "am", "force-stop", PACKAGE, check=False)


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--serial")
    p.add_argument("--scenario", choices=VIEWS)
    p.add_argument("--view", type=int)
    p.add_argument("--sea-state", type=int, choices=range(4), default=2)
    p.add_argument("--coverage", type=int, choices=(25, 60, 90), help="Ocean target screen coverage in percent")
    p.add_argument("--mode", choices=["frame", "passes"], default="passes")
    p.add_argument("--variants", default="default", help="Comma-separated quality runs, e.g. default,lights8,pcf9,tile64,default")
    p.add_argument("--probe-check", action="store_true",
                   help="Compare off/frame/passes/frame/off host times for the first variant before the run.")
    p.add_argument("--frames", type=int, default=20)
    p.add_argument("--warmup", type=int, default=12)
    p.add_argument("--out-dir", type=Path, required=True)
    args = p.parse_args()
    if not (1 <= args.frames <= 256 and 0 <= args.warmup <= 120):
        p.error("Use 1..256 samples and 0..120 warmup frames.")
    variants = OCEAN_VARIANTS if args.scenario == "ocean" else QUALITY_VARIANTS
    for label in args.variants.split(","):
        if label != "default" and label not in variants:
            p.error(f"Unknown variant {label}. Choices: default, {', '.join(variants)}")
    for name in [args.scenario] if args.scenario else ["outdoor-lighting", "night-lighting"]:
        run(args, name)
