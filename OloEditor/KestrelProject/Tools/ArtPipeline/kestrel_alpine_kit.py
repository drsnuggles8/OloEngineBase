"""The 1950s Alpine building kit at the quality bar (#2147): stone plinth, limewashed walls with real
window reveals, board-and-batten gables, a coursed shingle roof on visible rafters and purlins,
casement windows with shutters, doors, chimneys, and the snow that lies on all of it.

Every function draws into a kestrel_art.Builder(finish=True) in its current frame, in engine space
(metres, +Y up). Walls are given by the line they stand on, so one function serves all four sides:
`Wall(b, origin, yaw, length)` puts a frame at the wall's left end (seen from outside), +X along it
to the right, +Y up and +Z outwards.

kestrel_village_kit.py has what only some buildings need: log and rubble walls, iron roofs, balconies, gates, a terrace.
"""

from __future__ import annotations

import math
import random

from mathutils import Vector

from kestrel_art import Builder
from kestrel_snow import snow_cap, snow_disc, snow_drift, snow_dust, snow_film, snow_foot, snow_roof, wild  # noqa: E402,F401 - the kit passes them on
from kestrel_scans import SHINGLE_DAMP, SHINGLE_ROWS, WALL_BOARDS, WALL_STOREY

COURSE = 0.2  # metres of shingle showing per course; ShingleRoof has SHINGLE_ROWS of them in its 2.4 m
DARK = ("TrimTimber:dark0", "TrimTimber:dark1", "TrimTimber:dark2")
GREY = ("TrimTimber:grey0", "TrimTimber:grey1")
HEWN = "TrimTimber:hewn"
SNOW = "SnowSettled"
# The game puts a building at the ground height under its middle, on slopes up to 18 degrees, and does not level the
# ground. Whatever stands on the ground therefore reaches this far below it, so no wall, post or step ends in the air:
# the ticket office's farthest foot, a plinth corner, is 5.4 m from the middle, and 5.4 x tan 18 is 1.76 m.
# A larger building's generator sets `kit.FOUNDATION = kit.foundation(x, z)` before it builds.
STEEPEST = math.tan(math.radians(18.0))
FOUNDATION = 1.8


def foundation(x: float, z: float) -> float:
    """How far what stands on the ground (x, z) metres from the pivot has to reach below it."""
    return round(STEEPEST * math.hypot(x, z) + 0.05, 2)


def smooth01(t: float) -> float:
    t = min(1.0, max(0.0, t))
    return t * t * (3 - 2 * t)


def ripple(x: float, y: float, seed: float = 0.0) -> float:
    """Smooth repeatable noise in about -1..1, broad enough for settled snow and rough stone."""
    return (math.sin(x * 2.3 + seed) * math.cos(y * 1.9 - seed * 0.7) + 0.6 * math.sin(x * 5.1 - y * 3.7 + seed * 1.9) + 0.35 * math.sin(x * 9.7 + y * 11.3 + seed * 3.1)) / 1.95


class Wall:
    """A wall's own frame: x along it (left to right from outside), y up, z outwards."""

    def __init__(self, b: Builder, origin, yaw: float, length: float):
        self.b, self.origin, self.yaw, self.length = b, origin, yaw, length

    def __enter__(self) -> "Wall":
        self.b.push(self.origin, self.yaw)
        return self

    def __exit__(self, *exc):
        self.b.pop()


ROCK = "TrimJoinery:rock"  # the broken face of a single stone


def dressed(b: Builder, center, size, seed: int, bevel: float = 0.014, uneven: float = 0.0):
    """A block of one stone, with broken rock on all its faces and never a mortar joint. `uneven` moves its corners by up to that
    many metres, for a stone that was picked and not cut."""
    from kestrel_art import to_blender

    faces = b.box(center, size, ROCK, bevel=0.0)
    corners = list(dict.fromkeys(v for f in faces for v in f.verts))
    if uneven:
        rng = random.Random(seed * 7919 + round(sum(center) * 1000))
        for vert in corners:
            vert.co += to_blender([rng.uniform(-uneven, uneven) for _ in range(3)])
    if bevel > 0:
        faces = b._bevel(list(dict.fromkeys(e for f in faces for e in f.edges)) + corners, bevel, ROCK)
    return faces


def rock_uv(b: Builder, face, points: dict, offset: float) -> None:
    """Map a stone's face onto the rock strip at the stone's real size: `points` gives each vertex its (along, up) in metres
    from the stone's middle, `offset` in 0..1 where along the strip this stone was cut."""
    _, v0, _, v1 = b._band_rect(ROCK)
    tall = max(max(abs(c[1]) for c in points.values()), 1e-6)
    scale = min(0.5, 0.49 * (v1 - v0) / tall)
    b._set_uv(face, {v: (offset + c[0] * 0.5, (v0 + v1) / 2 + c[1] * scale) for v, c in points.items()})


def face_stone(b: Builder, x0: float, y0: float, x1: float, y1: float, back: float, front: float, rng: random.Random, flat_top: float = 0.0):
    """One stone standing out of a wall's face: a rough cushion from `back` to `front`, no two corners alike.

    `flat_top` metres of level top run back from its upper edge, for a stone that ends a wall.
    """
    cut = rng.random()
    w, h, j = x1 - x0, y1 - y0, 0.10 * min(x1 - x0, y1 - y0)
    n = lambda: rng.uniform(-j, j)  # noqa: E731
    outer = [(x0 + n(), y0 + n(), back), (x1 + n(), y0 + n(), back), (x1 + n(), y1 + (0 if flat_top else n()), back), (x0 + n(), y1 + (0 if flat_top else n()), back)]
    e = min(0.035, 0.22 * min(w, h))
    inner = [(outer[k][0] + sx * e + n() * 0.4, outer[k][1] + sy * e + n() * 0.4, front + rng.uniform(-0.008, 0.008)) for k, (sx, sy) in enumerate(((1, 1), (-1, 1), (-1, -1), (1, -1)))]
    middle = ((x0 + x1) / 2, (y0 + y1) / 2)

    def face(points):
        verts = [b.bm.verts.new(_blender(b, p)) for p in points]
        f = b.bm.faces.new(verts)
        b._paint([f], ROCK, True)
        rock_uv(b, f, {v: (p[0] - middle[0] + 0.7 * (front - p[2]), p[1] - middle[1] + 0.7 * (front - p[2])) for v, p in zip(verts, points)}, cut)

    for k in range(4):
        m = (k + 1) % 4
        face([outer[k], outer[m], inner[m], inner[k]])
    face(inner)
    if flat_top:
        face([outer[3], outer[2], (outer[2][0], outer[2][1] + 0.01, back - flat_top), (outer[3][0], outer[3][1] + 0.01, back - flat_top)])


def plinth(b: Builder, width: float, depth: float, top: float, below: float | None = None, batter: float = 0.096, seed: int = 1, hidden=()):
    """A rubble plinth whose faces bulge and lean out by `batter` per metre down to its foundation, under a rough mortar ledge.
    `hidden` sides ("front", "right", "back", "left") stand against something else and are left out."""
    below = FOUNDATION if below is None else below
    hx, hz = width / 2, depth / 2
    sides = [((-hx, 0, hz), 0, width), ((hx, 0, hz), 90, depth), ((hx, 0, -hz), 180, width), ((-hx, 0, -hz), 270, depth)]
    for index, (origin, yaw, length) in enumerate(sides):
        if ("front", "right", "back", "left")[index] in hidden:
            continue
        with Wall(b, origin, yaw, length):
            shown = max(2, round((top + 0.30) / 0.30))  # rows from a foot below the pivot's level upwards; two more down to the bottom
            nu, nv = max(2, round(length / 0.34)), shown + 2
            level = lambda v, nv=nv: -below + (below - 0.30) * (v * nv / 2) if v * nv < 2 else -0.30 + (top + 0.30) * (v * nv - 2) / (nv - 2)  # noqa: E731

            def point(u, v, length=length, index=index, level=level):
                y = level(v)
                lean = batter * (top - y)
                rough = 0.022 * ripple(u * length * 2.4 + index * 7, y * 4.0, seed) * (1 if 0 < u < 1 else 0)
                x = u * length + lean * (2 * u - 1)
                return (x, y, lean + rough)

            shift = 0.37 * index
            b.sheet(point, nu, nv, "RubbleStone", facing=(0, 0, 1), uv=lambda u, v, length=length, shift=shift, level=level: ((u * length + shift) / 2.0, level(v) / 2.0))

            def ledge(u, v, length=length):
                return (u * length, top - 0.02 + 0.012 * v, 0.012 * (1 - v) - 0.13 * v)

            b.sheet(ledge, 1, 1, "RubbleStone", smooth=False, facing=(0, 1, 0), uv=lambda u, v, length=length: (u * length / 2.0, 0.37 + v * 0.06))
            # The wall ends in stones, not in a line: uneven caps, and here and there one that stands out of the face.
            rng = random.Random(seed * 101 + index)
            x = 0.16
            while x < length - 0.20:
                w = min(rng.uniform(0.26, 0.56), length - 0.12 - x)
                high = rng.uniform(0.085, 0.15)
                if w > 0.14:
                    face_stone(b, x - 0.006, top - high, x + w + 0.006, top + rng.uniform(-0.005, 0.006), 0.002, rng.uniform(0.022, 0.050) + batter * high / 2, rng, flat_top=0.13)
                x += w
            for _ in range(round(length * (top + 0.25) * 1.1)):
                w, h = rng.uniform(0.20, 0.36), rng.uniform(0.13, 0.22)
                x, y = rng.uniform(0.2, max(0.21, length - 0.2 - w)), rng.uniform(-0.25, top - 0.16 - h)
                lean = batter * (top - y - h / 2)
                if y + h < top - 0.13 and x + w < length - 0.2:
                    face_stone(b, x, y, x + w, y + h, lean - 0.03, lean + rng.uniform(0.024, 0.046), rng)
    # Large stones bind the corners, long and short in turn, and break the edge.
    turns = {"front": 0, "right": 1, "back": 2, "left": 3}
    for index, (cx, cz) in enumerate(((hx, hz), (hx, -hz), (-hx, -hz), (-hx, hz))):
        names = (list(turns)[index], list(turns)[(index + 1) % 4])
        if any(n in hidden for n in names):
            continue
        rng = random.Random(seed * 17 + index)
        with b.push((cx, 0, cz), 90 * index):
            y, k = -0.45, index
            while y < top - 0.05:
                h = min(rng.uniform(0.17, 0.27), top + 0.012 - y)
                if top - y - h < 0.10:
                    h = top + 0.012 - y
                long, short = (rng.uniform(0.40, 0.56), rng.uniform(0.24, 0.32))[:: 1 if k % 2 else -1]
                out = batter * (top - y - h / 2) + rng.uniform(0.022, 0.044)
                dressed(b, (out - long / 2, y + h / 2, out - short / 2), (long, h - 0.012, short), seed + index * 3 + k, bevel=0.024, uneven=0.024)
                y, k = y + h, k + 1


