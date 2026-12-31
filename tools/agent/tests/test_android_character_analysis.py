"""Offline tests for baseline hotspot capture, RGB checks and device state recovery."""
from pathlib import Path
import sys
import unittest
from unittest.mock import Mock, patch

with patch.object(sys, "path", [str(Path(__file__).resolve().parents[1]), *sys.path]):
    import analyze_android_character as analysis


class BaselinePlanTests(unittest.TestCase):
    def test_baseline_windows_rank_passes_only_and_average_buckets(self):
        plan = analysis.BaselinePlan(baseline_windows=2)
        report = {"runs": []}
        steps = []
        for idx, (name, overrides) in enumerate(plan.windows(report)):
            steps.append((name, overrides, plan.phase))
            metrics = {"passes/" + k: dict(median_ms=v) for k, v in
                       (("HdrOpaque", 10 + idx * 2), ("Bloom", 5), ("Sky", 3))}
            metrics["cpu/Submit"] = dict(median_ms=100)
            report["runs"].append(dict(
                metrics=metrics,
                coverage={"count": 10},
                material_bindings={"compact": 20, "compact-solid": 10 if idx == 0 else 20},
            ))
        self.assertEqual(steps, [("default", {}, "baseline"), ("default", {}, "baseline")])
        hotspots = report["hotspots"]
        self.assertEqual(hotspots["top_passes"], ["HdrOpaque", "Bloom", "Sky"])
        self.assertAlmostEqual(hotspots["top_pass_ms"]["HdrOpaque"], 11.0)
        self.assertEqual(hotspots["material_buckets"], {"compact": 2.0, "compact-solid": 1.5})

    def test_pixels_are_counted_once_and_threshold_is_strict(self):
        a, b = (2, 1, bytes(6)), (2, 1, bytes([4, 3, 2, 0, 0, 9]))
        self.assertEqual(analysis.image_diff(a, b), dict(pixel_count=2, changed_pixels=2,
                         above_4=1, max_channel_delta=9, mae=3))
        with self.assertRaises(ValueError):
            analysis.image_diff(a, (1, 2, b[2]))

    def test_reject_dropped_data_and_non_ready_gpu_frames(self):
        plan = analysis.BaselinePlan()
        shot = (1, 1, bytes(3))
        row = dict(gpu_status="ready", gpu_dropped=0, material_dropped=0, cpu_dropped=0,
                   draw_calls=1, indirect_draws=0, triangles=1, compute_dispatches=2)
        run = dict(variant="default", settings={}, identical=True)
        plan.record(run, [row], shot, shot)
        self.assertEqual(run["phase"], "baseline")
        self.assertEqual(run["frame_counts"]["compute_dispatches"], 2)
        for change in (dict(gpu_status="pending"), dict(gpu_dropped=1),
                       dict(cpu_dropped=1), dict(material_dropped=1)):
            with self.assertRaises(AssertionError):
                plan.record(dict(run), [{**row, **change}], shot, shot)

    def test_apk_hash_mismatch_rejected(self):
        plan = analysis.BaselinePlan(apk_hash="abc")
        with self.assertRaisesRegex(AssertionError, "Installed APK differs"):
            plan.prepare(Mock(), {}, {"apk_sha256": "def"})

    def test_camera_drift_rejected(self):
        client = Mock()
        client.request.return_value = dict(result=dict(id="night-lighting", view=2))
        client.camera_frustum.return_value = dict(result=dict(view_projection=[1] * 16))
        report = dict(scene="night-lighting", view=2, runs=[{}], view_projection=[0] * 16)
        with self.assertRaisesRegex(AssertionError, "Camera changed"):
            analysis.BaselinePlan().check_view(client, None, report, {})


class AndroidLayerTests(unittest.TestCase):
    def setUp(self):
        self.before = dict(enable_gpu_debug_layers="0", gpu_debug_app="another.app",
                           gpu_debug_layers="another_layer")
        self.state = self.before.copy()
        self.fail_at = None
        self.session = Mock()
        self.session._run_adb.side_effect = self.shell

    def shell(self, command, tool, *args):
        self.assertEqual(command, "shell")
        if tool == "getprop":
            return Mock(stdout="vendor.layer")
        self.assertEqual(tool, "settings")
        op, scope, key, *values = args
        self.assertEqual(scope, "global")
        if op == "put":
            self.state[key] = values[0]
            if key == self.fail_at:
                self.fail_at = None
                raise RuntimeError("write interrupted")
        elif op == "delete":
            self.state.pop(key, None)
        else:
            self.assertEqual(op, "get")
        return Mock(stdout=self.state.get(key, "null"))

    def test_restore_on_trace_exception_and_partial_configuration(self):
        with self.assertRaisesRegex(RuntimeError, "trace error"):
            with analysis.render_stage_layer(self.session, True) as info:
                self.assertEqual(self.state["gpu_debug_app"], analysis.PACKAGE)
                self.assertEqual(self.state["enable_gpu_debug_layers"], "1")
                raise RuntimeError("trace error")
        self.assertTrue(info["restored"])
        self.assertEqual(self.state, self.before)
        self.fail_at = "gpu_debug_layers"
        with self.assertRaisesRegex(RuntimeError, "write interrupted"):
            with analysis.render_stage_layer(self.session, True):
                self.fail("Partial setup cannot enter capture")
        self.assertEqual(self.state, self.before)

    def test_leave_active_session_and_disabled_option_intact(self):
        with analysis.render_stage_layer(self.session, False) as info:
            self.assertFalse(info["enabled"])
        self.session._run_adb.assert_not_called()
        self.state["enable_gpu_debug_layers"] = "1"
        with analysis.render_stage_layer(self.session, True) as info:
            self.assertFalse(info["enabled"])
        self.assertEqual(self.state, dict(self.before, enable_gpu_debug_layers="1"))


if __name__ == "__main__":
    unittest.main()
