"""Summarize four fixed-step windows per ocean mode and check evidence provenance."""
from collections import defaultdict
from pathlib import Path
import argparse
import json
import math
from statistics import median


def read(path):
    return json.loads(path.read_text(encoding="utf-8"))


def quantiles(samples):
    return [round(median(samples), 3), round(sorted(samples)[math.ceil(0.95 * len(samples))-1], 3)]


def summarize(root):
    summary = {"coverage": {}, "present": {}}
    for coverage in (25, 60, 90):
        folder = root / f"ab{coverage}" / "ocean-1"
        report = read(folder / "report.json")
        if not report.get("passed") or report["target_coverage_pct"] != coverage:
            raise ValueError(folder)
        device = {k: report[k] for k in ("device_model", "android_release", "apk_sha256", "sea_state")}
        device.update({k: report["host"][k] for k in ("width", "height")})
        if device != summary.setdefault("device", device):
            raise ValueError("Inconsistent device, resolution, APK or preset")
        groups = defaultdict(list)
        for run in report["runs"]:
            groups[run["variant"]].append(run)
        cases = summary["coverage"][coverage] = {}
        for key, runs in groups.items():
            if key in ("performance", "full") and len(runs) != 4:
                raise ValueError("Expected four windows")
            metrics = defaultdict(list)
            for run in runs:
                frames = read(folder / run["path"] / "frames.json")
                capture = run["coverage"]
                if len(frames) != 60 or capture["gpu_valid"] != 60 or capture["gpu_dropped"]:
                    raise ValueError(run["path"])
                for frame in frames:
                    metrics["gpu"].append(frame["scene_gpu_ms"])
                    metrics["wall"].append(frame["frame_time_ms"])
                    totals = defaultdict(float)
                    for entry in frame["passes"] + frame["cpu"]:
                        if entry["ms"] is not None:
                            totals[entry["name"]] += entry["ms"]
                    for name in ("Frame", "SceneRenderer::Render", "OceanWaves::Prepare", "HdrOpaque",
                                 "HdrSky", "OceanRows", "OceanColumns", "OceanSurface", "OceanWhitecaps",
                                 "OceanSlopeMips", "OceanFoamMips",
                                 "BloomPrefilterCompute", "BloomDownsample", "BloomUpsample", "ToneMap", "FxaaOutput"):
                        metrics[name].append(totals[name])
                    metrics["waves"].append(sum(totals[name] for name in (
                        "OceanRows", "OceanColumns", "OceanSurface", "OceanWhitecaps",
                        "OceanSlopeMips", "OceanFoamMips")))
                    metrics["bloom"].append(sum(totals[name] for name in ("BloomPrefilterCompute",
                                                                         "BloomDownsample", "BloomUpsample")))
            cases[key] = {name: quantiles(samples) for name, samples in metrics.items()}
            cases[key].update(frames=len(metrics["gpu"]),
                              windows=[round(r["metrics"]["scene_gpu_ms"]["median_ms"], 3) for r in runs],
                              battery_c=[r["battery_c"] for r in runs],
                              pss_kib=[r["pss_kib"] for r in runs])
    for mode in ("full", "performance"):
        record = read(root / "ocean_present" / ("ocean-1-" + mode) / "report.json")
        if record["profile"] != mode or record["validation_errors"] or record["errors"]["count"]:
            raise ValueError(mode)
        summary["present"][mode] = {name: record[name] for name in ("fps", "wall_seconds", "interval_ms",
                                                                     "above_34ms", "worst_ms")}
    return summary


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=Path("tools/out"))
    args = parser.parse_args()
    report = summarize(args.root)
    dest = args.root / "benchmark.json"
    dest.parent.mkdir(exist_ok=True)
    dest.write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(report["device"])
    for pct, cases in report["coverage"].items():
        for mode, row in cases.items():
            print(pct, mode, row["gpu"], row["Frame"], row["waves"], row["HdrOpaque"],
                  row["bloom"], row["battery_c"], row["pss_kib"])
    print(report["present"])
