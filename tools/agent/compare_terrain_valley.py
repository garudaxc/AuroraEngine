"""Capture both valley modes in one CharacterSample and compare identical world-space samples."""
from __future__ import annotations

import argparse
from array import array
import json
import math
from pathlib import Path
from statistics import median
import struct
import tempfile
import zlib


SIZE_M = 512
DEMOS = {"watershed": "terrain-valley", "classic": "terrain-valley-classic"}


def hillshade(heights, side, size_m, light) -> bytes:
    """Return a north-up RGB PNG of the sampled surface, with no materials or scene objects."""
    if side < 2 or len(heights) != side * side or size_m <= 0 or not math.hypot(*light):
        raise ValueError("Expected square height samples, a positive world size and a light direction")
    length = math.hypot(*light)
    lx, ly, lz = (v / length for v in light)
    step = size_m / side
    pixels = bytearray()
    for row in range(side):
        pixels.append(0)  # Unfiltered PNG row.
        north, south = max(0, row - 1), min(side - 1, row + 1)
        for col in range(side):
            west, east = max(0, col - 1), min(side - 1, col + 1)
            dx = (heights[row * side + east] - heights[row * side + west]) / ((east - west) * step)
            dy = (heights[north * side + col] - heights[south * side + col]) / ((south - north) * step)
            nz = 1 / math.sqrt(1 + dx * dx + dy * dy)
            half_lambert = .5 + .5 * (lz - dx * lx - dy * ly) * nz
            shade = round(255 * (.12 + .12 * nz + .76 * max(0, half_lambert) ** 1.5))
            pixels.extend((shade, shade, shade))

    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    header = struct.pack(">IIBBBBB", side, side, 8, 2, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) +
            chunk(b"IDAT", zlib.compress(pixels)) + chunk(b"IEND", b""))


