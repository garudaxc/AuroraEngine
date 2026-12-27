"""Offline unit tests for procedural mesh templates and CLI integration."""

from __future__ import annotations

import copy
import io
import json
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
from unittest.mock import patch

AGENT_DIR = Path(__file__).resolve().parents[1]
if str(AGENT_DIR) not in sys.path:
    sys.path.insert(0, str(AGENT_DIR))

import aurora_cli
from aurora_client import AuroraAgentClient
from scene_templates import expand_scene


class RecordingClient(AuroraAgentClient):
    """Exercise the real SDK methods and serialization without opening an engine connection."""

    def __init__(self):
        super().__init__("offline")
        self.requests = []

    def _send_raw(self, raw_request, timeout_s):
        self.requests.append(json.loads(raw_request))
        return b'{"ok":true,"result":{}}'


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
        self.assertIn("instance", tree["commands"])
        parser = aurora_cli.build_parser()
        ns = parser.parse_args(["mesh", "--session", "demo", "export", "--asset", "arch", "--path", "out.glb", "--bake-textures"])
        self.assertEqual(ns.subcommand, "mesh")
        self.assertEqual(ns.action, "export")
        self.assertTrue(ns.bake_textures)
        ns_tex = parser.parse_args(["texture", "--session", "demo", "validate", "--recipe", "bricks"])
        self.assertEqual(ns_tex.subcommand, "texture")
        self.assertEqual(ns_tex.recipe, "bricks")

    def test_native_create_shorthands_are_idempotent_and_match_sdk_lists(self):
        ops = [
            {"op": "create_node", "name": "Group", "ref": "g"},
            {"op": "create_node", "name": "Hill", "parent": "$g", "ref": "h",
             "mesh": "ridge", "material": "rock", "mesh_params": {"seed": 7},
             "material_overrides": {"top": "snow"}, "position": [0, 1, 2], "scale": 2,
             "components": {"Model": {"visible": True}}, "tags": ["outdoor"]},
            {"op": "create_node", "parent": "$h", "primitive": "box", "material": "rock",
             "size": [1, 1, 2], "pivot": "bottom", "scale": 2},
        ]
        original = copy.deepcopy(ops)
        expanded = expand_scene(ops)
        self.assertEqual(expanded, expand_scene(expanded))
        self.assertEqual(expanded[0], ops[0])
        self.assertEqual(expanded[1], {
            "op": "create_node", "name": "Hill", "parent": "$g", "ref": "h", "tags": ["outdoor"],
            "transform": {"position": [0, 1, 2], "scale": [2, 2, 2]},
            "components": {"Model": {"visible": True, "source": "procedural", "procedural_asset": "ridge",
                                     "procedural_material": "rock", "procedural_params": {"seed": 7},
                                     "procedural_material_overrides": {"top": "snow"}}},
        })
        self.assertFalse(expanded[2]["components"]["Model"]["override_material"])
        self.assertEqual(expanded[2]["transform"]["position"], [0, 0, 2])
        client = RecordingClient()
        client.scene_batch(ops)
        client.scene_batch({"ops": ops})
        client.scene_batch_preview(ops)
        for request in client.requests:
            self.assertEqual(request["params"]["ops"], expanded)
        self.assertEqual(original, ops)
        client.scene_create_node("Boulder", mesh="stone", position=[0, 1, 2])
        self.assertEqual(client.requests[-1]["params"]["components"]["Model"]["procedural_asset"], "stone")

    def test_invalid_shorthands_rejected_before_submission(self):
        client = RecordingClient()
        for patch_fields in ({"primitive": "box"}, {"components": {"Model": {"source": "empty"}}},
                             {"components": {"Model": {"procedural_asset": "double"}}},
                             {"mesh_params": 4}, {"material": {}}, {"material_overrides": []},
                             {"transform": {"position": [0, 1, 2]}, "position": [1, 2, 3]}):
            with self.subTest(fields=patch_fields), self.assertRaises(ValueError):
                client.scene_batch([{"op": "create_node", "mesh": "stone", **patch_fields}])
        self.assertEqual(client.requests, [])


