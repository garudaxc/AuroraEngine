"""Opt-in camera and render diagnostics against real headless Windows applications.

AURORA_AGENT_TEST_EXE selects CharacterSample, AURORA_AGENT_TEST_FBX selects
FBXViewer. Use AURORA_AGENT_TEST_RENDERER=vulkan (default) or dx11 for both.
AURORA_AGENT_TEST_HUMAN selects the Vulkan DigitalHuman executable if the local studio pack is installed.
"""

from __future__ import annotations

import math
import os
import sys
import tempfile
import unittest
from contextlib import contextmanager
from pathlib import Path
from unittest.mock import patch

AGENT_DIR = Path(__file__).resolve().parents[1]
with patch.object(sys, "path", [str(AGENT_DIR), *sys.path]):
    from aurora_client import AuroraSession, compare_png, decode_png_rgb
    from scene_templates import expand_scene


CHARACTER = os.environ.get("AURORA_AGENT_TEST_EXE")
FBX = os.environ.get("AURORA_AGENT_TEST_FBX")
HUMAN = os.environ.get("AURORA_AGENT_TEST_HUMAN")
HUMAN_PROFILE = AGENT_DIR.parents[1] / "dev/data/sample/digitalhuman/girl/girl.json"
RENDERER = os.environ.get("AURORA_AGENT_TEST_RENDERER", "vulkan")


