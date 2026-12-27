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
from kestrel_art import Builder, from_blender, to_blender

LOGS = ("TrimTimber:hewn", "TrimTimber:dark0", "TrimTimber:dark1", "TrimTimber:hewn")
OLD_LOGS = ("TrimTimber:grey0", "TrimTimber:hewn", "TrimTimber:grey1", "TrimTimber:dark1")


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
    cut = rng.random()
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
    b._paint(faces, kit.ROCK, True)
    for f in faces:
        a = [local[v] for v in f.verts]
        n = (a[1] - a[0]).cross(a[2] - a[0])
        axis = max(range(3), key=lambda k: abs(n[k]))
        i, j = ((2, 1), (0, 2), (0, 1))[axis]
        kit.rock_uv(b, f, {v: (local[v][i], local[v][j]) for v in f.verts}, cut)
    return faces


def rubble_wall(b: Builder, wall: kit.Wall, y0: float, y1: float, openings=(), reveal: float = 0.30, below: float = 0.0, rough: float = 0.014, seed: int = 1, cell: float = 0.34, proud: float = 0.7):
    """A wall of rubble masonry with deep reveals. Its face is uneven between the openings, `proud` stones per square metre stand
    out of it, and `below` metres of it stand in the ground."""
    shift = wall.origin[0] * 0.23 + wall.origin[2] * 0.31
    uv = lambda x, y: ((x + shift) / 2.0, y / 2.0)  # noqa: E731
    for xa, ya, xb, yb in solid(wall.length, y0 - below, y1, openings):
        nu, nv = max(1, round((xb - xa) / cell)), max(1, round((yb - ya) / cell))

        def point(u, v, xa=xa, ya=ya, xb=xb, yb=yb):
            x, y = xa + (xb - xa) * u, ya + (yb - ya) * v
            edge = min((x - o[0]) * (x - o[0]) + (y - min(max(y, o[1]), o[3])) ** 2 for o in [*((o[0], o[1], o[0], o[3]) for o in openings), *((o[2], o[1], o[2], o[3]) for o in openings), (-9, 0, 0, 0)])
            calm = kit.smooth01(math.sqrt(max(0.0, edge)) / 0.3) * kit.smooth01(min(x, wall.length - x) / 0.25)
            calm *= kit.smooth01(min(x - xa, xb - x) / 0.2)  # flat where two pieces of the wall meet, or a slit opens between them
            for o in openings:
                if o[0] <= x <= o[2]:
                    calm *= kit.smooth01(min(abs(y - o[1]), abs(y - o[3])) / 0.3)
            return (x, y, rough * calm * kit.ripple(x * 2.6 + shift, y * 3.3, seed))

        b.sheet(point, nu, nv, "RubbleStone", facing=(0, 0, 1), uv=lambda u, v, xa=xa, ya=ya, xb=xb, yb=yb: uv(xa + (xb - xa) * u, ya + (yb - ya) * v))
    # Single stones stand out of the wall, so its outline and a low sun find something to catch on.
    rng = random.Random(seed * 31 + round(wall.length * 100))
    for _ in range(round(wall.length * max(0.0, y1 - y0) * proud)):
        w, h = rng.uniform(0.20, 0.38), rng.uniform(0.14, 0.24)
        x, y = rng.uniform(0.15, wall.length - 0.15 - w), rng.uniform(y0 + 0.03, max(y0 + 0.04, y1 - h - 0.02))
        if y + h < y1 and not any(x < o[2] + 0.06 and x + w > o[0] - 0.06 and y < o[3] + 0.06 and y + h > o[1] - 0.06 for o in openings):
            kit.face_stone(b, x, y, x + w, y + h, -0.02, rng.uniform(0.022, 0.048), rng)
    for x0, ya, x1, yb in openings:
        d, open_above = -reveal, yb >= y1 - 1e-6  # an opening up to the wall's top has no lintel
        for number, (ring, coords) in enumerate((([(x0, ya, 0), (x0, ya, d), (x0, yb, d), (x0, yb, 0)], [(0, ya), (d, ya), (d, yb), (0, yb)]), ([(x1, ya, d), (x1, ya, 0), (x1, yb, 0), (x1, yb, d)], [(d, ya), (0, ya), (0, yb), (d, yb)]),
                             ([(x0, yb, 0), (x0, yb, d), (x1, yb, d), (x1, yb, 0)], [(x0, 0), (x0, d), (x1, d), (x1, 0)]), ([(x0, ya, d), (x0, ya, 0), (x1, ya, 0), (x1, ya, d)], [(x0, d), (x0, 0), (x1, 0), (x1, d)]))):
            if open_above and number == 2:
                continue
            verts = [b.bm.verts.new(to_blender(b.world(p))) for p in ring]
            face = b.bm.faces.new(verts)
            b._paint([face], "RubbleStone")
            b._set_uv(face, {v: uv(*c) for v, c in zip(verts, coords)})


def quoins(b: Builder, x: float, z: float, y0: float, y1: float, turn: float, seed: int, size=(0.42, 0.30, 0.30), one_sided: bool = False):
    """Dressed corner stones, long and short in turn, or only along the front when `one_sided` (the end of a pier); the corner is at (x, z) and `turn` is the yaw of the wall on its left."""
    y, k = y0, 0
    with b.push((x, 0, z), turn):
        while y < y1 - 0.12:
            h = min(size[1] * (0.9 + 0.2 * ((seed * 7 + k * 13) % 10) / 10), y1 - y)
            long, short = (size[0], size[2]) if k % 2 else (size[2], size[0])
            short = 0.13 if one_sided else short
            out = 0.026 + 0.018 * ((seed * 5 + k * 7) % 10) / 10
            kit.dressed(b, (-long / 2 + out, y + h / 2, -short / 2 + out), (long, h - 0.012, short), seed * 3 + k, bevel=0.022, uneven=0.014)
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


def log_wall(b: Builder, wall: kit.Wall, y0: float, courses: int, rng: random.Random, openings=(), course: float = 0.215, thick: float = 0.17, lap: float = 0.21, tones=LOGS, offset: bool = False, bevel: float = 0.006):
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
            b.box((x, (ya + yb) / 2, -w + 0.012), (0.045, yb - ya + 0.04, thick + 0.03), "TrimJoinery:stain", bevel=bevel)
        b.box(((x0 + x1) / 2, yb - 0.010, -w + 0.012), (x1 - x0, 0.045, thick + 0.03), "TrimJoinery:stain", bevel=bevel)
    return top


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
                    face = b.bm.faces.new(ring)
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


def baluster_rail(b: Builder, x0: float, x1: float, y: float, z: float, rng: random.Random, height: float = 0.98, board: float = 0.185, tone=None, posts=()):
    """A railing of sawn boards whose edges leave a figure between neighbours, between two rails; it faces +Z."""
    tone = tone or kit.DARK
    n = max(2, round((x1 - x0) / board))
    w = (x1 - x0) / n
    low, high = y + 0.10, y + height - 0.06
    h = high - low
    shape = [(0.0, 0.0), (0.0, 0.30), (0.38, 0.50), (0.0, 0.70), (0.0, 1.0)]
    for k in range(n):
        m, half = x0 + (k + 0.5) * w, w / 2 - 0.004
        right = [(m + half * (1 - cut), low + h * up) for cut, up in shape]
        left = [(2 * m - px, py) for px, py in reversed(right)]
        zz, band = z + rng.uniform(-0.002, 0.002), rng.choice(tone)
        b.poly([(px, py, zz + 0.024) for px, py in right + left], band)
        b.poly([(m - half, low, zz), (m - half, high, zz), (m + half, high, zz), (m + half, low, zz)], band)
        for line in (right, left):  # the board's thickness, only where the figure is cut: elsewhere its neighbour hides it
            for (xa, ya), (xb, yb) in zip(line, line[1:]):
                if abs(xa - xb) > 1e-4:
                    b.poly([(xa, ya, zz + 0.024), (xa, ya, zz), (xb, yb, zz), (xb, yb, zz + 0.024)], band)
    mid, length = (x0 + x1) / 2, x1 - x0
    b.box((mid, y + height - 0.03, z + 0.012), (length + 0.06, 0.06, 0.115), rng.choice(tone), bevel=0.012)
    for up in (0.14, height - 0.12):
        b.box((mid, y + up, z - 0.022), (length, 0.075, 0.045), rng.choice(tone), bevel=0.006)
    for x in posts:
        b.box((x, y + height / 2 - 0.02, z - 0.045), (0.10, height, 0.10), kit.HEWN, bevel=0.010)


def fence_rail(b: Builder, x0: float, x1: float, y: float, z: float, rng: random.Random, height: float = 0.95, step: float = 1.7, below: float = 0.10):
    """A terrace railing: posts, a broad top board to put a glass on, and two rails between, silvered by the weather."""
    n = max(1, round((x1 - x0) / step))
    for k in range(n + 1):
        x = x0 + (x1 - x0) * k / n
        b.box((x, y + (height - below) / 2, z), (0.10, height + below, 0.10), kit.HEWN, bevel=0.010)
    for up, wide in ((0.34, 0.13), (0.62, 0.13)):
        for k in range(n):
            a, c = x0 + (x1 - x0) * k / n, x0 + (x1 - x0) * (k + 1) / n
            tone = rng.choice(kit.GREY)
            kit.member(b, a + 0.02, y + up - wide / 2, c - 0.02, y + up + wide / 2, z - 0.016, z + 0.016, tone, 0.006)
            b.poly([(c - 0.02, y + up - wide / 2, z - 0.016), (a + 0.02, y + up - wide / 2, z - 0.016), (a + 0.02, y + up + wide / 2, z - 0.016), (c - 0.02, y + up + wide / 2, z - 0.016)], tone)  # the guests' side
    kit.plank(b, ((x0 + x1) / 2, y + height + 0.012, z), (x1 - x0 + 0.14, 0.036, 0.17), kit.GREY[0], rng, bevel=0.010)


def toboggan(b: Builder, rng: random.Random, length: float = 1.95, width: float = 0.52, band: str = "TrimTimber:brown0"):
    """A slatted sledge for bringing people down, flat on X with its nose at +X: two runners bent up in front, slats, side rails."""
    for z in (-width / 2 + 0.05, width / 2 - 0.05):
        low = [(-length / 2, 0.0), (length / 2 - 0.34, 0.0), (length / 2 - 0.15, 0.045), (length / 2 - 0.02, 0.17)]
        high = [(length / 2 - 0.07, 0.19), (length / 2 - 0.19, 0.105), (length / 2 - 0.36, 0.085), (-length / 2 + 0.06, 0.085)]
        b.plate([(x, y, z - 0.016) for x, y in low + high], (0, 0, 1), 0.032, band, bevel=0.005)
        b.plate([(x, y - 0.006, z - 0.013) for x, y in low] + [(x, y, z - 0.013) for x, y in reversed(low)], (0, 0, 1), 0.026, "TrimJoinery:iron")
        for x in (-length * 0.36, 0.0, length * 0.26):
            b.box((x, 0.135, z), (0.05, 0.10, 0.035), band, bevel=0.005)
        b.tube((-length * 0.44, 0.195, z), (length * 0.36, 0.195, z), 0.016, band, sides=7)
    for k in range(8):
        x = -length / 2 + 0.10 + k * (length - 0.50) / 7
        b.box((x, 0.096, 0), (0.105, 0.018, width), rng.choice((band, "TrimTimber:grey0")), bevel=0.004)
    b.tube((length / 2 - 0.05, 0.175, -width / 2 + 0.05), (length / 2 - 0.05, 0.175, width / 2 - 0.05), 0.014, band, sides=7)