LIME_TURNS = [2.10 + 1.38 * k for k in range(12)]  # metres above a tall wall's foot where its map turns round


def lime_v(up: float) -> float:
    """V of LimeRender `up` metres above the foot of a wall higher than one storey: at its own scale up to the clean middle of the
    map, then down and up again within it, so neither the splashed foot nor the run-off under an eave appears half way up."""
    if up <= 2.10:
        return max(0.002, up / 3.0)
    part = ((up - 2.10) / 1.38) % 2.0
    return 0.70 - 0.46 * (part if part < 1.0 else 2.0 - part)


def rendered_wall(b: Builder, wall: Wall, y0: float, y1: float, openings=(), reveal: float = 0.13, foot: float = 0.0, material: str = "LimeRender", tall: bool = False):
    """Limewashed render around `openings` (x0, y0, x1, y1), whose reveals turn `reveal` into the wall. A fifth value "arch" rounds
    an opening's head to a half circle.

    V of LimeRender spans one storey from `foot`, so the splash zone always meets the ground. `tall` is for a wall that goes on
    past one storey: it takes the map up and down again, clear of its foot and its drips, so no floor shows as a line.
    """
    xs = sorted({0.0, wall.length, *(v for o in openings for v in (o[0], o[2]))})
    turns = {foot + v for v in LIME_TURNS if y0 + 0.01 < foot + v < y1 - 0.01} if tall else set()
    ys = sorted({y0, y1, *turns, *(v for o in openings for v in (o[1], o[3]))})

    def uv(p):
        if not tall:
            return p[0] / 2.0, min(0.998, max(0.002, (p[1] - foot) / 3.0))
        return p[0] / 2.0, lime_v(p[1] - foot)

    offset = wall.origin[0] * 0.31 + wall.origin[2] * 0.17

    def quad(points, coords=None):
        verts = [b.bm.verts.new(_blender(b, p)) for p in points]
        face = b.bm.faces.new(verts if coords is None else verts[::-1])  # reveals are listed from their back
        b._paint([face], material)
        at = coords or [uv(p) for p in points]
        b._set_uv(face, {v: (c[0] + offset, c[1]) for v, c in zip(verts, at)})

    for xa, xb in zip(xs, xs[1:]):
        # Merge the rows of a column that no opening interrupts: one quad per solid run.
        run = None
        for ya, yb in zip(ys, ys[1:]):
            mx, my = (xa + xb) / 2, (ya + yb) / 2
            solid = not any(o[0] < mx < o[2] and o[1] < my < o[3] for o in openings)
            if solid:
                run = (run[0], yb) if run else (ya, yb)
            if run and (not solid or yb == ys[-1] or yb in turns):
                quad([(xa, run[0], 0), (xb, run[0], 0), (xb, run[1], 0), (xa, run[1], 0)])
                run = None
    for x0, ya, x1, yb, *arch in openings:
        d = -reveal
        if arch:  # the wall comes down to the curve on both sides of it, and the soffit follows it
            r, n = (x1 - x0) / 2, 10
            curve = [((x0 + x1) / 2 - r * math.cos(math.pi * k / n), yb - r + r * math.sin(math.pi * k / n)) for k in range(n + 1)]
            for (ax, ay), (cx, cy) in zip(curve, curve[1:]):
                quad([(ax, ay, 0), (cx, cy, 0), (cx, yb, 0), (ax, yb, 0)] if min(yb - ay, yb - cy) > 1e-4 else [(ax, ay, 0), (cx, cy, 0), (cx, yb, 0)] if yb - ay > 1e-4 else [(ax, ay, 0), (cx, cy, 0), (ax, yb, 0)])
                quad([(ax, ay, 0), (cx, cy, 0), (cx, cy, d), (ax, ay, d)], [(ax / 2, .5), (cx / 2, .5), (cx / 2, .55), (ax / 2, .55)])
            quad([(x0, ya, 0), (x0, yb - r, 0), (x0, yb - r, d), (x0, ya, d)], [(0, .3), (0, .6), (.05, .6), (.05, .3)])
            quad([(x1, yb - r, 0), (x1, ya, 0), (x1, ya, d), (x1, yb - r, d)], [(0, .6), (0, .3), (.05, .3), (.05, .6)])
            quad([(x1, ya, 0), (x0, ya, 0), (x0, ya, d), (x1, ya, d)], [(0, .5), (.3, .5), (.3, .55), (0, .55)])
            continue
        quad([(x0, ya, 0), (x0, yb, 0), (x0, yb, d), (x0, ya, d)], [(0, .3), (0, .6), (.05, .6), (.05, .3)])
        quad([(x1, yb, 0), (x1, ya, 0), (x1, ya, d), (x1, yb, d)], [(0, .6), (0, .3), (.05, .3), (.05, .6)])
        quad([(x0, yb, 0), (x1, yb, 0), (x1, yb, d), (x0, yb, d)], [(0, .5), (.3, .5), (.3, .55), (0, .55)])
        quad([(x1, ya, 0), (x0, ya, 0), (x0, ya, d), (x1, ya, d)], [(0, .5), (.3, .5), (.3, .55), (0, .55)])


def _blender(b: Builder, p):
    from kestrel_art import to_blender

    return to_blender(b.world(p))


def board_wall(b: Builder, wall: Wall, foot: float, top, rng: random.Random, board: float = 0.21, openings=(), tip: float = 0.075, batten: float = 0.052, corners: bool = True, storey: float | None = None):
    """Upright boards with cover battens, of which only what can be seen from outside is there; `top(x)` is the height they run to.

    Every board is one of the eight in the BoardWall map, at most 25 cm wide so none is stretched, and stands a few
    millimetres proud or back of its neighbour. The map's height is a storey whose lower part has weathered: `storey` is the level
    of that storey's foot. Without it, boards that start above 2 m count as sheltered under the roof. Feet are cut to points when
    `tip` is positive.
    """
    base = storey if storey is not None else (foot if foot < 2.0 else foot - 0.95)
    n = max(1, math.ceil(wall.length / min(board, 0.25)))
    w = wall.length / n
    # A gable higher than the map's storey stretches it along the grain; cut off at its top it would smear.
    storeys = max(WALL_STOREY, max(top(wall.length * k / 8) for k in range(9)) - base + 0.02)
    level = lambda y: max(0.0, (y - base) / storeys)  # noqa: E731

    def face(points, column: int, x0: float, flip: bool):
        verts = [b.bm.verts.new(_blender(b, p)) for p in points]
        f = b.bm.faces.new(verts)
        b._paint([f], "BoardWall")
        u = lambda x: (column + (0.98 - (x - x0) / 0.25 if flip else 0.02 + (x - x0) / 0.25) * (0.96 if (x - x0) / 0.25 > 0.96 else 1.0)) / WALL_BOARDS  # noqa: E731
        # Sides and feet, seen edge on, take a strip of the same board at its true width (a board is 0.25 m, eight are in the map).
        b._set_uv(f, {v: (u(p[0]) + 0.5 * p[2], level(p[1]) + 0.004 * p[2]) for v, p in zip(verts, points)})

    for xa, xb in (lambda c: zip(c, c[1:]))(sorted({0.0, wall.length / 2, wall.length, *(v for o in openings for v in (o[0], o[2]))})):
        start = foot + 0.6 * max(tip, 0.0)  # sheathing behind the joints, or daylight shows through them
        for o in [*sorted((o for o in openings if o[0] < (xa + xb) / 2 < o[2]), key=lambda o: o[1]), None]:
            ya, yb = (o[1], o[1]) if o else (top(xa), top(xb))
            if min(ya, yb) - start > 0.01 or (max(ya, yb) - start > 0.3 and not o):
                b.poly([(xa, start, 0.001), (xb, start, 0.001), (xb, max(yb, start + 0.001), 0.001), (xa, max(ya, start + 0.001), 0.001)], DARK[2])
            start = o[3] if o else start
    last = -1
    for k in range(n):
        x0, x1, m = k * w, (k + 1) * w, (k + 0.5) * w
        z = 0.022 + rng.uniform(-0.004, 0.004)
        column = rng.choice([c for c in range(WALL_BOARDS) if c != last])
        last, flip = column, rng.random() < 0.5
        spans, start = [], foot - rng.uniform(0, 0.012)
        for o in sorted((o for o in openings if o[0] < m < o[2]), key=lambda o: o[1]):
            spans.append((start, o[1]))
            start = o[3]
        spans.append((start, None))
        for number, (low, high) in enumerate(spans):
            ta, tb = (high, high) if high is not None else (top(x0), top(x1))
            if min(ta, tb) - low < 0.05:
                continue
            if number == 0 and tip > 0:
                face([(x0, low + tip, z), (m, low, z), (x1, low + tip, z), (x1, tb, z), (x0, ta, z)], column, x0, flip)
                face([(x0, low + tip, 0.0), (m, low, 0.0), (m, low, z), (x0, low + tip, z)], column, x0, flip)
                face([(m, low, 0.0), (x1, low + tip, 0.0), (x1, low + tip, z), (m, low, z)], column, x0, flip)
            else:
                face([(x0, low, z), (x1, low, z), (x1, tb, z), (x0, ta, z)], column, x0, flip)
                if number == 0:
                    face([(x0, low, 0.0), (x1, low, 0.0), (x1, low, z), (x0, low, z)], column, x0, flip)
    e = 0.009
    for k in range(1, n):
        x = k * w + rng.uniform(-0.006, 0.006)
        spans, start = [], foot + max(tip, 0.0) * 0.9
        for o in sorted((o for o in openings if o[0] - 0.02 < x < o[2] + 0.02), key=lambda o: o[1]):
            spans.append((start, o[1]))
            start = o[3]
        spans.append((start, top(x) - 0.01))
        column, inset = rng.randrange(WALL_BOARDS), rng.uniform(0.03, 0.16)
        for ya, yb in spans:
            if yb - ya < 0.10:
                continue
            a, c = x - batten / 2, x + batten / 2
            for quad in ([(a, ya, 0.015), (a + e, ya, 0.044), (a + e, yb, 0.044), (a, yb, 0.015)], [(a + e, ya, 0.044), (c - e, ya, 0.044), (c - e, yb, 0.044), (a + e, yb, 0.044)], [(c - e, ya, 0.044), (c, ya, 0.015), (c, yb, 0.015), (c - e, yb, 0.044)]):
                face(quad, column, a - inset, False)
    if corners:
        for xa, xb in ((-0.050, 0.070), (wall.length - 0.070, wall.length + 0.019)):
            y0, y1 = foot + max(tip, 0.0) * 0.9, min(top(max(0.0, xa)), top(min(wall.length, xb))) - 0.01
            column = rng.randrange(WALL_BOARDS)
            for quad in ([(xa, y0, 0.0), (xa, y0, 0.047), (xa, y1, 0.047), (xa, y1, 0.0)], [(xa, y0, 0.047), (xb, y0, 0.047), (xb, y1, 0.047), (xa, y1, 0.047)], [(xb, y0, 0.047), (xb, y0, 0.0), (xb, y1, 0.0), (xb, y1, 0.047)], [(xa, y0, 0.0), (xb, y0, 0.0), (xb, y0, 0.047), (xa, y0, 0.047)]):
                face(quad, column, xa - 0.05, False)


