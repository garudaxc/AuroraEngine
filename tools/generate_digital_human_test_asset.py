#!/usr/bin/env python3
"""Generates the built-in static digital human reference asset (pure Python stdlib).

Produces dev/data/sample/digitalhuman/:
  - bust_reference.glb (Skin_Head, Ears, Eye_Inner/Cornea/Wetness L/R, Hair_Cards, Brows_Lashes)
  - skin_*.png, eye_*.png, hair_*.png
  - studio_portrait.hdr (Radiance RGBE studio environment with softboxes & rim strip)
  - digital_human_profile.json

Coordinate system in glTF is right-handed Y-up (+X right, +Y up, +Z forward toward camera).
GaEngine's GltfStaticScene converts Y-up -> Z-up (+X right, -Y forward, +Z up).
"""

import json
import math
import os
import random
import struct
import zlib
from pathlib import Path


def clamp(x, lo=0.0, hi=1.0):
    return lo if x < lo else (hi if x > hi else x)


def lerp(a, b, t):
    return a + (b - a) * t


def smoothstep(e0, e1, x):
    t = clamp((x - e0) / max(e1 - e0, 1e-6))
    return t * t * (3.0 - 2.0 * t)


def v_add(a, b):
    return (a[0] + b[0], a[1] + b[1], a[2] + b[2])


def v_sub(a, b):
    return (a[0] - b[0], a[1] - b[1], a[2] - b[2])


def v_mul(a, s):
    return (a[0] * s, a[1] * s, a[2] * s)


def v_cross(a, b):
    return (
        a[1] * b[2] - a[2] * b[1],
        a[2] * b[0] - a[0] * b[2],
        a[0] * b[1] - a[1] * b[0],
    )


def v_dot(a, b):
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def v_norm(a):
    l = math.sqrt(max(v_dot(a, a), 1e-16))
    return (a[0] / l, a[1] / l, a[2] / l)


def gauss2(x, y, cx, cy, sx, sy):
    dx = (x - cx) / sx
    dy = (y - cy) / sy
    return math.exp(-(dx * dx + dy * dy))


def hash2(ix, iy):
    n = (ix * 374761393 + iy * 668265263) & 0xFFFFFFFF
    n = ((n ^ (n >> 13)) * 1274126177) & 0xFFFFFFFF
    return ((n ^ (n >> 16)) & 0xFFFFFF) / float(0xFFFFFF)


def value_noise(x, y):
    ix = math.floor(x)
    iy = math.floor(y)
    fx = x - ix
    fy = y - iy
    ux = fx * fx * (3.0 - 2.0 * fx)
    uy = fy * fy * (3.0 - 2.0 * fy)
    a = hash2(ix, iy)
    b = hash2(ix + 1, iy)
    c = hash2(ix, iy + 1)
    d = hash2(ix + 1, iy + 1)
    return lerp(lerp(a, b, ux), lerp(c, d, ux), uy)


def fbm(x, y, octaves=4):
    s = 0.0
    amp = 0.5
    freq = 1.0
    for _ in range(octaves):
        s += amp * value_noise(x * freq, y * freq)
        freq *= 2.03
        amp *= 0.5
    return s


# ---------------------------------------------------------------------------
# Minimal PNG writer (RGBA8, standard library zlib + struct)
# ---------------------------------------------------------------------------
def write_png_rgba(path, width, height, rgba_bytes):
    def chunk(tag, data):
        body = tag + data
        return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)

    raw_rows = bytearray()
    stride = width * 4
    for y in range(height):
        raw_rows.append(0)
        raw_rows.extend(rgba_bytes[y * stride:(y + 1) * stride])
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(bytes(raw_rows), 6)) + chunk(b"IEND", b"")
    Path(path).write_bytes(png)


# ---------------------------------------------------------------------------
# Radiance HDR (RGBE) writer
# ---------------------------------------------------------------------------
def float_to_rgbe(r, g, b):
    v = max(r, g, b)
    if v < 1e-32:
        return (0, 0, 0, 0)
    m, e = math.frexp(v)
    scale = m * 256.0 / v
    return (
        min(255, max(0, int(r * scale))),
        min(255, max(0, int(g * scale))),
        min(255, max(0, int(b * scale))),
        min(255, max(0, e + 128)),
    )


def write_hdr_equirect(path, width=256, height=128):
    # Matches Aurora Z-up equirectangular sampling in StudioEnvironment.cpp:
    # u = 0.5 - phi / (2*pi), v = theta / pi (theta=0 is +Z up)
    header = f"#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y {height} +X {width}\n".encode("ascii")
    body = bytearray(width * height * 4)
    # Softbox lights in Aurora Z-up space (+X right, -Y forward, +Z up)
    boxes = [
        # (dir, color, power, angular_sharpness)
        (v_norm((0.58, -0.68, 0.45)), (1.0, 0.90, 0.79), 9.5, 28.0),   # Key softbox
        (v_norm((-0.75, -0.62, 0.22)), (0.72, 0.84, 1.0), 2.4, 12.0),  # Cool fill panel
        (v_norm((-0.55, 0.74, 0.38)), (1.0, 0.88, 0.76), 7.5, 42.0),   # Rim strip left
        (v_norm((0.45, 0.65, 0.60)), (0.78, 0.90, 1.0), 3.2, 26.0),    # Top-right hair kicker
    ]
    idx = 0
    for y in range(height):
        v = (y + 0.5) / height
        theta = v * math.pi
        sin_t = math.sin(theta)
        dz = math.cos(theta)
        for x in range(width):
            u = (x + 0.5) / width
            phi = (0.5 - u) * 2.0 * math.pi
            dx = sin_t * math.cos(phi)
            dy = sin_t * math.sin(phi)
            # Dark neutral studio dome gradient
            t = clamp(0.5 + 0.8 * dz)
            t = t * t * (3.0 - 2.0 * t)
            r = lerp(0.035, 0.14, t)
            g = lerp(0.038, 0.155, t)
            b = lerp(0.046, 0.19, t)
            # Subtle horizon cyclorama bounce
            band = math.exp(-abs(dz) * 5.0) * 0.06
            r += band
            g += band * 1.02
            b += band * 1.08
            for ldir, lcol, lpow, lsharp in boxes:
                dot = max(0.0, dx * ldir[0] + dy * ldir[1] + dz * ldir[2])
                w = math.exp((dot - 1.0) * lsharp) * lpow
                r += lcol[0] * w
                g += lcol[1] * w
                b += lcol[2] * w
            rgbe = float_to_rgbe(r, g, b)
            body[idx:idx + 4] = bytes(rgbe)
            idx += 4
    Path(path).write_bytes(header + bytes(body))


