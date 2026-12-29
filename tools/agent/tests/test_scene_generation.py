"""Exercise scene generation through the CLI and SDK with an offline transport."""

import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

AGENT_DIR = Path(__file__).resolve().parents[1]
with patch.object(sys, "path", [str(AGENT_DIR), *sys.path]):
    import aurora_cli as cli
    from aurora_client import AuroraAgentClient, AuroraAgentError


class GenerationClient(AuroraAgentClient):
    def __init__(self, *results):
        super().__init__("offline")
        self.requests = []
        self.results = iter(results)

    def _send_raw(self, raw_request, timeout_s):
        self.requests.append(json.loads(raw_request))
        return json.dumps({"ok": True, "result": next(self.results)}).encode()


class SceneGenerationTests(unittest.TestCase):
    document = {"schema_version": 1, "root": {"name": "北坡"}}
    pending = {"id": 85, "state": "building", "finished": False, "committed": False}

    def invoke(self, client, *args, code=0):
        argv = ["aurora_cli", *args, "--session", "offline"]
        with patch.object(sys, "argv", argv), patch.object(cli.agent_sessions, "connect", return_value=client), \
                patch.object(cli, "_print_json") as output:
            self.assertEqual(cli.main(), code)
        output.assert_called_once()
        return output.call_args.args[0]["result"]

    def test_save_default_and_finalize_preserve_host_paths(self):
        client = GenerationClient({}, {}, {})
        self.invoke(client, "scene", "save", "--path", "hill.json")
        self.invoke(client, "scene", "save", "--path", "hill.json", "--finalize")
        client.scene_save("relative/hill.json", resolve_local=False, finalize=True)
        absolute = str(Path("hill.json").resolve())
        self.assertEqual(client.requests, [
            {"command": "scene.save", "params": {"path": absolute}},
            {"command": "scene.finalize", "params": {"path": absolute}},
            {"command": "scene.finalize", "params": {"path": "relative/hill.json"}},
        ])

    def test_submit_document_and_revision_without_waiting(self):
        client = GenerationClient(self.pending)
        result = self.invoke(client, "scene", "load-async", "--json", json.dumps(self.document),
                             "--expected-revision", "6", "--workers", "3", "--max-cpu-bytes", "1048576")
        self.assertEqual(result, self.pending)
        self.assertEqual(client.requests, [{
            "command": "scene.load_async", "expected_revision": 6,
            "params": {"document": self.document, "workers": 3, "max_cpu_bytes": 1048576},
        }])

    def test_local_document_and_host_file_are_distinct(self):
        client = GenerationClient(self.pending, self.pending, self.pending)
        with tempfile.TemporaryDirectory() as directory:
            file = Path(directory) / "scene.json"
            file.write_text(json.dumps(self.document, ensure_ascii=False), encoding="utf-8-sig")
            self.invoke(client, "scene", "load-async", "--file", str(file))
        self.invoke(client, "scene", "load-async", "--path", "scene.json")
        client.scene_load_async(path="relative/scene.json", resolve_local=False)
        limits = {"workers": 0, "max_cpu_bytes": 0}
        self.assertEqual([r["params"] for r in client.requests], [
            {**limits, "document": self.document},
            {**limits, "path": str(Path("scene.json").resolve())},
            {**limits, "path": "relative/scene.json"},
        ])

    def test_status_and_cancellation_target_load_id(self):
        client = GenerationClient(self.pending, self.pending, {"state": "cancelled"})
        self.invoke(client, "scene", "load-status")
        self.invoke(client, "scene", "load-status", "--load-id", "85")
        self.invoke(client, "scene", "load-cancel", "--load-id", "85")
        self.assertEqual(client.requests, [
            {"command": "scene.load_status", "params": {}},
            {"command": "scene.load_status", "params": {"id": 85}},
            {"command": "scene.load_cancel", "params": {"id": 85}},
        ])

    def test_wait_returns_committed_scene_or_reports_failure(self):
        for state in ("ready", "failed", "cancelled"):
            with self.subTest(state=state):
                terminal = {"id": 85, "state": state, "finished": True, "committed": state == "ready"}
                if state == "failed":
                    terminal["error"] = "stale_revision"
                client = GenerationClient(self.pending, {**self.pending, "state": "preparing"}, terminal)
                response = self.invoke(client, "scene", "load-async", "--path", "scene.json", "--wait",
                                       code=0 if state == "ready" else 1)
                self.assertEqual(response, terminal)
                self.assertEqual(client.requests[0]["command"], "scene.load_async")
                self.assertEqual(client.requests[1:], [{"command": "scene.load_status", "params": {"id": 85}}] * 2)

    def test_wait_timeout_leaves_load_running(self):
        client = GenerationClient(self.pending)
        with self.assertRaises(AuroraAgentError) as failure:
            client.scene_load_wait(85, timeout_s=0)
        self.assertEqual(failure.exception.code, "timeout")
        self.assertEqual(client.requests, [{"command": "scene.load_status", "params": {"id": 85}}])

    def test_invalid_actions_fail_before_connecting(self):
        client = GenerationClient()
        for request in ({}, {"document": self.document, "path": "hill.json"}):
            with self.subTest(request=request), self.assertRaises(ValueError):
                client.scene_load_async(**request)
        self.assertEqual(client.requests, [])
        parser = cli.build_parser()
        for flags in [
            ("load-async",), ("load-async", "--json", "[]"),
            ("load-async", "--path", "hill.json", "--json", "{}"),
            ("load-cancel",), ("load-cancel", "--load-id", "0"), ("load-status", "--wait"),
            ("load", "--path", "hill.json", "--workers", "3"), ("save", "--max-cpu-bytes", "80"),
            ("load-async", "--path", "hill.json", "--finalize"), ("export", "--load-id", "85"),
        ]:
            with self.subTest(flags=flags), self.assertRaises(ValueError):
                cli._scene_payload(parser.parse_args(["scene", *flags, "--session", "offline"]))

    def test_persistent_scatter_and_explicit_legacy_default(self):
        edits = {"remove": [0], "replace": [{"index": 1, "color_tint": [1, 0, 0]}],
                 "add": [{"position": [1, 2, 3]}]}
        client = GenerationClient({}, {}, {})
        args = ("mesh", "scatter-instances", "--node", "/Hill", "--target-node", "12",
                "--count", "20", "--expected-revision", "6", "--detail", "full")
        self.invoke(client, *args, "--persist-rule", "--overrides", json.dumps(edits))
        client.mesh_scatter_instances(12, 20, node="/Hill", persist_rule=True, overrides=edits,
                                      expected_revision=6, detail="full")
        self.invoke(client, *args)
        params = {"node": "/Hill", "target_node": 12, "count": 20}
        request = {"command": "mesh.scatter_instances", "expected_revision": 6, "detail": "full"}
        saved = {**request, "params": {**params, "persist_rule": True, "overrides": edits}}
        self.assertEqual(client.requests, [saved, saved, {**request, "params": params}])

    def test_persist_rule_requires_boolean_input(self):
        payload = {"asset": "hill", "target_node": 12, "count": 20, "persist_rule": "true"}
        args = cli.build_parser().parse_args(["mesh", "scatter-instances", "--session", "offline",
                                              "--json", json.dumps(payload)])
        with self.assertRaisesRegex(ValueError, "persist_rule"):
            cli._procedural_payload("mesh.scatter_instances", args)


if __name__ == "__main__":
    unittest.main()
