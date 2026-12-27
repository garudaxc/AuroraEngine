"""Offline ingest and dependency collection for Aurora audio catalogs."""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[2]


def probe_tool(explicit=None):
    if explicit:
        paths = [Path(explicit)]
    else:
        paths = list((ROOT / "intermediate/windows").glob("*/AudioProbe.exe"))
        paths += list((ROOT / "intermediate/windows/Vulkan").glob("*/AudioProbe.exe"))
        paths += list((ROOT / "Binaries").glob("*/AudioProbe.exe"))
        paths.sort(key=lambda path: path.stat().st_mtime, reverse=True)
    for path in paths:
        if path.is_file():
            return path.resolve()
    raise FileNotFoundError("Build AudioProbe or pass --tool <AudioProbe.exe>")


def probe(tool, *args):
    result = subprocess.run([tool, *args], capture_output=True, check=False)
    if result.returncode:
        raise ValueError(result.stderr.decode("utf-8", "replace").strip() or "AudioProbe failed")
    return json.loads(result.stdout)


def digest(path):
    content = hashlib.sha256()
    with path.open("rb") as src:
        for block in iter(lambda: src.read(1024 * 1024), b""):
            content.update(block)
    return content.hexdigest()


def ingest(src, library, *, key=None, policy="auto", loop=None, replace=False, tool=None):
    source = Path(src).resolve(strict=True)
    key = key or source.stem
    if not key or len(key) > 128 or source.suffix.lower() not in {".wav", ".flac", ".mp3"}:
        raise ValueError("Expected an ID and WAV, FLAC or MP3 input")
    exe = probe_tool(tool)
    base = Path(library).resolve() / "audio"
    (base / "data").mkdir(parents=True, exist_ok=True)
    catalog = base / "catalog.json"
    doc = json.loads(catalog.read_text(encoding="utf-8")) if catalog.exists() else {"schema_version": 1}
    clips, cues = doc.setdefault("clips", {}), doc.setdefault("cues", {})
    if key in doc.get("recipes", {}) or ((key in clips or key in cues) and not replace):
        raise ValueError(f"Audio ID already in use: {key}")
    with tempfile.TemporaryDirectory(dir=base) as tmp:
        candidate = Path(tmp) / ("source" + source.suffix.lower())
        shutil.copyfile(source, candidate)
        info = probe(exe, candidate)
        version = digest(candidate)
        target = base / "data" / (version + candidate.suffix)
        if not target.exists():
            os.replace(candidate, target)
        elif digest(target) != version:
            raise ValueError(f"Content hash mismatch at {target}")
        clip = dict(info, file=target.relative_to(base).as_posix(), load=policy, sha256=version)
        if loop is not None:
            clip["loop_frames"] = list(loop)
        clips[key] = clip
        if key not in cues or cues[key].get("clip") != key:
            cues[key] = {"clip": key, "bus": "SFX"}
        if loop is not None:
            cues[key]["loop"] = True
        # Validate the exact serialized document beside the destination so
        # relative references resolve identically before the atomic swap.
        with tempfile.NamedTemporaryFile(dir=base, suffix=".json", delete=False, mode="w", encoding="utf-8") as f:
            pending = Path(f.name)
            json.dump(doc, f, ensure_ascii=False, allow_nan=False, indent=2)
            f.write("\n")
        try:
            probe(exe, "--catalog", pending)
            os.replace(pending, catalog)
        finally:
            pending.unlink(missing_ok=True)
    return {"id": key, "catalog": str(catalog), "clip": clip}


def dependencies(scene):
    """Collect authored sources and cues from the bound motion definitions only."""
    result = set()

    def visit(node):
        components = node.get("components", {})
        source = components.get("AudioSource", {})
        if source.get("cue"):
            result.add(source["cue"])
        motion = components.get("Motion")
        if motion:
            definition = scene["motions"][motion["asset"]]
            for rule in definition.get("events", []):
                if rule.get("cue"):
                    result.add(rule["cue"])
            if definition.get("drivers"):
                result.add("servo")
            if "quadruped" in definition:
                result.add("footstep")
        for child in node.get("children", []):
            visit(child)

    visit(scene["root"])
    return result


def package_files(library, cues=None):
    """Yield relative paths and sources. Keep encoded files separate so ZIP STORE entries are range-readable."""
    root = (Path(library) / "audio").resolve(strict=True)
    source = json.loads((root / "catalog.json").read_text(encoding="utf-8"))
    if source.get("schema_version") != 1:
        raise ValueError("Unsupported audio catalog version")
    target = dict(schema_version=1, clips={}, recipes={}, cues={})
    copies = {}
    for name in sorted(set(source["cues"] if cues is None else cues)):
        if name not in source["cues"]:
            raise ValueError(f"Missing cue {name}")
        cue = source["cues"][name]
        target["cues"][name] = cue
        for variant in cue.get("variants", [cue]):
            if "recipe" in variant:
                key = variant["recipe"]
                target["recipes"][key] = source["recipes"][key]
                continue
            key = variant["clip"]
            if key in target["clips"]:
                continue
            clip = source["clips"][key].copy()
            path = (root / clip["file"]).resolve(strict=True)
            if not path.is_relative_to(root) or not path.is_file() or path.suffix.lower() not in {".wav", ".mp3", ".flac"}:
                raise ValueError(f"Invalid audio path: {path}")
            fingerprint = digest(path)
            if clip.get("sha256", fingerprint) != fingerprint:
                raise ValueError(f"File changed since import: {key}")
            clip["file"] = "data/" + fingerprint + path.suffix.lower()
            target["clips"][key] = clip
            copies[clip["file"]] = path
    for name, path in sorted(copies.items()):
        yield "audio/" + name, path
    yield "audio/catalog.json", (json.dumps(target, ensure_ascii=False, indent=2) + "\n").encode("utf-8")


def publish(library, output, cues=None, tool=None):
    destination = Path(output).resolve()
    if destination.suffix.lower() == ".zip":
        if destination.exists():
            raise FileExistsError(f"Choose a new archive: {destination}")
        destination.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=destination.parent) as tmp:
            archive = Path(tmp) / "audio.zip"
            with zipfile.ZipFile(archive, "w", compression=zipfile.ZIP_STORED) as bundle:
                for name, source in package_files(library, cues):
                    if isinstance(source, Path):
                        bundle.write(source, name)
                    else:
                        bundle.writestr(name, source)
                files = bundle.namelist()
            probe(probe_tool(tool), "--catalog", archive)
            archive.rename(destination)
        return {"catalog": str(destination), "files": files}
    destination.mkdir(parents=True, exist_ok=True)
    if (destination / "audio").exists():
        raise FileExistsError("Choose a new directory for the published library")
    with tempfile.TemporaryDirectory(dir=destination) as tmp:
        files = []
        for name, source in package_files(library, cues):
            target = Path(tmp) / name
            target.parent.mkdir(parents=True, exist_ok=True)
            if isinstance(source, Path):
                shutil.copyfile(source, target)
            else:
                target.write_bytes(source)
            files.append(name)
        probe(probe_tool(tool), "--catalog", Path(tmp) / "audio/catalog.json")
        (Path(tmp) / "audio").rename(destination / "audio")
    return {"catalog": str(destination / "audio/catalog.json"), "files": files}
