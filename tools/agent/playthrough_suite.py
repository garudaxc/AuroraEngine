"""End-to-end automated playthrough suite for Phase 1 dual pilots (FBXViewer + CharacterSample)."""

from __future__ import annotations

import json
import math
from pathlib import Path
from typing import Dict, Optional

from aurora_client import (
    AndroidAdbSession,
    AuroraAgentError,
    AuroraSession,
    HarmonyHdcSession,
    compare_png,
)


def _assert(cond: bool, message: str) -> None:
    if not cond:
        raise AssertionError(message)


def run_fbxviewer_playthrough(viewer: Path, model: Path, renderer: str, out_dir: Path) -> Dict[str, object]:
    model = model.resolve()
    out_dir = out_dir.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    png_material = out_dir / f"fbx_{renderer}_material.png"
    png_top_wire = out_dir / f"fbx_{renderer}_top_wire.png"

    print(f"[playthrough:fbxviewer] renderer={renderer} viewer={viewer}")
    session = AuroraSession(viewer, renderer=renderer, headless=True, agent_mode="dev")
    with session as client:
        nodes = {n["path"] for n in client.inspect_list()["result"]["nodes"]}
        for required in ("engine", "simulation", "fbxviewer"):
            _assert(required in nodes, f"missing inspect node '{required}': {nodes}")

        client.pause()
        client.request("fbxviewer.open_model", {"path": str(model)})
        client.step(frames=2, dt=1.0 / 60.0)

        shot_a = client.screenshot(png_material, include_ui=False)
        _assert(shot_a["result"]["stats"]["non_black_ratio"] > 0.01, "fbx material screenshot blank")

        client.checkpoint_save("mat")

        # Toggle wireframe via real KeyEventListener path (Tab KeyUp triggers ToggleWireframe).
        client.key_tap("Tab")
        client.step(frames=3, dt=1.0 / 60.0)
        wf_state = client.inspect_get("fbxviewer.wireframe")["result"]["value"]
        _assert(wf_state == "only", f"expected Tab key_tap to toggle wireframe to 'only', got {wf_state}")

        client.request("fbxviewer.align_view", {"axis": "top"})
        client.step(frames=2, dt=1.0 / 60.0)
        shot_b = client.screenshot(png_top_wire, include_ui=False)
        _assert(shot_b["result"]["stats"]["non_black_ratio"] > 0.01, "fbx top wireframe screenshot blank")

        diff = compare_png(png_material, png_top_wire)
        _assert(diff["mae"] > 1.0, f"expected material vs top-wireframe diff > 1.0, got {diff}")

        # Restore checkpoint and verify wireframe reverted.
        restored = client.checkpoint_restore("mat")
        _assert("fbxviewer" in restored["result"]["restored_domains"], "fbxviewer domain not restored")
        client.step(frames=2, dt=1.0 / 60.0)
        wf_after = client.inspect_get("fbxviewer.wireframe")["result"]["value"]
        _assert(wf_after == "off", f"expected wireframe restored to 'off', got {wf_after}")

        errs = client.logs(since_seq=0, min_severity="error", limit=50)
        _assert(errs["result"]["count"] == 0, f"FBXViewer error logs: {errs['result']['entries']}")

    _assert(session.exit_code == 0, f"FBXViewer exited with {session.exit_code}")
    stdout, stderr = session.read_output()
    if renderer == "vulkan":
        _assert("Validation Error" not in (stdout + stderr), f"Vulkan validation error:\n{stdout}\n{stderr}")

    print(
        f"[playthrough:fbxviewer] PASSED ({renderer}): diff_mae={diff['mae']:.2f} "
        f"changed_ratio={diff['changed_ratio']:.3f}"
    )
    return {"diff": diff, "material_png": str(png_material), "wire_png": str(png_top_wire)}


