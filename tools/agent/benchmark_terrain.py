"""Benchmark the valley recipe on a fresh headless Windows CharacterSample per grid size.

The timed scene is baseline with the valley Terrain component and its first
camera view. Process peaks are Windows lifetime high-water marks in bytes,
not allocations attributable only to the terrain. Frame time is the engine's
profiled host step. Frame GPU timestamps, when available, are reported separately.
"""
from __future__ import annotations

import argparse
import ctypes as ct
import json
import math
from pathlib import Path
from statistics import median
import tempfile
import time

from aurora_client import AuroraSession


DEMO = Path(__file__).resolve().parents[2] / "dev/data/sample/character/demos/terrain-valley.json"
DT = 1 / 60
WARMUP = 12


def memory(pid):
    """Read the OS peak counters even if transient construction buffers were freed."""
    class Counters(ct.Structure):  # PROCESS_MEMORY_COUNTERS
        _fields_ = [("cb", ct.c_uint32), ("faults", ct.c_uint32)] + [
            (key, ct.c_size_t) for key in ("peak_ws", "ws", "paged_peak", "paged",
                                          "nonpaged_peak", "nonpaged", "commit", "peak_commit")]

    kernel = ct.WinDLL("kernel32", use_last_error=True)
    kernel.OpenProcess.argtypes = (ct.c_uint32, ct.c_int, ct.c_uint32)
    kernel.OpenProcess.restype = ct.c_void_p
    kernel.CloseHandle.argtypes = (ct.c_void_p,)
    kernel.K32GetProcessMemoryInfo.argtypes = (ct.c_void_p, ct.POINTER(Counters), ct.c_uint32)
    counters = Counters(ct.sizeof(Counters))
    handle = kernel.OpenProcess(0x1000, False, pid)  # PROCESS_QUERY_LIMITED_INFORMATION
    if not handle:
        raise ct.WinError(ct.get_last_error())
    try:
        if not kernel.K32GetProcessMemoryInfo(handle, ct.byref(counters), counters.cb):
            raise ct.WinError(ct.get_last_error())
        return dict(working_set=counters.ws, peak_working_set=counters.peak_ws,
                    commit=counters.commit, peak_commit=counters.peak_commit)
    finally:
        kernel.CloseHandle(handle)


def stats(values):
    samples = sorted(values)
    if not samples:
        return None
    return dict(count=len(samples), median=median(samples), p95=samples[math.ceil(0.95 * len(samples)) - 1])


