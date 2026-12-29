"""Record the same passing whitecap in two locked views of the ocean demo.

Steps are absolute indices at 30 Hz. A movie defaults to steps 180..479.
Use --movie --frames 250 270 300 330 --debug-stills to save the exact PNG
inputs for those movie frames and four extra diagnostic renders per step.
"""
from __future__ import annotations

import argparse
from contextlib import contextmanager
import hashlib
import json
import math
import os
from pathlib import Path
import subprocess
import tempfile

from aurora_client import AuroraSession


SEAS = ("breeze", "swell", "crossing", "storm")
VIEWS = {
    "near": ([11, -95, 5.4], [20, -98, 1.5]),
    "aerial": ([20, -98, 40], [20, -97.9, 0]),
}
PASSES = (("height", 1, 0), ("slope", 2, 0), ("foam", 3, 0), ("clean", 0, 4))
FPS = 30
DT = 1 / FPS
SEED = 431
FOV = 55


def digest(path):
    h = hashlib.sha256()
    with path.open("rb") as src:
        for block in iter(lambda: src.read(1024 * 1024), b""):
            h.update(block)
    return h.hexdigest()


def check(condition, error):
    if not condition:
        raise RuntimeError(error)


def advance(c, count):
    while count:
        batch = min(600, count)
        result = c.step(batch, DT)["result"]
        check(result["stepped_frames"] == batch and abs(result["dt"] - DT) < 1e-7, result)
        count -= batch


def scene_state(c, args, scene, preset, eye, target):
    camera = c.scene_get_node("/MainCamera")["result"]
    cam = camera["components"]["Camera"]
    projected = c.camera_project([target])["result"]["items"][0]
    check(math.dist(camera["world_position"], eye) < 1e-3 and cam["fov_deg"] == FOV, camera)
    check(projected["in_frustum"] and
          math.dist(projected["pixel"], [args.width / 2, args.height / 2]) < 1.0, projected)
    ocean = c.scene_get_node("/Ocean")["result"]["components"]["Ocean"]
    sun = c.scene_get_node("/SunLight")["result"]["components"]["Light"]
    post = c.scene_get_node("/PostProcess")["result"]["components"]["PostProcess"]
    reference = scene["Light"]
    d = reference["direction_to_light"]
    check(ocean["seed"] == SEED and ocean["preset"] == preset, ocean)
    check(math.dist(sun["direction_to_light"], [x / math.hypot(*d) for x in d]) < 1e-4 and
          abs(sun["intensity"] - reference["intensity"]) < 1e-4, sun)
    check(abs(post["exposure_ev"] - scene["PostProcess"]["exposure_ev"]) < 1e-5, post)
    return dict(eye=camera["world_position"], look_at=target, projected=projected["pixel"],
                fov_deg=cam["fov_deg"], ocean=ocean, sun=sun, exposure_ev=post["exposure_ev"])


def capture(c, args, path, preset, step, debug=0, probe=0):
    # The host renders for capture at the current simulation time. Checking
    # stats after that render avoids reading the preceding sim.step snapshot.
    shot = c.screenshot(path, include_ui=False)["result"]
    check((shot["width"], shot["height"], shot["include_ui"]) ==
          (args.width, args.height, False), shot)
    stats = c.render_stats(detail="full")["result"]
    sea = stats["pipeline"]["ocean"]
    check(sea["active"] and sea["detail_loaded"] and sea["waves"]["active"] and
          sea["preset"] == preset and sea["debug"] == debug and sea["probe"] == probe and
          abs(sea["time_s"] - step * DT) < 1e-5, (step, sea))
    data = path.read_bytes()
    info = dict(step=step, time_s=sea["time_s"], render_serial=stats["render_serial"],
                sha256=hashlib.sha256(data).hexdigest(), debug=debug, probe=probe)
    return data, info, sea


@contextmanager
def movie_pipe(path):
    if path is None:
        yield None
        return
    cmd = ["ffmpeg", "-loglevel", "error", "-y", "-f", "image2pipe", "-framerate", str(FPS),
           "-vcodec", "png", "-i", "pipe:0", "-an", "-c:v", "libx264", "-crf", "16",
           "-preset", "veryfast", "-pix_fmt", "yuv420p", "-movflags", "+faststart", str(path)]
    with subprocess.Popen(cmd, stdin=subprocess.PIPE) as encoder:
        try:
            yield encoder.stdin
        finally:
            encoder.stdin.close()
        check(encoder.wait() == 0, f"Failed encoding {path}")