def run_character_playthrough(character_exe: Path, renderer: str, out_dir: Path) -> Dict[str, object]:
    out_dir = out_dir.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    png_walk = out_dir / f"char_{renderer}_walk.png"
    png_jump = out_dir / f"char_{renderer}_jump.png"

    print(f"[playthrough:character] renderer={renderer} exe={character_exe}")
    session = AuroraSession(character_exe, renderer=renderer, headless=True, agent_mode="dev")
    with session as client:
        nodes = {n["path"] for n in client.inspect_list()["result"]["nodes"]}
        for required in ("engine", "simulation", "character"):
            _assert(required in nodes, f"missing inspect node '{required}': {nodes}")

        client.pause()
        client.cvar_set("prof.Enabled", True)
        client.step(frames=5, dt=1.0 / 60.0)

        client.checkpoint_save("start")
        start_state = client.inspect_get("character")["result"]["value"]
        pos0 = start_state["position"]
        cam0_yaw = start_state["camera"]["yaw"]

        # Record real injected inputs while holding W to walk forward (36 steps covers down@0 and up@35).
        client.input_record_start()
        client.key_hold("W", frames=35)
        client.step(frames=36, dt=1.0 / 60.0)
        recorded = client.input_record_stop()["result"]
        _assert(recorded["count"] >= 2, f"expected recorded key events >= 2, got {recorded['count']}")

        walk_state = client.inspect_get("character")["result"]["value"]
        pos_walk = walk_state["position"]
        walk_dist = math.hypot(pos_walk[0] - pos0[0], pos_walk[1] - pos0[1])
        _assert(walk_dist > 0.5, f"expected walk displacement > 0.5m, got {walk_dist:.3f}m ({pos0} -> {pos_walk})")
        _assert(walk_state["locomotion_state"] in ("Walk", "Run"),
                f"expected Walk/Run state, got {walk_state['locomotion_state']}")

        shot_walk = client.screenshot(png_walk, include_ui=False)
        _assert(shot_walk["result"]["stats"]["non_black_ratio"] > 0.05, "character walk screenshot blank")

        # Right-drag camera at viewport center (avoids HUD & relative mouse lock).
        client.mouse_drag("right", [640, 360], [780, 360], frames=8)
        client.step(frames=10, dt=1.0 / 60.0)
        cam_yaw_after = client.inspect_get("character.camera.yaw")["result"]["value"]
        _assert(abs(cam_yaw_after - cam0_yaw) > 0.05,
                f"expected camera yaw delta > 0.05rad, got {cam0_yaw:.3f} -> {cam_yaw_after:.3f}")

        # Wait for previous movement key release, then jump and wait_until airborne.
        client.key_tap("Space")
        waited = client.wait_until("character.grounded", "eq", False, max_frames=20, dt=1.0 / 60.0)["result"]
        _assert(waited["matched"] is True, f"wait_until airborne failed: {waited}")

        client.step(frames=6, dt=1.0 / 60.0)
        jump_state = client.inspect_get("character")["result"]["value"]
        _assert(jump_state["position"][2] > 0.1, f"expected jump height z > 0.1m, got {jump_state['position']}")

        shot_jump = client.screenshot(png_jump, include_ui=False)
        _assert(shot_jump["result"]["stats"]["non_black_ratio"] > 0.05, "character jump screenshot blank")
        diff = compare_png(png_walk, png_jump)
        _assert(diff["mae"] > 0.5, f"expected walk vs jump screenshot diff > 0.5, got {diff}")

        # Restore checkpoint and verify character returns to origin and grounded state.
        restored = client.checkpoint_restore("start")
        _assert("character" in restored["result"]["restored_domains"], "character domain not restored")
        client.step(frames=2, dt=1.0 / 60.0)
        back_state = client.inspect_get("character")["result"]["value"]
        pos_back = back_state["position"]
        restore_err = math.hypot(pos_back[0] - pos0[0], pos_back[1] - pos0[1])
        _assert(restore_err < 0.05 and back_state["grounded"] is True,
                f"checkpoint restore mismatch: pos0={pos0}, back={pos_back}, grounded={back_state['grounded']}")

        # Replay recorded W-hold input and verify character moves again.
        client.input_replay(recorded["events"])
        client.step(frames=36, dt=1.0 / 60.0)
        replay_pos = client.inspect_get("character.position")["result"]["value"]
        replay_dist = math.hypot(replay_pos[0] - pos0[0], replay_pos[1] - pos0[1])
        _assert(replay_dist > 0.5, f"expected replay displacement > 0.5m, got {replay_dist:.3f}m")

        errs = client.logs(since_seq=0, min_severity="error", limit=50)
        _assert(errs["result"]["count"] == 0, f"CharacterSample error logs: {errs['result']['entries']}")

    _assert(session.exit_code == 0, f"CharacterSample exited with {session.exit_code}")
    stdout, stderr = session.read_output()
    if renderer == "vulkan":
        _assert("Validation Error" not in (stdout + stderr), f"Vulkan validation error:\n{stdout}\n{stderr}")

    print(
        f"[playthrough:character] PASSED ({renderer}): walk={walk_dist:.2f}m "
        f"yaw_delta={abs(cam_yaw_after - cam0_yaw):.2f}rad "
        f"jump_z={jump_state['position'][2]:.2f}m replay={replay_dist:.2f}m diff_mae={diff['mae']:.2f}"
    )
    return {
        "walk_dist": walk_dist,
        "jump_z": jump_state["position"][2],
        "replay_dist": replay_dist,
        "diff": diff,
    }


