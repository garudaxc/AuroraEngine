"""CLI wrapper and automated verification runner for AuroraEngine AgentServer (Windows + Android)."""

from __future__ import annotations

import argparse
import json
import sys
from contextlib import nullcontext
from pathlib import Path
from typing import Any, Dict, Tuple

from aurora_client import (
    AndroidAdbSession,
    AuroraAgentClient,
    AuroraAgentError,
    AuroraPipeClient,
    AuroraSession,
    AuroraTcpClient,
    HarmonyHdcSession,
    compare_png,
)
from playthrough_suite import (
    run_android_fbxviewer_suite,
    run_character_playthrough,
    run_cross_backend_diff_suite,
    run_fbxviewer_playthrough,
    run_harmonyos_fbxviewer_suite,
    run_particle_playthrough,
    run_rhi_diagnostics_suite,
)


def _print_json(data: Dict[str, Any]) -> None:
    print(json.dumps(data, ensure_ascii=False, indent=2))


def _help_tree() -> Dict[str, Any]:
    return {
        "name": "aurora_cli",
        "version": "0.2.0",
        "transports": {
            "pipe": "--pipe <name> (Windows Named Pipe)",
            "tcp": "--tcp <host:port> (Direct TCP / adb or hdc forward)",
            "android": "--android [--serial <id>] [--socket aurora_agent] [--package com.gaengine.app]",
            "harmonyos": "--harmonyos [--serial <id>] [--socket tcp:19801|localabstract:aurora_agent] [--bundle com.gaengine.fbxviewer]",
        },
        "commands": {
            "help": "Print CLI capability tree (--tree --json).",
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
            "asset": "Validate, dry-run/apply patch, or rollback JSON assets.",
            "scene": "Inspect and dynamically edit 3D scene graph nodes, components, primitives, lights, and cameras.",
            "verify": "Run verification suites (smoke | playthrough | rhi | cross-backend | particles | android | harmonyos | all).",
            "smoke-fbx": "Run end-to-end Phase 0 verification against FBXViewer.",
        },
    }


def _assert(cond: bool, message: str) -> None:
    if not cond:
        raise AssertionError(message)


def _add_target_args(p: argparse.ArgumentParser) -> None:
    grp = p.add_mutually_exclusive_group(required=True)
    grp.add_argument("--pipe", help="Windows Named Pipe name")
    grp.add_argument("--tcp", help="TCP endpoint host:port")
    grp.add_argument("--android", action="store_true", help="Attach to running Android app via adb forward")
    grp.add_argument("--harmonyos", action="store_true", help="Attach to running HarmonyOS app via hdc fport")
    p.add_argument("--serial", help="Device serial (with --android or --harmonyos)")
    p.add_argument("--package", default="com.gaengine.app", help="Android package name (with --android)")
    p.add_argument("--bundle", default="com.gaengine.fbxviewer", help="HarmonyOS bundle name (with --harmonyos)")
    p.add_argument("--socket", help="Mobile agent socket endpoint (Android default: aurora_agent; HarmonyOS default: tcp:19801)")


