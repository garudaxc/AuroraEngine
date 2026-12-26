"""Unit and live-app end-to-end tests for M2 spatial indexing, LODGroup, and GPU-driven Hi-Z culling."""

from __future__ import annotations

import json
import os
import sys
import tempfile
import unittest
from pathlib import Path

AGENT_DIR = Path(__file__).resolve().parents[1]
if str(AGENT_DIR) not in sys.path:
    sys.path.insert(0, str(AGENT_DIR))

import aurora_cli
from aurora_client import AuroraSession
from scene_templates import expand_scene


class TestGpuDrivenOffline(unittest.TestCase):
    def test_lod_group_shorthand_and_boulder_field_example(self) -> None:
        example_path = AGENT_DIR / "examples" / "nordic_boulder_field.json"
        self.assertTrue(example_path.is_file(), f"Missing example: {example_path}")
        doc = json.loads(example_path.read_text(encoding="utf-8"))
        ops = expand_scene(doc, base_dir=example_path.parent)
        self.assertEqual(len(ops), 4)

        wall = ops[1]
        self.assertEqual(wall["name"], "RidgeOccluderWall")
        self.assertEqual(wall["components"]["LODGroup"]["occluder_role"], "ForceOccluder")
        self.assertEqual(wall["components"]["LODGroup"]["cull_distance_m"], 600.0)

        valley = ops[3]
        self.assertEqual(valley["name"], "HiddenValleyBoulders")
        self.assertEqual(valley["components"]["Instance"]["count"], 100000)
        self.assertEqual(valley["components"]["LODGroup"]["occluder_role"], "NeverOccluder")

    def test_cli_parsers_for_m2_commands(self) -> None:
        parser = aurora_cli.build_parser()

        args_cull = parser.parse_args([
            "render", "culling", "--pipe", "test_pipe", "--detail", "full", "--limit", "16", "--offset", "0"
        ])
        self.assertEqual(args_cull.subcommand, "render")
        self.assertEqual(args_cull.action, "culling")
        self.assertEqual(args_cull.detail, "full")
        self.assertEqual(args_cull.limit, 16)

        args_spatial = parser.parse_args([
            "scene", "query-spatial", "--pipe", "test_pipe",
            "--json", '{"shape":"sphere","center":[0,0,0],"radius":25}', "--count-only"
        ])
        self.assertEqual(args_spatial.subcommand, "scene")
        self.assertEqual(args_spatial.action, "query-spatial")
        payload = aurora_cli._scene_payload(args_spatial)
        self.assertEqual(payload["shape"], "sphere")
        self.assertTrue(payload["count_only"])

        args_export = parser.parse_args([
            "rhi", "export-target", "--pipe", "test_pipe", "--attachment", "hiz_mip0", "--output", "out.png"
        ])
        self.assertEqual(args_export.subcommand, "rhi")
        self.assertEqual(args_export.action, "export-target")
        self.assertEqual(args_export.attachment, "hiz_mip0")


