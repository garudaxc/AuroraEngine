"""End-to-end automated playthrough and dynamic scene editing suite using unified scene.* API."""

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
    png_edited = out_dir / f"fbx_{renderer}_scene_edited.png"
    png_undone = out_dir / f"fbx_{renderer}_scene_undone.png"
    scene_file = out_dir / f"fbx_{renderer}_scene.json"

    print(f"[playthrough:fbxviewer] renderer={renderer} viewer={viewer}")
    session = AuroraSession(viewer, renderer=renderer, headless=True, agent_mode="dev")
    with session as client:
        nodes = {n["path"] for n in client.inspect_list()["result"]["nodes"]}
        for required in ("engine", "simulation", "scene"):
            _assert(required in nodes, f"missing inspect node '{required}': {nodes}")

        # 1. Schema & tree discovery
        schema = client.scene_schema(detail="full")["result"]["components"]
        for comp in ("Camera", "Light", "Model", "Environment", "PostProcess", "ParticleSystem"):
            _assert(comp in schema, f"missing component schema '{comp}'")
        tree_sum = client.scene_tree(detail="summary")
        _assert(tree_sum["truncated"] is True, "expected scene.tree summary to report truncated=true")

        client.pause()
        client.scene_load_model(model, node="/Model")
        client.step(frames=2, dt=1.0 / 60.0)

        shot_a = client.screenshot(png_material, include_ui=False)
        _assert(shot_a["result"]["stats"]["non_black_ratio"] > 0.01, "fbx material screenshot blank")

        client.checkpoint_save("mat")

        # 2. Atomic batch: spawn red metallic sphere + blue point light + verify $ref + rollback on error
        count_before = client.scene_tree(detail="summary")["result"]["node_count"]
        bad_batch = client.scene_batch(
            [
                {"op": "spawn_primitive", "ref": "tmp", "name": "TempBox", "primitive": "box"},
                {"op": "set", "node": "$tmp", "components": {"Model": {"roughness": 999.0}}},
            ],
            raise_on_error=False,
        )
        _assert(bad_batch["ok"] is False and bad_batch["error"]["code"] == "batch_failed",
                f"expected batch_failed rollback, got {bad_batch}")
        count_after_fail = client.scene_tree(detail="summary")["result"]["node_count"]
        _assert(count_after_fail == count_before, "failed batch did not roll back created node")

        good_batch = client.scene_batch([
            {
                "op": "spawn_primitive",
                "ref": "ball",
                "name": "HeroSphere",
                "primitive": "sphere",
                "size": [1.0, 1.0, 1.0],
                "position": [0.9, 0.0, 0.5],
                "base_color": [0.95, 0.15, 0.10, 1.0],
                "metallic": 0.85,
                "roughness": 0.22,
            },
            {
                "op": "create_node",
                "ref": "plight",
                "name": "BluePoint",
                "parent": "$ball",
                "transform": {"position": [0.0, -1.5, 1.2]},
                "components": {
                    "Light": {
                        "light_type": "point",
                        "color": [0.2, 0.5, 1.0],
                        "intensity": 6.0,
                        "range": 10.0,
                    }
                },
            },
        ])
        _assert(good_batch["result"]["applied_count"] == 2, f"unexpected batch result: {good_batch}")
        queried = client.scene_query(components=["Light"], detail="summary")["result"]
        _assert(queried["count"] >= 2, f"expected >=2 lights after batch, got {queried}")

        client.step(frames=2, dt=1.0 / 60.0)
        shot_b = client.screenshot(png_edited, include_ui=False)
        _assert(shot_b["result"]["stats"]["non_black_ratio"] > 0.01, "edited screenshot blank")
        diff_edit = compare_png(png_material, png_edited)
        _assert(diff_edit["mae"] > 1.0, f"expected dynamic sphere + light visual diff > 1.0, got {diff_edit}")

        # 3. Save / undo / load roundtrip
        client.scene_save(scene_file)
        _assert(scene_file.is_file() and scene_file.stat().st_size > 0, "scene.save file missing")

        client.scene_undo()
        client.step(frames=2, dt=1.0 / 60.0)
        _assert(client.scene_tree(detail="summary")["result"]["node_count"] == count_before,
                "scene.undo did not revert batch")
        client.screenshot(png_undone, include_ui=False)
        diff_undo = compare_png(png_material, png_undone)
        _assert(diff_undo["mae"] < 2.0, f"expected undo frame to match original, got {diff_undo}")

        client.scene_load(path=scene_file)
        client.step(frames=2, dt=1.0 / 60.0)
        _assert(client.scene_tree(detail="summary")["result"]["node_count"] == count_before + 2,
                "scene.load did not restore saved nodes")

        # 4. Toggle wireframe via real Tab KeyUp path and restore checkpoint
        client.checkpoint_restore("mat")
        client.step(frames=2, dt=1.0 / 60.0)
        client.key_tap("Tab")
        client.step(frames=3, dt=1.0 / 60.0)
        wf_state = client.inspect_get("scene.by_name.Model.components.Model.wireframe")["result"]["value"]
        _assert(wf_state == "only", f"expected Tab key_tap to toggle wireframe to 'only', got {wf_state}")

        restored = client.checkpoint_restore("mat")
        _assert("scene" in restored["result"]["restored_domains"], "scene domain not restored")
        client.step(frames=2, dt=1.0 / 60.0)
        wf_after = client.inspect_get("scene.by_name.Model.components.Model.wireframe")["result"]["value"]
        _assert(wf_after == "off", f"expected wireframe restored to 'off', got {wf_after}")

        errs = client.logs(since_seq=0, min_severity="error", limit=50)
        _assert(errs["result"]["count"] == 0, f"FBXViewer error logs: {errs['result']['entries']}")

    _assert(session.exit_code == 0, f"FBXViewer exited with {session.exit_code}")
    stdout, stderr = session.read_output()
    if renderer == "vulkan":
        _assert("Validation Error" not in (stdout + stderr), f"Vulkan validation error:\n{stdout}\n{stderr}")

    print(
        f"[playthrough:fbxviewer] PASSED ({renderer}): edit_mae={diff_edit['mae']:.2f} "
        f"undo_mae={diff_undo['mae']:.2f}"
    )
    return {"edit_diff": diff_edit, "undo_diff": diff_undo}


