"""Small furniture and gear for the terrace and the slope: canvas, turned beech, blankets, straps (#2147 part 2).

Props draw from one or two sheets: TrimProps and TrimSlope, TrimTimber for what a carpenter made for the terrace.
"""

from __future__ import annotations

import math

import kestrel_slope_sheets  # noqa: F401  (adds TrimProps)
from kestrel_art import Builder, from_blender

BEECH, OAK, HOOP, TIN, BLANKET = (f"TrimProps:{n}" for n in ("beech", "oak", "hoop", "tin", "blanket"))
CANVAS = {"Red": "TrimProps:canvasRed", "Blue": "TrimProps:canvasBlue", "Green": "TrimProps:canvasGreen"}


def cloth(b: Builder, point, nu: int, nv: int, material: str, length: float, thick: float = 0.0014, across: tuple[float, float] = (0.0, 1.0)):
    """A cloth with two sides over `point(u, v)`: v runs along the band (`length` metres), u across it, over `across` of its height."""
    _, v0, _, v1 = b._band_rect(material)
    lo, hi = across
    for side in (1, -1):
        def off(u: float, v: float, side=side):
            p, a, c = point(u, v), point(min(1.0, u + 0.01), v), point(u, min(1.0, v + 0.01))
            if u > 0.985:
                p2 = point(u - 0.01, v)
                a = tuple(2 * q - w for q, w in zip(p, p2))
            if v > 0.985:
                p3 = point(u, v - 0.01)
                c = tuple(2 * q - w for q, w in zip(p, p3))
            e, f = [a[i] - p[i] for i in range(3)], [c[i] - p[i] for i in range(3)]
            n = (e[1] * f[2] - e[2] * f[1], e[2] * f[0] - e[0] * f[2], e[0] * f[1] - e[1] * f[0])
            m = math.sqrt(sum(q * q for q in n)) or 1.0
            return tuple(p[i] + side * thick * n[i] / m for i in range(3))

        first = off(0.5, 0.5, 1), off(0.5, 0.5, -1)
        up = tuple(a - c for a, c in zip(*first))
        b.sheet(off, nu, nv, material, facing=tuple(side * q for q in up), uv=lambda u, v: (v * length / 2.0, v0 + (v1 - v0) * (lo + (hi - lo) * u)))
    if thick > 0.003:  # a blanket is thick enough to see its edge
        rim = [(k / nu, 0.0) for k in range(nu)] + [(1.0, k / nv) for k in range(nv)] + [(1 - k / nu, 1.0) for k in range(nu)] + [(0.0, 1 - k / nv) for k in range(nv)]
        middle = point(0.5, 0.5)
        for p, q in zip(rim, rim[1:] + rim[:1]):
            quad = [off(*p, 1), off(*q, 1), off(*q, -1), off(*p, -1)]
            face = b.poly(quad, material)
            face.normal_update()
            centre = [sum(c[i] for c in quad) / 4 - middle[i] for i in range(3)]
            if from_blender(face.normal).dot(b.direction(centre)) < 0:
                face.normal_flip()


def eased(points, parts: int = 3):
    """A smooth line through `points` (Catmull-Rom), `parts` pieces to each stretch: what steam-bent wood does."""
    pts = [tuple(2 * a - c for a, c in zip(points[0], points[1])), *points, tuple(2 * a - c for a, c in zip(points[-1], points[-2]))]
    out = []
    for p, q, r, s in zip(pts, pts[1:], pts[2:], pts[3:]):
        for k in range(parts):
            t = k / parts
            out.append(tuple(0.5 * (2 * b_ + (c - a) * t + (2 * a - 5 * b_ + 4 * c - d) * t * t + (3 * b_ - a - 3 * c + d) * t**3) for a, b_, c, d in zip(p, q, r, s)))
    return [*out, tuple(points[-1])]


