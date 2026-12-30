"""Offline & live regression tests for M1 Terrain CDLOD & Jolt Physics Agent protocol."""

from __future__ import annotations

import io
import json
import os
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path
from unittest.mock import patch

AGENT_DIR = Path(__file__).resolve().parents[1]
REPO_ROOT = AGENT_DIR.parent.parent
if str(AGENT_DIR) not in sys.path:
    sys.path.insert(0, str(AGENT_DIR))

import aurora_cli
from aurora_client import AuroraAgentError, AuroraPipeClient, AuroraSession
import scene_templates


def _find_character_exe(renderer: str) -> Path | None:
    env_key = "AURORA_AGENT_TEST_CHARACTER_EXE"
    if os.environ.get(env_key):
        p = Path(os.environ[env_key])
        if p.is_file():
            return p
    suffix = "vk" if renderer == "vulkan" else "dx11"
    for cfg in ("release", "debug"):
        cand = REPO_ROOT / "Binaries" / f"Character-{suffix}-{cfg}" / "CharacterSample.exe"
        if cand.is_file():
            return cand
    return None


class TerrainPhysicsOfflineTests(unittest.TestCase):
    def test_help_tree_exposes_terrain_and_physics(self) -> None:
        tree = aurora_cli._help_tree()
        self.assertIn("terrain", tree["commands"])
        self.assertIn("physics", tree["commands"])

    def test_cli_parses_terrain_and_physics_subcommands(self) -> None:
        parser = aurora_cli.build_parser()

        a1 = parser.parse_args(["terrain", "summary", "--session", "outdoor", "--detail", "full"])
        self.assertEqual(a1.subcommand, "terrain")
        self.assertEqual(a1.action, "summary")
        self.assertEqual(a1.detail, "full")

        a2 = parser.parse_args([
            "terrain", "sculpt", "--session", "outdoor", "--node", "/Terrain",
            "--op", "flatten_disk", "--center", "0,0", "--radius", "8",
            "--falloff", "12", "--target-height", "0", "--sync",
        ])
        self.assertEqual(a2.op, "flatten_disk")
        self.assertEqual(a2.radius, 8.0)
        self.assertTrue(a2.sync)

        river = parser.parse_args(["terrain", "sculpt", "--session", "outdoor",
                                   "--op", "river", "--profile", "natural"])
        self.assertEqual(river.profile, "natural")

        a3 = parser.parse_args([
            "physics", "raycast", "--session", "outdoor",
            "--origin", "0,0,100", "--dir", "0,0,-1", "--max-dist", "200", "--layers", "terrain,static",
        ])
        self.assertEqual(a3.subcommand, "physics")
        self.assertEqual(a3.action, "raycast")
        self.assertEqual(a3.max_dist, 200.0)

        a4 = parser.parse_args([
            "physics", "drop-to-ground", "--session", "outdoor",
            "--node", "/Boulder01", "--align-normal", "--apply", "--expected-revision", "12",
        ])
        self.assertEqual(a4.action, "drop-to-ground")
        self.assertTrue(a4.align_normal)
        self.assertTrue(a4.apply)
        self.assertEqual(a4.expected_revision, 12)

    def test_vector_and_points_parsers(self) -> None:
        self.assertEqual(aurora_cli._parse_float_vec("1.5, -2, 3.25", 3, "v"), [1.5, -2.0, 3.25])
        self.assertEqual(aurora_cli._parse_float_vec("[4, 5]", 2, "v"), [4.0, 5.0])
        self.assertEqual(
            aurora_cli._parse_points_arg("0,0;15,20;-30,45", 2, "pts"),
            [[0.0, 0.0], [15.0, 20.0], [-30.0, 45.0]],
        )
        self.assertEqual(
            aurora_cli._parse_points_arg("[[1,2],[3,4]]", 2, "pts"),
            [[1.0, 2.0], [3.0, 4.0]],
        )

    def test_landform_cli_sdk_payloads(self) -> None:
        def request(*args):
            with patch.object(sys, "argv", ["aurora_cli", "terrain", *args, "--pipe", "test"]), \
                    patch.object(AuroraPipeClient, "_send_raw", return_value=b'{"ok":true}') as send, \
                    redirect_stdout(io.StringIO()):
                self.assertEqual(aurora_cli.main(), 0)
                return json.loads(send.call_args.args[0])

        query = request("sample", "--node", "/Terrain", "--points", "1,2;3,4", "--masks", "riverbed, road")
        self.assertEqual(query["command"], "terrain.sample")
        self.assertEqual(query["params"], dict(node="/Terrain", points=[[1, 2], [3, 4]], masks=["riverbed", "road"]))
        self.assertNotIn("masks", request("sample", "--points", "0,0")["params"])
        road = request("sculpt", "--op", "road", "--start=-22,0", "--end", "31,41",
                       "--width", "5", "--max-slope-deg", "10", "--async", "--expected-revision", "12")
        self.assertEqual(road["params"], dict(op="road", start_xy=[-22, 0], end_xy=[31, 41],
                                              width=5, max_slope_deg=10, sync=False))
        self.assertEqual(road["expected_revision"], 12)
        terrain = dict(features=[dict(type="mountain_range", branches=3)], erosion=dict(hydraulic=dict(iterations=3)))
        update = request("set-recipe", "--json", json.dumps(terrain))
        self.assertEqual(update["params"], dict(terrain, sync=True))
        for mode in ("classic", "watershed"):
            switch = request("set-recipe", "--node", "/Terrain", "--landform-mode", mode,
                             "--expected-revision", "17")
            self.assertEqual(switch, dict(command="terrain.set_recipe", expected_revision=17,
                                          params=dict(node="/Terrain", landform_mode=mode, sync=True)))
        override = request("set-recipe", "--json", json.dumps(dict(terrain, landform_mode="classic")),
                           "--landform-mode", "watershed")
        self.assertEqual(override["params"], dict(terrain, landform_mode="watershed", sync=True))
        create = scene_templates.normalize_create_node(dict(op="create_node", name="Hills", terrain=terrain))
        self.assertEqual(create["components"]["Terrain"], terrain)

    def test_nordic_terrain_example_schema(self) -> None:
        recipe_path = AGENT_DIR / "examples" / "nordic_terrain.json"
        self.assertTrue(recipe_path.is_file(), f"Missing example: {recipe_path}")
        doc = json.loads(recipe_path.read_text(encoding="utf-8"))
        self.assertEqual(len(doc["world_size_xy"]), 2)
        self.assertEqual(len(doc["layers"]), 4)
        self.assertGreaterEqual(len(doc["height_ops"]), 4)
        self.assertGreaterEqual(len(doc["splat_ops"]), 1)
        self.assertIn("macro_variation", doc)

    def test_scene_templates_terrain_and_collider_shorthands(self) -> None:
        doc = {
            "templates": {
                "outdoor_patch": {
                    "root": {
                        "name": "OutdoorRoot",
                        "children": [
                            {
                                "name": "Hills",
                                "terrain": {
                                    "preset": "nordic_hills",
                                    "world_size_xy": [256.0, 256.0],
                                    "seed": 4201,
                                },
                            },
                            {
                                "name": "Boulder",
                                "primitive": "box",
                                "size": [2.0, 2.0, 1.5],
                                "pivot": "bottom",
                                "collider": {"mode": "box", "box_half_extents": [1.0, 1.0, 0.75]},
                            },
                            {
                                "name": "GhostDecor",
                                "primitive": "sphere",
                                "size": [0.4, 0.4, 0.4],
                                "collider": False,
                            },
                            {
                                "name": "TreeTrunk",
                                "primitive": "cylinder",
                                "size": [0.6, 0.6, 4.0],
                                "collider": "capsule",
                            },
                        ],
                    }
                }
            },
            "ops": [
                {"op": "spawn_template", "template": "outdoor_patch", "name": "HillScene"},
                {"op": "create_node", "name": "QuickTerrain", "terrain": "alpine_ridge"},
            ],
        }
        ops = scene_templates.expand_scene(doc)
        by_name = {op["name"]: op for op in ops if op.get("op") == "create_node"}

        self.assertEqual(by_name["Hills"]["components"]["Terrain"]["preset"], "nordic_hills")
        self.assertEqual(by_name["Boulder"]["components"]["Collider"]["mode"], "box")
        self.assertEqual(by_name["GhostDecor"]["components"]["Collider"]["mode"], "none")
        self.assertFalse(by_name["GhostDecor"]["components"]["Collider"]["enabled"])
        self.assertEqual(by_name["TreeTrunk"]["components"]["Collider"]["mode"], "capsule")
        self.assertEqual(by_name["QuickTerrain"]["components"]["Terrain"]["preset"], "alpine_ridge")

        # Duplicate Terrain field between shorthand and components must fail
        with self.assertRaises(ValueError):
            scene_templates.normalize_create_node({
                "op": "create_node",
                "name": "Bad",
                "terrain": {"preset": "flat"},
                "components": {"Terrain": {"preset": "canyon"}},
            })