def awning(b: Builder, x0: float, x1: float, y: float, reach: float, drop: float, valance: float = 0.20, sag: float = 0.05):
    """A striped canvas awning on a wall's frame, on two iron arms, with a scalloped valance; its stripes run down it."""
    from kestrel_scans import SHEET, TRIMS

    band = TRIMS["TrimVillage"]["awning"]
    v0, v1 = 1 - (band.y1 - 2) / SHEET, 1 - (band.y0 + 2) / SHEET
    stripes = max(4, round((x1 - x0) / 0.125))
    n = stripes * 2
    u = lambda x: (x - x0) / (x1 - x0) * stripes / 16  # noqa: E731
    rows = [(0.0, 0.0), (0.5, 0.5), (1.0, 1.0)]
    at = lambda x, t: (x, y - drop * t - sag * math.sin(math.pi * t), 0.02 + reach * t)  # noqa: E731

    def face(points, uvs, front):
        verts = [b.bm.verts.new(to_blender(b.world(p))) for p in points]
        f = b.bm.faces.new(verts if front else verts[::-1])
        b._paint([f], "TrimVillage:awning", True)
        b._set_uv(f, dict(zip(verts, uvs)))

    for k in range(n):
        a, c = x0 + (x1 - x0) * k / n, x0 + (x1 - x0) * (k + 1) / n
        for front in (True, False):
            for (t0, _), (t1, _) in zip(rows, rows[1:]):
                face([at(a, t1), at(c, t1), at(c, t0), at(a, t0)], [(u(a), v0 + (v1 - v0) * (1 - t1)), (u(c), v0 + (v1 - v0) * (1 - t1)), (u(c), v0 + (v1 - v0) * (1 - t0)), (u(a), v0 + (v1 - v0) * (1 - t0))], front)
            la, lc = (valance * (0.62 if (k + i) % 2 == 0 else 1.0) for i in (0, 1))
            pa, pc = at(a, 1.0), at(c, 1.0)
            face([(a, pa[1] - la, pa[2] + 0.004), (c, pc[1] - lc, pc[2] + 0.004), pc, pa], [(u(a), v0), (u(c), v0), (u(c), v1), (u(a), v1)], front)
    front = at(0, 1.0)
    b.tube((x0, front[1] - 0.012, front[2] - 0.012), (x1, front[1] - 0.012, front[2] - 0.012), 0.014, "TrimJoinery:iron", sides=6)
    for x in (x0 + 0.03, x1 - 0.03):
        b.pipe([(x, y - drop - 0.35, 0.01), (x, front[1] - 0.02, front[2] - 0.02)], 0.009, "TrimJoinery:iron", sides=5)


def drum(b: Builder, x: float, y: float, z: float, paint: str = "TrimJoinery:zinc", radius: float = 0.29, height: float = 0.88):
    """A steel fuel drum with its two rolling hoops."""
    r = radius
    b.lathe((x, y, z), (0, 1, 0), [(0.0, 0.012), (r - 0.012, 0.012), (r, 0.0), (r, 0.29 * height), (r + 0.014, 0.31 * height), (r, 0.33 * height), (r, 0.64 * height), (r + 0.014, 0.66 * height), (r, 0.68 * height), (r, height), (r - 0.012, height), (r - 0.02, height - 0.018), (0.0, height - 0.018)], paint, segments=16)
    b.lathe((x + r * 0.55, y + height - 0.018, z), (0, 1, 0), [(0.035, 0.0), (0.035, 0.012), (0.0, 0.012)], "TrimJoinery:iron", segments=8)


def ladder(b: Builder, x0: float, x1: float, y: float, z: float, rng: random.Random, width: float = 0.38):
    """A ladder hung flat along a wall on two iron hooks."""
    for up in (0.0, width):
        b.tube((x0, y + up, z), (x1, y + up, z), 0.030, "TrimTimber:grey1", sides=7, radius_b=0.024)
    n = round((x1 - x0) / 0.30)
    for k in range(n):
        x = x0 + (x1 - x0) * (k + 0.5) / n
        b.tube((x, y, z), (x + rng.uniform(-0.01, 0.01), y + width, z), 0.015, "TrimTimber:grey0", sides=6, caps=False)
    for x in (x0 + 0.5, x1 - 0.5):
        b.pipe([(x, y + 0.07, 0.01), (x, y - 0.045, z - 0.02), (x, y - 0.045, z + 0.05), (x, y + 0.03, z + 0.055)], 0.010, "TrimJoinery:iron", sides=5)


def signpost(b: Builder, x: float, z: float, yaw: float, sign: str, width: float, height: float, foot: float, rng: random.Random):
    """A painted board under its own small roof on two posts that go on into the ground."""
    with b.push((x, 0, z), yaw):
        for sx in (-width / 2 - 0.09, width / 2 + 0.09):
            b.box((sx, (foot + height + 0.16 - kit.FOUNDATION) / 2, 0), (0.095, foot + height + 0.16 + kit.FOUNDATION, 0.095), kit.HEWN, bevel=0.010)
        b.picture(-width / 2, foot, width, height, 0.036, 0.040, sign, "TrimJoinery:stain", margin=0.040)
        for side in (-1, 1):
            a, c = (0.0, foot + height + 0.29), (side * 0.20, foot + height + 0.19)
            b.plate([(-width / 2 - 0.24, a[1], a[0]), (width / 2 + 0.24, a[1], a[0]), (width / 2 + 0.24, c[1], c[0]), (-width / 2 - 0.24, c[1], c[0])], (0, 1, side * 0.5), 0.024, rng.choice(kit.GREY), bevel=0.005)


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


def gate(b: Builder, x: float, y: float, width: float, height: float, rng: random.Random, reveal: float = 0.10, tones=("TrimVillage:oxblood",), frame: str = "TrimJoinery:stain", leaves: int = 2, swing=(0.0, 0.0)):
    """A boarded barn or workshop gate: ledged and braced leaves on long strap hinges, a bar and a ring, in a heavy frame.

    `swing` opens the left and the right leaf outwards by that many degrees; a gate that stands open shows its inside too.
    """
    b.approach("gate", (x + 0.15, y + 0.30, 0.45), (x + width - 0.15, y + min(height, 2.2) - 0.10, 2.40))
    d = -reveal
    for sx in (x - 0.07, x + width + 0.07):
        b.box((sx, y + height / 2 + 0.05, d + 0.10), (0.18, height + 0.10, 0.22), frame, bevel=0.012)
    b.box((x + width / 2, y + height + 0.10, d + 0.10), (width + 0.44, 0.20, 0.24), frame, bevel=0.014)
    w = width / leaves
    if not any(swing):  # behind the joints
        b.poly([(x, y, d - 0.006), (x + width, y, d - 0.006), (x + width, y + height, d - 0.006), (x, y + height, d - 0.006)], kit.DARK[2])
    for leaf in range(leaves):
        side, angle = (-1, swing[leaf]) if leaf else (1, swing[leaf])  # which way it runs from its hinge
        with b.push((x + width if leaf else x, y, d + 0.02), yaw=-side * angle):
            n = max(3, round(w / 0.19))
            for k in range(n):
                cx, half = side * (k + 0.5) * w / n, w / n / 2 - 0.003
                z = rng.uniform(-0.002, 0.002)
                kit.member(b, cx - half, 0.015, cx + half, height - 0.015, z - 0.02, z + 0.02, rng.choice(tones), 0.006, edges="lr", sides="lrbt" if angle else "")
                if angle:
                    b.poly([(cx + half, 0.015, z - 0.02), (cx - half, 0.015, z - 0.02), (cx - half, height - 0.015, z - 0.02), (cx + half, height - 0.015, z - 0.02)], rng.choice(tones))
            for up in (0.14, 0.86):
                yh = height * up
                a, c = sorted((side * 0.03, side * (w - 0.03)))
                kit.member(b, a, yh - 0.075, c, yh + 0.075, 0.018, 0.046, rng.choice(tones), 0.007)
                strap = [(side * 0.02, yh - 0.028), (side * w * 0.80, yh - 0.012), (side * (w * 0.80 + 0.05), yh), (side * w * 0.80, yh + 0.012), (side * 0.02, yh + 0.028)]
                b.plate([(px, py, 0.047) for px, py in (strap if side > 0 else strap[::-1])], (0, 0, 1), 0.007, "TrimJoinery:iron")
                b.tube((side * 0.02, yh - 0.05, 0.054), (side * 0.02, yh + 0.05, 0.054), 0.018, "TrimJoinery:iron", sides=8)
            b.beam((side * 0.10, height * 0.14 + 0.08, 0.032), (side * (w - 0.10), height * 0.86 - 0.08, 0.032), 0.14, 0.026, rng.choice(tones), bevel=0.006)
    if leaves == 2 and not any(swing):
        mid = x + width / 2
        b.box((mid, y + height * 0.50, d + 0.075), (min(0.9, width * 0.4), 0.085, 0.045), "TrimTimber:brown0", bevel=0.010)
        for sx in (mid - 0.24, mid + 0.24):
            b.box((sx, y + height * 0.50, d + 0.086), (0.045, 0.14, 0.055), "TrimJoinery:iron", bevel=0.006)


def steps(b: Builder, x: float, width: float, top: float, z: float, count: int, rng: random.Random, going: float = 0.30, rail: int = 0, film: float = 0.0):
    """Stone steps down from `top` to the ground in front of a wall's frame; each block goes on into the ground. `rail`: an iron handrail on
    that side. `film`: the share of each tread under a trodden film of snow, worn through where people walk."""
    b.approach("steps", (x - width / 2 + 0.05, top + 0.15, z + 0.30), (x + width / 2 - 0.05, top + 1.55, z + going * count + 0.90))
    for k in range(count):
        height = top * (count - k) / count
        zz = z + going * (k + 0.5)
        b.box((x, (height - 0.07 - kit.FOUNDATION) / 2, zz), (width + 0.05 * k, height - 0.07 + kit.FOUNDATION, going + 0.02), "RubbleStone", bevel=0.02)
        # The tread: two or three slabs side by side, no two joints above each other.
        wide = width + 0.06 + 0.05 * k
        cuts = [0.0, 0.56, 1.0] if k % 2 else [0.0, 0.31, 0.70, 1.0]
        for number, (a, c) in enumerate(zip(cuts, cuts[1:])):
            kit.dressed(b, (x - wide / 2 + wide * (a + c) / 2, height - 0.037, zz + 0.012), (wide * (c - a) - 0.008, 0.074, going + 0.05), rng.randrange(8) + number, bevel=0.012)
        if film:
            near, far = z + going * k + (0.034 if k else 0.01), z + going * (k + 1) + 0.032
            kit.snow_film(b, x - wide / 2 + 0.01, x + wide / 2 - 0.01, near, far, height - 0.002, x * 1.7 + 5.0 * k + width, cover=film + 0.10, lanes=((x, 0.22 * width),), step=0.062, thick=0.014)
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


