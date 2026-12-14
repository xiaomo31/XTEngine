#!/usr/bin/env python3
"""Generate engine/assets/models/animated_robot_showcase.glb for M13 verification.

Zero external dependencies (pure Python stdlib: math, struct, json, zlib).
Produces a self-contained glTF 2.0 binary (.glb) featuring:
  1. Static glossy veined-marble pedestal & base platform (ideal for SSR & moving shadows)
  2. 4-bone smooth-skinned articulated robotic spine/arm (JOINTS_0 + WEIGHTS_0 + IBM)
     animated with CUBICSPLINE + LINEAR quaternion keyframes over a seamless 4.0s loop
  3. Nested parent->child rigid hierarchy: counter-rotating golden & copper gyro rings
     plus an orbiting emissive cyan energy orb with STEP scale pulse
  4. Embedded procedural PBR textures (Albedo, MetallicRoughness, Normal, Emissive)
"""

import json
import math
import os
import struct
import zlib

ROOT_DIR = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
OUT_PATH = os.path.join(ROOT_DIR, "engine", "assets", "models", "animated_robot_showcase.glb")


# ---------------------------------------------------------------------------
# Minimal PNG writer (RGBA8, zero external dependencies)
# ---------------------------------------------------------------------------
def encode_png_rgba(width, height, rgba_bytes):
    def chunk(tag, data):
        crc = zlib.crc32(tag + data) & 0xFFFFFFFF
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", crc)

    raw = bytearray()
    stride = width * 4
    for y in range(height):
        raw.append(0)  # Filter type 0 (None)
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


def make_marble_textures(size=64):
    albedo = bytearray(size * size * 4)
    mr = bytearray(size * size * 4)
    normal = bytearray(size * size * 4)
    for y in range(size):
        v = y / float(size)
        for x in range(size):
            u = x / float(size)
            # Tileable marble veins + subtle checker tile grid
            w = (
                math.sin((u * 2.0 + v * 1.0) * math.tau + 0.65 * math.sin(v * 2.0 * math.tau))
                + 0.45 * math.sin((u * 4.0 - v * 3.0) * math.tau)
            )
            vein = abs(math.sin(w * 1.8)) ** 0.35
            tile_x = abs((u * 4.0) % 1.0 - 0.5)
            tile_y = abs((v * 4.0) % 1.0 - 0.5)
            grout = 1.0 if (tile_x > 0.47 or tile_y > 0.47) else 0.0
            base = (0.14 + 0.24 * vein) * (1.0 - 0.45 * grout)
            r = base * 1.02
            g = base * 1.04
            b = base * 1.12
            idx = (y * size + x) * 4
            albedo[idx : idx + 4] = bytes([clamp_u8(r), clamp_u8(g), clamp_u8(b), 255])

            rough = 0.08 + 0.08 * (1.0 - vein) + 0.35 * grout
            metal = 0.06 * (1.0 - grout)
            # glTF metallicRoughnessTexture: G = roughness, B = metallic
            mr[idx : idx + 4] = bytes([255, clamp_u8(rough), clamp_u8(metal), 255])

            nx = 0.06 * math.cos(w * 2.4) * (1.0 - grout)
            ny = 0.06 * math.sin(w * 2.4) * (1.0 - grout)
            nz = math.sqrt(max(0.01, 1.0 - nx * nx - ny * ny))
            normal[idx : idx + 4] = bytes(
                [clamp_u8(nx * 0.5 + 0.5), clamp_u8(ny * 0.5 + 0.5), clamp_u8(nz * 0.5 + 0.5), 255]
            )
    return (
        encode_png_rgba(size, size, albedo),
        encode_png_rgba(size, size, mr),
        encode_png_rgba(size, size, normal),
    )


