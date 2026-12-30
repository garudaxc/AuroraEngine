"""CLI wrapper and automated verification runner for AuroraEngine AgentServer (Windows + Android)."""

from __future__ import annotations

import argparse
import json
import math
import os
import subprocess
import sys
from contextlib import nullcontext
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

import agent_sessions
from aurora_client import (
    AndroidAdbSession,
    AuroraAgentClient,
    AuroraAgentError,
    AuroraPipeClient,
    AuroraSession,
    AuroraTcpClient,
    HarmonyHdcSession,
    compare_png,
    normalize_create_node,
    scene_operations,
)
from verify_demo import SCENARIOS, run_demo_suite
from playthrough_suite import (
    run_android_fbxviewer_suite,
    run_character_playthrough,
    run_cross_backend_diff_suite,
    run_fbxviewer_playthrough,
    run_harmonyos_fbxviewer_suite,
    run_rhi_diagnostics_suite,
)


def _print_json(data: Dict[str, Any]) -> None:
    print(json.dumps(data, ensure_ascii=False, indent=2))


def _help_tree() -> Dict[str, Any]:
    return {
        "name": "aurora_cli",
        "version": "0.3.0",
        "transports": {
            "pipe": "--pipe <name> (Windows Named Pipe)",
            "session": "--session <name> (saved Windows session)",
            "tcp": "--tcp <host:port> (Direct TCP / adb or hdc forward)",
            "android": "--android [--serial <id>] [--socket aurora_agent] [--package com.gaengine.app]",
            "harmonyos": "--harmonyos [--serial <id>] [--socket tcp:19801|localabstract:aurora_agent] [--bundle com.gaengine.fbxviewer]",
        },
        "commands": {
            "help": "Print CLI capability tree (--tree --json).",
            "session": "Start, attach, list, inspect, detach or stop Windows sessions across CLI invocations.",
            "capabilities": "Query running engine agent.capabilities.",
            "status": "Query running engine agent.status.",
            "cmd": "Send an arbitrary agent command envelope.",
            "step": "Pause and step simulation deterministically by N frames.",
            "logs": "Query structured in-memory log ring buffer.",
            "profiler": "Fetch structured profiler snapshot (--startup for startup timings).",
            "startup-bench": "Run automated FBXViewer startup timing benchmark matrix.",
            "screenshot": "Capture current rendered frame to PNG with basic image stats.",
            "inspect": "List or query runtime inspect nodes.",
            "wait-until": "Pause and step until an inspect condition matches.",
            "checkpoint": "Save, restore, or list checkpoints.",
            "input": "Schedule injected key/mouse/touch input or clear.",
            "diff-png": "Compare two PNG images (MAE/PSNR/changed_ratio).",
            "rhi": "Capture RHI frame model, inspect draws/dispatches, dump pass targets, or pick pixels.",
            "asset": "Ingest scanned assets offline or query/inspect/recommend/reload/validate/patch catalog assets.",
            "audio": "Ingest and package local sounds, inspect playback, control voices and export WAV.",
            "motion": "Inspect, preview, drive and query motion events in a mounted runtime.",
            "terrain": "Inspect, sample, configure recipe, sculpt, or flush CDLOD terrain nodes.",
            "physics": "Inspect Jolt physics status, raycast, shape sweep, or multi-point drop-to-ground placement.",
            "mesh": "Schema, validate, diagnose, define, list, inspect, delete, export GLB, sample-field, sample-surface, preview PNG, scatter-instances.",
            "texture": "Schema, list-recipes, validate graph/materials, preview PNG or UV samples.",
            "vfx": "Discover and validate ParticleEffect assets, preview ticks and compare reference frames offline.",
            "instance": "Query a node's instances with --node, --offset and --limit.",
            "scene": "Query, duplicate, export-template, expand offline, or batch --file FILE [--capture PNG --check-errors].",
            "render": "Query profile, capabilities, lights, node-status, material-status, visibility or stats.",
            "renderdoc": "Check capture status or queue RDC files on a Windows session launched with --renderdoc.",
            "camera": "Project, screen-ray, unproject, screen-bounds or frustum using the rendered viewport.",
            "verify": "Run verification suites (smoke | playthrough | demo | mobile-preview | rhi | cross-backend | android | android-character | harmonyos | all).",
            "smoke-fbx": "Run end-to-end Phase 0 verification against FBXViewer.",
        },
    }


def _parse_float_vec(raw: str, dims: int, label: str) -> List[float]:
    text = raw.strip()
    if text.startswith("["):
        vals = json.loads(text)
    else:
        vals = [float(part.strip()) for part in text.split(",") if part.strip()]
    if not isinstance(vals, list) or len(vals) != dims or not all(isinstance(v, (int, float)) for v in vals):
        raise ValueError(f"{label} must have {dims} numeric components (e.g. {'0,0' if dims == 2 else '0,0,0'})")
    return [float(v) for v in vals]


def _parse_points_arg(raw: str, dims: int, label: str) -> List[List[float]]:
    text = raw.strip()
    if text.startswith("["):
        pts = json.loads(text)
        if not isinstance(pts, list) or not pts:
            raise ValueError(f"{label} must be a non-empty list of points")
        out: List[List[float]] = []
        for p in pts:
            if not isinstance(p, list) or len(p) < dims:
                raise ValueError(f"Each point in {label} must have at least {dims} numbers")
            out.append([float(v) for v in p[:dims]])
        return out
    parts = [seg.strip() for seg in text.split(";") if seg.strip()]
    if not parts:
        raise ValueError(f"{label} must contain at least one point")
    return [_parse_float_vec(seg, dims, label) for seg in parts]


def _load_optional_json_object(payload_str: Optional[str], file_path: Optional[str]) -> Dict[str, Any]:
    if payload_str is not None:
        obj = json.loads(payload_str)
    elif file_path is not None:
        text = sys.stdin.read() if file_path == "-" else Path(file_path).read_text(encoding="utf-8")
        obj = json.loads(text)
    else:
        return {}
    if not isinstance(obj, dict):
        raise ValueError("JSON payload must be an object")
    return obj


def _assert(cond: bool, message: str) -> None:
    if not cond:
        raise AssertionError(message)


def _add_target_args(p: argparse.ArgumentParser, *, required: bool = True) -> None:
    grp = p.add_mutually_exclusive_group(required=required)
    grp.add_argument("--session", help="Saved Windows agent session name")
    grp.add_argument("--pipe", help="Windows Named Pipe name")
    grp.add_argument("--tcp", help="TCP endpoint host:port")
    grp.add_argument("--android", action="store_true", help="Attach to running Android app via adb forward")
    grp.add_argument("--harmonyos", action="store_true", help="Attach to running HarmonyOS app via hdc fport")
    p.add_argument("--serial", help="Device serial (with --android or --harmonyos)")
    p.add_argument("--package", default="com.gaengine.app", help="Android package name (with --android)")
    p.add_argument("--bundle", default="com.gaengine.fbxviewer", help="HarmonyOS bundle name (with --harmonyos)")
    p.add_argument("--socket", help="Mobile agent socket endpoint (Android default: aurora_agent; HarmonyOS default: tcp:19801)")


def _resolve_asset_ingest_exe(explicit: Optional[Path]) -> Path:
    if explicit is not None:
        resolved = explicit.resolve()
        if not resolved.is_file():
            raise FileNotFoundError(f"AssetIngest executable not found: {resolved}")
        return resolved
    env_exe = os.environ.get("AURORA_ASSET_INGEST_EXE")
    if env_exe and Path(env_exe).is_file():
        return Path(env_exe).resolve()
    repo_root = Path(__file__).resolve().parents[2]
    candidates = (
        repo_root / "Binaries" / "AssetIngest-vk-release" / "AssetIngest.exe",
        repo_root / "Binaries" / "AssetIngest-dx11-release" / "AssetIngest.exe",
        repo_root / "Binaries" / "AssetIngest-vk-debug" / "AssetIngest.exe",
        repo_root / "Binaries" / "AssetIngest-dx11-debug" / "AssetIngest.exe",
        repo_root / "Binaries" / "Tests-vk-debug" / "AssetIngest.exe",
        repo_root / "Binaries" / "Tests-dx11-debug" / "AssetIngest.exe",
    )
    for cand in candidates:
        if cand.is_file():
            return cand
    raise FileNotFoundError(
        "AssetIngest.exe not found. Build it with `.\\build.bat -Modules AssetIngest -Config Release` "
        "or pass --tool <path> / set AURORA_ASSET_INGEST_EXE."
    )


def _run_asset_ingest_cli(args: argparse.Namespace) -> int:
    _assert(bool(args.src), "--src is required for asset ingest")
    _assert(bool(args.library), "--library is required for asset ingest")
    exe = _resolve_asset_ingest_exe(args.tool)
    cmd: List[str] = [str(exe), "--src", str(Path(args.src).resolve()), "--library", str(Path(args.library).resolve()), "--json"]
    if args.asset_id and len(args.asset_id) == 1:
        cmd.extend(["--id", args.asset_id[0]])
    if args.display_name:
        cmd.extend(["--name", args.display_name])
    if args.category:
        cmd.extend(["--category", args.category])
    if args.subcategory:
        cmd.extend(["--subcategory", args.subcategory])
    if args.biome:
        cmd.extend(["--biome", args.biome])
    for tag in args.tag or []:
        cmd.extend(["--tag", tag])
    if args.max_tex is not None:
        cmd.extend(["--max-tex", str(args.max_tex)])
    if args.pivot:
        cmd.extend(["--pivot", args.pivot])
    if args.normal_convention:
        cmd.extend(["--normal-convention", args.normal_convention])
    if args.compression:
        cmd.extend(["--compression", args.compression])
    if args.skip_preview:
        cmd.append("--skip-preview")
    if args.force:
        cmd.append("--force")

    proc = subprocess.run(cmd, capture_output=True, text=True)
    if proc.stdout.strip():
        print(proc.stdout.strip())
    elif proc.stderr.strip():
        print(proc.stderr.strip(), file=sys.stderr)
    return proc.returncode


def _parse_node_token(token: str) -> int | str:
    if token.isascii() and token.isdigit():
        value = int(token)
        if value > 0:
            return value
    return token


def _open_target(args: argparse.Namespace) -> Tuple[Any, AuroraAgentClient]:
    if args.session:
        client = agent_sessions.connect(args.session)
        return nullcontext(client), client
    if args.pipe:
        client = AuroraPipeClient(args.pipe)
        return nullcontext(client), client
    if args.tcp:
        host, sep, port_str = args.tcp.rpartition(":")
        _assert(bool(sep) and port_str.isascii() and port_str.isdigit(), f"Expected host:port for --tcp, got '{args.tcp}'")
        port = int(port_str)
        _assert(1 <= port <= 65535, f"TCP port out of range (1..65535): {port}")
        client = AuroraTcpClient(host or "127.0.0.1", port)
        return nullcontext(client), client
    if args.harmonyos:
        session = HarmonyHdcSession(
            serial=args.serial,
            bundle=args.bundle,
            socket_spec=args.socket or "tcp:19801",
            launch=False,
            force_stop=False,
            wait_surface_ready=False,
        )
        return session, session.client
    session = AndroidAdbSession(
        serial=args.serial,
        package=args.package,
        socket_name=args.socket or "aurora_agent",
        launch=False,
        force_stop=False,
        wait_surface_ready=False,
    )
    return session, session.client


