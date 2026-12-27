"""Build and verify the North 07 freight depot using the public Aurora SDK."""
import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import sys
import time

from aurora_client import AuroraSession
from p2_freight import daylight, depot_document, open_first, view, VIEWS

ROOT = Path(__file__).resolve().parents[2]
SIZE = (1920, 1080)


def write(path, data):
    path.write_text(json.dumps(data, ensure_ascii=False, indent=2), encoding="utf-8")


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def inspect_yard(client, name="/Yard"):
    return client.prefab_inspect(name, detail="full")["result"]["appearance"]


def ready(client, quality="target"):
    state = client.texture_wait(scope="all", quality=quality, timeout_ms=60000)["result"]
    require(state["ready"] and state["slots"] and state["quality"] == quality, state)
    if quality == "target":
        require(state["target"] == state["slots"], state)
    return state


def channels(client, out):
    out.mkdir(parents=True, exist_ok=True)
    # Check physical channels before any display transformation, including the last mip.
    samples = {}
    for material in ("enamel", "anchor", "wood", "stone", "hardware", "seal", "vents"):
        src = dict(material_name=material)
        if material == "enamel":
            src["variant"] = "medium"
        outputs = ["base", "orm", "roughness", "metallic", "ao"]
        if material == "vents":
            outputs.append("opacity")
        else:
            outputs.append("normal")
        if material in ("enamel", "anchor"):
            outputs.append("paint_contribution")
        for key in outputs:
            name = material + "-" + key
            info = client.texture_preview(
                out / (name + ".png"), output=key, uv=[[.03, .49], [.35, .54], [.83, .28]], **src)["result"]
            require(info["sample_encoding"] == "linear" and len(info["samples"]) == 3, info)
            samples[name] = info
        levels = max(info["width"], info["height"]).bit_length()
        for mip in (min(3, levels - 1), levels - 1):
            name = f"{material}-mip{mip}"
            image = client.texture_preview(out / (name + ".png"), output="base", mip=mip, uv=[[.5, .5]], **src)["result"]
            if mip == levels - 1:
                require((image["width"], image["height"]) == (1, 1), image)
            samples[name] = image
    write(out / "samples.json", samples)


def prepare(client, out, report, resolution):
    client.pause()
    report["schema"] = client.texture_schema(recipe="rock")["result"]
    client.mesh_schema(op="mesh_beveled_box")
    scene = depot_document(resolution=resolution)
    daylight(client)
    view(client, "hero")
    files = out / "frames"
    files.mkdir(parents=True, exist_ok=True)

    t0 = time.perf_counter()
    client.scene_batch(scene)
    client.render_refresh()
    report["first_frame_ms"] = (time.perf_counter() - t0) * 1000
    report["preview"] = ready(client, "preview")
    report["cold"] = cold = ready(client)
    require(cold["resources"]["tool_readback_bytes"] == 0, cold)
    client.render_refresh()
    client.screenshot(files / "closed.png")
    yard = inspect_yard(client)
    rows = yard["placements"]
    require(len(rows) == 1000 and len({r["id"] for r in rows}) == 1000, "Placement identity collision")
    for i, row in enumerate(rows):
        require(row["labels"]["id_plate.code"] == f"AX-{i+1072:05d}", row)
    report["yard"] = {k: v for k, v in yard.items() if k != "placements"}
    write(out / "placements.json", rows)

    def check_split():
        require(inspect_yard(client)["placements"] == rows[1:], "Unrelated placements changed")
        require(inspect_yard(client, "/Yard/First")["placements"] == rows[:1], "Door identity changed")

    open_first(client)
    check_split()
    client.scene_undo()
    require(inspect_yard(client)["placements"] == rows, "Undo did not restore the group")
    client.scene_redo()
    check_split()
    report["after_open"] = ready(client)
    require(cold["resources"]["total_dispatches"] == report["after_open"]["resources"]["total_dispatches"],
            "Separating a box rebaked a material")
    scene_file = out / "depot.scene.json"
    client.scene_save(scene_file)
    client.scene_load(path=scene_file)
    check_split()
    report["reload"] = ready(client)
    report["views"] = {}
    for key in VIEWS:
        view(client, key)
        client.screenshot(files / (key + ".png"))
        report["views"][key] = client.render_stats(detail="full")["result"]
    view(client, "hero")
    client.scene_save(scene_file)
    write(out / "bindings.json", client.render_material_status(detail="full")["result"])
    report["warnings"] = client.render_material_status(warnings_only=True, detail="full")["result"]
    require(not report["warnings"]["total"], report["warnings"])
    for channel in ("shadow", "base-color", "roughness", "metallic", "material-ao", "lod-heatmap"):
        client.scene_set("/PostProcess", components={"PostProcess": {"visualization_mode": channel}})
        client.render_refresh()
        client.screenshot(files / (channel + ".png"))

    channels(client, out / "channels")
    client.texture_configure(cache_dir=str(out / "cache"))
    report["prewarm"] = client.texture_prewarm(material_name="enamel", variant="light")["result"]
    report["bakes"] = {}
    for key in ("enamel", "anchor", "wood", "stone"):
        src = dict(material_name=key)
        if key == "enamel":
            src["variant"] = "medium"
        item = client.texture_bake(out / "library", **src)["result"]
        require(item["verified"] and item["readback_bytes"] == item["surface"]["resident_bytes"], item)
        report["bakes"][key] = item
    return scene_file


