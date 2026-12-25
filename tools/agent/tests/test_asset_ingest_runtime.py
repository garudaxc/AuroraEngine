"""End-to-end M0.3 test: AssetIngest.exe (.glb + .fbx+textures + surface_material) -> Headless CharacterSample."""

from __future__ import annotations

import json
import math
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
import zlib

AGENT_DIR = Path(__file__).resolve().parents[1]
REPO_ROOT = Path(__file__).resolve().parents[3]
with patch.object(sys, "path", [str(AGENT_DIR), *sys.path]):
    from aurora_client import AuroraSession, decode_png_rgb

CHARACTER = os.environ.get("AURORA_AGENT_TEST_EXE")
RENDERER = os.environ.get("AURORA_AGENT_TEST_RENDERER", "vulkan")


def _find_asset_ingest_exe() -> Path | None:
    env_exe = os.environ.get("AURORA_ASSET_INGEST_EXE")
    if env_exe and Path(env_exe).is_file():
        return Path(env_exe)
    candidates = [
        REPO_ROOT / "Binaries" / "AssetIngest-vk-release" / "AssetIngest.exe",
        REPO_ROOT / "Binaries" / "AssetIngest-dx11-release" / "AssetIngest.exe",
        REPO_ROOT / "Binaries" / "Tests-vk-debug" / "AssetIngest.exe",
        REPO_ROOT / "Binaries" / "Tests-dx11-debug" / "AssetIngest.exe",
        REPO_ROOT / "intermediate" / "windows" / "Vulkan" / "Release" / "AssetIngest.exe",
        REPO_ROOT / "intermediate" / "windows" / "Release" / "AssetIngest.exe",
        REPO_ROOT / "intermediate" / "windows" / "Vulkan" / "Debug" / "AssetIngest.exe",
        REPO_ROOT / "intermediate" / "windows" / "Debug" / "AssetIngest.exe",
    ]
    for c in candidates:
        if c.is_file():
            return c
    return None


ASSET_INGEST = _find_asset_ingest_exe()


def _encode_png_rgba(width: int, height: int, rgba: bytes) -> bytes:
    """Minimal pure-Python RGBA8 PNG encoder (zero external dependency)."""
    def chunk(tag: bytes, data: bytes) -> bytes:
        crc = zlib.crc32(tag + data) & 0xFFFFFFFF
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", crc)

    raw = bytearray()
    stride = width * 4
    for y in range(height):
        raw.append(0)  # Filter type 0 (None)
        raw.extend(rgba[y * stride : (y + 1) * stride])
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    return (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", ihdr)
        + chunk(b"IDAT", zlib.compress(bytes(raw), level=6))
        + chunk(b"IEND", b"")
    )


