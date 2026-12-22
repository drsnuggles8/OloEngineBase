"""More building parts at the quality bar (#2147), beside kestrel_alpine_kit.py: log walls with crossed corners, roofs weighted
with stones or laid with iron, economical boarding for large walls, balconies, gutters, gates, and a sun terrace's furniture.

The same rules hold: every function draws into a kestrel_art.Builder(finish=True) in its current frame, in engine space (metres,
+Y up), and a wall's frame has +X along the wall, +Y up and +Z outwards (kestrel_alpine_kit.Wall).
"""

from __future__ import annotations

import math
import random

import bmesh
from mathutils import Vector

import kestrel_alpine_kit as kit
from kestrel_art import Builder, to_blender

LOGS = ("TrimTimber:hewn", "TrimTimber:dark0", "TrimTimber:dark1", "TrimTimber:hewn")
OLD_LOGS = ("TrimTimber:grey0", "TrimTimber:hewn", "TrimTimber:grey1", "TrimTimber:dark1")
# Insides of single stones in the RubbleStone map: (u, v from the top, half a side), so a loose stone shows no mortar joints.
STONES = ((0.365, 0.745, 0.050), (0.470, 0.360, 0.046), (0.705, 0.860, 0.048), (0.310, 0.855, 0.046), (0.450, 0.865, 0.040), (0.565, 0.860, 0.040), (0.880, 0.865, 0.038), (0.270, 0.620, 0.036))


def solid(length: float, y0: float, y1: float, openings=()):
    """The rectangles (x0, y0, x1, y1) of a wall that no opening takes, merged upwards."""
    xs = sorted({0.0, length, *(v for o in openings for v in (o[0], o[2]))})
    ys = sorted({y0, y1, *(min(y1, max(y0, v)) for o in openings for v in (o[1], o[3]))})
    out = []
    for xa, xb in zip(xs, xs[1:]):
        run = None
        for ya, yb in zip(ys, ys[1:]):
            free = not any(o[0] < (xa + xb) / 2 < o[2] and o[1] < (ya + yb) / 2 < o[3] for o in openings)
            if free:
                run = (run[0], yb) if run else (ya, yb)
            if run and (not free or yb == ys[-1]):
                out.append((xa, run[0], xb, run[1]))
                run = None
    return out


# --- stone ----------------------------------------------------------------------------------------


def boulder(b: Builder, center, size, seed: int, steps: int = 2, flat: bool = True):
    """A loose stone about `size` (x, y, z) across: worn, a little blocky, flat where it lies; one stone's own grain all over."""
    rng = random.Random(seed)
    u0, v0, half = STONES[seed % len(STONES)]
    shift = [rng.uniform(0, 40) for _ in range(3)]
    turn = rng.uniform(0, math.tau)
    made = bmesh.ops.create_icosphere(b.bm, subdivisions=steps, radius=1.0)["verts"]
    local = {}
    for v in made:
        n = Vector((v.co.x, v.co.z, -v.co.y)).normalized()
        blocky = Vector([math.copysign(abs(c) ** 0.72, c) for c in n])
        r = 1 + 0.13 * kit.ripple(n.x * 1.3 + shift[0], n.z * 1.3 + n.y * 0.9 + shift[1], shift[2]) + 0.05 * kit.ripple(n.x * 3.1 + shift[1], n.z * 3.1 - n.y * 2.3, shift[0])
        p = blocky * r * 0.60
        if flat:
            p.y = max(p.y, -0.40)
        p = Vector((p.x * math.cos(turn) + p.z * math.sin(turn), p.y, p.z * math.cos(turn) - p.x * math.sin(turn)))
        local[v] = Vector((p.x * size[0], p.y * size[1], p.z * size[2])) * 0.92
    for v, p in local.items():
        v.co = to_blender(b.world(Vector(center) + p))
    faces = list(dict.fromkeys(f for v in made for f in v.link_faces))
    b._paint(faces, "RubbleStone", True)
    reach = max(size) * 0.62
    for f in faces:
        a = [local[v] for v in f.verts]
        n = (a[1] - a[0]).cross(a[2] - a[0])
        axis = max(range(3), key=lambda k: abs(n[k]))
        i, j = ((2, 1), (0, 2), (0, 1))[axis]
        b._set_uv(f, {v: (u0 + local[v][i] / reach * half, 1 - v0 + local[v][j] / reach * half) for v in f.verts})
    return faces


def dressed(b: Builder, center, size, seed: int, bevel: float = 0.014):
    """A squared block of one stone: its faces show the inside of a single stone of the map, never a mortar joint."""
    faces = b.box(center, size, "RubbleStone", bevel=0.0)
    u0, v0, half = STONES[seed % len(STONES)]
    reach = max(size) / 2
    where = {}
    for f in faces:
        for v in f.verts:
            where[v] = None
    rot, origin = b._stack[-1]
    inverse = rot.transposed()
    from kestrel_art import from_blender

    if bevel > 0:
        edges = list(dict.fromkeys(e for f in faces for e in f.edges))
        made = bmesh.ops.bevel(b.bm, geom=edges + list(where), offset=bevel, segments=1, affect="EDGES", profile=0.5, clamp_overlap=True, material=-1)
        faces = list(dict.fromkeys([*(f for f in faces if f.is_valid), *made["faces"]]))
        b._paint(faces, "RubbleStone")
    for f in faces:
        f.normal_update()
        n = inverse @ from_blender(f.normal)
        i, j = ((2, 1), (0, 2), (0, 1))[max(range(3), key=lambda k: abs(n[k]))]
        at = {v: inverse @ (from_blender(v.co) - origin) - Vector(center) for v in f.verts}
        b._set_uv(f, {v: (u0 + p[i] / reach * half * 0.95, 1 - v0 + p[j] / reach * half * 0.95) for v, p in at.items()})
    return faces


