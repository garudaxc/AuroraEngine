"""Opt-in Windows pipe integration test.

Set AURORA_AGENT_TEST_EXE to an Agent-enabled CharacterSample.exe and, optionally,
AURORA_AGENT_TEST_RENDERER to dx11 (default vulkan). Run with python -B
tools/agent/tests/test_windows_pipe.py -v. Only the process started by this test is used.
"""

from __future__ import annotations

import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import unittest
import uuid
from unittest.mock import patch

AGENT_DIR = Path(__file__).resolve().parents[1]
with patch.object(sys, "path", [str(AGENT_DIR), *sys.path]):
    from aurora_client import AuroraPipeClient, AuroraSession, _ConnectRetry


EXE = os.environ.get("AURORA_AGENT_TEST_EXE")
RENDERER = os.environ.get("AURORA_AGENT_TEST_RENDERER", "vulkan")
LIMIT = 4 * 1024 * 1024


def raw_status(client: AuroraPipeClient, size: int) -> dict:
    # Bypass the SDK's request size check to exercise the host's own boundary.
    # JSON whitespace sits inside the envelope and the final LF is not counted.
    body = b'{"command":"agent.status","params":{}}'
    request = body[:1] + b" " * (size - len(body)) + body[1:] + b"\n"
    deadline = time.monotonic() + 10
    while True:
        try:
            return json.loads(client._send_raw(request, timeout_s=10))
        except _ConnectRetry:
            # The previous client just closed. Only retry before a write.
            if time.monotonic() >= deadline:
                raise
            time.sleep(0.025)


