"""Offline checks for the single-app entry point and packaged demo manifests."""
import contextlib
import io
import json
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

AGENT = Path(__file__).resolve().parents[1]
with patch.object(sys, "path", [str(AGENT), *sys.path]):
    import aurora_cli as cli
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


if __name__ == "__main__":
    unittest.main()
