"""Host-side particle authoring tools. Only capture uses an engine connection."""

from __future__ import annotations

from contextlib import ExitStack
import json
from pathlib import Path
import struct
import zlib


def _ticks(values):
    values = list(values)
    if (not values or any(type(t) is not int or not 0 <= t <= 0xffffffff for t in values)
            or any(b <= a for a, b in zip(values, values[1:]))):
        raise ValueError("Expected increasing unsigned 32-bit integer ticks")
    return values


def _read(path, crop=None):
    # Import lazily so aurora_client can expose compare without loading a second copy of the SDK.
    if __package__:
        from .aurora_client import decode_png_rgb
    else:
        from aurora_client import decode_png_rgb
    w, h, rgb = decode_png_rgb(path)
    if crop is None:
        return w, h, rgb
    if len(crop) != 4 or any(type(v) is not int for v in crop):
        raise ValueError("Expected crop (x, y, width, height) in pixels")
    x, y, cw, ch = crop
    if not (0 <= x < x + cw <= w and 0 <= y < y + ch <= h):
        raise ValueError(f"Crop {crop} outside {w}x{h}: {path}")
    return cw, ch, b"".join(rgb[i:i + 3*cw] for i in range(3*(y*w+x), 3*((y+ch)*w+x), 3*w))


def _write(path, image):
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    w, h, rgb = image
    header = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    rows = b"".join(b"\0" + rgb[i:i + w*3] for i in range(0, len(rgb), w*3))
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
                     + chunk(b"IDAT", zlib.compress(rows, 3)) + chunk(b"IEND", b""))


