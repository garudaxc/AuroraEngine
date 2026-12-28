"""Exercise CharacterSample's Android touch listener through the real Agent dispatcher."""
from __future__ import annotations

import math

from aurora_client import compare_png


def check_touch(c, out, report):
    """Run from a paused baseline. Leave no queued input or changed character/camera state."""
    def require(ok, details):
        if not ok:
            raise AssertionError(str(details))

    def demo():
        return c.request("demo.status", {})["result"]

    def character():
        return c.physics_status()["result"]["character"]

    def camera():
        return c.scene_get_node("/MainCamera")["result"]["components"]["Camera"]

    def movement():
        return c.scene_get_node("/Character")["result"]["components"]["CharacterController"]["locomotion_state"]

    def advance(frames):
        c.step(frames, 1 / 60)

    def released():
        state = demo()["touch"]
        require(not any(state.values()), state)

    status = c.status()["result"]
    host = status["host"]
    w, h = host["width"], host["height"]
    require(w > 0 and h > 0 and status["simulation"]["mode"] == "paused", status)
    initial = demo()
    require(initial["id"] == "baseline" and initial["view"] == 0, initial)
    clips = initial["clips"]
    require("jump" in clips["jump"].lower() and "fall" in clips["air"].lower(), clips)
    start, orbit = character(), camera()
    require(start["has_physics"] and start["grounded"], start)
    report.update(viewport=[w, h], clips=clips)
    # The mobile HUD is anchored at the bottom corners in a 680 x 400 safe area.
    scale = min(w / 680, h / 400)
    stick = [108 * scale, h - 160 * scale]
    run = [w - 181 * scale, h - 68 * scale]
    jump = [w - 88 * scale, h - 88 * scale]
    c.input_clear()
    checkpoint = "android_touch_baseline"
    c.checkpoint_save(checkpoint)
    try:
        plain, hud = out / "touch-baseline.png", out / "touch-hud.png"
        c.screenshot(plain, include_ui=False)
        c.screenshot(hud, include_ui=True)
        report["hud_mae"] = compare_png(plain, hud)["mae"]
        require(report["hud_mae"] > .25, "Touch controls missing or leaking into a UI-free capture")

        # Hold the stick and sprint, then rotate the camera using a third pointer.
        c.touch_drag(stick, stick, frames=40, pointer_id=0)
        c.touch_drag(run, run, frames=40, pointer_id=1)
        c.touch_drag([.54, .42], [.68, .47], frames=32, pointer_id=2, normalized=True)
        advance(20)
        inputs = demo()["touch"]
        moving, rotated = character(), camera()
        report.update(active=inputs, run_m=math.dist(start["position"], moving["position"]),
                      yaw_change_rad=math.remainder(rotated["orbit_yaw"] - orbit["orbit_yaw"], 2*math.pi),
                      running_state=movement())
        require(inputs["forward"] > .9 and inputs["sprint"] and inputs["looking"], inputs)
        require(moving["grounded"] and report["run_m"] > .4 and report["running_state"] == "Run", report)
        require(abs(report["yaw_change_rad"]) > .1, report)

        c.touch_tap(*jump, pointer_id=3)
        advance(9)
        air = character()
        report.update(jump_m=air["position"][2] - moving["position"][2], airborne_state=movement())
        require(not air["grounded"] and report["jump_m"] > .35, air)
        require(report["airborne_state"] in ("JumpStart", "JumpLoop"), report)
        c.screenshot(out / "touch-jump.png", include_ui=False)
        c.input_clear()  # Cancel the three held pointers before their scheduled releases.
        released()

        c.touch_pinch([.55, .45], .14, .4, normalized=True, frames=10)
        advance(14)
        released()
        report["zoom_m"] = rotated["orbit_distance"] - camera()["orbit_distance"]
        require(report["zoom_m"] > .25, report)
        advance(30)
        landed = character()
        require(landed["grounded"] and abs(landed["position"][2] - start["position"][2]) < .05, landed)
        report["landed"] = True
    finally:
        c.input_clear()
        c.checkpoint_restore(checkpoint)
        c.render_refresh()
    released()
    restored = character()
    require(restored["grounded"] and math.dist(start["position"], restored["position"]) < .05, restored)
    final_camera = camera()
    for key in ("orbit_yaw", "orbit_pitch", "orbit_distance"):
        require(abs(final_camera[key] - orbit[key]) < .001, (key, orbit[key], final_camera[key]))
    report["restored"] = True
