"""The 1950s Alpine building kit at the quality bar (#2147): stone plinth, limewashed walls with real
window reveals, board-and-batten gables, a coursed shingle roof on visible rafters and purlins,
casement windows with shutters, doors, chimneys, and the snow that lies on all of it.

Every function draws into a kestrel_art.Builder(finish=True) in its current frame, in engine space
(metres, +Y up). Walls are given by the line they stand on, so one function serves all four sides:
`Wall(b, origin, yaw, length)` puts a frame at the wall's left end (seen from outside), +X along it
to the right, +Y up and +Z outwards.

kestrel_building_parts.py is the first set's kit; new buildings use this one.
"""

from __future__ import annotations

import math
import random

from kestrel_art import Builder

COURSE = 0.2  # metres of shingle showing per course; ShingleRoof has twelve in its 2.4 m
DARK = ("TrimTimber:dark0", "TrimTimber:dark1", "TrimTimber:dark2")
GREY = ("TrimTimber:grey0", "TrimTimber:grey1")
HEWN = "TrimTimber:hewn"
SNOW = "SnowSettled"
# The game puts a building at the ground height under its middle, on slopes up to 18 degrees, and does not level the
# ground. Whatever stands on the ground therefore reaches this far below it, so no wall, post or step ends in the air:
# the ticket office's farthest foot, a plinth corner, is 5.4 m from the middle, and 5.4 x tan 18 is 1.76 m.
STEEPEST = math.tan(math.radians(18.0))
FOUNDATION = 1.8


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


def plinth(b: Builder, width: float, depth: float, top: float, below: float = FOUNDATION, batter: float = 0.096, seed: int = 1):
    """A rubble plinth whose faces bulge and lean out by `batter` per metre down to its foundation, under a rough mortar ledge."""
    hx, hz = width / 2, depth / 2
    sides = [((-hx, 0, hz), 0, width), ((hx, 0, hz), 90, depth), ((hx, 0, -hz), 180, width), ((-hx, 0, -hz), 270, depth)]
    for index, (origin, yaw, length) in enumerate(sides):
        with Wall(b, origin, yaw, length):
            nu, nv = max(2, round(length / 0.32)), max(3, round((top + below) / 0.32))

            def point(u, v, length=length, index=index):
                y = -below + (top + below) * v
                lean = batter * (top - y)
                rough = 0.022 * ripple(u * length * 2.4 + index * 7, y * 4.0, seed) * (1 if 0 < u < 1 else 0)
                x = u * length + lean * (2 * u - 1)
                return (x, y, lean + rough)

            shift = 0.37 * index
            b.sheet(point, nu, nv, "RubbleStone", facing=(0, 0, 1), uv=lambda u, v, length=length, shift=shift: ((u * length + shift) / 2.0, (-below + (top + below) * v) / 2.0))

            def ledge(u, v, length=length):
                return (u * length, top + 0.012 * v, 0.012 * (1 - v) - 0.13 * v)

            b.sheet(ledge, nu, 1, "RubbleStone", facing=(0, 1, 0), uv=lambda u, v, length=length: (u * length / 2.0, 0.9 + 0.06 * v))


def rendered_wall(b: Builder, wall: Wall, y0: float, y1: float, openings=(), reveal: float = 0.13, foot: float = 0.0):
    """Limewashed render around `openings` (x0, y0, x1, y1), whose reveals turn `reveal` into the wall.

    V of LimeRender spans one storey from `foot`, so the splash zone always meets the ground.
    """
    xs = sorted({0.0, wall.length, *(v for o in openings for v in (o[0], o[2]))})
    ys = sorted({y0, y1, *(v for o in openings for v in (o[1], o[3]))})
    uv = lambda p: (p[0] / 2.0, min(0.998, max(0.002, (p[1] - foot) / 3.0)))  # noqa: E731
    offset = wall.origin[0] * 0.31 + wall.origin[2] * 0.17

    def quad(points, coords=None):
        verts = [b.bm.verts.new(_blender(b, p)) for p in points]
        face = b.bm.faces.new(verts if coords is None else verts[::-1])  # reveals are listed from their back
        b._paint([face], "LimeRender")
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
            if run and (not solid or yb == ys[-1]):
                quad([(xa, run[0], 0), (xb, run[0], 0), (xb, run[1], 0), (xa, run[1], 0)])
                run = None
    for x0, ya, x1, yb in openings:
        d = -reveal
        quad([(x0, ya, 0), (x0, yb, 0), (x0, yb, d), (x0, ya, d)], [(0, .3), (0, .6), (.05, .6), (.05, .3)])
        quad([(x1, yb, 0), (x1, ya, 0), (x1, ya, d), (x1, yb, d)], [(0, .6), (0, .3), (.05, .3), (.05, .6)])
        quad([(x0, yb, 0), (x1, yb, 0), (x1, yb, d), (x0, yb, d)], [(0, .5), (.3, .5), (.3, .55), (0, .55)])
        quad([(x1, ya, 0), (x0, ya, 0), (x0, ya, d), (x1, ya, d)], [(0, .5), (.3, .5), (.3, .55), (0, .55)])