def plank(b: Builder, center, size, material: str, rng: random.Random, bevel: float = 0.008, yaw: float = 0.0):
    """A board lying along X whose two ends show sawn end grain. Its size, level and direction wander a little, as sawn boards do."""
    sx, sy, sz = size[0] + rng.uniform(-0.012, 0.012), size[1] * rng.uniform(0.94, 1.04), size[2] * rng.uniform(0.97, 1.01)
    faces = b.box((center[0], center[1] + rng.uniform(-0.002, 0.002), center[2]), (sx, sy, sz), material, yaw=yaw + rng.uniform(-0.25, 0.25), bevel=bevel)
    end_grain(b, faces[:2], rng)
    return faces


def end_grain(b: Builder, faces, rng: random.Random):
    """Show sawn ends on these faces, at the log's real size."""
    from kestrel_art import from_blender
    from kestrel_scans import SHEET, SHEET_METRES, TRIMS

    band = TRIMS["TrimTimber"]["end"]
    for f in faces:
        f.normal_update()
        n = from_blender(f.normal)
        points = {v: from_blender(v.co) for v in f.verts}
        middle = sum(points.values(), type(n)((0, 0, 0))) / len(points)
        up = type(n)((0, 1, 0)) if abs(n.y) < 0.9 else type(n)((1, 0, 0))
        side = up.cross(n).normalized()
        up = n.cross(side)
        tall = max(abs((p - middle).dot(up)) for p in points.values()) * SHEET / SHEET_METRES
        room = max(0.0, (band.y1 - band.y0) / 2 - 2 - tall)
        u0 = (rng.randrange(10) + 0.5) * (band.y1 - band.y0) / SHEET
        v0 = 1 - ((band.y0 + band.y1) / 2 + rng.uniform(-room, room)) / SHEET
        b._paint([f], "TrimTimber:end")
        b._set_uv(f, {v: (u0 + (p - middle).dot(side) / SHEET_METRES, v0 + (p - middle).dot(up) / SHEET_METRES) for v, p in points.items()})


def bolt(b: Builder, at, out, radius: float = 0.011):
    """A round bolt head or peg, standing off the surface so it never flickers against it."""
    b.lathe(at, out, [(radius, 0.0), (0.0, 0.0065)], "TrimJoinery:iron", segments=6)


def member(b: Builder, x0: float, y0: float, x1: float, y1: float, back: float, front: float, material: str, chamfer: float = 0.006, edges: str = "lrbt", sides: str = "lrbt"):
    """A framing member seen from the front of a wall's frame: its face, and no back.

    `edges` names the arrises that are chamfered and `sides` the faces that run back from them (l, r, b, t): a member that
    butts against its neighbour or lies in a reveal needs neither there. A house has some four hundred of these.
    """
    c = min(chamfer, (x1 - x0) * 0.4, (y1 - y0) * 0.4)
    left, right, low, top = (c if s in edges else 0.0 for s in "lrbt")
    face = [(x0 + left, y0 + low, front), (x1 - right, y0 + low, front), (x1 - right, y1 - top, front), (x0 + left, y1 - top, front)]
    ring = [(x0, y0, front - c), (x1, y0, front - c), (x1, y1, front - c), (x0, y1, front - c)]
    for i, s in enumerate("brtl"):
        j = (i + 1) % 4
        if c > 0 and (s in edges or s in sides):
            b.poly([ring[i], ring[j], face[j], face[i]], material)
        if s in sides:
            b.poly([(*ring[i][:2], back), (*ring[j][:2], back), ring[j], ring[i]], material)
    b.poly(face, material)


ROOMS = {"glassLace": (0, 5, 3, 4, 0, 5, 1, 3), "glassCheck": (2,), "glassDark": (5,)}


def glazing(b: Builder, x0: float, y0: float, x1: float, y1: float, z: float, glass: str, columns: int = 2, rows: int = 3, backing: bool = False):
    """What a window shows: a room behind its curtains as one picture, cut into panes. Every pane hangs a little differently in its
    putty, so no two of them mirror the same piece of sky. `glass` names the kind of curtain; which room it is, the place decides.
    `backing`: dark behind the panes, for a window whose bars do not cover the slits between them; without it daylight shows there as a
    dotted line."""
    from kestrel_art import to_blender

    at = b.world(((x0 + x1) / 2, (y0 + y1) / 2, z))
    rng = random.Random(round(at[0] * 131 + at[1] * 577 + at[2] * 89))
    room = rng.choice(ROOMS[glass])
    mirror = rng.random() < 0.5
    if backing:
        b.poly([(x0, y0, z - 0.034), (x1, y0, z - 0.034), (x1, y1, z - 0.034), (x0, y1, z - 0.034)], DARK[2])
    for i in range(columns):
        for k in range(rows):
            u0, u1, v0, v1 = i / columns, (i + 1) / columns, k / rows, (k + 1) / rows
            lean = [rng.uniform(-0.0046, 0.0046) for _ in range(3)]
            corners = [(u0, v0, lean[0]), (u1, v0, lean[1]), (u1, v1, lean[2]), (u0, v1, lean[0] + lean[2] - lean[1])]
            # Each pane ends a millimetre and a half short of its neighbours, under the glazing bar: leaning panes that touch would overlap.
            verts = [b.bm.verts.new(to_blender(b.world((x0 + (x1 - x0) * u + (0.0015 if u == u0 else -0.0015), y0 + (y1 - y0) * v + (0.0015 if v == v0 else -0.0015), z + d)))) for u, v, d in corners]
            face = b.bm.faces.new(verts)
            b._paint([face], f"TrimWindow:room{room}")
            a, c, e, g = b._band_rect(f"TrimWindow:room{room}")
            b._set_uv(face, {vert: (a + (e - a) * (1 - u if mirror else u), c + (g - c) * v) for vert, (u, v, _) in zip(verts, corners)})


