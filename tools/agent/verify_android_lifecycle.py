"""Verify the CharacterSample Activity, surface recreation and read-only Agent session."""
import argparse
import json
import math
from pathlib import Path
import time

from aurora_client import AndroidAdbSession
from verify_android_character import DeviceClient, PACKAGE, SOCKET, DT, require, snapshot


def wait_surface(c, ready):
    deadline = time.monotonic() + 60
    while time.monotonic() < deadline:
        host = c.status()["result"]["host"]
        if host["surface_ready"] == ready and host["resumed"] == ready:
            return host
        time.sleep(.2)
    raise AssertionError(f"surface_ready={ready} not reached: {host}")


def check_lifecycle(serial, directory):
    directory.mkdir(parents=True, exist_ok=True)
    report = {}
    for mode in ("dev", "readonly"):
        session = AndroidAdbSession(serial=serial, package=PACKAGE, socket_name=SOCKET,
                                    demo="baseline", agent_mode=mode, clear_logs=False, startup_timeout_s=90)
        with session:
            c = DeviceClient(session)
            try:
                if mode == "readonly":
                    require(c.request("demo.status")["result"]["id"] == "baseline", "Lost read access")
                    for command, args in (("demo.select", {"id": "station"}), ("sim.pause", {}),
                                          ("profiler.capture.start", {"frames": 1}),
                                          ("profiler.capture.stop", {"capture_id": 1}),
                                          ("cvar.set", {"name": "r.ForwardPlus.MaxLightsPerTile", "value": 1})):
                        response = c.request(command, args, raise_on_error=False)
                        require(response.get("error", {}).get("code") == "permission_denied", response)
                        report[command] = "permission_denied"
                else:
                    c.pause()
                    c.step(3, DT)
                    initial = report["initial"] = wait_surface(c, True)
                    w, h = initial["width"], initial["height"]
                    s = min(w/680, h/400)
                    stick = [108*s, h-160*s]
                    # Leave the virtual stick pressed when the application loses focus.
                    c.touch_drag(stick, stick, frames=100, pointer_id=0)
                    c.step(20, DT)
                    require(c.request("demo.status")["result"]["touch"]["forward"] > .9, "Stick not engaged")
                    position = c.physics_status()["result"]["character"]["position"]
                    snapshot(c, directory / "before.png")
                    session._run_adb("shell", "input", "keyevent", "KEYCODE_HOME")
                    report["background"] = wait_surface(c, False)
                    session._run_adb("shell", "am", "start", "-W", "--activity-single-top",
                                     "-n", PACKAGE + "/.MainActivity")
                    resumed = report["resumed"] = wait_surface(c, True)
                    require(resumed["device_generation"] != initial["device_generation"], resumed)
                    require(c.status()["result"]["simulation"]["mode"] == "paused", "Pause state lost")
                    c.step(2, DT)
                    state = c.request("demo.status")["result"]
                    require(state["id"] == "baseline" and not any(state["touch"].values()), state)
                    restored = c.physics_status()["result"]["character"]["position"]
                    report["displacement_m"] = math.dist(position, restored)
                    require(report["displacement_m"] < .1, report)
                    snapshot(c, directory / "after.png")
                    # Exercise the Java SurfaceView -> JNI route as well as the Agent injector.
                    point = [str(round(x)) for x in stick]
                    c.resume()
                    try:
                        session._run_adb("shell", "input", "swipe", *point, *point, "950")
                    finally:
                        c.pause()
                    c.step(2, DT)
                    moved = c.physics_status()["result"]["character"]["position"]
                    report["android_touch_m"] = math.dist(restored, moved)
                    require(report["android_touch_m"] > .25, report)
                    require(not any(c.request("demo.status")["result"]["touch"].values()), "Touch stayed active")
                errors = c.logs(min_severity="error", limit=50)["result"]
                require(not errors["count"], errors)
                pid = session._run_adb("shell", "pidof", PACKAGE).stdout.strip()
                log = session._run_adb("logcat", "-d", "--pid", pid).stdout
                (directory / f"{mode}.txt").write_text(log, encoding="utf-8")
                require("Validation Error" not in log, "Vulkan validation error")
                report[mode] = "passed"
            finally:
                session._run_adb("shell", "am", "force-stop", PACKAGE, check=False)
                (directory / "report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial")
    parser.add_argument("--out-dir", type=Path, required=True)
    args = parser.parse_args()
    check_lifecycle(args.serial, args.out_dir)