def _blender(b: Builder, p):
    from kestrel_art import to_blender

    return to_blender(b.world(p))


def board_gable(b: Builder, wall: Wall, foot: float, top, rng: random.Random, tones=DARK, board: float = 0.21, openings=(), batten: float = 0.05, tip: float = 0.075):
    """Upright boards with cover battens, their feet cut to points; `top(x)` is the height they run to.

    Each board stands a few millimetres proud or back of its neighbour and takes its own strip of
    the timber sheet, which is what stops a boarded wall from reading as wallpaper.
    """
    n = max(1, round(wall.length / board))
    w = wall.length / n
    # Sheathing behind the boards and a board round each corner, or daylight shows through the joints.
    cuts = sorted({0.0, wall.length / 2, wall.length, *(v for o in openings for v in (o[0], o[2]))})
    for xa, xb in zip(cuts, cuts[1:]):
        start = foot + 0.6 * tip  # behind the points, down over whatever the boards stand on
        for o in [*sorted((o for o in openings if o[0] < (xa + xb) / 2 < o[2]), key=lambda o: o[1]), None]:
            ya, yb = (o[1], o[1]) if o else (top(xa), top(xb))
            if min(ya, yb) - start > 0.01:
                b.poly([(xa, start, 0.001), (xb, start, 0.001), (xb, yb, 0.001), (xa, ya, 0.001)], DARK[2])
            start = o[3] if o else start
    for xa, xb in ((-0.050, 0.070), (wall.length - 0.070, wall.length + 0.019)):
        y1 = min(top(max(0.0, xa)), top(min(wall.length, xb))) - 0.01
        b.box(((xa + xb) / 2, (foot + tip * 0.9 + y1) / 2, 0.032), (xb - xa, y1 - foot - tip * 0.9, 0.028), rng.choice(tones), bevel=0.004)
    for k in range(n):
        x0, x1 = k * w, (k + 1) * w
        z = 0.022 + rng.uniform(-0.004, 0.004)
        spans = [(foot - rng.uniform(0, 0.012), None)]
        hit = next((o for o in openings if o[0] < (x0 + x1) / 2 < o[2]), None)
        if hit:
            spans = [(spans[0][0], hit[1]), (hit[3], None)]
        for start, end in spans:
            ta, tb = (end, end) if end else (top(x0), top(x1))
            if min(ta, tb) - start < 0.05:
                continue
            m = (x0 + x1) / 2
            gap = 0.003
            pointed = start < foot + 0.001
            low = [(x0 + gap, start + tip, z), (m, start, z), (x1 - gap, start + tip, z)] if pointed else [(x0 + gap, start, z), (x1 - gap, start, z)]
            b.plate(low + [(x1 - gap, tb, z), (x0 + gap, ta, z)], (0, 0, -1), 0.022, rng.choice(tones))
    for k in range(1, n):
        x = k * w + rng.uniform(-0.006, 0.006)
        if any(o[0] - 0.02 < x < o[2] + 0.02 for o in openings):
            continue
        y1 = top(x) - 0.01
        if y1 - foot > 0.12:
            b.box((x, (foot + tip * 0.9 + y1) / 2, 0.032), (batten, y1 - foot - tip * 0.9, 0.024), rng.choice(tones), bevel=0.004)


