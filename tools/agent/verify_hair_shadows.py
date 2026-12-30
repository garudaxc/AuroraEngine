"""Validate Vulkan HairSample shadow maps on the Girl portrait, or benchmark map LODs."""
from __future__ import annotations

import argparse
import json
import math
import os
from pathlib import Path
import subprocess

from aurora_client import compare_png, decode_png_rgb


def measure(a: bytes, b: bytes, size: int, rect: tuple[int, int, int, int]) -> dict:
    """Signed darkening and absolute change in an ROI defined in the 1024 square front shot."""
    x0, y0, x1, y1 = (round(v * size / 1024) for v in rect)
    pixels = (x1 - x0) * (y1 - y0)
    changed = total = absolute = 0
    for y in range(y0, y1):
        for i in range((y * size + x0) * 3, (y * size + x1) * 3, 3):
            r, g, bdiff = a[i] - b[i], a[i + 1] - b[i + 1], a[i + 2] - b[i + 2]
            changed += max(abs(r), abs(g), abs(bdiff)) > 2
            total += r + g + bdiff
            absolute += abs(r) + abs(g) + abs(bdiff)
    return {"rect": [x0, y0, x1, y1], "mae": absolute / (pixels * 3),
            "darkening": total / (pixels * 3), "changed_ratio": changed / pixels}