def _sample(c, side, rock_layer):
    coords = [(i + .5) * SIZE_M / side - SIZE_M / 2 for i in range(side)]
    heights, slopes, rock, mountains = array("f"), array("f"), bytearray(), bytearray()
    for start in range(0, side, 4096 // side):
        points = [[x, -y] for y in coords[start:start + 4096 // side] for x in coords]
        masks = ["mountain", "road", "riverbank", "riverbed"]
        samples = c.terrain_sample(points, node="/Terrain", masks=masks)["result"]["samples"]
        if len(samples) != len(points) or not all(s["inside"] for s in samples):
            raise RuntimeError(f"Incomplete grid at row {start}")
        for s in samples:
            m = s["masks"]
            heights.append(s["height"])
            slopes.append(s["slope_deg"])
            rock.append(s["splat_weights"][rock_layer] > .5)
            mountains.append(m["mountain"] > .2 and m["road"] + m["riverbank"] + m["riverbed"] < .01)
    return heights, slopes, rock, mountains


def _metrics(slopes, rock, selected):
    values = [s for s, keep in zip(slopes, selected, strict=True) if keep]
    if not values:
        raise RuntimeError("No eligible mountain samples")
    return dict(count=len(values), median_slope_deg=median(values),
                slope_over_45_ratio=sum(s > 45 for s in values) / len(values),
                rock_over_half_ratio=sum(r for r, keep in zip(rock, selected, strict=True) if keep) / len(values))


def _capture(c, mode, out, side, record):
    c.terrain_flush(node="/Terrain")
    c.step(3, 1 / 60)
    terrain = c.terrain_summary(node="/Terrain", detail="full")["result"]["terrains"][0]
    record.update({k: terrain[k] for k in ("landform_mode", "seed", "features", "erosion", "height_ops",
                                          "world_size_xy", "heightmap_resolution", "splatmap_resolution", "timings_ms")})
    if terrain["landform_mode"] != mode or terrain["world_size_xy"] != [SIZE_M, SIZE_M]:
        raise RuntimeError(f"Unexpected {mode} terrain recipe")
    sun = c.scene_get_node("/SunLight")["result"]["components"]["Light"]
    record["sun"] = {k: sun[k] for k in ("direction_to_light", "color", "intensity", "cast_shadows")}
    views = record["views"] = []
    for index in range(1, 5):
        c.request("demo.view", {"index": index})
        status = c.request("demo.status")["result"]
        if (status["id"], status["view"], status["views"]) != (DEMOS[mode], index, 4):
            raise RuntimeError(status)
        shot = c.screenshot(out / f"{mode}-{index}.png", include_ui=False)["result"]
        if (shot["width"], shot["height"]) != (1280, 720) or shot["stats"]["luma_stddev"] <= 5:
            raise RuntimeError(shot)
        camera = c.camera_frustum(detail="full")["result"]
        views.append(dict(id=status["id"], view=index, viewport=camera["viewport"],
                          view_projection=camera["view_projection"]))

    grid = _sample(c, side, terrain["erosion"]["rock_layer"])
    heights = grid[0]
    record["height_range_m"] = [min(heights), max(heights)]
    (out / f"{mode}-height.f32").write_bytes(struct.pack(f"<{len(heights)}f", *heights))
    (out / f"{mode}-relief.png").write_bytes(hillshade(heights, side, SIZE_M, sun["direction_to_light"]))
    return grid


def compare(executable, renderer, out, side=512):
    if __package__:
        from .aurora_client import AuroraSession
    else:
        from aurora_client import AuroraSession

    out = Path(out).resolve()
    out.mkdir(parents=True, exist_ok=True)
    report = dict(renderer=renderer, side=side, size_m=SIZE_M, spacing_m=SIZE_M / side,
                  height_format="little-endian float32 metres, cell centres, north to south, west to east",
                  mountain_selection="classic mountain > 0.20 and road + riverbank + riverbed < 0.01")
    grids = {}
    try:
        with tempfile.TemporaryDirectory(prefix="aurora-valley-") as cwd:
            session = AuroraSession(executable, renderer=renderer, cwd=cwd, log_dir=out, startup_timeout_s=180,
                                    extra_args=["--demo", DEMOS["watershed"], "--width", "1280", "--height", "720"])
            with session as c:
                c.timeout_s = 180
                c.pause()
                c.mesh_schema(op="heightfield_to_mesh")
                c.texture_schema(recipe="rock")
                for mode, demo in DEMOS.items():
                    if mode == "classic":
                        selected = report["switch"] = c.request("demo.select", {"id": demo})["result"]
                        if selected["id"] != demo or selected["view"] != report["watershed"]["views"][-1]["view"]:
                            raise RuntimeError(f"Mode switch lost the selected view: {selected}")
                    print("Capturing", mode, flush=True)
                    grids[mode] = _capture(c, mode, out, side, report.setdefault(mode, {}))
                errors = c.logs(min_severity="error", limit=50)["result"]
                report["errors"] = errors["count"]
            report["exit_code"] = session.exit_code
            report["validation_error"] = "Validation Error" in "".join(session.read_output())
            if errors["count"] or session.exit_code != 0 or report["validation_error"]:
                raise RuntimeError(f"Check engine logs in {out}. {errors}")

        a, b = report["watershed"], report["classic"]
        keys = ("seed", "features", "erosion", "height_ops", "world_size_xy",
                "heightmap_resolution", "splatmap_resolution", "sun")
        same = report["same_inputs"] = {k: a[k] == b[k] for k in keys}
        same["views"] = all(u["viewport"] == v["viewport"] and u["view"] == v["view"] and
                            math.dist(u["view_projection"], v["view_projection"]) < 1e-4
                            for u, v in zip(a["views"], b["views"], strict=True))
        if not all(same.values()):
            raise RuntimeError(f"Comparison inputs changed: {same}")
        for mode, (_, slopes, rock, own) in grids.items():
            report[mode]["mountains"] = _metrics(slopes, rock, grids["classic"][3])
            report[mode]["own_mountains"] = _metrics(slopes, rock, own)
        delta = [x - y for x, y in zip(grids["watershed"][0], grids["classic"][0], strict=True)]
        report["height_delta_m"] = dict(mean=sum(delta) / len(delta), mean_abs=sum(map(abs, delta)) / len(delta),
                                        max_abs=max(map(abs, delta)), rms=math.sqrt(sum(x*x for x in delta) / len(delta)))
        if report["height_delta_m"]["max_abs"] == 0:
            raise RuntimeError("Identical height grids")
    finally:
        (out / "report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--character-sample", required=True, type=Path)
    parser.add_argument("--renderer", choices=("dx11", "vulkan"), required=True)
    parser.add_argument("--out-dir", required=True, type=Path)
    parser.add_argument("--side", type=int, choices=(256, 512), default=512)
    args = parser.parse_args()
    compare(args.character_sample, args.renderer, args.out_dir, args.side)