def rubble_wall(b: Builder, wall: kit.Wall, y0: float, y1: float, openings=(), reveal: float = 0.30, below: float = 0.0, rough: float = 0.014, seed: int = 1, cell: float = 0.34):
    """A wall of rubble masonry with deep reveals. Its face is uneven between the openings, and `below` metres of it stand in the ground."""
    shift = wall.origin[0] * 0.23 + wall.origin[2] * 0.31
    uv = lambda x, y: ((x + shift) / 2.0, y / 2.0)  # noqa: E731
    for xa, ya, xb, yb in solid(wall.length, y0 - below, y1, openings):
        nu, nv = max(1, round((xb - xa) / cell)), max(1, round((yb - ya) / cell))

        def point(u, v, xa=xa, ya=ya, xb=xb, yb=yb):
            x, y = xa + (xb - xa) * u, ya + (yb - ya) * v
            edge = min((x - o[0]) * (x - o[0]) + (y - min(max(y, o[1]), o[3])) ** 2 for o in [*((o[0], o[1], o[0], o[3]) for o in openings), *((o[2], o[1], o[2], o[3]) for o in openings), (-9, 0, 0, 0)])
            calm = kit.smooth01(math.sqrt(max(0.0, edge)) / 0.3) * kit.smooth01(min(x, wall.length - x) / 0.25)
            for o in openings:
                if o[0] <= x <= o[2]:
                    calm *= kit.smooth01(min(abs(y - o[1]), abs(y - o[3])) / 0.3)
            return (x, y, rough * calm * kit.ripple(x * 2.6 + shift, y * 3.3, seed))

        b.sheet(point, nu, nv, "RubbleStone", facing=(0, 0, 1), uv=lambda u, v, xa=xa, ya=ya, xb=xb, yb=yb: uv(xa + (xb - xa) * u, ya + (yb - ya) * v))
    for x0, ya, x1, yb in openings:
        d = -reveal
        for ring, coords in (([(x0, ya, 0), (x0, ya, d), (x0, yb, d), (x0, yb, 0)], [(0, ya), (d, ya), (d, yb), (0, yb)]), ([(x1, ya, d), (x1, ya, 0), (x1, yb, 0), (x1, yb, d)], [(d, ya), (0, ya), (0, yb), (d, yb)]),
                             ([(x0, yb, 0), (x0, yb, d), (x1, yb, d), (x1, yb, 0)], [(x0, 0), (x0, d), (x1, d), (x1, 0)]), ([(x0, ya, d), (x0, ya, 0), (x1, ya, 0), (x1, ya, d)], [(x0, d), (x0, 0), (x1, 0), (x1, d)])):
            verts = [b.bm.verts.new(to_blender(b.world(p))) for p in ring]
            face = b.bm.faces.new(verts)
            b._paint([face], "RubbleStone")
            b._set_uv(face, {v: uv(*c) for v, c in zip(verts, coords)})


def quoins(b: Builder, x: float, z: float, y0: float, y1: float, turn: float, seed: int, size=(0.42, 0.30, 0.30)):
    """Dressed corner stones, long and short in turn; the corner is at (x, z) and `turn` is the yaw of the wall on its left."""
    y, k = y0, 0
    with b.push((x, 0, z), turn):
        while y < y1 - 0.12:
            h = min(size[1] * (0.9 + 0.2 * ((seed * 7 + k * 13) % 10) / 10), y1 - y)
            long, short = (size[0], size[2]) if k % 2 else (size[2], size[0])
            dressed(b, (-long / 2 + 0.022, y + h / 2, -short / 2 + 0.022), (long, h - 0.012, short), seed * 3 + k)
            y, k = y + h, k + 1


# --- timber walls ---------------------------------------------------------------------------------


def log_end(b: Builder, points, out, seed: float):
    """The sawn end of a log: the ring picture's heart in the middle of the polygon."""
    pts = [Vector(p) for p in points]
    middle = sum(pts, Vector((0, 0, 0))) / len(pts)
    n = Vector(out).normalized()
    side = Vector((0, 1, 0)).cross(n).normalized() if abs(n.y) < 0.9 else Vector((1, 0, 0))
    up = n.cross(side)
    if (pts[1] - pts[0]).cross(pts[2] - pts[1]).dot(n) < 0:
        pts = pts[::-1]
    from kestrel_scans import SHEET, TRIMS

    band = TRIMS["TrimTimber"]["end"]
    tall = band.y1 - band.y0
    reach = max((p - middle).length for p in pts)
    scale = 0.36 * tall / SHEET / reach
    u0, v0 = (int(seed * 997) % 10 + 0.5) * tall / SHEET, 1 - (band.y0 + 0.62 * tall) / SHEET
    verts = [b.bm.verts.new(to_blender(b.world(p))) for p in pts]
    face = b.bm.faces.new(verts)
    b._paint([face], "TrimTimber:end")
    b._set_uv(face, {v: (u0 + (p - middle).dot(side) * scale, v0 + (p - middle).dot(up) * scale) for v, p in zip(verts, pts)})


