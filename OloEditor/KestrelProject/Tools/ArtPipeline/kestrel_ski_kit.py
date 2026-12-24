"""1950s ski equipment at the quality bar (#2147): wooden skis with cable bindings, and bamboo poles.

Everything draws from the TrimSki sheet. A ski's own frame has its tail at the origin, +Y towards
the tip, +X across and +Z out of its top. Dimensions are those of the wooden skis of the period:
2.0 to 2.1 m long, 7 cm under the foot, screwed-on steel edges, Kandahar-style cable bindings.
"""

from __future__ import annotations

import math

import bmesh

from kestrel_art import Builder, to_blender

STEEL, LEATHER, BASE = "TrimSki:steel", "TrimSki:leather", "TrimSki:base"
LACQUERS = ("hickory", "redLacquer", "honey", "blueLacquer", "blackLacquer")


def _smooth(t: float) -> float:
    t = min(1.0, max(0.0, t))
    return t * t * (3 - 2 * t)


def ski_section(s: float, length: float):
    """(half width, thickness, rise of the base) at `s` metres from the tail."""
    f = s / length
    tail = 0.0375 * (1 - 0.35 * max(0.0, (0.02 - f) / 0.02))
    waist = 0.0345
    shovel = 0.0435
    if f < 0.42:
        half = tail + (waist - tail) * _smooth(f / 0.42)
    elif f < 0.86:
        half = waist + (shovel - waist) * _smooth((f - 0.42) / 0.44)
    else:  # the tip runs out to a blunt point
        g = (f - 0.86) / 0.14
        half = shovel * math.sqrt(max(0.0, 1 - g**2.6)) * (1 - 0.10 * g) + 0.004 * g
    thick = 0.0085 + 0.0175 * math.exp(-(((f - 0.47) / 0.21) ** 2)) - 0.0022 * _smooth((f - 0.86) / 0.14)
    camber = 0.011 * math.sin(math.pi * min(1.0, max(0.0, (f - 0.02) / 0.84)))
    bend = max(0.0, s - 0.865 * length)
    rise = camber + 1.95 * bend**2 * (1 + 0.6 * bend)  # steamed up over the last 28 cm
    return half, thick, rise


