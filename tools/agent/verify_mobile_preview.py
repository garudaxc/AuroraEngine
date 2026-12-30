"""Exercise the Android CharacterSample renderer on a Vulkan PC publication."""
from __future__ import annotations

import argparse
import json
import os
import traceback
from contextlib import contextmanager
from pathlib import Path

from aurora_client import AuroraSession
from verify_android_character import _run_case, mobile_settings
from verify_demo import DEMO_MODES, DT, require, wait_materials


SCENARIOS = tuple(name for name in DEMO_MODES if name != "vfx")
PREVIEW_SIZE = (2280, 1080)
ARCHIVE_SCENES = ("station", "depot", "outdoor-lighting")


def check_profile(profile, settings, *, pc):
    require(profile["profile"] == "mobile" and profile["renderer"] == "vulkan"
            and profile["config"] == "mobile.cfg" and profile["surface_mode"] == "archive"
            and profile["mobile_reflections"] and not profile["ray_tracing"], profile)
    # The C++ command only includes ConfigFile-sourced values under configured.
    # Comparing actual values alone would also accept defaults or later overrides.
    expected = {key: value["value"] for key, value in settings.items()}
    require(expected and profile["configured"] == expected, {"expected": expected, "profile": profile})
    if pc:
        require(profile["applied"] == len(expected) and profile["skipped"] == 0
                and profile["verified_files"] > 0 and profile["content_id"] and profile["asset_id"]
                and profile["shader_id"] and profile["shader_source_id"], profile)


def check_startup(c, report, *, pc, size=None):
    status = c.status()["result"]
    host = report["host"] = status["host"]
    require(status["simulation"]["mode"] == "paused", status)
    require(host["renderer"] == "vulkan" and host["platform"] == ("windows" if pc else "android"), host)
    require(host["width"] > 0 and host["height"] > 0, host)
    if size:
        require((host["width"], host["height"]) == size, host)
    if pc:
        report["validation_layer"] = c.cvar_describe("r.Vulkan.ValidationLayer")["result"]["value"]
        require(report["validation_layer"], "Vulkan validation layer is disabled")
        warnings = c.logs(min_severity="warning", limit=500, detail="full")["result"]
        messages = json.dumps(warnings)
        require("VK_LAYER_KHRONOS_validation is unavailable" not in messages
                and "Failed to create Vulkan debug utils messenger" not in messages, warnings)
    profile = report["profile"] = c.request("render.profile")["result"]
    settings = report["settings"] = mobile_settings(c)
    check_profile(profile, settings, pc=pc)
    caps = report["capabilities"] = c.render_capabilities()["result"]
    require(caps["render_profile"] == "mobile" and caps["mobile_reflections"] and caps["compute"]
            and (not pc or not caps["texture_compression_bc"]) and not caps["ray_tracing_supported"]
            and not caps["procedural_textures"], caps)


def check_frame(stats, name, size):
    pipeline = stats["pipeline"]
    require(not stats["stale"] and pipeline["render_profile"] == "mobile"
            and pipeline["mobile_reflections"] and not pipeline["supported"]["ray_tracing"]
            and not pipeline["rt_shadow"] and not pipeline["rtao"]
            and pipeline["viewport"][2:] == list(size), pipeline)
    surfaces = stats["procedural_surfaces"]
    require(not surfaces.get("total_dispatches") and not surfaces.get("archive_misses")
            and not surfaces.get("disk_hits"), surfaces)
    if name in ARCHIVE_SCENES:
        require(surfaces["library_enabled"] and not surfaces["cache_enabled"]
                and surfaces["prebaked_hits"] > 0 and surfaces["uploaded_bytes"] > 0, surfaces)
    if name in ("outdoor-lighting", "night-lighting", "projectors"):
        fp = pipeline["forward_plus"]
        require(fp["active"] and fp["max_lights_per_tile"] == 4 and fp["mask_words"] == 2
                and fp["local_capacity"] == 128 and not fp["truncated_local"], fp)
        if name == "night-lighting":
            require(fp["local_count"] == 128 and fp["pretransformed"] and fp["reused"], fp)
        if name == "outdoor-lighting":
            csm = pipeline["csm"]
            require(csm["active"] and csm["count"] == 2 and csm["max_size"] == 1024
                    and csm["pcf_samples"] == 4, csm)
    if name == "studio-reflections":
        reflections = pipeline["reflections"]
        require(reflections["planar"] and not reflections["ssr"], reflections)
    if name == "ocean":
        ocean = pipeline["ocean"]
        require(ocean["performance"] and ocean["waves"]["bands"] == 2, ocean)


