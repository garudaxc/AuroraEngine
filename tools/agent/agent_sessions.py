"""Named Windows Agent sessions. Records survive individual CLI invocations."""

from __future__ import annotations

import argparse
import ctypes
import json
import os
import re
import tempfile
from contextlib import contextmanager
from pathlib import Path
from typing import Any, Iterator

if __package__:
    from .aurora_client import AuroraAgentError, AuroraPipeClient, AuroraSession
else:
    from aurora_client import AuroraAgentError, AuroraPipeClient, AuroraSession


_ROOT = Path(__file__).resolve().parents[2]
_DEFAULT_SESSIONS = _ROOT / "tools" / "out" / "agent_sessions"
_RESERVED_WIN_NAMES = re.compile(r"^(CON|PRN|AUX|NUL|COM[1-9]|LPT[1-9])(\..*)?$", re.IGNORECASE)
_APPS = {
    "CharacterSample": ("Character", "CharacterSample"),
    "FBXViewer": ("FBX", "FBXViewer"),
    "ParticleViewer": ("Particle", "ParticleViewer"),
    "DigitalHuman": ("DigitalHuman", "DigitalHumanSample"),
}


def _sessions_dir() -> Path:
    override = os.environ.get("AURORA_AGENT_SESSIONS_DIR")
    return Path(override) if override else _DEFAULT_SESSIONS


def add_parser(sub: Any) -> None:
    actions = sub.add_parser("session", help="Manage named Windows agent sessions").add_subparsers(
        dest="session_action", required=True)
    start = actions.add_parser("start", help="Launch an app and save its verified endpoint")
    start.add_argument("--name", required=True)
    app = start.add_mutually_exclusive_group(required=True)
    app.add_argument("--app", choices=list(_APPS), help="Published application under Binaries")
    app.add_argument("--exe", type=Path, help="Explicit path to an Aurora executable")
    start.add_argument("--config", type=str.lower, choices=["release", "debug"], default="release")
    start.add_argument("--renderer", type=str.lower, choices=["vulkan", "dx11"], default="vulkan")
    start.add_argument("--agent-mode", choices=["dev", "readonly"], default="dev")
    start.add_argument("--headless", action="store_true", help="Launch without a window")
    start.add_argument("--extra-args", nargs=argparse.REMAINDER, default=[], help="Remaining arguments passed to the app")
    attach = actions.add_parser("attach", help="Save the pipe of an existing process")
    attach.add_argument("--name", required=True)
    attach.add_argument("--pipe", required=True)
    actions.add_parser("list", help="List recorded sessions and local process states")
    for command, description in (("status", "Check the process and query agent.status"),
                                 ("stop", "Request sim.quit and wait for the verified process to exit"),
                                 ("detach", "Forget this name without closing the window")):
        cmd_p = actions.add_parser(command, help=description)
        cmd_p.add_argument("name")
        if command == "stop":
            cmd_p.add_argument("--force", action="store_true",
                               help="Terminate the verified process if sim.quit is unavailable or rejected")


def _record_path(name: str) -> Path:
    if (not re.fullmatch(r"[A-Za-z0-9_-](?:[A-Za-z0-9_.-]{0,62}[A-Za-z0-9_-])?", name)
            or _RESERVED_WIN_NAMES.match(name)):
        raise AuroraAgentError("invalid_session_name", "Use a simple 1-64 character session name without trailing dots.")
    return _sessions_dir() / f"{name}.json"


def _read(path: Path) -> dict[str, Any]:
    if not path.is_file():
        raise AuroraAgentError("session_not_found", f"Unknown session '{path.stem}'.", "Run session list.")
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise AuroraAgentError("invalid_session", f"Corrupted session file: {path}") from exc
    if not (isinstance(data, dict) and isinstance(data.get("name"), str)
            and data["name"].casefold() == path.stem.casefold() and type(data.get("pid")) is int
            and 0 < data["pid"] <= 0xFFFFFFFF and isinstance(data.get("session_id"), str)
            and isinstance(data.get("executable"), str) and isinstance(data.get("pipe"), str)
            and re.fullmatch(r"[a-zA-Z0-9_.-]{1,200}", data["pipe"])):
        raise AuroraAgentError("invalid_session", f"Invalid session file: {path}")
    return data


@contextmanager
def _locked(path: Path) -> Iterator[None]:
    """Serialize starts/stops of the same name. Windows releases the byte lock on exit."""
    import msvcrt

    sessions = _sessions_dir()
    sessions.mkdir(parents=True, exist_ok=True)
    lock_path = path.with_suffix(".lock")
    with lock_path.open("a+b") as lock:
        lock.seek(0)
        try:
            msvcrt.locking(lock.fileno(), msvcrt.LK_NBLCK, 1)
        except OSError as exc:
            raise AuroraAgentError("session_busy", f"Another operation is using '{path.stem}'.") from exc
        try:
            yield
        finally:
            try:
                lock.seek(0)
                msvcrt.locking(lock.fileno(), msvcrt.LK_UNLCK, 1)
            except OSError:
                pass


