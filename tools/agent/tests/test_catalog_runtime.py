"""Real-engine CatalogAsset (.mesh multi-LOD + KTX2 BC1/BC5/BC7 + scatter) runtime test."""

from __future__ import annotations

import json
import math
import os
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch

AGENT_DIR = Path(__file__).resolve().parents[1]
with patch.object(sys, "path", [str(AGENT_DIR), *sys.path]):
    from aurora_client import AuroraSession, decode_png_rgb

CHARACTER = os.environ.get("AURORA_AGENT_TEST_EXE")
RENDERER = os.environ.get("AURORA_AGENT_TEST_RENDERER", "vulkan")

VK_FORMAT_BC1_RGBA_SRGB_BLOCK = 134
VK_FORMAT_BC5_UNORM_BLOCK = 141
VK_FORMAT_BC7_UNORM_BLOCK = 145
KTX2_MAGIC = bytes([0xAB, 0x4B, 0x54, 0x58, 0x20, 0x32, 0x30, 0xBB, 0x0D, 0x0A, 0x1A, 0x0A])


def _make_bc7_mode6_solid_block(r7: int, g7: int, b7: int, a7: int) -> bytes:
    """Encode a valid BC7 Mode 6 constant-color 4x4 block (16 bytes)."""
    val = 0
    bit_pos = 0

    def push(bits: int, width: int) -> None:
        nonlocal val, bit_pos
        val |= (bits & ((1 << width) - 1)) << bit_pos
        bit_pos += width

    # Mode 6 prefix: 0000001 (7 bits)
    push(1 << 6, 7)
    for c in (r7, r7, g7, g7, b7, b7, a7, a7):
        push(c, 7)
    # P-bits for endpoints 0 and 1
    push(1, 1)
    push(1, 1)
    # 63 index bits = 0 (all texels use endpoint 0)
    return val.to_bytes(16, "little")