def table(b: Builder, x: float, y: float, z: float, seed: int, radius: float = 0.46, cloth: str | None = "check", top: float = 0.74, fold: float = 0.10):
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
        # The hem hangs from a strip beside the top's circle; the plain cloth's cell is narrow, so there it runs to and fro.
        wide = band.cell[1] - band.cell[0]
        along = (lambda k: 70.0 + 7.5 * k) if wide > 220 else (lambda k: 4.0 + abs((k * 7.5) % 112.0 - 56.0))
        v1 = 1 - (band.y0 + 2) / SHEET
        tall = drop / (2 * radius) * 60.0 / SHEET
        low = [(radius * (1.0 + fold * math.sin(4 * math.tau * k / n + seed) + 0.02), top - drop * (1.0 - fold + fold * math.cos(4 * math.tau * k / n + seed))) for k in range(n)]
        for k in range(n):
            j = (k + 1) % n
            (ca, sa), (cb, sb) = ring[k], ring[j]
            pts = [(low[k][0] * ca, low[k][1], -low[k][0] * sa), (low[j][0] * cb, low[j][1], -low[j][0] * sb), (radius * cb, top + 0.004, -radius * sb), (radius * ca, top + 0.004, -radius * sa)]
            verts = [b.bm.verts.new(to_blender(b.world(p))) for p in pts]
            face = b.bm.faces.new(verts)
            b._paint([face], f"TrimVillage:{cloth}", True)
            ua, ub = (band.cell[0] + along(k)) / SHEET, (band.cell[0] + along(k + 1)) / SHEET
            b._set_uv(face, dict(zip(verts, ((ua, v1 - tall), (ub, v1 - tall), (ub, v1), (ua, v1)))))


def chair(b: Builder, x: float, y: float, z: float, yaw: float, rng: random.Random, paint: str = "TrimJoinery:green"):
    """An iron folding garden chair with wooden slats, as on every guest terrace of the 1950s; it looks along its +Z."""
    with b.push((x, y, z), yaw):
        for sx in (-0.19, 0.19):
            b.pipe([(sx, 0.0, 0.20), (sx, 0.45, -0.17), (sx, 0.86, -0.25)], 0.0095, "TrimJoinery:iron", sides=4, caps=False)
            b.tube((sx * 0.9, 0.0, -0.22), (sx * 0.9, 0.44, 0.17), 0.0095, "TrimJoinery:iron", sides=4, caps=False)
        for sz in (0.20, -0.22):
            b.tube((-0.19, 0.02, sz), (0.19, 0.02, sz), 0.008, "TrimJoinery:iron", sides=4, caps=False)
        for k in range(5):  # a slat shows its top, its two long edges and, from below, nothing worth a face
            z0, z1, band = -0.187 + k * 0.078, -0.123 + k * 0.078, f"{paint}{rng.randrange(2)}"
            b.poly([(-0.21, 0.464, z1), (0.21, 0.464, z1), (0.21, 0.464, z0), (-0.21, 0.464, z0)], band)
            b.poly([(-0.21, 0.446, z1), (0.21, 0.446, z1), (0.21, 0.464, z1), (-0.21, 0.464, z1)], band)
            b.poly([(0.21, 0.446, z0), (-0.21, 0.446, z0), (-0.21, 0.464, z0), (0.21, 0.464, z0)], band)
        for up in (0.66, 0.79):
            lean = -0.17 - (up - 0.45) * 0.195
            b.box((0, up, lean), (0.42, 0.075, 0.016), f"{paint}{rng.randrange(2)}")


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


def loose_boards(b: Builder, length: float, y0: float, top, rng: random.Random, openings=(), board: float = 0.21, tones=kit.GREY, gap: float = 0.014):
    """A barn's wall in a wall's frame: rough boards nailed side by side with gaps the wind goes through, dark behind. `top(x)` is its upper edge."""
    n = round(length / board)
    for k in range(n):
        a, c = length * k / n + gap * rng.uniform(0.2, 0.8), length * (k + 1) / n - gap * rng.uniform(0.2, 0.8)
        z, tone, foot = rng.uniform(0.0, 0.012), rng.choice(tones), y0 + rng.uniform(-0.05, 0.02)
        spans = [(foot, None)]
        for x0, o0, x1, o1 in openings:
            if x0 < (a + c) / 2 < x1:
                spans = [(foot, o0), (o1, None)]
        for low, high in spans:
            if high is not None and high - low < 0.06:
                continue
            ends = (top(a), top(c)) if high is None else (high, high)
            if min(ends) - low < 0.05:
                continue
            b.poly([(a, low, z), (c, low, z), (c, ends[1], z), (a, ends[0], z)], tone)
            b.poly([(a, low, z - 0.03), (a, low, z), (a, ends[0], z), (a, ends[0], z - 0.03)], tone)
            b.poly([(c, low, z), (c, low, z - 0.03), (c, ends[1], z - 0.03), (c, ends[1], z)], tone)
    peak = max((top(length * k / 40), length * k / 40) for k in range(41))[1]
    for a, c in ((0.0, peak), (peak, length)) if 0.05 < peak < length - 0.05 else ((0.0, length),):
        for xa, ya, xc, yc in solid(c - a, y0, min(top(a), top(c)), [(x0 - a, o0, x1 - a, o1) for x0, o0, x1, o1 in openings]):
            b.poly([(a + xa, ya, -0.035), (a + xc, ya, -0.035), (a + xc, yc, -0.035), (a + xa, yc, -0.035)], kit.DARK[2])
        low = min(top(a), top(c))
        if abs(top(a) - top(c)) > 0.05:
            b.poly([(a, low, -0.035), (c, low, -0.035), (c, top(c), -0.035) if top(c) > top(a) else (a, top(a), -0.035)], kit.DARK[2])


def picket_fence(b: Builder, x0: float, x1: float, z: float, rng: random.Random, height: float = 0.92, step: float = 0.135):
    """A garden fence along X at `z`: hewn posts into the ground, two rails and pointed pickets, each a little out of line."""
    posts = max(1, round((x1 - x0) / 1.9))
    for k in range(posts + 1):
        x = x0 + (x1 - x0) * k / posts
        b.box((x, (height + 0.06 - kit.FOUNDATION) / 2, z - 0.055), (0.11, height + 0.06 + kit.FOUNDATION, 0.11), kit.HEWN, bevel=0.010)
    for y in (0.24, height - 0.20):
        kit.member(b, x0, y - 0.035, x1, y + 0.035, z - 0.022, z + 0.022, "TrimTimber:grey1", 0.0, sides="tb")
        b.poly([(x1, y - 0.035, z - 0.022), (x0, y - 0.035, z - 0.022), (x0, y + 0.035, z - 0.022), (x1, y + 0.035, z - 0.022)], "TrimTimber:grey1")
    n = round((x1 - x0) / step)
    for k in range(n):
        x, lean, up = x0 + (x1 - x0) * (k + 0.5) / n, rng.uniform(-0.012, 0.012), height + rng.uniform(-0.03, 0.03)
        tone, w = rng.choice(kit.GREY), rng.uniform(0.032, 0.041)
        front = [(x - w, 0.07, z + 0.024), (x + w, 0.07, z + 0.024), (x + w + lean, up - 0.09, z + 0.024), (x + lean, up, z + 0.024), (x - w + lean, up - 0.09, z + 0.024)]
        b.plate([(px, py, pz) for px, py, pz in front], (0, 0, 1), 0.022, tone)


def cart_wheel(b: Builder, x: float, y: float, z: float, radius: float = 0.55, lean: float = 12.0):
    """An old spoked wheel leaning on the wall, iron tyre and all."""
    turn = math.radians(lean)
    with b.push_axes((x, y + radius * math.cos(turn), z + 0.03 + radius * math.sin(turn)), (1, 0, 0), (0, math.cos(turn), -math.sin(turn))):
        b.lathe((0, 0, -0.03), (0, 0, 1), [(radius - 0.075, 0.0), (radius - 0.012, 0.0), (radius - 0.012, 0.06), (radius - 0.075, 0.06), (radius - 0.075, 0.0)], "TrimTimber:grey0", segments=20)
        b.lathe((0, 0, -0.032), (0, 0, 1), [(radius - 0.012, 0.0), (radius, 0.0), (radius, 0.064), (radius - 0.012, 0.064)], "TrimVillage:rust", segments=20)
        b.lathe((0, 0, -0.09), (0, 0, 1), [(0.0, 0.0), (0.055, 0.0), (0.085, 0.05), (0.085, 0.13), (0.055, 0.18), (0.0, 0.18)], "TrimTimber:hewn", segments=10)
        for k in range(10):
            a = math.tau * k / 10
            b.beam((0.07 * math.cos(a), 0.07 * math.sin(a), 0.0), ((radius - 0.07) * math.cos(a), (radius - 0.07) * math.sin(a), 0.0), 0.034, 0.030, "TrimTimber:grey1")


# --- plain parts for scenery ----------------------------------------------------------------------
# A valley house is seen from the piste: these keep the outline, the depth and the colours of the kit's parts at a fifth of
# their triangles. A building the player walks up to uses the full parts.


def plain_foot(b: Builder, width: float, depth: float, top: float, seed: int = 1, door=None):
    """A rubble base five centimetres proud of the walls, down to the foundation, with a sloped ledge. `door` (x0, x1, y) is where it opens in
    the front for a threshold at that height; without it the foot hides the door's lower end."""
    out = 0.05
    for k, (x, z, yaw, length) in enumerate(((-width / 2, depth / 2, 0, width), (width / 2, depth / 2, 90, depth), (width / 2, -depth / 2, 180, width), (-width / 2, -depth / 2, 270, depth))):
        with kit.Wall(b, (x, 0, z), yaw, length):
            with b.push((-out, 0, out)):
                rubble_wall(b, kit.Wall(b, (0, 0, 0), 0, length + 2 * out), 0.0, top, [(door[0] + out, door[2], door[1] + out, top + 0.1)] if door and k == 0 else (), below=kit.FOUNDATION, rough=0.016, seed=seed + k, cell=0.55)
            for a, c in ((0.0, door[0]), (door[1], length)) if door and k == 0 else ((0.0, length),):
                b.poly([(a - (out if a == 0 else 0), top, out), (c + (out if c == length else 0), top, out), (c, top + 0.045, -0.01), (a, top + 0.045, -0.01)], "RubbleStone")


def plain_window(b: Builder, x: float, y: float, width: float, height: float, glass: str = "glassLace", reveal: float = 0.13, shutter: str | None = None, casing: str | None = None, snow: bool = False):
    """A window for scenery: its picture, a frame with a cross, a sill, plank shutters laid back on the wall, snow on the sill."""
    d, f, paint = -reveal, 0.052, "TrimJoinery:cream"
    x1, y1 = x + width, y + height
    kit.glazing(b, x + 0.03, y + 0.03, x1 - 0.03, y1 - 0.03, d + 0.02, glass, 2, 2)
    for a, c, e, g, sides in ((x, y, x + f, y1, "r"), (x1 - f, y, x1, y1, "l"), (x + f, y1 - f, x1 - f, y1, "b"), (x + f, y, x1 - f, y + f, "t"), (x + width / 2 - 0.028, y + f, x + width / 2 + 0.028, y1 - f, "lr")):
        kit.member(b, a, c, e, g, d, d + 0.060, paint, 0.0, sides=sides)
    kit.member(b, x + f, y + height * 0.66 - 0.016, x1 - f, y + height * 0.66 + 0.016, d, d + 0.046, paint, 0.0, sides="tb")
    if casing:
        for a, c, e, g, sides in ((x - 0.085, y - 0.02, x, y1, "l"), (x1, y - 0.02, x1 + 0.085, y1, "r"), (x - 0.12, y1, x1 + 0.12, y1 + 0.10, "lrtb")):
            kit.member(b, a, c, e, g, 0.0, 0.045, casing, 0.0, sides=sides)
    kit.member(b, x - 0.07, y - 0.05, x1 + 0.07, y, d, 0.062, paint + "Worn", 0.0, sides="lrtb")
    if shutter:
        for side, hinge in ((-1, x), (1, x1)):
            w = width / 2
            a = hinge - w - 0.02 if side < 0 else hinge + 0.02
            for k in range(3):
                kit.member(b, a + w * k / 3 + 0.003, y - 0.01, a + w * (k + 1) / 3 - 0.003, y1 + 0.01, 0.010, 0.036, f"{shutter}{k % 2}", 0.0, sides="lr" if k in (0, 2) else "")
            for v in (y + height * 0.16, y1 - height * 0.16):
                kit.member(b, a + 0.02, v - 0.035, a + w - 0.02, v + 0.035, 0.036, 0.054, f"{shutter}0", 0.0, sides="tb")
    if snow:
        b.poly([(x - 0.06, y + 0.004, 0.055), (x1 + 0.06, y + 0.004, 0.055), (x1 + 0.02, y + 0.075, 0.0), (x - 0.02, y + 0.075, 0.0)], "SnowSettled")
        b.poly([(x - 0.02, y + 0.075, 0.0), (x1 + 0.02, y + 0.075, 0.0), (x1 - 0.03, y + 0.06, d + 0.05), (x + 0.03, y + 0.06, d + 0.05)], "SnowSettled")