def log_wall(b: Builder, wall: kit.Wall, y0: float, courses: int, rng: random.Random, openings=(), course: float = 0.215, thick: float = 0.17, lap: float = 0.21, tones=LOGS, offset: bool = False):
    """A wall of hewn logs. They run past both corners by `lap`; the walls round the corner take `offset`, half a course higher,
    so the stubs of both cross as in a real corner. Its outer face is z = 0."""
    h, w, e = course / 2, thick / 2, 0.034
    profile = [(-w, -h + e), (-w + e, -h), (w - e, -h), (w, -h + e), (w, h - e), (w - e, h), (-w + e, h), (-w, h - e)]
    base = y0 + (h if offset else 0.0)
    top = base + course * courses
    for xa, ya, xb, yb in solid(wall.length, y0, top, openings):
        b.poly([(xa, ya, -thick + 0.02), (xb, ya, -thick + 0.02), (xb, yb, -thick + 0.02), (xa, yb, -thick + 0.02)], kit.DARK[2])
    for k in range(-1 if offset else 0, courses):
        y = base + course * k + h
        cuts = [(-lap + rng.uniform(-0.035, 0.03), wall.length + lap + rng.uniform(-0.03, 0.035))]
        for o in openings:
            if o[1] < y + h * 0.6 and o[3] > y - h * 0.6:
                cuts = [piece for a, c in cuts for piece in ((a, min(c, o[0])), (max(a, o[2]), c)) if piece[1] - piece[0] > 0.02]
        tone, out = rng.choice(tones), rng.uniform(-0.010, 0.006)
        for a, c in cuts:
            sag = rng.uniform(-0.004, 0.004)
            low = max(profile[1][1], y0 - y) if k < 0 else profile[1][1]
            ring = [(px, max(py, low + (e if abs(px) >= w - 1e-6 else 0.0) * 0) if k < 0 else py) for px, py in profile]
            b.section((a, y - sag, -w + out), (c, y + sag, -w + out), ring, tone, caps=False)
            for x, side in ((a, -1), (c, 1)):
                if (side < 0 and a < 0) or (side > 0 and c > wall.length):
                    log_end(b, [(x, y + (sag if side > 0 else -sag) + py, -w + out + px) for px, py in ring], (side, 0, 0), rng.random())
    # Planks line each opening and hide the cut logs.
    for x0, ya, x1, yb in openings:
        for x in (x0 + 0.012, x1 - 0.012):
            b.box((x, (ya + yb) / 2, -w + 0.012), (0.045, yb - ya + 0.04, thick + 0.03), "TrimJoinery:stain", bevel=0.006)
        b.box(((x0 + x1) / 2, yb - 0.010, -w + 0.012), (x1 - x0, 0.045, thick + 0.03), "TrimJoinery:stain", bevel=0.006)
    return top


def board_wall(b: Builder, wall: kit.Wall, foot: float, top, rng: random.Random, tones=kit.DARK, board: float = 0.22, openings=(), tip: float = 0.075, batten: float = 0.052, corners: bool = True):
    """Boards and cover battens for large walls, a quarter of `board_gable`'s triangles: only what can be seen from outside is there.

    `top(x)` is the height the boards run to. Feet are cut to points when `tip` is positive.
    """
    n = max(1, round(wall.length / board))
    w = wall.length / n
    drop = lambda x: 0.0 if tip <= 0 else tip  # noqa: E731,ARG005
    for xa, xb in zip(*(lambda c: (c, c[1:]))(sorted({0.0, wall.length / 2, wall.length, *(v for o in openings for v in (o[0], o[2]))}))):
        start = foot + 0.6 * tip
        for o in [*sorted((o for o in openings if o[0] < (xa + xb) / 2 < o[2]), key=lambda o: o[1]), None]:
            ya, yb = (o[1], o[1]) if o else (top(xa), top(xb))
            if min(ya, yb) - start > 0.01 or (max(ya, yb) - start > 0.3 and not o):
                b.poly([(xa, start, 0.001), (xb, start, 0.001), (xb, max(yb, start + 0.001), 0.001), (xa, max(ya, start + 0.001), 0.001)], kit.DARK[2])
            start = o[3] if o else start
    for k in range(n):
        x0, x1, m = k * w, (k + 1) * w, (k + 0.5) * w
        z = 0.022 + rng.uniform(-0.004, 0.004)
        spans, start = [], foot - rng.uniform(0, 0.012)
        for o in sorted((o for o in openings if o[0] < m < o[2]), key=lambda o: o[1]):
            spans.append((start, o[1]))
            start = o[3]
        spans.append((start, None))
        tone = rng.choice(tones)
        for number, (low, high) in enumerate(spans):
            ta, tb = (high, high) if high is not None else (top(x0), top(x1))
            if min(ta, tb) - low < 0.05:
                continue
            if number == 0 and tip > 0:
                b.poly([(x0, low + tip, z), (m, low, z), (x1, low + tip, z), (x1, tb, z), (x0, ta, z)], tone)
                b.poly([(x0, low + tip, 0.0), (m, low, 0.0), (m, low, z), (x0, low + tip, z)], tone)
                b.poly([(m, low, 0.0), (x1, low + tip, 0.0), (x1, low + tip, z), (m, low, z)], tone)
            else:
                b.poly([(x0, low, z), (x1, low, z), (x1, tb, z), (x0, ta, z)], tone)
                if number == 0:
                    b.poly([(x0, low, 0.0), (x1, low, 0.0), (x1, low, z), (x0, low, z)], tone)
    e = 0.009
    for k in range(1, n):
        x = k * w + rng.uniform(-0.006, 0.006)
        low = foot + drop(x) * 0.9
        spans, start = [], low
        for o in sorted((o for o in openings if o[0] - 0.02 < x < o[2] + 0.02), key=lambda o: o[1]):
            spans.append((start, o[1]))
            start = o[3]
        spans.append((start, top(x) - 0.01))
        tone = rng.choice(tones)
        for ya, yb in spans:
            if yb - ya < 0.10:
                continue
            a, c = x - batten / 2, x + batten / 2
            for quad in ([(a, ya, 0.015), (a + e, ya, 0.044), (a + e, yb, 0.044), (a, yb, 0.015)], [(a + e, ya, 0.044), (c - e, ya, 0.044), (c - e, yb, 0.044), (a + e, yb, 0.044)], [(c - e, ya, 0.044), (c, ya, 0.015), (c, yb, 0.015), (c - e, yb, 0.044)]):
                b.poly(quad, tone)
    if corners:
        for xa, xb in ((-0.050, 0.070), (wall.length - 0.070, wall.length + 0.019)):
            y1 = min(top(max(0.0, xa)), top(min(wall.length, xb))) - 0.01
            b.box(((xa + xb) / 2, (foot + tip * 0.9 + y1) / 2, 0.032), (xb - xa, y1 - foot - tip * 0.9, 0.030), rng.choice(tones), bevel=0.004)


