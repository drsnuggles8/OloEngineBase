"""Generate KESTREL's procedural alpine conifer meshes and textures.

Writes into this directory:
  - Conifers.mtl
  - ConiferBark.png  (256x256 RGBA8)
  - SpruceBough.png  (512x512 RGBA8, RGB-dilated feathery needle spray)
  - LarchBough.png   (512x512 RGBA8, RGB-dilated feathery needle spray)
  - PineBough.png    (512x512 RGBA8, RGB-dilated feathery needle spray)
  - Spruce.obj       (tall stately tiered alpine spruce spire)
  - Larch.obj        (airy feathery golden-olive alpine larch)
  - Pine.obj         (rounded-tufted Swiss stone / Scots pine with exposed trunk)

Every OBJ is unit-height (Y in [0, 1]) with smooth crown-dome normals (vn),
clean UVs (vt), and two submeshes: Bark + <Species>Foliage.
Note on UV V orientation: OloEngine's OBJ loader flips V (1 - v) and stbi
flips PNG vertically on load, so vt u 0 maps to PNG row 0 (tip of the bough)
and vt u 1 maps to PNG row H-1 (inner stem / dark core).

Run from the repo root:
    python OloEditor/KestrelProject/Assets/Models/Conifers/generate.py
"""

from __future__ import annotations

import math
import pathlib
import random
import struct
import zlib

HERE = pathlib.Path(__file__).resolve().parent


def write_png_rgba(path: pathlib.Path, width: int, height: int, rgba: bytearray) -> None:
    """Write an 8-bit RGBA PNG without third-party dependencies."""
    raw = bytearray()
    stride = width * 4
    for y in range(height):
        raw.append(0)
        row_start = y * stride
        raw.extend(rgba[row_start : row_start + stride])

    def chunk(tag: bytes, payload: bytes) -> bytes:
        crc = zlib.crc32(tag + payload) & 0xFFFFFFFF
        return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", crc)

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    png = (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", ihdr)
        + chunk(b"IDAT", zlib.compress(bytes(raw), level=6))
        + chunk(b"IEND", b"")
    )
    path.write_bytes(png)


def clamp(v: float, lo: float = 0.0, hi: float = 1.0) -> float:
    return lo if v < lo else (hi if v > hi else v)


def lerp(a: float, b: float, t: float) -> float:
    return a + (b - a) * t


def smoothstep(edge0: float, edge1: float, x: float) -> float:
    denom = edge1 - edge0
    if abs(denom) < 1e-6:
        return 1.0 if x >= edge0 else 0.0
    t = clamp((x - edge0) / denom)
    return t * t * (3.0 - 2.0 * t)


def hash2(ix: int, iy: int, seed: int) -> float:
    n = (ix * 374761393 + iy * 668265263 + seed * 1442695041) & 0xFFFFFFFF
    n = ((n ^ (n >> 13)) * 1274126177) & 0xFFFFFFFF
    return ((n ^ (n >> 16)) & 0xFFFFFF) / float(0x1000000)


def value_noise(x: float, y: float, seed: int) -> float:
    ix = math.floor(x)
    iy = math.floor(y)
    fx = x - ix
    fy = y - iy
    ux = fx * fx * (3.0 - 2.0 * fx)
    uy = fy * fy * (3.0 - 2.0 * fy)
    a = hash2(ix, iy, seed)
    b = hash2(ix + 1, iy, seed)
    c = hash2(ix, iy + 1, seed)
    d = hash2(ix + 1, iy + 1, seed)
    return lerp(lerp(a, b, ux), lerp(c, d, ux), uy)


def fbm(x: float, y: float, seed: int, octaves: int = 3) -> float:
    total = 0.0
    amp = 0.5
    freq = 1.0
    norm = 0.0
    for i in range(octaves):
        total += value_noise(x * freq, y * freq, seed + i * 97) * amp
        norm += amp
        amp *= 0.5
        freq *= 2.03
    return total / max(norm, 1e-6)


