"""Build an offline Android baseline hotspot and presentation report from captured source frames."""
from __future__ import annotations

import argparse
from collections import Counter, defaultdict
from html import escape
import json
import math
from pathlib import Path
from statistics import median
from urllib.parse import quote

from android_profile_report import write_report as write_timeline


CASES = {"outdoor-lighting-1": "户外 · 机位 1", "night-lighting-2": "夜景 · 机位 2"}
PHASES = {"baseline": "基线", "legacy": "历史"}
QUANTITIES = ("draw_calls", "indirect_draws", "triangles", "compute_dispatches")
WAIT = {"Vk.WaitFence", "Vk.UploadWaitIdle"}
METRICS = ("scene_gpu_ms", "passes/HdrOpaque", "frame_ms")


def _stats(samples):
    values = sorted(samples)
    if not values:
        return dict(n=0, p50=None, p95=None)
    return dict(n=len(values), p50=median(values), p95=values[math.ceil(.95 * len(values)) - 1])


def _number(value):
    return type(value) in (int, float) and math.isfinite(value) and value >= 0


def _diff(a, b):
    return a - b if a is not None and b is not None else None


def _read(path):
    def bad_constant(value):
        raise ValueError("非有限数值 " + value)
    return json.loads(path.read_text(encoding="utf-8-sig"), parse_constant=bad_constant)


def _link(root, path):
    if path.is_file():
        return quote(path.resolve().relative_to(root).as_posix())
    return None


def _frame(row, window):
    """Keep names in their own domain. A repeated label is one value per source frame."""
    values = {"scene_gpu_ms": row["scene_gpu_ms"], "frame_ms": row["frame_time_ms"]}
    calls = Counter()
    for field in ("passes", "cpu"):
        for span in row[field]:
            key = field + "/" + span["name"]
            if not _number(span["ms"]):
                raise ValueError(f"{key} 缺失有效计时")
            values[key] = values.get(key, 0) + span["ms"]
            calls[key] += 1
    workload = tuple(row.get(k) for k in (*QUANTITIES, "render_passes")) + (row.get("clusters"),)
    return dict(window=window, host_frame_id=row["host_frame_id"], values=values, calls=calls,
                workload=workload)


def _summarize(frames):
    samples = defaultdict(list)
    for frame in frames:
        for key, value in frame["values"].items():
            samples[key].append(value)
    return {k: _stats(v) for k, v in samples.items()}


def _window(root, folder, run, i):
    w = dict(index=i, variant=run["variant"], phase=run.get("phase", "legacy"),
             coverage=run.get("coverage", {}), settings=run.get("settings", {}),
             image_diff=run.get("image_diff") or {},
             battery_c=run.get("battery_c"), forward_plus=run.get("forward_plus") or {},
             identical=run.get("identical"), valid=False, issues=[], metrics={},
             frame_counts={}, bindings={})
    try:
        subdir = (folder / run["path"]).resolve()
        subdir.relative_to(folder)
        w.update(raw=_link(root, subdir / "frames.json"), shot=_link(root, subdir / "frame.png"))
        rows = _read(subdir / "frames.json")
        n, cov = len(rows), w["coverage"]
        if not n or any(cov.get(k) != n for k in ("count", "requested", "gpu_valid", "frames_with_passes")):
            raise ValueError("记录帧数、请求数或 Pass 覆盖不完整")
        if cov.get("running") or cov.get("pending") or cov.get("gpu_dropped"):
            raise ValueError("GPU 查询未完成或存在丢弃")
        for key in ("cpu_dropped", "gpu_dropped", "material_dropped"):
            if cov.get(key) or any(f.get(key) for f in rows):
                raise ValueError(f"{key} 非零")
        for key in ("host_frame_id", "profiler_frame_index"):
            if any(b[key] != a[key] + 1 for a, b in zip(rows, rows[1:])):
                raise ValueError(f"{key} 帧号不连续")
        if any(f["kind"] != "step" or f["gpu_status"] != "ready" or not f["passes"] or
               not _number(f["frame_time_ms"]) or not _number(f["scene_gpu_ms"]) for f in rows):
            raise ValueError("存在非步进帧或无效时间")
        frames = [_frame(f, i) for f in rows]
        w["metrics"] = _summarize(frames)
        w["frame_counts"] = {k: sum(f[k] for f in rows) / n for k in QUANTITIES
                             if all(_number(f.get(k)) for f in rows)}
        reuse = [f.get("clusters", {}).get("reused") for f in rows]
        if all(type(flag) is bool for flag in reuse):
            w["cluster_reuse_pct"] = 100 * sum(reuse) / n
        bindings = Counter()
        for f in rows:
            bindings.update(f["material_bindings"])
        w["bindings"] = {k: v / n for k, v in sorted(bindings.items())}
        w["valid"] = True
        return w, frames
    except (OSError, ValueError, KeyError, TypeError) as exc:
        w["issues"].append(str(exc))
        return w, []


