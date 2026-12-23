"""Automated startup benchmark runner for FBXViewer (Windows).

Uses only the Python standard library. Collects both external wall-clock
process launch timings and internal StartupProfiler JSON metrics across
windowed/headless/model/offline/agent-pipe scenarios.
"""

from __future__ import annotations

import argparse
import json
import math
import statistics
import subprocess
import sys
import tempfile
import time
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Dict, List, Optional, Sequence

from aurora_client import AuroraAgentError, AuroraSession


@dataclass(frozen=True)
class BenchmarkScenario:
    name: str
    description: str
    renderer: str
    kind: str  # "preview" | "render" | "agent_pipe"
    headless: bool = False
    model: Optional[Path] = None


def _percentile(values: Sequence[float], pct: float) -> float:
    if not values:
        return 0.0
    ordered = sorted(values)
    if len(ordered) == 1:
        return ordered[0]
    rank = (len(ordered) - 1) * pct
    lo = math.floor(rank)
    hi = math.ceil(rank)
    if lo == hi:
        return ordered[lo]
    return ordered[lo] + (ordered[hi] - ordered[lo]) * (rank - lo)


def _stats_block(values: Sequence[float]) -> Dict[str, Any]:
    if not values:
        return {}
    return {
        "count": len(values),
        "run1": round(values[0], 2),
        "min": round(min(values), 2),
        "median": round(statistics.median(values), 2),
        "mean": round(statistics.mean(values), 2),
        "p95": round(_percentile(values, 0.95), 2),
        "max": round(max(values), 2),
    }


def _default_scenarios(repo_root: Path, extra_model: Optional[Path]) -> List[BenchmarkScenario]:
    material_uv = repo_root / "tests" / "assets" / "fbx" / "material-uv.fbx"
    skinned = repo_root / "tests" / "assets" / "fbx" / "animation" / "model.fbx"
    scenarios = [
        BenchmarkScenario(
            name="vk_release_empty_window",
            description="Vulkan Release 空启动（真实窗口）",
            renderer="vulkan",
            kind="preview",
            headless=False,
        ),
        BenchmarkScenario(
            name="vk_release_empty_headless",
            description="Vulkan Release 空启动（--headless）",
            renderer="vulkan",
            kind="preview",
            headless=True,
        ),
        BenchmarkScenario(
            name="dx11_release_empty_window",
            description="DX11 Release 空启动（真实窗口）",
            renderer="dx11",
            kind="preview",
            headless=False,
        ),
        BenchmarkScenario(
            name="dx11_release_empty_headless",
            description="DX11 Release 空启动（--headless）",
            renderer="dx11",
            kind="preview",
            headless=True,
        ),
        BenchmarkScenario(
            name="vk_release_model_material_uv",
            description="Vulkan Release 加载 material-uv.fbx（--headless）",
            renderer="vulkan",
            kind="preview",
            headless=True,
            model=material_uv,
        ),
        BenchmarkScenario(
            name="vk_release_model_skinned",
            description="Vulkan Release 加载 animation/model.fbx（--headless）",
            renderer="vulkan",
            kind="preview",
            headless=True,
            model=skinned,
        ),
        BenchmarkScenario(
            name="dx11_release_model_material_uv",
            description="DX11 Release 加载 material-uv.fbx（--headless）",
            renderer="dx11",
            kind="preview",
            headless=True,
            model=material_uv,
        ),
        BenchmarkScenario(
            name="vk_release_render_offline",
            description="Vulkan Release --render 离线单帧（无 UI/字体对照）",
            renderer="vulkan",
            kind="render",
            model=material_uv,
        ),
        BenchmarkScenario(
            name="dx11_release_render_offline",
            description="DX11 Release --render 离线单帧（无 UI/字体对照）",
            renderer="dx11",
            kind="render",
            model=material_uv,
        ),
        BenchmarkScenario(
            name="vk_release_agent_pipe",
            description="Vulkan Release --headless --agent-pipe（验证 profiler.startup）",
            renderer="vulkan",
            kind="agent_pipe",
            headless=True,
        ),
    ]
    if extra_model is not None:
        resolved = extra_model.resolve()
        scenarios.append(
            BenchmarkScenario(
                name="vk_release_extra_model",
                description=f"Vulkan Release 加载自定义模型 {resolved.name}",
                renderer="vulkan",
                kind="preview",
                headless=True,
                model=resolved,
            )
        )
        scenarios.append(
            BenchmarkScenario(
                name="dx11_release_extra_model",
                description=f"DX11 Release 加载自定义模型 {resolved.name}",
                renderer="dx11",
                kind="preview",
                headless=True,
                model=resolved,
            )
        )
    return scenarios