def capture_frame(c, name, out, report):
    size = (report["host"]["width"], report["host"]["height"])
    if name == "terrain-valley":
        c.terrain_flush()
    if name in ARCHIVE_SCENES:
        report["target_slots"] = wait_materials(c)
    # Draw at a fixed simulation time, including an unchanged second frame to
    # exercise the cached cluster build on a static night-lighting camera.
    c.render_refresh()
    path = out / "frame.png"
    info = report["readback"] = c.screenshot(path, include_ui=False)["result"]
    pixels = info["stats"]
    require(path.is_file() and not info["include_ui"] and (info["width"], info["height"]) == size
            and pixels["non_black_ratio"] > .005 and pixels["luma_stddev"] > 5, info)
    stats = report["stats"] = c.render_stats(detail="full")["result"]
    check_frame(stats, name, size)


@contextmanager
def pc_session(executable, name, out, report, size):
    previous = os.environ.get("GA_TEST_VK_VALIDATION")
    os.environ["GA_TEST_VK_VALIDATION"] = "1"
    try:
        # Preserve GaEngine.log with the other diagnostics. In particular, a
        # Windows log reader holding the file open must not mask the case result.
        runtime = out / "runtime"
        runtime.mkdir(exist_ok=True)
        session = AuroraSession(executable, renderer="vulkan", agent_mode="dev", headless=True,
                                extra_args=["--render-profile", "mobile", "--demo", name,
                                            "--width", str(size[0]), "--height", str(size[1])],
                                cwd=runtime, log_dir=out, startup_timeout_s=120)
        try:
            c = session.start()
            try:
                c.pause()
                c.step(3, DT)
                check_startup(c, report, pc=True, size=size)
                yield c
            finally:
                report["errors"] = c.logs(since_seq=0, min_severity="error", limit=50)["result"]
        finally:
            # Vulkan validation may take longer than the SDK's five-second
            # default to retire all resources on a busy build machine.
            report["exit_code"] = session.stop(wait_s=45.0)
            stdout, stderr = session.read_output()
            report["validation_error"] = "Validation Error" in stdout + stderr
        require(not report["errors"]["count"], report["errors"])
        require(session.exit_code == 0, f"Unexpected exit {session.exit_code}")
        require(not report["validation_error"], f"Vulkan validation error. See {out}")
    finally:
        if previous is None:
            os.environ.pop("GA_TEST_VK_VALIDATION", None)
        else:
            os.environ["GA_TEST_VK_VALIDATION"] = previous


def run_cases(executable, out_dir, scenarios, run_case, **metadata):
    executable, out_dir = Path(executable).resolve(), Path(out_dir).resolve()
    if not executable.is_file():
        raise ValueError(f"Missing CharacterSample executable: {executable}")
    report = dict(renderer="vulkan", profile="mobile", executable=str(executable),
                  dt=DT, cases={}, passed=False, **metadata)
    failures = []

    def save(directory, data):
        (directory / "report.json").write_text(json.dumps(data, indent=2, ensure_ascii=False), encoding="utf-8")

    for name in scenarios:
        if name not in SCENARIOS:
            raise ValueError(f"Unknown mobile demo: {name}")
        out = out_dir / name
        out.mkdir(parents=True, exist_ok=True)
        case = report["cases"][name] = dict(scenario=name, passed=False)
        print(f"Mobile Preview {name}", flush=True)
        try:
            run_case(executable, name, out, case)
            case.update(status="passed", passed=True)
        except Exception as exc:
            case.update(status="failed", error=f"{type(exc).__name__}: {exc}", failure=traceback.format_exc())
            failures.append(name)
        save(out, case)
        save(out_dir, report)
        print(name, case["status"], case.get("error", "")[:500], flush=True)
    report["passed"] = not failures
    save(out_dir, report)
    require(not failures, f"Mobile Preview failures {failures}. See {out_dir}")
    return report


def verify_case(executable, name, out, report):
    with pc_session(executable, name, out, report, PREVIEW_SIZE) as c:
        _run_case(c, name, out, report, android_inputs=False)
        capture_frame(c, name, out, report)


def run_mobile_preview_suite(executable: Path, out_dir: Path, scenario=None):
    return run_cases(executable, out_dir, (scenario,) if scenario else SCENARIOS, verify_case)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--character-sample", required=True, type=Path)
    parser.add_argument("--out-dir", required=True, type=Path)
    parser.add_argument("--scenario", choices=SCENARIOS)
    args = parser.parse_args()
    run_mobile_preview_suite(args.character_sample, args.out_dir, args.scenario)
