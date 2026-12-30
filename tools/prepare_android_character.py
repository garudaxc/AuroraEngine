"""Stage CharacterSample assets and bake fixed Demo surfaces using the desktop renderer."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import tempfile

from agent.aurora_client import AuroraSession

ROOT = Path(__file__).resolve().parents[1]
SAMPLE = ROOT / "dev/data/sample/character"
STAGE = ROOT / "intermediate/android/character-assets"
LIBRARIES = ("p2_cargo.json", "p2_depot.json")
EXTRA = ("dev/data/texturegen/clouds.json", "dev/data/audio/catalog.json",
         "tools/agent/examples/p4_motion.json", "tools/agent/examples/nordic_terrain.json",
         "tools/agent/examples/nordic_boulder_field.json",
         *("tools/agent/examples/" + name for name in LIBRARIES))


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def content_id(hashes):
    """Stable identity shared by the Android extraction index and Windows Mobile Preview."""
    return hashlib.sha256(json.dumps(hashes, sort_keys=True).encode()).hexdigest()


def baked_asset(name):
    return name.startswith("surfaces-v1/") or (name.startswith("demos/clouds.") and name.endswith(".png"))


def content():
    files = {p.relative_to(SAMPLE): p for p in SAMPLE.rglob("*") if p.is_file()}
    files.update({Path("demos") / Path(name).name: ROOT / name for name in EXTRA})
    return files


def load(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


def cook(exe, backend, staging):
    session = AuroraSession(exe, renderer=backend, headless=True, startup_timeout_s=120,
                            log_dir=STAGE.parent / "character-baker",
                            extra_args=["--demo", "station", "--width", "640", "--height", "360"])
    keys = set()
    demos = staging / "demos"
    with session as client:
        client.pause()
        # DemoSession assembles the actual graphs and adjusts interactive resolutions.
        for scene in ("station", "depot"):
            if scene != "station":
                client.request("demo.select", {"id": scene})
            for library in LIBRARIES:
                for name, material in load(demos / library)["materials"].items():
                    if "surface_graph" not in material:
                        continue
                    for variant in (None, *material.get("variants", {})):
                        args = {"material_name": name}
                        if variant:
                            args["variant"] = variant
                        result = client.texture_bake(staging, **args)["result"]
                        if not result["verified"]:
                            raise RuntimeError(f"Failed to verify {scene} {name} {variant}")
                        keys.add(Path(result["manifest"]).parent.name)

        graph = load(demos / "clouds.json")
        seeds = {p["seed"] for scene in ("station", "particles")
                 for node in load(demos / (scene + ".json"))["nodes"]
                 if (p := node.get("components", {}).get("ParticleSystem"))}
        for seed in sorted(seeds):
            png = demos / f"clouds.{seed}.png"
            result = client.texture_preview(png, graph=graph, width=128, height=128,
                                            channel="r", tileable=False, seed=seed)["result"]
            if result["encoding"] != "linear" or not png.is_file():
                raise RuntimeError(f"Invalid particle mask for seed {seed}")
        errors = client.logs(min_severity="error", limit=10)["result"]
        if errors["count"]:
            raise RuntimeError(errors)
    if session.exit_code or "Validation Error" in "".join(session.read_output()):
        raise RuntimeError("Desktop baker failed, see " + str(session.log_dir))
    print(f"Verified {len(keys)} distinct material sets and {len(seeds)} particle masks.")


def write_json(path, value):
    data = (json.dumps(value, indent=2, sort_keys=True) + "\n").encode("utf-8")
    if not path.is_file() or path.read_bytes() != data:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)


def reuse_bake(files, previous):
    """Reuse only verified outputs whose material and particle inputs still match."""
    sources = {rel.as_posix(): digest(src) for rel, src in files.items()}
    for name in (*LIBRARIES, "station.json", "depot.json", "clouds.json", "particles.json"):
        key = "demos/" + name
        if previous.get(key) != sources[key]:
            return None
    cooked = {k: v for k, v in previous.items() if baked_asset(k)}
    if not any(k.endswith("/manifest.json") for k in cooked) or not any(k.endswith(".png") for k in cooked):
        return None
    if previous.keys() - sources.keys() - cooked.keys():
        return None  # A source disappeared. Republish and retire its old copy.
    for name, expected in cooked.items():
        dest = (STAGE / name).resolve()
        if STAGE.resolve() not in dest.parents or not dest.is_file() or digest(dest) != expected:
            return None
    for rel, source in files.items():
        dest = STAGE / rel
        if not dest.is_file() or digest(dest) != sources[rel.as_posix()]:
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source, dest)
    return {**sources, **cooked}


def publish(hashes, index, apk_index):
    write_json(index, hashes)
    if apk_index:
        actual = {p.relative_to(STAGE).as_posix() for p in STAGE.rglob("*") if p.is_file()}
        if actual != hashes.keys():
            raise ValueError(f"Untracked or missing staged assets in {STAGE}: {sorted(actual ^ hashes.keys())}")
        write_json(apk_index, {"version": content_id(hashes),
                               "files": {key: (STAGE / key).stat().st_size for key in hashes}})


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, default=ROOT / "Binaries/Character-vk-release/CharacterSample.exe")
    parser.add_argument("--renderer", choices=("vulkan", "dx11"), default="vulkan")
    parser.add_argument("--if-needed", action="store_true", help="Reuse verified baked assets, refresh source copies")
    parser.add_argument("--apk-index", type=Path, help="Emit the Android extraction manifest")
    args = parser.parse_args()
    files = content()
    index = STAGE.parent / "character-assets.json"
    previous = load(index) if index.is_file() else {}
    if args.if_needed:
        hashes = reuse_bake(files, previous)
        if hashes is not None:
            publish(hashes, index, args.apk_index)
            print(f"Verified {len(hashes)} staged assets without rebaking.")
            return
    exe = args.exe.resolve()
    if not exe.is_file():
        parser.error(f"Build desktop CharacterSample first or set --exe ({exe})")
    # The selected desktop host must see exactly the same material inputs as the APK.
    for name in (*LIBRARIES, "station.json", "depot.json"):
        rel = Path("demos") / name
        if digest(exe.parent / "assets" / rel) != digest(files[rel]):
            raise ValueError(f"Stale {name} in desktop package. Rebuild CharacterSample.")
    STAGE.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="bake-", dir=STAGE.parent) as tmp:
        temp = Path(tmp)
        for rel, source in files.items():
            (temp / rel).parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source, temp / rel)
        cook(exe, args.renderer, temp)
        hashes = {}
        for source in sorted(temp.rglob("*")):
            if source.is_file():
                rel = source.relative_to(temp)
                hashes[rel.as_posix()] = digest(source)
                dest = STAGE / rel
                dest.parent.mkdir(parents=True, exist_ok=True)
                if not dest.is_file() or digest(dest) != hashes[rel.as_posix()]:
                    shutil.copyfile(source, dest)
        # Only remove obsolete generated files that still match the preceding publication.
        for name in previous.keys() - hashes.keys():
            dest = (STAGE / name).resolve()
            if STAGE.resolve() in dest.parents and dest.is_file() and digest(dest) == previous[name]:
                dest.unlink()
        publish(hashes, index, args.apk_index)
    print(f"Prepared {len(hashes)} files at {STAGE}")


if __name__ == "__main__":
    main()
