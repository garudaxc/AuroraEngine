"""Compare Android CharacterSample presets or individual optimizations in one APK."""
from __future__ import annotations

import argparse
import json
from pathlib import Path

from aurora_client import AndroidAdbSession
from verify_android_character import (DeviceClient, PACKAGE, SOCKET, mobile_settings,
                                      sample_frames, DT, require, snapshot)


def variants(settings, breakdown):
    current = {key: pair["value"] for key, pair in settings.items()}
    yield "mobile", current
    if breakdown:
        toggles = {"general-material": "r.Mobile.SolidPass",
                   "bitmasks": "r.ForwardPlus.CompactIndices",
                   "rebuild": "r.ForwardPlus.ReuseMasks"}
        for name, key in toggles.items():
            require(current[key] is True, f"{key} must be enabled in mobile.cfg")
            yield name, {**current, key: False}
        yield "all-three-off", {**current, **dict.fromkeys(toggles.values(), False)}
    else:
        yield "desktop", {key: pair["default"] for key, pair in settings.items()}
    yield "repeat", current


def compare(serial, directory, name, frames, breakdown=False):
    directory.mkdir(parents=True, exist_ok=True)
    session = AndroidAdbSession(serial=serial, package=PACKAGE, socket_name=SOCKET,
                                demo=name, clear_logs=False, startup_timeout_s=150)
    report = {"scenario": name, "samples": frames, "runs": {}}
    with session:
        c = DeviceClient(session)
        c.pause()
        c.step(3, DT)
        report["host"] = c.status()["result"]["host"]
        settings = report["settings"] = mobile_settings(c)
        c.checkpoint_save("benchmark")
        try:
            previous = {key: pair["value"] for key, pair in settings.items()}
            for label, values in variants(settings, breakdown):
                out = directory / label
                out.mkdir(exist_ok=True)
                run = report["runs"][label] = {"settings": values}
                for key, value in values.items():
                    if previous[key] != value:
                        c.cvar_set(key, value)
                previous = values
                c.checkpoint_restore("benchmark")
                if name == "night-lighting":
                    c.request("demo.view", {"index": 2})
                c.render_refresh()
                pipeline = run["pipeline"] = c.render_stats(detail="full")["result"]["pipeline"]
                require(pipeline["forward_plus"]["active"], pipeline)
                if breakdown:
                    fp = pipeline["forward_plus"]
                    words = 2 if values["r.ForwardPlus.CompactIndices"] else 9
                    require(fp["mask_words"] == words and fp["max_lights_per_tile"] == 4
                            and fp["local_capacity"] == 128 and not fp["truncated_local"], fp)
                if name == "outdoor-lighting":
                    require(pipeline["clouds"]["active"] and pipeline["atmosphere"]["active"]
                            and pipeline["csm"]["active"], pipeline)
                    cascades = 4 if label == "desktop" else 2
                    require(pipeline["csm"]["count"] == cascades, pipeline["csm"])
                    run["cascades"] = []
                    for index in range(cascades):
                        target = f"csm{index}"
                        depth = c.rhi_export_target(target, out / (target + ".png"))["result"]
                        require(0 <= depth["min_value"] < depth["max_value"] <= 1, depth)
                        run["cascades"].append(depth)
                else:
                    require(pipeline["forward_plus"]["local_count"] == 128, pipeline)
                snapshot(c, out / "frame.png")
                stats = session._run_adb("shell", "dumpsys", "battery").stdout.splitlines()
                run["battery"] = {k.strip(): v.strip() for line in stats if ":" in line
                                  for k, v in [line.split(":", 1)] if k.strip() in ("level", "temperature")}
                sample_frames(c, out, run, frames)
                meminfo = session._run_adb("shell", "dumpsys", "meminfo", PACKAGE).stdout
                (out / "meminfo.txt").write_text(meminfo, encoding="utf-8")
                print(name, label, run["frame"], "GPU", run["gpu"], flush=True)
            errors = report["errors"] = c.logs(min_severity="error", limit=50)["result"]
            require(not errors["count"], errors)
            pid = session._run_adb("shell", "pidof", PACKAGE).stdout.strip()
            log = session._run_adb("logcat", "-d", "--pid", pid).stdout
            (directory / "logcat.txt").write_text(log, encoding="utf-8")
            require("Validation Error" not in log, "Vulkan validation error")
        finally:
            (directory / "comparison.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
            session._run_adb("shell", "am", "force-stop", PACKAGE, check=False)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial")
    parser.add_argument("--out-dir", type=Path, required=True)
    parser.add_argument("--frames", type=int, default=60)
    parser.add_argument("--breakdown", action="store_true",
                        help="Measure each mobile optimization with unchanged resolution and 4 lights/cluster")
    parser.add_argument("--scenario", choices=("outdoor-lighting", "night-lighting"))
    args = parser.parse_args()
    if not 1 <= args.frames <= 240:
        parser.error("Specify 1–240 frames per batch")
    for scenario in ([args.scenario] if args.scenario else ("outdoor-lighting", "night-lighting")):
        compare(args.serial, args.out_dir / scenario, scenario, args.frames, args.breakdown)