def _rank(frames, field, slow):
    totals = _summarize(frames)
    tail = _summarize(slow)
    result = []
    for key, stats in totals.items():
        if not key.startswith(field + "/"):
            continue
        calls = [f["calls"][key] for f in frames]
        ratios = [100 * f["values"][key] / f["values"]["scene_gpu_ms"] for f in frames
                  if key in f["values"] and f["values"]["scene_gpu_ms"] > 0]
        tail_stats = tail.get(key, _stats([]))
        result.append(dict(name=key.split("/", 1)[1], **stats, calls_min=min(calls),
                           calls_max=max(calls), calls_total=sum(calls),
                           relative_pct=median(ratios) if field == "passes" and ratios else None,
                           slow=tail_stats, slow_delta_ms=_diff(tail_stats["p50"], stats["p50"])))
    return sorted(result, key=lambda r: -r["p50"])


def _baseline(windows, rows):
    matches = [w for w in windows if w["phase"] in ("baseline", "legacy") and w["variant"] == "default"]
    eligible = [w for w in matches if w["valid"] and w["settings"] == matches[0]["settings"]]
    frames = [f for w in eligible for f in rows[w["index"]]]
    if not frames:
        return {}
    slow = sorted(frames, key=lambda f: -f["values"]["scene_gpu_ms"])[:math.ceil(len(frames) * .05)]
    cpu = _rank(frames, "cpu", slow)
    return dict(windows=[w["index"] for w in eligible], n=len(frames), metrics=_summarize(frames),
                identical=all(_same_image(w) for w in eligible),
                slow_ids=[[f["window"], f["host_frame_id"]] for f in slow], slow=_summarize(slow),
                passes=_rank(frames, "passes", slow), cpu=cpu)


def _metric(w, name=METRICS[0], stat="p50"):
    return w.get("metrics", {}).get(name, {}).get(stat)


def _same_image(w):
    return bool(w.get("shot") and w["identical"] is not False and w["image_diff"].get("changed_pixels") == 0
                and w["image_diff"].get("pixel_count", 0) > 0)


def _spread(aa):
    if len(aa) < 2 or any(w["settings"] != aa[0]["settings"] for w in aa):
        return {}
    result = defaultdict(dict)
    for k in METRICS:
        for s in ("p50", "p95"):
            values = [_metric(w, k, s) for w in aa]
            if None not in values:
                result[k][s] = max(values) - min(values)
    return dict(result)