def ski(b: Builder, length: float, lacquer: str, line: bool = True, binding: bool = True, cable_open: float = 0.0, plain: bool = False):
    """One ski: a hickory lath under lacquer, its running base, steel edges, a groove line and the binding.

    `plain` is for skis that stand about on a building: a quarter of the triangles, the binding only its plate, irons and cable.
    """
    stations = [0.0, 0.02, 0.42, 0.80, 0.88, 0.93, 0.97, 1.0] if plain else [0.0, 0.02, 0.10, 0.25, 0.42, 0.58, 0.72, 0.80, 0.86, 0.89, 0.92, 0.945, 0.966, 0.983, 0.994, 1.0]
    top, base, edge = (f"TrimSki:{lacquer}", BASE, STEEL)
    rings = []
    for f in stations:
        s = f * length
        half, thick, rise = ski_section(s, length)
        inset = min(0.0045, half * 0.4)
        profile = [(-half, 0.0), (half, 0.0), (half, 0.0028), (half - 0.0006, thick * 0.72), (half - inset, thick), (-half + inset, thick), (-half + 0.0006, thick * 0.72), (-half, 0.0028)]
        # Lean each ring with the base so the tip keeps its thickness round the bend.
        ahead = ski_section(min(length, s + 0.004), length)[2] - ski_section(max(0.0, s - 0.004), length)[2]
        tilt = math.atan2(ahead, 0.008)
        rings.append(([b.bm.verts.new(to_blender(b.world((x, s - z * math.sin(tilt), rise + z * math.cos(tilt))))) for x, z in profile], s))
    strips = {0: base, 1: edge, 2: top, 3: top, 4: top, 5: top, 6: top, 7: edge}
    # V across the sheet's band for each corner of the profile: the band's worn edges are the ski's own.
    across = {base: {0: 0.0, 1: 1.0}, edge: {1: 0.0, 2: 1.0, 7: 1.0, 0: 0.0}, top: {2: 0.99, 3: 0.95, 4: 0.90, 5: 0.10, 6: 0.05, 7: 0.01}}
    faces = []
    for (ra, sa), (rb, sb) in zip(rings, rings[1:]):
        for k in range(8):
            material = strips[k]
            face = b.bm.faces.new([ra[k], ra[(k + 1) % 8], rb[(k + 1) % 8], rb[k]])
            b._paint([face], material, True)
            u0, v0, u1, v1 = b._band_rect(material)
            at = lambda i, s, m=material: (s / 2.0 + 0.07, v0 + (v1 - v0) * across[m][i])  # noqa: E731,B023
            b._set_uv(face, {ra[k]: at(k, sa), ra[(k + 1) % 8]: at((k + 1) % 8, sa), rb[(k + 1) % 8]: at((k + 1) % 8, sb), rb[k]: at(k, sb)})
            faces.append(face)
    for ring in (list(reversed(rings[0][0])), rings[-1][0]):
        face = b.bm.faces.new(ring)
        b._paint([face], top)
        faces.append(face)
    bmesh.ops.recalc_face_normals(b.bm, faces=faces)
    if line:  # the maker's two pinstripes over the shovel, as a painted inlay
        for x in (-0.012, 0.012):
            s0, s1 = 0.60 * length, 0.86 * length
            pts = []
            for s in (s0, (s0 + s1) / 2, s1):
                _, thick, rise = ski_section(s, length)
                pts.append((s, rise + thick + 0.0006))
            for (sa, za), (sb, zb) in zip(pts, pts[1:]):
                b.poly([(x - 0.0018, sa, za), (x + 0.0018, sa, za), (x + 0.0018, sb, zb), (x - 0.0018, sb, zb)], "TrimSki:bamboo" if lacquer != "honey" else "TrimSki:blackLacquer")
    if binding and plain:
        toe = 0.505 * length
        _, thick, rise = ski_section(toe, length)
        z = rise + thick
        b.box((0, toe - 0.15, z + 0.002), (0.058, 0.30, 0.005), LEATHER)
        b.box((0, toe, z + 0.016), (0.080, 0.050, 0.030), STEEL)
        b.box((0, toe + 0.175, z + 0.008), (0.034, 0.090, 0.012), STEEL)
        b.pipe([(0.012, toe + 0.15, z + 0.012), (0.043, toe - 0.02, z + 0.008), (0.034, toe - 0.32, z + 0.014), (-0.034, toe - 0.32, z + 0.014), (-0.043, toe - 0.02, z + 0.008), (-0.012, toe + 0.15, z + 0.012)], 0.003, STEEL, sides=4, caps=False)
    elif binding:
        kandahar(b, length, cable_open)