def make_tech_metal_textures(size=64):
    albedo = bytearray(size * size * 4)
    mr = bytearray(size * size * 4)
    normal = bytearray(size * size * 4)
    for y in range(size):
        v = y / float(size)
        for x in range(size):
            u = x / float(size)
            # Brushed titanium + cobalt panel bands
            band = 1.0 if (0.18 < (v * 3.0) % 1.0 < 0.32) else 0.0
            brush = 0.5 + 0.5 * math.sin(u * 12.0 * math.tau + 0.4 * math.sin(v * 4.0 * math.tau))
            seam = 1.0 if ((v * 3.0) % 1.0 < 0.04 or (u * 4.0) % 1.0 < 0.03) else 0.0
            if band > 0.5:
                r, g, b = 0.18 + 0.06 * brush, 0.42 + 0.10 * brush, 0.78 + 0.12 * brush
                rough = 0.18 + 0.05 * brush
                metal = 0.78
            else:
                r, g, b = 0.68 + 0.10 * brush, 0.72 + 0.10 * brush, 0.78 + 0.08 * brush
                rough = 0.22 + 0.08 * brush
                metal = 0.88
            if seam > 0.5:
                r *= 0.35
                g *= 0.35
                b *= 0.35
                rough = 0.55
            idx = (y * size + x) * 4
            albedo[idx : idx + 4] = bytes([clamp_u8(r), clamp_u8(g), clamp_u8(b), 255])
            mr[idx : idx + 4] = bytes([255, clamp_u8(rough), clamp_u8(metal), 255])

            nx = 0.14 * math.cos(u * 12.0 * math.tau)
            ny = 0.22 * (1.0 if seam > 0.5 else 0.0)
            nz = math.sqrt(max(0.01, 1.0 - nx * nx - ny * ny))
            normal[idx : idx + 4] = bytes(
                [clamp_u8(nx * 0.5 + 0.5), clamp_u8(ny * 0.5 + 0.5), clamp_u8(nz * 0.5 + 0.5), 255]
            )
    return (
        encode_png_rgba(size, size, albedo),
        encode_png_rgba(size, size, mr),
        encode_png_rgba(size, size, normal),
    )


# ---------------------------------------------------------------------------
# Math helpers
# ---------------------------------------------------------------------------
def normalize3(x, y, z):
    l = math.sqrt(x * x + y * y + z * z)
    if l < 1e-8:
        return (0.0, 1.0, 0.0)
    return (x / l, y / l, z / l)


def quat_from_axis_angle(ax, ay, az, angle_rad):
    ax, ay, az = normalize3(ax, ay, az)
    half = angle_rad * 0.5
    s = math.sin(half)
    c = math.cos(half)
    return (ax * s, ay * s, az * s, c)


def quat_mul(a, b):
    ax, ay, az, aw = a
    bx, by, bz, bw = b
    return (
        aw * bx + ax * bw + ay * bz - az * by,
        aw * by - ax * bz + ay * bw + az * bx,
        aw * bz + ax * by - ay * bx + az * bw,
        aw * bw - ax * bx - ay * by - az * bz,
    )


def quat_normalize(q):
    l = math.sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3])
    if l < 1e-8:
        return (0.0, 0.0, 0.0, 1.0)
    return (q[0] / l, q[1] / l, q[2] / l, q[3] / l)


def mat4_translate(tx, ty, tz):
    # Column-major 16 floats for glTF
    return [
        1.0, 0.0, 0.0, 0.0,
        0.0, 1.0, 0.0, 0.0,
        0.0, 0.0, 1.0, 0.0,
        tx, ty, tz, 1.0,
    ]


# ---------------------------------------------------------------------------
# Procedural mesh builders
# ---------------------------------------------------------------------------
def build_cylinder_pedestal(radius=3.2, height=0.24, y_top=0.0, radial_segs=48):
    """Static glossy circular marble pedestal (y from y_top - height to y_top)."""
    positions = []
    normals = []
    uvs = []
    indices = []

    y_bot = y_top - height

    # Top disc (smooth reflective floor!)
    center_idx = len(positions)
    positions.append((0.0, y_top, 0.0))
    normals.append((0.0, 1.0, 0.0))
    uvs.append((0.5, 0.5))
    ring_start = len(positions)
    for i in range(radial_segs + 1):
        t = i / float(radial_segs)
        ang = t * math.tau
        cx = math.cos(ang)
        cz = math.sin(ang)
        positions.append((cx * radius, y_top, cz * radius))
        normals.append((0.0, 1.0, 0.0))
        uvs.append((0.5 + 0.5 * cx, 0.5 + 0.5 * cz))
    for i in range(radial_segs):
        # Counter-clockwise viewed from +Y
        indices.extend([center_idx, ring_start + i + 1, ring_start + i])

    # Outer rim wall
    side_start = len(positions)
    for i in range(radial_segs + 1):
        t = i / float(radial_segs)
        ang = t * math.tau
        cx = math.cos(ang)
        cz = math.sin(ang)
        positions.append((cx * radius, y_bot, cz * radius))
        normals.append((cx, 0.0, cz))
        uvs.append((t * 4.0, 0.0))

        positions.append((cx * radius, y_top, cz * radius))
        normals.append((cx, 0.0, cz))
        uvs.append((t * 4.0, 0.35))
    for i in range(radial_segs):
        b0 = side_start + i * 2
        t0 = b0 + 1
        b1 = b0 + 2
        t1 = b0 + 3
        indices.extend([b0, t0, b1, b1, t0, t1])

    # Bottom cap
    bot_center = len(positions)
    positions.append((0.0, y_bot, 0.0))
    normals.append((0.0, -1.0, 0.0))
    uvs.append((0.5, 0.5))
    bot_ring = len(positions)
    for i in range(radial_segs + 1):
        ang = (i / float(radial_segs)) * math.tau
        cx, cz = math.cos(ang), math.sin(ang)
        positions.append((cx * radius, y_bot, cz * radius))
        normals.append((0.0, -1.0, 0.0))
        uvs.append((0.5 + 0.5 * cx, 0.5 + 0.5 * cz))
    for i in range(radial_segs):
        indices.extend([bot_center, bot_ring + i, bot_ring + i + 1])

    return positions, normals, uvs, indices