def verify(args):
    out = args.out_dir.resolve()
    out.mkdir(parents=True, exist_ok=True)
    env = os.environ.copy()
    if args.validation:
        env["GA_TEST_VK_VALIDATION"] = "1"
    else:
        env.pop("GA_TEST_VK_VALIDATION", None)
    runs = {}
    differences = {}
    failures = []
    width, height, shot = (1920, 1080, 1) if args.perf else (args.size, args.size, 5)
    if args.close:
        width, height, shot = 1280, 1280, 4

    def run(name, lights, *flags, moving=False):
        report = out / f"{name}.json"
        log = out / f"{name}.log"
        # The first measured static frame builds the maps. Warm up moving cases
        # so the last frame has visible tip displacement with a stationary head.
        warmup, frames = (args.warmup, args.frames) if args.perf else (36 if moving else 0, 4)
        command = [str(args.exe.resolve()), "--headless", "--shot", str(shot),
                   "--width", str(width), "--height", str(height),
                   "--warmup", str(warmup), "--frames", str(frames),
                   "--render", str(out / f"{name}.png"), "--report", str(report), *flags]
        if args.asset:
            command.extend(["--asset", str(args.asset.resolve())])
        if moving:
            command.extend(["--wind", "1"])
        if name == "pair":
            command.extend(["--sequence", str(out / "static"), "--capture-every", str(frames)])
        if name in ("pair", "wind"):
            command.extend(["--shadow-maps", str(out / (name + "_maps"))])
        result = subprocess.run(command, cwd=out, capture_output=True, env=env, timeout=240)
        output = result.stdout + result.stderr
        log.write_bytes(output)
        if result.returncode or b"Validation Error" in output:
            raise RuntimeError(f"Failed {name}, exit {result.returncode}. See {log}")
        info = json.loads(report.read_text(encoding="utf-8"))
        runs[name] = info
        timing = info["timings"]
        shadow = info["hair_shadows"]
        if (info["log_errors"] or info["overflow"] or not info["timings_complete"]
                or (info["width"], info["height"], info["shot"]) != (width, height, shot)):
            raise RuntimeError(f"Invalid render. See {report}")
        for key, stats in timing.items():
            if stats["count"] != frames or any(not math.isfinite(stats[f]) or stats[f] < 0 for f in ("median", "p95")):
                raise RuntimeError(f"Invalid {key} in {report}")
        if bool(info["tile_references"]) != (info["hair"] and not shadow["only"]):
            failures.append(f"{name}: unexpected screen rasterization")
        updates = lights * (frames if moving else int(warmup == 0))
        if (shadow["lights"], shadow["updates"], shadow["reuses"]) != (lights, updates, lights * frames - updates):
            failures.append(f"{name}: incorrect active lights, map builds or reuse: {shadow}")
        if lights and (shadow["size"] not in (256, 512, 1024) or shadow["step"] not in (1, 2, 4, 8)):
            failures.append(f"{name}: invalid shadow LOD")
        if info["hair"]:
            shadow_ms = timing["hair_shadow_gpu_ms"]["p95"]
            if (moving and lights and shadow_ms <= 0) or (not lights and shadow_ms != 0):
                failures.append(f"{name}: inconsistent shadow timestamps")
        print(name, shadow, {k: (round(v["median"], 3), round(v["p95"], 3)) for k, v in timing.items()
                             if k in ("hair_shadow_gpu_ms", "hair_gpu_ms", "gpu_ms")}, flush=True)

    if args.close:
        run("auto", 2, moving=True)
        run("half", 2, "--shadow-size", "512", "--shadow-step", "2", moving=True)
        run("full", 2, "--shadow-size", "1024", "--shadow-step", "1", moving=True)
        lod = runs["auto"]["hair_shadows"]
        if (lod["size"], lod["step"]) != (512, 1):
            failures.append("Close-up should increase strand density without switching to a 1024 map")
        for name in ("auto", "half"):
            diff = compare_png(out / "full.png", out / f"{name}.png")
            differences[name] = {key: diff[key] for key in ("mae", "max_diff", "changed_ratio")}
    elif args.perf:
        for name, lights, flags in (
            ("off", 0, ["--no-hair-shadows"]),
            ("one", 1, ["--shadow-lights", "1"]),
            ("auto", 2, []),
            ("low", 2, ["--shadow-size", "256", "--shadow-step", "8"]),
            ("full", 2, ["--shadow-size", "1024", "--shadow-step", "1"]),
        ):
            run(name, lights, *flags, moving=True)
            if name in ("low", "full"):
                shadow = runs[name]["hair_shadows"]
                if (shadow["size"], shadow["step"]) != (int(flags[1]), int(flags[3])):
                    failures.append(f"{name}: fixed LOD not honored")
    else:
        run("bare", 0, "--no-hair")
        run("hidden_off", 0, "--shadow-only", "--no-cast-shadow")
        run("key", 1, "--shadow-only", "--shadow-lights", "1")
        run("pair", 2, "--shadow-only")
        run("wind", 2, "--shadow-only", moving=True)
        run("off", 0, "--no-hair-shadows")
        run("transparent", 0, "--shadow-density", "0")
        run("self", 2, "--no-cast-shadow")
        run("cast", 2, "--no-self-shadow")
        run("beauty", 2)
        if runs["wind"]["motion_stats"]["max_tip_mm"] < 1:
            failures.append("Wind did not move the guides")
        # The renderer checks monotonicity before quantizing each four-layer
        # map. Also verify each lamp occludes light and follows deformation.
        for lamp in ("Studio4", "Studio5"):
            maps = []
            for case in ("pair", "wind"):
                side = runs[case]["hair_shadows"]["size"]
                w, h, rgb = decode_png_rgb(out / (case + "_maps") / (lamp + ".png"))
                if (w, h) != (2 * side, 2 * side) or min(rgb) >= 250 or max(rgb) != 255:
                    raise RuntimeError(f"{case}: invalid transmission image for {lamp}")
                maps.append(rgb)
            if runs["pair"]["hair_shadows"]["size"] != runs["wind"]["hair_shadows"]["size"] or maps[0] == maps[1]:
                failures.append(f"{lamp}: unexpected LOD change or unchanged map in wind")
        images = {}
        for name in [*runs, "static/0"]:
            w, h, rgb = decode_png_rgb(out / f"{name}.png")
            if (w, h) != (width, height):
                raise RuntimeError(f"{name}: unexpected PNG dimensions")
            images[name] = rgb

        face = (430, 230, 594, 385)
        upper = (285, 112, 745, 718)
        shoulder = (265, 590, 760, 708)
        # Capture receiving surfaces without visible strands so movement of a
        # strand itself or its bloom cannot count as a moving cast shadow.
        for label, first, second, rect in (
            ("front_lamp", "bare", "key", face),
            ("back_lamp", "key", "pair", shoulder),
            ("moving_cast", "pair", "wind", upper),
            ("self_only", "off", "self", upper),
            ("cast_only", "off", "cast", upper),
            ("self_in_beauty", "cast", "beauty", upper),
            ("cast_in_beauty", "self", "beauty", upper),
            ("disabled", "bare", "hidden_off", (0, 0, 1024, 1024)),
            ("zero_density", "off", "transparent", (0, 0, 1024, 1024)),
            ("cache", "static/0", "pair", (0, 0, 1024, 1024)),
        ):
            diff = measure(images[first], images[second], width, rect)
            differences[label] = diff
            print(label, diff, flush=True)
            if label in ("disabled", "zero_density", "cache"):
                if diff["mae"] > .01 or diff["changed_ratio"] > .0001:
                    failures.append(f"{label}: residual image change")
            elif diff["changed_ratio"] < .0005 or (label != "moving_cast" and diff["darkening"] <= .005):
                failures.append(f"{label}: no significant contribution")

    summary = {"runs": runs, "differences": differences, "validation_requested": args.validation,
               "performance": args.perf, "failures": failures}
    (out / "summary.json").write_text(json.dumps(summary, indent=2, allow_nan=False), encoding="utf-8")
    if failures:
        raise RuntimeError("; ".join(failures))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, default=Path("Binaries/Hair-vk-release/HairSample.exe"))
    parser.add_argument("--out-dir", type=Path)
    parser.add_argument("--asset", type=Path)
    parser.add_argument("--size", type=int, default=768, help="square image size for front-view comparisons")
    parser.add_argument("--validation", action="store_true")
    parser.add_argument("--perf", action="store_true", help="run the 1080p wind benchmark instead of pixel checks")
    parser.add_argument("--close", action="store_true", help="benchmark the 1280 square close-up against full maps")
    parser.add_argument("--frames", type=int, default=120, help="measured frames in --perf")
    parser.add_argument("--warmup", type=int, default=40, help="warm-up frames in --perf")
    options = parser.parse_args()
    options.perf |= options.close
    if options.out_dir is None:
        options.out_dir = Path("tools/out/hair/shadows") / ("close" if options.close else "perf" if options.perf else "checks")
    verify(options)
