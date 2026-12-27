"""Freight depot example and reproducible P2 workloads. Uses only the public SDK."""
import json
from pathlib import Path

EXAMPLE = Path(__file__).resolve().parent / "examples" / "p2_cargo.json"
PALETTE = ("138EC4", "E5961E", "C84A35", "287764", "F1E6C9", "444D66", "749DAB", "AE5A31")
WEATHER = ("medium", "light", "heavy")


def yard_placements(count=1000, colors=8, variants=3):
    """Keep the source row identity independent of draw sorting or LOD."""
    rows = []
    for i in range(count):
        y, x = divmod(i, 40)
        color = bytes.fromhex(PALETTE[(x * 5 + y * 3 + x // 4) % colors])
        pos = [3.1 * x + 2.6 * (x // 4), 3.15 * y + 3.6 * (y // 2), 0]
        rows.append(dict(position=pos, color_tint=[*(v / 255 for v in color), 1],
                         placement_id=f"C{i:04d}", variant=WEATHER[(x + 2*y) % variants]))
    return dict(mode="explicit", explicit_instances=rows)


def cargo_document(count=1000, colors=8, variants=3, *, markings=True, resolution=512):
    doc = json.loads(EXAMPLE.read_text(encoding="utf-8"))
    doc["materials"]["enamel"]["surface_graph"]["resolution"] = resolution
    if not markings:
        for part in doc["prefabs"]["cargo_box"]["parts"]:
            part.pop("markings", None)
    spawn = doc["ops"][0]
    spawn.update(name="Yard", position=[10, 5, 0], params={"paint": "#FFFFFF"},
                 instances=yard_placements(count, colors, variants))
    return doc


def camera(client, eye, target):
    client.scene_set("/MainCamera", components={"Camera": {"rig_mode": "free"}})
    client.scene_set("/MainCamera", transform={"position": eye, "look_at": target})


def depot_document(resolution=512):
    """Assemble the depot around the same 1,000 placements used in tests."""
    doc = cargo_document(resolution=resolution)
    props = json.loads(EXAMPLE.with_name("p2_depot.json").read_text(encoding="utf-8"))
    for group in ("meshes", "materials", "prefabs"):
        doc[group].update(props[group])
    rows = doc["ops"][0]["instances"]["explicit_instances"]
    rows[0].update(color_tint=[.96, .62, .09, 1], labels={"id_plate.line": "DEPOT 07"})
    rows[1].update(color_tint=[.048, .49, .73, 1], position=[3.77, 0, 0])
    rows[2].update(color_tint=[.79, .18, .065, 1])
    for row in rows[2:40]:
        row["position"][0] += 2.9
    doc["ops"].extend(props["ops"])
    return doc


def open_first(client):
    return client.scene_batch([
        dict(op="extract_prefab", node="/Yard", index=0, name="First", ref="first"),
        dict(op="set_prefab_params", node="$first", angles={"door": -101}),
    ])


def daylight(client):
    client.scene_set("/Environment", components={"Environment": {
        "infinite_ground_enabled": False,
        "settings": {
            "ground_color": [.065, .078, .11], "horizon_color": [.54, .67, .78],
            "horizon_glow": .06, "zenith_color": [.09, .29, .56],
            "sun_radiance": [1.12, .97, .78], "sun_falloff": 160,
        },
        "fog": {
            "enabled": True, "density": .014, "color": [.64, .74, .83],
            "start_distance": 13, "height_falloff": .035,
        },
    }})
    client.scene_set("/SunLight", components={"Light": {
        "direction_to_light": [-.72, -.43, .52], "intensity": 7.8,
        "color": [1, .86, .68], "shadow_normal_bias": .82, "shadow_bias": .00016,
    }})
    client.scene_set("/PostProcess", components={"PostProcess": {
        "exposure_ev": -.53, "fxaa_enabled": True, "shadow_mode": "shadowmap",
    }})


VIEWS = {
    "hero": ([16.93, -6.65, 3.46], [12, 4.55, 1.97], 37),
    "doors": ([16.35, .25, 2.24], [13.77, 4.69, 1.23], 33),
    "load": ([12, .04, 2.39], [9.9, 4.2, 1.08], 35),
    "anchors": ([17.45, -.18, 1.75], [16.18, 2.62, .55], 31),
    "curb": ([8.4, -.16, 1.02], [6.46, 2.49, .38], 27),
    "terminal": ([20.5, -15.7, 5.4], [12.1, 8.1, 4.17], 32),
    "yard": ([156, -69, 83], [74, 49, 1.4], 49),
}


def view(client, key):
    eye, target, fov = VIEWS[key]
    distance = sum((a - b) ** 2 for a, b in zip(eye, target)) ** .5
    client.scene_set("/SunLight", components={"Light": {
        "shadow_focus_distance": distance if key != "yard" else 0,
        "shadow_bounds_radius": max(5, distance * .89),
    }})
    client.scene_set("/MainCamera", components={"Camera": {"rig_mode": "free", "fov_deg": fov}})
    client.scene_set("/MainCamera", transform={"position": eye, "look_at": target})
    client.render_refresh()
