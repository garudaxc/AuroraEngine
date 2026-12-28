"""Host-only checks for the CharacterSample Android benchmark protocols."""
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

with patch.object(sys, "path", [str(Path(__file__).resolve().parents[1]), *sys.path]):
    from benchmark_android_character import variants
    from benchmark_android_present import present_times, measure


class AndroidCharacterBenchmarks(unittest.TestCase):
    def test_present_times_use_second_column_and_skip_pending(self):
        raw = """16666666
0   1100 1000
850 1000 950
900 1100 1010
123 9223372036854775807 1123
0   0  0
old layer"""
        self.assertEqual(present_times(raw), [1000, 1100])

    def test_surface_window_overlap(self):
        class Session:
            def _run_adb(self, shell, query):
                self.query = query
                result = query.endswith("--list")
                return type("Result", (), dict(stdout="SurfaceView - com.gaengine.character#0"
                                               if result else next(rows)))

        class Client:
            def status(self):
                return {"result": {"simulation": {"mode": "realtime", "frame_index": next(frames)}}}

        start = "0 10000000 0"
        a = start + "\n0 30000000 0\n0 50000000 0"
        b = "0 50000000 0\n0 70000000 0\n0 90000000 0"
        rows, frames = iter([start, start, a, b]), iter([11, 15])
        with patch("benchmark_android_present.time.sleep"), patch(
                "benchmark_android_present.time.monotonic", side_effect=[0, 0, 0, .04, .04, .08, .08]):
            result = measure(Session(), Client(), .08)
        self.assertEqual(result["fps"], 50)
        self.assertEqual(result["engine_fps"], 50)
        self.assertEqual(result["interval_ms"], {"n": 3, "median_ms": 20, "p95_ms": 20})
        self.assertEqual(result["above_34ms"], 0)

    def test_mobile_variants_change_only_the_named_optimizations(self):
        flags = ["r.Mobile.SolidPass", "r.ForwardPlus.CompactIndices", "r.ForwardPlus.ReuseMasks"]
        settings = {name: dict(value=True, default=True) for name in flags}
        settings["r.ForwardPlus.MaxLightsPerTile"] = dict(value=4, default=0)
        settings["r.ForwardPlus.MaxLocalLights"] = dict(value=128, default=0)
        runs = dict(variants(settings, True))
        self.assertEqual([sum(not values[f] for f in flags) for values in runs.values()], [0, 1, 1, 1, 3, 0])
        self.assertEqual(runs["mobile"], runs["repeat"])
        for values in runs.values():
            self.assertEqual(values["r.ForwardPlus.MaxLightsPerTile"], 4)
            self.assertEqual(values["r.ForwardPlus.MaxLocalLights"], 128)
        original = dict(variants(settings, False))
        self.assertEqual(original["desktop"]["r.ForwardPlus.MaxLocalLights"], 0)
        self.assertEqual(original["mobile"], runs["repeat"])


if __name__ == "__main__":
    unittest.main()
