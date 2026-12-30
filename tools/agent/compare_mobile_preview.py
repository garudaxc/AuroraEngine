"""Compare paired Vulkan frames from Android CharacterSample and PC Mobile Preview."""
from __future__ import annotations

import argparse
import math
from pathlib import Path

from aurora_client import AndroidAdbSession, compare_png
from verify_android_character import DeviceClient, PACKAGE, SOCKET
from verify_demo import DT, require
from verify_mobile_preview import SCENARIOS, capture_frame, check_startup, pc_session, run_cases


# Cover offline textures, CSM/atmosphere, compact lighting, planar mirrors,
# terrain, particle sprites and the reduced wave simulation.
REPRESENTATIVE = ("station", "outdoor-lighting", "night-lighting", "studio-reflections",
                  "terrain-valley", "particles", "ocean")
STEPS = 12


def capture(c, name, out, report):
    # Reset after pausing. Startup frames differ between Android and Windows.
    demo = c.request("demo.select", {"id": name})["result"]
    view = 2 if name in ("night-lighting", "station") else min(1, demo["views"])
    c.request("demo.view", {"index": view})
    if name == "particles":
        c.scene_invoke("/Particles", "ParticleSystem", "reset", {"seed": 42, "count": 200000})
    before = report["before"] = c.status()["result"]["simulation"]
    step = report["step"] = c.step(STEPS, DT)["result"]
    require(step["stepped_frames"] == STEPS and math.isclose(step["dt"], DT, rel_tol=1e-6), step)
    capture_frame(c, name, out, report)
    report["camera"] = c.camera_frustum(detail="full")["result"]
    demo = report["demo"] = c.request("demo.status")["result"]
    require(demo["id"] == name and demo["view"] == view, demo)
    after = report["after"] = c.status()["result"]["simulation"]
    require(before["mode"] == after["mode"] == "paused"
            and math.isclose(after["total_sim_time"] - before["total_sim_time"], STEPS * DT, abs_tol=1e-5)
            and before["frame_index"] + STEPS == step["simulation"]["frame_index"] == after["frame_index"],
            {"before": before, "step": step, "after": after})


def capture_android(serial, name, out, report):
    session = AndroidAdbSession(serial=serial, package=PACKAGE, socket_name=SOCKET, demo=name,
                                clear_logs=False, startup_timeout_s=150)
    with session:
        try:
            c = DeviceClient(session)
            try:
                c.pause()
                c.step(3, DT)
                check_startup(c, report, pc=False)
                capture(c, name, out, report)
            finally:
                report["errors"] = c.logs(since_seq=0, min_severity="error", limit=50)["result"]
            pid = session._run_adb("shell", "pidof", PACKAGE).stdout.strip()
            require(pid.isdigit(), "CharacterSample stopped")
            log = session._run_adb("logcat", "-d", "--pid", pid).stdout
            (out / "logcat.txt").write_text(log, encoding="utf-8")
            report["validation_error"] = "Validation Error" in log
            require(not report["validation_error"], f"Vulkan validation error. See {out}")
            require(not report["errors"]["count"], report["errors"])
        finally:
            session._run_adb("shell", "am", "force-stop", PACKAGE, check=False)


def compare_frames(android, pc, out, report):
    a, b = android["camera"]["view_projection"], pc["camera"]["view_projection"]
    require(len(a) == len(b) == 16, "Invalid view-projection matrices")
    report["max_camera_delta"] = max(abs(x - y) for x, y in zip(a, b))
    require(android["demo"]["view"] == pc["demo"]["view"]
            and android["camera"]["viewport"] == pc["camera"]["viewport"]
            and all(math.isclose(x, y, abs_tol=1e-4, rel_tol=1e-5) for x, y in zip(a, b)),
            f"Camera mismatch (maximum matrix delta {report['max_camera_delta']})")

    a, b = android["stats"], pc["stats"]
    report["pc_minus_android"] = {
        field: b[field] - a[field] for field in
        ("draw_calls", "triangles", "instanced_instances", "texture_count", "texture_vram_bytes")
    }
    # Draw counts and RGB values vary across GPUs. Report differences without
    # treating one device's rasterization or culling as a golden image.
    metrics = report["pixels"] = compare_png(out / "android/frame.png", out / "pc/frame.png")
    require((metrics["width"], metrics["height"]) == (android["host"]["width"], android["host"]["height"]),
            metrics)
    keys = ("lighting_path", "hdr", "fxaa", "rt_shadow", "rtao", "shadow_map", "gpu_culling", "hi_z")
    report["pipeline_differences"] = {
        key: {"android": a["pipeline"][key], "pc": b["pipeline"][key]}
        for key in keys if a["pipeline"][key] != b["pipeline"][key]
    }
    print("Pixels", metrics, "PC minus Android", report["pc_minus_android"], flush=True)
    require(not report["pipeline_differences"], f"Pipeline mismatch: {report['pipeline_differences']}")


def run_mobile_comparison(executable: Path, serial: str, out_dir: Path, scenario=None):
    def run_pair(executable, name, out, report):
        device = report["android"] = {}
        pc = report["pc"] = {}
        for platform in ("android", "pc"):
            (out / platform).mkdir(exist_ok=True)
        capture_android(serial, name, out / "android", device)
        size = (device["host"]["width"], device["host"]["height"])
        with pc_session(executable, name, out / "pc", pc, size) as c:
            capture(c, name, out / "pc", pc)
        compare_frames(device, pc, out, report)

    scenarios = SCENARIOS if scenario == "all" else ((scenario,) if scenario else REPRESENTATIVE)
    return run_cases(executable, out_dir, scenarios,
                     run_pair, serial=serial, steps=STEPS)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--character-sample", required=True, type=Path)
    parser.add_argument("--serial", required=True)
    parser.add_argument("--out-dir", required=True, type=Path)
    parser.add_argument("--scenario", choices=(*SCENARIOS, "all"), help="One demo or all mobile demos")
    args = parser.parse_args()
    run_mobile_comparison(args.character_sample, args.serial, args.out_dir, args.scenario)
