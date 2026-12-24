"""Offline session and transport tests. No engine executable or GPU is needed."""

from __future__ import annotations

import argparse
import json
import os
import sys
import tempfile
import threading
import time
import unittest
import uuid
from contextlib import contextmanager
from pathlib import Path
from unittest.mock import MagicMock, patch

AGENT_DIR = Path(__file__).resolve().parents[1]
with patch.object(sys, "path", [str(AGENT_DIR), *sys.path]):
    import agent_sessions as sessions
    import aurora_client as sdk


def arguments(*args):
    parser = argparse.ArgumentParser()
    sessions.add_parser(parser.add_subparsers(required=True))
    return parser.parse_args(["session", *args])


class TransportTests(unittest.TestCase):
    def test_retry_only_before_writing(self):
        client = sdk.AuroraTcpClient()
        with patch.object(client, "_send_raw", side_effect=[sdk._ConnectRetry(), b'{"ok":true}']) as send:
            self.assertTrue(client.status()["ok"])
            self.assertEqual(send.call_count, 2)
        for error, code in [(PermissionError(), "access_denied"), (ConnectionResetError(), "transport_error"),
                            (TimeoutError(), "io_timeout")]:
            with patch.object(client, "_send_raw", side_effect=error) as send:
                with self.assertRaises(sdk.AuroraAgentError) as ctx:
                    client.request("scene.batch")
                self.assertEqual(ctx.exception.code, code)
                send.assert_called_once()

    def test_tcp_reset_after_write_does_not_reconnect(self):
        sock = MagicMock()
        sock.recv.side_effect = ConnectionResetError()
        with patch.object(sdk.socket, "create_connection", return_value=sock) as connect:
            with self.assertRaisesRegex(sdk.AuroraAgentError, "transport_error"):
                sdk.AuroraTcpClient().request("scene.batch")
            sock.sendall.assert_called_once()
            connect.assert_called_once()

    def test_size_check_includes_utf8_envelope_without_newline(self):
        client = sdk.AuroraPipeClient("no_transport")
        args = {"name": "灯"}
        limit = len('{"command":"test","params":{"name":"灯"}}'.encode())
        with patch.object(sdk, "MAX_REQUEST_BYTES", limit), patch.object(client, "_send_raw",
                                                                         return_value=b'{"ok":true}') as send:
            client.request("test", args)
            self.assertEqual(len(send.call_args.args[0]), limit + 1)
            with self.assertRaisesRegex(sdk.AuroraAgentError, "request_too_large"):
                client.request("test", {"name": "灯1"})
            with self.assertRaisesRegex(sdk.AuroraAgentError, "invalid_request"):
                client.request("test", {"x": float("nan")})
            send.assert_called_once()

    def test_paths_and_start_options(self):
        for name in ("../other", "a/b", "", "bad:name", "trailing.", "CON", "NUL.txt"):
            with self.assertRaises(sdk.AuroraAgentError):
                sessions._record_path(name)
        with self.assertRaisesRegex(sdk.AuroraAgentError, "invalid_args"):
            sessions._launch(arguments("start", "--name", "night", "--app", "CharacterSample",
                                       "--extra-args", "--renderer=dx11"))
        session = sessions._launch(arguments("start", "--name", "night", "--app", "CharacterSample"))
        self.assertFalse(session.headless)
        self.assertEqual(session.executable.parent.name, "Character-vk-release")
        self.assertEqual(session.cwd, session.log_dir)
        session = sessions._launch(arguments("start", "--name", "night", "--app", "FBXViewer", "--headless",
                                             "--renderer", "DX11", "--config", "Debug", "--agent-mode", "readonly"))
        self.assertEqual(session.executable.parent.name, "FBX-dx11-debug")
        self.assertEqual(session.agent_mode, "readonly")
        self.assertTrue(session.headless)


@contextmanager
def local_pipe(reply=None):
    """Serve one byte-stream request within this process, or stall for timeout tests."""
    import _winapi as win
    name = "Aurora.Test." + uuid.uuid4().hex
    handle = win.CreateNamedPipe(r"\\.\pipe" + "\\" + name, win.PIPE_ACCESS_DUPLEX,
                                 0, 1, 4096, 4096, 0, win.NULL)
    done = threading.Event()
    received = []

    def serve():
        try:
            win.ConnectNamedPipe(handle)
            if reply is not None:
                data = bytearray()
                while not data.endswith(b"\n"):
                    chunk, _ = win.ReadFile(handle, 4096)
                    if not chunk:
                        return
                    data.extend(chunk)
                received.append(json.loads(data))
                win.WriteFile(handle, json.dumps(reply).encode() + b"\n")
            done.wait(3)
        finally:
            win.CloseHandle(handle)

    worker = threading.Thread(target=serve, daemon=True)
    worker.start()
    try:
        yield name, received
    finally:
        done.set()
        worker.join(timeout=4)


@unittest.skipUnless(os.name == "nt", "requires Windows named pipes")
class NamedSessionTests(unittest.TestCase):
    def test_attach_identity_reuse_and_detach(self):
        with tempfile.TemporaryDirectory() as tmp, patch.dict(os.environ, {"AURORA_AGENT_SESSIONS_DIR": tmp}):
            with sessions._process(os.getpid()) as handle:
                self_id = sessions._identity(handle, os.getpid())["session_id"]
            reply = {"ok": True, "result": {"mode": "dev", "host": {"pid": os.getpid(), "session_id": self_id}}}
            with local_pipe(reply) as (pipe, requests):
                args = arguments("attach", "--name", "night", "--pipe", pipe)
                record = sessions.run(args)["result"]
                self.assertEqual(record["pid"], os.getpid())
                self.assertEqual(requests[0]["command"], "agent.status")
                self.assertEqual(sessions.connect("night").pipe_name, pipe)
                with self.assertRaisesRegex(sdk.AuroraAgentError, "session_exists"):
                    sessions.run(args)
            self.assertEqual(sessions.run(arguments("list"))["result"]["sessions"][0]["state"], "running")
            record["session_id"] = "different-creation-time"
            sessions._record_path("night").write_text(json.dumps(record))
            with self.assertRaisesRegex(sdk.AuroraAgentError, "stale_session"):
                sessions.connect("night")
            self.assertTrue(sessions.run(arguments("detach", "night"))["result"]["detached"])
            with self.assertRaisesRegex(sdk.AuroraAgentError, "session_not_found"):
                sessions.run(arguments("detach", "missing"))
            # Corrupted session files must not block list or re-registering.
            sessions._record_path("corrupt").write_text("{bad json", encoding="utf-8")
            with self.assertRaisesRegex(sdk.AuroraAgentError, "invalid_session"):
                sessions.connect("corrupt")
            listing = sessions.run(arguments("list"))["result"]["sessions"]
            self.assertEqual(listing[0]["state"], "unavailable")
            self.assertFalse(any(s["name"] == "night" for s in listing))

    def test_large_request_and_response(self):
        payload = {"data": "x" * 200000}
        with local_pipe({"ok": True, "result": payload}) as (name, requests):
            self.assertEqual(sdk.AuroraPipeClient(name).request("echo", payload)["result"], payload)
            self.assertEqual(requests[0]["params"], payload)

    def test_read_and_write_deadlines(self):
        for size in (1, 200000):
            with local_pipe() as (name, _):
                start = time.monotonic()
                with self.assertRaisesRegex(sdk.AuroraAgentError, "io_timeout"):
                    sdk.AuroraPipeClient(name, timeout_s=0.15).request("stall", {"data": "x" * size})
                self.assertLess(time.monotonic() - start, 2)


if __name__ == "__main__":
    unittest.main()