def build_skinned_robot_arm(joint_ys, radial_segs=28, height_segs=36):
    """4-bone smooth-skinned articulated robotic spine + glowing-style head finial.

    Y spans from 0.0 (root base on pedestal) up to joint_ys[-1] + 0.35 (~2.55).
    Computes smooth 2-bone blend weights along Y between adjacent joints so
    linear-blend skinning bends organically with zero tears.
    """
    positions = []
    normals = []
    uvs = []
    joints = []
    weights = []
    indices = []

    y_min = 0.0
    y_max = joint_ys[-1] + 0.42

    def profile_radius(y):
        t = y / y_max
        # Sculpted tapered robotic tower with articulated joint collars & head bulb
        base = 0.44 * (1.0 - 0.52 * t)
        collar = 0.0
        for jy in joint_ys[1:]:
            d = abs(y - jy)
            if d < 0.14:
                collar = max(collar, 0.09 * math.cos((d / 0.14) * math.pi * 0.5))
        head = 0.0
        if t > 0.84:
            u = (t - 0.84) / 0.16
            head = 0.16 * math.sin(u * math.pi)
        return max(0.05, base + collar + head)

    def skin_weights_for_y(y):
        # Smooth cubic Hermite blend between adjacent bones along Y
        # joint_ys = [0.0, 0.72, 1.44, 2.16]
        if y <= joint_ys[0]:
            return (0, 0, 0, 0), (1.0, 0.0, 0.0, 0.0)
        for seg in range(len(joint_ys) - 1):
            y0 = joint_ys[seg]
            y1 = joint_ys[seg + 1]
            if y <= y1:
                u = (y - y0) / max(1e-5, y1 - y0)
                # Smoothstep so joint cores stay rigid and mid-segments bend smoothly
                w1 = u * u * (3.0 - 2.0 * u)
                w0 = 1.0 - w1
                return (seg, seg + 1, 0, 0), (w0, w1, 0.0, 0.0)
        last = len(joint_ys) - 1
        return (last, 0, 0, 0), (1.0, 0.0, 0.0, 0.0)

    # Tube rings
    for iy in range(height_segs + 1):
        v = iy / float(height_segs)
        y = y_min + v * (y_max - y_min)
        r = profile_radius(y)
        # Approximate radial slope for accurate normals
        eps = 0.02
        dr_dy = (profile_radius(min(y_max, y + eps)) - profile_radius(max(y_min, y - eps))) / (2.0 * eps)
        j4, w4 = skin_weights_for_y(y)

        for ix in range(radial_segs + 1):
            u = ix / float(radial_segs)
            ang = u * math.tau
            cx, cz = math.cos(ang), math.sin(ang)
            # Subtle 6-flute mechanical ribbing
            rib = 1.0 + 0.055 * math.cos(6.0 * ang)
            rx = r * rib
            positions.append((cx * rx, y, cz * rx))
            nx, ny, nz = normalize3(cx, -dr_dy, cz)
            normals.append((nx, ny, nz))
            uvs.append((u * 2.0, v * 3.0))
            joints.append(j4)
            weights.append(w4)

    stride = radial_segs + 1
    for iy in range(height_segs):
        for ix in range(radial_segs):
            a = iy * stride + ix
            b = a + 1
            c = a + stride
            d = c + 1
            indices.extend([a, c, b, b, c, d])

    # Top dome cap (bound to top joint)
    top_center = len(positions)
    j_top, w_top = skin_weights_for_y(y_max)
    positions.append((0.0, y_max + 0.10, 0.0))
    normals.append((0.0, 1.0, 0.0))
    uvs.append((0.5, 1.0))
    joints.append(j_top)
    weights.append(w_top)
    top_ring = height_segs * stride
    for ix in range(radial_segs):
        indices.extend([top_center, top_ring + ix + 1, top_ring + ix])

    # Asymmetric side fin / arm boom attached to joints 2 & 3 so bending + shadow swing are dramatic!
    boom_segs = 14
    boom_rad_segs = 16
    boom_base = len(positions)
    boom_y0 = joint_ys[2] + 0.18
    boom_len = 1.15
    for iseg in range(boom_segs + 1):
        u = iseg / float(boom_segs)
        bx = 0.16 + u * boom_len
        by = boom_y0 + 0.24 * math.sin(u * math.pi * 0.65)
        br = 0.15 * (1.0 - 0.55 * u) + 0.04 * (1.0 if (0.75 < u < 0.92) else 0.0)
        # Blend from joint 2 at base to joint 3 at tip
        w3 = u * u * (3.0 - 2.0 * u)
        w2 = 1.0 - w3
        j4 = (2, 3, 0, 0)
        w4 = (w2, w3, 0.0, 0.0)
        for ir in range(boom_rad_segs + 1):
            v = ir / float(boom_rad_segs)
            ang = v * math.tau
            cy, cz = math.cos(ang), math.sin(ang)
            positions.append((bx, by + cy * br, cz * br))
            normals.append((0.0, cy, cz))
            uvs.append((u * 2.0, v))
            joints.append(j4)
            weights.append(w4)

    bstride = boom_rad_segs + 1
    for iseg in range(boom_segs):
        for ir in range(boom_rad_segs):
            a = boom_base + iseg * bstride + ir
            b = a + 1
            c = a + bstride
            d = c + 1
            indices.extend([a, b, c, b, d, c])

    # Cap boom tip
    tip_idx = len(positions)
    positions.append((0.16 + boom_len + 0.06, boom_y0 + 0.24 * math.sin(math.pi * 0.65), 0.0))
    normals.append((1.0, 0.0, 0.0))
    uvs.append((1.0, 0.5))
    joints.append((3, 0, 0, 0))
    weights.append((1.0, 0.0, 0.0, 0.0))
    tip_ring = boom_base + boom_segs * bstride
    for ir in range(boom_rad_segs):
        indices.extend([tip_idx, tip_ring + ir, tip_ring + ir + 1])

    return positions, normals, uvs, joints, weights, indices