def _pipe_pid(pipe: int) -> int:
    pid = ctypes.c_ulong()
    if not ctypes.windll.kernel32.GetNamedPipeServerProcessId(ctypes.c_void_p(pipe), ctypes.byref(pid)):
        raise ctypes.WinError()
    return pid.value


@contextmanager
def _process(pid: int) -> Iterator[int]:
    import _winapi as win

    # Keep a handle to the original process across sim.quit, even after the pipe closes.
    try:
        handle = win.OpenProcess(win.SYNCHRONIZE | 0x1000, False, pid)  # PROCESS_QUERY_LIMITED_INFORMATION
    except OSError as exc:
        if getattr(exc, "winerror", None) in (5, 87):  # ERROR_ACCESS_DENIED (reused elevated PID) or ERROR_INVALID_PARAMETER
            raise AuroraAgentError("stale_session", f"Process {pid} has exited or is no longer accessible.") from exc
        raise
    try:
        yield handle
    finally:
        win.CloseHandle(handle)


def _identity(handle: int, pid: int) -> dict[str, Any]:
    import _winapi as win

    if win.WaitForSingleObject(handle, 0) == win.WAIT_OBJECT_0:
        raise AuroraAgentError("stale_session", f"Process {pid} has exited.")
    kernel = ctypes.windll.kernel32
    times = [ctypes.c_ulonglong() for _ in range(4)]
    if not kernel.GetProcessTimes(ctypes.c_void_p(handle), *(ctypes.byref(t) for t in times)):
        raise ctypes.WinError()
    image = ctypes.create_unicode_buffer(32768)
    length = ctypes.c_ulong(len(image))
    if not kernel.QueryFullProcessImageNameW(ctypes.c_void_p(handle), 0, image, ctypes.byref(length)):
        raise ctypes.WinError()
    return {"pid": pid, "session_id": f"{pid}-{times[0].value}", "executable": image.value}


def _check(record: dict[str, Any], pipe: int | None = None) -> None:
    pid = record["pid"]
    if pipe is not None and _pipe_pid(pipe) != pid:
        raise AuroraAgentError("stale_session", "The named pipe now belongs to another process.")
    with _process(pid) as handle:
        actual = _identity(handle, pid)
    if actual["session_id"] != record["session_id"] or Path(actual["executable"]) != Path(record["executable"]):
        raise AuroraAgentError("stale_session", f"Process {pid} no longer matches the saved session.")


def _state(record: dict[str, Any]) -> str:
    try:
        _check(record)
        return "running"
    except AuroraAgentError as exc:
        if exc.code != "stale_session":
            raise
        return "stale"


def _client(record: dict[str, Any]) -> AuroraPipeClient:
    # Reject a stale PID immediately and validate the actual server *before each write*.
    _check(record)
    return AuroraPipeClient(record["pipe"], verify_server=lambda pipe: _check(record, pipe))


def connect(name: str) -> AuroraPipeClient:
    """Resolve --session without relaunching or assuming the saved PID is still valid."""
    if os.name != "nt":
        raise AuroraAgentError("unsupported_platform", "Named sessions require Windows.")
    try:
        return _client(_read(_record_path(name)))
    except OSError as exc:
        raise AuroraAgentError("session_unavailable", f"Cannot check '{name}': {exc}") from exc


def _launch(args: argparse.Namespace) -> AuroraSession:
    executable = args.exe
    if args.app:
        if args.app == "DigitalHuman" and args.renderer != "vulkan":
            raise AuroraAgentError("invalid_renderer", "DigitalHuman requires Vulkan.")
        prefix, binary = _APPS[args.app]
        backend = "vk" if args.renderer == "vulkan" else "dx11"
        executable = _ROOT / "Binaries" / f"{prefix}-{backend}-{args.config}" / f"{binary}.exe"
    forbidden = {"--agent-pipe", "--ipc-pipe", "--agent-mode", "--renderer", "--headless"}
    if any(a.split("=", 1)[0] in forbidden for a in args.extra_args):
        raise AuroraAgentError("invalid_args", "Set transport, renderer and mode through session start.")
    session = AuroraSession(executable, renderer=args.renderer, headless=args.headless,
                            agent_mode=args.agent_mode, extra_args=args.extra_args)
    session.log_dir = _sessions_dir() / f"{args.name}.{session.pipe_name.split('.')[-1]}"
    session.cwd = session.log_dir
    return session