def _open_target(args: argparse.Namespace) -> Tuple[Any, AuroraAgentClient]:
    if args.pipe:
        client = AuroraPipeClient(args.pipe)
        return nullcontext(client), client
    if args.tcp:
        host, sep, port_str = args.tcp.rpartition(":")
        _assert(bool(sep) and bool(port_str), f"Expected host:port for --tcp, got '{args.tcp}'")
        client = AuroraTcpClient(host or "127.0.0.1", int(port_str))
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
    ro_session.stop(force=True)

    print(
        f"[smoke-fbx] PASSED ({renderer}): png={png_path} "
        f"non_black_ratio={stats['non_black_ratio']:.4f} "
        f"luma_stddev={stats['luma_stddev']:.2f} "
        f"commands={len(cmd_names)}"
    )
    return 0


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(prog="aurora_cli", description="AuroraEngine Agent CLI")
    sub = parser.add_subparsers(dest="subcommand", required=True)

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

    p_rhi = sub.add_parser("rhi", help="RHI frame diagnostics commands")
    _add_target_args(p_rhi)
    p_rhi.add_argument("action", choices=["capture", "passes", "work", "dump", "pick"])
    p_rhi.add_argument("--detail", choices=["summary", "full"], default="summary")
    p_rhi.add_argument("--work-index", type=int)
    p_rhi.add_argument("--pass-index", type=int)
    p_rhi.add_argument("--attachment", choices=["color", "depth"], default="color")
    p_rhi.add_argument("--output")
    p_rhi.add_argument("--x", type=int)
    p_rhi.add_argument("--y", type=int)

    p_asset = sub.add_parser("asset", help="Declarative asset validation and patch commands")
    _add_target_args(p_asset)
    p_asset.add_argument("action", choices=["validate", "patch", "rollback"])
    p_asset.add_argument("--kind", default="scene_preset")
    p_asset.add_argument("--path")
    p_asset.add_argument("--ops", default="[]")
    p_asset.add_argument("--apply", action="store_true")
    p_asset.add_argument("--token")

    p_scene = sub.add_parser("scene", help="Unified 3D scene graph inspection and live editing")
    _add_target_args(p_scene)
    p_scene.add_argument("action", choices=[
        "schema", "tree", "query", "get", "create", "delete", "set", "invoke",
        "batch", "spawn", "load-model", "undo", "redo", "export", "save", "load",
    ])
    p_scene.add_argument("--node")
    p_scene.add_argument("--name")
    p_scene.add_argument("--parent")
    p_scene.add_argument("--component")
    p_scene.add_argument("--action-name")
    p_scene.add_argument("--primitive", choices=["box", "sphere", "plane", "cylinder", "cone"], default="box")
    p_scene.add_argument("--path")
    p_scene.add_argument("--json", dest="payload", default="{}")
    p_scene.add_argument("--detail", choices=["summary", "full"], default="summary")
    p_scene.add_argument("--max-depth", type=int)
    p_scene.add_argument("--force", action="store_true")
    p_scene.add_argument("--dry-run", action="store_true")

    p_ver = sub.add_parser("verify", help="Run automated verification suite")
    p_ver.add_argument(
        "--suite",
        choices=["smoke", "playthrough", "rhi", "cross-backend", "particles", "android", "harmonyos", "all"],
        default="playthrough",
    )
    p_ver.add_argument("--renderer", choices=["vulkan", "dx11"], default="vulkan")
    p_ver.add_argument("--fbx-viewer", type=Path)
    p_ver.add_argument("--fbx-viewer-dx11", type=Path)
    p_ver.add_argument("--character-sample", type=Path)
    p_ver.add_argument("--particle-viewer", type=Path)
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
        if args.subcommand == "help":
            _print_json(_help_tree())
            return 0
        if args.subcommand == "diff-png":
            _print_json(compare_png(args.a, args.b))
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
            if args.suite == "particles":
                _assert(args.particle_viewer is not None, "--particle-viewer is required for particles suite")
                run_particle_playthrough(args.particle_viewer, args.renderer, args.out_dir)
                return 0
            run_fbxviewer_playthrough(args.fbx_viewer, args.model, args.renderer, args.out_dir)
            if args.character_sample is not None:
                run_character_playthrough(args.character_sample, args.renderer, args.out_dir)
            if args.suite == "all":
                run_rhi_diagnostics_suite(args.fbx_viewer, args.model, args.renderer, args.out_dir)
                if args.particle_viewer is not None:
                    run_particle_playthrough(args.particle_viewer, args.renderer, args.out_dir)
            return 0

        ctx, client = _open_target(args)
        with ctx:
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
                    if isinstance(ctx, (AndroidAdbSession, HarmonyHdcSession)):
                        _print_json(ctx.dump_pass_target_to_host(args.pass_index, args.output, attachment=args.attachment))
                    else:
                        _print_json(client.rhi_dump_pass_target(args.pass_index, args.output, args.attachment))
                else:
                    _assert(args.pass_index is not None and args.x is not None and args.y is not None,
                            "--pass-index, --x, and --y are required")
                    _print_json(client.rhi_pick_pixel(args.pass_index, args.x, args.y, args.attachment))
                return 0
            if args.subcommand == "asset":
                if args.action == "validate":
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
                payload = json.loads(args.payload)
                if args.action == "schema":
                    _print_json(client.scene_schema(args.component, args.detail))
                elif args.action == "tree":
                    _print_json(client.scene_tree(root=args.node, max_depth=args.max_depth, detail=args.detail))
                elif args.action == "query":
                    _print_json(client.scene_query(
                        name=args.name,
                        components=payload.get("components"),
                        tag=payload.get("tag"),
                        path_prefix=payload.get("path_prefix"),
                        active_only=bool(payload.get("active_only", False)),
                        limit=payload.get("limit"),
                        detail=args.detail,
                    ))
                elif args.action == "get":
                    _assert(bool(args.node), "--node is required")
                    _print_json(client.scene_get_node(args.node, args.detail))
                elif args.action == "create":
                    _print_json(client.scene_create_node(
                        args.name or payload.get("name", "Node"),
                        parent=args.parent or payload.get("parent"),
                        active=payload.get("active", True),
                        tags=payload.get("tags"),
                        transform=payload.get("transform"),
                        components=payload.get("components"),
                    ))
                elif args.action == "delete":
                    _assert(bool(args.node), "--node is required")
                    _print_json(client.scene_delete_node(args.node, force=args.force))
                elif args.action == "set":
                    _assert(bool(args.node), "--node is required")
                    _print_json(client.scene_set(
                        args.node,
                        name=args.name or payload.get("name"),
                        active=payload.get("active"),
                        tags=payload.get("tags"),
                        transform=payload.get("transform"),
                        components=payload.get("components"),
                        dry_run=args.dry_run,
                    ))
                elif args.action == "invoke":
                    _assert(bool(args.node and args.component and args.action_name),
                            "--node, --component and --action-name are required")
                    _print_json(client.scene_invoke(args.node, args.component, args.action_name, payload))
                elif args.action == "batch":
                    ops = payload if isinstance(payload, list) else payload.get("ops", [])
                    _print_json(client.scene_batch(ops))
                elif args.action == "spawn":
                    _print_json(client.scene_spawn_primitive(
                        args.primitive,
                        name=args.name or payload.get("name"),
                        parent=args.parent or payload.get("parent"),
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
                    _print_json(client.scene_load_model(args.path, node=args.node, name=args.name, parent=args.parent))
                elif args.action == "undo":
                    _print_json(client.scene_undo())
                elif args.action == "redo":
                    _print_json(client.scene_redo())
                elif args.action == "export":
                    _print_json(client.scene_export())
                elif args.action == "save":
                    _assert(bool(args.path), "--path is required")
                    _print_json(client.scene_save(args.path))
                else:
                    _print_json(client.scene_load(path=args.path, document=payload if not args.path else None))
                return 0
    except (AuroraAgentError, AssertionError, json.JSONDecodeError, FileNotFoundError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
