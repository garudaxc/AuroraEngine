"""Run CharacterSample acceptance cases on a debuggable APK via the Android Agent."""
from __future__ import annotations

import configparser
import json
import math
import traceback
from pathlib import Path
from statistics import median

from aurora_client import AndroidAdbSession, decode_png_rgb
from verify_android_touch import check_touch
from verify_demo import (DEMO_MODES, DT, check_inspection, check_outdoor_lighting,
                         check_particles, check_projectors, check_special, check_station,
                         require, snapshot)
from verify_night_lighting import check_night_lighting

PACKAGE = "com.gaengine.character"
SOCKET = "aurora_character"
MOBILE = ("baseline", "station", "particles", "inspection", "outdoor-lighting", "night-lighting")
DATA = Path(__file__).resolve().parents[2] / "dev/data/sample/character"


class DeviceClient:
    """Reuse desktop assertions, overwriting a single capture in the app's cache."""
    def __init__(self, session):
        self.session = session
        self.remote = session._remote_output_path("character-acceptance.png")

    def __getattr__(self, name):
        return getattr(self.session.client, name)

    def _pull(self, response, dest):
        info = response["result"]
        path = self.session.pull_file(info.get("output") or self.remote, dest)
        with path.open("rb") as image:
            require(image.read(8) == b"\x89PNG\r\n\x1a\n", f"Invalid device readback {dest}")
        info["local_output"] = str(path)
        return response

    def screenshot(self, path, *, include_ui=False):
        return self._pull(self.session.client.screenshot(self.remote, include_ui=include_ui,
                                                         resolve_local=False), path)

    def rhi_export_target(self, attachment, output_path):
        return self._pull(self.session.client.rhi_export_target(attachment, self.remote,
                                                                resolve_local=False), output_path)


def _summary(samples):
    if not samples:
        return None
    return dict(n=len(samples), median_ms=median(samples), p95_ms=sorted(samples)[math.ceil(.95*len(samples))-1])


def mobile_settings(c):
    config = configparser.ConfigParser()
    config.optionxform = str
    config.read(DATA / "mobile.cfg", encoding="utf-8")
    settings = {}
    for key, value in config["ConsoleVariables"].items():
        setting = c.cvar_describe(key)["result"]
        require(setting["value"] == json.loads(value), f"Installed APK differs from mobile.cfg for {key}: {setting}")
        settings[key] = {"value": setting["value"], "default": setting["default"]}
    return settings


def sample_frames(c, out, report, count=60):
    before = c.cvar_describe("prof.Enabled")["result"]["value"]
    c.cvar_set("prof.Enabled", True)
    try:
        c.step(12, DT)
        frames = c.step(count, DT, timings=True)["result"]["frame_timings"]
        require(len(frames) == count, "Missing CPU frame samples")
        (out / "timings.json").write_text(json.dumps(frames, indent=2), encoding="utf-8")
        report["frame"] = _summary([f["frame_time_ms"] for f in frames])
        report["gpu"] = _summary([g["ms"] for f in frames for g in f["gpu_stages"]
                                  if g["name"] == "Frame" and g["ms"] > 0])
    finally:
        c.cvar_set("prof.Enabled", before)


def check_latch(c, report):
    """Continue the mid-swing checkpoint restored by check_inspection."""
    cargo = next(i["instance_id"] for i in c.motion_status()["result"]["instances"]
                 if i["asset"] == "cargo_motion")
    c.key_tap("Tab")
    c.step(2, DT)
    c.key_tap("E")
    c.step(72, DT)
    swing = c.motion_inspect(cargo)["result"]["drivers"]["swing"]
    require(swing["position"] == 0 and not swing["blocked"], swing)
    events = c.motion_events(instance_id=cargo)["result"]["events"]
    latches = [event for event in events if event["event_id"] == "latched"]
    require(len(latches) == 1, events)
    event = report["latch"] = latches[0]
    require(event["instance_id"] == cargo and event["tick"] > 0 and event["source_path"]
            and event["cue"] == "metal_latch", event)


def check_cluster_encoding(c, out, report):
    # The night sweep leaves the restored 128-light view paused. Keep the same
    # simulation frame so moving geometry cannot contaminate the comparison.
    key = "r.ForwardPlus.CompactIndices"
    reference = decode_png_rgb(out / "restored.png")
    words = report["encoding_words"] = {}
    try:
        for compact, expected, label in ((False, 9, "bitmask"), (True, 2, "compact")):
            c.cvar_set(key, compact)
            c.render_refresh()
            path = out / f"{label}.png"
            c.screenshot(path, include_ui=False)
            stats = c.render_stats(detail="full")["result"]
            fp = stats["pipeline"]["forward_plus"]
            words[label] = fp["mask_words"]
            require(not stats["stale"] and fp["active"] and fp["local_count"] == 128
                    and fp["max_lights_per_tile"] == 4 and words[label] == expected, fp)
            require(decode_png_rgb(path) == reference, f"Night lighting changed with {label} indices")
    finally:
        c.cvar_set(key, True)  # mobile_settings verified the installed default.


