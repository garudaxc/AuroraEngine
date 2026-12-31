"""Offline CharacterSample staging tests, optionally inspecting an APK and desktop SPIR-V."""
import argparse
import configparser
import hashlib
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch
from zipfile import ZipFile

TOOLS = Path(__file__).resolve().parents[2]
with patch.object(sys, "path", [str(TOOLS), *sys.path]):
    import prepare_android_character as bake
    from mobile_preview import android_runtime_profiles

APK = DESKTOP = None
SHADER_ROOT = "assets/fbxviewer.vulkan/"


class MobileQualityConfigTests(unittest.TestCase):
    def test_mobile_profile_contains_only_quality_and_resource_budgets(self):
        config = configparser.ConfigParser()
        config.optionxform = str
        config.read(bake.ROOT / "dev/data/sample/character/mobile.cfg", encoding="utf8")
        values = config["ConsoleVariables"]
        budgets = {
            "ForwardPlus": ("MaxLocalLights", "TileSize", "DepthSlices", "MaxLightsPerTile"),
            "GpuDriven": ("OccluderMinRadius",),
            "Shadow.CSM": ("Quality",),
            "Shadow.Directional": ("MaxSize", "PcfSamples"),
            "Atmosphere": ("Quality", "SkyWidth", "AerialSlices", "ViewSteps", "AerialSteps", "SpecularSamples"),
            "Clouds": ("Quality", "Width", "ViewSteps", "ShadowSteps"),
            "Ocean": ("PerformanceSkipBloom",),
        }
        self.assertEqual(set(values), {f"r.{name}.{key}" for name, keys in budgets.items() for key in keys})
        self.assertEqual(values.getint("r.ForwardPlus.MaxLocalLights"), 128)
        self.assertEqual(values.getint("r.ForwardPlus.MaxLightsPerTile"), 4)
        self.assertEqual(values.getint("r.Shadow.Directional.PcfSamples"), 4)
        self.assertTrue(values.getboolean("r.Ocean.PerformanceSkipBloom"))


class BakeCacheTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        stage = patch.object(bake, "STAGE", self.root / "stage")
        stage.start()
        self.addCleanup(stage.stop)
        self.index = self.root / "character-assets.json"
        self.manifest = self.root / "character-index.json"
        sources = ["mobile.cfg", "Xbot.glb"]
        sources += ["demos/" + name for name in (*bake.LIBRARIES, "station.json", "depot.json",
                                                "particles.json", "clouds.json")]
        self.files = {Path(k): self.root / "src" / k for k in sources}
        for key, source in self.files.items():
            source.parent.mkdir(parents=True, exist_ok=True)
            source.write_bytes(key.as_posix().encode())
        self.previous = {}
        for name in sources + ["surfaces-v1/test/manifest.json", "surfaces-v1/test/orm.ktx2",
                               "demos/clouds.42.png"]:
            target = bake.STAGE / name
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(name.encode())
            self.previous[name] = bake.digest(target)
        bake.publish(self.previous, self.index, self.manifest)

    def test_unchanged_then_config_only(self):
        version = bake.load(self.manifest)["version"]
        with patch.object(bake.shutil, "copyfile", wraps=bake.shutil.copyfile) as copy:
            with patch.object(Path, "write_bytes", side_effect=AssertionError("unexpected rewrite")):
                bake.publish(bake.reuse_bake(self.files, self.previous), self.index, self.manifest)
            copy.assert_not_called()
            config = self.files[Path("mobile.cfg")]
            config.write_bytes(b"new settings")
            current = bake.reuse_bake(self.files, self.previous)
            copy.assert_called_once_with(config, bake.STAGE / "mobile.cfg")
        self.assertEqual(current["mobile.cfg"], bake.digest(config))
        bake.publish(current, self.index, self.manifest)
        self.assertNotEqual(version, bake.load(self.manifest)["version"])

    def test_stale_recipe_or_corrupt_output_requires_baking(self):
        for path in (self.files[Path("demos/station.json")], self.files[Path("demos/clouds.json")],
                     bake.STAGE / "surfaces-v1/test/orm.ktx2", bake.STAGE / "demos/clouds.42.png"):
            with self.subTest(path=path):
                data = path.read_bytes()
                path.write_bytes(b"x" * len(data))
                self.assertIsNone(bake.reuse_bake(self.files, self.previous))
                path.write_bytes(data)
        (bake.STAGE / "surfaces-v1/test/manifest.json").unlink()
        self.assertIsNone(bake.reuse_bake(self.files, self.previous))

    def test_untracked_file_cannot_join_apk(self):
        (bake.STAGE / "obsolete").touch()
        with self.assertRaisesRegex(ValueError, "obsolete"):
            bake.publish(self.previous, self.index, self.manifest)


