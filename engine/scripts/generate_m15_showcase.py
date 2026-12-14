#!/usr/bin/env python3
"""Generate engine/assets/models/gi_clearcoat_glass_showcase.glb for M15 verification.

Zero external dependencies (pure Python stdlib).
Showcases:
  1. Matte off-white travertine gallery stage + curved backdrop wall (ideal diffuse GI canvas)
  2. Animated Neon-Cyan & Warm-Orange HDR emissive totems (KHR_materials_emissive_strength=6.0)
     casting vivid dynamic indirect GI color bleeding across the floor & backdrop
  3. Clearcoat Crimson Sports-Lacquer Torus Sculpture (KHR_materials_clearcoat: factor=1.0,
     roughness=0.05 over metallic crimson roughness=0.40)
  4. Physical Refractive Crystal Glass Sphere (KHR_materials_transmission=0.96, KHR_materials_ior=1.52)
     refracting the clearcoat arch and glowing emissive totems behind it
"""

import json
import math
import os
import struct
import zlib

ROOT_DIR = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
OUT_PATH = os.path.join(ROOT_DIR, "engine", "assets", "models", "gi_clearcoat_glass_showcase.glb")


def encode_png_rgba(width, height, rgba_bytes):
    def chunk(tag, data):
        crc = zlib.crc32(tag + data) & 0xFFFFFFFF
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", crc)

    raw = bytearray()
    stride = width * 4
    for y in range(height):
        raw.append(0)
        raw.extend(rgba_bytes[y * stride : (y + 1) * stride])
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    return (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", ihdr)
        + chunk(b"IDAT", zlib.compress(bytes(raw), level=6))
        + chunk(b"IEND", b"")
    )


def clamp_u8(v):
    return max(0, min(255, int(round(v * 255.0))))


def make_travertine_texture(size=64):
    albedo = bytearray(size * size * 4)
    for y in range(size):
        v = y / float(size)
        for x in range(size):
            u = x / float(size)
            grain = 0.04 * math.sin((u * 3.0 + v * 1.5) * math.tau) + 0.025 * math.cos(v * 7.0 * math.tau)
            tile = 1.0 if ((u * 4.0) % 1.0 > 0.965 or (v * 4.0) % 1.0 > 0.965) else 0.0
            base = (0.76 + grain) * (1.0 - 0.16 * tile)
            idx = (y * size + x) * 4
            albedo[idx : idx + 4] = bytes(
                [clamp_u8(base * 0.99), clamp_u8(base * 0.97), clamp_u8(base * 0.94), 255]
            )
    return encode_png_rgba(size, size, albedo)


def normalize3(x, y, z):
    l = math.sqrt(x * x + y * y + z * z)
    return (x / l, y / l, z / l) if l > 1e-8 else (0.0, 1.0, 0.0)


def quat_from_axis_angle(ax, ay, az, rad):
    ax, ay, az = normalize3(ax, ay, az)
    s, c = math.sin(rad * 0.5), math.cos(rad * 0.5)
    return (ax * s, ay * s, az * s, c)


def build_box(sx, sy, sz, cy=0.0):
    hx, hy, hz = sx * 0.5, sy * 0.5, sz * 0.5
    faces = [
        ((0, 1, 0), [(-hx, hy, hz), (hx, hy, hz), (hx, hy, -hz), (-hx, hy, -hz)]),
        ((0, -1, 0), [(-hx, -hy, -hz), (hx, -hy, -hz), (hx, -hy, hz), (-hx, -hy, hz)]),
        ((0, 0, 1), [(-hx, -hy, hz), (hx, -hy, hz), (hx, hy, hz), (-hx, hy, hz)]),
        ((0, 0, -1), [(hx, -hy, -hz), (-hx, -hy, -hz), (-hx, hy, -hz), (hx, hy, -hz)]),
        ((1, 0, 0), [(hx, -hy, hz), (hx, -hy, -hz), (hx, hy, -hz), (hx, hy, hz)]),
        ((-1, 0, 0), [(-hx, -hy, -hz), (-hx, -hy, hz), (-hx, hy, hz), (-hx, hy, -hz)]),
    ]
    pos, nrm, uv, idx = [], [], [], []
    uvs4 = [(0.0, 0.0), (1.0, 0.0), (1.0, 1.0), (0.0, 1.0)]
    for n, verts in faces:
        base = len(pos)
        for k, (x, y, z) in enumerate(verts):
            pos.append((x, y + cy, z))
            nrm.append(n)
            uv.append(uvs4[k])
        idx.extend([base, base + 1, base + 2, base, base + 2, base + 3])
    return pos, nrm, uv, idx


