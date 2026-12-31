"""Offline coverage and report-format tests for the Android frame dashboard."""
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

with patch.object(sys, "path", [str(Path(__file__).resolve().parents[1]), *sys.path]):
    import android_profile_report as report


class AndroidProfileReportTests(unittest.TestCase):
    def test_phase_isolation_and_confirm_pair_selection(self):
        def window(phase, value, name="default"):
            return dict(phase=phase, variant=name, coverage={"requested": 1}, curves={"scene_gpu_ms": [value]})
        rows = [window("baseline", 90), window("confirm", 40), window("confirm", 37, "lights8"),
                window("confirm", 39, "lights8"), window("confirm", 42), window("restore", 91)]
        a, b = report.initial_runs(rows)
        self.assertEqual((a, b), (1, 2))
        self.assertEqual([report.pooled(rows, i)["metrics"]["scene_gpu_ms"]["median_ms"]
                          for i in (a, b)], [41, 38])

    def test_intervals_stay_independent_and_exclude_incomplete_sums(self):
        def frame(*values):
            return {"passes": [{"name": name, "ms": ms} for name, ms in values]}

        records = [frame(("A", 1), ("B", 100), ("A", 2)),
                   frame(("A", 10), ("A", None)), frame(("A", 5)), frame()]
        curves = {}
        metrics = report.spans(records, "passes", curves)
        self.assertEqual(curves["passes/A"], [3, None, 5, None])
        self.assertEqual(curves["passes/B"], [100, None, None, None])
        self.assertEqual(metrics["passes/A"], dict(n=2, calls=5, median_ms=4, p95_ms=5))
        self.assertEqual(metrics["passes/B"], dict(n=1, calls=1, median_ms=100, p95_ms=100))

    def test_pool_uses_all_frames_in_matching_complete_windows(self):
        def window(samples, setting=True):
            return dict(variant="base", settings={"test": setting},
                        coverage={"requested": len(samples)}, curves={"scene_gpu_ms": samples})
        runs = [window([1, 3]), window([4]), window([100], False)]
        stats = report.pooled(runs, 0)
        self.assertEqual(stats["coverage"]["count"], 3)
        self.assertEqual(stats["metrics"]["scene_gpu_ms"], dict(median_ms=3, p95_ms=4))
        self.assertIsNone(report.pooled(runs + [window([None])], 0))

    def test_final_groups_and_repeated_variants_stay_distinct(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)

            def save(group, **extra):
                folder = root / group / "night-lighting-2"
                folder.mkdir(parents=True)
                data = dict(scene="night-lighting", view=2, **extra)
                (folder / "report.json").write_text(json.dumps(data), encoding="utf8")

            runs = [dict(variant=name, path=str(i), metrics={})
                    for i, name in enumerate(["base", "default", "default", "base"])]
            for group in ["matrix", "candidate", "apk1/final-ab", "apk2/final-ab"]:
                save(group, mode="frame", runs=runs, build_id=group.split("/")[0])
            for group in ["orbit", "present"]:
                save(group, fps=20, interval_ms={"n": 1})
            data = report.discover(root, root / "dashboard.html")
            self.assertEqual([c["directory"] for c in data["profiles"]],
                             ["apk1/final-ab", "apk2/final-ab", "candidate", "matrix"])
            first = data["profiles"][0]
            self.assertIn("apk1", first["group"])
            self.assertEqual(first["initial"], (0, 1))
            self.assertEqual(len(first["runs"]), 4)
            self.assertEqual([c["group"] for c in data["displays"]], ["present", "orbit"])
            self.assertIsNone(first["runs"][0]["raw"])

    def test_reference_matches_complete_defaults_without_pooling_other_budgets(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            output = root / "results" / "compare.html"

            def save(group, sha, windows):
                folder = root / group / "final-ab" / "outdoor-lighting-1"
                runs = []
                for i, (variant, budget, times) in enumerate(windows):
                    subdir = folder / f"{i:02}-{variant}"
                    subdir.mkdir(parents=True)
                    (subdir / "frame.png").touch()
                    rows = [dict(gpu_status="ready", scene_gpu_ms=t, frame_time_ms=t + 1, host_frame_id=j)
                            for j, t in enumerate(times)]
                    (subdir / "frames.json").write_text(json.dumps(rows), encoding="utf8")
                    runs.append(dict(variant=variant, path=subdir.name, settings={"build_switch": sha},
                                     forward_plus=dict(max_lights_per_tile=budget),
                                     coverage=dict(requested=2, count=len(rows)), metrics={}))
                config = {"r.Shadow.Directional.PcfSamples": {"value": 4}, "r.Clouds.Width": 512,
                          "r.Atmosphere.SkyWidth": {"value": 96}, "r.Mobile.Legacy": sha.startswith("a")}
                info = dict(scene="outdoor-lighting", view=1, mode="frame", device_model="phone",
                            host=dict(width=2280, height=1080), apk_sha256=sha, runs=runs,
                            passed=True, config=config)
                (folder / "report.json").write_text(json.dumps(info), encoding="utf8")
                return folder.parent

            ref = save("old", "a" * 64, [("base", 4, [100, 100]), ("default", 4, [10, 12]),
                                         ("default", 4, [8, 6]), ("default", 4, [999])])
            current = save("new", "b" * 64, [("default", 4, [5, 9]), ("default", 8, [100, 100]),
                                             ("lights8", 8, [50, 50]), ("default", 4, [8, 11])])
            argv = ["report", "--root", str(current.parent), "--reference", str(ref), "--output", str(output)]
            with patch.object(sys, "argv", argv):
                report.main()
            html = output.read_text(encoding="utf8")
            data = json.loads(html.split('type="application/json">')[1].split("</script>")[0])
            new, old = data["profiles"]
            renamed = dict(new, directory="my-build")
            report.attach_reference([renamed], [old.copy()])
            self.assertIsNotNone(renamed["reference"])
            selected = new["reference"]
            self.assertEqual(selected["report"], old["report"])
            a, b = old["runs"][selected["a"]], new["runs"][selected["b"]]
            self.assertEqual(a["windows"], [1, 2])
            self.assertEqual(b["windows"], [0, 3])
            self.assertEqual(a["metrics"]["scene_gpu_ms"], dict(n=4, median_ms=9, p95_ms=12))
            self.assertEqual(b["metrics"]["scene_gpu_ms"], dict(n=4, median_ms=8.5, p95_ms=11))
            for source in (new, old):
                self.assertIn(source["sha"][:12], source["group"])
                self.assertTrue((output.parent / source["report"]).is_file())
                self.assertTrue((output.parent / source["runs"][0]["raw"]).is_file())
            self.assertNotIn("r.Mobile.Legacy", old["quality"])
            for key in ("r.Shadow.Directional.PcfSamples", "r.Clouds.Width", "r.Atmosphere.SkyWidth"):
                other = dict(old, quality={**old["quality"], key: 0})
                target = new.copy()
                report.attach_reference([target], [other])
                self.assertIsNone(target["reference"], key)
            for failed in ("current", "previous"):
                target = dict(new, passed=failed != "current")
                other = dict(old, passed=failed != "previous")
                available = [target]
                report.attach_reference(available, [other])
                self.assertIsNone(target["reference"], failed)
                self.assertEqual(len(available), 2)
            for field in ("device", "width", "height", "mode", "scene", "view"):
                different = dict(old, **{field: "other"})
                target = new.copy()
                report.attach_reference([target], [different])
                self.assertIsNone(target["reference"], field)

    def test_report_discovery_links_and_embedded_data(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            output = root / "analysis" / "index.html"
            record = root / "profile" / "set 1" / "outdoor-lighting-1"
            folder = record / "00-compact+zero"
            folder.mkdir(parents=True)
            (folder / "frame.png").touch()
            frames = [{"host_frame_id": 75, "frame_time_ms": 7.3, "scene_gpu_ms": 6, "gpu_status": "ready",
                       "passes": [{"name": "HdrOpaque", "ms": 5}], "cpu": [{"name": "Frame", "ms": 7}]},
                      {"host_frame_id": 76, "frame_time_ms": 7.5, "scene_gpu_ms": 9, "gpu_status": "pending"}]
            (folder / "frames.json").write_text(json.dumps(frames), encoding="utf8")
            run = {"variant": "compact+zero</script>", "path": folder.name, "coverage": {"count": 2},
                   "metrics": {"scene_gpu_ms": {"n": 1, "median_ms": 6, "p95_ms": 6}}}
            profile = {"scene": "outdoor-lighting", "view": 1, "mode": "passes", "runs": [run]}
            (record / "report.json").write_text(json.dumps(profile), encoding="utf8")

            present = root / "orbit" / "night-lighting-0"
            present.mkdir(parents=True)
            display = {"scene": "night-lighting", "view": 0, "fps": 20, "interval_ms": {"n": 2},
                       "present_ns": [10**18, 10**18 + 40000000, 10**18 + 100000000]}
            (present / "report.json").write_text(json.dumps(display), encoding="utf8")
            (root / "report.json").write_text("{}", encoding="utf8")
            with patch.object(sys, "argv", ["report", "--root", str(root), "--output", str(output)]):
                report.main()
            html = output.read_text(encoding="utf8")
            self.assertNotIn("compact+zero</script>", html)
            payload = json.loads(html.split('type="application/json">')[1].split("</script>")[0])
            case, = payload["profiles"]
            self.assertEqual(case["group"], "profile/set 1")
            item, = case["runs"]
            self.assertIn("../profile/set%201/outdoor-lighting-1/00-compact%2Bzero/", item["raw"])
            self.assertTrue(item["shot"].endswith("frame.png"))
            self.assertEqual(item["ids"], [75, 76])
            self.assertEqual(item["curves"]["scene_gpu_ms"], [6, None])
            self.assertEqual(item["curves"]["frame_ms"], [7.3, 7.5])
            self.assertEqual(item["curves"]["passes/HdrOpaque"], [5, None])
            self.assertEqual(item["metrics"]["scene_gpu_ms"]["median_ms"], 6)
            self.assertEqual(item["metrics"]["passes/HdrOpaque"]["median_ms"], 5)
            self.assertEqual(item["metrics"]["cpu/Frame"]["median_ms"], 7)
            display, = payload["displays"]
            self.assertEqual(display["gaps"], [40, 60])
            self.assertEqual(display["fps"], 20)


if __name__ == "__main__":
    unittest.main()
