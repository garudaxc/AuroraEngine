"""Replay all RDC files below AURORA_RDC_DIR with qrenderdoc.exe --python.

Run in RenderDoc's embedded Python. This script owns only its private replay
controllers. It leaves the GUI, user captures and running applications alone.
For Vulkan captures, compare SPIR-V bytes to a sibling shader_manifest.json
saved by capture_renderdoc.py. Counts are by module, independent of entry points.
"""
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import traceback

import renderdoc as rd


def _enum(value):
    return getattr(value, "name", None) or str(value).split(".")[-1]


def _check(result, operation):
    if getattr(result, "code", result) != rd.ResultCode.Succeeded:
        raise RuntimeError("{} failed: {}".format(operation, result))


def _actions(controller, report):
    structured = controller.GetStructuredFile()
    markers = report["marker_counts"]
    work = report["marker_work"]

    def visit(nodes, parents):
        for action in nodes:
            report["action_count"] += 1
            report["last_event"] = max(report["last_event"], action.eventId)
            flags = action.flags
            active = parents
            if flags & (rd.ActionFlags.PushMarker | rd.ActionFlags.SetMarker):
                name = str(action.customName or action.GetName(structured))
                markers[name] = markers.get(name, 0) + 1
                work.setdefault(name, {"draws": 0, "dispatches": 0, "first_event": action.eventId})
                active = parents + (name,)
            for field, flag in (("draws", rd.ActionFlags.Drawcall), ("dispatches", rd.ActionFlags.Dispatch)):
                if flags & flag:
                    report[field] += 1
                    for name in set(active):
                        work[name][field] += 1
            if action.children:
                visit(action.children, active)

    visit(controller.GetRootActions(), ())
    report["markers"] = list(markers)
    if not report["draws"] and not report["dispatches"]:
        report["errors"].append("No draws or dispatches in this capture.")
    if not markers:
        report["warnings"].append("No GPU markers found.")
    if report["last_event"]:
        # Force the replay, including the last action, before inspecting resources.
        controller.SetFrameEvent(report["last_event"], True)


def _debug_messages(controller, report):
    messages = list(getattr(controller.GetFrameInfo(), "debugMessages", []))
    messages.extend(controller.GetDebugMessages())
    seen = set()
    for msg in messages:
        severity, description = _enum(msg.severity), str(msg.description)
        key = (msg.eventId, severity, description)
        if key in seen:
            continue
        seen.add(key)
        report["debug_messages"].append(dict(event=msg.eventId, severity=severity,
                                             category=_enum(msg.category), description=description))
        if severity == "High" or msg.severity == rd.MessageSeverity.High:
            report["errors"].append("Event {}: {}".format(msg.eventId, description))
        elif severity == "Medium":
            report["warnings"].append("Event {}: {}".format(msg.eventId, description))


def _shader(controller, resource, entry):
    # Enumerate the capture's shader modules, not just the final pipeline state.
    shader = controller.GetShader(rd.ResourceId.Null(), resource.resourceId, entry)
    item = dict(id=str(resource.resourceId), name=str(resource.name),
                entry=str(entry.name), stage=_enum(entry.stage), debug_files=[])
    if not shader:
        item["reflection"] = False
        return item
    if _enum(shader.encoding) == "SPIRV" and shader.rawBytes:
        item["sha256"] = hashlib.sha256(bytes(shader.rawBytes)).hexdigest()
    info = shader.debugInfo
    item.update(reflection=True, encoding=_enum(shader.encoding), debug_encoding=_enum(info.encoding),
                debuggable=bool(info.debuggable), debug_status=str(info.debugStatus),
                source_debug=getattr(info, "sourceDebugInformation", None),
                source_entry=str(getattr(info, "entrySourceName", "")))
    for source in info.files:
        contents = str(source.contents)
        item["debug_files"].append(dict(filename=str(source.filename),
                                        bytes=len(contents.encode("utf-8")), lines=len(contents.splitlines())))
    return item


def _imgui_shaders():
    # qrenderdoc can run scripts without __file__. In that case run from the repo root.
    script = Path(globals().get("__file__") or "tools/agent/replay_renderdoc.py").resolve()
    source = script.parents[2] / "source/ThirdParty/imgui/vulkan/imgui_impl_vulkan.cpp"
    if not source.is_file():
        return {}
    result = {}
    pattern = r"uint32_t (__glsl_shader_(?:vert|frag)_spv)\[\]\s*=\s*\{(.*?)\};"
    for symbol, body in re.findall(pattern, source.read_text(encoding="utf8"), re.S):
        words = [int(word.strip(), 16) for word in body.split(",") if word.strip()]
        result[hashlib.sha256(struct.pack("<{}I".format(len(words)), *words)).hexdigest()] = symbol
    return result


