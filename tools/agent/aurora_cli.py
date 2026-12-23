"""CLI wrapper and Phase 0 smoke verification runner for AuroraEngine AgentServer."""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path
from typing import Any, Dict

from aurora_client import AuroraAgentError, AuroraPipeClient, AuroraSession, compare_png
from playthrough_suite import (
    run_character_playthrough,
    run_cross_backend_diff_suite,
    run_fbxviewer_playthrough,
    run_particle_playthrough,
    run_rhi_diagnostics_suite,
)


def _print_json(data: Dict[str, Any]) -> None:
    print(json.dumps(data, ensure_ascii=False, indent=2))


def _help_tree() -> Dict[str, Any]:
    return {
        "name": "aurora_cli",
        "version": "0.1.0",
        "commands": {
            "help": "Print CLI capability tree (--tree --json).",
            "capabilities": "Query running engine agent.capabilities.",
            "status": "Query running engine agent.status.",
            "cmd": "Send an arbitrary agent command envelope.",
            "step": "Pause and step simulation deterministically by N frames.",
            "logs": "Query structured in-memory log ring buffer.",
            "profiler": "Fetch structured profiler snapshot.",
            "screenshot": "Capture current rendered frame to PNG with basic image stats.",
            "inspect": "List or query runtime inspect nodes.",
            "wait-until": "Pause and step until an inspect condition matches.",
            "checkpoint": "Save, restore, or list checkpoints.",
            "input": "Schedule injected key/mouse input or clear.",
            "diff-png": "Compare two PNG images (MAE/PSNR/changed_ratio).",
            "rhi": "Capture RHI frame model, inspect draws/dispatches, dump pass targets, or pick pixels.",
            "asset": "Validate, dry-run/apply patch, or rollback JSON assets.",
            "verify": "Run verification suites (smoke | playthrough | rhi | cross-backend | particles | all).",
            "smoke-fbx": "Run end-to-end Phase 0 verification against FBXViewer.",
        },
    }


def _assert(cond: bool, message: str) -> None:
    if not cond:
        raise AssertionError(message)


