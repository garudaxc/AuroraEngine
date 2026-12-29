"""Build a self-contained Windows package from scene.save (standard library only).

The shipping executable is compiled separately by tools/build_windows.bat Release sceneplayer DX11|Vulkan.
A KTX2 group must be explicitly selected by its texture.bake manifest. The local cache is never scanned.
"""
import argparse
from copy import deepcopy
import json
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[1]


def load(path):
    return json.loads(Path(path).read_text(encoding="utf-8"))


def encode(obj):
    return json.dumps(obj, sort_keys=True, separators=(",", ":"), ensure_ascii=False,
                      allow_nan=False).encode("utf-8")


def within(root, relative):
    path = (root / relative).resolve()
    if not path.is_relative_to(root.resolve()):
        raise ValueError(f"File is outside {root}: {relative}")
    return path


def dependencies(source):
    """Walk prefab, effect and material references, including recipe and catalog inputs."""
    scene = deepcopy(source)
    # The pruned document no longer has the authoring scene's hash or host context.
    scene.pop("scene_recipe", None)
    scene.pop("scene_context", None)
    library = scene.get("procedural_assets", {})
    selected = {k: {} for k in ("materials", "meshes", "prefabs")}
    recipes, inputs = set(), set()

    def material(ref):
        if isinstance(ref, str):
            if ref and ref not in selected["materials"]:
                value = library["materials"][ref]
                selected["materials"][ref] = value
                material(value)
            return
        if isinstance(ref, list):
            for item in ref:
                if isinstance(item, (dict, list)):
                    material(item)
        if not isinstance(ref, dict):
            return
        if isinstance(ref.get("recipe"), str):
            recipes.add(ref["recipe"])
        if isinstance(ref.get("asset"), str):
            inputs.add((ref["asset"], ref.get("slot", 0), ref.get("channel", "base_color")))
        for child in ref.values():
            if isinstance(child, (dict, list)):
                material(child)

    def mesh(name):
        if not name or name in selected["meshes"]:
            return
        value = library["meshes"][name]
        selected["meshes"][name] = value
        for ref in value.get("materials", {}).values():
            material(ref)

    def prefab(name):
        if name in selected["prefabs"]:
            return
        value = library["prefabs"][name]
        selected["prefabs"][name] = value
        for part in value["parts"]:
            if "prefab" in part:
                prefab(part["prefab"])
            else:
                mesh(part["mesh"])
                material(part.get("material"))

    def visit(node):
        components = node.get("components", {})
        if "ParticleEffect" in components:
            name = components["ParticleEffect"].get("effect")
            definition = library.get("effects", {}).get(name)
            if not definition:
                raise ValueError(f"Unknown ParticleEffect.effect {name!r} on {node.get('name', '/')}")
            selected.setdefault("effects", {})[name] = definition
        instance = components.get("PrefabInstance")
        if instance:
            prefab(instance["asset"])
        # A persisted scatter rule may be the only remaining reference to its source mesh.
        rule = components.get("Instance", {}).get("surface_rule") or {}
        mesh(rule.get("asset"))
        model = components.get("Model", {})
        if model:
            if model.get("source") not in ("primitive", "procedural"):
                raise ValueError(f"Static player cannot package model {node['name']} ({model.get('source')})")
            mesh(model.get("procedural_asset"))
            material(model.get("procedural_material"))
            for ref in (model.get("procedural_material_overrides") or {}).values():
                material(ref)
        if components.keys() & {"Terrain", "ParticleSystem", "CharacterController"}:
            raise ValueError(f"Unsupported dynamic component on {node['name']}")
        for key in ("parent_id", "path", "world_position"):
            node.pop(key, None)
        for child in node.get("children", []):
            visit(child)

    # A CharacterSample capture may contain its own built-in player rig. Do
    # not silently discard user content attached to that rig.
    children = scene["root"].get("children", [])
    for node in list(children):
        if node["name"] == "Character" and node.get("locked") and not node.get("children"):
            components = node["components"]
            if set(components) == {"Model", "CharacterController"} and components["Model"].get("external_key") == "main_character":
                children.remove(node)
    visit(scene["root"])
    scene["procedural_assets"] = selected
    return scene, recipes, inputs