def surround(b: Builder, x0: float, y0: float, x1: float, y1: float, arch: bool = True, width: float = 0.16, proud: float = 0.022, material: str = "LimeRenderGrey", sill: bool = True):
    """The smooth band painted or plastered round an opening, standing `proud` of the wall; its head follows an arch."""
    r = (x1 - x0) / 2
    inner = [(x0, y0), (x0, y1 - r if arch else y1)]
    outer = [(x0 - width, y0), (x0 - width, y1 - r if arch else y1 + width)]
    if arch:
        for k in range(1, 11):
            c, s = -math.cos(math.pi * k / 10), math.sin(math.pi * k / 10)
            inner.append(((x0 + x1) / 2 + r * c, y1 - r + r * s))
            outer.append(((x0 + x1) / 2 + (r + width) * c, y1 - r + (r + width) * s))
        inner.append((x1, y0))
        outer.append((x1 + width, y0))
    else:
        inner += [(x1, y1), (x1, y0)]
        outer += [(x1 + width, y1 + width), (x1 + width, y0)]
    for (ia, oa), (ic, oc) in zip(zip(inner, outer), zip(inner[1:], outer[1:])):
        b.poly([(*ia, proud), (*ic, proud), (*oc, proud), (*oa, proud)], material)
        b.poly([(*oa, proud), (*oc, proud), (*oc, 0.0), (*oa, 0.0)], material)
        b.poly([(*ic, proud), (*ia, proud), (*ia, -0.01), (*ic, -0.01)], material)
    if sill:
        b.box(((x0 + x1) / 2, y0 - 0.06, 0.02), (x1 - x0 + 2 * width + 0.08, 0.12, 0.17), material, bevel=0.012)


def arched_window(b: Builder, x0: float, y0: float, x1: float, y1: float, reveal: float = 0.24, picture: str = "TrimVillage:leaded", bars: int = 3, frame: str = "TrimJoinery:iron", upright: bool = True, broad: float = 0.045, crop=(0.0, 0.0, 1.0, 1.0)):
    """What fills an arched opening: its picture and the bars before it. The arch's soffit hides the picture's upper corners."""
    d = -reveal + 0.012
    b.card([(x0, y0, d), (x1, y0, d), (x1, y1, d), (x0, y1, d)], picture, crop)
    r, m = (x1 - x0) / 2, (x0 + x1) / 2
    if upright:
        kit.member(b, m - broad / 2, y0, m + broad / 2, y1 - 0.004, d, d + 0.045, frame, 0.0, sides="lr")
    for k in range(1, bars + 1):
        y = y0 + (y1 - r * 0.7 - y0) * k / (bars + 0.6)
        kit.member(b, x0, y - broad / 2, x1, y + broad / 2, d, d + 0.040, frame, 0.0, sides="tb")


def louvres(b: Builder, x0: float, y0: float, x1: float, y1: float, reveal: float = 0.30, slat: float = 0.17, tone: str = "TrimTimber:grey1"):
    """The sound boards of a belfry opening: broad slats, dark between them."""
    d = -reveal + 0.012
    b.poly([(x0, y0, d), (x1, y0, d), (x1, y1, d), (x0, y1, d)], "BlackRubber")
    for k in range(int((y1 - y0) / slat)):
        y = y0 + slat * (k + 0.2)
        b.poly([(x0, y, d + 0.17), (x1, y, d + 0.17), (x1, y + 0.13, d + 0.03), (x0, y + 0.13, d + 0.03)], tone)
        b.poly([(x1, y - 0.004, d + 0.165), (x0, y - 0.004, d + 0.165), (x0, y + 0.126, d + 0.025), (x1, y + 0.126, d + 0.025)], tone)


def dial(b: Builder, x: float, y: float, radius: float, front: float = 0.09, sides: int = 28):
    """The tower clock: a painted plate in a gilded rim, on a wall's frame."""
    from kestrel_scans import SHEET, TRIMS

    band = TRIMS["TrimVillage"]["clock"]
    ring = [(math.cos(math.tau * k / sides), math.sin(math.tau * k / sides)) for k in range(sides)]
    verts = [b.bm.verts.new(to_blender(b.world((x + radius * c, y + radius * s, front)))) for c, s in ring]
    face = b.bm.faces.new(verts)
    b._paint([face], "TrimVillage:clock")
    r = (band.cell[1] - band.cell[0]) / 2 * 0.955
    u0, v0 = (band.cell[0] + band.cell[1]) / 2, (band.y0 + band.y1) / 2
    b._set_uv(face, {v: ((u0 + r * c) / SHEET, 1 - (v0 - r * s) / SHEET) for v, (c, s) in zip(verts, ring)})
    b.lathe((x, y, 0.0), (0, 0, 1), [(radius + 0.07, 0.0), (radius + 0.07, front + 0.015), (radius + 0.02, front + 0.035), (radius - 0.01, front)], "TrimJoinery:brass", segments=sides)


def shingled_face(b: Builder, foot_a, foot_b, top_a, top_b, rng: random.Random, course: float = 0.20, damp: bool = True, wide: float = 2.4):
    """Courses of shingles on one flat face of a spire, a hipped roof or a skirt: its foot from left to right as seen from outside,
    and its top edge, which may be a single point."""
    fa, fb, ta, tb = (Vector(b.world(p)) for p in (foot_a, foot_b, top_a, top_b))
    along = (fb - fa).normalized()
    normal = along.cross((ta + tb) / 2 - (fa + fb) / 2).normalized()
    reach = ((ta + tb) / 2 - (fa + fb) / 2).length
    n = max(2, round(reach / course))
    dry = kit.SHINGLE_ROWS - kit.SHINGLE_DAMP
    last = -1
    for k in range(n):  # from the foot up
        row = dry + k % kit.SHINGLE_DAMP if damp and k < 2 else rng.choice([r for r in range(dry) if r != last])
        last, shift = row, rng.random()
        t0, t1 = max(0.0, k / n - 0.006), (k + 1) / n
        low = [fa.lerp(ta, t0), fb.lerp(tb, t0)]
        high = [fa.lerp(ta, t1), fb.lerp(tb, t1)]
        ends = [low[0] + normal * 0.020, low[1] + normal * 0.020, high[1] + normal * 0.004, high[0] + normal * 0.004]
        v1, v0 = 1 - (row + 0.01) / kit.SHINGLE_ROWS, 1 - (row + 0.99) / kit.SHINGLE_ROWS
        rings = [(ends, (v0, v0, v1, v1)), ([low[0], low[1], ends[1], ends[0]], (v0 + 0.004, v0 + 0.004, v0 + 0.010, v0 + 0.010))]
        for points, vs in rings:
            keep = [i for i in range(4) if (points[i] - points[i - 1]).length > 1e-4]
            if len(keep) < 3:
                continue
            verts = [b.bm.verts.new(to_blender(points[i])) for i in keep]
            face = b.bm.faces.new(verts)
            b._paint([face], "ShingleRoof")
            b._set_uv(face, {v: ((points[i] - fa).dot(along) / wide + shift, vs[i]) for v, i in zip(verts, keep)})


def hip_boards(b: Builder, foot, top, material: str = "TrimTimber:grey1", width: float = 0.11):
    """The board that covers the joint of two shingled faces, from `foot` to `top`."""
    b.beam(foot, top, width, 0.028, material)


def snow_face(b: Builder, foot_a, foot_b, top, part: float, depth: float):
    """Settled snow on the lower `part` of a shingled face that runs up to one point: a slab with a rounded lip, thinning out above."""
    fa, fb, tip = (Vector(b.world(p)) for p in (foot_a, foot_b, top))
    rows = [(-0.02, 0.0), (-0.03, 0.7), (0.02, 1.0), (part * 0.5, 0.95), (part * 0.85, 0.55), (part, 0.12)]
    up = Vector((0.0, 1.4, 0.0))  # straight up, so two faces meet on their hip without a gap
    lines = [(fa.lerp(tip, t) + up * (depth * k + 0.030), fb.lerp(tip, t) + up * (depth * k + 0.030)) for t, k in rows]
    faces = []
    for (a, c), (d, e) in zip(lines, lines[1:]):
        faces.append(b.bm.faces.new([b.bm.verts.new(to_blender(p)) for p in (a, c, e, d)]))
    b._paint(faces, kit.SNOW, True)


# --- a finished facade ------------------------------------------------------------------------------
# For houses one stands in front of: plaster thrown on by hand, stone and joinery that fit together, traces of people.


def _zip(b: Builder, outer, inner, middle):
    """Triangles between two closed rings of (x, y, vert) round `middle`, both counter-clockwise."""
    turn = lambda p: math.atan2(p[1] - middle[1], p[0] - middle[0])  # noqa: E731
    start = min(range(len(outer)), key=lambda k: abs(turn(outer[k]) + math.pi * 0.75))
    outer = outer[start:] + outer[:start]
    first = min(range(len(inner)), key=lambda k: math.dist(inner[k][:2], outer[0][:2]))
    inner = inner[first:] + inner[:first]
    faces, i, j = [], 0, 0
    n, m = len(outer), len(inner)
    while i < n or j < m:
        a, c = outer[i % n], inner[j % m]
        an, cn = outer[(i + 1) % n], inner[(j + 1) % m]
        if j >= m or (i < n and math.dist(an[:2], c[:2]) <= math.dist(cn[:2], a[:2])):
            faces.append(b.bm.faces.new([a[2], an[2], c[2]]))
            i += 1
        else:
            faces.append(b.bm.faces.new([a[2], cn[2], c[2]]))
            j += 1
    return faces


