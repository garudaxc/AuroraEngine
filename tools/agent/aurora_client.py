"""Lightweight Python SDK for AuroraEngine AgentServer over Windows Named Pipes or TCP/ADB sockets.

Uses only the Python standard library. Matches AuroraEngine's
one-request-per-connection UTF-8 newline-delimited JSON protocol.
"""

from __future__ import annotations

import json
import math
import os
import posixpath
import shutil
import socket
import struct
import subprocess
import time
import uuid
import zlib
from abc import ABC, abstractmethod
from contextlib import ExitStack
from pathlib import Path
from typing import Any, Callable, Dict, List, Optional, Sequence, Tuple


MAX_REQUEST_BYTES = 4 * 1024 * 1024


class _ConnectRetry(OSError):
    """Temporary failure before a request was sent. Never retry an ambiguous write."""


def _remaining(deadline: float) -> float:
    remaining = deadline - time.monotonic()
    if remaining <= 0:
        raise TimeoutError("I/O deadline expired")
    return remaining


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


if __package__:
    from . import vfx_tools
    from .scene_templates import expand_scene, export_template, normalize_create_node
else:
    import vfx_tools
    from scene_templates import expand_scene, export_template, normalize_create_node


def scene_operations(payload: Any, *, base_dir: Optional[Path] = None) -> List[Dict[str, Any]]:
    """Parse and validate a local batch document via expand_scene."""
    return expand_scene(payload, base_dir=base_dir)


