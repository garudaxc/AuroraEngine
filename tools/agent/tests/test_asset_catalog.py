"""End-to-end M0.4 + M0.5 test: asset ingest + preview_sheet.png + asset.* discovery CLI/SDK + scene placement."""

from __future__ import annotations

import json
import math
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

AGENT_DIR = Path(__file__).resolve().parents[1]
REPO_ROOT = Path(__file__).resolve().parents[3]
CLI_PATH = AGENT_DIR / "aurora_cli.py"

with patch.object(sys, "path", [str(AGENT_DIR), str(Path(__file__).resolve().parent), *sys.path]):
    from aurora_client import AuroraAgentClient, AuroraSession, decode_png_rgb
    from test_asset_ingest_runtime import (
        ASSET_INGEST,
        CHARACTER,
        RENDERER,
        _make_leaf_opacity_png,
        _make_pattern_png,
        _make_solid_png,
        _write_textured_sphere_glb,
    )


class AssetDiscoveryOfflineTests(unittest.TestCase):
    def test_sdk_asset_discovery_payloads(self):
        sent = []

        class StubClient(AuroraAgentClient):
            def _send_raw(self, raw_request, timeout_s):
                req = json.loads(raw_request)
                sent.append(req)
                return json.dumps({"ok": True, "result": {"echo": req["command"]}}).encode()

        c = StubClient("stub")
        c.asset_summary(biome="nordic_forest")
        c.asset_search(query="granite", category="rock", biome="nordic_forest", tags=["mossy"],
                       min_size_m=1.0, max_size_m=5.0, max_lod0_tris=20000, offset=2, limit=8, detail="full")
        c.asset_inspect("rock_01")
        c.asset_inspect(ids=["rock_01", "rock_02"])
        c.asset_recommend_palette(biome="nordic_forest", mood="overcast", target_albedo_range=[0.08, 0.35], large_rocks=3)
        c.asset_reload_catalog()

        self.assertEqual([r["command"] for r in sent], [
            "asset.summary", "asset.search", "asset.inspect", "asset.inspect",
            "asset.recommend_palette", "asset.reload_catalog",
        ])
        self.assertEqual(sent[1]["detail"], "full")
        self.assertEqual(sent[1]["params"]["tags"], ["mossy"])
        self.assertEqual(sent[2]["params"], {"id": "rock_01"})
        self.assertEqual(sent[3]["params"], {"ids": ["rock_01", "rock_02"]})
        self.assertEqual(sent[4]["params"]["large_rocks"], 3)
        with self.assertRaises(ValueError):
            c.asset_inspect()