def casement(b: Builder, x: float, y: float, width: float, height: float, glass: str = "glassLace", rng: random.Random | None = None,
             shutters: bool = True, reveal: float = 0.13, paint: str = "TrimJoinery:cream", shutter: str = "TrimJoinery:green", bars: int = 2, casing: bool = True, sill: bool = True, swing: float = 6.0):
    """A two-leaf casement with its lower left corner at (x, y) in a wall frame.

    The frame sits in the reveal, `bars` glazing bars cross each leaf, and the panes show what is
    behind them (a curtain and a dark room) as one picture across the window.
    """
    rng = rng or random.Random(1)
    d = -reveal
    cx, cy = x + width / 2, y + height / 2
    # What the glass shows sits just behind it; one picture spans both leaves.
    b.card([(x + 0.03, y + 0.03, d + 0.018), (x + width - 0.03, y + 0.03, d + 0.018), (x + width - 0.03, y + height - 0.03, d + 0.018), (x + 0.03, y + height - 0.03, d + 0.018)], f"TrimJoinery:{glass}")
    f = 0.055
    for sx in (x + f / 2, x + width - f / 2):
        b.box((sx, cy, d + 0.035), (f, height, 0.07), paint, bevel=0.006)
    for sy in (y + f / 2, y + height - f / 2):
        b.box((cx, sy, d + 0.033), (width - 2 * f, f, 0.066), paint, bevel=0.006)
    b.box((cx, cy, d + 0.045), (0.075, height - 2 * f, 0.05), paint, bevel=0.006)  # the meeting stiles
    for side in (-1, 1):
        leaf = (width / 2 - f - 0.0375)
        lx = cx + side * (0.0375 + leaf / 2)
        for k in range(bars):
            b.box((lx, y + f + (height - 2 * f) * (k + 1) / (bars + 1), d + 0.034), (leaf, 0.024, 0.026), paint)
    b.box((cx + 0.012, cy, d + 0.076), (0.014, 0.09, 0.012), "TrimJoinery:brass")
    if casing:
        c = 0.10
        for sx in (x - c / 2 + 0.012, x + width + c / 2 - 0.012):
            b.box((sx, cy + 0.01, 0.014), (c, height + 0.04, 0.032), "TrimJoinery:stain", bevel=0.005)
        b.box((cx, y + height + c / 2 - 0.008, 0.018), (width + 2 * c + 0.05, c + 0.01, 0.040), "TrimJoinery:stain", bevel=0.006)
    if sill:
        b.plate([(x - 0.13, y - 0.045, -reveal + 0.05), (x + width + 0.13, y - 0.045, -reveal + 0.05), (x + width + 0.13, y - 0.075, 0.105), (x - 0.13, y - 0.075, 0.105)], (0, 1, 0.16), 0.036, rng.choice(DARK), bevel=0.006)
    if shutters:
        for side in (-1, 1):
            hinge = x - 0.095 if side < 0 else x + width + 0.095
            angle = swing + rng.uniform(-3.0, 4.0)
            with b.push((hinge, 0, 0.052), yaw=-side * angle):
                shutter_leaf(b, side, y - 0.01, width / 2 - 0.005, height + 0.03, shutter, rng)


def shutter_leaf(b: Builder, side: int, y: float, width: float, height: float, paint: str, rng: random.Random):
    """A ledged shutter of three boards on two strap hinges, hinged at x = 0 and folded back outwards."""
    w = width / 3
    for k in range(3):
        cx = side * (w * (k + 0.5))
        b.box((cx, y + height / 2, 0.0), (w - 0.004, height, 0.026), f"{paint}{rng.randrange(2)}", bevel=0.004)
    for up in (0.17, 0.83):
        b.box((side * width / 2, y + height * up, 0.025), (width - 0.05, 0.075, 0.024), f"{paint}0", bevel=0.005)
        # The strap hinge: a tapering bar ending in a round, with its pintle on the wall.
        yh = y + height * up + 0.062
        b.plate([(0, yh - 0.014, 0.014), (side * width * 0.78, yh - 0.007, 0.014), (side * width * 0.84, yh, 0.014), (side * width * 0.78, yh + 0.007, 0.014), (0, yh + 0.014, 0.014)][:: side], (0, 0, 1), 0.006, "TrimJoinery:iron")
        b.tube((0, yh - 0.035, 0.004), (0, yh + 0.035, 0.004), 0.012, "TrimJoinery:iron", sides=6)
    # The heart every shutter carpenter cuts: a dark hole is all it is.
    hx, hy, s = side * width / 2, y + height * 0.60, 0.042
    half = [(0.0, 0.45), (0.10, 0.72), (0.32, 0.92), (0.60, 0.95), (0.86, 0.78), (0.99, 0.48), (0.95, 0.12), (0.72, -0.30), (0.36, -0.72)]
    outline = [(0.0, -1.10)] + [(px, py) for px, py in reversed(half)] + [(-px, py) for px, py in half[1:]]
    b.poly([(hx + px * s, hy + py * s, 0.0142) for px, py in outline], "BlackRubber")


