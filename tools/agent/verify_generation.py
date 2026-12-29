"""Run the scene generation acceptance checks against a real CharacterSample process."""

from __future__ import annotations

import argparse
import copy
from contextlib import contextmanager
import json
import os
from pathlib import Path
import subprocess
import time

from aurora_client import AuroraAgentError, AuroraSession, compare_png


def require(ok, detail):
    if not ok:
        raise AssertionError(detail)


@contextmanager
def measured_session(session, report, mode):
    start = time.perf_counter()
    client = session.start()
    report[mode + "_agent_ms"] = (time.perf_counter() - start) * 1000
    try:
        yield client
    finally:
        start = time.perf_counter()
        # A driver may need extra time to retire both scenes on a busy machine.
        report[mode + "_exit"] = session.stop(wait_s=30)
        report[mode + "_shutdown_ms"] = (time.perf_counter() - start) * 1000


def load(c, path, workers=4, fail=None, **kwargs):
    before = c.inspect_get("simulation.frame_index")["result"]
    start = time.perf_counter()
    identity = c.scene_load_async(path=path, workers=workers, **kwargs)["result"]["id"]
    submitted = time.perf_counter()
    result = c.scene_load_wait(identity)["result"]
    result["submit_ms"] = (submitted - start) * 1000
    print(path.name, workers, result["state"], round(result["elapsed_ms"], 2), result.get("error", ""), flush=True)
    require(result["committed"] == (fail is None), result)
    if fail is not None:
        require(fail in result["error"], result)
    after = c.inspect_get("simulation.frame_index")["result"]
    require(before == after, (before, after))
    return result


def capture(c, path):
    c.render_refresh()
    c.screenshot(path)


def finalize(c, path):
    c.render_refresh()
    try:
        c.scene_save(path, finalize=True)
    except AuroraAgentError as exc:
        if exc.code != "not_ready":
            raise
        c.texture_wait(scope="all", quality="target", timeout_ms=60000)
        c.render_refresh()
        c.scene_save(path, finalize=True)
    doc = json.loads(path.read_text(encoding="utf-8"))
    require(doc["scene_recipe"]["files"], doc["scene_recipe"])
    return doc


def check_effects(c, out, report):
    """The generation and VFX paths must agree on dependencies, playback and history."""
    c.request("demo.select", {"id": "vfx"})
    for name, tick in (("/Impact", 12), ("/Fire", 78)):
        c.scene_invoke(name, "ParticleEffect", "seek", {"tick": tick})
    path = out / "vfx.json"
    doc = finalize(c, path)
    inputs = [entry for entry in doc["scene_recipe"]["files"] if entry["path"] == "effects/energy.json"]
    require(len(inputs) == 1, doc["scene_recipe"]["files"])
    before = out / "vfx-before.png"
    capture(c, before)
    c.request("demo.select", {"id": "baseline"})
    invalid = copy.deepcopy(doc)
    for item in invalid["scene_recipe"]["files"]:
        if item["path"] == "effects/energy.json":
            item["hash"] = "changed"
    bad = out / "vfx-bad-hash.json"
    bad.write_text(json.dumps(invalid), encoding="utf-8")
    load(c, bad, fail="changed")
    require(c.request("demo.status")["result"]["id"] == "baseline", "Bad effect changed the live scene")
    for workers in (1, 4):
        result = load(c, path, workers)
        if workers == 1:
            c.scene_undo()
            require(c.request("demo.status")["result"]["id"] == "baseline", "VFX undo failed")
            c.scene_redo()
        require(c.request("demo.status")["result"]["id"] == "vfx", "VFX context was not restored")
        after = out / f"vfx-{workers}.png"
        capture(c, after)
        stats = c.render_stats(detail="full")["result"]["vfx"]
        ticks = {(row["effect"], row["tick"]) for row in stats["layers"]}
        require(ticks == {("impact", 12), ("fire", 78)} and stats["draws"] and not stats["warnings"], stats)
        result["pixel_diff"] = compare_png(before, after)
        report[f"vfx_{workers}"] = result
        require(result["pixel_diff"]["max_diff"] == 0, result["pixel_diff"])