def build_torus(major_r=1.35, minor_r=0.075, major_segs=48, minor_segs=18):
    positions = []
    normals = []
    uvs = []
    indices = []

    for i in range(major_segs + 1):
        u = i / float(major_segs)
        phi = u * math.tau
        cp, sp = math.cos(phi), math.sin(phi)
        for j in range(minor_segs + 1):
            v = j / float(minor_segs)
            theta = v * math.tau
            ct, st = math.cos(theta), math.sin(theta)
            r = major_r + minor_r * ct
            x = r * cp
            y = minor_r * st
            z = r * sp
            nx = ct * cp
            ny = st
            nz = ct * sp
            positions.append((x, y, z))
            normals.append((nx, ny, nz))
            uvs.append((u * 6.0, v * 2.0))

    stride = minor_segs + 1
    for i in range(major_segs):
        for j in range(minor_segs):
            a = i * stride + j
            b = a + 1
            c = a + stride
            d = c + 1
            indices.extend([a, c, b, b, c, d])

    return positions, normals, uvs, indices


def build_sphere(radius=0.22, lat_segs=18, lon_segs=28):
    positions = []
    normals = []
    uvs = []
    indices = []
    for iy in range(lat_segs + 1):
        v = iy / float(lat_segs)
        phi = v * math.pi
        sp, cp = math.sin(phi), math.cos(phi)
        for ix in range(lon_segs + 1):
            u = ix / float(lon_segs)
            theta = u * math.tau
            st, ct = math.sin(theta), math.cos(theta)
            nx, ny, nz = sp * ct, cp, sp * st
            positions.append((nx * radius, ny * radius, nz * radius))
            normals.append((nx, ny, nz))
            uvs.append((u, v))
    stride = lon_segs + 1
    for iy in range(lat_segs):
        for ix in range(lon_segs):
            a = iy * stride + ix
            b = a + 1
            c = a + stride
            d = c + 1
            indices.extend([a, b, c, b, d, c])
    return positions, normals, uvs, indices