def generate_bark_texture(path: pathlib.Path, size: int = 256) -> None:
    """Warm alpine conifer bark with vertical furrows and subtle plate variation."""
    rgba = bytearray(size * size * 4)
    for y in range(size):
        v = y / float(size)
        for x in range(size):
            u = x / float(size)
            # Tileable angular coordinate for horizontal wrap
            ang = u * 2.0 * math.pi
            cx = math.cos(ang) * 2.4 + 3.0
            cz = math.sin(ang) * 2.4 + 3.0
            furrow = fbm(cx * 3.8, v * 5.0, 101, 3)
            fine = fbm(cx * 9.0, v * 16.0, 211, 2)
            ridge = smoothstep(0.28, 0.74, furrow * 0.76 + fine * 0.24)
            # Warm reddish-brown alpine bark (Pinus / Picea), slightly darker at base
            base_ao = lerp(0.76, 1.0, smoothstep(0.0, 0.25, 1.0 - v))
            r = lerp(0.16, 0.42, ridge) * base_ao
            g = lerp(0.11, 0.27, ridge) * base_ao
            b = lerp(0.08, 0.18, ridge) * base_ao
            idx = (y * size + x) * 4
            rgba[idx + 0] = int(clamp(r) * 255.0 + 0.5)
            rgba[idx + 1] = int(clamp(g) * 255.0 + 0.5)
            rgba[idx + 2] = int(clamp(b) * 255.0 + 0.5)
            rgba[idx + 3] = 255
    write_png_rgba(path, size, size, rgba)


def dilate_rgb(rgba: bytearray, width: int, height: int, passes: int = 12) -> None:
    """Bleed opaque needle RGB into transparent margin so mip/bilinear filtering stays clean."""
    filled = bytearray(1 if rgba[i * 4 + 3] >= 128 else 0 for i in range(width * height))
    for _ in range(passes):
        src = bytes(rgba)
        prev_filled = bytes(filled)
        changed = False
        for y in range(height):
            y0 = max(0, y - 1)
            y1 = min(height - 1, y + 1)
            row_offset = y * width
            for x in range(width):
                pix = row_offset + x
                if prev_filled[pix]:
                    continue
                r_sum = g_sum = b_sum = count = 0
                for ny in range(y0, y1 + 1):
                    nrow = ny * width
                    for nx in range(max(0, x - 1), min(width - 1, x + 1) + 1):
                        if prev_filled[nrow + nx]:
                            nidx = (nrow + nx) * 4
                            r_sum += src[nidx]
                            g_sum += src[nidx + 1]
                            b_sum += src[nidx + 2]
                            count += 1
                if count > 0:
                    idx = pix * 4
                    rgba[idx + 0] = r_sum // count
                    rgba[idx + 1] = g_sum // count
                    rgba[idx + 2] = b_sum // count
                    filled[pix] = 1
                    changed = True
        if not changed:
            break


