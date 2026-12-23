"""Lightweight Python SDK for AuroraEngine AgentServer over Windows Named Pipes.

Uses only the Python standard library. Matches Aurora::NamedPipeServer's
one-request-per-connection UTF-8 newline-delimited JSON protocol.
"""

from __future__ import annotations

import json
import math
import struct
import subprocess
import time
import uuid
import zlib
from pathlib import Path
from typing import Any, Dict, List, Optional, Sequence, Tuple


class AuroraAgentError(RuntimeError):
    """Raised when an AuroraEngine agent request fails or times out."""

    def __init__(self, code: str, message: str, hint: str = "", envelope: Optional[Dict[str, Any]] = None) -> None:
        self.code = code
        self.message = message
        self.hint = hint
        self.envelope = envelope or {}
        detail = f"[{code}] {message}"
        if hint:
            detail += f" (hint: {hint})"
        super().__init__(detail)


class AuroraPipeClient:
    """Client for a running AuroraEngine process listening on a Windows Named Pipe."""

    def __init__(self, pipe_name: str, timeout_s: float = 30.0) -> None:
        self.pipe_name = pipe_name
        self.pipe_path = rf"\\.\pipe\{pipe_name}"
        self.timeout_s = timeout_s

    def request(
        self,
        command: str,
        params: Optional[Dict[str, Any]] = None,
        *,
        detail: Optional[str] = None,
        expected_revision: Optional[int] = None,
        timeout_s: Optional[float] = None,
        raise_on_error: bool = True,
    ) -> Dict[str, Any]:
        payload: Dict[str, Any] = {"command": command, "params": params or {}}
        if detail is not None:
            payload["detail"] = detail
        if expected_revision is not None:
            payload["expected_revision"] = expected_revision

        raw_request = (json.dumps(payload, ensure_ascii=False, separators=(",", ":")) + "\n").encode("utf-8")
        deadline = time.monotonic() + (self.timeout_s if timeout_s is None else timeout_s)
        last_os_error: Optional[BaseException] = None

        while time.monotonic() < deadline:
            try:
                with open(self.pipe_path, "r+b", buffering=0) as pipe:
                    pipe.write(raw_request)
                    pipe.flush()
                    line = pipe.readline()
                if not line:
                    raise AuroraAgentError("empty_reply", f"Pipe '{self.pipe_name}' closed before replying to '{command}'.")
                envelope = json.loads(line.decode("utf-8"))
                if raise_on_error and not envelope.get("ok", False):
                    err = envelope.get("error") or {}
                    raise AuroraAgentError(
                        str(err.get("code", "unknown_error")),
                        str(err.get("message", "Request failed.")),
                        str(err.get("hint", "")),
                        envelope,
                    )
                return envelope
            except OSError as exc:
                last_os_error = exc
                time.sleep(0.025)

        raise AuroraAgentError(
            "connect_timeout",
            f"Timed out connecting to pipe '{self.pipe_name}' for command '{command}': {last_os_error}",
        )

    def capabilities(self, category: Optional[str] = None, prefix: Optional[str] = None, detail: str = "summary") -> Dict[str, Any]:
        params: Dict[str, Any] = {}
        if category:
            params["category"] = category
        if prefix:
            params["prefix"] = prefix
        return self.request("agent.capabilities", params, detail=detail)

    def status(self) -> Dict[str, Any]:
        return self.request("agent.status")

    def cvar_list(self, prefix: Optional[str] = None, limit: Optional[int] = None, detail: str = "summary") -> Dict[str, Any]:
        params: Dict[str, Any] = {}
        if prefix is not None:
            params["prefix"] = prefix
        if limit is not None:
            params["limit"] = limit
        return self.request("cvar.list", params, detail=detail)

    def cvar_describe(self, name: str) -> Dict[str, Any]:
        return self.request("cvar.describe", {"name": name})

    def cvar_set(self, name: str, value: Any) -> Dict[str, Any]:
        return self.request("cvar.set", {"name": name, "value": value})

    def logs(self, since_seq: int = 0, min_severity: str = "info", limit: Optional[int] = None, detail: str = "summary") -> Dict[str, Any]:
        params: Dict[str, Any] = {"since_seq": since_seq, "min_severity": min_severity}
        if limit is not None:
            params["limit"] = limit
        return self.request("logs.query", params, detail=detail)

    def profiler_snapshot(self, detail: str = "summary") -> Dict[str, Any]:
        return self.request("profiler.snapshot", {}, detail=detail)

    def profiler_diff(self, baseline: Dict[str, Any], current: Optional[Dict[str, Any]] = None) -> Dict[str, Any]:
        params: Dict[str, Any] = {"baseline": baseline}
        if current is not None:
            params["current"] = current
        return self.request("profiler.diff", params)

    def pause(self) -> Dict[str, Any]:
        return self.request("sim.pause")

    def resume(self) -> Dict[str, Any]:
        return self.request("sim.resume")

    def step(self, frames: int = 1, dt: Optional[float] = None) -> Dict[str, Any]:
        params: Dict[str, Any] = {"frames": frames}
        if dt is not None:
            params["dt"] = dt
        return self.request("sim.step", params)

    def screenshot(self, output_path: str | Path, include_ui: bool = False) -> Dict[str, Any]:
        return self.request(
            "capture.screenshot",
            {"output": str(Path(output_path).resolve()), "include_ui": include_ui},
        )

    def quit(self) -> Dict[str, Any]:
        return self.request("sim.quit")

    def inspect_list(self) -> Dict[str, Any]:
        return self.request("inspect.list")

    def inspect_get(self, path: str = "", detail: str = "summary") -> Dict[str, Any]:
        return self.request("inspect.get", {"path": path}, detail=detail)

    def wait_until(
        self,
        path: str,
        op: str,
        value: Any,
        *,
        max_frames: int = 120,
        dt: Optional[float] = None,
    ) -> Dict[str, Any]:
        params: Dict[str, Any] = {"path": path, "op": op, "value": value, "max_frames": max_frames}
        if dt is not None:
            params["dt"] = dt
        return self.request("sim.wait_until", params)

    def checkpoint_save(self, checkpoint_id: str) -> Dict[str, Any]:
        return self.request("sim.checkpoint_save", {"id": checkpoint_id})

    def checkpoint_restore(self, checkpoint_id: str) -> Dict[str, Any]:
        return self.request("sim.checkpoint_restore", {"id": checkpoint_id})

    def checkpoint_list(self) -> Dict[str, Any]:
        return self.request("sim.checkpoint_list")

    def key_tap(self, key: str, delay_frames: int = 0) -> Dict[str, Any]:
        return self.request("input.key_tap", {"key": key, "delay_frames": delay_frames})

    def key_hold(self, key: str, frames: int = 1, delay_frames: int = 0) -> Dict[str, Any]:
        return self.request("input.key_hold", {"key": key, "frames": frames, "delay_frames": delay_frames})

    def mouse_move(self, x: float, y: float, *, normalized: bool = False, delay_frames: int = 0) -> Dict[str, Any]:
        return self.request("input.mouse_move", {"x": x, "y": y, "normalized": normalized, "delay_frames": delay_frames})

    def mouse_button(
        self,
        button: str,
        down: bool,
        x: float,
        y: float,
        *,
        normalized: bool = False,
        delay_frames: int = 0,
    ) -> Dict[str, Any]:
        return self.request(
            "input.mouse_button",
            {"button": button, "down": down, "x": x, "y": y, "normalized": normalized, "delay_frames": delay_frames},
        )

    def mouse_drag(
        self,
        button: str,
        start: Sequence[float],
        end: Sequence[float],
        *,
        frames: int = 10,
        normalized: bool = False,
        delay_frames: int = 0,
    ) -> Dict[str, Any]:
        return self.request(
            "input.mouse_drag",
            {
                "button": button,
                "from": [start[0], start[1]],
                "to": [end[0], end[1]],
                "frames": frames,
                "normalized": normalized,
                "delay_frames": delay_frames,
            },
        )

    def mouse_wheel(
        self,
        steps: float,
        x: float = 0.0,
        y: float = 0.0,
        *,
        normalized: bool = False,
        delay_frames: int = 0,
    ) -> Dict[str, Any]:
        return self.request(
            "input.mouse_wheel",
            {"steps": steps, "x": x, "y": y, "normalized": normalized, "delay_frames": delay_frames},
        )

    def input_clear(self) -> Dict[str, Any]:
        return self.request("input.clear")

    def input_record_start(self) -> Dict[str, Any]:
        return self.request("input.record_start")

    def input_record_stop(self) -> Dict[str, Any]:
        return self.request("input.record_stop")

    def input_replay(self, events: List[Dict[str, Any]]) -> Dict[str, Any]:
        return self.request("input.replay", {"events": events})

    def rhi_capture_frame(self, detail: str = "summary") -> Dict[str, Any]:
        return self.request("rhi.capture_frame", {}, detail=detail)

    def rhi_list_passes(self) -> Dict[str, Any]:
        return self.request("rhi.list_passes")

    def rhi_inspect_work(self, work_index: int) -> Dict[str, Any]:
        return self.request("rhi.inspect_work", {"work_index": work_index})

    def rhi_dump_pass_target(
        self,
        pass_index: int,
        output_path: str | Path,
        attachment: str = "color",
    ) -> Dict[str, Any]:
        return self.request(
            "rhi.dump_pass_target",
            {
                "pass_index": pass_index,
                "attachment": attachment,
                "output": str(Path(output_path).resolve()),
            },
        )

    def rhi_pick_pixel(
        self,
        pass_index: int,
        x: int,
        y: int,
        attachment: str = "color",
    ) -> Dict[str, Any]:
        return self.request(
            "rhi.pick_pixel",
            {"pass_index": pass_index, "attachment": attachment, "x": x, "y": y},
        )

    def asset_validate(
        self,
        kind: str,
        *,
        path: Optional[str | Path] = None,
        document: Optional[Dict[str, Any]] = None,
        tileable: bool = False,
    ) -> Dict[str, Any]:
        params: Dict[str, Any] = {"kind": kind, "tileable": tileable}
        if document is not None:
            params["document"] = document
        if path is not None:
            params["path"] = str(Path(path).resolve())
        return self.request("asset.validate", params)

    def asset_patch(
        self,
        path: str | Path,
        kind: str,
        ops: List[Dict[str, Any]],
        *,
        dry_run: bool = True,
    ) -> Dict[str, Any]:
        return self.request(
            "asset.patch",
            {"path": str(Path(path).resolve()), "kind": kind, "ops": ops, "dry_run": dry_run},
        )

    def asset_rollback(self, token: str) -> Dict[str, Any]:
        return self.request("asset.rollback", {"token": token})


