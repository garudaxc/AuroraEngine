"""Offline ParticleEffect tests. Exercise real transport envelopes and real PNGs without a GPU."""

import contextlib
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

AGENT = Path(__file__).resolve().parents[1]
with patch.object(sys, "path", [str(AGENT), *sys.path]):
    import aurora_cli as cli
    from aurora_client import AuroraAgentClient, AuroraAgentError, decode_png_rgb, scene_operations
    from vfx_tools import _write


DEFINITION = {"version": 1, "layers": [{"id": "ring", "emit": {"burst": 1}}]}


class PreviewClient(AuroraAgentClient):
    def __init__(self):
        super().__init__("offline")
        self.mode = "realtime"
        self.state = dict(enabled=True, tick=19, paused=False, seed=5, effect="impact", solo="", mute="smoke")
        self.requests = []
        self.fail = ""

    def _send_raw(self, raw_request, timeout_s):
        request = json.loads(raw_request)
        self.requests.append(request)
        command, params = request["command"], request["params"]
        if command == self.fail:
            return b'{"ok":false,"error":{"code":"capture_failed","message":"simulated failure"}}'
        if command == "agent.status":
            result = {"simulation": {"mode": self.mode}, "latest_log_seq": 50}
        elif command in ("sim.pause", "sim.resume"):
            self.mode = "paused" if command == "sim.pause" else "realtime"
            result = {}
        elif command == "scene.get_node":
            result = {"id": 17, "components": {"ParticleEffect": self.state}}
        elif command == "scene.invoke":
            args = params["args"]
            if params["action"] == "seek":
                self.state.update(tick=args["tick"], paused=args.get("paused", True))
            elif params["action"] == "isolate":
                self.state.update(solo=args.get("solo", ""), mute=args.get("mute", ""))
            else:
                raise AssertionError(request)
            result = {}
        elif command == "capture.screenshot":
            rgb = bytes((255 if not self.state["mute"] else 0, 0 if self.state["solo"] else 100, 0))
            _write(Path(params["output"]), (2, 2, rgb * 4))
            result = {"output": params["output"]}
        elif command == "render.stats":
            layers = [dict(node_id=17, tick=self.state["tick"], id="ring"), dict(node_id=18, tick=0)]
            result = dict(stale=False, render_serial=len(self.requests), vfx={"layers": layers})
        elif command == "camera.frustum":
            result = dict(viewport=[0, 0, 2, 2], view_projection=[0]*16)
        elif command == "logs.query":
            result = {"count": 0}
        elif command in ("vfx.schema", "vfx.validate", "render.refresh"):
            result = {}
        else:
            raise AssertionError(request)
        return json.dumps({"ok": True, "result": result, "revision": 1}).encode()


class VfxTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.out = Path(temp.name)
        self.client = PreviewClient()

    def run_cli(self, *args):
        with patch.object(sys, "argv", ["aurora_cli", "vfx", *map(str, args)]), \
                contextlib.redirect_stdout(io.StringIO()) as out:
            self.assertEqual(cli.main(), 0)
            return json.loads(out.getvalue())

    def test_schema_definition_and_relative_file(self):
        definition = self.out / "effect.json"
        definition.write_text(json.dumps(DEFINITION), encoding="utf-8-sig")
        with patch.object(cli.agent_sessions, "connect", return_value=self.client):
            self.run_cli("schema", "--session", "fx", "--detail", "full")
            self.run_cli("schema", "--session", "fx", "--module", "render")
            self.run_cli("validate", "--session", "fx", "--file", definition)
        self.assertEqual(self.client.requests, [
            {"command": "vfx.schema", "params": {}, "detail": "full"},
            {"command": "vfx.schema", "params": {"module": "render"}, "detail": "summary"},
            {"command": "vfx.validate", "params": {"definition": DEFINITION}, "detail": "summary"}])
        define = dict(op="define_effect", name="impact", definition=DEFINITION)
        self.assertEqual(scene_operations({"effects": {"impact": DEFINITION}}), [define])
        create = dict(op="create_node", name="Impact", components={"ParticleEffect": {"effect": "impact"}})
        ops = scene_operations({"effects": {"impact": definition.name}, "ops": [create]}, base_dir=self.out)
        self.assertEqual(ops, [define, create])
        for invalid in (42, [], "missing.json"):
            with self.assertRaises(ValueError):
                scene_operations({"effects": {"impact": invalid}}, base_dir=self.out)

    def test_preview_restores_state_and_computes_muted_delta(self):
        before = self.client.state.copy()
        with patch.object(cli.agent_sessions, "connect", return_value=self.client):
            result = self.run_cli("preview", "--session", "fx", "--node", "/Impact", "--ticks", 0, 12,
                                  "--layer", "ring", "--out-dir", self.out)["result"]
        self.assertEqual(self.client.mode, "realtime")
        self.assertEqual(self.client.state, before)
        self.assertEqual(result["rows"], ["composite", "solo", "muted", "difference"])
        self.assertEqual([f["tick"] for f in result["frames"]], [0, 12])
        frame = result["frames"][1]
        self.assertEqual(decode_png_rgb(frame["difference"]), (2, 2, bytes((255, 0, 0)) * 4))
        self.assertEqual(frame["contribution"]["bounds_xywh"], [0, 0, 2, 2])
        self.assertEqual(len(frame["solo"]["layers"]), 1)
        self.assertEqual(json.loads(Path(result["manifest"]).read_text(encoding="utf-8")), result)
        self.assertGreater(decode_png_rgb(result["timeline"])[0], 2)

    def test_preview_failure_restores_playback_and_prior_isolation(self):
        for mode in ("paused", "realtime"):
            self.client.mode = mode
            self.client.fail = "capture.screenshot"
            before = self.client.state.copy()
            with self.assertRaisesRegex(AuroraAgentError, "capture_failed"):
                self.client.vfx_preview("/Impact", [7], self.out)
            self.assertEqual(self.client.state, before)
            self.assertEqual(self.client.mode, mode)

    def test_comparison_registers_crops_and_detects_darkening(self):
        plate, ref, actual = [self.out / (name + ".png") for name in ("plate", "ref", "actual")]
        white, grey = b"\xff"*3, b"\x80"*3
        _write(plate, (3, 1, white * 3))
        _write(ref, (3, 1, white + grey + white))
        _write(actual, (3, 1, grey + white * 2))
        result = self.run_cli("compare", "--reference", plate, ref, "--actual", plate, actual, "--ticks", 0, 9,
                              "--reference-crop", 1, 0, 2, 1, "--actual-crop", 0, 0, 2, 1, "--out-dir", self.out,
                              "--reference-background", plate, "--actual-background", plate)["result"]
        self.assertEqual(result["actual"]["peak_tick"], 9)
        frame = result["frames"][1]
        self.assertEqual(frame["reference"]["centroid"], [0, 0])
        self.assertEqual(frame["actual"]["darker_pixels"], 1)
        self.assertEqual(frame["difference"]["mae"], 0)
        self.assertIsNone(frame["difference"]["bounds_xywh"])
        with self.assertRaises(ValueError):
            self.client.vfx_compare(ref, actual, self.out, actual_crop=(0, 0, 2, 1))
        with self.assertRaises(ValueError):
            self.client.vfx_compare([ref, ref], actual, self.out)

    def test_invalid_sampling_never_targets_runtime(self):
        for ticks in ([], [-1], [3.0], [True], [1, 1], [3, 2], [2**32]):
            with self.assertRaises(ValueError):
                self.client.vfx_preview("/Impact", ticks, self.out)
        self.assertFalse(self.client.requests)


if __name__ == "__main__":
    unittest.main()