def _present(root, case):
    records = []
    for camera in ("fixed", "orbit"):
        path = root / "present" / case / "default" / camera / "report.json"
        item = dict(variant="default", camera=camera, valid=False, path=_link(root, path))
        try:
            data = _read(path)
            if data["errors"]["count"] or data["validation_errors"] or data.get("passed") is False:
                raise ValueError("运行验证报错")
            scene, view = case.rsplit("-", 1)
            expected = 0 if camera == "orbit" else int(view)
            if data.get("scene", scene) != scene or data.get("view", expected) != expected:
                raise ValueError("实显场景或机位不匹配")
            stats = data["interval_ms"]
            if not _number(data["fps"]) or not data["fps"] or not stats["n"] or not all(
                    _number(stats[k]) for k in ("median_ms", "p95_ms")):
                raise ValueError("实显样本无效")
            stamps = data.get("present_ns")
            over = None
            if stamps is not None:
                if len(stamps) != stats["n"] + 1 or any(b <= a for a, b in zip(stamps, stamps[1:])):
                    raise ValueError("实显时间戳与间隔数不一致或顺序异常")
                over = sum((b - a) * 30 > 1_000_000_000 for a, b in zip(stamps, stamps[1:]))
            item.update(fps=data["fps"], n=stats["n"], p50=stats["median_ms"], p95=stats["p95_ms"],
                        above_34ms=data["above_34ms"], yaw_change_rad=data.get("yaw_change_rad"),
                        over_budget_count=over, over_budget_fraction=over / stats["n"] if over is not None else None,
                        seconds=data.get("wall_seconds"), valid=True)
        except (OSError, ValueError, KeyError, TypeError) as exc:
            item["issue"] = str(exc) if item["path"] else "未采集"
        records.append(item)
    return records


def _case(root, case):
    folder = root / "captures" / case
    path = folder / "report.json"
    out = dict(name=case, title=CASES[case], raw=_link(root, path), valid=False, issues=[],
               culling=_link(root, folder / "culling.json"), logcat=_link(root, folder / "logcat.txt"),
               present=_present(root, case))
    hw = root / "hardware" / case / "summary.json"
    try:
        data = _read(hw)
        data["raw"] = _link(root, hw)
        data["trace"] = _link(root, hw.parent / "gpu.perfetto-trace")
        data["samples"] = _link(root, hw.parent / "samples.json")
        data["config"] = _link(root, hw.parent / "config.pbtxt")
        data["producer_log"] = _link(root, hw.parent / "producer.log")
        if (data.get("errors", {}).get("count") or data.get("validation_errors") or
                data.get("frames_advanced", 1) <= 0):
            data["status"] = "invalid"
            data.setdefault("warnings", []).append("硬件采集期间应用未推进或日志报错。")
        out["hardware"] = data
    except (OSError, ValueError, TypeError) as exc:
        out["hardware"] = dict(status="unavailable", warnings=[str(exc) if hw.is_file() else "未采集"])
    try:
        report = _read(path)
        for key in ("scene", "view", "device_model", "android_release", "host", "apk_sha256", "mode", "hotspots"):
            out[key] = report.get(key)
        hwdata = out["hardware"]
        for key in ("scene", "view", "device_model", "apk_sha256"):
            if hwdata.get(key) is not None and out.get(key) is not None and hwdata[key] != out[key]:
                hwdata["status"] = "invalid"
                hwdata.setdefault("warnings", []).append(f"硬件采样 {key} 与场景基线不同。")
        out["probe"] = [dict(mode=r["mode"], wall_ms=r["wall_ms"]) for r in report.get("probe", [])]
        out["csm_active"] = report.get("pipeline", {}).get("csm", {}).get("active")
        if not report.get("passed") or report.get("errors", {}).get("count") or report.get("validation_errors"):
            out["issues"].append("采集未完成或运行日志报错")
        if f"{out['scene']}-{out['view']}" != case or out["mode"] != "passes":
            out["issues"].append("场景、机位或采集模式不符")
        windows, rows = [], []
        for i, run in enumerate(report["runs"]):
            w, frames = _window(root, folder, run, i)
            windows.append(w)
            rows.append(frames)
            out["issues"].extend(f"窗口 {i} · {x}" for x in w["issues"])
        base = _baseline(windows, rows)
        if not base:
            out["issues"].append("缺少有效默认基线")
        noise = _spread([w for w in windows if w["phase"] == "baseline" and w["variant"] == "default" and w["valid"]])
        out.update(windows=windows, baseline=base, noise=noise, valid=not out["issues"])
    except (OSError, ValueError, KeyError, TypeError) as exc:
        out["issues"].append(str(exc) if path.is_file() else "未找到场景采集文件")
    return out