class AuroraSession:
    """Context manager that launches an AuroraEngine executable with an Agent pipe."""

    def __init__(
        self,
        executable: str | Path,
        *,
        renderer: str = "vulkan",
        headless: bool = True,
        agent_mode: str = "dev",
        extra_args: Optional[Sequence[str]] = None,
        cwd: Optional[str | Path] = None,
        startup_timeout_s: float = 35.0,
        pipe_prefix: str = "GaEngine.Agent",
    ) -> None:
        self.executable = Path(executable).resolve()
        self.renderer = renderer
        self.headless = headless
        self.agent_mode = agent_mode
        self.extra_args = list(extra_args or [])
        self.cwd = Path(cwd).resolve() if cwd else self.executable.parent
        self.startup_timeout_s = startup_timeout_s
        self.pipe_name = f"{pipe_prefix}.{uuid.uuid4().hex}"
        self.client = AuroraPipeClient(self.pipe_name, timeout_s=startup_timeout_s)
        self.process: Optional[subprocess.Popen[str]] = None
        self.exit_code: Optional[int] = None

    def start(self) -> AuroraPipeClient:
        if not self.executable.is_file():
            raise FileNotFoundError(f"Executable not found: {self.executable}")

        cmd: List[str] = [
            str(self.executable),
            "--renderer", self.renderer,
            "--agent-pipe", self.pipe_name,
            "--agent-mode", self.agent_mode,
        ]
        if self.headless:
            cmd.append("--headless")
        cmd.extend(self.extra_args)

        self.process = subprocess.Popen(
            cmd,
            cwd=str(self.cwd),
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            errors="replace",
        )

        deadline = time.monotonic() + self.startup_timeout_s
        last_error: Optional[BaseException] = None
        while time.monotonic() < deadline:
            if self.process.poll() is not None:
                stdout, stderr = self.process.communicate(timeout=2)
                raise AuroraAgentError(
                    "process_exited",
                    f"Process exited before agent pipe was ready (code {self.process.returncode}). "
                    f"stderr={stderr.strip()} stdout={stdout.strip()}",
                )
            try:
                resp = self.client.request("agent.status", timeout_s=0.5, raise_on_error=False)
                if resp.get("ok") is True:
                    return self.client
                last_error = RuntimeError(str(resp))
            except AuroraAgentError as exc:
                last_error = exc
                time.sleep(0.05)

        self.stop(force=True)
        raise AuroraAgentError(
            "startup_timeout",
            f"Agent pipe '{self.pipe_name}' was not ready within {self.startup_timeout_s}s: {last_error}",
        )

    def stop(self, *, force: bool = False, wait_s: float = 5.0) -> Optional[int]:
        if not self.process:
            return self.exit_code
        if self.process.poll() is None and not force:
            try:
                self.client.request("sim.quit", timeout_s=3.0, raise_on_error=False)
                self.process.wait(timeout=wait_s)
            except (AuroraAgentError, subprocess.TimeoutExpired):
                pass
        if self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=3.0)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait(timeout=3.0)
        self.exit_code = self.process.returncode
        return self.exit_code

    def read_output(self) -> tuple[str, str]:
        if not self.process:
            return "", ""
        if self.process.poll() is None:
            return "", ""
        stdout, stderr = self.process.communicate(timeout=2)
        return stdout, stderr

    def __enter__(self) -> AuroraPipeClient:
        return self.start()

    def __exit__(self, exc_type: Any, exc: Any, tb: Any) -> None:
        self.stop(force=False)