def _run_cli_scenario(
    exe: Path,
    scenario: BenchmarkScenario,
    run_index: int,
    temp_dir: Path,
    timeout_s: float = 60.0,
) -> Dict[str, Any]:
    json_path = temp_dir / f"{scenario.name}_run{run_index}.json"
    png_path = temp_dir / f"{scenario.name}_run{run_index}.png"
    if scenario.kind == "render":
        if scenario.model is None or not scenario.model.is_file():
            return {"ok": False, "error": f"Model not found: {scenario.model}"}
        cmd = [
            str(exe),
            "--render", str(scenario.model.resolve()),
            "--output", str(png_path),
            "--renderer", scenario.renderer,
            "--startup-profile", str(json_path),
        ]
    else:
        cmd = [str(exe)]
        if scenario.model is not None:
            if not scenario.model.is_file():
                return {"ok": False, "error": f"Model not found: {scenario.model}"}
            cmd.append(str(scenario.model.resolve()))
        cmd.extend(["--renderer", scenario.renderer])
        if scenario.headless:
            cmd.append("--headless")
        cmd.extend(["--startup-profile", str(json_path), "--exit-after-first-frame"])

    t0 = time.perf_counter()
    proc = subprocess.run(
        cmd,
        cwd=str(exe.parent),
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=timeout_s,
    )
    wall_ms = (time.perf_counter() - t0) * 1000.0
    if proc.returncode != 0:
        return {
            "ok": False,
            "returncode": proc.returncode,
            "wall_ms": round(wall_ms, 2),
            "stderr": proc.stderr.strip(),
            "stdout": proc.stdout.strip(),
        }
    if not json_path.is_file():
        return {
            "ok": False,
            "error": "Startup profile JSON was not created.",
            "wall_ms": round(wall_ms, 2),
            "stderr": proc.stderr.strip(),
        }
    profile = json.loads(json_path.read_text(encoding="utf-8"))
    validation_errors = [
        line for line in (proc.stdout + "\n" + proc.stderr).splitlines()
        if "Validation Error" in line or "validation:" in line.lower()
    ]
    return {
        "ok": True,
        "run_index": run_index,
        "wall_ms": round(wall_ms, 2),
        "profile": profile,
        "validation_lines": validation_errors,
    }


def _run_agent_pipe_scenario(
    exe: Path,
    scenario: BenchmarkScenario,
    run_index: int,
    timeout_s: float = 45.0,
) -> Dict[str, Any]:
    t0 = time.perf_counter()
    session = AuroraSession(
        exe,
        renderer=scenario.renderer,
        headless=scenario.headless,
        agent_mode="dev",
        startup_timeout_s=timeout_s,
    )
    try:
        with session as client:
            agent_ready_ms = (time.perf_counter() - t0) * 1000.0
            resp = client.startup_profile(detail="full")
            profile = resp.get("result") or {}
            err_logs = client.logs(since_seq=0, min_severity="error", detail="full")
            error_count = int((err_logs.get("result") or {}).get("count", 0))
            return {
                "ok": bool(resp.get("ok")) and error_count == 0,
                "run_index": run_index,
                "wall_ms": round(agent_ready_ms, 2),
                "error_log_count": error_count,
                "error_logs": (err_logs.get("result") or {}).get("entries", []),
                "profile": profile,
                "validation_lines": [],
            }
    except AuroraAgentError as exc:
        return {"ok": False, "run_index": run_index, "error": str(exc)}