def record(c, args, scene, sea, view):
    tag = f"{sea}-{view}"
    eye, target = VIEWS[view]
    preset = SEAS.index(sea)
    out = args.out_dir
    c.request("demo.select", {"id": "ocean"})
    c.scene_set("/Ocean", components={"Ocean": {"seed": SEED, "preset": preset}})
    c.scene_set("/MainCamera", transform={"space": "world", "position": eye, "look_at": target},
                components={"Camera": {"rig_mode": "free", "fov_deg": FOV}})
    advance(c, args.start_frame)
    c.render_refresh()
    state = scene_state(c, args, scene, preset, eye, target)
    report = dict(sea=sea, view=view, scene=state, frames=[], stills={})
    current = args.start_frame
    steps = range(current, current + args.frame_count) if args.movie else args.frames
    print(tag, "ready at", current, flush=True)
    with tempfile.TemporaryDirectory(dir=out, prefix=tag + "-") as tmp:
        movie = Path(tmp) / (tag + ".mp4") if args.movie else None
        scratch = Path(tmp) / "frame.png"
        with movie_pipe(movie) as pipe:
            for step in steps:
                advance(c, step - current)
                current = step
                save = step in args.frames
                path = out / f"{tag}-{step}.png" if save else scratch
                data, info, ocean = capture(c, args, path, preset, step)
                if pipe:
                    pipe.write(data)
                if save:
                    info["file"] = path.name
                    report["stills"][path.name] = info["sha256"]
                report["frames"].append(info)
                if len(report["frames"]) == 1:
                    report["first_ocean"] = ocean
                if args.debug_stills and save:
                    info["diagnostics"] = {}
                    try:
                        for name, debug, probe in PASSES:
                            c.cvar_set("r.Ocean.Debug", debug)
                            c.cvar_set("r.Ocean.Probe", probe)
                            diag = out / f"{tag}-{step}-{name}.png"
                            _, extra, _ = capture(c, args, diag, preset, step, debug, probe)
                            info["diagnostics"][name] = dict(extra, file=diag.name)
                            report["stills"][diag.name] = extra["sha256"]
                    finally:
                        c.cvar_set("r.Ocean.Debug", 0)
                        c.cvar_set("r.Ocean.Probe", 0)
                if save or len(report["frames"]) % 50 == 0:
                    print(tag, "step", step, flush=True)
        report["last_ocean"] = ocean
        check(scene_state(c, args, scene, preset, eye, target) == state,
              f"{tag} changed camera, sea or lighting during capture")
        if movie:
            unique = len({frame["sha256"] for frame in report["frames"]})
            check(unique == args.frame_count, f"{tag} only {unique} distinct frames")
            dst = out / movie.name
            movie.replace(dst)
            report["movie"] = dict(file=dst.name, frames=unique, fps=FPS, sha256=digest(dst))
    return report


def parse_args():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, default=Path("Binaries/Character-vk-release/CharacterSample.exe"))
    parser.add_argument("--renderer", choices=("vulkan", "dx11"), default="vulkan")
    parser.add_argument("--out-dir", type=Path, required=True)
    parser.add_argument("--seas", nargs="+", choices=SEAS, default=SEAS)
    parser.add_argument("--views", nargs="+", choices=VIEWS, default=tuple(VIEWS))
    parser.add_argument("--width", type=int, default=1600)
    parser.add_argument("--height", type=int, default=900)
    parser.add_argument("--movie", action="store_true")
    parser.add_argument("--start-frame", type=int, default=180)
    parser.add_argument("--frame-count", type=int, default=300)
    parser.add_argument("--frames", nargs="+", type=int, help="Absolute simulation steps to save as PNG")
    parser.add_argument("--debug-stills", action="store_true")
    args = parser.parse_args()
    if not args.frames:
        args.frames = [] if args.movie and not args.debug_stills else [250, 270, 300, 330]
    args.frames = sorted(set(args.frames))
    if args.start_frame < 0 or args.frame_count < 1 or min(args.width, args.height) < 1:
        parser.error("Invalid start, frame count or dimensions")
    if args.movie and (args.width % 2 or args.height % 2):
        parser.error("Movie dimensions must be even")
    if args.frames and (args.frames[0] < args.start_frame or
                        (args.movie and args.frames[-1] >= args.start_frame + args.frame_count)):
        parser.error("Still steps must follow warmup and fall within the requested movie")
    return args


def main():
    args = parse_args()
    args.exe = args.exe.resolve()
    args.out_dir = args.out_dir.resolve()
    args.out_dir.mkdir(parents=True, exist_ok=True)
    demos = args.exe.parent / "assets" / "demos"
    recipe = demos / "ocean.json"
    scene = json.loads(recipe.read_text(encoding="utf-8-sig"))
    sources = [args.exe, recipe, demos / "ocean-detail.ktx2", *sorted(args.exe.parent.glob("*.shaderpack"))]
    mode = "movie" if args.movie else "stills"
    tag = f"{mode}-{args.seas[0]}-{args.views[0]}"
    session = AuroraSession(args.exe, renderer=args.renderer, startup_timeout_s=120,
                            log_dir=args.out_dir / tag,
                            extra_args=["--demo", "ocean", "--width", str(args.width), "--height", str(args.height)])
    report = dict(renderer=args.renderer, width=args.width, height=args.height, dt=DT,
                  start_frame=args.start_frame, inputs={p.name: digest(p) for p in sources}, shots=[])
    if args.renderer == "vulkan":
        os.environ["GA_TEST_VK_VALIDATION"] = "1"
    with session as c:
        c.pause()
        c.cvar_set("r.Ocean.Debug", 0)
        c.cvar_set("r.Ocean.Probe", 0)
        for sea in args.seas:
            for view in args.views:
                shot = record(c, args, scene, sea, view)
                report["shots"].append(shot)
                print(sea, view, "done", flush=True)
        report["errors"] = c.logs(min_severity="error", limit=50)["result"]["count"]
    report["exit_code"] = session.exit_code
    report["validation_error"] = "Validation Error" in "".join(session.read_output())
    output = args.out_dir / (tag + ".json")
    output.write_text(json.dumps(report, indent=2), encoding="utf-8")
    check(not report["errors"] and not report["exit_code"] and not report["validation_error"], str(output))


if __name__ == "__main__":
    main()
