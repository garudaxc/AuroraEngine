"""CharacterSample outdoor editing and gameplay regression, using the real Agent pipe.

Set AURORA_AGENT_TEST_EXE and AURORA_AGENT_TEST_RENDERER as in build-and-test.md.
Set AURORA_AGENT_TEST_OUT to retain screenshots, measurements and process logs.
Run directly with python -B tools/agent/tests/test_terrain_integration.py -v.
"""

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
    from aurora_client import AuroraAgentError, AuroraSession, compare_png, decode_png_rgb

EXE = os.environ.get("AURORA_AGENT_TEST_EXE")
RENDERER = os.environ.get("AURORA_AGENT_TEST_RENDERER", "vulkan")
OUTPUT = os.environ.get("AURORA_AGENT_TEST_OUT")


def nordic():
    return json.loads((AGENT_DIR / "examples/nordic_terrain.json").read_text(encoding="utf-8"))


def calibration_plane():
    # One metre per cell, with vertices on half-integer XY coordinates.
    return dict(preset="flat", world_size_xy=[63, 63], min_height=0, max_height=8,
                heightmap_resolution=64, splatmap_resolution=64, layer_texture_resolution=64)


@unittest.skipUnless(os.name == "nt" and EXE, "requires Windows and AURORA_AGENT_TEST_EXE")
class TerrainIntegrationTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(prefix="aurora_terrain_")
        self.addCleanup(temp.cleanup)
        self.out = Path(OUTPUT or temp.name).resolve() / RENDERER / self._testMethodName
        self.out.mkdir(parents=True, exist_ok=True)
        self.session = AuroraSession(EXE, renderer=RENDERER, headless=True, log_dir=self.out,
                                     extra_args=["--width", "640", "--height", "360"],
                                     startup_timeout_s=60)
        self.metrics = {}
        self.c = self.session.start()
        self.addCleanup(self.finish)
        self.c.pause()
        if RENDERER == "vulkan":
            enabled = self.c.cvar_describe("r.Vulkan.ValidationLayer")["result"]["value"]
            self.metrics["validation_layer"] = enabled
            if os.environ.get("GA_TEST_VK_VALIDATION"):
                self.assertTrue(enabled)

    def finish(self):
        try:
            self.metrics["errors"] = self.c.logs(min_severity="error", detail="full")["result"]
        finally:
            self.metrics["exit_code"] = self.session.stop()
            output = "\n".join(self.session.read_output())
            self.metrics["validation_errors"] = output.count("Validation Error")
            (self.out / "measurements.json").write_text(json.dumps(self.metrics, indent=2), encoding="utf-8")
        self.assertEqual(self.session.exit_code, 0)
        self.assertEqual(self.metrics["errors"]["count"], 0, self.metrics["errors"])
        self.assertEqual(self.metrics["validation_errors"], 0)

    def ray(self, x, y, layer="terrain", distance=20):
        return self.c.physics_raycast([x, y, 10], [0, 0, -1], layers=[layer],
                                      max_distance=distance)["result"]

    def test_nordic_route(self):
        """Build the full example, inspect the rendered surface, place a prop and replay a jump."""
        c = self.c
        old_revision = c.status()["revision"]
        c.terrain_set_recipe(nordic(), node="/Terrain", create_if_missing=True, sync=False,
                             expected_revision=old_revision)
        terrain = c.terrain_flush()["result"]["terrains"][0]
        self.assertEqual(terrain["build_state"], "ready")
        info = c.terrain_summary()["result"]["terrains"][0]
        self.metrics["terrain"] = info
        self.assertEqual(c.physics_status()["result"]["terrain_sample_resolution"], info["heightmap_resolution"])
        with self.subTest(check="texture footprint"):
            self.assertGreaterEqual(info["compression_savings_pct"], 70)
        with self.assertRaises(AuroraAgentError) as rejected:
            c.terrain_sculpt("stamp_hill", center_xy=[0, 0], radius=3, delta_height=4,
                             expected_revision=old_revision)
        self.assertEqual(rejected.exception.code, "stale_revision")

        points = [[x, y] for x in range(-96, 97, 12) for y in range(-96, 97, 12)]
        samples = c.terrain_sample(points)["result"]["samples"]
        rays = [dict(origin=[x, y, 150], direction=[0, 0, -1], max_distance=300) for x, y in points]
        hits = c.physics_raycast(rays=rays, layers=["terrain"])["result"]["results"]
        errors = []
        self.assertEqual(len(samples), len(points))
        for sample, hit in zip(samples, hits, strict=True):
            self.assertTrue(sample["inside"] and hit["hit"])
            self.assertEqual(hit["node_path"], "/Terrain")
            self.assertAlmostEqual(math.hypot(*sample["normal"]), 1, delta=1e-4)
            self.assertAlmostEqual(sum(sample["splat_weights"]), 1, delta=0.01)
            errors.append(abs(sample["height"] - hit["point"][2]))
        worst = errors.index(max(errors))
        self.metrics["grid"] = dict(points=len(points), outside_1mm=sum(e >= .001 for e in errors),
                                    worst_xy=points[worst], max_error_m=max(errors))
        with self.subTest(check="M1.3 height agreement"):
            self.assertLess(max(errors), .001, self.metrics["grid"])

        c.scene_spawn_primitive("box", name="Marker", position=[5, 3, 40], size=[1, 1, 1])
        preview = c.physics_drop_to_ground(node="/Marker")
        self.assertFalse(preview["result"]["applied"])
        placed = c.physics_drop_to_ground(node="/Marker", apply=True, expected_revision=preview["revision"])
        self.assertTrue(placed["result"]["applied"])
        self.assertEqual(placed["result"]["position"], preview["result"]["position"])
        z = placed["result"]["position"][2]
        sweep = c.physics_sweep([3, 3, z], [7, 3, z], radius=.2, layers=["static"])["result"]
        self.assertEqual(sweep["node_path"], "/Marker")

        c.scene_invoke("/Character", "CharacterController", "reset")
        c.step(4)
        for mode in ("lit", "slope", "terrain-lod"):
            c.scene_set("/PostProcess", components={"PostProcess": {"visualization_mode": mode}})
            c.render_refresh()
            shot = c.screenshot(self.out / f"{mode}.png")["result"]
            self.assertGreater(shot["stats"]["non_black_ratio"], .25)
            stats = c.render_stats(detail="full")["result"]["terrain"]
            self.assertGreater(stats["visible_patches"], 0)
            self.assertGreater(stats["triangles"], 0)
            self.metrics[mode] = stats
            if mode != "lit":
                diff = compare_png(self.out / "lit.png", self.out / f"{mode}.png")
                with self.subTest(check=mode):
                    self.assertGreater(diff["changed_ratio"], .05, diff)

        c.scene_set("/PostProcess", components={"PostProcess": {"visualization_mode": "lit"}})
        c.input_clear()
        c.key_tap("Space")
        c.step(5)
        saved = c.physics_status()["result"]["character"]
        self.assertFalse(saved["grounded"])
        self.assertGreater(saved["velocity"][2], 0)
        c.checkpoint_save("airborne")

        def run():
            c.input_clear()
            c.key_hold("W", frames=90)
            c.key_hold("Shift", frames=90)
            positions = []
            for _ in range(120):
                c.step(1)
                positions.append(c.physics_status()["result"]["character"]["position"])
            return positions

        first = run()
        domains = c.checkpoint_restore("airborne")["result"]["restored_domains"]
        restored = c.physics_status()["result"]["character"]
        second = run()
        deviation = [math.dist(a, b) for a, b in zip(first, second, strict=True)]
        self.metrics["replay"] = dict(saved=saved, restored=restored, domains=domains,
                                      first=first, second=second, max_error_m=max(deviation),
                                      worst_frame=deviation.index(max(deviation)) + 1)
        with self.subTest(check="airborne velocity"):
            self.assertLess(math.dist(saved["velocity"], restored["velocity"]), 1e-4)
            self.assertAlmostEqual(saved["resolved_orbit_distance"], restored["resolved_orbit_distance"],
                                   delta=1e-4)
        with self.subTest(check="M1.4 trajectory"):
            self.assertGreater(math.dist(first[0], first[-1]), 1)
            self.assertLess(max(deviation), 1e-4)

        # The hills hide the distant patches at the character's eye level.
        c.scene_set("/MainCamera", transform={"position": [0, -75, 36]},
                    components={"Camera": {"rig_mode": "free", "far_plane": 500}})
        c.scene_invoke("/MainCamera", "Camera", "look_at", {"target": [0, 0, 2]})
        c.scene_set("/PostProcess", components={"PostProcess": {"visualization_mode": "terrain-lod"}})
        c.render_refresh()
        overview = self.out / "lod-overview.png"
        c.screenshot(overview)
        _, _, rgb = decode_png_rgb(overview)
        # Count broad green (LOD0) and blue (LOD1) regions rather than exact sRGB values.
        pixels = list(zip(rgb[0::3], rgb[1::3], rgb[2::3]))
        green = sum(g > b + 15 and g > r + 15 for r, g, b in pixels)
        blue = sum(b > g + 15 and b > r + 15 for r, g, b in pixels)
        self.metrics["lod_pixels"] = dict(green=green, blue=blue)
        with self.subTest(check="two visible LOD bands"):
            self.assertGreater(min(green, blue), len(pixels) * .01)

        # Applying the same surface normal again must not keep tilting the marker.
        slope = next(h for h in hits if 12 < h["slope_deg"] < 30)
        x, y = slope["point"][:2]
        c.scene_set("/Marker", transform={"position": [x, y, 40]})
        drops = [c.physics_drop_to_ground(node="/Marker", footprint_radius_m=0,
                                          align_to_normal=True, apply=True)["result"] for _ in range(2)]
        self.metrics["alignment"] = drops
        self.assertTrue(all(d["applied"] and d["hit_node_path"] == "/Terrain" for d in drops))
        dot = sum(a * b for a, b in zip(drops[0]["rotation"], drops[1]["rotation"], strict=True))
        self.assertAlmostEqual(abs(dot), 1, delta=1e-5)

    def test_procedural_collider_parameters(self):
        """Changing a mesh instance must immediately update its Jolt shape, including undo/redo."""
        c = self.c
        graph = dict(parameters={"size": [1, 1, 1]},
                     nodes={"bar": dict(op="mesh_beveled_box", size={"$param": "size"},
                                        bevel=.012, bevel_segments=2)}, output="bar")
        c.mesh_define("probe", mesh_graph=graph)
        probes = [("Hull", "convex_hull", 0), ("Mesh", "mesh", 3)]
        c.scene_batch([dict(op="create_node", name=name, mesh="probe", position=[5, y, 3],
                            mesh_params={"size": [1, 1, 1]}, components={"Collider": {"mode": mode}})
                       for name, mode, y in probes])

        def check_shape(path, y, phase, wide):
            # Raycast first, before any mesh sampling or rendering could refresh cached state.
            outer = self.ray(6.5, y, "static", distance=8)
            inner = self.ray(5.1, y, "static", distance=8)
            surface = c.mesh_sample_surface([[5.1, y], [6.5, y]], node=path, space="world")["result"]
            self.metrics[f"{path}_{phase}"] = dict(outer=outer, inner=inner, surface=surface)
            with self.subTest(node=path, phase=phase):
                self.assertEqual(surface["hits"], 2 if wide else 1)
                self.assertEqual(outer["hit"], wide)
                self.assertEqual(inner.get("node_path"), path)
                self.assertAlmostEqual(inner["point"][2], surface["samples"][0]["height"], delta=.001)
                if wide:
                    self.assertEqual(outer["node_path"], path)
                    self.assertAlmostEqual(outer["point"][2], surface["samples"][1]["height"], delta=.001)

        for name, _, y in probes:
            path = "/" + name
            check_shape(path, y, "initial", False)
            c.scene_set(path, components={"Model": {"procedural_params": {"size": [4, 1, 1]}}})
            check_shape(path, y, "expand", True)
            c.step(2)
            check_shape(path, y, "step", True)
            c.scene_undo()
            check_shape(path, y, "undo", False)
            c.scene_redo()
            check_shape(path, y, "redo", True)
            c.scene_set(path, components={"Model": {"procedural_params": {"size": [1, 1, 1]}}})
            check_shape(path, y, "shrink", False)

    def test_edit_and_requery(self):
        """Paused editing must be observable without a render or a side-effecting read."""
        c = self.c
        c.terrain_set_recipe(calibration_plane(), node="/Terrain", create_if_missing=True)
        c.step(2)
        self.assertFalse(self.ray(0, 0, distance=1)["hit"])
        batch = c.physics_raycast(rays=[dict(origin=[0, 0, 10], direction=[0, 0, -1])],
                                  max_distance=1, layers=["terrain"])["result"]
        with self.subTest(check="batch distance"):
            self.assertEqual(batch["hit_count"], 0, batch)
        ray = dict(origin=[0, 0, 10], direction=[0, 0, -1])
        mixed = c.physics_raycast(rays=[ray, dict(ray, max_distance=20)],
                                  max_distance=1, layers=["terrain"])["result"]
        self.assertEqual([hit["hit"] for hit in mixed["results"]], [False, True])

        c.scene_spawn_primitive("box", name="Posts", size=[1, 1, 1], position=[0, 0, 0])
        c.scene_add_component("/Posts", "Instance")
        for mid in (15, 17):
            instances = [dict(position=[x, 15, 5]) for x in (10, mid, 20)]
            c.scene_invoke("/Posts", "Instance", "set_instances", {"instances": instances})
            c.step(2)
            self.assertEqual(c.instance_query("/Posts")["result"]["instances"][1]["position"][0], mid)
            occupied = [x for x in (15, 17) if self.ray(x, 15, "static").get("node_path") == "/Posts"]
            self.metrics[f"collider_at_{mid}"] = occupied
            with self.subTest(check="middle instance", x=mid):
                self.assertEqual(occupied, [mid])
        c.scene_undo()
        self.assertEqual(self.ray(15, 15, "static").get("node_path"), "/Posts")
        self.assertFalse(self.ray(17, 15, "static")["hit"])
        c.scene_redo()
        self.assertFalse(self.ray(15, 15, "static")["hit"])
        self.assertEqual(self.ray(17, 15, "static").get("node_path"), "/Posts")

        vertex = [-.5, -.5]
        c.terrain_sculpt("flatten_disk", center_xy=vertex, radius=.1, falloff=.1, target_height=4)
        inside = [.05, .05]
        height = c.terrain_sample([inside])["result"]["samples"][0]["height"]
        hit = self.ray(*inside)["point"][2]
        self.metrics["cell"] = dict(xy=inside, height=height, hit=hit)
        with self.subTest(check="inside a nonplanar cell"):
            self.assertAlmostEqual(height, hit, delta=.001)
        for action, expected in ((c.scene_undo, 0), (c.scene_redo, 4)):
            action()
            before = self.ray(*vertex)["point"][2]
            sample = c.terrain_sample([vertex])["result"]["samples"][0]["height"]
            after = self.ray(*vertex)["point"][2]
            self.metrics[action.__name__] = dict(before=before, sample=sample, after=after)
            with self.subTest(check=action.__name__):
                self.assertAlmostEqual(sample, expected, delta=.001)
                self.assertAlmostEqual(before, after, delta=.001)

        c.scene_set("/Terrain", transform={"position": [128, 0, 5]})
        c.step(3)
        c.terrain_flush()
        probes = [[0, 0], [128, 0]]
        inside = [s["inside"] for s in c.terrain_sample(probes)["result"]["samples"]]
        collision = [self.ray(*xy)["hit"] for xy in probes]
        self.metrics["translation"] = dict(inside=inside, collision=collision)
        with self.subTest(check="translated terrain"):
            self.assertEqual((inside, collision), ([False, True], [False, True]))
        c.scene_delete_node("/Terrain")
        c.step(3)
        c.render_refresh()
        self.assertEqual(c.physics_status()["result"]["terrain_body_count"], 0)
        stats = c.render_stats(detail="full")["result"].get("terrain", {})
        self.metrics["deleted"] = stats
        with self.subTest(check="deleted terrain stats"):
            self.assertEqual(stats.get("count", 0), 0, stats)

        c.terrain_set_recipe(calibration_plane(), node="/Terrain", create_if_missing=True)
        before = c.status()["revision"]
        rejected = c.request("terrain.sculpt", dict(node="/Terrain", op="stamp_hill", center_xy=[0, 0],
                             radius="invalid", delta_height=2, sync=True), raise_on_error=False)
        after = c.status()["revision"]
        self.metrics["invalid_sculpt"] = dict(before=before, after=after, result=rejected)
        self.assertFalse(rejected["ok"])
        self.assertEqual(after, before)
        c.scene_undo()
        self.assertEqual(c.terrain_summary()["result"]["count"], 0)

    def test_missing_sources(self):
        """A failed synchronous create must leave the scene and its revision intact."""
        c = self.c
        missing = dict(kind="file", path=str(self.out / "nonexistent-input.png"))
        for key in ("macro_variation", "splat_source", "height_source"):
            recipe = calibration_plane()
            recipe[key] = {"source": missing} if key == "macro_variation" else missing
            before = c.status()["revision"]
            result = c.request("terrain.set_recipe", dict(node="/Terrain", create_if_missing=True,
                               recipe=recipe, sync=True), raise_on_error=False)
            flush = c.request("terrain.flush", {}, raise_on_error=False) if result["ok"] else None
            summary = c.terrain_summary()
            count = summary["result"]["count"]
            self.metrics[key] = dict(before=before, after=summary["revision"], count=count,
                                     result=result, flush=flush)
            with self.subTest(check=key):
                self.assertEqual((result["ok"], count, summary["revision"]), (False, 0, before),
                                 self.metrics[key])
            if count:
                c.scene_undo()
                self.assertEqual(c.terrain_summary()["result"]["count"], 0)

        # Updating an existing node must preserve the live field and the redo stack.
        c.terrain_set_recipe(calibration_plane(), node="/Terrain", create_if_missing=True)
        c.terrain_sculpt("flatten_disk", center_xy=[0, 0], radius=3, falloff=.1, target_height=4)
        c.scene_undo()
        before = c.status()["revision"]
        bad_recipe = dict(calibration_plane(), macro_variation={"source": missing})
        with self.assertRaises(AuroraAgentError) as update:
            c.terrain_set_recipe(bad_recipe, node="/Terrain", sync=True)
        self.assertEqual(update.exception.code, "terrain_build_failed")
        self.assertEqual(c.status()["revision"], before)
        self.assertAlmostEqual(self.ray(0, 0)["point"][2], 0, delta=.001)
        c.scene_redo()
        self.assertAlmostEqual(self.ray(0, 0)["point"][2], 4, delta=.001)

        # A deferred request reports its failure at the flush barrier.
        c.terrain_set_recipe(bad_recipe, node="/Terrain", sync=False)
        failed = c.request("terrain.flush", {}, raise_on_error=False)
        self.metrics["deferred_flush"] = failed
        self.assertFalse(failed["ok"])
        self.assertEqual(failed["error"]["code"], "terrain_flush_failed")
        c.scene_undo()
        self.assertEqual(c.terrain_flush()["result"]["terrains"][0]["build_state"], "ready")
        self.assertAlmostEqual(self.ray(0, 0)["point"][2], 4, delta=.001)

        # A failed height build removes the current collider. Do not advance the
        # character through a still-visible surface while the scene is invalid.
        c.scene_invoke("/Character", "CharacterController", "reset")
        c.step(4)
        position = "scene.by_name.Character.world_position"
        prior = c.inspect_get(position)["result"]["value"]
        c.terrain_set_recipe(dict(calibration_plane(), height_source=missing), node="/Terrain", sync=False)
        self.assertFalse(c.request("terrain.flush", {}, raise_on_error=False)["ok"])
        c.step(12)
        current = c.inspect_get(position)["result"]["value"]
        self.metrics["invalid_height_position"] = dict(before=prior, after=current)
        self.assertLess(math.dist(prior, current), 1e-4)
        c.scene_undo()
        self.assertAlmostEqual(self.ray(0, 0)["point"][2], 4, delta=.001)

    def test_feature_splat_alignment(self):
        """A narrow red road near the map edge stays fixed when changing splat resolution."""
        c = self.c
        recipe = calibration_plane()
        recipe["layers"] = nordic()["layers"]
        for i, layer in enumerate(recipe["layers"]):
            layer["fallback_albedo"] = [1, 0, 0] if i == 2 else [0, 1, 0]
            layer["splat_rule"] = dict(base_weight=float(i == 0), weight_scale=0)
        recipe["features"] = [dict(type="road", points_xy=[[25, -24], [25, 24]], width=4, layer=2)]
        centers = {}
        for size in (64, 512):
            recipe["splatmap_resolution"] = size
            c.terrain_set_recipe(recipe, node="/Terrain", create_if_missing=True)
            c.scene_set("/MainCamera", transform={"position": [25, -4, 10]},
                        components={"Camera": {"rig_mode": "free", "fov_deg": 52}})
            c.scene_invoke("/MainCamera", "Camera", "look_at", {"target": [25, 0, 0]})
            c.render_refresh()
            path = self.out / f"splat-{size}.png"
            c.screenshot(path)
            width, _, rgb = decode_png_rgb(path, rows=(180, 181))
            red = [x for x in range(width) if rgb[3*x] > rgb[3*x+1] * 1.35 and rgb[3*x] > 40]
            self.assertGreater(len(red), 30)
            centers[size] = (min(red) + max(red) + 1) * .5
            self.assertAlmostEqual(centers[size], width * .5, delta=3)
        self.metrics["road_center_pixels"] = centers
        self.assertLess(abs(centers[64] - centers[512]), 3)

    def test_automatic_features(self):
        c = self.c
        recipe = dict(preset="flat", seed=4201, world_size_xy=[127, 90],
                      heightmap_resolution=128, splatmap_resolution=256, layer_texture_resolution=64,
                      features=[dict(type="mountain_range", width=60, height=25),
                                dict(type="river", width=5, branches=2),
                                dict(type="road", width=3, max_slope_deg=9)],
                      erosion=dict(hydraulic=dict(iterations=3), thermal=dict(iterations=2)))
        c.terrain_set_recipe(recipe, node="/Terrain", create_if_missing=True, sync=False)
        c.terrain_flush()
        first = c.terrain_summary(detail="full")["result"]["terrains"][0]
        self.assertEqual(first["landform_mode"], "watershed")
        self.assertTrue({"erosion", "deposition", "flow", "road", "riverbed", "mountain", "channel", "divide"}
                        <= set(first["mask_names"]))
        self.assertEqual({p["type"] for p in first["paths"]}, {"road", "river"})
        for path in first["paths"]:
            if path["type"] == "river":
                self.assertEqual(sorted(path["section_scales"]), path["section_scales"])
                self.assertEqual(len(path["section_scales"]), len(path["points"]))
                self.assertTrue(all(b[2] <= a[2] for a, b in zip(path["points"], path["points"][1:])))
        revision = c.status()["revision"]
        with self.assertRaises(AuroraAgentError):
            c.terrain_set_recipe(node="/Terrain", features=[
                dict(type="river", points_xy=[[0, 45], [0, -45]]),
                dict(type="road", start_xy=[-42, 0], end_xy=[42, 0])])
        self.assertEqual(revision, c.status()["revision"])
        self.assertEqual(first["paths"], c.terrain_summary(detail="full")["result"]["terrains"][0]["paths"])
        c.terrain_set_recipe(node="/Terrain", seed=187)
        c.scene_undo()
        c.terrain_flush()
        self.assertEqual(first["paths"], c.terrain_summary(detail="full")["result"]["terrains"][0]["paths"])

    def test_natural_river_sculpt(self):
        c = self.c
        c.terrain_set_recipe(node="/Terrain", create_if_missing=True, preset="flat", seed=3107,
                             world_size_xy=[127, 127], heightmap_resolution=128, splatmap_resolution=256,
                             layer_texture_resolution=64, min_height=-16, max_height=32,
                             erosion=dict(hydraulic=dict(iterations=2, routing="mfd")))
        c.terrain_sculpt("river", node="/Terrain", profile="natural", width=10, depth=2,
                         points_xy=[[0, 54], [-10, 25], [0, 0], [9, -25], [0, -60]])
        c.terrain_flush()
        terrain = c.terrain_summary(node="/Terrain", detail="full")["result"]["terrains"][0]
        self.assertEqual(terrain["features"][0]["profile"], "natural")
        self.assertEqual(terrain["erosion"]["hydraulic"]["routing"], "mfd")
        river, = terrain["paths"]
        for key in ("section_scales", "depth_scales"):
            self.assertEqual(len(river[key]), len(river["points"]))
            self.assertGreater(min(river[key]), 0)
            self.assertGreater(max(river[key]) - min(river[key]), .01)
        self.assertNotEqual(river["depth_scales"], river["section_scales"])

    def test_layer_recolor(self):
        """A full-coverage procedural layer must react to a base colour edit in the same process."""
        c = self.c
        recipe = calibration_plane()
        recipe["layers"] = nordic()["layers"]
        recipe["splat_ops"] = [dict(op="paint_disk", layer=0, center_xy=[0, 0],
                                    radius=45, falloff=2, strength=1)]
        for name, color in (("red", [1, 0, 0]), ("green", [0, 1, 0])):
            recipe["layers"][0]["fallback_albedo"] = color
            c.terrain_set_recipe(recipe, node="/Terrain", create_if_missing=True)
            c.render_refresh()
            c.screenshot(self.out / f"{name}.png")
        diff = compare_png(self.out / "red.png", self.out / "green.png")
        self.metrics["recolor"] = diff
        self.assertGreater(diff["changed_ratio"], .05, diff)


if __name__ == "__main__":
    unittest.main()