# ---------------------------------------------------------------------------
# GLB Buffer Builder
# ---------------------------------------------------------------------------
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
        self.skins = []
        self.animations = []

    def _align4(self):
        rem = len(self.bin) % 4
        if rem:
            self.bin.extend(b"\x00" * (4 - rem))

    def add_buffer_view(self, raw_bytes, target=None):
        self._align4()
        offset = len(self.bin)
        self.bin.extend(raw_bytes)
        bv = {"buffer": 0, "byteOffset": offset, "byteLength": len(raw_bytes)}
        if target is not None:
            bv["target"] = target
        idx = len(self.buffer_views)
        self.buffer_views.append(bv)
        return idx

    def add_accessor(self, bv_idx, component_type, count, acc_type, min_v=None, max_v=None):
        acc = {
            "bufferView": bv_idx,
            "componentType": component_type,
            "count": count,
            "type": acc_type,
        }
        if min_v is not None:
            acc["min"] = list(min_v)
        if max_v is not None:
            acc["max"] = list(max_v)
        idx = len(self.accessors)
        self.accessors.append(acc)
        return idx

    def add_vec_floats(self, tuples, acc_type, target=None, compute_minmax=False):
        flat = [v for tup in tuples for v in tup]
        raw = struct.pack("<" + "f" * len(flat), *flat)
        bv = self.add_buffer_view(raw, target=target)
        min_v = max_v = None
        if compute_minmax and tuples:
            dims = len(tuples[0])
            min_v = [min(t[d] for t in tuples) for d in range(dims)]
            max_v = [max(t[d] for t in tuples) for d in range(dims)]
        return self.add_accessor(bv, 5126, len(tuples), acc_type, min_v=min_v, max_v=max_v)

    def add_scalars_float(self, vals, compute_minmax=True):
        raw = struct.pack("<" + "f" * len(vals), *vals)
        bv = self.add_buffer_view(raw)
        min_v = [min(vals)] if compute_minmax and vals else None
        max_v = [max(vals)] if compute_minmax and vals else None
        return self.add_accessor(bv, 5126, len(vals), "SCALAR", min_v=min_v, max_v=max_v)

    def add_mat4s(self, mats):
        flat = [v for m in mats for v in m]
        raw = struct.pack("<" + "f" * len(flat), *flat)
        bv = self.add_buffer_view(raw)
        return self.add_accessor(bv, 5126, len(mats), "MAT4")

    def add_joints_u8(self, tuples):
        raw = bytearray()
        for j0, j1, j2, j3 in tuples:
            raw.extend(struct.pack("<BBBB", j0, j1, j2, j3))
        bv = self.add_buffer_view(bytes(raw), target=34962)
        return self.add_accessor(bv, 5121, len(tuples), "VEC4")

    def add_indices_u32(self, indices):
        raw = struct.pack("<" + "I" * len(indices), *indices)
        bv = self.add_buffer_view(raw, target=34963)
        return self.add_accessor(bv, 5125, len(indices), "SCALAR")

    def add_png_texture(self, png_bytes, name):
        bv = self.add_buffer_view(png_bytes)
        img_idx = len(self.images)
        self.images.append({"bufferView": bv, "mimeType": "image/png", "name": name})
        tex_idx = len(self.textures)
        self.textures.append({"source": img_idx, "sampler": 0})
        return tex_idx

    def add_mesh(self, name, positions, normals, uvs, indices, material_idx, joints=None, weights=None):
        pos_acc = self.add_vec_floats(positions, "VEC3", target=34962, compute_minmax=True)
        nrm_acc = self.add_vec_floats(normals, "VEC3", target=34962)
        uv_acc = self.add_vec_floats(uvs, "VEC2", target=34962)
        idx_acc = self.add_indices_u32(indices)
        attrs = {
            "POSITION": pos_acc,
            "NORMAL": nrm_acc,
            "TEXCOORD_0": uv_acc,
        }
        if joints is not None and weights is not None:
            attrs["JOINTS_0"] = self.add_joints_u8(joints)
            attrs["WEIGHTS_0"] = self.add_vec_floats(weights, "VEC4", target=34962)
        mesh_idx = len(self.meshes)
        self.meshes.append(
            {
                "name": name,
                "primitives": [{"attributes": attrs, "indices": idx_acc, "material": material_idx}],
            }
        )
        return mesh_idx

    def write_glb(self, out_path, root_nodes):
        self._align4()
        gltf = {
            "asset": {
                "version": "2.0",
                "generator": "rhi-m13-generate_animated_gltf.py",
            },
            "scene": 0,
            "scenes": [{"name": "AnimatedRobotShowcase", "nodes": root_nodes}],
            "samplers": [{"magFilter": 9729, "minFilter": 9987, "wrapS": 10497, "wrapT": 10497}],
            "images": self.images,
            "textures": self.textures,
            "materials": self.materials,
            "meshes": self.meshes,
            "nodes": self.nodes,
            "skins": self.skins,
            "animations": self.animations,
            "accessors": self.accessors,
            "bufferViews": self.buffer_views,
            "buffers": [{"byteLength": len(self.bin)}],
        }
        json_bytes = json.dumps(gltf, separators=(",", ":")).encode("utf-8")
        while len(json_bytes) % 4 != 0:
            json_bytes += b" "

        total_length = 12 + 8 + len(json_bytes) + 8 + len(self.bin)
        header = struct.pack("<III", 0x46546C67, 2, total_length)
        chunk0 = struct.pack("<II", len(json_bytes), 0x4E4F534A) + json_bytes
        chunk1 = struct.pack("<II", len(self.bin), 0x004E4942) + bytes(self.bin)

        os.makedirs(os.path.dirname(out_path), exist_ok=True)
        with open(out_path, "wb") as f:
            f.write(header + chunk0 + chunk1)
        return total_length