def generate_bough_texture(
    path: pathlib.Path,
    *,
    seed: int,
    core_rgb: tuple[float, float, float],
    mid_rgb: tuple[float, float, float],
    tip_rgb: tuple[float, float, float],
    frost_rgb: tuple[float, float, float],
    frost_amount: float,
    lobe_count: float,
    needle_freq: float,
    width_bias: float,
    size: int = 512,
) -> float:
    """Generate a feathery conifer bough spray (v=0 outer tip, v=1 inner stem/core).

    Designed so:
      - Inner base (v near 1) is solid deep-shadowed evergreen core (strong crown AO).
      - Mid-to-outer spray (v from 0.8 -> 0.05) fans into serrated feathery needle sub-shoots.
      - Outer needle tips carry rich sunlit alpine foliage hue with only subtle rim frost
        (no noisy white snow polka-dots that wash out evergreen chroma at strategy distance).
      - Opaque fraction is ~65-72% at alpha=0.5 (well above OloEngine's alpha-coverage floor).
    """
    rgba = bytearray(size * size * 4)
    opaque_px = 0
    for y in range(size):
        # y=0 is v=0 (outer bough tip), y=size-1 is v=1 (inner stem/core)
        v = y / float(size - 1)
        for x in range(size):
            u = x / float(size - 1)
            dx = (u - 0.5) * 2.0  # -1..1 across bough width
            adx = abs(dx)

            # Broad, lush feathery bough envelope: tapers cleanly to a serrated tip at v=0,
            # widens broadly across the mid-bough, stays full toward the inner core (v=1).
            tip_taper = smoothstep(0.015, 0.34, v)
            base_full = lerp(0.84, 1.0, smoothstep(0.55, 0.96, v))
            envelope = (0.18 + width_bias * math.pow(tip_taper, 0.65)) * base_full

            # Feathery lateral branchlets sweeping outward toward the tip (chevron angle)
            chevron = v * lobe_count - adx * 1.45
            shoot_wave = 0.5 + 0.5 * math.sin(chevron * 2.0 * math.pi + fbm(u * 4.0, v * 4.0, seed + 13, 2) * 1.8)
            needle_grain = fbm(u * needle_freq + adx * 2.0, v * needle_freq * 0.72, seed + 29, 3)
            micro_tuft = fbm(u * needle_freq * 2.1, v * needle_freq * 1.6, seed + 53, 2)

            # Serrated feathery edge modulation
            serration = (shoot_wave * 0.24 + needle_grain * 0.20 + micro_tuft * 0.08) * (1.0 - 0.65 * smoothstep(0.75, 1.0, v))
            reach = envelope + serration - 0.14

            # Also break outer tip into 3 distinct leader shootlets
            tip_notch = smoothstep(0.0, 0.12, v - 0.025 - 0.045 * math.sin(dx * 5.0 * math.pi) * (1.0 - adx))
            edge_dist = reach - adx
            # Keep solid core near inner stem so top-down views never look hollow
            core_solid = smoothstep(0.66, 0.90, v) * smoothstep(0.98, 0.72, adx)

            raw_alpha = max(smoothstep(-0.07, 0.06, edge_dist) * tip_notch, core_solid)
            # Subtle interior pinholes only near the outer fringe for feathery translucency
            fringe_mask = smoothstep(0.18, 0.78, adx / max(reach, 0.15)) * (1.0 - core_solid)
            pinhole = smoothstep(0.24, 0.48, needle_grain * 0.68 + shoot_wave * 0.32)
            alpha = clamp(raw_alpha * lerp(1.0, pinhole, fringe_mask * 0.45))

            if alpha >= 0.5:
                opaque_px += 1

            # Rich painterly shading baked into the bough (in sRGB texture space):
            # 1) Strong crown-depth AO: dark shadowed interior (v->1) -> luminous outer tips (v->0)
            depth_t = 1.0 - v
            radial_t = clamp(adx / max(envelope, 0.2))
            light_grad = clamp(depth_t * 0.66 + radial_t * 0.22 + shoot_wave * 0.18 + (needle_grain - 0.5) * 0.26)

            # Two-stop rich evergreen gradient (core -> mid -> sunlit tip)
            if light_grad < 0.52:
                t = light_grad / 0.52
                r = lerp(core_rgb[0], mid_rgb[0], t)
                g = lerp(core_rgb[1], mid_rgb[1], t)
                b = lerp(core_rgb[2], mid_rgb[2], t)
            else:
                t = (light_grad - 0.52) / 0.48
                r = lerp(mid_rgb[0], tip_rgb[0], t)
                g = lerp(mid_rgb[1], tip_rgb[1], t)
                b = lerp(mid_rgb[2], tip_rgb[2], t)

            # Subtle dark woody stem tapering naturally along center spine near base
            stem_width = lerp(0.015, 0.055, smoothstep(0.25, 0.98, v))
            stem_mask = smoothstep(stem_width, 0.0, adx) * smoothstep(0.28, 0.92, v)
            r = lerp(r, 0.16, stem_mask * 0.50)
            g = lerp(g, 0.11, stem_mask * 0.50)
            b = lerp(b, 0.08, stem_mask * 0.50)

            # Delicate rim frost / sunlit specular dew ONLY on outer shoot crests (subtle, never polka-dots!)
            crest = smoothstep(0.58, 0.92, shoot_wave * 0.55 + depth_t * 0.45) * smoothstep(0.45, 0.82, needle_grain)
            frost = clamp(crest * frost_amount)
            r = lerp(r, frost_rgb[0], frost)
            g = lerp(g, frost_rgb[1], frost)
            b = lerp(b, frost_rgb[2], frost)

            # Fine needle bristle contrast
            bristle = lerp(0.86, 1.12, micro_tuft)
            idx = (y * size + x) * 4
            if alpha >= 0.25:
                rgba[idx + 0] = int(clamp(r * bristle) * 255.0 + 0.5)
                rgba[idx + 1] = int(clamp(g * bristle) * 255.0 + 0.5)
                rgba[idx + 2] = int(clamp(b * bristle) * 255.0 + 0.5)
            else:
                rgba[idx + 0] = 0
                rgba[idx + 1] = 0
                rgba[idx + 2] = 0
            rgba[idx + 3] = int(alpha * 255.0 + 0.5)

    dilate_rgb(rgba, size, size, passes=16)
    write_png_rgba(path, size, size, rgba)
    return opaque_px / float(size * size)