def _register(args: argparse.Namespace, path: Path) -> dict[str, Any]:
    if path.exists():
        try:
            existing_state = _state(_read(path))
        except AuroraAgentError as exc:
            if exc.code != "invalid_session":
                raise
            existing_state = "stale"
        if existing_state == "running":
            raise AuroraAgentError("session_exists", f"'{args.name}' is already running.",
                                   "Reuse --session or choose another name.")
    launched = args.session_action == "start"
    session = _launch(args) if launched else None
    record: dict[str, Any] = {"name": args.name, "launched": launched}

    def identify(pipe: int) -> None:
        pid = _pipe_pid(pipe)
        if session and session.process and pid != session.process.pid:
            raise AuroraAgentError("stale_session", "Unexpected agent process.")
        with _process(pid) as handle:
            record.update(_identity(handle, pid))

    temp_path: Path | None = None
    try:
        if session:
            session.client.verify_server = identify
            session.start()
            status = session.ready_status.get("result")
            record.update(pipe=session.pipe_name, log_dir=str(session.log_dir), args=session.process.args)
        else:
            if not re.fullmatch(r"[a-zA-Z0-9_.-]{1,200}", args.pipe):
                raise AuroraAgentError("invalid_pipe", "Invalid local pipe name.")
            status = AuroraPipeClient(args.pipe, timeout_s=3.0, verify_server=identify).status().get("result")
            record["pipe"] = args.pipe
        if not (isinstance(status, dict) and isinstance(status.get("host"), dict)
                and status.get("mode") in ("dev", "readonly")):
            raise AuroraAgentError("invalid_response", "Expected a Windows agent.status response.")
        host = status["host"]
        if any(key not in host or host[key] != record[key] for key in ("pid", "session_id")):
            raise AuroraAgentError("stale_session", "Agent host identity mismatch.")
        record.update(renderer=host.get("renderer"), headless=host.get("headless"), mode=status["mode"])
        sessions = _sessions_dir()
        sessions.mkdir(parents=True, exist_ok=True)
        with tempfile.NamedTemporaryFile(dir=sessions, delete=False, mode="w", encoding="utf-8") as temp:
            temp_path = Path(temp.name)
            json.dump(record, temp, ensure_ascii=False, indent=2)
        temp_path.replace(path)
        temp_path = None
        return record
    except BaseException:
        if temp_path is not None:
            try:
                temp_path.unlink(missing_ok=True)
            except OSError:
                pass
        if session:
            session.stop(force=True)
        raise


def _stop(record: dict[str, Any], *, force: bool = False) -> dict[str, Any]:
    import _winapi as win

    with _process(record["pid"]) as handle:
        client = _client(record)
        need_terminate = force
        if not force:
            try:
                client.request("sim.quit", timeout_s=3.0)
            except AuroraAgentError as exc:
                if exc.code == "permission_denied" and record.get("launched"):
                    need_terminate = True
                elif exc.code not in ("transport_error", "empty_reply", "io_timeout", "connect_timeout"):
                    raise
        if need_terminate:
            actual = _identity(handle, record["pid"])
            if (actual["session_id"] != record["session_id"]
                    or Path(actual["executable"]) != Path(record["executable"])):
                raise AuroraAgentError("stale_session", f"Process {record['pid']} no longer matches the saved session.")
            term_handle = win.OpenProcess(win.SYNCHRONIZE | 0x0001 | 0x1000, False, record["pid"])  # PROCESS_TERMINATE
            try:
                term_actual = _identity(term_handle, record["pid"])
                if (term_actual["session_id"] != record["session_id"]
                        or Path(term_actual["executable"]) != Path(record["executable"])):
                    raise AuroraAgentError("stale_session", f"Process {record['pid']} identity changed before termination.")
                win.TerminateProcess(term_handle, 0)
            finally:
                win.CloseHandle(term_handle)
        if win.WaitForSingleObject(handle, 5000) != win.WAIT_OBJECT_0:
            raise AuroraAgentError("stop_timeout", "The process did not exit. Session retained.")
        return {"name": record["name"], "stopped": True, "exit_code": win.GetExitCodeProcess(handle)}


def _list() -> list[dict[str, Any]]:
    entries = []
    for path in sorted(_sessions_dir().glob("*.json")):
        try:
            record = _read(path)
            entries.append({**record, "state": _state(record)})
        except (OSError, AuroraAgentError, ValueError) as exc:
            entries.append({"name": path.stem, "state": "unavailable", "error": str(exc)})
    return entries


def run(args: argparse.Namespace) -> dict[str, Any]:
    if os.name != "nt":
        raise AuroraAgentError("unsupported_platform", "Named sessions require Windows.")
    action = args.session_action
    try:
        if action == "list":
            result = {"sessions": _list()}
        elif action == "status":
            return connect(args.name).status()
        else:
            path = _record_path(args.name)
            with _locked(path):
                if action in ("start", "attach"):
                    result = _register(args, path)
                elif action == "stop":
                    result = _stop(_read(path), force=bool(getattr(args, "force", False)))
                    path.unlink(missing_ok=True)
                else:
                    if not path.is_file():
                        raise AuroraAgentError("session_not_found", f"Unknown session '{path.stem}'.", "Run session list.")
                    result = {"name": args.name, "detached": True}
                    path.unlink()
    except OSError as exc:
        raise AuroraAgentError("session_unavailable", str(exc)) from exc
    return {"ok": True, "result": result}
