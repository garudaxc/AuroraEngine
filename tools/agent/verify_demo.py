"""Repeatable, single-executable acceptance for CharacterSample. No SDK server in another app."""
from __future__ import annotations

import hashlib
import json
import math
import os
from pathlib import Path
from statistics import pstdev
import tempfile

from aurora_client import AuroraSession, compare_png, decode_png_rgb
from playthrough_suite import run_character_playthrough

SCENARIOS = ("baseline", "station", "particles", "ridge", "depot", "rt-flat", "inspection")
DAILY = SCENARIOS[:3]
DT = 1 / 60


def require(condition, message):
    if not condition:
        raise AssertionError(str(message))


def snapshot(client, path):
    stats = client.screenshot(path, include_ui=False)["result"]["stats"]
    require(stats["non_black_ratio"] > 0.005 and stats["luma_stddev"] > 5, f"Blank frame {path}: {stats}")
    return path


def center_delta(a, b):
    """Measure the beacon footprint inside the opaque test screen, excluding changing scenery."""
    def region(path):
        w, h, pixels = decode_png_rgb(path)
        return b"".join(pixels[(y*w + w*5//16)*3:(y*w + w*11//16)*3]
                        for y in range(h*3//8, h*5//8))
    first, second = region(a), region(b)
    require(len(first) == len(second) and first, "Mismatched particle crops")
    return sum(abs(x-y) for x, y in zip(first, second)) / len(first)


def wait_materials(c):
    state = c.texture_wait(scope="all", quality="target", timeout_ms=60000)["result"]
    require(state["ready"] and state["slots"] and state["target"] == state["slots"], state)
    return state["slots"]


def check_particles(c, out, report):
    def reset():
        c.scene_invoke("/Particles", "ParticleSystem", "reset", {"seed": 42, "count": 200000})
        c.step(10, DT)

    def time():
        return c.scene_get_node("/Particles")["result"]["components"]["ParticleSystem"]["sim_time"]

    def frame():
        state = c.inspect_get("simulation")["result"]["value"]
        require(state["mode"] == "paused", state)
        return state["frame_index"]

    reset()
    before = frame()
    times = [time()]
    first = snapshot(c, out / "step10.png")
    times.append(time())
    snapshot(c, out / "repeat.png")
    times.append(time())
    works = c.rhi_capture_frame(detail="full")["result"]["works"]
    require(not any(w.get("debug_name") == "ParticleCompute" for w in works), "Capture advanced particles")
    times.append(time())
    stats = c.render_stats()["result"]
    times.append(time())
    refreshed = c.render_refresh()["result"]
    times.append(time())
    report.update(seed=42, count=200000, frames=10, dt=DT, paused_times=times)
    require(before == frame() and all(abs(t - 9*DT) < 1e-5 for t in times), report)
    require(refreshed["render_serial"] > stats["render_serial"] and not refreshed["stale"], refreshed)
    p = stats["particles"]
    require(p["systems"] == 1 and p["count"] == 200000 and p["steps"] == 0 and p["draws"] == 2, p)
    require(stats["submitted_models"] == 0, "A hidden actor leaked into the particle fixture")
    c.step(1, DT)
    require(abs(time() - 10*DT) < 1e-5 and c.render_stats()["result"]["particles"]["steps"] == 1,
            "Real update did not integrate exactly once")
    reset()
    mae = compare_png(first, snapshot(c, out / "replay.png"))["mae"]
    report["replay_mae"] = mae
    require(mae < 2, f"Particle replay drift: {mae}")
    c.scene_set("/Particles", components={"ParticleSystem": {"paused": True}})
    c.step(2, DT)
    c.scene_set("/Particles", components={"ParticleSystem": {"gas_color_low": [.68, .22, .06, 1]}})
    c.render_refresh()
    p = c.render_stats()["result"]["particles"]
    require(p["appearance_updated"] and p["steps"] == 0 and abs(time()-9*DT) < 1e-5, p)
    c.scene_delete_node("/Particles")
    c.render_refresh()
    p = c.render_stats()["result"]["particles"]
    require(p["draws"] == 0 and p["buffer_bytes"] == 0, p)


def check_station(c, out, report):
    report["target_slots"] = wait_materials(c)
    stats = c.render_stats()["result"]
    require(stats["terrain"]["count"] == 1 and stats["terrain"]["visible_patches"] > 0, stats["terrain"])
    require(stats["particles"]["draws"] == 2 and stats["gpu_driven"]["overflow_dropped"] == 0, stats["particles"])
    snapshot(c, out / "follow.png")
    start = c.physics_status()["result"]["character"]
    require(start["grounded"] and start["has_physics"], start)
    c.checkpoint_save("spawn")
    c.key_hold("W", frames=24)
    c.step(25, DT)
    walk = c.physics_status()["result"]["character"]
    report["walk_m"] = math.dist(walk["position"], start["position"])
    require(report["walk_m"] > .4 and walk["grounded"], walk)
    c.checkpoint_restore("spawn")
    c.step(2, DT)
    restored = c.physics_status()["result"]["character"]
    require(math.dist(restored["position"], start["position"]) < .05, restored)
    wait_materials(c)
    c.request("demo.view", {"index": 1})
    snapshot(c, out / "gate.png")
    c.request("demo.view", {"index": 2})
    before = snapshot(c, out / "cargo.png")

    def door():
        hit = c.physics_raycast([-2.2, 4, 1], [0, 1, 0], max_distance=6)["result"]
        require(hit["hit"] and hit["node_path"].startswith("/Cargo/"), hit)
        return hit["distance"]

    distance = door()
    c.scene_batch([dict(op="set_prefab_params", node="/Cargo", params={"paint": "#1589D9"})])
    after = snapshot(c, out / "repaint.png")
    build = c.prefab_inspect("/Cargo", detail="full")["result"]["compile"]
    report.update(repaint_mae=compare_png(before, after)["mae"], compile=build)
    require(report["repaint_mae"] > 1 and build["groups_reused"] > 0 and build["mesh_evaluations"] == 0, report)
    require(abs(door() - distance) < .001, "Repaint changed collision geometry")
    c.request("demo.view", {"index": 3})
    on = snapshot(c, out / "beacon.png")
    c.scene_set("/Beacon", components={"ParticleSystem": {"enabled": False}})
    off = snapshot(c, out / "off.png")
    c.scene_create_node("Screen", primitive="box", size=[2, .15, 2], transform={"position": [3.6, 2.1, 1.8]},
                        base_color=[.18, .2, .23, 1])
    blocked_off = snapshot(c, out / "blocked-off.png")
    c.scene_set("/Beacon", components={"ParticleSystem": {"enabled": True}})
    blocked_on = snapshot(c, out / "blocked-on.png")
    report.update(visible_delta=center_delta(on, off), blocked_delta=center_delta(blocked_on, blocked_off))
    require(report["visible_delta"] > 1 and report["blocked_delta"] < .25, report)
    c.scene_set("/PostProcess", components={"PostProcess": {"shadow_mode": "rt"}})
    c.render_refresh()
    caps = c.render_capabilities()["result"]
    require(caps["shadow_map_active"] and not caps["rt_shadow_active"], caps)
    for name, expected in (("particles", 200000), ("station", 8192)):
        c.request("demo.select", {"id": name})
        c.step(1, DT)
        p = c.render_stats()["result"]["particles"]
        require(p["count"] == expected and p["initialized"] and p["sim_time"] == 0, p)
    require(c.scene_query(name="Screen")["result"]["count"] == 0, "Previous demo contents leaked")
    invalid = c.request("demo.select", {"id": "../outside"}, raise_on_error=False)
    require(not invalid["ok"] and door() == distance, "Invalid selection changed the active scene")
    c.request("demo.view", {"index": 4})
    wait_materials(c)
    snapshot(c, out / "overview.png")


def check_inspection(c, out, report):
    instances = {i["asset"]: i["instance_id"] for i in c.motion_status()["result"]["instances"]}
    require("cargo_motion" in instances and "patrol_motion" in instances, instances)
    walker = instances["patrol_motion"]

    def door():
        return c.motion_inspect(instances["cargo_motion"])["result"]["drivers"]["swing"]

    def gait():
        return c.motion_inspect(walker)["result"]["gait"]

    def controlled():
        return c.request("demo.status")["result"]["controlled"]

    human = c.request("demo.status")["result"]
    require(human["controlled"] == "human", "Inspection should start with human controls")
    require(human["right_hand_weight"] > 0 and human["left_foot_weight"] > 0, human)
    c.key_tap("E")
    c.step(12, DT)
    opening = door()
    report["door_deg"] = opening["position"]
    require(opening["target"] < opening["position"] < -1 and not opening["blocked"], opening)
    c.key_tap("Tab")
    c.step(2, DT)
    require(controlled() == "walker", "Tab did not switch to the walker")
    snapshot(c, out / "follow.png")

    # Save during the swing, before any walking input is queued.
    saved_angle, start = door()["position"], gait()
    report["audio_enabled"] = bool(c.capabilities(prefix="audio.")["result"]["count"])
    if report["audio_enabled"]:
        saved_frame = c.audio_status()["result"]["frame"]
    c.checkpoint_save("inspection")
    c.key_hold("W", frames=40)
    c.step(41, DT)
    walk = gait()
    report["walk_m"] = math.dist(walk["position"], start["position"])
    require(report["walk_m"] > .2 and walk["grounded"] and walk["support"] >= 3, walk)
    events = c.motion_events(instance_id=walker)["result"]["events"]
    report["footsteps"] = sum(e["event_id"] == "foot_down" and e["cue"] == "footstep" for e in events)
    require(report["footsteps"], events)
    c.motion_input(walker, turn=1, ticks=20)
    c.step(21, DT)
    report["turn_deg"] = gait()["yaw_deg"] - walk["yaw_deg"]
    require(abs(report["turn_deg"]) > 5, report)
    if report["audio_enabled"]:
        audio = c.audio_status()["result"]
        report["audio_frames"] = audio["frame"] - saved_frame
        require(report["audio_frames"] > 0 and audio["voices"] + audio["completed"] > 0 and not audio["failed"], audio)
    c.request("demo.view", {"index": 1})
    snapshot(c, out / "overview.png")

    c.request("demo.select", {"id": "baseline"})
    require(not c.capabilities(prefix="motion.")["result"]["count"], "Motion commands survived scene switch")
    c.checkpoint_restore("inspection")
    require(controlled() == "walker", "Restoring the inspection scene lost walker controls")
    require(abs(door()["position"] - saved_angle) < .01, "Door did not resume mid-swing")
    require(math.dist(gait()["position"], start["position"]) < .01, "Walker did not return to saved position")
    if report["audio_enabled"]:
        require(c.audio_status()["result"]["frame"] == saved_frame, "Mixer cursor was not restored")


def check_special(c, name, out, report):
    if name == "depot":
        report["target_slots"] = wait_materials(c)
        appearance = c.prefab_inspect("/Yard", detail="full")["result"]["appearance"]
        require(appearance["placement_count"] == 1000, "Incomplete depot")
        report["placements"] = appearance["placement_count"]
        snapshot(c, out / "dock.png")
        c.request("demo.view", {"index": 2})
        yard = snapshot(c, out / "yard.png")
        # The ground and skyline can pass a whole-frame check even if fog
        # obscures all the containers. Measure contrast inside the rows.
        w, h, rgb = decode_png_rgb(yard)
        report["yard_luma_stddev"] = pstdev(
            .2126 * rgb[i] + .7152 * rgb[i + 1] + .0722 * rgb[i + 2]
            for y in range(h // 3, h * 5 // 6, 3)
            for i in range((y * w + w // 6) * 3, (y * w + w * 5 // 6) * 3, 9)
        )
        require(report["yard_luma_stddev"] > 12, "Depot overview has insufficient contrast")
    elif name == "ridge":
        snapshot(c, out / "ridge.png")
        gd = c.render_stats()["result"]["gpu_driven"]
        report["culling"] = gd
        require(gd["total_instances"] == 102000 and gd["culled_hiz"] >= 70000 and
                gd["visible_instances"] >= 2000 and gd["indirect_draws"] and not gd["overflow_dropped"], gd)
        c.cvar_set("r.GpuDriven.Enabled", False)
        c.render_refresh()
        require(not c.render_stats()["result"]["gpu_driven"]["enabled"], "GPU culling did not turn off")
        c.cvar_set("r.GpuDriven.Enabled", True)
        c.render_refresh()
        require(c.render_stats()["result"]["gpu_driven"]["total_instances"] == 102000, "Lost instances")
    elif name == "rt-flat":
        snapshot(c, out / "rt-flat.png")
        caps = c.render_capabilities()["result"]
        report["capabilities"] = caps
        if caps["ray_tracing_supported"]:
            require(caps["rt_shadow_active"] and caps["rtao_active"], caps)
        else:
            require(caps["shadow_map_active"] and not caps["rt_shadow_active"] and not caps["rtao_active"], caps)
            report["skipped"] = "Hardware ray tracing unsupported. Shadow map fallback verified."


def run_case(executable, renderer, name, out, report):
    if name == "baseline":
        report.update(run_character_playthrough(executable, renderer, out))
        return
    with tempfile.TemporaryDirectory(prefix="aurora-demo-") as empty:
        session = AuroraSession(executable, renderer=renderer, agent_mode="dev", headless=True,
                                extra_args=["--demo", name, "--width", "1280", "--height", "720"],
                                cwd=empty, log_dir=out, startup_timeout_s=90)
        with session as c:
            c.pause()
            c.step(3, DT)
            if renderer == "vulkan":
                report["validation_layer"] = c.cvar_describe("r.Vulkan.ValidationLayer")["result"]["value"]
                require(report["validation_layer"], "Vulkan validation layer is disabled")
            if name == "particles":
                check_particles(c, out, report)
            elif name == "station":
                check_station(c, out, report)
            elif name == "inspection":
                check_inspection(c, out, report)
            else:
                check_special(c, name, out, report)
            errors = c.logs(since_seq=0, min_severity="error", limit=50)["result"]
            report["errors"] = errors["count"]
            require(not errors["count"], errors)
        report["exit_code"] = session.exit_code
        require(session.exit_code == 0, f"Unexpected exit {session.exit_code}")
        stdout, stderr = session.read_output()
        require("Validation Error" not in stdout + stderr, f"Vulkan validation error. See {out}")


def run_demo_suite(executable: Path, renderer: str, out_dir: Path, scenario: str | None = None):
    executable = executable.resolve()
    if not executable.is_file():
        raise ValueError(f"Missing CharacterSample executable: {executable}")
    if scenario is not None and scenario not in SCENARIOS:
        raise ValueError(f"Unknown demo: {scenario}")
    out_dir = out_dir.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    report = dict(renderer=renderer, executable=str(executable), dt=DT, cases={})
    demos = executable.parent / "assets" / "demos"
    report["sha256"] = {p.name: hashlib.sha256(p.read_bytes()).hexdigest()
                        for p in [executable, *sorted(demos.glob("*.json")), *sorted(executable.parent.glob("*.shaderpack"))]}
    old = os.environ.get("GA_TEST_VK_VALIDATION")
    failures = []
    try:
        if renderer == "vulkan":
            os.environ["GA_TEST_VK_VALIDATION"] = "1"
        for name in (scenario,) if scenario else DAILY:
            out = out_dir / name
            out.mkdir(exist_ok=True)
            case = report["cases"][name] = {}
            try:
                run_case(executable, renderer, name, out, case)
                case["status"] = "passed"
            except Exception as exc:
                case.update(status="failed", error=f"{type(exc).__name__}: {exc}")
                failures.append(f"{name}: {case['error']}")
            case["images"] = sorted(p.name for p in out.glob("*.png"))
            (out_dir / "report.json").write_text(json.dumps(report, indent=2, ensure_ascii=False), encoding="utf-8")
            print(f"[demo:{renderer}:{name}] {case['status']} {case.get('error', '')}", flush=True)
    finally:
        if old is None:
            os.environ.pop("GA_TEST_VK_VALIDATION", None)
        else:
            os.environ["GA_TEST_VK_VALIDATION"] = old
    require(not failures, "\n".join(failures))
    return report
