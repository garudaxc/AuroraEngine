"""End-to-end automated playthrough suite for Phase 1 dual pilots (FBXViewer + CharacterSample)."""

from __future__ import annotations

import math
from pathlib import Path
from typing import Dict

from aurora_client import AuroraSession, compare_png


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