# ---------------------------------------------------------------------------
# Procedural Texture Generators
# ---------------------------------------------------------------------------
def generate_textures(out_dir):
    # 1) Skin maps (512x512, UV matches head cylinder/sphere wrap: u=0.5 is front face, v=0 top / 1 bottom)
    sw = sh = 512
    albedo = bytearray(sw * sh * 4)
    normal = bytearray(sw * sh * 4)
    rough = bytearray(sw * sh * 4)
    thick = bytearray(sw * sh * 4)
    cavity = bytearray(sw * sh * 4)
    ao = bytearray(sw * sh * 4)

    for y in range(sh):
        v = (y + 0.5) / sh  # 0 = top of head, 1 = bottom of neck/bust
        for x in range(sw):
            u = (x + 0.5) / sw  # 0.5 = nose center
            idx = (y * sw + x) * 4

            # Facial color zones (natural warm caucasian/East-Asian portrait palette in sRGB)
            base_r, base_g, base_b = 0.80, 0.64, 0.55
            n1 = fbm(u * 14.0 + 3.1, v * 14.0 + 1.7, 4) - 0.5
            n2 = fbm(u * 42.0, v * 42.0, 3) - 0.5
            # Slight freckle / skin tone variation
            base_r += n1 * 0.045 + n2 * 0.02
            base_g += n1 * 0.036 + n2 * 0.015
            base_b += n1 * 0.030 + n2 * 0.012

            # Rosy cheeks & nose tip
            cheek_l = gauss2(u, v, 0.425, 0.47, 0.048, 0.048)
            cheek_r = gauss2(u, v, 0.575, 0.47, 0.048, 0.048)
            nose_tip = gauss2(u, v, 0.50, 0.485, 0.026, 0.028)
            blush = clamp(cheek_l + cheek_r + nose_tip * 0.8)
            base_r = lerp(base_r, 0.84, blush * 0.35)
            base_g = lerp(base_g, 0.52, blush * 0.30)
            base_b = lerp(base_b, 0.46, blush * 0.25)

            # Forehead slightly warmer yellow-ivory, jaw/chin slightly cooler olive
            forehead = gauss2(u, v, 0.50, 0.30, 0.14, 0.09)
            base_r = lerp(base_r, 0.83, forehead * 0.22)
            base_g = lerp(base_g, 0.69, forehead * 0.22)
            base_b = lerp(base_b, 0.57, forehead * 0.22)

            jaw = smoothstep(0.56, 0.68, v) * gauss2(u, v, 0.50, 0.63, 0.16, 0.12)
            base_r = lerp(base_r, 0.72, jaw * 0.22)
            base_g = lerp(base_g, 0.58, jaw * 0.20)
            base_b = lerp(base_b, 0.52, jaw * 0.15)

            # Upper & lower lips
            lip_u = gauss2(u, v, 0.50, 0.558, 0.038, 0.011)
            lip_l = gauss2(u, v, 0.50, 0.575, 0.035, 0.013)
            lip_mask = clamp((lip_u + lip_l) * 1.15)
            base_r = lerp(base_r, 0.68, lip_mask * 0.78)
            base_g = lerp(base_g, 0.34, lip_mask * 0.78)
            base_b = lerp(base_b, 0.33, lip_mask * 0.78)

            # Soft brow shadow beneath hair-cards
            brow_l = gauss2(u, v, 0.445, 0.382, 0.036, 0.008)
            brow_r = gauss2(u, v, 0.555, 0.382, 0.036, 0.008)
            brow_shadow = clamp((brow_l + brow_r) * 0.8)
            base_r = lerp(base_r, 0.36, brow_shadow * 0.45)
            base_g = lerp(base_g, 0.27, brow_shadow * 0.45)
            base_b = lerp(base_b, 0.22, brow_shadow * 0.45)

            # Dark eye socket recess AO
            eye_l_ao = gauss2(u, v, 0.448, 0.422, 0.034, 0.024)
            eye_r_ao = gauss2(u, v, 0.552, 0.422, 0.034, 0.024)
            neck_ao = smoothstep(0.62, 0.78, v) * 0.32
            nostril_ao = gauss2(u, v, 0.486, 0.506, 0.009, 0.008) + gauss2(u, v, 0.514, 0.506, 0.009, 0.008)
            ao_val = clamp(1.0 - (eye_l_ao * 0.32 + eye_r_ao * 0.32 + neck_ao + nostril_ao * 0.55 + lip_mask * 0.08))

            # Roughness: oilier T-zone (forehead/nose/inner cheeks) & glossy lips
            t_zone = clamp(gauss2(u, v, 0.50, 0.32, 0.075, 0.065) +
                           gauss2(u, v, 0.50, 0.46, 0.032, 0.085) +
                           lip_mask * 1.25)
            r_val = clamp(lerp(0.54, 0.30, t_zone) + n2 * 0.06)

            # Thickness: ears (u near 0.25/0.75 or mapped on ear mesh), nose tip/wings, lips are thin!
            ear_l_th = gauss2(u, v, 0.24, 0.45, 0.065, 0.095)
            ear_r_th = gauss2(u, v, 0.76, 0.45, 0.065, 0.095)
            nose_th = gauss2(u, v, 0.50, 0.485, 0.030, 0.036)
            th_val = clamp(0.18 + ear_l_th * 0.82 + ear_r_th * 0.82 + nose_th * 0.65 + lip_mask * 0.52)

            # Fine cavity & subtle normal variation
            cav_val = clamp(0.88 - 0.16 * (fbm(u * 90.0, v * 90.0, 2) - 0.5) - nostril_ao * 0.35)
            nx = clamp(0.5 + (fbm(u * 70.0 + 0.1, v * 70.0, 2) - fbm(u * 70.0 - 0.1, v * 70.0, 2)) * 0.55)
            ny = clamp(0.5 + (fbm(u * 70.0, v * 70.0 + 0.1, 2) - fbm(u * 70.0, v * 70.0 - 0.1, 2)) * 0.55)

            albedo[idx:idx + 4] = bytes((int(clamp(base_r) * 255), int(clamp(base_g) * 255), int(clamp(base_b) * 255), 255))
            normal[idx:idx + 4] = bytes((int(nx * 255), int(ny * 255), 252, 255))
            rv = int(r_val * 255)
            rough[idx:idx + 4] = bytes((rv, rv, rv, 255))
            tv = int(th_val * 255)
            thick[idx:idx + 4] = bytes((tv, tv, tv, 255))
            cv = int(cav_val * 255)
            cavity[idx:idx + 4] = bytes((cv, cv, cv, 255))
            av = int(ao_val * 255)
            ao[idx:idx + 4] = bytes((av, av, av, 255))

    write_png_rgba(out_dir / "skin_albedo.png", sw, sh, albedo)
    write_png_rgba(out_dir / "skin_normal.png", sw, sh, normal)
    write_png_rgba(out_dir / "skin_roughness.png", sw, sh, rough)
    write_png_rgba(out_dir / "skin_thickness.png", sw, sh, thick)
    write_png_rgba(out_dir / "skin_cavity.png", sw, sh, cavity)
    write_png_rgba(out_dir / "skin_ao.png", sw, sh, ao)

    # 2) Tileable micro-pore detail normal (256x256)
    pw = ph = 256
    pores = []
    rng = random.Random(42)
    for _ in range(1800):
        pores.append((rng.random(), rng.random(), rng.uniform(0.004, 0.009), rng.uniform(0.25, 0.70)))
    height_map = [0.0] * (pw * ph)
    for px, py, pr, ps in pores:
        r_px = int(pr * pw) + 2
        cx = int(px * pw)
        cy = int(py * ph)
        for dy in range(-r_px, r_px + 1):
            yy = (cy + dy) % ph
            for dx in range(-r_px, r_px + 1):
                xx = (cx + dx) % pw
                d = math.sqrt((dx / pw) ** 2 + (dy / ph) ** 2) / pr
                if d < 1.0:
                    height_map[yy * pw + xx] -= (1.0 - d * d) ** 2 * ps * 0.25

    pore_bytes = bytearray(pw * ph * 4)
    for y in range(ph):
        ym = (y - 1) % ph
        yp = (y + 1) % ph
        for x in range(pw):
            xm = (x - 1) % pw
            xp = (x + 1) % pw
            dx = (height_map[y * pw + xp] - height_map[y * pw + xm]) * 2.1
            dy = (height_map[yp * pw + x] - height_map[ym * pw + x]) * 2.1
            n = v_norm((-dx, -dy, 1.0))
            idx = (y * pw + x) * 4
            pore_bytes[idx:idx + 4] = bytes((
                int(clamp(n[0] * 0.5 + 0.5) * 255),
                int(clamp(n[1] * 0.5 + 0.5) * 255),
                int(clamp(n[2] * 0.5 + 0.5) * 255),
                255,
            ))
    write_png_rgba(out_dir / "skin_pore_detail.png", pw, ph, pore_bytes)

    # 3) Eye maps (512x512, iris centered at (0.5, 0.5), radius 0.24)
    ew = eh = 512
    eye_alb = bytearray(ew * eh * 4)
    eye_h = bytearray(ew * eh * 4)
    eye_ao = bytearray(ew * eh * 4)
    iris_r = 0.24
    pupil_r = 0.095
    for y in range(eh):
        v = (y + 0.5) / eh
        for x in range(ew):
            u = (x + 0.5) / ew
            dx = u - 0.5
            dy = v - 0.5
            dist = math.sqrt(dx * dx + dy * dy)
            ang = math.atan2(dy, dx)
            idx = (y * ew + x) * 4

            # Sclera base with warm corner tint and delicate red capillaries
            vein = math.sin(ang * 19.0 + fbm(u * 16.0, v * 16.0, 3) * 6.0)
            vein = smoothstep(0.92, 1.0, vein) * smoothstep(0.28, 0.45, dist)
            sc_r = lerp(0.91, 0.80, vein * 0.5)
            sc_g = lerp(0.89, 0.45, vein * 0.45)
            sc_b = lerp(0.86, 0.43, vein * 0.45)
            corner_pink = smoothstep(0.32, 0.52, dist) * 0.22
            sc_r = lerp(sc_r, 0.85, corner_pink)
            sc_g = lerp(sc_g, 0.62, corner_pink)
            sc_b = lerp(sc_b, 0.58, corner_pink)

            # Iris fibers (hazel-amber inner ring + rich slate-blue/green outer ring)
            f1 = fbm(math.cos(ang) * 9.0 + 2.0, math.sin(ang) * 9.0 + 2.0, 4)
            f2 = 0.5 + 0.5 * math.sin(ang * 48.0 + f1 * 8.0)
            rt = clamp((dist - pupil_r) / max(iris_r - pupil_r, 1e-4))
            hazel = smoothstep(0.45, 0.05, rt)
            ir_r = lerp(0.18 + 0.14 * f2, 0.44 + 0.18 * f1, hazel)
            ir_g = lerp(0.30 + 0.18 * f2, 0.34 + 0.16 * f1, hazel)
            ir_b = lerp(0.42 + 0.18 * f2, 0.20 + 0.10 * f1, hazel)
            # Limbus dark ring
            limb = smoothstep(0.76, 1.0, rt)
            ir_r *= lerp(1.0, 0.22, limb)
            ir_g *= lerp(1.0, 0.25, limb)
            ir_b *= lerp(1.0, 0.32, limb)

            iris_mask = 1.0 - smoothstep(iris_r - 0.012, iris_r + 0.008, dist)
            pupil_mask = 1.0 - smoothstep(pupil_r - 0.010, pupil_r + 0.008, dist)

            r = lerp(sc_r, ir_r, iris_mask)
            g = lerp(sc_g, ir_g, iris_mask)
            b = lerp(sc_b, ir_b, iris_mask)
            r = lerp(r, 0.018, pupil_mask)
            g = lerp(g, 0.018, pupil_mask)
            b = lerp(b, 0.022, pupil_mask)

            # Iris recessed depth map (0 at limbus/sclera, 1 inside pupil/center)
            h_val = clamp((1.0 - rt) * 0.72 + pupil_mask * 0.28) * iris_mask
            # Upper eyelid shadow AO
            lid = smoothstep(0.18, 0.48, v)
            ao_val = clamp(0.48 + 0.52 * lid)

            eye_alb[idx:idx + 4] = bytes((int(clamp(r) * 255), int(clamp(g) * 255), int(clamp(b) * 255), 255))
            hv = int(h_val * 255)
            eye_h[idx:idx + 4] = bytes((hv, hv, hv, 255))
            av = int(ao_val * 255)
            eye_ao[idx:idx + 4] = bytes((av, av, av, 255))

    write_png_rgba(out_dir / "eye_albedo.png", ew, eh, eye_alb)
    write_png_rgba(out_dir / "eye_iris_height.png", ew, eh, eye_h)
    write_png_rgba(out_dir / "eye_eyelid_ao.png", ew, eh, eye_ao)

    # 4) Hair Card maps (512x512, V=0 root -> V=1 tip)
    hw = hh = 512
    hair_alb = bytearray(hw * hh * 4)
    hair_d0 = bytearray(hw * hh * 4)   # R=Alpha, G=RootToTip, B=StrandID, A=AO
    hair_flow = bytearray(hw * hh * 4) # RG=flow direction
    num_strands = 54
    rng = random.Random(101)
    strands = [(rng.uniform(0.03, 0.97), rng.uniform(0.008, 0.021), rng.random(),
                rng.uniform(0.68, 1.0), rng.uniform(-0.025, 0.025)) for _ in range(num_strands)]

    for y in range(hh):
        v = (y + 0.5) / hh  # 0=root, 1=tip
        taper = 1.0 - smoothstep(0.60, 1.0, v)
        root_fade = smoothstep(0.0, 0.06, v)
        for x in range(hw):
            u = (x + 0.5) / hw
            best_a = 0.0
            best_id = 0.5
            best_w = 0.0
            for sx, swid, sid, slen, swave in strands:
                cx = sx + math.sin(v * math.pi * 1.8 + sid * 6.28) * swave
                du = abs(u - cx)
                eff_w = swid * lerp(1.0, 0.35, v)
                if du < eff_w and v < slen:
                    cov = (1.0 - smoothstep(eff_w * 0.25, eff_w, du)) * (1.0 - smoothstep(slen * 0.72, slen, v))
                    if cov > best_a:
                        best_a = cov
                        best_id = sid
                        best_w = (u - cx) / max(eff_w, 1e-4)

            # Fine background strand volume so core alpha-test reads solidly
            fine = 0.5 + 0.5 * math.sin(u * 180.0 + math.sin(v * 9.0) * 2.2)
            base_cov = smoothstep(0.18, 0.72, fine) * smoothstep(0.0, 0.09, u) * smoothstep(1.0, 0.91, u) * taper
            alpha = clamp(max(best_a, base_cov * 0.90) * (0.28 + 0.72 * root_fade))

            # Warm dark chestnut hair palette (sRGB)
            hr = lerp(0.14, 0.29, best_id) * lerp(0.75, 1.15, v)
            hg = lerp(0.09, 0.19, best_id) * lerp(0.75, 1.12, v)
            hb = lerp(0.06, 0.12, best_id) * lerp(0.75, 1.08, v)

            hair_ao = clamp(lerp(0.42, 0.98, v) * lerp(0.78, 1.0, best_a))
            # Flow points mostly along +V (0, 1) with gentle strand wave curvature
            fx = clamp(0.5 + math.cos(v * math.pi * 1.8 + best_id * 6.28) * 0.12 + best_w * 0.04)
            fy = clamp(0.95)

            idx = (y * hw + x) * 4
            hair_alb[idx:idx + 4] = bytes((int(clamp(hr) * 255), int(clamp(hg) * 255), int(clamp(hb) * 255), 255))
            hair_d0[idx:idx + 4] = bytes((int(alpha * 255), int(v * 255), int(best_id * 255), int(hair_ao * 255)))
            hair_flow[idx:idx + 4] = bytes((int(fx * 255), int(fy * 255), 255, 255))

    write_png_rgba(out_dir / "hair_albedo.png", hw, hh, hair_alb)
    write_png_rgba(out_dir / "hair_data0.png", hw, hh, hair_d0)
    write_png_rgba(out_dir / "hair_flow.png", hw, hh, hair_flow)