def run_rhi_diagnostics_suite(fbx_viewer: Path, model: Path, renderer: str, out_dir: Path) -> Dict[str, object]:
    model = model.resolve()
    out_dir = out_dir.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    target_png = out_dir / f"rhi_{renderer}_hdr_opaque.png"

    print(f"[rhi:diagnostics] renderer={renderer} viewer={fbx_viewer}")
    session = AuroraSession(fbx_viewer, renderer=renderer, headless=True, agent_mode="dev")
    with session as client:
        client.pause()
        client.request("fbxviewer.open_model", {"path": str(model)})
        client.step(frames=2, dt=1.0 / 60.0)

        frame_sum = client.rhi_capture_frame(detail="summary")
        _assert(frame_sum["ok"] is True, "rhi.capture_frame summary failed")
        _assert(frame_sum["truncated"] is True, "expected summary capture to omit works/resources")
        passes = frame_sum["result"]["passes"]
        pass_names = [p["name"] for p in passes]
        for required in ("HdrOpaque", "ToneMap"):
            _assert(required in pass_names, f"missing pass '{required}' in {pass_names}")
        _assert(frame_sum["result"]["total_draws"] > 0, f"expected total_draws > 0, got {frame_sum['result']}")

        work0 = client.rhi_inspect_work(0)
        _assert(work0["ok"] is True and work0["result"]["work_index"] == 0, f"rhi.inspect_work(0) failed: {work0}")

        hdr_pass = next(p for p in passes if p["name"] == "HdrOpaque")
        hdr_index = hdr_pass["pass_index"]
        dumped = client.rhi_dump_pass_target(hdr_index, target_png, attachment="color")
        _assert(dumped["ok"] is True and target_png.is_file() and target_png.stat().st_size > 0,
                f"rhi.dump_pass_target failed: {dumped}")
        _assert(dumped["result"]["stats"]["non_black_ratio"] > 0.05,
                f"HdrOpaque target appears blank: {dumped['result']['stats']}")

        picked = client.rhi_pick_pixel(hdr_index, hdr_pass["color_width"] // 2, hdr_pass["color_height"] // 2,
                                       attachment="color")
        _assert(picked["ok"] is True and len(picked["result"]["rgba"]) == 4, f"rhi.pick_pixel failed: {picked}")
        for v in picked["result"]["rgba"]:
            _assert(math.isfinite(float(v)), f"non-finite pixel value in {picked['result']['rgba']}")

        errs = client.logs(since_seq=0, min_severity="error", limit=50)
        _assert(errs["result"]["count"] == 0, f"RHI diagnostics error logs: {errs['result']['entries']}")

    _assert(session.exit_code == 0, f"FBXViewer exited with {session.exit_code}")
    stdout, stderr = session.read_output()
    if renderer == "vulkan":
        _assert("Validation Error" not in (stdout + stderr), f"Vulkan validation error:\n{stdout}\n{stderr}")

    print(
        f"[rhi:diagnostics] PASSED ({renderer}): passes={len(passes)} "
        f"draws={frame_sum['result']['total_draws']} "
        f"hdr_format={dumped['result']['format']} "
        f"center_rgba={[round(float(x), 3) for x in picked['result']['rgba']]}"
    )
    return {"pass_names": pass_names, "total_draws": frame_sum["result"]["total_draws"], "dumped_png": str(target_png)}


