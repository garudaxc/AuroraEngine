"""Offline tests for the Android profiler's measurement and pagination contracts."""
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch

with patch.object(sys, "path", [str(Path(__file__).resolve().parents[1]), *sys.path]):
    import profile_android_character as profile


class AndroidCharacterProfileTests(unittest.TestCase):
    def test_interrupted_capture_retries_the_file_not_the_render(self):
        session = Mock()
        client = profile.DeviceClient(session)
        png = b"\x89PNG\r\n\x1a\n" + b"payload" + b"\x00\x00\x00\x00IEND\xaeB\x60\x82"
        with tempfile.TemporaryDirectory() as folder:
            dest = Path(folder) / "csm.png"
            replies = iter([png[:-2], png])
            def transfer(remote, output):
                self.assertEqual(remote, "capture.png")
                output.write_bytes(next(replies))
                return output
            session.pull_file.side_effect = transfer
            session.client.rhi_export_target.return_value = {"result": {"output": "capture.png", "png_bytes": len(png)}}
            response = client.rhi_export_target("csm0", dest)["result"]
            self.assertEqual(response["pull_retries"], 1)
            self.assertEqual(dest.read_bytes(), png)
            self.assertEqual(session.pull_file.call_count, 2)
            session.client.rhi_export_target.assert_called_once()
            replies = iter([png[:-1]] * 3)
            with self.assertRaisesRegex(AssertionError, "Incomplete device PNG"):
                client._pull({"result": {"output": "capture.png"}}, dest)

    def test_quality_budgets_use_automatic_cluster_encoding(self):
        defaults = {"r.ForwardPlus.MaxLightsPerTile": 4, "r.Shadow.Directional.PcfSamples": 4,
                    "r.ForwardPlus.TileSize": 32, "r.ForwardPlus.MaxLocalLights": 128}
        for label, words in [("default", 2), ("lights8", 9), ("pcf9", 2), ("tile64", 2)]:
            values = profile.variant(label, defaults)
            self.assertEqual(values.keys(), defaults.keys())
            fp = dict(active=True, local_capacity=128, truncated_local=False, mask_words=words,
                      max_lights_per_tile=values["r.ForwardPlus.MaxLightsPerTile"])
            profile.validate_light_budget(fp, values)
            with self.assertRaises(AssertionError):
                profile.validate_light_budget(dict(fp, mask_words=11-words), values)
        self.assertEqual(defaults["r.ForwardPlus.MaxLightsPerTile"], 4)
        with self.assertRaises(KeyError):
            profile.variant("base", defaults)

    def test_capture_freezes_before_readback_and_never_steps_to_drain(self):
        c = Mock()
        c.capture_start.return_value = {"result": {"capture_id": 9}}
        pages = [dict(count=3, pending=1), dict(count=3, pending=0),
                 dict(frames=[1, 2]), dict(frames=[3])]
        c.capture_read.side_effect = [{"result": dict(p, capture_id=9)} for p in pages]
        summary, records = profile.capture_frames(c, 3, 20, "frame")
        self.assertEqual((summary["count"], records), (3, [1, 2, 3]))
        self.assertEqual([call.args[0] for call in c.step.call_args_list], [20, 3])
        self.assertEqual([x[0] for x in c.method_calls[:5]], [
            "capture_start", "step", "step", "capture_stop", "capture_read"])
        self.assertEqual(c.capture_read.call_args.kwargs["offset"], 2)

    def test_capture_rejects_stale_and_empty_pages(self):
        for bad in (dict(capture_id=7, frames=[1]), dict(capture_id=9, frames=[]),
                    dict(capture_id=9, frames=[1, 2])):
            c = Mock()
            c.capture_start.return_value = {"result": {"capture_id": 9}}
            c.capture_read.side_effect = [{"result": dict(capture_id=9, count=1, pending=0)}, {"result": bad}]
            with self.assertRaises(AssertionError):
                profile.capture_frames(c, 1, 0, "frame")
            c.capture_stop.assert_called_once_with(9)

    def test_capture_stops_after_step_exception(self):
        c = Mock()
        c.capture_start.return_value = {"result": {"capture_id": 3}}
        c.step.side_effect = RuntimeError("lost")
        with self.assertRaisesRegex(RuntimeError, "lost"):
            profile.capture_frames(c, 1, 0, "passes")
        c.capture_stop.assert_called_once_with(3)

    def test_probe_control_uses_identical_steps_and_no_extra_capture(self):
        c = Mock()
        c.capture_start.return_value = {"result": {"capture_id": 3}}
        c.capture_read.return_value = {"result": {"capture_id": 3, "gpu_valid": 25, "gpu_dropped": 0}}
        c.step.side_effect = lambda n, *a, **kw: {"result": {"frame_timings": [{"frame_time_ms": 8}] * n}}
        stats = profile.probe_check(c, 25, 12)
        self.assertEqual([row["mode"] for row in stats], ["off", "frame", "passes", "frame", "off"])
        self.assertEqual([call.args[0] for call in c.step.call_args_list], [12, 20, 5] * 5)
        self.assertEqual(c.capture_stop.call_count, 3)
        self.assertEqual(c.checkpoint_restore.call_count, 5)
        self.assertTrue(all(row["wall_ms"]["n"] == 25 for row in stats))

    def test_repeated_intervals_are_summed_per_frame_and_missing_values_excluded(self):
        row = dict(frame_time_ms=33, gpu_status="ready", scene_gpu_ms=29,
                   cpu=[], material_bindings={"solid": 4},
                   passes=[dict(name="Down", ms=.25), dict(name="Down", ms=.75)])
        other = dict(row, frame_time_ms=36, gpu_status="missing", scene_gpu_ms=None,
                     passes=[dict(name="Down", ms=.5), dict(name="Down", ms=None)])
        metrics, buckets = profile.summarize([row, other])
        self.assertEqual(metrics["scene_gpu_ms"]["n"], 1)
        self.assertEqual(metrics["passes/Down"]["median_ms"], 1)
        self.assertEqual(metrics["frame_ms"]["over_budget_fraction"], .5)
        self.assertIsNone(metrics["frame_ms"]["p99_ms"])
        self.assertEqual(buckets, {"solid": 8})
        many, _ = profile.summarize([row] * 99 + [other])
        self.assertEqual(many["frame_ms"]["p99_ms"], 33)


if __name__ == "__main__":
    unittest.main()