@unittest.skipUnless(os.name == "nt" and EXE, "requires Windows and AURORA_AGENT_TEST_EXE")
class WindowsPipeTests(unittest.TestCase):
    def test_command_and_action_schemas(self) -> None:
        # Inspection also registers the scoped motion and optional audio commands.
        with tempfile.TemporaryDirectory(prefix="aurora_schema_") as logs:
            session = AuroraSession(EXE, renderer=RENDERER, headless=True, log_dir=logs,
                                    extra_args=["--demo", "inspection"])
            with session as client:
                summary = client.capabilities()["result"]
                filtered = client.capabilities(prefix="texture.", detail="full")["result"]
                full = client.capabilities(detail="full")["result"]
                self.assertEqual(full, client.capabilities(detail="full")["result"])
                self.assertEqual(summary["commands"], [
                    {k: v for k, v in cmd.items() if k != "params_schema"} for cmd in full["commands"]
                ])
                self.assertEqual(filtered["commands"], [
                    cmd for cmd in full["commands"] if cmd["name"].startswith("texture.")
                ])
                schemas = {cmd["name"]: cmd["params_schema"] for cmd in full["commands"]}
                self.assertEqual(len(schemas), full["count"])
                self.assertEqual(schemas["sim.step"]["properties"]["timings"], {"type": "boolean", "default": False})
                self.assertCountEqual(schemas["rhi.export_target"]["required"], ["attachment", "output"])
                self.assertIsNone(schemas["scene.tree"]["properties"]["root"])
                self.assertEqual(schemas["mesh.sample_field"]["properties"]["node"], {})
                self.assertIn("output_dir", schemas["texture.bake"]["properties"])
                self.assertNotIn("output_dir", schemas["texture.prewarm"]["properties"])
                self.assertIn("instance_id", schemas["motion.input"])
                if "audio.play" in schemas:
                    self.assertIn("fade_s", schemas["audio.crossfade"])
                    self.assertNotIn("fade_s", schemas["audio.play"])

                components = client.scene_schema(detail="full")["result"]["components"]
                actions = {a["name"]: a["params_schema"] for a in components["Camera"]["actions"]}
                self.assertEqual(actions["look_at"]["required"], ["target"])
                self.assertEqual(client.logs(min_severity="error")["result"]["count"], 0)
            self.assertNotIn("Validation Error", "".join(session.read_output()))

    def test_named_session_beacon(self) -> None:
        """Use a fresh Python process per command, just like an interactive CLI user."""
        name = "beacon-" + uuid.uuid4().hex
        with tempfile.TemporaryDirectory(prefix="aurora_sessions_") as sessions_dir:
            child_env = dict(os.environ, PYTHONUTF8="1", AURORA_AGENT_SESSIONS_DIR=sessions_dir)

            def cli(*args, stdin=None, error=None):
                completed = subprocess.run(
                    [sys.executable, "-B", str(AGENT_DIR / "aurora_cli.py"), *args],
                    input=json.dumps(stdin) if stdin is not None else None,
                    capture_output=True, encoding="utf-8", env=child_env, timeout=50,
                )
                self.assertEqual(completed.returncode, 1 if error else 0, completed.stderr + completed.stdout[:500])
                reply = json.loads(completed.stdout)
                if error:
                    self.assertEqual(reply["error"]["code"], error)
                else:
                    self.assertTrue(reply["ok"], reply)
                return reply

            def scene(action, *args, **kwargs):
                return cli("scene", action, "--session", name, *args, **kwargs)

            def count(prefix, expected):
                reply = scene("query", "--path-prefix", prefix, "--count-only")
                self.assertEqual(reply["result"], {"count": expected, "total": expected})
                return reply["revision"]

            record = cli("session", "start", "--name", name, "--exe", EXE,
                         "--renderer", RENDERER, "--headless")["result"]
            stopped = False
            try:
                with tempfile.TemporaryDirectory(prefix="aurora_beacon_") as tmp:
                    shot = Path(tmp) / "preview.png"
                    saved = Path(tmp) / "beacon.scene.json"
                    demo = str(AGENT_DIR / "examples" / "beacon.json")
                    revision = str(count("/Beacon", 0))
                    edit = scene("batch", "--file", demo, "--expected-revision", revision,
                                 "--capture", str(shot), "--settle-frames", "6", "--check-errors")
                    result = edit["result"]
                    self.assertTrue(result["committed"])
                    self.assertIn("base", result["refs"])
                    self.assertEqual(result["applied_count"], 32)
                    self.assertEqual(result["errors"], 0)
                    self.assertEqual(result["stepped_frames"], 6)
                    self.assertGreater(result["capture"]["stats"]["luma_stddev"], 1.0)
                    self.assertTrue(shot.read_bytes().startswith(b"\x89PNG\r\n\x1a\n"))
                    status = cli("session", "status", name)["result"]
                    self.assertEqual(status["host"]["pid"], record["pid"])
                    self.assertEqual(status["simulation"]["mode"], "realtime")
                    page = scene("query", "--component", "Light", "--path-prefix", "/Beacon",
                                 "--limit", "1", "--offset", "1", "--fields", "name,components.Light.intensity")
                    self.assertEqual(page["result"]["total"], 3)
                    self.assertEqual(page["result"]["next_offset"], 2)
                    self.assertEqual(set(page["result"]["nodes"][0]), {"name", "components"})
                    scene("batch", "--file", demo, "--expected-revision", revision, error="stale_revision")
                    failed = scene("batch", "--file", "-", error="batch_failed", stdin=[
                        {"op": "create_node", "name": "Uncommitted"},
                        {"op": "set", "node": "/NoSuchNode", "active": False},
                    ])
                    self.assertEqual(failed["error"]["details"]["failed_index"], 1)
                    self.assertEqual(count("/Uncommitted", 0), edit["revision"])
                    scene("save", "--path", str(saved))
                    scene("undo")
                    count("/Beacon", 0)
                    scene("redo")
                    count("/Beacon", 28)
                    scene("undo")
                    scene("load", "--path", str(saved))
                    count("/Beacon", 28)
                    scene("batch", "--file", "-", stdin=[
                        {"op": "set", "node": "/Beacon/Amber", "components": {"Light": {"intensity": 18.0}}},
                    ])
                    scene("batch", "--file", "-", stdin=[
                        {"op": "create_node", "name": "LargePayload", "tags": ["x" * 80000]},
                    ])
                    count("/LargePayload", 1)
                    scene("undo")
                    count("/LargePayload", 0)
                    # A restored document can reuse node IDs. No stale inverse patch should survive.
                    def depth(field):
                        return cli("inspect", "--session", name, "scene." + field)["result"]["value"]

                    self.assertGreater(depth("undo_depth"), 0)
                    self.assertGreater(depth("redo_depth"), 0)
                    cli("checkpoint", "save", "--session", name, "--id", "beacon")
                    cli("checkpoint", "restore", "--session", name, "--id", "beacon")
                    self.assertEqual(depth("undo_depth"), 0)
                    self.assertEqual(depth("redo_depth"), 0)
                    count("/Beacon", 28)
                    self.assertEqual(cli("inspect", "--session", name,
                                         "scene.by_name.Amber.components.Light.intensity")["result"]["value"], 18.0)
                    self.assertEqual(cli("logs", "--session", name, "--min-severity", "error")["result"]["count"], 0)
                stopped_reply = cli("session", "stop", name)
                self.assertEqual(stopped_reply["result"]["exit_code"], 0)
                stopped = True
            finally:
                if not stopped:
                    subprocess.run([sys.executable, "-B", str(AGENT_DIR / "aurora_cli.py"),
                                    "session", "stop", "--force", name],
                                   env=child_env, capture_output=True, timeout=15)
            for log in ("stdout.log", "stderr.log"):
                self.assertNotIn("Validation Error", (Path(record["log_dir"]) / log).read_text(
                    encoding="utf-8", errors="replace"))

            # Verify readonly session start and stop work end-to-end.
            ro_name = "ro-" + uuid.uuid4().hex
            cli("session", "start", "--name", ro_name, "--exe", EXE,
                "--renderer", RENDERER, "--headless", "--agent-mode", "readonly")
            ro_stop = cli("session", "stop", ro_name)
            self.assertTrue(ro_stop["result"]["stopped"])

    def test_request_limit_recovery_and_graceful_quit(self) -> None:
        with tempfile.TemporaryDirectory(prefix="aurora_pipe_") as logs:
            session = AuroraSession(EXE, renderer=RENDERER, headless=True, log_dir=logs)
            with session as client:
                process = session.process
                self.assertIsNotNone(process)
                host = client.status()["result"]["host"]
                self.assertTrue(host["headless"])
                self.assertEqual(host["pid"], process.pid)
                self.assertTrue(host["session_id"])
                self.assertEqual(host["max_request_bytes"], LIMIT)

                accepted = raw_status(client, LIMIT)
                self.assertTrue(accepted["ok"], accepted)
                self.assertEqual(accepted["result"]["host"]["session_id"], host["session_id"])
                rejected = raw_status(client, LIMIT + 1)
                self.assertFalse(rejected["ok"], rejected)
                self.assertEqual(rejected["error"]["code"], "request_too_large")
                self.assertEqual(client.status()["result"]["host"]["session_id"], host["session_id"])
                self.assertEqual(client.logs(min_severity="error")["result"]["count"], 0)

                # Assert the acknowledgement and exit before the session cleanup
                # can fall back to terminating an unresponsive process.
                response = client.request("sim.quit", timeout_s=5)
                self.assertTrue(response["result"]["quitting"])
                self.assertEqual(process.wait(timeout=10), 0)

            stdout, stderr = session.read_output()
            self.assertNotIn("Validation Error", stdout + stderr)


if __name__ == "__main__":
    unittest.main()