def _paeth_predictor(a: int, b: int, c: int) -> int:
    p = a + b - c
    pa = abs(p - a)
    pb = abs(p - b)
    pc = abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    if pb <= pc:
        return b
    return c


def decode_png_rgb(path: str | Path) -> Tuple[int, int, bytes]:
    """Decode an 8-bit non-interlaced RGB or RGBA PNG into packed RGB bytes (stdlib only)."""
    data = Path(path).read_bytes()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"Not a valid PNG file: {path}")

    pos = 8
    width = 0
    height = 0
    bit_depth = 0
    color_type = 0
    interlace = 0
    idat_parts: List[bytes] = []

    while pos < len(data):
        length = struct.unpack(">I", data[pos:pos + 4])[0]
        chunk_type = data[pos + 4:pos + 8]
        chunk_data = data[pos + 8:pos + 8 + length]
        pos += 12 + length
        if chunk_type == b"IHDR":
            width, height, bit_depth, color_type, _, _, interlace = struct.unpack(">IIBBBBB", chunk_data)
        elif chunk_type == b"IDAT":
            idat_parts.append(chunk_data)
        elif chunk_type == b"IEND":
            break

    if bit_depth != 8 or interlace != 0 or color_type not in (2, 6):
        raise ValueError(
            f"Unsupported PNG format (bit_depth={bit_depth}, color_type={color_type}, interlace={interlace}): {path}"
        )

    bpp = 3 if color_type == 2 else 4
    stride = width * bpp
    raw = zlib.decompress(b"".join(idat_parts))
    prev = bytearray(stride)
    rgb = bytearray(width * height * 3)
    offset = 0

    for y in range(height):
        flt = raw[offset]
        offset += 1
        row = bytearray(raw[offset:offset + stride])
        offset += stride
        if flt == 1:  # Sub
            for i in range(bpp, stride):
                row[i] = (row[i] + row[i - bpp]) & 0xFF
        elif flt == 2:  # Up
            for i in range(stride):
                row[i] = (row[i] + prev[i]) & 0xFF
        elif flt == 3:  # Average
            for i in range(stride):
                left = row[i - bpp] if i >= bpp else 0
                row[i] = (row[i] + ((left + prev[i]) >> 1)) & 0xFF
        elif flt == 4:  # Paeth
            for i in range(stride):
                left = row[i - bpp] if i >= bpp else 0
                up = prev[i]
                up_left = prev[i - bpp] if i >= bpp else 0
                row[i] = (row[i] + _paeth_predictor(left, up, up_left)) & 0xFF
        elif flt != 0:
            raise ValueError(f"Unsupported PNG filter {flt} in {path}")

        dst = y * width * 3
        if bpp == 3:
            rgb[dst:dst + width * 3] = row
        else:
            for x in range(width):
                rgb[dst + x * 3] = row[x * 4]
                rgb[dst + x * 3 + 1] = row[x * 4 + 1]
                rgb[dst + x * 3 + 2] = row[x * 4 + 2]
        prev = row

    return width, height, bytes(rgb)