def _run_case(c, name, out, report):
    demo = report["demo"] = c.request("demo.status")["result"]
    require(demo["id"] == name and (demo["group"], demo["mode"]) == DEMO_MODES[name], demo)
    report["initial_pipeline"] = c.render_stats(detail="full")["result"]["pipeline"]
    if name in ("outdoor-lighting", "night-lighting", "projectors"):
        width, height = report["host"]["width"], report["host"]["height"]
        require(min(width, height) == 1080, report["host"])
        fp = report["initial_pipeline"]["forward_plus"]
        require(fp["active"] and fp["local_capacity"] == 128 and not fp["truncated_local"]
                and fp["grid"] == [math.ceil(width / 32), math.ceil(height / 32), 16]
                and fp["max_lights_per_tile"] == 4 and fp["mask_words"] == 2, fp)
        if name == "outdoor-lighting":
            csm = report["initial_pipeline"]["csm"]
            require(csm["pcf_samples"] == 4, csm)
    if name == "baseline":
        snapshot(c, out / "baseline.png")
        check_touch(c, out, report.setdefault("touch", {}))
    elif name == "station":
        check_station(c, out, report)
    elif name == "particles":
        check_particles(c, out, report)
    elif name == "inspection":
        check_inspection(c, out, report)
        check_latch(c, report)
    elif name == "outdoor-lighting":
        check_outdoor_lighting(c, out, report, mobile=True)
    elif name == "projectors":
        check_projectors(c, out, report)
    elif name == "night-lighting":
        recipe = DATA / "demos/night-lighting.json"
        palette = json.loads(recipe.read_text(encoding="utf-8"))["rig"]["palette"]
        check_night_lighting(c, out, report, palette)
        require(report["contributing_lights"] == 128, "Some lamps lost their lit regions")
        require(report["cluster_heatmap"]["max_value"] <= 4, report["cluster_heatmap"])
        check_cluster_encoding(c, out, report)
    elif name in ("ridge", "depot", "rt-flat"):
        check_special(c, name, out, report)
    else:
        raise AssertionError(f"Missing Android acceptance checks for {name}")
    # Restore the initial recipe before measuring. Night view 2 contains every lamp.
    c.request("demo.select", {"id": name})
    c.step(3, DT)
    if name == "night-lighting":
        c.request("demo.view", {"index": 2})
    sample_frames(c, out, report)


def run_android_character_suite(serial, out_dir, scenario=None):
    failures = []
    for name in ((scenario,) if scenario else MOBILE):
        out = Path(out_dir).resolve() / name
        out.mkdir(parents=True, exist_ok=True)
        session = AndroidAdbSession(serial=serial, package=PACKAGE, socket_name=SOCKET,
                                    demo=name, clear_logs=False, startup_timeout_s=90)
        report = dict(scenario=name, passed=False)
        print(f"Android CharacterSample {name}", flush=True)
        try:
            with session:
                c = DeviceClient(session)
                c.pause()
                c.step(3, DT)
                report["host"] = c.status()["result"]["host"]
                try:
                    if name in ("baseline", "night-lighting", "outdoor-lighting"):
                        report["settings"] = mobile_settings(c)
                    _run_case(c, name, out, report)
                finally:
                    errors = c.logs(since_seq=0, min_severity="error", limit=50)["result"]
                    report["errors"] = errors
                require(not errors["count"], errors)
                pid = session._run_adb("shell", "pidof", PACKAGE).stdout.strip()
                require(pid.isdigit(), "CharacterSample stopped")
                log = session._run_adb("logcat", "-d", "--pid", pid).stdout
                (out / "logcat.txt").write_text(log, encoding="utf-8")
                require("Validation Error" not in log, "Vulkan validation error")
                report["passed"] = True
                print(name, report["frame"], "GPU", report["gpu"], flush=True)
        except Exception as exc:
            report["failure"] = traceback.format_exc()
            print(name, str(exc)[:500], flush=True)
            failures.append(name)
        finally:
            session._run_adb("shell", "am", "force-stop", PACKAGE, check=False)
            (out / "report.json").write_text(json.dumps(report, indent=2, ensure_ascii=False), encoding="utf-8")
    require(not failures, f"Android failures {failures}. See {out_dir}")