# --- roofs ----------------------------------------------------------------------------------------


def stone_weights(b: Builder, roof: kit.Roof, rng: random.Random, rows=(0.22, 0.52, 0.82), size: float = 0.27, spacing: float = 0.85, clear=(), snow: float = 0.0):
    """Poles across the shingles with a stone every step, which is what held an unnailed roof down. `clear`: (side, s, z, radius) kept free."""
    for side in (-1, 1):
        for number, part in enumerate(rows):
            s = roof.length * part
            a, c = roof.at(side, s, roof.z0 + 0.06, 0.085), roof.at(side, s + rng.uniform(-0.03, 0.03), roof.z1 - 0.06, 0.085)
            b.tube(a, c, 0.048, rng.choice(kit.GREY), sides=7, radius_b=0.036)
            z = roof.z0 + 0.30 + rng.uniform(0, 0.3)
            while z < roof.z1 - 0.25:
                if not any(q == side and math.hypot(s - cs, z - cz) < r for q, cs, cz, r in clear):
                    k = size * rng.uniform(0.75, 1.20)
                    p = roof.at(side, s - 0.055 - k * 0.42, z, 0.045 + k * 0.23)
                    with b.push_axes(p, roof_axis(roof, side), roof_normal(roof, side)):
                        boulder(b, (0, 0, 0), (k * 1.12, k * 0.62, k * rng.uniform(0.85, 1.1)), rng.randrange(10**6), steps=2 if size > 0.2 else 1)
                z += spacing * rng.uniform(0.75, 1.25)


def roof_normal(roof: kit.Roof, side: int):
    return (side * math.sin(roof.pitch), math.cos(roof.pitch), 0.0)


def roof_axis(roof: kit.Roof, side: int):
    return (side * math.cos(roof.pitch), -math.sin(roof.pitch), 0.0)


def corrugated(b: Builder, roof: kit.Roof, rng: random.Random, over: float = 0.06, wave: float = 0.10, deep: float = 0.016, rows: int = 3, rusty: float = 0.35):
    """Roofing iron in lapped sheets with real waves, nailed over the boarding; `rusty` is the share of old sheets."""
    from kestrel_scans import SHEET, TRIMS

    waves = max(4, round((roof.z1 - roof.z0 + 0.04) / wave))
    pitch = (roof.z1 - roof.z0 + 0.04) / waves
    around = (0.0, 0.25, 0.5, 0.75, 1.0)
    for side in (-1, 1):
        for row in range(rows):
            s0, s1 = (roof.length + over) * row / rows - (0.10 if row else 0.0), (roof.length + over) * (row + 1) / rows
            lift0, lift1 = 0.012, 0.012 + (0.010 if row < rows - 1 else 0.0)
            sheet = None
            for k in range(waves):
                if k % 8 == 0:
                    sheet = "TrimVillage:rust" if rng.random() < rusty else "TrimJoinery:zinc"
                    start, jog = rng.random(), rng.uniform(-0.02, 0.02) if row else 0.0
                band = TRIMS[sheet.split(":")[0]][sheet.split(":")[1]]
                v0, v1 = 1 - (band.y1 - 2) / SHEET, 1 - (band.y0 + 2) / SHEET
                line = [(roof.z0 - 0.02 + pitch * (k + t), deep * (1 - math.cos(t * math.tau)) / 2) for t in around]
                verts = [[b.bm.verts.new(to_blender(b.world(roof.at(side, s, z, lift + y)))) for z, y in line] for s, lift in ((s0 + jog, lift0), (s1 + jog, lift1))]
                for i in range(len(around) - 1):
                    ring = [verts[0][i], verts[0][i + 1], verts[1][i + 1], verts[1][i]]
                    v = [v0 + (v1 - v0) * around[i], v0 + (v1 - v0) * around[i + 1]]
                    coords = [(start + s0 / 2, v[0]), (start + s0 / 2, v[1]), (start + s1 / 2, v[1]), (start + s1 / 2, v[0])]
                    if side < 0:
                        ring, coords = ring[::-1], coords[::-1]
                    face = b.bm.faces.new(ring[::-1])
                    b._paint([face], sheet, True)
                    b._set_uv(face, dict(zip(ring, coords)))
    b.pipe([(0, roof.ridge + 0.035, roof.z0 - 0.03), (0, roof.ridge + 0.035, roof.z1 + 0.03)], 0.06, "TrimJoinery:zinc", sides=10)
    for side in (-1, 1):
        a, c = roof.at(side, 0.0, 0, 0.034), roof.at(side, 0.19, 0, 0.036)
        b.plate([(a[0], a[1], roof.z0 - 0.03), (c[0], c[1], roof.z0 - 0.03), (c[0], c[1], roof.z1 + 0.03), (a[0], a[1], roof.z1 + 0.03)][:: side], roof_normal(roof, side), 0.004, "TrimJoinery:zinc")