# ---------------------------------------------------------------------------
# Procedural Bust Geometry Builders (glTF Y-up: +X right, +Y up, +Z front)
# ---------------------------------------------------------------------------
def build_mesh_data(positions, uvs, indices):
    n_verts = len(positions)
    normals = [(0.0, 0.0, 0.0)] * n_verts
    for i in range(0, len(indices), 3):
        i0, i1, i2 = indices[i], indices[i + 1], indices[i + 2]
        e1 = v_sub(positions[i1], positions[i0])
        e2 = v_sub(positions[i2], positions[i0])
        fn = v_cross(e1, e2)
        normals[i0] = v_add(normals[i0], fn)
        normals[i1] = v_add(normals[i1], fn)
        normals[i2] = v_add(normals[i2], fn)
    normals = [v_norm(n) if v_dot(n, n) > 1e-16 else (0.0, 1.0, 0.0) for n in normals]
    return positions, normals, uvs, indices


def build_head_and_bust():
    # High-resolution sculpted head/face/neck/shoulders bust using spherical parameterization
    # u in [0,1] wraps around Y axis (u=0.5 faces +Z forward), v in [0,1] goes top -> bottom bust base.
    seg_u = 84
    seg_v = 68
    positions = []
    uvs = []
    indices = []

    for iv in range(seg_v + 1):
        v = iv / seg_v  # 0 = crown, ~0.44 = eye level, ~0.62 = chin, ~0.78 = neck, 1.0 = bust base
        for iu in range(seg_u + 1):
            u = iu / seg_u
            # Azimuth: u=0.5 => theta=0 (+Z forward), u=0.25 => -X (left ear), u=0.75 => +X (right ear)
            theta = (u - 0.5) * 2.0 * math.pi
            sin_t = math.sin(theta)
            cos_t = math.cos(theta)
            front = max(0.0, cos_t)

            if v < 0.65:
                # Cranium + face profile
                tv = v / 0.65
                phi = tv * math.pi * 0.88  # Stop slightly above pole so head merges smoothly into neck
                sin_p = math.sin(phi)
                cos_p = math.cos(phi)

                # Base ellipsoid head proportions (in meters)
                rx = 0.078
                rz = 0.092
                ry = 0.114

                # Taper jaw and chin smoothly into neck radius
                jaw_t = smoothstep(0.55, 0.98, tv)
                rx *= lerp(1.0, 0.64, jaw_t)
                rz *= lerp(1.0, 0.72, jaw_t)

                # Slightly wider parietal cranium & flatter forehead
                cranium_w = math.sin(smoothstep(0.0, 0.52, tv) * math.pi)
                rx += 0.008 * cranium_w * (1.0 - front * 0.45)

                x = sin_p * sin_t * rx
                y = cos_p * ry + 0.025
                z = sin_p * cos_t * rz

                # Facial landmarks in (u, v) space:
                # Brow ridge
                brow = gauss2(u, v, 0.50, 0.34, 0.090, 0.022)
                z += brow * 0.0085 * front
                # Eye socket recesses (deepened so layered eyeballs sit cleanly in front of skin!)
                sock_l = gauss2(u, v, 0.435, 0.388, 0.036, 0.026)
                sock_r = gauss2(u, v, 0.565, 0.388, 0.036, 0.026)
                z -= (sock_l + sock_r) * 0.022 * front
                # Cheekbones (zygomatic arch)
                chk_l = gauss2(u, v, 0.405, 0.460, 0.044, 0.036)
                chk_r = gauss2(u, v, 0.595, 0.460, 0.044, 0.036)
                x += (chk_r - chk_l) * 0.0065
                z += (chk_l + chk_r) * 0.0080 * front
                # Nose bridge + tip + wings (nostrils)
                nose_bridge = gauss2(u, v, 0.50, 0.415, 0.013, 0.042)
                nose_tip = gauss2(u, v, 0.50, 0.472, 0.016, 0.020)
                wing_l = gauss2(u, v, 0.478, 0.484, 0.010, 0.010)
                wing_r = gauss2(u, v, 0.522, 0.484, 0.010, 0.010)
                z += (nose_bridge * 0.014 + nose_tip * 0.025 + (wing_l + wing_r) * 0.009) * front
                x += (wing_r - wing_l) * 0.0055
                # Lips (upper + lower + mouth crease)
                lip_u = gauss2(u, v, 0.50, 0.538, 0.038, 0.010)
                lip_l = gauss2(u, v, 0.50, 0.558, 0.035, 0.011)
                lip_crease = gauss2(u, v, 0.50, 0.548, 0.036, 0.0035)
                z += ((lip_u + lip_l) * 0.010 - lip_crease * 0.006) * front
                # Chin projection
                chin = gauss2(u, v, 0.50, 0.605, 0.036, 0.026)
                z += chin * 0.010 * front
                # Smoothly blend jaw bottom into neck cylinder (no hard step)
                if tv > 0.78:
                    nt = smoothstep(0.78, 1.0, tv)
                    x = lerp(x, sin_t * 0.049, nt)
                    z = lerp(z, cos_t * 0.052 - 0.010, nt)
                    y = lerp(y, -0.082, nt * 0.85)
            else:
                # Neck & upper shoulder bust base
                tn = (v - 0.65) / 0.35
                y = lerp(-0.082, -0.22, tn)
                flare = smoothstep(0.35, 1.0, tn)
                rx = lerp(0.049, 0.145, flare)
                rz = lerp(0.052, 0.095, flare)
                x = sin_t * rx
                z = cos_t * rz - 0.010

            positions.append((x, y, z))
            uvs.append((u, v))

    stride = seg_u + 1
    for iv in range(seg_v):
        for iu in range(seg_u):
            a = iv * stride + iu
            b = a + 1
            c = a + stride
            d = c + 1
            indices.extend([a, c, b, b, c, d])

    return build_mesh_data(positions, uvs, indices)