class AuroraAgentClient(ABC):
    """Shared high-level AgentServer API over any single-line JSON request/reply transport."""

    def __init__(self, endpoint_label: str, timeout_s: float = 35.0) -> None:
        self.endpoint_label = endpoint_label
        self.timeout_s = timeout_s

    @abstractmethod
    def _send_raw(self, raw_request: bytes, timeout_s: float) -> bytes:
        raise NotImplementedError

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

        try:
            body = json.dumps(payload, ensure_ascii=False, separators=(",", ":"), allow_nan=False).encode("utf-8")
        except (TypeError, ValueError) as exc:
            raise AuroraAgentError("invalid_request", f"Cannot encode '{command}' as JSON: {exc}") from exc
        if len(body) > MAX_REQUEST_BYTES:
            raise AuroraAgentError("request_too_large",
                                   f"UTF-8 request is {len(body)} bytes, limit is {MAX_REQUEST_BYTES}.",
                                   "Reduce the request size. No operations were sent.")
        raw_request = body + b"\n"
        effective_timeout = self.timeout_s if timeout_s is None else timeout_s
        deadline = time.monotonic() + effective_timeout
        last_error: Optional[BaseException] = None

        while time.monotonic() < deadline:
            remaining = max(0.001, deadline - time.monotonic())
            try:
                line = self._send_raw(raw_request, remaining)
                if not line:
                    raise AuroraAgentError(
                        "empty_reply",
                        f"Endpoint '{self.endpoint_label}' closed before replying to '{command}'.",
                    )
                envelope = json.loads(line.decode("utf-8"))
                if not isinstance(envelope, dict) or not isinstance(envelope.get("ok"), bool):
                    raise AuroraAgentError("invalid_response", f"Invalid agent reply to '{command}'.")
                if raise_on_error and not envelope.get("ok", False):
                    err = envelope.get("error") or {}
                    raise AuroraAgentError(
                        str(err.get("code", "unknown_error")),
                        str(err.get("message", "Request failed.")),
                        str(err.get("hint", "")),
                        envelope,
                    )
                return envelope
            except _ConnectRetry as exc:
                last_error = exc
                time.sleep(min(0.025, max(0.0, deadline - time.monotonic())))
            except PermissionError as exc:
                raise AuroraAgentError("access_denied", f"Access to '{self.endpoint_label}' denied: {exc}",
                                       "Check that the client and the app run under the same Windows user and access context.") from exc
            except (OSError, UnicodeError, json.JSONDecodeError) as exc:
                code = "io_timeout" if isinstance(exc, TimeoutError) else "transport_error"
                raise AuroraAgentError(code, f"'{command}' on '{self.endpoint_label}' failed: {exc}",
                                       "No automatic replay. Check the remote state before retrying a write.") from exc

        raise AuroraAgentError(
            "connect_timeout",
            f"Timed out connecting to '{self.endpoint_label}' for command '{command}': {last_error}",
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

    def capture_start(self, frames=60, *, warmup=0, mode="passes"):
        return self.request("profiler.capture.start", {"frames": frames, "warmup": warmup, "mode": mode})

    def capture_stop(self, capture_id):
        return self.request("profiler.capture.stop", {"capture_id": capture_id})

    def capture_read(self, capture_id, *, offset=0, limit=8, detail="full"):
        return self.request("profiler.capture.read", {"capture_id": capture_id,
                            "offset": offset, "limit": limit}, detail=detail)

    def startup_profile(self, detail: str = "summary") -> Dict[str, Any]:
        return self.request("profiler.startup", {}, detail=detail)

    def profiler_diff(self, baseline: Dict[str, Any], current: Optional[Dict[str, Any]] = None) -> Dict[str, Any]:
        params: Dict[str, Any] = {"baseline": baseline}
        if current is not None:
            params["current"] = current
        return self.request("profiler.diff", params)

    def pause(self) -> Dict[str, Any]:
        return self.request("sim.pause")

    def resume(self) -> Dict[str, Any]:
        return self.request("sim.resume")

    def step(self, frames: int = 1, dt: Optional[float] = None, *, timings: bool = False) -> Dict[str, Any]:
        """Advance up to 600 frames. Enable prof.Enabled before requesting per-frame timings."""
        params: Dict[str, Any] = {"frames": frames}
        if timings:
            params["timings"] = True
        if dt is not None:
            params["dt"] = dt
        return self.request("sim.step", params)

    def screenshot(self, output_path: str | Path, include_ui: bool = False, *, resolve_local: bool = True) -> Dict[str, Any]:
        out_str = str(Path(output_path).resolve()) if resolve_local else str(output_path)
        return self.request(
            "capture.screenshot",
            {"output": out_str, "include_ui": include_ui},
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

    def touch_tap(
        self,
        x: float,
        y: float,
        *,
        pointer_id: int = 0,
        normalized: bool = False,
        delay_frames: int = 0,
    ) -> Dict[str, Any]:
        return self.request(
            "input.touch_tap",
            {"x": x, "y": y, "pointer_id": pointer_id, "normalized": normalized, "delay_frames": delay_frames},
        )

    def touch_drag(
        self,
        start: Sequence[float],
        end: Sequence[float],
        *,
        frames: int = 10,
        pointer_id: int = 0,
        normalized: bool = False,
        delay_frames: int = 0,
    ) -> Dict[str, Any]:
        return self.request(
            "input.touch_drag",
            {
                "from": [start[0], start[1]],
                "to": [end[0], end[1]],
                "frames": frames,
                "pointer_id": pointer_id,
                "normalized": normalized,
                "delay_frames": delay_frames,
            },
        )

    def touch_pinch(
        self,
        center: Sequence[float],
        start_distance: float,
        end_distance: float,
        *,
        frames: int = 12,
        normalized: bool = False,
        delay_frames: int = 0,
    ) -> Dict[str, Any]:
        return self.request(
            "input.touch_pinch",
            {
                "center": [center[0], center[1]],
                "start_distance": start_distance,
                "end_distance": end_distance,
                "frames": frames,
                "normalized": normalized,
                "delay_frames": delay_frames,
            },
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
        *,
        resolve_local: bool = True,
    ) -> Dict[str, Any]:
        out_str = str(Path(output_path).resolve()) if resolve_local else str(output_path)
        return self.request(
            "rhi.dump_pass_target",
            {
                "pass_index": pass_index,
                "attachment": attachment,
                "output": out_str,
            },
        )

    def rhi_export_target(
        self,
        attachment: str,
        output_path: str | Path,
        *,
        resolve_local: bool = True,
    ) -> Dict[str, Any]:
        """Export scene_depth, hiz_mipN or a lighting attachment from render.capabilities to PNG."""
        out_str = str(Path(output_path).resolve()) if resolve_local else str(output_path)
        return self.request("rhi.export_target", {"attachment": attachment, "output": out_str})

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

    def asset_summary(self, *, biome: Optional[str] = None) -> Dict[str, Any]:
        params: Dict[str, Any] = {}
        if biome:
            params["biome"] = biome
        return self.request("asset.summary", params)

    def asset_search(
        self,
        *,
        query: Optional[str] = None,
        category: Optional[str] = None,
        subcategory: Optional[str] = None,
        biome: Optional[str] = None,
        tags: Optional[Sequence[str]] = None,
        min_size_m: Optional[float] = None,
        max_size_m: Optional[float] = None,
        scale_class: Optional[str] = None,
        max_lod0_tris: Optional[int] = None,
        shading_model: Optional[str] = None,
        offset: int = 0,
        limit: int = 16,
        detail: str = "summary",
    ) -> Dict[str, Any]:
        params: Dict[str, Any] = {"offset": offset, "limit": limit}
        if query:
            params["query"] = query
        if category:
            params["category"] = category
        if subcategory:
            params["subcategory"] = subcategory
        if biome:
            params["biome"] = biome
        if tags:
            params["tags"] = list(tags)
        if min_size_m is not None:
            params["min_size_m"] = min_size_m
        if max_size_m is not None:
            params["max_size_m"] = max_size_m
        if scale_class:
            params["scale_class"] = scale_class
        if max_lod0_tris is not None:
            params["max_lod0_tris"] = max_lod0_tris
        if shading_model:
            params["shading_model"] = shading_model
        return self.request("asset.search", params, detail=detail)

    def asset_inspect(
        self,
        asset_id: Optional[str] = None,
        *,
        ids: Optional[Sequence[str]] = None,
    ) -> Dict[str, Any]:
        if bool(asset_id) == bool(ids):
            raise ValueError("Provide either asset_id or ids.")
        if asset_id:
            return self.request("asset.inspect", {"id": asset_id})
        return self.request("asset.inspect", {"ids": list(ids or [])})

    def asset_recommend_palette(
        self,
        *,
        biome: Optional[str] = None,
        theme: Optional[str] = None,
        mood: Optional[str] = None,
        target_albedo_range: Optional[Sequence[float]] = None,
        terrain_surfaces: Optional[int] = None,
        hero_trees: Optional[int] = None,
        shrubs: Optional[int] = None,
        large_rocks: Optional[int] = None,
        medium_rocks: Optional[int] = None,
        small_debris: Optional[int] = None,
    ) -> Dict[str, Any]:
        params: Dict[str, Any] = {}
        if biome:
            params["biome"] = biome
        if theme:
            params["theme"] = theme
        if mood:
            params["mood"] = mood
        if target_albedo_range is not None:
            params["target_albedo_range"] = list(target_albedo_range)
        for key, value in (
            ("terrain_surfaces", terrain_surfaces),
            ("hero_trees", hero_trees),
            ("shrubs", shrubs),
            ("large_rocks", large_rocks),
            ("medium_rocks", medium_rocks),
            ("small_debris", small_debris),
        ):
            if value is not None:
                params[key] = value
        return self.request("asset.recommend_palette", params)

    def asset_reload_catalog(self, *, library: Optional[str | Path] = None) -> Dict[str, Any]:
        params: Dict[str, Any] = {}
        if library is not None:
            params["library"] = str(Path(library).resolve())
        return self.request("asset.reload_catalog", params)

    # ---- Optional fixed-tick motion and audio runtimes ----

    def motion_status(self) -> Dict[str, Any]:
        return self.request("motion.status")

    def motion_inspect(self, instance_id: str, *, detail: str = "summary") -> Dict[str, Any]:
        return self.request("motion.inspect", {"instance_id": instance_id}, detail=detail)

    def motion_input(self, instance_id: str, *, forward: float = 0, turn: float = 0, ticks: int = 1,
                     controls: Optional[dict] = None, tick: int = 0, epoch: Optional[int] = None) -> Dict[str, Any]:
        params = dict(instance_id=instance_id, forward=forward, turn=turn, ticks=ticks,
                      controls=controls or {}, tick=tick)
        if epoch is not None:
            params["epoch"] = epoch
        return self.request("motion.input", params)

    def motion_release(self, instance_id: str) -> Dict[str, Any]:
        return self.request("motion.release", {"instance_id": instance_id})

    def motion_events(self, *, epoch: int = 0, cursor: int = 0, limit: int = 64,
                      instance_id: str = "") -> Dict[str, Any]:
        return self.request("motion.events", dict(epoch=epoch, cursor=cursor, limit=limit, instance_id=instance_id))

    def audio_status(self) -> Dict[str, Any]:
        return self.request("audio.status")

    def audio_play(self, cue: str, **parameters: Any) -> Dict[str, Any]:
        return self.request("audio.play", dict(cue=cue, **parameters))

    def audio_voices(self, *, streams: bool = False, detail: str = "summary") -> Dict[str, Any]:
        return self.request("audio.streams" if streams else "audio.voices", detail=detail)

    def audio_control(self, action: str, handle: int, **parameters: Any) -> Dict[str, Any]:
        if action not in ("pause", "resume", "stop", "seek", "crossfade"):
            raise ValueError("Unknown audio transport operation")
        return self.request("audio." + action, dict(handle=handle, **parameters))

    # ---- Terrain & Physics Control Plane API ----

    def terrain_summary(
        self,
        *,
        node: Optional[int | str] = None,
        detail: str = "summary",
    ) -> Dict[str, Any]:
        params: Dict[str, Any] = {}
        if node is not None:
            params["node"] = node
        return self.request("terrain.summary", params, detail=detail)

    def terrain_sample(
        self,
        points: Sequence[Sequence[float]],
        *,
        node: Optional[int | str] = None,
        masks: Optional[Sequence[str]] = None,
    ) -> Dict[str, Any]:
        """Read terrain and optional named 0..1 feature masks at world XY points."""
        params: Dict[str, Any] = {"points": [list(p) for p in points]}
        if node is not None:
            params["node"] = node
        if masks is not None:
            if isinstance(masks, str):
                raise ValueError("masks must be a sequence of mask names")
            params["masks"] = list(masks)
        return self.request("terrain.sample", params)

    def terrain_set_recipe(
        self,
        recipe: Optional[Dict[str, Any]] = None,
        *,
        node: Optional[int | str] = None,
        sync: bool = True,
        create_if_missing: bool = False,
        expected_revision: Optional[int] = None,
        **fields: Any,
    ) -> Dict[str, Any]:
        params: Dict[str, Any] = {"sync": sync}
        if node is not None:
            params["node"] = node
        if create_if_missing:
            params["create_if_missing"] = True
        if recipe is not None:
            params["recipe"] = recipe
        for key, value in fields.items():
            if value is not None:
                params[key] = value
        return self.request("terrain.set_recipe", params, expected_revision=expected_revision)

    def terrain_sculpt(
        self,
        op: str,
        *,
        node: Optional[int | str] = None,
        sync: bool = True,
        expected_revision: Optional[int] = None,
        **op_params: Any,
    ) -> Dict[str, Any]:
        params: Dict[str, Any] = {"op": op, "sync": sync}
        if node is not None:
            params["node"] = node
        for key, value in op_params.items():
            if value is not None:
                params[key] = value
        return self.request("terrain.sculpt", params, expected_revision=expected_revision)

    def terrain_flush(self, *, node: Optional[int | str] = None) -> Dict[str, Any]:
        params: Dict[str, Any] = {}
        if node is not None:
            params["node"] = node
        return self.request("terrain.flush", params)

    def physics_status(self) -> Dict[str, Any]:
        return self.request("physics.status")

    def physics_raycast(
        self,
        origin: Optional[Sequence[float]] = None,
        direction: Optional[Sequence[float]] = None,
        *,
        max_distance: Optional[float] = None,
        layers: Optional[Sequence[str]] = None,
        ignore_node: Optional[int | str] = None,
        rays: Optional[Sequence[Dict[str, Any]]] = None,
    ) -> Dict[str, Any]:
        params: Dict[str, Any] = {}
        if rays is not None:
            params["rays"] = list(rays)
        else:
            if origin is None or direction is None:
                raise ValueError("Provide either rays or both origin and direction.")
            params["origin"] = list(origin)
            params["direction"] = list(direction)
        if max_distance is not None:
            params["max_distance"] = max_distance
        if layers is not None:
            params["layers"] = list(layers)
        if ignore_node is not None:
            params["ignore_node"] = ignore_node
        return self.request("physics.raycast", params)

    def physics_sweep(
        self,
        from_pos: Sequence[float],
        to_pos: Sequence[float],
        *,
        shape: str = "sphere",
        radius: Optional[float] = None,
        height: Optional[float] = None,
        half_extents: Optional[Sequence[float]] = None,
        layers: Optional[Sequence[str]] = None,
        ignore_node: Optional[int | str] = None,
    ) -> Dict[str, Any]:
        params: Dict[str, Any] = {
            "shape": shape,
            "from": list(from_pos),
            "to": list(to_pos),
        }
        if radius is not None:
            params["radius"] = radius
        if height is not None:
            params["height"] = height
        if half_extents is not None:
            params["half_extents"] = list(half_extents)
        if layers is not None:
            params["layers"] = list(layers)
        if ignore_node is not None:
            params["ignore_node"] = ignore_node
        return self.request("physics.sweep", params)

    def physics_drop_to_ground(
        self,
        *,
        node: Optional[int | str] = None,
        points: Optional[Sequence[Sequence[float]]] = None,
        footprint_radius_m: Optional[float] = None,
        sink_m: Optional[float] = None,
        align_to_normal: Optional[bool] = None,
        max_slope_deg: Optional[float] = None,
        start_z: Optional[float] = None,
        max_distance: Optional[float] = None,
        apply: bool = False,
        expected_revision: Optional[int] = None,
    ) -> Dict[str, Any]:
        if (node is not None) == (points is not None):
            raise ValueError("Provide exactly one of node or points.")
        params: Dict[str, Any] = {"apply": apply}
        if node is not None:
            params["node"] = node
        if points is not None:
            params["points"] = [list(p) for p in points]
        if footprint_radius_m is not None:
            params["footprint_radius_m"] = footprint_radius_m
        if sink_m is not None:
            params["sink_m"] = sink_m
        if align_to_normal is not None:
            params["align_to_normal"] = align_to_normal
        if max_slope_deg is not None:
            params["max_slope_deg"] = max_slope_deg
        if start_z is not None:
            params["start_z"] = start_z
        if max_distance is not None:
            params["max_distance"] = max_distance
        return self.request("physics.drop_to_ground", params, expected_revision=expected_revision)

    # ---- Unified 3D Scene Management API ----

    def render_capabilities(self) -> Dict[str, Any]:
        return self.request("render.capabilities")

    def render_profile(self) -> Dict[str, Any]:
        return self.request("render.profile")

    def renderdoc_status(self) -> Dict[str, Any]:
        return self.request("renderdoc.status")

    def renderdoc_capture(self, frames: int = 1, *, delay: int = 0) -> Dict[str, Any]:
        """Queue simulation frames. A paused session must be stepped separately."""
        return self.request("renderdoc.capture", {"frames": frames, "delay": delay})

    def render_refresh(self, detail: str = "summary") -> Dict[str, Any]:
        return self.request("render.refresh", detail=detail)

    def render_stats(self, detail: str = "summary") -> Dict[str, Any]:
        return self.request("render.stats", detail=detail)

    def render_culling(
        self,
        *,
        offset: Optional[int] = None,
        limit: Optional[int] = None,
        count_only: bool = False,
        detail: str = "summary",
    ) -> Dict[str, Any]:
        params: Dict[str, Any] = {}
        if offset is not None:
            params["offset"] = offset
        if limit is not None:
            params["limit"] = limit
        if count_only:
            params["count_only"] = True
        return self.request("render.culling", params, detail=detail)

    def render_lights(self, *, detail: str = "summary", **filters) -> Dict[str, Any]:
        return self.request("render.lights", filters, detail=detail)

    def render_node_status(self, *, detail: str = "summary", **filters) -> Dict[str, Any]:
        return self.request("render.node_status", filters, detail=detail)

    def render_material_status(self, *, detail: str = "summary", **filters) -> Dict[str, Any]:
        return self.request("render.material_status", filters, detail=detail)

    def render_visibility(self, *, detail: str = "summary", **filters) -> Dict[str, Any]:
        return self.request("render.visibility", filters, detail=detail)

    def camera_project(self, points, *, detail: str = "summary") -> Dict[str, Any]:
        return self.request("camera.project", {"points": points}, detail=detail)

    def camera_screen_ray(self, pixels, *, detail: str = "summary") -> Dict[str, Any]:
        return self.request("camera.screen_ray", {"pixels": pixels}, detail=detail)

    def camera_unproject(self, pixels, *, depth=None, depths=None, plane=None, detail: str = "summary") -> Dict[str, Any]:
        params = {k: v for k, v in (("depth", depth), ("depths", depths), ("plane", plane)) if v is not None}
        return self.request("camera.unproject", {"pixels": pixels, **params}, detail=detail)

    def camera_screen_bounds(self, *, detail: str = "summary", **filters) -> Dict[str, Any]:
        return self.request("camera.screen_bounds", filters, detail=detail)

    def camera_frustum(self, detail: str = "summary") -> Dict[str, Any]:
        return self.request("camera.frustum", detail=detail)

    def scene_export_template(self, node: int | str, name: Optional[str] = None) -> Dict[str, Any]:
        """Export a standalone editable template, removing runtime-only component fields."""
        root = self.scene_tree(root=node, detail="full")["result"]["root"]
        return export_template(root, name, self.scene_schema(detail="full")["result"]["components"])

    def scene_schema(self, component: Optional[str] = None, detail: str = "summary") -> Dict[str, Any]:
        params: Dict[str, Any] = {}
        if component:
            params["component"] = component
        return self.request("scene.schema", params, detail=detail)

    def scene_overlaps(
        self,
        *,
        node: Optional[int | str] = None,
        nodes: Optional[Sequence[int | str]] = None,
        against: Optional[Dict[str, Any]] = None,
        ignore_hierarchy: Optional[bool] = None,
        min_penetration: Optional[float] = None,
        limit: Optional[int] = None,
        offset: Optional[int] = None,
        count_only: bool = False,
        detail: str = "summary",
    ) -> Dict[str, Any]:
        params: Dict[str, Any] = {}
        if node is not None:
            params["node"] = node
        if nodes is not None:
            params["nodes"] = list(nodes)
        if against is not None:
            params["against"] = against
        if ignore_hierarchy is not None:
            params["ignore_hierarchy"] = ignore_hierarchy
        if min_penetration is not None:
            params["min_penetration"] = min_penetration
        if limit is not None:
            params["limit"] = limit
        if offset is not None:
            params["offset"] = offset
        if count_only:
            params["count_only"] = True
        return self.request("scene.overlaps", params, detail=detail)

    def scene_query_spatial(
        self,
        shape: str,
        *,
        min_pt: Optional[Sequence[float]] = None,
        max_pt: Optional[Sequence[float]] = None,
        center: Optional[Sequence[float]] = None,
        radius: Optional[float] = None,
        origin: Optional[Sequence[float]] = None,
        direction: Optional[Sequence[float]] = None,
        max_distance: Optional[float] = None,
        aspect: Optional[float] = None,
        categories: Optional[Sequence[str]] = None,
        offset: Optional[int] = None,
        limit: Optional[int] = None,
        count_only: bool = False,
        detail: str = "summary",
    ) -> Dict[str, Any]:
        params: Dict[str, Any] = {"shape": shape}
        if min_pt is not None:
            params["min"] = list(min_pt)
        if max_pt is not None:
            params["max"] = list(max_pt)
        if center is not None:
            params["center"] = list(center)
        if radius is not None:
            params["radius"] = radius
        if origin is not None:
            params["origin"] = list(origin)
        if direction is not None:
            params["direction"] = list(direction)
        if max_distance is not None:
            params["max_distance"] = max_distance
        if aspect is not None:
            params["aspect"] = aspect
        if categories is not None:
            params["categories"] = list(categories)
        if offset is not None:
            params["offset"] = offset
        if limit is not None:
            params["limit"] = limit
        if count_only:
            params["count_only"] = True
        return self.request("scene.query_spatial", params, detail=detail)

    def scene_tree(
        self,
        *,
        root: Optional[int | str] = None,
        max_depth: Optional[int] = None,
        detail: str = "summary",
    ) -> Dict[str, Any]:
        params: Dict[str, Any] = {}
        if root is not None:
            params["root"] = root
        if max_depth is not None:
            params["max_depth"] = max_depth
        return self.request("scene.tree", params, detail=detail)

    def scene_query(
        self,
        *,
        name: Optional[str] = None,
        path_prefix: Optional[str] = None,
        tag: Optional[str] = None,
        components: Optional[Sequence[str]] = None,
        active_only: bool = False,
        limit: Optional[int] = None,
        offset: Optional[int] = None,
        count_only: bool = False,
        fields: Optional[Sequence[str]] = None,
        bounds_contains_point: Optional[Sequence[float]] = None,
        bounds_intersects: Optional[Dict[str, Sequence[float]]] = None,
        detail: str = "summary",
    ) -> Dict[str, Any]:
        params: Dict[str, Any] = {"active_only": active_only}
        if name is not None:
            params["name"] = name
        if path_prefix is not None:
            params["path_prefix"] = path_prefix
        if tag is not None:
            params["tag"] = tag
        if components is not None:
            params["components"] = list(components)
        if limit is not None:
            params["limit"] = limit
        if offset is not None:
            params["offset"] = offset
        if count_only:
            params["count_only"] = True
        if fields is not None:
            params["fields"] = list(fields)
        if bounds_contains_point is not None:
            params["bounds_contains_point"] = list(bounds_contains_point)
        if bounds_intersects is not None:
            params["bounds_intersects"] = bounds_intersects
        return self.request("scene.query", params, detail=detail)

    def scene_get_node(self, node: int | str, detail: str = "full") -> Dict[str, Any]:
        return self.request("scene.get_node", {"node": node}, detail=detail)

    def scene_create_node(
        self,
        name: str,
        *,
        parent: Optional[int | str] = None,
        active: bool = True,
        tags: Optional[Sequence[str]] = None,
        flags: Optional[Sequence[str]] = None,
        transform: Optional[Dict[str, Any]] = None,
        components: Optional[Dict[str, Any]] = None,
        **shorthands,
    ) -> Dict[str, Any]:
        params: Dict[str, Any] = {"name": name, "active": active}
        if parent is not None:
            params["parent"] = parent
        if tags is not None:
            params["tags"] = list(tags)
        if flags is not None:
            params["flags"] = list(flags)
        if transform is not None:
            params["transform"] = transform
        if components is not None:
            params["components"] = components
        if shorthands:
            params = normalize_create_node({**params, **shorthands})
            unknown = params.keys() - {"name", "parent", "active", "tags", "flags", "transform", "components"}
            if unknown:
                raise ValueError(f"Unknown scene create fields: {', '.join(sorted(unknown))}")
        return self.request("scene.create_node", params)

    def scene_delete_node(self, node: int | str, *, force: bool = False) -> Dict[str, Any]:
        return self.request("scene.delete_node", {"node": node, "force": force})

    def mesh_schema(self, detail: str = "summary", **filters) -> Dict[str, Any]:
        return self.request("mesh.schema", filters, detail=detail)

    def mesh_validate(
        self,
        *,
        mesh_graph: Optional[Dict[str, Any]] = None,
        file: Optional[str | Path] = None,
        asset: Optional[str] = None,
        params: Optional[Dict[str, Any]] = None,
        materials: Optional[Dict[str, Any]] = None,
        evaluate: bool = True,
        detail: Optional[str] = None,
    ) -> Dict[str, Any]:
        body: Dict[str, Any] = {"evaluate": evaluate}
        if mesh_graph is not None:
            body["mesh_graph"] = mesh_graph
        if file is not None:
            body["file"] = str(file)
        if asset is not None:
            body["asset"] = asset
        if params is not None:
            body["params"] = params
        if materials is not None:
            body["materials"] = materials
        return self.request("mesh.validate", body, detail=detail)

    def mesh_define(
        self,
        name: str,
        *,
        mesh_graph: Optional[Dict[str, Any]] = None,
        file: Optional[str | Path] = None,
        materials: Optional[Dict[str, Any]] = None,
        material: Optional[Dict[str, Any]] = None,
        kind: str = "mesh",
        detail: Optional[str] = None,
    ) -> Dict[str, Any]:
        body: Dict[str, Any] = {"name": name, "kind": kind}
        if kind == "material":
            if material is not None:
                body["material"] = material
        else:
            if mesh_graph is not None:
                body["mesh_graph"] = mesh_graph
            if file is not None:
                body["file"] = str(file)
            if materials is not None:
                body["materials"] = materials
        return self.request("mesh.define", body, detail=detail)

    def mesh_list(self, detail: str = "summary") -> Dict[str, Any]:
        return self.request("mesh.list", {}, detail=detail)

    def mesh_inspect(self, name: str, *, kind: str = "mesh", detail: str = "full") -> Dict[str, Any]:
        return self.request("mesh.inspect", {"name": name, "kind": kind}, detail=detail)

    def mesh_delete(self, name: str, *, kind: str = "mesh", force: bool = False,
                    detail: Optional[str] = None) -> Dict[str, Any]:
        return self.request("mesh.delete", {"name": name, "kind": kind, "force": force}, detail=detail)

    def mesh_export(
        self,
        path: str | Path,
        *,
        asset: Optional[str] = None,
        node: Optional[int | str] = None,
        params: Optional[Dict[str, Any]] = None,
        bake_textures: bool = False,
        detail: Optional[str] = None,
    ) -> Dict[str, Any]:
        body: Dict[str, Any] = {"path": str(path), "bake_textures": bake_textures}
        if asset is not None:
            body["asset"] = asset
        if node is not None:
            body["node"] = node
        if params is not None:
            body["params"] = params
        return self.request("mesh.export", body, detail=detail)

    def mesh_sample_field(self, points, *, detail: str = "summary", **params) -> Dict[str, Any]:
        """Sample a field selected by graph_node from a mesh_graph, asset or scene node."""
        return self.request("mesh.sample_field", {"points": points, **params}, detail=detail)

    def mesh_sample_surface(self, points, *, detail: str = "summary", **params) -> Dict[str, Any]:
        """Sample a mesh surface at the requested positions in local or world space."""
        return self.request("mesh.sample_surface", {"points": points, **params}, detail=detail)

    def mesh_diagnose(self, *, detail: str = "summary", **params) -> Dict[str, Any]:
        """Inspect geometry in local space. Check result.passed and result.complete separately from request success."""
        return self.request("mesh.diagnose", params, detail=detail)

    def mesh_preview(self, path: str | Path, *, detail: str = "summary", **params) -> Dict[str, Any]:
        """Write a PNG preview on the engine host."""
        return self.request("mesh.preview", {"path": str(path), **params}, detail=detail)

    def mesh_scatter_instances(
        self, target_node: int | str, count: int, *, expected_revision: Optional[int] = None,
        detail: str = "summary", **params,
    ) -> Dict[str, Any]:
        """Place instances of target_node on a procedural source surface."""
        body = {"target_node": target_node, "count": count, **params}
        return self.request("mesh.scatter_instances", body, detail=detail, expected_revision=expected_revision)

    def instance_query(self, node: int | str, *, detail: str = "summary", **params) -> Dict[str, Any]:
        return self.request("instance.query", {"node": node, **params}, detail=detail)

    def vfx_schema(self, detail: str = "summary", *, module: str | None = None) -> Dict[str, Any]:
        return self.request("vfx.schema", {"module": module} if module is not None else {}, detail=detail)

    def vfx_validate(self, definition: dict, *, detail: str = "summary", raise_on_error: bool = True) -> Dict[str, Any]:
        return self.request("vfx.validate", {"definition": definition}, detail=detail, raise_on_error=raise_on_error)

    def vfx_preview(self, node: int | str, ticks: Sequence[int], out_dir: str | Path, *,
                    layer: str | None = None, screenshot_to_host=None) -> Dict[str, Any]:
        """Capture fixed ticks in a dedicated preview session. Restore playback and layer visibility."""
        return vfx_tools.preview(self, node, ticks, out_dir, layer, screenshot_to_host or self.screenshot)

    vfx_compare = staticmethod(vfx_tools.compare)

    def texture_schema(self, detail: str = "summary", **filters) -> Dict[str, Any]:
        return self.request("texture.schema", filters, detail=detail)

    def texture_wait(self, *, detail: str = "summary", **params) -> Dict[str, Any]:
        """Wait for complete material sets. max_frames bounds a poll that the caller can cancel between calls."""
        # Give the server enough time to deliver its structured timeout/failure.
        wait = params.get("timeout_ms", 15000)
        timeout = max(self.timeout_s, wait / 1000 + 3) if isinstance(wait, (int, float)) else None
        return self.request("texture.wait", params, detail=detail, timeout_s=timeout)

    def texture_configure(self, *, detail: str = "summary", **params) -> Dict[str, Any]:
        """Adjust progressive loading, explicit retry and hard resource limits in dev mode."""
        return self.request("texture.configure", params, detail=detail)

    def texture_bake(self, output_dir: str | Path, *, timeout_s: float = 120, **params) -> Dict[str, Any]:
        """Bake one selected material or shared variant to a verified archive on the engine host."""
        return self.request("texture.bake", {**params, "output_dir": str(output_dir)}, timeout_s=timeout_s)

    def texture_prewarm(self, *, timeout_s: float = 120, **params) -> Dict[str, Any]:
        """Populate the configured local cache for one selected material."""
        return self.request("texture.prewarm", params, timeout_s=timeout_s)

    def texture_preview(
        self, path: Optional[str | Path] = None, *, detail: str = "summary", **params,
    ) -> Dict[str, Any]:
        """Preview a recipe or graph via a host PNG, uv samples, or both."""
        if path is not None:
            params["path"] = str(path)
        return self.request("texture.preview", params, detail=detail)

    def texture_list_recipes(self, detail: str = "summary") -> Dict[str, Any]:
        return self.request("texture.list_recipes", {}, detail=detail)

    def texture_validate(
        self,
        *,
        graph: Optional[Dict[str, Any]] = None,
        recipe: Optional[str] = None,
        graph_node: Optional[str] = None,
        materials: Optional[Dict[str, Any]] = None,
        tileable: bool = True,
        detail: Optional[str] = None,
    ) -> Dict[str, Any]:
        body: Dict[str, Any] = {"tileable": tileable}
        if graph is not None:
            body["graph"] = graph
        if recipe is not None:
            body["recipe"] = recipe
        if graph_node is not None:
            body["graph_node"] = graph_node
        if materials is not None:
            body["materials"] = materials
        return self.request("texture.validate", body, detail=detail)

    def scene_duplicate_node(
        self,
        node: int | str,
        *,
        name: Optional[str] = None,
        parent: Optional[int | str] = None,
        active: Optional[bool] = None,
        tags: Optional[Sequence[str]] = None,
        transform: Optional[Dict[str, Any]] = None,
        components: Optional[Dict[str, Any]] = None,
        expected_revision: Optional[int] = None,
    ) -> Dict[str, Any]:
        params: Dict[str, Any] = {"node": node}
        if name is not None:
            params["name"] = name
        if parent is not None:
            params["parent"] = parent
        for key, value in (("active", active), ("tags", tags), ("transform", transform), ("components", components)):
            if value is not None:
                params[key] = value
        return self.request("scene.duplicate_node", params, expected_revision=expected_revision)

    def scene_reparent_node(
        self,
        node: int | str,
        parent: int | str,
        *,
        keep_world_transform: bool = True,
    ) -> Dict[str, Any]:
        return self.request(
            "scene.reparent_node",
            {"node": node, "parent": parent, "keep_world_transform": keep_world_transform},
        )

    def scene_add_component(
        self,
        node: int | str,
        component_type: str,
        props: Optional[Dict[str, Any]] = None,
    ) -> Dict[str, Any]:
        params: Dict[str, Any] = {"node": node, "type": component_type}
        if props is not None:
            params["props"] = props
        return self.request("scene.add_component", params)

    def scene_remove_component(self, node: int | str, component_type: str) -> Dict[str, Any]:
        return self.request("scene.remove_component", {"node": node, "type": component_type})

    def scene_set(
        self,
        node: int | str,
        *,
        name: Optional[str] = None,
        active: Optional[bool] = None,
        tags: Optional[Sequence[str]] = None,
        transform: Optional[Dict[str, Any]] = None,
        components: Optional[Dict[str, Any]] = None,
        dry_run: bool = False,
        expected_revision: Optional[int] = None,
        raise_on_error: bool = True,
    ) -> Dict[str, Any]:
        params: Dict[str, Any] = {"node": node, "dry_run": dry_run}
        if name is not None:
            params["name"] = name
        if active is not None:
            params["active"] = active
        if tags is not None:
            params["tags"] = list(tags)
        if transform is not None:
            params["transform"] = transform
        if components is not None:
            params["components"] = components
        return self.request(
            "scene.set",
            params,
            expected_revision=expected_revision,
            raise_on_error=raise_on_error,
        )

    def scene_invoke(
        self,
        node: int | str,
        component: str,
        action: str,
        args: Optional[Dict[str, Any]] = None,
    ) -> Dict[str, Any]:
        return self.request(
            "scene.invoke",
            {"node": node, "component": component, "action": action, "args": args or {}},
        )

    def prefab_schema(self, *, detail: str = "summary") -> Dict[str, Any]:
        return self.request("prefab.schema", detail=detail)

    def prefab_inspect(self, node: str | int, *, detail: str = "summary") -> Dict[str, Any]:
        return self.request("prefab.inspect", {"node": node}, detail=detail)

    def prefab_dependents(self, asset: str, *, kind: str, detail: str = "summary") -> Dict[str, Any]:
        return self.request("prefab.dependents", {"asset": asset, "kind": kind}, detail=detail)

    def prefab_validate(
        self, asset: str, *, params: Optional[dict] = None, angles: Optional[dict] = None,
        seed: int = 0, detail: str = "summary",
    ) -> Dict[str, Any]:
        return self.request("prefab.validate", {"asset": asset, "params": params or {},
                                                "angles": angles or {}, "seed": seed}, detail=detail)

    def scene_batch(
        self, ops: List[Dict[str, Any]] | dict | str | Path, *, compact: bool = False,
        expected_revision: Optional[int] = None, raise_on_error: bool = True,
    ) -> Dict[str, Any]:
        """Send one atomic batch. Path arguments refer to UTF-8 files on the client."""
        if isinstance(ops, list):
            # Keep native operations on the fast path, including already expanded templates.
            ops = [normalize_create_node(op) if isinstance(op, dict) and op.get("op") == "create_node" else op
                   for op in ops]
        else:
            ops = scene_operations(ops)
        params: Dict[str, Any] = {"ops": ops}
        if compact:
            params["compact"] = True
        return self.request("scene.batch", params, expected_revision=expected_revision, raise_on_error=raise_on_error)

    def scene_batch_preview(
        self, ops: List[Dict[str, Any]] | dict | str | Path, *, capture: Optional[str | Path] = None,
        include_ui: bool = False, settle_frames: int = 0, check_errors: bool = False,
        compact: bool = True, expected_revision: Optional[int] = None,
        screenshot_to_host=None,
    ) -> Dict[str, Any]:
        """Commit once, optionally step, capture and check new errors. Never replay a committed edit.

        Returns an envelope, including on server rejection or a failed post-commit stage.
        A transport exception during the edit itself leaves its outcome unknown.
        """
        if type(settle_frames) is not int or not 0 <= settle_frames <= 600:
            raise ValueError("settle_frames must be an integer between 0 and 600")
        if include_ui and not capture:
            raise ValueError("include_ui requires a capture path")
        # Validate and expand local operations before issuing any network RPC.
        if isinstance(ops, (str, Path)):
            path = Path(ops)
            expanded_ops = scene_operations(json.loads(path.read_text(encoding="utf-8-sig")), base_dir=path.parent)
        else:
            expanded_ops = scene_operations(ops)
        status = self.status()["result"] if settle_frames or check_errors else {}
        start = time.perf_counter()
        response = self.scene_batch(expanded_ops, compact=compact, expected_revision=expected_revision, raise_on_error=False)
        if not response["ok"]:
            return response
        result = response["result"]
        timing = {"edit": round((time.perf_counter() - start) * 1000, 3)}
        result.update(committed=True, timing_ms=timing)
        failures = []

        def run_stage(name, run):
            before = time.perf_counter()
            try:
                reply = run()
                if reply.get("revision", response["revision"]) != response["revision"]:
                    failures.append({"stage": name, "code": "revision_changed",
                                     "message": "Agent revision changed after the edit."})
                return reply
            except (AuroraAgentError, OSError, ValueError, subprocess.SubprocessError) as exc:
                failures.append({"stage": name, "code": getattr(exc, "code", "stage_failed"), "message": str(exc)})
                return None
            finally:
                timing[name] = round((time.perf_counter() - before) * 1000, 3)

        try:
            if settle_frames:
                step = run_stage("settle", lambda: self.step(settle_frames))
                if step:
                    result["stepped_frames"] = step["result"]["stepped_frames"]
            if capture and not failures:
                shot = run_stage("capture", lambda: (screenshot_to_host or self.screenshot)(capture, include_ui=include_ui))
                if shot:
                    result["capture"] = dict(shot["result"], frame=shot["frame"])
        finally:
            if settle_frames and status["simulation"]["mode"] == "realtime":
                run_stage("resume", self.resume)

        if check_errors:
            logs = run_stage("logs", lambda: self.logs(since_seq=status["latest_log_seq"], min_severity="error"))
            if logs:
                result["errors"] = logs["result"]["count"]
                if result["errors"] or logs.get("truncated"):
                    result["error_logs"] = logs["result"]["entries"]
                    result["logs_truncated"] = logs.get("truncated", False)
                    failures.append({"stage": "logs", "code": "runtime_errors",
                                     "message": "New errors or incomplete log history during preview."})
        if failures:
            result["failures"] = failures
            response.update(ok=False, error=dict(failures[0], hint="Edit committed. Do not resubmit the batch."))
        return response

    def scene_spawn_primitive(
        self,
        primitive: str,
        *,
        name: Optional[str] = None,
        parent: Optional[int | str] = None,
        size: Optional[Sequence[float]] = None,
        segments: Optional[int] = None,
        position: Optional[Sequence[float]] = None,
        rotation_euler_deg: Optional[Sequence[float]] = None,
        scale: Optional[Sequence[float]] = None,
        base_color: Optional[Sequence[float]] = None,
        metallic: Optional[float] = None,
        roughness: Optional[float] = None,
        emissive: Optional[Sequence[float]] = None,
    ) -> Dict[str, Any]:
        params: Dict[str, Any] = {"primitive": primitive}
        if name is not None:
            params["name"] = name
        if parent is not None:
            params["parent"] = parent
        if size is not None:
            params["size"] = list(size)
        if segments is not None:
            params["segments"] = segments
        if position is not None:
            params["position"] = list(position)
        if rotation_euler_deg is not None:
            params["rotation_euler_deg"] = list(rotation_euler_deg)
        if scale is not None:
            params["scale"] = list(scale)
        if base_color is not None:
            params["base_color"] = list(base_color)
        if metallic is not None:
            params["metallic"] = metallic
        if roughness is not None:
            params["roughness"] = roughness
        if emissive is not None:
            params["emissive"] = list(emissive)
        return self.request("scene.spawn_primitive", params)

    def scene_load_model(
        self,
        path: str | Path,
        *,
        node: Optional[int | str] = None,
        name: Optional[str] = None,
        parent: Optional[int | str] = None,
        resolve_local: bool = True,
    ) -> Dict[str, Any]:
        p = str(Path(path).resolve()) if resolve_local else str(path)
        params: Dict[str, Any] = {"path": p}
        if node is not None:
            params["node"] = node
        if name is not None:
            params["name"] = name
        if parent is not None:
            params["parent"] = parent
        return self.request("scene.load_model", params)

    def scene_undo(self) -> Dict[str, Any]:
        return self.request("scene.undo")

    def scene_redo(self) -> Dict[str, Any]:
        return self.request("scene.redo")

    def scene_export(self) -> Dict[str, Any]:
        return self.request("scene.export")

    def scene_save(self, path: str | Path, *, resolve_local: bool = True, finalize: bool = False) -> Dict[str, Any]:
        p = str(Path(path).resolve()) if resolve_local else str(path)
        return self.request("scene.finalize" if finalize else "scene.save", {"path": p})

    def scene_load_async(self, *, path: Optional[str | Path] = None, document: Optional[dict] = None,
                         resolve_local: bool = True, workers: int = 0, max_cpu_bytes: int = 0,
                         expected_revision: Optional[int] = None) -> Dict[str, Any]:
        """Submit a candidate. Poll by id to distinguish submission from a committed load."""
        if (path is None) == (document is None):
            raise ValueError("Pass exactly one path or document")
        params = {"document": document} if document is not None else {
            "path": str(Path(path).resolve()) if resolve_local else str(path)}
        return self.request("scene.load_async", {**params, "workers": workers, "max_cpu_bytes": max_cpu_bytes},
                            expected_revision=expected_revision)

    def scene_load_status(self, load_id: Optional[int] = None) -> Dict[str, Any]:
        return self.request("scene.load_status", {} if load_id is None else {"id": load_id})

    def scene_load_cancel(self, load_id: int) -> Dict[str, Any]:
        return self.request("scene.load_cancel", {"id": load_id})

    def scene_load_wait(self, load_id: int, timeout_s: float = 120) -> Dict[str, Any]:
        """Wait on the client without stepping the game. A timeout leaves the job running."""
        deadline = time.monotonic() + timeout_s
        while True:
            response = self.scene_load_status(load_id)
            if response["result"]["finished"]:
                return response
            if time.monotonic() >= deadline:
                raise AuroraAgentError("timeout", f"Still waiting for scene load {load_id}")
            time.sleep(.02)

    def scene_load(
        self,
        *,
        path: Optional[str | Path] = None,
        document: Optional[Dict[str, Any]] = None,
        resolve_local: bool = True,
    ) -> Dict[str, Any]:
        params: Dict[str, Any] = {}
        if document is not None:
            params["document"] = document
        elif path is not None:
            params["path"] = str(Path(path).resolve()) if resolve_local else str(path)
        return self.request("scene.load", params)


_MAX_RESPONSE_BYTES = 64 * 1024 * 1024


class AuroraPipeClient(AuroraAgentClient):
    """Client for a running AuroraEngine process listening on a Windows Named Pipe."""

    def __init__(self, pipe_name: str, timeout_s: float = 35.0, *,
                 verify_server: Optional[Callable[[int], None]] = None) -> None:
        self.pipe_name = pipe_name
        self.pipe_path = rf"\\.\pipe\{pipe_name}"
        self.verify_server = verify_server
        super().__init__(pipe_name, timeout_s=timeout_s)

    @staticmethod
    def _complete(operation: Any, error: int, deadline: float) -> int:
        import _winapi as win

        try:
            if error not in (0, win.ERROR_IO_PENDING):
                raise OSError(f"Named pipe operation failed (Windows error {error})")
            if error == win.ERROR_IO_PENDING:
                timeout_ms = min(math.ceil(_remaining(deadline) * 1000), 0xFFFFFFFE)
                if win.WaitForSingleObject(operation.event, timeout_ms) != win.WAIT_OBJECT_0:
                    raise TimeoutError("Named pipe I/O deadline expired")
        except BaseException:
            operation.cancel()
            # Release the overlapped buffer only after cancellation has completed.
            try:
                operation.GetOverlappedResult(True)
            except OSError:
                pass
            raise
        count, error = operation.GetOverlappedResult(True)
        if error:
            raise OSError(f"Named pipe operation failed (Windows error {error})")
        return count

    def _send_raw(self, raw_request: bytes, timeout_s: float) -> bytes:
        if os.name != "nt":
            raise AuroraAgentError("unsupported_platform", "Named pipes require Windows.")
        import _winapi as win

        deadline = time.monotonic() + timeout_s
        try:
            pipe = win.CreateFile(self.pipe_path, win.GENERIC_READ | win.GENERIC_WRITE, 0, win.NULL,
                                  win.OPEN_EXISTING, win.FILE_FLAG_OVERLAPPED, win.NULL)
        except OSError as exc:
            if isinstance(exc, FileNotFoundError) or getattr(exc, "winerror", None) == win.ERROR_PIPE_BUSY:
                raise _ConnectRetry(str(exc)) from exc
            raise
        try:
            if self.verify_server:
                self.verify_server(pipe)
            view = memoryview(raw_request)
            offset = 0
            while offset < len(view):
                operation, error = win.WriteFile(pipe, view[offset:].tobytes(), overlapped=True)
                written = self._complete(operation, error, deadline)
                if written <= 0:
                    raise OSError("Incomplete named pipe write")
                offset += written
            response = bytearray()
            while True:
                _remaining(deadline)
                operation, error = win.ReadFile(pipe, 65536, overlapped=True)
                if not self._complete(operation, error, deadline):
                    raise OSError("Named pipe closed before end of reply")
                data = operation.getbuffer()
                nl = data.find(b"\n")
                if nl >= 0:
                    if len(response) + nl > _MAX_RESPONSE_BYTES:
                        raise OSError("Named pipe reply exceeded maximum size")
                    response.extend(data[:nl])
                    return bytes(response)
                if len(response) + len(data) > _MAX_RESPONSE_BYTES:
                    raise OSError("Named pipe reply exceeded maximum size")
                response.extend(data)
        finally:
            win.CloseHandle(pipe)


class AuroraTcpClient(AuroraAgentClient):
    """Client for a running AuroraEngine process reached over TCP (e.g. via adb forward)."""

    def __init__(self, host: str = "127.0.0.1", port: int = 0, timeout_s: float = 35.0) -> None:
        self.host = host
        self.port = port
        super().__init__(f"{host}:{port}", timeout_s=timeout_s)

    def _send_raw(self, raw_request: bytes, timeout_s: float) -> bytes:
        deadline = time.monotonic() + timeout_s
        try:
            sock = socket.create_connection((self.host, self.port), timeout=timeout_s)
        except (ConnectionRefusedError, TimeoutError) as exc:
            raise _ConnectRetry(str(exc)) from exc
        with sock:
            sock.settimeout(_remaining(deadline))
            sock.sendall(raw_request)
            chunks: List[bytes] = []
            total = 0
            while True:
                sock.settimeout(_remaining(deadline))
                data = sock.recv(65536)
                if not data:
                    raise OSError("TCP connection closed before end of reply")
                nl_idx = data.find(b"\n")
                if nl_idx >= 0:
                    total += nl_idx
                    if total > _MAX_RESPONSE_BYTES:
                        raise OSError("TCP reply exceeded maximum size")
                    chunks.append(data[:nl_idx])
                    return b"".join(chunks)
                total += len(data)
                if total > _MAX_RESPONSE_BYTES:
                    raise OSError("TCP reply exceeded maximum size")
                chunks.append(data)


def resolve_adb_executable(repo_root: Optional[Path] = None) -> str:
    """Locate adb.exe using PATH, android/local.properties, env vars, or default Windows path."""
    found = shutil.which("adb")
    if found:
        return found

    if repo_root is None:
        repo_root = Path(__file__).resolve().parents[2]
    local_props = repo_root / "android" / "local.properties"
    if local_props.is_file():
        for line in local_props.read_text(encoding="utf-8", errors="ignore").splitlines():
            stripped = line.strip()
            if stripped.startswith("sdk.dir"):
                parts = stripped.split("=", 1)
                if len(parts) == 2:
                    sdk_dir = parts[1].strip().replace(r"\:", ":").replace(r"\\", "\\")
                    candidate = Path(sdk_dir) / "platform-tools" / "adb.exe"
                    if candidate.is_file():
                        return str(candidate)

    for env_key in ("ANDROID_SDK_ROOT", "ANDROID_HOME"):
        val = os.environ.get(env_key)
        if val:
            candidate = Path(val) / "platform-tools" / "adb.exe"
            if candidate.is_file():
                return str(candidate)

    fallback = Path(r"D:\develop\AndroidSdk\platform-tools\adb.exe")
    if fallback.is_file():
        return str(fallback)

    raise FileNotFoundError(
        "Cannot locate adb.exe. Add Android SDK platform-tools to PATH or configure android/local.properties."
    )


def _pick_free_local_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return int(sock.getsockname()[1])


class AndroidAdbSession:
    """Context manager that forwards an Android abstract Unix socket over ADB and connects AuroraTcpClient."""

    def __init__(
        self,
        *,
        serial: Optional[str] = None,
        package: str = "com.gaengine.app",
        activity: str = ".MainActivity",
        socket_name: str = "aurora_agent",
        agent_mode: str = "dev",
        demo: Optional[str] = None,
        clear_logs: bool = True,
        launch: bool = True,
        force_stop: bool = True,
        wait_surface_ready: bool = True,
        startup_timeout_s: float = 35.0,
        local_port: Optional[int] = None,
        adb_path: Optional[str] = None,
    ) -> None:
        self.serial = serial
        self.package = package
        self.activity = activity
        self.socket_name = socket_name
        self.agent_mode = agent_mode
        self.demo = demo
        self.clear_logs = clear_logs
        self.launch = launch
        self.force_stop = force_stop
        self.wait_surface_ready = wait_surface_ready
        self.startup_timeout_s = startup_timeout_s
        self.adb = adb_path or resolve_adb_executable()
        self.local_port = local_port or _pick_free_local_port()
        self.client = AuroraTcpClient("127.0.0.1", self.local_port, timeout_s=startup_timeout_s)
        self._forward_created = False
        self._agent_output_dir: Optional[str] = None

    def _adb_base(self) -> List[str]:
        args = [self.adb]
        if self.serial:
            args.extend(["-s", self.serial])
        return args

    def _run_adb(self, *args: str, check: bool = True, timeout_s: float = 30.0) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            self._adb_base() + list(args),
            check=check,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=timeout_s,
        )

    def clear_logcat(self) -> None:
        self._run_adb("logcat", "-c", check=False, timeout_s=10.0)

    def read_logcat(self, filter_spec: Sequence[str] = ("GaEngine:V", "vulkan:V", "VulkanValidation:V", "AndroidRuntime:E", "*:S")) -> str:
        proc = self._run_adb("logcat", "-d", *filter_spec, check=False, timeout_s=15.0)
        return (proc.stdout or "") + (proc.stderr or "")

    def start(self) -> AuroraTcpClient:
        self._run_adb("forward", f"tcp:{self.local_port}", f"localabstract:{self.socket_name}")
        self._forward_created = True
        try:
            if self.launch:
                if self.clear_logs:
                    self.clear_logcat()
                self._run_adb("shell", "input", "keyevent", "KEYCODE_WAKEUP", check=False, timeout_s=10.0)
                self._run_adb("shell", "wm", "dismiss-keyguard", check=False, timeout_s=10.0)
                if self.force_stop:
                    self._run_adb("shell", "am", "force-stop", self.package, check=False, timeout_s=10.0)
                    time.sleep(0.25)
                self._run_adb(
                    "shell", "am", "start", "-W",
                    "-n", f"{self.package}/{self.activity}",
                    "--es", "agent_mode", self.agent_mode,
                    "--es", "agent_socket", self.socket_name,
                    *(["--es", "demo", self.demo] if self.demo else []),
                    timeout_s=25.0,
                )

            deadline = time.monotonic() + self.startup_timeout_s
            last_error: Optional[Any] = None
            while time.monotonic() < deadline:
                try:
                    resp = self.client.request("agent.status", timeout_s=1.0, raise_on_error=False)
                    if resp.get("ok") is True:
                        host = (resp.get("result") or {}).get("host") or {}
                        self._agent_output_dir = host.get("agent_output_dir")
                        if not self.wait_surface_ready or host.get("surface_ready") is True:
                            return self.client
                        last_error = f"surface_ready={host.get('surface_ready')}"
                    else:
                        last_error = resp
                except AuroraAgentError as exc:
                    last_error = exc
                time.sleep(0.15)

            logcat_tail = self.read_logcat()[-1500:]
            raise AuroraAgentError(
                "startup_timeout",
                f"Android agent socket '{self.socket_name}' not ready within {self.startup_timeout_s}s: "
                f"{last_error}\nlogcat:\n{logcat_tail}",
            )
        except BaseException:
            self.stop()
            raise

    def _remote_output_path(self, filename: str) -> str:
        if not self._agent_output_dir:
            status = self.client.status()
            host = (status.get("result") or {}).get("host") or {}
            self._agent_output_dir = host.get("agent_output_dir")
        if self._agent_output_dir:
            return posixpath.join(self._agent_output_dir.rstrip("/"), filename)
        return filename

    def pull_file(self, remote_path: str, local_path: str | Path) -> Path:
        dest = Path(local_path).resolve()
        dest.parent.mkdir(parents=True, exist_ok=True)

        proc = subprocess.run(
            self._adb_base() + ["exec-out", "run-as", self.package, "cat", remote_path],
            capture_output=True,
            timeout=30.0,
        )
        if proc.returncode == 0 and proc.stdout:
            dest.write_bytes(proc.stdout)
            return dest

        pull = self._run_adb("pull", remote_path, str(dest), check=False, timeout_s=30.0)
        if pull.returncode == 0 and dest.is_file() and dest.stat().st_size > 0:
            return dest

        raise AuroraAgentError(
            "pull_failed",
            f"Failed to pull '{remote_path}' from Android device: "
            f"run-as rc={proc.returncode} err={proc.stderr.decode('utf-8', 'replace').strip()}; "
            f"adb pull rc={pull.returncode} out={(pull.stdout + pull.stderr).strip()}",
        )

    def screenshot_to_host(self, local_path: str | Path, *, include_ui: bool = False) -> Dict[str, Any]:
        dest = Path(local_path).resolve()
        remote_name = f"shot_{uuid.uuid4().hex[:10]}_{dest.name}"
        remote_path = self._remote_output_path(remote_name)
        resp = self.client.screenshot(remote_path, include_ui=include_ui, resolve_local=False)
        actual_remote = (resp.get("result") or {}).get("output") or remote_path
        self.pull_file(actual_remote, dest)
        resp["result"]["local_output"] = str(dest)
        return resp

    def dump_pass_target_to_host(
        self,
        pass_index: int,
        local_path: str | Path,
        *,
        attachment: str = "color",
    ) -> Dict[str, Any]:
        dest = Path(local_path).resolve()
        remote_name = f"rhi_{uuid.uuid4().hex[:10]}_{dest.name}"
        remote_path = self._remote_output_path(remote_name)
        resp = self.client.rhi_dump_pass_target(pass_index, remote_path, attachment=attachment, resolve_local=False)
        actual_remote = (resp.get("result") or {}).get("output") or remote_path
        self.pull_file(actual_remote, dest)
        resp["result"]["local_output"] = str(dest)
        return resp

    def stop(self) -> None:
        if self._forward_created:
            self._run_adb("forward", "--remove", f"tcp:{self.local_port}", check=False, timeout_s=10.0)
            self._forward_created = False

    def __enter__(self) -> AuroraTcpClient:
        return self.start()

    def __exit__(self, exc_type: Any, exc: Any, tb: Any) -> None:
        self.stop()


def resolve_hdc_executable() -> str:
    """Locate hdc.exe using PATH, DEVECO_HOME, or standard DevEco Studio install directories."""
    found = shutil.which("hdc")
    if found:
        return found

    candidates: List[Path] = []
    deveco = os.environ.get("DEVECO_HOME")
    if deveco:
        candidates.append(Path(deveco) / "sdk" / "default" / "openharmony" / "toolchains" / "hdc.exe")
    for root in (
        Path(r"E:\Program Files\DevEco Studio"),
        Path(r"D:\Program Files\DevEco Studio"),
        Path(r"C:\Program Files\DevEco Studio"),
    ):
        candidates.append(root / "sdk" / "default" / "openharmony" / "toolchains" / "hdc.exe")

    for candidate in candidates:
        if candidate.is_file():
            return str(candidate)

    raise FileNotFoundError(
        "Cannot locate hdc.exe. Add OpenHarmony toolchains to PATH or set DEVECO_HOME."
    )


def _normalize_ohos_socket_spec(socket_spec: str) -> str:
    spec = socket_spec.strip()
    if not spec:
        return "localabstract:aurora_agent"
    if ":" not in spec:
        return f"localabstract:{spec}"
    return spec


class HarmonyHdcSession:
    """Context manager that forwards a HarmonyOS agent socket over HDC and connects AuroraTcpClient."""

    def __init__(
        self,
        *,
        serial: Optional[str] = None,
        bundle: str = "com.gaengine.fbxviewer",
        ability: str = "EntryAbility",
        socket_spec: str = "tcp:19801",
        agent_mode: str = "dev",
        launch: bool = True,
        force_stop: bool = True,
        wait_surface_ready: bool = True,
        startup_timeout_s: float = 35.0,
        local_port: Optional[int] = None,
        hdc_path: Optional[str] = None,
    ) -> None:
        self.serial = serial
        self.bundle = bundle
        self.ability = ability
        self.socket_spec = _normalize_ohos_socket_spec(socket_spec)
        self.agent_mode = agent_mode
        self.launch = launch
        self.force_stop = force_stop
        self.wait_surface_ready = wait_surface_ready
        self.startup_timeout_s = startup_timeout_s
        self.hdc = hdc_path or resolve_hdc_executable()
        self.local_port = local_port or _pick_free_local_port()
        self.client = AuroraTcpClient("127.0.0.1", self.local_port, timeout_s=startup_timeout_s)
        self._forward_created = False
        self._agent_output_dir: Optional[str] = None

    def _hdc_base(self) -> List[str]:
        args = [self.hdc]
        if self.serial:
            args.extend(["-t", self.serial])
        return args

    def _run_hdc(self, *args: str, check: bool = True, timeout_s: float = 30.0) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            self._hdc_base() + list(args),
            check=check,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=timeout_s,
        )

    def clear_hilog(self) -> None:
        self._run_hdc("shell", "hilog -r", check=False, timeout_s=10.0)

    def read_hilog(self, tag: str = "GaEngine") -> str:
        proc = self._run_hdc("shell", f"hilog -x -T {tag}", check=False, timeout_s=15.0)
        return (proc.stdout or "") + (proc.stderr or "")

    def start(self) -> AuroraTcpClient:
        self._run_hdc("fport", f"tcp:{self.local_port}", self.socket_spec)
        self._forward_created = True
        try:
            if self.launch:
                self.clear_hilog()
                self._run_hdc("shell", "power-shell wakeup", check=False, timeout_s=10.0)
                if self.force_stop:
                    self._run_hdc("shell", f"aa force-stop {self.bundle}", check=False, timeout_s=10.0)
                    time.sleep(0.3)
                self._run_hdc(
                    "shell",
                    f"aa start -a {self.ability} -b {self.bundle} "
                    f"--ps agent_mode {self.agent_mode} --ps agent_socket {self.socket_spec}",
                    timeout_s=25.0,
                )

            deadline = time.monotonic() + self.startup_timeout_s
            last_error: Optional[Any] = None
            while time.monotonic() < deadline:
                try:
                    resp = self.client.request("agent.status", timeout_s=1.0, raise_on_error=False)
                    if resp.get("ok") is True:
                        host = (resp.get("result") or {}).get("host") or {}
                        self._agent_output_dir = host.get("agent_output_dir")
                        if not self.wait_surface_ready or host.get("surface_ready") is True:
                            return self.client
                        last_error = f"surface_ready={host.get('surface_ready')}"
                    else:
                        last_error = resp
                except AuroraAgentError as exc:
                    last_error = exc
                time.sleep(0.15)

            hilog_tail = self.read_hilog()[-2000:]
            raise AuroraAgentError(
                "startup_timeout",
                f"HarmonyOS agent socket '{self.socket_spec}' not ready within {self.startup_timeout_s}s: "
                f"{last_error}\nhilog:\n{hilog_tail}",
            )
        except BaseException:
            self.stop()
            raise

    def _remote_output_path(self, filename: str) -> str:
        if not self._agent_output_dir:
            status = self.client.status()
            host = (status.get("result") or {}).get("host") or {}
            self._agent_output_dir = host.get("agent_output_dir")
        if self._agent_output_dir:
            return posixpath.join(self._agent_output_dir.rstrip("/"), filename)
        return filename

    def pull_file(self, remote_path: str, local_path: str | Path) -> Path:
        dest = Path(local_path).resolve()
        dest.parent.mkdir(parents=True, exist_ok=True)
        if dest.exists():
            dest.unlink()

        rel_sandbox = remote_path.lstrip("/")
        if rel_sandbox.startswith("data/storage/el2/base/"):
            rel_sandbox = rel_sandbox[len("data/storage/el2/base/"):]

        attempts = [
            ["file", "recv", "-b", self.bundle, rel_sandbox, str(dest)],
            ["file", "recv", "-b", self.bundle, remote_path.lstrip("/"), str(dest)],
        ]
        if remote_path.startswith("/data/storage/el2/base/"):
            mapped = "/data/app/el2/100/base/" + self.bundle + "/" + remote_path[len("/data/storage/el2/base/"):]
            attempts.append(["file", "recv", mapped, str(dest)])
        attempts.append(["file", "recv", remote_path, str(dest)])

        errors: List[str] = []
        for args in attempts:
            proc = self._run_hdc(*args, check=False, timeout_s=30.0)
            if proc.returncode == 0 and dest.is_file() and dest.stat().st_size > 0:
                return dest
            errors.append(f"{' '.join(args[:4])} rc={proc.returncode} out={(proc.stdout + proc.stderr).strip()}")

        raise AuroraAgentError(
            "pull_failed",
            f"Failed to pull '{remote_path}' from HarmonyOS device: {'; '.join(errors)}",
        )

    def screenshot_to_host(self, local_path: str | Path, *, include_ui: bool = False) -> Dict[str, Any]:
        dest = Path(local_path).resolve()
        remote_name = f"shot_{uuid.uuid4().hex[:10]}_{dest.name}"
        remote_path = self._remote_output_path(remote_name)
        resp = self.client.screenshot(remote_path, include_ui=include_ui, resolve_local=False)
        actual_remote = (resp.get("result") or {}).get("output") or remote_path
        self.pull_file(actual_remote, dest)
        resp["result"]["local_output"] = str(dest)
        return resp

    def dump_pass_target_to_host(
        self,
        pass_index: int,
        local_path: str | Path,
        *,
        attachment: str = "color",
    ) -> Dict[str, Any]:
        dest = Path(local_path).resolve()
        remote_name = f"rhi_{uuid.uuid4().hex[:10]}_{dest.name}"
        remote_path = self._remote_output_path(remote_name)
        resp = self.client.rhi_dump_pass_target(pass_index, remote_path, attachment=attachment, resolve_local=False)
        actual_remote = (resp.get("result") or {}).get("output") or remote_path
        self.pull_file(actual_remote, dest)
        resp["result"]["local_output"] = str(dest)
        return resp

    def stop(self) -> None:
        if self._forward_created:
            self._run_hdc("fport", "rm", f"tcp:{self.local_port}", self.socket_spec, check=False, timeout_s=10.0)
            self._forward_created = False

    def __enter__(self) -> AuroraTcpClient:
        return self.start()

    def __exit__(self, exc_type: Any, exc: Any, tb: Any) -> None:
        self.stop()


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
        log_dir: Optional[str | Path] = None,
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
        self.log_dir = Path(log_dir).resolve() if log_dir else None
        self.ready_status: Dict[str, Any] = {}
        self.process: Optional[subprocess.Popen[str]] = None
        self.exit_code: Optional[int] = None
        self._stdout_file: Optional[Any] = None
        self._stderr_file: Optional[Any] = None
        self._cached_output: Optional[tuple[str, str]] = None

    def _close_output_files(self) -> None:
        for attr in ("_stdout_file", "_stderr_file"):
            handle = getattr(self, attr)
            if handle is not None:
                try:
                    handle.close()
                except OSError:
                    pass
                setattr(self, attr, None)

    def start(self) -> AuroraPipeClient:
        import tempfile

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

        self._cached_output = None
        self._close_output_files()
        if self.log_dir:
            self.log_dir.mkdir(parents=True, exist_ok=True)
            stdout_fh = (self.log_dir / "stdout.log").open("wb")
            stderr_fh = (self.log_dir / "stderr.log").open("wb")
            self._stdout_file = stdout_fh
            self._stderr_file = stderr_fh
        else:
            # Use temporary files instead of PIPE so chatty processes (e.g. Vulkan validation) cannot deadlock.
            stdout_fh = tempfile.TemporaryFile(mode="w+b")
            stderr_fh = tempfile.TemporaryFile(mode="w+b")
            self._stdout_file = stdout_fh
            self._stderr_file = stderr_fh

        try:
            self.process = subprocess.Popen(
                cmd,
                cwd=str(self.cwd),
                stdin=subprocess.DEVNULL,
                stdout=stdout_fh,
                stderr=stderr_fh,
                creationflags=subprocess.CREATE_NEW_PROCESS_GROUP if self.log_dir and os.name == "nt" else 0,
            )
            if self.log_dir:
                self._close_output_files()

            deadline = time.monotonic() + self.startup_timeout_s
            last_error: Optional[BaseException] = None
            while time.monotonic() < deadline:
                if self.process.poll() is not None:
                    stdout, stderr = self.read_output()
                    raise AuroraAgentError(
                        "process_exited",
                        f"Process exited before agent pipe was ready (code {self.process.returncode}). "
                        f"stderr={stderr.strip()[-2048:]} stdout={stdout.strip()[-2048:]}",
                    )
                try:
                    resp = self.client.request("agent.status", timeout_s=0.5, raise_on_error=False)
                    if resp.get("ok") is True:
                        self.ready_status = resp
                        return self.client
                    last_error = RuntimeError(str(resp))
                except AuroraAgentError as exc:
                    if exc.code not in ("connect_timeout", "io_timeout", "transport_error", "empty_reply"):
                        raise
                    last_error = exc
                    time.sleep(0.05)

            raise AuroraAgentError(
                "startup_timeout",
                f"Agent pipe '{self.pipe_name}' was not ready within {self.startup_timeout_s}s: {last_error}",
            )
        except BaseException:
            self.stop(force=True)
            raise

    def stop(self, *, force: bool = False, wait_s: float = 5.0) -> Optional[int]:
        if not self.process:
            self._close_output_files()
            return self.exit_code
        if self.process.poll() is None and not force:
            try:
                resp = self.client.request("sim.quit", timeout_s=3.0, raise_on_error=False)
                quitting = bool(resp.get("ok"))
            except AuroraAgentError:
                # Older hosts can close the pipe before acknowledging an accepted quit.
                quitting = True
            try:
                if quitting:
                    self.process.wait(timeout=wait_s)
            except subprocess.TimeoutExpired:
                pass
        if self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=3.0)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait(timeout=3.0)
        self.exit_code = self.process.returncode
        if self._cached_output is None and not self.log_dir and (self._stdout_file or self._stderr_file):
            self._cached_output = self._read_temp_files()
        self._close_output_files()
        return self.exit_code

    def _read_temp_files(self) -> tuple[str, str]:
        parts = []
        for fh in (self._stdout_file, self._stderr_file):
            if fh is None:
                parts.append("")
                continue
            try:
                fh.flush()
                fh.seek(0)
                parts.append(fh.read().decode("utf-8", errors="replace"))
            except OSError:
                parts.append("")
        return parts[0], parts[1]

    def read_output(self) -> tuple[str, str]:
        if self._cached_output is not None:
            return self._cached_output
        if not self.process or self.process.poll() is None:
            return "", ""
        if self.log_dir:
            self._cached_output = (
                (self.log_dir / "stdout.log").read_text(encoding="utf-8", errors="replace"),
                (self.log_dir / "stderr.log").read_text(encoding="utf-8", errors="replace"),
            )
            return self._cached_output
        self._cached_output = self._read_temp_files()
        self._close_output_files()
        return self._cached_output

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