def _difference(image, base, threshold):
    """Measure display RGB changes in a registered crop, including darkening and post effects."""
    w, h, rgb = image
    if base is None:
        delta = rgb
    else:
        if base[:2] != (w, h):
            raise ValueError(f"Align PNGs or crop to equal dimensions: {w}x{h} vs {base[0]}x{base[1]}")
        delta = bytes(abs(a-b) for a, b in zip(rgb, base[2]))
    top, left, right, bottom = h, w, 0, 0
    count = sx = sy = r = g = b = darker = 0
    for i in range(0, len(delta), 3):
        if delta[i] < threshold and delta[i+1] < threshold and delta[i+2] < threshold:
            continue
        y, x = divmod(i//3, w)
        top, left, right, bottom = min(top, y), min(left, x), max(right, x), max(bottom, y)
        count += 1
        sx += x
        sy += y
        r += rgb[i]
        g += rgb[i+1]
        b += rgb[i+2]
        if base is not None and sum(rgb[i:i+3]) < sum(base[2][i:i+3]):
            darker += 1
    metrics = dict(mae=sum(delta) / len(delta), max_diff=max(delta), changed_pixels=count,
                   darker_pixels=darker, changed_ratio=count / (w*h),
                   bounds_xywh=[left, top, right-left+1, bottom-top+1] if count else None,
                   centroid=[sx/count, sy/count] if count else None,
                   mean_rgb=[r/count, g/count, b/count] if count else None)
    return (w, h, delta), metrics


def _thumbnail(image):
    w, h, rgb = image
    step = max(1, (w+287)//288, (h+161)//162)
    if step == 1:
        return image
    data = b"".join(rgb[i:i+3] for y in range(0, h, step) for i in range(y*w*3, (y+1)*w*3, step*3))
    return (w+step-1)//step, (h+step-1)//step, data


def _timeline(path, columns, ticks):
    """Stack views vertically per tick, with a small numeric header. Wrap after six columns."""
    digits = ("75557", "26227", "71747", "71717", "55711", "74717", "74757", "71111", "75757", "75717")
    w, h = columns[0][0][:2]
    nx = min(6, len(columns))
    cw = max(w, 8*len(str(ticks[-1]))) + 4
    ch = 18 + (h+4)*len(columns[0])
    width, height = nx*cw, ((len(columns)+nx-1)//nx)*ch
    sheet = bytearray(b"\x16\x1b\x22") * (width*height)
    for index, (column, tick) in enumerate(zip(columns, ticks)):
        x, y = index % nx * cw + 2, index // nx * ch
        for j, digit in enumerate(str(tick)):
            for v, bits in enumerate(digits[int(digit)]):
                for u in range(3):
                    if int(bits) & (4 >> u):
                        for line in (0, 1):
                            i = 3*((y+4+2*v+line)*width + x+8*j+2*u)
                            sheet[i:i+6] = b"\xdf" * 6
        for row, (tw, th, rgb) in enumerate(column):
            if (tw, th) != (w, h):
                raise ValueError("Viewport dimensions changed during capture")
            for dy in range(h):
                i = ((y+18+row*(h+4)+dy)*width+x)*3
                sheet[i:i+w*3] = rgb[dy*w*3:(dy+1)*w*3]
    _write(path, (width, height, sheet))


def _finish(out, name, report, columns):
    strip = out / (name + ".png")
    manifest = out / (name + ".json")
    _timeline(strip, columns, [frame["tick"] for frame in report["frames"]])
    report.update(timeline=str(strip), manifest=str(manifest))
    manifest.write_text(json.dumps(report, ensure_ascii=False, indent=2, allow_nan=False) + "\n", encoding="utf-8")
    return {"ok": True, "result": report}


def preview(client, node, ticks, out_dir, layer, capture):
    """Sample one instance without stepping any simulation. Restore state even on capture failure."""
    ticks = _ticks(ticks)
    if layer is not None and (not isinstance(layer, str) or not layer.strip()):
        raise ValueError("Expected a non-empty layer id")
    out = Path(out_dir).resolve()
    out.mkdir(exist_ok=True, parents=True)
    settings = {"composite": {}}
    if layer:
        settings.update(solo={"solo": layer}, muted={"mute": layer})
    status = client.status()["result"]
    frames = []
    camera = None
    with ExitStack() as restore:
        if status["simulation"]["mode"] == "realtime":
            client.pause()
            restore.callback(client.resume)
        target = client.scene_get_node(node)["result"]
        state = target["components"].get("ParticleEffect")
        if not state or not state["enabled"] or not target.get("active", True):
            raise ValueError(f"{node} needs an enabled ParticleEffect")
        target_id = target["id"]

        def invoke(action, args):
            client.scene_invoke(target_id, "ParticleEffect", action, args)

        restore.callback(client.render_refresh)
        restore.callback(invoke, "seek", dict(tick=state["tick"], paused=state["paused"]))
        restore.callback(invoke, "isolate", {k: state[k] for k in ("solo", "mute") if state.get(k)})
        for tick in ticks:
            invoke("seek", {"tick": tick})
            frame = {"tick": tick}
            for key, filters in settings.items():
                invoke("isolate", filters)
                path = out / f"{tick:06d}-{key}.png"
                capture(path, include_ui=False)
                stats = client.render_stats(detail="full")["result"]
                if "vfx" not in stats:
                    raise ValueError("Target does not expose render.stats.vfx")
                layers = [row for row in stats["vfx"]["layers"] if row["node_id"] == target_id]
                failures = [row for row in stats["vfx"]["layers"] if row.get("error")]
                if failures:
                    raise ValueError(f"VFX render errors: {failures}")
                if not layers or stats["stale"] or any(row["tick"] != tick for row in layers):
                    raise ValueError(f"Stale VFX capture at {tick}: {stats['render_serial']}")
                view = client.camera_frustum()["result"]
                current = {k: view[k] for k in ("viewport", "view_projection")}
                if camera is not None and camera != current:
                    raise ValueError("Camera moved during VFX capture")
                camera = current
                frame[key] = dict(path=str(path), render_serial=stats["render_serial"], layers=layers)
            frames.append(frame)
    errors = client.logs(since_seq=status["latest_log_seq"], min_severity="error")["result"]
    if errors["count"]:
        raise ValueError(f"Engine errors during preview: {errors}")
    columns = []
    for frame in frames:
        images = [_read(frame[key]["path"]) for key in settings]
        if layer:
            delta, frame["contribution"] = _difference(images[0], images[2], 3)
            path = out / f"{frame['tick']:06d}-difference.png"
            _write(path, delta)
            frame["difference"] = str(path)
            images.append(delta)
        columns.append([_thumbnail(image) for image in images])
    report = dict(node=node, effect=state["effect"], seed=state["seed"], layer=layer, frames=frames,
                  camera=camera, world_position=target.get("world_position"), initial_state=state,
                  rows=list(settings) + (["difference"] if layer else []))
    return _finish(out, "preview", report, columns)


def compare(reference, actual, out_dir, *, ticks=None, threshold=8, reference_crop=None, actual_crop=None,
            reference_background=None, actual_background=None):
    """Compare aligned PNGs offline. Supply clean plates for non-black backgrounds."""
    def paths(value):
        return [Path(value)] if isinstance(value, (str, Path)) else list(map(Path, value))

    ref, local = paths(reference), paths(actual)
    ticks = _ticks(range(len(ref)) if ticks is None else ticks)
    if len(ref) != len(local) or len(ticks) != len(ref):
        raise ValueError("Provide one reference and one actual image per tick")
    if type(threshold) is not int or not 1 <= threshold <= 255:
        raise ValueError("threshold must be in [1, 255]")
    out = Path(out_dir).resolve()
    inputs = ref + local + [Path(p) for p in (reference_background, actual_background) if p]
    if any(p.resolve() in (out/"compare.png", out/"compare.json") for p in inputs):
        raise ValueError("Choose a separate output directory to preserve the source images")
    out.mkdir(exist_ok=True, parents=True)
    ref_bg = _read(reference_background, reference_crop) if reference_background else None
    local_bg = _read(actual_background, actual_crop) if actual_background else None
    frames, columns = [], []
    report = dict(frames=frames, threshold=threshold, rows=["reference", "actual", "difference"],
                  reference_crop=reference_crop, actual_crop=actual_crop,
                  reference_background=str(reference_background or "assumed_black"),
                  actual_background=str(actual_background or "assumed_black"))
    for tick, reference_path, actual_path in zip(ticks, ref, local):
        a, b = _read(reference_path, reference_crop), _read(actual_path, actual_crop)
        delta, difference = _difference(b, a, threshold)
        frames.append(dict(tick=tick, reference_path=str(reference_path), actual_path=str(actual_path),
                           reference=_difference(a, ref_bg, threshold)[1], actual=_difference(b, local_bg, threshold)[1],
                           difference=difference))
        columns.append([_thumbnail(image) for image in (a, b, delta)])
    for side in ("reference", "actual"):
        visible = [frame for frame in frames if frame[side]["changed_pixels"]]
        report[side] = dict(peak_tick=max(visible, key=lambda f: f[side]["mae"])["tick"] if visible else None,
                            first_visible_tick=visible[0]["tick"] if visible else None,
                            last_visible_tick=visible[-1]["tick"] if visible else None)
    return _finish(out, "compare", report, columns)
