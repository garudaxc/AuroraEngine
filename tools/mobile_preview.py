"""Publish or verify the Windows CharacterSample Mobile Preview payload.

Uses the Android shader recipe and the same desktop-baked assets as Gradle.
Only --apk needs an existing Android package. Neither command needs an Android SDK.
"""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from zipfile import ZipFile, BadZipFile

import prepare_android_character as bake

ROOT = bake.ROOT
COMPILER = ROOT / "tools/compile_android_vulkan_shaders.ps1"
SHADERS = "fbxviewer.vulkan"
VERSION = 1


def hashes(directory):
    result = {}
    for path in directory.rglob("*"):
        if path.is_symlink():
            raise ValueError(f"Unexpected link in {directory}: {path}")
        if path.is_file():
            result[path.relative_to(directory).as_posix()] = bake.digest(path)
    return result


def shader_source_id():
    files = hashes(ROOT / "dev/data/shader/dx11")
    files[COMPILER.name] = bake.digest(COMPILER)
    return bake.content_id(files)


def check_equal(expected, actual, label):
    if not isinstance(expected, dict) or not isinstance(actual, dict):
        raise ValueError(f"{label}: expected a file map")
    different = sorted(name for name in expected.keys() | actual.keys()
                       if name not in expected or name not in actual or expected[name] != actual[name])
    if different:
        raise ValueError(f"{label}: {len(different)} missing, extra or changed files: "
                         + ", ".join(different[:8]))


def manifest(directory, debug):
    files = hashes(directory)
    files.pop("manifest.json", None)
    assets = {k[len("assets/"):]: v for k, v in files.items() if k.startswith("assets/")}
    shaders = {k[len(SHADERS)+1:]: v for k, v in files.items() if k.startswith(SHADERS + "/")}
    if len(assets) + len(shaders) != len(files):
        raise ValueError(f"Unexpected file outside assets/ or {SHADERS}/ in {directory}")
    if (not {"mobile.cfg", "Xbot.glb"} <= assets.keys() or
            not {"cluster-build-pretransform.cs.spv", "forward-pbr-compact-solid.ps.spv"} <= shaders.keys()):
        raise ValueError(f"Missing CharacterSample mobile resources in {directory}")
    return {"version": VERSION, "profile": "mobile", "shader_debug": debug,
            "asset_id": bake.content_id(assets), "shader_id": bake.content_id(shaders),
            "content_id": bake.content_id(files), "shader_source_id": shader_source_id(),
            "files": files}


def android_runtime_profiles(package):
    """Recognize Gradle's optional ART baseline profile pair outside the engine asset index."""
    headers = {"assets/dexopt/baseline.prof": b"pro\0", "assets/dexopt/baseline.profm": b"prm\0"}
    names = package.namelist()
    if not headers.keys() & set(names):
        return set()
    for name, magic in headers.items():
        if names.count(name) != 1:
            raise ValueError(f"Missing or duplicate ART profile: {name}")
        with package.open(name) as f:
            header = f.read(9)
        if len(header) != 9 or header[:4] != magic or not header[4:7].isdigit() or header[7]:
            raise ValueError(f"Malformed ART profile header: {name}")
    return set(headers)


def compare_apk(data, apk):
    with ZipFile(apk) as package:
        files = {}
        index = "assets/character-index.json"
        if package.namelist().count(index) != 1:
            raise ValueError("Expected one CharacterSample APK asset index")
        profiles = android_runtime_profiles(package)
        for entry in package.infolist():
            name = entry.filename
            if entry.is_dir() or not name.startswith("assets/") or name == index or name in profiles:
                continue
            if name.startswith("assets/" + SHADERS + "/"):
                name = name[len("assets/"):]
            if name in files:
                raise ValueError(f"Duplicate APK resource: {name}")
            files[name] = hashlib.sha256(package.read(entry)).hexdigest()
        check_equal(data["files"], files, "APK vs Mobile Preview")
        installed = json.loads(package.read(index))
        if installed["version"] != data["asset_id"]:
            raise ValueError("Android character-index.json version mismatch")
        sizes = {name[len("assets/"):]: package.getinfo(name).file_size
                 for name in files if name.startswith("assets/")}
        check_equal(sizes, installed["files"], "APK asset index")