def casement(b: Builder, x: float, y: float, width: float, height: float, glass: str = "glassLace", rng: random.Random | None = None,
             shutters: bool = True, reveal: float = 0.13, paint: str = "TrimJoinery:cream", shutter: str = "TrimJoinery:green", bars: int = 2, casing: bool = True, sill: bool = True, swing: float = 6.0, far: bool = False):
    """A two-leaf casement with its lower left corner at (x, y) in a wall frame.

    The frame sits in the reveal. Each leaf has its own stiles and rails, held at the corners by flat irons painted over, and
    `bars` glazing bars. The panes show what is behind them (a curtain and a dark room) as one picture across the window.
    The lower rails and the sill take the weather. `far` is for windows nobody stands in front of (an upper floor, the back of
    a large house): the same window with half the triangles, without irons, bolts and the depth behind each edge.
    """
    rng = rng or random.Random(1)
    d = -reveal
    cx, cy = x + width / 2, y + height / 2
    low = paint + "Worn" if paint == "TrimJoinery:cream" else paint
    # What the glass shows sits just behind it; one picture spans both leaves.
    glazing(b, x + 0.03, y + 0.03, x + width - 0.03, y + height - 0.03, d + 0.018, glass, 2, bars + 1)
    f = 0.034
    member(b, x, y, x + f, y + height, d, d + 0.076, paint, edges="r", sides="" if far else "r")
    member(b, x + width - f, y, x + width, y + height, d, d + 0.076, paint, edges="l", sides="" if far else "l")
    member(b, x + f, y + height - f, x + width - f, y + height, d, d + 0.074, paint, edges="b", sides="" if far else "b")
    member(b, x + f, y, x + width - f, y + f, d, d + 0.074, low, edges="t", sides="" if far else "t")
    s = 0.036 if width > 0.55 else 0.028  # stiles and rails of the leaves
    for side in (-1, 1):
        x0, x1 = (x + f + 0.002, cx - 0.001) if side < 0 else (cx + 0.001, x + width - f - 0.002)
        y0, y1, z = y + f + 0.002, y + height - f - 0.002, d + 0.056
        for a, c, inner in ((x0, x0 + s, "r"), (x1 - s, x1, "l")):
            member(b, a, y0, c, y1, d + 0.012, z, paint, 0.005, edges="lr", sides="" if far else inner)
        member(b, x0 + s, y1 - s, x1 - s, y1, d + 0.012, z, paint, 0.005, edges="b" if far else "lrbt", sides="" if far else "b")
        member(b, x0 + s, y0, x1 - s, y0 + s * 1.35, d + 0.012, z, low, 0.005, edges="t" if far else "lrbt", sides="" if far else "t")
        for k in range(bars):
            at = y0 + s + (y1 - y0 - 2 * s) * (k + 1) / (bars + 1)
            member(b, x0 + s, at - 0.011, x1 - s, at + 0.011, d + 0.020, z - 0.012, paint, 0.005, edges="bt", sides="")
        if width > 0.55 and not far:  # the corner irons, under the same paint
            reach, w = 0.085, 0.017
            for px, ux in ((x0 + 0.008, 1), (x1 - 0.008, -1)):
                for py, uy in ((y0 + 0.010, 1), (y1 - 0.008, -1)):
                    ring = [(px, py), (px + ux * reach, py), (px + ux * reach, py + uy * w), (px + ux * w, py + uy * w), (px + ux * w, py + uy * reach), (px, py + uy * reach)]
                    b.poly([(qx, qy, z + 0.003) for qx, qy in (ring if ux * uy > 0 else ring[::-1])], low if uy > 0 else paint)
    if not far:
        b.box((cx, cy, d + 0.064), (0.016, 0.085, 0.014), "TrimJoinery:brass")
    if casing:
        c = 0.10
        for a in (x - c + 0.012, x + width - 0.012):
            member(b, a, y - 0.02, a + c, y + height + 0.022, 0.0, 0.031, "TrimJoinery:stain", 0.007, edges="lr", sides="lr")
        member(b, x - c - 0.025, y + height - 0.012, x + width + c + 0.025, y + height + c, 0.0, 0.039, "TrimJoinery:stain", 0.008, sides="lrt")
        for a in () if far else (x - c / 2 + 0.012, x + width + c / 2 - 0.012):
            bolt(b, (a, y + height + c / 2 - 0.006, 0.038), (0, 0, 1), 0.009)
    if sill:
        # A weathered board, tilted to shed water, its front edge worn round; it overhangs a drip groove.
        with b.push_axes((cx, y - 0.042, (0.055 - reveal + 0.105) / 2), (1, 0, 0), (0, 1, 0.18)):
            if far:
                b.box((0, 0, 0), (width + 0.26, 0.036, reveal + 0.055), rng.choice(GREY))
            else:
                plank(b, (0, 0, 0), (width + 0.26, 0.036, reveal + 0.055), rng.choice(GREY), rng, bevel=0.009)
    if shutters:
        for side in (-1, 1):
            hinge = x - 0.095 if side < 0 else x + width + 0.095
            angle = swing + (rng.uniform(-3.0, 5.0) if rng.random() < 0.8 else rng.uniform(9.0, 26.0))
            with b.push((hinge, 0, 0.052), yaw=-side * angle):
                shutter_leaf(b, side, y - 0.01, width / 2 - 0.005, height + 0.03, shutter, rng, far)


def shutter_leaf(b: Builder, side: int, y: float, width: float, height: float, paint: str, rng: random.Random, far: bool = False):
    """A ledged shutter of three boards on two strap hinges, hinged at x = 0 and folded back outwards."""
    w = width / 3
    for k in range(3):
        cx = side * (w * (k + 0.5))
        rim = ("l" if cx - w < -width or 0 < cx < w else "") + ("r" if cx + w > width or -w < cx < 0 else "")  # only the leaf's own outline has thickness
        member(b, cx - w / 2 + 0.002, y + rng.uniform(-0.003, 0.003), cx + w / 2 - 0.002, y + height, -0.013, 0.013, f"{paint}{rng.randrange(2)}", 0.004, edges="lr", sides=rim if far else rim + "bt")
    for up in (0.17, 0.83):
        member(b, side * width / 2 - width / 2 + 0.025, y + height * up - 0.0375, side * width / 2 + width / 2 - 0.025, y + height * up + 0.0375, 0.012, 0.037, f"{paint}0", 0.005, edges="bt" if far else "lrbt", sides="b" if far else "bt")
        # The strap hinge: a tapering bar ending in a round, with its pintle on the wall.
        yh = y + height * up + 0.062
        strap = [(0, yh - 0.014), (side * width * 0.78, yh - 0.007), (side * width * 0.84, yh), (side * width * 0.78, yh + 0.007), (0, yh + 0.014)][:: side]
        b.poly([(px, py, 0.021) for px, py in strap], "TrimJoinery:iron")
        if far:
            continue
        for (xa, ya), (xb, yb) in zip(strap, strap[1:]):
            b.poly([(xa, ya, 0.013), (xb, yb, 0.013), (xb, yb, 0.021), (xa, ya, 0.021)], "TrimJoinery:iron")
        b.tube((0, yh - 0.035, 0.006), (0, yh + 0.035, 0.006), 0.012, "TrimJoinery:iron", sides=6, caps=False)
    # The heart every shutter carpenter cuts: a dark hole is all it is.
    hx, hy, s = side * width / 2, y + height * 0.60, 0.042
    half = [(0.0, 0.45), (0.14, 0.78), (0.45, 0.96), (0.80, 0.84), (0.99, 0.46), (0.86, -0.04), (0.42, -0.65)]
    outline = [(0.0, -1.10)] + [(px, py) for px, py in reversed(half)] + [(-px, py) for px, py in half[1:]]
    b.poly([(hx + px * s, hy + py * s, 0.0142) for px, py in outline], "BlackRubber")


def plank_door(b: Builder, x: float, y: float, width: float, height: float, rng: random.Random, reveal: float = 0.13, paint: str = "TrimJoinery:green", glazed: bool = True, way: float = 1.5, opens: str | None = None):
    """A ledged plank door with a small four-pane light, strap hinges and a wrought handle, in its frame. `way` metres in front of it stay clear.
    `opens`: the leaf's name, for a door people go through (`door_parts`)."""
    b.approach("door", (x + 0.06, y + 0.25, 0.30), (x + width - 0.06, y + 1.90, way))
    d = -reveal
    f = 0.075
    member(b, x, y, x + f, y + height, d, d + 0.10, "TrimJoinery:stain", 0.008, edges="lr", sides="lr")
    member(b, x + width - f, y, x + width, y + height, d, d + 0.10, "TrimJoinery:stain", 0.008, edges="lr", sides="lr")
    member(b, x + f, y + height - f, x + width - f, y + height, d, d + 0.10, "TrimJoinery:stain", 0.008, edges="bt", sides="b")
    if reveal < 0.08:  # in a boarded wall: a head board over the joint with the boards
        member(b, x - 0.07, y + height - 0.02, x + width + 0.07, y + height + 0.09, 0.0, 0.062, "TrimJoinery:stain", 0.006)
    inner, n = width - 2 * f, 5
    w = inner / n
    light = (y + height * 0.60, y + height * 0.60 + 0.42)
    with b.part(BACKING if opens else HOUSE):
        b.poly([(x + f, y, d - 0.008), (x + width - f, y, d - 0.008), (x + width - f, y + height - f, d - 0.008), (x + f, y + height - f, d - 0.008)], DARK[2])  # behind the joints
    with b.part(LEAF if opens else HOUSE):
        for k in range(n):
            cx = x + f + w * (k + 0.5)
            band = f"{paint}{rng.randrange(2)}"
            z = d + 0.03 + rng.uniform(-0.002, 0.002)
            if glazed and 0 < k < n - 1:
                member(b, cx - w / 2 + 0.002, y, cx + w / 2 - 0.002, light[0], z, z + 0.0225, band, 0.005, edges="lr", sides="")
                member(b, cx - w / 2 + 0.002, light[1], cx + w / 2 - 0.002, y + height - f, z, z + 0.0225, band, 0.005, edges="lr", sides="")
            else:
                member(b, cx - w / 2 + 0.002, y, cx + w / 2 - 0.002, y + height - f, z, z + 0.0225, band, 0.005, edges="lr", sides="")
        if glazed:
            lx0, lx1 = x + f + w, x + width - f - w
            b.card([(lx0, light[0], d + 0.02), (lx1, light[0], d + 0.02), (lx1, light[1], d + 0.02), (lx0, light[1], d + 0.02)], "TrimJoinery:glassLace")
            mx, my = (lx0 + lx1) / 2, sum(light) / 2
            # No two bars share a plane where they cross, or the crossing flickers between them.
            for cx, cy, sx, sy, sz in ((mx, light[0], lx1 - lx0 + 0.06, 0.035, 0.022), (mx, light[1], lx1 - lx0 + 0.06, 0.035, 0.022), (lx0, my, 0.035, 0.386, 0.020), (lx1, my, 0.035, 0.386, 0.020), (mx, my, 0.02, 0.386, 0.018), (mx, my, lx1 - lx0 - 0.034, 0.02, 0.014)):
                b.box((cx, cy, d + 0.05 + sz / 2), (sx, sy, sz), f"{paint}0", bevel=0.003 if min(sx, sy) > 0.03 else 0.0)
        for up in (0.14, 0.52, 0.90):
            yh = y + height * up
            b.plate([(x + f, yh - 0.02, d + 0.053), (x + f + inner * 0.72, yh - 0.010, d + 0.053), (x + f + inner * 0.77, yh, d + 0.053), (x + f + inner * 0.72, yh + 0.010, d + 0.053), (x + f, yh + 0.02, d + 0.053)], (0, 0, 1), 0.007, "TrimJoinery:iron")
        hx, hy = x + width - f - w * 0.5, y + height * 0.47
        b.box((hx, hy, d + 0.056), (0.045, 0.20, 0.008), "TrimJoinery:iron", bevel=0.002)
        b.pipe([(hx, hy + 0.05, d + 0.06), (hx, hy + 0.05, d + 0.11), (hx - 0.11, hy + 0.045, d + 0.11)], 0.009, "TrimJoinery:brass", sides=6, bend=0.02, steps=2)
    if opens:
        x0, x1, zb = x + f + 0.002, x + width - f - 0.002, d + 0.012
        leaf_back(b, x0, x1, y + 0.004, y + height - f - 0.002, zb, d + 0.050, (f"{paint}0", f"{paint}1"), (x + f + w, light[0], x + width - f - w, light[1]) if glazed else None)
        b.mark(opens, (x + f + 0.007, y + 0.004, zb + 0.004))  # a little inside the leaf, wherever the house settles to
        hall(b, x + f, x + width - f, y, y + height, d, sill=reveal + 0.03)


