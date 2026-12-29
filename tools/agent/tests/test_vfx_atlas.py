"""Exercise file-backed GPU sprites in a disposable copy of a CharacterSample package."""
import json
import os
from pathlib import Path
import shutil
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch
import zlib

with patch.object(sys, "path", [str(Path(__file__).resolve().parents[1]), *sys.path]):
    from aurora_client import AuroraAgentError, AuroraSession, compare_png, decode_png_rgb

EXE = os.environ.get("AURORA_AGENT_TEST_EXE")
RENDERER = os.environ.get("AURORA_AGENT_TEST_RENDERER", "vulkan")


def atlas_png():
    """Two rows of red, green, blue and transparent white frames, four texels per side."""
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    header = struct.pack(">IIBBBBB", 8, 8, 8, 6, 0, 0, 0)
    top = b"\0" + bytes((255, 0, 0, 255)) * 4 + bytes((0, 255, 0, 255)) * 4
    bottom = b"\0" + bytes((0, 0, 255, 255)) * 4 + bytes((255, 255, 255, 0)) * 4
    data = zlib.compress(top * 4 + bottom * 4)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", data) + chunk(b"IEND", b"")


@unittest.skipUnless(os.name == "nt" and EXE, "requires Windows and AURORA_AGENT_TEST_EXE")
class VfxAtlasTests(unittest.TestCase):
    def test_rgba_frames_and_invalid_siblings(self):
        with tempfile.TemporaryDirectory(prefix="aurora_atlas_") as temp:
            root = Path(temp)
            source = Path(EXE).resolve()
            package = root / "package"
            shutil.copytree(source.parent / "assets", package / "assets")
            shutil.copy2(source, package)
            for pattern in ("*.shaderpack", "*.dll", "*.cfg"):
                for file in source.parent.glob(pattern):
                    shutil.copy2(file, package)
            masks = package / "assets" / "demos" / "atlas_test"
            masks.mkdir()
            (masks / "frames.png").write_bytes(atlas_png())
            out = Path(os.environ.get("AURORA_AGENT_TEST_OUT") or temp).resolve() / RENDERER / "vfx_atlas"
            out.mkdir(parents=True, exist_ok=True)
            session = AuroraSession(package / source.name, renderer=RENDERER, headless=True,
                                    extra_args=["--demo", "vfx", "--width", "640", "--height", "360"],
                                    cwd=root, log_dir=out, startup_timeout_s=90)
            with patch.dict(os.environ, {"GA_TEST_VK_VALIDATION": "1"}), session as client:
                client.pause()
                if RENDERER == "vulkan":
                    self.assertTrue(client.cvar_describe("r.Vulkan.ValidationLayer")["result"]["value"])
                client.scene_set("/Fire", active=False)
                anchor = [0, 0, .78]
                client.scene_set("/Impact", transform={"position": anchor})
                definition = {"version": 1, "layers": [
                    {"id": "sheet", "render": {"mask": {"file": "atlas_test/frames.png"},
                        "columns": 2, "rows": 2, "blend": "premultiplied"}},
                    {"id": "missing", "render": {"mask": {"file": "atlas_test/absent.png"}}},
                    {"id": "bad_grid", "render": {"mask": {"file": "atlas_test/frames.png"}, "columns": 3}},
                ]}
                client.scene_batch({"effects": {"impact": definition}}, expected_revision=client.status()["revision"])
                for tick in (0, 15, 30, 45, 60):
                    client.scene_invoke("/Impact", "ParticleEffect", "seek", {"tick": tick})
                    client.render_refresh()
                    stats = client.render_stats(detail="full")["result"]["vfx"]
                    rows = {row["id"]: row for row in stats["layers"]}
                    self.assertEqual(stats["draws"], int(tick < 60), stats)
                    self.assertEqual(rows["sheet"]["draws"], int(tick < 60), rows)
                    for layer, reason in (("missing", "mask_error"), ("bad_grid", "atlas_error")):
                        self.assertEqual(rows[layer]["skipped"], reason, rows)
                        self.assertTrue(rows[layer]["error"], rows)
                    image = out / f"tick_{tick}.png"
                    client.screenshot(image, include_ui=False)
                    if tick < 45:
                        projected = client.camera_project([anchor])["result"]["items"][0]
                        self.assertTrue(projected["in_frustum"], projected)
                        x, y = map(round, projected["pixel"])
                        _, _, pixels = decode_png_rgb(image, rows=(y, y + 1))
                        rgb = pixels[3*x:3*x + 3]
                        channel = tick // 15
                        self.assertGreater(rgb[channel], max(rgb[:channel] + rgb[channel+1:]) + 40, (tick, list(rgb)))
                delta = compare_png(out / "tick_45.png", out / "tick_60.png")
                self.assertLess(delta["mae"], .01, delta)
                # An asset repaired at the same path must recover on scene reload.
                saved = root / "reload.json"
                client.scene_save(saved)
                (masks / "absent.png").write_bytes(atlas_png())
                client.scene_load(path=saved)
                client.scene_invoke("/Impact", "ParticleEffect", "seek", {"tick": 1})
                client.render_refresh()
                recovered = client.render_stats(detail="full")["result"]["vfx"]
                self.assertEqual(recovered["warnings"], 1, recovered)
                self.assertEqual(recovered["draws"], 2, recovered)
                # A bad layer must block finalization even if the artist has muted it.
                client.scene_invoke("/Impact", "ParticleEffect", "isolate", {"mute": "bad_grid"})
                client.render_refresh()
                with self.assertRaises(AuroraAgentError) as failure:
                    client.scene_save(root / "rejected.json", finalize=True)
                self.assertEqual(failure.exception.code, "not_ready")
                self.assertFalse((root / "rejected.json").exists())
                client.scene_invoke("/Impact", "ParticleEffect", "isolate", {})
                client.scene_batch({"effects": {"impact": {"version": 1, "layers": definition["layers"][:1]}}})
                client.render_refresh()
                accepted = root / "accepted.json"
                client.scene_save(accepted, finalize=True)
                doc = json.loads(accepted.read_text(encoding="utf-8"))
                self.assertIn("effects/atlas_test/frames.png", [f["path"] for f in doc["scene_recipe"]["files"]])
                before = out / "before_rejection.png"
                client.screenshot(before, include_ui=False)
                # Modify only the temporary resource, preserving file size and the live scene.
                raw = atlas_png()
                (masks / "frames.png").write_bytes(raw[:-1] + bytes([raw[-1] ^ 1]))
                job = client.scene_load_async(path=accepted)["result"]["id"]
                rejected = client.scene_load_wait(job)["result"]
                self.assertFalse(rejected["committed"], rejected)
                self.assertIn("content changed", rejected["error"])
                (masks / "frames.png").write_bytes(raw)
                # A plain document has no recipe manifest. Candidate preparation itself
                # must check the atlas, even for a layer that has not started emitting.
                del doc["scene_recipe"], doc["scene_context"]
                layer = doc["procedural_assets"]["effects"]["impact"]["layers"][0]
                layer["start"] = 5
                layer["render"]["columns"] = 3
                job = client.scene_load_async(document=doc)["result"]["id"]
                rejected = client.scene_load_wait(job)["result"]
                self.assertFalse(rejected["committed"], rejected)
                self.assertIn("sheet", rejected["error"])
                client.render_refresh()
                after = out / "after_rejection.png"
                client.screenshot(after, include_ui=False)
                self.assertEqual(compare_png(before, after)["max_diff"], 0)
                errors = client.logs(min_severity="error", detail="full")["result"]
                self.assertEqual(errors["count"], 0, errors)
            self.assertEqual(session.exit_code, 0)
            self.assertNotIn("Validation Error", "".join(session.read_output()))