def main():
    b = GlbBuilder()

    # 1. Procedural PBR textures
    marble_alb, marble_mr, marble_nrm = make_marble_textures(64)
    tech_alb, tech_mr, tech_nrm = make_tech_metal_textures(64)

    tex_marble_alb = b.add_png_texture(marble_alb, "marble_albedo")
    tex_marble_mr = b.add_png_texture(marble_mr, "marble_mr")
    tex_marble_nrm = b.add_png_texture(marble_nrm, "marble_normal")

    tex_tech_alb = b.add_png_texture(tech_alb, "tech_albedo")
    tex_tech_mr = b.add_png_texture(tech_mr, "tech_mr")
    tex_tech_nrm = b.add_png_texture(tech_nrm, "tech_normal")

    # 2. Materials
    # 0: Glossy Marble Pedestal
    b.materials.append(
        {
            "name": "GlossyMarblePedestal",
            "pbrMetallicRoughness": {
                "baseColorFactor": [1.0, 1.0, 1.0, 1.0],
                "baseColorTexture": {"index": tex_marble_alb},
                "metallicFactor": 1.0,
                "roughnessFactor": 1.0,
                "metallicRoughnessTexture": {"index": tex_marble_mr},
            },
            "normalTexture": {"index": tex_marble_nrm, "scale": 0.65},
        }
    )
    # 1: Brushed Titanium & Cobalt Robotic Armor
    b.materials.append(
        {
            "name": "RoboticTitaniumCobalt",
            "pbrMetallicRoughness": {
                "baseColorFactor": [1.0, 1.0, 1.0, 1.0],
                "baseColorTexture": {"index": tex_tech_alb},
                "metallicFactor": 1.0,
                "roughnessFactor": 1.0,
                "metallicRoughnessTexture": {"index": tex_tech_mr},
            },
            "normalTexture": {"index": tex_tech_nrm, "scale": 0.85},
        }
    )
    # 2: Polished Gold Gyro Ring
    b.materials.append(
        {
            "name": "PolishedGoldGyro",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.98, 0.78, 0.30, 1.0],
                "metallicFactor": 0.96,
                "roughnessFactor": 0.14,
            },
        }
    )
    # 3: Anodized Copper Inner Gyro Ring
    b.materials.append(
        {
            "name": "CopperInnerGyro",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.92, 0.42, 0.24, 1.0],
                "metallicFactor": 0.92,
                "roughnessFactor": 0.18,
            },
        }
    )
    # 4: Glowing Cyan Energy Orb (Emissive)
    b.materials.append(
        {
            "name": "GlowingCyanEnergyOrb",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.18, 0.92, 1.0, 1.0],
                "metallicFactor": 0.15,
                "roughnessFactor": 0.12,
            },
            "emissiveFactor": [0.35, 1.0, 1.0],
        }
    )

    # 3. Geometry & Meshes
    ped_p, ped_n, ped_uv, ped_idx = build_cylinder_pedestal(radius=3.2, height=0.24, y_top=0.0)
    mesh_pedestal = b.add_mesh("MarblePedestal", ped_p, ped_n, ped_uv, ped_idx, material_idx=0)

    joint_ys = [0.0, 0.72, 1.44, 2.16]
    arm_p, arm_n, arm_uv, arm_j, arm_w, arm_idx = build_skinned_robot_arm(joint_ys)
    mesh_robot_arm = b.add_mesh(
        "SkinnedRobotArm", arm_p, arm_n, arm_uv, arm_idx, material_idx=1, joints=arm_j, weights=arm_w
    )

    outer_p, outer_n, outer_uv, outer_idx = build_torus(major_r=1.55, minor_r=0.075)
    mesh_gyro_outer = b.add_mesh("OuterGoldGyro", outer_p, outer_n, outer_uv, outer_idx, material_idx=2)

    inner_p, inner_n, inner_uv, inner_idx = build_torus(major_r=1.18, minor_r=0.062)
    mesh_gyro_inner = b.add_mesh("InnerCopperGyro", inner_p, inner_n, inner_uv, inner_idx, material_idx=3)

    orb_p, orb_n, orb_uv, orb_idx = build_sphere(radius=0.24)
    mesh_orb = b.add_mesh("CyanEnergyOrb", orb_p, orb_n, orb_uv, orb_idx, material_idx=4)

    # 4. Node Hierarchy
    # Node 0: Pedestal (static)
    # Node 1: SkinnedRobotArm mesh node (skin 0)
    # Node 2: Joint_Root (y = 0.0) -> child 3
    # Node 3: Joint_Mid  (local y = 0.72) -> child 4
    # Node 4: Joint_Upper (local y = 0.72) -> child 5
    # Node 5: Joint_Tip   (local y = 0.72)
    # Node 6: Gyro_Outer (y = 1.68) -> child 7 (Gyro_Inner)
    # Node 7: Gyro_Inner (local 0,0,0, tilted 90 deg X) -> child 8 (Orb_Satellite)
    # Node 8: Energy_Orb (local translation along outer orbit)
    b.nodes = [
        {"name": "Pedestal", "mesh": mesh_pedestal},  # 0
        {"name": "SkinnedRobotArm", "mesh": mesh_robot_arm, "skin": 0},  # 1
        {"name": "Joint_Root", "translation": [0.0, 0.0, 0.0], "children": [3]},  # 2
        {"name": "Joint_Mid", "translation": [0.0, 0.72, 0.0], "children": [4]},  # 3
        {"name": "Joint_Upper", "translation": [0.0, 0.72, 0.0], "children": [5]},  # 4
        {"name": "Joint_Tip", "translation": [0.0, 0.72, 0.0]},  # 5
        {"name": "Gyro_Outer", "mesh": mesh_gyro_outer, "translation": [0.0, 1.55, 0.0], "children": [7]},  # 6
        {"name": "Gyro_Inner", "mesh": mesh_gyro_inner, "children": [8]},  # 7
        {"name": "Energy_Orb", "mesh": mesh_orb, "translation": [1.18, 0.0, 0.0]},  # 8
    ]

    # 5. Skin 0 (4 joints with exact inverse bind matrices translating by -joint_y)
    ibms = [mat4_translate(0.0, -jy, 0.0) for jy in joint_ys]
    ibm_acc = b.add_mat4s(ibms)
    b.skins.append(
        {
            "name": "RobotArmSkeleton",
            "skeleton": 2,
            "joints": [2, 3, 4, 5],
            "inverseBindMatrices": ibm_acc,
        }
    )

    # 6. Animations (Seamless 4.0s loop exercising LINEAR, CUBICSPLINE, and STEP!)
    times_5 = [0.0, 1.0, 2.0, 3.0, 4.0]
    t5_acc = b.add_scalars_float(times_5)

    times_9 = [0.0, 0.5, 1.0, 1.5, 2.0, 2.5, 3.0, 3.5, 4.0]
    t9_acc = b.add_scalars_float(times_9)

    # Joint_Root (node 2): smooth yaw sway +/- 28 deg using LINEAR
    root_rots = [
        quat_from_axis_angle(0, 1, 0, math.radians(a)) for a in [0.0, 28.0, 0.0, -28.0, 0.0]
    ]
    acc_root_rot = b.add_vec_floats(root_rots, "VEC4")

    # Joint_Mid (node 3): CUBICSPLINE smooth spine bend around Z axis (+/- 26 deg)
    # CUBICSPLINE output packs [inTangent, value, outTangent] per keyframe (3 * N VEC4s)
    mid_angles = [0.0, 26.0, 0.0, -26.0, 0.0]
    mid_cubic = []
    for a in mid_angles:
        q = quat_from_axis_angle(0, 0, 1, math.radians(a))
        mid_cubic.append((0.0, 0.0, 0.0, 0.0))  # in-tangent
        mid_cubic.append(q)                     # value
        mid_cubic.append((0.0, 0.0, 0.0, 0.0))  # out-tangent
    acc_mid_rot = b.add_vec_floats(mid_cubic, "VEC4")

    # Joint_Upper (node 4): pronounced sweeping bend around Z & X (+/- 38 deg) using LINEAR
    upper_rots = []
    for t in times_9:
        phase = (t / 4.0) * math.tau
        qz = quat_from_axis_angle(0, 0, 1, math.radians(36.0 * math.sin(phase)))
        qx = quat_from_axis_angle(1, 0, 0, math.radians(18.0 * math.cos(phase)))
        upper_rots.append(quat_normalize(quat_mul(qz, qx)))
    acc_upper_rot = b.add_vec_floats(upper_rots, "VEC4")

    # Joint_Tip (node 5): lively waving wrist (+/- 44 deg) using LINEAR
    tip_rots = []
    for t in times_9:
        phase = (t / 4.0) * math.tau
        qz = quat_from_axis_angle(0, 0, 1, math.radians(44.0 * math.sin(phase + 0.6)))
        qy = quat_from_axis_angle(0, 1, 0, math.radians(30.0 * math.sin(phase * 2.0)))
        tip_rots.append(quat_normalize(quat_mul(qy, qz)))
    acc_tip_rot = b.add_vec_floats(tip_rots, "VEC4")

    # Gyro_Outer (node 6): continuous full 360-degree precession over 4.0s + subtle vertical bob
    outer_rots = []
    outer_trans = []
    for t in times_9:
        phase = (t / 4.0) * math.tau
        qy = quat_from_axis_angle(0, 1, 0, phase)
        qx = quat_from_axis_angle(1, 0, 0, math.radians(24.0))
        outer_rots.append(quat_normalize(quat_mul(qy, qx)))
        outer_trans.append((0.0, 1.55 + 0.14 * math.sin(phase), 0.0))
    acc_outer_rot = b.add_vec_floats(outer_rots, "VEC4")
    acc_outer_trans = b.add_vec_floats(outer_trans, "VEC3")

    # Gyro_Inner (node 7, child of Gyro_Outer): counter-rotates 2 full turns in 4.0s around X+Z
    inner_rots = []
    for t in times_9:
        phase = (t / 4.0) * math.tau * 2.0
        qx = quat_from_axis_angle(1, 0, 0, math.radians(90.0) + phase)
        inner_rots.append(quat_normalize(qx))
    acc_inner_rot = b.add_vec_floats(inner_rots, "VEC4")

    # Energy_Orb (node 8, child of Gyro_Inner): STEP heartbeat scale pulse (1.0 -> 1.32 -> 0.88 -> 1.32 -> 1.0)
    orb_scales = [
        (1.0, 1.0, 1.0),
        (1.32, 1.32, 1.32),
        (0.88, 0.88, 0.88),
        (1.32, 1.32, 1.32),
        (1.0, 1.0, 1.0),
    ]
    acc_orb_scale = b.add_vec_floats(orb_scales, "VEC3")

    samplers = [
        {"input": t5_acc, "interpolation": "LINEAR", "output": acc_root_rot},        # 0
        {"input": t5_acc, "interpolation": "CUBICSPLINE", "output": acc_mid_rot},    # 1
        {"input": t9_acc, "interpolation": "LINEAR", "output": acc_upper_rot},       # 2
        {"input": t9_acc, "interpolation": "LINEAR", "output": acc_tip_rot},         # 3
        {"input": t9_acc, "interpolation": "LINEAR", "output": acc_outer_rot},       # 4
        {"input": t9_acc, "interpolation": "LINEAR", "output": acc_outer_trans},     # 5
        {"input": t9_acc, "interpolation": "LINEAR", "output": acc_inner_rot},       # 6
        {"input": t5_acc, "interpolation": "STEP", "output": acc_orb_scale},         # 7
    ]
    channels = [
        {"sampler": 0, "target": {"node": 2, "path": "rotation"}},
        {"sampler": 1, "target": {"node": 3, "path": "rotation"}},
        {"sampler": 2, "target": {"node": 4, "path": "rotation"}},
        {"sampler": 3, "target": {"node": 5, "path": "rotation"}},
        {"sampler": 4, "target": {"node": 6, "path": "rotation"}},
        {"sampler": 5, "target": {"node": 6, "path": "translation"}},
        {"sampler": 6, "target": {"node": 7, "path": "rotation"}},
        {"sampler": 7, "target": {"node": 8, "path": "scale"}},
    ]
    b.animations.append({"name": "ShowcaseLoop", "samplers": samplers, "channels": channels})

    # Scene root nodes: Pedestal(0), SkinnedRobotArm(1), Joint_Root(2), Gyro_Outer(6)
    total_bytes = b.write_glb(OUT_PATH, root_nodes=[0, 1, 2, 6])
    print(
        f"Generated {OUT_PATH} ({total_bytes} bytes): "
        f"{len(b.meshes)} meshes, {len(b.nodes)} nodes, {len(b.skins)} skin (4 joints), "
        f"{len(b.animations)} animation ({len(channels)} channels, 4.0s loop)."
    )


if __name__ == "__main__":
    main()