def bent_bar(b: Builder, points, side, wide: float, thick: float, material: str, ease: float = 0.12):
    """A bar bent along `points`: `thick` lies along `side`, `wide` across it. Its arrises are eased, its ends closed; one piece, with no
    joint at the bends."""
    sx = b.direction(side).normalized()
    world = [b.world(p) for p in points]
    e = ease * min(wide, thick)
    corners = [(-thick / 2 + e, -wide / 2), (thick / 2 - e, -wide / 2), (thick / 2, -wide / 2 + e), (thick / 2, wide / 2 - e), (thick / 2 - e, wide / 2), (-thick / 2 + e, wide / 2), (-thick / 2, wide / 2 - e), (-thick / 2, -wide / 2 + e)]
    rings = []
    for k, p in enumerate(world):
        along = (world[min(k + 1, len(world) - 1)] - world[max(k - 1, 0)]).normalized()
        up = along.cross(sx).normalized()
        rings.append([p + sx * x + up * y for x, y in corners])
    flat = [tuple(q) for ring in rings for q in ring]
    n = len(corners)
    _, v0, _, v1 = b._band_rect(material)
    walked = [0.0]
    for p, q in zip(world, world[1:]):
        walked.append(walked[-1] + (q - p).length)
    around = [0.0]
    for (xa, ya), (xc, yc) in zip(corners, corners[1:] + corners[:1]):
        around.append(around[-1] + math.hypot(xc - xa, yc - ya))
    scale = min(1.0, (v1 - v0) * 2.0 / around[-1]) / 2.0
    b.push((0, 0, 0))
    b._stack[-1] = (b._stack[-1][0].Identity(3), b._stack[-1][1] * 0.0)  # the rings are in world space already
    for i in range(n):
        j = (i + 1) % n
        for k in range(len(rings) - 1):
            quad = [flat[k * n + i], flat[k * n + j], flat[(k + 1) * n + j], flat[(k + 1) * n + i]]
            face = b.poly(quad, material, smooth=True)
            uv = [(walked[k] / 2.0, v0 + around[i] * scale), (walked[k] / 2.0, v0 + around[i + 1] * scale), (walked[k + 1] / 2.0, v0 + around[i + 1] * scale), (walked[k + 1] / 2.0, v0 + around[i] * scale)]
            b._set_uv(face, {vert: uv[min(range(4), key=lambda m: (from_blender(vert.co) - b.world(quad[m])).length)] for vert in face.verts})
            face.normal_update()
            middle = (world[k] + world[k + 1]) / 2
            if from_blender(face.normal).dot(from_blender(face.calc_center_median()) - middle) < 0:
                face.normal_flip()
    for ring, along in ((rings[0], world[0] - world[1]), (rings[-1], world[-1] - world[-2])):
        face = b.poly([tuple(q) for q in ring], material)
        face.normal_update()
        if from_blender(face.normal).dot(along) < 0:
            face.normal_flip()
    b.pop()


def lath(b: Builder, a, c, wide: float, thick: float, material: str = BEECH, up=(0, 1, 0), bevel: float = 0.003):
    """A planed lath from a to c, `wide` along `up`."""
    b.beam(a, c, wide, thick, material, up=up, bevel=bevel)


def blanket_roll(b: Builder, a, c, radius: float, turns: float = 2.4, material: str = BLANKET):
    """A rolled blanket: its end shows the turns."""
    ax = [c[i] - a[i] for i in range(3)]
    length = math.sqrt(sum(v * v for v in ax))
    b.push_axes(a, (0, 0, 1) if abs(ax[2]) < 0.9 * length else (1, 0, 0), ax)
    n = round(turns * 12)

    def point(u: float, v: float):
        t = u * turns * math.tau
        r = radius * (0.30 + 0.70 * u)
        return (math.cos(t) * r, length * v, math.sin(t) * r)

    _, v0, _, v1 = b._band_rect(material)
    b.sheet(point, n, 1, material, facing=(1, 0, 0), uv=lambda u, v: (u * 1.3 / 2.0, v0 + (v1 - v0) * v))
    b.lathe((0, 0, 0), (0, 1, 0), [(0.0, 0.004), (radius * 0.97, 0.004), (radius * 0.97, length - 0.004), (0.0, length - 0.004)], material, segments=16)
    b.pop()


def spun(b: Builder, center, axis, profile, material: str, segments: int = 24, inside: bool = False, shift: float = 0.0):
    """A turned part whose wear runs on from one step of the profile to the next, where `Builder.lathe` starts each step anew.

    `inside` is for a surface seen from within, such as a lampshade's white side: an open surface is taken for the outside of
    something, and turned the other way the game would not draw it. `shift` turns the wear round the part, for a row of them.
    """
    faces = b.lathe(center, axis, profile, material, segments)
    _, v0, _, v1 = b._band_rect(material)
    u0, _, u1, _ = b._band_rect(material)
    band = v1 - v0
    walked, at = 0.0, [0.0]
    for (ra, ha), (rc, hc) in zip(profile, profile[1:]):
        walked += math.hypot(ra - rc, ha - hc) / 2.0  # in tiles: a sheet is 2 m
        at.append(walked)
    fold = lambda v: v0 + band * (0.02 + 0.96 * abs((v / band + 1.0) % 2.0 - 1.0))  # to and fro over the band  # noqa: E731
    span = u1 - u0
    row = 0
    done = 0
    for f in faces:
        old = {loop.vert: loop[b._uv].uv.copy() for loop in f.loops}
        low, high = min(q.y for q in old.values()), max(q.y for q in old.values())
        b._set_uv(f, {vert: (u0 + min(span, (q.x - u0)) + shift, fold(at[row] if q.y - low < (high - low) * 0.5 else at[row + 1])) for vert, q in old.items()})
        done += 1
        if done == segments:
            row, done = row + 1, 0
        if inside:
            f.normal_flip()
    return faces


