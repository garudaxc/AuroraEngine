"""Measure the published VFX demo at fixed ticks, separating view GPU timings from wall time."""
from __future__ import annotations

import argparse
import json
import math
import os
from pathlib import Path
from statistics import median
import tempfile

from aurora_client import AuroraSession


def summary(values):
    if not values:
        return None
    return {"count": len(values), "median": median(values),
            "p95": sorted(values)[math.ceil(.95 * len(values)) - 1]}


def measure(client, count):
    first = client.step(1, 1 / 60, timings=True)["result"]["frame_timings"][0]
    client.step(11, 1 / 60)
    samples, seen = [], set()
    for _ in range(count):
        step = client.step(1, 1 / 60, timings=True)["result"]
        stats = client.render_stats(detail="full")["result"]
        if stats["stale"] or stats["vfx"]["warnings"]:
            raise RuntimeError(stats["vfx"])
        timing = stats["pipeline"].get("gpu_timing") or {}
        if timing and timing["request_id"] in seen:
            timing = {}
        if timing:
            seen.add(timing["request_id"])
            if "vfx_evaluate_gpu_ms" in timing and "vfx_draw_gpu_ms" in timing:
                timing["vfx_gpu_ms"] = timing["vfx_evaluate_gpu_ms"] + timing["vfx_draw_gpu_ms"]
        samples.append(dict(frame_ms=step["frame_timings"][0]["frame_time_ms"], **timing))
    fields = ("frame_ms", "gpu_ms", "vfx_evaluate_gpu_ms", "vfx_draw_gpu_ms", "vfx_gpu_ms")
    return {"first_step_ms": first["frame_time_ms"],
            "timings": {key: summary([s[key] for s in samples if key in s]) for key in fields},
            "vfx": stats["vfx"], "samples": samples}


def benchmark(args):
    out = args.out_dir.resolve()
    out.mkdir(parents=True, exist_ok=True)
    if args.renderer == "vulkan":
        os.environ["GA_TEST_VK_VALIDATION"] = "1"
    cases = {}
    with tempfile.TemporaryDirectory(prefix="aurora-vfx-") as empty:
        session = AuroraSession(args.exe.resolve(), renderer=args.renderer, agent_mode="dev", headless=True,
                                cwd=empty, log_dir=out, startup_timeout_s=90,
                                extra_args=["--demo", "vfx", "--width", "1280", "--height", "720"])
        with session as c:
            c.pause()
            if args.renderer == "vulkan" and not c.cvar_describe("r.Vulkan.ValidationLayer")["result"]["value"]:
                raise RuntimeError("Validation layer is disabled")
            c.cvar_set("prof.Enabled", True)
            for node in ("/Impact", "/Fire"):
                c.scene_set(node, active=False)
            cases["off"] = measure(c, args.frames)
            for node, tick in (("/Impact", 12), ("/Fire", 78)):
                c.scene_set(node, active=True)
                c.scene_invoke(node, "ParticleEffect", "seek", {"tick": tick})
            cases["demo"] = measure(c, args.frames)
            c.scene_delete_node("/Impact")
            c.scene_delete_node("/Fire")
            # Hold count fixed when varying layers, then test fewer, larger quads.
            for name, layers, count, width in (("small", 1, 16384, .023), ("many", 32, 512, .023),
                                               ("large", 1, 64, 1.8)):
                effect = {"version": 1, "layers": [
                    {"id": f"dots{i}", "emit": {"burst": count, "lifetime": 1, "shape": "box",
                                               "extent": [1.6, .4, .8]},
                     "curves": {"diameter": width}} for i in range(layers)]}
                c.scene_batch([{"op": "define_effect", "name": "stress", "definition": effect},
                               {"op": "create_node", "name": "Stress", "transform": {"position": [0, 0, .8]},
                                "components": {"ParticleEffect": {"effect": "stress", "paused": True}}}])
                cases[name] = measure(c, args.frames)
                stats = cases[name]["vfx"]
                if stats["candidates"] != layers * count or stats["draws"] != layers:
                    raise RuntimeError(f"Unexpected {name} workload: {stats}")
                c.scene_delete_node("/Stress")
            errors = c.logs(min_severity="error")["result"]
            if errors["count"]:
                raise RuntimeError(errors)
        if session.exit_code or "Validation Error" in "".join(session.read_output()):
            raise RuntimeError(f"Check logs in {out}")
    report = {"exe": str(args.exe.resolve()), "renderer": args.renderer, "viewport": [1280, 720],
              "warmup": 12, "frames": args.frames, "validation": args.renderer == "vulkan", "cases": cases}
    (out / "report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    for name, result in cases.items():
        print(name, result["timings"])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--renderer", choices=("vulkan", "dx11"), required=True)
    parser.add_argument("--out-dir", type=Path, required=True)
    parser.add_argument("--frames", type=int, default=60)
    opts = parser.parse_args()
    if opts.frames < 1:
        parser.error("--frames must be positive")
    benchmark(opts)