def effect_files(scene, vfx_root):
    """Collect only masks referenced by the already pruned effect library."""
    files = {}
    for name, effect in scene["procedural_assets"].get("effects", {}).items():
        for layer in effect["layers"]:
            mask = layer.get("render", {}).get("mask", {})
            if not mask:
                continue
            location = f"{name}.{layer['id']}.render.mask"
            if len(mask.keys() & {"file", "graph", "recipe"}) != 1:
                raise ValueError(f"{location} requires exactly one of file, recipe or graph")
            if "file" in mask:
                if not vfx_root:
                    raise ValueError(f"{location}.file requires --vfx-root")
                relative = mask["file"]
                if (not isinstance(relative, str) or not relative.endswith(".png") or
                        re.search(r'[:\\*?"<>|\x00-\x1f]', relative) or ".." in relative or
                        any(part in ("", ".") for part in relative.split("/"))):
                    raise ValueError(f"{location}.file must be a relative PNG path")
                path = within(vfx_root, relative)
                if not path.is_file():
                    raise FileNotFoundError(f"Missing {location}.file: {relative}")
                files["effects/" + relative] = (path, "inputs")
                continue
            if "recipe" in mask:
                recipe = mask["recipe"]
                if recipe not in ("energy", "clouds", "fire", "lightning"):
                    raise ValueError(f"Unknown {location}.recipe: {recipe}")
                graph = load(ROOT / "dev/data/texturegen" / (recipe + ".json"))
                files[f"effects/{recipe}.json"] = (encode(graph), "recipes")
            else:
                graph = mask["graph"]  # Inline graphs remain in scene.json.
            output = mask.get("node", graph.get("output"))
            if output not in graph["nodes"]:
                raise ValueError(f"Missing {location}.node: {output}")
    for name, (source, category) in sorted(files.items()):
        yield name, source, category


def catalog_files(inputs, library):
    if not inputs:
        return
    if not library:
        raise ValueError("Catalog texture inputs require --library")
    catalog = load(library / "catalog.json")
    entries = {item["id"]: item for item in catalog["assets"]}
    used = {}
    for asset, slot, role in sorted(inputs):
        item = entries[asset]
        src = within(library, item.get("asset_dir") or f"assets/{asset}")
        if asset not in used:
            record = used[asset] = deepcopy(item)
            record["asset_dir"] = f"inputs/{len(used)}"
            for mat in record["materials"]:
                mat["textures"] = {}
        record = used[asset]
        channel = "albedo" if role == "base_color" else role
        path = item["materials"][slot]["textures"][channel]
        file = within(src, path)
        if file.suffix.lower() != ".ktx2" or Path(path).is_absolute() or ".." in Path(path).parts:
            raise ValueError(f"Expected a relative KTX2 texture: {path}")
        record["materials"][slot]["textures"][channel] = path
        yield "library/" + record["asset_dir"] + "/" + Path(path).as_posix(), file
    yield "library/catalog.json", encode({"assets": list(used.values())})


def archive_files(index):
    doc = load(index)
    key = doc["surface"]["key"]
    if not re.fullmatch("[a-f0-9]{16}", key) or doc["surface"]["schema"] != "aurora.surface/1":
        raise ValueError(f"Invalid surface manifest {index}")
    if set(doc["surface"]["outputs"]) != set(doc["files"]):
        raise ValueError(f"Incomplete set {key}")
    directory = f"surfaces/surfaces-v1/{key}/"
    for role, item in doc["files"].items():
        name = item["file"]
        if role not in ("base", "normal", "orm", "emissive") or not re.fullmatch(role + r"-[0-9a-f]{16}\.ktx2", name):
            raise ValueError(f"Invalid filename {name}")
        path = within(index.parent, name)
        if path.stat().st_size != item["bytes"]:
            raise ValueError(f"Incomplete payload {path}")
        yield directory + name, path
    yield directory + "manifest.json", index


def verify(stage, out, expected, width, height):
    # Nothing in this working directory, PATH or data search order supplies
    # development assets, Python, or a shader compiler to the native player.
    import os
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith(("PYTHON", "AURORA_", "GA_"))}
    env["PATH"] = os.pathsep.join((str(Path(os.environ["SystemRoot"]) / "System32"), os.environ["SystemRoot"]))
    if load(stage / "scene-package.json")["backend"] == "vulkan":
        env["GA_TEST_VK_VALIDATION"] = "1"
        env["VK_INSTANCE_LAYERS"] = "VK_LAYER_KHRONOS_validation"
    out.mkdir(parents=True, exist_ok=True)
    report = out / "status.json"
    with tempfile.TemporaryDirectory(dir=out) as empty:
        args = [stage / "ScenePlayer.exe", "--report", report, "--png", out / "scene.png",
                "--width", str(width), "--height", str(height)]
        run = subprocess.run(args, cwd=empty, env=env, timeout=180, stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT, creationflags=subprocess.CREATE_NO_WINDOW)
        log = bytearray(run.stdout)
        for folder in (Path(empty), stage):
            logs = folder / "GaEngine.log"
            if logs.exists():
                log.extend(logs.read_bytes())
                logs.unlink()
        (out / "startup.log").write_bytes(log)
    if run.returncode or b"Validation Error" in log or b"Error :" in log:
        raise RuntimeError(f"Standalone player failed ({run.returncode}). See {out}")
    status = load(report)
    if status["agent_enabled"] or not status["ready"] or status["resources"].get("tool_readback_bytes", 0):
        raise RuntimeError(f"Incomplete or non-shipping result: {report}")
    actual = {key for key, value in status["sets"].items() if value["source"] == "prebaked"}
    if set(expected) != actual:
        raise RuntimeError(f"Selected archive set differs from loaded set: {set(expected) ^ actual}")
    for key, value in status["sets"].items():
        if value["quality"] != "target" or value["visible"] != key or value["error"]:
            raise RuntimeError(f"Unresolved surface: {key}")
        if key in actual and value["dispatches"]:
            raise RuntimeError(f"Unexpected regeneration: {key}")
    return status