def publish(scene, out, report, backend):
    sys.path.insert(0, str(ROOT / "tools"))
    from package_scene import package

    choices = [Path(item["manifest"]) for item in report["bakes"].values()]
    report["packages"] = {}
    frames = []
    for kind, archives in (("recipes", []), ("mixed", choices)):
        dest = out / kind
        summary = package(scene, dest, backend, prebaked=archives, width=SIZE[0], height=SIZE[1])
        require(summary["prebaked"] == len(archives), summary)
        require(summary["sets"] == len(report["cold"]["generations"]), summary)
        image = dest / "verification" / "scene.png"
        summary["frame_sha256"] = sha256(image.read_bytes()).hexdigest()
        frames.append(summary["frame_sha256"])
        report["packages"][kind] = summary
    require(frames[0] == frames[1], "Runtime and hybrid packages produced different final images")


def run(backend, exe, out, resolution=512, packages=True):
    out.mkdir(parents=True, exist_ok=True)
    if packages and any((out / kind / "player").exists() for kind in ("mixed", "recipes")):
        raise FileExistsError(f"Choose an unused output directory: {out}")
    if backend == "vulkan":
        os.environ["VK_INSTANCE_LAYERS"] = "VK_LAYER_KHRONOS_validation"
    sample = AuroraSession(exe, renderer=backend, headless=True, log_dir=out / "logs", startup_timeout_s=120,
                           extra_args=["--shadow", "shadowmap", "--rtao", "off",
                                       "--width", str(SIZE[0]), "--height", str(SIZE[1])])
    report = dict(backend=backend, exe=str(exe), size=SIZE, resolution=resolution, passed=False)
    client = sample.start()
    client.timeout_s = 90
    try:
        try:
            scene = prepare(client, out, report, resolution)
        finally:
            try:
                report["errors"] = client.logs(min_severity="error", detail="full")["result"]
            finally:
                report["exit_code"] = sample.stop()
                report["validation_errors"] = "".join(sample.read_output()).count("Validation Error")
        require(not report["exit_code"] and not report["errors"]["count"] and not report["validation_errors"],
                "Runtime error. See report and logs.")
        if packages:
            publish(scene, out, report, backend)
        report["passed"] = True
    finally:
        write(out / "report.json", report)
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--backend", choices=("dx11", "vulkan"), required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--exe", type=Path, help="CharacterSample build, defaults to matching Release")
    parser.add_argument("--resolution", type=int, default=512, choices=(512, 1024, 2048))
    parser.add_argument("--skip-packages", action="store_true")
    args = parser.parse_args()
    tag = "vk" if args.backend == "vulkan" else "dx11"
    exe = args.exe or ROOT / "Binaries" / f"Character-{tag}-release" / "CharacterSample.exe"
    report = run(args.backend, exe.resolve(), args.out.resolve(), args.resolution, not args.skip_packages)
    print(json.dumps(dict(passed=report["passed"], report=str(args.out / "report.json"),
                          dispatches=report["cold"]["resources"]["total_dispatches"],
                          packages={k: v["zip_bytes"] for k, v in report.get("packages", {}).items()})))


if __name__ == "__main__":
    main()
