"""Compare Vulkan HairSample physics with rigid playback of the same head motion."""
from __future__ import annotations

import argparse
import json
import math
import os
from pathlib import Path
import subprocess

from aurora_client import compare_png


def check_report(info, path, frames, rigid, at_rest):
    if (info["log_errors"] or info["overflow"] or not info["timings_complete"]
            or not info["hair"] or not info["tile_references"]):
        raise RuntimeError(f"Invalid Vulkan run. See {path}")

    def check_value(key, value):
        if not isinstance(value, (float, int)) or not math.isfinite(value) or value < 0:
            raise RuntimeError(f"Invalid {key} in {path}")

    timings = info["timings"]
    required = {"frame_ms", "gpu_ms", "hair_gpu_ms", "hair_sim_gpu_ms", "hair_deform_gpu_ms"}
    if not required.issubset(timings):
        raise RuntimeError(f"Missing timestamps {required.difference(timings)} in {path}")
    for key, stats in timings.items():
        if stats["count"] != frames:
            raise RuntimeError(f"Incomplete {key} sampling in {path}")
        for label in ("median", "p95"):
            check_value(key, stats[label])
            if rigid and key in ("hair_sim_gpu_ms", "hair_deform_gpu_ms") and stats[label] != 0:
                raise RuntimeError(f"Unexpected {key} during rigid playback in {path}")

    stats = info["motion_stats"]
    for key in ("guides", "root_mm", "max_tip_mm", "rms_tip_mm", "max_stretch_pct"):
        check_value(key, stats[key])
    if stats["root_mm"] > .02 or stats["rms_tip_mm"] > stats["max_tip_mm"] + .001:
        raise RuntimeError(f"Detached roots or inconsistent tip displacement in {path}")
    if stats["guides"] != 600 or stats["max_stretch_pct"] > .1:
        raise RuntimeError(f"Unexpected guide count or excessive length error in {path}")
    if not rigid and not at_rest and any(timings[k]["p95"] <= 0 for k in
                                        ("hair_sim_gpu_ms", "hair_deform_gpu_ms")):
        raise RuntimeError(f"Missing simulation or deformation work in {path}")
    if (rigid or at_rest) and stats["max_tip_mm"] > .02:
        raise RuntimeError(f"Unexpected deviation from the groom in {path}")


def verify(args):
    out = args.out_dir.resolve()
    out.mkdir(parents=True, exist_ok=True)
    env = os.environ.copy()
    if args.validation:
        env["GA_TEST_VK_VALIDATION"] = "1"
    else:
        env.pop("GA_TEST_VK_VALIDATION", None)

    runs = {}

    def run(motion, warmup, frames, *, rigid=False, debug=False, name=None):
        name = name or motion + ("_rigid" if rigid else "_debug" if debug else "")
        report = out / f"{name}.json"
        log = out / f"{name}.log"
        command = [str(args.exe.resolve()), "--headless", "--motion", motion,
                   "--shot", str(args.shot), "--width", str(args.width), "--height", str(args.height),
                   "--strands", str(args.strands), "--points", str(args.points),
                   "--warmup", str(warmup), "--frames", str(frames),
                   "--render", str(out / f"{name}.png"), "--report", str(report)]
        if args.asset:
            command.extend(["--asset", str(args.asset.resolve())])
        if rigid:
            command.append("--no-simulation")
        if debug:
            command.extend(["--debug-view", "4"])
        result = subprocess.run(command, cwd=out, capture_output=True, env=env, timeout=180)
        output = result.stdout + result.stderr
        log.write_bytes(output)
        if result.returncode or b"Validation Error" in output:
            raise RuntimeError(f"Failed {name}, exit {result.returncode}. See {log}")
        info = json.loads(report.read_text(encoding="utf-8"))
        check_report(info, report, frames, rigid, motion == "manual")
        runs[name] = info
        print(name, info["motion_stats"], {k: (round(s["median"], 3), round(s["p95"], 3))
                                          for k, s in info["timings"].items()}, flush=True)

    # Each captured frame advances two 120 Hz ticks. The final timestamp drain is excluded.
    differences = {}
    for motion, warmup, frames in [("manual", 8, 24), (args.motion, args.warmup, args.frames), ("drag", 8, 24)]:
        run(motion, warmup, frames)
        run(motion, warmup, frames, rigid=True)
        differences[motion] = compare_png(out / f"{motion}.png", out / f"{motion}_rigid.png")
    run("drag", 8, 24, debug=True)
    differences["drag_debug"] = compare_png(out / "drag.png", out / "drag_debug.png")
    # Inspect the tail before the two-second neutral sleep path can hide jitter.
    run("drag", 132, 24, name="settling")
    differences["settling"] = compare_png(out / "manual.png", out / "settling.png")

    sim = runs[args.motion]["timings"]
    rigid = runs[args.motion + "_rigid"]["timings"]
    delta = {k: {label: sim[k][label] - rigid[k][label] for label in ("median", "p95")} for k in sim}
    summary = {"runs": runs, "differences": differences, "validation_requested": args.validation,
               "benchmark_motion": args.motion, "simulation_minus_rigid_ms": delta}
    (out / "summary.json").write_text(json.dumps(summary, indent=2, allow_nan=False), encoding="utf-8")

    # A few pixels can change due to floating-point differences in strand projection.
    idle = differences["manual"]
    if idle["mae"] > .05 or idle["changed_ratio"] > .001:
        raise RuntimeError(f"Resting groom changed visibly: {idle}")
    if differences["drag_debug"]["mae"] < .05:
        raise RuntimeError("Motion debug view did not change the image")
    if runs["settling"]["motion_stats"]["rms_tip_mm"] > .5:
        raise RuntimeError("Hair is still moving or displaced after release")
    # Custom timing windows can end inside the quiet part of a scripted motion.
    checks = ["drag"]
    if args.motion == "whip" and args.frames + args.warmup == 160:
        checks.append("whip")
    for name in checks:
        stats = runs[name]["motion_stats"]
        if not stats["guides"] or stats["max_tip_mm"] < .25 or stats["rms_tip_mm"] < .02:
            raise RuntimeError(f"No significant guide displacement during {name}: {stats}")
        if differences[name]["mae"] <= max(.01, idle["mae"] * 2):
            raise RuntimeError(f"No visible simulation effect during {name}: {differences[name]}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, default=Path("Binaries/Hair-vk-release/HairSample.exe"))
    parser.add_argument("--out-dir", type=Path, default=Path("tools/out/hair/motion"))
    parser.add_argument("--asset", type=Path)
    parser.add_argument("--width", type=int, default=1920)
    parser.add_argument("--height", type=int, default=1080)
    parser.add_argument("--shot", type=int, default=1)
    parser.add_argument("--strands", type=int, default=24000)
    parser.add_argument("--points", type=int, default=40)
    parser.add_argument("--motion", choices=("turn", "nod", "tilt", "whip", "wind", "combined"),
                        default="whip", help="timed motion, in addition to fixed manual and drag checks")
    parser.add_argument("--warmup", type=int, default=40)
    parser.add_argument("--frames", type=int, default=120)
    parser.add_argument("--validation", action="store_true")
    verify(parser.parse_args())
