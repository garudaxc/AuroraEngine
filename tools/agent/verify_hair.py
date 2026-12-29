"""Exercise the published Vulkan HairSample with and without strands, using GPU timestamps."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import subprocess

from aurora_client import compare_png


def verify(args):
    out = args.out_dir.resolve()
    out.mkdir(parents=True, exist_ok=True)
    exe = args.exe.resolve()
    runs = {}
    for name, shot, extra in [
        ("baseline", 1, ["--no-hair"]),
        ("portrait", 1, []),
        ("profile", 2, []),
        ("back", 3, []),
        ("close", 4, []),
        ("front", 5, []),
        ("high_side", 6, []),
        ("crown", 7, []),
        ("matte", 1, ["--gloss", "0"]),
    ]:
        image = out / f"{name}.png"
        report = out / f"{name}.json"
        command = [str(exe), "--headless", "--shot", str(shot), "--render", str(image),
                   "--report", str(report), "--width", str(args.width), "--height", str(args.height),
                   "--warmup", str(args.warmup), "--frames", str(args.frames),
                   "--strands", str(args.strands), "--points", str(args.points), *extra]
        if args.asset:
            command.extend(["--asset", str(args.asset.resolve())])
        env = os.environ.copy()
        if args.validation:
            env["GA_TEST_VK_VALIDATION"] = "1"
        else:
            env.pop("GA_TEST_VK_VALIDATION", None)
        result = subprocess.run(command, cwd=out, capture_output=True, env=env, timeout=180)
        log = result.stdout + result.stderr
        (out / f"{name}.log").write_bytes(log)
        if result.returncode or b"Validation Error" in log:
            raise RuntimeError(f"Failed {name}, exit {result.returncode}. See {out / (name + '.log')}")
        info = json.loads(report.read_text(encoding="utf-8"))
        if info["log_errors"] or info["overflow"] or not info["timings_complete"]:
            raise RuntimeError(f"Invalid GPU run. See {report}")
        if info["hair"] and not info["tile_references"]:
            raise RuntimeError(f"No projected hair in {name}")
        runs[name] = info
        print(name, {key: round(s["median"], 3) for key, s in info["timings"].items()}, flush=True)

    delta = compare_png(out / "baseline.png", out / "portrait.png")
    if delta["mae"] < 0.5:
        raise RuntimeError("No significant visible change with strands enabled")
    gloss_delta = compare_png(out / "matte.png", out / "portrait.png")
    if gloss_delta["max_diff"] < 4:
        raise RuntimeError("Gloss has no visible effect in the portrait")
    summary = {"runs": runs, "hair_difference": delta, "gloss_difference": gloss_delta,
               "validation_requested": args.validation}
    (out / "summary.json").write_text(json.dumps(summary, indent=2), encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, default=Path("Binaries/Hair-vk-release/HairSample.exe"))
    parser.add_argument("--out-dir", type=Path, default=Path("tools/out/hair/verify"))
    parser.add_argument("--asset", type=Path)
    parser.add_argument("--width", type=int, default=1920)
    parser.add_argument("--height", type=int, default=1080)
    parser.add_argument("--strands", type=int, default=24000)
    parser.add_argument("--points", type=int, default=40)
    parser.add_argument("--warmup", type=int, default=20)
    parser.add_argument("--frames", type=int, default=100)
    parser.add_argument("--validation", action="store_true")
    verify(parser.parse_args())