# A window of TrimLift's white enamel without a chip in it, in pixels of the 2048 map from the cell's lower left: glass and porcelain do not flake.
_CLEAN = (552.0, 1923.0, 616.0, 1955.0)


def glazed(b: Builder, center, axis, profile, segments: int = 12):
    """A turned part in white porcelain or opal glass."""
    x0, y0, x1, y1 = _CLEAN
    w = (x0 / 2048, 1 - y1 / 2048, x1 / 2048, 1 - y0 / 2048)
    faces = b.lathe(center, axis, profile, "TrimLift:white", segments)
    u0, _, u1, _ = b._band_rect("TrimLift:white")
    for f in faces:  # the lathe's own coordinates, squeezed into the window; every ring takes its full height
        old = {loop.vert: loop[b._uv].uv.copy() for loop in f.loops}
        low, high = min(q.y for q in old.values()), max(q.y for q in old.values())
        b._set_uv(f, {vert: (w[0] + (w[2] - w[0]) * (q.x - u0) / (u1 - u0), w[1] + (w[3] - w[1]) * (q.y - low) / max(1e-9, high - low)) for vert, q in old.items()})
    return faces


def insulator(b: Builder, x: float, y: float, z: float, tall: float = 0.135, segments: int = 8):
    """A telegraph insulator: a porcelain bell with a neck for the wire; `y` is the bell's lower rim."""
    k = tall / 0.135
    glazed(b, (x, y, z), (0, 1, 0), [(0.0, 0.010 * k), (0.037 * k, 0.0), (0.038 * k, 0.060 * k), (0.022 * k, 0.086 * k), (0.022 * k, 0.102 * k), (0.028 * k, 0.112 * k), (0.0, 0.135 * k)], segments)


def horn_foot(at, yaw: float, tilt: float) -> tuple[float, float, float]:
    """The middle of the bracket below a `horn`, where its bolt goes through."""
    a, t = math.radians(yaw), math.radians(tilt)
    up = (math.sin(a) * math.sin(t), math.cos(t), math.cos(a) * math.sin(t))
    face = (math.sin(a) * math.cos(t), -math.sin(t), math.cos(a) * math.cos(t))
    return tuple(p - 0.125 * u - 0.195 * f for p, u, f in zip(at, up, face))


def horn(b: Builder, at, yaw: float, tilt: float, radius: float = 0.215, material: str = "TrimLift:grey") -> None:
    """A horn loudspeaker of the 1950s: a flared bell folded back on itself, its driver behind, a U-bracket below."""
    a, t = math.radians(yaw), math.radians(tilt)
    b.push_axes(at, (math.cos(a), 0, -math.sin(a)), (math.sin(a) * math.sin(t), math.cos(t), math.cos(a) * math.sin(t)))
    r = radius
    b.lathe((0, 0, 0), (0, 0, 1), [(0.0, -0.250), (0.052, -0.246), (0.058, -0.150), (0.036, -0.138), (0.040, -0.090), (r * 0.34, -0.040), (r * 0.58, 0.030), (r * 0.86, 0.082), (r, 0.100), (r * 1.03, 0.108), (r * 1.00, 0.114)], material, segments=22)
    spun(b, (0, 0, 0), (0, 0, 1), [(r * 1.00, 0.113), (r * 0.84, 0.090), (r * 0.55, 0.038), (r * 0.32, -0.030), (0.036, -0.080), (0.0, -0.082)], material, 22, inside=True)
    b.lathe((0, 0, 0), (0, 0, 1), [(r * 0.40, 0.030), (r * 0.42, 0.036), (r * 0.30, 0.055), (0.0, 0.066)], material, segments=16)  # the reflector that folds the sound path
    b.lathe((0, 0, 0), (0, 0, 1), [(r * 0.40, 0.030), (r * 0.18, -0.030), (0.0, -0.034)], "TrimLift:black", segments=16)
    b.pipe([(-0.066, 0.0, -0.195), (-0.066, -0.125, -0.195), (0.066, -0.125, -0.195), (0.066, 0.0, -0.195)], 0.009, "TrimLift:zinc", sides=6, bend=0.03, steps=2)
    for side in (-1, 1):
        b.lathe((side * 0.056, 0, -0.195), (side, 0, 0), [(0.014, 0.0), (0.014, 0.018), (0.0, 0.020)], "TrimLift:zinc", segments=6)
    b.pop()