def verify(directory, apk=None):
    stored = bake.load(directory / "manifest.json")
    if not isinstance(stored["shader_debug"], bool):
        raise ValueError("Invalid shader_debug flag")
    actual = manifest(directory, stored["shader_debug"])
    check_equal(stored["files"], actual["files"], "Mobile Preview manifest")
    if stored != actual:
        raise ValueError("Stale Mobile Preview metadata or shader sources. Republish the mobile payload.")
    sources = {"assets/" + k.as_posix(): bake.digest(v) for k, v in bake.content().items()}
    published = {k: v for k, v in actual["files"].items() if k.startswith("assets/") and
                 not bake.baked_asset(k[len("assets/"):])}
    check_equal(sources, published, "Stale CharacterSample assets")
    if apk:
        compare_apk(actual, apk)
    print(f"Verified {len(actual['files'])} files in {directory}"
          + (f" against {apk}" if apk else "") + f" (content {actual['content_id']}).")
    return actual


def install(staged, destination):
    # Replace one complete generation. Never merge obsolete stages or delete user files.
    if not destination.exists():
        staged.rename(destination)
        return
    if destination.is_symlink() or destination.resolve() != destination.absolute():
        raise ValueError(f"Refusing redirected publication path: {destination}")
    old = bake.load(destination / "manifest.json")
    if (not isinstance(old, dict) or old.get("profile") != "mobile" or
            old.get("version") != VERSION or not isinstance(old.get("files"), dict)):
        raise ValueError(f"Not a managed Mobile Preview directory: {destination}")
    extra = set(hashes(destination)) - old["files"].keys() - {"manifest.json"}
    if extra:
        raise ValueError(f"Unmanaged files in {destination}: {sorted(extra)[:8]}")
    previous = staged.parent / "previous"
    destination.rename(previous)
    try:
        staged.rename(destination)
    except BaseException:
        previous.rename(destination)
        raise


def publish(directory, debug):
    exe = directory.parent / "CharacterSample.exe"
    if not exe.is_file():
        raise FileNotFoundError(f"Publish the desktop Vulkan CharacterSample first: {exe}")
    work = ROOT / "intermediate/mobile-preview"
    work.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=work) as tmp:
        stage = Path(tmp) / "mobile"
        # Fresh directory also removes deleted manifests/stages on the next publish.
        args = ["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(COMPILER),
                "-OutputAssetsDir", str(stage), "-SkipFbx", "-MobileRender", "-ForceRecompile"]
        if debug:
            args.append("-MobileShaderDebug")
        before = shader_source_id()
        subprocess.run(args, check=True, cwd=ROOT)
        index = Path(tmp) / "character-index.json"
        subprocess.run([sys.executable, "-B", str(ROOT / "tools/prepare_android_character.py"),
                        "--if-needed", "--exe", str(exe), "--apk-index", str(index)], check=True, cwd=ROOT)
        shutil.copytree(bake.STAGE, stage / "assets")
        data = manifest(stage, debug)
        if data["asset_id"] != bake.load(index)["version"] or data["shader_source_id"] != before:
            raise ValueError("Mobile inputs changed during publication. Retry with stable inputs.")
        bake.write_json(stage / "manifest.json", data)
        verify(stage)
        install(stage, directory)
    print(f"Published Mobile Preview in {directory}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    build = commands.add_parser("publish", help="Build the mobile payload beside a published Vulkan executable")
    build.add_argument("--shader-debug", action="store_true", help="Embed optimized SPIR-V source and lines")
    check = commands.add_parser("verify", help="Verify local hashes and optionally compare with a built APK")
    check.add_argument("--apk", type=Path)
    for command in (build, check):
        command.add_argument("--config", type=str.lower, choices=("debug", "release"), default="release")
    args = parser.parse_args()
    directory = ROOT / "Binaries" / ("Character-vk-" + args.config) / "mobile"
    try:
        if args.command == "publish":
            publish(directory, args.shader_debug)
        else:
            verify(directory, args.apk)
    except (OSError, KeyError, TypeError, ValueError, BadZipFile, subprocess.CalledProcessError) as exc:
        parser.exit(1, f"Mobile Preview: {exc}\n")


if __name__ == "__main__":
    main()