def _write_ktx2_compressed(path: Path, width: int, height: int, vk_format: int, block_bytes: bytes) -> None:
    """Write a valid uncompressed KTX2 2D file with a full mip chain."""
    mips = []
    mw, mh = width, height
    while True:
        bx = max(1, (mw + 3) // 4)
        by = max(1, (mh + 3) // 4)
        mips.append(block_bytes * (bx * by))
        if mw == 1 and mh == 1:
            break
        mw = max(1, mw // 2)
        mh = max(1, mh // 2)

    level_count = len(mips)
    header = bytearray(80)
    header[0:12] = KTX2_MAGIC
    struct.pack_into(
        "<IIIIIIII",
        header,
        12,
        vk_format,
        1,          # typeSize
        width,
        height,
        0,          # pixelDepth
        0,          # layerCount
        1,          # faceCount
        level_count,
    )
    # supercompressionScheme = 0, DFD/KVD/SGD offsets & lengths = 0
    level_table = bytearray(24 * level_count)
    payload_offset = 80 + len(level_table)
    # Align payload to 16 bytes
    pad = (16 - (payload_offset % 16)) % 16
    cursor = payload_offset + pad
    payload = bytearray(pad)
    for level, data in enumerate(mips):
        struct.pack_into("<QQQ", level_table, level * 24, cursor, len(data), len(data))
        payload.extend(data)
        cursor += len(data)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(bytes(header) + bytes(level_table) + bytes(payload))


def _build_uv_sphere(stacks: int, slices: int, radius: float = 1.0, center_z: float = 1.0):
    verts = []
    indices = []
    for i in range(stacks + 1):
        v = i / stacks
        phi = math.pi * v
        sin_p = math.sin(phi)
        cos_p = math.cos(phi)
        for j in range(slices + 1):
            u = j / slices
            theta = 2.0 * math.pi * u
            nx = sin_p * math.cos(theta)
            ny = sin_p * math.sin(theta)
            nz = cos_p
            px = radius * nx
            py = radius * ny
            pz = center_z + radius * nz
            tx = -math.sin(theta)
            ty = math.cos(theta)
            tz = 0.0
            verts.append((px, py, pz, nx, ny, nz, tx, ty, tz, 1.0, u, v))
    stride = slices + 1
    for i in range(stacks):
        for j in range(slices):
            a = i * stride + j
            b = a + stride
            c = b + 1
            d = a + 1
            indices.extend((a, b, d, d, b, c))
    return verts, indices


def _write_multi_lod_mesh(path: Path) -> list[int]:
    """Write a 3-LOD AURM0001 .mesh file and return triangle counts per LOD."""
    lod_specs = [
        (12, 24, 1.00, 0.00),  # LOD0: 576 tris
        (6, 12, 0.25, 0.02),   # LOD1: 144 tris
        (3, 6, 0.10, 0.06),    # LOD2: 36 tris
    ]
    all_verts = []
    all_indices = []
    lod_records = []
    sub_records = []
    tri_counts = []

    min_p = [1e9, 1e9, 1e9]
    max_p = [-1e9, -1e9, -1e9]

    for stacks, slices, threshold, err in lod_specs:
        v_off = len(all_verts)
        i_off = len(all_indices)
        verts, indices = _build_uv_sphere(stacks, slices, radius=1.0, center_z=1.0)
        for v in verts:
            for k in range(3):
                min_p[k] = min(min_p[k], v[k])
                max_p[k] = max(max_p[k], v[k])
        all_verts.extend(verts)
        all_indices.extend(indices)
        sub_idx = len(sub_records)
        sub_records.append(struct.pack(
            "<III6f",
            0, len(indices), 0,
            min_p[0], min_p[1], min_p[2], max_p[0], max_p[1], max_p[2],
        ))
        lod_records.append(struct.pack(
            "<IIIIIIff",
            sub_idx, 1, v_off, len(verts), i_off, len(indices), threshold, err,
        ))
        tri_counts.append(len(indices) // 3)

    cx = 0.5 * (min_p[0] + max_p[0])
    cy = 0.5 * (min_p[1] + max_p[1])
    cz = 0.5 * (min_p[2] + max_p[2])
    radius = max(math.dist((cx, cy, cz), v[:3]) for v in all_verts)

    header = struct.pack(
        "<8sII3f3f4fIIIII",
        b"AURM0001",
        1,
        1,
        min_p[0], min_p[1], min_p[2],
        max_p[0], max_p[1], max_p[2],
        cx, cy, cz, radius,
        len(lod_records),
        len(sub_records),
        1,
        len(all_verts),
        len(all_indices),
    )
    assert len(header) == 76
    vert_blob = b"".join(struct.pack("<12f", *v) for v in all_verts)
    idx_blob = struct.pack(f"<{len(all_indices)}I", *all_indices)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(header + b"".join(lod_records) + b"".join(sub_records) + vert_blob + idx_blob)
    return tri_counts


def _create_synthetic_library(root: Path) -> tuple[str, list[int]]:
    asset_id = "rock_test_01"
    asset_dir = root / "assets" / asset_id
    tri_counts = _write_multi_lod_mesh(asset_dir / "model.mesh")

    # Warm gray-tan BC1 block (color0=0xD5AA, color1=0xA448, indices=0)
    bc1_block = struct.pack("<HHI", 0xD5AA, 0xA448, 0)
    # Flat tangent-space normal BC5 block (x=128, y=128)
    bc5_block = bytes([128, 128, 0, 0, 0, 0, 0, 0, 128, 128, 0, 0, 0, 0, 0, 0])
    # Neutral ORM BC7 Mode 6 block (AO=1.0, Roughness~0.75, Metallic=0.0)
    bc7_block = _make_bc7_mode6_solid_block(127, 96, 0, 127)

    _write_ktx2_compressed(asset_dir / "textures" / "albedo.ktx2", 16, 16, VK_FORMAT_BC1_RGBA_SRGB_BLOCK, bc1_block)
    _write_ktx2_compressed(asset_dir / "textures" / "normal.ktx2", 16, 16, VK_FORMAT_BC5_UNORM_BLOCK, bc5_block)
    _write_ktx2_compressed(asset_dir / "textures" / "orm.ktx2", 16, 16, VK_FORMAT_BC7_UNORM_BLOCK, bc7_block)

    manifest = {
        "schema_version": 1,
        "id": asset_id,
        "display_name": "Synthetic Granite Boulder",
        "source_kind": "scanned_mesh",
        "category": "rock",
        "subcategory": "boulder",
        "biome_tags": ["nordic_forest"],
        "tags": ["granite", "boulder", "test"],
        "scale_class": "medium_prop",
        "metrics": {
            "dimensions_m": [2.0, 2.0, 2.0],
            "footprint_radius_m": 1.0,
            "average_albedo_linear": [0.35, 0.30, 0.25],
            "average_roughness": 0.75,
        },
        "mesh": {
            "file": "model.mesh",
            "lods": [
                {"level": 0, "triangles": tri_counts[0], "screen_size": 1.0},
                {"level": 1, "triangles": tri_counts[1], "screen_size": 0.25},
                {"level": 2, "triangles": tri_counts[2], "screen_size": 0.10},
            ],
        },
        "materials": [
            {
                "slot": "default",
                "shading_model": "standard_pbr",
                "alpha_mode": "opaque",
                "base_color_factor": [1.0, 1.0, 1.0, 1.0],
                "metallic_factor": 1.0,
                "roughness_factor": 1.0,
                "textures": {
                    "albedo": "textures/albedo.ktx2",
                    "normal": "textures/normal.ktx2",
                    "orm": "textures/orm.ktx2",
                },
            }
        ],
    }
    (asset_dir / "asset.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    catalog_doc = {
        "schema_version": 1,
        "assets": [dict(manifest, asset_dir=f"assets/{asset_id}")],
    }
    (root / "catalog.json").write_text(json.dumps(catalog_doc, indent=2), encoding="utf-8")
    return asset_id, tri_counts


@unittest.skipUnless(os.name == "nt" and CHARACTER, "requires Windows and AURORA_AGENT_TEST_EXE")
class CatalogRuntimeTests(unittest.TestCase):
    def test_catalog_asset_multi_lod_ktx2_and_scatter(self):
        with tempfile.TemporaryDirectory(prefix="aurora_catalog_") as temp:
            out = Path(temp)
            lib_dir = out / "library"
            asset_id, tri_counts = _create_synthetic_library(lib_dir)

            session = AuroraSession(
                CHARACTER,
                renderer=RENDERER,
                headless=True,
                extra_args=["--asset-library", str(lib_dir)],
                cwd=temp,
                log_dir=temp,
            )
            with session as c:
                c.pause()
                caps = c.request("render.capabilities")["result"]
                self.assertTrue(caps.get("catalog_assets"), caps)
                for fmt in ("bc1", "bc5", "bc7"):
                    self.assertIn(fmt, caps.get("compressed_textures", []), caps)

                # Switch camera to free mode facing the synthetic boulder up close.
                c.scene_batch([
                    {"op": "set", "node": "/MainCamera", "transform": {"position": [0, -3.4, 1.3]},
                     "components": {"Camera": {"rig_mode": "free"}}},
                    {"op": "create_node", "name": "CatalogRock", "asset": asset_id, "position": [0, 0, 0]},
                ])
                c.scene_invoke("/MainCamera", "Camera", "look_at", {"target": [0, 0, 1.0]})
                c.step(3)

                node_near = c.render_node_status(node="/CatalogRock")["result"]["nodes"][0]
                self.assertEqual(node_near["render_path"], "catalog_asset")
                self.assertTrue(node_near["submitted"])
                self.assertTrue(node_near["resource_ready"])
                self.assertEqual(node_near["lod_count"], 3)
                self.assertEqual(node_near["active_lod"], 0)
                self.assertEqual(node_near["forced_lod"], -1)

                stats_lod0 = c.render_stats(detail="full")["result"]
                self.assertGreaterEqual(stats_lod0["compressed_texture_count"], 3, stats_lod0)
                tris_lod0 = stats_lod0["triangles"]

                # Capture a close frame and verify non-empty rendered pixels.
                near_png = out / "catalog_near.png"
                c.screenshot(near_png)
                w, h, pixels = decode_png_rgb(near_png)
                self.assertGreater(w, 0)
                self.assertGreater(h, 0)
                self.assertGreater(len(set(pixels[::17])), 16)

                # Force LOD2 and verify triangle count strictly drops.
                c.scene_set("/CatalogRock", components={"Model": {"forced_lod": 2}})
                c.render_refresh()
                node_forced = c.render_node_status(node="/CatalogRock")["result"]["nodes"][0]
                self.assertEqual(node_forced["forced_lod"], 2)
                self.assertEqual(node_forced["active_lod"], 2)
                tris_forced_lod2 = c.render_stats()["result"]["triangles"]
                self.assertLessEqual(tris_forced_lod2, tris_lod0 - (tri_counts[0] - tri_counts[2]))

                # Clear forced_lod and pull camera far away -> automatic LOD2 degradation.
                c.scene_batch([
                    {"op": "set", "node": "/CatalogRock", "components": {"Model": {"forced_lod": -1}}},
                    {"op": "set", "node": "/MainCamera", "transform": {"position": [0, -45.0, 10.0]}},
                ])
                c.scene_invoke("/MainCamera", "Camera", "look_at", {"target": [0, 0, 1.0]})
                c.render_refresh()
                node_far = c.render_node_status(node="/CatalogRock")["result"]["nodes"][0]
                self.assertEqual(node_far["forced_lod"], -1)
                self.assertEqual(node_far["active_lod"], 2)

                # Surface sampling directly on a CatalogAsset + instanced scattering of a CatalogAsset prototype.
                sample = c.mesh_sample_surface([[0.05, 0.05]], node="/CatalogRock", space="world")["result"]
                self.assertEqual(sample["hits"], 1)
                self.assertAlmostEqual(sample["samples"][0]["height"], 2.0, places=1)

                c.scene_batch([
                    {"op": "spawn_primitive", "name": "ScatterPad", "primitive": "plane",
                     "size": [12.0, 12.0, 1.0], "position": [0, 0, 0]},
                    {"op": "create_node", "name": "ScatteredRocks", "asset": f"asset://{asset_id}"},
                ])
                scattered = c.mesh_scatter_instances(
                    "/ScatteredRocks", 24, node="/ScatterPad", seed=99, min_distance=0.6, max_slope_deg=45,
                )
                self.assertEqual(scattered["result"]["placed"], 24)
                c.step(2)
                inst_status = c.render_node_status(node="/ScatteredRocks")["result"]["nodes"][0]
                self.assertEqual(inst_status["render_path"], "catalog_asset_instanced")
                self.assertTrue(inst_status["submitted"])
                self.assertEqual(inst_status["instance_count"], 24)
                self.assertEqual(inst_status["lod_count"], 3)

                errors = c.logs(min_severity="error")["result"]
                self.assertEqual(len(errors.get("entries", [])), 0, errors)

            stderr_text = (out / "stderr.log").read_text(encoding="utf-8", errors="replace")
            stdout_text = (out / "stdout.log").read_text(encoding="utf-8", errors="replace")
            self.assertNotIn("Validation Error", stderr_text + stdout_text)


if __name__ == "__main__":
    unittest.main()