# What `Builder.part` marks at a door that opens. The house as it stands shut has no hall; its open twin has no leaf.
HOUSE, LEAF, LEAF_BACK, HALL, BACKING = range(5)


def door_parts(b: Builder, house: str, leaf: str, clear: float | None = None, snow: str = "") -> dict[str, Builder]:
    """The house with its door shut, the same without the leaf and with a hall behind the opening, and the leaf by itself, hung at its hinge."""
    parts = {house + snow: b.only((HOUSE, LEAF, BACKING)), house + "Open" + snow: b.only((HOUSE, HALL))}
    if not snow:  # the leaf is the same under snow
        parts[leaf] = b.only((LEAF, LEAF_BACK), leaf, clear)
        print(f"{leaf}: hinge at", ", ".join(f"{v:.3f}" for v in b.marks[leaf]))
    return parts


def _facing(b: Builder, points, towards, material: str):
    """One flat face that looks towards a direction, whatever way its corners run."""
    p, q, r = (Vector(v) for v in points[:3])
    b.poly(points if (q - p).cross(r - p).dot(Vector(towards)) > 0 else points[::-1], material)


def leaf_back(b: Builder, x0: float, x1: float, y0: float, y1: float, back: float, front: float, tones, light=None, hinge: int = 0):
    """The inner side and the edges of a door's leaf: boards, three ledges with a brace between them, a pull. Nobody sees it while the door is shut. `hinge`: 0 at x0, 1 at x1."""
    inwards, n, (zero, one) = (0, 0, -1), 5, tones
    near, far = ((x0, x1), (x1, x0))[hinge]
    way = 1 if far > near else -1
    with b.part(LEAF_BACK):
        for toward, points in (((-1, 0, 0), [(x0, y0), (x0, y1)]), ((1, 0, 0), [(x1, y0), (x1, y1)]), ((0, -1, 0), [(x0, y0), (x1, y0)]), ((0, 1, 0), [(x0, y1), (x1, y1)])):
            (xa, ya), (xb, yb) = points
            _facing(b, [(xa, ya, back), (xb, yb, back), (xb, yb, front), (xa, ya, front)], toward, zero)
        w = (x1 - x0) / n
        for k in range(n):
            a, c = x0 + w * k + (0.002 if k else 0), x0 + w * (k + 1) - (0.002 if k < n - 1 else 0)
            for low, high in ((y0, light[1]), *(((light[1], light[3]),) if k in (0, n - 1) else ()), (light[3], y1)) if light else ((y0, y1),):  # in three pieces, to follow a leaf that has settled
                _facing(b, [(a, low, back), (c, low, back), (c, high, back), (a, high, back)], inwards, (zero, one)[k % 2])
        hole = (light[0] - 0.008, light[1] - 0.008, light[2] + 0.008, light[3] + 0.008) if light else None  # clear of the pane
        for a, low, c, high in ((x0, y0, x1, hole[1]), (x0, hole[3], x1, y1), (x0, hole[1], hole[0], hole[3]), (hole[2], hole[1], x1, hole[3])) if light else ((x0, y0, x1, y1),):
            _facing(b, [(a, low, back + 0.004), (c, low, back + 0.004), (c, high, back + 0.004), (a, high, back + 0.004)], (0, 0, 1), DARK[2])  # behind the joints, seen from outside and from within
            _facing(b, [(a, low, back + 0.002), (c, low, back + 0.002), (c, high, back + 0.002), (a, high, back + 0.002)], inwards, DARK[2])
        if light:
            lx0, ly0, lx1, ly1 = light
            for toward, (xa, ya), (xb, yb) in (((1, 0, 0), (lx0, ly0), (lx0, ly1)), ((-1, 0, 0), (lx1, ly0), (lx1, ly1)), ((0, 1, 0), (lx0, ly0), (lx1, ly0)), ((0, -1, 0), (lx0, ly1), (lx1, ly1))):
                _facing(b, [(xa, ya, back), (xb, yb, back), (xb, yb, front - 0.004), (xa, ya, front - 0.004)], toward, zero)
            b.card([(lx1 - 0.005, ly0 + 0.005, back + 0.001), (lx0 + 0.005, ly0 + 0.005, back + 0.001), (lx0 + 0.005, ly1 - 0.005, back + 0.001), (lx1 - 0.005, ly1 - 0.005, back + 0.001)], "TrimJoinery:glassLace")
            m = (lx0 + lx1) / 2
            _facing(b, [(m - 0.011, ly0, back - 0.006), (m + 0.011, ly0, back - 0.006), (m + 0.011, ly1, back - 0.006), (m - 0.011, ly1, back - 0.006)], inwards, zero)
            for side in (-1, 1):
                x = m + side * 0.011
                _facing(b, [(x, ly0, back - 0.006), (x, ly1, back - 0.006), (x, ly1, back + 0.001), (x, ly0, back + 0.001)], (side, 0, 0), zero)
        rails = (y0 + 0.20, y0 + (y1 - y0) * 0.50, y1 - 0.16)
        for y in rails:
            b.box(((x0 + x1) / 2, y, back - 0.010), (x1 - x0 - 0.09, 0.11, 0.020), one, bevel=0.004)
        b.beam((near + way * 0.10, rails[0] + 0.06, back - 0.008), (far - way * 0.10, rails[1] - 0.06, back - 0.008), 0.09, 0.016, one, up=(0, 0, 1))
        hx, hy = far - way * 0.07, y0 + 0.98
        b.tube((hx, hy, back), (hx, hy, back - 0.045), 0.009, "TrimJoinery:iron", sides=6)
        b.tube((hx + way * 0.02, hy, back - 0.045), (hx - way * 0.10, hy, back - 0.045), 0.009, "TrimJoinery:iron", sides=6)


def hall(b: Builder, x0: float, x1: float, y0: float, y1: float, z: float, side: float = 0.30, deep: float = 2.0, sill: float = 0.13):
    """What one sees behind an open door: a short dark hall with a boarded floor, panelled walls and the closed door of a room at its end. `x0`, `x1`:
    the opening; `z`: the back of its frame. It stands inside the house, `side` metres wider than the opening so that the leaf finds room. `sill`: how far
    the threshold reaches out from there."""
    a, c, low, high, end = x0 - side, x1 + side, y0 - 0.012, y1 + 0.06, z - deep
    with b.part(HALL):
        b.box(((x0 + x1) / 2, y0 - 0.025, z + sill / 2 - 0.01), (x1 - x0 + 0.10, 0.056, sill + 0.02), HEWN, bevel=0.004)  # the threshold
        for k in range(8):  # the walls: upright boards, the light falling off towards the end
            za, zb = z - deep * k / 8, z - deep * (k + 1) / 8
            tone = DARK[(k * 2 + 1) % 3]
            _facing(b, [(a, low, za), (a, low, zb), (a, high, zb), (a, high, za)], (1, 0, 0), tone)
            _facing(b, [(c, low, za), (c, low, zb), (c, high, zb), (c, high, za)], (-1, 0, 0), DARK[(k * 2 + 2) % 3])
        n = max(5, round((c - a) / 0.22))
        for k in range(n):
            p, q = a + (c - a) * k / n, a + (c - a) * (k + 1) / n
            _facing(b, [(p, low, z), (q, low, z), (q, low, end), (p, low, end)], (0, 1, 0), HEWN)
            _facing(b, [(p, low, end), (q, low, end), (q, high, end), (p, high, end)], (0, 0, 1), DARK[(k * 2) % 3])
        _facing(b, [(a, high, z), (c, high, z), (c, high, end), (a, high, end)], (0, -1, 0), DARK[2])
        for p in (a, c):  # the skirting
            b.box((p + (0.010 if p == a else -0.010), low + 0.06, z - deep / 2), (0.020, 0.12, deep - 0.01), DARK[2])
        m, half, top = (x0 + x1) / 2, 0.41, min(low + 1.98, high - 0.12)
        with b.push((0, 0, end)):  # the room's door
            for p in (m - half - 0.045, m + half + 0.045):
                member(b, p - 0.045, low, p + 0.045, top + 0.09, 0.0, 0.045, HEWN, 0.006)
            member(b, m - half, top, m + half, top + 0.09, 0.0, 0.045, HEWN, 0.006)
            for k in range(4):
                p = m - half + 2 * half * k / 4
                member(b, p + 0.002, low + 0.01, p + half / 2 - 0.002, top - 0.004, 0.0, 0.022, "TrimTimber:brown0", 0.004, sides="lr")
            for y in (low + 0.22, low + 1.0, top - 0.20):
                member(b, m - half + 0.02, y - 0.055, m + half - 0.02, y + 0.055, 0.020, 0.042, HEWN, 0.004)
            b.tube((m + half - 0.09, low + 1.02, 0.03), (m + half - 0.09, low + 1.02, 0.085), 0.010, "TrimJoinery:iron", sides=6)
        rail = low + 1.62  # a coat rail
        b.box((c - 0.012, rail, z - deep * 0.60), (0.024, 0.09, deep * 0.55), HEWN, bevel=0.004)
        for k in range(4):
            q = z - deep * (0.40 + 0.13 * k)
            b.tube((c - 0.02, rail, q), (c - 0.085, rail + 0.03, q), 0.008, "TrimJoinery:iron", sides=5)