def plaster_wall(b: Builder, wall: kit.Wall, y0: float, y1: float, openings=(), reveal: float = 0.24, splay: float = 0.10, foot: float = 0.0, material: str = "LimeRender", uneven: float = 0.019, cell: float = 0.62, soft: float = 0.085, runs: bool = True, flat=(), ledges=()):
    """A wall as a mason leaves it: a little hollow here and full there, every edge rounded by the trowel, the reveals of arched
    openings (x0, y0, x1, y1, "arch") splayed to let the light in; a sixth value sets one opening's splay. Its right-hand corner is rounded with the next
    wall's by `soft` metres and chipped a little. Under square windows the rain has run down (`runs`). Its map runs up and down again like `rendered_wall(tall=True)`.
    In the rectangles `flat` (x0, y0, x1, y1) it lies true, for what is painted or hung there. Under `ledges` (x0, x1, y) water has run down too."""
    length, roundness = wall.length, 0.034
    seed = wall.origin[0] * 0.37 + wall.origin[2] * 0.71 + wall.yaw * 0.013
    boxes = []
    for o in openings:
        m = [min(0.17, 0.92 * d) for d in (o[0], o[1] - y0, length - o[2], y1 - o[3])]
        for p in openings:  # leave room for a neighbour
            if p is not o and p[1] < o[3] + 0.2 and p[3] > o[1] - 0.2:
                m[2] = min(m[2], 0.46 * (p[0] - o[2])) if p[0] >= o[2] else m[2]
                m[0] = min(m[0], 0.46 * (o[0] - p[2])) if p[2] <= o[0] else m[0]
        if runs and len(o) < 5:
            m[1] = max(m[1], min(0.85, o[1] - foot - 0.95, 0.80 * min([o[1] - y0] + [o[1] - p[3] for p in openings if p[3] <= o[1] and p[2] > o[0] and p[0] < o[2]])))
        boxes.append((o[0] - m[0], o[1] - m[1], o[2] + m[2], o[3] + m[3]))

    def lines(low, high, fixed):
        out = sorted({round(v, 5) for v in (low, high, *fixed) if low - 1e-6 <= v <= high + 1e-6})
        fine = []
        for a, c in zip(out, out[1:]):
            n = max(1, math.ceil((c - a) / cell))
            fine += [a + (c - a) * k / n for k in range(n)]
        return [*fine, out[-1]]

    gx = lines(soft, length - soft, [v for q in boxes for v in (q[0], q[2])] + [v for q in ledges for v in q[:2]])
    gy = lines(y0, y1, [v for q in boxes for v in (q[1], q[3])] + [foot + v for v in kit.LIME_TURNS] + [v for q in ledges for v in (q[2], q[2] - 0.84)])

    def relief(x, y):
        calm = min(1.0, (x - soft) / 0.35, (length - soft - x) / 0.35)  # the corners stay where the neighbouring wall expects them
        for a, c, e, g in flat:
            calm *= kit.smooth01(math.hypot(max(a - x, 0.0, x - e), max(c - y, 0.0, y - g)) / 0.45)
        return uneven * max(0.0, calm) * (1.0 * kit.wild(x / 1.5, y / 1.5, seed) + 0.65 * kit.wild(x / 0.62, y / 0.62, seed + 1))

    def uv(x, y):
        return x / 2.0 + seed, kit.lime_v(y - foot)

    at = {}

    def vert(x, y):
        key = (round(x, 4), round(y, 4))
        if key not in at:
            at[key] = b.bm.verts.new(to_blender(b.world((x, y, relief(x, y)))))
        return at[key]

    place, faces, wet = {}, [], {}

    def note(face_list):
        faces.extend(face_list)

    for i in range(len(gx) - 1):
        for j in range(len(gy) - 1):
            mx, my = (gx[i] + gx[i + 1]) / 2, (gy[j] + gy[j + 1]) / 2
            if any(q[0] < mx < q[2] and q[1] < my < q[3] for q in boxes):
                continue
            corners = [vert(gx[i], gy[j]), vert(gx[i + 1], gy[j]), vert(gx[i + 1], gy[j + 1]), vert(gx[i], gy[j + 1])]
            note([b.bm.faces.new(corners)])
            for a, c, y in ledges:
                if a < mx < c and y - 0.84 < my < y:
                    wet[faces[-1]] = {v: (uv(x, level)[0], 0.995 - (y - level) / 3.0) for v, x, level in zip(corners, (gx[i], gx[i + 1], gx[i + 1], gx[i]), (gy[j], gy[j], gy[j + 1], gy[j + 1]))}
    for key, v in at.items():
        place[v] = uv(*key)
    for o, q in zip(openings, boxes):
        x0, ya, x1, yb = o[:4]
        arch = len(o) > 4
        r, middle = (x1 - x0) / 2, ((x0 + x1) / 2, (ya + yb) / 2)
        top = yb - r if arch else yb
        outline = [((x0 + x1) / 2, ya, 0, -1), (x1, ya, 0.7, -0.7), (x1, (ya + top) / 2, 1, 0)]
        if arch:
            outline += [(middle[0] + r * math.cos(math.pi * k / 18), top + r * math.sin(math.pi * k / 18), math.cos(math.pi * k / 18), math.sin(math.pi * k / 18)) for k in range(19)]
        else:
            outline += [(x1, yb, 0.7, 0.7), ((x0 + x1) / 2, yb, 0, 1), (x0, yb, -0.7, 0.7)]
        outline += [(x0, (ya + top) / 2, -1, 0), (x0, ya, -0.7, -0.7)]
        border = [(x, q[1]) for x in gx if q[0] - 1e-6 <= x <= q[2] + 1e-6] + [(q[2], y) for y in gy if q[1] + 1e-6 < y < q[3] - 1e-6]
        border += [(x, q[3]) for x in reversed(gx) if q[0] - 1e-6 <= x <= q[2] + 1e-6] + [(q[0], y) for y in reversed(gy) if q[1] + 1e-6 < y < q[3] - 1e-6]
        outer = [(x, y, vert(x, y)) for x, y in border]
        for x, y, v in outer:
            place[v] = uv(x, y)
        rings = []
        walk = [0.0]  # the way round the opening, for the reveal's texture
        for p, n in zip(outline, outline[1:]):
            walk.append(walk[-1] + math.dist(p[:2], n[:2]))
        spread = (o[5] if len(o) > 5 else splay) if arch else 0.0
        fine = ((0.010, -0.009),), ((-spread * 0.5, -(reveal + roundness) / 2),) if arch else ()  # only on a wall one stands in front of
        fine = fine if cell < 1.0 else ((), ())
        for out, depth in ((roundness, None), *fine[0], (0.0, -roundness), *fine[1], (-spread, -reveal)):
            ring = []
            for k, (x, y, nx, ny) in enumerate(outline):
                level = y <= ya + 1e-6 and out < 0  # the sill does not splay
                px_, py_ = x + nx * out, y + (0.0 if level else ny * out)
                z = relief(px_, py_) if depth is None else depth
                v = b.bm.verts.new(to_blender(b.world((px_, py_, z))))
                place[v] = uv(px_, py_) if out > 0 else (seed + walk[k] / 2.0, 0.40 - (depth or 0.0) / 3.0)
                ring.append((px_, py_, v))
            rings.append(ring)
        made = _zip(b, outer, rings[0], middle)
        note(made)
        if runs and not arch:  # what lies wholly under the sill takes the part of the map where water has run
            for f in made:
                ys = {v: next(p[1] for p in (*outer, *rings[0]) if p[2] is v) for v in f.verts}
                if max(ys.values()) <= ya + 0.002:
                    wet[f] = {v: (place[v][0], 0.995 - (ya - level) / 3.0) for v, level in ys.items()}
        for a, c in zip(rings, rings[1:]):
            for k in range(len(a)):
                n = (k + 1) % len(a)
                note([b.bm.faces.new([a[k][2], a[n][2], c[n][2], c[k][2]])])
    b._paint(faces, material, True)
    for f in faces:
        b._set_uv(f, wet.get(f) or {v: place[v] for v in f.verts})
    if soft <= 0.0:
        return
    # The corner to the next wall: a quarter round that wanders, with a few knocks in it at the height of carts and shoulders.
    rows = [y0 + (y1 - y0) * k / max(4, round((y1 - y0) / 0.33)) for k in range(max(4, round((y1 - y0) / 0.33)) + 1)]
    grid = []
    for y in rows:
        line = []
        for k in range(5):
            a = math.pi / 2 * k / 4
            dent = math.sin(2 * a) * (0.028 * kit.wild(y / 0.8, seed, 2.0) + 0.012 * kit.wild(y / 0.3, seed, 8.0) - 0.060 * max(0.0, kit.wild(y / 0.33, seed + 3.0, 5.0) - 0.18) * (1.0 if y - foot < 2.2 else 0.3))
            r = soft + dent
            line.append(b.bm.verts.new(to_blender(b.world((length - soft + r * math.sin(a), y, -soft + r * math.cos(a))))))
        grid.append(line)
    turned = []
    for j in range(len(rows) - 1):
        for k in range(4):
            f = b.bm.faces.new([grid[j][k], grid[j][k + 1], grid[j + 1][k + 1], grid[j + 1][k]])
            turned.append((f, j, k))
    b._paint([f for f, _, _ in turned], material, True)
    for f, j, k in turned:
        us = [(length + 0.02 * q) / 2.0 + seed for q in (k, k + 1, k + 1, k)]
        b._set_uv(f, {v: (u, kit.lime_v(rows[r] - foot)) for v, u, r in zip(f.verts, us, (j, j, j + 1, j + 1))})


def _block(b: Builder, outline, back: float, front: float, cut: float, bevel: float = 0.012, turn: float = 0.0):
    """One dressed stone of any flat `outline` (x, y) from z = back to front, with one stone's grain all over."""
    made = b.plate([(x, y, back) for x, y in outline], (0, 0, 1), front - back, kit.ROCK, bevel=bevel)
    cx, cy = sum(p[0] for p in outline) / len(outline), sum(p[1] for p in outline) / len(outline)
    inverse = b._stack[-1][0].transposed()
    origin = b._stack[-1][1]
    flip = (1 if round(cx * 977) % 2 else -1, 1 if round(cy * 733) % 2 else -1)  # turned as the mason needed it, so no two show the same face
    for f in made or ():
        local = {v: inverse @ (from_blender(v.co) - origin) for v in f.verts}
        p = list(local.values())
        n = (p[1] - p[0]).cross(p[2] - p[0])
        axis = max(range(3), key=lambda k: abs(n[k]))
        i, j = ((2, 1), (0, 2), (0, 1))[axis]
        spin = (math.cos(turn), math.sin(turn)) if axis == 2 else (1.0, 0.0)
        flat = {v: (q[i] - cx * (i == 0), q[j] - cy * (j == 1)) for v, q in local.items()}
        kit.rock_uv(b, f, {v: ((p_ * spin[0] + q_ * spin[1]) * flip[0], (q_ * spin[0] - p_ * spin[1]) * flip[1]) for v, (p_, q_) in flat.items()}, cut)


def lime_face(b: Builder, left, right, y0: float, y1: float, foot: float, material: str = "LimeRenderGrey", along: float = 0.0, step: float = 9.0):
    """An upright plastered face from `left` to `right` ((x, z), as seen from outside), its map running up the wall as `plaster_wall`'s does,
    so that neither a splashed foot nor a run-off shows half way up. `step`: the longest piece, where it has to follow a wall that settles."""
    marks = sorted({y0, y1, *(foot + v for v in kit.LIME_TURNS if y0 < foot + v < y1)})
    ys = [a + (c - a) * k / math.ceil((c - a) / step) for a, c in zip(marks, marks[1:]) for k in range(math.ceil((c - a) / step))] + [y1]
    width = math.dist(left, right)
    for a, c in zip(ys, ys[1:]):
        face = b.poly([(left[0], a, left[1]), (right[0], a, right[1]), (right[0], c, right[1]), (left[0], c, left[1])], material)
        b._set_uv(face, {v: (along + s / 2.0, kit.lime_v(y - foot)) for v, (s, y) in zip([loop.vert for loop in face.loops], ((0.0, a), (width, a), (width, c), (0.0, c)))})


