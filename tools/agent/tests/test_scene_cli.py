"""Offline CLI/SDK tests. Only the raw Agent transport is simulated."""

from __future__ import annotations

import io
import json
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import Mock, patch

AGENT_DIR = Path(__file__).resolve().parents[1]
with patch.object(sys, "path", [str(AGENT_DIR), *sys.path]):
    import aurora_cli as cli
    from aurora_client import AuroraAgentClient, AuroraAgentError


OPS = [{"op": "spawn_primitive", "name": "灯", "primitive": "box"}]


class PreviewClient(AuroraAgentClient):
    def __init__(self, mode="realtime"):
        super().__init__("offline")
        self.requests = []
        self.mode = mode
        self.revision = 7
        self.frame = 11
        self.failures = {}
        self.errors = []
        self.truncated = False
        self.concurrent_edit = False

    @property
    def commands(self):
        return [r["command"] for r in self.requests]

    def _send_raw(self, raw_request, timeout_s):
        request = json.loads(raw_request)
        self.requests.append(request)
        cmd, params = request["command"], request["params"]
        if cmd in self.failures:
            return json.dumps({"ok": False, "error": {"code": self.failures[cmd], "message": cmd}}).encode()
        if cmd == "agent.status":
            result = {"simulation": {"mode": self.mode}, "latest_log_seq": 23}
        elif cmd == "scene.batch":
            self.revision += 1
            result = {"applied_count": len(params["ops"]), "revision": 999}
        elif cmd == "sim.step":
            self.mode = "paused"
            self.frame += params["frames"]
            result = {"stepped_frames": params["frames"]}
        elif cmd == "sim.resume":
            self.mode = "realtime"
            result = {}
        elif cmd == "capture.screenshot":
            if self.concurrent_edit:
                self.revision += 1
            result = {"output": params["output"], "stats": {"non_black_ratio": 1}}
        elif cmd == "logs.query":
            result = {"count": len(self.errors), "entries": self.errors}
        elif cmd == "scene.query":
            result = {"count": 0, "nodes": []}
        else:
            raise AssertionError(f"Unexpected command {cmd}")
        return json.dumps({"ok": True, "result": result, "revision": self.revision, "frame": self.frame,
                           "truncated": cmd == "logs.query" and self.truncated}).encode()


