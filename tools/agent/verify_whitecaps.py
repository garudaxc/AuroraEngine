"""Check paired capture_whitecaps runs offline. Requires NumPy, Pillow, ffmpeg and ffprobe.

Compare the 300-frame crossing/storm movies and four diagnostic times, plus
the step-250 breeze/swell controls. All pixel statistics use 8-bit display RGB.
"""
from __future__ import annotations

import argparse
from fractions import Fraction
import json
import math
from pathlib import Path
import subprocess

import numpy as np
from PIL import Image

from capture_whitecaps import DT, FOV, FPS, PASSES, SEAS, SEED, VIEWS, check, digest


MOVIES = {"storm", "crossing"}
TIMES = (250, 270, 300, 330)
CONTROLS = ("clean", "height", "slope")


def index(root):
    shots = {}
    for pattern in ("movie-*.json", "stills-*.json"):
        for path in sorted(root.glob(pattern)):
            report = json.loads(path.read_text(encoding="utf-8"))
            for shot in report["shots"]:
                key = shot["sea"], shot["view"]
                # A separate still run can coexist with the movie reports.
                if (key[0] in MOVIES) != ("movie" in shot):
                    continue
                check(key not in shots, f"Duplicate {key} in {root}")
                shots[key] = path, report, shot
    return shots


def verify_video(path, movie, size):
    check(movie["file"] == path.name and movie["fps"] == FPS and movie["frames"] == 300 and
          movie["sha256"] == digest(path), f"Movie or digest mismatch {path}")
    probe = json.loads(subprocess.check_output([
        "ffprobe", "-v", "error", "-select_streams", "v:0", "-show_entries",
        "stream=width,height,avg_frame_rate,nb_frames:frame=best_effort_timestamp_time",
        "-of", "json", str(path)]))
    stream = probe["streams"][0]
    pts = [float(f["best_effort_timestamp_time"]) for f in probe["frames"]]
    check((stream["width"], stream["height"]) == size and Fraction(stream["avg_frame_rate"]) == FPS
          and int(stream["nb_frames"]) == len(pts) == 300
          and all(abs(t - i * DT) < 1e-5 for i, t in enumerate(pts)), f"Video timeline mismatch {path}")
    progress = subprocess.check_output([
        "ffmpeg", "-v", "error", "-xerror", "-nostats", "-progress", "pipe:1",
        "-i", str(path), "-map", "0:v:0", "-fps_mode", "passthrough", "-f", "null", "-"], text=True)
    decoded = [int(row.split("=")[1]) for row in progress.splitlines() if row.startswith("frame=")]
    check(decoded and decoded[-1] == len(pts), f"Incomplete decode {path}")
    return dict(movie, decoded=decoded[-1], first_pts=pts[0], last_pts=pts[-1])


def validate(entry, key):
    path, report, shot = entry
    sea, view = key
    scene, frames = shot["scene"], shot["frames"]
    eye, target = VIEWS[view]
    size = report["width"], report["height"]
    check(report["exit_code"] == report["errors"] == 0 and not report["validation_error"], path)
    check(report["dt"] == DT and report["start_frame"] == 180 and scene["fov_deg"] == FOV and
          math.dist(scene["eye"], eye) < .001 and scene["look_at"] == target and
          math.dist(scene["projected"], [s / 2 for s in size]) < 1 and
          scene["ocean"]["seed"] == SEED and scene["ocean"]["preset"] == SEAS.index(sea),
          f"Wrong capture settings {key} in {path}")
    steps = list(range(180, 480)) if sea in MOVIES else [250]
    check([f["step"] for f in frames] == steps and len({f["sha256"] for f in frames}) == len(steps)
          and all(abs(f["time_s"] - f["step"] * DT) < 1e-5 and f["debug"] == f["probe"] == 0
                  for f in frames), f"Missing, duplicate or mistimed frame {key} in {path}")
    info = dict(report=path.name, report_sha256=digest(path), inputs=report["inputs"],
                frames=len(steps), first_step=steps[0], last_step=steps[-1],
                first_time_s=frames[0]["time_s"], last_time_s=frames[-1]["time_s"])
    if sea in MOVIES:
        info["video"] = verify_video(path.parent / f"{sea}-{view}.mp4", shot["movie"], size)
    return info


def pixels(entry, step):
    path, report, shot = entry
    frame = shot["frames"][step - 180 if "movie" in shot else 0]
    tag = f"{shot['sea']}-{shot['view']}-{step}"
    images = {}
    for name, debug, probe in (("lit", 0, 0), *PASSES):
        item = frame if name == "lit" else frame["diagnostics"][name]
        file = tag + ("" if name == "lit" else "-" + name) + ".png"
        src = path.parent / file
        check(item["file"] == file and item["step"] == step and item["time_s"] == frame["time_s"] and
              item["debug"] == debug and item["probe"] == probe and
              shot["stills"][file] == item["sha256"] == digest(src), f"Invalid still {src}")
        with Image.open(src) as image:
            check(image.size == (report["width"], report["height"]), f"Wrong dimensions {src}")
            images[name] = np.asarray(image.convert("RGB"), dtype=np.int16)
    return images


