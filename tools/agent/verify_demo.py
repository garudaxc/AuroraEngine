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
from verify_night_lighting import check_night_lighting

DEMO_MODES = {
    "baseline": ("character", "standard"),
    "station": ("yard", "standard"),
    "particles": ("particles", "standard"),
    "vfx": ("vfx", "standard"),
    "ridge": ("stress", "ridge"),
    "terrain-valley": ("terrain-valley", "standard"),
    "depot": ("stress", "depot"),
    "rt-flat": ("character", "rt"),
    "projectors": ("character", "projectors"),
    "studio-reflections": ("character", "reflections"),
    "inspection": ("yard", "inspection"),
    "outdoor-lighting": ("yard", "daylight"),
    "night-lighting": ("night-lighting", "standard"),
    "ocean": ("ocean", "standard"),
}
SCENARIOS = tuple(DEMO_MODES)
DAILY = ("baseline", "station", "particles")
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


def check_vfx(c, out, report):
    """Exercise authoring, timing and final pixels independently in the packaged two-instance scene."""
    impact, fire = "/Impact", "/Fire"

    def state(node):
        return c.scene_get_node(node)["result"]["components"]["ParticleEffect"]

    def action(node, name, **args):
        c.scene_invoke(node, "ParticleEffect", name, args)

    def refresh():
        refreshed = c.render_refresh()["result"]
        stats = c.render_stats(detail="full")["result"]
        require(not stats["stale"] and stats["render_serial"] == refreshed["render_serial"], refreshed)
        require(not stats["vfx"]["warnings"], stats["vfx"])
        return stats["vfx"]

    def matches(label, path):
        delta = compare_png(path, snapshot(c, out / (label + ".png")))
        report[label] = delta
        require(delta["mae"] < .03 and delta["changed_ratio"] < .0001, (label, delta))

    example = c.vfx_schema()["result"]["example"]
    validated = c.vfx_validate(example)["result"]
    require(validated["valid"] and validated["peak_candidates"] > 0, validated)
    require(not c.vfx_validate({"version": 1, "layers": []}, raise_on_error=False)["ok"], "Accepted empty effect")

    # Keep the other emitter fixed so a layer's difference contains only its own contribution.
    action(fire, "seek", tick=78)
    action(impact, "seek", tick=12)
    stats = report["at_12"] = refresh()
    require(stats["systems"] == 2 and stats["draws"] >= 2 and stats["buffer_bytes"] > 0, stats)
    require(len({row["node_id"] for row in stats["layers"] if row["draws"]}) == 2, stats)
    frame = c.status()["result"]["simulation"]["frame_index"]
    probes = report["contributions"] = {}
    for layer, ticks in (("flash", [1]), ("ring", [6, 12, 66]), ("sparks", [9]), ("smoke", [25])):
        preview = c.vfx_preview(impact, ticks, out / layer, layer=layer)["result"]
        probes[layer] = [sample["contribution"] for sample in preview["frames"]]
        for sample in preview["frames"]:
            require(any(row["id"] == layer and row["draws"] for row in sample["solo"]["layers"])
                    == (sample["tick"] < 60), sample)
            require(not any(row["id"] == layer and row["draws"] for row in sample["muted"]["layers"]), sample)
            changed = sample["contribution"]["changed_pixels"]
            require(changed > 8 if sample["tick"] < 60 else changed == 0, (layer, sample))
    small, large, _ = probes["ring"]
    require(large["bounds_xywh"][2] > small["bounds_xywh"][2], probes["ring"])
    require(frame == c.status()["result"]["simulation"]["frame_index"], "Preview advanced the host clock")
    require(state(impact)["tick"] == 12 and state(fire)["tick"] == 78, "Preview leaked its seek")
    direct = snapshot(c, out / "seek.png")
    matches("redraw", direct)
    action(impact, "restart")
    require(state(impact)["tick"] == 0, "Restart missed tick zero")
    c.step(12, DT)
    require(state(impact)["tick"] == 12 and state(fire)["tick"] == 78, "Independent playback drift")
    matches("replay", direct)

    # Save while isolating a layer. Reload must restore the full effect and both clocks.
    saved = out / "scene.json"
    action(impact, "isolate", solo="ring")
    c.scene_save(saved)
    doc = json.loads(saved.read_text(encoding="utf-8"))
    definitions = doc["procedural_assets"]["effects"]
    require({"impact", "fire"} <= definitions.keys(), definitions.keys())
    report["definitions"] = {name: c.vfx_validate(definition)["result"] for name, definition in definitions.items()}
    c.scene_delete_node(impact)
    require(refresh()["systems"] == 1 and state(fire)["tick"] == 78, "Deleting one effect altered the other")
    matches("expired", out / "ring" / "000066-composite.png")
    c.scene_load(path=saved)
    restored = state(impact)
    require(restored["tick"] == 12 and not (restored["solo"] or restored["mute"]), restored)
    matches("reloaded", direct)

    # Edit a shared definition, without retriggering either instance, then exercise scene undo.
    ring = next(layer for layer in definitions["impact"]["layers"] if layer["id"] == "ring")
    ring.setdefault("curves", {})["opacity"] = [[0, 0], [1, 0]]
    c.scene_batch({"effects": {"impact": definitions["impact"]}}, expected_revision=c.status()["revision"])
    matches("edited", out / "ring" / "000012-muted.png")
    c.scene_undo()
    matches("undo", direct)

    # From above, the ring must have a transparent centre. A filled soft disc also expands.
    c.request("demo.view", {"index": 3})
    action(impact, "isolate", solo="ring")
    overhead = snapshot(c, out / "overhead.png")
    point = c.scene_get_node(impact)["result"]["world_position"]
    screen = c.camera_project([point])["result"]["items"][0]
    require(screen["in_frustum"], screen)
    x, y = (int(v) for v in screen["pixel"])
    w, h, rgb = decode_png_rgb(overhead)
    require(0 <= x < w and 0 <= y < h, screen)
    i = (y*w + x)*3
    action(impact, "isolate", mute="ring")
    action(impact, "seek", tick=66)
    c.screenshot(out / "overhead-base.png")
    base = decode_png_rgb(out / "overhead-base.png")[2]
    delta = bytes(abs(a-b) for a, b in zip(rgb, base))
    report["ring_centre"] = max(delta[i:i+3])
    report["ring_peak"] = max(delta)
    require(3 * report["ring_centre"] < report["ring_peak"], "Ring centre was filled")

    # A premultiplied layer must also attenuate a bright background.
    action(impact, "isolate")
    c.scene_create_node("BrightPlate", primitive="box", size=[12, 12, .1], transform={"position": [0, 0, -.5]},
                        base_color=[.85, .85, .85, 1], emissive=[1, 1, 1])
    plate = c.vfx_preview(impact, [25], out / "plate", layer="smoke")["result"]["frames"][0]
    report["smoke_darkening"] = plate["contribution"]["darker_pixels"]
    require(report["smoke_darkening"] > 8, plate["contribution"])
    c.scene_delete_node("/BrightPlate")
    action(impact, "seek", tick=66)
    # A soft additive disc on the clear background must fade smoothly.
    # The opaque tonemap path used to clip all fragments below alpha 0.5.
    c.request("demo.view", {"index": 4})
    action(fire, "seek", tick=118)
    action(fire, "isolate", solo="aura")
    w, h, rgb = decode_png_rgb(snapshot(c, out / "aura.png"))
    red = rgb[::3]
    peak = max(red)
    y = red.index(peak) // w
    line = red[y*w:(y+1)*w]
    edge = max(abs(a-b) for a, b in zip(line, line[1:]))
    report["aura"] = {"peak_red": peak, "max_adjacent_delta": edge}
    require(peak > 20 and 5*edge < peak, report["aura"])
    action(fire, "isolate")
    c.request("demo.view", {"index": 1})
    for tick in (89, 90, 91):
        action(fire, "seek", tick=tick)
        loop = refresh()
        require(any(row["id"] == "embers" and row["candidates"] > 1 for row in loop["layers"]), loop)
    action(fire, "stop")
    action(fire, "seek", tick=600)
    require(refresh()["draws"] == 0, "Stopped emitter failed to drain")
    c.screenshot(out / "drained.png")
    report["fire"] = compare_png(out / "expired.png", out / "drained.png")
    require(report["fire"]["changed_ratio"] > .0001, "Fire did not contribute pixels")


