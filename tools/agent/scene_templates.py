"""Compile local, declarative scene templates into one ordinary scene.batch.

No engine connection, expression evaluator, or third-party packages are needed.
Template files contain data only. The engine still validates the final operations.
"""

from __future__ import annotations

import copy
import itertools
import json
import math
import random
from pathlib import Path


_ARRAY_FIELDS = {
    "spawn_template": {"position"},
    "linear_array": {"count", "start", "step"},
    "grid_array": {"columns", "rows", "start", "spacing"},
    "radial_array": {"count", "center", "radius", "start_angle_deg", "sweep_deg", "align"},
    "mirror": {"position", "axis", "plane"},
    "scatter": {"count", "min", "max", "seed", "min_distance", "yaw_range_deg", "scale_range"},
    "path_array": {"count", "points", "align"},
}
_COMMON = {"op", "template", "name", "ref", "parent", "scale", "rotation_euler_deg",
           "parameters", "overrides", "group_name", "group_tags"}
_TRANSFORM = ("position", "rotation_euler_deg", "rotation_quat", "scale")
_MODEL = {"primitive": "primitive_kind", "size": "primitive_size", "segments": "primitive_segments",
          "base_color": "base_color", "metallic": "metallic", "roughness": "roughness", "emissive": "emissive",
          "mesh": "procedural_asset", "mesh_params": "procedural_params",
          "material": "procedural_material", "material_overrides": "procedural_material_overrides",
          "asset": "asset_path", "forced_lod": "forced_lod"}
_NODE = {"name", "children", "active", "tags", "flags", "components", "transform", "pivot",
          "terrain", "collider", "lod_group"} | set(_TRANSFORM) | _MODEL.keys()
_SHORTHANDS = set(_TRANSFORM) | _MODEL.keys() | {"pivot", "terrain", "collider", "lod_group"}
_ZERO = [0, 0, 0]
_BUDGET = 4 * 1024 * 1024
_ENVELOPE_RESERVE = 128
_MAX_DEPTH = 64
_MAX_ROOTS = _BUDGET // len(b'{"op":"create_node","name":"A"}')


def _check_depth(depth: int, label: str = "nesting") -> None:
    if depth > _MAX_DEPTH:
        raise ValueError(f"Maximum {label} depth ({_MAX_DEPTH}) exceeded")


def _object(value, label, allowed=None):
    if not isinstance(value, dict):
        raise ValueError(f"{label} must be an object")
    if allowed is not None and (extra := value.keys() - allowed):
        raise ValueError(f"Unknown {label} fields: {', '.join(sorted(extra))}")
    return value


def _name(value, label):
    if not isinstance(value, str) or not value.strip() or value in (".", "..") or "/" in value or value.startswith("$"):
        raise ValueError(f"{label} must be a non-empty name without '/' or a '$' prefix")
    return value


def _number(value, label):
    if type(value) not in (int, float) or not (-3.4e38 < value < 3.4e38):
        raise ValueError(f"{label} must be a finite number in engine range")
    return value


def _vec(value, label, n=3):
    if not isinstance(value, list) or len(value) != n:
        raise ValueError(f"{label} must be an array of {n} numbers")
    return [_number(v, label) for v in value]


def _count(op, key="count"):
    value = op.get(key)
    if type(value) is not int or value < 1:
        raise ValueError(f"{key} must be a positive integer")
    return value


def _scale(value):
    values = _vec(value if isinstance(value, list) else [value] * 3, "scale")
    if min(values) < 1e-4 or max(values) > 1e5:
        raise ValueError("scale must be in [0.0001, 100000]")
    return values