def run_smoke_fbx(viewer: Path, model: Path, renderer: str, out_dir: Path) -> int:
    model = model.resolve()
    out_dir = out_dir.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    png_path = out_dir / f"smoke_{renderer}.png"

    print(f"[smoke-fbx] renderer={renderer} viewer={viewer} model={model}")

    # 1. Dev mode headless end-to-end flow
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
                         "sim.pause", "sim.step", "capture.screenshot", "fbxviewer.open_model", "fbxviewer.set_wireframe"):
            _assert(required in cmd_names, f"missing command {required}")

        status = client.status()
        _assert(status["ok"] is True, "agent.status failed")
        host = status["result"]["host"]
        _assert(host["renderer"] == renderer, f"expected renderer {renderer}, got {host['renderer']}")
        _assert(host["headless"] is True, "expected headless=true")
        initial_rev = status["revision"]

        # Pause simulation and verify frame stays paused before stepping
        paused = client.pause()
        _assert(paused["result"]["mode"] == "paused", "sim.pause failed")

        # Enable profiler capture dynamically before stepping
        prof_enable = client.cvar_set("prof.Enabled", True)
        _assert(prof_enable["ok"] is True and prof_enable["result"]["value"] is True, "enabling prof.Enabled failed")

        # Open model (bumps revision)
        opened = client.request("fbxviewer.open_model", {"path": str(model)})
        _assert(opened["ok"] is True, "fbxviewer.open_model failed")
        _assert(opened["revision"] > initial_rev, "expected revision bump after open_model")

        # Verify stale_revision rejection with old revision
        stale = client.request(
            "fbxviewer.set_wireframe",
            {"mode": "overlay"},
            expected_revision=initial_rev,
            raise_on_error=False,
        )
        _assert(stale["ok"] is False and stale["error"]["code"] == "stale_revision", f"expected stale_revision, got {stale}")

        # Mutate wireframe and step deterministically
        wf = client.request("fbxviewer.set_wireframe", {"mode": "off"})
        _assert(wf["result"]["wireframe"] == "off", "set_wireframe off failed")

        before_frame = client.status()["result"]["simulation"]["frame_index"]
        stepped = client.step(frames=5, dt=1.0 / 60.0)
        _assert(stepped["result"]["stepped_frames"] == 5, "sim.step did not step 5 frames")
        after_frame = stepped["result"]["simulation"]["frame_index"]
        _assert(after_frame == before_frame + 5, f"expected frame {before_frame + 5}, got {after_frame}")

        # CVar describe & set roundtrip
        cvar_info = client.cvar_describe("fbxviewer.FontSize")
        _assert(cvar_info["ok"] is True, "cvar.describe failed")
        cvar_updated = client.cvar_set("fbxviewer.FontSize", 20.0)
        _assert(abs(float(cvar_updated["result"]["value"]) - 20.0) < 1e-4, "cvar.set did not update FontSize")

        # Capture screenshot (3D only, no UI)
        shot = client.screenshot(png_path, include_ui=False)
        _assert(png_path.is_file() and png_path.stat().st_size > 0, "screenshot PNG missing or empty")
        stats = shot["result"]["stats"]
        _assert(stats["non_black_ratio"] > 0.01, f"screenshot appears blank: {stats}")

        # Profiler snapshot
        prof_sum = client.profiler_snapshot(detail="summary")
        _assert(prof_sum["ok"] is True and prof_sum["result"]["latest_frame"] is not None, "profiler.snapshot missing frame")
        prof_full = client.profiler_snapshot(detail="full")
        _assert(prof_full["ok"] is True and "hierarchy_nodes" in prof_full["result"]["latest_frame"], "profiler full missing hierarchy_nodes")

        # Logs query: ensure 0 errors
        err_logs = client.logs(since_seq=0, min_severity="error", limit=50)
        _assert(err_logs["ok"] is True, "logs.query failed")
        _assert(err_logs["result"]["count"] == 0, f"unexpected error logs: {err_logs['result']['entries']}")

    _assert(session.exit_code == 0, f"expected exit code 0, got {session.exit_code}")
    stdout, stderr = session.read_output()
    if renderer == "vulkan":
        _assert("Validation Error" not in (stdout + stderr), f"Vulkan validation error detected:\n{stdout}\n{stderr}")

    # 2. Verify readonly mode strictly blocks mutating commands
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
    p_caps.add_argument("--pipe", required=True)
    p_caps.add_argument("--category")
    p_caps.add_argument("--prefix")
    p_caps.add_argument("--detail", choices=["summary", "full"], default="summary")

    p_status = sub.add_parser("status", help="Query agent.status")
    p_status.add_argument("--pipe", required=True)

    p_cmd = sub.add_parser("cmd", help="Invoke an arbitrary command")
    p_cmd.add_argument("--pipe", required=True)
    p_cmd.add_argument("command")
    p_cmd.add_argument("--params", default="{}")
    p_cmd.add_argument("--detail", choices=["summary", "full"])
    p_cmd.add_argument("--expected-revision", type=int)

    p_step = sub.add_parser("step", help="Pause and step simulation")
    p_step.add_argument("--pipe", required=True)
    p_step.add_argument("--frames", type=int, default=1)
    p_step.add_argument("--dt", type=float)

    p_logs = sub.add_parser("logs", help="Query log ring buffer")
    p_logs.add_argument("--pipe", required=True)
    p_logs.add_argument("--since-seq", type=int, default=0)
    p_logs.add_argument("--min-severity", choices=["error", "warning", "info"], default="info")
    p_logs.add_argument("--limit", type=int)
    p_logs.add_argument("--detail", choices=["summary", "full"], default="summary")

    p_prof = sub.add_parser("profiler", help="Fetch profiler snapshot")
    p_prof.add_argument("--pipe", required=True)
    p_prof.add_argument("--detail", choices=["summary", "full"], default="summary")

    p_shot = sub.add_parser("screenshot", help="Capture screenshot to PNG")
    p_shot.add_argument("--pipe", required=True)
    p_shot.add_argument("--output", required=True)
    p_shot.add_argument("--include-ui", action="store_true")

    p_ins = sub.add_parser("inspect", help="List or query runtime inspect paths")
    p_ins.add_argument("--pipe", required=True)
    p_ins.add_argument("path", nargs="?", default=None)
    p_ins.add_argument("--detail", choices=["summary", "full"], default="summary")

    p_wait = sub.add_parser("wait-until", help="Step until inspect path matches condition")
    p_wait.add_argument("--pipe", required=True)
    p_wait.add_argument("--path", required=True)
    p_wait.add_argument("--op", choices=["eq", "neq", "gt", "gte", "lt", "lte", "contains"], default="eq")
    p_wait.add_argument("--value", required=True, help="JSON-encoded expected value")
    p_wait.add_argument("--max-frames", type=int, default=120)
    p_wait.add_argument("--dt", type=float)

    p_cp = sub.add_parser("checkpoint", help="Manage runtime checkpoints")
    p_cp.add_argument("--pipe", required=True)
    p_cp.add_argument("action", choices=["save", "restore", "list"])
    p_cp.add_argument("--id")

    p_in = sub.add_parser("input", help="Inject key or mouse input")
    p_in.add_argument("--pipe", required=True)
    p_in.add_argument("action", choices=["tap", "hold", "clear"])
    p_in.add_argument("--key")
    p_in.add_argument("--frames", type=int, default=1)
    p_in.add_argument("--delay-frames", type=int, default=0)

    p_diff = sub.add_parser("diff-png", help="Compare two PNG files")
    p_diff.add_argument("a", type=Path)
    p_diff.add_argument("b", type=Path)

    p_rhi = sub.add_parser("rhi", help="RHI frame diagnostics commands")
    p_rhi.add_argument("--pipe", required=True)
    p_rhi.add_argument("action", choices=["capture", "passes", "work", "dump", "pick"])
    p_rhi.add_argument("--detail", choices=["summary", "full"], default="summary")
    p_rhi.add_argument("--work-index", type=int)
    p_rhi.add_argument("--pass-index", type=int)
    p_rhi.add_argument("--attachment", choices=["color", "depth"], default="color")
    p_rhi.add_argument("--output")
    p_rhi.add_argument("--x", type=int)
    p_rhi.add_argument("--y", type=int)

    p_asset = sub.add_parser("asset", help="Declarative asset validation and patch commands")
    p_asset.add_argument("--pipe", required=True)
    p_asset.add_argument("action", choices=["validate", "patch", "rollback"])
    p_asset.add_argument("--kind", default="scene_preset")
    p_asset.add_argument("--path")
    p_asset.add_argument("--ops", default="[]")
    p_asset.add_argument("--apply", action="store_true")
    p_asset.add_argument("--token")

    p_ver = sub.add_parser("verify", help="Run automated verification suite")
    p_ver.add_argument("--suite", choices=["smoke", "playthrough", "rhi", "cross-backend", "particles", "all"], default="playthrough")
    p_ver.add_argument("--renderer", choices=["vulkan", "dx11"], default="vulkan")
    p_ver.add_argument("--fbx-viewer", required=True, type=Path)
    p_ver.add_argument("--fbx-viewer-dx11", type=Path)
    p_ver.add_argument("--character-sample", type=Path)
    p_ver.add_argument("--particle-viewer", type=Path)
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
        if args.subcommand == "capabilities":
            _print_json(AuroraPipeClient(args.pipe).capabilities(args.category, args.prefix, args.detail))
            return 0
        if args.subcommand == "status":
            _print_json(AuroraPipeClient(args.pipe).status())
            return 0
        if args.subcommand == "cmd":
            params = json.loads(args.params)
            resp = AuroraPipeClient(args.pipe).request(
                args.command,
                params,
                detail=args.detail,
                expected_revision=args.expected_revision,
                raise_on_error=False,
            )
            _print_json(resp)
            return 0 if resp.get("ok") else 1
        if args.subcommand == "step":
            _print_json(AuroraPipeClient(args.pipe).step(frames=args.frames, dt=args.dt))
            return 0
        if args.subcommand == "logs":
            _print_json(AuroraPipeClient(args.pipe).logs(args.since_seq, args.min_severity, args.limit, args.detail))
            return 0
        if args.subcommand == "profiler":
            _print_json(AuroraPipeClient(args.pipe).profiler_snapshot(args.detail))
            return 0
        if args.subcommand == "screenshot":
            _print_json(AuroraPipeClient(args.pipe).screenshot(args.output, include_ui=args.include_ui))
            return 0
        if args.subcommand == "inspect":
            client = AuroraPipeClient(args.pipe)
            _print_json(client.inspect_list() if args.path is None else client.inspect_get(args.path, args.detail))
            return 0
        if args.subcommand == "wait-until":
            expected = json.loads(args.value)
            _print_json(AuroraPipeClient(args.pipe).wait_until(
                args.path, args.op, expected, max_frames=args.max_frames, dt=args.dt))
            return 0
        if args.subcommand == "checkpoint":
            client = AuroraPipeClient(args.pipe)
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
            client = AuroraPipeClient(args.pipe)
            if args.action == "clear":
                _print_json(client.input_clear())
            elif args.action == "tap":
                _assert(bool(args.key), "--key is required for input tap")
                _print_json(client.key_tap(args.key, args.delay_frames))
            else:
                _assert(bool(args.key), "--key is required for input hold")
                _print_json(client.key_hold(args.key, args.frames, args.delay_frames))
            return 0
        if args.subcommand == "diff-png":
            _print_json(compare_png(args.a, args.b))
            return 0
        if args.subcommand == "rhi":
            client = AuroraPipeClient(args.pipe)
            if args.action == "capture":
                _print_json(client.rhi_capture_frame(args.detail))
            elif args.action == "passes":
                _print_json(client.rhi_list_passes())
            elif args.action == "work":
                _assert(args.work_index is not None, "--work-index is required")
                _print_json(client.rhi_inspect_work(args.work_index))
            elif args.action == "dump":
                _assert(args.pass_index is not None and bool(args.output), "--pass-index and --output are required")
                _print_json(client.rhi_dump_pass_target(args.pass_index, args.output, args.attachment))
            else:
                _assert(args.pass_index is not None and args.x is not None and args.y is not None,
                        "--pass-index, --x, and --y are required")
                _print_json(client.rhi_pick_pixel(args.pass_index, args.x, args.y, args.attachment))
            return 0
        if args.subcommand == "asset":
            client = AuroraPipeClient(args.pipe)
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
        if args.subcommand == "verify":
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
        if args.subcommand == "smoke-fbx":
            return run_smoke_fbx(args.viewer, args.model, args.renderer, args.out_dir)
    except (AuroraAgentError, AssertionError, json.JSONDecodeError, FileNotFoundError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