def gutter(b: Builder, roof: kit.Roof, side: int, down=None, foot: float = 0.0, wall: float = 0.0, radius: float = 0.062):
    """A half-round zinc gutter on hooks along one eave. `down` is (z of the pipe): it runs back to the wall at |x| = `wall` and down to `foot`."""
    x, y, _ = roof.at(side, roof.length + 0.07, 0.0, -0.035)
    z0, z1 = roof.z0 + 0.02, roof.z1 - 0.02
    for r, face in ((radius, (0, -1, 0)), (radius - 0.006, (0, 1, 0))):
        b.sheet(lambda u, v, r=r: (x + r * math.cos(math.pi * (1 + v)), y + r * math.sin(math.pi * (1 + v)), z0 + (z1 - z0) * u), 2, 6, "TrimJoinery:zinc", facing=face)
    for z in (z0, z1):
        b.poly([(x + radius * math.cos(math.pi * (1 + k / 6)), y + radius * math.sin(math.pi * (1 + k / 6)), z) for k in range(7)][:: -1 if z == z0 else 1], "TrimJoinery:zinc")
    b.tube((x + side * radius, y, z0), (x + side * radius, y, z1), 0.009, "TrimJoinery:zinc", sides=6)
    count = max(2, round((z1 - z0) / 0.9))
    for k in range(count + 1):
        z = z0 + 0.12 + (z1 - z0 - 0.24) * k / count
        b.box((x, y - radius - 0.004, z), (0.09, 0.006, 0.022), "TrimJoinery:iron")
    if down is not None:
        w = side * (wall + 0.07)
        b.pipe([(x, y - radius + 0.01, down), (x, y - radius - 0.10, down), (w, y - radius - 0.10 - abs(x - w) * 0.55, down), (w, foot, down)], 0.040, "TrimJoinery:zinc", sides=8, bend=0.10, steps=2)
        for up in (0.25, 0.75):
            b.torus((w, foot + (y - foot) * up, down), (0, 1, 0), 0.043, 0.006, "TrimJoinery:iron", segments=10, sides=4)


# --- joinery --------------------------------------------------------------------------------------


def baluster_rail(b: Builder, x0: float, x1: float, y: float, z: float, rng: random.Random, height: float = 0.98, board: float = 0.155, tone=None, posts=()):
    """A railing of sawn boards whose edges leave a figure between neighbours, between two rails; it faces +Z."""
    tone = tone or kit.DARK
    n = max(2, round((x1 - x0) / board))
    w = (x1 - x0) / n
    low, high = y + 0.10, y + height - 0.06
    h = high - low
    shape = [(0.0, 0.0), (0.0, 0.26), (0.34, 0.36), (0.12, 0.50), (0.34, 0.64), (0.0, 0.74), (0.0, 1.0)]
    for k in range(n):
        m, half = x0 + (k + 0.5) * w, w / 2 - 0.004
        right = [(m + half * (1 - cut), low + h * up) for cut, up in shape]
        left = [(2 * m - px, py) for px, py in reversed(right)]
        zz = z + rng.uniform(-0.002, 0.002)
        b.plate([(px, py, zz) for px, py in right + left], (0, 0, 1), 0.024, rng.choice(tone))
    mid, length = (x0 + x1) / 2, x1 - x0
    b.box((mid, y + height - 0.03, z + 0.012), (length + 0.06, 0.06, 0.115), rng.choice(tone), bevel=0.012)
    for up in (0.14, height - 0.12):
        b.box((mid, y + up, z - 0.022), (length, 0.075, 0.045), rng.choice(tone), bevel=0.006)
    for x in posts:
        b.box((x, y + height / 2 - 0.02, z - 0.045), (0.10, height, 0.10), kit.HEWN, bevel=0.010)