def _summarize_scenario(scenario: BenchmarkScenario, runs: List[Dict[str, Any]]) -> Dict[str, Any]:
    ok_runs = [r for r in runs if r.get("ok")]
    if not ok_runs:
        return {
            "name": scenario.name,
            "description": scenario.description,
            "renderer": scenario.renderer,
            "kind": scenario.kind,
            "headless": scenario.headless,
            "ok_count": 0,
            "total_runs": len(runs),
            "errors": [r.get("error") or r.get("stderr") for r in runs],
        }

    def collect_summary(field: str) -> List[float]:
        out: List[float] = []
        for r in ok_runs:
            val = ((r.get("profile") or {}).get("summary") or {}).get(field)
            if isinstance(val, (int, float)):
                out.append(float(val))
        return out

    wall_vals = [float(r["wall_ms"]) for r in ok_runs]
    total_vals = collect_summary("total_since_process_create_ms")
    pre_main_vals = collect_summary("pre_main_ms")
    ttff_vals = collect_summary("to_first_frame_ms")
    window_vals = collect_summary("to_window_ms")
    device_vals = collect_summary("to_device_ready_ms")
    app_init_vals = collect_summary("to_app_init_ms")
    first_frame_vals = collect_summary("first_frame_ms")
    ws_mb_vals = [
        float(v) / (1024.0 * 1024.0) for v in collect_summary("working_set_bytes")
    ]
    peak_ws_mb_vals = [
        float(v) / (1024.0 * 1024.0) for v in collect_summary("peak_working_set_bytes")
    ]

    # Aggregate stage metrics across ok_runs (warm runs if len > 1, else all)
    warm_runs = ok_runs[1:] if len(ok_runs) > 1 else ok_runs
    agg_buckets: Dict[str, Dict[str, Any]] = {}
    top_buckets: Dict[str, Dict[str, Any]] = {}
    for r in warm_runs:
        prof = r.get("profile") or {}
        for item in prof.get("aggregated") or []:
            name = item.get("name", "")
            b = agg_buckets.setdefault(name, {
                "category": item.get("category", ""),
                "total_ms": [],
                "self_ms": [],
                "max_ms": [],
                "calls": [],
            })
            b["total_ms"].append(float(item.get("total_ms", 0.0)))
            b["self_ms"].append(float(item.get("self_ms", 0.0)))
            b["max_ms"].append(float(item.get("max_ms", 0.0)))
            b["calls"].append(int(item.get("call_count", 0)))
        for item in prof.get("top_level_spans") or []:
            name = item.get("name", "")
            b = top_buckets.setdefault(name, {
                "category": item.get("category", ""),
                "duration_ms": [],
                "self_ms": [],
            })
            b["duration_ms"].append(float(item.get("duration_ms", 0.0)))
            b["self_ms"].append(float(item.get("self_ms", 0.0)))

    total_med = statistics.median(total_vals) if total_vals else (statistics.median(ttff_vals) if ttff_vals else 1.0)
    top_level_summary = []
    for name, b in top_buckets.items():
        dur_med = statistics.median(b["duration_ms"])
        self_med = statistics.median(b["self_ms"])
        top_level_summary.append({
            "name": name,
            "category": b["category"],
            "median_ms": round(dur_med, 2),
            "self_median_ms": round(self_med, 2),
            "pct_of_total": round((dur_med / total_med * 100.0) if total_med > 0 else 0.0, 1),
        })

    agg_summary = []
    for name, b in agg_buckets.items():
        tot_med = statistics.median(b["total_ms"])
        self_med = statistics.median(b["self_ms"])
        agg_summary.append({
            "name": name,
            "category": b["category"],
            "median_calls": round(statistics.median(b["calls"]), 1),
            "total_median_ms": round(tot_med, 2),
            "self_median_ms": round(self_med, 2),
            "max_median_ms": round(statistics.median(b["max_ms"]), 2),
            "pct_of_total": round((tot_med / total_med * 100.0) if total_med > 0 else 0.0, 1),
        })
    agg_summary.sort(key=lambda x: x["total_median_ms"], reverse=True)

    validation_count = sum(len(r.get("validation_lines") or []) for r in ok_runs)
    error_log_total = sum(int(r.get("error_log_count", 0)) for r in ok_runs)

    return {
        "name": scenario.name,
        "description": scenario.description,
        "renderer": scenario.renderer,
        "kind": scenario.kind,
        "headless": scenario.headless,
        "ok_count": len(ok_runs),
        "total_runs": len(runs),
        "validation_line_count": validation_count,
        "error_log_count": error_log_total,
        "metrics": {
            "wall_ms": _stats_block(wall_vals),
            "total_since_process_create_ms": _stats_block(total_vals),
            "pre_main_ms": _stats_block(pre_main_vals),
            "to_first_frame_ms": _stats_block(ttff_vals),
            "to_window_ms": _stats_block(window_vals),
            "to_device_ready_ms": _stats_block(device_vals),
            "to_app_init_ms": _stats_block(app_init_vals),
            "first_frame_ms": _stats_block(first_frame_vals),
            "working_set_mb": _stats_block(ws_mb_vals),
            "peak_working_set_mb": _stats_block(peak_ws_mb_vals),
        },
        "warm_metrics": {
            "total_since_process_create_ms": _stats_block(total_vals[1:] if len(total_vals) > 1 else total_vals),
            "to_first_frame_ms": _stats_block(ttff_vals[1:] if len(ttff_vals) > 1 else ttff_vals),
            "first_frame_ms": _stats_block(first_frame_vals[1:] if len(first_frame_vals) > 1 else first_frame_vals),
        },
        "top_level_spans": top_level_summary,
        "hotspots": agg_summary,
    }