def run_smoke_fbx(viewer: Path, model: Path, renderer: str, out_dir: Path) -> int:
    model = model.resolve()
    out_dir = out_dir.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    png_path = out_dir / f"smoke_{renderer}.png"

    print(f"[smoke-fbx] renderer={renderer} viewer={viewer} model={model}")

    session = AuroraSession(viewer, renderer=renderer, headless=True, agent_mode="dev")
    with session as client:
        caps_summary = client.capabilities(detail="summary")
        _assert(caps_summary["ok"] is True, "agent.capabilities summary failed")
        _assert(caps_summary["truncated"] is True, "expected summary capabilities to omit params_schema")
        _assert("params_schema" in caps_summary["omitted"], "expected params_schema in omitted")

        caps_full = client.capabilities(detail="full")
        _assert(caps_full["ok"] is True and caps_full["truncated"] is False, "agent.capabilities full failed")
        cmd_names = {c["name"] for c in caps_full["result"]["commands"]}
        for required in ("agent.status", "cvar.describe", "cvar.set", "logs.query", "profiler.snapshot",
                         "sim.pause", "sim.step", "capture.screenshot", "scene.schema", "scene.tree",
                         "scene.set", "scene.batch", "scene.spawn_primitive", "scene.load_model",
                         "scene.undo", "scene.redo"):
            _assert(required in cmd_names, f"missing command {required}")

        status = client.status()
        _assert(status["ok"] is True, "agent.status failed")
        host = status["result"]["host"]
        _assert(host["renderer"] == renderer, f"expected renderer {renderer}, got {host['renderer']}")
        _assert(host["headless"] is True, "expected headless=true")
        initial_rev = status["revision"]

        paused = client.pause()
        _assert(paused["result"]["mode"] == "paused", "sim.pause failed")

        prof_enable = client.cvar_set("prof.Enabled", True)
        _assert(prof_enable["ok"] is True and prof_enable["result"]["value"] is True, "enabling prof.Enabled failed")

        opened = client.scene_load_model(model, node="/Model")
        _assert(opened["ok"] is True, "scene.load_model failed")
        _assert(opened["revision"] > initial_rev, "expected revision bump after scene.load_model")

        stale = client.scene_set(
            "/Model",
            components={"Model": {"wireframe": "overlay"}},
            expected_revision=initial_rev,
            raise_on_error=False,
        )
        _assert(stale["ok"] is False and stale["error"]["code"] == "stale_revision", f"expected stale_revision, got {stale}")

        wf = client.scene_set("/Model", components={"Model": {"wireframe": "off"}})
        _assert(wf["result"]["components"]["Model"]["wireframe"] == "off", "scene.set wireframe off failed")

        before_frame = client.status()["result"]["simulation"]["frame_index"]
        stepped = client.step(frames=5, dt=1.0 / 60.0)
        _assert(stepped["result"]["stepped_frames"] == 5, "sim.step did not step 5 frames")
        after_frame = stepped["result"]["simulation"]["frame_index"]
        _assert(after_frame == before_frame + 5, f"expected frame {before_frame + 5}, got {after_frame}")

        cvar_info = client.cvar_describe("fbxviewer.FontSize")
        _assert(cvar_info["ok"] is True, "cvar.describe failed")
        cvar_updated = client.cvar_set("fbxviewer.FontSize", 20.0)
        _assert(abs(float(cvar_updated["result"]["value"]) - 20.0) < 1e-4, "cvar.set did not update FontSize")

        shot = client.screenshot(png_path, include_ui=False)
        _assert(png_path.is_file() and png_path.stat().st_size > 0, "screenshot PNG missing or empty")
        stats = shot["result"]["stats"]
        _assert(stats["non_black_ratio"] > 0.01, f"screenshot appears blank: {stats}")

        prof_sum = client.profiler_snapshot(detail="summary")
        _assert(prof_sum["ok"] is True and prof_sum["result"]["latest_frame"] is not None, "profiler.snapshot missing frame")
        prof_full = client.profiler_snapshot(detail="full")
        _assert(prof_full["ok"] is True and "hierarchy_nodes" in prof_full["result"]["latest_frame"], "profiler full missing hierarchy_nodes")

        err_logs = client.logs(since_seq=0, min_severity="error", limit=50)
        _assert(err_logs["ok"] is True, "logs.query failed")
        _assert(err_logs["result"]["count"] == 0, f"unexpected error logs: {err_logs['result']['entries']}")

    _assert(session.exit_code == 0, f"expected exit code 0, got {session.exit_code}")
    stdout, stderr = session.read_output()
    if renderer == "vulkan":
        _assert("Validation Error" not in (stdout + stderr), f"Vulkan validation error detected:\n{stdout}\n{stderr}")

    ro_session = AuroraSession(viewer, renderer=renderer, headless=True, agent_mode="readonly")
    with ro_session as ro_client:
        status_ro = ro_client.status()
        _assert(status_ro["result"]["mode"] == "readonly", "expected readonly mode")
        denied = ro_client.request("cvar.set", {"name": "fbxviewer.FontSize", "value": 24.0}, raise_on_error=False)
        _assert(denied["ok"] is False and denied["error"]["code"] == "permission_denied",
                f"expected permission_denied in readonly mode, got {denied}")
        denied_step = ro_client.request("sim.step", {"frames": 1}, raise_on_error=False)
        _assert(denied_step["ok"] is False and denied_step["error"]["code"] == "permission_denied",
                f"expected permission_denied for sim.step in readonly mode, got {denied_step}")
    ro_stdout, ro_stderr = ro_session.read_output()
    if renderer == "vulkan":
        _assert("Validation Error" not in (ro_stdout + ro_stderr),
                f"Vulkan validation error in readonly session:\n{ro_stdout}\n{ro_stderr}")

    print(
        f"[smoke-fbx] PASSED ({renderer}): png={png_path} "
        f"non_black_ratio={stats['non_black_ratio']:.4f} "
        f"luma_stddev={stats['luma_stddev']:.2f} "
        f"commands={len(cmd_names)}"
    )
    return 0


def _read_json(args: argparse.Namespace) -> Any:
    if args.file == "-":
        raw = sys.stdin.buffer.read().decode("utf-8-sig")
    elif args.file is not None:
        raw = Path(args.file).read_text(encoding="utf-8-sig")
    else:
        raw = args.payload if args.payload is not None else "{}"
    return json.loads(raw)


_MESH_INPUT = {"mesh_graph", "asset", "node", "graph_node", "params"}
_MESH_INSPECTION = _MESH_INPUT | {"group", "lod", "finalized", "require_closed", "intersections", "min_angle_deg", "max_edge"}
_MATERIAL_FIELDS = {"textures", "shared_graph", "surface_graph", "inputs", "variants", "paint_tint", "geometry_effects", "base_color", "metallic", "roughness", "emissive", "alpha_cutoff"}
_PROCEDURAL_FIELDS = {
    "prefab.schema": set(),
    "prefab.inspect": {"node"},
    "prefab.dependents": {"asset", "kind"},
    "prefab.validate": {"asset", "params", "angles", "seed"},
    "mesh.schema": {"op"},
    "mesh.validate": {"mesh_graph", "asset", "file", "materials", "params", "evaluate"},
    "mesh.define": {"name", "kind", "mesh_graph", "file", "materials", "material"},
    "mesh.list": set(),
    "mesh.inspect": {"name", "kind"},
    "mesh.delete": {"name", "kind", "force"},
    "mesh.export": {"path", "node", "asset", "params", "bake_textures"},
    "mesh.sample_field": _MESH_INPUT | {"points", "space", "base_z", "scale_z", "epsilon"},
    "mesh.sample_surface": _MESH_INPUT | {"points", "space"},
    "mesh.diagnose": _MESH_INSPECTION,
    "mesh.preview": _MESH_INSPECTION | {"path", "resolution", "axis", "slice", "mode", "bounds", "base_z", "scale_z"},
    "mesh.scatter_instances": _MESH_INPUT | {"target_node", "count", "seed", "expected_revision", "align_normal",
                                             "max_slope_deg", "min_distance", "offset_along_normal",
                                             "yaw_range_deg", "scale_range", "persist_rule", "overrides"},
    "texture.schema": {"op", "recipe"},
    "texture.list_recipes": set(),
    "texture.validate": {"recipe", "graph", "graph_node", "materials", "tileable"},
    "texture.configure": {"progressive", "preview_edge", "tile_edge", "max_dispatches", "budget_bytes",
                          "idle_bytes", "retry", "clear_cache", "fail_after", "cache_dir", "library_dir",
                          "cache_bytes", "max_upload_bytes", "gpu_target_ms"},
    "texture.bake": {"material", "material_name", "variant", "output_dir"},
    "texture.prewarm": {"material", "material_name", "variant"},
    "texture.wait": {"quality", "generation", "node", "nodes", "timeout_ms", "max_frames", "scope"},
    "texture.preview": {"material", "material_name", "variant", "output", "mip", "recipe", "graph", "graph_node", "path", "resolution", "seed", "tileable", "uv",
                        "width", "height", "channel", "measure_gpu"},
    "instance.query": {"node", "offset", "limit"},
}
_PROCEDURAL_OPTIONS = {"detail"}.union(*_PROCEDURAL_FIELDS.values()) - {"file"}


def _procedural_document(command: str, args: argparse.Namespace) -> dict:
    """Accept a local graph file, parameters object or matching command envelope."""
    data = _read_json(args)
    if not isinstance(data, dict):
        raise ValueError(f"{command} expects a JSON object")
    if "command" in data:
        if data["command"] != command or not isinstance(data.get("params"), dict):
            raise ValueError(f"Expected a {command} envelope with an object 'params'")
        if data.keys() - {"command", "params", "detail", "expected_revision"}:
            raise ValueError("Unknown command envelope fields")
        data = {**data["params"], **{k: data[k] for k in ("detail", "expected_revision") if k in data}}
    if "nodes" in data and command != "texture.wait":
        key = "mesh_graph" if args.subcommand == "mesh" else "graph"
        if key in data:
            raise ValueError(f"Provide a bare graph or '{key}', not both")
        graph_fields = ("nodes", "output", "parameters", "schema_version") if key == "mesh_graph" else ("nodes", "output")
        data[key] = {k: data.pop(k) for k in graph_fields if k in data}
    if command == "mesh.define" and (args.kind or data.get("kind")) == "material" and "material" not in data:
        # A material file may contain the definition itself without the request wrapper.
        definition = {k: data.pop(k) for k in data.keys() & _MATERIAL_FIELDS}
        if definition:
            data["material"] = definition
    if command in ("texture.preview", "texture.bake", "texture.prewarm") and "material" not in data and data.keys() & _MATERIAL_FIELDS:
        data["material"] = {k: data.pop(k) for k in data.keys() & _MATERIAL_FIELDS}
    if command == "texture.validate" and "materials" not in data:
        if "material" in data:
            data["materials"] = {"default": data.pop("material")}
        elif data.keys() & _MATERIAL_FIELDS:
            data["materials"] = {"default": {k: data.pop(k) for k in data.keys() & _MATERIAL_FIELDS}}
    if "mesh_graph" in data and _MESH_INPUT <= _PROCEDURAL_FIELDS[command]:
        # Mesh files can include material bindings. Geometry-only commands do not consume them.
        data.pop("materials", None)
    return data


