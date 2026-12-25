"""Offline compiler tests, including the JSON shape returned by scene.tree."""

import copy
import itertools
import json
import math
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

AGENT_DIR = Path(__file__).resolve().parents[1]
with patch.object(sys, "path", [str(AGENT_DIR), *sys.path]):
    from aurora_client import AuroraAgentClient
    from scene_templates import expand_scene, export_template


LAMP = {
    "parameters": {"color": [1, 0.3, 0]},
    "root": {"name": "Lamp", "children": [
        {"name": "Stand", "primitive": "cylinder", "size": [0.15, 0.15, 1], "position": [0, 0, 0.5]},
        {"name": "Head", "position": [0, 0, 1], "children": [
            {"name": "Bulb", "primitive": "sphere", "emissive": {"$param": "color"},
             "components": {"Light": {"light_type": "point", "color": {"$param": "color"}}}},
        ]},
    ]},
}


def generate(kind, root=None, **options):
    return expand_scene({"templates": {"T": {"root": root or {"name": "T", "primitive": "box"}}},
                         "ops": [{"op": kind, "template": "T", **options}]})


class TemplateTests(unittest.TestCase):
    def test_sdk_export_and_single_batch_match_offline_cli(self):
        requests = []

        class Client(AuroraAgentClient):
            def _send_raw(self, raw_request, timeout_s):
                req = json.loads(raw_request)
                requests.append(req)
                if req["command"] == "scene.tree":
                    result = {"root": {"name": "Lamp", "transform": {},
                                       "components": {"Fixture": {"size": 2, "computed": 7}}}}
                elif req["command"] == "scene.schema":
                    result = {"components": {"Fixture": {"fields": [{"name": "computed", "read_only": True}]}}}
                else:
                    result = {"applied_count": len(req["params"]["ops"])}
                return json.dumps({"ok": True, "result": result}).encode()

        client = Client("offline")
        template = client.scene_export_template("/Lamp")
        self.assertEqual(template["root"]["components"], {"Fixture": {"size": 2}})
        self.assertEqual([request["detail"] for request in requests], ["full", "full"])
        with tempfile.TemporaryDirectory() as tmp:
            src, dest = Path(tmp) / "scene.json", Path(tmp) / "expanded.json"
            (src.parent / "lamp.json").write_text(json.dumps(template), encoding="utf-8")
            src.write_text(json.dumps({"templates": {"Lamp": "lamp.json"}, "ops": [
                {"op": "linear_array", "template": "Lamp", "step": [1, 0, 0], "count": 3},
            ]}), encoding="utf-8")
            client.scene_batch(src, expected_revision=12)
            cli = AGENT_DIR / "aurora_cli.py"
            subprocess.run([sys.executable, "-B", str(cli), "scene", "expand",
                            "--file", str(src), "--output", str(dest)], check=True, capture_output=True, timeout=15)
            self.assertEqual(json.loads(dest.read_text(encoding="utf-8"))["ops"], requests[-1]["params"]["ops"])
        self.assertEqual([r["command"] for r in requests], ["scene.tree", "scene.schema", "scene.batch"])
        self.assertEqual(requests[-1]["expected_revision"], 12)
        self.assertEqual(len(requests[-1]["params"]["ops"]), 3)

    def test_relative_files_bom_defaults_and_mixed_batch(self):
        native = {"op": "create_node", "name": "Bridge", "ref": "base"}
        document = {"templates": {"Lamp": "lamp.json"}, "ops": [
            native,
            {"op": "spawn_template", "template": "Lamp", "name": "First", "parent": "$base", "ref": "first"},
            {"op": "spawn_template", "template": "Lamp", "name": "Last", "parent": "$base", "ref": "last",
             "parameters": {"color": [0, 1, 2]}, "position": [1, 2, 3], "scale": 0.5,
             "overrides": {".": {"tags": ["night"]}, "Head/Bulb": {"components": {"Light": {"intensity": 8}}}}},
            {"op": "set", "node": "$last/Head", "active": False},
        ]}
        before = copy.deepcopy(document)
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "bridge.json"
            path.write_text(json.dumps(document), encoding="utf-8-sig")
            (path.parent / "lamp.json").write_text(json.dumps(LAMP), encoding="utf-8-sig")
            ops = expand_scene(path)
            self.assertEqual(ops, expand_scene(document, base_dir=tmp))
        self.assertEqual(document, before)
        self.assertEqual(ops[0], native)
        self.assertEqual(ops[1]["parent"], "$base")
        self.assertEqual(ops[2]["parent"], "$first")
        self.assertEqual(ops[4]["parent"], "$" + ops[3]["ref"])
        self.assertEqual(ops[4]["components"]["Model"]["emissive"], [1, 0.3, 0])
        self.assertEqual(ops[5]["tags"], ["night"])
        self.assertEqual(ops[5]["transform"], {"scale": [0.5] * 3, "position": [1, 2, 3]})
        self.assertEqual(ops[8]["components"]["Model"]["emissive"], [0, 1, 2])
        self.assertEqual(ops[8]["components"]["Light"], {"light_type": "point", "color": [0, 1, 2], "intensity": 8})
        self.assertEqual(ops[9], document["ops"][-1])

    def test_array_names_and_refs_do_not_shadow_native_refs(self):
        ops = expand_scene({"templates": {"Lamp": LAMP}, "ops": [
            {"op": "linear_array", "template": "Lamp", "count": 3, "start": [0, 1, 1], "step": [1, -2, 0],
             "name": "Lantern", "ref": "l"},
            {"op": "create_node", "ref": "__group2"},
        ]})
        refs = [op["ref"] for op in ops if "ref" in op]
        self.assertEqual(len(refs), len(set(refs)))
        self.assertEqual(ops[8]["name"], "Lantern_2")
        self.assertEqual(ops[8]["transform"]["position"], [2, -3, 1])
        self.assertEqual(ops[9]["parent"], "$l_2")
        self.assertEqual(ops[11]["parent"], "$" + ops[10]["ref"])

    def test_export_filters_readonly_nested_properties_and_preserves_local_rotation(self):
        source = {
            "id": 40, "parent_id": 4, "name": "Glow", "flags": 3, "world_position": [3, 0, 0],
            "tags": ["lamp"], "active": False,
            "transform": {"rotation_quat": [1, 0, 0, 0], "rotation_euler_deg": [0, 0, 0]},
            "components": {"Model": {"source": "primitive", "triangle_count": 12, "has_skeleton": False},
                           "Light": {"intensity": 5, "direction_to_light": [1, 0, 0]},
                           "Custom": {"nested": {"computed": 2, "property": 4}}},
            "children": [{"name": "Child", "transform": {"position": [0, 0, 1]}, "components": {}}],
        }
        schemas = {"Custom": {"fields": [{"name": "nested", "struct": {
            "fields": [{"name": "computed", "read_only": True}, {"name": "property", "read_only": False}]}}]}}
        original = copy.deepcopy(source)
        template = export_template(source, name="Copy", schemas=schemas)
        self.assertEqual(source, original)
        root = template["root"]
        self.assertEqual(root["flags"], ["transient"])
        self.assertEqual(root["name"], "Copy")
        self.assertEqual(root["transform"], {"rotation_quat": [1, 0, 0, 0]})
        self.assertNotIn("id", root)
        self.assertNotIn("world_position", root)
        self.assertEqual(root["components"], {"Model": {"source": "primitive"}, "Light": {"intensity": 5},
                                              "Custom": {"nested": {"property": 4}}})
        ops = generate("spawn_template", root=root, ref="t")
        self.assertEqual(ops[1]["parent"], "$t")
        self.assertFalse(ops[0]["active"])
        for partial in (dict(source, components=["Model"]), dict(source, child_count=2)):
            with self.assertRaises(ValueError):
                export_template(partial)

    def test_grid_and_radial_rotation(self):
        grid = generate("grid_array", rows=2, columns=3, spacing=[1, 3], start=[0, 1, 2])
        self.assertEqual(len(grid), 6)
        self.assertEqual(grid[5]["transform"]["position"], [2, 4, 2])
        ring = generate("radial_array", center=[3, 4, 5], radius=2, align=True, count=4,
                        root={"name": "Stone", "rotation_quat": [1, 0, 0, 0]})
        self.assertEqual(ring[0]["transform"]["position"], [5, 4, 5])
        self.assertAlmostEqual(ring[3]["transform"]["position"][1], 2)
        q = ring[1]["transform"]["rotation_quat"]
        self.assertAlmostEqual(q[0], math.sqrt(0.5))
        self.assertAlmostEqual(q[3], math.sqrt(0.5))

    def test_path_samples_distance_and_tangent(self):
        ops = generate("path_array", points=[[0, 0, 0], [1, 0, 0], [1, 3, 0]], align=True, count=3)
        self.assertEqual([op["transform"]["position"] for op in ops], [[0, 0, 0], [1, 1, 0], [1, 3, 0]])
        self.assertEqual(ops[1]["transform"]["rotation_euler_deg"], [0, 0, 90])

    def test_mirror_root_plane_and_local_children(self):
        pair = generate("mirror", axis="x", plane=1, position=[-2, 2, 3], root={
            "name": "Gate", "rotation_euler_deg": [10, 20, 30],
            "children": [{"name": "Post", "position": [1, 1, 0], "rotation_quat": [0.5] * 4}],
        })
        self.assertEqual(pair[0]["transform"]["position"], [-2, 2, 3])
        self.assertEqual(pair[2]["transform"], {"position": [4, 2, 3], "rotation_euler_deg": [10, -20, -30]})
        self.assertEqual(pair[3]["transform"], {"position": [-1, 1, 0], "rotation_quat": [0.5, 0.5, -0.5, -0.5]})

    def test_seeded_scatter_enforces_spacing_and_reports_failure(self):
        config = dict(count=100, min=[-5, -5, 0], max=[5, 5, 0], min_distance=0.5,
                      yaw_range_deg=[-30, 40], scale_range=[0.5, 1])
        ops = generate("scatter", seed=72, **config)
        self.assertEqual(generate("scatter", seed=72, **config), ops)
        self.assertNotEqual(generate("scatter", seed=73, **config), ops)
        tx = [op["transform"] for op in ops]
        self.assertTrue(all(0.5 <= t["scale"][0] <= 1 and -30 <= t["rotation_euler_deg"][2] <= 40 for t in tx))
        self.assertGreaterEqual(min(math.dist(a["position"], b["position"]) for a, b in itertools.combinations(tx, 2)), 0.5)
        with self.assertRaisesRegex(ValueError, "placed 1/2"):
            generate("scatter", seed=7, count=2, min=[0]*3, max=[0]*3, min_distance=1)

    def test_invalid_templates_and_limits_fail_before_returning_ops(self):
        for kind, args in [
            ("spawn_template", {"root": {"name": "A", "children": [{"name": "B"}, {"name": "B"}]}}),
            ("spawn_template", {"root": {"name": "A", "size": {"$param": "unknown"}}}),
            ("spawn_template", {"root": {"name": "A", "primitive": "teapot"}}),
            ("spawn_template", {"parameters": {"misspelled": 1}}),
            ("spawn_template", {"overrides": {"Missing": {"active": False}}}),
            ("spawn_template", {"scale": [0, 1, 2]}),
            ("spawn_template", {"position": [0, math.inf, 2]}),
            ("linear_array", {"count": True, "step": [0, 1, 0]}),
            ("radial_array", {"count": 4, "radius": -2}),
            ("path_array", {"points": [[0]*3, [0]*3], "count": 3}),
            ("grid_array", {"columns": 1, "rows": 0, "spacing": [1, 1]}),
            ("scatter", {"min": [1]*3, "max": [2]*3, "count": 2}),
        ]:
            with self.subTest(kind=kind, args=args), self.assertRaisesRegex(ValueError, r"ops\[0\]"):
                generate(kind, **args)
        with self.assertRaisesRegex(ValueError, "Duplicate ref"):
            expand_scene([{"op": "create_node", "ref": "test"}] * 2)
        with self.assertRaisesRegex(ValueError, "4 MiB"):
            generate("linear_array", count=1000, step=[1, 0, 0], root={"name": "T", "tags": ["灯" * 2000]})

    def test_pivot_group_name_depth_and_immutability(self):
        ops = generate("linear_array", count=2, start=[0, 0, 0], step=[2, 0, 0],
                       group_name="Posts", group_tags=["row"],
                       root={"name": "Post", "primitive": "box", "size": [1, 1, 2], "pivot": "bottom"})
        self.assertEqual(len(ops), 3)
        self.assertEqual(ops[0]["name"], "Posts")
        self.assertEqual(ops[0]["tags"], ["row"])
        self.assertEqual(ops[1]["parent"], "$" + ops[0]["ref"])
        self.assertAlmostEqual(ops[1]["transform"]["position"][2], 1.0)
        self.assertNotIn("pivot", ops[1])

        top_ops = generate("spawn_template", position=[0, 0, 4],
                           root={"name": "Cap", "primitive": "box", "size": [1, 1, 2], "pivot": "top"})
        self.assertAlmostEqual(top_ops[0]["transform"]["position"][2], 3.0)

        with self.assertRaisesRegex(ValueError, "Repeated model field"):
            generate("spawn_template", root={
                "name": "Bad", "primitive": "box", "base_color": [1, 0, 0, 1],
                "components": {"Model": {"base_color": [0, 1, 0, 1]}},
            })

        # Deeply nested children must fail cleanly with ValueError instead of RecursionError.
        deep = {"name": "Leaf"}
        for i in range(80):
            deep = {"name": f"N{i}", "children": [deep]}
        with self.assertRaisesRegex(ValueError, "depth"):
            expand_scene({"templates": {"Deep": {"root": deep}}, "ops": [{"op": "spawn_template", "template": "Deep"}]})

        # Native ops must be deep-copied so caller input is never mutated.
        native = [{"op": "create_node", "name": "Keep"}]
        expanded = expand_scene(native)
        expanded[0]["name"] = "Mutated"
        self.assertEqual(native[0]["name"], "Keep")

    def test_catalog_asset_and_forced_lod_shorthands(self):
        ops = generate("spawn_template", position=[1, 2, 0], root={
            "name": "Boulder", "asset": "rock_granite_01", "forced_lod": 2,
        })
        model = ops[0]["components"]["Model"]
        self.assertEqual(model["source"], "catalog_asset")
        self.assertEqual(model["asset_path"], "asset://rock_granite_01")
        self.assertEqual(model["forced_lod"], 2)

        uri_ops = expand_scene([
            {"op": "create_node", "name": "RockUri", "asset": "asset://rock_02", "forced_lod": -1},
            {"op": "create_node", "name": "RockFile", "asset": "assets/rock_03/asset.json"},
        ])
        self.assertEqual(uri_ops[0]["components"]["Model"],
                         {"source": "catalog_asset", "asset_path": "asset://rock_02", "forced_lod": -1})
        self.assertEqual(uri_ops[1]["components"]["Model"],
                         {"source": "catalog_asset", "asset_path": "assets/rock_03/asset.json"})

        for bad_root in (
            {"name": "Conflict1", "asset": "rock_01", "primitive": "box"},
            {"name": "Conflict2", "asset": "rock_01", "mesh": "ridge"},
            {"name": "EmptyAsset", "asset": "   "},
            {"name": "BadLodLow", "asset": "rock_01", "forced_lod": -2},
            {"name": "BadLodHigh", "asset": "rock_01", "forced_lod": 8},
            {"name": "BadLodBool", "asset": "rock_01", "forced_lod": True},
            {"name": "BadLodFloat", "asset": "rock_01", "forced_lod": 1.5},
        ):
            with self.subTest(bad_root=bad_root), self.assertRaises(ValueError):
                generate("spawn_template", root=bad_root)


if __name__ == "__main__":
    unittest.main()