def balcony(b: Builder, x0: float, x1: float, y: float, depth: float, rng: random.Random, ends=(True, True), post_top: float | None = None, brackets: float = 1.6, tone=None):
    """A balcony on a wall's frame: shaped joists out of the wall, floor boards, railing on the front and the open ends, posts up to `post_top`."""
    count = max(2, round((x1 - x0) / brackets) + 1)
    for k in range(count):
        x = x0 + 0.12 + (x1 - x0 - 0.24) * k / (count - 1)
        head = [(-0.05, -0.02), (-0.05, -0.22), (depth - 0.20, -0.22), (depth - 0.12, -0.17), (depth - 0.09, -0.12), (depth, -0.10), (depth, -0.02)]
        b.plate([(x - 0.065, y + py, pz) for pz, py in head], (1, 0, 0), 0.13, kit.HEWN, bevel=0.008)
        b.beam((x, y - 0.62, 0.02), (x, y - 0.20, depth * 0.55), 0.09, 0.08, kit.HEWN, bevel=0.007)
    n = max(3, round(depth / 0.16))
    for k in range(n):
        b.box(((x0 + x1) / 2, y, depth * (k + 0.5) / n), (x1 - x0, 0.036, depth / n - 0.006), rng.choice(kit.GREY), bevel=0.004)
    b.box(((x0 + x1) / 2, y - 0.02, depth + 0.012), (x1 - x0 + 0.03, 0.16, 0.030), rng.choice(tone or kit.DARK), bevel=0.006)
    baluster_rail(b, x0 + 0.05, x1 - 0.05, y, depth - 0.05, rng, tone=tone)
    for x, side, wanted in ((x0, -1, ends[0]), (x1, 1, ends[1])):
        if wanted:
            with b.push((x, 0, depth / 2 if side > 0 else depth / 2), yaw=90 * side):
                baluster_rail(b, -depth / 2 + 0.05, depth / 2 - 0.02, y, -0.05, rng, tone=tone)
    for k in range(count):
        x = x0 + 0.12 + (x1 - x0 - 0.24) * k / (count - 1)
        top = post_top(x) if callable(post_top) else post_top
        if top is not None:
            b.box((x, (y + top) / 2, depth - 0.09), (0.12, top - y, 0.12), kit.HEWN, bevel=0.012)
        else:
            b.box((x, y + 0.48, depth - 0.10), (0.10, 0.98, 0.09), kit.HEWN, bevel=0.010)


def gate(b: Builder, x: float, y: float, width: float, height: float, rng: random.Random, reveal: float = 0.10, tones=("TrimVillage:oxblood",), frame: str = "TrimJoinery:stain", leaves: int = 2):
    """A boarded barn or workshop gate: ledged and braced leaves on long strap hinges, a bar and a ring, in a heavy frame."""
    d = -reveal
    for sx in (x - 0.07, x + width + 0.07):
        b.box((sx, y + height / 2 + 0.05, d + 0.10), (0.18, height + 0.10, 0.22), frame, bevel=0.012)
    b.box((x + width / 2, y + height + 0.10, d + 0.10), (width + 0.44, 0.20, 0.24), frame, bevel=0.014)
    w = width / leaves
    for leaf in range(leaves):
        x0 = x + leaf * w
        n = max(3, round(w / 0.19))
        for k in range(n):
            cx, bw = x0 + (k + 0.5) * w / n, w / n - 0.006
            b.box((cx, y + height / 2 + 0.01, d + 0.02 + rng.uniform(-0.002, 0.002)), (bw, height - 0.03, 0.040), rng.choice(tones), bevel=0.006)
        hinge = 1 if leaf else -1  # which side it turns on
        for up in (0.14, 0.86):
            b.box((x0 + w / 2, y + height * up, d + 0.052), (w - 0.06, 0.15, 0.028), rng.choice(tones), bevel=0.007)
            edge = x0 + (w - 0.02 if hinge > 0 else 0.02)
            reach = edge - hinge * w * 0.80
            yh = y + height * up
            pts = [(edge, yh - 0.028, d + 0.067), (reach, yh - 0.012, d + 0.067), (reach - hinge * 0.05, yh, d + 0.067), (reach, yh + 0.012, d + 0.067), (edge, yh + 0.028, d + 0.067)]
            b.plate(pts if hinge < 0 else pts[::-1], (0, 0, 1), 0.007, "TrimJoinery:iron")
            b.tube((edge, yh - 0.05, d + 0.074), (edge, yh + 0.05, d + 0.074), 0.018, "TrimJoinery:iron", sides=8)
        a, c = (x0 + w - 0.10, y + height * 0.14 + 0.08), (x0 + 0.10, y + height * 0.86 - 0.08)
        if hinge < 0:
            a, c = (x0 + 0.10, a[1]), (x0 + w - 0.10, c[1])
        b.beam((a[0], a[1], d + 0.052), (c[0], c[1], d + 0.052), 0.14, 0.026, rng.choice(tones), bevel=0.006)
    if leaves == 2:
        mid = x + width / 2
        b.box((mid, y + height * 0.50, d + 0.075), (min(0.9, width * 0.4), 0.085, 0.045), "TrimTimber:brown0", bevel=0.010)
        for sx in (mid - 0.24, mid + 0.24):
            b.box((sx, y + height * 0.50, d + 0.086), (0.045, 0.14, 0.055), "TrimJoinery:iron", bevel=0.006)