class MeshBuilder:
    """Clean OBJ builder with separate vertex, UV, and normal pools per submesh."""

    def __init__(self) -> None:
        self.positions: list[tuple[float, float, float]] = []
        self.uvs: list[tuple[float, float]] = []
        self.normals: list[tuple[float, float, float]] = []
        self.groups: dict[str, list[tuple[tuple[int, int, int], tuple[int, int, int], tuple[int, int, int]]]] = {}

    def add_v(self, x: float, y: float, z: float) -> int:
        self.positions.append((x, y, z))
        return len(self.positions)

    def add_vt(self, u: float, v: float) -> int:
        self.uvs.append((u, v))
        return len(self.uvs)

    def add_vn(self, nx: float, ny: float, nz: float) -> int:
        length = math.sqrt(nx * nx + ny * ny + nz * nz)
        if length < 1e-6:
            nx, ny, nz = 0.0, 1.0, 0.0
        else:
            nx, ny, nz = nx / length, ny / length, nz / length
        self.normals.append((nx, ny, nz))
        return len(self.normals)

    def add_tri(
        self,
        material: str,
        a: tuple[int, int, int],
        b: tuple[int, int, int],
        c: tuple[int, int, int],
    ) -> None:
        self.groups.setdefault(material, []).append((a, b, c))

    def add_quad(
        self,
        material: str,
        a: tuple[int, int, int],
        b: tuple[int, int, int],
        c: tuple[int, int, int],
        d: tuple[int, int, int],
    ) -> None:
        self.add_tri(material, a, b, c)
        self.add_tri(material, a, c, d)

    def write_obj(self, path: pathlib.Path, mtllib: str) -> int:
        lines = [
            f"# KESTREL procedural conifer ({path.stem}) -- generated by generate.py",
            f"mtllib {mtllib}",
        ]
        for x, y, z in self.positions:
            lines.append(f"v {x:.5f} {y:.5f} {z:.5f}")
        for u, v in self.uvs:
            lines.append(f"vt {u:.5f} {v:.5f}")
        for nx, ny, nz in self.normals:
            lines.append(f"vn {nx:.5f} {ny:.5f} {nz:.5f}")

        tri_count = 0
        for material, tris in self.groups.items():
            lines.append(f"g {material}")
            lines.append(f"usemtl {material}")
            for a, b, c in tris:
                lines.append(
                    f"f {a[0]}/{a[1]}/{a[2]} {b[0]}/{b[1]}/{b[2]} {c[0]}/{c[1]}/{c[2]}"
                )
                tri_count += 1
        lines.append("")
        path.write_text("\n".join(lines), encoding="ascii")
        return tri_count


def add_trunk(
    mb: MeshBuilder,
    *,
    sides: int,
    base_r: float,
    mid_r: float,
    top_r: float,
    mid_y: float,
    top_y: float,
    lean_x: float,
    lean_z: float,
) -> None:
    """Tapered warm-brown conifer trunk with root flare (visible under lower boughs)."""
    rings_spec = [
        (0.0, base_r * 1.28, 0.0, 0.0, 1.0),
        (0.08, base_r, lean_x * 0.15, lean_z * 0.15, 0.85),
        (mid_y, mid_r, lean_x * 0.55, lean_z * 0.55, 0.45),
        (top_y, top_r, lean_x, lean_z, 0.0),
    ]
    rings: list[list[tuple[int, int, int]]] = []
    for y, r, ox, oz, v_coord in rings_spec:
        ring: list[tuple[int, int, int]] = []
        for s in range(sides + 1):
            a = (s % sides) * (2.0 * math.pi / sides)
            ca, sa = math.cos(a), math.sin(a)
            vi = mb.add_v(ox + r * ca, y, oz + r * sa)
            vti = mb.add_vt(s / float(sides), v_coord)
            vni = mb.add_vn(ca, 0.12, sa)
            ring.append((vi, vti, vni))
        rings.append(ring)

    for r_idx in range(len(rings) - 1):
        r0 = rings[r_idx]
        r1 = rings[r_idx + 1]
        for s in range(sides):
            mb.add_quad("Bark", r0[s], r0[s + 1], r1[s + 1], r1[s])


def add_crown_core(
    mb: MeshBuilder,
    material: str,
    *,
    y_bot: float,
    y_top: float,
    profile_fn,
    sides: int,
    stacks: int,
    lean_x: float,
    lean_z: float,
) -> None:
    """Shadowed inner foliage core so overhead views read lush and dense (never hollow)."""
    rings: list[list[tuple[int, int, int]]] = []
    for st in range(stacks + 1):
        t = st / float(stacks)
        y = lerp(y_bot, y_top, t)
        r = max(profile_fn(t) * 0.58, 0.012 if st < stacks else 0.004)
        ox = lean_x * y
        oz = lean_z * y
        # Map inner core to the dark shadowed inner-stem half of the bough texture (v in [0.58..0.94])
        v_coord = lerp(0.94, 0.58, t)
        ring: list[tuple[int, int, int]] = []
        for s in range(sides + 1):
            a = (s % sides) * (2.0 * math.pi / sides)
            ca, sa = math.cos(a), math.sin(a)
            vi = mb.add_v(ox + r * ca, y, oz + r * sa)
            vti = mb.add_vt(0.22 + 0.56 * ((s % 2) * 0.5 + 0.25 * (s / float(sides))), v_coord)
            # Strong outward crown-dome normals for clear sun vs shadow side relief
            vni = mb.add_vn(ca * 0.88, 0.26 + 0.30 * t, sa * 0.88)
            ring.append((vi, vti, vni))
        rings.append(ring)

    for st in range(stacks):
        r0 = rings[st]
        r1 = rings[st + 1]
        for s in range(sides):
            mb.add_quad(material, r0[s], r0[s + 1], r1[s + 1], r1[s])


