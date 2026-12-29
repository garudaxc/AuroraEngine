"""Native MeshGen -> TextureGen -> GPU instances on a real Headless CharacterSample."""

from __future__ import annotations

import json
import math
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

AGENT_DIR = Path(__file__).resolve().parents[1]
with patch.object(sys, "path", [str(AGENT_DIR), *sys.path]):
    from aurora_client import AuroraSession, decode_png_rgb

CHARACTER = os.environ.get("AURORA_AGENT_TEST_EXE")
RENDERER = os.environ.get("AURORA_AGENT_TEST_RENDERER", "vulkan")


@unittest.skipUnless(os.name == "nt" and CHARACTER, "requires Windows and AURORA_AGENT_TEST_EXE")
class ProceduralRuntimeTests(unittest.TestCase):
    def check_png(self, path, size=96):
        width, height, pixels = decode_png_rgb(path)
        self.assertEqual((width, height), (size, size))
        self.assertGreater(len(set(pixels)), 12, path)

    def check_previews(self, c, out, scene_node):
        self.assertIn("fields", c.mesh_schema(op="capsule")["result"]["ops"][0])
        self.assertIn("FBM", c.texture_schema(op="FBM")["result"]["operators"])
        self.assertIn("graph", c.texture_schema(recipe="rock")["result"]["recipe"])
        capsule = {"nodes": {
            "section": {"op": "capsule_2d", "a": [-1, 0], "b": [1, 0], "radius": .3},
            "body": {"op": "capsule", "a": [-1, 0, 0], "b": [1, 0, 0], "radius": .3},
        }, "output": "body"}
        for name, point in (("section", [0, 0]), ("body", [0, 0, 0])):
            query = {"mesh_graph": capsule, "graph_node": name}
            sample = c.mesh_sample_field([point], **query)["result"]["samples"][0]
            self.assertAlmostEqual(sample["distance"], -.3, places=4)
            path = out / (name + ".png")
            preview = c.mesh_preview(path, resolution=96, **query)["result"]
            self.assertLess(preview["min"], 0)
            self.assertGreater(preview["max"], 0)
            self.check_png(path)
        for name, mode in (("height", "value"), ("surface", "shaded"), ("surface", "uv"),
                           ("surface", "wireframe"), ("surface", "normal")):
            path = out / (name + "-" + mode + ".png")
            c.mesh_preview(path, resolution=96, node=scene_node, graph_node=name, mode=mode)
            self.check_png(path)
        path = out / "stone.png"
        tex = dict(recipe="rock", graph_node="stone", resolution=96, seed=57, uv=[[0, 0], [1, 1]])
        first = c.texture_preview(path, **tex)["result"]
        self.check_png(path)
        self.assertEqual(first["samples"][1]["pixel"], [95, 95])
        repeat = c.texture_preview(**tex)["result"]
        self.assertEqual(first["samples"], repeat["samples"])
        self.assertTrue(repeat["cache_hit"])
        self.assertIn("temporary_bytes", first)
        self.assertGreater(first["estimated_dispatches"], 0)
        self.assertEqual(c.texture_validate(recipe="rust")["result"]["missing_inputs"], ["metal"])
        self.assertEqual(c.texture_preview(recipe="rust", graph_node="oxide", uv=[[0, 0]])["result"]["graph_node"],
                         "oxide")
        for cmd, data in [
            ("mesh.preview", {"node": scene_node, "path": str(path), "resolution": 1024}),
            ("mesh.sample_surface", {"node": scene_node, "points": [[0, 0]] * 4097}),
            ("mesh.sample_field", {"node": scene_node, "points": [[0, 0]]}),
            ("texture.preview", {"recipe": "rust", "uv": [[0, 0]]}),
            ("texture.preview", {"recipe": "rock", "uv": [[2, 1]]}),
        ]:
            self.assertFalse(c.request(cmd, data, raise_on_error=False)["ok"], cmd)

    def check_render(self, c, count):
        c.step(3)
        self.assertTrue(c.texture_wait(node="/Slope")["result"]["ready"])
        tree = c.render_node_status(node="/Pines")["result"]["nodes"][0]
        self.assertTrue(tree["submitted"])
        self.assertEqual(tree["instance_count"], count)
        stats = c.render_stats(detail="full")["result"]
        gpu_driven = stats.get("gpu_driven") or {}
        gpu_submitted = (
            gpu_driven.get("enabled")
            and gpu_driven.get("total_instances", 0) >= count
            and gpu_driven.get("visible_instances", 0) > 0
            and gpu_driven.get("indirect_draws", 0) > 0
        )
        cpu_submitted = any(p["instances"] >= count for p in stats["passes"])
        self.assertTrue(gpu_submitted or cpu_submitted, stats)
        mat = c.render_material_status(node="/Slope", detail="full")["result"]["nodes"][0]
        self.assertEqual(mat["texture_summary"]["failed"], 0, mat)
        self.assertEqual(mat["texture_summary"]["bound"], 3, mat)
        channels = mat["texture_slots"][0]["channels"]
        self.assertEqual(set(channels), {"base_color", "normal", "roughness"})
        for channel in channels.values():
            self.assertIn(channel["status"], ("cached", "generated"))
            self.assertIn("dispatches", channel)

    def test_nordic_slope(self):
        with tempfile.TemporaryDirectory(prefix="aurora_procedural_") as temp:
            output = Path(temp)
            session = AuroraSession(CHARACTER, renderer=RENDERER, headless=True, cwd=temp, log_dir=temp)
            with session as c:
                c.pause()
                doc = json.loads((AGENT_DIR / "examples" / "nordic_slope.json").read_text(encoding="utf-8"))
                c.mesh_define("ridge", **doc)
                batch = c.scene_batch([
                    {"op": "spawn_procedural", "asset": "ridge", "name": "Slope", "ref": "slope",
                     "position": [1, 2, .1], "params": {"gain": .8}},
                    {"op": "create_node", "parent": "$slope", "name": "Origin"},
                    {"op": "spawn_primitive", "name": "Pines", "primitive": "cone",
                     "size": [.32, .32, 1.0], "base_color": [.11, .31, .24, 1]},
                ], compact=True)
                node = batch["result"]["refs"]["slope"]
                self.check_previews(c, output, node)
                field = c.mesh_sample_field([[0, 0]], node=node, graph_node="height", scale_z=.8)
                surface = c.mesh_sample_surface([[1, 2], [30, 40]], node=node, space="world")
                self.assertEqual(surface["revision"], batch["revision"])
                self.assertEqual(surface["result"]["hits"], 1)
                self.assertAlmostEqual(field["result"]["samples"][0]["height"] + .1,
                                       surface["result"]["samples"][0]["height"], places=4)
                params = dict(node=node, seed=12, min_distance=.5, max_slope_deg=60, align_normal=False)
                placed = c.mesh_scatter_instances("/Pines", 96, expected_revision=surface["revision"], **params)
                self.assertEqual(placed["result"]["placed"], 96)
                stale = c.request("mesh.scatter_instances", dict(target_node="/Pines", count=2, **params),
                                  expected_revision=surface["revision"], raise_on_error=False)
                self.assertEqual(stale["error"]["code"], "stale_revision")
                page = c.instance_query("/Pines", limit=96)
                self.assertEqual(placed["revision"], page["revision"])
                self.assertEqual(c.scene_invoke("/Pines", "Instance", "query_instances")["revision"], page["revision"])
                positions = [row["position"] for row in page["result"]["instances"]]
                heights = c.mesh_sample_surface([p[:2] for p in positions], node=node, space="world")["result"]
                self.assertEqual(heights["hits"], 96)
                for i, (pos, sample) in enumerate(zip(positions, heights["samples"])):
                    self.assertAlmostEqual(pos[2], sample["height"], places=4)
                    self.assertLessEqual(sample["slope_deg"], 60.01)
                    self.assertTrue(all(math.dist(pos, q) >= .4999 for q in positions[:i]))
                c.scene_undo()
                self.assertFalse(c.request("instance.query", {"node": "/Pines"}, raise_on_error=False)["ok"])
                c.scene_redo()
                self.assertEqual(c.instance_query("/Pines", limit=96)["result"]["total"], 96)
                self.check_render(c, 96)
                c.scene_save(output / "ridge.scene.json")
                c.scene_load(path=output / "ridge.scene.json")
                self.check_render(c, 96)
                # Reuse the same scatter in compact form, including the sampled
                # node's transform and non-default procedural parameters.
                compact = c.mesh_scatter_instances("/Pines", 96, persist_rule=True, **params)
                self.assertEqual(compact["result"]["instance_count"], 96)
                c.scene_save(output / "ridge-rule.scene.json")
                saved = json.loads((output / "ridge-rule.scene.json").read_text(encoding="utf-8"))
                pine = next(n for n in saved["root"]["children"] if n["name"] == "Pines")
                instances = pine["components"]["Instance"]
                self.assertNotIn("explicit_instances", instances)
                self.assertEqual(instances["surface_rule"]["asset"], "ridge")
                self.assertLess((output / "ridge-rule.scene.json").stat().st_size,
                                (output / "ridge.scene.json").stat().st_size)
                c.scene_load(path=output / "ridge-rule.scene.json")
                self.assertEqual(c.instance_query("/Pines", limit=96)["result"], page["result"])
                self.check_render(c, 96)
                # A loaded procedural scene must keep the follow rig and command system usable.
                yaw = "scene.by_name.MainCamera.components.Camera.orbit_yaw"
                initial = c.inspect_get(yaw)["result"]["value"]
                c.mouse_drag("right", [640, 360], [780, 360], frames=8)
                c.step(frames=10, dt=1.0 / 60.0)
                self.assertGreater(abs(c.inspect_get(yaw)["result"]["value"] - initial), .05)
                self.assertTrue(c.request("cmd.exec", {"line": "cmd.list"})["result"]["success"])
                c.scene_set("/Slope", components={"Model": {"override_material": True}})
                c.render_refresh()
                override = c.render_material_status(node="/Slope", warnings_only=True)["result"]["nodes"][0]
                self.assertIn("procedural_textures_overridden", override["warnings"])
                self.assertEqual(override["texture_summary"]["bound"], 0)
                c.scene_undo()
                c.mesh_export(output / "slope.glb", node="/Slope", bake_textures=True)
                self.assertEqual((output / "slope.glb").read_bytes()[:4], b"glTF")
                c.scene_load_model(output / "slope.glb", name="Imported")
                imported = c.mesh_sample_surface([[0, 0]], node="/Imported")["result"]["samples"][0]
                self.assertAlmostEqual(imported["height"], field["result"]["samples"][0]["height"], places=4)
                invalid = c.request("mesh.define", {
                    "name": "unbound", "mesh_graph": doc["mesh_graph"],
                    "materials": {"default": {"textures": {"base_color": "rust"}}},
                }, raise_on_error=False)
                self.assertFalse(invalid["ok"])
                self.assertIn("metal", str(invalid["error"]))
                errors = c.logs(min_severity="error")["result"]
                self.assertEqual(errors["count"], 0, errors)
            self.assertEqual(session.exit_code, 0)
            self.assertNotIn("Validation Error", "".join(session.read_output()))


if __name__ == "__main__":
    unittest.main()