def _hypotheses(base):
    if not base or not base.get("passes"):
        return []
    top = base["passes"][0]
    results = [f"默认配置中 {top['name']} 的中位时长最高，达到 {top['p50']:.2f} ms。"
               "建议优先核查这个区间内的着色、几何和附件读写。"]
    tail = [r for r in base["passes"] if r["slow"]["n"] == len(base["slow_ids"]) and r["slow_delta_ms"] > 0]
    if tail:
        peak = max(tail, key=lambda r: r["slow_delta_ms"])
        results.append(f"场景 GPU 最慢的 5% 源帧中，{peak['name']} 的中位时长增幅最大"
                       f"（+{peak['slow_delta_ms']:.2f} ms）。需复查这些帧的负载和调度，才能判断原因。")
    waits = [r for r in base.get("cpu", []) if r["name"] in WAIT and r["p50"] > 0]
    if waits:
        peak = max(waits, key=lambda r: r["p50"])
        results.append(f"CPU 显式等待区间中 {peak['name']} 的中位耗时为 {peak['p50']:.2f} ms。"
                       "等待时间与 GPU 执行重叠，不能与场景 GPU 直接相加。")
    return results


def _e(value):
    return escape(str(value)) if value is not None else "—"


def _fmt(v, digits=2, signed=False):
    if v is None:
        return "—"
    return format(v, ("+" if signed else "") + f".{digits}f")


def _pair(stats):
    return f"{_fmt(stats.get('p50'))} / {_fmt(stats.get('p95'))}"


def _a(path, label):
    return f'<a href="{_e(path)}">{_e(label)}</a>' if path else "—"


def _table(headings, rows):
    title = "".join(f"<th>{label}</th>" for label in headings)
    cells = "".join("<tr>" + "".join(f"<td>{v}</td>" for v in row) + "</tr>" for row in rows)
    if not cells:
        return "<p>暂无可用数据。</p>"
    return f'<div class="scroll"><table><thead><tr>{title}</tr></thead><tbody>{cells}</tbody></table></div>'


def _notes(lines, tag="warn"):
    return "".join(f'<p class="{tag}">{_e(x)}</p>' for x in lines)


def _ranks(base, cpu=False):
    def entry(r):
        low, high = r["calls_min"], r["calls_max"]
        calls = str(low) if low == high else f"{low}–{high}"
        if cpu:
            if r["name"] in WAIT:
                indicator = "显式等待"
            elif r["name"] in ("Present", "Frame", "Vk.Acquire", "Vk.Present"):
                indicator = "帧或呈现"
            else:
                indicator = "工作区间"
        else:
            pct = r["relative_pct"]
            indicator = (f'<div class="bar"><i style="width:{min(pct, 100):.2f}%"></i></div>'
                         f'{pct:.1f}%') if pct is not None else "—"
        return [_e(r["name"]), indicator, calls, r["n"], _fmt(r["p50"], 3), _fmt(r["p95"], 3),
                _fmt(r["slow"]["p50"], 3), _fmt(r["slow_delta_ms"], 3, True)]

    rows = [entry(row) for row in base["cpu" if cpu else "passes"]]
    heads = ["CPU 区间" if cpu else "GPU 区间", "类型" if cpu else "相对场景 GPU", "次 / 帧",
             "样本帧", "P50", "P95", "慢帧 P50", "慢帧增量"]
    n = 8
    lead = _table(heads, rows[:n])
    if len(rows) > n:
        lead += f"<details><summary>其余 {len(rows) - n} 个区间</summary>{_table(heads, rows[n:])}</details>"
    return lead