def _procedural_payload(command: str, args: argparse.Namespace) -> dict:
    """Validate before connecting. Explicit CLI options override document fields."""
    data = _procedural_document(command, args)
    fields = _PROCEDURAL_FIELDS[command] | {"detail"}
    unknown = data.keys() - fields
    if unknown:
        raise ValueError(f"Unknown {command} fields: {', '.join(sorted(unknown))}")
    for key in _PROCEDURAL_OPTIONS:
        value = getattr(args, key, None)
        if value is None:
            continue
        if key not in fields:
            raise ValueError(f"{command} does not accept --{key.replace('_', '-')}")
        data[key] = value

    def require(*keys):
        for key in keys:
            if key not in data:
                raise ValueError(f"{command} requires '{key}'")

    def source(*keys):
        if len(data.keys() & set(keys)) != 1:
            raise ValueError(f"{command} requires exactly one of: {', '.join(keys)}")

    if command == "prefab.validate":
        require("asset")
    elif command == "prefab.dependents":
        require("asset", "kind")
        if data["kind"] not in ("prefab", "mesh", "material"):
            raise ValueError("kind must be prefab, mesh or material")
    elif command == "prefab.inspect":
        require("node")
    if command in ("mesh.define", "mesh.inspect", "mesh.delete"):
        require("name")
        if data.get("kind", "mesh") not in ("mesh", "material"):
            raise ValueError("kind must be mesh or material")
    if command == "mesh.define":
        if data.get("kind", "mesh") == "material":
            require("material")
            if data.keys() & {"mesh_graph", "file", "materials"}:
                raise ValueError("A material definition cannot also define a mesh")
        else:
            source("mesh_graph", "file")
            if "material" in data:
                raise ValueError("Use --kind material to define a material")
    elif command == "mesh.validate":
        source("mesh_graph", "asset", "file")
    elif command == "mesh.export":
        require("path")
        source("node", "asset")
    elif command in ("mesh.sample_field", "mesh.sample_surface", "mesh.preview", "mesh.diagnose", "mesh.scatter_instances"):
        source("mesh_graph", "asset", "node")
        if command in ("mesh.diagnose", "mesh.preview"):
            if command == "mesh.preview":
                require("path")
                if data.get("mode") != "quality" and data.keys() & {"require_closed", "intersections", "min_angle_deg", "max_edge"}:
                    raise ValueError("Geometry checks require --mode quality")
            if "group" in data or "lod" in data:
                require("node", "group")
                if data.keys() & {"graph_node", "params", "finalized"}:
                    raise ValueError("Prefab groups expose compiled geometry only")
            if "lod" in data and (type(data["lod"]) is not int or not 0 <= data["lod"] <= 3):
                raise ValueError("lod must be an integer in 0..3")
            for field, upper in (("min_angle_deg", 60), ("max_edge", math.inf)):
                if field in data and (type(data[field]) not in (int, float) or not math.isfinite(data[field])
                                      or not 0 <= data[field] <= upper):
                    raise ValueError(f"Invalid {field}")
        elif command == "mesh.scatter_instances":
            require("target_node", "count")
        else:
            require("points")
    elif command == "texture.validate":
        source("recipe", "graph", "materials")
        if "materials" in data and "graph_node" in data:
            raise ValueError("graph_node requires a recipe or graph")
    elif command in ("texture.bake", "texture.prewarm"):
        source("material", "material_name")
        if command == "texture.bake":
            require("output_dir")
    elif command == "texture.wait":
        if "node" in data and "nodes" in data:
            raise ValueError("Use node or nodes")
    elif command == "texture.preview":
        source("recipe", "graph", "material", "material_name")
        if "path" not in data and "uv" not in data:
            raise ValueError("texture.preview requires 'path' or 'uv'")
    elif command == "instance.query":
        require("node")

    for key in data.keys() & {"mesh_graph", "graph", "material", "materials", "params", "angles"}:
        if not isinstance(data[key], dict):
            raise ValueError(f"{key} must be a JSON object")
    for key in data.keys() & {"name", "path", "file", "asset", "graph_node", "op", "recipe", "group",
                              "output_dir", "material_name", "variant"}:
        if not isinstance(data[key], str) or not data[key].strip():
            raise ValueError(f"{key} must be a non-empty string")
    for key in data.keys() & {"node", "target_node"}:
        value = data[key]
        if not ((type(value) is int and value > 0) or (isinstance(value, str) and value.strip())):
            raise ValueError(f"{key} must be a node path or positive ID")
    for key in data.keys() & {"points", "uv"}:
        if not isinstance(data[key], list) or not data[key]:
            raise ValueError(f"{key} must be a non-empty array")
    for key in data.keys() & {"force", "evaluate", "bake_textures", "tileable", "align_normal", "persist_rule", "measure_gpu",
                              "require_closed", "intersections", "finalized", "progressive", "retry", "clear_cache"}:
        if type(data[key]) is not bool:
            raise ValueError(f"{key} must be a boolean")
    for key in data.keys() & {"offset", "expected_revision", "count", "limit"}:
        minimum = 0 if key in ("offset", "expected_revision") else 1
        if type(data[key]) is not int or data[key] < minimum:
            raise ValueError(f"{key} must be an integer >= {minimum}")
    if data.get("detail", "summary") not in ("summary", "full"):
        raise ValueError("detail must be summary or full")
    return data


def _diagnostic_payload(args: argparse.Namespace) -> Dict[str, Any]:
    payload = _read_json(args)
    if not isinstance(payload, dict):
        raise ValueError("Expected a JSON object")
    if args.node:
        payload.pop("node", None)
        payload["nodes"] = [_parse_node_token(n) for n in args.node]
    if args.fields is not None:
        fields = [s.strip() for s in args.fields.split(",") if s.strip()]
        if not fields:
            raise ValueError("--fields must contain at least one field name")
        payload["fields"] = fields
    for key in ("offset", "limit"):
        if getattr(args, key) is not None:
            payload[key] = getattr(args, key)
    for key in ("warnings_only", "count_only"):
        if getattr(args, key):
            payload[key] = True
    if args.self_only:
        payload["include_children"] = False
    return payload


def _output_document(document: dict, output: str | None) -> None:
    if output is None:
        _print_json(document)
        return
    path = Path(output).resolve()
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(document, ensure_ascii=False, indent=2, allow_nan=False) + "\n", encoding="utf-8")
    result = {"output": str(path)}
    if "ops" in document:
        result["operation_count"] = len(document["ops"])
    _print_json({"ok": True, "result": result})


def _scene_payload(args: argparse.Namespace) -> Any:
    """Validate local input before connecting, especially options that would silently change an edit."""
    if args.action not in ("query", "overlaps", "query-spatial") and (
        args.active_only or args.count_only or any(getattr(args, flag) is not None
            for flag in ("tag", "path_prefix", "limit", "offset", "fields"))
    ):
        raise ValueError("Query filters, pagination and field selection require scene query")
    if args.action == "overlaps" and (
        args.active_only or any(getattr(args, flag) is not None for flag in ("tag", "path_prefix", "fields"))
    ):
        raise ValueError("scene overlaps only accepts --limit, --offset, --count-only, --min-penetration, and --include-hierarchy")
    if args.action == "query-spatial" and (
        args.active_only or any(getattr(args, flag) is not None for flag in ("tag", "path_prefix", "fields"))
    ):
        raise ValueError("scene query-spatial only accepts --json/--file, --limit, --offset, and --count-only")
    if args.file is not None or args.payload is not None:
        if args.action not in ("batch", "expand", "query", "query-spatial", "create", "duplicate", "set", "invoke", "spawn", "load", "load-async"):
            raise ValueError(f"scene {args.action} does not accept --file or --json")
        if args.action in ("load", "load-async") and args.path:
            raise ValueError("Use either --path or a local JSON document for scene load")
    if args.include_ui and not args.capture:
        raise ValueError("--include-ui requires --capture")
    if not 0 <= args.settle_frames <= 600:
        raise ValueError("--settle-frames must be between 0 and 600")
    if args.output and args.action not in ("expand", "export-template"):
        raise ValueError("--output requires expand or export-template")
    payload = _read_json(args)
    if args.dry_run and args.action != "set":
        raise ValueError("--dry-run is supported only by scene set")
    if args.expected_revision is not None and args.action not in ("set", "batch", "duplicate", "load-async"):
        raise ValueError("--expected-revision requires scene set, duplicate, batch or load-async")
    if args.action == "load-cancel" and not args.load_id:
        raise ValueError("scene load-cancel requires --load-id")
    if args.finalize and args.action != "save":
        raise ValueError("--finalize requires scene save")
    if args.load_id is not None and args.action not in ("load-status", "load-cancel"):
        raise ValueError("--load-id requires scene load-status or load-cancel")
    if (args.wait or args.workers or args.max_cpu_bytes) and args.action != "load-async":
        raise ValueError("--workers, --max-cpu-bytes and --wait require scene load-async")
    if args.component and args.action not in ("query", "invoke", "schema"):
        raise ValueError("--component requires scene query, invoke or schema")
    if args.action != "query" and args.component and len(args.component) != 1:
        raise ValueError("Only scene query accepts repeated --component")
    if args.action != "batch" and (args.capture or args.settle_frames or args.check_errors or args.include_ui):
        raise ValueError("Preview options require scene batch")
    if args.action in ("expand", "batch"):
        base = Path(args.file).resolve().parent if args.file and args.file != "-" else Path.cwd()
        return scene_operations(payload, base_dir=base)
    if not isinstance(payload, dict):
        raise ValueError("Expected a JSON object")
    if args.action in ("set", "duplicate"):
        unknown = set(payload) - {"name", "active", "tags", "transform", "components"}
        if args.action == "duplicate":
            unknown.discard("parent")
        if unknown:
            raise ValueError(f"Unknown scene {args.action} fields: {', '.join(sorted(unknown))}")
        if args.action == "set" and not args.name and not any(value is not None for value in payload.values()):
            raise ValueError("scene set requires a patch or --name")
    elif args.action == "create":
        payload = normalize_create_node(payload)
        unknown = set(payload) - {"name", "parent", "active", "tags", "flags", "transform", "components"}
        if unknown:
            raise ValueError(f"Unknown scene create fields: {', '.join(sorted(unknown))}")
    elif args.action == "spawn":
        unknown = set(payload) - {"primitive", "name", "parent", "size", "segments", "position",
                                  "rotation_euler_deg", "scale", "base_color", "metallic", "roughness", "emissive"}
        if unknown:
            raise ValueError(f"Unknown scene spawn fields: {', '.join(sorted(unknown))}")
    elif args.action == "overlaps":
        unknown = set(payload) - {"node", "nodes", "against", "ignore_hierarchy",
                                  "min_penetration", "limit", "offset", "count_only"}
        if unknown:
            raise ValueError(f"Unknown scene overlaps fields: {', '.join(sorted(unknown))}")
        if args.node:
            payload["node"] = _parse_node_token(args.node)
        if args.min_penetration is not None:
            payload["min_penetration"] = args.min_penetration
        if args.include_hierarchy:
            payload["ignore_hierarchy"] = False
        if args.limit is not None:
            payload["limit"] = args.limit
        if args.offset is not None:
            payload["offset"] = args.offset
        if args.count_only:
            payload["count_only"] = True
    elif args.action == "query-spatial":
        unknown = set(payload) - {
            "shape", "min", "max", "center", "radius", "origin", "direction",
            "max_distance", "aspect", "categories", "limit", "offset", "count_only",
        }
        if unknown:
            raise ValueError(f"Unknown scene query-spatial fields: {', '.join(sorted(unknown))}")
        if args.limit is not None:
            payload["limit"] = args.limit
        if args.offset is not None:
            payload["offset"] = args.offset
        if args.count_only:
            payload["count_only"] = True
        if "shape" not in payload:
            raise ValueError("scene query-spatial requires 'shape' (aabb|sphere|frustum|ray) in --json/--file")
    elif args.action in ("load", "load-async"):
        if not args.path and args.file is None and args.payload is None:
            raise ValueError("scene load requires --path, --file, or --json")
    if args.action != "query":
        return payload

    allowed = {"name", "tag", "path_prefix", "active_only", "components", "limit", "offset", "fields",
               "count_only", "bounds_contains_point", "bounds_intersects"}
    unknown = set(payload) - allowed
    if unknown:
        raise ValueError(f"Unknown query fields: {', '.join(sorted(unknown))}")
    for key in ("name", "tag", "path_prefix", "limit", "offset"):
        if getattr(args, key) is not None:
            payload[key] = getattr(args, key)
    for key in ("active_only", "count_only"):
        if getattr(args, key):
            payload[key] = True
    if args.component:
        payload["components"] = args.component
    if args.fields is not None:
        payload["fields"] = [item.strip() for item in args.fields.split(",")]
    for key in ("components", "fields", "bounds_contains_point"):
        if key in payload and not isinstance(payload[key], list):
            raise ValueError(f"{key} must be an array")
    return payload


