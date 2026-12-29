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


def check_ocean_lifecycle(serial, directory):
    """Recreate the native surface and verify both the sea clock and GPU resources."""
    directory.mkdir(parents=True, exist_ok=True)
    session = AndroidAdbSession(serial=serial, package=PACKAGE, socket_name=SOCKET,
                                demo="ocean", clear_logs=False, startup_timeout_s=120)
    report = {"passed": False}
    try:
        with session:
            c = DeviceClient(session)
            c.pause()
            c.request("demo.select", {"id": "ocean"})
            c.step(48, 1/30)

            def capture(name):
                c.render_refresh()
                sea = c.render_stats(detail="full")["result"]["pipeline"]["ocean"]
                require(sea["active"] and sea["detail_loaded"] and sea["waves"]["active"], sea)
                c.screenshot(directory / (name + ".png"), include_ui=False)
                report[name] = sea
                return sea

            initial = report["initial"] = wait_surface(c, True)
            before = capture("before")
            session._run_adb("shell", "input", "keyevent", "KEYCODE_HOME")
            report["background"] = wait_surface(c, False)
            session._run_adb("shell", "am", "start", "-W", "--activity-single-top",
                             "-n", PACKAGE + "/.MainActivity")
            resumed = report["resumed"] = wait_surface(c, True)
            require(resumed["device_generation"] != initial["device_generation"], resumed)
            require(c.status()["result"]["simulation"]["mode"] == "paused", "Pause state lost")
            after = capture("after")
            for field in ("time_s", "performance", "preset", "skip_bloom"):
                require(before[field] == after[field], (field, before, after))
            for index, label in enumerate(("breeze", "swell", "crossing", "storm")):
                c.scene_set("/Ocean", components={"Ocean": {"preset": index}})
                for fast in (0, 1):
                    c.cvar_set("r.Ocean.Performance", fast)
                    sea = capture(label + ("-performance" if fast else "-full"))
                    require(sea["preset"] == index and sea["performance"] == bool(fast), sea)
            c.step(2, DT)
            require(capture("advanced")["time_s"] > after["time_s"], "Stopped ocean clock")
            errors = report["errors"] = c.logs(min_severity="error", limit=50)["result"]
            pid = session._run_adb("shell", "pidof", PACKAGE).stdout.strip()
            log = session._run_adb("logcat", "-d", "--pid", pid).stdout
            (directory / "logcat.txt").write_text(log, encoding="utf-8")
            require(not errors["count"] and "Validation Error" not in log, errors)
            report["passed"] = True
    finally:
        (directory / "report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
        session._run_adb("shell", "am", "force-stop", PACKAGE, check=False)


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
    parser.add_argument("--ocean", action="store_true", help="Test the ocean demo and compare all four sea states.")
    args = parser.parse_args()
    if args.ocean:
        check_ocean_lifecycle(args.serial, args.out_dir)
    else:
        check_lifecycle(args.serial, args.out_dir)