def _scatter(op, count):
    lo, hi = _vec(op.get("min"), "min"), _vec(op.get("max"), "max")
    distance = _number(op.get("min_distance", 0), "min_distance")
    yaw = _vec(op.get("yaw_range_deg", [0, 0]), "yaw_range_deg", 2)
    scale = _vec(op.get("scale_range", [1, 1]), "scale_range", 2)
    if type(op.get("seed")) is not int:
        raise ValueError("scatter requires an integer seed")
    if distance < 0 or any(a > b for a, b in zip(lo, hi)) or yaw[0] > yaw[1] or not 0 < scale[0] <= scale[1]:
        raise ValueError("Invalid scatter bounds, min_distance or random range")
    rng = random.Random(op["seed"])
    cells = {}
    for i in range(count):
        # Only the 27 neighbouring grid cells can contain a point that's too close.
        for _ in range(128):
            point = [rng.uniform(a, b) for a, b in zip(lo, hi)]
            if distance:
                key = tuple(math.floor(v / distance) for v in point)
                neighbours = itertools.product(*(range(k - 1, k + 2) for k in key))
                if any(math.dist(point, p) < distance for cell in neighbours for p in cells.get(cell, ())):
                    continue
                cells.setdefault(key, []).append(point)
            break
        else:
            raise ValueError(f"scatter placed {i}/{count} items. Increase bounds or reduce min_distance")
        yield point, rng.uniform(*yaw), rng.uniform(*scale), None


def _placements(op):
    """Yield root position, extra Z angle, uniform multiplier and mirror axis."""
    kind = op["op"]
    if type(op.get("align", False)) is not bool:
        raise ValueError("align must be boolean")
    if "count" in op and _count(op) > _MAX_ROOTS:
        raise ValueError("Too many objects to fit in one 4 MiB batch")
    if kind == "spawn_template":
        yield _vec(op["position"], "position") if "position" in op else None, 0, 1, None
    elif kind == "linear_array":
        start, step = _vec(op.get("start", _ZERO), "start"), _vec(op.get("step"), "step")
        for i in range(_count(op)):
            yield [a + i * b for a, b in zip(start, step)], 0, 1, None
    elif kind == "grid_array":
        x, y, z = _vec(op.get("start", _ZERO), "start")
        dx, dy = _vec(op.get("spacing"), "spacing", 2)
        rows, columns = _count(op, "rows"), _count(op, "columns")
        if rows * columns > _MAX_ROOTS:
            raise ValueError("Too many objects to fit in one 4 MiB batch")
        for row in range(rows):
            for col in range(columns):
                yield [x + col * dx, y + row * dy, z], 0, 1, None
    elif kind == "radial_array":
        count = _count(op)
        x, y, z = _vec(op.get("center", _ZERO), "center")
        radius = _number(op.get("radius"), "radius")
        start = _number(op.get("start_angle_deg", 0), "start_angle_deg")
        sweep = _number(op.get("sweep_deg", 360), "sweep_deg")
        if radius <= 0 or sweep == 0:
            raise ValueError("radial_array requires a positive radius and a nonzero sweep")
        for i in range(count):
            angle = start + sweep * (i / count)
            a = math.radians(angle)
            yield [x + radius * math.cos(a), y + radius * math.sin(a), z], angle if op.get("align") else 0, 1, None
    elif kind == "mirror":
        pos = _vec(op.get("position"), "position")
        axis = op.get("axis", "x")
        if axis not in ("x", "y", "z"):
            raise ValueError("mirror axis must be x, y or z")
        axis = "xyz".index(axis)
        plane = _number(op.get("plane", 0), "plane")
        yield pos, 0, 1, None
        reflected = pos.copy()
        reflected[axis] = 2 * plane - pos[axis]
        yield reflected, 0, 1, axis
    elif kind == "scatter":
        yield from _scatter(op, _count(op))
    elif kind == "path_array":
        count = _count(op)
        if not isinstance(op.get("points"), list) or len(op["points"]) < 2:
            raise ValueError("path_array requires at least two points")
        points = [_vec(p, "path point") for p in op["points"]]
        lengths = [math.dist(a, b) for a, b in itertools.pairwise(points)]
        if min(lengths) <= 0:
            raise ValueError("Consecutive path points must be distinct")
        total, segment, base = sum(lengths), 0, 0
        for i in range(count):
            distance = total * (i / max(1, count - 1))
            while segment + 1 < len(lengths) and distance >= base + lengths[segment]:
                base += lengths[segment]
                segment += 1
            a, b = points[segment:segment + 2]
            t = min(1.0, (distance - base) / lengths[segment])
            pos = [x + t * (y - x) for x, y in zip(a, b)]
            yaw = math.degrees(math.atan2(b[1] - a[1], b[0] - a[0])) if op.get("align") else 0
            yield pos, yaw, 1, None