def reflect_spirv(blob, opcodes=None):
    """Read the descriptor decorations and image types of DXC's single-set shaders."""
    if len(blob) < 20 or len(blob) % 4 or not blob.startswith(b"\x03\x02\x23\x07"):
        raise ValueError("Invalid SPIR-V header")
    words = struct.unpack("<%dI" % (len(blob) // 4), blob)
    sets, bindings, variables, pointers, types = {}, {}, {}, {}, {}
    minimum = {25: 8, 26: 1, 32: 3, 59: 3, 71: 2}
    pos = 5
    while pos < len(words):
        count, opcode = divmod(words[pos], 65536)
        if count <= minimum.get(opcode, 0) or pos + count > len(words):
            raise ValueError("Invalid SPIR-V instruction")
        if opcodes is not None:
            opcodes.add(opcode)
        op = words[pos+1:pos+count]
        pos += count
        if opcode == 71 and op[1] in (33, 34):  # OpDecorate Binding / DescriptorSet
            if len(op) < 3:
                raise ValueError("Missing SPIR-V descriptor decoration argument")
            (bindings if op[1] == 33 else sets)[op[0]] = op[2]
        elif opcode == 59:  # OpVariable
            variables[op[1]] = op[0]
        elif opcode == 32:  # OpTypePointer
            pointers[op[0]] = op[2]
        elif opcode == 25:  # OpTypeImage, include dimension, array, MS, sampled and format
            types[op[0]] = ("image", op[2], *op[4:8])
        elif opcode == 26:  # OpTypeSampler
            types[op[0]] = ("sampler",)
    if sets.keys() != bindings.keys() or any(sets.values()) or len(set(bindings.values())) != len(bindings):
        raise ValueError("Expected unique descriptor bindings in set 0")
    try:
        return {slot: types.get(pointers[variables[var]], ("buffer",)) for var, slot in bindings.items()}
    except KeyError as exc:
        raise ValueError("Missing SPIR-V descriptor variable or type") from exc


class AndroidCharacterApkTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if APK is None:
            raise unittest.SkipTest("Pass --apk to inspect a built arm64 CharacterSample package")
        cls.apk = ZipFile(APK)
        cls.addClassCleanup(cls.apk.close)
        cls.names = {i.filename for i in cls.apk.infolist() if not i.is_dir()}

    def test_arm64_runtime(self):
        self.assertEqual(len(self.names), len([i for i in self.apk.infolist() if not i.is_dir()]))
        libs = {n for n in self.names if n.startswith("lib/") and n.endswith(".so")}
        self.assertTrue({"lib/arm64-v8a/libgaengine_native.so", "lib/arm64-v8a/libc++_shared.so"} <= libs)
        for name in libs:
            with self.apk.open(name) as f:
                header = f.read(20)
            self.assertTrue(name.startswith("lib/arm64-v8a/"), name)
            self.assertEqual(header[:6], b"\x7fELF\x02\x01", name)
            self.assertEqual(struct.unpack_from("<HH", header, 16), (3, 183), name)  # ET_DYN, AArch64

    def test_asset_index_and_surface_payloads(self):
        manifest = json.loads(self.apk.read("assets/character-index.json"))
        files = manifest["files"]
        actual = {n[7:] for n in self.names - android_runtime_profiles(self.apk)
                  if n.startswith("assets/") and not n.startswith(SHADER_ROOT)}
        self.assertEqual(actual, set(files) | {"character-index.json"})
        hashes = {}
        for name, size in files.items():
            content = self.apk.read("assets/" + name)
            self.assertEqual(len(content), size, name)
            hashes[name] = hashlib.sha256(content).hexdigest()
        self.assertEqual(hashlib.sha256(json.dumps(hashes, sort_keys=True).encode()).hexdigest(),
                         manifest["version"])
        for rel, source in bake.content().items():
            self.assertEqual(hashes[rel.as_posix()], bake.digest(source), str(rel))
        self.assertIn("demos/studio-reflections.json", files)

        surfaces = {n for n in files if n.startswith("surfaces-v1/") and n.endswith("/manifest.json")}
        self.assertTrue(surfaces)
        referenced = set()
        for name in surfaces:
            data = json.loads(self.apk.read("assets/" + name))
            surface = data["surface"]
            directory = "surfaces-v1/" + surface["key"] + "/"
            self.assertEqual(name, directory + "manifest.json")
            self.assertEqual(data["files"].keys(), surface["outputs"].keys())
            for role, entry in data["files"].items():
                output = surface["outputs"][role]
                path = directory + entry["file"]
                referenced.add(path)
                self.assertEqual(files[path], entry["bytes"], path)
                with self.apk.open("assets/" + path) as f:
                    header = f.read(44)
                self.assertEqual(header[:12], b"\xabKTX 20\xbb\r\n\x1a\n", path)
                fmt, _, width, height, _, _, _, levels = struct.unpack_from("<8I", header, 12)
                self.assertEqual((fmt, width, height, levels), (
                    {"rgba8": 37, "rgba16f": 97}[output["format"]], output["width"], output["height"],
                    output["levels"]), path)
        detail = "demos/ocean-detail.ktx2"
        referenced.add(detail)
        self.assertIn("demos/ocean.json", files)
        header = self.apk.read("assets/" + detail)[:44]
        self.assertEqual(header[:12], b"\xabKTX 20\xbb\r\n\x1a\n")
        fmt, _, width, height, _, _, _, levels = struct.unpack_from("<8I", header, 12)
        self.assertEqual((fmt, width, height, levels), (37, 512, 512, 10))
        self.assertEqual(referenced, {n for n in files if n.endswith(".ktx2")})
        seeds = {p["seed"] for scene in ("station", "particles")
                 for node in json.loads(self.apk.read(f"assets/demos/{scene}.json"))["nodes"]
                 if (p := node.get("components", {}).get("ParticleSystem"))}
        for seed in seeds:
            png = self.apk.read(f"assets/demos/clouds.{seed}.png")
            self.assertEqual(png[:8], b"\x89PNG\r\n\x1a\n")
            self.assertEqual(struct.unpack_from(">II", png, 16), (128, 128))
        print(f"Verified {len(files)} indexed assets, {len(surfaces)} surfaces, {len(referenced)} KTX2 files.")

    def test_manifest_stages_and_spirv_bindings(self):
        source = bake.ROOT / "dev/data/shader/dx11"
        manifests = {path.name: bake.load(path) for path in source.glob("*.shader")
                     if not path.name.startswith("ssr-")}
        variants = {}
        compact_only = ("terrain-cdlod", "forward-pbr-masked", "forward-pbr-masked-instanced")
        for parent in ("forward-pbr", "forward-pbr-instanced", "forward-pbr-reflections", "cluster-build", *compact_only):
            if parent == "cluster-build":
                suffixes = ("pretransform",)
            elif parent in compact_only:
                suffixes = ("compact",)
            else:
                suffixes = ("solid", "compact", "compact-solid")
            for suffix in suffixes:
                shader = parent + "-" + suffix
                variant = dict(manifests[parent + ".shader"], id=shader)
                variant.pop("defaults", None)
                manifests[shader + ".shader"] = variant
                variants[shader] = (parent, suffix)
        stages = {m["id"] + "." + suffix + ".spv" for m in manifests.values()
                  for key, suffix in (("compute", "cs"), ("vertex", "vs"), ("pixel", "ps")) if key in m}
        actual = {n[len(SHADER_ROOT):] for n in self.names if n.startswith(SHADER_ROOT)}
        self.assertFalse({n for n in actual if n.startswith("ssr-")})
        self.assertIn("forward-pbr-reflections.ps.spv", actual)
        self.assertIn("planar-prefilter.cs.spv", actual)
        self.assertEqual(actual, set(manifests) | stages)
        for name, source_manifest in manifests.items():
            self.assertEqual(json.loads(self.apk.read(SHADER_ROOT + name)), source_manifest, name)
        for name in sorted(stages):
            with self.subTest(shader=name):
                shader, stage, _ = name.rsplit(".", 2)
                blob = self.apk.read(SHADER_ROOT + name)
                ops = set()
                slots = reflect_spirv(blob, ops)
                if shader in variants:
                    parent, suffix = variants[shader]
                    original = self.apk.read(SHADER_ROOT + f"{parent}.{stage}.spv")
                    expected = reflect_spirv(original)
                    if stage == "vs":
                        self.assertEqual(blob, original)
                    else:
                        self.assertNotEqual(blob, original)
                    if stage == "ps":
                        self.assertTrue({300, 301}.issubset(slots))
                        if parent.startswith("forward-pbr"):
                            if suffix.startswith("compact"):
                                del expected[293]  # local atlas, terrain uses t5 for its ORM array
                            if suffix.endswith("solid"):
                                for slot in (288, 289, 290, 295, 416):
                                    del expected[slot]  # material maps and wrap sampler
                            # Textured and vertex-masked shaders must keep the
                            # alpha test. Only known solid defaults bypass it.
                            self.assertEqual(252 in ops, not suffix.endswith("solid"))  # OpKill
                            if parent.startswith("forward-pbr-masked"):
                                plain = parent.replace("-masked", "") + "-compact.ps.spv"
                                self.assertEqual(blob, self.apk.read(SHADER_ROOT + plain))
                    self.assertEqual(slots, expected)
                elif DESKTOP is not None:
                    expected = reflect_spirv((DESKTOP / name).read_bytes())
                    if name == "forward-pbr-reflections.ps.spv":
                        del expected[262]  # PC-only b6 RTAO, t9 becomes the reduced mirror
                    self.assertEqual(slots, expected)
                start = {"cs": 192, "vs": 160, "ps": 416}[stage]
                for slot, typ in slots.items():
                    if typ == ("sampler",):
                        self.assertIn(slot, range(start, start + 16))
                if shader.startswith("forward-pbr-reflections") and stage == "ps":
                    self.assertNotIn(262, slots)
                    self.assertNotIn(b"ScreenAoMap\0", blob)
                    self.assertIn(b"ReflectionCoarse\0", blob)
                    self.assertEqual(slots[268], ("buffer",))  # b12 reflection view
                    self.assertEqual(slots[291][0], "image")  # t3 mirror color
                    self.assertEqual(slots[296][0], "image")  # t8 mirror depth
                    self.assertEqual(slots[297], slots[291])  # t9 reduced mirror color
                    self.assertEqual(slots[419], ("sampler",))  # s3 clamp
                if name.startswith(("atmosphere-", "cloud-", "bloom-prefilter-compute.", "planar-prefilter.")) and stage == "cs":
                    self.assertEqual(slots[160], ("image", 1, 0, 0, 2, 2))  # 2D storage Rgba16f
                if name in ("cluster-build.cs.spv", "hiz-copy.cs.spv", "hiz-downsample.cs.spv"):
                    self.assertEqual(slots[160], ("image", 1, 0, 0, 2, 3))  # 2D storage R32f
                if name in ("atmosphere-lighting.cs.spv", "cloud-bake.cs.spv"):
                    self.assertEqual(slots[0], ("buffer",))
                    self.assertEqual(slots[32][0], "image")
                    self.assertEqual(slots[192], ("sampler",))
                if name == "atmosphere-lighting.cs.spv":
                    self.assertEqual(slots[193], ("sampler",))
        print(f"Verified {len(manifests)} shader manifests, {len(stages)} SPIR-V stages.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--apk", type=Path)
    parser.add_argument("--desktop-spirv", type=Path)
    args, rest = parser.parse_known_args()
    APK, DESKTOP = args.apk, args.desktop_spirv
    if DESKTOP and not APK:
        parser.error("--desktop-spirv needs --apk")
    unittest.main(argv=[sys.argv[0], *rest])