def build_ear(side=1.0):
    # Thin sculpted outer ear shell (great for SSS rim light backlighting!)
    seg_u = 16
    seg_v = 20
    positions = []
    uvs = []
    indices = []
    u_center = 0.76 if side > 0 else 0.24
    for iv in range(seg_v + 1):
        v = iv / seg_v  # 0=top helix, 1=earlobe
        ev = (v - 0.5) * 2.0
        for iu in range(seg_u + 1):
            u = iu / seg_u  # 0=root attached to skull, 1=outer rim
            cup = math.sin(u * math.pi)
            width = 0.026 * math.sqrt(max(0.05, 1.0 - ev * ev * 0.85))
            height = 0.032
            x = side * (0.075 + u * 0.019 * (1.0 - 0.22 * ev * ev) + 0.002 * cup)
            y = 0.018 - ev * height
            z = -0.008 - u * width * 0.85 - 0.004 * math.cos(ev * 2.0)
            # Small thickness back-offset on rim
            positions.append((x, y, z))
            uvs.append((u_center + (u - 0.5) * 0.06, 0.39 + v * 0.12))
    stride = seg_u + 1
    for iv in range(seg_v):
        for iu in range(seg_u):
            a = iv * stride + iu
            b = a + 1
            c = a + stride
            d = c + 1
            if side > 0:
                indices.extend([a, b, c, b, d, c])
            else:
                indices.extend([a, c, b, b, c, d])
    return build_mesh_data(positions, uvs, indices)