def run_character_playthrough(character_exe: Path, renderer: str, out_dir: Path) -> Dict[str, object]:
    out_dir = out_dir.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    png_walk = out_dir / f"char_{renderer}_walk.png"
    png_prop = out_dir / f"char_{renderer}_dynamic_prop.png"
    png_jump = out_dir / f"char_{renderer}_jump.png"

    print(f"[playthrough:character] renderer={renderer} exe={character_exe}")
    session = AuroraSession(character_exe, renderer=renderer, headless=True, agent_mode="dev")
    with session as client:
        nodes = {n["path"] for n in client.inspect_list()["result"]["nodes"]}
        for required in ("engine", "simulation", "scene"):
            _assert(required in nodes, f"missing inspect node '{required}': {nodes}")

        client.pause()
        client.cvar_set("prof.Enabled", True)
        client.step(frames=5, dt=1.0 / 60.0)

        client.checkpoint_save("start")
        start_state = client.inspect_get("scene.by_name.Character")["result"]["value"]
        pos0 = start_state["world_position"]
        cam0_yaw = client.inspect_get("scene.by_name.MainCamera.components.Camera.orbit_yaw")["result"]["value"]

        client.input_record_start()
        client.key_hold("W", frames=35)
        client.step(frames=36, dt=1.0 / 60.0)
        recorded = client.input_record_stop()["result"]
        _assert(recorded["count"] >= 2, f"expected recorded key events >= 2, got {recorded['count']}")

        walk_state = client.inspect_get("scene.by_name.Character")["result"]["value"]
        pos_walk = walk_state["world_position"]
        walk_dist = math.hypot(pos_walk[0] - pos0[0], pos_walk[1] - pos0[1])
        _assert(walk_dist > 0.5, f"expected walk displacement > 0.5m, got {walk_dist:.3f}m ({pos0} -> {pos_walk})")
        loco = walk_state["components"]["CharacterController"]["locomotion_state"]
        _assert(loco in ("Walk", "Run"), f"expected Walk/Run state, got {loco}")

        shot_walk = client.screenshot(png_walk, include_ui=False)
        _assert(shot_walk["result"]["stats"]["non_black_ratio"] > 0.05, "character walk screenshot blank")

        # Dynamic prop + sun color edit via unified scene API
        client.scene_spawn_primitive(
            "sphere",
            name="TestBeacon",
            size=[0.8, 0.8, 0.8],
            position=[pos_walk[0] + 1.0, pos_walk[1] - 0.5, 0.8],
            base_color=[1.0, 0.25, 0.1, 1.0],
            metallic=0.7,
            roughness=0.25,
        )
        client.scene_set("/SunLight", components={"Light": {"color": [1.0, 0.65, 0.35], "intensity": 3.8}})
        client.step(frames=2, dt=1.0 / 60.0)
        client.screenshot(png_prop, include_ui=False)
        prop_diff = compare_png(png_walk, png_prop)
        _assert(prop_diff["mae"] > 0.5, f"expected dynamic prop + sun diff > 0.5, got {prop_diff}")

        # Right-drag camera at viewport center
        client.mouse_drag("right", [640, 360], [780, 360], frames=8)
        client.step(frames=10, dt=1.0 / 60.0)
        cam_yaw_after = client.inspect_get("scene.by_name.MainCamera.components.Camera.orbit_yaw")["result"]["value"]
        _assert(abs(cam_yaw_after - cam0_yaw) > 0.05,
                f"expected camera yaw delta > 0.05rad, got {cam0_yaw:.3f} -> {cam_yaw_after:.3f}")

        client.key_tap("Space")
        waited = client.wait_until(
            "scene.by_name.Character.components.CharacterController.grounded",
            "eq", False, max_frames=20, dt=1.0 / 60.0
        )["result"]
        _assert(waited["matched"] is True, f"wait_until airborne failed: {waited}")

        client.step(frames=6, dt=1.0 / 60.0)
        jump_pos = client.inspect_get("scene.by_name.Character.world_position")["result"]["value"]
        _assert(jump_pos[2] > 0.1, f"expected jump height z > 0.1m, got {jump_pos}")
        client.screenshot(png_jump, include_ui=False)
        diff = compare_png(png_prop, png_jump)
        _assert(diff["mae"] > 0.5, f"expected prop vs jump screenshot diff > 0.5, got {diff}")

        restored = client.checkpoint_restore("start")
        _assert("scene" in restored["result"]["restored_domains"], "scene domain not restored")
        client.step(frames=2, dt=1.0 / 60.0)
        back_state = client.inspect_get("scene.by_name.Character")["result"]["value"]
        pos_back = back_state["world_position"]
        restore_err = math.hypot(pos_back[0] - pos0[0], pos_back[1] - pos0[1])
        grounded_back = back_state["components"]["CharacterController"]["grounded"]
        _assert(restore_err < 0.05 and grounded_back is True,
                f"checkpoint restore mismatch: pos0={pos0}, back={pos_back}, grounded={grounded_back}")

        # Verify dynamic prop was removed by checkpoint restore
        prop_query = client.scene_query(name="TestBeacon")["result"]
        _assert(prop_query["count"] == 0, "expected TestBeacon removed after checkpoint restore")

        client.input_replay(recorded["events"])
        client.step(frames=36, dt=1.0 / 60.0)
        replay_pos = client.inspect_get("scene.by_name.Character.world_position")["result"]["value"]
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
        f"prop_mae={prop_diff['mae']:.2f} jump_z={jump_pos[2]:.2f}m replay={replay_dist:.2f}m"
    )
    return {
        "walk_dist": walk_dist,
        "prop_diff": prop_diff,
        "jump_z": jump_pos[2],
        "replay_dist": replay_dist,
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
        client.scene_load_model(model, node="/Model")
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
            client.scene_load_model(model, node="/Model")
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
        stdout, stderr = session.read_output()
        if renderer == "vulkan":
            _assert("Validation Error" not in (stdout + stderr), f"Vulkan validation error:\n{stdout}\n{stderr}")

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
        _assert("scene" in nodes, f"missing inspect node 'scene': {nodes}")

        client.pause()
        client.scene_invoke("/GalaxyParticles", "ParticleSystem", "reset", {"seed": 42})
        client.step(frames=10, dt=1.0 / 60.0)
        shot_a = client.screenshot(png_a, include_ui=False)
        stats_a = shot_a["result"]["stats"]
        _assert(stats_a["non_black_ratio"] > 0.005 and stats_a["luma_stddev"] > 5.0,
                f"particle screenshot A blank: {stats_a}")

        rhi_full = client.rhi_capture_frame(detail="full")["result"]
        compute_works = [w for w in rhi_full.get("works", []) if w["type"] == "compute"]
        _assert(any(w["debug_name"] == "ParticleCompute" for w in compute_works),
                f"expected ParticleCompute dispatch in {compute_works}")

        client.scene_invoke("/GalaxyParticles", "ParticleSystem", "reset", {"seed": 42})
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
    png_det_a = out_dir / f"{prefix}_det_a.png"
    png_det_b = out_dir / f"{prefix}_det_b.png"
    png_rhi = out_dir / f"{prefix}_rhi_pass.png"
    report_path = out_dir / f"{prefix}_report.json"

    report: Dict[str, object] = dict(extra_report or {})

    dev_session = make_session("dev")
    with dev_session as client:
        caps_full = client.capabilities(detail="full")
        _assert(caps_full["ok"] is True, "capabilities full failed")
        cmd_names = {c["name"] for c in caps_full["result"]["commands"]}
        for required in (
            "agent.status", "cvar.set", "logs.query", "profiler.snapshot",
            "sim.pause", "sim.step", "capture.screenshot",
            "input.touch_tap", "input.touch_drag", "input.touch_pinch",
            "rhi.capture_frame", "rhi.dump_pass_target", "rhi.pick_pixel",
            "scene.schema", "scene.tree", "scene.set", "scene.batch",
            "scene.spawn_primitive", "scene.undo", "scene.redo",
        ):
            _assert(required in cmd_names, f"missing command '{required}' on {platform_name}")

        status = client.status()
        host = status["result"]["host"]
        _assert(host["platform"] == platform_name, f"expected platform={platform_name}, got {host}")
        _assert(host["renderer"] == "vulkan", f"expected renderer=vulkan, got {host}")
        _assert(host["surface_ready"] is True, f"expected surface_ready=true, got {host}")

        client.pause()
        client.cvar_set("prof.Enabled", True)
        client.step(frames=2, dt=1.0 / 60.0)

        client.checkpoint_save(f"{prefix}_base")
        client.scene_spawn_primitive("sphere", name="MobileSphere", position=[0.8, 0.0, 0.5],
                                     base_color=[0.9, 0.2, 0.2, 1.0], metallic=0.8, roughness=0.25)
        client.step(frames=2, dt=1.0 / 60.0)
        _assert(client.scene_query(name="MobileSphere")["result"]["count"] == 1, "MobileSphere missing")
        client.checkpoint_restore(f"{prefix}_base")
        client.step(frames=2, dt=1.0 / 60.0)
        _assert(client.scene_query(name="MobileSphere")["result"]["count"] == 0, "MobileSphere not reverted")

        shot_before = dev_session.screenshot_to_host(png_before_touch, include_ui=False)
        _assert(shot_before["result"]["stats"]["non_black_ratio"] > 0.01, "before-touch blank")
        client.touch_drag([0.55, 0.50], [0.70, 0.45], frames=10, normalized=True)
        client.step(frames=15, dt=1.0 / 60.0)
        shot_after = dev_session.screenshot_to_host(png_after_touch, include_ui=False)
        touch_diff = compare_png(png_before_touch, png_after_touch)
        _assert(touch_diff["mae"] > 0.5, f"touch drag did not change rendered frame: {touch_diff}")

        client.checkpoint_restore(f"{prefix}_base")
        client.step(frames=2, dt=1.0 / 60.0)
        dev_session.screenshot_to_host(png_det_a, include_ui=False)
        client.checkpoint_restore(f"{prefix}_base")
        client.step(frames=2, dt=1.0 / 60.0)
        dev_session.screenshot_to_host(png_det_b, include_ui=False)
        det_diff = compare_png(png_det_a, png_det_b)
        _assert(det_diff["mae"] < 0.01, f"determinism failed: {det_diff}")

        rhi_full = client.rhi_capture_frame(detail="full")
        passes = client.rhi_list_passes()["result"]["passes"]
        chosen = next((p for p in passes if p["name"] == "HdrOpaque"), passes[0])
        dumped = dev_session.dump_pass_target_to_host(chosen["pass_index"], png_rhi, attachment="color")
        picked = client.rhi_pick_pixel(chosen["pass_index"], max(0, chosen.get("color_width", 2) // 2),
                                       max(0, chosen.get("color_height", 2) // 2), attachment="color")
        _assert(picked["ok"] is True, f"rhi.pick_pixel failed: {picked}")

        err_logs = client.logs(since_seq=0, min_severity="error", limit=50)
        _assert(err_logs["result"]["count"] == 0, f"{platform_name} error logs: {err_logs['result']['entries']}")
        device_log = read_device_log(dev_session)
        _assert("Validation Error" not in device_log, f"Vulkan Validation Error:\n{device_log}")

        report["dev"] = {
            "command_count": len(cmd_names),
            "touch_diff": touch_diff,
            "determinism_diff": det_diff,
            "rhi_pass": chosen["name"],
            "rhi_format": dumped["result"]["format"],
            "rhi_total_draws": rhi_full["result"]["total_draws"],
        }

    ro_session = make_session("readonly")
    with ro_session as ro_client:
        for cmd_name, cmd_params in (
            ("cvar.set", {"name": "fbxviewer.FontSize", "value": 24.0}),
            ("scene.spawn_primitive", {"primitive": "box"}),
        ):
            denied = ro_client.request(cmd_name, cmd_params, raise_on_error=False)
            _assert(denied["ok"] is False and denied["error"]["code"] == "permission_denied",
                    f"expected permission_denied for {cmd_name}: {denied}")
        report["readonly_verified"] = True

    report_path.write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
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
                _assert(client.status().get("ok") is True, "probe failed")
            selected_socket = candidate
            break
        except AuroraAgentError as exc:
            last_error = exc
    if selected_socket is None:
        raise AuroraAgentError("harmonyos_connect_failed", f"Unable to connect: {last_error}")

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