def _make_pattern_png(width: int, height: int, base_rgb: tuple[int, int, int], mask_circles: bool = False) -> bytes:
    buf = bytearray(width * height * 4)
    for y in range(height):
        for x in range(width):
            off = (y * width + x) * 4
            shade = 25 if (((x // 8) ^ (y // 8)) & 1) else -15
            buf[off + 0] = max(0, min(255, base_rgb[0] + shade))
            buf[off + 1] = max(0, min(255, base_rgb[1] + shade))
            buf[off + 2] = max(0, min(255, base_rgb[2] + shade))
            if mask_circles:
                dx = (x % 16) - 7.5
                dy = (y % 16) - 7.5
                buf[off + 3] = 255 if math.hypot(dx, dy) <= 6.2 else 0
            else:
                buf[off + 3] = 255
    return _encode_png_rgba(width, height, bytes(buf))


def _make_leaf_opacity_png(width: int, height: int) -> bytes:
    buf = bytearray(width * height * 4)
    for y in range(height):
        for x in range(width):
            off = (y * width + x) * 4
            nx = (x + 0.5) / width * 2.0 - 1.0
            ny = (y + 0.5) / height * 2.0 - 1.0
            r = math.sqrt(nx * nx * 1.15 + ny * ny * 0.9)
            edge = 0.78 + 0.12 * math.sin(math.atan2(ny, nx) * 5.0)
            v = 255 if r <= edge else 0
            buf[off : off + 4] = bytes((v, v, v, 255))
    return _encode_png_rgba(width, height, bytes(buf))


def _make_solid_png(width: int, height: int, rgba_tuple: tuple[int, int, int, int]) -> bytes:
    return _encode_png_rgba(width, height, bytes(rgba_tuple) * (width * height))


def _write_textured_sphere_glb(path: Path, stacks: int = 16, slices: int = 32, radius: float = 0.9) -> None:
    """Write a valid glTF 2.0 binary (.glb) with a textured UV sphere (albedo + normal + ORM PNGs)."""
    positions = []
    normals = []
    uvs = []
    indices = []

    for i in range(stacks + 1):
        v = i / stacks
        phi = math.pi * v
        sin_p, cos_p = math.sin(phi), math.cos(phi)
        for j in range(slices + 1):
            u = j / slices
            theta = 2.0 * math.pi * u
            nx = sin_p * math.cos(theta)
            ny = cos_p
            nz = sin_p * math.sin(theta)
            positions.extend((radius * nx, radius * ny + radius, radius * nz))
            normals.extend((nx, ny, nz))
            uvs.extend((u, v))

    stride = slices + 1
    for i in range(stacks):
        for j in range(slices):
            a = i * stride + j
            b = a + stride
            c = b + 1
            d = a + 1
            indices.extend((a, b, d, d, b, c))

    pos_bytes = struct.pack(f"<{len(positions)}f", *positions)
    nrm_bytes = struct.pack(f"<{len(normals)}f", *normals)
    uv_bytes = struct.pack(f"<{len(uvs)}f", *uvs)
    idx_bytes = struct.pack(f"<{len(indices)}I", *indices)

    albedo_png = _make_pattern_png(64, 64, (175, 145, 115), mask_circles=False)
    normal_png = _make_solid_png(64, 64, (128, 128, 255, 255))
    orm_png = _make_solid_png(64, 64, (230, 185, 0, 255))

    bin_blob = bytearray()
    views = []

    def add_view(data: bytes) -> int:
        while len(bin_blob) % 4 != 0:
            bin_blob.append(0)
        offset = len(bin_blob)
        bin_blob.extend(data)
        idx = len(views)
        views.append({"buffer": 0, "byteOffset": offset, "byteLength": len(data)})
        return idx

    v_pos = add_view(pos_bytes)
    v_nrm = add_view(nrm_bytes)
    v_uv = add_view(uv_bytes)
    v_idx = add_view(idx_bytes)
    v_albedo = add_view(albedo_png)
    v_normal = add_view(normal_png)
    v_orm = add_view(orm_png)
    while len(bin_blob) % 4 != 0:
        bin_blob.append(0)

    vcount = len(positions) // 3
    xs = positions[0::3]
    ys = positions[1::3]
    zs = positions[2::3]
    gltf = {
        "asset": {"version": "2.0"},
        "scene": 0,
        "scenes": [{"nodes": [0]}],
        "nodes": [{"name": "BoulderMesh", "mesh": 0}],
        "meshes": [{
            "name": "BoulderMesh",
            "primitives": [{
                "attributes": {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2},
                "indices": 3,
                "material": 0,
            }],
        }],
        "materials": [{
            "name": "granite",
            "pbrMetallicRoughness": {
                "baseColorTexture": {"index": 0},
                "metallicRoughnessTexture": {"index": 2},
                "metallicFactor": 0.0,
                "roughnessFactor": 1.0,
            },
            "normalTexture": {"index": 1},
            "occlusionTexture": {"index": 2},
        }],
        "textures": [{"source": 0}, {"source": 1}, {"source": 2}],
        "images": [
            {"bufferView": v_albedo, "mimeType": "image/png"},
            {"bufferView": v_normal, "mimeType": "image/png"},
            {"bufferView": v_orm, "mimeType": "image/png"},
        ],
        "buffers": [{"byteLength": len(bin_blob)}],
        "bufferViews": views,
        "accessors": [
            {"bufferView": v_pos, "componentType": 5126, "count": vcount, "type": "VEC3",
             "min": [min(xs), min(ys), min(zs)], "max": [max(xs), max(ys), max(zs)]},
            {"bufferView": v_nrm, "componentType": 5126, "count": vcount, "type": "VEC3"},
            {"bufferView": v_uv, "componentType": 5126, "count": vcount, "type": "VEC2"},
            {"bufferView": v_idx, "componentType": 5125, "count": len(indices), "type": "SCALAR"},
        ],
    }
    json_bytes = json.dumps(gltf, separators=(",", ":")).encode("utf-8")
    while len(json_bytes) % 4 != 0:
        json_bytes += b" "

    total_len = 12 + 8 + len(json_bytes) + 8 + len(bin_blob)
    header = struct.pack("<III", 0x46546C67, 2, total_len)
    json_chunk = struct.pack("<II", len(json_bytes), 0x4E4F534A) + json_bytes
    bin_chunk = struct.pack("<II", len(bin_blob), 0x004E4942) + bytes(bin_blob)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(header + json_chunk + bin_chunk)


@unittest.skipUnless(
    os.name == "nt" and CHARACTER and ASSET_INGEST,
    "requires Windows, AURORA_AGENT_TEST_EXE and built AssetIngest.exe",
)
class AssetIngestRuntimeTests(unittest.TestCase):
    def test_ingest_glb_fbx_surface_and_render_in_engine(self):
        with tempfile.TemporaryDirectory(prefix="aurora_m03_") as temp:
            root = Path(temp)
            src_dir = root / "sources"
            lib_dir = root / "library"

            # 1. Standard .glb boulder with embedded textures
            glb_dir = src_dir / "rock_scanned_boulder"
            _write_textured_sphere_glb(glb_dir / "rock_scanned_boulder.glb")
            (glb_dir / "rock_scanned_boulder.meta.json").write_text(
                json.dumps({"category": "rock", "biome_tags": ["nordic_forest"], "tags": ["granite", "boulder"]}),
                encoding="utf-8",
            )

            # 2. Real .fbx + sidecar PBR textures (DirectX normal + leaf mask opacity)
            fbx_src = REPO_ROOT / "tests" / "assets" / "fbx" / "material-uv.fbx"
            self.assertTrue(fbx_src.is_file(), f"Missing repo test FBX: {fbx_src}")
            fbx_dir = src_dir / "fern_foliage_cluster"
            (fbx_dir / "textures").mkdir(parents=True, exist_ok=True)
            shutil.copy2(fbx_src, fbx_dir / "fern.fbx")
            (fbx_dir / "textures" / "fern_Albedo.png").write_bytes(_make_pattern_png(64, 64, (90, 155, 70), False))
            (fbx_dir / "textures" / "fern_NormalDX.png").write_bytes(_make_solid_png(64, 64, (128, 96, 240, 255)))
            (fbx_dir / "textures" / "fern_Roughness.png").write_bytes(_make_solid_png(64, 64, (165, 165, 165, 255)))
            (fbx_dir / "textures" / "fern_AO.png").write_bytes(_make_solid_png(64, 64, (235, 235, 235, 255)))
            (fbx_dir / "textures" / "fern_Opacity.png").write_bytes(_make_leaf_opacity_png(64, 64))
            (fbx_dir / "fern.meta.json").write_text(
                json.dumps({
                    "category": "foliage",
                    "biome_tags": ["nordic_forest"],
                    "tags": ["fern", "masked"],
                    "double_sided": True,
                }),
                encoding="utf-8",
            )

            # 3. Pure scanned surface_material texture directory
            surf_dir = src_dir / "nordic_forest_moss"
            surf_dir.mkdir(parents=True, exist_ok=True)
            (surf_dir / "moss_Albedo.png").write_bytes(_make_pattern_png(64, 64, (80, 120, 65), False))
            (surf_dir / "moss_NormalGL.png").write_bytes(_make_solid_png(64, 64, (128, 128, 255, 255)))
            (surf_dir / "moss_Roughness.png").write_bytes(_make_solid_png(64, 64, (200, 200, 200, 255)))
            (surf_dir / "moss_Height.png").write_bytes(_make_solid_png(64, 64, (128, 128, 128, 255)))

            # Run AssetIngest.exe (first pass: ingest all 3)
            cmd = [
                str(ASSET_INGEST),
                "--src", str(src_dir),
                "--library", str(lib_dir),
                "--max-tex", "256",
                "--json",
            ]
            proc1 = subprocess.run(cmd, capture_output=True, text=True, check=True, timeout=60)
            rep1 = json.loads(proc1.stdout)
            self.assertTrue(rep1["ok"], rep1)
            self.assertEqual(rep1["ingested"], 3, rep1)
            self.assertEqual(rep1["failed"], 0, rep1)

            by_id = {item["id"]: item for item in rep1["items"]}
            self.assertEqual(set(by_id), {"rock_scanned_boulder", "fern_foliage_cluster", "nordic_forest_moss"})
            # Verify VRAM compression >= 70% across all ingested assets
            for item in rep1["items"]:
                self.assertGreater(item["raw_rgba8_vram_bytes"], 0)
                savings = 1.0 - (item["compressed_vram_bytes"] / item["raw_rgba8_vram_bytes"])
                self.assertGreaterEqual(savings, 0.70, item)

            boulder_lods = by_id["rock_scanned_boulder"]["lod_triangles"]
            self.assertGreaterEqual(len(boulder_lods), 3, boulder_lods)
            for a, b in zip(boulder_lods, boulder_lods[1:]):
                self.assertLess(b, a, boulder_lods)

            # Second pass without --force must skip all 3 unchanged assets via source_hash
            proc2 = subprocess.run(cmd, capture_output=True, text=True, check=True, timeout=60)
            rep2 = json.loads(proc2.stdout)
            self.assertTrue(rep2["ok"], rep2)
            self.assertEqual(rep2["ingested"], 0, rep2)
            self.assertEqual(rep2["skipped"], 3, rep2)

            # Verify runtime loading & rendering on Headless CharacterSample (Vulkan or DX11)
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
                c.scene_batch([
                    {"op": "set", "node": "/MainCamera", "transform": {"position": [0, -4.5, 1.5]},
                     "components": {"Camera": {"rig_mode": "free"}}},
                    {"op": "create_node", "name": "IngestedBoulder", "asset": "rock_scanned_boulder",
                     "position": [-1.2, 0, 0]},
                    {"op": "create_node", "name": "IngestedFern", "asset": "fern_foliage_cluster",
                     "position": [1.2, 0, 0.2]},
                ])
                c.scene_invoke("/MainCamera", "Camera", "look_at", {"target": [0, 0, 0.9]})
                c.step(3)

                boulder = c.render_node_status(node="/IngestedBoulder")["result"]["nodes"][0]
                fern = c.render_node_status(node="/IngestedFern")["result"]["nodes"][0]
                self.assertEqual(boulder["render_path"], "catalog_asset")
                self.assertTrue(boulder["submitted"] and boulder["resource_ready"], boulder)
                self.assertGreaterEqual(boulder["lod_count"], 3)
                self.assertEqual(boulder["active_lod"], 0)
                self.assertEqual(fern["render_path"], "catalog_asset")
                self.assertTrue(fern["submitted"] and fern["resource_ready"], fern)

                stats_lod0 = c.render_stats(detail="full")["result"]
                # 3 compressed textures for boulder + 3 for fern = 6 compressed KTX2 textures loaded
                self.assertGreaterEqual(stats_lod0["compressed_texture_count"], 6, stats_lod0)
                tris_lod0 = stats_lod0["triangles"]

                shot_path = root / "ingested_scene.png"
                c.screenshot(shot_path)
                w, h, pixels = decode_png_rgb(shot_path)
                self.assertGreater(w, 0)
                self.assertGreater(h, 0)
                self.assertGreater(len(set(pixels[::17])), 16)

                # Force boulder to lowest LOD and confirm triangle count drops
                lowest_lod = boulder["lod_count"] - 1
                c.scene_set("/IngestedBoulder", components={"Model": {"forced_lod": lowest_lod}})
                c.render_refresh()
                boulder_low = c.render_node_status(node="/IngestedBoulder")["result"]["nodes"][0]
                self.assertEqual(boulder_low["active_lod"], lowest_lod)
                tris_low = c.render_stats()["result"]["triangles"]
                self.assertLess(tris_low, tris_lod0)

                # Scatter ingested boulder across a primitive pad
                c.scene_batch([
                    {"op": "spawn_primitive", "name": "GroundPad", "primitive": "plane",
                     "size": [10.0, 10.0, 1.0], "position": [0, 0, 0]},
                    {"op": "create_node", "name": "BoulderField", "asset": "asset://rock_scanned_boulder"},
                ])
                scattered = c.mesh_scatter_instances(
                    "/BoulderField", 12, node="/GroundPad", seed=7, min_distance=0.6, max_slope_deg=45,
                )
                self.assertEqual(scattered["result"]["placed"], 12)
                c.step(2)
                field_status = c.render_node_status(node="/BoulderField")["result"]["nodes"][0]
                self.assertEqual(field_status["render_path"], "catalog_asset_instanced")
                self.assertTrue(field_status["submitted"])
                self.assertEqual(field_status["instance_count"], 12)

                errors = c.logs(min_severity="error")["result"]
                self.assertEqual(len(errors.get("entries", [])), 0, errors)

            stderr_text = (root / "stderr.log").read_text(encoding="utf-8", errors="replace")
            stdout_text = (root / "stdout.log").read_text(encoding="utf-8", errors="replace")
            self.assertNotIn("Validation Error", stderr_text + stdout_text)


if __name__ == "__main__":
    unittest.main()