def _verify_shaders(report, module_ids):
    manifest = Path(report["capture"]).with_name("shader_manifest.json")
    if report["api"] != "Vulkan" or not manifest.is_file():
        return
    files = {}
    for name, digest in json.loads(manifest.read_text(encoding="utf8")).items():
        if name.endswith(".spv"):
            files.setdefault(digest, []).append(name)
    embedded = _imgui_shaders()
    matched, imgui = set(), set()
    for shader in report["shaders"]:
        digest = shader.get("sha256")
        shader["manifest_matches"] = files.get(digest, [])
        shader["imgui_symbol"] = embedded.get(digest)
        if shader["manifest_matches"]:
            matched.add(shader["id"])
        elif shader["imgui_symbol"]:
            imgui.add(shader["id"])
    # Include modules for which RenderDoc could not return any entry or reflection.
    unmatched = sorted(module_ids - matched - imgui)
    report["shader_verification"] = dict(manifest=str(manifest), modules=len(module_ids), matched=len(matched),
                                         imgui=sorted(imgui), unmatched=unmatched, ok=bool(matched and not unmatched))
    if not report["shader_verification"]["ok"]:
        report["warnings"].append("Incomplete SPIR-V verification. Check shader_verification and the capture manifest.")


def _resources(controller, report):
    resources = controller.GetResources()
    names = {str(r.resourceId): str(r.name) for r in resources}
    for texture in controller.GetTextures():
        key = str(texture.resourceId)
        report["textures"].append(dict(id=key, name=names.get(key, ""), width=texture.width,
                                       height=texture.height, depth=texture.depth, mips=texture.mips,
                                       array_size=texture.arraysize, format=str(texture.format.Name())))
    module_ids = set()
    for resource in resources:
        if resource.type != rd.ResourceType.Shader:
            continue
        module_ids.add(str(resource.resourceId))
        try:
            for entry in controller.GetShaderEntryPoints(resource.resourceId):
                report["shaders"].append(_shader(controller, resource, entry))
        except Exception:
            report["warnings"].append("Shader {}: {}".format(resource.resourceId, traceback.format_exc()))
    report["shaders_with_source"] = sum(any(f["bytes"] for f in s["debug_files"]) for s in report["shaders"])
    _verify_shaders(report, module_ids)


def _replay(path, report):
    cap = rd.OpenCaptureFile()
    try:
        report["stage"] = "open_file"
        _check(cap.OpenFile(str(path), "", None), "OpenFile")
        report["api"] = str(cap.DriverName())
        report["stage"] = "open_capture"
        result, controller = cap.OpenCapture(rd.ReplayOptions(), None)
        _check(result, "OpenCapture")
        try:
            report["api"] = _enum(controller.GetAPIProperties().pipelineType)
            report["stage"] = "actions"
            _actions(controller, report)
            report["stage"] = "resources"
            _resources(controller, report)
            report["stage"] = "diagnostics"
            _debug_messages(controller, report)
            if hasattr(controller, "GetFatalErrorStatus"):
                _check(controller.GetFatalErrorStatus(), "Replay")
        finally:
            controller.Shutdown()
    finally:
        cap.Shutdown()


def replay(path):
    output = path.with_suffix(".replay.json")
    report = dict(capture=str(path), renderdoc=str(rd.GetVersionString()), ok=False, stage="opening",
                  api=None, action_count=0, last_event=0, draws=0, dispatches=0, markers=[],
                  marker_counts={}, marker_work={}, textures=[], shaders=[], shaders_with_source=0,
                  debug_messages=[], warnings=[], errors=[], traceback="")
    try:
        output.write_text(json.dumps(report, indent=2), encoding="utf-8")
        _replay(path, report)
        report["stage"] = "complete"
        report["ok"] = not report["errors"]
    except Exception as exc:
        report["errors"].append(str(exc))
        report["traceback"] = traceback.format_exc()
    output.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print("{}: {} ({} draws, {} dispatches)".format(output, "OK" if report["ok"] else "FAILED",
                                                     report["draws"], report["dispatches"]))


def main():
    root = Path(os.environ.get("AURORA_RDC_DIR", ""))
    if not root.is_absolute() or not root.is_dir():
        raise ValueError("AURORA_RDC_DIR must name an existing absolute directory")
    captures = sorted(p for p in root.rglob("*") if p.is_file() and p.suffix.lower() == ".rdc")
    if not captures:
        raise FileNotFoundError("No .rdc files under {}".format(root))
    for path in captures:
        try:
            replay(path)
        except Exception:
            # A read-only output directory should not block other captures.
            print("{}\n{}".format(path, traceback.format_exc()))


main()