def plank_door(b: Builder, x: float, y: float, width: float, height: float, rng: random.Random, reveal: float = 0.13, paint: str = "TrimJoinery:green", glazed: bool = True):
    """A ledged plank door with a small four-pane light, strap hinges and a wrought handle, in its frame."""
    d = -reveal
    f = 0.075
    for sx in (x + f / 2, x + width - f / 2):
        b.box((sx, y + height / 2, d + 0.05), (f, height, 0.10), "TrimJoinery:stain", bevel=0.008)
    b.box((x + width / 2, y + height - f / 2, d + 0.05), (width - 2 * f, f, 0.10), "TrimJoinery:stain", bevel=0.008)
    inner, n = width - 2 * f, 5
    w = inner / n
    light = (y + height * 0.60, y + height * 0.60 + 0.42)
    for k in range(n):
        cx = x + f + w * (k + 0.5)
        band = f"{paint}{rng.randrange(2)}"
        z = d + 0.03 + rng.uniform(-0.002, 0.002)
        if glazed and 0 < k < n - 1:
            b.box((cx, (y + light[0]) / 2, z), (w - 0.004, light[0] - y, 0.045), band, bevel=0.005)
            b.box((cx, (light[1] + y + height - f) / 2, z), (w - 0.004, y + height - f - light[1], 0.045), band, bevel=0.005)
        else:
            b.box((cx, y + (height - f) / 2, z), (w - 0.004, height - f, 0.045), band, bevel=0.005)
    if glazed:
        lx0, lx1 = x + f + w, x + width - f - w
        b.card([(lx0, light[0], d + 0.02), (lx1, light[0], d + 0.02), (lx1, light[1], d + 0.02), (lx0, light[1], d + 0.02)], "TrimJoinery:glassLace")
        mx, my = (lx0 + lx1) / 2, sum(light) / 2
        for cx, cy, sx, sy in ((mx, light[0], lx1 - lx0 + 0.06, 0.035), (mx, light[1], lx1 - lx0 + 0.06, 0.035), (lx0, my, 0.035, 0.45), (lx1, my, 0.035, 0.45), (mx, my, 0.02, 0.42), (mx, my, lx1 - lx0, 0.02)):
            b.box((cx, cy, d + 0.06), (sx, sy, 0.02), f"{paint}0", bevel=0.003 if min(sx, sy) > 0.03 else 0.0)
    for up in (0.14, 0.52, 0.90):
        yh = y + height * up
        b.plate([(x + f, yh - 0.02, d + 0.053), (x + f + inner * 0.72, yh - 0.010, d + 0.053), (x + f + inner * 0.77, yh, d + 0.053), (x + f + inner * 0.72, yh + 0.010, d + 0.053), (x + f, yh + 0.02, d + 0.053)], (0, 0, 1), 0.007, "TrimJoinery:iron")
    hx, hy = x + width - f - w * 0.5, y + height * 0.47
    b.box((hx, hy, d + 0.056), (0.045, 0.20, 0.008), "TrimJoinery:iron", bevel=0.002)
    b.pipe([(hx, hy + 0.05, d + 0.06), (hx, hy + 0.05, d + 0.11), (hx - 0.11, hy + 0.045, d + 0.11)], 0.009, "TrimJoinery:brass", sides=6, bend=0.02, steps=2)


class Roof:
    """A gable roof with its ridge along Z: the geometry every roof part below shares."""

    def __init__(self, ridge: float, pitch: float, half_width: float, z0: float, z1: float):
        self.ridge, self.pitch, self.hx, self.z0, self.z1 = ridge, math.radians(pitch), half_width, z0, z1
        self.slope = math.tan(self.pitch)
        self.length = half_width / math.cos(self.pitch)  # down the slope, ridge to eave

    def y(self, x: float) -> float:
        """The top of the boarding at x: shingles lie on it, rafters hang under it."""
        return self.ridge - abs(x) * self.slope

    def at(self, side: int, s: float, z: float, lift: float = 0.0):
        """The point `s` metres down one slope from the ridge, `lift` above the boarding."""
        c, n = math.cos(self.pitch), math.sin(self.pitch)
        return (side * (s * c + lift * n), self.ridge - s * n + lift * c, z)