def build_eye_sphere(center, radius, is_cornea=False):
    seg_u = 28
    seg_v = 20
    positions = []
    uvs = []
    indices = []
    for iv in range(seg_v + 1):
        v = iv / seg_v
        phi = (v - 0.5) * math.pi  # -pi/2 .. +pi/2
        for iu in range(seg_u + 1):
            u = iu / seg_u
            theta = (u - 0.5) * math.pi  # -pi/2 .. +pi/2 (front hemisphere facing +Z)
            nx = math.cos(phi) * math.sin(theta)
            ny = math.sin(phi)
            nz = math.cos(phi) * math.cos(theta)
            r = radius
            if is_cornea:
                # Subtle extra dome bulge over iris center
                bulge = math.exp(-(nx * nx + ny * ny) * 10.0) * 0.0018
                r = radius + 0.0005 + bulge
            positions.append((center[0] + nx * r, center[1] + ny * r, center[2] + nz * r))
            # Planar front UV projection matching eye_albedo.png (center=0.5, 0.5)
            uvs.append((0.5 + nx * 0.5, 0.5 - ny * 0.5))
    stride = seg_u + 1
    for iv in range(seg_v):
        for iu in range(seg_u):
            a = iv * stride + iu
            b = a + 1
            c = a + stride
            d = c + 1
            indices.extend([a, b, c, b, d, c])
    return build_mesh_data(positions, uvs, indices)