def corner_bands(b: Builder, corners, spans, foot: float, wide: float = 0.42, proud: float = 0.020, material: str = "LimeRenderGrey"):
    """The smooth bands of lime a mason draws up the corners of a church tower. `corners` are (x, z, inwards along x, inwards along z) in
    the building's frame, `spans` heights (low, high). The wall behind has to lie true there (`plaster_wall(flat=)`)."""
    for number, (x, z, ix, iz) in enumerate(corners):
        ox, oz = x - ix * proud, z - iz * proud
        for low, high in spans:
            along_x, along_z = [(ox, oz), (x + ix * wide, oz)], [(ox, oz), (ox, z + iz * wide)]
            back_x, back_z = [(x + ix * wide, oz), (x + ix * wide, z + iz * 0.02)], [(ox, z + iz * wide), (x + ix * 0.02, z + iz * wide)]
            for (a, c), out in ((along_x, (0, -iz)), (along_z, (-ix, 0)), (back_x, (ix, 0)), (back_z, (0, iz))):
                # Seen from outside, left to right runs along (out.z, -out.x).
                if (c[0] - a[0]) * out[1] - (c[1] - a[1]) * out[0] < 0:
                    a, c = c, a
                lime_face(b, a, c, low, high, foot, material, along=number * 0.37 + out[0] * 0.2, step=0.70)


def stone_arch(b: Builder, x0: float, y0: float, x1: float, y1: float, wide: float = 0.32, proud: float = 0.030, back: float = -0.24, stones: int = 11):
    """A portal of dressed stone that fits: jambs in courses, wedge-shaped voussoirs with joints as thin as a knife, a keystone, and a
    round moulding along the inner edge."""
    r, m, spring, rng = (x1 - x0) / 2, (x0 + x1) / 2, y1 - (x1 - x0) / 2, random.Random(round((x0 + y1) * 100))
    gap = 0.0042
    cut = lambda: rng.uniform(0.13, 0.42)  # of one colour, and clear of the hole in the strip that one would find again on every stone  # noqa: E731
    # The lime mortar they lie in, wiped nearly flush.
    for k in range(stones * 2):
        a, c = math.pi * k / (stones * 2), math.pi * (k + 1) / (stones * 2)
        b.poly([(m + q * math.cos(t), spring + q * math.sin(t), proud - 0.011) for q, t in ((r + 0.004, a), (r + wide - 0.012, a), (r + wide - 0.012, c), (r + 0.004, c))], "LimeRender")
    for side in (-1, 1):
        y, k = y0, 0
        while y < spring - 0.02:
            h = min(spring - y, rng.uniform(0.34, 0.50))
            h = spring - y if spring - y - h < 0.22 else h
            reach = wide + (0.10 if k % 2 else 0.0)
            a, c = sorted((m + side * r, m + side * (r + reach)))
            b.poly([(a + 0.003, y, proud - 0.011), (c - 0.012, y, proud - 0.011), (c - 0.012, y + h, proud - 0.011), (a + 0.003, y + h, proud - 0.011)], "LimeRender")
            _block(b, [(a, y + gap), (c, y + gap), (c, y + h - gap), (a, y + h - gap)], back, proud + rng.uniform(-0.006, 0.006), cut())
            y, k = y + h, k + 1
    for k in range(stones):
        key = k == stones // 2
        a0, a1 = math.pi * k / stones + gap / r, math.pi * (k + 1) / stones - gap / r
        far = r + wide + (0.09 if key else rng.uniform(-0.01, 0.02))
        outline = [(m + q * math.cos(t), spring + q * math.sin(t)) for q, t in ((r, a0), (far, a0), (far, (a0 + a1) / 2), (far, a1), (r, a1), (r, (a0 + a1) / 2))]
        _block(b, outline, back, proud + (0.028 if key else rng.uniform(-0.006, 0.006)), cut(), turn=(a0 + a1) / 2 - math.pi / 2)
    for k in range(stones * 2):  # the same mortar in the reveal
        a, c = math.pi * k / (stones * 2), math.pi * (k + 1) / (stones * 2)
        q = r + 0.006
        b.poly([(m + q * math.cos(a), spring + q * math.sin(a), back), (m + q * math.cos(c), spring + q * math.sin(c), back), (m + q * math.cos(c), spring + q * math.sin(c), proud - 0.02), (m + q * math.cos(a), spring + q * math.sin(a), proud - 0.02)], "LimeRender")
    for side in (-1, 1):
        q = m + side * (r + 0.006)
        b.poly([(q, y0, back), (q, spring, back), (q, spring, proud - 0.02), (q, y0, proud - 0.02)][:: side], "LimeRender")
    path = [(m + r - 0.006, y0, proud - 0.012), (m + r - 0.006, spring, proud - 0.012)] + [(m + (r - 0.006) * math.cos(math.pi * k / 16), spring + (r - 0.006) * math.sin(math.pi * k / 16), proud - 0.012) for k in range(1, 16)]
    path += [(m - r + 0.006, spring, proud - 0.012), (m - r + 0.006, y0, proud - 0.012)]
    b.pipe(path, 0.015, "TrimJoinery:rock", sides=8, caps=False)


def nailed_door(b: Builder, x: float, y: float, width: float, height: float, rng: random.Random, reveal: float = 0.20, tone: str = "TrimTimber:brown0", dark: str = "TrimTimber:hewn"):
    """An inn's front door: two leaves, each a frame round two fields of boards laid as nested diamonds, studded with hand-made nails, with
    a wrought handle on a long plate and a ring to knock with."""
    from kestrel_scans import SHEET, SHEET_METRES, TRIMS

    b.approach("door", (x + 0.15, y + 0.25, 0.45), (x + width - 0.15, y + 1.90, 2.20))
    d = -reveal
    b.poly([(x, y, d - 0.03), (x + width, y, d - 0.03), (x + width, y + height, d - 0.03), (x, y + height, d - 0.03)], kit.DARK[2])

    def board(points, along, band, z):
        """One flat board with a worn edge, its grain running `along` (x, y)."""
        inner = _shrink(points, 0.0045)
        strip = TRIMS["TrimTimber"][band.split(":")[1]]
        v0, v1 = 1 - (strip.y1 - 4) / SHEET, 1 - (strip.y0 + 4) / SHEET
        across = (-along[1], along[0])
        low = min(px_ * across[0] + py_ * across[1] for px_, py_ in points)
        high = max(px_ * across[0] + py_ * across[1] for px_, py_ in points)
        start, k0 = rng.random(), min(1.0, (high - low) * SHEET / SHEET_METRES / (strip.y1 - strip.y0))
        slide = rng.uniform(0, 1 - k0)
        flat = lambda p: (start + (p[0] * along[0] + p[1] * along[1]) / SHEET_METRES, v0 + (v1 - v0) * (slide + k0 * (p[0] * across[0] + p[1] * across[1] - low) / max(1e-6, high - low)))  # noqa: E731
        n = len(points)
        for ring, zs in [([inner[i] for i in range(n)], [z] * n)] + [([points[i], points[(i + 1) % n], inner[(i + 1) % n], inner[i]], [z - 0.005, z - 0.005, z, z]) for i in range(n)]:
            verts = [b.bm.verts.new(to_blender(b.world((p[0], p[1], q)))) for p, q in zip(ring, zs)]
            face = b.bm.faces.new(verts)
            b._paint([face], band)
            b._set_uv(face, {v: flat(p) for v, p in zip(verts, ring)})

    leaf = width / 2
    for side in (0, 1):
        x0, x1 = x + leaf * side + 0.004, x + leaf * (side + 1) - 0.004
        f, mid = 0.105, y + height * 0.50
        for a, c, e, g, z in ((x0, y + 0.01, x0 + f, y + height, d + 0.030), (x1 - f, y + 0.01, x1, y + height, d + 0.030), (x0 + f, y + height - f, x1 - f, y + height, d + 0.028), (x0 + f, y + 0.01, x1 - f, y + 0.19, d + 0.028), (x0 + f, mid - f / 2, x1 - f, mid + f / 2, d + 0.028)):
            kit.member(b, a, c, e, g, d - 0.02, z, dark, 0.007)
        for low, high in ((y + 0.19, mid - f / 2), (mid + f / 2, y + height - f)):
            cx, cy, ha, hc = (x0 + x1) / 2, (low + high) / 2, (x1 - x0) / 2 - f, (high - low) / 2
            for sx in (-1, 1):
                for sy in (-1, 1):
                    long = math.hypot(ha, hc)
                    along = (ha / long, -hc / long * sx * sy)
                    for k in range(6):
                        a, c = k / 3 + 0.006, (k + 1) / 3 - 0.006
                        corners = [(a, 0), (c, 0), (0, c), (0, a)] if k < 3 else [(1, a - 1), (1, c - 1), (c - 1, 1), (a - 1, 1)]
                        points = [(cx + sx * ha * u, cy + sy * hc * v) for u, v in corners]
                        points = [p for i, p in enumerate(points) if math.dist(p, points[i - 1]) > 0.006]
                        if len(points) < 3:
                            continue
                        board(points if sx * sy > 0 else points[::-1], along, tone, d + 0.012 + rng.uniform(-0.0015, 0.0015))
            for u, v in ((0, 0), *((sx * k / 3, 0) for k in (1, 2) for sx in (-1, 1)), *((0, sy * k / 3) for k in (1, 2) for sy in (-1, 1)), *((sx * 0.94, sy * 0.94) for sx in (-1, 1) for sy in (-1, 1))):
                b.lathe((cx + ha * u, cy + hc * v, d + 0.009), (0, 0, 1), [(0.0135, 0.0), (0.0, 0.0095)], "TrimJoinery:iron", segments=6)
    m = x + leaf
    b.box((m, y + height / 2, d + 0.036), (0.055, height - 0.02, 0.022), dark, bevel=0.007)  # the strip that covers where they meet
    hx, hy = m + 0.085, y + 0.98
    b.plate([(hx - 0.022, hy - 0.16, d + 0.030), (hx, hy - 0.19, d + 0.030), (hx + 0.022, hy - 0.16, d + 0.030), (hx + 0.022, hy + 0.12, d + 0.030), (hx, hy + 0.155, d + 0.030), (hx - 0.022, hy + 0.12, d + 0.030)], (0, 0, 1), 0.005, "TrimJoinery:iron", bevel=0.0015)
    b.pipe([(hx, hy + 0.04, d + 0.03), (hx, hy + 0.04, d + 0.085), (hx + 0.05, hy + 0.045, d + 0.092), (hx + 0.115, hy + 0.025, d + 0.088)], 0.0085, "TrimJoinery:brass", sides=8, bend=0.018, steps=3)
    kx, ky = m - 0.30, y + height * 0.62
    b.lathe((kx, ky, d + 0.02), (0, 0, 1), [(0.030, 0.0), (0.026, 0.010), (0.010, 0.014), (0.010, 0.030), (0.0, 0.032)], "TrimJoinery:iron", segments=10)
    b.torus((kx, ky - 0.055, d + 0.036), (0, 0.25, 1), 0.055, 0.0075, "TrimJoinery:iron", segments=18, sides=6)


def _shrink(points, by: float):
    """A convex outline (counter-clockwise) drawn in by `by` metres."""
    out, n = [], len(points)
    for i in range(n):
        (ax, ay), (px_, py_), (cx, cy) = points[i - 1], points[i], points[(i + 1) % n]
        e, f = (px_ - ax, py_ - ay), (cx - px_, cy - py_)
        le, lf = math.hypot(*e) or 1.0, math.hypot(*f) or 1.0
        n1, n2 = (-e[1] / le, e[0] / le), (-f[1] / lf, f[0] / lf)
        k = by / max(0.35, 1 + n1[0] * n2[0] + n1[1] * n2[1])
        out.append((px_ + (n1[0] + n2[0]) * k, py_ + (n1[1] + n2[1]) * k))
    return out