def _baseline_html(case):
    b = case.get("baseline")
    if not b:
        return ""
    windows = case["windows"]
    ref = windows[b["windows"][0]]
    shot = ref.get("shot")
    photo = f'<a href="{shot}"><img src="{shot}" alt="默认窗口实帧"></a>' if shot else ""
    fp = ref["forward_plus"]
    key_rows = []
    for label, k in (("场景 GPU", "scene_gpu_ms"), ("宿主步进", "frame_ms"),
                     ("不透明主绘制", "passes/HdrOpaque"), ("场景准备", "cpu/SceneRenderer::Prepare"),
                     ("栅栏等待", "cpu/Vk.WaitFence"), ("上传等待", "cpu/Vk.UploadWaitIdle")):
        if k in b["metrics"]:
            key_rows.append([label, _pair(b["metrics"][k]), _pair(b["slow"].get(k, {})),
                             _pair(case["noise"].get(k, {}))])
    ids = "、".join(f"{w:02d} / {f}" for w, f in b["slow_ids"])
    counts = " · ".join(f"{x} {_fmt(ref['frame_counts'].get(x), 1)}" for x in QUANTITIES)
    return f"""
    <div class="lead"><div><h3>默认路径 · {b['n']} 帧</h3>
    <p>场景 GPU 中位时长</p><strong>{_fmt(_metric(b))} <small>ms</small></strong>
    <p>局部灯入表 {_e(fp.get('local_count'))} 盏 · 每簇预算 {_e(fp.get('max_lights_per_tile'))} 盏</p>
    <p>首窗每帧平均<br>{counts}</p></div>{photo}</div>
    {_notes(case.get('hypotheses', []), 'insight')}
    <h3>默认帧与慢帧</h3>
    {_table(["区间", "全部 P50 / P95", "慢帧 P50 / P95", "A/A 极差 P50 / P95"], key_rows)}
    <p>按场景 GPU 耗时选取最慢 5% 的 {len(b['slow_ids'])} 帧，向上取整。所有慢帧列使用同一批源帧。
    A/A 显示默认基线各窗分位数的极差，只反映本次观察到的波动。</p>
    <details><summary>查看慢帧 · 窗口 / host_frame_id</summary><p>{ids}</p></details>
    <h3>GPU Pass 排名</h3>
    <p>按同帧同名区间求和，再按 P50 降序。相对值是各帧区间耗时除以同帧场景 GPU 耗时的中位数。
    蒙皮、UI、最终拷贝等区间位于场景计时范围外，比例不可相加。没有记录的区间不补零。</p>
    {_ranks(b)}
    <h3>CPU 工作与等待</h3>
    <p>Vk.WaitFence 和 Vk.UploadWaitIdle 显示显式等待。工作区间可能嵌套或包含等待，CPU 与 GPU 时间也会重叠。</p>
    {_ranks(b, True)}"""


def _windows_html(case):
    rows, visuals, loads = [], [], []
    for w in case.get("windows", []):
        name = f"{w['index']:02d} · {_e(w['variant'])}"
        visible = " · ".join(f"{_e(k)} {_fmt(v, 1)}" for k, v in w["bindings"].items())
        loads.append([name, *[_fmt(w["frame_counts"].get(k), 1) for k in QUANTITIES],
                      _e(w["forward_plus"].get("local_count")), _e(w["forward_plus"].get("max_lights_per_tile")),
                      _fmt(w.get("cluster_reuse_pct"), 1), _e(w["settings"].get("r.Shadow.Directional.PcfSamples"))])
        rows.append([name, PHASES.get(w["phase"], "历史"), w["coverage"].get("count", "—"),
                     *[_pair(w["metrics"].get(k, {})) for k in METRICS], _fmt(w["battery_c"], 1),
                     _a(w.get("raw"), "逐帧")])
        diff = w["image_diff"]
        pixels = diff.get("pixel_count")
        changed = diff.get("changed_pixels")
        pct = f"{changed:,} / {changed * 100 / pixels:.4f}%" if pixels and changed is not None else "—"
        visuals.append([name, visible or "—", pct, _e(diff.get("above_4")),
                        _e(diff.get("max_channel_delta")), _fmt(diff.get("mae"), 5), _a(w.get("shot"), "实帧")])
    if not rows:
        return ""
    probes = [[_e(r["mode"]), s["n"], _fmt(s["median_ms"]), _fmt(s["p95_ms"])]
              for r in case.get("probe", []) for s in (r["wall_ms"],)]
    return f"""
    <h3>材质与画面对照</h3>
    <p>每窗在预热前截取无 UI 图像，与首个默认窗口比较。
    RGB 最大通道差和平均绝对差（MAE）使用 0–255 标度。单个机位无法覆盖所有画质差异。</p>
    {_table(["窗口", "实际绑定 / 帧", "变化像素 / 比例", "差值 &gt; 4", "最大差", "MAE", "截图"], visuals)}
    <details><summary>逐窗数据与来源 · P50 / P95，ms</summary>
    {_table(["窗口", "阶段", "帧数", "场景 GPU", "HdrOpaque", "宿主", "电池 ℃", "数据"], rows)}</details>
    <details><summary>提交负载与开关 · 每帧平均</summary>
    {_table(["窗口", "绘制", "间接绘制", "三角形", "派发", "局部灯", "每簇上限", "复用帧 %", "PCF 预算"], loads)}</details>
    <details><summary>额外采集扰动 · 宿主步进</summary>
    <p>原有分析器保持开启。off 只关闭新采集器。</p>
    {_table(["采集模式", "样本", "P50", "P95"], probes)}</details>"""