class ProceduralCliDispatchTests(unittest.TestCase):
    graph = {"nodes": {"shape": {"op": "sphere", "radius": 1},
                       "surface": {"op": "sdf_to_mesh", "source": "shape", "resolution": 16}}, "output": "surface"}
    texture = {"nodes": {"noise": {"op": "FBM", "frequency": 8, "octaves": 4}}, "output": "noise"}
    material = {"textures": {"base_color": {"recipe": "bricks"}}}

    def invoke(self, *args, stdin=b"", error=None):
        client = RecordingClient()
        out, err = io.StringIO(), io.StringIO()
        with patch.object(sys, "argv", ["aurora_cli", *args, "--session", "offline"]), \
                patch.object(sys, "stdin", io.TextIOWrapper(io.BytesIO(stdin))), \
                patch.object(aurora_cli.agent_sessions, "connect", return_value=client) as connect, \
                redirect_stdout(out), redirect_stderr(err):
            result = aurora_cli.main()
        if error:
            self.assertEqual(result, 1)
            self.assertIn(error, err.getvalue())
            connect.assert_not_called()
            self.assertEqual(client.requests, [])
            return
        self.assertEqual(result, 0, err.getvalue())
        self.assertTrue(json.loads(out.getvalue())["ok"])
        self.assertEqual(len(client.requests), 1)
        return client.requests[0]

    def test_validate_raw_graph_uses_local_utf8_file_and_wrapped_json(self):
        graph = {**self.graph, "schema_version": 1, "parameters": {"size": 1}}
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "ridge.json"
            path.write_text(json.dumps(graph), encoding="utf-8-sig")
            req = self.invoke("mesh", "validate", "--file", str(path), "--no-evaluate")
            self.assertEqual(req, {"command": "mesh.validate", "params": {"mesh_graph": graph, "evaluate": False}})
        wrapped = {"mesh_graph": graph, "params": {"size": 2}, "materials": {"rock": self.material}}
        req = self.invoke("mesh", "validate", "--json", json.dumps(wrapped), "--detail", "full")
        self.assertEqual(req, {"command": "mesh.validate", "params": {**wrapped, "evaluate": True}, "detail": "full"})
        self.assertEqual(self.invoke("mesh", "validate", "--asset", "ridge")["params"],
                         {"asset": "ridge", "evaluate": True})

    def test_define_mesh_material_and_export(self):
        wrapped = {"mesh_graph": self.graph, "materials": {"rock": self.material}}
        req = self.invoke("mesh", "define", "--name", "hill", "--file", "-",
                          stdin=json.dumps(wrapped).encode("utf-8-sig"))
        self.assertEqual(req, {"command": "mesh.define", "params": {"kind": "mesh", "name": "hill", **wrapped}})
        for doc in (self.material, {"material": self.material}):
            req = self.invoke("mesh", "define", "--kind", "material", "--name", "stone", "--json", json.dumps(doc))
            self.assertEqual(req["params"], {"kind": "material", "name": "stone", "material": self.material})
        req = self.invoke("mesh", "export", "--node", "27", "--path", "a.glb", "--bake-textures",
                          "--json", '{"params":{"height":5}}')
        self.assertEqual(req, {"command": "mesh.export", "params": {
            "path": "a.glb", "node": 27, "params": {"height": 5}, "bake_textures": True}})
        req = self.invoke("mesh", "export", "--asset", "hill", "--path", "h.glb")
        self.assertEqual(req["params"], {"asset": "hill", "path": "h.glb", "bake_textures": False})

    def test_texture_validation_for_graph_recipe_and_materials(self):
        req = self.invoke("texture", "validate", "--json", json.dumps(self.texture), "--non-tileable")
        self.assertEqual(req, {"command": "texture.validate", "params": {"graph": self.texture, "tileable": False}})
        self.assertEqual(self.invoke("texture", "validate", "--recipe", "bricks")["params"],
                         {"recipe": "bricks", "tileable": True})
        req = self.invoke("texture", "validate", "--recipe", "bricks", "--graph-node", "walls")
        self.assertEqual(req["params"], {"recipe": "bricks", "graph_node": "walls", "tileable": True})
        doc = {"materials": {"m": self.material}, "tileable": False}
        req = self.invoke("texture", "validate", "--file", "-", stdin=json.dumps(doc).encode())
        self.assertEqual(req["params"], doc)
        for material in (self.material, {"material": self.material}):
            req = self.invoke("texture", "validate", "--json", json.dumps(material))
            self.assertEqual(req["params"]["materials"], {"default": self.material})

    def test_envelope_overrides_and_mesh_file_with_materials(self):
        doc = {"command": "mesh.scatter_instances", "expected_revision": 7,
               "params": {"node": "/Hill", "target_node": 9, "count": 4, "params": {"size": 3}}}
        req = self.invoke("mesh", "scatter-instances", "--json", json.dumps(doc), "--count", "8")
        self.assertEqual(req["params"], {**doc["params"], "count": 8})
        self.assertEqual(req["expected_revision"], 7)
        graph = {"mesh_graph": self.graph, "materials": {"rock": self.material}}
        req = self.invoke("mesh", "preview", "--path", "h.png", "--file", "-", stdin=json.dumps(graph).encode())
        self.assertEqual(req["params"], {"mesh_graph": self.graph, "path": "h.png"})

    def test_schema_and_asset_commands(self):
        cases = [
            (["prefab", "dependents", "--asset", "grip", "--kind", "mesh"],
             "prefab.dependents", {"asset": "grip", "kind": "mesh"}, "summary"),
            (["prefab", "schema"], "prefab.schema", {}, "summary"),
            (["prefab", "inspect", "--node", "/Cargo"], "prefab.inspect", {"node": "/Cargo"}, "summary"),
            (["prefab", "validate", "--asset", "crate", "--params", '{"width":2}', "--angles", '{"door":-75}'],
             "prefab.validate", {"asset": "crate", "seed": 0, "params": {"width": 2}, "angles": {"door": -75}}, "summary"),
            (["mesh", "schema", "--op", "sphere"], "mesh.schema", {"op": "sphere"}, "summary"),
            (["texture", "schema", "--recipe", "bricks", "--detail", "full"],
             "texture.schema", {"recipe": "bricks"}, "full"),
            (["texture", "schema", "--op", "FBM"], "texture.schema", {"op": "FBM"}, "summary"),
            (["texture", "list-recipes"], "texture.list_recipes", {}, "summary"),
            (["mesh", "list"], "mesh.list", {}, "summary"),
            (["mesh", "inspect", "--name", "hill"], "mesh.inspect", {"name": "hill", "kind": "mesh"}, "full"),
            (["mesh", "delete", "--name", "rock", "--kind", "material", "--force"],
             "mesh.delete", {"name": "rock", "kind": "material", "force": True}, None),
        ]
        for args, command, params, detail in cases:
            with self.subTest(command=command):
                req = self.invoke(*args)
                self.assertEqual((req["command"], req["params"], req.get("detail")), (command, params, detail))

    def test_mesh_diagnostics(self):
        req = self.invoke("mesh", "diagnose", "--node", "/Bracket", "--group", "body", "--lod", "1",
                          "--require-closed", "--intersections", "--min-angle-deg", "4", "--detail", "full")
        self.assertEqual(req["command"], "mesh.diagnose")
        self.assertEqual(req["params"], {"node": "/Bracket", "group": "body", "lod": 1,
                                         "require_closed": True, "intersections": True, "min_angle_deg": 4})
        self.assertEqual(req["detail"], "full")
        req = self.invoke("mesh", "preview", "--asset", "yoke", "--mode", "quality", "--max-edge", ".5",
                          "--path", "check.png", "--finalized")
        self.assertTrue(req["params"]["finalized"])
        self.assertEqual(req["params"]["max_edge"], .5)

    def test_sample_preview_scatter_and_query(self):
        req = self.invoke("mesh", "sample-field", "--json", json.dumps(self.graph), "--graph-node", "shape",
                          "--points", "[[0,1,2]]", "--space", "local")
        self.assertEqual(req["command"], "mesh.sample_field")
        self.assertEqual(req["params"], {"mesh_graph": self.graph, "points": [[0, 1, 2]],
                                         "graph_node": "shape", "space": "local"})
        req = self.invoke("mesh", "sample-surface", "--node", "/Hill", "--space", "world",
                          "--json", '{"points":[[0,0]],"params":{"size":3}}')
        self.assertEqual(req["command"], "mesh.sample_surface")
        self.assertEqual(req["params"], {"node": "/Hill", "space": "world", "points": [[0, 0]], "params": {"size": 3}})
        req = self.invoke("mesh", "preview", "--asset", "stone", "--path", "h.png", "--resolution", "128",
                          "--graph-node", "shape", "--axis", "y", "--slice", "0.2", "--mode", "value")
        self.assertEqual(req["command"], "mesh.preview")
        self.assertEqual(req["params"], {"asset": "stone", "graph_node": "shape", "path": "h.png", "resolution": 128,
                                         "axis": "y", "slice": 0.2, "mode": "value"})
        req = self.invoke("mesh", "scatter-instances", "--node", "14", "--target-node", "25", "--count", "10",
                          "--seed", "7", "--expected-revision", "3", "--json", '{"max_slope_deg":20}')
        self.assertEqual(req, {"command": "mesh.scatter_instances", "expected_revision": 3, "detail": "summary",
                               "params": {"node": 14, "target_node": 25, "count": 10, "seed": 7, "max_slope_deg": 20}})
        req = self.invoke("instance", "query", "--node", "/Tree", "--offset", "2", "--limit", "8")
        self.assertEqual(req["command"], "instance.query")
        self.assertEqual(req["params"], {"node": "/Tree", "offset": 2, "limit": 8})

    def test_texture_preview_png_and_uv(self):
        req = self.invoke("texture", "preview", "--recipe", "bricks", "--path", "preview.png", "--seed", "5",
                          "--resolution", "128", "--tileable")
        self.assertEqual(req["command"], "texture.preview")
        self.assertEqual(req["params"], {"recipe": "bricks", "path": "preview.png", "seed": 5,
                                         "resolution": 128, "tileable": True})
        req = self.invoke("texture", "preview", "--json", json.dumps(self.texture), "--graph-node", "noise",
                          "--uv", "[[0,0.5]]")
        self.assertEqual(req["params"], {"graph": self.texture, "graph_node": "noise", "uv": [[0, 0.5]]})

    def test_create_shorthands_in_cli(self):
        req = self.invoke("scene", "create", "--json", '{"mesh":"hill","material":"rock","position":[1,2,3]}')
        self.assertEqual(req["command"], "scene.create_node")
        self.assertEqual(req["params"]["transform"], {"position": [1, 2, 3]})
        self.assertEqual(req["params"]["components"]["Model"], {
            "source": "procedural", "procedural_asset": "hill", "procedural_material": "rock"})

    def test_invalid_inputs_never_connect(self):
        cases = [
            (["mesh", "define", "--json", "[]"], "JSON object"),
            (["mesh", "validate", "--json", "{"], "Expecting"),
            (["mesh", "validate", "--json", '{"mesh_graph":null}'], "mesh_graph"),
            (["mesh", "define", "--name", "m", "--kind", "material"], "material"),
            (["mesh", "export", "--asset", "hill", "--node", "1", "--path", "a.glb"], "exactly one"),
            (["mesh", "export", "--asset", "hill"], "path"),
            (["texture", "validate", "--recipe", "rock", "--json", json.dumps(self.texture)], "exactly one"),
            (["texture", "validate", "--json", json.dumps(self.material), "--graph-node", "walls"], "graph_node"),
            (["mesh", "define", "--json", '{"command":"mesh.delete","params":{}}'], "envelope"),
            (["mesh", "delete", "--name", "rock", "--json", '{"force":"false"}'], "boolean"),
            (["scene", "create", "--json", '{"material":"rock"}'], "Model.source"),
            (["scene", "batch", "--json", '[{"op":"create_node","children":[]}]'], "children"),
            (["texture", "preview", "--recipe", "rock"], "path"),
            (["mesh", "sample-field", "--asset", "hill"], "points"),
            (["mesh", "scatter-instances", "--asset", "hill", "--target-node", "/Tree"], "count"),
            (["mesh", "list", "--force"], "--force"),
            (["instance", "query"], "node"),
        ]
        for args, error in cases:
            with self.subTest(args=args):
                self.invoke(*args, error=error)


if __name__ == "__main__":
    unittest.main()