def trodden(b: Builder, x0: float, x1: float, z0: float, z1: float, seed: float, walks, y: float = 0.0, step: float = 0.090):
    """Snow in front of a door that people cross all day, from the threshold at z0 outwards: pressed down, boot prints along `walks`
    ((x, z), (x, z)), its outline a half oval that runs out into the ground."""
    rng = random.Random(round(seed * 1000))
    prints = []
    for (ax, az), (cx, cz) in walks:
        long = math.hypot(cx - ax, cz - az)
        ux, uz = (cx - ax) / long, (cz - az) / long
        for _ in range(2):
            shift, at, foot = rng.uniform(-0.22, 0.22), rng.uniform(0, 0.4), 1
            while at < long:
                prints.append((ax + ux * at - uz * (shift + 0.10 * foot), az + uz * at + ux * (shift + 0.10 * foot), ux + rng.uniform(-0.15, 0.15), uz, rng.uniform(0.65, 1.0)))
                at, foot = at + rng.uniform(0.50, 0.68), -foot
    nx, nz = round((x1 - x0) / step), round((z1 - z0) / step)
    middle, half = (x0 + x1) / 2, (x1 - x0) / 2

    def point(u: float, v: float):
        x, z = x0 + (x1 - x0) * u, z0 + (z1 - z0) * v
        q = math.hypot((x - middle) / half, (z - z0) / (z1 - z0))
        edge = kit.smooth01((1.0 - q + 0.16 * kit.wild(x / 0.45, z / 0.45, seed)) / 0.42)
        up = 0.052 + 0.024 * kit.wild(x / 0.8, z / 0.8, seed + 1) + 0.012 * kit.wild(x / 0.17, z / 0.17, seed + 2)
        for px_, pz_, ux, uz, deep in prints:
            along, off = (x - px_) * ux + (z - pz_) * uz, (z - pz_) * ux - (x - px_) * uz
            r = math.hypot(along / 0.150, off / 0.058)
            if r < 2.6:
                up += deep * (0.016 * math.exp(-(((r - 1.5) / 0.40) ** 2)) - 0.046 * max(0.0, 1 - r**4 / 2.0))
        # Where the ground falls away from the house, the rim has to go down with it: it dives, and its last row closes it like a drift.
        if edge < 0.3 and (min(u, v) < 1e-6 or max(u, v) > 1 - 1e-6):
            return (x, y - 1.6, z)
        return (x, y + max(up, 0.004) * edge - 0.030 * (1 - edge) - 0.42 * (1 - edge) ** 7 - 1.3 * max(0.0, q - 0.95), z)

    b.sheet(point, nx, nz, "SnowPacked", facing=(0, 1, 0))


def garland_strip(b: Builder, x0: float, x1: float, y: float, height: float, z: float):
    """The painted garland (TrimWindow:garland) along a wall's frame from x0 to x1, `y` its lower edge, at its own proportions."""
    u0, v0, u1, v1 = b._band_rect("TrimWindow:garland")
    long = height * (u1 - u0) / (v1 - v0)
    start, n = 0.37 * x0, max(1, round((x1 - x0) / 0.6))  # in pieces, so it settles with the wall it is painted on
    for k in range(n):
        a, c = x0 + (x1 - x0) * k / n, x0 + (x1 - x0) * (k + 1) / n
        verts = [b.bm.verts.new(to_blender(b.world(p))) for p in ((a, y, z), (c, y, z), (c, y + height, z), (a, y + height, z))]
        face = b.bm.faces.new(verts)
        b._paint([face], "TrimWindow:garland")
        ua, uc = start + (a - x0) / long, start + (c - x0) / long
        b._set_uv(face, dict(zip(verts, ((ua, v0), (uc, v0), (uc, v1), (ua, v1)))))


def scallops(b: Builder, x0: float, x1: float, top: float, z: float, paint: str, drop: float = 0.115, pitch: float = 0.115):
    """A carved apron: a board whose lower edge is cut into round lobes with a pierced hole over each."""
    n = max(2, round((x1 - x0) / pitch))
    w = (x1 - x0) / n
    outline = [(x1, top), (x0, top)]
    for k in range(n):
        for a in range(4):
            t = math.pi * (1 - a / 3)
            outline.append((x0 + w * (k + 0.5) + 0.46 * w * math.cos(t), top - drop + 0.40 * w - 0.40 * w * math.sin(t)))
    b.plate([(px, py, z) for px, py in outline], (0, 0, 1), 0.020, paint)
    for k in range(n):
        b.lathe((x0 + w * (k + 0.5), top - drop * 0.42, z + 0.0202), (0, 0, 1), [(0.011, 0.0), (0.0, 0.0006)], "BlackRubber", segments=7)


def scroll(b: Builder, start, turn: float, size: float, way: int, radius: float, material: str = "TrimJoinery:iron", coils: float = 1.6, plane="zy", fine: int = 18):
    """A wrought scroll: a rod that leaves `start` in the direction `turn` (degrees) and rolls itself up, thinner towards its eye."""
    points, n = [], round(coils * fine)
    x, y, a = 0.0, 0.0, math.radians(turn)
    for k in range(n + 1):
        points.append((start[0], start[1] + y, start[2] + x) if plane == "zy" else (start[0] + x, start[1] + y, start[2]))
        bend = 1.0 + 3.4 * (k / n) ** 1.3  # it tightens as it goes
        long = size * 0.42 * 14 / fine / bend
        a += way * math.tau * coils / n
        x, y = x + long * math.cos(a), y + long * math.sin(a)
    for k, (p, q) in enumerate(zip(points, points[1:])):
        r0, r1 = (radius * (1 - 0.45 * i / n) for i in (k, k + 1))
        b.tube(p, q, r0, material, sides=5 if fine > 14 else 3, radius_b=r1, caps=k == n - 1)
    b.lathe(points[-1], (1, 0, 0) if plane == "zy" else (0, 0, 1), [(0.0, -radius), (radius * 1.5, -radius * 0.5), (radius * 1.5, radius * 0.5), (0.0, radius)], material, segments=8)


def stucco_frame(b: Builder, x0: float, y0: float, x1: float, y1: float, wide: float = 0.075, material: str = "LimeRender", lift: float = 0.030):
    """A moulded plaster frame round something painted on a wall, `lift` metres before it: a fillet, a hollow and a round, mitred at its
    corners and carried to the wall behind."""
    profile = [(h, lift + d) for h, d in ((0.0, 0.0), (0.0, 0.018), (0.22, 0.022), (0.40, 0.012), (0.62, 0.030), (0.82, 0.034), (1.0, 0.020))] + [(1.0, -0.03)]  # (share of the width, height)
    ring = lambda q: [(x0 - wide * q, y0 - wide * q), (x1 + wide * q, y0 - wide * q), (x1 + wide * q, y1 + wide * q), (x0 - wide * q, y1 + wide * q)]  # noqa: E731
    for (qa, za), (qc, zc) in zip(profile, profile[1:]):
        inner, outer = ring(qa), ring(qc)
        for k in range(4):
            m = (k + 1) % 4
            n = max(1, round(math.dist(outer[k], outer[m]) / 0.7))
            for i in range(n):
                part = lambda p, q, t: (p[0] + (q[0] - p[0]) * t, p[1] + (q[1] - p[1]) * t)  # noqa: E731
                b.poly([(*part(outer[k], outer[m], i / n), zc), (*part(outer[k], outer[m], (i + 1) / n), zc), (*part(inner[k], inner[m], (i + 1) / n), za), (*part(inner[k], inner[m], i / n), za)], material)


def tread(b: Builder, x0: float, x1: float, z0: float, z1: float, top: float, height: float, seed: float, worn: float = 0.014, material: str = "Granite"):
    """A stone step or threshold: its edge rounded by boots, a hollow where they all tread."""
    nx, nz = max(4, round((x1 - x0) / 0.27)), 5
    middle, half = (x0 + x1) / 2, (x1 - x0) / 2

    def point(u: float, v: float):
        x, t = x0 + (x1 - x0) * u, v * (nz + 2)
        z = z0 + (z1 - z0) * min(1.0, t / nz)
        hollow = worn * math.exp(-(((x - middle) / (0.55 * half)) ** 2)) * (0.35 + 0.65 * min(1.0, t / nz))
        y = top - hollow + 0.005 * kit.wild(x / 0.5, z / 0.4, seed)
        if t > nz:  # over the edge and down the front
            z += 0.008 if t < nz + 1.5 else 0.0
            y -= 0.024 + 0.010 * kit.wild(x / 0.12, seed, 3.0) if t < nz + 1.5 else height
        elif t > nz - 0.5:
            z -= 0.018
        return (x, y, z)

    b.sheet(point, nx, nz + 2, material, facing=(0, 1, 0.3))
    for x, way in ((x0, 1), (x1, -1)):
        b.poly([(x, top - height, z0), (x, top - height, z1), (x, top - 0.02, z1), (x, top - 0.004, z1 - 0.02), (x, top - 0.004, z0)][::way], material)


def windrow(b: Builder, x0: float, x1: float, z0: float, z1: float, height: float, seed: float, inner: float = 0.0, ends=(True, True)):
    """What the shovel threw to the side: a broken bank from (x0, z0) to (x1, z1), steep and cut where the shovel stood (towards the
    house, at level `inner`), rough on its crest, running out into the field; `ends` says which of its ends taper."""
    n = max(8, round((x1 - x0) / 0.125))
    rows = [(0.00, 0.0), (0.02, 0.30), (0.09, 0.60), (0.17, 0.84), (0.25, 0.97), (0.33, 1.0), (0.42, 0.93), (0.52, 0.72), (0.63, 0.45), (0.75, 0.22), (0.87, 0.07), (1.0, -0.02), (1.10, -0.16)]

    def point(u: float, v: float):
        x = x0 + (x1 - x0) * u
        share, up = rows[round(v * (len(rows) - 1))]
        end = min((u if ends[0] else 1.0), (1 - u if ends[1] else 1.0)) * (x1 - x0)
        shovel = x / 0.40  # load beside load, run together
        load = kit.wild(shovel, 9.0, seed + 6)
        run = 0.45 + 0.35 * kit.wild(share * 1.4, x0, seed + 7)
        tall = height * math.sin(math.pi / 2 * min(1.0, max(0.0, end - 0.02) / (run + 0.35))) * (0.80 + 0.55 * kit.wild(x / 2.1, 0.0, seed) + 0.38 * load + 0.12 * kit.wild(x / 0.36, share * 2, seed + 1))
        wander = 0.20 * kit.wild(x / 1.3, 5.0, seed + 2) + 0.12 * kit.wild(shovel * 0.8, 4.0, seed + 3)
        z = z0 + (z1 - z0) * share + wander * (1.0 if share < 0.5 else 1 - share)
        lump = 1 + 0.26 * kit.wild(x / 0.30, share * 3.2, seed + 4)
        base = inner if share < 0.05 else 0.0
        if share < 0.05 or up <= 0:
            return (x, max(base, tall * up * lump) if up > 0 else base + (up * 0.4 if share > 0.5 else -0.03), z)
        rise = tall * up * lump
        return (x, rise - 0.045 * (1 - kit.smooth01(rise / 0.07 + 0.25 * kit.wild(x / 0.2, share * 4, seed + 8))), z)  # its outline is where it leaves the ground, never the edge of the sheet

    b.sheet(point, n, len(rows) - 1, kit.SNOW, facing=(0, 1, 0))
    rng = random.Random(round(seed * 997))
    clods(b, [(rng.uniform(x0 + 0.3, x1 - 0.3), rng.choice((z0 - rng.uniform(0.0, 0.10), z0 + (z1 - z0) * rng.uniform(0.35, 1.05)))) for _ in range(round((x1 - x0) * 1.0))], rng, 0.0, height)


