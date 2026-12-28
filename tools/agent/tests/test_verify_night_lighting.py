"""Offline checks for the night demo's PNG reader and contribution assertions."""
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch
import zlib

with patch.object(sys, "path", [str(Path(__file__).resolve().parents[1]), *sys.path]):
    import verify_night_lighting as night


def png(width, filters, color=6):
    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))

    header = struct.pack(">IIBBBBB", width, len(filters), 8, color, 0, 0, 0)
    stride = width * (4 if color == 6 else 3)
    raw = b"".join(bytes([f]) + bytes((x * 37 + y * 13) % 256 for x in range(stride))
                   for y, f in enumerate(filters))
    payload = zlib.compress(raw)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", payload[:7])
            + chunk(b"IDAT", payload[7:]) + chunk(b"IEND", b""))


class NightLightingTests(unittest.TestCase):
    def test_scanline_bands_match_full_sdk_decode(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "capture.png"
            for color, filters in ((6, [2, 2, 3, 1, 2, 3, 3, 0, 3]), (6, [1, 4, 3]), (2, [0, 2, 1, 4, 3])):
                path.write_bytes(png(13, filters, color))
                w, h, rgb = night.decode_png_rgb(path)
                for start in range(h):
                    for end in range(start + 1, h + 1):
                        self.assertEqual(night.decode_png_rgb(path, rows=(start, end)),
                                         (w, h, rgb[start * w * 3:end * w * 3]))

    def test_rgba_up_predictor_keeps_the_previous_alpha_bytes(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "up.png"
            path.write_bytes(png(2, [0, 2]))
            first = bytes([0, 37, 74, 148, 185, 222])
            second = bytes([13, 87, 161, 53, 127, 201])
            self.assertEqual(night.decode_png_rgb(path), (2, 2, first + second))
            self.assertEqual(night._rgb_band(path, 2, 2, 1, 2), second)
            with self.assertRaisesRegex(AssertionError, "dimensions"):
                night._rgb_band(path, 3, 2, 0, 1)
            for rows in ((-1, 1), (0, 0), (2, 1), (0, 3), (1,), (False, 1), (0, 1.0)):
                with self.assertRaises(ValueError):
                    night.decode_png_rgb(path, rows=rows)
            with self.assertRaises(TypeError):
                night.decode_png_rgb(path, (0, 1))

    def test_signed_local_signal_excludes_global_dimming_and_isolated_pixels(self):
        reference = bytes([75, 75, 75] * 100)
        offsets = range(0, len(reference), 3)

        def detected(off, control=0.0):
            row = night._delta(reference, off, offsets)
            return night._contributes(dict(row, control_mean_rgb=control, color=[0, 0.4, 1]))

        self.assertTrue(detected(bytes([75, 75, 45] * 100)))
        self.assertFalse(detected(bytes([75, 75, 105] * 100)))
        self.assertFalse(detected(bytes([55, 55, 55] * 100)))  # No blue tint.
        self.assertFalse(detected(bytes([45, 75, 75] * 100)))  # Swapped R/B.
        self.assertFalse(detected(bytes([75, 75, 45] * 100), control=10.0))
        self.assertFalse(detected(bytes([75, 75, 0] * 9 + [75, 75, 75] * 91)))

    def test_sweep_restores_every_lamp_and_detects_one_missing_contribution(self):
        # One synthetic sample per light here. Only the real scene suite tests GPU pixels.
        enabled = dict.fromkeys(night.LIGHTS, True)
        reference = bytes([60] * 3 * len(enabled))
        rings = [([i % 16, i // 16], [3*i]) for i in range(len(enabled))]
        test = self

        class Client:
            revision = 0

            def scene_batch(self, ops, expected_revision, **kwargs):
                test.assertEqual(expected_revision, self.revision)
                self.revision += 1
                for op in ops:
                    enabled[op["node"]] = op["components"]["Light"]["enabled"]

            def screenshot(self, path, include_ui):
                test.assertFalse(include_ui)
                test.assertEqual(sum(enabled.values()), 127)
                pixels = bytearray(reference)
                for i, on in enumerate(enabled.values()):
                    if not on and i != 127:
                        pixels[3*i] = 0
                path.write_bytes(pixels)

            def render_lights(self, nodes, detail):
                lights = [dict(path=path, selected=enabled[path],
                               reason="selected" if enabled[path] else "disabled") for path in nodes]
                return dict(revision=self.revision, result=dict(stale=False, render_serial=self.revision,
                            lights=lights, forward_plus=dict(local_count=sum(enabled.values()))))

        def band(path, width, height, first, end):
            return path.read_bytes()[3 * width * first:3 * width * end]

        with tempfile.TemporaryDirectory() as folder, patch.object(night, "_rgb_band", band):
            out, report = Path(folder), {}
            with self.assertRaisesRegex(AssertionError, "NightLight127"):
                night._sweep(Client(), out, report, (16, 8, reference), rings, 0, [[1, 0, 0]] * 16)
            self.assertTrue(all(enabled.values()))
            self.assertEqual(report["contributing_lights"], 127)
            self.assertEqual(len(report["per_light"]), 128)
            self.assertEqual(set(report["weakest"]), {"spot", "point"})
            self.assertTrue((out / "failed-127-off.png").is_file())