def _substitute(value, parameters, depth=0):
    _check_depth(depth, "parameter substitution")
    if isinstance(value, list):
        return [_substitute(v, parameters, depth + 1) for v in value]
    if isinstance(value, dict):
        if "$param" in value:
            key = value["$param"]
            if len(value) != 1 or not isinstance(key, str) or key not in parameters:
                raise ValueError(f"Invalid or unknown parameter {key!r}")
            return copy.deepcopy(parameters[key])
        return {k: _substitute(v, parameters, depth + 1) for k, v in value.items()}
    return value


def _merge(target, patch, depth=0):
    _check_depth(depth, "override merge")
    for key, value in patch.items():
        if isinstance(value, dict) and isinstance(target.get(key), dict):
            _merge(target[key], value, depth + 1)
        else:
            target[key] = copy.deepcopy(value)


def _normalize(node):
    """Canonicalize node shorthands to create_node transform and component patches."""
    _object(node, "template node", _NODE)
    if type(node.get("active", True)) is not bool:
        raise ValueError("active must be boolean")
    for key in ("tags", "flags"):
        values = node.get(key, [])
        if not isinstance(values, list) or not all(isinstance(v, str) for v in values):
            raise ValueError(f"{key} must be an array of strings")
    if set(node.get("flags", [])) - {"locked", "transient"}:
        raise ValueError("Unknown node flag")
    tx = _object(node.setdefault("transform", {}), "transform", _TRANSFORM)
    for key in _TRANSFORM:
        if key not in node:
            continue
        if key in tx:
            raise ValueError(f"Repeated transform field {key}")
        tx[key] = node.pop(key)
    if "scale" in tx:
        tx["scale"] = _scale(tx["scale"])
    for key in ("position", "rotation_euler_deg", "rotation_quat"):
        if key in tx:
            tx[key] = _vec(tx[key], key, 4 if key == "rotation_quat" else 3)
    if "rotation_quat" in tx and "rotation_euler_deg" in tx:
        raise ValueError("Choose one rotation representation")
    if "rotation_quat" in tx and not 1e-8 <= sum(v*v for v in tx["rotation_quat"]) <= 3.4e38:
        raise ValueError("Invalid rotation_quat")
    comps = _object(node.setdefault("components", {}), "components")
    for key, value in comps.items():
        _object(value, key)
    if node.keys() & _MODEL.keys():
        model = comps.setdefault("Model", {})
        if sum(k in node for k in ("primitive", "mesh", "asset")) > 1:
            raise ValueError("Cannot specify more than one of 'primitive', 'mesh' and 'asset' on the same node")
        for key in ("mesh", "material", "asset"):
            if key in node and (not isinstance(node[key], str) or not node[key].strip()):
                raise ValueError(f"{key} must be a non-empty asset name")
        for key in ("mesh_params", "material_overrides"):
            if key in node and node[key] is not None:
                _object(node[key], key)
        if "asset" in node:
            raw_asset = node["asset"].strip()
            if (not raw_asset.startswith("asset://") and "/" not in raw_asset and "\\" not in raw_asset
                    and not raw_asset.lower().endswith(".json")):
                node["asset"] = f"asset://{raw_asset}"
            else:
                node["asset"] = raw_asset
        if "asset" in node or "mesh" in node or "primitive" in node:
            source = "catalog_asset" if "asset" in node else ("procedural" if "mesh" in node else "primitive")
            if model.setdefault("source", source) != source:
                raise ValueError(f"Model.source conflicts with {source} shorthand")
        if "primitive" in node:
            has_proc_mat = "material" in node or "procedural_material" in model
            has_scalar_override = bool(node.keys() & {"base_color", "metallic", "roughness", "emissive"})
            model.setdefault("override_material", has_scalar_override or not has_proc_mat)
        for key in _MODEL:
            if key in node:
                mapped = _MODEL[key]
                if mapped in model:
                    raise ValueError(f"Repeated model field {mapped}")
                model[mapped] = node.pop(key)
    model = comps.get("Model", {})
    if "forced_lod" in model:
        lod = model["forced_lod"]
        if type(lod) is not int or not -1 <= lod <= 7:
            raise ValueError("forced_lod must be an integer in [-1, 7]")
    if "primitive_kind" in model and model["primitive_kind"] not in ("box", "sphere", "plane", "cylinder", "cone"):
        raise ValueError("Unknown primitive_kind")
    if "primitive_segments" in model and not 3 <= _count(model, "primitive_segments") <= 128:
        raise ValueError("primitive_segments must be in [3,128]")
    for key, n, lo, hi in (("primitive_size", 3, .001, 10000), ("base_color", 4, 0, 1),
                           ("emissive", 3, 0, 3.4e38), ("roughness", 1, .04, 1), ("metallic", 1, 0, 1)):
        if key in model:
            values = _vec(model[key], key, n) if n > 1 else [_number(model[key], key)]
            if min(values) < lo or max(values) > hi:
                raise ValueError(f"{key} must be in [{lo},{hi}]")
    if "terrain" in node:
        raw_terrain = node.pop("terrain")
        if isinstance(raw_terrain, str):
            raw_terrain = {"preset": raw_terrain}
        elif not isinstance(raw_terrain, dict):
            raise ValueError("terrain shorthand must be a preset string or an object")
        terrain_comp = comps.setdefault("Terrain", {})
        for k, v in raw_terrain.items():
            if k in terrain_comp:
                raise ValueError(f"Repeated Terrain field {k}")
            terrain_comp[k] = v
    if "collider" in node:
        raw_collider = node.pop("collider")
        if type(raw_collider) is bool:
            raw_collider = {"enabled": raw_collider, "mode": "auto" if raw_collider else "none"}
        elif isinstance(raw_collider, str):
            raw_collider = {"mode": raw_collider}
        elif not isinstance(raw_collider, dict):
            raise ValueError("collider shorthand must be a boolean, mode string, or an object")
        collider_comp = comps.setdefault("Collider", {})
        for k, v in raw_collider.items():
            if k in collider_comp:
                raise ValueError(f"Repeated Collider field {k}")
            collider_comp[k] = v
    if "lod_group" in node:
        raw_lod = node.pop("lod_group")
        if not isinstance(raw_lod, dict):
            raise ValueError("lod_group shorthand must be an object")
        lod_comp = comps.setdefault("LODGroup", {})
        for k, v in raw_lod.items():
            if k in lod_comp:
                raise ValueError(f"Repeated LODGroup field {k}")
            lod_comp[k] = v
    if "pivot" in node:
        pivot = node.pop("pivot")
        if pivot not in ("center", "bottom", "top"):
            raise ValueError("pivot must be 'center', 'bottom', or 'top'")
        if pivot != "center":
            size = model.get("primitive_size")
            if not size:
                raise ValueError("pivot 'bottom'/'top' requires primitive_size or size")
            node["_pivot_z"] = (size[2] * 0.5) if pivot == "bottom" else -(size[2] * 0.5)