def add_bough_frond(
    mb: MeshBuilder,
    material: str,
    *,
    origin: tuple[float, float, float],
    azimuth: float,
    length: float,
    half_width: float,
    droop: float,
    arch: float,
    y_norm: float,
    roll: float,
) -> None:
    """Sculpted 3D V-tented arched conifer bough frond (8 tris, full feathery bough UV).

    3 stations along the branch (root -> mid -> tip) x 3 across (left -> spine -> right)
    give genuine 3D thickness from both horizontal and steep 60-degree strategy angles,
    with feathery alpha-cutout edges from the bough texture.
    """
    ca, sa = math.cos(azimuth), math.sin(azimuth)
    # Outward radial direction and perpendicular tangent
    rx, rz = ca, sa
    tx, tz = -sa, ca
    ox, oy, oz = origin

    # Crown-dome normal tilted slightly toward the branch azimuth so sunlit side pops
    # strongly against the shadowed side of every tree even at 500 m distance.
    up_n = 0.20 + 0.36 * y_norm
    n_spine = mb.add_vn(rx * 0.86, up_n + 0.16, rz * 0.86)
    n_left = mb.add_vn(rx * 0.80 + tx * 0.34, up_n, rz * 0.80 + tz * 0.34)
    n_right = mb.add_vn(rx * 0.80 - tx * 0.34, up_n, rz * 0.80 - tz * 0.34)

    # 3 stations from inner root (v=0.96) -> mid arch (v=0.48) -> outer needle tip (v=0.02)
    stations = [
        (0.00, 0.00, 0.36, 0.00, 0.96),
        (0.54, arch - droop * 0.38, 1.00, half_width * 0.24, 0.48),
        (1.00, -droop, 0.56, half_width * 0.10, 0.02),
    ]

    grid: list[list[tuple[int, int, int]]] = []
    for s_frac, dy_center, w_scale, ridge_lift, v_coord in stations:
        dist = length * s_frac
        cx = ox + rx * dist
        cy = oy + dy_center
        cz = oz + rz * dist
        hw = half_width * w_scale

        # Slight per-frond roll so overlapping boughs feel organically grown
        roll_dy = math.sin(roll) * hw * 0.35

        v_left = mb.add_v(cx + tx * hw, cy - ridge_lift + roll_dy, cz + tz * hw)
        v_mid = mb.add_v(cx, cy + ridge_lift, cz)
        v_right = mb.add_v(cx - tx * hw, cy - ridge_lift - roll_dy, cz - tz * hw)

        vt_left = mb.add_vt(0.02, v_coord)
        vt_mid = mb.add_vt(0.50, v_coord)
        vt_right = mb.add_vt(0.98, v_coord)

        grid.append([
            (v_left, vt_left, n_left),
            (v_mid, vt_mid, n_spine),
            (v_right, vt_right, n_right),
        ])

    for i in range(2):
        # Left wing quad + right wing quad (front-facing upward/outward)
        mb.add_quad(material, grid[i][0], grid[i][1], grid[i + 1][1], grid[i + 1][0])
        mb.add_quad(material, grid[i][1], grid[i][2], grid[i + 1][2], grid[i + 1][1])