def measure(args, recipe, view, resolution):
    log_dir = args.out_dir / str(resolution)
    grid = dict(recipe, heightmap_resolution=resolution, splatmap_resolution=resolution)
    with tempfile.TemporaryDirectory(prefix="aurora-terrain-") as cwd:
        session = AuroraSession(args.exe, renderer=args.renderer, headless=True, agent_mode="dev",
                                startup_timeout_s=300, cwd=cwd, log_dir=log_dir,
                                extra_args=["--demo", "baseline", "--width", "1280", "--height", "720"])
        with session as c:
            c.pause()
            host = c.status()["result"]["host"]
            if host["renderer"] != args.renderer or not host["headless"]:
                raise RuntimeError(host)
            validation = (args.renderer == "vulkan" and
                          c.cvar_describe("r.Vulkan.ValidationLayer")["result"]["value"])
            c.cvar_set("prof.Enabled", True)
            c.cvar_set("prof.OverlayMode", 0)
            c.step(3, DT)
            pid = session.process.pid
            memory_bytes = {"before_build": memory(pid)}
            start = time.perf_counter()
            c.terrain_set_recipe(grid, node="/Terrain", sync=True, create_if_missing=True)
            sync_ms = (time.perf_counter() - start) * 1000
            memory_bytes["after_build"] = memory(pid)
            info = c.terrain_summary(node="/Terrain")["result"]["terrains"][0]
            if (info["build_state"] != "ready" or info["heightmap_resolution"] != resolution or
                    info["splatmap_resolution"] != resolution or
                    not {"base", "mountains", "hydrology", "rivers", "roads", "splat"} <= info["timings_ms"].keys()):
                raise RuntimeError(f"Unexpected terrain build: {info}")

            c.scene_set("/MainCamera", transform={"position": view["eye"]},
                        components={"Camera": {"rig_mode": "free", "fov_deg": view["fov"], "far_plane": 1000}})
            c.scene_invoke("/MainCamera", "Camera", "look_at", {"target": view["target"]})
            c.step(WARMUP, DT)
            samples = []
            # Short batches let asynchronous timestamp queries finish between requests.
            for start in range(0, args.frames, args.batch_size):
                count = min(args.frames - start, args.batch_size)
                samples.extend(c.step(count, DT, timings=True)["result"]["frame_timings"])
            memory_bytes["after_frames"] = memory(pid)
            if len(samples) != args.frames or any(not (0 < s["frame_time_ms"] < math.inf and s["draw_calls"])
                                                 for s in samples):
                raise RuntimeError("Incomplete profiler frame data")
            render = c.render_stats(detail="full")["result"]
            if render["stale"] or render["terrain"]["visible_patches"] <= 0 or render["terrain"]["triangles"] <= 0:
                raise RuntimeError(f"Missing terrain draw: {render['terrain']}")
            errors = c.logs(min_severity="error")["result"]
            if errors["count"]:
                raise RuntimeError(errors)
        if session.exit_code != 0 or "Validation Error" in "".join(session.read_output()):
            raise RuntimeError(f"Check process exit and validation logs in {log_dir}")

    gpu = [g["ms"] for s in samples for g in s["gpu_stages"]
           if g["name"] == "Frame" and g["ms"] and 0 < g["ms"] < math.inf]
    return dict(resolution=resolution, host=host, validation_layer=validation, log_errors=errors["count"],
                sync_ms=sync_ms, timings_ms=info["timings_ms"], memory_bytes=memory_bytes,
                estimated_terrain_vram_bytes=info["estimated_vram_bytes"], render_terrain=render["terrain"],
                frame_ms=stats(s["frame_time_ms"] for s in samples), gpu_ms=stats(gpu), samples=samples)


def benchmark(args):
    doc = json.loads(DEMO.read_text(encoding="utf-8-sig"))
    recipe = next(node["components"]["Terrain"] for node in doc["nodes"] if node["name"] == "Terrain")
    view = doc["views"][0]
    args.out_dir.mkdir(parents=True, exist_ok=True)
    report = dict(exe=str(args.exe.resolve()), renderer=args.renderer, recipe=str(DEMO), scene="baseline",
                  view=view, warmup=WARMUP, frames=args.frames, batch_size=args.batch_size,
                  viewport=[1280, 720], cases={})
    for resolution in args.resolutions:
        result = measure(args, recipe, view, resolution)
        report["cases"][str(resolution)] = result
        (args.out_dir / "report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
        print(resolution, "sync_ms", round(result["sync_ms"], 2), "stages_ms", result["timings_ms"],
              "peak_working_set_mib", round(result["memory_bytes"]["after_frames"]["peak_working_set"] / 2**20, 2),
              "frame_ms", result["frame_ms"], "gpu_ms", result["gpu_ms"], flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--renderer", choices=("vulkan", "dx11"), required=True)
    parser.add_argument("--out-dir", type=Path, required=True)
    parser.add_argument("--resolutions", nargs="+", default=["512", "1024", "2048"])
    # DX11 timestamp queries can finish on only a fraction of headless steps.
    parser.add_argument("--frames", type=int, default=300)
    parser.add_argument("--batch-size", type=int, default=4,
                        help="Steps per request, use the total frame count for a continuous run")
    opts = parser.parse_args()
    try:
        opts.resolutions = [int(x) for arg in opts.resolutions for x in arg.split(",")]
    except ValueError:
        parser.error("--resolutions expects space- or comma-separated integers")
    if len(set(opts.resolutions)) != len(opts.resolutions) or any(r not in (64, 128, 256, 512, 1024, 2048)
                                                                for r in opts.resolutions):
        parser.error("Use distinct power-of-two resolutions from 64 to 2048")
    if not 1 <= opts.frames <= 600:
        parser.error("--frames must be in 1..600")
    if not 1 <= opts.batch_size <= 600:
        parser.error("--batch-size must be in 1..600")
    benchmark(opts)
