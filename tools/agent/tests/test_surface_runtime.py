"""Public surface API, identity, transaction and render tests on the selected Windows backend."""
from contextlib import ExitStack
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

AGENT_DIR = Path(__file__).resolve().parents[1]
with patch.object(sys, "path", [str(AGENT_DIR), *sys.path]):
    from aurora_client import AuroraAgentError, AuroraSession
    from p2_freight import EXAMPLE, camera, cargo_document, yard_placements

EXE = os.environ.get("AURORA_AGENT_TEST_EXE")
RENDERER = os.environ.get("AURORA_AGENT_TEST_RENDERER", "vulkan")


def surfaces(client, slot="enamel"):
    status = client.render_material_status(detail="full")["result"]
    return [row["surface"] for node in status["nodes"] for row in node.get("texture_slots", [])
            if row["slot"] == slot and "surface" in row]


def counters(wait):
    resources = wait["resources"]
    return tuple(resources[k] for k in ("geometry_builds", "vertex_upload_bytes", "total_dispatches"))


@unittest.skipUnless(os.name == "nt" and EXE, "requires Windows and AURORA_AGENT_TEST_EXE")
class SurfaceRuntimeTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="aurora_surfaces_")
        self.addCleanup(tmp.cleanup)
        self.out = Path(os.environ.get("AURORA_AGENT_TEST_OUT") or tmp.name).resolve() / self._testMethodName
        self.out.mkdir(parents=True, exist_ok=True)
        self.metrics = {}
        self.addCleanup(lambda: (self.out / "metrics.json").write_text(
            json.dumps(self.metrics, indent=2), encoding="utf-8"))

    def sample(self, name="sample", args=(), stack=None):
        session = AuroraSession(EXE, renderer=RENDERER, headless=True, log_dir=self.out / name, startup_timeout_s=90,
                                extra_args=["--shadow", "shadowmap", "--rtao", "off", *args])
        c = session.start()

        def finish():
            results = self.metrics[name] = {}
            try:
                results["errors"] = c.logs(min_severity="error", detail="full")["result"]
            finally:
                results["exit_code"] = session.stop()
                results["validation_errors"] = "".join(session.read_output()).count("Validation Error")
            self.assertEqual(results["exit_code"], 0)
            self.assertEqual(results["errors"]["count"], 0, results["errors"])
            self.assertEqual(results["validation_errors"], 0)

        (stack.callback if stack else self.addCleanup)(finish)
        c.pause()
        return c

    def test_surface_transactions(self):
        c = self.sample()
        camera(c, [5.36, -1.1, 2.51], [3, 3, 1.1])
        doc = json.loads(EXAMPLE.read_text(encoding="utf-8"))
        material = doc["materials"]["enamel"]
        c.scene_batch(doc)

        def edit(seed):
            material["surface_graph"]["seed"] = seed
            c.scene_batch([dict(op="define_material", name="enamel", material=material)])

        def wait(**params):
            return c.texture_wait(node="/Cargo", timeout_ms=30000, **params)["result"]

        self.assertFalse(wait(max_frames=1)["ready"])
        preview = self.metrics["preview"] = wait(quality="preview")
        self.assertTrue(preview["ready"])
        self.assertGreater(preview["preview"], 0)
        final = self.metrics["final"] = wait()
        self.assertEqual(final["target"], final["slots"])
        self.assertEqual(final["resources"]["tool_readback_bytes"], 0)
        published = surfaces(c)[0]["visible"]
        for name, settings, failure in (
            ("limit", {"budget_bytes": 1024}, "surface_budget_exceeded"),
            ("allocation", {"fail_after": 6}, "surface_allocation_failed"),
        ):
            c.texture_configure(**settings)
            edit(71 if name == "limit" else 91)
            with self.assertRaisesRegex(AuroraAgentError, failure) as caught:
                wait()
            details = caught.exception.envelope["error"]["details"]
            self.assertTrue(details["committed"])
            self.assertEqual(details["stage"], "surface")
            self.assertEqual(details["material"], "enamel")
            self.assertEqual(details["slot"], "enamel")
            self.assertEqual(details["surface"]["visible"], published)
            reason = details["surface"]["failure"]
            self.assertEqual(reason["code"], failure)
            if name == "limit":
                self.assertGreater(reason["required_bytes"], reason["available_bytes"])
                self.assertEqual(reason["budget_bytes"], settings["budget_bytes"])
            # A failed slot must not poison an independent generation in the same group.
            self.assertTrue(wait(generation=surfaces(c, "hardware")[0]["generation"])["ready"])
            info = self.metrics[name] = surfaces(c)[0]
            self.assertEqual(info["state"], "failed")
            self.assertEqual(info["quality"], "previous")
            self.assertEqual(info["visible"], published)
            self.assertNotEqual(info["target"], published)
            c.render_refresh()
            self.assertEqual(surfaces(c)[0]["dispatches"], info["dispatches"])
            c.texture_configure(budget_bytes=512 << 20, retry=True)
            self.assertTrue(wait()["ready"])
            current = surfaces(c)[0]
            self.assertNotEqual(info["generation"], current["generation"])
            self.assertEqual(info["target"], current["visible"])
            published = current["visible"]

        edit(101)
        wait(max_frames=1)
        obsolete = surfaces(c)[0]
        edit(102)
        wait(max_frames=1)
        self.assertEqual(surfaces(c)[0]["visible"], published)
        with self.assertRaisesRegex(AuroraAgentError, "missing_surface|stale_generation"):
            wait(generation=obsolete["generation"])
        c.scene_undo()
        self.assertTrue(wait()["ready"])
        self.assertEqual(surfaces(c)[0]["target"], obsolete["target"])
        c.scene_redo()
        done = wait()
        self.assertNotEqual(surfaces(c)[0]["target"], obsolete["target"])
        edit(102)
        self.assertEqual(counters(wait()), counters(done))
        self.assertEqual(wait()["generations"], done["generations"])
        c.scene_batch([dict(op="set_prefab_params", node="/Cargo", params={"paint": "#E39A14"})])
        self.assertEqual(counters(wait()), counters(done))
        c.scene_batch([dict(op="set_prefab_params", node="/Cargo", angles={"door": -51})])
        self.assertEqual(counters(wait()), counters(done))

    def test_freight_identity(self):
        c = self.sample()
        camera(c, [12.36, .9, 2.5], [10, 5, 1.12])
        doc = cargo_document(1000, 1, 1)
        c.scene_batch(doc)

        def inspect(node="/Yard"):
            return c.prefab_inspect(node, detail="full")["result"]

        def wait():
            return c.texture_wait(scope="all", timeout_ms=30000)["result"]

        def update(**patch):
            c.scene_batch([dict(op="set_prefab_params", node="/Yard", **patch)])

        white = self.metrics["white"] = wait()
        active = inspect()
        tokens = [g["geometry_token"] for g in active["groups"]]
        ink = active["appearance"]["draws"]
        self.assertEqual(len(white["generations"]), 3)
        update(instances=yard_placements(1000, 8, 1))
        colored = self.metrics["colored"] = wait()
        self.assertEqual(white["generations"], colored["generations"])
        self.assertEqual(counters(white), counters(colored))
        self.assertEqual(inspect()["appearance"]["draws"], ink)
        data = yard_placements(1000, 8, 3)
        rows = data["explicit_instances"]
        rows[0]["labels"] = {"id_plate.line": "DEPOT 08"}
        update(instances=data)
        weathered = self.metrics["weathered"] = wait()
        self.assertEqual(len(weathered["generations"]), 5)
        active = inspect()
        self.assertEqual([g["geometry_token"] for g in active["groups"]], tokens)
        app = active["appearance"]
        self.assertEqual(app["atlas_pages"], 1)
        self.assertLessEqual(app["blocks"], 36)
        self.assertEqual(app["atlas_bytes"], weathered["resources"]["atlas_bytes"])
        self.assertEqual(weathered["resources"]["tool_readback_bytes"], 0)
        self.assertEqual(app["variants"], {"heavy": 333, "light": 333, "medium": 334})
        ids = app["placements"]
        self.assertEqual(len(ids), len(rows))
        for i, (p, row) in enumerate(zip(ids, rows)):
            self.assertEqual((p["id"], p["index"], p["variant"]), (row["placement_id"], i, row["variant"]))
            self.assertEqual(p["labels"]["id_plate.code"], f"AX-{1072+i:05}")
            self.assertEqual(p["serial"], 1072+i)
        c.screenshot(self.out / "closed.png")
        update(forced_lod=2)
        self.assertEqual(counters(wait()), counters(weathered))
        self.assertFalse(any(n["submitted"] for n in c.render_material_status(detail="full")["result"]["nodes"]
                             if n["name"].startswith("mark_")))
        update(forced_lod=0)
        self.assertEqual(inspect()["appearance"]["placements"], ids)
        update(forced_lod=-1)
        c.scene_batch([dict(op="extract_prefab", node="/Yard", index=0, name="First", ref="first"),
                       dict(op="set_prefab_params", node="$first", angles={"door": -49})])
        self.assertEqual(inspect()["appearance"]["placements"], ids[1:])
        first = inspect("/Yard/First")["appearance"]
        self.assertEqual(first["placements"], [ids[0]])
        self.assertEqual(first["source_id"], app["source_id"])
        c.scene_undo()
        self.assertEqual(inspect()["appearance"]["placements"], ids)
        c.scene_redo()
        c.scene_save(self.out / "yard.json")
        c.scene_load(path=self.out / "yard.json")
        self.assertEqual(inspect()["appearance"]["placements"], ids[1:])
        self.assertEqual(inspect("/Yard/First")["appearance"]["placements"], [ids[0]])
        camera(c, [8.6, .1, 2.6], [9.6, 4.35, 1.15])
        self.assertTrue(wait()["ready"])
        c.screenshot(self.out / "open.png")
        c.scene_duplicate_node("/Yard/First", name="Copy", transform={"position": [-4, 0, 0]})
        clone = inspect("/Yard/Copy")["appearance"]
        self.assertNotEqual(clone["source_id"], app["source_id"])
        labels = clone["placements"][0]["labels"]
        self.assertEqual(labels["id_plate.line"], "DEPOT 08")
        self.assertEqual(labels["id_plate.code"], "AX-02072")

    def test_placement_edits(self):
        c = self.sample()
        doc = cargo_document(3)
        c.scene_batch(doc)

        def placements():
            return c.prefab_inspect("/Yard", detail="full")["result"]["appearance"]["placements"]

        def change(records):
            c.scene_batch([dict(op="set_prefab_params", node="/Yard",
                                instances=dict(mode="explicit", explicit_instances=records))])

        rows = doc["ops"][0]["instances"]["explicit_instances"]
        expected = {p["id"]: p["serial"] for p in placements()}
        change(list(reversed(rows)))
        self.assertEqual({p["id"]: p["serial"] for p in placements()}, expected)
        c.scene_save(self.out / "permutation.json")
        c.scene_load(path=self.out / "permutation.json")
        self.assertEqual({p["id"]: p["serial"] for p in placements()}, expected)
        for invalid in (rows[0], dict(rows[2], serial=1072), dict(rows[2], variant="damp"),
                        dict(rows[2], labels={"id_plate.line": "lowercase"})):
            with self.assertRaises(AuroraAgentError):
                change([*rows[:2], invalid])
            self.assertEqual({p["id"]: p["serial"] for p in placements()}, expected)

    def test_surface_archives(self):
        tmp = tempfile.TemporaryDirectory(dir=self.out, prefix="archives_")
        self.addCleanup(tmp.cleanup)
        cache, library = (Path(tmp.name) / kind for kind in ("cache", "library"))
        doc = cargo_document(1)
        sources = [dict(material_name="hardware"), dict(material_name="seal"),
                   dict(material_name="enamel", variant="medium")]

        def start(stack, name, **opts):
            c = self.sample(name, stack=stack)
            c.texture_configure(**opts)
            camera(c, [12.36, .9, 2.5], [10, 5, 1.12])
            c.scene_batch(doc)
            return c

        def ready(c, name):
            result = c.texture_wait(scope="all", timeout_ms=30000)["result"]
            self.metrics[name + "_wait"] = result
            self.assertTrue(result["ready"])
            return result["resources"]

        with ExitStack() as stack:
            c = start(stack, "writer")
            cold = ready(c, "writer")
            self.assertGreater(cold["total_dispatches"], 0)
            with self.assertRaisesRegex(AuroraAgentError, "cache disabled"):
                c.texture_prewarm(**sources[0])
            c.texture_configure(cache_dir=str(cache))
            for source in sources:
                saved = c.texture_bake(library, **source)["result"]
                warm = c.texture_prewarm(**source)["result"]
                self.assertEqual(warm["key"], saved["key"])
                self.assertTrue(warm["verified"] and saved["verified"])
                self.assertEqual(warm["readback_bytes"], saved["surface"]["resident_bytes"])
                self.metrics[source["material_name"]] = saved
            blocked = Path(tmp.name) / "occupied"
            blocked.write_text("No directory here.", encoding="utf-8")
            with self.assertRaisesRegex(AuroraAgentError, "bake_failed"):
                c.texture_bake(blocked, **sources[0])
            self.assertEqual(ready(c, "after_failure")["total_dispatches"], cold["total_dispatches"])

        paths = dict(cache_dir=str(cache), library_dir=str(library), max_upload_bytes=262144)
        with ExitStack() as stack:
            c = start(stack, "disk", **paths)
            stats = ready(c, "disk")
            self.assertEqual(stats["disk_hits"], 3)
            self.assertEqual(stats["total_dispatches"], 0)
            self.assertEqual(stats["tool_readback_bytes"], 0)
            self.assertEqual(surfaces(c)[0]["source"], "disk")
            self.assertLessEqual(stats["peak_frame_upload_bytes"], paths["max_upload_bytes"])
            self.assertGreater(stats["uploaded_bytes"], 4 << 20)
            # Read back every uploaded level and compare its archive with the original.
            for source in sources:
                loaded = c.texture_bake(Path(tmp.name) / "roundtrip", **source)["result"]
                original = self.metrics[source["material_name"]]["manifest"]
                self.assertEqual(Path(original).read_bytes(), Path(loaded["manifest"]).read_bytes())

        cached = Path(warm["manifest"])
        group = json.loads(cached.read_text(encoding="utf-8"))
        image = cached.parent / group["files"]["base"]["file"]
        data = bytearray(image.read_bytes())
        data[-1] ^= 0x40
        image.write_bytes(data)
        with ExitStack() as stack:
            c = start(stack, "fallback", **paths)
            stats = ready(c, "fallback")
            self.assertEqual((stats["disk_hits"], stats["prebaked_hits"]), (2, 1))
            self.assertEqual(stats["total_dispatches"], 0)
            self.assertEqual(surfaces(c)[0]["source"], "prebaked")
            self.assertIn("checksum", surfaces(c)[0]["archive_warning"])

        manifest = Path(saved["manifest"])
        group = json.loads(manifest.read_text(encoding="utf-8"))
        group["surface"]["compiler"] = -1
        manifest.write_text(json.dumps(group), encoding="utf-8")
        with ExitStack() as stack:
            c = start(stack, "stale", **paths)
            stats = ready(c, "stale")
            self.assertEqual(stats["disk_hits"], 2)
            self.assertGreater(stats["total_dispatches"], 0)
            self.assertEqual(stats["tool_readback_bytes"], 0)
            result = surfaces(c)[0]
            self.assertEqual(result["source"], "gpu")
            self.assertIn("mismatched", result["archive_warning"])
            self.assertEqual(result["target"], saved["key"])