def build_curved_backdrop(radius=4.2, height=3.6, segs=36, h_segs=10):
    """Curved matte gallery backdrop wall behind the sculpture (z < 0, facing +Z)."""
    pos, nrm, uv, idx = [], [], [], []
    for iy in range(h_segs + 1):
        v = iy / float(h_segs)
        y = v * height
        for ix in range(segs + 1):
            u = ix / float(segs)
            # Arc from -145 deg to -35 deg (back half around -Z)
            ang = math.radians(-150.0 + u * 120.0)
            cx = math.cos(ang)
            cz = math.sin(ang)
            pos.append((cx * radius, y, cz * radius))
            # Inward-facing normal pointing toward center
            nrm.append((-cx, 0.0, -cz))
            uv.append((u * 3.0, v * 1.5))
    stride = segs + 1
    for iy in range(h_segs):
        for ix in range(segs):
            a = iy * stride + ix
            b = a + 1
            c = a + stride
            d = c + 1
            idx.extend([a, b, c, b, d, c])
    return pos, nrm, uv, idx


def build_torus(major_r=1.15, minor_r=0.28, major_segs=48, minor_segs=24):
    pos, nrm, uv, idx = [], [], [], []
    for i in range(major_segs + 1):
        u = i / float(major_segs)
        phi = u * math.tau
        cp, sp = math.cos(phi), math.sin(phi)
        for j in range(minor_segs + 1):
            v = j / float(minor_segs)
            theta = v * math.tau
            ct, st = math.cos(theta), math.sin(theta)
            r = major_r + minor_r * ct
            # Stand torus upright in XY plane so camera sees full dramatic silhouette
            pos.append((r * cp, r * sp, minor_r * st))
            nrm.append((ct * cp, ct * sp, st))
            uv.append((u * 4.0, v * 2.0))
    stride = minor_segs + 1
    for i in range(major_segs):
        for j in range(minor_segs):
            a = i * stride + j
            b = a + 1
            c = a + stride
            d = c + 1
            idx.extend([a, b, c, b, d, c])
    return pos, nrm, uv, idx


def build_sphere(radius=0.68, lat_segs=28, lon_segs=42):
    pos, nrm, uv, idx = [], [], [], []
    for iy in range(lat_segs + 1):
        v = iy / float(lat_segs)
        phi = v * math.pi
        sp, cp = math.sin(phi), math.cos(phi)
        for ix in range(lon_segs + 1):
            u = ix / float(lon_segs)
            theta = u * math.tau
            st, ct = math.sin(theta), math.cos(theta)
            nx, ny, nz = sp * ct, cp, sp * st
            pos.append((nx * radius, ny * radius, nz * radius))
            nrm.append((nx, ny, nz))
            uv.append((u, v))
    stride = lon_segs + 1
    for iy in range(lat_segs):
        for ix in range(lon_segs):
            a = iy * stride + ix
            b = a + 1
            c = a + stride
            d = c + 1
            idx.extend([a, b, c, b, d, c])
    return pos, nrm, uv, idx