class Roof:
    """A gable roof with its ridge along Z: the geometry every roof part below shares."""

    def __init__(self, ridge: float, pitch: float, half_width: float, z0: float, z1: float):
        self.ridge, self.pitch, self.hx, self.z0, self.z1 = ridge, math.radians(pitch), half_width, z0, z1
        self.slope = math.tan(self.pitch)
        self.sides = (-1, 1)  # a roof that falls one way has only +1: its `ridge` is its high edge
        self.length = half_width / math.cos(self.pitch)  # down the slope, ridge to eave

    def y(self, x: float) -> float:
        """The top of the boarding at x: shingles lie on it, rafters hang under it."""
        return self.ridge - abs(x) * self.slope

    def at(self, side: int, s: float, z: float, lift: float = 0.0):
        """The point `s` metres down one slope from the ridge, `lift` above the boarding."""
        c, n = math.cos(self.pitch), math.sin(self.pitch)
        return (side * (s * c + lift * n), self.ridge - s * n + lift * c, z)


def _loose_shingle(b: Builder, roof: Roof, side: int, s: float, z: float, rng: random.Random):
    """One shingle that has slipped or warped: it stands a finger's width off the roof and throws its own shadow."""
    w, length, turn, rise = rng.uniform(0.075, 0.13), rng.uniform(0.20, 0.30), rng.uniform(-0.16, 0.16), rng.uniform(0.024, 0.052)
    row, u0 = rng.randrange(SHINGLE_ROWS - SHINGLE_DAMP), rng.random()
    v1, v0 = 1 - (row + 0.03) / SHINGLE_ROWS, 1 - (row + 0.88) / SHINGLE_ROWS
    at = lambda along, across, up: roof.at(side, s + along * math.cos(turn) - across * math.sin(turn), z + along * math.sin(turn) + across * math.cos(turn), up)  # noqa: E731
    h = w / 2
    top = [at(0, -h, 0.026), at(0, h, 0.026), at(length, h, rise + 0.012), at(length, -h, rise + 0.012)]
    low = [at(length, h, rise), at(length, -h, rise), at(0, h, 0.014), at(0, -h, 0.014)]
    verts = [b.bm.verts.new(_blender(b, p)) for p in top + low]
    du = w / 2.4
    for ring, uvs in (([0, 1, 2, 3], [(u0, v1), (u0 + du, v1), (u0 + du, v0), (u0, v0)]), ([3, 2, 4, 5], [(u0, v0 + 0.008), (u0 + du, v0 + 0.008), (u0 + du, v0), (u0, v0)]),
                      ([1, 6, 4, 2], [(u0, v1), (u0 + 0.006, v1), (u0 + 0.006, v0), (u0, v0)]), ([0, 3, 5, 7], [(u0, v1), (u0, v0), (u0 + 0.006, v0), (u0 + 0.006, v1)])):
        if side < 0:
            ring, uvs = ring[::-1], uvs[::-1]
        face = b.bm.faces.new([verts[i] for i in ring])
        b._paint([face], "ShingleRoof")
        b._set_uv(face, {verts[i]: c for i, c in zip(ring, uvs)})


def shingles(b: Builder, roof: Roof, rng: random.Random, over: float = 0.05, covered: bool = False, piece: float = 0.46, ridge_boards: bool = True):
    """Courses of split shingles. The map draws each shingle, ragged and lifted; the geometry gives a course its step and its
    uneven line, single shingles along the eave where they show against the sky, and a few that have worked loose.

    Each course takes its own row of the map at its own offset, so nothing repeats up the roof; the lowest courses take the
    damp, mossy rows. `covered`: under snow only the four courses at the eave are laid. A `piece` of a metre or more is for
    scenery: long runs, and no single shingles along the eave. `ridge_boards` off is for a roof under snow, whose thin edge over the
    gable their ends would pierce.
    """
    courses = math.ceil((roof.length + over) / COURSE)
    run = roof.z1 - roof.z0
    for side in roof.sides:
        if not covered:  # dark under the shingles: they lie unevenly, and between two of them one could look into the house
            b.poly([roof.at(side, 0.0, roof.z0 + 0.02, 0.003), roof.at(side, 0.0, roof.z1 - 0.02, 0.003), roof.at(side, roof.length, roof.z1 - 0.02, 0.003), roof.at(side, roof.length, roof.z0 + 0.02, 0.003)][::side], DARK[2])
        last = [0, 0]
        for c in range(max(0, courses - 4) if covered else 0, courses):
            s0, s1 = c * COURSE, min((c + 1) * COURSE, roof.length + over)
            damp = SHINGLE_ROWS - SHINGLE_DAMP
            wet = c >= courses - SHINGLE_DAMP and courses > 6
            row = damp + (c + courses) % SHINGLE_DAMP if wet else rng.choice([r for r in range(damp) if r not in last])
            last = [last[1], row]
            shift = rng.random()
            v1, v0 = 1 - (row + 0.01) / SHINGLE_ROWS, 1 - (row + 0.995 * (s1 - s0) / COURSE) / SHINGLE_ROWS
            u = lambda z, side=side, shift=shift: z / 2.4 * side + shift  # noqa: E731
            eave = c == courses - 1 and piece < 1.0
            size = 0.145 if eave else piece
            parts = max(4, round(run / size))
            edges = [roof.z0 + run * k / parts + (rng.uniform(-0.3, 0.3) * size if 0 < k < parts else 0.0) for k in range(parts + 1)]
            for za, zb in zip(edges, edges[1:]):
                butt = 0.017 + rng.uniform(-0.004, 0.007) + (0.014 if eave else 0.0)
                # Courses were laid by eye: their lines wander a little up and down across the roof.
                wander = 0.0 if eave else 0.016 * ripple((za + zb) * 0.35, c * 1.7, side * 2.0)
                foot = s1 + wander + (rng.uniform(-0.028, 0.026) if eave else rng.uniform(-0.014, 0.016))
                skew, lift = rng.uniform(-0.009, 0.009), rng.uniform(-0.004, 0.006)
                back = max(0.0, s0 - 0.055)  # the lap covers how far the course above can stop short
                top = [roof.at(side, back, za, 0.004), roof.at(side, back, zb, 0.004), roof.at(side, foot + skew, zb, butt + lift), roof.at(side, foot - skew, za, butt)]
                low = [roof.at(side, foot - skew, za, 0.0), roof.at(side, foot + skew, zb, 0.0)]
                verts = [b.bm.verts.new(_blender(b, p)) for p in top + low]
                quads = [([0, 1, 2, 3], [(u(za), v1), (u(zb), v1), (u(zb), v0), (u(za), v0)]), ([3, 2, 5, 4], [(u(za), v0 + 0.010), (u(zb), v0 + 0.010), (u(zb), v0 + 0.004), (u(za), v0 + 0.004)])]
                if za == roof.z0 or eave:  # the exposed ends: at the rakes, and between the single shingles of the eave
                    quads.append(([0, 3, 4], [(u(za), v1), (u(za) + 0.01, v0), (u(za), v0)]))
                if zb == roof.z1 or eave:
                    quads.append(([1, 5, 2], [(u(zb), v1), (u(zb), v0), (u(zb) + 0.01, v0)]))
                for ring, uvs in quads:
                    if side < 0:
                        ring, uvs = ring[::-1], uvs[::-1]
                    face = b.bm.faces.new([verts[i] for i in ring])
                    b._paint([face], "ShingleRoof")
                    b._set_uv(face, {verts[i]: t for i, t in zip(ring, uvs)})
        if not covered:
            for _ in range(max(3, round(roof.length * run / 4.5))):
                _loose_shingle(b, roof, side, rng.uniform(0.8, max(0.9, roof.length - 0.5)), rng.uniform(roof.z0 + 0.3, roof.z1 - 0.3), rng)
    if len(roof.sides) == 1 or not ridge_boards:
        return
    # The ridge: two boards nailed over the last course, the weather side lapping the lee.
    for side, reach in ((-1, 0.17), (1, 0.15)):
        a, c = roof.at(side, -0.012, roof.z0 - 0.02, 0.060), roof.at(side, reach, roof.z0 - 0.02, 0.040)
        b.plate([a, c, (c[0], c[1], roof.z1 + 0.02), (a[0], a[1], roof.z1 + 0.02)][:: side], (side * math.sin(roof.pitch), math.cos(roof.pitch), 0), 0.024, rng.choice(GREY), bevel=0.004)