def kandahar(b: Builder, length: float, lifted: float = 0.0):
    """A cable binding: toe irons, front throw, side hooks, and the spring cable lying round the heel plate."""
    toe = 0.505 * length
    _, thick, rise = ski_section(toe, length)
    z = rise + thick
    # Foot plate and heel plate, screwed down.
    b.box((0, toe - 0.055, z + 0.0015), (0.062, 0.115, 0.003), LEATHER, bevel=0.0008)
    b.box((0, toe - 0.265, z + 0.0015), (0.058, 0.070, 0.003), LEATHER, bevel=0.0008)
    b.box((0, toe - 0.01, z + 0.003), (0.074, 0.055, 0.003), STEEL)
    for side in (-1, 1):  # the ears that hold the sole's edge
        x = side * 0.037
        b.plate([(x, toe - 0.045, z + 0.002), (x, toe + 0.018, z + 0.002), (x - side * 0.008, toe + 0.014, z + 0.034), (x - side * 0.006, toe - 0.036, z + 0.030)], (side, 0, 0), 0.0028, STEEL)
        b.plate([(x - side * 0.007, toe - 0.036, z + 0.030), (x - side * 0.008, toe + 0.012, z + 0.034), (x - side * 0.021, toe + 0.006, z + 0.034), (x - side * 0.018, toe - 0.030, z + 0.030)], (0, 0, 1), 0.0028, STEEL)
        for along in (toe - 0.13, toe - 0.215):  # side hooks that hold the cable down for the descent
            _, tk, rs = ski_section(along, length)
            b.box((side * 0.0375, along, rs + tk * 0.5 + 0.006), (0.004, 0.018, 0.022), STEEL)
            b.box((side * 0.0405, along, rs + tk * 0.5 + 0.016), (0.006, 0.018, 0.003), STEEL)
    front = toe + 0.175
    _, tk, rs = ski_section(front, length)
    zf = rs + tk
    b.box((0, front, zf + 0.004), (0.040, 0.050, 0.008), STEEL, bevel=0.0015)
    b.plate([(-0.008, front - 0.012, zf + 0.012), (0.008, front - 0.012, zf + 0.012), (0.005, front + 0.082, zf + 0.018), (-0.005, front + 0.082, zf + 0.018)], (0, 0, 1), 0.004, STEEL)
    heel = toe - 0.315
    _, th, rh = ski_section(heel, length)
    lift = 0.012 + lifted
    loop = [(0.010, front - 0.008, zf + 0.010), (0.040, toe + 0.035, z + 0.010), (0.044, toe - 0.13, z + 0.004), (0.043, toe - 0.215, z + 0.004), (0.034, heel - 0.005, rh + th + lift), (0.0, heel - 0.038, rh + th + lift * 1.6)]
    path = loop + [(-x, y, zz) for x, y, zz in reversed(loop[:-1])]
    b.pipe(path, 0.0022, STEEL, sides=5, bend=0.03, steps=2, caps=False)
    for side in (-1, 1):  # the coil springs in the heel run
        b.tube((side * 0.041, heel + 0.055, rh + th + lift * 0.55), (side * 0.034, heel + 0.002, rh + th + lift), 0.0048, STEEL, sides=7)


def pole(b: Builder, length: float = 1.32, strap_side: int = 1, dark: bool = False):
    """A bamboo pole standing on its point at the origin, +Y up: ferrule, webbed basket, leather grip and strap."""
    b.tube((0, 0.0, 0), (0, 0.045, 0), 0.0012, STEEL, sides=5, radius_b=0.0055, caps=False)
    b.tube((0, 0.045, 0), (0, 0.115, 0), 0.0078, STEEL, sides=7, radius_b=0.0085)
    b.tube((0, 0.10, 0), (0, length - 0.12, 0), 0.0078, "TrimSki:bamboo" if not dark else "TrimSki:blackLacquer", sides=8, radius_b=0.0105)
    ring, y = 0.066, 0.150
    b.torus((0, y, 0), (0, 1, 0), ring, 0.0050, "TrimSki:honey", segments=14, sides=5)
    b.tube((0, y - 0.022, 0), (0, y + 0.018, 0), 0.0125, LEATHER, sides=7)
    for k in range(4):  # raw-hide thongs from the ring to the shaft
        a = math.tau * (k + 0.25) / 4
        c, s = math.cos(a), math.sin(a)
        b.beam((c * 0.010, y - 0.004, s * 0.010), (c * ring, y, s * ring), 0.0030, 0.0095, LEATHER)
    top = length
    b.lathe((0, top - 0.128, 0), (0, 1, 0), [(0.0112, 0.0), (0.0150, 0.004), (0.0142, 0.045), (0.0155, 0.095), (0.0175, 0.112), (0.0160, 0.124), (0.0, 0.128)], "TrimSki:grip", segments=9)
    # The strap: a flat loop of hide that leaves under the pommel and hangs by its own weight.
    s = strap_side
    path = []
    for k in range(11):
        turn = math.tau * k / 10
        drop = 0.5 - 0.5 * math.cos(turn)
        path.append((s * (0.014 + 0.026 * math.sin(turn / 2) + 0.012 * math.sin(turn)), top - 0.018 - 0.190 * drop, 0.012 + 0.010 * math.sin(turn / 2)))
    width = 0.0080
    for (xa, ya, za), (xb, yb, zb) in zip(path, path[1:]):
        quad = [(xa, ya, za - width), (xb, yb, zb - width), (xb, yb, zb + width), (xa, ya, za + width)]
        b.poly(quad, LEATHER, smooth=True)
        b.poly(quad[::-1], LEATHER, smooth=True)