def build_cylinder(radius=0.32, height=2.2, segs=28):
    pos, nrm, uv, idx = [], [], [], []
    for iy, y in enumerate((0.0, height)):
        for ix in range(segs + 1):
            u = ix / float(segs)
            ang = u * math.tau
            cx, cz = math.cos(ang), math.sin(ang)
            pos.append((cx * radius, y, cz * radius))
            nrm.append((cx, 0.0, cz))
            uv.append((u * 2.0, float(iy)))
    stride = segs + 1
    for ix in range(segs):
        b0 = ix
        t0 = stride + ix
        b1 = ix + 1
        t1 = stride + ix + 1
        idx.extend([b0, t0, b1, b1, t0, t1])
    # Top cap
    tc = len(pos)
    pos.append((0.0, height, 0.0))
    nrm.append((0.0, 1.0, 0.0))
    uv.append((0.5, 0.5))
    tr = len(pos)
    for ix in range(segs + 1):
        ang = (ix / float(segs)) * math.tau
        pos.append((math.cos(ang) * radius, height, math.sin(ang) * radius))
        nrm.append((0.0, 1.0, 0.0))
        uv.append((0.5, 0.5))
    for ix in range(segs):
        idx.extend([tc, tr + ix + 1, tr + ix])
    return pos, nrm, uv, idx


class GlbBuilder:
    def __init__(self):
        self.bin = bytearray()
        self.buffer_views = []
        self.accessors = []
        self.images = []
        self.textures = []
        self.materials = []
        self.meshes = []
        self.nodes = []
        self.animations = []

    def _align4(self):
        rem = len(self.bin) % 4
        if rem:
            self.bin.extend(b"\x00" * (4 - rem))

    def add_bv(self, raw, target=None):
        self._align4()
        off = len(self.bin)
        self.bin.extend(raw)
        bv = {"buffer": 0, "byteOffset": off, "byteLength": len(raw)}
        if target is not None:
            bv["target"] = target
        idx = len(self.buffer_views)
        self.buffer_views.append(bv)
        return idx

    def add_acc(self, bv, ctype, count, atype, min_v=None, max_v=None):
        a = {"bufferView": bv, "componentType": ctype, "count": count, "type": atype}
        if min_v is not None:
            a["min"] = list(min_v)
        if max_v is not None:
            a["max"] = list(max_v)
        idx = len(self.accessors)
        self.accessors.append(a)
        return idx

    def add_vecs(self, tuples, atype, target=None, minmax=False):
        flat = [v for t in tuples for v in t]
        bv = self.add_bv(struct.pack("<" + "f" * len(flat), *flat), target=target)
        mn = mx = None
        if minmax and tuples:
            d = len(tuples[0])
            mn = [min(t[i] for t in tuples) for i in range(d)]
            mx = [max(t[i] for t in tuples) for i in range(d)]
        return self.add_acc(bv, 5126, len(tuples), atype, mn, mx)

    def add_scalars(self, vals):
        bv = self.add_bv(struct.pack("<" + "f" * len(vals), *vals))
        return self.add_acc(bv, 5126, len(vals), "SCALAR", [min(vals)], [max(vals)])

    def add_indices(self, indices):
        bv = self.add_bv(struct.pack("<" + "I" * len(indices), *indices), target=34963)
        return self.add_acc(bv, 5125, len(indices), "SCALAR")

    def add_png(self, png_bytes, name):
        bv = self.add_bv(png_bytes)
        img = len(self.images)
        self.images.append({"bufferView": bv, "mimeType": "image/png", "name": name})
        tex = len(self.textures)
        self.textures.append({"source": img, "sampler": 0})
        return tex

    def add_mesh(self, name, pos, nrm, uv, idx, mat_idx):
        p_acc = self.add_vecs(pos, "VEC3", target=34962, minmax=True)
        n_acc = self.add_vecs(nrm, "VEC3", target=34962)
        u_acc = self.add_vecs(uv, "VEC2", target=34962)
        i_acc = self.add_indices(idx)
        m = len(self.meshes)
        self.meshes.append(
            {
                "name": name,
                "primitives": [
                    {
                        "attributes": {"POSITION": p_acc, "NORMAL": n_acc, "TEXCOORD_0": u_acc},
                        "indices": i_acc,
                        "material": mat_idx,
                    }
                ],
            }
        )
        return m

    def write(self, path, root_nodes):
        self._align4()
        gltf = {
            "asset": {"version": "2.0", "generator": "rhi-m15-generate_m15_showcase.py"},
            "extensionsUsed": [
                "KHR_materials_clearcoat",
                "KHR_materials_transmission",
                "KHR_materials_ior",
                "KHR_materials_emissive_strength",
            ],
            "scene": 0,
            "scenes": [{"name": "GiClearcoatGlassShowcase", "nodes": root_nodes}],
            "samplers": [{"magFilter": 9729, "minFilter": 9987, "wrapS": 10497, "wrapT": 10497}],
            "images": self.images,
            "textures": self.textures,
            "materials": self.materials,
            "meshes": self.meshes,
            "nodes": self.nodes,
            "animations": self.animations,
            "accessors": self.accessors,
            "bufferViews": self.buffer_views,
            "buffers": [{"byteLength": len(self.bin)}],
        }
        jbytes = json.dumps(gltf, separators=(",", ":")).encode("utf-8")
        while len(jbytes) % 4 != 0:
            jbytes += b" "
        total = 12 + 8 + len(jbytes) + 8 + len(self.bin)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as f:
            f.write(struct.pack("<III", 0x46546C67, 2, total))
            f.write(struct.pack("<II", len(jbytes), 0x4E4F534A) + jbytes)
            f.write(struct.pack("<II", len(self.bin), 0x004E4942) + bytes(self.bin))
        return total


