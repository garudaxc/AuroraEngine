"""Build a self-contained timing dashboard with relative links to the capture artifacts."""
from __future__ import annotations

import argparse
from collections import Counter, defaultdict
import json
import math
import os
from pathlib import Path
from statistics import median
import sys
from urllib.parse import quote


def spans(frames, field, curves=None):
    """Sum repetitions of one label within a frame. Never merge different scopes."""
    values, calls = defaultdict(list), defaultdict(int)
    for index, frame in enumerate(frames):
        groups = defaultdict(list)
        for span in frame.get(field, []):
            groups[span["name"]].append(span["ms"])
        for name, times in groups.items():
            calls[name] += len(times)
            if all(t is not None and t >= 0 for t in times):
                total = sum(times)
                values[name].append(total)
                if curves is not None:
                    key = f"{field}/{name}"
                    if key not in curves:
                        curves[key] = [None] * len(frames)
                    curves[key][index] = round(total, 4)
    result = {}
    for name, count in calls.items():
        samples = sorted(values[name])
        n = len(samples)
        result[f"{field}/{name}"] = dict(n=n, calls=count,
            median_ms=median(samples) if n else None,
            p95_ms=samples[math.ceil(n * .95) - 1] if n else None)
    return result


def read_run(run, folder, link):
    directory = (folder / run["path"]).resolve()
    directory.relative_to(folder)  # reject references outside the captured scenario
    source = directory / "frames.json"
    fields = ("variant", "phase", "settings", "battery_c", "identical", "coverage",
              "metrics", "material_bindings", "forward_plus", "pss_kib", "image_diff")
    item = {key: run.get(key) for key in fields}
    if not isinstance(item["metrics"], dict):
        raise ValueError("缺少采样指标")
    item.update(raw=link(source), shot=link(directory / "frame.png"), memory=link(directory / "meminfo.txt"))
    if item["raw"]:
        frames = json.loads(source.read_text(encoding="utf-8-sig"))
        item["ids"] = [f.get("host_frame_id") for f in frames]
        curves = item["curves"] = {
            "scene_gpu_ms": [f.get("scene_gpu_ms") if f.get("gpu_status") == "ready" else None for f in frames],
            "frame_ms": [f.get("frame_time_ms") for f in frames],
        }
        # The recorder's summaries omit null spans. Exclude an incomplete
        # per-frame sum, even when some invocations of the label succeeded.
        for field in ("passes", "cpu"):
            item["metrics"].update(spans(frames, field, curves))
        item["dropped"] = [sum(f.get(k + "_dropped", 0) for f in frames)
                           for k in ("cpu", "gpu", "material")]
    return item


def initial_runs(runs):
    """Compare the first confirm pair when present, otherwise base/default."""
    if any(r.get("phase") == "confirm" for r in runs):
        first = {}
        for i, run in enumerate(runs):
            if run.get("phase") == "confirm":
                first.setdefault(run["variant"], i)
        if "default" in first and len(first) == 2:
            return first["default"], next(i for label, i in first.items() if label != "default")
    labels = [r["variant"] for r in runs]
    a = labels.index("base") if "base" in labels else 0
    alternatives = [i for i, label in enumerate(labels) if label != labels[a]]
    b = next((i for i in alternatives if labels[i] == "default"),
             alternatives[-1] if alternatives else len(runs) - 1)
    return a, b


def pooled(runs, index):
    """Pool complete samples of the same variant and settings within one report."""
    ref = runs[index]
    matched = [r for r in runs if r["variant"] == ref["variant"]
               and r.get("phase") == ref.get("phase")
               and r.get("settings") == ref.get("settings") and budget(r) == budget(ref)]
    samples = []
    for run in matched:
        curve = run.get("curves", {}).get("scene_gpu_ms")
        coverage = run.get("coverage") or {}
        if (not curve or any(v is None for v in curve) or coverage.get("requested") != len(curve)
                or coverage.get("gpu_dropped") or coverage.get("pending")):
            return None
        samples.extend(curve)
    return dict(variant=ref["variant"], coverage=dict(count=len(samples)),
                metrics=dict(scene_gpu_ms=dict(median_ms=median(samples),
                                                p95_ms=sorted(samples)[math.ceil(.95 * len(samples))-1])))


def budget(run):
    """Use effective light limits so older switch-based and newer reports agree."""
    fp, settings = run.get("forward_plus") or {}, run.get("settings") or {}
    keys = (("local_capacity", "MaxLocalLights"), ("max_lights_per_tile", "MaxLightsPerTile"),
            ("tile_size", "TileSize"))
    grid = fp.get("grid") or []
    return (*(fp.get(field, settings.get("r.ForwardPlus." + name)) for field, name in keys),
            grid[-1] if grid else settings.get("r.ForwardPlus.DepthSlices"))


