"""Offline tests for ScenePlayer dependency selection and archive layout."""
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch
from zipfile import ZipFile

TOOLS = Path(__file__).resolve().parents[2]
with patch.object(sys, "path", [str(TOOLS), *sys.path]):
    import package_scene as pack


def fixture():
    nodes = [{"name": name, "components": {"ParticleEffect": {"effect": "hit"}}}
             for name in ("First", "Second")]
    return {
        "root": {"children": nodes},
        "procedural_assets": {"effects": {
            "hit": {"version": 1, "layers": [
                {"id": "ring", "render": {"mask": {"recipe": "energy", "node": "glow"}}},
                {"id": "atlas", "render": {"mask": {"file": "masks/atlas.png"}}},
                {"id": "inline", "render": {"mask": {"graph": {
                    "nodes": {"v": {"op": "Voronoi", "frequency": 13}}, "output": "v"}}}},
            ]},
            "unused": {"version": 1, "layers": [
                {"id": "other", "render": {"mask": {"file": "never-copied.png"}}}
            ]},
        }},
    }


class ScenePackageTests(unittest.TestCase):
    def test_finalized_scene_retains_scatter_source_and_effects(self):
        source = fixture()
        source.update(scene_recipe={"source_hash": "authoring"}, scene_context={"demo": "vfx"})
        source["procedural_assets"]["meshes"] = {"ground": {"mesh_graph": {}}, "unused": {}}
        source["root"]["children"].append({"name": "Scatter", "components": {
            "Instance": {"mode": "explicit", "surface_rule": {"asset": "ground"}},
        }})
        scene, _, _ = pack.dependencies(source)
        self.assertEqual(set(scene["procedural_assets"]["meshes"]), {"ground"})
        self.assertEqual(set(scene["procedural_assets"]["effects"]), {"hit"})
        for key in ("scene_recipe", "scene_context"):
            self.assertNotIn(key, scene)
            self.assertIn(key, source)

    def test_legacy_scene_keeps_existing_structure(self):
        scene, recipes, inputs = pack.dependencies({"root": {"children": []}})
        self.assertEqual(scene["procedural_assets"], {"meshes": {}, "materials": {}, "prefabs": {}})
        self.assertFalse(recipes or inputs or list(pack.effect_files(scene, None)))

    def test_material_free_scene_only_copies_reachable_effect_masks(self):
        source = fixture()
        scene, recipes, inputs = pack.dependencies(source)
        self.assertFalse(recipes or inputs)
        self.assertIn("unused", source["procedural_assets"]["effects"])
        self.assertEqual(list(scene["procedural_assets"]["effects"]), ["hit"])
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "masks").mkdir()
            (root / "masks/atlas.png").write_bytes(b"mask")
            files = {name: (value, category) for name, value, category in pack.effect_files(scene, root)}
            self.assertEqual(set(files), {"effects/energy.json", "effects/masks/atlas.png"})
            self.assertIn("glow", json.loads(files["effects/energy.json"][0])["nodes"])
            self.assertEqual(files["effects/masks/atlas.png"], (root / "masks/atlas.png", "inputs"))

    def test_missing_references_and_invalid_paths(self):
        source = fixture()
        del source["procedural_assets"]
        with self.assertRaisesRegex(ValueError, "Unknown ParticleEffect"):
            pack.dependencies(source)
        doc, _, _ = pack.dependencies(fixture())
        with self.assertRaisesRegex(ValueError, "vfx-root"):
            list(pack.effect_files(doc, None))
        layers = doc["procedural_assets"]["effects"]["hit"]["layers"]
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            with self.assertRaisesRegex(FileNotFoundError, "atlas.png"):
                list(pack.effect_files(doc, root))
            for mask in ({"file": "../out.png"}, {"file": "D:/out.png"}, {"file": "a\\b.png"},
                         {"file": "private.log"}, {"file": "/out.png"}, {"recipe": "../x"},
                         {"recipe": "energy", "node": "missing"}, {"recipe": "energy", "file": "other.png"}):
                with self.subTest(mask=mask), self.assertRaises(ValueError):
                    layers[1]["render"]["mask"] = mask
                    list(pack.effect_files(doc, root))

    def test_archive_records_effects_separately_from_surface_recipes(self):
        with tempfile.TemporaryDirectory() as folder:
            temp = Path(folder)
            build = temp / "intermediate/windows/ScenePlayer/DX11"
            (build / "texturegen-assets/Release").mkdir(parents=True)
            for path in ("ScenePlayer.exe", "fbxviewer.shaderpack", "texturegen-assets/Release/texturegen.shaderpack"):
                (build / path).write_bytes(b"test placeholder")
            energy = Path("dev/data/texturegen/energy.json")
            (temp / energy).parent.mkdir(parents=True)
            (temp / energy).write_bytes((pack.ROOT / energy).read_bytes())
            (temp / "masks").mkdir()
            (temp / "masks/atlas.png").write_bytes(b"mask")
            scene = temp / "input.json"
            scene.write_bytes(pack.encode(fixture()))
            out = temp / "out"
            # Native launch is covered by the real packaging smoke test, not this offline test.
            with patch.object(pack, "ROOT", temp), patch.object(pack, "verify", return_value={"sets": {}, "resources": {}}):
                pack.package(scene, out, "dx11", vfx_root=temp)
            with ZipFile(out / "ScenePlayer-dx11.zip") as bundle:
                manifest = json.loads(bundle.read("scene-package.json"))
                self.assertEqual(manifest["dependencies"]["effects"], ["hit"])
                self.assertIn("effects/energy.json", manifest["files"])
                self.assertNotIn("texturegen/energy.json", manifest["files"])
                self.assertEqual(bundle.read("effects/masks/atlas.png"), b"mask")
                self.assertNotIn("effects/never-copied.png", bundle.namelist())