def add_spire_tuft(
    mb: MeshBuilder,
    material: str,
    *,
    base_y: float,
    tip_y: float,
    radius: float,
    lean_x: float,
    lean_z: float,
    planes: int = 3,
    rounded: bool = False,
) -> None:
    """Crisp crossed vertical leader plumes at the top of the tree (feathery spire or rounded tuft)."""
    cx0, cz0 = lean_x * base_y, lean_z * base_y
    cx1, cz1 = lean_x * tip_y, lean_z * tip_y
    mid_y = lerp(base_y, tip_y, 0.52)
    cxm, czm = lean_x * mid_y, lean_z * mid_y
    mid_r = radius * (1.12 if rounded else 0.62)
    top_r = radius * (0.58 if rounded else 0.14)

    for p in range(planes):
        ang = p * (math.pi / planes) + 0.25
        ca, sa = math.cos(ang), math.sin(ang)
        n_pos = mb.add_vn(ca * 0.72, 0.68, sa * 0.72)
        n_neg = mb.add_vn(-ca * 0.72, 0.68, -sa * 0.72)
        n_top = mb.add_vn(0.0, 1.0, 0.0)

        b_l = (mb.add_v(cx0 - ca * radius, base_y, cz0 - sa * radius), mb.add_vt(0.05, 0.94), n_neg)
        b_c = (mb.add_v(cx0, base_y, cz0), mb.add_vt(0.50, 0.94), n_top)
        b_r = (mb.add_v(cx0 + ca * radius, base_y, cz0 + sa * radius), mb.add_vt(0.95, 0.94), n_pos)

        m_l = (mb.add_v(cxm - ca * mid_r, mid_y, czm - sa * mid_r), mb.add_vt(0.05, 0.48), n_neg)
        m_c = (mb.add_v(cxm, mid_y, czm), mb.add_vt(0.50, 0.48), n_top)
        m_r = (mb.add_v(cxm + ca * mid_r, mid_y, czm + sa * mid_r), mb.add_vt(0.95, 0.48), n_pos)

        t_l = (mb.add_v(cx1 - ca * top_r, tip_y, cz1 - sa * top_r), mb.add_vt(0.18, 0.02), n_neg)
        t_c = (mb.add_v(cx1, tip_y, cz1), mb.add_vt(0.50, 0.02), n_top)
        t_r = (mb.add_v(cx1 + ca * top_r, tip_y, cz1 + sa * top_r), mb.add_vt(0.82, 0.02), n_pos)

        mb.add_quad(material, b_l, b_c, m_c, m_l)
        mb.add_quad(material, b_c, b_r, m_r, m_c)
        mb.add_quad(material, m_l, m_c, t_c, t_l)
        mb.add_quad(material, m_c, m_r, t_r, t_c)


def build_spruce(path: pathlib.Path) -> int:
    """Stately tall alpine Norway Spruce: layered drooping bough tiers, pointed spire."""
    rng = random.Random(20701)
    mb = MeshBuilder()
    lean_x, lean_z = 0.012, -0.008

    add_trunk(
        mb,
        sides=6,
        base_r=0.056,
        mid_r=0.036,
        top_r=0.010,
        mid_y=0.35,
        top_y=0.90,
        lean_x=lean_x,
        lean_z=lean_z,
    )

    def spruce_r(t: float) -> float:
        return 0.255 * math.pow(1.0 - t, 0.82)

    add_crown_core(
        mb,
        "SpruceFoliage",
        y_bot=0.14,
        y_top=0.92,
        profile_fn=spruce_r,
        sides=8,
        stacks=5,
        lean_x=lean_x,
        lean_z=lean_z,
    )

    # 8 rich staggered tiers of drooping feathery spruce boughs
    tiers = [
        (0.16, 0.275, 8, 0.088, 0.072, 0.014),
        (0.27, 0.262, 8, 0.084, 0.066, 0.016),
        (0.38, 0.236, 7, 0.078, 0.056, 0.018),
        (0.49, 0.206, 7, 0.072, 0.046, 0.018),
        (0.60, 0.174, 6, 0.064, 0.036, 0.016),
        (0.70, 0.140, 6, 0.056, 0.026, 0.014),
        (0.79, 0.105, 5, 0.046, 0.016, 0.012),
        (0.87, 0.072, 4, 0.036, 0.008, 0.010),
    ]
    phase = 0.0
    for y, radius, count, hw, droop, arch in tiers:
        phase += 2.3999632  # golden angle stagger so boughs never stack vertically
        for i in range(count):
            az = phase + i * (2.0 * math.pi / count) + rng.uniform(-0.16, 0.16)
            j_len = radius * rng.uniform(0.86, 1.16)
            j_y = y + rng.uniform(-0.020, 0.020)
            root_r = 0.022 * (1.0 - y * 0.6)
            ox = lean_x * j_y + math.cos(az) * root_r
            oz = lean_z * j_y + math.sin(az) * root_r
            add_bough_frond(
                mb,
                "SpruceFoliage",
                origin=(ox, j_y, oz),
                azimuth=az,
                length=j_len,
                half_width=hw * rng.uniform(0.90, 1.12),
                droop=droop * rng.uniform(0.85, 1.18),
                arch=arch,
                y_norm=y,
                roll=rng.uniform(-0.22, 0.22),
            )

    add_spire_tuft(
        mb,
        "SpruceFoliage",
        base_y=0.84,
        tip_y=1.00,
        radius=0.062,
        lean_x=lean_x,
        lean_z=lean_z,
        planes=3,
        rounded=False,
    )
    return mb.write_obj(path, "Conifers.mtl")