def _hardware_table(title, items, digits=2, metadata=None):
    def label(name):
        desc = (metadata or {}).get(name, {})
        unit = "·".join(desc.get("numerator", []))
        if desc.get("denominator"):
            unit = (unit or "1") + "/" + "·".join(desc["denominator"])
        text = _e(name + (" (" + unit + ")" if unit else ""))
        if desc.get("description"):
            return f'<span title="{_e(desc["description"])}">{text}</span>'
        return text

    rows = [[label(name), _e(s["count"]), *[_fmt(s.get(k), digits) for k in ("min", "p50", "p95", "max", "mean")]]
            for name, s in items if s and s.get("count")]
    if not rows:
        return f"<p>{title} · 无样本</p>"
    table = _table([title, "样本", "最小", "P50", "P95", "最大", "均值"], rows)
    if len(rows) > 8:
        return f"<details><summary>{title} · 展开全部 {len(rows)} 项</summary>{table}</details>"
    return table


def _hardware_html(hw):
    status = {"ok": "采集完成", "partial": "部分可用", "unavailable": "不可用",
              "invalid": "验证失败"}.get(hw.get("status"), "未确认")
    frequencies = [("GPU 频率 MHz", hw.get("gpu_frequency_mhz")), ("GPU 忙碌率 %", hw.get("gpu_busy_pct")),
                   *[(f"CPU {k} MHz", v) for k, v in hw.get("cpu_frequency_mhz", {}).items()]]
    stages = dict(hw.get("gpu_render_stage_ms", {}))
    for name, count in hw.get("gpu_render_stages", {}).items():
        stages.setdefault(name, dict(count=count))
    sources = " · ".join(_e(s) for s in hw.get("gpu_sources", []))
    producer, layer = hw.get("producer", {}), hw.get("layer", {})
    layer_label = layer.get("package") if layer.get("enabled") else layer.get("reason")
    sysfs = " · ".join(f"{_e(k)}　{_e(v)}" for k, v in hw.get("sysfs_paths", {}).items() if v)
    return f"""
    <h3>硬件采样 · {status}</h3>
    <p>独立实时窗口的全机数据，无法按步进帧或单个应用归因。目标时长 {_fmt(hw.get('seconds'), 1)} 秒。
    {_a(hw.get('raw'), '硬件摘要')}　{_a(hw.get('trace'), 'Perfetto 轨迹')}　{_a(hw.get('samples'), '频率样本')}</p>
    <p>实际 GPU 数据源　{sources or "未记录"}</p>
    <details><summary>采集源与运行状态</summary>
    <p>计数器生产者　{_e(producer.get('state'))}　{_a(hw.get("producer_log"), "生产者日志")}</p>
    <p>阶段采集层　{_e(layer_label)}　{_a(hw.get("config"), "Perfetto 配置")}</p>
    <p>sysfs　{sysfs or '未记录'}</p></details>
    {_notes(hw.get('warnings', []))}
    {_hardware_table("硬件状态", frequencies)}
    <p>GPU 阶段按单个事件统计。事件可能重叠或嵌套，请勿加总为帧耗。计数器的名称及量纲由设备定义。</p>
    {_hardware_table("GPU 阶段 · ms", sorted(stages.items()), 4)}
    {_hardware_table("GPU 硬件计数器", sorted(hw.get("gpu_counters", {}).items()), 4, hw.get("gpu_counter_metadata"))}"""