def defaults(case):
    for i, run in enumerate(case["runs"]):
        if run["variant"] != "default" or run.get("windows"):
            continue
        coverage = run.get("coverage") or {}
        gpu = run.get("curves", {}).get("scene_gpu_ms", [])
        n = len(gpu)
        if (n and all(v is not None and math.isfinite(v) and v >= 0 for v in gpu)
                and coverage.get("requested") == n and coverage.get("count", n) == n
                and coverage.get("gpu_valid", n) == n and not coverage.get("running")
                and not coverage.get("pending") and not coverage.get("gpu_dropped")
                and (case["mode"] != "passes" or coverage.get("frames_with_passes", n) == n)):
            yield i, run


def combine_default(case, selected):
    """Append one selectable aggregate while preserving each original window and evidence."""
    runs = case["runs"]
    indices = [i for i, r in defaults(case)
               if r["settings"] == selected["settings"] and budget(r) == budget(selected)]
    for i, run in enumerate(runs):
        if run.get("windows") == indices:
            return i
    windows = [runs[i] for i in indices]
    metrics, curves, materials = {}, {}, Counter()
    ids = []
    for r in windows:
        ids.extend(r["ids"])
        materials.update(r["material_bindings"] or {})
    for key in dict.fromkeys(key for r in windows for key in r["curves"]):
        series = [v for r in windows for v in r["curves"].get(key, [None] * len(r["ids"]))]
        curves[key] = series
        values = sorted(v for v in series if v is not None)
        if values:
            metrics[key] = dict(n=len(values), median_ms=median(values),
                                p95_ms=values[math.ceil(.95 * len(values)) - 1])
            if "/" in key:
                metrics[key]["calls"] = sum(r["metrics"].get(key, {}).get("calls", 0) for r in windows)
    coverage = dict(count=len(ids), requested=len(ids), gpu_valid=len(ids), pending=0,
                    frames_with_passes=sum(r["coverage"].get("frames_with_passes", 0) for r in windows))
    runs.append(dict(variant="default", windows=indices, settings=selected["settings"], ids=ids,
                     metrics=metrics, curves=curves, material_bindings=materials, coverage=coverage,
                     forward_plus=selected["forward_plus"], shot=selected["shot"],
                     dropped=[sum(v) for v in zip(*(r["dropped"] for r in windows))]))
    return len(runs) - 1


def numeric_quality(config):
    """Compare effective quality settings, excluding obsolete boolean toggles and defaults."""
    values = {}
    for name, setting in (config or {}).items():
        value = setting.get("value") if isinstance(setting, dict) else setting
        if type(value) in (int, float):  # bool is an int subclass
            values[name] = value
    return values


def attach_reference(current, previous):
    # Prefer final-ab when a tree contains several builds, but allow any
    # output directory used by the capture CLI. Never pool reports or APKs.
    newest = {}
    for c in current:
        c["reference"] = None
        if c["passed"] and any(r["variant"] == "default" for r in c["runs"]):
            newest[c["group"]] = max(newest.get(c["group"], 0), c["modified"])
    current.sort(key=lambda c: (c["group"] not in newest,
                                Path(c["directory"]).name.lower() != "final-ab",
                                -newest.get(c["group"], 0)))
    for c in previous:
        c["group"] = "旧包 · " + c["group"]
    for c in current:
        if c["group"] not in newest:
            continue
        c["group"] = "当前包 · " + c["group"]
        if not c["passed"]:
            continue
        keys = ("scene", "view", "mode", "device", "width", "height")
        if not c["device"] or not c["width"] or not c["height"]:
            continue
        candidates = [q for q in previous if q["passed"] and q["report"] != c["report"]
                      and all(q[k] == c[k] for k in keys)
                      and all(c["quality"][k] == q["quality"][k] for k in c["quality"].keys() & q["quality"].keys())]
        for old in sorted(candidates, key=lambda q: q["modified"], reverse=True):
            pair = next(((a, b) for _, b in defaults(c) for _, a in defaults(old)
                         if budget(a) == budget(b)), None)
            if pair:
                c["reference"] = dict(report=old["report"], a=combine_default(old, pair[0]),
                                      b=combine_default(c, pair[1]))
                break
    current.extend(previous)


