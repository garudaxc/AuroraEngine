"""Offline source-frame, hotspot ranking and display attribution checks."""
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

with patch.object(sys, "path", [str(Path(__file__).resolve().parents[1]), *sys.path]):
    import android_analysis_report as report


def save(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(data), encoding="utf8")


class AndroidAnalysisReportTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.name = "outdoor-lighting-1"
        self.folder = self.root / "captures" / self.name
        self.runs = []
        self.record = dict(scene="outdoor-lighting", view=1, device_model="phone <A & B>", mode="passes",
                           passed=True, errors={"count": 0}, runs=self.runs)

    def add(self, times, phase="baseline", variant="default"):
        subdir = self.folder / f"{len(self.runs):02d}-{variant}"
        n = len(times)
        run = dict(variant=variant, path=subdir.name, phase=phase, settings={},
                   image_diff=dict(pixel_count=100, changed_pixels=0, max_channel_delta=0, above_4=0, mae=0),
                   coverage=dict(count=n, requested=n, gpu_valid=n, frames_with_passes=n))
        self.runs.append(run)
        rows = [dict(kind="step", host_frame_id=100 + i, profiler_frame_index=i, gpu_status="ready",
                     frame_time_ms=t + 10, scene_gpu_ms=t, material_bindings={"compact": 3},
                     passes=[dict(name="HdrOpaque", ms=t / 2), dict(name="HdrOpaque", ms=t / 4),
                             dict(name="Other", ms=1)],
                     cpu=[dict(name="Vk.WaitFence", ms=60 - t), dict(name="App", ms=i)])
                for i, t in enumerate(times)]
        save(subdir / "frames.json", rows)
        (subdir / "frame.png").touch()
        return run

    def analyze(self):
        save(self.folder / "report.json", self.record)
        return report.build_report(self.root)["cases"][0]

    def test_same_source_tail_repeated_pass_sums_and_hypotheses(self):
        self.add(list(range(10, 30)))
        self.add([10] * 20)
        result = self.analyze()
        base = result["baseline"]
        self.assertEqual(base["slow_ids"], [[0, 119], [0, 118]])
        self.assertEqual(base["slow"]["cpu/Vk.WaitFence"]["p50"], 31.5)
        self.assertEqual(base["passes"][0]["calls_total"], 80)
        self.assertAlmostEqual(base["passes"][0]["relative_pct"], 75)
        self.assertAlmostEqual(base["passes"][0]["p95"], 27 * .75)
        self.assertEqual(base["metrics"]["scene_gpu_ms"]["p50"], 10)
        self.assertEqual(result["noise"]["scene_gpu_ms"]["p50"], 9.5)
        self.assertEqual(result["windows"][0]["bindings"], {"compact": 3})
        text = "".join(result["hypotheses"])
        self.assertIn("HdrOpaque", text)
        self.assertIn("Vk.WaitFence", text)
        html = (self.root / "index.html").read_text(encoding="utf8")
        self.assertIn("phone &lt;A &amp; B&gt;", html)
        self.assertIn("captures/outdoor-lighting-1/00-default/frame.png", html)
        self.assertNotIn(str(self.root), html)
        data = json.loads((self.root / "analysis.json").read_text(encoding="utf8"))
        self.assertFalse(data["cases"][1]["valid"])

    def test_bad_frames_and_failed_runs_retain_evidence_without_hypotheses(self):
        self.add([20, 20])
        self.add([21, 21])
        self.add([22, 22])
        path = self.folder / self.runs[1]["path"] / "frames.json"
        rows = json.loads(path.read_text(encoding="utf8"))
        rows[0]["passes"][0]["ms"] = None
        save(path, rows)
        self.runs[0]["coverage"]["gpu_dropped"] = 1
        self.runs[2]["path"] = "../unrelated"
        case = self.analyze()
        self.assertFalse(case["valid"])
        self.assertEqual(case["hypotheses"], [])
        self.assertEqual(case["windows"][1]["metrics"], {})
        self.assertTrue(case["windows"][1]["raw"])
        self.assertFalse(case["windows"][2]["valid"])
        self.runs.clear()
        self.add([12])
        self.record["passed"] = False
        self.assertFalse(self.analyze()["valid"])

    def test_external_sources_are_optional_and_distinct(self):
        self.add([20], phase="legacy")
        out = self.root / "present" / self.name
        data = dict(fps=15, interval_ms=dict(n=2, median_ms=66, p95_ms=67),
                    above_34ms=2, errors={"count": 0}, validation_errors=0)
        save(out / "default" / "fixed" / "report.json", data)
        save(out / "default" / "orbit" / "report.json", dict(data, validation_errors=1))
        save(self.root / "hardware" / self.name / "summary.json",
             dict(status="partial", gpu_frequency_mhz=dict(count=15, p50=800), warnings=["no trace"]))
        case = self.analyze()
        self.assertTrue(case["valid"])
        self.assertEqual(case["present"][0]["fps"], 15)
        self.assertFalse(case["present"][1]["valid"])
        self.assertEqual(case["hardware"]["status"], "partial")

    def test_single_scene_failure_and_hardware_mismatch(self):
        self.add([20])
        self.add([21])
        save(self.root / "suite.json", dict(options=dict(scenario="outdoor-lighting"),
                                            passed=False, error="lost <connection>"))
        save(self.root / "hardware" / self.name / "summary.json", dict(status="ok", device_model="other"))
        result = self.analyze()
        self.assertEqual(result["hardware"]["status"], "invalid")
        page = (self.root / "index.html").read_text(encoding="utf8")
        self.assertNotIn("夜景 · 机位 2", page)
        self.assertIn("lost &lt;connection&gt;", page)

    def test_cluster_reuse_and_strict_present_budget_and_hardware_table(self):
        self.add([20, 21])
        path = self.folder / self.runs[0]["path"] / "frames.json"
        rows = json.loads(path.read_text(encoding="utf8"))
        for f in rows:
            f["clusters"] = dict(reused=True)
        save(path, rows)
        stamps = [10, 33333343, 66666677]
        save(self.root / "present" / self.name / "default/fixed/report.json",
             dict(fps=30, interval_ms=dict(n=2, median_ms=33.33, p95_ms=33.34), present_ns=stamps,
                  above_34ms=0, errors={"count": 0}, validation_errors=0))
        stats = dict(count=2, min=.001, p50=.002, p95=.003, max=.003, mean=.002)
        save(self.root / "hardware" / self.name / "summary.json",
             dict(status="ok", gpu_sources=["perfetto.counters", "perfetto.renderstages"],
                  gpu_render_stage_ms={"Binning": stats}, gpu_render_stages={"Binning": 2},
                  gpu_counters={f"Metric<{i}>": stats for i in range(15)}))
        case = self.analyze()
        self.assertEqual(case["windows"][0]["cluster_reuse_pct"], 100)
        self.assertEqual(case["present"][0]["over_budget_fraction"], .5)
        page = (self.root / "index.html").read_text(encoding="utf8")
        for label in ("perfetto.counters", "Binning", "0.0020", "展开全部 15 项", "Metric&lt;14&gt;", "50.0%"):
            self.assertIn(label, page)


if __name__ == "__main__":
    unittest.main()