def decode_png_rgb(path: str | Path, *, rows: Optional[Tuple[int, int]] = None) -> Tuple[int, int, bytes]:
    """Decode an 8-bit non-interlaced RGB or RGBA PNG using only the standard library.

    Return (original_width, original_height, packed_rgb). By default all rows
    are returned. With rows=(first, end), packed_rgb contains only those full
    scanlines, top to bottom, with 0 <= first < end <= original_height.
    """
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

    if rows is not None and (not isinstance(rows, tuple) or len(rows) != 2
                             or any(type(v) is not int for v in rows) or not 0 <= rows[0] < rows[1] <= height):
        raise ValueError(f"Expected rows=(first, end) with 0 <= first < end <= {height}, got {rows!r}")
    first, end = (0, height) if rows is None else rows
    bpp = 3 if color_type == 2 else 4
    stride = width * bpp
    raw = zlib.decompress(b"".join(idat_parts))
    if len(raw) != height * (stride + 1):
        raise ValueError(f"Invalid PNG scanline data length: {path}")
    # None and Sub do not reference the preceding row. Walk back to the
    # nearest independent scanline before reconstructing the requested band.
    start = first
    while start and raw[start * (stride + 1)] not in (0, 1):
        start -= 1
    prev = bytearray(stride)
    rgb = bytearray()
    offset = start * (stride + 1)

    for y in range(start, end):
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

        prev = row
        if y >= first:
            if bpp == 4:
                row = row.copy()  # Keep prev in RGBA for the next predictor.
                del row[3::4]
            rgb.extend(row)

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