def package(scene, output, backend, *, prebaked=(), library=None, width=1440, height=900,
            audio_library=None, audio_cues=(), vfx_root=None):
    backend = backend.lower()
    if backend not in ("dx11", "vulkan"):
        raise ValueError("Expected dx11 or vulkan")
    target = "DX11" if backend == "dx11" else "Vulkan"
    suffix = ".shaderpack" if backend == "dx11" else ".vulkan.shaderpack"
    build = ROOT / "intermediate/windows/ScenePlayer" / target
    doc, recipes, inputs = dependencies(load(scene))
    output = output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    if (output / "player").exists():
        raise FileExistsError(f"Choose a new output directory: {output}")
    with tempfile.TemporaryDirectory(dir=output, prefix=".staging-") as staging:
        root = Path(staging)
        categories = {}

        def add(name, src, group):
            if name in categories:
                return
            path = within(root, name)
            path.parent.mkdir(parents=True, exist_ok=True)
            if isinstance(src, Path):
                shutil.copy2(src, path)
            else:
                path.write_bytes(src)
            categories[name] = group

        add("ScenePlayer.exe", build / "ScenePlayer.exe", "executable")
        add("fbxviewer" + suffix, build / ("fbxviewer" + suffix), "shaders")
        add("texturegen" + suffix, build / "texturegen-assets/Release" / ("texturegen" + suffix), "shaders")
        add("scene.json", encode(doc), "recipes")
        for name, src, category in effect_files(doc, vfx_root):
            add(name, src, category)
        for recipe in sorted(recipes):
            if not re.fullmatch(r"[a-zA-Z0-9_-]+", recipe):
                raise ValueError(f"Invalid recipe name: {recipe}")
            add(f"texturegen/{recipe}.json", encode(load(ROOT / "dev/data/texturegen" / (recipe + ".json"))), "recipes")
        for name, src in catalog_files(inputs, library):
            add(name, src, "inputs")

        if audio_library:
            from agent.audio_library import dependencies as audio_dependencies, package_files
            cues = audio_dependencies(doc) | set(audio_cues)
            for name, src in package_files(audio_library, cues):
                add(name, src, "audio")
        elif audio_cues:
            raise ValueError("Pass --audio-library when selecting dynamic cues")

        groups = set()
        for index in prebaked:
            for name, src in archive_files(Path(index)):
                groups.add(name.split("/")[2])
                add(name, src, "prebaked")
        manifest = dict(schema="aurora.scene-package/1", backend=backend, prebaked=sorted(groups),
                        dependencies={k: sorted(v) for k, v in doc["procedural_assets"].items()},
                        files=sorted(categories))
        add("scene-package.json", encode(manifest), "recipes")
        result = verify(root, output / "verification", groups, width, height)

        stats = {name: dict(bytes=0, deflated_bytes=0) for name in
                 ("executable", "shaders", "recipes", "inputs", "prebaked", "audio")}
        archive = output / f"ScenePlayer-{backend}.zip"
        with zipfile.ZipFile(archive, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as bundle:
            for name, group in sorted(categories.items()):
                if group == "audio":
                    bundle.write(root / name, name, compress_type=zipfile.ZIP_STORED)
                else:
                    bundle.write(root / name, name)
                entry = bundle.getinfo(name)
                stats[group]["bytes"] += entry.file_size
                stats[group]["deflated_bytes"] += entry.compress_size
        summary = dict(backend=backend, categories=stats, files=len(categories),
                       bytes=sum(v["bytes"] for v in stats.values()), zip_bytes=archive.stat().st_size,
                       sets=len(result["sets"]), prebaked=len(groups), resources=result["resources"])
        (output / "size.json").write_text(json.dumps(summary, indent=2), encoding="utf-8")
        # Windows may keep a directory handle to a recently executed image.
        shutil.copytree(root, output / "player")
    return summary


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--scene", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--backend", choices=("dx11", "vulkan"), required=True)
    parser.add_argument("--prebaked", type=Path, action="append", default=[], help="texture.bake manifest, repeatable")
    parser.add_argument("--library", type=Path, help="Mounted asset catalog used as texture input")
    parser.add_argument("--vfx-root", type=Path, help="Source directory for package-relative ParticleEffect PNG masks")
    parser.add_argument("--audio-library", type=Path, help="Root containing audio/catalog.json")
    parser.add_argument("--audio-cue", action="append", default=[], help="Additional runtime cue to include")
    parser.add_argument("--width", type=int, default=1440)
    parser.add_argument("--height", type=int, default=900)
    args = parser.parse_args()
    print(json.dumps(package(args.scene, args.out, args.backend, prebaked=args.prebaked, library=args.library,
                             width=args.width, height=args.height, audio_library=args.audio_library,
                             audio_cues=args.audio_cue, vfx_root=args.vfx_root), indent=2))


if __name__ == "__main__":
    main()