def run(c, out, report):
    c.pause()
    c.request("demo.select", {"id": "depot"})
    path = out / "depot.json"
    doc = finalize(c, path)
    report["source_bytes"] = path.stat().st_size
    capture(c, out / "original.png")
    c.request("demo.select", {"id": "baseline"})
    job = c.scene_load_async(path=path)["result"]["id"]
    require(c.scene_load_cancel(job)["result"]["state"] == "cancelled", job)
    job = c.scene_load_async(path=path)["result"]["id"]
    c.request("demo.select", {"id": "baseline"})
    stale = c.scene_load_wait(job)["result"]
    require(not stale["committed"] and "stale_revision" in stale["error"], stale)
    load(c, path, max_cpu_bytes=1, fail="budget")
    doc["scene_recipe"]["files"][0]["hash"] = "changed"
    invalid = out / "invalid.json"
    invalid.write_text(json.dumps(doc), encoding="utf-8")
    load(c, invalid, fail="changed")
    require(c.request("demo.status")["result"]["id"] == "baseline", "failed load mutated live scene")
    for workers in (1, 4):
        if workers == 4:
            first = c.scene_load_async(path=path)["result"]["id"]
        result = load(c, path, workers)
        report[f"workers_{workers}"] = result
        if workers == 4:
            require(c.scene_load_status(first)["result"]["state"] == "cancelled", first)
            require(result["cpu"]["peak_parallel"] > 1, result["cpu"])
        require(c.request("demo.status")["result"]["id"] == "depot", "demo not restored")
        capture(c, out / f"depot-{workers}.png")
        if workers == 1:
            c.scene_undo()
            require(c.request("demo.status")["result"]["id"] == "baseline", "undo")
            c.scene_redo()
            require(c.request("demo.status")["result"]["id"] == "depot", "redo")
    report["determinism"] = compare_png(out / "depot-1.png", out / "depot-4.png")
    require(report["determinism"]["mae"] < 0.1, report["determinism"])
    report["original_diff"] = compare_png(out / "original.png", out / "depot-4.png")
    require(report["original_diff"]["mae"] < 0.1, report["original_diff"])

    c.request("demo.select", {"id": "baseline"})
    source = Path(__file__).parent / "examples" / "nordic_slope.json"
    c.mesh_define("ridge", **json.loads(source.read_text(encoding="utf-8")))
    c.scene_batch([
        {"op": "spawn_procedural", "asset": "ridge", "name": "Slope",
         "position": [1, 2, .1], "params": {"gain": .8}},
        {"op": "spawn_primitive", "name": "Pines", "primitive": "cone", "size": [.32, .32, 1.0]},
    ], compact=True)
    params = dict(node="/Slope", seed=12, min_distance=.5, max_slope_deg=60, align_normal=False)
    c.mesh_scatter_instances("/Pines", 96, **params)
    explicit = out / "explicit.json"
    finalize(c, explicit)
    original = c.instance_query("/Pines", limit=96)["result"]["instances"]
    c.mesh_scatter_instances("/Pines", 96, persist_rule=True, **params, overrides={
        "remove": [0], "replace": [{"index": 1, "color_tint": [1, 0, 0]}], "add": [{"position": [1, 2, 3]}]})
    expected = c.instance_query("/Pines", limit=96)["result"]["instances"]
    require(expected[0]["position"] == original[1]["position"] and expected[-1]["position"] == [1, 2, 3], "edits")
    rule = out / "rule.json"
    finalize(c, rule)
    report["explicit_bytes"] = explicit.stat().st_size
    report["rule_bytes"] = rule.stat().st_size
    require(rule.stat().st_size < explicit.stat().st_size, "expected a compact scatter rule")
    for scene, rows in [(explicit, original), (rule, expected)]:
        report[scene.stem] = load(c, scene)
        actual = c.instance_query("/Pines", limit=96)["result"]["instances"]
        require(len(actual) == len(rows), scene)
        # Explicit records go through ParseQuat, which normalizes the rotation.
        # Euler angles are derived on demand, so compare the underlying transforms.
        for field in ("position", "scale", "rotation_quat", "color_tint"):
            diff = max(abs(a - b) for old, new in zip(rows, actual)
                       for a, b in zip(old[field], new[field]))
            report[scene.stem]["max_diff_" + field] = diff
            require(diff <= (1e-6 if scene == explicit and field == "rotation_quat" else 0),
                    (scene, field, diff))
    capture(c, out / "ridge.png")

    # Give the scheduler independent CPU work and a duplicate, separately from
    # the prefab case where much of the wall time is common to all workers.
    draft = json.loads(explicit.read_text(encoding="utf-8"))
    del draft["scene_recipe"], draft["scene_context"]
    draft["procedural_assets"]["meshes"]["ridge"]["mesh_graph"]["nodes"]["surface"]["resolution_xy"] = [128, 96]
    nodes = draft["root"]["children"]
    slope = next(node for node in nodes if node["name"] == "Slope")
    for i in range(8):
        clone = copy.deepcopy(slope)
        clone["name"] = "Slope" + str(i)
        clone["path"] = "/" + clone["name"]
        clone["id"] = draft["next_node_id"]
        draft["next_node_id"] += 1
        clone["components"]["Model"]["procedural_params"]["gain"] = (8 + i) / 10
        nodes.append(clone)
    path = out / "parallel-draft.json"
    path.write_text(json.dumps(draft), encoding="utf-8")
    for workers in (1, 4):
        result = load(c, path, workers)
        report[f"meshes_{workers}"] = result
        cpu = result["cpu"]
        require(cpu["unique_meshes"] == 8 and cpu["mesh_reuses"] == 1, cpu)
        require(cpu["peak_parallel"] == workers, cpu)

    check_effects(c, out, report)
    for name in ("ocean", "particles", "inspection"):
        c.request("demo.select", {"id": name})
        path = out / (name + ".json")
        finalize(c, path)
        c.request("demo.select", {"id": "baseline"})
        report[name] = load(c, path)
        require(c.request("demo.status")["result"]["id"] == name, name)
        c.step(2, 1 / 60)
        capture(c, out / (name + ".png"))
        if name == "inspection":
            c.request("motion.status")

    c.request("demo.select", {"id": "baseline"})
    c.terrain_set_recipe(dict(preset="flat", world_size_xy=[63, 63], min_height=0, max_height=8,
                              heightmap_resolution=64, splatmap_resolution=64, layer_texture_resolution=64),
                         node="/Terrain", create_if_missing=True)
    path = out / "terrain.json"
    finalize(c, path)
    samples = c.terrain_sample([[4, 5], [7, 7]])["result"]["samples"]
    ray = c.physics_raycast([4, 5, 20], [0, 0, -1])["result"]
    require(ray["hit"], ray)
    c.request("demo.select", {"id": "baseline"})
    report["terrain"] = load(c, path)
    require(samples == c.terrain_sample([[4, 5], [7, 7]])["result"]["samples"], samples)
    hit = c.physics_raycast([4, 5, 20], [0, 0, -1])["result"]
    require(hit["hit"] and hit["distance"] == ray["distance"], (ray, hit))
    report["terrain_hit"] = hit


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--exe", type=Path, required=True)
    p.add_argument("--renderer", choices=["dx11", "vulkan"], required=True)
    p.add_argument("--out-dir", type=Path, required=True)
    args = p.parse_args()
    out = args.out_dir.resolve()
    out.mkdir(parents=True, exist_ok=True)
    if args.renderer == "vulkan":
        os.environ["GA_TEST_VK_VALIDATION"] = "1"
    report = {}
    try:
        for mode in ("edit", "restart"):
            extra = ["--shadow", "shadowmap", "--rtao", "off", "--width", "1280", "--height", "720"]
            if mode == "restart":
                extra.extend(["--scene", str(out / "depot.json")])
            session = AuroraSession(args.exe.resolve(), renderer=args.renderer, agent_mode="dev", headless=True,
                                    log_dir=out / mode, extra_args=extra, startup_timeout_s=90)
            with measured_session(session, report, mode) as c:
                if args.renderer == "vulkan":
                    require(c.cvar_describe("r.Vulkan.ValidationLayer")["result"]["value"], "validation disabled")
                if mode == "edit":
                    run(c, out, report)
                else:
                    c.pause()
                    report["restart"] = c.scene_load_wait(c.scene_load_status()["result"]["id"])["result"]
                    require(report["restart"]["committed"], report["restart"])
                    capture(c, out / "restart.png")
                    delta = compare_png(out / "depot-4.png", out / "restart.png")
                    report["restart_diff"] = delta
                    require(delta["mae"] < 0.1, delta)
                errors = c.logs(min_severity="error")["result"]
                report[mode + "_errors"] = errors["count"]
                require(not errors["count"], errors)
            require(session.exit_code == 0, (mode, session.exit_code))
            count = "".join(session.read_output()).count("Validation Error")
            report[mode + "_validation_errors"] = count
            require(count == 0, out / mode)
        for name, extra in (
            ("smoke", ["--smoke"]),
            ("offscreen", ["--scene", str(out / "depot.json"), "--png", str(out / "offscreen.png")]),
        ):
            start = time.perf_counter()
            process = subprocess.run([str(args.exe.resolve()), "--renderer", args.renderer, "--width", "1280",
                                      "--height", "720", "--shadow", "shadowmap", "--rtao", "off", *extra],
                                     cwd=out, capture_output=True, timeout=150)
            report[name + "_ms"] = (time.perf_counter() - start) * 1000
            output = process.stdout + process.stderr
            (out / (name + ".log")).write_bytes(output)
            require(process.returncode == 0 and b"Validation Error" not in output, (name, process.returncode, output[-600:]))
        report["offscreen_diff"] = compare_png(out / "depot-4.png", out / "offscreen.png")
        require(report["offscreen_diff"]["mae"] < 0.1, report["offscreen_diff"])
        report["passed"] = True
    finally:
        (out / "report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")


if __name__ == "__main__":
    main()
