"""Offline unit tests for procedural mesh templates and CLI integration."""

from __future__ import annotations

import sys
import unittest
from pathlib import Path

AGENT_DIR = Path(__file__).resolve().parents[1]
if str(AGENT_DIR) not in sys.path:
    sys.path.insert(0, str(AGENT_DIR))

import aurora_cli
from scene_templates import expand_scene


class ProceduralMeshToolTests(unittest.TestCase):
    def test_expand_procedural_courtyard_example(self) -> None:
        example = AGENT_DIR / "examples" / "procedural_arch_courtyard.json"
        ops = expand_scene(example)
        self.assertGreater(len(ops), 12)
        op_kinds = [op["op"] for op in ops]
        self.assertIn("define_material", op_kinds)
        self.assertIn("define_mesh", op_kinds)
        self.assertIn("spawn_procedural", op_kinds)
        # All material definitions must precede mesh definitions and spawns.
        last_mat = max(i for i, k in enumerate(op_kinds) if k == "define_material")
        first_mesh = min(i for i, k in enumerate(op_kinds) if k == "define_mesh")
        first_spawn = min(i for i, k in enumerate(op_kinds) if k == "spawn_procedural")
        self.assertLess(last_mat, first_mesh)
        self.assertLess(first_mesh, first_spawn)

    def test_template_mesh_and_primitive_material_shorthands(self) -> None:
        doc = {
            "materials": {
                "brick": {"textures": {"base_color": {"recipe": "bricks"}}},
            },
            "meshes": {
                "pillar": {
                    "nodes": {
                        "c": {"op": "cylinder", "radius": 0.25, "height": 2.0},
                        "m": {"op": "sdf_to_mesh", "source": "c", "resolution": 16},
                    },
                    "output": "m",
                }
            },
            "templates": {
                "Col": {
                    "root": {
                        "name": "Col",
                        "children": [
                            {"name": "Shaft", "mesh": "pillar", "mesh_params": {"h": 2.0}},
                            {"name": "Base", "primitive": "box", "size": [0.8, 0.8, 0.2], "material": "brick"},
                        ],
                    }
                }
            },
            "ops": [
                {"op": "spawn_template", "template": "Col", "name": "C0"},
            ],
        }
        ops = expand_scene(doc)
        shaft = next(o for o in ops if o.get("name") == "Shaft")
        base = next(o for o in ops if o.get("name") == "Base")
        self.assertEqual(shaft["components"]["Model"]["source"], "procedural")
        self.assertEqual(shaft["components"]["Model"]["procedural_asset"], "pillar")
        self.assertEqual(base["components"]["Model"]["source"], "primitive")
        self.assertEqual(base["components"]["Model"]["procedural_material"], "brick")
        self.assertFalse(base["components"]["Model"]["override_material"])

    def test_cli_help_and_parser(self) -> None:
        tree = aurora_cli._help_tree()
        self.assertIn("mesh", tree["commands"])
        self.assertIn("texture", tree["commands"])
        parser = aurora_cli.build_parser()
        ns = parser.parse_args(["mesh", "--session", "demo", "export", "--asset", "arch", "--path", "out.glb", "--bake-textures"])
        self.assertEqual(ns.subcommand, "mesh")
        self.assertEqual(ns.action, "export")
        self.assertTrue(ns.bake_textures)
        ns_tex = parser.parse_args(["texture", "--session", "demo", "validate", "--recipe", "bricks"])
        self.assertEqual(ns_tex.subcommand, "texture")
        self.assertEqual(ns_tex.recipe, "bricks")


if __name__ == "__main__":
    unittest.main()