def shingles(b: Builder, roof: Roof, rng: random.Random, over: float = 0.05):
    """Shingle courses as geometry: each course's butt stands on the one below, uneven by a finger's
    width, so the eave, the rake and the low sun all show a laid roof and not a picture of one."""
    courses = math.ceil((roof.length + over) / COURSE)
    run = roof.z1 - roof.z0
    parts = max(4, round(run / 0.62))
    for side in (-1, 1):
        shift = 0.13 if side > 0 else 0.0
        for c in range(courses):
            s0, s1 = c * COURSE, min((c + 1) * COURSE, roof.length + over)
            row = c % 12
            edges = [roof.z0 + run * k / parts + (rng.uniform(-0.12, 0.12) if 0 < k < parts else 0.0) for k in range(parts + 1)]
            for za, zb in zip(edges, edges[1:]):
                butt = 0.030 + rng.uniform(-0.004, 0.008) + (0.022 if c == courses - 1 else 0.0)
                foot = s1 + rng.uniform(-0.006, 0.010)
                top = [roof.at(side, max(0.0, s0 - 0.02), za, 0.006), roof.at(side, max(0.0, s0 - 0.02), zb, 0.006), roof.at(side, foot, zb, butt), roof.at(side, foot, za, butt)]
                low = [roof.at(side, foot, za, 0.0), roof.at(side, foot, zb, 0.0)]
                v1, v0 = 1 - (row + 0.02) / 12, 1 - (row + 0.98 * (s1 - s0) / COURSE) / 12
                u = lambda z: z / 2.4 * side + shift  # noqa: E731
                uv_top = [(u(za), v1), (u(zb), v1), (u(zb), v0), (u(za), v0)]
                verts = [b.bm.verts.new(_blender(b, p)) for p in top + low]
                quads = [([0, 1, 2, 3], uv_top), ([3, 2, 5, 4], [(u(za), v0 + 0.006), (u(zb), v0 + 0.006), (u(zb), v0), (u(za), v0)])]
                if za == roof.z0:  # the exposed ends at the rakes
                    quads.append(([0, 3, 4], [(u(za), v1), (u(za) + 0.01, v0), (u(za), v0)]))
                if zb == roof.z1:
                    quads.append(([1, 5, 2], [(u(zb), v1), (u(zb), v0), (u(zb) + 0.01, v0)]))
                for ring, uvs in quads:
                    if side < 0:
                        ring, uvs = ring[::-1], uvs[::-1]
                    face = b.bm.faces.new([verts[i] for i in ring])
                    b._paint([face], "ShingleRoof")
                    b._set_uv(face, {verts[i]: t for i, t in zip(ring, uvs)})
    # The ridge: two boards nailed over the last course, the weather side lapping the lee.
    for side, reach in ((-1, 0.17), (1, 0.15)):
        a, c = roof.at(side, -0.012, roof.z0 - 0.02, 0.060), roof.at(side, reach, roof.z0 - 0.02, 0.040)
        b.plate([a, c, (c[0], c[1], roof.z1 + 0.02), (a[0], a[1], roof.z1 + 0.02)][:: side], (side * math.sin(roof.pitch), math.cos(roof.pitch), 0), 0.024, rng.choice(GREY), bevel=0.004)