def roof_frame(b: Builder, roof: Roof, half_wall: float, zw0: float, zw1: float, rng: random.Random, purlins=(0.0, 0.5, 0.97), rafter: float = 0.78, bevel: float = 0.007):
    """What shows of the roof from below: soffit boards, rafter tails, purlins with carved heads, barge boards."""
    # Boarding, laid along the eaves; only the overhang can be seen, but it also closes the roof from below.
    n = math.ceil(roof.length / 0.24)
    for side in roof.sides:
        for k in range(n):
            s0, s1 = roof.length * k / n + 0.002, roof.length * (k + 1) / n - 0.002
            pts = [roof.at(side, s0, roof.z0 + 0.03, 0.0), roof.at(side, s1, roof.z0 + 0.03, 0.0), roof.at(side, s1, roof.z1 - 0.03, 0.0), roof.at(side, s0, roof.z1 - 0.03, 0.0)]
            b.poly(pts[::side], rng.choice(DARK))
        pts = [roof.at(side, 0.0, roof.z0 + 0.035, 0.006), roof.at(side, roof.length, roof.z0 + 0.035, 0.006), roof.at(side, roof.length, roof.z1 - 0.035, 0.006), roof.at(side, 0.0, roof.z1 - 0.035, 0.006)]
        b.poly(pts[::side], DARK[2])  # no sky between the boards
        # Rafter tails outside the wall line, with a sawn-back lower corner.
        count = max(2, round((roof.z1 - roof.z0 - 0.5) / rafter))
        wall_s = (half_wall - 0.06) / math.cos(roof.pitch)
        for k in range(count + 1):
            z = roof.z0 + 0.25 + (roof.z1 - roof.z0 - 0.5) * k / count
            outside = z < zw0 or z > zw1
            s0 = 0.05 if outside else wall_s
            s1 = roof.length - 0.09
            h, w = 0.13, 0.095
            outline = [roof.at(side, s0, z - w / 2, -0.004), roof.at(side, s1, z - w / 2, -0.004), roof.at(side, s1, z - w / 2, -0.06), roof.at(side, s1 - 0.10, z - w / 2, -h), roof.at(side, s0, z - w / 2, -h)]
            b.plate(outline, (0, 0, 1), w, HEWN, bevel=bevel)
    # Purlins carry the rafters out over both gables; the heads are cut to an ogee.
    for fraction in purlins:
        for side in (roof.sides if fraction > 0 else (1,)):
            x = side * half_wall * fraction
            y = roof.y(x) - 0.135 / math.cos(roof.pitch) - (0.02 if fraction else 0.04)
            for zw, ze, out in ((zw1 - 0.05, roof.z1 - 0.16, 1), (zw0 + 0.05, roof.z0 + 0.16, -1)):
                if abs(ze - zw) < 0.15:
                    continue
                w, h = 0.15, 0.20
                head = [(ze, 0.0), (ze, -h * 0.34), (ze - out * 0.05, -h * 0.42), (ze - out * 0.07, -h * 0.66), (ze - out * 0.15, -h * 0.80), (ze - out * 0.20, -h)]
                outline = [(x - w / 2, y, zw)] + [(x - w / 2, y + py, pz) for pz, py in head] + [(x - w / 2, y - h, zw)]
                b.plate(outline, (1, 0, 0), w, HEWN, bevel=min(0.008, bevel * 2))
    # Barge boards: two lapped boards per rake, the outer with a chamfered foot.
    for z, out in ((roof.z1 - 0.02, 1), (roof.z0 + 0.02, -1)):
        for side in roof.sides:
            for depth, drop, thick, lift in ((0.0, 0.215, 0.028, 0.012), (0.028, 0.115, 0.024, 0.016)):
                zz = z + out * depth
                foot = roof.length + 0.01
                outline = [roof.at(side, 0.0, zz, lift), roof.at(side, foot, zz, lift), roof.at(side, foot + 0.015, zz, -drop * 0.55), roof.at(side, foot - 0.05, zz, -drop)]
                a = roof.at(side, 0.0, zz, -drop)
                outline.append((0.0, a[1] - 0.0, zz))
                outline[0] = (0.0, outline[0][1], zz)
                b.plate(outline, (0, 0, out), thick, DARK[1] if depth else DARK[0], bevel=min(0.005, bevel))


def lean_to(b: Builder, x0: float, x1: float, y: float, reach: float, drop: float, rng: random.Random, snow: float = 0.0, braces: int = 2, seed: float = 1.0):
    """A shingled canopy on a wall's frame from x0 to x1: rafters on knee braces, boarding, courses of shingles, and `snow` metres on top."""
    width = x1 - x0
    for k in range(braces):
        x = x0 + 0.12 + (width - 0.24) * k / max(1, braces - 1)
        b.beam((x, y - 0.075, 0.0), (x, y - drop * 0.96 - 0.055, reach * 0.96), 0.09, 0.07, HEWN, bevel=0.007)
        b.beam((x, y - drop - 0.42, 0.02), (x, y - drop * 0.72 - 0.10, reach * 0.66), 0.065, 0.06, HEWN, bevel=0.007)
    b.beam((x0 - 0.02, y - drop * 0.92 - 0.045, reach * 0.90), (x1 + 0.02, y - drop * 0.92 - 0.045, reach * 0.90), 0.08, 0.08, HEWN, bevel=0.008)
    with b.push(((x0 + x1) / 2, 0, 0), yaw=-90):
        roof = Roof(ridge=y, pitch=math.degrees(math.atan2(drop, reach)), half_width=reach, z0=-width / 2 - 0.05, z1=width / 2 + 0.05)
        roof.sides = (1,)
        n = max(3, round(roof.length / 0.2))
        for k in range(n):
            s0, s1 = roof.length * k / n, roof.length * (k + 1) / n
            b.poly([roof.at(1, s0, roof.z0 + 0.03, -0.002), roof.at(1, s1, roof.z0 + 0.03, -0.002), roof.at(1, s1, roof.z1 - 0.03, -0.002), roof.at(1, s0, roof.z1 - 0.03, -0.002)], rng.choice(DARK))
        shingles(b, roof, rng, over=0.04, covered=snow > 0)
    if snow:
        snow_cap(b, x0 - 0.05, x1 + 0.05, 0.02, reach + 0.05, y + 0.02, snow, seed, tilt=-drop / reach, n=9)


def snow_guard(b: Builder, roof: Roof, s: float, rng: random.Random):
    """A pole on iron hooks above the eave that keeps the roof's snow off the queue."""
    for side in (-1, 1):
        a, c = roof.at(side, s, roof.z0 + 0.25, 0.115), roof.at(side, s, roof.z1 - 0.25, 0.115)
        b.tube(a, c, 0.055, GREY[0], sides=9, radius_b=0.045)
        n = max(2, round((roof.z1 - roof.z0) / 2.0))
        for k in range(n):
            z = roof.z0 + 0.6 + (roof.z1 - roof.z0 - 1.2) * k / (n - 1)
            p = [roof.at(side, s - 0.22, z, 0.05), roof.at(side, s + 0.062, z, 0.05), roof.at(side, s + 0.066, z, 0.19)]
            b.pipe(p, 0.009, "TrimJoinery:iron", sides=5, bend=0.03, steps=2)


def chimney(b: Builder, x: float, z: float, foot: float, top: float, size: float = 0.56):
    """A rendered stack with a zinc apron, a stone corbel and a slab hood on four piers, sooted inside."""
    h = size / 2
    b.box((x, foot + 0.09, z), (size + 0.16, 0.30, size + 0.16), "TrimJoinery:zinc", bevel=0.05)
    shaft = top - 0.34
    for yaw in (0, 90, 180, 270):
        with b.push((x, 0, z), yaw):
            verts = [(-h, foot, h), (h, foot, h), (h, shaft, h), (-h, shaft, h)]
            vs = [b.bm.verts.new(_blender(b, p)) for p in verts]
            f = b.bm.faces.new(vs)
            b._paint([f], "LimeRender")
            b._set_uv(f, dict(zip(vs, ((0.1, 0.62), (0.1 + size / 2, 0.62), (0.1 + size / 2, 0.98), (0.1, 0.98)))))
    b.box((x, shaft + 0.03, z), (size + 0.14, 0.075, size + 0.14), "RubbleStone", bevel=0.018)
    for sx in (-1, 1):
        for sz in (-1, 1):
            b.box((x + sx * (h - 0.06), shaft + 0.155, z + sz * (h - 0.06)), (0.12, 0.18, 0.12), "RubbleStone", bevel=0.012)
    b.box((x, shaft + 0.10, z), (size - 0.16, 0.10, size - 0.16), "BlackRubber")
    b.box((x, shaft + 0.275, z), (size + 0.20, 0.07, size + 0.20), "RubbleStone", bevel=0.022)


def lamp(b: Builder, x: float, y: float, reach: float = 0.42):
    """An enamelled gooseneck lamp on a wall frame."""
    b.lathe((x, y, 0.0), (0, 0, 1), [(0.05, 0.0), (0.05, 0.012), (0.02, 0.022), (0.0, 0.022)], "TrimJoinery:iron", segments=10)
    b.pipe([(x, y, 0.01), (x, y + 0.02, reach * 0.35), (x, y + 0.17, reach * 0.65), (x, y + 0.10, reach), (x, y + 0.0, reach)], 0.011, "TrimJoinery:iron", sides=5, bend=0.09, steps=2)
    b.lathe((x, y, reach), (0, -1, 0), [(0.0, -0.045), (0.03, -0.04), (0.038, 0.0), (0.075, 0.022), (0.155, 0.075), (0.165, 0.10)], "TrimJoinery:green0", segments=14)
    b.lathe((x, y, reach), (0, -1, 0), [(0.163, 0.099), (0.10, 0.045), (0.035, 0.03), (0.0, 0.03)], "TrimJoinery:white", segments=14)
    b.lathe((x, y, reach), (0, -1, 0), [(0.022, 0.03), (0.034, 0.07), (0.026, 0.105), (0.0, 0.118)], "TrimJoinery:white", segments=8)