def build_eye_wetness(center, radius):
    seg_u = 18
    seg_v = 4
    positions = []
    uvs = []
    indices = []
    for iv in range(seg_v + 1):
        v = iv / seg_v
        for iu in range(seg_u + 1):
            u = iu / seg_u
            ang = (u - 0.5) * 1.35
            y_off = -radius * 0.42 + (v - 0.5) * 0.0024 + (ang * ang) * 0.0045
            x_off = math.sin(ang) * radius * 0.96
            z_off = math.cos(ang) * (radius + 0.0014)
            positions.append((center[0] + x_off, center[1] + y_off, center[2] + z_off))
            uvs.append((u, v))
    stride = seg_u + 1
    for iv in range(seg_v):
        for iu in range(seg_u):
            a = iv * stride + iu
            b = a + 1
            c = a + stride
            d = c + 1
            indices.extend([a, b, c, b, d, c])
    return build_mesh_data(positions, uvs, indices)


def build_hair_cards():
    # Layered curved ribbons draped over scalp, temples, bangs, and back nape.
    positions = []
    uvs = []
    indices = []
    rng = random.Random(77)

    def add_card(azimuth_deg, v_start, v_len, card_width, lift, twist_deg, flare_out):
        seg_v = 10
        seg_u = 3
        base = len(positions)
        az = math.radians(azimuth_deg)
        twist = math.radians(twist_deg)
        for iv in range(seg_v + 1):
            t = iv / seg_v  # 0=root, 1=tip
            cur_v = v_start + t * v_len
            phi = clamp(cur_v, 0.03, 0.98) * math.pi * 0.72
            cur_az = az + twist * (t * t)
            # Crown to shoulders curved radius
            rx = 0.088 + lift + flare_out * (t ** 1.6)
            rz = 0.104 + lift + flare_out * (t ** 1.6)
            ry = 0.120 + lift * 0.8
            cx = math.sin(phi) * math.sin(cur_az) * rx
            cy = math.cos(phi) * ry + 0.025 - (t ** 2.2) * 0.045
            cz = math.sin(phi) * math.cos(cur_az) * rz
            # Outward radial normal & card width tangent along azimuth
            out_dir = v_norm((math.sin(cur_az), 0.18 * (1.0 - t), math.cos(cur_az)))
            side_dir = v_norm((math.cos(cur_az), 0.0, -math.sin(cur_az)))
            hw = card_width * 0.5 * lerp(1.0, 0.78, t)
            for iu in range(seg_u + 1):
                su = iu / seg_u
                offset = (su - 0.5) * 2.0 * hw
                # Slight arched cross-section so cards look volumetric
                arch = (1.0 - abs(su - 0.5) * 2.0) * 0.004
                p = v_add(v_add((cx, cy, cz), v_mul(side_dir, offset)), v_mul(out_dir, arch))
                positions.append(p)
                uvs.append((su, t))
        stride = seg_u + 1
        for iv in range(seg_v):
            for iu in range(seg_u):
                a = base + iv * stride + iu
                b = a + 1
                c = a + stride
                d = c + 1
                indices.extend([a, c, b, b, c, d])

    # Layer 1: Inner crown volume (clear face & ear opening)
    for deg in range(-180, 180, 15):
        if -58 < deg < 58:
            # Wispy forehead bangs
            add_card(deg * 0.85, 0.03, 0.24, 0.032, 0.004, rng.uniform(-14, 14), 0.006)
        else:
            add_card(deg, 0.05, 0.78 + rng.uniform(-0.08, 0.12), 0.044, 0.003, rng.uniform(-8, 8), 0.012)

    # Layer 2: Outer layered strands for silhouette & dual-specular highlights
    for deg in range(-175, 180, 14):
        if -52 < deg < 52:
            add_card(deg, 0.02, 0.20 + rng.uniform(-0.02, 0.04), 0.026, 0.009, rng.uniform(-18, 18), 0.011)
        else:
            add_card(deg + rng.uniform(-4, 4), 0.07 + rng.uniform(0, 0.07),
                     0.74 + rng.uniform(-0.06, 0.14), 0.036, 0.010 + rng.uniform(0, 0.006),
                     rng.uniform(-12, 12), 0.024 + rng.uniform(0, 0.010))

    # Layer 3: Soft temple framing wisps behind ears
    for side in (-1.0, 1.0):
        for k in range(2):
            add_card(side * (66 + k * 10), 0.10 + k * 0.04, 0.56 + k * 0.05,
                     0.025, 0.011 + k * 0.003, -side * 10, 0.016)

    return build_mesh_data(positions, uvs, indices)