def roof_frame(b: Builder, roof: Roof, half_wall: float, zw0: float, zw1: float, rng: random.Random, purlins=(0.0, 0.5, 0.97), rafter: float = 0.78):
    """What shows of the roof from below: soffit boards, rafter tails, purlins with carved heads, barge boards."""
    # Boarding, laid along the eaves; only the overhang can be seen, but it also closes the roof from below.
    n = math.ceil(roof.length / 0.24)
    for side in (-1, 1):
        for k in range(n):
            s0, s1 = roof.length * k / n + 0.002, roof.length * (k + 1) / n - 0.002
            pts = [roof.at(side, s0, roof.z0 + 0.03, 0.0), roof.at(side, s1, roof.z0 + 0.03, 0.0), roof.at(side, s1, roof.z1 - 0.03, 0.0), roof.at(side, s0, roof.z1 - 0.03, 0.0)]
            b.poly(pts[::side], rng.choice(DARK))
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
            b.plate(outline, (0, 0, 1), w, HEWN, bevel=0.007)
    # Purlins carry the rafters out over both gables; the heads are cut to an ogee.
    for fraction in purlins:
        for side in ((-1, 1) if fraction > 0 else (1,)):
            x = side * half_wall * fraction
            y = roof.y(x) - 0.135 / math.cos(roof.pitch) - (0.02 if fraction else 0.04)
            for zw, ze, out in ((zw1 - 0.05, roof.z1 - 0.16, 1), (zw0 + 0.05, roof.z0 + 0.16, -1)):
                if abs(ze - zw) < 0.15:
                    continue
                w, h = 0.15, 0.20
                head = [(ze, 0.0), (ze, -h * 0.34), (ze - out * 0.05, -h * 0.42), (ze - out * 0.07, -h * 0.66), (ze - out * 0.15, -h * 0.80), (ze - out * 0.20, -h)]
                outline = [(x - w / 2, y, zw)] + [(x - w / 2, y + py, pz) for pz, py in head] + [(x - w / 2, y - h, zw)]
                b.plate(outline, (1, 0, 0), w, HEWN, bevel=0.008)
    # Barge boards: two lapped boards per rake, the outer with a chamfered foot.
    for z, out in ((roof.z1 - 0.02, 1), (roof.z0 + 0.02, -1)):
        for side in (-1, 1):
            for depth, drop, thick, lift in ((0.0, 0.215, 0.028, 0.012), (0.028, 0.115, 0.024, 0.016)):
                zz = z + out * depth
                foot = roof.length + 0.01
                outline = [roof.at(side, 0.0, zz, lift), roof.at(side, foot, zz, lift), roof.at(side, foot + 0.015, zz, -drop * 0.55), roof.at(side, foot - 0.05, zz, -drop)]
                a = roof.at(side, 0.0, zz, -drop)
                outline.append((0.0, a[1] - 0.0, zz))
                outline[0] = (0.0, outline[0][1], zz)
                b.plate(outline, (0, 0, out), thick, DARK[1] if depth else DARK[0], bevel=0.005)


def snow_guard(b: Builder, roof: Roof, s: float, rng: random.Random):
    """A pole on iron hooks above the eave that keeps the roof's snow off the queue."""
    for side in (-1, 1):
        a, c = roof.at(side, s, roof.z0 + 0.25, 0.115), roof.at(side, s, roof.z1 - 0.25, 0.115)
        b.tube(a, c, 0.055, GREY[0], sides=9, radius_b=0.045)
        n = max(2, round((roof.z1 - roof.z0) / 1.5))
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
    b.pipe([(x, y, 0.01), (x, y + 0.02, reach * 0.35), (x, y + 0.17, reach * 0.65), (x, y + 0.10, reach), (x, y + 0.0, reach)], 0.011, "TrimJoinery:iron", sides=6, bend=0.09, steps=3)
    b.lathe((x, y, reach), (0, -1, 0), [(0.0, -0.045), (0.03, -0.04), (0.038, 0.0), (0.075, 0.022), (0.155, 0.075), (0.165, 0.10)], "TrimJoinery:green0", segments=18)
    b.lathe((x, y, reach), (0, -1, 0), [(0.163, 0.099), (0.10, 0.045), (0.035, 0.03), (0.0, 0.03)], "TrimJoinery:white", segments=18)
    b.lathe((x, y, reach), (0, -1, 0), [(0.022, 0.03), (0.034, 0.07), (0.026, 0.105), (0.0, 0.118)], "TrimJoinery:white", segments=8)


def bench(b: Builder, x: float, y: float, z: float, length: float, rng: random.Random, below: float = FOUNDATION):
    """A settle against a wall: two-board seat, slatted back, splayed plank ends that reach `below` the ground's level."""
    for k in range(2):
        b.box((x + length / 2, y + 0.445, z + 0.15 + k * 0.185), (length, 0.042, 0.178), rng.choice(GREY), bevel=0.008)
    for up in (0.66, 0.84):
        b.box((x + length / 2, y + up, z + 0.025), (length, 0.115, 0.028), rng.choice(GREY), bevel=0.006)
    for sx in (x + 0.16, x + length - 0.16):
        b.plate([(sx - 0.025, y - below, z + 0.03), (sx - 0.025, y - below, z + 0.40), (sx - 0.025, y, z + 0.40), (sx - 0.025, y + 0.424, z + 0.34), (sx - 0.025, y + 0.424, z + 0.03)], (1, 0, 0), 0.05, DARK[0], bevel=0.007)
        b.box((sx, y + 0.68, z + 0.02), (0.06, 0.50, 0.04), DARK[0], bevel=0.006)