def _finish_node(node):
    """Resolve pivots only after any array placement and scaling."""
    if "_pivot_z" in node:
        tx = node["transform"]
        scale_z = tx["scale"][2] if "scale" in tx else 1.0
        tx.setdefault("position", _ZERO.copy())[2] += node.pop("_pivot_z") * scale_z
    for key in ("transform", "components"):
        if not node[key]:
            del node[key]
    return node


def normalize_create_node(payload):
    """Accept template shorthands on a single native create, preserving native-only requests."""
    if "children" in payload:
        raise ValueError("Use a template to create a hierarchy with children")
    if not payload.keys() & _SHORTHANDS:
        return payload
    node = copy.deepcopy(payload)
    metadata = {key: node.pop(key) for key in ("op", "parent", "ref") if key in node}
    _normalize(node)
    if payload.keys() & _MODEL.keys() and node["components"]["Model"].get("source", "empty") == "empty":
        raise ValueError("Model shorthands require asset, mesh, primitive or an explicit Model.source")
    return {**metadata, **_finish_node(node)}


def _build_tree(template, op):
    defaults = _object(template.get("parameters", {}), "template parameters")
    args = _object(op.get("parameters", {}), "parameters", defaults.keys())
    params = {**defaults, **args}
    root = _substitute(template.get("root"), params)
    overrides = _substitute(_object(op.get("overrides", {}), "overrides"), params)

    def visit(node, path, depth=0):
        _check_depth(depth, "template hierarchy")
        _normalize(node)
        _name(node.get("name"), "node name")
        if path in overrides:
            patch = _object(overrides.pop(path), "override", _NODE - {"children", "name"})
            _normalize(patch)
            for key, other in (("rotation_quat", "rotation_euler_deg"), ("rotation_euler_deg", "rotation_quat")):
                if key in patch["transform"]:
                    node["transform"].pop(other, None)
            _merge(node, patch)
        if not isinstance(node.get("children", []), list):
            raise ValueError("children must be an array")
        names = set()
        for child in node.get("children", []):
            name = _name(_object(child, "child").get("name"), "child name")
            if name in names:
                raise ValueError(f"Ambiguous child name {name!r} under {path}")
            names.add(name)
            visit(child, name if path == "." else f"{path}/{name}", depth + 1)

    visit(root, ".")
    if overrides:
        raise ValueError(f"Unknown override paths: {', '.join(overrides)}")
    return root


