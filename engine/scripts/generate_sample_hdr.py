#!/usr/bin/env python3
"""Generate a compact studio-sunset Radiance .hdr (RGBE RLE) equirectangular environment map."""
import math
import os


def rgb_to_rgbe(r, g, b):
    r = max(0.0, r)
    g = max(0.0, g)
    b = max(0.0, b)
    v = max(r, g, b)
    if v < 1e-32:
        return (0, 0, 0, 0)
    m, e = math.frexp(v)
    s = (m * 256.0) / v
    return (
        min(255, max(0, int(r * s))),
        min(255, max(0, int(g * s))),
        min(255, max(0, int(b * s))),
        min(255, max(1, e + 128)),
    )


def encode_rle_channel(vals):
    out = bytearray()
    n = len(vals)
    i = 0
    while i < n:
        run = 1
        while i + run < n and run < 127 and vals[i + run] == vals[i]:
            run += 1
        if run >= 4:
            out.append(128 + run)
            out.append(vals[i])
            i += run
        else:
            start = i
            lit = 0
            while i < n and lit < 128:
                nr = 1
                while i + nr < n and nr < 4 and vals[i + nr] == vals[i]:
                    nr += 1
                if nr >= 4 and lit > 0:
                    break
                i += 1
                lit += 1
            out.append(lit)
            out.extend(vals[start : start + lit])
    return out


def generate_studio_sunset_hdr(out_path, width=256, height=128):
    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    # Warm golden-hour studio sky + deep twilight zenith + warm key sun + cool rim softbox
    sun_dir = (0.58, 0.34, 0.74)
    sl = math.sqrt(sum(c * c for c in sun_dir))
    sun_dir = tuple(c / sl for c in sun_dir)

    rim_dir = (-0.75, 0.45, -0.48)
    rl = math.sqrt(sum(c * c for c in rim_dir))
    rim_dir = tuple(c / rl for c in rim_dir)

    out = bytearray(f"#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y {height} +X {width}\n".encode("ascii"))

    for y in range(height):
        v = (y + 0.5) / height
        theta = v * math.pi
        sin_t = math.sin(theta)
        cos_t = math.cos(theta)

        row_ch = [bytearray(width) for _ in range(4)]
        for x in range(width):
            u = (x + 0.5) / width
            phi = (u - 0.5) * (2.0 * math.pi)
            dx = sin_t * math.cos(phi)
            dy = cos_t
            dz = sin_t * math.sin(phi)

            if dy >= 0.0:
                t = dy ** 0.52
                # Warm golden horizon -> rich twilight royal blue zenith
                r = 0.92 * (1.0 - t) + 0.06 * t
                g = 0.52 * (1.0 - t) + 0.14 * t
                b = 0.28 * (1.0 - t) + 0.36 * t
            else:
                t = (-dy) ** 0.45
                r = 0.36 * (1.0 - t) + 0.05 * t
                g = 0.22 * (1.0 - t) + 0.05 * t
                b = 0.14 * (1.0 - t) + 0.06 * t

            sun_cos = max(0.0, dx * sun_dir[0] + dy * sun_dir[1] + dz * sun_dir[2])
            halo = (sun_cos ** 18.0) * 1.4
            disc = 14.0 if sun_cos > 0.996 else (14.0 * ((sun_cos - 0.991) / 0.005) ** 2 if sun_cos > 0.991 else 0.0)
            r += halo * 1.0 + disc * 1.0
            g += halo * 0.62 + disc * 0.84
            b += halo * 0.28 + disc * 0.58

            rim_cos = max(0.0, dx * rim_dir[0] + dy * rim_dir[1] + dz * rim_dir[2])
            softbox = (rim_cos ** 14.0) * 1.6
            r += softbox * 0.32
            g += softbox * 0.68
            b += softbox * 1.0

            rgbe = rgb_to_rgbe(r, g, b)
            for c in range(4):
                row_ch[c][x] = rgbe[c]

        out.extend([2, 2, (width >> 8) & 0xFF, width & 0xFF])
        for c in range(4):
            out.extend(encode_rle_channel(row_ch[c]))

    with open(out_path, "wb") as f:
        f.write(out)
    print(f"Generated {out_path} ({len(out)} bytes, {width}x{height})")


if __name__ == "__main__":
    repo = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    generate_studio_sunset_hdr(os.path.join(repo, "engine", "assets", "env", "studio_sunset.hdr"))