class TerrainPhysicsLiveTests(unittest.TestCase):
    def _run_live_suite_for_renderer(self, renderer: str) -> None:
        exe = _find_character_exe(renderer)
        if exe is None:
            self.skipTest(f"CharacterSample ({renderer}) executable not found.")

        recipe_path = AGENT_DIR / "examples" / "nordic_terrain.json"
        recipe_doc = json.loads(recipe_path.read_text(encoding="utf-8"))
        # Use 256 resolution for snappy regression turnaround while exercising full CDLOD + compression + Jolt stack.
        recipe_doc["heightmap_resolution"] = 256
        recipe_doc["splatmap_resolution"] = 256
        recipe_doc["layer_texture_resolution"] = 256

        # 1. Verify readonly mode blocks terrain/physics mutations while allowing read-only queries
        with AuroraSession(exe, renderer=renderer, agent_mode="readonly", headless=True, startup_timeout_s=30.0) as ro_client:
            ro_status = ro_client.physics_status()
            self.assertTrue(ro_status["ok"])
            ro_sum = ro_client.terrain_summary()
            self.assertTrue(ro_sum["ok"])
            with self.assertRaises(AuroraAgentError) as ctx_err:
                ro_client.terrain_set_recipe(recipe_doc, node="/Terrain", create_if_missing=True)
            self.assertEqual(ctx_err.exception.code, "permission_denied")

        # 2. Full dev-mode end-to-end terrain + physics + character + checkpoint + 3-view capture verification
        with tempfile.TemporaryDirectory(prefix=f"aurora_m1_{renderer}_") as tmp_dir:
            out_dir = Path(tmp_dir)
            session = AuroraSession(exe, renderer=renderer, agent_mode="dev", headless=True, startup_timeout_s=45.0)
            with session as client:
                client.pause()

                # Apply nordic_terrain.json recipe synchronously
                set_resp = client.terrain_set_recipe(
                    recipe_doc, node="/Terrain", create_if_missing=True, sync=True
                )
                self.assertTrue(set_resp["ok"])
                rev_after_set = set_resp["revision"]

                # Step 2 frames to ensure TerrainRenderer completes GPU uploads & diagnostic stats update
                client.step(frames=2)
                flush_resp = client.terrain_flush()
                self.assertTrue(flush_resp["ok"])
                self.assertEqual(flush_resp["result"]["count"], 1)

                summary = client.terrain_summary(detail="summary")
                self.assertTrue(summary["ok"])
                t0 = summary["result"]["terrains"][0]
                self.assertEqual(t0["path"], "/Terrain")
                self.assertEqual(t0["landform_mode"], "watershed")
                self.assertNotIn("watershed", t0["timings_ms"])
                self.assertEqual(t0["mask_names"], [])
                self.assertEqual(t0["build_state"], "ready")
                self.assertGreater(t0["compression_savings_pct"], 60.0)

                # Sample origin (flattened to 0m) and hillside (20, 15)
                s_before = client.terrain_sample([[0.0, 0.0], [20.0, 15.0]])
                self.assertTrue(s_before["ok"])
                h_origin = s_before["result"]["samples"][0]["height"]
                h_hill_before = s_before["result"]["samples"][1]["height"]
                self.assertAlmostEqual(h_origin, 0.0, delta=0.25)

                # Sculpt a hill at (20, 15) with optimistic concurrency check, then verify undo/redo
                sculpt_resp = client.terrain_sculpt(
                    "stamp_hill",
                    node="/Terrain",
                    center_xy=[20.0, 15.0],
                    radius=10.0,
                    falloff=6.0,
                    delta_height=10.0,
                    sync=True,
                    expected_revision=client.status()["revision"],
                )
                self.assertTrue(sculpt_resp["ok"])
                h_hill_after = client.terrain_sample([[20.0, 15.0]])["result"]["samples"][0]["height"]
                self.assertGreater(h_hill_after, h_hill_before + 8.0)

                client.scene_undo()
                h_hill_undone = client.terrain_sample([[20.0, 15.0]])["result"]["samples"][0]["height"]
                self.assertAlmostEqual(h_hill_undone, h_hill_before, delta=0.1)

                client.scene_redo()
                h_hill_redone = client.terrain_sample([[20.0, 15.0]])["result"]["samples"][0]["height"]
                self.assertAlmostEqual(h_hill_redone, h_hill_after, delta=0.1)

                # Spawn hovering boulder and drop it to ground with normal alignment
                spawn_resp = client.scene_spawn_primitive(
                    "box",
                    name="TestBoulder",
                    size=[2.0, 2.0, 1.6],
                    position=[6.0, 6.0, 40.0],
                    base_color=[0.35, 0.34, 0.32, 1.0],
                    roughness=0.85,
                )
                self.assertTrue(spawn_resp["ok"])

                drop_resp = client.physics_drop_to_ground(
                    node="/TestBoulder",
                    sink_m=0.05,
                    align_to_normal=True,
                    apply=True,
                )
                self.assertTrue(drop_resp["ok"])
                self.assertTrue(drop_resp["result"]["applied"])
                boulder_z = drop_resp["result"]["position"][2]
                self.assertLess(boulder_z, 15.0)

                # Verify physics.status, physics.raycast accuracy against terrain.sample, and physics.sweep
                p_status = client.physics_status()["result"]
                self.assertEqual(p_status["terrain_body_count"], 1)
                self.assertEqual(p_status["terrain_sample_resolution"], 256)
                self.assertIn("character", p_status)
                self.assertTrue(p_status["character"]["has_physics"])

                ray_t = client.physics_raycast(
                    [20.0, 15.0, 150.0], [0.0, 0.0, -1.0], max_distance=300.0, layers=["terrain"]
                )["result"]
                self.assertTrue(ray_t["hit"])
                self.assertEqual(ray_t["node_path"], "/Terrain")
                self.assertAlmostEqual(ray_t["point"][2], h_hill_redone, delta=0.02)

                sweep_hit = client.physics_sweep(
                    [6.0, 1.0, boulder_z],
                    [6.0, 11.0, boulder_z],
                    shape="sphere",
                    radius=0.25,
                    layers=["static"],
                )["result"]
                self.assertTrue(sweep_hit["hit"])
                self.assertEqual(sweep_hit["node_path"], "/TestBoulder")

                # Reset character onto terrain, save checkpoint, run + jump 45 frames, restore and verify determinism
                client.scene_invoke("/Character", "CharacterController", "reset", {})
                client.step(frames=4)
                client.checkpoint_save("m1_hill_start")

                def run_locomotion_burst() -> list[float]:
                    client.input_clear()
                    client.key_hold("W", frames=45)
                    client.key_hold("Shift", frames=45)
                    client.key_tap("Space", delay_frames=12)
                    client.step(frames=45)
                    return client.physics_status()["result"]["character"]["position"]

                pos_run1 = run_locomotion_burst()
                client.checkpoint_restore("m1_hill_start")
                pos_run2 = run_locomotion_burst()
                for a, b in zip(pos_run1, pos_run2):
                    self.assertAlmostEqual(a, b, delta=1e-3)

                # Verify Lit, WalkableSlope, and TerrainLod renders + render.stats terrain metrics
                for viz_mode in ("lit", "slope", "terrain-lod"):
                    client.scene_set("/PostProcess", components={"PostProcess": {"visualization_mode": viz_mode}})
                    client.step(frames=2)
                    shot = client.screenshot(out_dir / f"terrain_{renderer}_{viz_mode}.png")
                    self.assertTrue(shot["ok"])
                    self.assertTrue((out_dir / f"terrain_{renderer}_{viz_mode}.png").is_file())
                    self.assertGreater(shot["result"]["stats"]["non_black_ratio"], 0.25)

                stats = client.render_stats(detail="full")["result"]
                self.assertIn("terrain", stats)
                self.assertGreater(stats["terrain"]["visible_patches"], 0)
                self.assertGreater(stats["terrain"]["triangles"], 0)

                # Feature edits must survive reflection and history without changing the old op arrays.
                client.terrain_set_recipe(node="/Terrain", preset="flat", height_ops=[], splat_ops=[],
                                          features=[], erosion={}, world_size_xy=[128, 128],
                                          heightmap_resolution=128, splatmap_resolution=256)
                rev = client.status()["revision"]
                for patch_fields in (
                    dict(landform_mode="unknown"),
                    dict(landform_mode=1),
                    dict(features=[dict(type="road", points_xy=[[3, 0], [3, 0]])]),
                    dict(features=[dict(type="river", width=-1)]),
                    dict(features=[dict(type="road", start_xy=[0, 0])]),
                    dict(erosion=dict(hydraulic=dict(iterations=65))),
                    dict(erosion=dict(thermal=dict(strength=0.8))),
                ):
                    with self.assertRaises(AuroraAgentError) as bad:
                        client.terrain_set_recipe(node="/Terrain", **patch_fields)
                    self.assertEqual(bad.exception.code, "invalid_params")
                    self.assertEqual(client.status()["revision"], rev)
                road = client.terrain_sculpt("road", points_xy=[[0, -40], [0, 40]], width=6, layer=2,
                                             expected_revision=rev)["result"]
                self.assertEqual((road["kind"], road["height_op_count"], road["feature_count"]), ("feature", 0, 1))
                summary = client.terrain_summary()["result"]["terrains"][0]
                self.assertIn("road", summary["mask_names"])
                self.assertNotIn("paths", summary)
                full = client.terrain_summary(detail="full")["result"]["terrains"][0]
                self.assertEqual(full["features"][0]["type"], "road")
                self.assertFalse(full["paths_truncated"])
                self.assertEqual(full["paths"][0]["feature_index"], 0)
                self.assertEqual(len(full["paths"][0]["points"][0]), 3)
                self.assertIn("splat", full["timings_ms"])
                with self.assertRaises(AuroraAgentError) as bad:
                    client.terrain_sample([[0, 0]], masks=["invalid"])
                self.assertEqual(bad.exception.code, "invalid_params")

                def road_samples():
                    return client.terrain_sample([[0, 0], [12, 0], [0, 100]],
                                                 masks=["road", "riverbed"])["result"]["samples"]

                samples = road_samples()
                self.assertGreater(samples[0]["masks"]["road"], 0.95)
                self.assertEqual(samples[0]["dominant_layer"], 2)
                self.assertEqual(samples[0]["masks"]["riverbed"], 0)
                self.assertEqual(samples[1]["masks"]["road"], 0)
                self.assertFalse(samples[2]["inside"])
                self.assertEqual(samples[2]["masks"]["road"], 0)
                client.scene_undo()
                self.assertEqual(road_samples()[0]["masks"]["road"], 0)
                client.scene_redo()
                self.assertEqual(road_samples(), samples)

                # Zero engine error logs
                err_logs = client.logs(min_severity="error")["result"]
                self.assertEqual(err_logs["count"], 0, f"Unexpected engine errors ({renderer}): {err_logs}")

            self.assertEqual(session.exit_code, 0)
            if renderer == "vulkan":
                stdout, stderr = session.read_output()
                combined = stdout + "\n" + stderr
                marker = "Active RHI: Vulkan"
                after_init = combined.split(marker, 1)[1] if marker in combined else combined
                self.assertNotIn("Validation Error", after_init)

    def test_live_vulkan_terrain_and_physics(self) -> None:
        self._run_live_suite_for_renderer("vulkan")

    def test_live_dx11_terrain_and_physics(self) -> None:
        self._run_live_suite_for_renderer("dx11")


if __name__ == "__main__":
    unittest.main()