def firewood(b: Builder, x: float, y: float, z: float, length: float, height: float, rng: random.Random, depth: float = 0.36):
    """Split logs stacked under an eave, sawn ends out, between two leaning stakes."""
    r = 0.075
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


def snow_roof(b: Builder, roof: Roof, depth: float, seed: float, over: float = 0.07, holes=(), nz: int = 26, ns: int = 34):
    """One settled blanket over both slopes: full at mid-slope, rounded over the rakes, curling at the eaves.

    `holes` are (x, z, radius) melt rings around chimneys. `nz` by `ns` cells cover it, along the ridge and across both
    slopes: 16 by 22 is enough for a hut of 3 m.
    """
    z0, z1 = roof.z0 - over * 0.6, roof.z1 + over * 0.6
    reach = roof.length + over

    def thickness(side: int, s: float, z: float) -> float:
        edge = min(z - z0, z1 - z)
        t = depth * (1 + 0.16 * ripple(s * 0.9, z * 0.8, seed) + 0.05 * ripple(s * 3.1, z * 2.7, seed + 2))
        t *= math.sqrt(max(0.0, 1 - (1 - min(1.0, edge / 0.26)) ** 2)) if edge < 0.26 else 1.0
        lip = reach - s
        t *= math.sqrt(max(0.0, 1 - (1 - min(1.0, lip / 0.22)) ** 2)) if lip < 0.22 else 1.0
        for hx, hz, r in holes:
            if (hx >= 0) == (side > 0):
                t *= smooth01((math.hypot(s * math.cos(roof.pitch) - abs(hx), z - hz) - r * 0.75) / (r * 0.8))
        return max(0.006, t)

    def spaced(v: float) -> float:  # denser towards the edges, where the snow turns over
        return 0.5 - 0.5 * math.copysign(abs(math.cos(math.pi * v)) ** 0.72, math.cos(math.pi * v))

    def point(u: float, v: float):
        z = z0 + (z1 - z0) * spaced(u)
        w = 2 * v - 1
        side = 1 if w >= 0 else -1
        s = reach * (1 - (1 - abs(w)) ** 1.15) if abs(w) > 0 else 0.0
        t = thickness(side, s, z)
        x, y, _ = roof.at(side, s, z, 0.03 + t)
        ridge = smooth01(1 - s / 0.55)  # the ridge line is buried: round it over
        droop = 0.05 * smooth01((s - reach + 0.35) / 0.35)
        return (x if s > 0 else 0.0, y - 0.045 * ridge * ridge - droop + 0.02 * ridge * ripple(z, 0.3, seed), z)

    b.sheet(point, nz, ns, SNOW, facing=(0, 1, 0))
    # The underside of the overhanging lip, so the eave shows snow and not a paper edge.
    for side in (-1, 1):
        def lip(u: float, v: float, side=side):
            z = z0 + (z1 - z0) * spaced(u)
            top = roof.at(side, reach, z, 0.03 + thickness(side, reach, z))
            inner = roof.at(side, roof.length - 0.02, z, 0.02)
            return tuple(a + (c - a) * v for a, c in zip((top[0], top[1] - 0.05, z), inner))

        b.sheet(lip, nz, 1, SNOW, facing=(0, -1, 0))


def snow_cap(b: Builder, x0: float, x1: float, z0: float, z1: float, y: float, depth: float, seed: float, tilt: float = 0.0, n: int = 6, over: float = 0.015):
    """A pillow of snow on a flat or tilted ledge (sill, rail, bench, chimney hood)."""
    x0, x1, z0, z1 = x0 - over, x1 + over, z0 - over, z1 + over
    nx, nz = max(3, min(16, round((x1 - x0) / 0.14))), max(3, min(n, round((z1 - z0) / 0.06) + 2))

    def point(u: float, v: float):
        a, c = 2 * u - 1, 2 * v - 1
        round_u = math.sqrt(max(0.0, 1 - abs(a) ** 6))
        round_v = math.sqrt(max(0.0, 1 - abs(c) ** 3.2))
        x = x0 + (x1 - x0) * (0.5 + 0.5 * math.copysign(abs(a) ** 0.75, a))
        z = z0 + (z1 - z0) * (0.5 + 0.5 * math.copysign(abs(c) ** 0.85, c))
        t = depth * round_u * round_v * (1 + 0.18 * ripple(x * 3.0, z * 4.0, seed))
        return (x, y + tilt * (z - z0) + t - 0.004, z)

    b.sheet(point, nx, nz, SNOW, facing=(0, 1, 0))