def build_larch(path: pathlib.Path) -> int:
    """Airy alpine European Larch: warm golden-olive graceful pagoda tiers, visible trunk."""
    rng = random.Random(20702)
    mb = MeshBuilder()
    lean_x, lean_z = -0.016, 0.012

    add_trunk(
        mb,
        sides=6,
        base_r=0.052,
        mid_r=0.033,
        top_r=0.010,
        mid_y=0.38,
        top_y=0.90,
        lean_x=lean_x,
        lean_z=lean_z,
    )

    def larch_r(t: float) -> float:
        return 0.230 * math.sin(min(t * 0.85 + 0.15, 1.0) * math.pi * 0.5) * math.pow(1.0 - t, 0.62) + 0.03 * (1.0 - t)

    add_crown_core(
        mb,
        "LarchFoliage",
        y_bot=0.22,
        y_top=0.92,
        profile_fn=larch_r,
        sides=8,
        stacks=5,
        lean_x=lean_x,
        lean_z=lean_z,
    )

    # 7 airy graceful tiers with slightly upswept tips (classic alpine larch pagoda feel)
    tiers = [
        (0.24, 0.250, 7, 0.082, 0.032, 0.024),
        (0.36, 0.258, 7, 0.082, 0.028, 0.026),
        (0.48, 0.228, 6, 0.076, 0.022, 0.024),
        (0.60, 0.192, 6, 0.068, 0.016, 0.022),
        (0.71, 0.152, 5, 0.058, 0.010, 0.018),
        (0.81, 0.112, 5, 0.048, 0.004, 0.014),
        (0.89, 0.074, 4, 0.036, -0.004, 0.010),
    ]
    phase = 0.7
    for y, radius, count, hw, droop, arch in tiers:
        phase += 2.3999632
        for i in range(count):
            az = phase + i * (2.0 * math.pi / count) + rng.uniform(-0.20, 0.20)
            j_len = radius * rng.uniform(0.84, 1.18)
            j_y = y + rng.uniform(-0.024, 0.024)
            root_r = 0.020 * (1.0 - y * 0.6)
            ox = lean_x * j_y + math.cos(az) * root_r
            oz = lean_z * j_y + math.sin(az) * root_r
            add_bough_frond(
                mb,
                "LarchFoliage",
                origin=(ox, j_y, oz),
                azimuth=az,
                length=j_len,
                half_width=hw * rng.uniform(0.88, 1.14),
                droop=droop * rng.uniform(0.80, 1.20),
                arch=arch,
                y_norm=y,
                roll=rng.uniform(-0.26, 0.26),
            )

    add_spire_tuft(
        mb,
        "LarchFoliage",
        base_y=0.86,
        tip_y=1.00,
        radius=0.058,
        lean_x=lean_x,
        lean_z=lean_z,
        planes=3,
        rounded=False,
    )
    return mb.write_obj(path, "Conifers.mtl")


def build_pine(path: pathlib.Path) -> int:
    """Swiss Stone / Scots Pine: exposed reddish trunk + broader rounded-tufted upper crown."""
    rng = random.Random(20703)
    mb = MeshBuilder()
    lean_x, lean_z = 0.020, 0.014

    add_trunk(
        mb,
        sides=6,
        base_r=0.062,
        mid_r=0.044,
        top_r=0.018,
        mid_y=0.45,
        top_y=0.86,
        lean_x=lean_x,
        lean_z=lean_z,
    )

    def pine_r(t: float) -> float:
        # Rounded oval crown silhouette peaking mid-high (distinct from conical Spruce!)
        return 0.295 * math.sin(clamp(t * 0.92 + 0.08) * math.pi)

    add_crown_core(
        mb,
        "PineFoliage",
        y_bot=0.30,
        y_top=0.94,
        profile_fn=pine_r,
        sides=8,
        stacks=5,
        lean_x=lean_x,
        lean_z=lean_z,
    )

    # Broader, irregular, picturesque spreading pine bough pads (high rounded umbrella dome)
    tiers = [
        (0.34, 0.255, 6, 0.095, 0.026, 0.022),
        (0.47, 0.305, 7, 0.104, 0.020, 0.028),
        (0.60, 0.315, 7, 0.106, 0.010, 0.032),
        (0.73, 0.280, 6, 0.098, -0.004, 0.030),
        (0.84, 0.215, 5, 0.084, -0.018, 0.024),
        (0.92, 0.135, 4, 0.066, -0.026, 0.016),
    ]
    phase = 1.4
    for y, radius, count, hw, droop, arch in tiers:
        phase += 2.3999632
        for i in range(count):
            az = phase + i * (2.0 * math.pi / count) + rng.uniform(-0.24, 0.24)
            # Intentional slight asymmetry for natural windswept alpine pine character
            asym = 1.0 + 0.14 * math.cos(az - 0.8)
            j_len = radius * asym * rng.uniform(0.84, 1.16)
            j_y = y + rng.uniform(-0.028, 0.028)
            root_r = 0.028 * (1.0 - y * 0.4)
            ox = lean_x * j_y + math.cos(az) * root_r
            oz = lean_z * j_y + math.sin(az) * root_r
            add_bough_frond(
                mb,
                "PineFoliage",
                origin=(ox, j_y, oz),
                azimuth=az,
                length=j_len,
                half_width=hw * rng.uniform(0.88, 1.15),
                droop=droop,
                arch=arch,
                y_norm=y,
                roll=rng.uniform(-0.25, 0.25),
            )

    add_spire_tuft(
        mb,
        "PineFoliage",
        base_y=0.84,
        tip_y=1.00,
        radius=0.115,
        lean_x=lean_x,
        lean_z=lean_z,
        planes=3,
        rounded=True,
    )
    return mb.write_obj(path, "Conifers.mtl")