def build_brows_lashes():
    positions = []
    uvs = []
    indices = []

    def add_strip(pts_top, pts_bot):
        base = len(positions)
        n = len(pts_top)
        for i in range(n):
            u = i / max(n - 1, 1)
            positions.append(pts_top[i])
            uvs.append((u, 0.1))
            positions.append(pts_bot[i])
            uvs.append((u, 0.85))
        for i in range(n - 1):
            a = base + i * 2
            b = a + 1
            c = a + 2
            d = a + 3
            indices.extend([a, b, c, b, d, c])

    for side in (-1.0, 1.0):
        # Eyebrow arch card
        top, bot = [], []
        for i in range(8):
            t = i / 7.0
            x = side * lerp(0.014, 0.052, t)
            y = 0.065 + math.sin(t * math.pi * 0.88) * 0.009 - t * 0.003
            z = 0.088 - (t * t) * 0.024
            top.append((x, y + 0.0045, z + 0.002))
            bot.append((x, y - 0.0030, z + 0.001))
        add_strip(top, bot)

        # Upper eyelash fringe card
        ltop, lbot = [], []
        for i in range(8):
            t = i / 7.0
            x = side * lerp(0.019, 0.043, t)
            y = 0.052 + math.sin(t * math.pi) * 0.004
            z = 0.091 - abs(t - 0.5) * 0.010
            ltop.append((x, y + 0.001, z + 0.004))
            lbot.append((x, y - 0.001, z - 0.002))
        add_strip(ltop, lbot)

    return build_mesh_data(positions, uvs, indices)


# ---------------------------------------------------------------------------
# Minimal glTF 2.0 binary (.glb) packer
# ---------------------------------------------------------------------------
def write_glb(path, parts):
    # parts: list of (name, material_name, positions, normals, uvs, indices, alpha_mode, double_sided)
    bin_buf = bytearray()
    buffer_views = []
    accessors = []
    meshes = []
    nodes = []
    materials = []

    def pad4():
        while len(bin_buf) % 4 != 0:
            bin_buf.append(0)

    def add_accessor(raw_bytes, comp_type, acc_type, count, target, mins=None, maxs=None):
        pad4()
        offset = len(bin_buf)
        bin_buf.extend(raw_bytes)
        bv_idx = len(buffer_views)
        buffer_views.append({
            "buffer": 0,
            "byteOffset": offset,
            "byteLength": len(raw_bytes),
            "target": target,
        })
        acc = {
            "bufferView": bv_idx,
            "componentType": comp_type,
            "count": count,
            "type": acc_type,
        }
        if mins is not None:
            acc["min"] = mins
        if maxs is not None:
            acc["max"] = maxs
        idx = len(accessors)
        accessors.append(acc)
        return idx

    for part_idx, (name, mat_name, positions, normals, uvs, indices, alpha_mode, double_sided) in enumerate(parts):
        pos_raw = struct.pack(f"<{len(positions) * 3}f", *[c for p in positions for c in p])
        nrm_raw = struct.pack(f"<{len(normals) * 3}f", *[c for n in normals for c in n])
        uv_raw = struct.pack(f"<{len(uvs) * 2}f", *[c for uv in uvs for c in uv])
        idx_raw = struct.pack(f"<{len(indices)}I", *indices)

        xs = [p[0] for p in positions]
        ys = [p[1] for p in positions]
        zs = [p[2] for p in positions]

        acc_pos = add_accessor(pos_raw, 5126, "VEC3", len(positions), 34962,
                               [min(xs), min(ys), min(zs)], [max(xs), max(ys), max(zs)])
        acc_nrm = add_accessor(nrm_raw, 5126, "VEC3", len(normals), 34962)
        acc_uv = add_accessor(uv_raw, 5126, "VEC2", len(uvs), 34962)
        acc_idx = add_accessor(idx_raw, 5125, "SCALAR", len(indices), 34963)

        mat_idx = len(materials)
        mat = {
            "name": mat_name,
            "pbrMetallicRoughness": {"baseColorFactor": [1, 1, 1, 1], "metallicFactor": 0.0, "roughnessFactor": 0.5},
            "doubleSided": double_sided,
        }
        if alpha_mode != "OPAQUE":
            mat["alphaMode"] = alpha_mode
        materials.append(mat)

        mesh_idx = len(meshes)
        meshes.append({
            "name": name,
            "primitives": [{
                "attributes": {"POSITION": acc_pos, "NORMAL": acc_nrm, "TEXCOORD_0": acc_uv},
                "indices": acc_idx,
                "material": mat_idx,
            }],
        })
        nodes.append({"name": name, "mesh": mesh_idx})

    pad4()
    gltf = {
        "asset": {"version": "2.0", "generator": "GaEngine generate_digital_human_test_asset.py"},
        "scene": 0,
        "scenes": [{"nodes": list(range(len(nodes)))}],
        "nodes": nodes,
        "meshes": meshes,
        "materials": materials,
        "accessors": accessors,
        "bufferViews": buffer_views,
        "buffers": [{"byteLength": len(bin_buf)}],
    }

    json_bytes = json.dumps(gltf, separators=(",", ":")).encode("utf-8")
    while len(json_bytes) % 4 != 0:
        json_bytes += b" "

    total_len = 12 + 8 + len(json_bytes) + 8 + len(bin_buf)
    out = bytearray()
    out.extend(struct.pack("<III", 0x46546C67, 2, total_len))
    out.extend(struct.pack("<II", len(json_bytes), 0x4E4F534A))
    out.extend(json_bytes)
    out.extend(struct.pack("<II", len(bin_buf), 0x004E4942))
    out.extend(bin_buf)
    Path(path).write_bytes(bytes(out))