def difference(a, b):
    delta = np.abs(a - b)
    peaks = delta.max(axis=2)
    rows = np.flatnonzero(peaks.any(axis=1))
    cols = np.flatnonzero(peaks.any(axis=0))
    bounds = [int(cols[0]), int(rows[0]), int(cols[-1]), int(rows[-1])] if rows.size else None
    return dict(mae=float(delta.mean()), max=int(peaks.max()), changed_px=int(np.count_nonzero(peaks)),
                changed_pct=float(100 * (peaks > 0).mean()), above_8_pct=float(100 * (peaks > 8).mean()),
                bounds_xyxy=bounds)


def response(image, view):
    # Keep the sky out of the near view. Debug colors pass through tone mapping.
    start = math.ceil(.15 * len(image)) if view == "near" else 0
    red, green, blue = image[start:].transpose(2, 0, 1)
    cyan = np.minimum(green, blue)
    return dict(first_row=start, red_mean=float(red.mean()), cyan_mean=float(cyan.mean()),
                red_dominant_pct=float(100 * (red - np.maximum(green, blue) > 8).mean()),
                cyan_dominant_pct=float(100 * (cyan - red > 8).mean()))


def compare(a, b, key):
    _, ra, sa = a
    _, rb, sb = b
    sea, view = key
    check(all(ra[k] == rb[k] for k in ("width", "height", "renderer")) and
          ra["inputs"]["ocean.json"] == rb["inputs"]["ocean.json"] and sa["scene"] == sb["scene"] and
          sa["first_ocean"]["performance"] == sb["first_ocean"]["performance"],
          f"Unmatched scene, camera, lighting or renderer {key}")
    check(len(sa["frames"]) == len(sb["frames"]) and
          all(x["step"] == y["step"] and abs(x["time_s"] - y["time_s"]) < 1e-8
              for x, y in zip(sa["frames"], sb["frames"])), f"Different timelines {key}")
    result = dict(scene=sa["scene"], renderer=ra["renderer"], size=[ra["width"], ra["height"]],
                  before=validate(a, key), after=validate(b, key), samples={})
    for step in TIMES if sea in MOVIES else [250]:
        left, right = pixels(a, step), pixels(b, step)
        pair = {k: difference(left[k], right[k]) for k in (*CONTROLS, "lit")}
        pair["time_s"] = sa["frames"][step - 180 if sea in MOVIES else 0]["time_s"]
        for side, images in (("before", left), ("after", right)):
            pair[side] = dict(foam_effect=difference(images["lit"], images["clean"]),
                              foam_debug=response(images["foam"], view))
        if view == "aerial":
            # Fixed screen-space crop around the breaker under the camera.
            # This tracks a region of sea, not a single fluid parcel.
            h, w = right["foam"].shape[:2]
            x, y = w // 8, h // 9
            patch = right["foam"][h//2-y:h//2+y, w//2-x:w//2+x]
            pair["after"]["center_debug"] = response(patch, view)
        result["samples"][step] = pair
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--before", required=True, type=Path)
    parser.add_argument("--after", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--seas", nargs="+", choices=SEAS, default=SEAS)
    parser.add_argument("--views", nargs="+", choices=VIEWS, default=tuple(VIEWS))
    args = parser.parse_args()
    check(args.before.resolve() != args.after.resolve(), "Choose distinct capture directories")
    a, b = index(args.before), index(args.after)
    shots = {}
    for sea in args.seas:
        for view in args.views:
            key = sea, view
            check(key in a and key in b, f"Missing before/after report for {key}")
            shots[f"{sea}-{view}"] = compare(a[key], b[key], key)
            print(sea, view, "paired", flush=True)
    samples = [sample for shot in shots.values() for sample in shot["samples"].values()]
    changes = {k: sum(sample[k]["changed_px"] for sample in samples) for k in CONTROLS}
    report = dict(before=str(args.before), after=str(args.after), fps=FPS, pairs=len(shots),
                  still_pairs=len(samples), changed_control_pixels=changes, controls_exact=not any(changes.values()),
                  notes=["All differences use RGB8. Bounds are inclusive. Areas count pixels with any channel changed.",
                         "Foam effect compares lit and clean within one build. Debug values are display responses.",
                         "Legacy R is coverage and GB shaded foam. New R is active foam and GB residue.",
                         "Dominance uses a margin of 8. Near samples omit the top 15% to exclude the sky.",
                         "Aerial center_debug uses the middle 1/4 of the width and 2/9 of the height."],
                  shots=shots)
    args.output.parent.mkdir(exist_ok=True, parents=True)
    args.output.write_text(json.dumps(report, indent=2), encoding="utf-8")
    print("Control pixel differences", changes, args.output)
    check(report["controls_exact"], f"Non-foam controls changed. Inspect {args.output}")


if __name__ == "__main__":
    main()