def _external_html(case):
    presents = []
    for r in case["present"]:
        valid = r["valid"]
        label = "固定" if r["camera"] == "fixed" else "转动"
        fraction = r.get("over_budget_fraction")
        presents.append([label, "默认路径", _fmt(r.get("seconds"), 1), _fmt(r.get("fps")), _pair(r),
                         f"{fraction:.1%}" if fraction is not None else "—",
                         f"{r['above_34ms']} / {r['n']}" if valid else "—", _fmt(r.get("yaw_change_rad")),
                         _a(r["path"], "原始数据") if valid else _e(r["issue"])])
    return f"""
    <h3>关闭分析器后的实际呈现</h3>
    <p>按 SurfaceFlinger 呈现时间戳计算。固定与转动视角的可见集可能不同，分别观察。
    超预算率为实际呈现间隔超过 1/30 秒的比例，另列超过 34 ms 的间隔数量。</p>
    {_table(["镜头", "路径", "秒", "实显 FPS", "间隔 P50 / P95", "超预算率", "&gt; 34 ms / 总数", "转角 rad", "状态"], presents)}
    <p>连续呈现仅作独立单窗观察。转动时帧速率会影响镜头覆盖范围和各取景位置的停留时间，请结合转角复核。</p>
    {_hardware_html(case['hardware'])}"""


def _scene_html(case):
    host = case.get("host") or {}
    hw = case["hardware"]
    return f"""
    <section id="{case['name']}">
    <h2>{case['title']}</h2>
    <p>{_e(case.get('device_model'))} · Android {_e(case.get('android_release'))} · {_e(hw.get('gpu'))} ·
    {_e(host.get('renderer'))} · {_e(host.get('width'))} × {_e(host.get('height'))}　{_a(case['raw'], '采集记录')}
    {_a(case['culling'], '剔除批次')}　{_a(case['logcat'], '应用日志')}</p>
    <p class="hash">APK SHA-256　{_e(case.get('apk_sha256'))}</p>
    {_notes(case['issues'])}
    {_baseline_html(case)}{_windows_html(case)}{_external_html(case)}
    </section>"""


STYLE = """
*{box-sizing:border-box}
body{margin:0;background:#f2f5f6;color:#172e40;font:15px/1.65 'Segoe UI','Microsoft YaHei',sans-serif}
header{background:#102d3e;color:#fff;padding:42px max(5vw,(100vw - 1160px)/2)}
header span{letter-spacing:.13em;color:#8ae1d2;font:600 13px Consolas,monospace}
h1{font-size:clamp(28px,4vw,42px);margin:8px 0} header p{color:#c0d1dc}
nav{display:flex;gap:20px;flex-wrap:wrap}a{color:#006f65;text-underline-offset:4px}nav a{color:#8ae1d2}
section{max-width:1160px;margin:36px auto 60px;background:white;padding:clamp(16px,3vw,38px);border-radius:16px}
h2{margin:0;font-size:28px} h3{font-size:20px;margin:32px 0 10px}
p{margin:7px 0 13px;color:#506779}.hash{font:12px/1.5 Consolas,monospace;overflow-wrap:anywhere}
.lead{display:grid;grid-template-columns:1fr 1.3fr;gap:20px;background:#edf7f6;padding:20px;margin:22px 0}
.lead h3{margin:0}.lead p{margin-bottom:0}.lead strong{font-size:38px;line-height:1.25;color:#007166}
.lead small{font-size:18px}.lead a{align-self:center}img{display:block;width:100%;border-radius:6px}
.warn,.insight{padding:10px 14px;background:#fff4e0;color:#824600;border-left:3px solid #cf8323}
.insight{background:#f2f7fb;color:#254157;border-color:#5a94bc}
.scroll{overflow:auto;margin-bottom:12px}table{width:100%;border-collapse:collapse;font-size:14px;
font-variant-numeric:tabular-nums;white-space:nowrap;text-align:right}
td,th{padding:8px 10px;border-bottom:1px solid #e1e9ec}th{font-size:13px;color:#466176;background:#f2f6f8}
td:first-child,th:first-child{text-align:left}tr:hover{background:#f1faf8}
.bar{display:inline-block;width:82px;height:7px;margin-right:10px;background:#edf2f5}
i{display:block;height:100%;background:#109282}summary{cursor:pointer;color:#006f65;padding:8px 0}
@media(max-width:760px){.lead{grid-template-columns:1fr}section{margin:12px 0}.bar{display:none}}
@media print{section{break-before:page;padding:0}.scroll{overflow:visible}table{font-size:10px;white-space:normal}}
"""