def check_ocean(c, out, report, *, mobile=False):
    """Run a paused, deterministic ocean sequence. Android uses stats only."""
    frames = report["ocean_frames"] = {}

    def frame(label, preset=2, fast=mobile):
        refreshed = c.render_refresh()["result"]
        stats = c.render_stats(detail="full")["result"]
        require(not stats["stale"] and stats["render_serial"] == refreshed["render_serial"], refreshed)
        require(not stats["submitted_models"] and not stats["terrain"]["count"], "Hidden geometry in ocean demo")
        p = stats["pipeline"]
        require(p["hdr"] and p["atmosphere"]["active"] and p["clouds"]["active"], p)
        sea = frames[label] = p["ocean"]
        waves = sea["waves"]
        require(sea["active"] and sea["detail_loaded"] and waves["active"], sea)
        require((waves["bands"], waves["resolution"]) == ((2, 128) if fast else (3, 256)), waves)
        # This reports the normalized spectral coefficients, not GPU readback.
        require(waves["slope_variance"] > 0 and
                math.isclose(waves["hm0_m"], waves["target_hm0_m"], rel_tol=1e-4), waves)
        require(sea["preset"] == preset and sea["performance"] == fast and sea["patches"] > 0, sea)
        require(sea["triangles"] == 2 * sea["patches"] * sea["grid"]**2, sea)
        require(math.isfinite(sea["time_s"]), sea)
        return sea["time_s"]

    def edit(**fields):
        revision = c.scene_get_node("/Ocean")["revision"]
        c.scene_set("/Ocean", components={"Ocean": fields}, expected_revision=revision)

    def ocean_crop(label):
        # Omit the entire sky and the near-horizon transition. A screenshot
        # containing only the procedural sky can still pass a luma test.
        path = snapshot(c, out / f"{label}.png")
        width, height, rgb = decode_png_rgb(path)
        return rgb[3 * width * (height * 3 // 5):3 * width * (height * 9 // 10)]

    def mae(a, b):
        require(len(a) == len(b) and a, "Inconsistent ocean crop dimensions")
        return sum(abs(x-y) for x, y in zip(a, b)) / len(a)

    first = frame("startup")
    demo = c.request("demo.select", {"id": "ocean"})["result"]
    require(demo["view"] == 1 and demo["views"] == 4 and first >= 0, demo)
    c.step(12, DT)
    before = frame("crossing")
    require(abs(before - 12*DT) < 1e-5, "Ocean clock did not reset on demo reload")
    if not mobile:
        base = ocean_crop("crossing")
        require(base == ocean_crop("paused"), "Paused redraw changed water pixels")
    require(frame("paused") == before, "A diagnostic draw advanced the ocean")
    paused = frames["paused"]["waves"]
    require(paused["dispatches"] == 0 and paused["updates"] == frames["crossing"]["waves"]["updates"], paused)
    c.checkpoint_save("open-sea")
    c.step(12, DT)
    after = frame("advanced")
    require(abs(after - before - 12*DT) < 1e-5, (before, after))
    if not mobile:
        report["motion_mae"] = mae(base, ocean_crop("advanced"))
        require(report["motion_mae"] > 0.2, "Water pixels did not move after 12 steps")

    expected_heights = ((0.15, .25), (.25, 1.8), (1.2, 1.8), (4.2, 1.6))
    for label in ("crossing", "advanced"):
        require(math.isclose(frames[label]["waves"]["target_hm0_m"], math.hypot(*expected_heights[2])), frames[label])
    # The camera and lighting are fixed. Switch presets without advancing time.
    for preset, label in ((0, "breeze"), (1, "swell"), (3, "storm")):
        edit(preset=preset)
        require(frame(label, preset) == after, "Changing weather advanced the ocean")
        require(math.isclose(frames[label]["waves"]["target_hm0_m"], math.hypot(*expected_heights[preset])),
                frames[label])
        if not mobile:
            pixels = ocean_crop(label)
            if preset == 0:
                calm = pixels
            else:
                diff = report[label + "_vs_breeze_mae"] = mae(calm, pixels)
                require(diff > 0.2, (label, diff))
    if not mobile:
        for bad in ({"preset": 4}, {"wind_tp_s": 1}, {"swell_angle_deg": -230}):
            invalid = c.scene_set("/Ocean", components={"Ocean": bad}, dry_run=True, raise_on_error=False)
            require(not invalid["ok"], ("Invalid ocean patch accepted", bad))
        edit(preset=2, performance=1, direction_deg=45, wind_hs_m=1.4, swell_tp_s=8)
        frame("performance", fast=True)
        override = frames["performance"]["waves"]
        require(abs(override["wind_hs_m"] - 1.4) < 1e-5 and override["swell_tp_s"] == 8 and
                override["wind_direction_deg"] == 45, override)
        snapshot(c, out / "performance.png")

    # Switching away clears GPU history. Measure the appearance difference
    # separately from the restored scene state and simulation clock.
    c.request("demo.select", {"id": "baseline"})
    c.render_refresh()
    require(not c.render_stats(detail="full")["result"]["pipeline"].get("ocean", {}).get("active"),
            "Ocean leaked into the baseline scene")
    c.checkpoint_restore("open-sea")
    require(abs(frame("restored") - before) < 1e-5, "Ocean clock lost on checkpoint restore")
    restored = c.scene_get_node("/Ocean")["result"]["components"]["Ocean"]
    require(restored["seed"] == 431 and restored["preset"] == 2 and restored["wind_hs_m"] == 0, restored)
    if mobile:
        return

    report["restored_mae"] = mae(base, ocean_crop("restored"))
    for index, name in ((2, "crests"), (3, "aerial"), (4, "glitter")):
        c.request("demo.view", {"index": index})
        require(abs(frame(name) - before) < 1e-5, "Moving the camera advanced the ocean")
        snapshot(c, out / f"{name}.png")
    try:
        for mode, label in enumerate(("height", "slope", "foam", "lod", "sun"), 1):
            c.cvar_set("r.Ocean.Debug", mode)
            frame(label)
            require(frames[label]["debug"] == mode, frames[label])
            c.screenshot(out / f"debug-{label}.png", include_ui=False)
    finally:
        c.cvar_set("r.Ocean.Debug", 0)
    c.request("demo.view", {"index": 1})
    enabled = ocean_crop("enabled")
    c.checkpoint_save("sky-test")
    for label, sun in (("noon", [0, .18, .984]), ("sunset", [-.2, .975, .09])):
        c.scene_set("/SunLight", components={"Light": {"direction_to_light": sun}},
                    expected_revision=c.scene_get_node("/SunLight")["revision"])
        require(abs(frame(label) - before) < 1e-5, "Lighting edit advanced the ocean")
        diff = report[label + "_lighting_mae"] = mae(enabled, ocean_crop(label))
        require(diff > 0.2, (label, diff))
    c.scene_set("/Environment", components={"Environment": {"clouds": {"coverage": .76}}},
                expected_revision=c.scene_get_node("/Environment")["revision"])
    frame("overcast")
    snapshot(c, out / "overcast.png")
    c.checkpoint_restore("sky-test")
    frame("daylight-restored")
    edit(enabled=False)
    c.render_refresh()
    require(not c.render_stats(detail="full")["result"]["pipeline"].get("ocean", {}).get("active"),
            "Disabling the component still submitted water")
    report["water_vs_sky_mae"] = mae(enabled, ocean_crop("sky-only"))
    require(report["water_vs_sky_mae"] > 1, "Water did not contribute to the visible frame")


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


def _valley_maps(c, out, masks, side=256):
    """Sample world-space thumbnails, north up. Preserve independent masks and all four splat channels."""
    import struct
    import zlib

    channels = ("grass", "soil", "gravel", "granite")
    layers = {name: bytearray() for name in [*masks, *channels]}
    rgba = bytearray()
    coords = [(i + .5) * 512 / side - 256 for i in range(side)]
    for y in range(0, side, 4096 // side):
        points = [[x, -v] for v in coords[y:y + 4096 // side] for x in coords]
        samples = c.terrain_sample(points, masks=masks)["result"]["samples"]
        require(len(samples) == len(points), "Incomplete valley preview")
        for sample in samples:
            for name in masks:
                layers[name].append(round(255 * sample["masks"][name]))
            pixel = [round(255 * w) for w in sample["splat_weights"]]
            pixel[pixel.index(max(pixel))] += 255 - sum(pixel)
            rgba.extend(pixel)
            for name, value in zip(channels, pixel, strict=True):
                layers[name].append(value)

    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    header = struct.pack(">IIBBBBB", side, side, 8, 0, 0, 0, 0)
    for name, plane in layers.items():
        rows = b"".join(b"\0" + plane[i:i + side] for i in range(0, len(plane), side))
        (out / f"map-{name}.png").write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
            + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))
    # Match the engine's row order (minY first) in the packed weight texture.
    # Its alpha is the rock weight. Use the grayscale previews to inspect it.
    stride = side * 4
    rows = b"".join(b"\0" + rgba[i:i + stride] for i in range(len(rgba) - stride, -1, -stride))
    header = struct.pack(">IIBBBBB", side, side, 8, 6, 0, 0, 0)
    (out / "splat-rgba8.png").write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
        + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))
    return {name: max(plane) for name, plane in layers.items()}


def _run_valley_road(c, points, out, report):
    """Steer the follow camera toward the next bend. Only injected controls move the actor."""
    c.request("demo.view", {"index": 0})
    c.step(4, DT)
    snapshot(c, out / "road-start.png")
    state = c.physics_status()["result"]["character"]
    require(state["has_physics"] and state["grounded"] and
            math.dist(points[0][:2], state["position"][:2]) < .5, state)
    trace = [state["position"]]
    aim = 1
    dt = 1 / 30
    frames = 0
    for _ in range(80):
        x, y = trace[-1][:2]
        if math.dist([x, y], points[-1][:2]) < 1.1:
            break
        while aim < len(points) - 1 and math.dist([x, y], points[aim][:2]) < 4.5:
            aim += 1
        dx, dy = points[aim][0] - x, points[aim][1] - y
        c.scene_set("/MainCamera", components={"Camera": {"orbit_yaw": math.atan2(dy, dx)}})
        steps = min(20, max(1, int(math.hypot(dx, dy) / (5.6 * dt))))
        c.key_hold("W", frames=steps)
        c.key_hold("Shift", frames=steps)
        c.step(steps, dt)
        frames += steps
        state = c.physics_status()["result"]["character"]
        trace.append(state["position"])
        require(state["grounded"] and not state["sliding"], state)
    c.step(12, dt)
    trace.append(c.physics_status()["result"]["character"]["position"])
    ground = c.terrain_sample([p[:2] for p in trace], masks=["road"])["result"]["samples"]
    run = report["run"] = dict(dt=dt, input_frames=frames, checkpoints=len(trace),
        distance_m=sum(math.dist(a, b) for a, b in zip(trace, trace[1:])),
        finish_error_m=math.dist(trace[-1][:2], points[-1][:2]),
        min_road_mask=min(s["masks"]["road"] for s in ground))
    snapshot(c, out / "road-finish.png")
    require(run["finish_error_m"] < 1.6 and run["min_road_mask"] > .5 and run["distance_m"] > 175, run)


def _valley_sections(c, rivers, report, *, natural, mobile):
    """Check the main channel and the tributary where it cuts across the steep eastern slope."""
    step = 1 if mobile else .5
    radius = int(16 / step)
    count = 2 * radius + 1
    probes = []
    main = (80, 52, -8, -30, -70, -110, -155, -205)
    for index, station_y in enumerate((*main, 84, 78, 72)):
        points = rivers[int(index >= len(main))]["points"]
        i = min(range(1, len(points) - 1), key=lambda j: abs(points[j][1] - station_y))
        x, y, _ = points[i]
        dx, dy = (points[i + 1][j] - points[i - 1][j] for j in (0, 1))
        scale = step / math.hypot(dx, dy)
        probes.extend([x - dy * scale * k, y + dx * scale * k] for k in range(-radius, radius + 1))
    samples = c.terrain_sample(probes, masks=["riverbed", "riverbank"])["result"]["samples"]
    require(len(samples) == len(probes), "Incomplete river sections")
    for s in samples:
        w = s["splat_weights"]
        require(s["inside"] and len(w) == 4 and min(w) >= 0 and abs(sum(w) - 1) < 1e-5, s)

    rows = report["river_sections"] = []
    banks = []
    for start in range(0, len(samples), count):
        section = samples[start:start + count]
        # Integrate coverage so sub-texel movement does not quantize the width to whole samples.
        width = sum(s["masks"]["riverbed"] for s in section) * step
        banks.extend(s["splat_weights"] for s in section
                     if s["masks"]["riverbank"] > .25 and s["masks"]["riverbed"] < .5)
        z = section[radius]["height"]
        relief = min(max(s["height"] for s in side) - z for side in (section[:radius], section[radius+1:]))
        rows.append(dict(center_xy=probes[start + radius], bed_width_m=width, lower_bank_relief_m=relief,
                         max_grade=max(abs(a["height"] - b["height"]) / step
                                       for a, b in zip(section, section[1:]))))
    widths = [row["bed_width_m"] for row in rows[:len(main)]]
    require(banks, "No riverbank samples")
    metrics = report["river_section_stats"] = dict(
        width_range_m=max(widths) - min(widths), bank_samples=len(banks),
        mixed_bank_ratio=sum(max(w) < .8 for w in banks) / len(banks),
        min_tributary_relief_m=min(row["lower_bank_relief_m"] for row in rows[len(main):]),
        bank_gravel_stddev=pstdev(w[2] for w in banks))
    if natural:
        require(min(widths) > 0 and metrics["width_range_m"] > .4
                and metrics["mixed_bank_ratio"] > .75 and metrics["bank_gravel_stddev"] > .025
                and metrics["min_tributary_relief_m"] > 0, metrics)


def _valley_paths(c, terrain, report, *, mobile):
    road, = [p for p in terrain["paths"] if p["type"] == "road"]
    rivers = sorted((p for p in terrain["paths"] if p["type"] == "river"), key=lambda p: -p["width"])
    require(len(rivers) == 2, "Missing river or tributary")
    junction = rivers[1]["points"][-1]
    report["junction_gap_m"] = min(math.dist(p, junction) for p in rivers[0]["points"])
    require(report["junction_gap_m"] < .001, "Tributary doesn't meet the main river at the same elevation")
    profiles = report["profiles"] = []
    for path in [road, *rivers]:
        points = path["points"]
        spec = terrain["features"][path["feature_index"]]
        is_road = path["type"] == "road"
        mask = "road" if is_road else "riverbed"
        layer = spec["layer" if is_road else "bed_layer"]
        require(len(points) >= 3, "Missing path profile")
        if is_road:
            grade = max(math.degrees(math.atan2(abs(b[2]-a[2]), math.dist(a[:2], b[:2])))
                        for a, b in zip(points, points[1:]))
            report["max_grade_deg"] = grade
            require(.1 < grade <= spec["max_slope_deg"] + .01, grade)
        else:
            require(all(a[2] >= b[2] - 1e-4 for a, b in zip(points, points[1:])), "Uphill river")
        # Avoid the open outlet on the outer edge of the collision grid.
        stations = points[1:-1:max(1, len(points) // 128)]
        samples = c.terrain_sample([p[:2] for p in stations], masks=[mask, "vegetation_exclusion"])["result"]["samples"]
        rays = [dict(origin=[x, y, 220], direction=[0, 0, -1]) for x, y, _ in stations]
        hits = c.physics_raycast(rays=rays, layers=["terrain"])["result"]["results"]
        require(all(h["hit"] and h["node_path"] == "/Terrain" for h in hits), mask)
        row = dict(type=path["type"], stations=len(stations),
                   min_mask=min(s["masks"][mask] for s in samples),
                   min_exclusion=min(s["masks"]["vegetation_exclusion"] for s in samples),
                   min_weight=min(s["splat_weights"][layer] for s in samples),
                   max_error_m=max(abs(s["height"] - h["point"][2]) for s, h in zip(samples, hits, strict=True)))
        profiles.append(row)
        require(row["min_mask"] > .7 and row["min_exclusion"] > .7
                and row["max_error_m"] < .001 and all(abs(sum(s["splat_weights"]) - 1) < 1e-5 for s in samples), row)
        if is_road or spec.get("profile") != "natural":
            require(row["min_weight"] > .5, row)
        if not is_road:
            weights = [s["splat_weights"] for s in samples]
            row.update(profile=spec.get("profile", "uniform"),
                       min_soil_gravel_rock=min(sum(w[1:]) for w in weights),
                       mean_soil=sum(w[layer] for w in weights) / len(weights),
                       non_pure_soil_ratio=sum(w[layer] < .95 for w in weights) / len(weights))
            row["min_depth_m"] = min(p[2] - s["height"] for p, s in zip(stations, samples, strict=True))
            require(row["min_depth_m"] > 0, row)
            if row["profile"] == "natural":
                require(row["min_soil_gravel_rock"] > .6 and row["mean_soil"] > .2
                        and row["non_pure_soil_ratio"] > .4, row)

    river_profiles = [row["profile"] for row in profiles if row["type"] == "river"]
    natural = "natural" in river_profiles
    report["routing"] = terrain["erosion"]["hydraulic"].get("routing", "d8")
    if natural or report["routing"] == "mfd":
        require(river_profiles == ["natural", "natural"] and report["routing"] == "mfd",
                (river_profiles, report["routing"]))
    _valley_sections(c, rivers, report, natural=natural, mobile=mobile)
    return road["points"]


_VALLEY_MASKS = ("mountain", "ridge", "flow", "erosion", "deposition", "road", "road_shoulder",
                 "riverbed", "riverbank", "vegetation_exclusion")
_WATERSHED_MASKS = ("channel", "divide")


def _valley_landform(c, report, *, mobile):
    """Measure relief and drainage topology even when full map exports are disabled."""
    side = 16 if mobile else 32
    coords = [(i + .5) * 512 / side - 256 for i in range(side)]
    points = [[x, y] for y in coords for x in coords]
    masks = ("mountain", "ridge", *_WATERSHED_MASKS)
    samples = c.terrain_sample(points, masks=masks)["result"]["samples"]
    require(len(samples) == len(points) and all(s["inside"] for s in samples), "Incomplete valley grid")
    heights = [s["height"] for s in samples]
    report["relief_m"] = max(heights) - min(heights)
    for name in masks:
        values = [s["masks"][name] for s in samples]
        report[name] = dict(min=min(values), max=max(values), mean=sum(values) / len(values))
        require(all(0 <= v <= 1 for v in values) and max(values) > min(values), (name, report[name]))
    require(any(s["masks"]["channel"] != s["masks"]["divide"] for s in samples), "Identical channel and divide")
    return heights


def _valley_bank_shadows(lit, unshadowed):
    """Catch false caster silhouettes on the sun-facing bank in fixed view 2."""
    w, h, shaded = decode_png_rgb(lit)
    width, height, clear = decode_png_rgb(unshadowed)
    require((width, height) == (w, h), "Mismatched shadow comparison")
    # A globally disabled shadow pass would also hide the triangles.
    require(any(clear[i] - shaded[i] > 50 for i in range(0, len(clear), 3 * 16)),
            "No directional shadow in the confluence view")
    # At 1280 x 720 these are the two small outcrops just above the bend.
    fractions = []
    for left, top, right, bottom in ((96, 144, 110, 163), (117, 163, 133, 176)):
        dark = count = 0
        for y in range(round(h * top / 720), round(h * bottom / 720)):
            for x in range(round(w * left / 1280), round(w * right / 1280)):
                i = (y * w + x) * 3
                base = sum(clear[i:i+3])
                if base > 3 * 55:
                    count += 1
                    dark += 2 * sum(shaded[i:i+3]) < base
        require(count > 0, "Expected a sunlit bank in the confluence view")
        fractions.append(dark / count)
    require(max(fractions) < .08, f"Unexpected self-shadow on river bank: {fractions}")
    return fractions


def check_terrain_valley(c, out, report, *, mobile=False):
    c.terrain_flush()
    terrain = c.terrain_summary(detail="full")["result"]["terrains"][0]
    report["terrain"] = {k: terrain[k] for k in ("world_size_xy", "heightmap_resolution", "splatmap_resolution",
                         "actual_height_range", "mask_names", "timings_ms", "estimated_vram_bytes")}
    landform = report["terrain"]["landform_mode"] = terrain.get("landform_mode")
    require(landform == "watershed", f"Expected watershed landform_mode, got {landform!r}")
    masks = _VALLEY_MASKS + _WATERSHED_MASKS
    require(terrain["world_size_xy"] == [512, 512] and set(masks) <= set(terrain["mask_names"])
            and terrain["heightmap_resolution"] == terrain["splatmap_resolution"] == 1024, report["terrain"])
    for i, label in enumerate(("valley", "confluence", "ridges", "survey"), 1):
        c.request("demo.view", {"index": i})
        snapshot(c, out / (label + ".png"))
        require(c.render_stats()["result"]["terrain"]["visible_patches"] > 0, label)
        if i == 2 and not mobile:
            c.scene_set("/SunLight", components={"Light": {"cast_shadows": False}})
            try:
                clear = snapshot(c, out / "confluence-no-shadows.png")
            finally:
                c.scene_set("/SunLight", components={"Light": {"cast_shadows": True}})
            report["bank_shadow_fractions"] = _valley_bank_shadows(out / "confluence.png", clear)
    for mode in ("slope", "terrain-lod", "lit"):
        c.scene_set("/PostProcess", components={"PostProcess": {"visualization_mode": mode}})
        if mode != "lit":
            snapshot(c, out / (mode + ".png"))

    road = _valley_paths(c, terrain, report, mobile=mobile)
    if not mobile and os.getenv("AURORA_VALLEY_PREVIEWS", "1") != "0":
        maxima = report["preview_max_u8"] = _valley_maps(c, out, masks)
        require(all(maxima.values()), maxima)
    _run_valley_road(c, road, out, report)
    c.request("demo.view", {"index": 3})
    eroded = snapshot(c, out / "erosion-on.png")
    heights = _valley_landform(c, report.setdefault("watershed", {}), mobile=mobile)
    # Replace only the two enable flags. Keep routing, material layers and all other parameters fixed.
    erosion = terrain["erosion"].copy()
    for phase in ("hydraulic", "thermal"):
        erosion[phase] = dict(erosion.get(phase, {}), enabled=False)
    c.terrain_set_recipe(node="/Terrain", erosion=erosion)
    before = snapshot(c, out / "erosion-off.png")
    report["erosion_diff"] = compare_png(eroded, before)
    require(report["erosion_diff"]["changed_ratio"] > .001, report["erosion_diff"])
    disabled = c.terrain_summary(detail="full")["result"]["terrains"][0]
    off = report["erosion_off"] = {k: disabled[k] for k in ("landform_mode", "mask_names", "timings_ms")}
    persistent = set(masks) - {"flow", "erosion", "deposition"}
    require(disabled["landform_mode"] == landform and disabled["erosion"] == erosion
            and persistent <= set(disabled["mask_names"]), off)
    unweathered = _valley_landform(c, off, mobile=mobile)
    off["mean_height_change_m"] = sum(abs(a - b) for a, b in zip(heights, unweathered, strict=True)) / len(heights)
    relief = report["watershed"]["relief_m"]
    require(.75 * relief < off["relief_m"] < 1.25 * relief and 0 < off["mean_height_change_m"] < .1 * relief, off)

    # A second rebuild restores the exact erosion recipe for a same-view mode comparison.
    c.terrain_set_recipe(node="/Terrain", landform_mode="classic", erosion=terrain["erosion"])
    classic = c.terrain_summary(detail="full")["result"]["terrains"][0]
    fallback = report["classic"] = {k: classic[k] for k in ("landform_mode", "mask_names", "timings_ms")}
    require(classic["landform_mode"] == "classic" and set(_VALLEY_MASKS) <= set(classic["mask_names"])
            and not set(_WATERSHED_MASKS).intersection(classic["mask_names"]), fallback)
    for key in ("seed", "features", "erosion"):
        require(classic[key] == terrain[key], f"Changing landform_mode also changed {key}")
    _valley_paths(c, classic, fallback, mobile=mobile)
    report["landform_diff"] = compare_png(eroded, snapshot(c, out / "classic.png"))
    require(report["landform_diff"]["changed_ratio"] > .001, report["landform_diff"])


def check_outdoor_lighting(c, out, report, *, mobile=False):
    """Inspect the first published frame and the actual GPU attachments, not only scene intent."""
    def frame(label):
        c.render_refresh()
        stats = c.render_stats(detail="full")["result"]
        pipeline = stats["pipeline"]
        report.setdefault("frames", {})[label] = pipeline
        require(pipeline["hdr"], pipeline)
        for stage in ("csm", "forward_plus", "atmosphere"):
            require(pipeline[stage]["active"], (stage, pipeline[stage], pipeline["fallback"]))
        for stage in ("atmosphere", "clouds"):
            values = pipeline[stage]
            require(values["input_revision"] == values["published_revision"], values)
        return pipeline

    def export(target, label):
        path = out / f"{label}-{target}.png"
        values = c.rhi_export_target(target, path)["result"]
        require(values["width"] and values["height"] and path.is_file(), values)
        digest = hashlib.sha256(path.read_bytes()).hexdigest()
        report.setdefault("targets", {})[path.name] = dict(values, sha256=digest)
        return digest, values["min_value"], values["max_value"]

    def edit(node, kind, **changes):
        revision = c.scene_get_node(node)["revision"]
        c.scene_set(node, components={kind: changes}, expected_revision=revision)

    def view(index):
        c.request("demo.view", {"index": index})

    wait_materials(c)
    p = frame("initial")
    cloud_width, cascades, tile = (512, 2, 512) if mobile else (2048, 4, 2048)
    require(p["clouds"]["active"] and p["clouds"]["width"] == cloud_width, p["clouds"])
    require(p["csm"]["count"] == cascades and p["csm"]["tile_size"] == tile, p["csm"])
    require(p["atmosphere"]["mip_count"] == (6 if mobile else 7), p["atmosphere"])
    require(4 < p["forward_plus"]["local_count"] <= 128, p["forward_plus"])
    c.checkpoint_save("outdoor")
    snapshot(c, out / "yard.png")
    for i in range(cascades):
        _, lo, hi = export(f"csm{i}", "yard")
        require(0 <= lo <= hi <= 1, (i, lo, hi))
        require(lo < hi, f"Empty cascade {i}")
    _, _, peak = export("cluster_heatmap", "yard")
    if mobile:
        fp = p["forward_plus"]
        require(0 < peak <= fp["max_lights_per_tile"] and not fp["truncated_local"], fp)
        work_lights = c.scene_query(path_prefix="/WorkLight", components=["Light"], count_only=True)["result"]
        require(work_lights["count"] == 128, work_lights)
    export("sky_view", "yard")
    export("aerial_transmittance15", "yard")
    count = p["clouds"]["bake_count"]
    for mode in ("light-count", "csm-level", "csm-blend", "indirect"):
        edit("/PostProcess", "PostProcess", visualization_mode=mode)
        c.render_refresh()
        shot = snapshot(c, out / f"{mode}.png")
        require(shot.is_file(), f"Missing diagnostic {mode}")
    edit("/PostProcess", "PostProcess", visualization_mode="lit")
    for i in (2, 5, 6, 4, 3):
        view(i)
        state = frame(f"view{i}")
        require(state["clouds"]["bake_count"] == count, state["clouds"])
        fp = state["forward_plus"]
        require(fp["visible_local"] == fp["local_count"] and not fp["truncated_local"], fp)
        if mobile and i == 4:
            require(fp["local_count"] == 128, fp)
        snapshot(c, out / f"view{i}.png")
    # A metallic probe must actually differ from the grey diffuse reference.
    edit("/PostProcess", "PostProcess", visualization_mode="metallic")
    c.render_refresh()
    w, h, pixels = decode_png_rgb(snapshot(c, out / "metallic.png"))
    # Vertical FOV is fixed. Scale probe offsets to the actual display aspect.
    probes = [int(w / 2 + dx * h * 16 / 9) for dx in (-.2, .2)]
    grey, metal = (pixels[3 * ((h//2)*w + x)] for x in probes)
    require(grey < 8 and metal > 247, ("Invalid probe materials", grey, metal))
    edit("/PostProcess", "PostProcess", visualization_mode="lit")
    state = frame("lit")
    lighting = state["atmosphere"]["lighting_revision"]
    fixed = ("sky_sh", *(f"sky_mip{i}" for i in range(state["atmosphere"]["mip_count"])),
             *(f"csm{i}" for i in range(cascades)),
             "aerial_transmittance15")
    before = [export(t, "before") for t in fixed]
    tr = export("cloud_transmittance", "before")
    require(0 <= tr[1] < 0.8 and 0.99 <= tr[2] <= 1, tr)

    edit("/Environment", "Environment", clouds={"coverage": 0.76})
    p = frame("denser")
    require(p["clouds"]["bake_count"] == count + 1, p["clouds"])
    require(p["atmosphere"]["lighting_revision"] == lighting, p["atmosphere"])
    require(before == [export(t, "after") for t in fixed], "Cloud-only edit changed surface lighting")
    require(tr[0] != export("cloud_transmittance", "after")[0], "No cloud density change")
    snapshot(c, out / "denser.png")
    _, _, clear_pixels = decode_png_rgb(out / "view3.png")
    _, _, dense_pixels = decode_png_rgb(out / "denser.png")
    require(clear_pixels != dense_pixels, "Editing coverage must change the visible sky")
    for x in probes:
        for y in range(h//2 - 12, h//2 + 12):
            start = 3 * (y * w + x - 12)
            require(clear_pixels[start:start + 72] == dense_pixels[start:start + 72],
                    ("Cloud edit changed probe lighting", x, y))

    view(2)
    revision = c.scene_get_node("/SunLight")["revision"]
    c.scene_batch([
        dict(op="set", node="/SunLight", components={"Light": {"direction_to_light": [0, 0.985, 0.174]}}),
        dict(op="set", node="/Environment", components={"Environment": {"clouds": {"coverage": 0.55}}}),
    ], expected_revision=revision)
    p = frame("sunset")
    require(p["clouds"]["bake_count"] == count + 2, p["clouds"])
    require(p["atmosphere"]["lighting_revision"] > lighting, p["atmosphere"])
    require(tr == export("cloud_transmittance", "sunset"), "Changing sun rotated the cloud pattern")
    require(before[0] != export("sky_sh", "sunset"), "Sun failed to update SH")
    snapshot(c, out / "sunset.png")
    c.rhi_capture_frame()
    require(frame("replay")["clouds"]["bake_count"] == count + 2, "Replay recomputed clouds")
    edit("/Environment", "Environment", clouds={"coverage": 0.0})
    require(not frame("zero")["clouds"]["active"], "Empty clouds must bypass the compute pass")
    clear = snapshot(c, out / "clear.png")
    edit("/Environment", "Environment", clouds={"enabled": False})
    frame("disabled")
    off = snapshot(c, out / "off.png")
    require(decode_png_rgb(clear) == decode_png_rgb(off), "Zero coverage changed the clear sky")
    edit("/Environment", "Environment", clouds={"enabled": True, "coverage": 0.55}, show_sky=False)
    hidden = frame("hidden")
    require(hidden["atmosphere"]["lighting_revision"] == p["atmosphere"]["lighting_revision"],
            "Hiding the sky disabled lighting")
    snapshot(c, out / "hidden.png")
    edit("/Environment", "Environment", show_sky=True)
    edit("/SunLight", "Light", direction_to_light=[0, 0.996, -0.087])
    view(1)
    frame("twilight")
    snapshot(c, out / "twilight.png")
    c.cvar_set("r.Shadow.CSM.Quality", 1)
    c.cvar_set("r.Clouds.Quality", 1)
    if mobile:
        # Exercise preset defaults independently of the explicit view capacity in mobile.cfg.
        c.cvar_set("r.ForwardPlus.MaxLocalLights", 0)
    c.cvar_set("r.ForwardPlus.Low", True)
    c.cvar_set("r.Atmosphere.Quality", 0)
    low = frame("low")
    require(low["forward_plus"]["local_capacity"] == 64 and low["forward_plus"]["truncated_local"] > 0, low)
    require(low["atmosphere"]["cube_edge"] == 32 and low["atmosphere"]["mip_count"] == 6, low)
    require(low["csm"]["count"] == 2 and low["clouds"]["width"] == (512 if mobile else 1024), low)
    c.cvar_set("r.Shadow.CSM.Quality", 1 if mobile else 2)
    c.cvar_set("r.Clouds.Quality", 1 if mobile else 2)
    if mobile:
        c.cvar_set("r.ForwardPlus.MaxLocalLights", 128)
    c.cvar_set("r.ForwardPlus.Low", False)
    c.cvar_set("r.Atmosphere.Quality", 0 if mobile else 1)
    edit("/Environment", "Environment", sun_node="/WorkLight0")
    c.render_refresh()
    invalid = c.render_stats(detail="full")["result"]["pipeline"]
    require(invalid["forward_plus"]["invalid_sun"] and not invalid["atmosphere"]["active"]
            and not invalid["clouds"]["active"] and not invalid["csm"]["active"], invalid)
    require(invalid["forward_plus"]["active"] and invalid["forward_plus"]["directional_count"] == 0, invalid)
    c.request("demo.select", {"id": "inspection"})
    c.checkpoint_restore("outdoor")
    restored = frame("restored")
    require(restored["clouds"]["width"] == cloud_width, restored["clouds"])
    require(tr == export("cloud_transmittance", "restored"), "Restored cloud field differs")


def check_projectors(c, out, report):
    # Both spheres lie inside the fifth beam. Only the left receiver shares
    # layer 32. Use mirrored regions well within the projected silhouettes.
    def shot(label, expected):
        path = snapshot(c, out / (label + ".png"))
        lights = c.render_lights(detail="full")["result"]
        fp = lights["forward_plus"]
        require(fp["local_count"] == expected and fp["directional_count"] == 0, lights)
        report[label] = fp
        return decode_png_rgb(path), lights

    full, state = shot("five", 5)
    fifth = next(item for item in state["lights"] if item["path"] == "/Fifth")
    require(fifth["slot"] == 4 and fifth["shadow_status"] == "local_atlas" and
            state["forward_plus"]["local_shadow_tiles"] == 5, state)
    c.scene_set("/Fifth", components={"Light": {"enabled": False}})
    four, _ = shot("four", 4)
    w, h, a = full
    require((w, h) == four[:2], "Mismatched viewport")
    b = four[2]

    def delta(x):
        offsets = ((j*w + i)*3 for j in range(h//2-40, h//2+40) for i in range(x-40, x+40))
        return sum(abs(a[k]-b[k]) for k in offsets) / 6400

    # projectors.json uses a 35 degree vertical FOV at 5.5 m, with each
    # sphere offset from the optical axis by 1.2 m. Support wide phones too.
    offset = round(.5 * h * 1.2 / (5.5 * math.tan(math.radians(35) / 2)))
    left, right = delta(w//2 - offset), delta(w//2 + offset)
    report.update(receiver_red_delta=left, control_red_delta=right)
    require(left > 5 and right < 1, (left, right))
    c.scene_set("/Fifth", components={"Light": {"enabled": True}})
    c.cvar_set("r.ForwardPlus.Enabled", False)
    try:
        _, fallback = shot("fallback", 4)
        excluded = next(item for item in fallback["lights"] if item["path"] == "/Fifth")
        fp = fallback["forward_plus"]
        require(not fp["active"] and fp["fallback"] == "disabled" and fp["truncated_local"] == 1 and
                fp["local_shadow_tiles"] == 0 and fp["local_shadow_size"] == 0 and
                not excluded["selected"], fallback)
    finally:
        c.cvar_set("r.ForwardPlus.Enabled", True)
    recovered, _ = shot("restored", 5)
    require(recovered == full, "Restored Forward+ differs from the initial five-light shot")


def check_studio_reflections(c, out, report, *, mobile=False):
    """Isolate each reflection source without advancing the actor or the camera."""
    frames = report["reflection_frames"] = {}
    measures = report["reflection_pixels"] = {}
    paused = c.status()["result"]["simulation"]
    require(paused["mode"] == "paused", paused)
    receiver = c.scene_get_node("/Floor")["result"]["components"]["Model"]
    require(receiver["planar_receiver"] and receiver["ssr_receiver"] and
            math.isclose(receiver["roughness"], .28, abs_tol=.001), receiver)

    def edit(node, **changes):
        revision = c.scene_get_node(node)["revision"]
        c.scene_set(node, components=changes, expected_revision=revision)

    def mode(planar, ssr):
        edit("/PostProcess", PostProcess={"reflections": {"planar": planar, "ssr": ssr}})

    def shot(label, planar=True, ssr=True):
        image = decode_png_rgb(snapshot(c, out / f"{label}.png"))
        stats = c.render_stats(detail="full")["result"]
        p = stats["pipeline"]
        require(not stats["stale"] and p["hdr"], label)
        state = frames[label] = p["reflections"]
        require(state["planar"] == planar and state["ssr"] == (ssr and not mobile)
                and not state["fallback"], (label, state))
        if planar:
            scale = .25 if mobile else .5
            require(state["draws"] > 0 and abs(state["width"] - image[0] * scale) <= 1
                    and abs(state["height"] - image[1] * scale) <= 1, (label, image[:2], state))
        else:
            require(state["draws"] == 0, (label, state))
        return image

    def measure(label, a, b, point, half_width, half_height):
        # Project virtual points below z=0 to locate the reflected objects.
        # Scale both offsets by framebuffer height to support wide phones.
        projection = c.camera_project([point])["result"]
        item = projection["items"][0]
        require(not projection["stale"] and item["in_frustum"], (label, item))
        x, y = item["pixel"]
        w, h, rgb = a
        x0, x1 = round(x - half_width*h), round(x + half_width*h)
        y0, y1 = round(y - half_height*h), round(y + half_height*h)
        require(b[:2] == (w, h) and 0 <= x0 < x1 <= w and 0 <= y0 < y1 <= h, (label, item))
        error = changed = 0
        for row in range(y0, y1):
            for i in range((row*w + x0)*3, (row*w + x1)*3, 3):
                delta = [abs(rgb[k] - b[2][k]) for k in (i, i+1, i+2)]
                error += sum(delta)
                changed += max(delta) >= 3
        n = (x1-x0)*(y1-y0)
        m = measures[label] = dict(rect=[x0, y0, x1, y1], mae=error / (3*n), changed_ratio=changed / n)
        return m

    def contributes(label, *args):
        m = measure(label, *args)
        require(m["mae"] > .25 and m["changed_ratio"] > .01, (label, m))

    # Exclude only the skinned actor from the mirror. Its primary image must
    # remain visible, and pixels below its feet must respond to the change.
    front = shot("front")
    edit("/Character", Model={"reflection_visible": False})
    without_actor = shot("no-actor-reflection")
    contributes("actor", front, without_actor, [0, 0, -.54], .09, .105)
    control = measure("actor_control", front, without_actor, [0, 0, 1.14], .05, .075)
    require(control["mae"] < 1, control)
    edit("/Character", Model={"reflection_visible": True})

    # Turning off the planar path must leave SSR available on desktop only.
    mode(False, False)
    off = shot("off", False, False)
    mode(False, True)
    screen = shot("screen-only", False)
    floor = ([-2.62, 1.21, -.71], .056, .105)
    if mobile:
        require(screen == off, "Requesting desktop SSR changed the mobile image")
    else:
        contributes("screen_floor", screen, off, *floor)
    mode(True, False)
    planar = shot("planar-only", True, False)
    contributes("planar_floor", planar, off, *floor)
    edit("/PostProcess", PostProcess={"reflections": {"filter_strength": 0}})
    sharp = shot("unfiltered", True, False)
    contributes("rough_filter", planar, sharp, *floor)
    edit("/PostProcess", PostProcess={"reflections": {"filter_strength": 1}})

    c.request("demo.view", {"index": 3})
    outside = shot("offscreen", True, False)
    # The lowest front edge is already above this view's top boundary.
    edge = c.camera_project([[-2.62, 1.19, .105]])["result"]["items"][0]
    require(not edge["in_frustum"] and edge["pixel"][1] < 0, edge)
    edit("/AmberPanel", Model={"reflection_visible": False})
    hidden = shot("offscreen-excluded", True, False)
    contributes("offscreen_panel", outside, hidden, [-2.62, 1.21, -1.13], .075, .15)
    edit("/AmberPanel", Model={"reflection_visible": True})

    if not mobile:
        c.request("demo.view", {"index": 4})
        without_ssr = shot("plinth-planar", True, False)
    mode(True, True)
    if not mobile:
        with_ssr = shot("plinth-both")
        contributes("screen_prop", with_ssr, without_ssr, [1.38, .48, .55], .21, .25)
    c.request("demo.view", {"index": 2})
    shot("grazing")
    c.request("demo.view", {"index": 1})
    require(shot("restored") == front, "Restoring settings changed the paused studio")
    require(c.status()["result"]["simulation"]["frame_index"] == paused["frame_index"],
            "Reflection diagnostics advanced the animation")
    if not mobile:
        # An independent moving-pose test catches stale mirror geometry.
        c.key_hold("D", frames=16)
        c.step(17, DT)
        walk = c.physics_status()["result"]["character"]["position"]
        require(abs(walk[0]) > .15, walk)
        moving = shot("moving")
        edit("/Character", Model={"reflection_visible": False})
        excluded = shot("moving-excluded")
        contributes("moving_actor", moving, excluded, [walk[0], walk[1], -.46], .09, .10)
        edit("/Character", Model={"reflection_visible": True})
    c.request("demo.select", {"id": "baseline"})
    c.render_refresh()
    baseline = c.render_stats(detail="full")["result"]["pipeline"].get("reflections", {})
    require(not baseline.get("planar") and not baseline.get("ssr"), baseline)


def run_case(executable, renderer, name, out, report):
    if name == "baseline":
        report.update(run_character_playthrough(executable, renderer, out))
        return
    with tempfile.TemporaryDirectory(prefix="aurora-demo-") as empty:
        session = AuroraSession(executable, renderer=renderer, agent_mode="dev", headless=True,
                                extra_args=["--demo", name, "--width", "1280", "--height", "720"],
                                cwd=empty, log_dir=out, startup_timeout_s=120 if name == "terrain-valley" else 90)
        with session as c:
            c.pause()
            c.step(3, DT)
            demo = report["demo"] = c.request("demo.status")["result"]
            require(demo["id"] == name and (demo["group"], demo["mode"]) == DEMO_MODES[name], demo)
            if renderer == "vulkan":
                report["validation_layer"] = c.cvar_describe("r.Vulkan.ValidationLayer")["result"]["value"]
                require(report["validation_layer"], "Vulkan validation layer is disabled")
            if name == "particles":
                check_particles(c, out, report)
            elif name == "vfx":
                check_vfx(c, out, report)
            elif name == "station":
                check_station(c, out, report)
            elif name == "terrain-valley":
                check_terrain_valley(c, out, report)
            elif name == "ocean":
                check_ocean(c, out, report)
            elif name == "projectors":
                check_projectors(c, out, report)
            elif name == "studio-reflections":
                check_studio_reflections(c, out, report)
            elif name == "outdoor-lighting":
                check_outdoor_lighting(c, out, report)
            elif name == "night-lighting":
                recipe = executable.parent / "assets" / "demos" / "night-lighting.json"
                palette = json.loads(recipe.read_text(encoding="utf-8"))["rig"]["palette"]
                check_night_lighting(c, out, report, palette)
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
                        for p in [executable, *sorted(demos.glob("*.json")), *sorted(demos.glob("ocean-*.ktx2")),
                                  *sorted(executable.parent.glob("*.shaderpack"))]}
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
