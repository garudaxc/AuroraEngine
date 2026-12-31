"""Offline checks for mobile staging, integrity, and final APK comparisons."""
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch
from zipfile import ZipFile

TOOLS = Path(__file__).resolve().parents[2]
with patch.object(sys, "path", [str(TOOLS), *sys.path]):
    import mobile_preview as preview


class MobilePreviewTests(unittest.TestCase):
    def setUp(self):
        workspace = tempfile.TemporaryDirectory()
        self.addCleanup(workspace.cleanup)
        self.root = Path(workspace.name)
        self.directory = self.root / "mobile"
        self.apk = self.root / "sample.apk"
        self.shader = "fbxviewer.vulkan/cluster-build-pretransform.cs.spv"
        self.cfg = "assets/mobile.cfg"
        self.base = {self.cfg: b"quality=1", self.shader: b"code",
                     "assets/Xbot.glb": b"test model",
                     "fbxviewer.vulkan/forward-pbr-compact-solid.ps.spv": b"test program"}
        self.files = {**self.base, "assets/surfaces-v1/key/manifest.json": b"{}"}
        source = self.root / "mobile.cfg"
        source.write_bytes(self.files[self.cfg])
        model = self.root / "Xbot.glb"
        model.write_bytes(self.files["assets/Xbot.glb"])
        inputs = {Path("mobile.cfg"): source, Path("Xbot.glb"): model}
        for mock in (patch.object(preview.bake, "content", return_value=inputs),
                     patch.object(preview, "shader_source_id", return_value="source")):
            mock.start()
            self.addCleanup(mock.stop)
        self.data = self.stage(self.directory, self.files)

    @staticmethod
    def stage(directory, files):
        for name, content in files.items():
            target = directory / name
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(content)
        data = preview.manifest(directory, False)
        preview.bake.write_json(directory / "manifest.json", data)
        return data

    def package(self, files, *, version=None):
        sizes = {}
        with ZipFile(self.apk, "w") as apk:
            for name, content in files.items():
                if name.startswith("assets/"):
                    sizes[name[len("assets/"):]] = len(content)
                else:
                    name = "assets/" + name
                apk.writestr(name, content)
            apk.writestr("assets/character-index.json", json.dumps({
                "version": version or self.data["asset_id"], "files": sizes}))
            apk.writestr("lib/arm64-v8a/libgaengine_native.so", b"ignored")

    def test_pc_and_packaged_apk(self):
        self.assertEqual(preview.verify(self.directory), self.data)
        self.package(self.files)
        self.assertEqual(preview.verify(self.directory, self.apk), self.data)
        self.assertEqual(set(self.data["files"]), self.files.keys())
        self.assertEqual(self.data["profile"], "mobile")

    def test_android_runtime_profiles_are_separate_from_engine_assets(self):
        prof = "assets/dexopt/baseline.prof"
        meta = "assets/dexopt/baseline.profm"
        pair = {prof: b"pro\x00010\x00a", meta: b"prm\x00002\x00b"}
        for extra in (pair, {prof: pair[prof]}, {**pair, meta: b"bad"},
                      {**pair, "assets/dexopt/other": b"unindexed"}):
            self.package(self.files)
            with ZipFile(self.apk, "a") as apk:
                for name, content in extra.items():
                    apk.writestr(name, content)
            if extra == pair:
                self.assertEqual(preview.verify(self.directory, self.apk), self.data)
            else:
                with self.assertRaises(ValueError):
                    preview.verify(self.directory, self.apk)

    def test_apk_must_match_bytes_names_and_index(self):
        for files in ({**self.files, self.shader: b"CODE"},
                      {**self.files, self.cfg: b"quality=2"},
                      {**self.files, "fbxviewer.vulkan/ssr-legacy.ps.spv": b"legacy"},
                      {self.cfg: self.files[self.cfg]}):
            self.package(files)
            with self.assertRaisesRegex(ValueError, "APK vs Mobile Preview"):
                preview.verify(self.directory, self.apk)
        self.package(self.files, version="old")
        with self.assertRaisesRegex(ValueError, "version"):
            preview.verify(self.directory, self.apk)

    def test_corruption_and_stale_sources(self):
        (self.root / "mobile.cfg").write_bytes(b"quality=2")
        with self.assertRaisesRegex(ValueError, "mobile.cfg"):
            preview.verify(self.directory)
        (self.root / "mobile.cfg").write_bytes(self.files[self.cfg])
        with patch.object(preview, "shader_source_id", return_value="changed"):
            with self.assertRaisesRegex(ValueError, "Stale"):
                preview.verify(self.directory)
        (self.directory / self.shader).write_bytes(b"CODE")
        with self.assertRaisesRegex(ValueError, "pretransform"):
            preview.verify(self.directory)

    def test_publication_uses_android_recipe_and_rejects_mixed_inputs(self):
        target = self.root / "CharacterSample.exe"
        target.touch()
        assets = self.directory / "assets"
        shaders = self.directory / preview.SHADERS

        def invoke(args, *, check, cwd):
            self.assertTrue(check)
            self.assertEqual(cwd, self.root)
            if args[0] == "powershell":
                self.assertIn(str(preview.COMPILER), args)
                for flag in ("-MobileRender", "-SkipFbx", "-ForceRecompile", "-MobileShaderDebug"):
                    self.assertIn(flag, args)
                staging = Path(args[args.index("-OutputAssetsDir") + 1]) / preview.SHADERS
                staging.mkdir(parents=True)
                for shader in shaders.iterdir():
                    (staging / shader.name).write_bytes(shader.read_bytes())
            else:
                self.assertIn(str(self.root / "tools/prepare_android_character.py"), args)
                self.assertIn(str(target), args)
                index = Path(args[args.index("--apk-index") + 1])
                preview.bake.write_json(index, {"version": version})

        version = "stale"
        with patch.object(preview, "ROOT", self.root), patch.object(preview.bake, "STAGE", assets), \
                patch.object(preview.subprocess, "run", side_effect=invoke):
            with self.assertRaisesRegex(ValueError, "changed"):
                preview.publish(self.directory, True)
            self.assertEqual(preview.verify(self.directory), self.data)
            version = self.data["asset_id"]
            preview.publish(self.directory, True)
            self.assertTrue(preview.verify(self.directory)["shader_debug"])

    def test_clean_republication_preserves_unmanaged_files(self):
        staged = self.root / "next" / "mobile"
        updated = self.stage(staged, {**self.base, self.shader: b"new"})
        extra = self.directory / "user-file"
        extra.write_bytes(b"keep")
        with self.assertRaisesRegex(ValueError, "Unmanaged"):
            preview.install(staged, self.directory)
        self.assertEqual(extra.read_bytes(), b"keep")
        extra.unlink()
        preview.install(staged, self.directory)
        self.assertEqual(preview.verify(self.directory), updated)
        self.assertFalse((self.directory / "assets/surfaces-v1").exists())


if __name__ == "__main__":
    unittest.main()
