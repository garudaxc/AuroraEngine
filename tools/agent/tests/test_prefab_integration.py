"""Run against a headless CharacterSample via AURORA_AGENT_TEST_EXE and AURORA_AGENT_TEST_RENDERER."""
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
    from aurora_client import AuroraSession

EXE = os.environ.get("AURORA_AGENT_TEST_EXE")
RENDERER = os.environ.get("AURORA_AGENT_TEST_RENDERER", "vulkan")


def yard_placements(count):
    palette = [(1, .23, .04), (.1, .43, .67), (.82, .83, .74), (.14, .42, .31),
               (.78, .12, .06), (.95, .65, .08), (.24, .31, .46), (.45, .55, .61)]
    return [dict(position=[3 * (i % 40), 4 * (i // 40), 0],
                 color_tint=[*palette[(i * 5 + i // 40) % 8], 1]) for i in range(count)]


@unittest.skipUnless(os.name == "nt" and EXE, "requires Windows and AURORA_AGENT_TEST_EXE")
class PrefabIntegrationTests(unittest.TestCase):
    def start_sample(self, name, args=None):
        temp = tempfile.TemporaryDirectory(prefix="aurora_prefab_")
        self.addCleanup(temp.cleanup)
        out = Path(os.environ.get("AURORA_AGENT_TEST_OUT") or temp.name).resolve() / RENDERER / name
        out.mkdir(parents=True, exist_ok=True)
        session = AuroraSession(EXE, renderer=RENDERER, headless=True, log_dir=out, startup_timeout_s=60,
                                extra_args=args or [])
        c = session.start()
        metrics = {}

        def finish():
            try:
                metrics["errors"] = c.logs(min_severity="error", detail="full")["result"]
            finally:
                metrics["exit_code"] = session.stop()
                metrics["validation_errors"] = "\n".join(session.read_output()).count("Validation Error")
                (out / "measurements.json").write_text(json.dumps(metrics, indent=2), encoding="utf-8")
            self.assertEqual(session.exit_code, 0)
            self.assertEqual(metrics["errors"]["count"], 0, metrics["errors"])
            self.assertEqual(metrics["validation_errors"], 0)

        self.addCleanup(finish)
        c.pause()
        if RENDERER == "vulkan":
            metrics["validation_layer"] = c.cvar_describe("r.Vulkan.ValidationLayer")["result"]["value"]
        return c, out, metrics

    def test_refine(self):
        c, out, metrics = self.start_sample("refine", ["--shadow", "shadowmap", "--rtao", "off"])
        graph = json.loads((AGENT_DIR / "examples/p1_refine.json").read_text(encoding="utf-8"))
        doc = json.loads((AGENT_DIR / "examples/p1_surface.json").read_text(encoding="utf-8"))
        doc["meshes"]["yoke"] = graph
        c.scene_batch(doc)
        c.scene_set("/MainCamera", transform={"position": [4.65, .55, 2.82], "look_at": [3, 3, 1]})
        initial = c.prefab_inspect("/Bracket", detail="full")["result"]
        metrics["levels"] = initial["groups"][0]["lods"]
        for level in range(2):
            r = c.mesh_diagnose(node="/Bracket", group="body", lod=level, require_closed=True)["result"]
            metrics[f"lod{level}"] = r
            self.assertEqual(r["triangles"], metrics["levels"][level]["triangles"])
            self.assertTrue(r["closed"], r)
        for node in ("refine", "optimize"):
            r = c.mesh_diagnose(asset="yoke", graph_node=node, intersections=True, min_angle_deg=10)["result"]
            metrics[node] = r
            self.assertTrue(r["passed"] and r["closed"] and r["complete"], r)
            c.mesh_preview(out / f"{node}_quality.png", asset="yoke", graph_node=node,
                           mode="quality", min_angle_deg=10, resolution=384)
        for node in ("before", "wear"):
            args = dict(asset="yoke", graph_node=node)
            r = c.mesh_diagnose(**args, intersections=True, require_closed=True, max_edge=.5)["result"]
            metrics[node] = r
            self.assertTrue(r["passed"] and r["complete"] and r["closed"], r)
            for mode in ("wireframe", "convex", "concave", "quality"):
                c.mesh_preview(out / f"{node}_{mode}.png", **args, mode=mode, resolution=384)
            pts = [[0,.69],[.72,0],[.72,.78]]
            metrics[node+"_samples"] = c.mesh_sample_surface(pts, **args)["result"]["samples"]
        c.mesh_preview(out / "occlusion.png", asset="yoke", mode="occlusion", resolution=384)
        for field in ("area", "signed_volume"):
            self.assertAlmostEqual(metrics["before"][field], metrics["refine"][field], places=5)
        self.assertEqual(metrics["refine"]["triangles"], metrics["optimize"]["triangles"])
        stats = metrics["optimize"]["retriangulate"]
        self.assertGreater(stats["edge_flips"], 0)
        self.assertGreater(stats["moved_vertices"], 0)
        self.assertLessEqual(stats["max_displacement"], .012001)
        self.assertGreaterEqual(stats["min_angle_after"], stats["min_angle_before"])
        self.assertLess(stats["thin_after"], stats["thin_before"])
        self.assertEqual(stats["thin_after"], metrics["optimize"]["issues"]["thin_faces"])
        self.assertGreaterEqual(metrics["lod1"]["min_angle_deg"], metrics["lod0"]["min_angle_deg"] - 1e-5)
        self.assertLess(metrics["lod1"]["triangles"], metrics["lod0"]["triangles"])
        reduction = metrics["lod1"]["simplify"]
        self.assertEqual(reduction, metrics["levels"][1]["simplify"])
        self.assertGreater(reduction["quality_retries"], 0)
        self.assertGreater(reduction["output"], reduction["target"])
        self.assertLessEqual(metrics["lod1"]["issues"]["thin_faces"], metrics["lod0"]["issues"]["thin_faces"])
        self.assertGreater(metrics["wear"]["triangles"], metrics["before"]["triangles"])
        self.assertLess(metrics["wear"]["triangles"], 4**3 * metrics["before"]["triangles"])
        self.assertGreater(metrics["before_samples"][0]["masks"]["convex"], .1)
        self.assertLess(metrics["wear_samples"][0]["masks"]["convex"], .01)
        finalized = c.mesh_diagnose(asset="yoke", finalized=True, require_closed=True)["result"]
        metrics["finalized"] = finalized
        self.assertTrue(finalized["passed"])
        self.assertEqual(finalized["triangles"], metrics["wear"]["triangles"])
        self.assertEqual(initial, c.prefab_inspect("/Bracket", detail="full")["result"])
        c.render_refresh()
        c.screenshot(out / "refined.png")

        duplicate = {"nodes": {"a": {"op": "mesh_beveled_box", "size": [1, 1, 1]},
                               "dup": {"op": "mesh_merge", "inputs": ["a", "a"]}}, "output": "dup"}
        bad = c.mesh_diagnose(mesh_graph=duplicate, detail="full")["result"]
        self.assertFalse(bad["passed"])
        self.assertEqual(bad["issues"]["duplicate_faces"], 12)
        self.assertEqual(len(bad["examples"]["duplicate_faces"]), 12)
        self.assertEqual(c.mesh_diagnose(mesh_graph=duplicate)["result"]["issues"], bad["issues"])
        c.mesh_preview(out / "duplicate.png", mesh_graph=duplicate, mode="quality")

    def test_surface(self):
        c, out, metrics = self.start_sample("surface", ["--shadow", "shadowmap", "--rtao", "off"])
        doc = json.loads((AGENT_DIR / "examples/p1_surface.json").read_text(encoding="utf-8"))
        graph = doc["meshes"]["yoke"]
        report = c.mesh_validate(mesh_graph=graph)["result"]
        metrics["surface"] = report
        self.assertEqual(report["bevel"]["edges"], 24)
        self.assertAlmostEqual(report["bevel"]["width"], .095)
        for mode in ("convex", "concave", "occlusion", "wireframe"):
            preview = c.mesh_preview(out / f"{mode}.png", resolution=256, mesh_graph=graph, mode=mode)["result"]
            metrics[mode] = preview
            if mode != "wireframe":
                self.assertGreater(report["masks"][mode]["max"], 0)
                self.assertGreater(preview["max"], preview["min"])
        sample = c.mesh_sample_surface([[0, .6]], mesh_graph=graph)["result"]["samples"][0]
        self.assertEqual(set(sample["masks"]), {"convex", "concave", "occlusion"})
        coarse = {"nodes": {**graph["nodes"], "reduce": {"op": "mesh_simplify", "source": "uv",
                                                         "ratio": .35, "target_error": .06}}, "output": "reduce"}
        stats = c.mesh_validate(mesh_graph=coarse)["result"]
        self.assertEqual(stats["simplify"]["input"], report["triangle_count"])
        self.assertEqual(stats["simplify"]["output"], stats["triangle_count"])
        self.assertLess(stats["triangle_count"], report["triangle_count"])
        self.assertEqual(stats["degenerate_removed"], 0)
        self.assertEqual(stats["masks"].keys(), report["masks"].keys())
        metrics["coarse"] = stats
        c.scene_batch(doc)
        c.scene_set("/MainCamera", transform={"position": [4.65, 0.55, 2.82], "look_at": [3, 3, 1]})
        levels = c.prefab_inspect("/Bracket", detail="full")["result"]["groups"][0]["lods"]
        metrics["levels"] = levels
        self.assertEqual(levels[0]["triangles"], levels[1]["simplify"]["input"])
        self.assertEqual(levels[1]["triangles"], levels[1]["simplify"]["output"])
        self.assertLess(levels[1]["triangles"], levels[0]["triangles"])
        self.assertEqual(levels[0]["slots"], levels[1]["slots"])
        self.assertLessEqual(levels[1]["simplify"]["error"], .06)
        for level in (0, 1):
            c.scene_batch([dict(op="set_prefab_params", node="/Bracket", forced_lod=level)])
            c.render_refresh()
            c.screenshot(out / f"lod{level}.png")

        # A changed error bound must invalidate the compiled group and reduced mesh.
        definition = doc["prefabs"]["bracket"]
        lod = definition["lods"][1]
        for key, invalid_value, bound in (("simplify_min_angle_deg", 61, 60), ("simplify_max_edge", -1, .00001)):
            lod[key] = invalid_value
            invalid = c.scene_batch([dict(op="define_prefab", name="bracket", definition=definition)],
                                    raise_on_error=False)
            self.assertFalse(invalid["ok"])
            lod[key] = bound
            c.scene_batch([dict(op="define_prefab", name="bracket", definition=definition)])
            limited = c.prefab_inspect("/Bracket", detail="full")["result"]
            self.assertEqual(limited["compile"]["mesh_evaluations"], 0)
            reduction = limited["groups"][0]["lods"][1]["simplify"]
            self.assertEqual(reduction["output"], reduction["input"])
            self.assertLess(reduction["target"], reduction["output"])
            del lod[key]
        lod["simplify_error"] = 0
        c.scene_batch([dict(op="define_prefab", name="bracket", definition=definition)])
        changed = c.prefab_inspect("/Bracket", detail="full")["result"]
        self.assertEqual(changed["compile"]["mesh_evaluations"], 0)
        self.assertEqual(changed["groups"][0]["lods"][1]["simplify"]["error"], 0)
        definition["lods"][0]["simplify_ratio"] = .1
        invalid = c.scene_batch([dict(op="define_prefab", name="bracket", definition=definition)], raise_on_error=False)
        self.assertFalse(invalid["ok"])
        # Rollback restores persisted state and can allocate new transient geometry tokens.
        restored = c.prefab_inspect("/Bracket", detail="full")["result"]
        self.assertEqual(changed["groups"][0]["lods"], restored["groups"][0]["lods"])
        self.assertEqual(changed["dependencies"], restored["dependencies"])

    def test_nested(self):
        """Drive a nested joint, then hot-reload the material, mesh and shared latch recipe."""
        c, out, metrics = self.start_sample("nested", ["--shadow", "shadowmap", "--rtao", "off"])
        doc = json.loads((AGENT_DIR / "examples/p1_double_bay.json").read_text(encoding="utf-8"))
        # A separate root shares the section mesh, but has no dependency on grip, latch or paint.
        doc["prefabs"]["stand"] = {"schema_version": 1, "parts": [{"id": "box", "mesh": "section"}]}
        doc["ops"].append(dict(op="spawn_prefab", asset="stand", name="Stand", position=[15, 5, 0]))
        c.scene_batch(doc)
        c.scene_set("/MainCamera", transform={"position": [6.55, -1.55, 2.6], "look_at": [4.5, 3, 1.2]})

        def inspect(stage, capture=False):
            if capture:
                c.render_refresh()
                c.screenshot(out / f"{stage}.png")
            report = c.prefab_inspect("/Cabinet", detail="full")["result"]
            metrics[stage] = report
            return report

        def tokens(report):
            return {g["name"]: g["geometry_token"] for g in report["groups"]}

        def patch(**fields):
            c.scene_batch([dict(op="set_prefab_params", node="/Cabinet", **fields)])

        def ray(x):
            return c.physics_raycast([x, 0, 1.2], [0, 1, 0], max_distance=3.2)["result"]["hit"]

        stand = c.prefab_inspect("/Stand")["result"]
        affected = c.prefab_dependents("grip", kind="mesh")["result"]
        self.assertEqual(affected["prefabs"], ["double_bay", "latch"])
        self.assertEqual(affected["roots"], [{"path": "/Cabinet", "asset": "double_bay"}])
        self.assertEqual(c.prefab_dependents("paint", kind="material")["result"]["roots"], affected["roots"])
        closed = inspect("closed", True)
        self.assertEqual(closed["dependencies"]["prefabs"], ["door_unit", "latch"])
        self.assertEqual(closed["dependencies"]["meshes"], ["grip", "pin", "section"])
        self.assertIn("paint", closed["dependencies"]["materials"])
        self.assertEqual(closed["colliders"], 2)
        self.assertEqual(closed["anchors"]["left/door.latch"]["owner"], "left/door")
        self.assertTrue(ray(4) and ray(5.55))
        initial = tokens(closed)
        self.assertEqual(initial["left.door"], initial["right.door"])
        patch(angles={"left/door": -75})
        opened = inspect("open", True)
        self.assertFalse(ray(4))
        self.assertTrue(ray(5.55))
        self.assertEqual(opened["joints"]["right/door"]["angle_deg"], 0)
        self.assertEqual(opened["anchors"]["right/door.latch"], closed["anchors"]["right/door.latch"])
        self.assertNotEqual(opened["anchors"]["left/door.latch"], closed["anchors"]["left/door.latch"])
        self.assertEqual(tokens(opened), initial)
        self.assertEqual(opened["compile"]["scopes_bound"], 0)
        self.assertEqual(opened["compile"]["groups_built"], 0)
        self.assertEqual(opened["compile"]["mesh_evaluations"], 0)
        patch(params={"left_width": 1.18})
        narrower = inspect("narrow", True)
        self.assertEqual(narrower["compile"]["scopes_reused"], 3)
        self.assertEqual(narrower["compile"]["groups_built"], 1)
        self.assertEqual(narrower["compile"]["mesh_evaluations"], 3)
        self.assertGreater(narrower["compile"]["mesh_cache_hits"], 0)
        self.assertEqual(tokens(narrower)["right.door"], initial["right.door"])
        self.assertNotEqual(tokens(narrower)["left.door"], initial["left.door"])
        c.mesh_define("paint", kind="material", material={"base_color": [.94, .26, .03, 1]})
        repaint = inspect("repaint", True)
        self.assertEqual(repaint["build_count"], narrower["build_count"])
        self.assertEqual(tokens(repaint), tokens(narrower))
        self.assertNotEqual((out / "narrow.png").read_bytes(), (out / "repaint.png").read_bytes())
        grip = doc["meshes"]["grip"]
        grip["nodes"]["lever"]["size"][0] = .37
        c.mesh_define("grip", mesh_graph=grip)
        handle = inspect("grip")
        self.assertEqual(handle["build_count"], repaint["build_count"] + 1)
        self.assertEqual(handle["compile"]["scopes_bound"], 0)
        self.assertEqual(handle["compile"]["mesh_evaluations"], 2)
        self.assertEqual(tokens(handle)["body"], initial["body"])
        for side in ("left.door", "right.door"):
            self.assertNotEqual(tokens(handle)[side], tokens(repaint)[side])
        c.mesh_define("grip", mesh_graph=grip)
        self.assertEqual(inspect("unchanged")["build_count"], handle["build_count"])
        latch = doc["prefabs"]["latch"]
        latch["parts"][1]["position"][2] = .065
        c.scene_batch([dict(op="define_prefab", name="latch", definition=latch)])
        moved = inspect("latch")
        self.assertEqual(moved["compile"]["scopes_bound"], 2)
        self.assertEqual(moved["compile"]["mesh_evaluations"], 0)
        self.assertEqual(moved["compile"]["groups_built"], 2)
        self.assertEqual(c.prefab_inspect("/Stand")["result"], stand)
        self.assertFalse(c.request("mesh.delete", {"name": "grip", "force": True}, raise_on_error=False)["ok"])
        c.scene_undo()
        self.assertEqual(inspect("undo")["joints"], opened["joints"])
        c.scene_redo()
        c.scene_save(out / "cabinet.json")
        c.scene_load(path=out / "cabinet.json")
        self.assertEqual(inspect("reloaded")["anchors"], moved["anchors"])
        self.assertEqual(c.prefab_dependents("grip", kind="mesh")["result"], affected)
        self.assertFalse(ray(4))
        self.assertTrue(ray(5.55))
        bad = {"schema_version": 1, "parts": [{"id": "loop", "prefab": "double_bay", "when": False}]}
        cycle = c.scene_batch([dict(op="define_prefab", name="latch", definition=bad)], raise_on_error=False)
        self.assertFalse(cycle["ok"])
        self.assertIn("cycle", str(cycle).lower())
        self.assertEqual(inspect("rollback")["joints"], opened["joints"])

    def test_lod(self):
        """Compare CPU draws and GPU indirect counts on both sides of each transition."""
        c, out, metrics = self.start_sample("cargo_lod", ["--shadow", "shadowmap", "--rtao", "off"])
        doc = json.loads((AGENT_DIR / "examples/p1_cargo.json").read_text(encoding="utf-8"))
        # A separate tint creates a decoration-only batch. Its last two LODs contain no draws.
        doc["prefabs"]["cargo_box"]["parts"].append(dict(
            id="badge", mesh="bar", material="enamel", tint="#909010", last_lod=0,
            params={"size": [.2, .06, .15]}, position=[0, -1.36, 1.6]))
        c.scene_batch(doc)
        plan = c.prefab_inspect("/Cargo")["result"]
        self.assertEqual(plan["group_count"], 5)
        x, y, z, radius = plan["lod_sphere"]
        target = [x + 3, y + 3, z]
        c.scene_set("/MainCamera", components={"Camera": {"rig_mode": "free", "fov_deg": 60}})
        c.cvar_set("r.GpuDriven.HiZEnabled", False)
        metrics["samples"] = []

        def check(screen, level, gpu=True):
            distance = radius / (screen * math.tan(math.radians(30)))
            eye = [target[0], target[1] - distance, target[2]]
            c.scene_set("/MainCamera", transform={"position": eye, "look_at": target})
            c.render_refresh()
            nodes = c.render_node_status(detail="full")["result"]["nodes"]
            by_path = {n["path"]: n for n in nodes}
            sample = {"screen": screen, "gpu": gpu, "level": level, "groups": {}}
            metrics["samples"].append(sample)
            for group in plan["groups"]:
                name = group["name"]
                status = by_path["/Cargo/" + name]
                hidden = group["lods"][level]["triangles"] == 0
                sample["groups"][name] = status["active_lod"]
                if "visible_by_lod" in status:
                    self.assertTrue(gpu)
                    self.assertEqual(status["visible_by_lod"],
                                     [int(not hidden and i == level) for i in range(4)], sample)
                    self.assertEqual(status["active_lod"], None if hidden else level, sample)
                else:
                    self.assertEqual(status["active_lod"], level, sample)
                    self.assertEqual(status["submitted"], not hidden)
            if gpu:
                result = c.render_culling(detail="full")["result"]
                self.assertTrue(result["readback_exact"])
                batches = [b for b in result["batches"] if b["mesh_key"].startswith("@prefab/")]
                self.assertEqual(len(batches), 3)
                self.assertEqual(sum(b["visible_instances"] for b in batches), 3 if level == 0 else 2)
                self.assertEqual(result["overflow_dropped"], 0)

        for gpu in (False, True):
            c.cvar_set("r.GpuDriven.Enabled", gpu)
            for ratio, expected in ((.303, 0), (.297, 1), (.101, 1), (.099, 2)):
                check(ratio, expected, gpu)
        c.scene_add_component("/Cargo", "LODGroup", {"lod_bias": 2})
        check(.2, 0)
        c.cvar_set("r.GpuDriven.LodBias", .5)
        check(.2, 1)
        c.cvar_set("r.GpuDriven.LodBias", 1)
        c.scene_remove_component("/Cargo", "LODGroup")
        check(.4, 0)
        self.assertTrue(c.render_capabilities()["result"]["shadow_map_active"])
        depths = {}
        metrics["shadow"] = {}
        for level in (-1, 0, 1, 2):
            c.scene_batch([dict(op="set_prefab_params", node="/Cargo", forced_lod=level)])
            c.render_refresh()
            c.rhi_capture_frame()
            passes = c.rhi_list_passes()["result"]["passes"]
            shadow = next(p for p in passes if p["name"] == "DirectionalShadow")
            path = out / f"shadow{level}.png"
            dump = c.rhi_dump_pass_target(shadow["pass_index"], path, "depth")["result"]
            self.assertGreater(dump["stats"]["luma_stddev"], 0)
            metrics["shadow"][level] = dump["stats"]["luma_stddev"]
            depths[level] = path.read_bytes()
        self.assertEqual(len(set(depths.values())), 3)
        self.assertTrue(depths[-1] == depths[1], "Automatic shadow should use LOD1 at close range")

    def test_yard_cost(self):
        """Measure a fixed camera with synchronous headless GPU readback. Timings are informational."""
        c, out, metrics = self.start_sample("cargo_cost", [
            "--shadow", "shadowmap", "--rtao", "off", "--width", "1280", "--height", "720"])
        metrics["executable"] = str(EXE)
        metrics["renderer"] = RENDERER
        metrics["warmup_frames"] = 12
        metrics["sample_frames"] = 60
        metrics["camera"] = {"position": [6, -4, 4], "look_at": [13, 26, 1]}
        c.scene_batch(AGENT_DIR / "examples/p1_cargo.json")
        c.scene_set("/MainCamera", components={"Camera": {"rig_mode": "free"}})
        c.scene_set("/MainCamera", transform=metrics["camera"])
        c.cvar_set("prof.Enabled", True)
        plan = c.prefab_inspect("/Cargo")["result"]
        metrics["geometry_buffer_bytes"] = plan["geometry_buffer_bytes"]
        base = [g["geometry_token"] for g in plan["groups"]]

        for case, count, colors in (("one", 1, 1), ("yard_white", 1000, 1), ("yard_color", 1000, 8)):
            records = yard_placements(count)
            if colors == 1:
                for r in records:
                    r["color_tint"] = [1, 1, 1, 1]
            c.scene_batch([dict(op="set_prefab_params", node="/Cargo", params={"paint": "#FFFFFF"},
                                instances=dict(mode="explicit", explicit_instances=records))])
            groups = c.prefab_inspect("/Cargo")["result"]["groups"]
            self.assertEqual([g["geometry_token"] for g in groups], base)
            c.step(metrics["warmup_frames"])
            c.request("cmd.exec", {"line": "prof.reset"})
            c.step(metrics["sample_frames"])
            prof = c.profiler_snapshot("full")["result"]
            self.assertGreaterEqual(prof["summary"]["total_frames_captured"], metrics["sample_frames"])
            eye = c.scene_get_node("/MainCamera")["result"]["world_position"]
            self.assertLess(math.dist(eye, metrics["camera"]["position"]), .001)
            c.render_refresh()
            culling = c.render_culling(detail="full")["result"]
            self.assertTrue(culling["readback_exact"])
            self.assertEqual(culling["overflow_dropped"], 0)
            batches = [b for b in culling["batches"] if b["mesh_key"].startswith("@prefab/")]
            self.assertEqual(len(batches), len(base))
            by_lod = batches[0]["visible_by_lod"]
            for b in batches:
                self.assertEqual(b["input_instances"], count)
                self.assertEqual(b["visible_by_lod"], by_lod)
            self.assertGreater(sum(by_lod), 0)
            if count > 1:
                self.assertGreater(sum(n > 0 for n in by_lod), 1)
                body = c.render_node_status(node="/Cargo/body")["result"]["nodes"][0]
                self.assertIsNone(body["active_lod"])
                self.assertEqual(body["visible_by_lod"], by_lod)
            metrics[case] = {
                "frame": prof["summary"], "memory": prof["memory"],
                "prefab_batches": len(batches), "scene_indirect_draws": culling["indirect_draws"],
                "visible_boxes_by_lod": by_lod, "input_boxes": count,
                "visible_triangles": sum(n * sum(g["lods"][i]["triangles"] for g in groups)
                                         for i, n in enumerate(by_lod) if n),
            }
            c.screenshot(out / f"{case}.png")
        for key in ("prefab_batches", "scene_indirect_draws", "visible_boxes_by_lod", "visible_triangles"):
            self.assertEqual(metrics["yard_white"][key], metrics["yard_color"][key])

    def test_cargo(self):
        c, out, metrics = self.start_sample("cargo")
        c.scene_batch(AGENT_DIR / "examples/p1_cargo.json")
        metrics["prefab"] = c.prefab_validate("cargo_box")["result"]

        metrics["triangles"] = [
            sum(g["lods"][level]["triangles"] for g in metrics["prefab"]["groups"]) for level in range(3)
        ]
        near, mid, far = metrics["triangles"]
        self.assertTrue(near > mid > far > 0)

        def tokens():
            return [g["geometry_token"] for g in c.prefab_inspect("/Cargo")["result"]["groups"]]

        def change(**kwargs):
            c.scene_batch([dict(op="set_prefab_params", node="/Cargo", **kwargs)])

        def hit(x, y):
            return c.physics_raycast([x, y, 1], [0, 1, 0], max_distance=3)["result"]["hit"]

        base = tokens()
        self.assertEqual(len(base), 4)
        c.scene_set("/MainCamera", transform={"position": [6, -3, 3.2], "look_at": [3, 3, 1]})
        for level in (0, 1, 2):
            change(forced_lod=level)
            c.render_refresh()
            self.assertTrue(hit(3, 0))
            self.assertEqual(tokens(), base)
            c.screenshot(out / f"lod{level}.png")
        self.assertEqual(len({(out / f"lod{i}.png").read_bytes() for i in range(3)}), 3)
        change(forced_lod=-1, angles={"door": -95})
        c.render_refresh()
        self.assertFalse(hit(3, 0))
        self.assertEqual(tokens(), base)
        c.screenshot(out / "open.png")
        change(params={"paint": "#2398D1"})
        self.assertEqual(tokens(), base)
        self.assertFalse(hit(4.4, 0))
        change(params={"width": 3})
        self.assertNotEqual(tokens(), base)
        change(angles={"door": 0})
        self.assertTrue(hit(4.4, 0))
        change(angles={"door": -95})
        invalid = c.scene_batch([dict(op="set_prefab_params", node="/Cargo", params={"width": 20})],
                                raise_on_error=False)
        self.assertFalse(invalid["ok"])
        self.assertEqual(c.prefab_inspect("/Cargo")["result"]["joints"]["door"]["angle_deg"], -95)

        placements = yard_placements(1000)
        c.scene_batch([dict(op="spawn_prefab", asset="cargo_box", name="Yard", position=[10, 5, 0],
                            params={"paint": "#FFFFFF"},
                            instances=dict(mode="explicit", explicit_instances=placements))])
        c.scene_set("/MainCamera", transform={"position": [18, -9, 9], "look_at": [31, 30, 2]})
        c.render_refresh()
        c.screenshot(out / "yard.png")

        def count():
            return c.scene_get_node("/Yard/body")["result"]["components"]["Instance"]["instance_count"]

        self.assertEqual(count(), 1000)
        self.assertEqual(c.prefab_inspect("/Yard")["result"]["group_count"], 4)
        self.assertTrue(hit(10, 2))
        metrics["before"] = c.physics_status()["result"]["instance_collider_count"]
        self.assertEqual(metrics["before"], 6000)
        c.scene_batch([dict(op="extract_prefab", node="/Yard", index=0, name="First", ref="first"),
                       dict(op="set_prefab_params", node="$first", angles={"door": -95})])
        self.assertEqual(count(), 999)
        self.assertFalse(hit(10, 2))
        metrics["after"] = c.physics_status()["result"]["instance_collider_count"]
        self.assertEqual(metrics["after"], metrics["before"])
        c.scene_undo()
        self.assertEqual(count(), 1000)
        self.assertTrue(hit(10, 2))
        c.scene_redo()
        self.assertEqual(count(), 999)
        c.scene_save(out / "saved.json")
        c.scene_load(path=out / "saved.json")
        self.assertEqual(count(), 999)
        self.assertFalse(hit(10, 2))
        first = c.prefab_inspect("/Yard/First")["result"]
        self.assertEqual(first["joints"]["door"]["angle_deg"], -95)


if __name__ == "__main__":
    unittest.main()