@unittest.skipUnless(
    os.name == "nt" and CHARACTER and ASSET_INGEST,
    "requires Windows, AURORA_AGENT_TEST_EXE and built AssetIngest.exe",
)
class AssetCatalogEndToEndTests(unittest.TestCase):
    def _run_cli(self, *args: str) -> dict:
        cmd = [sys.executable, "-B", str(CLI_PATH), *args]
        proc = subprocess.run(cmd, capture_output=True, text=True, check=True, timeout=60)
        return json.loads(proc.stdout)

    def test_full_m0_closed_loop(self):
        with tempfile.TemporaryDirectory(prefix="aurora_m0_loop_") as temp:
            root = Path(temp)
            src_dir = root / "sources"
            lib_dir = root / "library"

            # 1. Hero rock (.glb, radius 1.8m -> 3.6m tall boulder)
            hero_dir = src_dir / "rock_granite_hero"
            _write_textured_sphere_glb(hero_dir / "rock_granite_hero.glb", stacks=16, slices=32, radius=1.8)
            (hero_dir / "rock_granite_hero.meta.json").write_text(
                json.dumps({"category": "rock", "subcategory": "boulder", "biome_tags": ["nordic_forest"],
                            "tags": ["granite", "mossy"]}),
                encoding="utf-8",
            )

            # 2. Small rock debris (.glb, radius 0.3m)
            pebble_dir = src_dir / "rock_granite_pebble"
            _write_textured_sphere_glb(pebble_dir / "rock_granite_pebble.glb", stacks=10, slices=20, radius=0.3)
            (pebble_dir / "rock_granite_pebble.meta.json").write_text(
                json.dumps({"category": "rock", "subcategory": "debris", "biome_tags": ["nordic_forest"],
                            "tags": ["granite", "pebble"]}),
                encoding="utf-8",
            )

            # 3. Masked fern foliage (.fbx + sidecar textures)
            fbx_src = REPO_ROOT / "tests" / "assets" / "fbx" / "material-uv.fbx"
            fern_dir = src_dir / "shrub_nordic_fern"
            (fern_dir / "textures").mkdir(parents=True, exist_ok=True)
            shutil.copy2(fbx_src, fern_dir / "fern.fbx")
            (fern_dir / "textures" / "fern_Albedo.png").write_bytes(_make_pattern_png(64, 64, (82, 140, 62)))
            (fern_dir / "textures" / "fern_NormalDX.png").write_bytes(_make_solid_png(64, 64, (128, 100, 240, 255)))
            (fern_dir / "textures" / "fern_Roughness.png").write_bytes(_make_solid_png(64, 64, (175, 175, 175, 255)))
            (fern_dir / "textures" / "fern_Opacity.png").write_bytes(_make_leaf_opacity_png(64, 64))
            (fern_dir / "fern.meta.json").write_text(
                json.dumps({"category": "shrub", "subcategory": "fern", "biome_tags": ["nordic_forest"],
                            "tags": ["fern", "understory"], "double_sided": True}),
                encoding="utf-8",
            )

            # 4. Scanned terrain surface material
            surf_dir = src_dir / "surface_nordic_moss"
            surf_dir.mkdir(parents=True, exist_ok=True)
            (surf_dir / "moss_Albedo.png").write_bytes(_make_pattern_png(64, 64, (75, 110, 58)))
            (surf_dir / "moss_NormalGL.png").write_bytes(_make_solid_png(64, 64, (128, 128, 255, 255)))
            (surf_dir / "moss_Roughness.png").write_bytes(_make_solid_png(64, 64, (205, 205, 205, 255)))
            (surf_dir / "moss_Height.png").write_bytes(_make_solid_png(64, 64, (128, 128, 128, 255)))
            (surf_dir / "meta.json").write_text(
                json.dumps({"biome_tags": ["nordic_forest"], "tags": ["moss", "ground"]}),
                encoding="utf-8",
            )

            # Offline ingest via aurora_cli.py asset ingest
            ingest_rep = self._run_cli(
                "asset", "ingest",
                "--src", str(src_dir),
                "--library", str(lib_dir),
                "--tool", str(ASSET_INGEST),
                "--max-tex", "256",
            )
            self.assertTrue(ingest_rep["ok"], ingest_rep)
            self.assertEqual(ingest_rep["ingested"], 4, ingest_rep)
            for item in ingest_rep["items"]:
                sheet_path = Path(item["preview_sheet_path"])
                self.assertTrue(sheet_path.is_file(), item)
                sw, sh, spixels = decode_png_rgb(sheet_path)
                self.assertEqual((sw, sh), (512, 512))
                self.assertGreater(len(set(spixels[::19])), 16, sheet_path)

            # Launch headless CharacterSample mounting the ingested library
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

                # CLI discovery commands over live named pipe
                summary_cli = self._run_cli("asset", "summary", "--pipe", session.pipe_name, "--biome", "nordic_forest")
                self.assertTrue(summary_cli["ok"], summary_cli)
                self.assertEqual(summary_cli["result"]["total_assets"], 4)
                self.assertIn("bc7", summary_cli["result"]["compressed_textures"])

                search_page = self._run_cli(
                    "asset", "search", "--pipe", session.pipe_name,
                    "--category", "rock", "--biome", "nordic_forest", "--limit", "1",
                )
                self.assertTrue(search_page["ok"], search_page)
                self.assertEqual(search_page["result"]["total"], 2)
                self.assertEqual(search_page["result"]["count"], 1)
                self.assertEqual(search_page["result"]["next_offset"], 1)
                self.assertTrue(search_page["truncated"])

                inspected = self._run_cli("asset", "inspect", "--pipe", session.pipe_name, "--id", "rock_granite_hero")
                self.assertTrue(inspected["ok"], inspected)
                hero_meta = inspected["result"]["asset"]
                self.assertTrue(Path(hero_meta["preview_sheet_path"]).is_file())
                sink_min = hero_meta["metrics"]["recommended_sink_m"][0]

                palette = self._run_cli(
                    "asset", "recommend", "--pipe", session.pipe_name,
                    "--biome", "nordic_forest", "--mood", "overcast",
                )
                self.assertTrue(palette["ok"], palette)
                self.assertEqual(len(palette["result"]["terrain_surfaces"]), 1)
                self.assertEqual(len(palette["result"]["large_rocks"]), 1)
                self.assertEqual(len(palette["result"]["shrubs"]), 1)
                self.assertIn("palette_delta_e", palette["result"]["large_rocks"][0])

                # Ingest a 5th asset offline while the engine is running, then hot-reload catalog!
                extra_dir = root / "extra" / "rock_granite_medium"
                _write_textured_sphere_glb(extra_dir / "rock_granite_medium.glb", stacks=12, slices=24, radius=0.9)
                (extra_dir / "rock_granite_medium.meta.json").write_text(
                    json.dumps({"category": "rock", "biome_tags": ["nordic_forest"], "tags": ["granite"]}),
                    encoding="utf-8",
                )
                extra_rep = self._run_cli(
                    "asset", "ingest",
                    "--src", str(extra_dir),
                    "--library", str(lib_dir),
                    "--tool", str(ASSET_INGEST),
                    "--max-tex", "128",
                )
                self.assertTrue(extra_rep["ok"] and extra_rep["ingested"] == 1, extra_rep)

                reloaded = self._run_cli("asset", "reload", "--pipe", session.pipe_name)
                self.assertTrue(reloaded["ok"], reloaded)
                self.assertEqual(reloaded["result"]["added"], 1)
                self.assertEqual(reloaded["result"]["total_assets"], 5)

                # Compose outdoor scene using discovered + hot-reloaded assets and scatter pebbles
                c.scene_batch([
                    {"op": "set", "node": "/MainCamera", "transform": {"position": [0, -7.5, 2.8]},
                     "components": {"Camera": {"rig_mode": "free"}}},
                    {"op": "spawn_primitive", "name": "Ground", "primitive": "plane",
                     "size": [14.0, 14.0, 1.0], "position": [0, 0, 0]},
                    {"op": "create_node", "name": "HeroRock", "asset": "rock_granite_hero",
                     "position": [-2.0, 1.0, -sink_min]},
                    {"op": "create_node", "name": "HotReloadedRock", "asset": "rock_granite_medium",
                     "position": [2.2, 0.5, 0.0]},
                    {"op": "create_node", "name": "FernCard", "asset": "shrub_nordic_fern",
                     "position": [0.2, -1.0, 0.2]},
                    {"op": "create_node", "name": "Pebbles", "asset": "asset://rock_granite_pebble"},
                ])
                c.scene_invoke("/MainCamera", "Camera", "look_at", {"target": [0, 0.5, 1.2]})
                placed = c.mesh_scatter_instances(
                    "/Pebbles", 16, node="/Ground", seed=42, min_distance=0.8, max_slope_deg=45,
                )
                self.assertEqual(placed["result"]["placed"], 16)
                c.step(3)

                for node_name, expected_path in (
                    ("/HeroRock", "catalog_asset"),
                    ("/HotReloadedRock", "catalog_asset"),
                    ("/FernCard", "catalog_asset"),
                    ("/Pebbles", "catalog_asset_instanced"),
                ):
                    st = c.render_node_status(node=node_name)["result"]["nodes"][0]
                    self.assertEqual(st["render_path"], expected_path, st)
                    self.assertTrue(st["submitted"] and st["resource_ready"], st)

                stats = c.render_stats(detail="full")["result"]
                self.assertGreaterEqual(stats["compressed_texture_count"], 9, stats)
                self.assertGreater(stats["texture_vram_bytes"], 0, stats)

                shot = root / "m0_closed_loop.png"
                c.screenshot(shot)
                w, h, pixels = decode_png_rgb(shot)
                self.assertGreater(w, 0)
                self.assertGreater(h, 0)
                self.assertGreater(len(set(pixels[::17])), 24)

                errors = c.logs(min_severity="error")["result"]
                self.assertEqual(len(errors.get("entries", [])), 0, errors)

            stderr_text = (root / "stderr.log").read_text(encoding="utf-8", errors="replace")
            stdout_text = (root / "stdout.log").read_text(encoding="utf-8", errors="replace")
            self.assertNotIn("Validation Error", stderr_text + stdout_text)


if __name__ == "__main__":
    unittest.main()