class SceneDiagnosticsTests(unittest.TestCase):
    @contextmanager
    def sample(self, executable):
        with tempfile.TemporaryDirectory(prefix="aurora_diagnostics_") as directory:
            options = dict(startup_timeout_s=180) if executable == HUMAN else {}
            session = AuroraSession(executable, renderer=RENDERER, headless=True, cwd=directory, log_dir=directory,
                                    **options)
            with session as client:
                client.pause()
                yield client, Path(directory) / "frame.png"
                logs = client.logs(min_severity="error")["result"]
                self.assertEqual(logs["count"], 0, logs["entries"])
                if executable == HUMAN:
                    session.stop(wait_s=40)
            self.assertEqual(session.exit_code, 0)
            self.assertNotIn("Validation Error", "".join(session.read_output()))

    @unittest.skipUnless(os.name == "nt" and CHARACTER, "requires Windows and AURORA_AGENT_TEST_EXE")
    def test_scene_preset_patch_retry(self):
        with self.sample(CHARACTER) as (client, image):
            preset = image.with_suffix(".json")
            original = b'{"schema_version":1,"name":"before"}\r\n'
            preset.write_bytes(original)
            ops = [dict(op="set", path="name", value="after")]
            revision = client.status()["revision"]
            # An open Windows reader allows in-place writes but denies replacement.
            with preset.open("rb"):
                params = dict(path=str(preset), kind="scene_preset", ops=ops, dry_run=False)
                failure = client.request("asset.patch", params, raise_on_error=False)
                self.assertEqual(failure["error"]["code"], "patch_failed")
                self.assertEqual(failure["revision"], revision)
                self.assertEqual(preset.read_bytes(), original)

            patched = client.asset_patch(preset, "scene_preset", ops, dry_run=False)
            token = patched["result"]["token"]
            content = preset.read_bytes()
            self.assertIn(b'"after"', content)
            with preset.open("rb"):
                failure = client.request("asset.rollback", {"token": token}, raise_on_error=False)
                self.assertEqual(failure["error"]["code"], "rollback_failed")
                self.assertEqual(failure["revision"], patched["revision"])
                self.assertEqual(preset.read_bytes(), content)
            client.asset_rollback(token)
            self.assertEqual(preset.read_bytes(), original)

    @unittest.skipUnless(os.name == "nt" and CHARACTER, "requires Windows and AURORA_AGENT_TEST_EXE")
    def test_camera_scene_restore(self):
        with self.sample(CHARACTER) as (client, image):
            def count():
                return client.scene_query(count_only=True)["result"]["total"]

            def check_camera():
                camera = client.scene_get_node("/MainCamera")["result"]["components"]["Camera"]
                self.assertEqual(camera["fov_deg"], 1)
                self.assertGreater(camera["focal_length_mm"], 500)
                self.assertAlmostEqual(camera["min_distance"], .01)

            initial = count()
            client.scene_set("/MainCamera", components={"Camera": {"fov_deg": 1, "min_distance": .01}})
            saved = image.with_suffix(".scene.json")
            client.scene_save(saved)
            client.checkpoint_save("camera_limits")
            client.scene_create_node("Sentinel")
            self.assertEqual(count(), initial + 1)
            client.scene_undo()
            self.assertEqual(count(), initial)
            check_camera()

            # An invalid load between undo and redo must not lose either history stack.
            before = client.scene_export()["result"]
            invalid = dict(before, next_node_id=0)
            response = client.request("scene.load", {"document": invalid}, raise_on_error=False)
            self.assertFalse(response["ok"])
            self.assertEqual(response["error"]["code"], "load_failed")
            self.assertEqual(client.scene_export()["result"], before)
            client.scene_redo()
            self.assertEqual(count(), initial + 1)
            client.scene_undo()
            client.scene_undo()
            self.assertNotEqual(client.scene_get_node("/MainCamera")["result"]["components"]["Camera"]["fov_deg"], 1)
            client.scene_load(path=saved)
            self.assertEqual(count(), initial)
            check_camera()
            client.scene_set("/MainCamera", components={"Camera": {"fov_deg": 45}})
            client.scene_create_node("AfterSave")
            domains = client.checkpoint_restore("camera_limits")["result"]["restored_domains"]
            self.assertIn("scene", domains)
            self.assertEqual(count(), initial)
            check_camera()
            client.render_refresh()

    @unittest.skipUnless(os.name == "nt" and HUMAN and RENDERER == "vulkan", "requires the Vulkan portrait sample")
    @unittest.skipUnless(HUMAN_PROFILE.is_file(), "local DigitalHuman girl profile is not installed")
    def test_portrait_shot_history(self):
        with self.sample(HUMAN) as (client, _):
            def shot():
                return client.scene_get_node("/PortraitSubject")["result"]["components"]["DigitalHumanMaterial"]["studio_shot"]

            initial = client.scene_query(count_only=True)["result"]["total"]
            original = shot()
            target = 2 if original != 2 else 1
            client.scene_set("/PortraitSubject", components={"DigitalHumanMaterial": {"studio_shot": target}})
            self.assertEqual(shot(), target)
            for action, expected in ((client.scene_undo, original), (client.scene_redo, target)):
                action()
                self.assertEqual(client.scene_query(count_only=True)["result"]["total"], initial)
                self.assertEqual(shot(), expected)
                client.render_refresh()
                subject = client.render_node_status(node="/PortraitSubject")["result"]["nodes"][0]
                self.assertEqual(subject["render_path"], "digital_human")
                self.assertGreater(subject["draw_calls"], 1)

    @unittest.skipUnless(os.name == "nt" and HUMAN and RENDERER == "vulkan", "requires the Vulkan portrait sample")
    @unittest.skipUnless(HUMAN_PROFILE.is_file(), "local DigitalHuman girl profile is not installed")
    def test_portrait_instances(self):
        with self.sample(HUMAN) as (client, image):
            client.step(2, 1 / 60)
            client.render_refresh()
            portrait = client.render_node_status(node="/PortraitSubject")["result"]["nodes"][0]
            self.assertEqual(portrait["render_path"], "digital_human")
            self.assertTrue(portrait["casts_shadow"] and portrait["draw_calls"] > 1)
            client.screenshot(image, include_ui=False)
            left, top, width, height = client.request("camera.frustum")["result"]["viewport"]
            pixels = [[left + width * x, top + height / 2] for x in (.3125, .6875)]
            # Put both markers between the 0.3 m near plane and the front portrait.
            points = [row["world"] for row in client.camera_unproject(pixels, depth=.5)["result"]["items"]]
            projected = client.camera_project(points)["result"]["items"]
            for actual, expected in zip(projected, pixels):
                self.assertLess(math.dist(actual["pixel"], expected), .05)

            # Two small markers between the camera and the portrait exercise
            # indirect shadow and main draws alongside the transparent layers.
            instances = dict(mode="explicit", explicit_instances=[dict(position=p) for p in points])
            client.scene_batch([dict(op="create_node", name="Pair", primitive="box", size=[.009] * 3,
                                     base_color=[.95, .03, .05, 1], emissive=[2, 0, 0],
                                     components={"Instance": instances})])
            # Local shadow casters use regular instancing with independent per-light masks.
            client.render_refresh()
            studio = client.render_stats(detail="full")["result"]
            self.assertTrue(studio["forward_plus"]["active"])
            self.assertEqual(studio["forward_plus"]["local_count"], 5)
            self.assertEqual(studio["forward_plus"]["local_shadow_tiles"], 5)
            self.assertEqual(studio["gpu_driven"]["visible_instances"], 0)
            local = image.with_name("local.png")
            client.screenshot(local, include_ui=False)
            self.assertGreater(compare_png(image, local)["mae"], .2)

            # Also cover GPU-driven instancing and shadow parity under a directional light.
            client.scene_batch([
                dict(op="set", node="/PostProcess", components={"PostProcess": {"local_shadow_size": 0}}),
                dict(op="create_node", name="Sun", components={"Light": {
                    "light_type": "directional", "cast_shadows": True, "direction_to_light": [0, 1, 1]}}),
            ])
            first = image.with_name("first.png")
            for mode, enabled in (("first", True), ("cpu", False), ("restored", True)):
                client.cvar_set("r.GpuDriven.Enabled", enabled)
                client.render_refresh()
                current = image.with_name(mode + ".png")
                client.screenshot(current, include_ui=False)
                stats = client.render_stats(detail="full")["result"]
                self.assertEqual(stats["gpu_driven"]["visible_instances"], 2 if enabled else 0)
                self.assertTrue(stats["pipeline"]["shadow_map"])
                self.assertEqual(stats["forward_plus"]["local_shadow_tiles"], 0)
                pair = client.render_node_status(node="/Pair")["result"]["nodes"][0]
                self.assertTrue(pair["casts_shadow"] and pair["instance_count"] == 2 and pair["draw_calls"] == 1)
                self.assertGreater(compare_png(image, current)["mae"], .2)
                self.assertLess(compare_png(first, current)["mae"], .02)

    def check_stats(self, client):
        caps = client.request("render.capabilities")["result"]
        self.assertEqual(caps["renderer"], RENDERER)
        self.assertEqual(caps["max_lights"], 4)
        stats = client.request("render.stats", detail="full")["result"]
        self.assertFalse(stats["stale"])
        for key in ("draw_calls", "triangles"):
            self.assertGreater(stats[key], 0)
            self.assertEqual(stats[key], sum(p[key] for p in stats["passes"]))
        return stats

    @unittest.skipUnless(os.name == "nt" and CHARACTER, "requires Windows and AURORA_AGENT_TEST_EXE")
    def test_character_markers(self):
        # Two red markers, a copied blue marker and one extra low-priority light.
        marker = {"root": {"name": "Marker", "children": [
            {"name": "Lamp", "primitive": "box", "size": [.5, .5, .5],
             "base_color": [0, 0, 0, 1], "emissive": [4, 0, 0]},
            {"name": "Glow", "components": {"Light": {"light_type": "point", "intensity": 1}}},
        ]}}
        ops = expand_scene({"templates": {"Marker": marker}, "ops": [
            {"op": "linear_array", "template": "Marker", "count": 2, "ref": "row",
             "start": [-1.5, -2, 2], "step": [3, 0, 0]},
            {"op": "duplicate_node", "node": "$row_0", "ref": "copy", "name": "Blue",
             "transform": {"position": [3, -2, 2]}},
            {"op": "set", "node": "$copy/Lamp", "components": {"Model": {"emissive": [0, 0, 1]}}},
            {"op": "set", "node": "/Character", "components": {"Model": {"override_material": True}}},
        ]})
        with self.sample(CHARACTER) as (client, png):
            def query(command, **params):
                return client.request(command, params)["result"]

            ids = client.scene_batch(ops, compact=True)["result"]["refs"]
            query("scene.duplicate_node", node="/Marker_1/Glow", name="Extra",
                  components={"Light": {"priority": -90}})
            client.step(2)
            client.screenshot(png)
            stats = self.check_stats(client)
            self.assertEqual(stats["emissive_clamped"], 0)
            lights = query("render.lights")
            self.assertEqual((lights["candidates"], lights["selected"]), (5, 4))
            self.assertEqual([l["name"] for l in lights["lights"] if not l["selected"]], ["Extra"])
            self.assertEqual(lights["lights"][-1]["reason"], "priority_limit")

            red, blue = "/Marker_0/Lamp", "/Blue/Lamp"
            materials = query("render.material_status", nodes=[red, blue, "/Character"])["nodes"]
            self.assertEqual(materials[0]["source"], "cbuffer_hdr")
            self.assertEqual(materials[0]["effective_emissive"], [4, 0, 0])
            self.assertEqual(materials[0]["warnings"], [])
            self.assertEqual(materials[1]["effective_emissive"], [0, 0, 1])
            self.assertIn("override_ignored_by_host", materials[2]["warnings"])
            warnings = query("render.material_status", warnings_only=True, count_only=True)
            self.assertEqual(warnings["count"], 1)
            page = query("render.node_status", nodes=[red, blue], fields=["path"], limit=1)
            self.assertEqual((page["nodes"], page["next_offset"]), ([{"path": red}], 1))
            self.assertTrue(query("render.node_status", node="/Character")["nodes"][0]["submitted"])
            visible = query("render.visibility", nodes=[red, blue])["nodes"]
            for row in visible:
                self.assertTrue(row["submitted"] and row["in_frustum"])
                self.assertEqual(row["pixel_visible"], "unknown")

            width, height, rgb = decode_png_rgb(png)
            self.assertEqual(query("camera.frustum")["viewport"], [0, 0, width, height])
            points = [[-1.5, -2, 2], [3, -2, 2], [1, -1, 0]]
            projected = query("camera.project", points=points)["items"]
            self.assertTrue(all(item["in_frustum"] for item in projected))
            pixels = [item["pixel"] for item in projected]
            depths = [item["depth"] for item in projected]
            back = query("camera.unproject", pixels=pixels, depths=depths)["items"]
            self.assertEqual(len(back), len(points))
            for pos, item in zip(points, back):
                self.assertLess(math.dist(pos, item["world"]), 1e-3)
            ground = query("camera.unproject", pixels=pixels[-1:], plane=[0, 0, 1, 0])["items"][0]
            self.assertLess(math.dist(points[-1], ground["world"]), 1e-3)

            boxes = query("camera.screen_bounds", nodes=[ids["row_0"], blue])["items"]
            for (x, y), box, channel in zip(pixels[:2], boxes, [0, 2]):
                self.assertTrue(box["fully_inside"])
                left, top, right, bottom = box["bounds_px"]
                self.assertTrue(left < x < right and top < y < bottom)
                # Check the actual rendered PNG independently of the matrix round trip.
                start = 3 * (int(y) * width + int(x))
                color = rgb[start:start + 3]
                self.assertGreater(color[channel], color[2 - channel] + 30, (x, y, color))
            own = query("camera.screen_bounds", node="/Marker_0", include_children=False)["items"][0]
            self.assertIsNone(own["bounds_px"])

            client.scene_set(red, active=False)
            stale = query("render.stats")
            self.assertTrue(stale["stale"])
            self.assertEqual(stale["render_serial"], stats["render_serial"])
            refreshed = client.render_refresh()["result"]
            self.assertTrue(refreshed["refreshed"])
            self.assertFalse(refreshed["stale"])
            self.assertGreater(refreshed["render_serial"], stats["render_serial"])
            current = query("render.node_status", node=red)
            self.assertFalse(current["stale"])
            self.assertFalse(current["nodes"][0]["submitted"])
            self.assertEqual(current["render_serial"], refreshed["render_serial"])
            # Also verify scene.overlaps and set_where against live scene bounds.
            ov = client.scene_overlaps(count_only=True)["result"]
            self.assertIn("checked_nodes", ov)
            batch_res = client.scene_batch([
                {"op": "set_where", "where": {"path_prefix": "/Marker_", "components": ["Model"]},
                 "components": {"Model": {"roughness": 0.35}}}
            ])["result"]
            self.assertEqual(batch_res["results"][0]["matched"], 2)
            self.assertAlmostEqual(
                client.scene_query(path_prefix="/Marker_", components=["Model"],
                                   fields=["components.Model.roughness"])["result"]["nodes"][0]["components"]["Model"]["roughness"],
                0.35, places=4)

    @unittest.skipUnless(os.name == "nt" and CHARACTER, "requires Windows and AURORA_AGENT_TEST_EXE")
    def test_moon_court_roundtrip(self):
        source = AGENT_DIR / "examples" / "moon_court.json"
        expected_ops = len(expand_scene(source))
        with self.sample(CHARACTER) as (client, png):
            def count():
                return client.scene_query(path_prefix="/MoonCourt", count_only=True)["result"]["total"]

            revision = client.status()["revision"]
            result = client.scene_batch_preview(source, capture=png, expected_revision=revision,
                                                check_errors=True, settle_frames=4)
            self.assertTrue(result["ok"], result.get("error"))
            self.assertEqual(result["result"]["applied_count"], expected_ops)
            court_count = count()
            self.assertGreater(court_count, 500)
            self.assertEqual(client.render_lights()["result"]["selected"], 4)
            self.assertGreater(client.render_stats()["result"]["submitted_models"], 0)
            rect = client.camera_screen_bounds(node="/MoonCourt/Halo")["result"]["items"][0]
            self.assertTrue(rect["fully_inside"])
            saved = png.with_suffix(".scene.json")
            client.scene_save(saved)
            exported = client.scene_export_template("/MoonCourt/Front_0", "Lamp")
            lamp_count = len(expand_scene({"templates": {"Lamp": exported}, "ops": [
                {"op": "spawn_template", "template": "Lamp", "name": "New"},
            ]}))
            client.scene_batch({"templates": {"Lamp": exported}, "ops": [
                {"op": "spawn_template", "template": "Lamp", "name": "New", "parent": "/MoonCourt",
                 "position": [3, 4, 0]},
            ]})
            self.assertEqual(count(), court_count + lamp_count)
            client.scene_undo()
            client.scene_duplicate_node("/MoonCourt/Front_0", name="Copy", transform={"position": [3, 4, 0]})
            self.assertEqual(count(), court_count + lamp_count)
            client.scene_undo()
            client.scene_undo()
            self.assertEqual(count(), 0)
            client.scene_redo()
            self.assertEqual(count(), court_count)
            client.scene_undo()
            client.scene_load(path=saved)
            self.assertEqual(count(), court_count)
            reloaded = png.with_name("reloaded.png")
            client.screenshot(reloaded)
            self.assertLess(compare_png(png, reloaded)["mae"], 1.0)

    @unittest.skipUnless(os.name == "nt" and FBX, "requires Windows and AURORA_AGENT_TEST_FBX")
    def test_viewer_viewport(self):
        with self.sample(FBX) as (client, png):
            model = AGENT_DIR.parents[1] / "tests/assets/fbx/material-uv.fbx"
            client.scene_load_model(model, node="/Model")
            client.step(2)
            shot = client.screenshot(png, include_ui=True)["result"]
            self.check_stats(client)
            view = client.request("camera.frustum")["result"]
            x, y, w, h = view["viewport"]
            self.assertGreater(x, 0, "FBXViewer sidebar must be excluded from the 3D viewport")
            self.assertEqual(x + w, shot["width"])
            self.assertLessEqual(y + h, shot["height"])
            pixels = [[x - 1, y + h / 2], [x + w / 2, y + h / 2]]
            rays = client.request("camera.screen_ray", {"pixels": pixels})["result"]["items"]
            self.assertEqual([ray["in_viewport"] for ray in rays], [False, True])
            self.assertAlmostEqual(math.hypot(*rays[1]["direction"]), 1.0, places=5)
            model_status = client.request("render.node_status", {"node": "/Model"})["result"]["nodes"][0]
            self.assertEqual(model_status["render_path"], "fbx_preview")
            self.assertTrue(model_status["submitted"])


if __name__ == "__main__":
    unittest.main()