def snow_drift(b: Builder, rect, limit, height, seed: float):
    """Snow banked round a building in one piece, over its corners, and down to wherever the ground is.

    `rect` and `limit` are (x0, z0, x1, z1): the walls and the ground rectangle to stay inside. `height(side, x)` is how
    high the snow stands at the wall, with x in that wall's frame; near 0 where people keep it clear. The bank runs on
    downwards past the pivot's level, so on a slope it still meets the ground as a bank and never as an edge in the air.
    """
    x0, z0, x1, z1 = rect
    width, depth = x1 - x0, z1 - z0
    below = STEEPEST * math.hypot(max(map(abs, limit[::2])), max(map(abs, limit[1::2]))) + 0.05  # the lowest ground at a corner of `limit`
    sides = [("front", (x0, z1), (1, 0), (0, 1), width), ("right", (x1, z1), (0, -1), (1, 0), depth),
             ("back", (x1, z0), (-1, 0), (0, -1), width), ("left", (x0, z0), (0, 1), (-1, 0), depth)]
    foot = []  # (position on the wall, outward direction, snow height)
    for k, (name, origin, along, out, length) in enumerate(sides):
        n = max(4, round(length / 0.35))
        for i in range(n + 1):
            x = length * i / n
            foot.append(((origin[0] + along[0] * x, origin[1] + along[1] * x), out, height(name, x)))
        after = sides[(k + 1) % 4]
        for i in (1, 2):
            t = math.pi / 2 * i / 3
            turn = (out[0] * math.cos(t) + after[3][0] * math.sin(t), out[1] * math.cos(t) + after[3][1] * math.sin(t))
            foot.append((foot[-i][0], turn, 0.5 * (height(name, length) + height(after[0], 0.0))))
    rows = (0.0, 0.10, 0.22, 0.36, 0.50, 0.63, 0.75, 0.86, 0.94, 1.0)
    grade = 0.6  # the slope at which a bank reaches the pivot's level: about 30 degrees, steepening from there

    def point(u: float, v: float):
        (px, pz), (nx, nz), h = foot[round(u * len(foot)) % len(foot)]
        room = min(
            ((limit[2] if nx > 0 else limit[0]) - px) / nx if abs(nx) > 1e-6 else math.inf,
            ((limit[3] if nz > 0 else limit[1]) - pz) / nz if abs(nz) > 1e-6 else math.inf,
        )
        room -= 0.02
        r = room * rows[round(v * (len(rows) - 1))]
        h = max(0.02, h * (1 + 0.30 * ripple(px * 1.1, pz * 1.1, seed)))
        run = min(0.7 * room, 0.9 * h * (1 + 0.2 * ripple(px * 0.9, pz * 0.9 + 1.7, seed + 3)))
        if r < run:
            y = (h - grade * run) / (run * run) * (r - run) ** 2 - grade * (r - run)
        else:
            past = (r - run) / (room - run)
            y = -grade * (r - run) - (below - grade * (room - run)) * past**2.4
        return (px + nx * r, y, pz + nz * r)

    b.sheet(point, len(foot), len(rows) - 1, SNOW, facing=(0, 1, 0))


def icicles(b: Builder, roof: Roof, rng: random.Random, count: int = 26, longest: float = 0.34):
    """Icicles in groups along both eaves; the snow variant's only transparent-looking part is opaque glass-grey ice."""
    for side in (-1, 1):
        z = roof.z0 + 0.3
        while z < roof.z1 - 0.3 and count > 0:
            size = rng.uniform(0.25, 1.0) ** 1.4 * longest
            p = roof.at(side, roof.length + 0.055, z, 0.0)
            b.tube((p[0], p[1] + 0.02, p[2]), (p[0] + rng.uniform(-0.006, 0.006), p[1] - size, p[2]), 0.006 + 0.028 * size, "Ice", sides=5, radius_b=0.0015, caps=False)
            z += rng.choice((0.06, 0.09, 0.13, 0.22, 0.55))