def steps(b: Builder, x: float, width: float, top: float, z: float, count: int, rng: random.Random, going: float = 0.30, rail: int = 0):
    """Stone steps down from `top` to the ground in front of a wall's frame; each block goes on into the ground. `rail`: an iron handrail on that side."""
    for k in range(count):
        height = top * (count - k) / count
        zz = z + going * (k + 0.5)
        b.box((x, (height - 0.07 - kit.FOUNDATION) / 2, zz), (width + 0.05 * k, height - 0.07 + kit.FOUNDATION, going + 0.02), "RubbleStone", bevel=0.02)
        # The tread: two or three slabs side by side, no two joints above each other.
        wide = width + 0.06 + 0.05 * k
        cuts = [0.0, 0.56, 1.0] if k % 2 else [0.0, 0.31, 0.70, 1.0]
        for number, (a, c) in enumerate(zip(cuts, cuts[1:])):
            dressed(b, (x - wide / 2 + wide * (a + c) / 2, height - 0.037, zz + 0.012), (wide * (c - a) - 0.008, 0.074, going + 0.05), rng.randrange(8) + number, bevel=0.012)
    if rail:
        rx, end = x + rail * (width / 2 + 0.07), z + going * count + 0.06
        b.pipe([(rx, -kit.FOUNDATION, end), (rx, 0.92, end), (rx, top + 0.92, z + 0.10), (rx, top + 0.92, z)], 0.018, "TrimJoinery:iron", sides=7, bend=0.10, steps=2)


# --- the sun terrace ------------------------------------------------------------------------------


def _cell_disc(b: Builder, y: float, radius: float, cell: str, sides: int = 20, up: bool = True):
    from kestrel_scans import SHEET, TRIMS

    band = TRIMS["TrimVillage"][cell]
    x0, x1 = band.cell
    u0, v0 = (x0 + 32.0) / SHEET, 1 - (band.y0 + (band.y1 - band.y0) / 2) / SHEET
    r = 30.0 / SHEET
    ring = [(math.cos(math.tau * k / sides), math.sin(math.tau * k / sides)) for k in range(sides)]
    verts = [b.bm.verts.new(to_blender(b.world((radius * c, y, -radius * s)))) for c, s in ring]
    face = b.bm.faces.new(verts if up else verts[::-1])
    b._paint([face], f"TrimVillage:{cell}")
    b._set_uv(face, {v: (u0 + r * c, v0 + r * s) for v, (c, s) in zip(verts, ring)})
    return ring


def table(b: Builder, x: float, y: float, z: float, seed: int, radius: float = 0.46, cloth: str | None = "check", top: float = 0.74):
    """A round garden table on a pedestal, its cloth hanging in folds; without `cloth` it shows its boards."""
    from kestrel_scans import SHEET, TRIMS

    rng = random.Random(seed)
    with b.push((x, y, z), rng.uniform(0, 90)):
        b.lathe((0, 0, 0), (0, 1, 0), [(0.0, 0.0), (0.21, 0.0), (0.21, 0.025), (0.06, 0.05), (0.028, 0.10), (0.028, top - 0.04), (0.10, top - 0.03), (0.0, top - 0.03)], "TrimJoinery:iron", segments=12)
        if cloth is None:
            b.lathe((0, 0, 0), (0, 1, 0), [(0.0, top - 0.03), (radius, top - 0.03), (radius, top), (0.0, top)], "TrimJoinery:green0", segments=20)
            return
        ring = _cell_disc(b, top + 0.004, radius, cloth)
        band = TRIMS["TrimVillage"][cloth]
        drop, n = 0.20, len(ring)
        u0, v1 = (band.cell[0] + 70.0) / SHEET, 1 - (band.y0 + 2) / SHEET
        tall = drop / (2 * radius) * 60.0 / SHEET
        low = [(radius * (1.0 + 0.10 * math.sin(4 * math.tau * k / n + seed) + 0.02), top - drop * (0.90 + 0.10 * math.cos(4 * math.tau * k / n + seed))) for k in range(n)]
        for k in range(n):
            j = (k + 1) % n
            (ca, sa), (cb, sb) = ring[k], ring[j]
            pts = [(low[k][0] * ca, low[k][1], -low[k][0] * sa), (low[j][0] * cb, low[j][1], -low[j][0] * sb), (radius * cb, top + 0.004, -radius * sb), (radius * ca, top + 0.004, -radius * sa)]
            verts = [b.bm.verts.new(to_blender(b.world(p))) for p in pts]
            face = b.bm.faces.new(verts)
            b._paint([face], f"TrimVillage:{cloth}", True)
            ua, ub = u0 + k * 7.5 / SHEET, u0 + (k + 1) * 7.5 / SHEET
            b._set_uv(face, dict(zip(verts, ((ua, v1 - tall), (ub, v1 - tall), (ub, v1), (ua, v1)))))


