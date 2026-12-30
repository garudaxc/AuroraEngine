"""CPU tests for the PC/Android paired-frame acceptance scripts."""
import os
import sys
import tempfile
import unittest
from contextlib import nullcontext
from pathlib import Path
from unittest.mock import patch

with patch.object(sys, "path", [str(Path(__file__).resolve().parents[1]), *sys.path]):
    import compare_mobile_preview as pairs
    import verify_mobile_preview as preview


class MobilePreviewVerificationTests(unittest.TestCase):
    def test_full_suite_and_single_case(self):
        with tempfile.TemporaryDirectory() as directory, patch.object(preview, "verify_case") as run:
            report = preview.run_mobile_preview_suite(Path(__file__), Path(directory))
            self.assertEqual(13, run.call_count)
            self.assertNotIn("vfx", report["cases"])
            self.assertTrue(set(pairs.REPRESENTATIVE).issubset(report["cases"]))
            report = preview.run_mobile_preview_suite(Path(__file__), Path(directory), "baseline")
            self.assertEqual(["baseline"], list(report["cases"]))

    def test_equal_value_from_override_does_not_count_as_config(self):
        key = "r.ForwardPlus.TileSize"
        settings = {key: {"value": 32}}
        profile = dict(profile="mobile", renderer="vulkan", config="mobile.cfg", surface_mode="archive",
                       mobile_reflections=True, ray_tracing=False, configured={key: 32}, applied=1,
                       skipped=0, verified_files=1, content_id="package", asset_id="data",
                       shader_id="shader", shader_source_id="src")
        preview.check_profile(profile, settings, pc=True)
        profile["overrides"] = profile.pop("configured")
        profile["configured"] = {}
        with self.assertRaises(AssertionError):
            preview.check_profile(profile, settings, pc=True)

    def test_validation_stderr_and_environment_restoration(self):
        with tempfile.TemporaryDirectory() as directory, patch.object(preview, "AuroraSession") as launch, \
                patch.object(preview, "check_startup"), patch.dict(os.environ, GA_TEST_VK_VALIDATION="before"):
            session = launch.return_value
            session.start.return_value.logs.return_value = {"result": {"count": 0}}
            session.exit_code = session.stop.return_value = 0
            session.read_output.return_value = ("", "Validation Error")
            with self.assertRaisesRegex(AssertionError, "Vulkan validation error"):
                with preview.pc_session(Path(__file__), "baseline", Path(directory), {}, preview.PREVIEW_SIZE):
                    self.assertEqual("1", os.environ["GA_TEST_VK_VALIDATION"])
            session.stop.assert_called_once()
            self.assertEqual("before", os.environ["GA_TEST_VK_VALIDATION"])

    @staticmethod
    def frame():
        return dict(stale=False, procedural_surfaces={},
                    pipeline=dict(render_profile="mobile", mobile_reflections=True, rt_shadow=False,
                                  rtao=False, supported=dict(ray_tracing=False), viewport=[0, 0, 2280, 1080]))

    def test_archive_required_without_compute_or_cache_fallback(self):
        stats = self.frame()
        surfaces = stats["procedural_surfaces"] = dict(library_enabled=True, cache_enabled=False,
                                                       prebaked_hits=2, uploaded_bytes=512,
                                                       total_dispatches=0, archive_misses=0, disk_hits=0)
        preview.check_frame(stats, "station", preview.PREVIEW_SIZE)
        for key, value in (("prebaked_hits", 0), ("total_dispatches", 1), ("archive_misses", 1), ("disk_hits", 1)):
            with self.subTest(key=key), patch.dict(surfaces, {key: value}), self.assertRaises(AssertionError):
                preview.check_frame(stats, "station", preview.PREVIEW_SIZE)

    def test_active_cluster_path_not_just_config(self):
        stats = self.frame()
        fp = stats["pipeline"]["forward_plus"] = dict(active=True, max_lights_per_tile=4, mask_words=2,
                                                      local_capacity=128, local_count=128,
                                                      truncated_local=False, pretransformed=True, reused=True)
        preview.check_frame(stats, "night-lighting", preview.PREVIEW_SIZE)
        for key in ("reused", "pretransformed"):
            with self.subTest(key=key), patch.dict(fp, {key: False}), self.assertRaises(AssertionError):
                preview.check_frame(stats, "night-lighting", preview.PREVIEW_SIZE)

    def test_phone_dimensions_determine_pc_launch(self):
        order = []

        def android(serial, name, out, report):
            order.append("android")
            report["host"] = dict(width=2448, height=1080)

        def pc(executable, name, out, report, size):
            order.append(size)
            return nullcontext()

        with tempfile.TemporaryDirectory() as directory, patch.object(pairs, "capture_android", android), \
                patch.object(pairs, "pc_session", pc), patch.object(pairs, "capture"), \
                patch.object(pairs, "compare_frames"):
            pairs.run_mobile_comparison(Path(__file__), "device", Path(directory), "baseline")
        self.assertEqual(["android", (2448, 1080)], order)

    def test_report_pixel_differences_but_reject_camera_drift(self):
        def result():
            stats = dict(draw_calls=1, triangles=5, instanced_instances=3, texture_count=2, texture_vram_bytes=20,
                         pipeline=dict(lighting_path="legacy_four", hdr=True, fxaa=True, rt_shadow=False,
                                       rtao=False, shadow_map=True, gpu_culling=True, hi_z=True))
            return dict(host=dict(width=2, height=1), demo=dict(view=1), stats=stats,
                        camera=dict(viewport=[0, 0, 2, 1], view_projection=[0.0] * 16))

        android, pc, report = result(), result(), {}
        pc["stats"]["draw_calls"] = 3
        with patch.object(pairs, "compare_png", return_value=dict(width=2, height=1, mae=6.5)):
            pairs.compare_frames(android, pc, Path("."), report)
            self.assertEqual(6.5, report["pixels"]["mae"])
            self.assertEqual(2, report["pc_minus_android"]["draw_calls"])
            pc["stats"]["pipeline"]["hdr"] = False
            with self.assertRaisesRegex(AssertionError, "Pipeline mismatch"):
                pairs.compare_frames(android, pc, Path("."), report)
            pc["stats"]["pipeline"]["hdr"] = True
            pc["camera"]["view_projection"][2] = .1
            with self.assertRaisesRegex(AssertionError, "Camera mismatch"):
                pairs.compare_frames(android, pc, Path("."), report)


if __name__ == "__main__":
    unittest.main()