def build_report(root: Path, *, timeline=False, reference=None):
    root = Path(root).resolve()
    root.mkdir(exist_ok=True, parents=True)
    suite = {}
    if (root / "suite.json").is_file():
        try:
            suite = _read(root / "suite.json")
        except (ValueError, OSError) as exc:
            suite = dict(error=str(exc))
    requested = suite.get("options", {}).get("scenario")
    cases = [_case(root, case) for case in CASES if not requested or requested == case.rsplit("-", 1)[0]]
    for c in cases:
        c["hypotheses"] = _hypotheses(c["baseline"]) if c["valid"] else []
    data = dict(version=1, unit="ms", cases=cases, suite=suite)
    nav = "".join(_a("#" + c["name"], c["title"]) for c in cases)
    if (timeline or reference) and any(c["valid"] for c in cases):
        write_timeline(root, root / "timeline.html", reference)
        nav += _a("timeline.html", "逐帧曲线与历史对照" if reference else "逐帧曲线")
    status = _notes([suite.get("error", "采集流程尚未完成。")]) if suite and not suite.get("passed") else ""
    options = suite.get("options", {})
    method = ""
    if options:
        method = (f"<p>计划每窗预热 {_e(options.get('warmup'))} 帧，采集 {_e(options.get('frames'))} 帧。"
                  f"{_a('suite.json', '执行记录')}</p>")
    summary = []
    for c in cases:
        b = c.get("baseline", {})
        top = b["passes"][0] if b.get("passes") else None
        top_text = f"{_e(top['name'])} · {_fmt(top['p50'])}" if top else "—"
        noise_p50 = _fmt(c.get("noise", {}).get("scene_gpu_ms", {}).get("p50"))
        summary.append([_a("#" + c["name"], c["title"]), _pair(b.get("metrics", {}).get("scene_gpu_ms", {})),
                        top_text, noise_p50,
                        *[_fmt(r.get("fps")) for r in c["present"]]])
    html = f"""<!doctype html><html lang="zh-CN"><meta charset="utf-8">
    <meta name="viewport" content="width=device-width,initial-scale=1">
    <title>移动端性能基线与热点分析 · AuroraEngine</title><style>{STYLE}</style>
    <header><span>AURORA ENGINE　 /　 ANDROID VULKAN</span><h1>移动端性能基线与热点分析</h1>
    <p>默认帧热点排名、慢帧归因、A/A 波动、硬件采样与实际呈现。耗时单位为毫秒。</p>
    <nav>{nav}<a href="analysis.json">分析 JSON</a></nav></header>
    <main><section><h2>机位概览</h2>{status}{method}<p>步进计时与连续实显分开统计。
    最热 Pass 按基线帧内同名区间求和的中位数选取，A/A 极差反映重复默认窗口的自然波动。</p>
    {_table(["机位", "默认 GPU P50 / P95", "最热 Pass · P50", "A/A 极差 P50", "固定 FPS", "转动 FPS"], summary)}</section>
    {''.join(_scene_html(c) for c in cases)}</main></html>"""
    (root / "analysis.json").write_text(json.dumps(data, ensure_ascii=False, indent=2, allow_nan=False), encoding="utf8")
    (root / "index.html").write_text(html, encoding="utf8")
    return data


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--reference", type=Path, help="Old fixed-step profile directory for the timeline")
    args = parser.parse_args()
    build_report(args.root, timeline=True, reference=args.reference)