def discover(root, output, reference=None):
    root, output = root.resolve(), output.resolve()

    def link(path):
        if not path.is_file():
            return None
        path.resolve().relative_to(root)
        try:
            relative = os.path.relpath(path, output.parent)
        except ValueError:  # different local drive
            return path.as_uri()
        return quote(Path(relative).as_posix())

    profiles, displays = [], []
    for path in sorted(root.rglob("report.json")):
        try:
            report = json.loads(path.read_text(encoding="utf-8-sig"))
            if not isinstance(report, dict) or not {"scene", "view"} <= report.keys():
                continue
            folder = path.parent
            rel = folder.relative_to(root)
            if rel.name == f"{report['scene']}-{report['view']}":
                rel = rel.parent
            group = root.name if rel == Path(".") else rel.as_posix()
            host = report.get("host", {})
            build = report.get("apk_sha256") or report.get("build_id") or host.get("build_id")
            tag = f"{group} · {str(build)[:12]}" if build else group
            case = dict(group=tag, directory=group, scene=report["scene"],
                        view=report["view"], width=host.get("width"), height=host.get("height"),
                        report=link(path), log=link(folder / "logcat.txt"))
            if report.get("runs") and report.get("mode") in ("passes", "frame"):
                cases = [read_run(run, folder, link) for run in report["runs"]]
                case.update(mode=report["mode"], passed=report.get("passed") is True,
                            runs=cases, initial=initial_runs(cases))
                case["device"] = report.get("device_model")
                case["quality"] = numeric_quality(report.get("config"))
                case["sha"] = report.get("apk_sha256")
                case["modified"] = path.stat().st_mtime_ns
                case["probe"] = report.get("probe", [])
                case["pooled"] = [pooled(cases, index) for index in case["initial"]]
                profiles.append(case)
            elif "fps" in report and "interval_ms" in report:
                times = report.get("present_ns", [])
                gaps = [(b - a) / 1e6 for a, b in zip(times, times[1:])]
                # Preserve peaks in long captures. Numeric summaries use all intervals.
                stride = max(1, math.ceil(len(gaps) / 800))
                case.update({k: report.get(k) for k in ("fps", "engine_fps", "interval_ms", "worst_ms",
                    "wall_seconds", "above_34ms", "yaw_change_rad", "forward_plus")})
                case.update(shot=link(folder / "view.png"), rotated=link(folder / "rotated.png"),
                            errors=report.get("validation_errors", 0) + report.get("errors", {}).get("count", 0),
                            stride=stride, gaps=[round(max(gaps[i:i+stride]), 3)
                                                for i in range(0, len(gaps), stride)])
                displays.append(case)
        except (OSError, ValueError, KeyError, TypeError, AttributeError) as error:
            print(f"跳过无法读取的报告 {path}（{error}）", file=sys.stderr)
    def order(case, groups):
        name = Path(case["directory"]).name.lower()
        priority = groups.index(name) if name in groups else len(groups)
        return priority, case["group"], case["scene"] != "outdoor-lighting", case["scene"], case["view"]

    profiles.sort(key=lambda c: order(c, ("final-ab", "candidate", "matrix")))
    displays.sort(key=lambda c: order(c, ("present", "final-present", "orbit")))
    if reference is not None:
        previous = discover(reference, output)["profiles"]
        prior_paths = {case["report"] for case in previous}
        profiles = [case for case in profiles if case["report"] not in prior_paths]
        if not profiles or not previous:
            raise ValueError("当前目录和参考目录都需要包含固定步进采样报告")
        attach_reference(profiles, previous)
    return dict(profiles=profiles, displays=displays)


def write_report(root, output, reference=None):
    data = discover(root, output, reference)
    if not any(data.values()):
        raise ValueError("未找到可用的 Android 帧采样或实显报告")
    payload = json.dumps(data, ensure_ascii=False, separators=(",", ":"), allow_nan=False)
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(PAGE.replace("__CAPTURES__", payload.replace("<", r"\u003c")), encoding="utf-8")
    print(f"{output}  ·  帧采样 {len(data['profiles'])} 组，实显 {len(data['displays'])} 组")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--reference", type=Path, help="旧包的采样目录，与本次同设备、机位和预算的 default 窗口比较")
    args = parser.parse_args()
    if args.output.suffix.lower() not in (".html", ".htm"):
        parser.error("--output 需要指定 HTML 文件")
    try:
        write_report(args.root, args.output, args.reference)
    except ValueError as exc:
        parser.error(str(exc))