class TestGpuDrivenLiveCharacterSample(unittest.TestCase):
    """Runs against a live headless CharacterSample when AURORA_AGENT_TEST_EXE points to CharacterSample.exe."""

    def setUp(self) -> None:
        exe = os.environ.get("AURORA_AGENT_TEST_EXE", "").strip()
        if not exe or "charactersample" not in Path(exe).name.lower():
            self.skipTest("Set AURORA_AGENT_TEST_EXE to CharacterSample.exe to run live GPU-driven culling test.")
        self.exe = Path(exe)
        if not self.exe.is_file():
            self.skipTest(f"CharacterSample executable not found: {self.exe}")
        self.renderer = os.environ.get("AURORA_AGENT_TEST_RENDERER", "vulkan").strip() or "vulkan"

    def test_hundred_thousand_ridge_occlusion_and_diagnostics(self) -> None:
        out_env = os.environ.get("AURORA_AGENT_TEST_OUT", "").strip()
        temp_ctx = tempfile.TemporaryDirectory(prefix="aurora_m2_e2e_") if not out_env else None
        try:
            out_dir = Path(out_env).resolve() if out_env else Path(temp_ctx.name)
            out_dir.mkdir(parents=True, exist_ok=True)
            with AuroraSession(
                self.exe,
                renderer=self.renderer,
                headless=True,
                log_dir=out_dir,
                extra_args=["--width", "960", "--height", "540"],
                startup_timeout_s=60.0,
            ) as client:
                client.pause()
                client.render_refresh()

                # 1. Capabilities check
                caps = client.render_capabilities()["result"]
                self.assertTrue(caps["gpu_driven_culling"])
                self.assertTrue(caps["hiz_occlusion_culling"])
                self.assertTrue(caps["draw_indirect"])
                self.assertEqual(caps["max_instances_per_node"], 1000000)

                # 2. Position camera facing +Y at (0, 0, 5) looking straight at RidgeOccluderWall (Y=26) & hidden valley (Y=72)
                client.scene_set(
                    "/MainCamera",
                    transform={"space": "world", "position": [0.0, 0.0, 5.0], "look_at": [0.0, 50.0, 5.0]},
                    components={"Camera": {"rig_mode": "free", "far_plane": 800.0}},
                )

                # 3. Load 102,000-instance ridge occlusion scene via batch
                example_path = AGENT_DIR / "examples" / "nordic_boulder_field.json"
                batch_res = client.scene_batch(example_path, compact=True)
                self.assertTrue(batch_res["ok"])
                client.terrain_flush()
                client.render_refresh()

                # 4. Query spatial index (BVH) and GPU culling breakdown
                sp_res = client.scene_query_spatial("aabb", min_pt=[-40.0, 0.0, -10.0], max_pt=[40.0, 90.0, 40.0])
                self.assertTrue(sp_res["ok"])
                self.assertGreaterEqual(sp_res["result"]["count"], 2)

                cull_full = client.render_culling(detail="full")["result"]
                self.assertTrue(cull_full["enabled"])
                self.assertTrue(cull_full["hiz_enabled"])
                self.assertTrue(cull_full["depth_prepass"])
                self.assertTrue(cull_full["readback_exact"])
                self.assertEqual(cull_full["overflow_dropped"], 0)
                self.assertGreaterEqual(cull_full["total_instances"], 100000)
                self.assertGreater(cull_full["instances_culled_hiz"], 70000)
                self.assertGreater(cull_full["visible_instances"], 500)
                self.assertGreaterEqual(len(cull_full["batches"]), 2)

                stats = client.render_stats()["result"]
                self.assertIn("gpu_driven", stats)
                self.assertIn("spatial_index", stats)
                self.assertEqual(stats["gpu_driven"]["culled_hiz"], cull_full["instances_culled_hiz"])

                # 5. Export Hi-Z mip0 and scene_depth PNGs via rhi.export_target
                hiz_png = out_dir / "hiz_mip0.png"
                depth_png = out_dir / "scene_depth.png"
                exp_hiz = client.rhi_export_target("hiz_mip0", hiz_png)["result"]
                exp_depth = client.rhi_export_target("scene_depth", depth_png)["result"]
                self.assertIn("output", exp_hiz)
                self.assertIn("saved", exp_hiz)
                self.assertTrue(hiz_png.is_file() and hiz_png.stat().st_size > 200)
                self.assertTrue(depth_png.is_file() and depth_png.stat().st_size > 200)
                self.assertLess(exp_hiz["min_depth"], 0.99)
                self.assertLess(exp_depth["min_depth"], 0.99)

                # Capture lit view with Hi-Z enabled
                lit_png = out_dir / "lit_hiz_on.png"
                client.screenshot(lit_png)
                self.assertTrue(lit_png.is_file() and lit_png.stat().st_size > 500)

                # 5b. Review regression: FreezeCulling stays frozen when camera flies to aerial side view
                client.cvar_set("r.GpuDriven.FreezeCulling", True)
                client.scene_set(
                    "/MainCamera",
                    transform={"space": "world", "position": [-60.0, -20.0, 80.0], "look_at": [0.0, 50.0, 5.0]},
                )
                client.render_refresh()
                cull_frozen = client.render_culling()["result"]
                self.assertTrue(cull_frozen["freeze_culling"])
                self.assertEqual(cull_frozen["visible_instances"], cull_full["visible_instances"])
                self.assertEqual(cull_frozen["instances_culled_hiz"], cull_full["instances_culled_hiz"])
                # Restore camera and unfreeze
                client.cvar_set("r.GpuDriven.FreezeCulling", False)
                client.scene_set(
                    "/MainCamera",
                    transform={"space": "world", "position": [0.0, 0.0, 5.0], "look_at": [0.0, 50.0, 5.0]},
                )
                client.render_refresh()

                # 5c. Review regression: r.GpuDriven.Enabled true -> false -> true round-trip must recover batches
                client.cvar_set("r.GpuDriven.Enabled", False)
                client.render_refresh()
                cull_off = client.render_culling()["result"]
                self.assertFalse(cull_off["enabled"])
                client.cvar_set("r.GpuDriven.Enabled", True)
                client.render_refresh()
                cull_recovered = client.render_culling()["result"]
                self.assertTrue(cull_recovered["enabled"])
                self.assertGreaterEqual(cull_recovered["total_instances"], 100000)

                # 6. Disable Hi-Z via CVar -> culled_hiz drops to 0 and visible_instances jumps sharply
                client.cvar_set("r.GpuDriven.HiZEnabled", False)
                client.render_refresh()
                cull_no_hiz = client.render_culling()["result"]
                self.assertEqual(cull_no_hiz["instances_culled_hiz"], 0)
                self.assertGreater(cull_no_hiz["visible_instances"], cull_full["visible_instances"] + 60000)

                # 7. Re-enable Hi-Z, switch to lod-heatmap visualization, capture screenshot, check zero errors
                client.cvar_set("r.GpuDriven.HiZEnabled", True)
                client.scene_set("/PostProcess", components={"PostProcess": {"visualization_mode": "lod-heatmap"}})
                client.render_refresh()
                lod_png = out_dir / "lod_heatmap.png"
                client.screenshot(lod_png)
                self.assertTrue(lod_png.is_file() and lod_png.stat().st_size > 500)

                err_logs = client.logs(min_severity="error")["result"]
                self.assertEqual(err_logs["count"], 0, f"Unexpected engine errors: {err_logs}")
        finally:
            if temp_ctx is not None:
                temp_ctx.cleanup()


if __name__ == "__main__":
    unittest.main()
