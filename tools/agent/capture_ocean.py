"""Capture unmodified headless ocean frames and pipe lossless PNGs to ffmpeg."""
from __future__ import annotations

import argparse
import hashlib
import json
import math
from pathlib import Path
import subprocess
import time

from aurora_client import AuroraSession


SEAS = ("breeze", "swell", "crossing", "storm")
SUN = ((-.18, .94, .14), (-.54, .50, .65), (-.35, .89, .28), (.38, .82, .37))


def pose(index, shot, t):
    if shot == 0:  # Lateral tracking just above the crests.
        eye = [-4 + 8*t, -5 + t, (1.25, 2.0, 2.6, 4.7)[index]]
        direction = [.17, 1, -.16]
    elif shot == 1:  # Forward, towards the sun.
        eye = [13, 11 + 6*t, (2.2, 3.3, 4, 5.6)[index]]
        direction = [-.28, 1, -.105]
    else:  # Ascend, then tilt down.
        f = .5 - .5*math.cos(math.pi*t)
        eye = [12 - 19*t, -33 + 28*t, 9 + 67*f]
        direction = [-.14, 1, -.32 - .88*f]
    return {"position": eye, "look_at": [x + 25*y for x, y in zip(eye, direction)]}


def setup(c, index, sun=None):
    c.request("demo.select", {"id": "ocean"})
    c.scene_set("/Ocean", components={"Ocean": {"preset": index}})
    if sun:
        c.scene_set("/SunLight", components={"Light": {"direction_to_light": list(sun)}})
    c.step(48, 1/30)


def render(c, path):
    c.screenshot(path, include_ui=False)
    return hashlib.sha256(path.read_bytes()).hexdigest()


def stills(c, out, index):
    name = SEAS[index]
    setup(c, index)
    paths = [out / (name + ".png")]
    render(c, paths[0])
    for i in range(3):
        sun = SUN[index] if i != 1 else (-.32, .93, .12)
        c.scene_set("/SunLight", components={"Light": {"direction_to_light": list(sun)}})
        c.scene_set("/MainCamera", transform=pose(index, i, .5 if i < 2 else .91))
        paths.append(out / f"{name}-{i}.png")
        render(c, paths[-1])
    return {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in paths}


def movie(c, out, index, args):
    name = SEAS[index]
    dst = out / f"{name}.mp4"
    png = out / f"{name}-frame.png"
    n = args.frames_per_shot
    cmd = ["ffmpeg", "-v", "error", "-y", "-f", "image2pipe", "-framerate", "30",
           "-vcodec", "png", "-i", "pipe:0", "-an", "-c:v", "libx264", "-crf", "16",
           "-preset", "veryfast", "-pix_fmt", "yuv420p", "-movflags", "+faststart", str(dst)]
    unique = set()
    setup(c, index, SUN[index])
    start = time.monotonic()
    with subprocess.Popen(cmd, stdin=subprocess.PIPE) as encoder:
        for shot in range(3):
            sun = SUN[index] if shot != 1 else (-.32, .93, .12)
            c.scene_set("/SunLight", components={"Light": {"direction_to_light": list(sun)}})
            for j in range(n):
                c.scene_set("/MainCamera", transform=pose(index, shot, j/max(n-1, 1)))
                c.step(1, 1/30)
                c.screenshot(png, include_ui=False)
                data = png.read_bytes()
                unique.add(hashlib.sha256(data).digest())
                encoder.stdin.write(data)
                if j == 0 or (j+1) % 50 == 0:
                    print(name, shot, j+1, round(time.monotonic()-start, 2), flush=True)
        encoder.stdin.close()
        if encoder.wait() or len(unique) != 3*n:
            raise RuntimeError((dst, encoder.returncode, len(unique)))
    return {"movie": dst.name, "frames": len(unique), "fps": 30, "simulation_dt": 1/30}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, default=Path("Binaries/Character-vk-release/CharacterSample.exe"))
    parser.add_argument("--renderer", default="vulkan", choices=("dx11", "vulkan"))
    parser.add_argument("--out-dir", type=Path, required=True)
    parser.add_argument("--width", type=int, default=1920)
    parser.add_argument("--height", type=int, default=1080)
    parser.add_argument("--movie", action="store_true")
    parser.add_argument("--frames-per-shot", type=int, default=150)
    parser.add_argument("--seas", nargs="+", choices=SEAS, default=SEAS)
    args = parser.parse_args()
    out = args.out_dir.resolve()
    out.mkdir(parents=True, exist_ok=True)
    tag = ("video-" if args.movie else "stills-") + args.seas[0]
    session = AuroraSession(args.exe, renderer=args.renderer, startup_timeout_s=120, log_dir=out / tag,
                            extra_args=["--demo", "ocean", "--width", str(args.width), "--height", str(args.height)])
    report = {"renderer": args.renderer, "width": args.width, "height": args.height}
    with session as c:
        c.pause()
        for name in args.seas:
            i = SEAS.index(name)
            report[name] = movie(c, out, i, args) if args.movie else stills(c, out, i)
            report[name]["ocean"] = c.render_stats(detail="full")["result"]["pipeline"]["ocean"]
            print(name, "done", flush=True)
        errors = c.logs(min_severity="error", limit=50)["result"]
        report["errors"] = errors["count"]
        if errors["count"]:
            raise RuntimeError(errors)
    report["exit_code"] = session.exit_code
    report["validation_error"] = "Validation Error" in "".join(session.read_output())
    (out / (tag + ".json")).write_text(json.dumps(report, indent=2), encoding="utf-8")
    if session.exit_code or report["validation_error"]:
        raise RuntimeError(tag)


if __name__ == "__main__":
    main()