PAGE = r"""<!doctype html>
<html lang="zh-CN"><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1">
<title>CharacterSample · Android 帧分析</title>
<style>
:root{--ink:#14313d;--soft:#556e78;--teal:#006d62;--rust:#ae461e;--line:#dce5e5}
*{box-sizing:border-box}body{margin:0;background:#f1f5f4;color:var(--ink);font:14px/1.6 system-ui,"Microsoft YaHei",sans-serif;font-variant-numeric:tabular-nums}
header{background:#102e3a;color:white;padding:26px 0 30px}main,header>div{width:min(1160px,93%);margin:auto}
main{padding-bottom:38px}header b{color:#8ce2cd;font-size:12px;letter-spacing:2px}header nav{float:right}
h1{font-size:clamp(22px,4vw,36px);margin:8px 0 0}h2{font-size:21px;margin:23px 0 9px}h3{font-size:16px;margin:0 0 6px}
a,summary,button{color:var(--teal);cursor:pointer;text-underline-offset:3px}nav a{color:#b7f2e7;margin-left:12px}
small,p,label{color:var(--soft)}small{font-size:12px}p{margin:5px 0 12px}.note{color:var(--rust)}
.box,.cards>div{background:white;border:1px solid var(--line);border-radius:12px;padding:16px;margin:10px 0;min-width:0}
.controls,.cards,.pair{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:12px}
.controls{grid-template-columns:repeat(4,minmax(0,1fr))}.cards{grid-template-columns:repeat(3,minmax(0,1fr))}
.cards>div{margin:2px 0}.cards b{display:block;font-size:26px}.cards small{display:block}
select{display:block;width:100%;font:inherit;color:var(--ink);background:white;padding:7px;border:1px solid #abc6c3;border-radius:7px}
.scroll{overflow:auto}table{border-collapse:collapse;white-space:nowrap;width:100%;text-align:right}
th,td{padding:6px 8px;border-bottom:1px solid var(--line)}th{color:var(--soft);font-size:13px;font-weight:500}
td:first-child,th:first-child{text-align:left}tr:last-child td{border:0}button{border:0;padding:0;max-width:28ch;white-space:normal;overflow-wrap:anywhere;text-align:left;background:none;font:inherit;text-decoration:underline}
.sel{background:#ecf8f5}.up{color:var(--rust)}.down{color:var(--teal)}.bar{display:inline-block;height:9px;background:#15897c;border-radius:2px}
td.plot{width:18%;min-width:80px;text-align:left}td.plot .bar{vertical-align:middle}figure{margin:0;min-width:0}
img,svg{width:100%;display:block;border-radius:8px}img{aspect-ratio:19/9;object-fit:contain;background:#102e3a}
figcaption{margin:6px 0;overflow-wrap:anywhere}svg{height:130px;background:repeating-linear-gradient(#dae5e5 0 1px,transparent 1px 25%)}
summary{font-weight:600}.links{display:flex;flex-wrap:wrap;gap:15px}.links a{font-size:13px}code{font-size:13px}
#overview{margin-top:12px}#overview .box:only-child{grid-column:1/-1}
#overview h3{overflow-wrap:anywhere}#overview .box{margin-bottom:2px}
.trace-top{display:flex;flex-wrap:wrap;gap:12px;align-items:center;justify-content:space-between}
.trace-top select{max-width:100%;width:auto}.trace-top b:first-child{color:var(--rust)}.trace-top b:last-child{color:var(--teal)}
#trace{padding:9px 0 0}#trace input{width:100%;margin:3px 0;accent-color:var(--teal)}
#trace svg{cursor:crosshair}#trace output{font-variant-numeric:tabular-nums}
@media(max-width:800px){.controls{grid-template-columns:repeat(2,minmax(0,1fr))}.pair,.cards{grid-template-columns:1fr}.cards b{font-size:21px}.box{padding:12px}nav{display:none}.cards{gap:5px}}
</style>
<header><div><b>AURORA ENGINE　/　CHARACTER SAMPLE</b><nav id="nav"></nav>
<h1>Android 帧分析</h1><div id="intro"></div></div></header>
<main>
<section id="overview" class="pair"></section>
<p>按采集目录区分运行组，若报告提供了包哈希或构建标识，则附在组名后。点击机位查看对应样本。</p>
<section id="profile"><h2>固定步进对照</h2>
<div class="controls box"><label>运行组<select id="group"></select></label><label>场景与机位<select id="view"></select></label>
<label>基准 A<select id="baseline"></select></label><label>当前 B<select id="target"></select></label></div>
<div id="analysis"></div></section>
<section id="present"><h2>实际显示间隔</h2>
<p>SurfaceFlinger 记录连续运行时的实际呈现时间。实显 FPS 按首尾时间戳计算，与暂停步进采样分开统计。</p>
<div class="box"><label>实显记录<select id="capture"></select></label><div id="display"></div></div></section>
</main>
<script id="data" type="application/json">__CAPTURES__</script>
<script>

const {profiles,displays}=JSON.parse(document.getElementById("data").textContent);
const el=id=>document.getElementById(id);
const esc=x=>String(x??"—").replaceAll("&","&amp;").replaceAll("<","&lt;").replaceAll(">","&gt;").replaceAll('"',"&quot;");
const num=(v,d=2)=>Number.isFinite(v)?v.toFixed(d):"—";
const label=c=>({ "outdoor-lighting":"户外","night-lighting":"夜景",projectors:"投影灯" }[c.scene]??c.scene)+" · 机位 "+c.view;
const dims=c=>(c.width??"—")+" × "+(c.height??"—");
const title=(r,i)=>r.windows?"default · 合并 "+r.windows.length+" 轮":String(i+1).padStart(2,"0")+" · "+r.variant;
const sourceOf=c=>profiles.find(p=>p.report===c.reference?.report);
const identity=c=>esc(c.group)+(c.sha?`<br><small style="overflow-wrap:anywhere">SHA-256 ${esc(c.sha)}</small>`:"");
const link=(path,name)=>path?`<a href="${esc(path)}" target="_blank" rel="noopener">${esc(name)}</a>`:"";
const panel=(heading,description,inner)=>`<div class="box"><h3>${heading}</h3><p>${description}</p>${inner}</div>`;
const card=(title,value,note)=>`<div>${title}<b>${value}</b><small>${note}</small></div>`;
const shot=(path,name)=>`<figure>${path?`<a href="${esc(path)}" target="_blank" rel="noopener"><img loading="lazy" alt="${esc(name)}" src="${esc(path)}"></a>`:"未找到实帧"}<figcaption>${esc(name)}</figcaption></figure>`;
const bar=(value,max)=>`<td class="plot"><span class="bar" style="width:${100*(value||0)/(max||1)}%"></span></td>`;
const delta=(b,a)=>{
  if(![a,b].every(Number.isFinite))return "—";
  const d=b-a;
  return `<span class="${d<0?"down":d>0?"up":""}">${d>0?"+":""}${num(d,3)}</span>`;
};
function options(id,values,index=0){
  el(id).replaceChildren(...values.map((text,i)=>new Option(text,i)));
  el(id).selectedIndex=index;
}
function table(headers,rows){
  return `<div class="scroll"><table><thead><tr>${headers.map(h=>"<th>"+h+"</th>").join("")}</tr></thead>
  <tbody>${rows.join("")}</tbody></table></div>`;
}
const count=r=>r.coverage?.count??r.metrics.frame_ms?.n;
const coverage=(s,r)=>s?`${num(s.n,0)}/${num(count(r),0)} · ${count(r)?num(s.n/count(r)*100,0)+"%":"—"}`:"—";
const met=(r,k="scene_gpu_ms")=>r.metrics[k]?.median_ms;
const primary=profiles.some(c=>"reference" in c)?profiles.find(c=>c.reference):profiles[0];
function overview(){
  const blocks=[];
  if(profiles.length&&!primary)blocks.push(panel("固定步进","未找到验收通过且画质匹配的 default 对照，请手动选择运行组。",""));
  if(primary){
    const first=primary.group;
    const rows=profiles.filter(c=>c.group===first&&(!primary.reference||c.passed)).map(c=>{
      const old=sourceOf(c);
      const button=`<button data-profile="${profiles.indexOf(c)}">${esc(label(c))}</button>`;
      if(c.reference===null)return `<tr><td>${button}</td><td colspan="5">无匹配的完整 default 样本</td></tr>`;
      const [x,y]=c.initial;
      const a=old?old.runs[c.reference.a]:c.pooled[0]||c.runs[x];
      const b=old?c.runs[c.reference.b]:c.pooled[1]||c.runs[y];
      return `<tr><td>${button}
        ${c.passed&&(!old||old.passed)?"":'<small class="note"> 待核验</small>'}</td>
        <td>${num(met(a))}</td><td><b>${num(met(b))}</b></td><td>${delta(met(b),met(a))}</td>
        <td>${num(a.metrics.scene_gpu_ms?.p95_ms)}</td><td>${num(b.metrics.scene_gpu_ms?.p95_ms)}</td></tr>
        <tr><td colspan="6"><small>${esc(c.device||"")}　${esc(a.variant)} → ${esc(b.variant)}　·　${num(count(a),0)} / ${num(count(b),0)} 帧</small></td></tr>`;
    });
    const old=sourceOf(primary);
    const heading=old?"固定步进　·　default 跨包对照":"固定步进　·　"+esc(first);
    const builds=old?`A　${identity(old)}<br>B　${identity(primary)}<br>`:"";
    blocks.push(panel(heading,builds+"场景 GPU 时间，单位 ms。同组同配置的完整窗口合并后计算分位数，详情可逐轮检查。",
      table(["场景","A P50","B P50","Δ P50","A P95","B P95"],rows)));
  }
  if(displays.length){
    const first=displays[0].group;
    const rows=displays.filter(c=>c.group===first).map(c=>`<tr>
      <td><button data-display="${displays.indexOf(c)}">${esc(label(c))}</button>${c.errors?'<small class="note"> 异常</small>':""}</td>
      <td><b>${num(c.fps)}</b></td><td>${num(c.interval_ms?.median_ms)}</td>
      <td>${num(c.interval_ms?.p95_ms)}</td><td>${num(c.wall_seconds,1)}</td></tr>`);
    blocks.push(panel("实显　·　"+esc(first),"连续运行的实际呈现帧率与帧间隔，间隔单位 ms。",
      table(["场景","FPS","间隔 P50","间隔 P95","秒"],rows)));
  }
  el("overview").innerHTML=blocks.join("");
  el("overview").onclick=e=>{
    const data=e.target.dataset;
    if(data.profile!=null){
      const c=profiles[data.profile];
      el("group").selectedIndex=groups.indexOf(c.group);
      selectGroup(c);
      el("profile").scrollIntoView();
    }else if(data.display!=null){
      el("capture").selectedIndex=Number(data.display);
      display();
      el("present").scrollIntoView();
    }
  };
}
function variants(c,a){
  const max=Math.max(...c.runs.map(r=>met(r)||0));
  return table(["变体 B","场景 GPU · ms","P50","P95","Δ P50","步进 P50","步进 P95","GPU 覆盖","电池 °C","PSS MiB","与首项实帧"],
    c.runs.map((r,i)=>`<tr class="${i===el("target").selectedIndex?"sel":""}">
    <td><button data-run="${i}">${esc(title(r,i))}</button></td>${bar(met(r),max)}
    <td>${num(met(r))}</td><td>${num(r.metrics.scene_gpu_ms?.p95_ms)}</td><td>${delta(met(r),met(a))}</td>
    <td>${num(met(r,"frame_ms"))}</td><td>${num(r.metrics.frame_ms?.p95_ms)}</td>
    <td>${coverage(r.metrics.scene_gpu_ms,r)}</td><td>${num(r.battery_c,1)}</td><td>${num(r.pss_kib==null?null:r.pss_kib/1024,1)}</td>
    <td>${r.identical==null?"—":r.identical?"相同":r.image_diff?
      num(r.image_diff.changed_pixels,0)+" 像素，最大差 "+num(r.image_diff.max_channel_delta,0):"有差异"}</td></tr>`));
}
function intervals(field,a,b){
  const keys=[...new Set([...Object.keys(b.metrics),...Object.keys(a.metrics)])]
    .filter(k=>k.startsWith(field+"/")).sort((x,y)=>(met(b,y)||0)-(met(b,x)||0));
  if(!keys.length)return "本组未采集分项区间。";
  const max=Math.max(...keys.map(k=>met(b,k)||0));
  return table(["区间","B · ms","A P50","B P50","Δ P50","A P95","B P95","Δ P95","A 覆盖","B 覆盖","B 次数"],
    keys.map(k=>{
      const x=a.metrics[k],y=b.metrics[k];
      return `<tr><td>${esc(k.slice(field.length+1))}</td>${bar(met(b,k),max)}
      <td>${num(met(a,k),3)}</td><td>${num(met(b,k),3)}</td><td>${delta(met(b,k),met(a,k))}</td>
      <td>${num(x?.p95_ms,3)}</td><td>${num(y?.p95_ms,3)}</td><td>${delta(y?.p95_ms,x?.p95_ms)}</td>
      <td>${coverage(x,a)}</td><td>${coverage(y,b)}</td><td>${num(y?.calls,0)}</td></tr>`;
    }));
}
function materials(a,b){
  const names=[...new Set([a,b].flatMap(r=>Object.keys(r.material_bindings||{})))].sort();
  if(!names.length)return "无材质绑定记录。";
  const mean=(r,k)=>count(r)?(r.material_bindings?.[k]||0)/count(r):null;
  return table(["实际着色器","A 总次数","B 总次数","A 次/帧","B 次/帧"],names.map(k=>
    `<tr><td>${esc(k)}</td><td>${num(a.material_bindings?.[k]||0,0)}</td><td>${num(b.material_bindings?.[k]||0,0)}</td>
    <td>${num(mean(a,k))}</td><td>${num(mean(b,k))}</td></tr>`));
}
function settings(a,b){
  const keys=[...new Set([a,b].flatMap(r=>Object.keys(r.settings||{})))].sort();
  const changed=keys.filter(k=>a.settings?.[k]!==b.settings?.[k]);
  return `<details class="box"><summary>开关对照 · ${changed.length} 项变化</summary>${table(["运行时开关","A","B"],keys.map(k=>
    `<tr class="${changed.includes(k)?"sel":""}"><td><code>${esc(k)}</code></td>
    <td>${esc(a.settings?.[k])}</td><td>${esc(b.settings?.[k])}</td></tr>`))}</details>`;
}
function evidence(c,r,id,i){
  const windows=(r.windows||[i]).map(j=>{
    const w=c.runs[j], name=r.windows?"第 "+(j+1)+" 轮 ":"";
    return `<div class="links">${link(w.raw,name+"逐帧记录")}${link(w.shot,name+"实帧")}${link(w.memory,name+"内存")}</div>`;
  }).join("");
  const n=r.coverage||{}, f=r.forward_plus||{}, dropped=r.dropped||["—",n.gpu_dropped,"—"];
  return `<div>${shot(r.shot,id+" · "+c.group+" / "+title(r,i))}
    <div>${esc(dims(c))}　局部灯 ${esc(f.local_count)}　每簇上限 ${esc(f.max_lights_per_tile)}　掩码字数 ${esc(f.mask_words)}</div>
    <small>采集 ${esc(n.count)}/${esc(n.requested)} 帧　含 GPU 区间 ${esc(n.frames_with_passes)} 帧　待返回 ${esc(n.pending)} 帧</small><br>
    <small>丢弃记录 CPU / GPU / 材质　${esc(dropped.join(" / "))}</small>
    <div class="links">${link(c.report,"场景报告")}${link(c.log,"日志")}</div>${windows}
    ${!c.passed?'<span class="note">本组尚未确认通过验收</span>':""}</div>`;
}
const groups=[...new Set(profiles.map(c=>c.group))];
let views,refs;
function selectGroup(selected){
  views=profiles.filter(c=>c.group===groups[el("group").selectedIndex]);
  options("view",views.map(c=>label(c)+(c.mode==="passes"?" · 分项":" · 整帧")),Math.max(0,views.indexOf(selected)));
  selectView();
}
function selectView(){
  const c=views[el("view").selectedIndex];
  refs=[c,...profiles.filter(q=>q!==c&&q.scene===c.scene&&q.view===c.view&&q.mode===c.mode&&dims(q)===dims(c))]
    .flatMap(q=>q.runs.map((run,i)=>({source:q,run,i})));
  const preferred=c.reference?refs.findIndex(t=>t.source===sourceOf(c)&&t.i===c.reference.a):c.initial[0];
  options("baseline",refs.map(t=>t.source.group+" / "+title(t.run,t.i)),preferred);
  options("target",c.runs.map(title),c.reference?.b??c.initial[1]);
  compare();
}
function probe(c){
  if(!c.probe?.length)return "";
  const rows=c.probe.map((w,i)=>`<tr><td>${i+1}</td><td>${esc(w.mode)}</td><td>${num(w.wall_ms?.n,0)}</td>
    <td>${num(w.wall_ms?.median_ms)}</td><td>${num(w.wall_ms?.p95_ms)}</td></tr>`);
  return panel("采集开销 · "+esc(c.runs[0].variant),
    "仅首项运行组。原分析器始终开启，off 表示关闭新采集器。每窗恢复相同检查点，单位为毫秒。",
    table(["窗口","采集模式","样本","宿主 P50","宿主 P95"],rows));
}
function compare(){
  const c=views[el("view").selectedIndex], i=el("target").selectedIndex, b=c.runs[i];
  const ref=refs[el("baseline").selectedIndex], a=ref.run;
  const tile=(name,k)=>card(name+" · P50",num(met(b,k))+" ms",
    `P95 ${num(b.metrics[k]?.p95_ms)} ms　Δ P50 ${delta(met(b,k),met(a,k))} ms<br>Δ P95 ${delta(b.metrics[k]?.p95_ms,a.metrics[k]?.p95_ms)} ms`);
  const note=ref.source!==c?"跨组对照，请核实设备、版本及采样条件。":"";
  const seriesNote=a.windows||b.windows?"（合并样本按原始窗口次序排列）":"";
  const desc="同帧同名次数先合计，再计算分位。覆盖按有效帧数 / 已采集帧数计算，缺测不补零。";
  el("analysis").innerHTML=`<div class="cards">${tile("场景 GPU","scene_gpu_ms")}${tile("宿主步进","frame_ms")}
    ${tile("CPU Frame","cpu/Frame")}</div>`+
    `<div class="box"><div class="trace-top"><h3>逐帧耗时${seriesNote}</h3><select aria-label="曲线指标" id="metric"></select>
    <span><b>━━ A 基准</b>　<b>━━ B 当前</b></span></div><div id="trace"></div>
    <div class="links">${link(a.raw||ref.source.report,a.raw?"A 逐帧记录":"A 场景报告")}${link(b.raw||c.report,b.raw?"B 逐帧记录":"B 场景报告")}${link(a.shot,"A 实帧")}${link(b.shot,"B 实帧")}</div></div>`+
    panel("变体总览","单位为毫秒，Δ = B − A，负值表示耗时减少。点击变体切换 B。"+note,variants(c,a))+probe(c)+
    `<div class="box pair">${evidence(ref.source,a,"A",ref.i)}${evidence(c,b,"B",i)}</div>`+settings(a,b)+
    panel("GPU 物理区间",desc+"物理区间与场景计时范围可能不同，不能逐项相加推导总时长。",intervals("passes",a,b))+
    panel("CPU 区间",desc+"父子区间可重叠，等待 GPU 的时间也可能包含在 CPU 记录中。",intervals("cpu",a,b))+
    panel("动态材质绑定","按绑定动作计数，次数不代表实际绘制数、可见像素或着色开销。",materials(a,b));
  traces(a,b);
}
function traces(a,b){
  const keys=[...new Set([b,a].flatMap(r=>Object.keys(r.curves||{})))];
  el("metric").hidden=!keys.length;
  if(!keys.length){el("trace").textContent="缺少逐帧文件，无法绘制曲线。";return;}
  const names={scene_gpu_ms:"场景 GPU",frame_ms:"宿主步进"};
  options("metric",keys.map(k=>names[k]??k.replace("passes/","GPU · ").replace("cpu/","CPU · ")));
  function render(){
    const key=keys[el("metric").selectedIndex];
    const [x,y]=[a,b].map(r=>r.curves?.[key]||[]);
    const n=Math.max(x.length,y.length), scale=800/Math.max(1,n-1);
    const top=Math.max(.001,...x,...y)*1.08;
    function series(values,color){
      let path="";
      values.forEach((v,i)=>{
        if(!Number.isFinite(v))return;
        const start=!Number.isFinite(values[i-1]);
        path+=(start?"M":"L")+(i*scale)+","+(120-v*120/top)+(start?"h.01":"");
      });
      return `<path d="${path}" stroke="${color}" fill="none" stroke-linecap="round" vector-effect="non-scaling-stroke" stroke-width="2"/>`;
    }
    el("trace").innerHTML=`<small>0–${num(top,3)} ms　·　按各自采样序号排列，缺测处断开。移动指针或滑块检查单帧。</small>
      <svg id="plot" role="img" aria-label="逐帧耗时对照" viewBox="0 0 800 120" preserveAspectRatio="none">
      ${series(x,"#b24c24")}${series(y,"#00796b")}<path id="cursor" stroke="#526779" vector-effect="non-scaling-stroke"/></svg>
      <input id="sample" type="range" min="0" max="${Math.max(n-1,0)}" value="0" aria-label="采样帧">
      <output id="value" for="sample"></output>`;
    function inspect(i){
      el("sample").value=i;
      el("cursor").setAttribute("d",`M${i*scale},0V120`);
      const point=(r,v)=>Number.isFinite(v[i])?num(v[i],3)+" ms  ·  宿主帧 "+(r.ids?.[i]??"—"):"缺测";
      el("value").textContent=`${i+1} / ${n}　　A　${point(a,x)}　　B　${point(b,y)}`;
    }
    el("sample").oninput=e=>inspect(Number(e.target.value));
    el("plot").onpointermove=e=>{
      const rect=e.currentTarget.getBoundingClientRect();
      inspect(Math.round(Math.max(0,Math.min(1,(e.clientX-rect.left)/rect.width))*(n-1)));
    };
    inspect(0);
  }
  el("metric").onchange=render;
  render();
}
function chart(c){
  if(!c.gaps.length)return "";
  const top=Math.ceil(Math.max(...c.gaps)/10)*10||10;
  const points=c.gaps.map((v,i)=>`${i*800/Math.max(1,c.gaps.length-1)},${120-v*120/top}`).join(" ");
  return `<svg role="img" aria-label="实际呈现间隔" viewBox="0 0 800 120" preserveAspectRatio="none">
    <polyline points="${points}" fill="none" stroke="#00796b" vector-effect="non-scaling-stroke" stroke-width="2"/></svg>
    <small>0–${top} ms · 按时间排列${c.stride>1?"，每 "+c.stride+" 个间隔保留最大值":""}</small>`;
}
function display(){
  const c=displays[el("capture").selectedIndex], t=c.interval_ms;
  el("display").innerHTML=`<h2>${num(c.fps)} FPS　<small>实显 · ${esc(dims(c))} · ${num(c.wall_seconds,1)} 秒</small></h2>
    <div class="pair">${shot(c.shot,label(c)+" · 初始局部灯 "+(c.forward_plus?.local_count??"—"))}
    <div><h3>P50 / P95　${num(t?.median_ms)} / ${num(t?.p95_ms)} ms</h3>
    <p>最慢 ${num(c.worst_ms)} ms　超过 34 ms 的间隔 ${esc(c.above_34ms)}/${esc(t?.n)}<br>
    引擎 ${num(c.engine_fps)} FPS ${c.yaw_change_rad!=null?"　相机转动 "+num(c.yaw_change_rad)+" rad":""}</p>
    ${chart(c)}<div class="links">${link(c.report,"原始时间戳")}${link(c.rotated,"转动后实帧")}${link(c.log,"日志")}</div>
    ${c.errors?'<span class="note">记录包含错误，请检查日志。</span>':""}</div></div>`;
}
el("intro").textContent=`${groups.length} 个采样组　/　${profiles.reduce((n,c)=>n+c.runs.filter(r=>!r.windows).length,0)} 次固定步进　/　${displays.length} 次连续实显`;
el("profile").hidden=!profiles.length;
el("present").hidden=!displays.length;
if(profiles.length){
  el("nav").innerHTML='<a href="#profile">步进对照</a>';
  options("group",groups,primary?groups.indexOf(primary.group):-1);
  el("group").onchange=()=>selectGroup();
  el("view").onchange=selectView;
  el("baseline").onchange=el("target").onchange=compare;
  el("analysis").onclick=e=>{
    if(e.target.dataset.run!=null){el("target").selectedIndex=Number(e.target.dataset.run);compare();}
  };
  if(primary)selectGroup(primary);
}
if(displays.length){
  el("nav").innerHTML+='<a href="#present">实显</a>';
  options("capture",displays.map(c=>c.group+" / "+label(c)+" · "+num(c.fps)+" FPS"));
  el("capture").onchange=display;
  display();
}
overview();
</script>
</html>"""


if __name__ == "__main__":
    main()