def run_cross_backend_diff_suite(fbx_vk: Path, fbx_dx11: Path, model: Path, out_dir: Path) -> Dict[str, object]:
    model = model.resolve()
    out_dir = out_dir.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    png_vk = out_dir / "cross_vk.png"
    png_dx11 = out_dir / "cross_dx11.png"

    print(f"[cross-backend] model={model}")
    results: Dict[str, Dict[str, object]] = {}
    for renderer, exe, png_path in (("vulkan", fbx_vk, png_vk), ("dx11", fbx_dx11, png_dx11)):
        session = AuroraSession(exe, renderer=renderer, headless=True, agent_mode="dev")
        with session as client:
            client.pause()
            client.request("fbxviewer.open_model", {"path": str(model)})
            client.step(frames=2, dt=1.0 / 60.0)
            rhi = client.rhi_capture_frame(detail="summary")["result"]
            shot = client.screenshot(png_path, include_ui=False)["result"]
            errs = client.logs(since_seq=0, min_severity="error", limit=50)
            _assert(errs["result"]["count"] == 0, f"{renderer} error logs: {errs['result']['entries']}")
            results[renderer] = {
                "passes": [p["name"] for p in rhi["passes"]],
                "total_draws": rhi["total_draws"],
                "stats": shot["stats"],
            }
        _assert(session.exit_code == 0, f"{renderer} exited with {session.exit_code}")

    for required in ("HdrOpaque", "ToneMap"):
        _assert(required in results["vulkan"]["passes"], f"vulkan missing {required}")
        _assert(required in results["dx11"]["passes"], f"dx11 missing {required}")

    diff = compare_png(png_vk, png_dx11)
    _assert(diff["mae"] < 15.0 and diff["psnr"] > 20.0, f"cross-backend pixel divergence too large: {diff}")
    print(
        f"[cross-backend] PASSED: vk_draws={results['vulkan']['total_draws']} "
        f"dx11_draws={results['dx11']['total_draws']} "
        f"mae={diff['mae']:.3f} psnr={diff['psnr']:.2f}dB"
    )
    return {"diff": diff, "vulkan": results["vulkan"], "dx11": results["dx11"]}


def run_particle_playthrough(particle_exe: Path, renderer: str, out_dir: Path) -> Dict[str, object]:
    out_dir = out_dir.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    png_a = out_dir / f"particles_{renderer}_a.png"
    png_b = out_dir / f"particles_{renderer}_b.png"

    print(f"[playthrough:particles] renderer={renderer} exe={particle_exe}")
    session = AuroraSession(
        particle_exe,
        renderer=renderer,
        headless=True,
        agent_mode="dev",
        extra_args=["--count", "200000", "--seed", "42", "--width", "1280", "--height", "720"],
    )
    with session as client:
        nodes = {n["path"] for n in client.inspect_list()["result"]["nodes"]}
        _assert("particles" in nodes, f"missing inspect node 'particles': {nodes}")

        client.pause()
        client.request("particles.reset", {"seed": 42})
        client.step(frames=10, dt=1.0 / 60.0)
        shot_a = client.screenshot(png_a, include_ui=False)
        stats_a = shot_a["result"]["stats"]
        _assert(stats_a["non_black_ratio"] > 0.005 and stats_a["luma_stddev"] > 5.0,
                f"particle screenshot A blank: {stats_a}")

        # Verify ParticleCompute dispatch via RHI frame capture.
        rhi_full = client.rhi_capture_frame(detail="full")["result"]
        compute_works = [w for w in rhi_full.get("works", []) if w["type"] == "compute"]
        _assert(any(w["debug_name"] == "ParticleCompute" for w in compute_works),
                f"expected ParticleCompute dispatch in {compute_works}")

        # Reset with identical seed and step identical frame count for determinism check.
        client.request("particles.reset", {"seed": 42})
        client.step(frames=10, dt=1.0 / 60.0)
        shot_b = client.screenshot(png_b, include_ui=False)
        stats_b = shot_b["result"]["stats"]
        _assert(stats_b["non_black_ratio"] > 0.005 and stats_b["luma_stddev"] > 5.0,
                f"particle screenshot B blank: {stats_b}")

        diff = compare_png(png_a, png_b)
        _assert(diff["mae"] < 2.0, f"particle determinism check failed: {diff}")

        errs = client.logs(since_seq=0, min_severity="error", limit=50)
        _assert(errs["result"]["count"] == 0, f"ParticleViewer error logs: {errs['result']['entries']}")

    _assert(session.exit_code == 0, f"ParticleViewer exited with {session.exit_code}")
    stdout, stderr = session.read_output()
    if renderer == "vulkan":
        _assert("Validation Error" not in (stdout + stderr), f"Vulkan validation error:\n{stdout}\n{stderr}")

    print(
        f"[playthrough:particles] PASSED ({renderer}): "
        f"compute_dispatches={len(compute_works)} determinism_mae={diff['mae']:.3f}"
    )
    return {"compute_dispatches": len(compute_works), "diff": diff}


