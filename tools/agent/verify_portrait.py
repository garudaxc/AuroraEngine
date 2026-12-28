"""Capture a local DigitalHuman studio through the real Vulkan Agent interface."""
from __future__ import annotations

import argparse
import json
import math
from pathlib import Path
from statistics import median
import time

from aurora_client import AuroraSession, compare_png


def summarize(series):
    if not series:
        return None
    values = sorted(series)
    return dict(n=len(values), median_ms=median(values), p95_ms=values[math.ceil(len(values)*.95)-1])


def verify(args):
    output = args.out_dir.resolve()
    output.mkdir(parents=True, exist_ok=True)
    profile = (args.profile or Path(__file__).resolve().parents[2] /
               "dev/data/sample/digitalhuman/girl/girl.json").resolve()
    studio = json.loads((profile.parent / json.loads(profile.read_text(encoding="utf-8"))["studio"])
                        .read_text(encoding="utf-8"))
    initial = studio.get("defaultShot", 1)
    targets = [initial] + [i for i in range(1, len(studio["shots"])+1) if i != initial]
    report = {"profile": profile.name, "resolution": [args.width, args.height],
              "warmup": args.warmup, "frames": args.frames, "shots": {}}

    def save(name, obj):
        (output / (name + ".json")).write_text(json.dumps(obj, indent=2, ensure_ascii=False), encoding="utf-8")

    extra = ["--width", str(args.width), "--height", str(args.height)]
    if args.profile:
        extra.extend(["--asset", str(profile)])
    if not args.check_focus:
        extra.append("--hide-ui")
    start = time.perf_counter()
    session = AuroraSession(args.exe, renderer="vulkan", headless=True, cwd=output, log_dir=output,
                            startup_timeout_s=180, extra_args=extra)
    with session as client:
        report["startup_seconds"] = time.perf_counter() - start
        client.pause()
        client.cvar_set("prof.Enabled", False)

        def select(index):
            client.scene_set("/PortraitSubject", components={"DigitalHumanMaterial": {"studio_shot": index}})

        def capture(name):
            client.render_refresh()
            path = output / (name + ".png")
            client.screenshot(path, include_ui=False)
            facts = client.render_stats(detail="full")["result"]
            save(name, facts)
            return facts

        def focus_state():
            client.render_refresh()
            node = client.scene_get_node("/PortraitSubject")["result"]
            mat = node["components"]["DigitalHumanMaterial"]
            image = client.render_stats(detail="full")["result"]["pipeline"]["image"]
            distance = (image["near_blur"][1] + image["far_blur"][0]) / 2
            if not math.isclose(distance, mat["focus_distance"], abs_tol=1e-4):
                raise RuntimeError(f"Displayed focus {mat['focus_distance']} differs from rendered plane {distance}")
            return dict(distance=distance, auto=mat["auto_focus"], tracking=mat["tracking"],
                        radius=image["blur_radius"], shot=mat["studio_shot"])

        def check_focus(index, name):
            original = focus_state()
            if not original["auto"] or original["tracking"] or original["shot"] != index:
                raise RuntimeError(f"Unexpected preset focus {original}")
            if index == initial:
                path = output / "studio.png"
                client.screenshot(path, include_ui=True)
                if compare_png(path, output / (name + ".png"))["mae"] == 0:
                    raise RuntimeError("Visible studio panel expected on startup")
            camera = "/PortraitCamera"
            subject = "/PortraitSubject"
            distance = studio["shots"][index-1]["distance"]
            client.scene_set(camera, components={"Camera": {"orbit_distance": distance * .9}})
            zoom = focus_state()
            if not zoom["tracking"] or abs(zoom["distance"] - original["distance"]) < .0001:
                raise RuntimeError(f"{name}: autofocus did not follow the camera {zoom}")
            client.screenshot(output / (name + "-tracking.png"), include_ui=True)
            result = dict(preset=original, zoom=zoom)
            if index == initial:
                def lens(**fields):
                    client.scene_set(subject, components={"DigitalHumanMaterial": fields})

                lens(auto_focus=False, focus_distance=original["distance"])
                client.scene_set(camera, components={"Camera": {"orbit_distance": distance * .8}})
                manual = focus_state()
                if manual["auto"] or manual["tracking"] or abs(manual["distance"] - original["distance"]) > 1e-4:
                    raise RuntimeError(f"Manual focus did not stay locked: {manual}")
                client.screenshot(output / "manual.png", include_ui=True)
                lens(auto_focus=True)
                follow = focus_state()
                lens(focus_offset=.02, blur_scale=.5)
                offset = focus_state()
                if (not follow["tracking"] or abs(follow["distance"] - zoom["distance"]) < .001
                        or abs(offset["distance"] - follow["distance"] - .02) > 1e-4
                        or abs(offset["radius"] - .5 * follow["radius"]) > 1e-4):
                    raise RuntimeError(f"Autofocus controls failed: {follow} {offset}")
                result.update(manual=manual, follow=follow, offset=offset)
                lens(focus_offset=0, blur_scale=1)
            select(index)
            restored = focus_state()
            if restored != original:
                raise RuntimeError(f"Focus did not reset after camera change: {restored}")
            return result

        for index in targets:
            select(index)
            name = "camera" + str(index)
            # Capture the first submitted view after a cut, before any settling frames.
            client.render_refresh()
            client.screenshot(output / (name + "-cut.png"), include_ui=False)
            client.step(args.warmup, 1/60)
            stats = capture(name)
            diff = compare_png(output / (name + "-cut.png"), output / (name + ".png"))
            if diff["mae"] > 0.05:
                raise RuntimeError(f"{name}: unstable first frame after cut {diff}")
            forward = stats["forward_plus"]
            expected = len(studio["lights"]) + len(studio["shots"][index-1]["lights"])
            if not forward["active"] or forward["fallback"] or forward["local_count"] != expected:
                raise RuntimeError(f"{name}: expected {expected} Forward+ lights, got {forward}")
            if forward["local_shadow_unsupported"]:
                raise RuntimeError(f"{name}: unallocated shadow tiles {forward}")
            expected_tiles = sum(light.get("shadow", False) for light in
                                 studio["lights"] + studio["shots"][index-1]["lights"])
            if forward["local_shadow_tiles"] != expected_tiles or forward["truncated_local"]:
                raise RuntimeError(f"{name}: lights or shadow maps lost {forward}")
            times, batch = [], []
            if args.frames:
                client.cvar_set("prof.Enabled", True)
                client.step(args.warmup, 1/60)
                batch = client.step(args.frames, 1/60, timings=True)["result"]["frame_timings"]
                if len(batch) != args.frames or any(row["frame_time_ms"] <= 0 for row in batch):
                    raise RuntimeError(f"{name}: invalid frame timing")
                save(name + "-frames", batch)
                for _ in range(args.frames):
                    client.render_refresh()
                    sample = client.render_stats(detail="full")["result"]["pipeline"]["gpu_timing"]
                    if sample and (not times or times[-1]["request_id"] != sample["request_id"]):
                        times.append(sample)
                save(name + "-timing", times)
                client.cvar_set("prof.Enabled", False)
            summary = {key: summarize([row[key] for row in times if key in row])
                       for key in ("gpu_ms", "clusters_gpu_ms", "shadows_gpu_ms")}
            summary["gpu_frame_ms"] = summarize([g["ms"] for row in batch for g in row["gpu_stages"]
                                                 if g["name"] == "Frame" and g["ms"] and g["ms"] > 0])
            summary["frame_time_ms"] = summarize([row["frame_time_ms"] for row in batch])
            report["shots"][index] = dict(name=studio["shots"][index-1]["name"],
                                          cut_mae=diff["mae"], textures=stats["texture_count"],
                                          texture_bytes=stats["texture_vram_bytes"],
                                          cluster_max=forward["max_cluster_lights"],
                                          lights=forward["local_count"], tiles=forward["local_shadow_tiles"],
                                          draw_calls=stats["draw_calls"], **summary)
            if args.check_focus:
                report["shots"][index]["focus"] = check_focus(index, name)
            print(index, report["shots"][index], flush=True)
            save("verification", report)

        select(initial)
        client.step(2, 1/60)
        capture("restored")
        report["cut_restore"] = compare_png(output / f"camera{initial}.png", output / "restored.png")
        visibility = client.render_visibility(detail="full")["result"]
        save("visibility", visibility)
        submitted = {d["path"] for d in visibility["nodes"] if d["draw_calls"]}
        for key, path in (("costume", "/PortraitSubject/Costume"), ("backdrop", "/Backdrop")):
            if studio.get(key) and path not in submitted:
                raise RuntimeError(f"{path} was not submitted in the default view")
        save("lights", client.render_lights(detail="full")["result"])
        if args.check_lamp:
            node = f"/Lights/Studio{args.check_lamp}"
            client.scene_set(node, active=False)
            client.step(2, 1/60)
            without = capture("lamp-off")
            client.scene_set(node, active=True)
            client.step(2, 1/60)
            capture("lamp-on")
            if without["forward_plus"]["local_count"] != report["shots"][initial]["lights"] - 1:
                raise RuntimeError(f"Switching {node} did not remove exactly one light")
            report["lamp_delta"] = compare_png(output / "lamp-off.png", output / "lamp-on.png")
            report["lamp_restore"] = compare_png(output / "restored.png", output / "lamp-on.png")
            if not report["lamp_delta"]["mae"]:
                raise RuntimeError(f"{node} did not affect the image")
        report["errors"] = client.logs(min_severity="error")["result"]
        session.stop(wait_s=40)
    report["exit"] = session.exit_code
    report["validation_errors"] = "Validation Error" in "".join(session.read_output())
    save("verification", report)
    if report["errors"]["count"] or report["exit"] or report["validation_errors"]:
        raise RuntimeError(f"See {output / 'verification.json'}")
    if report["cut_restore"]["mae"] > 0.05 or report.get("lamp_restore", {}).get("mae", 0) > 0.05:
        raise RuntimeError("Switching cameras or lamps changed the restored image")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("exe", "out-dir"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--profile", type=Path, help="Override the local default studio pack")
    parser.add_argument("--check-focus", action="store_true", help="Exercise camera tracking, UI and manual focus")
    parser.add_argument("--width", type=int, default=1920)
    parser.add_argument("--height", type=int, default=1080)
    parser.add_argument("--warmup", type=int, default=8)
    parser.add_argument("--frames", type=int, default=24)
    parser.add_argument("--check-lamp", type=int, default=0)
    args = parser.parse_args()
    if not (1 <= args.warmup <= 600 and 0 <= args.frames <= 600):
        parser.error("warmup must be 1..600 and frames 0..600")
    verify(args)


if __name__ == "__main__":
    main()