def main():
    repo_root = Path(__file__).resolve().parent.parent
    out_dir = repo_root / "dev" / "data" / "sample" / "digitalhuman"
    out_dir.mkdir(parents=True, exist_ok=True)

    print(f"Generating procedural digital human test assets in {out_dir} ...")
    generate_textures(out_dir)
    write_hdr_equirect(out_dir / "studio_portrait.hdr", 256, 128)

    eye_l_pos = (-0.031, 0.042, 0.075)
    eye_r_pos = (0.031, 0.042, 0.075)
    eye_radius = 0.0138

    head = build_head_and_bust()
    ear_l = build_ear(-1.0)
    ear_r = build_ear(1.0)
    eye_in_l = build_eye_sphere(eye_l_pos, eye_radius, is_cornea=False)
    eye_in_r = build_eye_sphere(eye_r_pos, eye_radius, is_cornea=False)
    cornea_l = build_eye_sphere(eye_l_pos, eye_radius, is_cornea=True)
    cornea_r = build_eye_sphere(eye_r_pos, eye_radius, is_cornea=True)
    wet_l = build_eye_wetness(eye_l_pos, eye_radius)
    wet_r = build_eye_wetness(eye_r_pos, eye_radius)
    hair = build_hair_cards()
    brows = build_brows_lashes()

    parts = [
        ("Skin_Head", "Mat_Skin", *head, "OPAQUE", False),
        ("Skin_Ear_L", "Mat_Skin", *ear_l, "OPAQUE", True),
        ("Skin_Ear_R", "Mat_Skin", *ear_r, "OPAQUE", True),
        ("Eye_Inner_L", "Mat_EyeInner", *eye_in_l, "OPAQUE", False),
        ("Eye_Inner_R", "Mat_EyeInner", *eye_in_r, "OPAQUE", False),
        ("Eye_Cornea_L", "Mat_EyeCornea", *cornea_l, "BLEND", False),
        ("Eye_Cornea_R", "Mat_EyeCornea", *cornea_r, "BLEND", False),
        ("Eye_Wetness_L", "Mat_EyeWetness", *wet_l, "BLEND", True),
        ("Eye_Wetness_R", "Mat_EyeWetness", *wet_r, "BLEND", True),
        ("Hair_Cards", "Mat_Hair", *hair, "MASK", True),
        ("Brows_Lashes", "Mat_Lashes", *brows, "BLEND", True),
    ]
    write_glb(out_dir / "bust_reference.glb", parts)

    profile = {
        "version": 1,
        "name": "GaEngine Reference Digital Human Bust",
        "model": "bust_reference.glb",
        "environmentHdr": "studio_portrait.hdr",
        "materials": {
            "Mat_Skin": {
                "role": "skin",
                "baseColor": "skin_albedo.png",
                "normal": "skin_normal.png",
                "roughness": "skin_roughness.png",
                "ao": "skin_ao.png",
                "detailNormal": "skin_pore_detail.png",
                "thickness": "skin_thickness.png",
                "cavity": "skin_cavity.png",
                "params": {
                    "sssStrength": 1.0,
                    "curvatureScale": 1.25,
                    "oilLobeWeight": 0.24,
                    "oilRoughnessScale": 0.34,
                    "transmissionStrength": 1.15,
                    "sheenStrength": 0.38,
                    "sheenRoughness": 0.55,
                    "detailNormalScale": 0.22,
                    "detailTiling": 16.0
                }
            },
            "Mat_EyeInner": {
                "role": "eye_inner",
                "baseColor": "eye_albedo.png",
                "irisHeight": "eye_iris_height.png",
                "eyelidAo": "eye_eyelid_ao.png",
                "params": {
                    "refractionDepth": 0.055,
                    "pupilScale": 1.0,
                    "irisRadius": 0.24,
                    "causticsStrength": 1.4,
                    "irisBrightness": 1.18,
                    "eyelidShadowStrength": 0.72
                }
            },
            "Mat_EyeCornea": {
                "role": "eye_cornea",
                "params": {
                    "roughness": 0.02,
                    "reflectionStrength": 1.2,
                    "catchlightStrength": 1.45
                }
            },
            "Mat_EyeWetness": {
                "role": "eye_wetness",
                "params": {
                    "roughness": 0.035,
                    "opacity": 0.60,
                    "intensity": 1.35
                }
            },
            "Mat_Hair": {
                "role": "hair",
                "baseColor": "hair_albedo.png",
                "hairData0": "hair_data0.png",
                "hairFlow": "hair_flow.png",
                "params": {
                    "alphaCutoff": 0.72,
                    "shiftR": -0.08,
                    "shiftTRT": 0.10,
                    "primaryPower": 72.0,
                    "secondaryPower": 22.0,
                    "specularStrength": 0.95,
                    "transmissionStrength": 0.85
                }
            },
            "Mat_Lashes": {
                "role": "lashes",
                "baseColor": "hair_albedo.png",
                "hairData0": "hair_data0.png",
                "hairFlow": "hair_flow.png",
                "params": {
                    "alphaCutoff": 0.45,
                    "specularStrength": 0.45
                }
            }
        }
    }
    (out_dir / "digital_human_profile.json").write_text(json.dumps(profile, indent=2), encoding="utf-8")
    print("Done! Generated bust_reference.glb, textures, studio_portrait.hdr, and digital_human_profile.json.")


if __name__ == "__main__":
    main()