def main():
    b = GlbBuilder()
    tex_stone = b.add_png(make_travertine_texture(64), "travertine_albedo")

    # 0: Matte Off-White Travertine Gallery Canvas (ideal for vivid GI color bleeding!)
    b.materials.append(
        {
            "name": "MatteTravertine",
            "pbrMetallicRoughness": {
                "baseColorFactor": [1.0, 1.0, 1.0, 1.0],
                "baseColorTexture": {"index": tex_stone},
                "metallicFactor": 0.0,
                "roughnessFactor": 0.80,
            },
            "doubleSided": True,
        }
    )
    # 1: Neon Cyan Emissive GI Totem (HDR emissive strength = 6.5)
    b.materials.append(
        {
            "name": "NeonCyanEmissive",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.10, 0.95, 1.0, 1.0],
                "metallicFactor": 0.1,
                "roughnessFactor": 0.25,
            },
            "emissiveFactor": [0.08, 0.95, 1.0],
            "extensions": {"KHR_materials_emissive_strength": {"emissiveStrength": 6.5}},
        }
    )
    # 2: Vivid Warm Orange-Amber Emissive GI Totem (HDR emissive strength = 6.5)
    b.materials.append(
        {
            "name": "WarmAmberEmissive",
            "pbrMetallicRoughness": {
                "baseColorFactor": [1.0, 0.42, 0.08, 1.0],
                "metallicFactor": 0.1,
                "roughnessFactor": 0.25,
            },
            "emissiveFactor": [1.0, 0.36, 0.05],
            "extensions": {"KHR_materials_emissive_strength": {"emissiveStrength": 6.5}},
        }
    )
    # 3: KHR_materials_clearcoat Crimson Sports Lacquer
    b.materials.append(
        {
            "name": "ClearcoatCrimsonLacquer",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.82, 0.06, 0.12, 1.0],
                "metallicFactor": 0.72,
                "roughnessFactor": 0.40,
            },
            "extensions": {
                "KHR_materials_clearcoat": {
                    "clearcoatFactor": 1.0,
                    "clearcoatRoughnessFactor": 0.05,
                }
            },
        }
    )
    # 4: KHR_materials_transmission + KHR_materials_ior Physical Crystal Glass
    b.materials.append(
        {
            "name": "CrystalRefractiveGlass",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.95, 0.99, 1.0, 1.0],
                "metallicFactor": 0.0,
                "roughnessFactor": 0.04,
            },
            "extensions": {
                "KHR_materials_transmission": {"transmissionFactor": 0.96},
                "KHR_materials_ior": {"ior": 1.52},
                "KHR_materials_clearcoat": {
                    "clearcoatFactor": 0.65,
                    "clearcoatRoughnessFactor": 0.04,
                },
            },
        }
    )

    m_floor = b.add_mesh("GalleryFloor", *build_box(7.8, 0.24, 6.2, cy=-0.12), mat_idx=0)
    m_wall = b.add_mesh("GalleryBackdrop", *build_curved_backdrop(4.2, 3.6), mat_idx=0)
    m_cyan_totem = b.add_mesh("CyanEmissiveTotem", *build_cylinder(0.32, 2.35), mat_idx=1)
    m_amber_totem = b.add_mesh("AmberEmissiveTotem", *build_cylinder(0.32, 2.35), mat_idx=2)
    m_clearcoat_torus = b.add_mesh("ClearcoatCrimsonTorus", *build_torus(1.18, 0.28), mat_idx=3)
    m_glass_orb = b.add_mesh("RefractiveCrystalOrb", *build_sphere(0.74), mat_idx=4)

    # Nodes
    b.nodes = [
        {"name": "GalleryFloor", "mesh": m_floor},  # 0
        {"name": "GalleryBackdrop", "mesh": m_wall},  # 1
        {"name": "CyanTotem", "mesh": m_cyan_totem, "translation": [-2.35, 0.0, -0.55]},  # 2
        {"name": "AmberTotem", "mesh": m_amber_totem, "translation": [2.35, 0.0, -0.55]},  # 3
        {"name": "ClearcoatTorus", "mesh": m_clearcoat_torus, "translation": [0.0, 1.52, -0.85]},  # 4
        {"name": "CrystalGlassOrb", "mesh": m_glass_orb, "translation": [0.0, 1.15, 0.85]},  # 5
    ]

    # Smooth 4.0s animation: emissive totems glide gently back/forth & torus rotates so GI color bleeding moves live!
    times = [0.0, 1.0, 2.0, 3.0, 4.0]
    t_acc = b.add_scalars(times)
    cyan_pos = [
        (-2.35, 0.0, -0.55),
        (-1.75, 0.0, 0.35),
        (-2.35, 0.0, -0.55),
        (-2.55, 0.0, -1.25),
        (-2.35, 0.0, -0.55),
    ]
    amber_pos = [
        (2.35, 0.0, -0.55),
        (2.55, 0.0, -1.25),
        (2.35, 0.0, -0.55),
        (1.75, 0.0, 0.35),
        (2.35, 0.0, -0.55),
    ]
    torus_rots = [
        quat_from_axis_angle(0, 1, 0, math.radians(a)) for a in [0.0, 90.0, 180.0, 270.0, 360.0]
    ]

    samplers = [
        {"input": t_acc, "interpolation": "LINEAR", "output": b.add_vecs(cyan_pos, "VEC3")},
        {"input": t_acc, "interpolation": "LINEAR", "output": b.add_vecs(amber_pos, "VEC3")},
        {"input": t_acc, "interpolation": "LINEAR", "output": b.add_vecs(torus_rots, "VEC4")},
    ]
    channels = [
        {"sampler": 0, "target": {"node": 2, "path": "translation"}},
        {"sampler": 1, "target": {"node": 3, "path": "translation"}},
        {"sampler": 2, "target": {"node": 4, "path": "rotation"}},
    ]
    b.animations.append({"name": "GalleryShowcaseLoop", "samplers": samplers, "channels": channels})

    size = b.write(OUT_PATH, root_nodes=[0, 1, 2, 3, 4, 5])
    print(
        f"Generated {OUT_PATH} ({size} bytes): 6 meshes (Matte Travertine, 2x HDR Emissive GI Totems, "
        f"Clearcoat Crimson Torus, Physical Refractive Crystal Orb), 4.0s animation."
    )


if __name__ == "__main__":
    main()