def _place(node, op, position, yaw, factor, mirror):
    tx = node["transform"]
    if position is not None:
        tx["position"] = _vec(position, "position")
    if "scale" in op or factor != 1:
        scale = op.get("scale", tx.get("scale", 1))
        tx["scale"] = _scale([factor * s for s in _scale(scale)])
    if "rotation_euler_deg" in op:
        tx.pop("rotation_quat", None)
        tx["rotation_euler_deg"] = _vec(op["rotation_euler_deg"], "rotation_euler_deg")
    if yaw:
        if "rotation_quat" in tx:
            # Aurora serializes [w, x, y, z]. Pre-multiply by the Z rotation.
            w, x, y, z = tx["rotation_quat"]
            a = math.radians(yaw) / 2
            c, s = math.cos(a), math.sin(a)
            tx["rotation_quat"] = [c*w - s*z, c*x - s*y, s*x + c*y, c*z + s*w]
        else:
            tx.setdefault("rotation_euler_deg", _ZERO.copy())[2] += yaw
    if mirror is not None:
        _mirror(node, mirror, root=True)
    if "_pivot_z" in node:
        pivot_z = node.pop("_pivot_z")
        scale_z = tx["scale"][2] if "scale" in tx else 1.0
        tx.setdefault("position", _ZERO.copy())[2] += pivot_z * scale_z


def _mirror(node, axis, root=False, depth=0):
    _check_depth(depth, "mirror hierarchy")
    # Reflect local coordinate frames by S*R*S. Positive scale preserves winding.
    tx = node["transform"]
    if not root and "position" in tx:
        tx["position"][axis] *= -1
    for key in ("rotation_quat", "rotation_euler_deg"):
        if key in tx:
            for i in range(3):
                if i != axis:
                    tx[key][i + (key == "rotation_quat")] *= -1
    light = node["components"].get("Light", {})
    if "direction_to_light" in light:
        light["direction_to_light"] = _vec(light["direction_to_light"], "direction_to_light")
        light["direction_to_light"][axis] *= -1
    for child in node.get("children", []):
        _mirror(child, axis, False, depth + 1)


def _read(path):
    try:
        return json.loads(path.read_text(encoding="utf-8-sig"))
    except (OSError, ValueError) as exc:
        raise ValueError(f"Cannot read scene document {path}: {exc}") from exc