def _add_procedural_parser(sub, domain: str, description: str) -> None:
    parser = sub.add_parser(domain, help=description, description=description)
    _add_target_args(parser)
    actions = [key.split(".")[1].replace("_", "-") for key in _PROCEDURAL_FIELDS if key.startswith(domain + ".")]
    parser.add_argument("action", choices=actions)
    source = parser.add_mutually_exclusive_group()
    source.add_argument("--file", help="Local UTF-8 JSON document, or - for stdin")
    source.add_argument("--json", dest="payload", help="JSON parameters or bare graph. Explicit options override fields")
    parser.add_argument("--detail", choices=["summary", "full"])
    if domain in ("mesh", "instance", "prefab"):
        parser.add_argument("--node", type=_parse_node_token, help="Scene path or numeric node ID")
    if domain == "prefab":
        parser.add_argument("--asset")
        parser.add_argument("--kind", choices=["prefab", "mesh", "material"])
        parser.add_argument("--params", type=json.loads)
        parser.add_argument("--angles", type=json.loads)
        parser.add_argument("--seed", type=int)
        return
    if domain == "instance":
        parser.add_argument("--offset", type=int)
        parser.add_argument("--limit", type=int)
        return
    parser.add_argument("--op", help="Filter schema by operator name")
    parser.add_argument("--graph-node", help="Select an intermediate graph node instead of the output")
    parser.add_argument("--path", help="Engine-side PNG preview path or .glb export path")
    parser.add_argument("--resolution", type=int, help="Preview resolution")
    parser.add_argument("--seed", type=int)
    if domain == "texture":
        parser.add_argument("--material-name")
        parser.add_argument("--variant")
        parser.add_argument("--output-dir")
        parser.add_argument("--cache-dir")
        parser.add_argument("--library-dir")
        parser.add_argument("--cache-bytes", type=int)
        parser.add_argument("--max-upload-bytes", type=int)
        parser.add_argument("--gpu-target-ms", type=float)
        parser.add_argument("--idle-bytes", type=int)
        parser.add_argument("--preview-edge", type=int)
        parser.add_argument("--tile-edge", type=int)
        parser.add_argument("--progressive", action=argparse.BooleanOptionalAction, default=None)
        parser.add_argument("--nodes", type=json.loads)
        parser.add_argument("--output", help="Material plane or channel, such as orm or paint_contribution")
        parser.add_argument("--mip", type=int)
        parser.add_argument("--node", type=_parse_node_token)
        parser.add_argument("--quality", choices=("target", "preview"))
        parser.add_argument("--scope", choices=("visible", "all"))
        parser.add_argument("--generation", type=int)
        parser.add_argument("--max-frames", type=int)
        parser.add_argument("--timeout-ms", type=int)
        parser.add_argument("--budget-bytes", type=int)
        parser.add_argument("--max-dispatches", type=int)
        parser.add_argument("--retry", action="store_true", default=None)
        parser.add_argument("--clear-cache", action="store_true", default=None)
        parser.add_argument("--recipe", help="Built-in recipe name for schema, validate or preview")
        tiling = parser.add_mutually_exclusive_group()
        tiling.add_argument("--tileable", action="store_true", default=None)
        tiling.add_argument("--non-tileable", dest="tileable", action="store_false", default=None)
        parser.add_argument("--uv", type=json.loads, help="Preview samples as JSON [[u,v], ...] (optional with --path)")
        return
    parser.add_argument("--name", help="Asset name for define, inspect or delete")
    parser.add_argument("--asset", help="Source mesh asset name instead of a graph or --node")
    parser.add_argument("--kind", choices=["mesh", "material"], help="Asset kind (default mesh)")
    parser.add_argument("--bake-textures", action="store_true", default=None, help="Embed textures in exported GLB")
    parser.add_argument("--no-evaluate", dest="evaluate", action="store_false", default=None, help="Validate only")
    parser.add_argument("--force", action="store_true", default=None)
    parser.add_argument("--points", type=json.loads, help="Sample points as JSON [[x,y], ...] or [[x,y,z], ...]")
    parser.add_argument("--space", choices=["local", "world"], help="Sample coordinates (default local)")
    parser.add_argument("--axis", choices=["x", "y", "z"], help="Preview slice axis")
    parser.add_argument("--slice", type=float, help="Preview slice coordinate")
    parser.add_argument("--group", help="Inspect a compiled group on a prefab root")
    parser.add_argument("--lod", type=int, choices=range(4))
    parser.add_argument("--finalized", action="store_true", default=None, help="Inspect the finalized render mesh")
    parser.add_argument("--require-closed", action="store_true", default=None)
    parser.add_argument("--intersections", action="store_true", default=None, help="Check triangle intersections")
    parser.add_argument("--min-angle-deg", type=float, help="Warn on thinner triangles (default 5 degrees)")
    parser.add_argument("--max-edge", type=float, help="Warn on longer edges (local units)")
    parser.add_argument("--mode", choices=["shaded", "quality", "normal", "wireframe", "uv", "value", "axis", "convex", "concave", "occlusion"])
    parser.add_argument("--target-node", type=_parse_node_token, help="Scatter onto this existing Model node")
    parser.add_argument("--persist-rule", action="store_true", default=None, help="Save the distribution recipe")
    parser.add_argument("--overrides", type=json.loads, help="Scatter edits as a JSON object with remove/replace/add")
    parser.add_argument("--count", type=int, help="Number of instances to scatter")
    parser.add_argument("--expected-revision", type=int, help="Guard scatter-instances against stale edits")


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(prog="aurora_cli", description="AuroraEngine Agent CLI")
    sub = parser.add_subparsers(dest="subcommand", required=True)
    agent_sessions.add_parser(sub)

    p_help = sub.add_parser("help", help="Show CLI capability tree")
    p_help.add_argument("--tree", action="store_true")
    p_help.add_argument("--json", action="store_true")

    p_caps = sub.add_parser("capabilities", help="Query agent.capabilities")
    _add_target_args(p_caps)
    p_caps.add_argument("--category")
    p_caps.add_argument("--prefix")
    p_caps.add_argument("--detail", choices=["summary", "full"], default="summary")

    p_status = sub.add_parser("status", help="Query agent.status")
    _add_target_args(p_status)

    p_cmd = sub.add_parser("cmd", help="Invoke an arbitrary command")
    _add_target_args(p_cmd)
    p_cmd.add_argument("command")
    p_cmd.add_argument("--params", default="{}")
    p_cmd.add_argument("--detail", choices=["summary", "full"])
    p_cmd.add_argument("--expected-revision", type=int)

    p_step = sub.add_parser("step", help="Pause and step simulation")
    _add_target_args(p_step)
    p_step.add_argument("--frames", type=int, default=1)
    p_step.add_argument("--dt", type=float)

    p_logs = sub.add_parser("logs", help="Query log ring buffer")
    _add_target_args(p_logs)
    p_logs.add_argument("--since-seq", type=int, default=0)
    p_logs.add_argument("--min-severity", choices=["error", "warning", "info"], default="info")
    p_logs.add_argument("--limit", type=int)
    p_logs.add_argument("--detail", choices=["summary", "full"], default="summary")

    p_prof = sub.add_parser("profiler", help="Fetch profiler snapshot")
    _add_target_args(p_prof)
    p_prof.add_argument("--detail", choices=["summary", "full"], default="summary")
    p_prof.add_argument("--startup", action="store_true", help="Query profiler.startup instead of profiler.snapshot")

    p_sbench = sub.add_parser("startup-bench", help="Run automated FBXViewer startup benchmarks")
    p_sbench.add_argument("--runs", type=int, default=5)
    p_sbench.add_argument("--vk-viewer", type=Path, default=Path("Binaries/FBX-vk-release/FBXViewer.exe"))
    p_sbench.add_argument("--dx11-viewer", type=Path, default=Path("Binaries/FBX-dx11-release/FBXViewer.exe"))
    p_sbench.add_argument("--out-dir", type=Path, default=Path("tools/out/startup_bench"))
    p_sbench.add_argument("--extra-model", type=Path, default=None)
    p_sbench.add_argument("--scenarios", nargs="*", default=None)

    p_shot = sub.add_parser("screenshot", help="Capture screenshot to PNG")
    _add_target_args(p_shot)
    p_shot.add_argument("--output", required=True)
    p_shot.add_argument("--include-ui", action="store_true")

    p_ins = sub.add_parser("inspect", help="List or query runtime inspect paths")
    _add_target_args(p_ins)
    p_ins.add_argument("path", nargs="?", default=None)
    p_ins.add_argument("--detail", choices=["summary", "full"], default="summary")

    p_wait = sub.add_parser("wait-until", help="Step until inspect path matches condition")
    _add_target_args(p_wait)
    p_wait.add_argument("--path", required=True)
    p_wait.add_argument("--op", choices=["eq", "neq", "gt", "gte", "lt", "lte", "contains"], default="eq")
    p_wait.add_argument("--value", required=True, help="JSON-encoded expected value")
    p_wait.add_argument("--max-frames", type=int, default=120)
    p_wait.add_argument("--dt", type=float)

    p_cp = sub.add_parser("checkpoint", help="Manage runtime checkpoints")
    _add_target_args(p_cp)
    p_cp.add_argument("action", choices=["save", "restore", "list"])
    p_cp.add_argument("--id")

    p_in = sub.add_parser("input", help="Inject key, mouse, or touch input")
    _add_target_args(p_in)
    p_in.add_argument("action", choices=["tap", "hold", "clear", "touch-tap", "touch-drag", "touch-pinch"])
    p_in.add_argument("--key")
    p_in.add_argument("--frames", type=int, default=1)
    p_in.add_argument("--delay-frames", type=int, default=0)
    p_in.add_argument("--x", type=float)
    p_in.add_argument("--y", type=float)
    p_in.add_argument("--from", dest="from_pos", nargs=2, type=float)
    p_in.add_argument("--to", dest="to_pos", nargs=2, type=float)
    p_in.add_argument("--center", nargs=2, type=float)
    p_in.add_argument("--start-distance", type=float)
    p_in.add_argument("--end-distance", type=float)
    p_in.add_argument("--pointer-id", type=int, default=0)
    p_in.add_argument("--normalized", action="store_true")

    p_diff = sub.add_parser("diff-png", help="Compare two PNG files")
    p_diff.add_argument("a", type=Path)
    p_diff.add_argument("b", type=Path)

    rd = sub.add_parser("renderdoc", help="Windows RenderDoc capture").add_subparsers(dest="action", required=True)
    _add_target_args(rd.add_parser("status", help="Show pending captures, files and errors"))
    capture = rd.add_parser("capture", help="Queue RDCs. If paused, step delay + frames, then query status.")
    _add_target_args(capture)
    capture.add_argument("--frames", type=int, default=1, help="Number of consecutive captures (1-16)")
    capture.add_argument("--delay", type=int, default=0, help="Skip this many simulation frames (0-3600)")

    p_rhi = sub.add_parser("rhi", help="RHI frame diagnostics commands")
    _add_target_args(p_rhi)
    p_rhi.add_argument("action", choices=["capture", "passes", "work", "dump", "pick", "export-target"])
    p_rhi.add_argument("--detail", choices=["summary", "full"], default="summary")
    p_rhi.add_argument("--work-index", type=int)
    p_rhi.add_argument("--pass-index", type=int)
    p_rhi.add_argument("--attachment", default=None,
                       help="Attachment name: color|depth for dump/pick, or scene_depth, hiz_mipN or an active lighting target for export-target")
    p_rhi.add_argument("--output")
    p_rhi.add_argument("--x", type=int)
    p_rhi.add_argument("--y", type=int)

    p_asset = sub.add_parser("asset", help="Scanned asset ingestion, catalog discovery, and JSON asset patch commands")
    _add_target_args(p_asset, required=False)
    p_asset.add_argument(
        "action",
        choices=["ingest", "summary", "search", "inspect", "recommend", "reload", "validate", "patch", "rollback"],
    )
    p_asset.add_argument("--kind", default="scene_preset")
    p_asset.add_argument("--path")
    p_asset.add_argument("--ops", default="[]")
    p_asset.add_argument("--apply", action="store_true")
    p_asset.add_argument("--token")
    # Offline ingest options
    p_asset.add_argument("--src", help="Source asset file or directory for offline ingest")
    p_asset.add_argument("--library", help="Target catalog library root directory (ingest or reload)")
    p_asset.add_argument("--tool", type=Path, help="Explicit path to AssetIngest.exe")
    p_asset.add_argument("--display-name", help="Override display name for single-asset ingest")
    p_asset.add_argument("--max-tex", type=int, help="Max texture dimension for ingest (64..4096)")
    p_asset.add_argument("--pivot", choices=["bottom_center", "center", "preserve"])
    p_asset.add_argument("--normal-convention", choices=["auto", "gl", "dx"])
    p_asset.add_argument("--compression", choices=["bc7", "bc1"])
    p_asset.add_argument("--skip-preview", action="store_true")
    p_asset.add_argument("--force", action="store_true")
    # Runtime discovery options
    p_asset.add_argument("--id", dest="asset_id", action="append", help="Asset ID (repeatable for inspect)")
    p_asset.add_argument("--query", help="Keyword filter for search")
    p_asset.add_argument("--category", help="Asset category filter or ingest override")
    p_asset.add_argument("--subcategory", help="Asset subcategory filter or ingest override")
    p_asset.add_argument("--biome", help="Biome filter or ingest tag")
    p_asset.add_argument("--tag", action="append", help="Tag filter or ingest tag (repeatable)")
    p_asset.add_argument("--min-size", type=float, help="Minimum max-dimension in meters")
    p_asset.add_argument("--max-size", type=float, help="Maximum max-dimension in meters")
    p_asset.add_argument("--scale-class", help="Scale class filter (hero_landmark|medium_prop|micro_scatter|surface)")
    p_asset.add_argument("--max-tris", type=int, help="Maximum LOD0 triangle count")
    p_asset.add_argument("--shading-model", help="Shading model filter (standard_pbr|foliage_sss)")
    p_asset.add_argument("--offset", type=int, default=0)
    p_asset.add_argument("--limit", type=int, default=16)
    p_asset.add_argument("--detail", choices=["summary", "full"], default="summary")
    p_asset.add_argument("--theme", help="Theme keyword for recommend")
    p_asset.add_argument("--mood", help="Lighting/color mood for recommend (overcast|golden|arid|neutral)")
    p_asset.add_argument("--albedo-range", type=json.loads, help="Target linear luminance range [min,max] as JSON")

    for group, actions in (
        ("render", ["profile", "capabilities", "refresh", "stats", "culling", "lights", "node-status", "material-status", "visibility"]),
        ("camera", ["project", "screen-ray", "unproject", "screen-bounds", "frustum"]),
    ):
        diag = sub.add_parser(group, help="Inspect the last rendered scene and actual viewport")
        _add_target_args(diag)
        diag.add_argument("action", choices=actions)
        data = diag.add_mutually_exclusive_group()
        data.add_argument("--json", dest="payload", help="JSON parameters such as points, pixels, depth or plane")
        data.add_argument("--file", help="UTF-8 JSON parameters, or - for stdin")
        diag.add_argument("--node", action="append", help="Node ID, path or name. Repeat for a batch")
        diag.add_argument("--fields", help="Comma-separated row fields")
        diag.add_argument("--limit", type=int)
        diag.add_argument("--offset", type=int)
        diag.add_argument("--count-only", action="store_true")
        diag.add_argument("--self-only", action="store_true", help="Exclude descendants from projected bounds")
        diag.add_argument("--warnings-only", action="store_true", help="Only material-status rows with warnings")
        diag.add_argument("--detail", choices=["summary", "full"], default="summary")

    p_scene = sub.add_parser("scene", help="Unified 3D scene graph inspection and live editing")
    _add_target_args(p_scene, required=False)
    p_scene.add_argument("action", choices=[
        "schema", "tree", "query", "query-spatial", "get", "create", "delete", "set", "invoke",
        "batch", "spawn", "load-model", "undo", "redo", "export", "save", "load", "load-async", "load-status", "load-cancel",
        "duplicate", "expand", "export-template", "overlaps",
    ])
    p_scene.add_argument("--min-penetration", type=float, help="Minimum overlap thickness threshold for scene overlaps")
    p_scene.add_argument("--include-hierarchy", action="store_true", help="Include ancestor/descendant pairs in scene overlaps")
    p_scene.add_argument("--node")
    p_scene.add_argument("--name")
    p_scene.add_argument("--parent")
    p_scene.add_argument("--component", action="append", help="Component type (repeat for query AND filters)")
    p_scene.add_argument("--tag")
    p_scene.add_argument("--path-prefix")
    p_scene.add_argument("--active-only", action="store_true")
    p_scene.add_argument("--fields", help="Comma-separated query fields, e.g. id,name,components.Light.intensity")
    p_scene.add_argument("--count-only", action="store_true", help="Return matching count without nodes")
    p_scene.add_argument("--limit", type=int)
    p_scene.add_argument("--offset", type=int)
    p_scene.add_argument("--action-name")
    p_scene.add_argument("--primitive", choices=["box", "sphere", "plane", "cylinder", "cone"], default="box")
    p_scene.add_argument("--path")
    p_scene.add_argument("--finalize", action="store_true", help="Record generation inputs with scene save")
    p_scene.add_argument("--workers", type=int, default=0, help="Maximum CPU generation workers (0 = automatic)")
    p_scene.add_argument("--max-cpu-bytes", type=int, default=0, help="Geometry and instance buffer budget")
    p_scene.add_argument("--load-id", type=int)
    p_scene.add_argument("--wait", action="store_true", help="Poll load-async until finished")
    source = p_scene.add_mutually_exclusive_group()
    source.add_argument("--json", dest="payload")
    source.add_argument("--file", help="Read local UTF-8 JSON instead of --json, or - for stdin")
    p_scene.add_argument("--expected-revision", type=int, help="Agent revision guard for batch/set/duplicate")
    p_scene.add_argument("--output", help="Write expanded batch or exported template to a local JSON file")
    p_scene.add_argument("--capture", help="Save PNG after successful batch")
    p_scene.add_argument("--include-ui", action="store_true", help="Include UI in batch capture")
    p_scene.add_argument("--settle-frames", type=int, default=0, help="Step after batch, restoring the initial simulation mode")
    p_scene.add_argument("--check-errors", action="store_true", help="Fail on new engine errors after batch")
    p_scene.add_argument("--detail", choices=["summary", "full"], default="summary")
    p_scene.add_argument("--max-depth", type=int)
    p_scene.add_argument("--force", action="store_true")
    p_scene.add_argument("--dry-run", action="store_true")

    _add_procedural_parser(sub, "prefab", "Discover, validate and inspect procedural assemblies")
    _add_procedural_parser(sub, "mesh", "Procedural MeshGen modeling, sampling, preview, scatter and GLB export")
    _add_procedural_parser(sub, "texture", "TextureGen schema, recipes, validation and preview")
    _add_procedural_parser(sub, "instance", "Page through the instances of a scene Model")

    vfx = sub.add_parser("vfx", help="Author and review GPU particle effects").add_subparsers(dest="action", required=True)
    for action in ("schema", "validate", "preview", "compare"):
        fx = vfx.add_parser(action)
        if action != "compare":
            _add_target_args(fx)
        if action in ("schema", "validate"):
            fx.add_argument("--detail", choices=["summary", "full"], default="summary")
        else:
            fx.add_argument("--ticks", nargs="+", type=int, required=action == "preview",
                            help="Increasing effect ticks, 60 per second. Defaults to frame indices for comparison.")
            fx.add_argument("--out-dir", type=Path, required=True)
        if action == "schema":
            fx.add_argument("--module", help="Request only this module's fields")
        elif action == "validate":
            source = fx.add_mutually_exclusive_group(required=True)
            source.add_argument("--json", dest="payload", help="ParticleEffect definition")
            source.add_argument("--file", help="Local definition in UTF-8 JSON, or - for stdin")
        elif action == "preview":
            fx.add_argument("--node", required=True)
            fx.add_argument("--layer", help="Also capture isolated, muted and absolute difference images")
        elif action == "compare":
            for side in ("reference", "actual"):
                fx.add_argument("--" + side, nargs="+", required=True, type=Path, help="Aligned RGB or RGBA PNG frames")
                fx.add_argument("--" + side + "-background", type=Path, help="Static clean plate for visibility metrics")
                fx.add_argument("--" + side + "-crop", type=int, nargs=4, metavar=("X", "Y", "WIDTH", "HEIGHT"))
            fx.add_argument("--threshold", type=int, default=8, help="Minimum channel difference for visibility, 1..255")

    p_terr = sub.add_parser("terrain", help="CDLOD terrain summary, sampling, recipe updates, sculpting and async flush")
    _add_target_args(p_terr)
    p_terr.add_argument("action", choices=["summary", "sample", "set-recipe", "sculpt", "flush"])
    p_terr.add_argument("--node", help="Target terrain node ID, path or name")
    p_terr.add_argument("--detail", choices=["summary", "full"], default="summary")
    terr_src = p_terr.add_mutually_exclusive_group()
    terr_src.add_argument("--json", dest="payload", help="JSON payload for recipe or sculpt parameters")
    terr_src.add_argument("--file", help="UTF-8 JSON recipe file, or - for stdin")
    p_terr.add_argument("--points", help="Semicolon-separated XY points '0,0;15,20' or JSON [[x,y],...]")
    p_terr.add_argument("--masks", help="Comma-separated terrain.sample masks, e.g. road,riverbed,flow")
    p_terr.add_argument("--preset", help="Terrain preset (flat|nordic_hills|alpine_ridge|canyon|plateau|custom)")
    p_terr.add_argument("--landform-mode", choices=("classic", "watershed"),
                        help="Terrain set-recipe generation mode. Omit to keep the current mode.")
    p_terr.add_argument("--seed", type=int, help="Deterministic terrain seed")
    p_terr.add_argument("--world-size", help="World size XY in meters, e.g. '256,256'")
    p_terr.add_argument("--min-height", type=float, help="Minimum terrain height in meters")
    p_terr.add_argument("--max-height", type=float, help="Maximum terrain height in meters")
    p_terr.add_argument("--resolution", type=int, help="Heightmap power-of-two resolution (64..2048)")
    p_terr.add_argument("--create-if-missing", action="store_true", help="Create Terrain node if missing during set-recipe")
    p_terr.add_argument("--op", help="Sculpt op (road|river|mountain_range|flatten_disk|stamp_hill|paint_path|...)")
    p_terr.add_argument("--mode", choices=["auto", "manual"], help="Feature path generation (manual with --points)")
    p_terr.add_argument("--start", help="Automatic road start or river source XY")
    p_terr.add_argument("--end", help="Automatic road destination XY")
    p_terr.add_argument("--height", type=float, help="Mountain height in meters")
    p_terr.add_argument("--branches", type=int, help="Mountain spurs or automatic river tributaries")
    p_terr.add_argument("--max-slope-deg", type=float, help="Maximum longitudinal road grade in degrees")
    p_terr.add_argument("--shoulder", type=float, help="Road shoulder width in meters")
    p_terr.add_argument("--depth", type=float, help="River depth in meters")
    p_terr.add_argument("--bed-layer", type=int, help="Riverbed layer index [0..3]")
    p_terr.add_argument("--bank-layer", type=int, help="Riverbank layer index [0..3]")
    p_terr.add_argument("--profile", choices=("uniform", "natural"), help="River cross-section profile")
    p_terr.add_argument("--center", help="Sculpt center XY, e.g. '0,0'")
    p_terr.add_argument("--radius", type=float, help="Sculpt brush radius in meters")
    p_terr.add_argument("--falloff", type=float, help="Sculpt falloff distance in meters")
    p_terr.add_argument("--target-height", type=float, help="Target height for flatten_disk / flatten_path")
    p_terr.add_argument("--delta-height", type=float, help="Height delta for stamp_hill")
    p_terr.add_argument("--width", type=float, help="Full feature or path width in meters")
    p_terr.add_argument("--layer", type=int, help="Splat layer index [0..3] for painting, roads or mountains")
    p_terr.add_argument("--strength", type=float, help="Sculpt or paint strength")
    p_terr.add_argument("--sync", dest="sync", action="store_true", default=True, help="Wait for terrain rebuild (default)")
    p_terr.add_argument("--async", dest="sync", action="store_false", help="Queue rebuild asynchronously")
    p_terr.add_argument("--expected-revision", type=int, help="Optimistic concurrency guard")

    for domain, actions in {
        "motion": ["schema", "status", "validate", "inspect", "preview", "events", "input", "release"],
        "audio": ["ingest", "package", "schema", "status", "validate", "search", "inspect", "voices",
                  "streams", "preview", "export", "play", "pause", "resume", "stop", "seek",
                  "crossfade", "set-bus", "reload", "audition"],
    }.items():
        p = sub.add_parser(domain, help=f"Control {domain} with --json or --file")
        _add_target_args(p, required=domain != "audio")
        p.add_argument("action", choices=actions)
        body = p.add_mutually_exclusive_group()
        body.add_argument("--json", dest="payload")
        body.add_argument("--file", help="JSON command parameters or - for stdin")
        p.add_argument("--detail", choices=["summary", "full"], default="summary")
        p.add_argument("--expected-revision", type=int)
        if domain == "motion":
            p.add_argument("--instance", help="Stable motion instance ID")
            p.add_argument("--forward", type=float)
            p.add_argument("--turn", type=float)
            p.add_argument("--ticks", type=int)
        else:
            p.add_argument("--src", type=Path)
            p.add_argument("--library", type=Path)
            p.add_argument("--out", type=Path, help="New publication directory or .zip with seekable audio")
            p.add_argument("--tool", type=Path, help="Path to the AudioProbe executable")
            p.add_argument("--id")
            p.add_argument("--load", choices=["auto", "resident", "stream"], default="auto")
            p.add_argument("--loop-frames", type=int, nargs=2, metavar=("BEGIN", "END"))
            p.add_argument("--replace", action="store_true")
            p.add_argument("--cue", action="append", help="Repeatable for offline packaging")
            p.add_argument("--handle", type=int)

    p_phys = sub.add_parser("physics", help="Jolt physics status, raycast, shape sweep and multi-point drop-to-ground")
    _add_target_args(p_phys)
    p_phys.add_argument("action", choices=["status", "raycast", "sweep", "drop-to-ground"])
    phys_src = p_phys.add_mutually_exclusive_group()
    phys_src.add_argument("--json", dest="payload", help="JSON parameters (e.g. batch rays)")
    phys_src.add_argument("--file", help="UTF-8 JSON parameters file, or - for stdin")
    p_phys.add_argument("--origin", help="Ray origin XYZ, e.g. '0,0,100'")
    p_phys.add_argument("--dir", dest="direction", help="Ray direction XYZ, e.g. '0,0,-1'")
    p_phys.add_argument("--max-dist", type=float, help="Maximum raycast/drop distance in meters")
    p_phys.add_argument("--layers", help="Comma-separated layers (terrain,static,character,world,all)")
    p_phys.add_argument("--ignore-node", help="Node ID or path to ignore in raycast/sweep")
    p_phys.add_argument("--shape", choices=["sphere", "capsule", "box"], default="sphere")
    p_phys.add_argument("--radius", type=float, help="Sphere/capsule sweep radius in meters")
    p_phys.add_argument("--height", type=float, help="Capsule sweep total height in meters")
    p_phys.add_argument("--half-extents", help="Box sweep half extents XYZ, e.g. '0.5,0.5,0.5'")
    p_phys.add_argument("--from", dest="from_pos", help="Sweep start XYZ")
    p_phys.add_argument("--to", dest="to_pos", help="Sweep end XYZ")
    p_phys.add_argument("--node", help="Target node ID or path for drop-to-ground")
    p_phys.add_argument("--points", help="Semicolon-separated XY points '0,0;10,12' or JSON for drop-to-ground")
    p_phys.add_argument("--footprint-radius", type=float, help="Footprint probe radius in meters")
    p_phys.add_argument("--sink", type=float, help="Vertical embed sink offset in meters")
    p_phys.add_argument("--max-slope", type=float, help="Maximum allowed slope in degrees")
    p_phys.add_argument("--start-z", type=float, help="Explicit downward ray start Z")
    p_phys.add_argument("--align-normal", action="store_true", help="Align node up axis to surface normal")
    p_phys.add_argument("--apply", action="store_true", help="Write drop-to-ground transform to node (requires dev mode)")
    p_phys.add_argument("--expected-revision", type=int, help="Optimistic concurrency guard for --apply")

    p_ver = sub.add_parser("verify", help="Run automated verification suite")
    p_ver.add_argument(
        "--suite",
        choices=["smoke", "playthrough", "demo", "mobile-preview", "rhi", "cross-backend", "android", "android-character", "harmonyos", "all"],
        default="playthrough",
    )
    p_ver.add_argument("--renderer", choices=["vulkan", "dx11"], default="vulkan")
    p_ver.add_argument("--fbx-viewer", type=Path)
    p_ver.add_argument("--fbx-viewer-dx11", type=Path)
    p_ver.add_argument("--character-sample", type=Path)
    p_ver.add_argument("--scenario", choices=SCENARIOS, help="Run one demo, mobile-preview or android-character scenario")
    p_ver.add_argument("--serial", help="Device serial (for --suite android or harmonyos)")
    p_ver.add_argument("--package", default="com.gaengine.app", help="Android package name (for --suite android)")
    p_ver.add_argument("--bundle", default="com.gaengine.fbxviewer", help="HarmonyOS bundle name (for --suite harmonyos)")
    p_ver.add_argument("--socket", help="Explicit mobile socket endpoint (e.g. localabstract:aurora_agent or tcp:19801)")
    p_ver.add_argument("--model", type=Path, default=Path("tests/assets/fbx/material-uv.fbx"))
    p_ver.add_argument("--out-dir", type=Path, default=Path("tools/out/agent_phase2"))

    p_smoke = sub.add_parser("smoke-fbx", help="Run Phase 0 end-to-end verification on FBXViewer")
    p_smoke.add_argument("--viewer", required=True, type=Path)
    p_smoke.add_argument("--model", required=True, type=Path)
    p_smoke.add_argument("--renderer", choices=["vulkan", "dx11"], default="vulkan")
    p_smoke.add_argument("--out-dir", type=Path, default=Path("tools/out/agent_phase0"))
    return parser