def compare_png(path_a: str | Path, path_b: str | Path) -> Dict[str, Any]:
    """Compare two PNG images and return MAE, PSNR, max channel diff, and changed pixel ratio."""
    wa, ha, ra = decode_png_rgb(path_a)
    wb, hb, rb = decode_png_rgb(path_b)
    if wa != wb or ha != hb:
        raise ValueError(f"PNG dimension mismatch: ({wa}x{ha}) vs ({wb}x{hb})")

    total_pixels = wa * ha
    total_channels = total_pixels * 3
    sum_abs = 0
    sum_sq = 0
    max_diff = 0
    changed_pixels = 0

    for i in range(0, total_channels, 3):
        dr = abs(ra[i] - rb[i])
        dg = abs(ra[i + 1] - rb[i + 1])
        db = abs(ra[i + 2] - rb[i + 2])
        sum_abs += dr + dg + db
        sum_sq += dr * dr + dg * dg + db * db
        m = max(dr, dg, db)
        if m > max_diff:
            max_diff = m
        if m > 2:
            changed_pixels += 1

    mae = sum_abs / total_channels if total_channels else 0.0
    mse = sum_sq / total_channels if total_channels else 0.0
    psnr = float("inf") if mse == 0.0 else (10.0 * math.log10((255.0 * 255.0) / mse))
    return {
        "width": wa,
        "height": ha,
        "mae": mae,
        "psnr": psnr if math.isfinite(psnr) else 999.0,
        "max_diff": max_diff,
        "changed_ratio": (changed_pixels / total_pixels) if total_pixels else 0.0,
    }
