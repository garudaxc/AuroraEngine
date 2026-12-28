"""Run the packaged outdoor-lighting demo in one private Windows SDK session.

A run covers --frames in total, split into consecutive blocks of fixed camera
views. Each block includes its first camera update. No capture or readback is
performed. Use separate output directories for DX11 and Vulkan Release builds.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import math
import os
from pathlib import Path
from statistics import median
import tempfile
import time

from aurora_client import AuroraSession

DT = 1.0 / 60.0
DEMO = "outdoor-lighting"
EDIT_CASES = {
    "sun_direction": ("Light", "direction_to_light", [0, 0.985, 0.174], [-0.27, 0.68, 0.68]),
    "sun_color": ("Light", "color", [1, 0.81, 0.64], [1, 0.98, 0.95]),
    "sun_intensity": ("Light", "intensity", 4.5, 6.2),
    "aerosol_scale": ("atmosphere", "aerosol_scale", 1.3, 1.0),
    "ground_albedo": ("atmosphere", "ground_albedo", [0.26, 0.24, 0.22], [0.18] * 3),
    "cloud_coverage": ("clouds", "coverage", 0.73, 0.55),
    "cloud_height": ("clouds", "base_altitude_m", 1330, 1500),
    "cloud_seed": ("clouds", "seed", 31, 17),
}


class ProcessVram:
    """Sample the Windows dedicated GPU memory counter for this process only."""
    def __init__(self, pid):
        import ctypes as ct

        class Value(ct.Structure):
            _fields_ = [("status", ct.c_uint32), ("bytes", ct.c_int64)]

        class Entry(ct.Structure):
            _fields_ = [("name", ct.c_wchar_p), ("value", Value)]

        self.pid_prefix = f"pid_{pid}_"
        self.api = ct.WinDLL("pdh")
        self.query, self.counter = ct.c_void_p(), ct.c_void_p()
        if self.api.PdhOpenQueryW(None, 0, ct.byref(self.query)):
            raise OSError("PdhOpenQueryW failed")
        name = r"\GPU Process Memory(*)\Dedicated Usage"
        if self.api.PdhAddEnglishCounterW(self.query, name, 0, ct.byref(self.counter)):
            self.close()
            raise OSError(f"Counter unavailable: {name}")
        self.entry = Entry

    def sample(self):
        import ctypes as ct
        if self.api.PdhCollectQueryData(self.query):
            return None
        size, count = ct.c_uint32(), ct.c_uint32()
        fmt = 0x400  # PDH_FMT_LARGE
        self.api.PdhGetFormattedCounterArrayW(self.counter, fmt, ct.byref(size), ct.byref(count), None)
        if not size.value:
            return None
        data = ct.create_string_buffer(size.value)
        if self.api.PdhGetFormattedCounterArrayW(self.counter, fmt, ct.byref(size), ct.byref(count), data):
            return None
        entries = (self.entry * count.value).from_buffer(data)
        return sum(e.value.bytes for e in entries if e.name and e.name.startswith(self.pid_prefix)
                   and e.value.status in (0, 1)) or None

    def close(self):
        self.api.PdhCloseQuery(self.query)


def record_vram(meter, report, phase):
    if meter:
        value = meter.sample()
        if value is not None:
            report["vram_samples_bytes"].setdefault(phase, []).append(value)
            report["peak_vram_bytes"] = max(value, report["peak_vram_bytes"] or 0)


def require(ok, reason):
    if not ok:
        raise RuntimeError(str(reason))


def stats(values):
    samples = sorted(v for v in values if v is not None and v > 0 and math.isfinite(v))
    if not samples:
        return None
    n = len(samples)
    return dict(count=n, median=median(samples), p95=samples[math.ceil(0.95 * n) - 1], maximum=samples[-1])


def summarize(samples):
    return {key: stats(s.get(key) for s in samples)
            for key in ("frame_time_ms", "gpu_ms", "submit_to_refresh_ms", "sky_convolution_gpu_ms",
                        "cloud_bake_gpu_ms", "shadows_gpu_ms", "clusters_gpu_ms")
            if samples and key in samples[0]}


def pipeline(c):
    p = c.render_stats(detail="full")["result"]["pipeline"]
    require(p["hdr"] and p["viewport"] == [0, 0, 1920, 1080], p)
    require(not p["exact_gpu_stats"], "Headless synchronous GPU readback is active")
    for stage in ("csm", "forward_plus", "atmosphere", "clouds"):
        require(p[stage]["active"], (stage, p[stage], p["fallback"]))
    for stage in ("atmosphere", "clouds"):
        s = p[stage]
        require(s["input_revision"] == s["published_revision"], s)
    require(p["csm"]["count"] == 4 and p["csm"]["tile_size"] == 2048, p["csm"])
    require(p["clouds"]["width"] == 2048 and p["clouds"]["height"] == 512, p["clouds"])
    return p


def select_view(c, view):
    result = c.request("demo.view", {"index": view})["result"]
    require(result["id"] == DEMO and result["view"] == view, result)


def prepare(c, args, result):
    c.pause()
    c.cvar_set("r.GpuDriven.ReadbackMode", "async")
    c.cvar_set("prof.Enabled", True)
    c.cvar_set("prof.OverlayMode", 0)
    host = result["host"] = c.status()["result"]["host"]
    require(host["renderer"] == args.renderer and host["headless"], host)
    require((host["width"], host["height"]) == (1920, 1080), host)
    require(not c.cvar_describe("r.Present.VSync")["result"]["value"], "VSync requested")
    if args.renderer == "vulkan":
        validation = c.cvar_describe("r.Vulkan.ValidationLayer")["result"]["value"]
        result["validation_layer"] = validation
        require(not validation, "Disable Vulkan validation in the benchmark build")
    demo = result["demo"] = c.request("demo.status")["result"]
    require(demo["id"] == DEMO and demo["views"] >= 6, demo)
    select_view(c, 1)
    result["first_profiled_steps"] = c.step(3, DT, timings=True)["result"]["frame_timings"]
    textures = c.texture_wait(scope="all", quality="target", timeout_ms=60000)["result"]
    require(textures["ready"] and textures["slots"] and textures["target"] == textures["slots"], textures)
    nodes = c.scene_query(components=["Light"], active_only=True, fields=["path"], limit=256,
                          detail="full")["result"]["nodes"]
    lamps = {n["path"].split("/")[-1] for n in nodes}
    require(all(f"WorkLight{i}" in lamps for i in range(128)), lamps)
    result["work_lights"] = 128
    c.step(args.warmup, DT)
    p = result["initial_pipeline"] = pipeline(c)
    mode = "Vulkan immediate" if args.renderer == "vulkan" else "DX11 interval 0"
    logs = c.logs(since_seq=0, limit=256, detail="full")["result"]
    require("Presentation mode: " + mode in json.dumps(logs), "Unverified presentation mode")
    result["presentation_mode"] = mode
    require(4 < p["forward_plus"]["local_count"] <= 128, p["forward_plus"])
    return p


def same_lighting(a, b):
    require(a["clouds"]["bake_count"] == b["clouds"]["bake_count"] and
            a["atmosphere"]["lighting_revision"] == b["atmosphere"]["lighting_revision"],
            ("Unexpected lighting rebuild", a["clouds"], b["clouds"]))


def moving_run(c, args, reference):
    # Sample camera rays from the submitted view, not the requested input.
    def pose():
        ray = c.camera_screen_ray([[960, 540]])["result"]["items"][0]
        ray["actor"] = c.inspect_get("scene.by_name.Character.world_position")["result"]["value"]
        return ray

    c.input_clear()
    select_view(c, 0)
    c.key_tap("R")
    c.step(20, DT)
    poses, frames = [pose()], []
    c.key_hold("W", frames=600)
    c.mouse_drag("right", [640, 540], [1280, 540], frames=296)
    c.mouse_drag("right", [1280, 540], [640, 540], frames=296, delay_frames=300)
    for _ in range(6):
        frames.extend(measured_frames(c, 100, 0))
        p = pipeline(c)
        same_lighting(reference, p)
        q = pose()
        q["bake_count"] = p["clouds"]["bake_count"]
        q["aerial_rebuilt"] = p["atmosphere"]["aerial_rebuilt"]
        for prop in ("origin", "direction"):
            require(math.dist(poses[-1][prop], q[prop]) > 0.01, ("Static camera", prop, poses[-1], q))
        poses.append(q)
    c.input_clear()
    require(max(math.dist(q["actor"][:2], poses[0]["actor"][:2]) for q in poses) > 0.5, "Actor did not move")
    require(all(s["frame_index"] == frames[0]["frame_index"] + i for i, s in enumerate(frames)),
            "Profiler frame discontinuity")
    return dict(summary=summarize(frames), samples=frames, poses=poses)


def measured_frames(c, n, view):
    batch = c.step(n, DT, timings=True)["result"]
    frames = batch["frame_timings"]
    require(batch["stepped_frames"] == n and len(frames) == n, "Incomplete timed step")
    for sample in frames:
        require(sample["frame_time_ms"] > 0 and math.isfinite(sample["frame_time_ms"]) and sample["draw_calls"], sample)
        sample["gpu_ms"] = next((g["ms"] for g in sample["gpu_stages"]
                                 if g["name"] == "Frame" and g["ms"] and g["ms"] > 0), None)
        sample["view"] = view
    return frames


def stable_run(c, args, reference):
    samples, blocks = [], []
    per_view, extra = divmod(args.frames, len(args.views))
    for index, view in enumerate(args.views):
        remaining = per_view + (index < extra)
        if not remaining:
            continue
        select_view(c, view)
        start = len(samples)
        while remaining:
            n = min(remaining, args.batch_size)
            for sample in measured_frames(c, n, view):
                if samples:
                    require(samples[-1]["frame_index"] + 1 == sample["frame_index"], "Profiler frame discontinuity")
                samples.append(sample)
            remaining -= n
        p = pipeline(c)
        same_lighting(reference, p)
        blocks.append(dict(view=view, first=start, count=len(samples)-start,
                           last_request_id=p["request_id"], local_lights=p["forward_plus"]["local_count"],
                           frame_time_ms=stats(s["frame_time_ms"] for s in samples[start:])))
    return dict(summary=summarize(samples), blocks=blocks, samples=samples)


def operations(case, i):
    if case == "sun_and_clouds":
        # Use a different pair from the individual sweeps even for odd --edits.
        return [dict(op="set", node="/SunLight", components={"Light": {"intensity": (5.5, 6.2)[i % 2]}}),
                dict(op="set", node="/Environment",
                     components={"Environment": {"clouds": {"coverage": (0.65, 0.55)[i % 2]}}})]
    group, prop, a, b = EDIT_CASES[case]
    value = {prop: (a, b)[i % 2]}
    if group == "Light":
        return [dict(op="set", node="/SunLight", components={"Light": value})]
    return [dict(op="set", node="/Environment", components={"Environment": {group: value}})]


def edit_sample(c, case, i, previous):
    ops = operations(case, i)
    revision = c.scene_get_node(ops[0]["node"])["revision"]
    t0 = time.perf_counter_ns()
    if len(ops) == 1:
        c.scene_set(ops[0]["node"], components=ops[0]["components"], expected_revision=revision)
    else:
        c.scene_batch(ops, compact=True, expected_revision=revision)
    c.render_refresh()
    elapsed = (time.perf_counter_ns() - t0) / 1e6
    p = pipeline(c)
    snap = c.profiler_snapshot()["result"]["latest_frame"]
    sky, clouds = p["atmosphere"], p["clouds"]
    require(p["request_id"] > previous["request_id"] and snap["frame_time_ms"] > 0, p)
    require(clouds["cloud_rebuilt"] and clouds["bake_count"] == previous["clouds"]["bake_count"] + 1, clouds)
    lighting_changed = not case.startswith("cloud_")
    require(sky["lighting_rebuilt"] == lighting_changed and
            sky["lighting_revision"] == previous["atmosphere"]["lighting_revision"] + int(lighting_changed), sky)
    # Read only timestamp queries tagged with this request. A busy device can
    # skip results. Never charge a previous request to the current update.
    gpu = {key: None for key in ("gpu_ms", "sky_convolution_gpu_ms", "cloud_bake_gpu_ms",
                                  "shadows_gpu_ms", "clusters_gpu_ms")}
    for _ in range(5):
        c.render_refresh()
        following = pipeline(c)
        same_lighting(p, following)
        timing = following.get("gpu_timing")
        if timing and timing["request_id"] >= p["request_id"]:
            if timing["request_id"] == p["request_id"] and timing["gpu_ms"] > 0:
                gpu.update({key: timing.get(key) for key in gpu})
            break
    return dict(ops=ops, request_id=p["request_id"], frame_index=snap["frame_index"],
                frame_time_ms=snap["frame_time_ms"], submit_to_refresh_ms=elapsed,
                atmosphere=sky, clouds=clouds, **gpu), following


def benchmark(c, args, report):
    reference = prepare(c, args, report)
    meter = None
    if os.name == "nt":
        try:
            meter = ProcessVram(report["host"]["pid"])
        except OSError as exc:
            report["vram_unavailable"] = str(exc)
    try:
        record_vram(meter, report, "warmup")
        measure(c, args, report, reference, meter)
    finally:
        if meter:
            meter.close()


def compare_path_costs(c, args, report, meter):
    """Measure successive feature switches in a fixed yard, keeping all light nodes."""
    select_view(c, 1)
    report["method"]["route"] = "Fixed freight gate, cumulative feature switches and reverse order"
    result = report["path_costs"] = {}
    variants = (("legacy", False, False, False), ("csm", True, False, False),
                ("clustered", True, True, False), ("full", True, True, True))
    for run in range(args.runs):
        for name, csm, clustered, sky in (variants if run % 2 == 0 else reversed(variants)):
            ops = [dict(op="set", node="/PostProcess", components={"PostProcess": {
                        "csm": {"enabled": csm}, "forward_plus": {"enabled": clustered}}}),
                   dict(op="set", node="/Environment", components={"Environment": {
                        "mode": "physical_sky" if sky else "outdoor", "sun_node": "/SunLight" if sky else ""}})]
            revision = c.scene_get_node("/PostProcess")["revision"]
            c.scene_batch(ops, compact=True, expected_revision=revision)
            c.step(args.warmup, DT)
            p = c.render_stats(detail="full")["result"]["pipeline"]
            require(p["hdr"] and p["shadow_map"] and not p["exact_gpu_stats"], p)
            for stage, expected in (("csm", csm), ("forward_plus", clustered),
                                    ("atmosphere", sky), ("clouds", sky)):
                require(p[stage]["active"] == expected, (name, stage, p))
            entry = result.setdefault(name, {"runs": []})
            frames = []
            while len(frames) < args.frames:
                frames.extend(measured_frames(c, min(args.frames - len(frames), args.batch_size), 1))
            record_vram(meter, report, name)
            entry["runs"].append(dict(pipeline=p, samples=frames, summary=summarize(frames)))
    for name, entry in result.items():
        entry["summary"] = summarize([f for run in entry["runs"] for f in run["samples"]])
        print(name, entry["summary"], flush=True)


def measure(c, args, report, reference, meter):
    if args.compare:
        compare_path_costs(c, args, report, meter)
    all_samples = []
    for run in range(0 if args.compare else args.runs):
        result = moving_run(c, args, reference) if args.motion else stable_run(c, args, reference)
        report["steady_runs"].append(result)
        record_vram(meter, report, "steady")
        all_samples.extend(result["samples"])
        print(f"Steady run {run + 1}: {result['summary']}", flush=True)
    if all_samples:
        summary = report["steady_summary"] = summarize(all_samples)
        report["frame_p95_within_16_67_ms"] = summary["frame_time_ms"]["p95"] <= 16.67
    if args.edits:
        c.input_clear()
        select_view(c, 1)
        c.render_refresh()
        previous = pipeline(c)
        for case in (*EDIT_CASES, "sun_and_clouds"):
            group = report["edits"][case] = {"samples": []}
            for i in range(args.edits):
                sample, previous = edit_sample(c, case, i, previous)
                group["samples"].append(sample)
                record_vram(meter, report, case)
            group["summary"] = summarize(group["samples"])
            print(f"{case}: {group['summary']}", flush=True)
    report["process_memory"] = c.profiler_snapshot()["result"]["memory"]
    errors = c.logs(since_seq=0, min_severity="error", limit=50)["result"]
    report["error_count"] = errors["count"]
    require(not errors["count"], errors)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--character-sample", type=Path, required=True)
    parser.add_argument("--renderer", choices=("dx11", "vulkan"), required=True)
    parser.add_argument("--out-dir", type=Path, required=True)
    parser.add_argument("--frames", type=int, default=600, help="Total measured frames per run")
    parser.add_argument("--runs", type=int, default=5, help="Set to 0 for edits only")
    parser.add_argument("--edits", type=int, default=20, help="Samples per edit case, 0 for steady runs only")
    parser.add_argument("--warmup", type=int, default=60)
    parser.add_argument("--batch-size", type=int, default=100, help="Maximum frames per sim.step (1-600)")
    parser.add_argument("--views", type=lambda s: [int(v) for v in s.split(",")], default="1,2,3,4,5,6")
    parser.add_argument("--timeout", type=float, default=180.0, help="Startup and per-request timeout in seconds")
    parser.add_argument("--motion", action="store_true", help="Follow the walking actor with two camera drags")
    parser.add_argument("--compare", action="store_true", help="Only compare the four cumulative paths in view 1")
    args = parser.parse_args()
    if args.compare:
        if args.motion or args.runs < 1:
            parser.error("--compare requires at least one run without --motion")
        args.edits = 0
        args.views = [1]
    if args.motion and (args.frames != 600 or args.batch_size != 100):
        parser.error("--motion uses six batches of 100 frames")
    if (args.runs < 0 or args.edits < 0 or args.frames < 1 or not (args.runs or args.edits)
            or not 1 <= args.batch_size <= 600 or not 1 <= args.warmup <= 600 or args.timeout <= 0
            or not all(1 <= v <= 6 for v in args.views)):
        parser.error("Invalid measurement counts, views or timeout")
    exe, out = args.character_sample.resolve(), args.out_dir.resolve()
    if not exe.is_file():
        parser.error(f"Missing executable {exe}")
    out.mkdir(parents=True, exist_ok=True)
    report = dict(ok=False, renderer=args.renderer, executable=str(exe), dt=DT, steady_runs=[], edits={},
                  config=vars(args), vram_samples_bytes={}, peak_vram_bytes=None,
                  method=dict(frame_time_ms="Engine profiler wall time including render and presentation/wait. "
                                            "Steps include update. Edits use a render-only refresh.",
                              gpu_ms="Frame GPU timestamp. Steady samples record asynchronous availability, "
                                     "edits match request_id. Missing or invalid timings are null.",
                              submit_to_refresh_ms="Client edit call through first matching refresh reply, including IPC",
                              route=("Walking actor and two opposing camera drags" if args.motion else
                                     "Fixed camera blocks, first frame after each cut included"),
                              peak_vram_bytes="Maximum observed process dedicated GPU bytes across adapters. "
                                              "Sampled between timed runs and after each edit, excludes transient peaks.",
                              p95="Nearest rank"))
    assets = [exe, exe.parent / "assets" / "demos" / f"{DEMO}.json", *exe.parent.glob("*.shaderpack")]
    report["sha256"] = {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in assets if p.is_file()}
    validation = os.environ.pop("GA_TEST_VK_VALIDATION", None)
    try:
        with tempfile.TemporaryDirectory(prefix="aurora-outdoor-") as empty:
            session = AuroraSession(exe, renderer=args.renderer, headless=True, agent_mode="dev",
                                    cwd=empty, log_dir=out, startup_timeout_s=args.timeout,
                                    extra_args=["--no-vsync", "--demo", DEMO, "--width", "1920", "--height", "1080"])
            t0 = time.perf_counter_ns()
            with session as c:
                report["launch_to_agent_ready_ms"] = (time.perf_counter_ns() - t0) / 1e6
                benchmark(c, args, report)
            report["exit_code"] = session.exit_code
            require(session.exit_code == 0, f"Unexpected exit {session.exit_code}")
            stdout, stderr = session.read_output()
            require("Validation Error" not in stdout + stderr, f"Validation error. See {out}")
            report["ok"] = True
    except Exception as e:
        report["error"] = str(e)
        raise
    finally:
        if validation is not None:
            os.environ["GA_TEST_VK_VALIDATION"] = validation
        path = out / "report.json"
        path.write_text(json.dumps(report, indent=2, default=str, allow_nan=False) + "\n", encoding="utf-8")
        print(path, flush=True)


if __name__ == "__main__":
    main()