def main() -> int:
    parser = build_parser()
    args = parser.parse_args()

    try:
        if args.subcommand == "session":
            _print_json(agent_sessions.run(args))
            return 0
        if args.subcommand == "help":
            _print_json(_help_tree())
            return 0
        if args.subcommand == "diff-png":
            _print_json(compare_png(args.a, args.b))
            return 0
        if args.subcommand == "vfx" and args.action == "compare":
            _print_json(AuroraAgentClient.vfx_compare(
                args.reference, args.actual, args.out_dir, ticks=args.ticks, threshold=args.threshold,
                reference_crop=args.reference_crop, actual_crop=args.actual_crop,
                reference_background=args.reference_background, actual_background=args.actual_background))
            return 0
        if args.subcommand == "smoke-fbx":
            return run_smoke_fbx(args.viewer, args.model, args.renderer, args.out_dir)
        if args.subcommand == "startup-bench":
            from startup_benchmark import run_benchmark
            run_benchmark(
                vk_viewer=args.vk_viewer,
                dx11_viewer=args.dx11_viewer,
                runs=args.runs,
                out_dir=args.out_dir,
                extra_model=args.extra_model,
                scenario_filter=args.scenarios,
            )
            return 0
        if args.subcommand == "verify":
            _assert(args.scenario is None or args.suite in ("demo", "mobile-preview", "android-character"), "--scenario requires a CharacterSample suite")
            _assert(args.scenario != "vfx" or args.suite == "demo", "vfx requires the Windows demo suite")
            if args.suite in ("demo", "mobile-preview", "all"):
                _assert(args.character_sample is not None, f"--character-sample is required for {args.suite}")
            if args.suite == "mobile-preview":
                _assert(args.renderer == "vulkan", "Mobile Preview requires Vulkan")
                from verify_mobile_preview import run_mobile_preview_suite
                run_mobile_preview_suite(args.character_sample, args.out_dir, args.scenario)
                return 0
            if args.suite == "demo":
                run_demo_suite(args.character_sample, args.renderer, args.out_dir, args.scenario)
                return 0
            if args.suite == "android-character":
                from verify_android_character import run_android_character_suite
                run_android_character_suite(args.serial, args.out_dir, args.scenario)
                return 0
            if args.suite == "android":
                run_android_fbxviewer_suite(args.serial, args.out_dir, package=args.package)
                return 0
            if args.suite == "harmonyos":
                run_harmonyos_fbxviewer_suite(
                    args.serial, args.out_dir, bundle=args.bundle, socket_spec=args.socket
                )
                return 0
            _assert(args.fbx_viewer is not None, f"--fbx-viewer is required for suite '{args.suite}'")
            if args.suite == "smoke":
                return run_smoke_fbx(args.fbx_viewer, args.model, args.renderer, args.out_dir)
            if args.suite == "rhi":
                run_rhi_diagnostics_suite(args.fbx_viewer, args.model, args.renderer, args.out_dir)
                return 0
            if args.suite == "cross-backend":
                _assert(args.fbx_viewer_dx11 is not None, "--fbx-viewer-dx11 is required for cross-backend suite")
                run_cross_backend_diff_suite(args.fbx_viewer, args.fbx_viewer_dx11, args.model, args.out_dir)
                return 0
            run_fbxviewer_playthrough(args.fbx_viewer, args.model, args.renderer, args.out_dir)
            if args.suite == "all":
                run_demo_suite(args.character_sample, args.renderer, args.out_dir / "demo")
            elif args.character_sample is not None:
                run_character_playthrough(args.character_sample, args.renderer, args.out_dir)
            if args.suite == "all":
                run_rhi_diagnostics_suite(args.fbx_viewer, args.model, args.renderer, args.out_dir)
            return 0

        if args.subcommand == "audio" and args.action in ("ingest", "package"):
            import audio_library
            _assert(bool(args.library), "--library is required")
            if args.action == "ingest":
                _assert(bool(args.src), "--src is required")
                result = audio_library.ingest(args.src, args.library, key=args.id, policy=args.load,
                                              loop=args.loop_frames, replace=args.replace, tool=args.tool)
            else:
                _assert(bool(args.out), "--out is required")
                result = audio_library.publish(args.library, args.out, args.cue, args.tool)
            _print_json(result)
            return 0
        if args.subcommand == "asset":
            if args.action == "ingest":
                return _run_asset_ingest_cli(args)
            if not any((args.pipe, args.session, args.android, args.tcp, args.harmonyos)):
                raise ValueError("An asset command requires a target such as --session NAME (except ingest)")

        if args.subcommand == "scene":
            payload = _scene_payload(args)
            if args.action == "expand":
                _output_document({"ops": payload}, args.output)
                return 0
            if not any((args.pipe, args.session, args.android, args.tcp, args.harmonyos)):
                raise ValueError("A scene command requires a target such as --session NAME (except expand)")
        if args.subcommand in ("render", "camera"):
            payload = _diagnostic_payload(args)
        if args.subcommand in ("mesh", "texture", "instance", "prefab"):
            command = args.subcommand + "." + args.action.replace("-", "_")
            payload = _procedural_payload(command, args)
        ctx, client = _open_target(args)
        with ctx:
            if args.subcommand == "vfx":
                if args.action == "schema":
                    reply = client.vfx_schema(detail=args.detail, module=args.module)
                elif args.action == "validate":
                    definition = _read_json(args)
                    if not isinstance(definition, dict):
                        raise ValueError("Expected an effect definition object")
                    reply = client.vfx_validate(definition, detail=args.detail, raise_on_error=False)
                else:
                    reply = client.vfx_preview(_parse_node_token(args.node), args.ticks, args.out_dir,
                                               layer=args.layer, screenshot_to_host=getattr(ctx, "screenshot_to_host", None))
                _print_json(reply)
                return 0 if reply["ok"] else 1
            if args.subcommand in ("motion", "audio"):
                payload = _load_optional_json_object(args.payload, args.file)
                if args.subcommand == "motion":
                    for key, value in (("instance_id", args.instance), ("forward", args.forward),
                                       ("turn", args.turn), ("ticks", args.ticks)):
                        if value is not None:
                            payload[key] = value
                else:
                    if args.cue:
                        _assert(len(args.cue) == 1, "Playback expects one --cue")
                        payload["cue"] = args.cue[0]
                    if args.handle is not None:
                        payload["handle"] = args.handle
                    if args.id:
                        payload["id"] = args.id
                    if args.out:
                        payload["path"] = str(args.out)
                _print_json(client.request(args.subcommand + "." + args.action.replace("-", "_"), payload,
                                           detail=args.detail, expected_revision=args.expected_revision))
                return 0
            if args.subcommand in ("mesh", "texture", "instance", "prefab"):
                # Both command segments are constrained by argparse and _PROCEDURAL_FIELDS.
                _print_json(getattr(client, command.replace(".", "_"))(**payload))
                return 0
            if args.subcommand == "terrain":
                node_tok = _parse_node_token(args.node) if args.node is not None else None
                base_payload = _load_optional_json_object(args.payload, args.file)
                if args.action == "summary":
                    _print_json(client.terrain_summary(node=node_tok, detail=args.detail))
                elif args.action == "sample":
                    pts = _parse_points_arg(args.points, 2, "--points") if args.points else base_payload.get("points")
                    _assert(bool(pts), "--points or JSON 'points' is required for terrain sample")
                    masks = ([name.strip() for name in args.masks.split(",")]
                             if args.masks is not None else base_payload.get("masks"))
                    _print_json(client.terrain_sample(
                        pts, node=node_tok if node_tok is not None else base_payload.get("node"), masks=masks,
                    ))
                elif args.action == "set-recipe":
                    fields = dict(base_payload)
                    if args.preset is not None:
                        fields["preset"] = args.preset
                    if args.landform_mode is not None:
                        fields["landform_mode"] = args.landform_mode
                    if args.seed is not None:
                        fields["seed"] = args.seed
                    if args.world_size is not None:
                        fields["world_size_xy"] = _parse_float_vec(args.world_size, 2, "--world-size")
                    if args.min_height is not None:
                        fields["min_height"] = args.min_height
                    if args.max_height is not None:
                        fields["max_height"] = args.max_height
                    if args.resolution is not None:
                        fields["heightmap_resolution"] = args.resolution
                    target_node = fields.pop("node", None)
                    recipe_obj = fields.pop("recipe", None)
                    _print_json(client.terrain_set_recipe(
                        recipe_obj,
                        node=node_tok if node_tok is not None else target_node,
                        sync=args.sync,
                        create_if_missing=args.create_if_missing or bool(fields.pop("create_if_missing", False)),
                        expected_revision=args.expected_revision,
                        **fields,
                    ))
                elif args.action == "sculpt":
                    fields = dict(base_payload)
                    op_name = fields.pop("op", None)
                    op_name = args.op or op_name
                    _assert(bool(op_name), "--op or JSON 'op' is required for terrain sculpt")
                    if args.center is not None:
                        fields["center_xy"] = _parse_float_vec(args.center, 2, "--center")
                    if args.points is not None:
                        fields["points_xy"] = _parse_points_arg(args.points, 2, "--points")
                    if args.start is not None:
                        fields["start_xy"] = _parse_float_vec(args.start, 2, "--start")
                    if args.end is not None:
                        fields["end_xy"] = _parse_float_vec(args.end, 2, "--end")
                    for arg_val, key in (
                        (args.mode, "mode"),
                        (args.height, "height"),
                        (args.branches, "branches"),
                        (args.max_slope_deg, "max_slope_deg"),
                        (args.shoulder, "shoulder"),
                        (args.depth, "depth"),
                        (args.bed_layer, "bed_layer"),
                        (args.bank_layer, "bank_layer"),
                        (args.profile, "profile"),
                        (args.radius, "radius"),
                        (args.falloff, "falloff"),
                        (args.target_height, "target_height"),
                        (args.delta_height, "delta_height"),
                        (args.width, "width"),
                        (args.layer, "layer"),
                        (args.strength, "strength"),
                    ):
                        if arg_val is not None:
                            fields[key] = arg_val
                    target_node = fields.pop("node", None)
                    _print_json(client.terrain_sculpt(
                        op_name,
                        node=node_tok if node_tok is not None else target_node,
                        sync=args.sync,
                        expected_revision=args.expected_revision,
                        **fields,
                    ))
                else:
                    _print_json(client.terrain_flush(node=node_tok))
                return 0
            if args.subcommand == "physics":
                base_payload = _load_optional_json_object(args.payload, args.file)
                layers = [s.strip() for s in args.layers.split(",") if s.strip()] if args.layers else base_payload.get("layers")
                ignore_tok = _parse_node_token(args.ignore_node) if args.ignore_node is not None else base_payload.get("ignore_node")
                if args.action == "status":
                    _print_json(client.physics_status())
                elif args.action == "raycast":
                    if "rays" in base_payload:
                        _print_json(client.physics_raycast(
                            rays=base_payload["rays"],
                            max_distance=args.max_dist if args.max_dist is not None else base_payload.get("max_distance"),
                            layers=layers,
                            ignore_node=ignore_tok,
                        ))
                    else:
                        origin = _parse_float_vec(args.origin, 3, "--origin") if args.origin else base_payload.get("origin")
                        direction = _parse_float_vec(args.direction, 3, "--dir") if args.direction else base_payload.get("direction")
                        _assert(origin is not None and direction is not None, "--origin and --dir (or JSON rays) are required")
                        _print_json(client.physics_raycast(
                            origin,
                            direction,
                            max_distance=args.max_dist if args.max_dist is not None else base_payload.get("max_distance"),
                            layers=layers,
                            ignore_node=ignore_tok,
                        ))
                elif args.action == "sweep":
                    from_pos = _parse_float_vec(args.from_pos, 3, "--from") if args.from_pos else base_payload.get("from")
                    to_pos = _parse_float_vec(args.to_pos, 3, "--to") if args.to_pos else base_payload.get("to")
                    _assert(from_pos is not None and to_pos is not None, "--from and --to are required for physics sweep")
                    he = _parse_float_vec(args.half_extents, 3, "--half-extents") if args.half_extents else base_payload.get("half_extents")
                    _print_json(client.physics_sweep(
                        from_pos,
                        to_pos,
                        shape=base_payload.get("shape", args.shape),
                        radius=args.radius if args.radius is not None else base_payload.get("radius"),
                        height=args.height if args.height is not None else base_payload.get("height"),
                        half_extents=he,
                        layers=layers,
                        ignore_node=ignore_tok,
                    ))
                else:
                    node_tok = _parse_node_token(args.node) if args.node is not None else base_payload.get("node")
                    pts = _parse_points_arg(args.points, 2, "--points") if args.points else base_payload.get("points")
                    _print_json(client.physics_drop_to_ground(
                        node=node_tok,
                        points=pts,
                        footprint_radius_m=args.footprint_radius if args.footprint_radius is not None else base_payload.get("footprint_radius_m"),
                        sink_m=args.sink if args.sink is not None else base_payload.get("sink_m"),
                        align_to_normal=True if args.align_normal else base_payload.get("align_to_normal"),
                        max_slope_deg=args.max_slope if args.max_slope is not None else base_payload.get("max_slope_deg"),
                        start_z=args.start_z if args.start_z is not None else base_payload.get("start_z"),
                        max_distance=args.max_dist if args.max_dist is not None else base_payload.get("max_distance"),
                        apply=args.apply or bool(base_payload.get("apply", False)),
                        expected_revision=args.expected_revision,
                    ))
                return 0
            if args.subcommand in ("render", "camera"):
                command = args.subcommand + "." + args.action.replace("-", "_")
                response = client.request(command, payload, detail=args.detail, raise_on_error=False)
                _print_json(response)
                return 0 if response["ok"] else 1
            if args.subcommand == "capabilities":
                _print_json(client.capabilities(args.category, args.prefix, args.detail))
                return 0
            if args.subcommand == "status":
                _print_json(client.status())
                return 0
            if args.subcommand == "cmd":
                params = json.loads(args.params)
                resp = client.request(
                    args.command,
                    params,
                    detail=args.detail,
                    expected_revision=args.expected_revision,
                    raise_on_error=False,
                )
                _print_json(resp)
                return 0 if resp.get("ok") else 1
            if args.subcommand == "step":
                _print_json(client.step(frames=args.frames, dt=args.dt))
                return 0
            if args.subcommand == "logs":
                _print_json(client.logs(args.since_seq, args.min_severity, args.limit, args.detail))
                return 0
            if args.subcommand == "profiler":
                _print_json(client.startup_profile(args.detail) if args.startup else client.profiler_snapshot(args.detail))
                return 0
            if args.subcommand == "screenshot":
                if isinstance(ctx, (AndroidAdbSession, HarmonyHdcSession)):
                    _print_json(ctx.screenshot_to_host(args.output, include_ui=args.include_ui))
                else:
                    _print_json(client.screenshot(args.output, include_ui=args.include_ui))
                return 0
            if args.subcommand == "inspect":
                _print_json(client.inspect_list() if args.path is None else client.inspect_get(args.path, args.detail))
                return 0
            if args.subcommand == "wait-until":
                expected = json.loads(args.value)
                _print_json(client.wait_until(
                    args.path, args.op, expected, max_frames=args.max_frames, dt=args.dt))
                return 0
            if args.subcommand == "checkpoint":
                if args.action == "list":
                    _print_json(client.checkpoint_list())
                elif args.action == "save":
                    _assert(bool(args.id), "--id is required for checkpoint save")
                    _print_json(client.checkpoint_save(args.id))
                else:
                    _assert(bool(args.id), "--id is required for checkpoint restore")
                    _print_json(client.checkpoint_restore(args.id))
                return 0
            if args.subcommand == "input":
                if args.action == "clear":
                    _print_json(client.input_clear())
                elif args.action == "tap":
                    _assert(bool(args.key), "--key is required for input tap")
                    _print_json(client.key_tap(args.key, args.delay_frames))
                elif args.action == "hold":
                    _assert(bool(args.key), "--key is required for input hold")
                    _print_json(client.key_hold(args.key, args.frames, args.delay_frames))
                elif args.action == "touch-tap":
                    _assert(args.x is not None and args.y is not None, "--x and --y are required for touch-tap")
                    _print_json(client.touch_tap(args.x, args.y, pointer_id=args.pointer_id,
                                                 normalized=args.normalized, delay_frames=args.delay_frames))
                elif args.action == "touch-drag":
                    _assert(args.from_pos is not None and args.to_pos is not None,
                            "--from and --to are required for touch-drag")
                    _print_json(client.touch_drag(args.from_pos, args.to_pos, frames=args.frames,
                                                  pointer_id=args.pointer_id, normalized=args.normalized,
                                                  delay_frames=args.delay_frames))
                else:
                    _assert(args.center is not None and args.start_distance is not None and args.end_distance is not None,
                            "--center, --start-distance, and --end-distance are required for touch-pinch")
                    _print_json(client.touch_pinch(args.center, args.start_distance, args.end_distance,
                                                   frames=args.frames, normalized=args.normalized,
                                                   delay_frames=args.delay_frames))
                return 0
            if args.subcommand == "renderdoc":
                reply = (client.renderdoc_status() if args.action == "status" else
                         client.renderdoc_capture(args.frames, delay=args.delay))
                _print_json(reply)
                return 0 if reply["ok"] else 1
            if args.subcommand == "rhi":
                if args.action == "capture":
                    _print_json(client.rhi_capture_frame(args.detail))
                elif args.action == "passes":
                    _print_json(client.rhi_list_passes())
                elif args.action == "work":
                    _assert(args.work_index is not None, "--work-index is required")
                    _print_json(client.rhi_inspect_work(args.work_index))
                elif args.action == "dump":
                    _assert(args.pass_index is not None and bool(args.output), "--pass-index and --output are required")
                    att = args.attachment if args.attachment is not None else "color"
                    if isinstance(ctx, (AndroidAdbSession, HarmonyHdcSession)):
                        _print_json(ctx.dump_pass_target_to_host(args.pass_index, args.output, attachment=att))
                    else:
                        _print_json(client.rhi_dump_pass_target(args.pass_index, args.output, att))
                elif args.action == "export-target":
                    _assert(bool(args.output), "--output is required for rhi export-target")
                    att = args.attachment if args.attachment is not None else "hiz_mip0"
                    _print_json(client.rhi_export_target(att, args.output))
                else:
                    _assert(args.pass_index is not None and args.x is not None and args.y is not None,
                            "--pass-index, --x, and --y are required")
                    att = args.attachment if args.attachment is not None else "color"
                    _print_json(client.rhi_pick_pixel(args.pass_index, args.x, args.y, att))
                return 0
            if args.subcommand == "asset":
                if args.action == "summary":
                    _print_json(client.asset_summary(biome=args.biome))
                elif args.action == "search":
                    _print_json(client.asset_search(
                        query=args.query,
                        category=args.category,
                        subcategory=args.subcategory,
                        biome=args.biome,
                        tags=args.tag,
                        min_size_m=args.min_size,
                        max_size_m=args.max_size,
                        scale_class=args.scale_class,
                        max_lod0_tris=args.max_tris,
                        shading_model=args.shading_model,
                        offset=args.offset,
                        limit=args.limit,
                        detail=args.detail,
                    ))
                elif args.action == "inspect":
                    ids = args.asset_id or []
                    _assert(bool(ids), "--id is required")
                    if len(ids) == 1:
                        _print_json(client.asset_inspect(ids[0]))
                    else:
                        _print_json(client.asset_inspect(ids=ids))
                elif args.action == "recommend":
                    _print_json(client.asset_recommend_palette(
                        biome=args.biome,
                        theme=args.theme,
                        mood=args.mood,
                        target_albedo_range=args.albedo_range,
                    ))
                elif args.action == "reload":
                    _print_json(client.asset_reload_catalog(library=args.library))
                elif args.action == "validate":
                    _assert(bool(args.path), "--path is required")
                    _print_json(client.asset_validate(args.kind, path=args.path))
                elif args.action == "patch":
                    _assert(bool(args.path), "--path is required")
                    _print_json(client.asset_patch(args.path, args.kind, json.loads(args.ops), dry_run=not args.apply))
                else:
                    _assert(bool(args.token), "--token is required")
                    _print_json(client.asset_rollback(args.token))
                return 0
            if args.subcommand == "scene":
                component = args.component[0] if args.component else None
                node_tok = _parse_node_token(args.node) if args.node is not None else None
                parent_tok = _parse_node_token(args.parent) if args.parent is not None else None
                if args.action == "schema":
                    _print_json(client.scene_schema(component, args.detail))
                elif args.action == "tree":
                    _print_json(client.scene_tree(root=node_tok, max_depth=args.max_depth, detail=args.detail))
                elif args.action == "query":
                    _print_json(client.scene_query(detail=args.detail, **payload))
                elif args.action == "query-spatial":
                    _print_json(client.request("scene.query_spatial", payload, detail=args.detail))
                elif args.action == "overlaps":
                    _print_json(client.scene_overlaps(detail=args.detail, **payload))
                elif args.action == "get":
                    _assert(node_tok is not None, "--node is required")
                    _print_json(client.scene_get_node(node_tok, args.detail))
                elif args.action == "create":
                    _print_json(client.scene_create_node(
                        args.name or payload.get("name", "Node"),
                        parent=parent_tok if parent_tok is not None else payload.get("parent"),
                        active=payload.get("active", True),
                        tags=payload.get("tags"),
                        flags=payload.get("flags"),
                        transform=payload.get("transform"),
                        components=payload.get("components"),
                    ))
                elif args.action == "export-template":
                    _assert(node_tok is not None, "--node is required")
                    _output_document(client.scene_export_template(node_tok, args.name), args.output)
                elif args.action == "duplicate":
                    _assert(node_tok is not None, "--node is required")
                    if parent_tok is not None:
                        payload["parent"] = parent_tok
                    if args.name:
                        payload["name"] = args.name
                    _print_json(client.scene_duplicate_node(node_tok, expected_revision=args.expected_revision, **payload))
                elif args.action == "delete":
                    _assert(node_tok is not None, "--node is required")
                    _print_json(client.scene_delete_node(node_tok, force=args.force))
                elif args.action == "set":
                    _assert(node_tok is not None, "--node is required")
                    _print_json(client.scene_set(
                        node_tok,
                        name=args.name or payload.get("name"),
                        active=payload.get("active"),
                        tags=payload.get("tags"),
                        transform=payload.get("transform"),
                        components=payload.get("components"),
                        dry_run=args.dry_run,
                        expected_revision=args.expected_revision,
                    ))
                elif args.action == "invoke":
                    _assert(bool(node_tok is not None and args.component and args.action_name),
                            "--node, --component and --action-name are required")
                    _print_json(client.scene_invoke(node_tok, component, args.action_name, payload))
                elif args.action == "batch":
                    resp = client.scene_batch_preview(
                        payload, compact=args.detail == "summary", expected_revision=args.expected_revision,
                        capture=args.capture, include_ui=args.include_ui, settle_frames=args.settle_frames,
                        check_errors=args.check_errors, screenshot_to_host=getattr(ctx, "screenshot_to_host", None),
                    )
                    _print_json(resp)
                    return 0 if resp["ok"] else 1
                elif args.action == "spawn":
                    _print_json(client.scene_spawn_primitive(
                        payload.get("primitive", args.primitive),
                        name=args.name or payload.get("name"),
                        parent=parent_tok if parent_tok is not None else payload.get("parent"),
                        size=payload.get("size"),
                        segments=payload.get("segments"),
                        position=payload.get("position"),
                        rotation_euler_deg=payload.get("rotation_euler_deg"),
                        scale=payload.get("scale"),
                        base_color=payload.get("base_color"),
                        metallic=payload.get("metallic"),
                        roughness=payload.get("roughness"),
                        emissive=payload.get("emissive"),
                    ))
                elif args.action == "load-model":
                    _assert(bool(args.path), "--path is required")
                    _print_json(client.scene_load_model(args.path, node=node_tok, name=args.name, parent=parent_tok))
                elif args.action == "undo":
                    _print_json(client.scene_undo())
                elif args.action == "redo":
                    _print_json(client.scene_redo())
                elif args.action == "export":
                    _print_json(client.scene_export())
                elif args.action == "save":
                    _assert(bool(args.path), "--path is required")
                    _print_json(client.scene_save(args.path, **({"finalize": True} if args.finalize else {})))
                elif args.action == "load-async":
                    response = client.scene_load_async(path=args.path, document=payload if not args.path else None,
                        workers=args.workers, max_cpu_bytes=args.max_cpu_bytes, expected_revision=args.expected_revision)
                    if args.wait:
                        response = client.scene_load_wait(response["result"]["id"])
                    _print_json(response)
                    if args.wait and not response["result"]["committed"]:
                        return 1
                elif args.action == "load-status":
                    _print_json(client.scene_load_status(args.load_id))
                elif args.action == "load-cancel":
                    _print_json(client.scene_load_cancel(args.load_id))
                else:
                    _print_json(client.scene_load(path=args.path, document=payload if not args.path else None))
                return 0
    except (AuroraAgentError, AssertionError, ValueError, OSError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