def bench(b: Builder, x: float, y: float, z: float, length: float, rng: random.Random, below: float | None = None):
    """A settle against a wall: two seat boards worn round in front, a slatted back pegged to weathered posts, and splayed plank
    ends that reach `below` the ground's level."""
    below = FOUNDATION if below is None else below
    b.approach("bench", (x + 0.15, y + 0.56, z + 0.46), (x + length - 0.15, y + 1.50, z + 1.55))
    middle = x + length / 2
    supports = (x + 0.16, x + length - 0.16)
    for k, (deep, edge) in enumerate(((0.176, 0.009), (0.184, 0.017))):  # the front board's edge has been sat on for thirty winters
        plank(b, (middle, y + 0.445, z + 0.148 + k * 0.190), (length + 0.02 * k, 0.044, deep), GREY[k], rng, bevel=edge)
        for sx in supports:
            for dz in (-0.045, 0.045):
                bolt(b, (sx + rng.uniform(-0.006, 0.006), y + 0.4675, z + 0.148 + k * 0.190 + dz), (0, 1, 0))
    for k, up in enumerate((0.66, 0.84)):
        plank(b, (middle, y + up, z + 0.034), (length - 0.02 * k, rng.uniform(0.105, 0.125), 0.030), rng.choice(GREY), rng, bevel=0.010)
        for sx in supports:
            for dy in (-0.028, 0.028):
                bolt(b, (sx, y + up + dy, z + 0.050), (0, 0, 1), 0.009)
    for sx in supports:
        b.plate([(sx - 0.025, y - below, z + 0.03), (sx - 0.025, y - below, z + 0.40), (sx - 0.025, y, z + 0.40), (sx - 0.025, y + 0.424, z + 0.34), (sx - 0.025, y + 0.424, z + 0.03)], (1, 0, 0), 0.05, GREY[1], bevel=0.009)
        faces = b.box((sx, y + 0.70, z + 0.004), (0.072, 0.56, 0.040), HEWN, bevel=0.010)
        end_grain(b, [faces[3]], rng)


def firewood(b: Builder, x: float, y: float, z: float, length: float, height: float, rng: random.Random, depth: float = 0.36, r: float = 0.075):
    """Split logs about 2 `r` thick stacked under an eave, sawn ends out, between two leaning stakes."""
    b.box((x + length / 2, (y - FOUNDATION) / 2, z + depth / 2), (length + 0.06, y + FOUNDATION, depth - 0.02), "RubbleStone", bevel=0.02)  # what it stands on
    row, up = 0, y + r * 0.9
    while up < y + height:
        cx = x + r + (r if row % 2 else 0)
        while cx < x + length - r * 0.6:
            size = r * rng.uniform(0.78, 1.08)
            turn = rng.uniform(0, math.tau)
            sides = rng.choice((3, 4, 5, 5))
            outline = [(cx + math.cos(turn + math.tau * k / sides) * size * 1.08, up + math.sin(turn + math.tau * k / sides) * size, z) for k in range(sides)]
            push = rng.uniform(-0.03, 0.035)
            b.plate([(px, py, pz + push) for px, py, pz in outline], (0, 0, 1), depth, rng.choice(("TrimTimber:brown0", "TrimTimber:grey0", HEWN)), cap_material="TrimTimber:end")
            cx += 2 * r * rng.uniform(0.92, 1.04)
        row += 1
        up += r * 1.62
    for sx, lean in ((x - 0.05, -0.05), (x + length + 0.03, 0.05)):
        b.tube((sx, y - FOUNDATION, z + depth * 0.6), (sx + lean, y + height + 0.18, z + depth * 0.6), 0.035, GREY[1], sides=7, radius_b=0.028)


# --- snow -----------------------------------------------------------------------------------------


def sill_snow(b: Builder, x0: float, x1: float, y: float, seed: float, depth: float = 0.075, reveal: float = 0.13):
    """Snow on the sill `casement` puts under an opening from x0 to x1 whose lower edge is at y; it lies on the sill's own slope."""
    snow_cap(b, x0 - 0.11, x1 + 0.11, 0.055 - reveal, 0.085, y + 0.036 - 0.045 + 0.004, depth, seed, tilt=-0.030 / (reveal + 0.055), n=5)


def run_out(q: float) -> float:
    """How snow falls away from 1 at q = 0 to nothing at q = 1: level at both ends and gently curved, so its edge meets the
    ground without a line. What tapers off steeper than this shows a hard rim in low sun."""
    q = min(1.0, max(0.0, q))
    return 1 - q**3 * (10 - 15 * q + 6 * q * q)


RIM = 0.007  # how far the run-out lies below the pivot's ground where it ends
# Past the run-out the ground may lie lower than at the pivot: the rim bends down like the side of a drift (share of the way, depth).
SKIRT = ((0.30, 0.035), (0.62, 0.180), (0.88, 0.480))


def snow_bank(b: Builder, rect, limit, height, seed: float, step: float = 0.42, rows: int = 11, below: float | None = None, hollow: float = 0.34):
    """Snow against a building, soft: a `hollow` the wind keeps open at the wall, a rounded crest, a long run-out to the ground.

    `rect` and `limit` are (x0, z0, x1, z1), the walls
    and the ground to stay inside; `height(side, x)` is the snow's height in that wall's frame, near 0 where people keep it clear. The heights
    are smoothed along the wall and the crest wanders, so no crease runs across the bank. It is one piece round all corners
    and bends down below the pivot's level at its rim, for ground that falls away: four more rows than the `rows` - 3 above the ground.
    """
    x0, z0, x1, z1 = rect
    deep = below if below is not None else STEEPEST * math.hypot(max(map(abs, limit[::2])), max(map(abs, limit[1::2]))) + 0.05  # the lowest ground at a corner of `limit`
    sides = [("front", (x0, z1), (1, 0), (0, 1), x1 - x0), ("right", (x1, z1), (0, -1), (1, 0), z1 - z0), ("back", (x1, z0), (-1, 0), (0, -1), x1 - x0), ("left", (x0, z0), (0, 1), (-1, 0), z1 - z0)]
    foot = []  # (wall point, outward direction, wanted height, the distance walked)
    walked = 0.0
    for k, (name, origin, along, out, length) in enumerate(sides):
        n = max(3, round(length / step))
        for i in range(n + 1):
            d = length * i / n
            foot.append(((origin[0] + along[0] * d, origin[1] + along[1] * d), out, height(name, d), walked + d))
        walked += length
        after = sides[(k + 1) % 4]
        corner = foot[-1][0]
        for i in range(1, 6):
            t = math.pi / 2 * i / 6
            turn = (out[0] * math.cos(t) + after[3][0] * math.sin(t), out[1] * math.cos(t) + after[3][1] * math.sin(t))
            foot.append((corner, turn, 0.5 * (height(name, length) + height(after[0], 0.0)), walked))
    total = walked

    def soft(at: float) -> float:
        weight = level = 0.0
        for _, _, h, s in foot:
            gap = abs((s - at + total / 2) % total - total / 2)
            w = math.exp(-((gap / 0.62) ** 2))
            weight, level = weight + w, level + w * h
        return level / weight

    levels = [soft(s) for *_, s in foot]
    heap = rows - 3
    rows = heap + len(SKIRT) + 1

    def point(u: float, v: float):
        k = round(u * len(foot)) % len(foot)
        (px, pz), (nx, nz), _, s = foot[k]
        turn = math.tau * s / total
        wander = ripple(math.cos(turn) * total * 0.10, math.sin(turn) * total * 0.10, seed)
        # An ellipse between the two sides' room at a corner: a square limit would give the bank a pointed tip there.
        wide, deep_ = (limit[2] if nx > 0 else limit[0]) - px, (limit[3] if nz > 0 else limit[1]) - pz
        room = 1.0 / math.hypot(nx / wide if abs(nx) > 1e-6 else 0.0, nz / deep_ if abs(nz) > 1e-6 else 0.0) - 0.02
        # Where the plot leaves a narrow strip the bank stays low, or it would end like a kerb.
        h = min(max(0.015, levels[k] * (1 + 0.30 * wander + 0.25 * wild(s / 1.3, 0.0, seed + 2))), 0.55 * room)
        run = min(room * 0.80, (0.70 + 2.10 * h) * (1 + 0.28 * ripple(math.sin(turn) * total * 0.13, math.cos(turn) * total * 0.13, seed + 5)))
        row = round(v * rows)
        if row > heap:
            share, depth = (*SKIRT, (1.0, deep))[row - heap - 1]
            r = run + (min(room, run + 0.9) - run) * share if row < rows else room
            return (px + nx * r, -depth, pz + nz * r)
        q = (row / heap) ** 1.05
        r = run * q
        shape = run_out(q) * (1 - hollow * math.exp(-((r / 0.17) ** 2)))  # the hollow at the wall
        # Lumps from what fell off the roof, none at the rim.
        y = h * shape * (1 + 0.20 * wild((px + nx * r) / 0.42, (pz + nz * r) / 0.42, seed) + 0.10 * wild((px + nx * r) / 0.16, (pz + nz * r) / 0.16, seed + 1)) - RIM * q**3
        return (px + nx * r, y, pz + nz * r)

    def along(u: float, v: float) -> float:
        """The way from the wall over the bank, so the snow's grain keeps its size where the bank falls steeply."""
        k = round(u * len(foot)) % len(foot)
        at = [point(k / len(foot), j / rows) for j in range(round(v * rows) + 1)]
        return sum(math.dist(p, q) for p, q in zip(at, at[1:]))

    b.sheet(point, len(foot), rows, SNOW, facing=(0, 1, 0), uv=lambda u, v: (seed * 0.3 + u * total / 2.0, along(u, v) / 2.0))
def icicles(b: Builder, roof: Roof, rng: random.Random, count: int = 26, longest: float = 0.34):
    """Icicles in groups along the eaves, at most about `count` on each; the snow variant's only transparent-looking part is opaque glass-grey ice."""
    spread = max(1.0, (roof.z1 - roof.z0 - 0.6) / 0.21 / count)
    for side in roof.sides:
        z = roof.z0 + 0.3
        while z < roof.z1 - 0.3:
            size = rng.uniform(0.25, 1.0) ** 1.4 * longest
            p = roof.at(side, roof.length + 0.055, z, 0.0)
            b.tube((p[0], p[1] + 0.02, p[2]), (p[0] + rng.uniform(-0.006, 0.006), p[1] - size, p[2]), 0.006 + 0.028 * size, "Ice", sides=5, radius_b=0.0015, caps=False)
            z += spread * rng.choice((0.06, 0.09, 0.13, 0.22, 0.55))
