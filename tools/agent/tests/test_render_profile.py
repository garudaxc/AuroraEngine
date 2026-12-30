"""Windows render profile and RenderDoc command contracts (real application opt-in)."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

with patch.object(sys, "path", [str(Path(__file__).resolve().parents[1]), *sys.path]):
    from aurora_cli import build_parser
    from aurora_client import AuroraSession

EXE = os.getenv("AURORA_AGENT_TEST_EXE")
RENDERER = os.getenv("AURORA_AGENT_TEST_RENDERER", "vulkan")


class RenderProfileCommands(unittest.TestCase):
    def test_cli(self):
        parser = build_parser()
        profile = parser.parse_args(["render", "profile", "--session", "mp"])
        self.assertEqual((profile.action, profile.session), ("profile", "mp"))
        capture = parser.parse_args(["renderdoc", "capture", "--session", "mp", "--frames", "2", "--delay", "8"])
        self.assertEqual((capture.action, capture.frames, capture.delay), ("capture", 2, 8))
        status = parser.parse_args(["renderdoc", "status", "--session", "mp"])
        self.assertEqual(status.action, "status")


@unittest.skipUnless(os.name == "nt" and EXE, "requires Windows and AURORA_AGENT_TEST_EXE")
class RenderProfileRuntime(unittest.TestCase):
    def rejected(self, exe, text, *args):
        result = subprocess.run([str(exe), "--renderer", RENDERER, "--headless", "--smoke",
                                 "--render-profile", *args], capture_output=True, timeout=50)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(text.encode(), result.stderr)

    def test_invalid_combinations(self):
        self.rejected(EXE, "Expected --render-profile", "other")
        if RENDERER == "dx11":
            self.rejected(EXE, "requires a Windows Vulkan build", "mobile")
        else:
            for switch, value in (("--rtao", "on"), ("--shadow", "rt")):
                self.rejected(EXE, "Hardware ray tracing", "mobile", switch, value)
            self.rejected(EXE, "Demo unavailable", "mobile", "--demo", "vfx")
            self.rejected(EXE, "Select a packaged", "mobile", "--model", "custom.glb")

    def test_missing_and_modified_publication(self):
        if RENDERER != "vulkan":
            return
        source = Path(EXE).resolve()
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            exe = root / source.name
            shutil.copyfile(source, exe)
            for dll in source.parent.glob("*.dll"):
                shutil.copyfile(dll, root / dll.name)
            self.rejected(exe, "resources missing", "mobile")
            manifest = source.parent / "mobile/manifest.json"
            if manifest.exists():
                assets = root / "mobile/assets"
                assets.mkdir(parents=True)
                shutil.copyfile(manifest, assets.parent / manifest.name)
                (assets / "mobile.cfg").write_text("r.ForwardPlus.TileSize 7\n", encoding="utf-8")
                self.rejected(exe, "stale Mobile Preview file", "mobile")

    def test_default_desktop_and_capture_permissions(self):
        for mode in ("dev", "readonly"):
            with self.subTest(mode=mode), tempfile.TemporaryDirectory() as logs:
                session = AuroraSession(EXE, renderer=RENDERER, headless=True, agent_mode=mode,
                                        log_dir=logs, startup_timeout_s=60)
                with session as c:
                    profile = c.render_profile()["result"]
                    self.assertEqual((profile["profile"], profile["renderer"]), ("desktop", RENDERER))
                    self.assertFalse(profile["mobile_reflections"])
                    rd = c.renderdoc_status()["result"]
                    if mode == "dev":
                        for params in (dict(delay=-1), dict(frames=17), dict(frames=0), dict(delay=3601)):
                            reply = c.request("renderdoc.capture", params, raise_on_error=False)
                            self.assertEqual(reply["error"]["code"], "invalid_params", reply)
                    if mode == "readonly" or not rd["available"]:
                        reply = c.request("renderdoc.capture", {}, raise_on_error=False)
                        expected = "permission_denied" if mode == "readonly" else "renderdoc_unavailable"
                        self.assertEqual(reply["error"]["code"], expected, reply)
                    self.assertEqual(c.logs(min_severity="error")["result"]["count"], 0)
                self.assertNotIn("Validation Error", "".join(session.read_output()))


if __name__ == "__main__":
    unittest.main()