def expand_scene(document: dict | list | str | Path, *, base_dir: str | Path | None = None) -> list[dict]:
    """Resolve templates, preserving order, relative refs and native batch operations.

    Relative template paths resolve against the input file's directory, or base_dir
    for a dictionary supplied by the caller. Errors occur before any submission.
    """
    if isinstance(document, (str, Path)):
        path = Path(document)
        document, base_dir = _read(path), path.parent
    if isinstance(document, list):
        document = {"ops": document}
    kinds = {"materials", "meshes", "prefabs", "motions", "effects"}
    _object(document, "scene document", {"templates", "ops"} | kinds)
    ops = document.get("ops", [])
    definitions = any(document.get(kind) for kind in kinds)
    if not isinstance(ops, list) or (not ops and not definitions):
        raise ValueError("Expected a non-empty ops array")
    templates = {}
    for key, value in _object(document.get("templates", {}), "templates").items():
        _name(key, "template key")
        if isinstance(value, str):
            value = _read(Path(base_dir or ".") / value)
        templates[key] = _object(value, "template", {"name", "parameters", "root"})
        if "root" not in value:
            raise ValueError(f"Missing root in template {key!r}")

    # Never shadow a user ref, including an array ref with an _index suffix.
    reserved = {op["ref"] for op in ops if isinstance(op, dict) and isinstance(op.get("ref"), str)}
    results, refs = [], set()
    size = len(b'{"command":"scene.batch","params":{"ops":[]}}') + _ENVELOPE_RESERVE

    def emit(item):
        nonlocal size
        if "ref" in item:
            ref = _name(item["ref"], "ref")
            if ref in refs:
                raise ValueError(f"Duplicate ref {ref!r}")
            refs.add(ref)
        size += len(json.dumps(item, ensure_ascii=False, separators=(",", ":"), allow_nan=False).encode("utf-8"))
        size += int(bool(results))
        if size > _BUDGET:
            raise ValueError("Expanded batch exceeds 4 MiB. Reduce the number or size of operations")
        results.append(item)

    # Declare assets before their consumers. External definitions resolve next to this document.
    for name, definition in _object(document.get("effects", {}), "effects").items():
        _name(name, "effect name")
        if isinstance(definition, str):
            definition = _read(Path(base_dir or ".") / definition)
        _object(definition, f"effect {name}")
        emit({"op": "define_effect", "name": name, "definition": definition})

    for mat_name, mat_def in _object(document.get("materials", {}), "materials").items():
        _name(mat_name, "material name")
        if isinstance(mat_def, str):
            mat_def = _read(Path(base_dir or ".") / mat_def)
        _object(mat_def, f"material {mat_name}")
        emit({"op": "define_material", "name": mat_name, "material": mat_def})

    for mesh_name, mesh_def in _object(document.get("meshes", {}), "meshes").items():
        _name(mesh_name, "mesh name")
        if isinstance(mesh_def, str):
            mesh_def = _read(Path(base_dir or ".") / mesh_def)
        _object(mesh_def, f"mesh {mesh_name}")
        if "mesh_graph" in mesh_def:
            mesh_graph = _object(mesh_def["mesh_graph"], f"mesh {mesh_name}.mesh_graph")
            mesh_mats = _object(mesh_def.get("materials", {}), f"mesh {mesh_name}.materials")
        else:
            mesh_graph = mesh_def
            mesh_mats = {}
        item = {"op": "define_mesh", "name": mesh_name, "mesh_graph": mesh_graph}
        if mesh_mats:
            item["materials"] = mesh_mats
        emit(item)

    for prefab_name, definition in _object(document.get("prefabs", {}), "prefabs").items():
        _name(prefab_name, "prefab name")
        _object(definition, f"prefab {prefab_name}")
        emit({"op": "define_prefab", "name": prefab_name, "definition": definition})

    for motion_name, definition in _object(document.get("motions", {}), "motions").items():
        _name(motion_name, "motion name")
        _object(definition, f"motion {motion_name}")
        emit({"op": "define_motion", "name": motion_name, "definition": definition})

    def emit_tree(node, parent, ref=None, depth=0):
        _check_depth(depth, "template hierarchy")
        children = node.pop("children", [])
        item = {"op": "create_node", **_finish_node(node)}
        if parent is not None:
            item["parent"] = parent
        if children and ref is None:
            ref = f"__group{len(results)}"
            while ref in reserved or ref in refs:
                ref += "_"
        if ref is not None:
            item["ref"] = ref
        emit(item)
        for child in children:
            emit_tree(child, "$" + ref, None, depth + 1)

    for index, op in enumerate(ops):
        try:
            kind = _object(op, "operation").get("op")
            if not isinstance(kind, str) or not kind:
                raise ValueError("Expected a non-empty string 'op'")
            if kind not in _ARRAY_FIELDS:
                item = normalize_create_node(op) if kind == "create_node" else op
                emit(copy.deepcopy(item) if item is op else item)
                continue
            _object(op, kind, _COMMON | _ARRAY_FIELDS[kind])
            key = _name(op.get("template"), "template")
            if key not in templates:
                raise ValueError(f"Unknown template {key!r}")
            root = _build_tree(templates[key], op)
            name = _name(op.get("name", root["name"]), "name")
            ref = _name(op["ref"], "ref") if "ref" in op else None
            parent = op.get("parent")
            if "group_name" in op:
                group_name = _name(op["group_name"], "group_name")
                group_ref = f"__grp{len(results)}"
                while group_ref in reserved or group_ref in refs:
                    group_ref += "_"
                group_op = {"op": "create_node", "name": group_name, "ref": group_ref}
                if parent is not None:
                    group_op["parent"] = parent
                if "group_tags" in op:
                    tags = op["group_tags"]
                    if not isinstance(tags, list) or not all(isinstance(t, str) for t in tags):
                        raise ValueError("group_tags must be an array of strings")
                    group_op["tags"] = list(tags)
                emit(group_op)
                parent = "$" + group_ref
            elif "group_tags" in op:
                raise ValueError("group_tags requires group_name")
            for i, placement in enumerate(_placements(op)):
                suffix = "" if kind == "spawn_template" else f"_{i}"
                node = copy.deepcopy(root)
                node["name"] = name + suffix
                _place(node, op, *placement)
                emit_tree(node, parent, ref + suffix if ref else None)
        except (ValueError, OverflowError) as exc:
            raise ValueError(f"ops[{index}]: {exc}") from exc
    return results


