"""Bake the ocean micro-slope and foam texture using the desktop TextureGen shader pack.

From the repository root, run
    python -B tools/agent/bake_ocean_detail.py --exe Binaries/Character-vk-release/CharacterSample.exe
Use --check to compare the baked bytes to the installed asset. Reproducibility is
tested on a fixed backend, GPU and driver because the graph uses floating point.
"""
import argparse
import hashlib
import json
import math
import struct
from pathlib import Path

from aurora_client import AuroraSession, decode_png_rgb

ROOT = Path(__file__).resolve().parents[2]
RECIPE = ROOT / "dev/data/sample/character/demos/ocean-detail.json"


def generate(client, folder, recipe):
    size = recipe["resolution"]
    if recipe["version"] != 1 or not 2 <= size <= 2048 or size & (size - 1):
        raise ValueError("Expected a v1 ocean recipe with power-of-two resolution")

    def read_output(channel, encoding):
        node = recipe["channels"][channel]
        path = folder / (channel + ".png")
        source = dict(graph=recipe["graph"], graph_node=node, tileable=True)
        result = client.texture_validate(**source)["result"]
        if not result["valid"] or result.get("missing_inputs"):
            raise ValueError(result)
        stats = client.texture_preview(path, resolution=size, seed=recipe["seed"], **source)["result"]
        width, height, pixels = decode_png_rgb(path)
        if (width, height, stats["encoding"]) != (size, size, encoding):
            raise ValueError(f"Invalid TextureGen data or encoding for {node}")
        return pixels

    # NormalFromHeight(flip_y=true) returns normalize(-dh/du, -dh/dv, 1).
    # Decode signed slopes before mip filtering. Ocean textures use XY directly.
    normal = read_output("rg", "normal_unorm")
    packed = bytearray(size * size * 4)
    for axis in (0, 1):
        slopes = [(255 - 2*c) / (2*z - 255) for c, z in zip(normal[axis::3], normal[2::3])]
        mean = sum(slopes) / len(slopes)
        rms = math.sqrt(sum((s - mean)**2 for s in slopes) / len(slopes))
        if rms < 1e-5 or min(normal[2::3]) < 132:
            raise ValueError("Degenerate or near-vertical micro-slope")
        scale = recipe["slope_rms"] / rms
        packed[axis::4] = bytes(max(0, min(255, round(127.5 * (1 + (s-mean)*scale)))) for s in slopes)
    packed[2::4] = read_output("b", "linear")[::3]
    packed[3::4] = read_output("a", "linear")[::3]
    return packed


def linear_ktx2(pixels, size):
    """Mirror EncodeLinearKtx2's RGBA8 header, DFD and smallest-level-first packing."""
    levels = [pixels]
    edge = size
    while edge > 1:
        # Equal-area filter, no gamma, alpha weighting or normal renormalization.
        # Accumulate integer sums so small mips retain the mean of the source.
        stride = edge*4
        pixels = [pixels[i] + pixels[i+4] + pixels[i+stride] + pixels[i+stride+4]
                  for y in range(0, edge, 2) for x in range(0, edge, 2)
                  for i in range(y*stride + x*4, y*stride + x*4 + 4)]
        edge //= 2
        count = (size // edge)**2
        levels.append(bytes(round(value / count) for value in pixels))
    descriptor = 80 + len(levels) * 24
    out = bytearray(descriptor + 92)
    struct.pack_into("<12s11I", out, 0, b"\xabKTX 20\xbb\r\n\x1a\n", 37, 1, size, size,
                     0, 0, 1, len(levels), 0, descriptor, 92)
    struct.pack_into("<7I", out, descriptor, 92, 0, 2 | (88 << 16), 0x10101, 0, 4, 0)
    for index, channel in enumerate((0, 1, 2, 15)):
        struct.pack_into("<HBB3I", out, descriptor+28+16*index, 8*index, 7, channel, 0, 0, 255)
    for mip in reversed(range(len(levels))):
        data = levels[mip]
        struct.pack_into("<3Q", out, 80+24*mip, len(out), len(data), len(data))
        out.extend(data)
    return out


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", required=True, type=Path)
    parser.add_argument("--renderer", choices=("vulkan", "dx11"), default="vulkan")
    parser.add_argument("--output", type=Path, default=RECIPE.with_suffix(".ktx2"))
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    folder = ROOT / "tools/out/ocean/detail" / args.renderer
    folder.mkdir(parents=True, exist_ok=True)
    recipe = json.loads(RECIPE.read_text(encoding="utf-8-sig"))
    session = AuroraSession(args.exe, renderer=args.renderer, headless=True, cwd=folder, log_dir=folder)
    with session as client:
        client.pause()
        data = generate(client, folder, recipe)
        errors = client.logs(min_severity="error")["result"]
        if errors["count"]:
            raise RuntimeError(errors)
    if session.exit_code or any("Validation Error" in s for s in session.read_output()):
        raise RuntimeError(f"Check engine logs in {folder}")
    texture = linear_ktx2(data, recipe["resolution"])
    if args.check:
        if texture != args.output.read_bytes():
            raise ValueError(f"Different bytes in {args.output}")
    else:
        args.output.write_bytes(texture)
    digest = hashlib.sha256(json.dumps(recipe, sort_keys=True).encode()).hexdigest()
    print(f"recipe_sha256={digest}  asset_sha256={hashlib.sha256(texture).hexdigest()}  {len(texture)} bytes")


if __name__ == "__main__":
    main()