def _run_mobile_fbxviewer_suite(
    *,
    platform_name: str,
    prefix: str,
    make_session,
    read_device_log,
    out_dir: Path,
    extra_report: Optional[Dict[str, object]] = None,
) -> Dict[str, object]:
    out_dir = out_dir.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    png_before_touch = out_dir / f"{prefix}_before_touch.png"
    png_after_touch = out_dir / f"{prefix}_after_touch.png"
    png_after_pinch = out_dir / f"{prefix}_after_pinch.png"
    png_det_a = out_dir / f"{prefix}_det_a.png"
    png_det_b = out_dir / f"{prefix}_det_b.png"
    png_rhi = out_dir / f"{prefix}_rhi_pass.png"
    report_path = out_dir / f"{prefix}_report.json"

    report: Dict[str, object] = dict(extra_report or {})

    # Phase A: Dev mode full control, inspect, checkpoint, touch drag + pinch, determinism, profiler, and RHI diagnostics
    dev_session = make_session("dev")
    with dev_session as client:
        caps_sum = client.capabilities(detail="summary")
        _assert(caps_sum["ok"] is True and caps_sum["truncated"] is True, "capabilities summary failed")
        caps_full = client.capabilities(detail="full")
        _assert(caps_full["ok"] is True and caps_full["truncated"] is False, "capabilities full failed")
        cmd_names = {c["name"] for c in caps_full["result"]["commands"]}
        for required in (
            "agent.status", "cvar.set", "logs.query", "profiler.snapshot",
            "sim.pause", "sim.step", "capture.screenshot",
            "input.touch_tap", "input.touch_drag", "input.touch_pinch",
            "rhi.capture_frame", "rhi.dump_pass_target", "rhi.pick_pixel",
            "fbxviewer.get_state", "fbxviewer.open_sample", "fbxviewer.set_sidebar",
            "fbxviewer.set_wireframe", "fbxviewer.set_surface", "fbxviewer.align_view", "fbxviewer.fit_view",
        ):
            _assert(required in cmd_names, f"missing command '{required}' on {platform_name}")

        status = client.status()
        host = status["result"]["host"]
        _assert(host["platform"] == platform_name, f"expected platform={platform_name}, got {host}")
        _assert(host["renderer"] == "vulkan", f"expected renderer=vulkan, got {host}")
        _assert(host["surface_ready"] is True, f"expected surface_ready=true, got {host}")
        initial_rev = status["revision"]

        paused = client.pause()
        _assert(paused["result"]["mode"] == "paused", "sim.pause failed")
        client.cvar_set("prof.Enabled", True)

        f0 = client.status()["result"]["simulation"]["frame_index"]
        stepped = client.step(frames=5, dt=1.0 / 60.0)
        _assert(stepped["result"]["stepped_frames"] == 5, "sim.step failed")
        _assert(stepped["result"]["simulation"]["frame_index"] == f0 + 5, "frame index mismatch after sim.step")

        opened_uv = client.request("fbxviewer.open_sample", {"name": "Material UV"})
        _assert(opened_uv["ok"] is True, "open_sample Material UV failed")
        _assert(opened_uv["revision"] > initial_rev, "expected revision bump after open_sample")

        stale = client.request(
            "fbxviewer.set_wireframe",
            {"mode": "overlay"},
            expected_revision=initial_rev,
            raise_on_error=False,
        )
        _assert(stale["ok"] is False and stale["error"]["code"] == "stale_revision",
                f"expected stale_revision, got {stale}")

        # Switch to solid 3D Cube so touch drag/pinch keep front faces visible (no single-sided plane backface cull)
        opened_cube = client.request("fbxviewer.open_sample", {"name": "Cube"})
        _assert(opened_cube["ok"] is True, "open_sample Cube failed")
        client.request("fbxviewer.set_sidebar", {"collapsed": True})
        client.request("fbxviewer.fit_view", {})
        client.step(frames=2, dt=1.0 / 60.0)

        nodes = {n["path"] for n in client.inspect_list()["result"]["nodes"]}
        for req_node in ("engine", "simulation", "fbxviewer"):
            _assert(req_node in nodes, f"missing inspect node '{req_node}': {nodes}")
        _assert(client.inspect_get("engine.platform")["result"]["value"] == platform_name, "engine.platform mismatch")

        # Checkpoint save / mutate / restore
        client.checkpoint_save(f"{prefix}_base")
        base_state = client.inspect_get("fbxviewer")["result"]["value"]
        rot_before = base_state["model_rotation"]
        zoom_before = float(base_state["orbit"]["zoom"])

        client.request("fbxviewer.set_wireframe", {"mode": "overlay"})
        client.request("fbxviewer.set_surface", {"mode": "checker"})
        client.request("fbxviewer.align_view", {"axis": "top"})
        client.step(frames=2, dt=1.0 / 60.0)
        mut_state = client.inspect_get("fbxviewer")["result"]["value"]
        _assert(mut_state["wireframe"] == "overlay" and mut_state["surface"] == "checker",
                f"mutated state mismatch: {mut_state}")

        restored = client.checkpoint_restore(f"{prefix}_base")
        _assert("fbxviewer" in restored["result"]["restored_domains"], "fbxviewer domain not restored")
        client.step(frames=2, dt=1.0 / 60.0)
        back_state = client.inspect_get("fbxviewer")["result"]["value"]
        _assert(back_state["wireframe"] == base_state["wireframe"] and back_state["surface"] == base_state["surface"],
                f"checkpoint restore mismatch: base={base_state}, back={back_state}")

        # Screenshot + touch drag verification
        shot_before = dev_session.screenshot_to_host(png_before_touch, include_ui=False)
        _assert(png_before_touch.is_file() and png_before_touch.stat().st_size > 0, "before-touch PNG missing")
        _assert(shot_before["result"]["stats"]["non_black_ratio"] > 0.01,
                f"before-touch screenshot appears blank: {shot_before['result']['stats']}")

        client.touch_drag([0.55, 0.50], [0.70, 0.45], frames=10, normalized=True)
        client.step(frames=15, dt=1.0 / 60.0)
        after_touch_state = client.inspect_get("fbxviewer")["result"]["value"]
        rot_after = after_touch_state["model_rotation"]
        rot_delta = max(abs(float(rot_after[i]) - float(rot_before[i])) for i in range(4))
        _assert(rot_delta > 0.01, f"expected model_rotation change after touch_drag: {rot_before} -> {rot_after}")

        shot_after = dev_session.screenshot_to_host(png_after_touch, include_ui=False)
        _assert(png_after_touch.is_file() and png_after_touch.stat().st_size > 0, "after-touch PNG missing")
        _assert(shot_after["result"]["stats"]["non_black_ratio"] > 0.01,
                f"after-touch screenshot appears blank: {shot_after['result']['stats']}")
        touch_diff = compare_png(png_before_touch, png_after_touch)
        _assert(touch_diff["mae"] > 0.5 and touch_diff["changed_ratio"] > 0.005,
                f"touch drag visual diff too small: {touch_diff}")

        # Multi-touch pinch zoom verification
        client.touch_pinch([0.55, 0.50], 0.18, 0.34, frames=10, normalized=True)
        client.step(frames=15, dt=1.0 / 60.0)
        after_pinch_state = client.inspect_get("fbxviewer")["result"]["value"]
        zoom_after = float(after_pinch_state["orbit"]["zoom"])
        zoom_delta = abs(zoom_after - zoom_before)
        _assert(zoom_delta > 0.05, f"expected orbit.zoom change after touch_pinch: {zoom_before} -> {zoom_after}")
        dev_session.screenshot_to_host(png_after_pinch, include_ui=False)
        pinch_diff = compare_png(png_after_touch, png_after_pinch)
        _assert(pinch_diff["mae"] > 0.2, f"touch pinch visual diff too small: {pinch_diff}")

        # Determinism check
        client.checkpoint_restore(f"{prefix}_base")
        client.step(frames=2, dt=1.0 / 60.0)
        dev_session.screenshot_to_host(png_det_a, include_ui=False)

        client.checkpoint_restore(f"{prefix}_base")
        client.step(frames=2, dt=1.0 / 60.0)
        dev_session.screenshot_to_host(png_det_b, include_ui=False)
        det_diff = compare_png(png_det_a, png_det_b)
        _assert(det_diff["mae"] < 0.01, f"determinism check failed: {det_diff}")

        # Profiler snapshot
        prof_sum = client.profiler_snapshot(detail="summary")
        _assert(prof_sum["ok"] is True and prof_sum["result"]["latest_frame"] is not None, "profiler summary missing frame")
        prof_full = client.profiler_snapshot(detail="full")
        _assert(prof_full["ok"] is True and "render_stats" in prof_full["result"]["latest_frame"], "profiler full missing render_stats")

        # RHI frame diagnostics on real mobile Vulkan GPU
        rhi_sum = client.rhi_capture_frame(detail="summary")
        _assert(rhi_sum["ok"] is True and rhi_sum["truncated"] is True, "rhi.capture_frame summary failed")
        rhi_full = client.rhi_capture_frame(detail="full")
        _assert(rhi_full["ok"] is True and rhi_full["result"]["total_draws"] > 0, "rhi.capture_frame full has 0 draws")
        passes = client.rhi_list_passes()["result"]["passes"]
        _assert(len(passes) > 0, "no RHI passes captured")

        chosen_pass = next(
            (p for p in passes if p["name"] == "HdrOpaque" and p.get("color_width", 0) > 0),
            next((p for p in passes if p.get("draw_count", 0) > 0 and p.get("color_width", 0) > 0), passes[0]),
        )
        p_idx = chosen_pass["pass_index"]
        dumped = dev_session.dump_pass_target_to_host(p_idx, png_rhi, attachment="color")
        _assert(png_rhi.is_file() and png_rhi.stat().st_size > 0, f"{platform_name} RHI pass PNG missing")

        px = max(0, chosen_pass.get("color_width", 2) // 2)
        py = max(0, chosen_pass.get("color_height", 2) // 2)
        picked = client.rhi_pick_pixel(p_idx, px, py, attachment="color")
        _assert(picked["ok"] is True and len(picked["result"]["rgba"]) == 4, f"rhi.pick_pixel failed: {picked}")
        for val in picked["result"]["rgba"]:
            _assert(math.isfinite(float(val)), f"non-finite pixel value: {picked['result']['rgba']}")

        err_logs = client.logs(since_seq=0, min_severity="error", limit=50)
        _assert(err_logs["result"]["count"] == 0, f"{platform_name} error logs: {err_logs['result']['entries']}")
        device_log = read_device_log(dev_session)
        _assert("Validation Error" not in device_log, f"Vulkan Validation Error in device log:\n{device_log}")

        report["dev"] = {
            "command_count": len(cmd_names),
            "host": host,
            "rot_delta": rot_delta,
            "zoom_delta": zoom_delta,
            "touch_diff": touch_diff,
            "pinch_diff": pinch_diff,
            "determinism_diff": det_diff,
            "rhi_pass": chosen_pass["name"],
            "rhi_total_draws": rhi_full["result"]["total_draws"],
            "rhi_format": dumped["result"]["format"],
            "rhi_center_rgba": picked["result"]["rgba"],
            "error_log_count": err_logs["result"]["count"],
        }

    # Phase B: ReadOnly mode strict isolation
    ro_session = make_session("readonly")
    with ro_session as ro_client:
        st_ro = ro_client.status()
        _assert(st_ro["result"]["mode"] == "readonly", f"expected readonly mode, got {st_ro}")
        for cmd_name, cmd_params in (
            ("cvar.set", {"name": "fbxviewer.FontSize", "value": 24.0}),
            ("sim.step", {"frames": 1}),
            ("fbxviewer.set_wireframe", {"mode": "only"}),
            ("input.touch_tap", {"x": 0.5, "y": 0.5, "normalized": True}),
        ):
            denied = ro_client.request(cmd_name, cmd_params, raise_on_error=False)
            _assert(
                denied["ok"] is False and denied["error"]["code"] == "permission_denied",
                f"expected permission_denied for {cmd_name} in readonly mode, got {denied}",
            )
        report["readonly_verified"] = True

    report_path.write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
    print(
        f"[{prefix}:fbxviewer] PASSED: commands={len(cmd_names)} "
        f"touch_mae={touch_diff['mae']:.2f} pinch_dz={zoom_delta:.3f} det_mae={det_diff['mae']:.4f} "
        f"rhi_pass={chosen_pass['name']}({dumped['result']['format']}) "
        f"center_rgba={[round(float(x), 3) for x in picked['result']['rgba']]} "
        f"report={report_path}"
    )
    return report


def run_android_fbxviewer_suite(
    serial: Optional[str],
    out_dir: Path,
    package: str = "com.gaengine.app",
) -> Dict[str, object]:
    print(f"[android:fbxviewer] serial={serial or '<default>'} package={package}")
    return _run_mobile_fbxviewer_suite(
        platform_name="android",
        prefix="android",
        make_session=lambda mode: AndroidAdbSession(
            serial=serial, package=package, agent_mode=mode, force_stop=True
        ),
        read_device_log=lambda sess: sess.read_logcat(),
        out_dir=out_dir,
        extra_report={"serial": serial, "package": package},
    )


def run_harmonyos_fbxviewer_suite(
    serial: Optional[str],
    out_dir: Path,
    bundle: str = "com.gaengine.fbxviewer",
    socket_spec: Optional[str] = None,
) -> Dict[str, object]:
    candidates = [socket_spec] if socket_spec else ["tcp:19801", "localabstract:aurora_agent"]
    selected_socket: Optional[str] = None
    last_error: Optional[BaseException] = None

    for candidate in candidates:
        print(f"[harmonyos:fbxviewer] probing socket={candidate} serial={serial or '<default>'} bundle={bundle}")
        try:
            probe = HarmonyHdcSession(
                serial=serial,
                bundle=bundle,
                socket_spec=candidate,
                agent_mode="dev",
                force_stop=True,
                startup_timeout_s=15.0,
            )
            with probe as client:
                st = client.status()
                _assert(st.get("ok") is True, f"probe status failed: {st}")
            selected_socket = candidate
            break
        except AuroraAgentError as exc:
            last_error = exc
            print(f"[harmonyos:fbxviewer] socket '{candidate}' unreachable: {exc.code}")

    if selected_socket is None:
        raise AuroraAgentError(
            "harmonyos_connect_failed",
            f"Unable to connect via any HarmonyOS socket candidate {candidates}: {last_error}",
        )

    print(f"[harmonyos:fbxviewer] using socket={selected_socket}")
    return _run_mobile_fbxviewer_suite(
        platform_name="harmonyos",
        prefix="harmonyos",
        make_session=lambda mode: HarmonyHdcSession(
            serial=serial,
            bundle=bundle,
            socket_spec=selected_socket,
            agent_mode=mode,
            force_stop=True,
        ),
        read_device_log=lambda sess: sess.read_hilog(),
        out_dir=out_dir,
        extra_report={"serial": serial, "bundle": bundle, "socket_spec": selected_socket},
    )