def export_template(root: dict, name: str | None = None, schemas: dict | None = None) -> dict:
    """Convert scene.tree's full result.root to a standalone template document.

    Pass scene.schema(detail="full")["result"]["components"] to handle sample-
    specific read-only fields. IDs, world-space caches and node locks are local
    to the original scene. Preserve exact local rotations via quaternions.
    """
    def writable(properties, schema, depth=0):
        _check_depth(depth, "schema export")
        output = copy.deepcopy(properties)
        for field in schema.get("fields", []):
            key = field["name"]
            if field.get("read_only"):
                output.pop(key, None)
            elif "struct" in field and key in output:
                output[key] = writable(output[key], field["struct"], depth + 1)
        return output

    def convert(node, depth=0):
        _check_depth(depth, "export hierarchy")
        _object(node, "node")
        if node.get("child_count") or not isinstance(node.get("components"), dict) or "transform" not in node:
            raise ValueError("Export requires a full scene.tree without a depth limit")
        tx = copy.deepcopy(node["transform"])
        if "rotation_quat" in tx:
            tx.pop("rotation_euler_deg", None)
        components = {}
        for kind, props in node["components"].items():
            fields = writable(props, (schemas or {}).get(kind, {}))
            if kind == "Model":
                for field in ("local_bounds", "vertex_count", "triangle_count", "submesh_count",
                              "material_count", "has_skeleton", "lod_count", "active_lod"):
                    fields.pop(field, None)
            elif kind == "Light":
                # Derived from world orientation. Reapplying it would overwrite the local rotation.
                fields.pop("direction_to_light", None)
            elif kind == "Camera" and "fov_deg" in fields:
                fields.pop("focal_length_mm", None)
            elif kind == "ParticleSystem":
                fields.pop("sim_time", None)
            components[kind] = fields
        result = {"name": _name(node.get("name"), "name"), "transform": tx, "components": components,
                  "active": node.get("active", True), "tags": list(node.get("tags", []))}
        raw_flags = node.get("flags", 0)
        if type(raw_flags) is not int or raw_flags < 0:
            raise ValueError("node flags must be a non-negative integer")
        if raw_flags & 2:
            result["flags"] = ["transient"]
        if node.get("children"):
            result["children"] = [convert(child, depth + 1) for child in node["children"]]
        return result

    tree = convert(root)
    label = _name(name, "template name") if name is not None else tree["name"]
    tree["name"] = label
    return {"name": label, "parameters": {}, "root": tree}
