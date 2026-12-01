#!/usr/bin/env python3
"""
生成标准 glTF 2.0 二进制示例资产 assets/models/pbr_showcase.glb：
- 4 个带层次 TRS 变换的 3D 节点（石材展台、高精度金属圆环、悬浮阴影投射球体、翡翠发光方碑）
- 共 900+ 三角形（可切分为 15+ 真实 Meshlet 簇，用于验证多簇 Task+Mesh 管线与真实三角网格 BLAS 光追）
- 内嵌 8 张真实 zlib 压缩 PNG 贴图（4 套 Albedo + 4 套 MetallicRoughness-Emissive）
"""
import json
import math
import os
import struct
import zlib


def make_png_rgba(width, height, rgba_bytes):
    def chunk(tag, data):
        crc = zlib.crc32(tag + data) & 0xFFFFFFFF
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", crc)

    raw = bytearray()
    stride = width * 4
    for y in range(height):
        raw.append(0)  # Filter type 0 (None)
        raw.extend(rgba_bytes[y * stride : (y + 1) * stride])
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    idat = zlib.compress(bytes(raw), level=6)
    return (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", ihdr)
        + chunk(b"IDAT", idat)
        + chunk(b"IEND", b"")
    )


def build_pbr_png_pair(mat_id, dim=32):
    alb = bytearray(dim * dim * 4)
    mr = bytearray(dim * dim * 4)
    for y in range(dim):
        for x in range(dim):
            u = x / dim
            v = y / dim
            off = (y * dim + x) * 4
            if mat_id == 0:  # Warm ivory stone
                vein = 0.5 + 0.5 * math.sin((u * 6.0 + v * 4.0) * math.pi)
                alb[off + 0] = int(218 + 24 * vein)
                alb[off + 1] = int(210 + 22 * vein)
                alb[off + 2] = int(196 + 20 * vein)
                alb[off + 3] = 255
                mr[off + 0] = 0
                mr[off + 1] = int(140 + 40 * (1.0 - vein))
                mr[off + 2] = 20
                mr[off + 3] = 255
            elif mat_id == 1:  # Brushed solar gold
                brush = 0.5 + 0.5 * math.sin(v * 24.0 * math.pi)
                alb[off + 0] = 250
                alb[off + 1] = int(196 + 28 * brush)
                alb[off + 2] = int(76 + 24 * brush)
                alb[off + 3] = 255
                mr[off + 0] = 0
                mr[off + 1] = int(68 + 34 * brush)
                mr[off + 2] = 242
                mr[off + 3] = 255
            elif mat_id == 2:  # Cobalt glazed ceramic
                tile = ((x // 8) + (y // 8)) & 1
                grout = (x % 8 == 0) or (y % 8 == 0)
                if grout:
                    alb[off : off + 4] = bytes([70, 92, 130, 255])
                    mr[off : off + 4] = bytes([0, 210, 15, 255])
                else:
                    alb[off : off + 4] = bytes([88, 136, 224, 255] if tile else [68, 114, 206, 255])
                    mr[off : off + 4] = bytes([0, 96, 40, 255])
            else:  # Emerald emissive circuit
                grid = (x % 8 == 4) or (y % 8 == 4)
                alb[off : off + 4] = bytes([72, 245, 178, 255] if grid else [38, 128, 102, 255])
                mr[off : off + 4] = bytes([230 if grid else 16, 105, 195, 255])
    return make_png_rgba(dim, dim, alb), make_png_rgba(dim, dim, mr)


def make_torus(major_r=0.95, minor_r=0.34, seg_u=24, seg_v=12):
    pos, norm, uv, idx = [], [], [], []
    for i in range(seg_u + 1):
        u = i / seg_u
        theta = u * 2.0 * math.pi
        ct, st = math.cos(theta), math.sin(theta)
        for j in range(seg_v + 1):
            v = j / seg_v
            phi = v * 2.0 * math.pi
            cp, sp = math.cos(phi), math.sin(phi)
            r = major_r + minor_r * cp
            x, y, z = r * ct, minor_r * sp, r * st
            nx, ny, nz = cp * ct, sp, cp * st
            pos.extend([x, y, z])
            norm.extend([nx, ny, nz])
            uv.extend([u * 3.0, v * 2.0])
    ring = seg_v + 1
    for i in range(seg_u):
        for j in range(seg_v):
            a = i * ring + j
            b = (i + 1) * ring + j
            c = (i + 1) * ring + (j + 1)
            d = i * ring + (j + 1)
            idx.extend([a, d, b, b, d, c])
    return pos, norm, uv, idx


def make_uv_sphere(radius=0.75, seg_u=16, seg_v=10):
    pos, norm, uv, idx = [], [], [], []
    for j in range(seg_v + 1):
        v = j / seg_v
        phi = v * math.pi
        sp, cp = math.sin(phi), math.cos(phi)
        for i in range(seg_u + 1):
            u = i / seg_u
            theta = u * 2.0 * math.pi
            ct, st = math.cos(theta), math.sin(theta)
            nx, ny, nz = sp * ct, cp, sp * st
            pos.extend([radius * nx, radius * ny, radius * nz])
            norm.extend([nx, ny, nz])
            uv.extend([u * 2.0, v])
    ring = seg_u + 1
    for j in range(seg_v):
        for i in range(seg_u):
            a = j * ring + i
            b = (j + 1) * ring + i
            c = (j + 1) * ring + (i + 1)
            d = j * ring + (i + 1)
            if j > 0:
                idx.extend([a, c, b])
            if j < seg_v - 1:
                idx.extend([a, d, c])
    return pos, norm, uv, idx


def make_box(sx, sy, sz):
    hx, hy, hz = sx * 0.5, sy * 0.5, sz * 0.5
    faces = [
        ((0, 0, 1), [(-hx, -hy, hz), (hx, -hy, hz), (hx, hy, hz), (-hx, hy, hz)]),
        ((0, 0, -1), [(hx, -hy, -hz), (-hx, -hy, -hz), (-hx, hy, -hz), (hx, hy, -hz)]),
        ((1, 0, 0), [(hx, -hy, hz), (hx, -hy, -hz), (hx, hy, -hz), (hx, hy, hz)]),
        ((-1, 0, 0), [(-hx, -hy, -hz), (-hx, -hy, hz), (-hx, hy, hz), (-hx, hy, -hz)]),
        ((0, 1, 0), [(-hx, hy, hz), (hx, hy, hz), (hx, hy, -hz), (-hx, hy, -hz)]),
        ((0, -1, 0), [(-hx, -hy, -hz), (hx, -hy, -hz), (hx, -hy, hz), (-hx, -hy, hz)]),
    ]
    uvs = [(0, 1), (1, 1), (1, 0), (0, 0)]
    pos, norm, uv, idx = [], [], [], []
    for f_i, (n, verts) in enumerate(faces):
        base = f_i * 4
        for v_i, p in enumerate(verts):
            pos.extend(p)
            norm.extend(n)
            uv.extend(uvs[v_i])
        idx.extend([base + 0, base + 1, base + 2, base + 0, base + 2, base + 3])
    return pos, norm, uv, idx


def main():
    repo_root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    out_path = os.path.join(repo_root, "assets", "models", "pbr_showcase.glb")
    os.makedirs(os.path.dirname(out_path), exist_ok=True)

    bin_buf = bytearray()
    buffer_views = []
    accessors = []
    images = []
    textures = []
    materials = []

    def append_bv(raw_bytes):
        while len(bin_buf) % 4 != 0:
            bin_buf.append(0)
        off = len(bin_buf)
        bin_buf.extend(raw_bytes)
        bv_idx = len(buffer_views)
        buffer_views.append({"buffer": 0, "byteOffset": off, "byteLength": len(raw_bytes)})
        return bv_idx

    def append_accessor(bv_idx, comp_type, count, type_str, min_v=None, max_v=None):
        acc = {
            "bufferView": bv_idx,
            "componentType": comp_type,
            "count": count,
            "type": type_str,
        }
        if min_v is not None:
            acc["min"] = min_v
        if max_v is not None:
            acc["max"] = max_v
        idx = len(accessors)
        accessors.append(acc)
        return idx

    # 4 PBR materials with embedded PNG albedo + metallicRoughness textures
    mat_specs = [
        ("IvoryStonePedestal", [1.0, 0.98, 0.94, 1.0], 0.15, 0.85, [0.0, 0.0, 0.0]),
        ("SolarGoldTorus", [1.0, 0.88, 0.52, 1.0], 0.95, 0.45, [0.0, 0.0, 0.0]),
        ("CobaltCeramicSphere", [0.92, 0.96, 1.0, 1.0], 0.25, 0.65, [0.0, 0.0, 0.0]),
        ("EmeraldCircuitObelisk", [0.85, 1.0, 0.92, 1.0], 0.80, 0.60, [0.35, 0.85, 0.55]),
    ]
    for m_i, (name, bcf, mf, rf, ef) in enumerate(mat_specs):
        alb_png, mr_png = build_pbr_png_pair(m_i, 32)
        bv_alb = append_bv(alb_png)
        bv_mr = append_bv(mr_png)
        img_alb = len(images)
        images.append({"bufferView": bv_alb, "mimeType": "image/png"})
        img_mr = len(images)
        images.append({"bufferView": bv_mr, "mimeType": "image/png"})
        tex_alb = len(textures)
        textures.append({"source": img_alb})
        tex_mr = len(textures)
        textures.append({"source": img_mr})
        materials.append(
            {
                "name": name,
                "pbrMetallicRoughness": {
                    "baseColorFactor": bcf,
                    "metallicFactor": mf,
                    "roughnessFactor": rf,
                    "baseColorTexture": {"index": tex_alb},
                    "metallicRoughnessTexture": {"index": tex_mr},
                },
                "emissiveFactor": ef,
            }
        )

    mesh_defs = [
        ("PedestalPlaza", make_box(12.0, 0.8, 12.0), 0),
        ("GoldTorus", make_torus(1.05, 0.36, 24, 12), 1),
        ("ShadowCasterSphere", make_uv_sphere(0.78, 16, 10), 2),
        ("EmeraldObelisk", make_box(0.85, 2.1, 0.85), 3),
    ]
    meshes = []
    for name, (pos, norm, uv, idx), mat_i in mesh_defs:
        vc = len(pos) // 3
        xs = pos[0::3]
        ys = pos[1::3]
        zs = pos[2::3]
        bv_p = append_bv(struct.pack(f"<{len(pos)}f", *pos))
        bv_n = append_bv(struct.pack(f"<{len(norm)}f", *norm))
        bv_u = append_bv(struct.pack(f"<{len(uv)}f", *uv))
        bv_i = append_bv(struct.pack(f"<{len(idx)}I", *idx))
        acc_p = append_accessor(bv_p, 5126, vc, "VEC3", [min(xs), min(ys), min(zs)], [max(xs), max(ys), max(zs)])
        acc_n = append_accessor(bv_n, 5126, vc, "VEC3")
        acc_u = append_accessor(bv_u, 5126, vc, "VEC2")
        acc_i = append_accessor(bv_i, 5125, len(idx), "SCALAR")
        meshes.append(
            {
                "name": name,
                "primitives": [
                    {
                        "attributes": {"POSITION": acc_p, "NORMAL": acc_n, "TEXCOORD_0": acc_u},
                        "indices": acc_i,
                        "material": mat_i,
                    }
                ],
            }
        )

    # Hierarchical nodes with TRS (including rotation on the torus!)
    rot_x35 = [math.sin(math.radians(35.0) * 0.5), 0.0, 0.0, math.cos(math.radians(35.0) * 0.5)]
    nodes = [
        {"name": "ShowcaseRoot", "children": [1, 2, 3, 4]},
        {"name": "PedestalNode", "mesh": 0, "translation": [0.0, -0.55, 0.0]},
        {"name": "GoldTorusNode", "mesh": 1, "translation": [0.0, 0.95, 0.0], "rotation": rot_x35},
        {"name": "ShadowSphereNode", "mesh": 2, "translation": [1.05, 2.75, 1.35]},
        {"name": "EmeraldObeliskNode", "mesh": 3, "translation": [-2.35, 0.85, 1.55]},
    ]

    while len(bin_buf) % 4 != 0:
        bin_buf.append(0)

    gltf = {
        "asset": {"version": "2.0", "generator": "rhi/scripts/generate_sample_gltf.py"},
        "scene": 0,
        "scenes": [{"name": "PbrShowcaseScene", "nodes": [0]}],
        "nodes": nodes,
        "meshes": meshes,
        "materials": materials,
        "textures": textures,
        "images": images,
        "accessors": accessors,
        "bufferViews": buffer_views,
        "buffers": [{"byteLength": len(bin_buf)}],
    }

    json_bytes = json.dumps(gltf, separators=(",", ":")).encode("utf-8")
    while len(json_bytes) % 4 != 0:
        json_bytes += b" "

    total_len = 12 + 8 + len(json_bytes) + 8 + len(bin_buf)
    glb = bytearray()
    glb.extend(struct.pack("<III", 0x46546C67, 2, total_len))
    glb.extend(struct.pack("<II", len(json_bytes), 0x4E4F534A))
    glb.extend(json_bytes)
    glb.extend(struct.pack("<II", len(bin_buf), 0x004E4942))
    glb.extend(bin_buf)

    with open(out_path, "wb") as f:
        f.write(glb)
    total_tris = sum(len(m[1][3]) // 3 for m in mesh_defs)
    print(f"Generated {out_path} ({len(glb)} bytes, {len(meshes)} meshes, {total_tris} tris, {len(images)} PNG textures)")


if __name__ == "__main__":
    main()