def clods(b: Builder, places, rng: random.Random, y: float = 0.0, height: float = 0.0):
    """Lumps of pressed snow the shovel broke: angular, half sunk where they fell, with a few crumbs beside each."""
    for x, z in places:
        size = 0.07 + 0.10 * rng.random() ** 2.0
        lumps = [(x, z, size, 2)] + [(x + rng.uniform(-1.6, 1.6) * size, z + rng.uniform(-1.6, 1.6) * size, size * rng.uniform(0.22, 0.45), 1) for _ in range(rng.randrange(1, 4))]
        for cx, cz, r, steps in lumps:
            made = bmesh.ops.create_icosphere(b.bm, subdivisions=steps, radius=1.0)["verts"]
            cuts = [(Vector((rng.gauss(0, 1), rng.gauss(0.4, 0.8), rng.gauss(0, 1))).normalized(), rng.uniform(0.45, 0.85)) for _ in range(5)]  # where it broke
            wide, tall = rng.uniform(0.75, 1.25), rng.uniform(0.55, 0.95)
            for v in made:
                n = Vector((v.co.x, v.co.z, -v.co.y)).normalized()
                for out, far in cuts:
                    n -= out * max(0.0, n.dot(out) - far)
                n *= 1 + 0.22 * kit.wild(n.x * 1.7 + cx * 9, n.z * 1.7 + n.y, cz * 5)
                v.co = to_blender(b.world((cx + n.x * r * wide, y + r * (0.18 + n.y * tall), cz + n.z * r)))
            b._paint(list(dict.fromkeys(f for v in made for f in v.link_faces)), kit.SNOW, steps == 1)


def strap(b: Builder, x: float, y: float, z: float, long: float, side: int):
    """A wrought strap hinge on a door leaf: from its pintle at x along `side`, tapering, split into two curls."""
    outline = [(0.0, -0.020), (long * 0.72, -0.011), (long * 0.80, -0.030), (long * 0.92, -0.034), (long * 0.86, -0.018), (long, 0.0), (long * 0.86, 0.018), (long * 0.92, 0.034), (long * 0.80, 0.030), (long * 0.72, 0.011), (0.0, 0.020)]
    b.plate([(x + side * px, y + py, z) for px, py in outline][::side], (0, 0, 1), 0.006, "TrimJoinery:iron", bevel=0.0012)
    b.tube((x, y - 0.045, z + 0.004), (x, y + 0.045, z + 0.004), 0.013, "TrimJoinery:iron", sides=8)
    for t in (0.10, 0.36, 0.62):
        b.lathe((x + side * long * t, y, z + 0.006), (0, 0, 1), [(0.009, 0.0), (0.007, 0.004), (0.0, 0.0065)], "TrimJoinery:iron", segments=7)


def broom(b: Builder, foot, head, rng: random.Random):
    """A besom leaning on the wall: a stick, and birch twigs tied twice."""
    fx, fy, fz = foot
    axis = Vector(head) - Vector(foot)
    tie = Vector(foot) + axis * 0.30
    b.tube(tuple(Vector(foot) + axis * 0.18), head, 0.013, "TrimTimber:grey0", sides=7, radius_b=0.011)
    for k in range(26):
        a, r = rng.uniform(0, math.tau), 0.085 * math.sqrt(rng.random())
        end = (fx + r * math.cos(a) * 1.5, fy + rng.uniform(0.0, 0.05), fz + r * math.sin(a) * 0.8)
        top = tie + Vector((0.022 * math.cos(a), 0, 0.022 * math.sin(a)))
        b.tube(end, tuple(top), 0.0035, rng.choice(("TrimTimber:brown0", "TrimTimber:hewn")), sides=4, radius_b=0.005, caps=False)
    for t in (0.22, 0.27):
        c = Vector(foot) + axis * t
        b.torus(tuple(c), tuple(axis.normalized()), 0.028, 0.005, "TrimTimber:grey1", segments=10, sides=5)


def arc_board(b: Builder, m: float, spring: float, r0: float, r1: float, z: float, back: float, band: str, start: float = 0.0, end: float = math.pi, n: int = 18, inner: bool = True):
    """A curved frame sawn from one plank: between radii `r0` and `r1` round (m, spring), its grain and its paint running through."""
    _, v0, _, v1 = b._band_rect(band)
    slide = kit.wild(m, spring, r1)

    def piece(points, uvs):
        verts = [b.bm.verts.new(to_blender(b.world(p))) for p in points]
        face = b.bm.faces.new(verts)
        b._paint([face], band, True)
        b._set_uv(face, dict(zip(verts, uvs)))

    c = min(0.006, (r1 - r0) * 0.15)
    for k in range(n):
        a, e = start + (end - start) * k / n, start + (end - start) * (k + 1) / n
        ua, ue = slide + a * r1 / 2.0, slide + e * r1 / 2.0
        at = lambda q, t, d: (m + q * math.cos(t), spring + q * math.sin(t), d)  # noqa: E731
        share = lambda q: v0 + (v1 - v0) * (0.06 + 0.88 * (q - r0) / (r1 - r0))  # noqa: E731
        piece([at(r1, a, z), at(r1, e, z), at(r0 + c, e, z), at(r0 + c, a, z)], [(ua, share(r1)), (ue, share(r1)), (ue, share(r0 + c)), (ua, share(r0 + c))])
        piece([at(r0 + c, a, z), at(r0 + c, e, z), at(r0, e, z - c), at(r0, a, z - c)], [(ua, share(r0 + c)), (ue, share(r0 + c)), (ue, share(r0)), (ua, share(r0))])
        if inner:
            piece([at(r0, a, z - c), at(r0, e, z - c), at(r0, e, back), at(r0, a, back)], [(ua, share(r0)), (ue, share(r0)), (ue, share(r1)), (ua, share(r1))])


def snow_slope(b: Builder, rows, depth: float, seed: float, hold: float = 0.30):
    """Snow on a small hood or a skirt of shingles: `rows` are its edges from the foot up ((left, right) pairs), and it thins out upwards. It has slid off
    here and there; with `hold` of 1 it all lies."""
    up = Vector((0.0, 1.0, 0.0))
    points = [[Vector(b.world(p)) for p in row] for row in rows]
    n = 7

    def point(u: float, v: float):
        t = v * 6
        level = (-0.05, -0.06, 0.0, 0.16, 0.40, 0.68, 0.90)[round(t)] * (len(points) - 1)
        share = (0.0, 0.40, 0.92, 1.0, 0.85, 0.50, 0.06)[round(t)]
        k = min(len(points) - 2, max(0, int(level)))
        f = level - k
        left, right = points[k][0].lerp(points[k + 1][0], f), points[k][1].lerp(points[k + 1][1], f)
        p = left.lerp(right, u)
        rough = 1 + 0.45 * kit.wild(p.x / 0.35 + p.z / 0.3, p.y / 0.3, seed)
        gone = kit.smooth01((hold - kit.wild((p.x + p.z) / 0.8, 2.0, seed + 1)) / 0.2)  # here and there it has slid off
        return tuple(b_local(p + up * (depth * share * rough * gone + 0.020 - 0.05 * (1 - gone))))

    inverse, origin = b._stack[-1][0].transposed(), b._stack[-1][1]
    b_local = lambda p: inverse @ (p - origin)  # noqa: E731
    b.sheet(point, n, 6, kit.SNOW, facing=(0, 1, 0.2))


def milk_can(b: Builder, x: float, y: float, z: float, size: float = 1.0, snow: float = 0.0):
    """A tinned milk can waiting for the dairy cart: shouldered body, neck, lid with its grip, two handles."""
    body = [(0.0, 0.0), (0.150, 0.0), (0.158, 0.012), (0.158, 0.34), (0.150, 0.375), (0.095, 0.455), (0.090, 0.50), (0.106, 0.512), (0.106, 0.53), (0.090, 0.548), (0.030, 0.560), (0.0, 0.560)]
    b.lathe((x, y, z), (0, 1, 0), [(r * size, h * size) for r, h in body], "TrimJoinery:zinc", segments=16)
    for h in (0.05, 0.30):
        b.torus((x, y + h * size, z), (0, 1, 0), 0.160 * size, 0.006 * size, "TrimJoinery:zinc", segments=16, sides=5)
    for side in (-1, 1):
        b.pipe([(x + side * 0.112 * size, y + 0.425 * size, z), (x + side * 0.19 * size, y + 0.44 * size, z), (x + side * 0.165 * size, y + 0.325 * size, z)], 0.008 * size, "TrimJoinery:iron", sides=5, bend=0.03 * size, steps=2)
    b.pipe([(x - 0.045 * size, y + 0.555 * size, z), (x - 0.045 * size, y + 0.60 * size, z), (x + 0.045 * size, y + 0.60 * size, z), (x + 0.045 * size, y + 0.555 * size, z)], 0.006 * size, "TrimJoinery:iron", sides=5, bend=0.015, steps=2)
    if snow:
        kit.snow_disc(b, x, y + 0.545 * size, z, 0.098 * size, snow, x * 3.0 + z, over=0.006, sides=14)


def stove_pipe(b: Builder, roof: kit.Roof, x: float, z: float) -> None:
    """The stove's iron pipe with its cowl and a guy wire."""
    y = roof.y(x)
    b.lathe((x, y - 0.05, z), (0, 1, 0), [(0.20, 0.0), (0.17, 0.10), (0.078, 0.17), (0.078, 0.98), (0.086, 0.98), (0.086, 1.02), (0.0, 1.02)], "TrimJoinery:zinc", segments=12)
    b.lathe((x, y + 1.06, z), (0, 1, 0), [(0.15, 0.0), (0.0, 0.09)], "TrimVillage:rust", segments=12)
    b.lathe((x, y + 1.06, z), (0, 1, 0), [(0.0, 0.002), (0.15, 0.0)], "TrimVillage:rust", segments=12)
    for k in range(3):
        a = 2.094 * k
        b.tube((x + 0.082 * math.cos(a), y + 0.94, z + 0.082 * math.sin(a)), (x + 0.10 * math.cos(a), y + 1.07, z + 0.10 * math.sin(a)), 0.006, "TrimJoinery:iron", sides=4, caps=False)


def alarm_bell(b: Builder, x: float, y: float) -> None:
    """The alarm bell on its bracket, with a cord to ring it by."""
    b.box((x, y + 0.02, 0.010), (0.075, 0.24, 0.014), "TrimJoinery:iron", bevel=0.003)
    b.pipe([(x, y + 0.08, 0.01), (x, y + 0.10, 0.22), (x, y + 0.055, 0.22)], 0.010, "TrimJoinery:iron", sides=6, bend=0.03, steps=2)
    b.lathe((x, y + 0.055, 0.22), (0, -1, 0), [(0.0, -0.008), (0.028, 0.0), (0.040, 0.030), (0.047, 0.090), (0.066, 0.135), (0.074, 0.146), (0.066, 0.150), (0.040, 0.10), (0.0, 0.05)], "TrimJoinery:brass", segments=14)
    b.tube((x, y - 0.06, 0.22), (x, y - 0.42, 0.215), 0.005, "TrimTimber:grey0", sides=5)
    b.lathe((x, y - 0.42, 0.215), (0, -1, 0), [(0.0, 0.0), (0.014, 0.008), (0.014, 0.030), (0.0, 0.042)], "TrimTimber:grey0", segments=7)