def _fmt_num(stats: Dict[str, Any], key: str = "median") -> str:
    val = stats.get(key)
    return f"{val:.1f}" if isinstance(val, (int, float)) else "-"


def _render_markdown_report(summary: Dict[str, Any]) -> str:
    lines: List[str] = []
    lines.append("# FBXViewer 启动速度基准报告")
    lines.append("")
    lines.append(f"- 采样次数/场景：`{summary['runs_per_scenario']}`")
    lines.append(f"- Vulkan Release：`{summary['vk_viewer']}`")
    lines.append(f"- DX11 Release：`{summary['dx11_viewer']}`")
    lines.append("")
    lines.append("## 1. 场景总览（中位数，单位 ms）")
    lines.append("")
    lines.append("| 场景 | 成功 | 外部墙钟 | 总启动(含pre_main) | pre_main | wmain->首帧 | Run1总计 | device | app_init | first_frame | 内存(MB) | 峰值(MB) |")
    lines.append("| :--- | :---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |")
    for sc in summary["scenarios"]:
        if sc["ok_count"] == 0:
            lines.append(f"| `{sc['name']}` | 0/{sc['total_runs']} | - | - | - | - | - | - | - | - | - | - |")
            continue
        m = sc["metrics"]
        lines.append(
            f"| `{sc['name']}` | {sc['ok_count']}/{sc['total_runs']} "
            f"| {_fmt_num(m['wall_ms'])} "
            f"| {_fmt_num(m['total_since_process_create_ms'])} "
            f"| {_fmt_num(m['pre_main_ms'])} "
            f"| {_fmt_num(m['to_first_frame_ms'])} "
            f"| {_fmt_num(m['total_since_process_create_ms'], 'run1')} "
            f"| {_fmt_num(m['to_device_ready_ms'])} "
            f"| {_fmt_num(m['to_app_init_ms'])} "
            f"| {_fmt_num(m['first_frame_ms'])} "
            f"| {_fmt_num(m['working_set_mb'])} "
            f"| {_fmt_num(m['peak_working_set_mb'])} |"
        )
    lines.append("")
    lines.append("## 2. 分场景热点拆解（热启动中位数）")
    lines.append("")
    for sc in summary["scenarios"]:
        if sc["ok_count"] == 0:
            continue
        lines.append(f"### `{sc['name']}` — {sc['description']}")
        lines.append("")
        lines.append("| 热点/阶段 | 分类 | 次数 | 总耗时(ms) | 独占self(ms) | 单次max(ms) | 占比(%) |")
        lines.append("| :--- | :--- | ---: | ---: | ---: | ---: | ---: |")
        for h in sc["hotspots"]:
            lines.append(
                f"| `{h['name']}` | `{h['category']}` | {h['median_calls']:.1f} "
                f"| {h['total_median_ms']:.2f} | {h['self_median_ms']:.2f} "
                f"| {h['max_median_ms']:.2f} | {h['pct_of_total']:.1f}% |"
            )
        lines.append("")
    return "\n".join(lines) + "\n"


