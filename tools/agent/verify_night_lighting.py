"""Check each local light against a fixed all-on frame of the night plaza."""
from __future__ import annotations

import math
from pathlib import Path
import tempfile

from aurora_client import decode_png_rgb


LIGHTS = tuple(f"/NightLight{i}" for i in range(128))
KINDS = tuple("spot" if (i // 16 + i % 16) % 2 == 0 else "point" for i in range(128))
RING_M = (0.65, 1.15)
MIN_CHANNEL_GAIN = 6
MIN_BRIGHT_RATIO = 0.10
MIN_MEAN_OVER_CONTROL = 1.0


def _require(ok, message):
    if not ok:
        raise AssertionError(str(message))


def _rgb_band(path, width, height, first, end):
    w, h, rgb = decode_png_rgb(path, rows=(first, end))
    _require((w, h) == (width, height), f"Unexpected PNG dimensions {w}x{h}: {path}")
    return rgb


def _probes(c, width, height):
    # The overhead camera looks straight down. Project a metre beside each
    # receiver to size its ring independently of window resolution and FOV.
    points = []
    for i in range(len(LIGHTS)):
        x, y = (i % 16 - 7.5) * 3, (i // 16 - 3.5) * 3
        points.extend(([x, y, 0], [x + 1, y, 0]))
    projection = c.camera_project(points, detail="full")["result"]
    _require(not projection["stale"] and projection["count"] == len(points), "Missing projection")
    items = projection["items"]
    rings = []
    for i, path in enumerate(LIGHTS):
        center, edge = items[2*i:2*i+2]
        _require(center["in_frustum"] and edge["in_frustum"], (path, center, edge))
        cx, cy = center["pixel"]
        scale = math.dist(center["pixel"], edge["pixel"])
        # Exclude the lamp, plinth and material sample, and stay on this tile.
        inner, outer = (radius * scale for radius in RING_M)
        x0, x1 = math.floor(cx - outer), math.ceil(cx + outer)
        y0, y1 = math.floor(cy - outer), math.ceil(cy + outer)
        _require(0 <= x0 < x1 <= width and 0 <= y0 < y1 <= height, (path, center, scale))
        offsets = [3 * (y * width + x) for y in range(y0, y1) for x in range(x0, x1)
                   if inner**2 <= (x + 0.5 - cx)**2 + (y + 0.5 - cy)**2 <= outer**2]
        _require(len(offsets) >= 32, f"Too few receiver samples for {path}")
        rings.append((center["pixel"], offsets))
    return rings


def _delta(reference, off, offsets, origin=0):
    """Positive signed differences mean the enabled lamp made the surface brighter."""
    red = green = blue = bright = peak = 0
    for j in offsets:
        k = j - origin
        r = reference[j] - off[k]
        g = reference[j+1] - off[k+1]
        b = reference[j+2] - off[k+2]
        red += r
        green += g
        blue += b
        peak = max(peak, r, g, b)
        bright += max(r, g, b) >= MIN_CHANNEL_GAIN and r + g + b > 0
    return dict(mean_rgb=(red + green + blue) / (3 * len(offsets)), peak_channel=peak,
                channel_gains=[v / len(offsets) for v in (red, green, blue)],
                bright_ratio=bright / len(offsets), samples=len(offsets))


def _contributes(row):
    # Tone mapping is nonlinear. Check the ordering of the strongest and
    # weakest authored channels instead of comparing their linear RGB ratio.
    color = row["color"]
    gains = row["channel_gains"]
    return (row["mean_rgb"] >= MIN_MEAN_OVER_CONTROL + abs(row["control_mean_rgb"])
            and row["bright_ratio"] >= MIN_BRIGHT_RATIO
            and gains[color.index(max(color))] - gains[color.index(min(color))] >= MIN_CHANNEL_GAIN)


def _switch(i, enabled):
    return dict(op="set", node=LIGHTS[i], components={"Light": {"enabled": enabled}})


def _sweep(c, out, report, reference, rings, revision, palette):
    width, height, rgb = reference
    report["pixel_test"] = dict(ring_m=RING_M, control_distance_m=24,
                                min_channel_gain=MIN_CHANNEL_GAIN, min_bright_ratio=MIN_BRIGHT_RATIO,
                                min_mean_over_control=MIN_MEAN_OVER_CONTROL)
    rows = report["per_light"] = []
    weakest = report["weakest"] = {}
    with tempfile.TemporaryDirectory(dir=out) as folder:
        scratch = Path(folder) / "off.png"
        for i, path in enumerate(LIGHTS):
            # One atomic edit, always against the same fully illuminated reference.
            ops = ([_switch(i-1, True)] if i else []) + [_switch(i, False)]
            c.scene_batch(ops, compact=True, expected_revision=revision)
            c.screenshot(scratch, include_ui=False)
            response = c.render_lights(nodes=[op["node"] for op in ops], detail="full")
            revision = response["revision"]
            state = response["result"]
            lights = {light["path"]: light for light in state["lights"]}
            _require(not state["stale"] and state["forward_plus"]["local_count"] == 127
                     and lights[path]["reason"] == "disabled"
                     and (not i or (lights[LIGHTS[i-1]]["selected"]
                                    and state["render_serial"] > rows[-1]["render_serial"])), (path, state))
            center, ring = rings[i]
            # The negative control is on the same scanlines, eight columns away.
            # A whole-frame brightness change cannot stand in for local lighting.
            control = rings[i ^ 8][1]
            stride = 3 * width
            first = min(ring[0], control[0]) // stride
            end = max(ring[-1], control[-1]) // stride + 1
            band = _rgb_band(scratch, width, height, first, end)
            row = dict(node=path, type=KINDS[i], color=palette[i % 16],
                       center_px=center, render_serial=state["render_serial"],
                       control_mean_rgb=_delta(rgb, band, control, first * stride)["mean_rgb"],
                       **_delta(rgb, band, ring, first * stride))
            rows.append(row)
            kind = KINDS[i]
            if kind not in weakest or row["mean_rgb"] < weakest[kind]["mean_rgb"]:
                weakest[kind] = row
                (out / f"weakest-{kind}-off.png").write_bytes(scratch.read_bytes())
            if not _contributes(row):
                (out / f"failed-{i}-off.png").write_bytes(scratch.read_bytes())
        c.scene_batch([_switch(len(LIGHTS)-1, True)], expected_revision=revision)
    failures = [row for row in rows if not _contributes(row)]
    report["contributing_lights"] = len(rows) - len(failures)
    _require(not failures, f"{len(failures)} lights failed the local pixel test: {failures[:3]}")


def check_night_lighting(c, out, report, palette):
    """Run in the paused CharacterSample session supplied by verify_demo."""
    _require(len(palette) == 16 and len(set(map(tuple, palette))) == 16, "Expected 16 distinct colors")

    def shot(label, expected=None):
        path = out / f"{label}.png"
        image = c.screenshot(path, include_ui=False)["result"]
        stats = c.render_stats(detail="full")["result"]
        pipeline = stats["pipeline"]
        fp = pipeline["forward_plus"]
        report.setdefault("frames", {})[label] = dict(stats=image["stats"], forward_plus=fp,
                                                      render_serial=stats["render_serial"])
        _require(not stats["stale"] and pipeline["hdr"] and fp["active"]
                 and pipeline["lighting_path"] == "clustered_forward_plus", (label, pipeline))
        _require(not fp["truncated_local"] and (expected is None or fp["local_count"] == expected),
                 (label, fp))
        if expected != 0:
            _require(image["stats"]["luma_stddev"] > 5, (label, image["stats"]))
        return path

    def table():
        response = c.render_lights(detail="full")
        state = response["result"]
        lights = {v["path"]: v for v in state["lights"] if v["group"] == "local"}
        _require(not state["stale"] and set(lights) == set(LIGHTS), "Unexpected local light table")
        for i, path in enumerate(LIGHTS):
            light = lights[path]
            _require(light["type"] == KINDS[i] and light["binding"] == "table" and light["selected"],
                     light)
        _require({v["slot"] for v in lights.values()} == set(range(len(LIGHTS))), "Invalid light slots")
        return response["revision"]

    def check_demo(label, name, group, view):
        state = c.request("demo.status")["result"]
        report.setdefault("demo_status", {})[label] = state
        _require((state["id"], state["group"], state["mode"], state["view"])
                 == (name, group, "standard", view), (label, state))

    check_demo("initial", "night-lighting", "night-lighting", 1)
    simulation = c.status()["result"]["simulation"]
    _require(simulation["mode"] == "paused", simulation)
    report["paused_frame"] = simulation["frame_index"]
    shot("arcade")
    for index, label in ((3, "close"), (4, "side"), (0, "follow"), (2, "all-on")):
        view = c.request("demo.view", {"index": index})["result"]
        _require(view["view"] == index, view)
        path = shot(label, 128 if index == 2 else None)
    reference = decode_png_rgb(path)
    rings = _probes(c, *reference[:2])
    table()
    heat = report["cluster_heatmap"] = c.rhi_export_target("cluster_heatmap", out / "clusters.png")["result"]
    _require(0 <= heat["min_value"] < heat["max_value"] <= 128 and (out / "clusters.png").is_file(), heat)
    c.checkpoint_save("night")
    try:
        for mode in ("light-count", "lit"):
            c.scene_set("/PostProcess", components={"PostProcess": {"visualization_mode": mode}},
                        expected_revision=c.status()["revision"])
            if mode == "light-count":
                heatmap = decode_png_rgb(shot("light-count", 128))
                _require(heatmap != reference, "Light-count visualization did not change the image")
        disabled = set()
        for kind, enabled, label, count in (("point", False, "spots-only", 64),
                                            ("spot", False, "all-off", 0),
                                            ("point", True, "points-only", 64),
                                            ("spot", True, "all-back", 128)):
            ops = [_switch(i, enabled) for i, k in enumerate(KINDS) if k == kind]
            c.scene_batch(ops, compact=True, expected_revision=c.status()["revision"])
            if enabled:
                disabled.remove(kind)
            else:
                disabled.add(kind)
            frame = decode_png_rgb(shot(label, count))
            if count == 128:
                _require(frame == reference, "All-on image changed after group toggles")
            else:
                minimum = min(_delta(reference[2], frame[2], ring)["mean_rgb"]
                              for i, (_, ring) in enumerate(rings) if KINDS[i] in disabled)
                report["frames"][label]["min_removed_mean_rgb"] = minimum
                _require(minimum > 0, (label, minimum))
        _sweep(c, out, report, reference, rings, table(), palette)
        _require(decode_png_rgb(shot("after-sweep", 128)) == reference, "Sweep failed to restore the image")
        now = c.status()["result"]["simulation"]
        _require(now["mode"] == "paused" and now["frame_index"] == report["paused_frame"], now)
        c.request("demo.select", {"id": "baseline"})
        check_demo("baseline", "baseline", "character", 0)
        c.render_refresh()
        _require(not c.render_stats()["result"]["pipeline"]["forward_plus"]["active"], "Leaked Forward+")
    finally:
        c.checkpoint_restore("night")
    check_demo("restored", "night-lighting", "night-lighting", 2)
    _require(decode_png_rgb(shot("restored", 128)) == reference, "Checkpoint failed to restore the image")
    table()