class ScenePreviewTests(unittest.TestCase):
    def test_real_time_restored_after_capture_and_new_errors_only(self):
        client = PreviewClient()
        reply = client.scene_batch_preview(OPS, capture="shot.png", include_ui=True,
                                           settle_frames=2, check_errors=True, expected_revision=7)
        self.assertTrue(reply["ok"])
        self.assertEqual(client.mode, "realtime")
        self.assertEqual(client.commands, ["agent.status", "scene.batch", "sim.step", "capture.screenshot",
                                           "sim.resume", "logs.query"])
        self.assertEqual(client.requests[1]["expected_revision"], 7)
        self.assertEqual(client.requests[1]["params"], {"ops": OPS, "compact": True})
        self.assertTrue(client.requests[3]["params"]["include_ui"])
        self.assertEqual(client.requests[-1]["params"], {"since_seq": 23, "min_severity": "error"})
        self.assertEqual(reply["revision"], 8)
        result = reply["result"]
        self.assertTrue(result["committed"])
        self.assertEqual(result["capture"]["frame"], 13)
        self.assertEqual(result["errors"], 0)
        self.assertEqual(result["stepped_frames"], 2)
        self.assertEqual(set(result["timing_ms"]), {"edit", "settle", "capture", "resume", "logs"})

    def test_paused_stays_paused_and_zero_settle_skips_simulation(self):
        client = PreviewClient("paused")
        client.scene_batch_preview(OPS, settle_frames=1)
        self.assertEqual(client.commands, ["agent.status", "scene.batch", "sim.step"])
        self.assertEqual(client.mode, "paused")
        client = PreviewClient()
        client.scene_batch_preview(OPS, capture="shot.png")
        self.assertEqual(client.commands, ["scene.batch", "capture.screenshot"])

    def test_rejection_skips_preview(self):
        client = PreviewClient()
        client.failures["scene.batch"] = "stale_revision"
        reply = client.scene_batch_preview(OPS, capture="shot.png", expected_revision=6, settle_frames=1)
        self.assertFalse(reply["ok"])
        self.assertEqual(reply["error"]["code"], "stale_revision")
        self.assertEqual(client.commands, ["agent.status", "scene.batch"])
        self.assertEqual(client.requests[-1]["expected_revision"], 6)

    def test_after_commit_failure_does_not_repeat_edit(self):
        for cmd, stage in [("sim.step", "settle"), ("capture.screenshot", "capture"),
                           ("sim.resume", "resume"), ("logs.query", "logs")]:
            with self.subTest(command=cmd):
                client = PreviewClient()
                client.failures[cmd] = "unavailable"
                reply = client.scene_batch_preview(OPS, capture="shot.png", settle_frames=1, check_errors=True)
                self.assertFalse(reply["ok"])
                self.assertTrue(reply["result"]["committed"])
                self.assertEqual(reply["error"]["stage"], stage)
                self.assertEqual(client.commands.count("scene.batch"), 1)
                self.assertEqual(client.commands.count("sim.resume"), 1)
                self.assertEqual(client.commands[-1], "logs.query")
                if cmd == "sim.step":
                    self.assertNotIn("capture.screenshot", client.commands)

    def test_device_copy_error_keeps_commit(self):
        client = PreviewClient()
        copy = Mock(side_effect=OSError("pull failed"))
        reply = client.scene_batch_preview(OPS, capture="copy.png", screenshot_to_host=copy)
        copy.assert_called_once_with("copy.png", include_ui=False)
        self.assertFalse(reply["ok"])
        self.assertTrue(reply["result"]["committed"])
        self.assertEqual(reply["error"]["stage"], "capture")
        self.assertEqual(client.commands, ["scene.batch"])

    def test_capture_revision_drift_is_reported(self):
        client = PreviewClient()
        client.concurrent_edit = True
        reply = client.scene_batch_preview(OPS, capture="shot.png")
        self.assertFalse(reply["ok"])
        self.assertEqual(reply["error"]["code"], "revision_changed")
        self.assertEqual(client.commands.count("scene.batch"), 1)

    def test_log_errors_and_truncation_cannot_be_reported_clean(self):
        for truncated in (True, False):
            client = PreviewClient()
            client.truncated = truncated
            client.errors = [] if truncated else [{"seq": 24, "message": "render failed"}]
            reply = client.scene_batch_preview(OPS, check_errors=True)
            self.assertFalse(reply["ok"])
            self.assertEqual(reply["error"]["code"], "runtime_errors")
            self.assertEqual(reply["result"]["error_logs"], client.errors)
            self.assertEqual(reply["result"]["logs_truncated"], truncated)

    def test_invalid_preview_arguments_never_send(self):
        client = PreviewClient()
        for options in ({"include_ui": True}, {"settle_frames": -1}, {"settle_frames": 601},
                        {"settle_frames": True}, {"settle_frames": 0.5}):
            with self.subTest(options=options), self.assertRaises(ValueError):
                client.scene_batch_preview(OPS, **options)
        self.assertEqual(client.requests, [])

    def test_lost_reply_does_not_repeat_batch(self):
        client = PreviewClient()
        with patch.object(client, "_send_raw", side_effect=ConnectionResetError()) as send:
            with self.assertRaisesRegex(AuroraAgentError, "transport_error"):
                client.scene_batch_preview(OPS, capture="shot.png")
            send.assert_called_once()


class SceneCliTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.parser = cli.build_parser()

    def payload(self, action, *options):
        return cli._scene_payload(self.parser.parse_args(["scene", action, "--pipe", "offline", *options]))

    def test_utf8_bom_file_and_standard_input(self):
        raw = json.dumps({"ops": OPS}, ensure_ascii=False).encode("utf-8-sig")
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "scene.json"
            path.write_bytes(raw)
            self.assertEqual(self.payload("batch", "--file", str(path)), OPS)
            client = PreviewClient()
            client.scene_batch_preview(path)
            self.assertEqual(client.requests[0]["params"]["ops"], OPS)
        with patch.object(sys, "stdin", io.TextIOWrapper(io.BytesIO(raw))):
            self.assertEqual(self.payload("batch", "--file", "-"), OPS)
        self.assertEqual(self.payload("batch", "--json", json.dumps(OPS)), OPS)

    def test_filter_flags_reach_the_wire(self):
        argv = ["aurora_cli", "scene", "query", "--pipe", "offline", "--component", "Light",
                "--component", "Model", "--active-only", "--limit", "2", "--offset", "5",
                "--fields", "id, name, components.Light.intensity", "--tag", "night", "--path-prefix", "/Set"]
        client = PreviewClient()
        with patch.object(sys, "argv", argv), patch.object(cli, "AuroraPipeClient", return_value=client), \
                patch.object(cli, "_print_json"):
            self.assertEqual(cli.main(), 0)
        self.assertEqual(client.requests[0]["params"], {
            "components": ["Light", "Model"], "active_only": True, "limit": 2, "offset": 5,
            "fields": ["id", "name", "components.Light.intensity"], "tag": "night", "path_prefix": "/Set",
        })
        self.assertEqual(self.payload("query", "--count-only", "--json", '{"components":["Light"]}'),
                         {"count_only": True, "components": ["Light"]})

    def test_cli_capture_failure_returns_nonzero_and_prints_commit(self):
        client = PreviewClient()
        client.failures["capture.screenshot"] = "save_failed"
        argv = ["aurora_cli", "scene", "batch", "--pipe", "offline", "--json", json.dumps(OPS),
                "--detail", "full", "--expected-revision", "7", "--capture", "shot.png", "--settle-frames", "1"]
        with patch.object(sys, "argv", argv), patch.object(cli, "AuroraPipeClient", return_value=client), \
                patch.object(cli, "_print_json") as output:
            self.assertEqual(cli.main(), 1)
        response = output.call_args.args[0]
        self.assertTrue(response["result"]["committed"])
        self.assertEqual(response["error"]["code"], "save_failed")
        self.assertEqual(client.commands, ["agent.status", "scene.batch", "sim.step", "capture.screenshot", "sim.resume"])
        self.assertEqual(client.requests[1]["expected_revision"], 7)
        self.assertFalse(client.requests[1]["params"].get("compact", False))

    def test_invalid_inputs_fail_before_connection(self):
        invalid = [
            ("batch", "--json", "{}"), ("batch", "--json", "[]"), ("batch", "--json", "null"),
            ("batch", "--json", '{"ops":[{}],"typo":1}'), ("batch", "--json", "{"),
            ("batch", "--json", json.dumps(OPS), "--dry-run"), ("query", "--json", '{"component":"Light"}'),
            ("query", "--json", '{"components":"Light"}'), ("query", "--json", '{"fields":"id"}'),
            ("query", "--json", "[]"), ("schema", "--component", "Model", "--component", "Light"),
            ("query", "--capture", "wrong.png"), ("get", "--expected-revision", "1"),
            ("batch", "--json", "[{}]"), ("batch", "--json", "[null]"),
            ("batch", "--json", json.dumps(OPS), "--limit", "1"),
            ("batch", "--json", json.dumps(OPS), "--settle-frames", "601"),
            ("batch", "--json", json.dumps(OPS), "--include-ui"),
            ("set", "--count-only"), ("delete", "--file", "-"), ("set", "--json", '{"component":{}}'),
            ("load", "--path", "scene.json", "--json", "{}"),
        ]
        for args in invalid:
            with self.subTest(args=args), self.assertRaises(ValueError):
                self.payload(*args)
        with patch.object(sys, "stderr", io.StringIO()), self.assertRaises(SystemExit):
            self.payload("batch", "--json", "[]", "--file", "-")


if __name__ == "__main__":
    unittest.main()
