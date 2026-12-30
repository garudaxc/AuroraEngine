"""Offline checks for the single-app entry point and packaged demo manifests."""
import contextlib
import io
import json
import sys
import tempfile
import unittest
from copy import deepcopy
from pathlib import Path
from unittest.mock import Mock, patch

AGENT = Path(__file__).resolve().parents[1]
with patch.object(sys, "path", [str(AGENT), *sys.path]):
    import aurora_cli as cli
    import aurora_client
    import compare_terrain_valley as valley
    import verify_demo
    import verify_android_character


class DemoSuiteTests(unittest.TestCase):
    def run_cli(self, *args):
        with patch.object(sys, "argv", ["aurora_cli", "verify", *args]), contextlib.redirect_stderr(io.StringIO()):
            return cli.main()

    def test_uses_only_character(self):
        with patch.object(cli, "run_demo_suite") as verify:
            rc = self.run_cli("--suite", "demo", "--renderer", "dx11", "--scenario", "particles",
                              "--character-sample", "CharacterSample.exe", "--out-dir", "frames")
        self.assertEqual(rc, 0)
        verify.assert_called_once_with(Path("CharacterSample.exe"), "dx11", Path("frames"), "particles")

    def test_incomplete_options_fail(self):
        self.assertEqual(self.run_cli("--suite", "demo"), 1)
        self.assertEqual(self.run_cli("--suite", "all", "--fbx-viewer", "fbx.exe"), 1)
        self.assertEqual(self.run_cli("--suite", "smoke", "--scenario", "ridge"), 1)
        with self.assertRaises(SystemExit):
            self.run_cli("--suite", "demo", "--scenario", "missing")
        with self.assertRaises(ValueError):
            verify_demo.run_demo_suite(Path("missing/CharacterSample.exe"), "dx11", Path("unused"))

    def test_night_is_separate_from_daily_and_preserves_demo_ids(self):
        groups = {}
        for name, (group, mode) in verify_demo.DEMO_MODES.items():
            self.assertNotIn(mode, groups.setdefault(group, {}))
            groups[group][mode] = name
        self.assertEqual(groups, {
            "character": {"standard": "baseline", "rt": "rt-flat", "projectors": "projectors",
                          "reflections": "studio-reflections"},
            "yard": {"standard": "station", "daylight": "outdoor-lighting", "inspection": "inspection"},
            "stress": {"ridge": "ridge", "depot": "depot"},
            "terrain-valley": {"standard": "terrain-valley"},
            "particles": {"standard": "particles"},
            "vfx": {"standard": "vfx"},
            "night-lighting": {"standard": "night-lighting"},
            "ocean": {"standard": "ocean"},
        })
        self.assertNotIn("night-lighting", verify_demo.DAILY)
        self.assertNotIn("vfx", verify_demo.DAILY)
        with patch.object(cli, "run_demo_suite") as verify:
            self.assertEqual(self.run_cli("--suite", "demo", "--renderer", "vulkan", "--scenario",
                                          "night-lighting", "--character-sample", "CharacterSample.exe",
                                          "--out-dir", "frames"), 0)
            verify.assert_called_once_with(Path("CharacterSample.exe"), "vulkan", Path("frames"), "night-lighting")

    def test_render_scenarios_are_opt_in_on_both_hosts(self):
        for name in ("ocean", "studio-reflections", "terrain-valley"):
            with self.subTest(name=name):
                self.assertNotIn(name, verify_demo.DAILY)
                with patch.object(cli, "run_demo_suite") as desktop:
                    self.assertEqual(self.run_cli("--suite", "demo", "--scenario", name,
                                                  "--character-sample", "CharacterSample.exe", "--out-dir", "frames"), 0)
                    desktop.assert_called_once_with(Path("CharacterSample.exe"), "vulkan", Path("frames"), name)
                self.assertNotIn(name, verify_android_character.MOBILE)
                with patch.object(verify_android_character, "run_android_character_suite") as android:
                    self.assertEqual(self.run_cli("--suite", "android-character", "--scenario", name,
                                                  "--serial", "phone", "--out-dir", "frames"), 0)
                    android.assert_called_once_with("phone", Path("frames"), name)

    def test_studio_places_the_actor_and_receiver_on_the_reflection_plane(self):
        path = AGENT.parents[1] / "dev/data/sample/character/demos/studio-reflections.json"
        recipe = json.loads(path.read_text(encoding="utf-8"))
        nodes = {node["name"]: node for node in recipe["nodes"]}
        self.assertEqual(len(nodes), len(recipe["nodes"]))
        self.assertEqual(recipe["initial_view"], 1)
        self.assertGreaterEqual(len(recipe["views"]), 4)
        self.assertFalse(recipe["Environment"]["infinite_ground_enabled"])
        self.assertEqual(recipe["spawn"][2], 0)
        self.assertEqual(recipe["PostProcess"]["reflections"]["plane_height"], 0)
        self.assertEqual(nodes["Floor"]["transform"]["position"][2], 0)
        floor = nodes["Floor"]["components"]["Model"]
        self.assertEqual(floor["primitive_kind"], "plane")
        self.assertTrue(floor["planar_receiver"] and floor["ssr_receiver"])
        self.assertTrue(nodes["Plinth"]["components"]["Model"]["ssr_receiver"])

    def test_daily_collects_all_results_even_on_failure(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            app = root / "CharacterSample.exe"
            app.touch()
            with patch.object(verify_demo, "run_case", side_effect=[None, AssertionError("collision"), None]), \
                    contextlib.redirect_stdout(io.StringIO()), self.assertRaisesRegex(AssertionError, "collision"):
                verify_demo.run_demo_suite(app, "vulkan", root)
            cases = json.loads((root / "report.json").read_text(encoding="utf-8"))["cases"]
            self.assertEqual(list(cases), ["baseline", "station", "particles"])
            self.assertEqual([case["status"] for case in cases.values()], ["passed", "failed", "passed"])

    def test_scenes_are_packaged_and_have_valid_cameras(self):
        root = AGENT.parents[1] / "dev/data/sample/character/demos"
        for name in verify_demo.SCENARIOS:
            if name == "baseline":
                continue
            data = json.loads((root / (name + ".json")).read_text(encoding="utf-8"))
            self.assertEqual(len(data["spawn"]), 3)
            self.assertLessEqual(data.get("initial_view", 0), len(data["views"]))
            for view in data["views"]:
                self.assertNotEqual(view["eye"], view["target"])
                self.assertTrue(1 < view["fov"] < 175)
            for node in data.get("nodes", []):
                self.assertNotIn(node["name"], {"Character", "MainCamera", "SunLight", "Environment", "PostProcess"})


class ValleyDemoTests(unittest.TestCase):
    """Exercise the variant checks without launching a renderer or exporting maps."""
    def setUp(self):
        path = AGENT.parents[1] / "dev/data/sample/character/demos/terrain-valley.json"
        nodes = json.loads(path.read_text(encoding="utf-8"))["nodes"]
        self.valley = next(n["components"]["Terrain"] for n in nodes if n["name"] == "Terrain")
        self.valley.update(actual_height_range=[0, 120], timings_ms={}, estimated_vram_bytes=1,
                           mask_names=[*verify_demo._VALLEY_MASKS, "channel", "divide"])
        self.classic = dict(self.valley, landform_mode="classic", mask_names=list(verify_demo._VALLEY_MASKS))
        self.disabled = deepcopy(self.valley)
        for phase in ("hydraulic", "thermal"):
            self.disabled["erosion"][phase]["enabled"] = False
        for mask in ("flow", "erosion", "deposition"):
            self.disabled["mask_names"].remove(mask)
        self.client = Mock()
        self.client.render_stats.return_value = {"result": {"terrain": {"visible_patches": 1}}}
        self.client.screenshot.return_value = {"result": {"stats": {"non_black_ratio": 1, "luma_stddev": 30}}}
        self.client.terrain_summary.side_effect = [{"result": {"terrains": [t]}}
                                                   for t in (self.valley, self.disabled, self.classic)]
        self.client.terrain_sample.side_effect = self.grid
        stack = contextlib.ExitStack()
        self.addCleanup(stack.close)
        self.paths = stack.enter_context(patch.object(verify_demo, "_valley_paths"))
        stack.enter_context(patch.object(verify_demo, "_run_valley_road"))
        stack.enter_context(patch.object(verify_demo, "compare_png", return_value={"changed_ratio": .2}))

    def grid(self, points, *, masks):
        delta = .1 if self.client.terrain_set_recipe.called else 0
        return {"result": {"samples": [
            dict(inside=True, height=x / 4 + delta,
                 masks=dict(mountain=int(x > 0), ridge=int(y < 0), channel=int(x < 0), divide=int(y > 0)))
            for x, y in points]}}

    def test_confluence_checks_local_shadow_without_disabling_casting(self):
        width, height = 640, 360
        clear = bytes([120]) * (width * height * 3)
        shaded = bytearray(clear)
        with patch.object(verify_demo, "decode_png_rgb", side_effect=lambda path:
                          (width, height, clear if path == "clear" else shaded)):
            def check():
                return verify_demo._valley_bank_shadows("lit", "clear")

            with self.assertRaisesRegex(AssertionError, "No directional shadow"):
                check()
            shaded[:96] = bytes(96)
            self.assertEqual(check(), [0., 0.])
            for y in range(74, 80):
                start = (y * width + 49) * 3
                shaded[start:start+12] = bytes(12)
            with self.assertRaisesRegex(AssertionError, "self-shadow"):
                check()

    def test_watershed_preserves_recipe_and_checks_both_profiles(self):
        self.assertEqual(self.valley["landform_mode"], "watershed")
        report = {}
        verify_demo.check_terrain_valley(self.client, Path("unused"), report, mobile=True)
        off, classic = self.client.terrain_set_recipe.call_args_list
        self.assertEqual(off.kwargs, dict(node="/Terrain", erosion=self.disabled["erosion"]))
        self.assertEqual(classic.kwargs, dict(node="/Terrain", landform_mode="classic", erosion=self.valley["erosion"]))
        self.assertAlmostEqual(report["erosion_off"]["mean_height_change_m"], .1)
        self.assertEqual(self.paths.call_count, 2)
        self.assertIn("landform_diff", report)

    def test_valley_must_report_watershed_before_comparison(self):
        missing = self.valley.copy()
        missing.pop("landform_mode")
        for terrain in (missing, self.classic):
            self.client.terrain_summary.side_effect = [{"result": {"terrains": [terrain]}}]
            with self.assertRaisesRegex(AssertionError, "landform_mode"):
                verify_demo.check_terrain_valley(self.client, Path("unused"), {}, mobile=True)
        self.client.terrain_set_recipe.assert_not_called()

    def test_watershed_rejects_empty_or_duplicate_masks(self):
        for divide in (lambda s: 0, lambda s: s["channel"], lambda s: 1.1):
            def invalid(points, *, masks):
                grid = self.grid(points, masks=masks)
                for sample in grid["result"]["samples"]:
                    sample["masks"]["divide"] = divide(sample["masks"])
                return grid
            self.client.terrain_sample.side_effect = invalid
            with self.assertRaisesRegex(AssertionError, "divide"):
                verify_demo._valley_landform(self.client, {}, mobile=False)

    def test_mode_change_cannot_also_change_seed(self):
        self.classic["seed"] += 1
        with self.assertRaisesRegex(AssertionError, "seed"):
            verify_demo.check_terrain_valley(self.client, Path("unused"), {}, mobile=True)

    def test_erosion_toggle_preserves_non_erosion_masks(self):
        self.disabled["mask_names"].remove("riverbank")
        with self.assertRaises(AssertionError):
            verify_demo.check_terrain_valley(self.client, Path("unused"), {}, mobile=True)


class ValleyComparisonTests(unittest.TestCase):
    def test_hillshade_faces_the_sun_on_both_world_axes(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "relief.png"

            def shade(heights, light=(-.76, -.36, .54)):
                path.write_bytes(valley.hillshade(heights, 3, 3, light))
                width, height, rgb = aurora_client.decode_png_rgb(path)
                self.assertEqual((width, height), (3, 3))
                self.assertEqual(len(set(rgb)), 1)  # A planar slope stays uniform up to the edges.
                return rgb[0]

            flat = shade([0] * 9)
            west = [-1, 0, 1] * 3
            south = [1] * 3 + [0] * 3 + [-1] * 3  # First row is north.
            for slope in (west, south):
                self.assertGreater(shade(slope), flat)
                self.assertTrue(0 < shade(slope[::-1]) < flat)
            self.assertEqual(shade(west), shade(west, (-76, -36, 54)))

    def test_mountain_metrics_reuse_classic_points_when_masks_move(self):
        def capture(c, mode, out, side, record):
            record.update(seed=3107, features=[], erosion={}, height_ops=[], world_size_xy=[512, 512],
                          heightmap_resolution=1024, splatmap_resolution=1024, sun={},
                          views=[dict(view=4, viewport=[0, 0, 1280, 720], view_projection=[1] * 16)])
            # Classic selects the first two cells. Watershed moves the mountain to the third.
            if mode == "classic":
                cells = [(1, 45, .5), (1, 55, .8), (.2, 10, .1), (1, 90, 1)]
            else:
                cells = [(0, 25, .7), (0, 35, .9), (1, 10, .1), (1, 90, 1)]
            c.terrain_sample.return_value = {"result": {"samples": [
                dict(inside=True, height=int(mode == "watershed"), slope_deg=slope, splat_weights=[1 - r, 0, 0, r],
                     masks=dict(mountain=m, road=0, riverbank=.01 if i == 3 else 0, riverbed=0))
                for i, (m, slope, r) in enumerate(cells)]}}
            return valley._sample(c, side, 3)

        with tempfile.TemporaryDirectory() as folder, patch.object(aurora_client, "AuroraSession") as session, \
                patch.object(valley, "_capture", side_effect=capture), contextlib.redirect_stdout(io.StringIO()):
            session.return_value.exit_code = 0
            session.return_value.read_output.return_value = ("", "")
            c = session.return_value.__enter__.return_value
            c.request.return_value = {"result": {"id": "terrain-valley-classic", "view": 4}}
            c.logs.return_value = {"result": {"count": 0}}
            report = valley.compare("unused.exe", "dx11", folder, side=2)
        self.assertEqual(report["classic"]["mountains"], dict(count=2, median_slope_deg=50,
                         slope_over_45_ratio=.5, rock_over_half_ratio=.5))
        self.assertEqual(report["watershed"]["mountains"], dict(count=2, median_slope_deg=30,
                         slope_over_45_ratio=0, rock_over_half_ratio=1))
        self.assertEqual(report["watershed"]["own_mountains"]["median_slope_deg"], 10)


if __name__ == "__main__":
    unittest.main()
