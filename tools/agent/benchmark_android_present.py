"""Measure real Android CharacterSample presentations on the current SurfaceView."""
import argparse
import json
import math
import shlex
import time
from pathlib import Path

from aurora_client import AndroidAdbSession
from verify_android_character import PACKAGE, SOCKET, DeviceClient, _summary, device_facts, mobile_settings
from verify_demo import DT, require


def present_times(dump):
    # SurfaceFlinger latency rows are desired present, actual present and frame ready (ns).
    result = set()
    for row in dump.splitlines():
        fields = row.split()
        if len(fields) == 3 and fields[1].isdigit():
            stamp = int(fields[1])
            if 0 < stamp < (1 << 63) - 1:
                result.add(stamp)
    return sorted(result)


def measure(session, c, seconds):
    def sf(options):
        return session._run_adb("shell", "dumpsys SurfaceFlinger " + options).stdout

    def latency(name):
        return present_times(sf("--latency " + shlex.quote(name)))

    layers = [name for name in sf("--list").splitlines()
              if PACKAGE in name and name.startswith("SurfaceView")]
    require(layers, "No CharacterSample SurfaceView")
    layer = max(layers, key=lambda name: max(latency(name), default=0))
    before = max(latency(layer), default=0)
    require(before, f"Missing SurfaceFlinger timestamps for {layers}")
    initial = c.status()["result"]["simulation"]
    require(initial["mode"] == "realtime", initial)
    start = time.monotonic()
    stamps = set()
    while time.monotonic() - start < seconds:
        time.sleep(min(0.75, max(0, seconds - (time.monotonic() - start))))
        poll = latency(layer)
        require(poll and max(stamps, default=before) in poll, "Lost SurfaceFlinger sample window")
        stamps.update(t for t in poll if t > before)
    final = c.status()["result"]["simulation"]
    elapsed = time.monotonic() - start
    stamps = sorted(stamps)
    require(len(stamps) > 2, "No presentation intervals")
    intervals = [(y - x) * 1e-6 for x, y in zip(stamps, stamps[1:])]
    return dict(layer=layer, wall_seconds=elapsed, present_ns=stamps, interval_ms=_summary(intervals),
                fps=1e9 * (len(stamps) - 1) / (stamps[-1] - stamps[0]),
                engine_fps=(final["frame_index"] - initial["frame_index"]) / elapsed,
                above_34ms=sum(ms > 34 for ms in intervals), worst_ms=max(intervals))


def run(serial, name, view, seconds, out, profile="performance", *, overrides=None, expected_apk=None):
    out.mkdir(exist_ok=True, parents=True)
    session = AndroidAdbSession(serial=serial, package=PACKAGE, socket_name=SOCKET,
                                demo=name, clear_logs=False, startup_timeout_s=90)
    try:
        with session:
            c = DeviceClient(session)
            c.pause()
            facts = device_facts(session) if expected_apk else {}
            if expected_apk:
                require(facts.get("apk_sha256") == expected_apk, "Unexpected APK during presentation")
            settings = mobile_settings(c)
            c.request("demo.view", {"index": view})
            for key, value in (overrides or {}).items():
                c.cvar_set(key, value)
                require(c.cvar_describe(key)["result"]["value"] == value, (key, value))
                settings[key] = value
            if name == "ocean":
                c.cvar_set("r.Ocean.Performance", int(profile == "performance"))
            c.cvar_set("prof.Enabled", False)
            require(not c.cvar_describe("prof.Enabled")["result"]["value"], "Profiler still enabled")
            c.step(12, DT)
            host = c.status()["result"]["host"]
            pipeline = c.render_stats(detail="full")["result"]["pipeline"]
            fp = pipeline["forward_plus"]
            require(min(host["width"], host["height"]) == 1080, host)
            if name == "ocean":
                ocean = pipeline.get("ocean", {})
                require(ocean.get("active") and ocean["performance"] == (profile == "performance")
                        and ocean["detail_loaded"], pipeline)
            else:
                require(fp["active"] and fp["max_lights_per_tile"] == 4 and not fp["truncated_local"], fp)
            if (name, view) in (("night-lighting", 2), ("outdoor-lighting", 4)):
                require(fp["local_count"] == 128, fp)
            c.screenshot(out / "view.png", include_ui=False)
            def yaw():
                return c.scene_get_node("/MainCamera")["result"]["components"]["Camera"]["orbit_yaw"]

            c.resume()
            time.sleep(4)
            if view == 0:
                # Drive the actual follow camera throughout the sample, including fast devices.
                start_yaw = yaw()
                c.touch_drag([.43, .4], [.87, .4], frames=300, normalized=True)
            try:
                result = measure(session, c, seconds)
            finally:
                c.pause()
                if view == 0:
                    c.input_clear()
            if view == 0:
                result["yaw_change_rad"] = math.remainder(yaw() - start_yaw, 2 * math.pi)
                require(abs(result["yaw_change_rad"]) > .05, "Follow camera did not rotate")
                c.screenshot(out / "rotated.png", include_ui=False)
            errors = c.logs(since_seq=0, min_severity="error", limit=50)["result"]
            pid = session._run_adb("shell", "pidof", PACKAGE).stdout.strip()
            require(pid.isdigit(), "CharacterSample stopped")
            log = session._run_adb("logcat", "-d", "--pid", pid).stdout
            (out / "logcat.txt").write_text(log, encoding="utf-8")
            if name == "ocean":
                result.update(profile=profile, ocean=ocean)
            result.update(facts, host=host, scene=name, view=view, settings=settings, forward_plus=fp,
                          errors=errors, validation_errors=log.count("Validation Error"))
            (out / "report.json").write_text(json.dumps(result, indent=2), encoding="utf-8")
            print(name, view, result["fps"], result["interval_ms"], flush=True)
            require(not errors["count"] and not result["validation_errors"], str(out))
            return result
    finally:
        session._run_adb("shell", "am", "force-stop", PACKAGE, check=False)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial", required=True)
    parser.add_argument("--seconds", type=float, default=20)
    parser.add_argument("--out-dir", type=Path, required=True)
    parser.add_argument("--scenario", choices=("outdoor-lighting", "night-lighting", "ocean"))
    parser.add_argument("--ocean-profile", choices=("full", "performance", "both"), default="both")
    parser.add_argument("--ocean-view", type=int, choices=range(1, 5), default=1)
    parser.add_argument("--orbit", action="store_true", help="Rotate the follow camera for up to 300 frames")
    args = parser.parse_args()
    if not 2 <= args.seconds <= 600:
        parser.error("--seconds must be between 2 and 600")
    cases = (("outdoor-lighting", 0), ("night-lighting", 0)) if args.orbit else (
        ("outdoor-lighting", 1), ("night-lighting", 2), ("outdoor-lighting", 4), ("night-lighting", 1))
    if args.scenario == "ocean":
        if args.orbit:
            parser.error("Ocean comparisons use a fixed camera.")
        for profile in ("full", "performance"):
            if args.ocean_profile in ("both", profile):
                run(args.serial, "ocean", args.ocean_view, args.seconds,
                    args.out_dir / f"ocean-{args.ocean_view}-{profile}", profile)
    for case, index in cases:
        if not args.scenario or args.scenario == case:
            run(args.serial, case, index, args.seconds, args.out_dir / f"{case}-{index}")