def run_benchmark(
    *,
    vk_viewer: Path,
    dx11_viewer: Path,
    runs: int = 5,
    out_dir: Path = Path("tools/out/startup_bench"),
    extra_model: Optional[Path] = None,
    scenario_filter: Optional[Sequence[str]] = None,
) -> Dict[str, Any]:
    repo_root = Path(__file__).resolve().parents[2]
    vk_exe = vk_viewer.resolve()
    dx11_exe = dx11_viewer.resolve()
    out_path = out_dir.resolve()
    out_path.mkdir(parents=True, exist_ok=True)

    scenarios = _default_scenarios(repo_root, extra_model)
    if scenario_filter:
        wanted = set(scenario_filter)
        scenarios = [s for s in scenarios if s.name in wanted]
        if not scenarios:
            raise ValueError(f"No matching scenarios for filter: {sorted(wanted)}")

    raw_results: List[Dict[str, Any]] = []
    summaries: List[Dict[str, Any]] = []

    with tempfile.TemporaryDirectory(prefix="aurora_startup_bench_") as temp_root:
        temp_dir = Path(temp_root)
        for scenario in scenarios:
            exe = vk_exe if scenario.renderer == "vulkan" else dx11_exe
            if not exe.is_file():
                print(f"[startup-bench] SKIP {scenario.name}: missing {exe}", file=sys.stderr)
                continue
            print(f"[startup-bench] running {scenario.name} ({runs} runs)...")
            sc_runs: List[Dict[str, Any]] = []
            for idx in range(1, runs + 1):
                if scenario.kind == "agent_pipe":
                    result = _run_agent_pipe_scenario(exe, scenario, idx)
                else:
                    result = _run_cli_scenario(exe, scenario, idx, temp_dir)
                sc_runs.append(result)
                if result.get("ok"):
                    tot = ((result.get("profile") or {}).get("summary") or {}).get("total_since_process_create_ms")
                    ttff = ((result.get("profile") or {}).get("summary") or {}).get("to_first_frame_ms")
                    print(f"  run {idx}/{runs}: wall={result['wall_ms']:.1f}ms total={tot:.1f}ms wmain->ff={ttff:.1f}ms")
                else:
                    print(f"  run {idx}/{runs}: FAIL {result.get('error') or result.get('stderr')}", file=sys.stderr)

            raw_results.append({"scenario": scenario.name, "runs": sc_runs})
            summaries.append(_summarize_scenario(scenario, sc_runs))

    summary_doc = {
        "schema_version": 1,
        "runs_per_scenario": runs,
        "vk_viewer": str(vk_exe),
        "dx11_viewer": str(dx11_exe),
        "scenarios": summaries,
    }
    raw_doc = {
        "schema_version": 1,
        "runs_per_scenario": runs,
        "results": raw_results,
    }

    (out_path / "raw_runs.json").write_text(json.dumps(raw_doc, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    (out_path / "summary.json").write_text(json.dumps(summary_doc, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    (out_path / "report.md").write_text(_render_markdown_report(summary_doc), encoding="utf-8")
    print(f"[startup-bench] wrote {out_path / 'summary.json'} and {out_path / 'report.md'}")
    return summary_doc


def main() -> int:
    parser = argparse.ArgumentParser(description="Run FBXViewer startup timing benchmarks.")
    parser.add_argument("--runs", type=int, default=5, help="Number of iterations per scenario.")
    parser.add_argument("--vk-viewer", type=Path, default=Path("Binaries/FBX-vk-release/FBXViewer.exe"))
    parser.add_argument("--dx11-viewer", type=Path, default=Path("Binaries/FBX-dx11-release/FBXViewer.exe"))
    parser.add_argument("--out-dir", type=Path, default=Path("tools/out/startup_bench"))
    parser.add_argument("--extra-model", type=Path, default=None)
    parser.add_argument("--scenarios", nargs="*", default=None)
    args = parser.parse_args()

    if args.runs < 1:
        print("error: --runs must be >= 1", file=sys.stderr)
        return 2

    run_benchmark(
        vk_viewer=args.vk_viewer,
        dx11_viewer=args.dx11_viewer,
        runs=args.runs,
        out_dir=args.out_dir,
        extra_model=args.extra_model,
        scenario_filter=args.scenarios,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