def chair(b: Builder, x: float, y: float, z: float, yaw: float, rng: random.Random, paint: str = "TrimJoinery:green"):
    """An iron folding garden chair with wooden slats, as on every guest terrace of the 1950s; it looks along its +Z."""
    with b.push((x, y, z), yaw):
        for sx in (-0.19, 0.19):
            b.pipe([(sx, 0.0, 0.20), (sx, 0.45, -0.17), (sx, 0.86, -0.25)], 0.009, "TrimJoinery:iron", sides=5)
            b.pipe([(sx * 0.9, 0.0, -0.22), (sx * 0.9, 0.44, 0.17)], 0.009, "TrimJoinery:iron", sides=5)
        for sz, sy in ((0.20, 0.02), (-0.22, 0.02)):
            b.tube((-0.19, sy, sz), (0.19, sy, sz), 0.008, "TrimJoinery:iron", sides=5, caps=False)
        for k in range(5):
            b.box((0, 0.455, -0.155 + k * 0.078), (0.42, 0.018, 0.064), f"{paint}{rng.randrange(2)}", bevel=0.004)
        for up in (0.66, 0.79):
            lean = -0.17 - (up - 0.45) * 0.195
            b.box((0, up, lean), (0.42, 0.075, 0.016), f"{paint}{rng.randrange(2)}", bevel=0.004)


def parasol(b: Builder, x: float, y: float, z: float, seed: int, radius: float = 1.25, height: float = 2.35, closed: bool = False):
    """A canvas parasol of eight gores in two colours with a scalloped valance, or furled round its pole."""
    from kestrel_scans import SHEET, TRIMS

    band = TRIMS["TrimVillage"]["awning"]
    v0, v1 = 1 - (band.y1 - 2) / SHEET, 1 - (band.y0 + 2) / SHEET
    rng = random.Random(seed)
    with b.push((x, y, z), rng.uniform(0, 45)):
        b.tube((0, 0.0, 0), (0, height + 0.02, 0), 0.021, "TrimTimber:brown0", sides=8)
        b.lathe((0, 0, 0), (0, 1, 0), [(0.0, 0.0), (0.24, 0.0), (0.24, 0.07), (0.05, 0.11), (0.0, 0.11)], "TrimJoinery:iron", segments=14)
        b.lathe((0, height, 0), (0, 1, 0), [(0.03, 0.0), (0.028, 0.03), (0.012, 0.06), (0.0, 0.065)], "TrimJoinery:brass", segments=8)

        def gore(points, colour: int, facing_out: bool):
            verts = [b.bm.verts.new(to_blender(b.world(p))) for p in points]
            face = b.bm.faces.new(verts if facing_out else verts[::-1])
            b._paint([face], "TrimVillage:awning", True)
            u = (colour + rng.randrange(8) * 2) / 16  # inside one stripe
            where = ((0.012, 0.0), (0.050, 0.0), (0.050, 1.0), (0.012, 1.0)) if len(points) == 4 else ((0.012, 0.0), (0.050, 0.0), (0.031, 1.0))
            b._set_uv(face, {v: (u + c[0], v0 + (v1 - v0) * c[1]) for v, c in zip(verts, where)})

        if closed:
            line = [(0.045, height - 0.02), (0.085, height - 0.55), (0.12, height - 1.05), (0.075, height - 1.22)]
            for k in range(8):
                a, c = math.tau * k / 8, math.tau * (k + 1) / 8
                for (r0, y0), (r1, y1) in zip(line, line[1:]):
                    puff = 1.0 if k % 2 else 0.78
                    gore([(r1 * puff * math.cos(a), y1, -r1 * puff * math.sin(a)), (r1 * (1.78 - puff) * math.cos(c), y1, -r1 * (1.78 - puff) * math.sin(c)), (r0 * (1.78 - puff) * math.cos(c), y0, -r0 * (1.78 - puff) * math.sin(c)), (r0 * puff * math.cos(a), y0, -r0 * puff * math.sin(a))], k % 2, True)
            b.torus((0, height - 0.95, 0), (0, 1, 0), 0.115, 0.008, "TrimJoinery:brass", segments=10, sides=4)
            return
        drop = 0.42
        rings = [(0.0, height), (0.5 * radius, height - 0.42 * drop), (radius, height - drop)]
        for k in range(8):
            a, m, c = (math.tau * (k + t) / 8 for t in (0, 0.5, 1))
            at = lambda r, t, yy, dip=1.0: (r * dip * math.cos(t), yy, -r * dip * math.sin(t))  # noqa: E731
            for out in (True, False):
                for t0, t1 in ((a, m), (m, c)):
                    d0, d1 = (0.965 if abs(t - m) < 1e-9 else 1.0 for t in (t0, t1))
                    gore([at(rings[1][0], t0, rings[1][1], d0), at(rings[1][0], t1, rings[1][1], d1), at(0.02, m, height)], k % 2, out)
                    gore([at(rings[2][0], t0, rings[2][1], d0), at(rings[2][0], t1, rings[2][1], d1), at(rings[1][0], t1, rings[1][1], d1), at(rings[1][0], t0, rings[1][1], d0)], k % 2, out)
                    gore([at(rings[2][0], t0, rings[2][1] - (0.10 if d0 == 1.0 else 0.17), d0), at(rings[2][0], t1, rings[2][1] - (0.10 if d1 == 1.0 else 0.17), d1), at(rings[2][0], t1, rings[2][1], d1), at(rings[2][0], t0, rings[2][1], d0)], k % 2, out)
            b.tube((0, height - 0.62, 0), at(rings[1][0], a, rings[1][1] - 0.012), 0.006, "TrimJoinery:iron", sides=4, caps=False)