def write_mtl(path: pathlib.Path) -> None:
    content = "\n".join(
        [
            "# KESTREL procedural conifer materials -- generated by generate.py",
            "newmtl Bark",
            "Kd 1.000 1.000 1.000",
            "Ks 0.020 0.020 0.020",
            "map_Kd ConiferBark.png",
            "",
            "newmtl SpruceFoliage",
            "Kd 1.000 1.000 1.000",
            "Ks 0.020 0.020 0.020",
            "map_Kd SpruceBough.png",
            "",
            "newmtl LarchFoliage",
            "Kd 1.000 1.000 1.000",
            "Ks 0.020 0.020 0.020",
            "map_Kd LarchBough.png",
            "",
            "newmtl PineFoliage",
            "Kd 1.000 1.000 1.000",
            "Ks 0.020 0.020 0.020",
            "map_Kd PineBough.png",
            "",
        ]
    )
    path.write_text(content, encoding="ascii")


def main() -> None:
    write_mtl(HERE / "Conifers.mtl")
    generate_bark_texture(HERE / "ConiferBark.png")

    # Rich painterly alpine palettes (in sRGB texture space; Texture2D decodes sRGB -> linear).
    # Deep shadowed interior core -> lush conifer body -> sunlit outer needle tips,
    # with only delicate frosted crest highlights (no polka-dot snow noise).
    spruce_cov = generate_bough_texture(
        HERE / "SpruceBough.png",
        seed=301,
        core_rgb=(0.065, 0.145, 0.105),
        mid_rgb=(0.145, 0.305, 0.200),
        tip_rgb=(0.265, 0.465, 0.310),
        frost_rgb=(0.66, 0.77, 0.74),
        frost_amount=0.14,
        lobe_count=7.5,
        needle_freq=22.0,
        width_bias=0.80,
    )
    larch_cov = generate_bough_texture(
        HERE / "LarchBough.png",
        seed=409,
        core_rgb=(0.115, 0.175, 0.075),
        mid_rgb=(0.255, 0.365, 0.150),
        tip_rgb=(0.455, 0.560, 0.245),
        frost_rgb=(0.76, 0.80, 0.58),
        frost_amount=0.06,
        lobe_count=8.5,
        needle_freq=26.0,
        width_bias=0.76,
    )
    pine_cov = generate_bough_texture(
        HERE / "PineBough.png",
        seed=521,
        core_rgb=(0.075, 0.155, 0.095),
        mid_rgb=(0.175, 0.345, 0.195),
        tip_rgb=(0.315, 0.510, 0.295),
        frost_rgb=(0.64, 0.75, 0.68),
        frost_amount=0.10,
        lobe_count=6.0,
        needle_freq=20.0,
        width_bias=0.84,
    )

    spruce_tris = build_spruce(HERE / "Spruce.obj")
    larch_tris = build_larch(HERE / "Larch.obj")
    pine_tris = build_pine(HERE / "Pine.obj")

    print(
        f"Generated KESTREL conifers in {HERE}:\n"
        f"  Spruce.obj: {spruce_tris} tris, SpruceBough.png alpha@0.5={spruce_cov:.3f}\n"
        f"  Larch.obj:  {larch_tris} tris, LarchBough.png  alpha@0.5={larch_cov:.3f}\n"
        f"  Pine.obj:   {pine_tris} tris, PineBough.png   alpha@0.5={pine_cov:.3f}"
    )


if __name__ == "__main__":
    main()
