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
from kestrel_scans import SHINGLE_DAMP, SHINGLE_ROWS

COURSE = 0.2  # metres of shingle showing per course; ShingleRoof has SHINGLE_ROWS of them in its 2.4 m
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
        if not f.is_valid:
            continue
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
    b.lathe(at, out, [(radius, 0.0), (radius * 0.8, 0.0045), (0.0, 0.0065)], "TrimJoinery:iron", segments=6)


def member(b: Builder, x0: float, y0: float, x1: float, y1: float, back: float, front: float, material: str, chamfer: float = 0.006):
    """A framing member seen from the front of a wall's frame: its face, four chamfers and four sides, but no back."""
    c = min(chamfer, (x1 - x0) * 0.4, (y1 - y0) * 0.4)
    rings = [[(x0 + i, y0 + i, z), (x1 - i, y0 + i, z), (x1 - i, y1 - i, z), (x0 + i, y1 - i, z)] for i, z in ((0.0, back), (0.0, front - c), (c, front))]
    for outer, inner in zip(rings, rings[1:]):
        for i in range(4):
            j = (i + 1) % 4
            b.poly([outer[i], outer[j], inner[j], inner[i]], material)
    b.poly(rings[-1], material)


def casement(b: Builder, x: float, y: float, width: float, height: float, glass: str = "glassLace", rng: random.Random | None = None,
             shutters: bool = True, reveal: float = 0.13, paint: str = "TrimJoinery:cream", shutter: str = "TrimJoinery:green", bars: int = 2, casing: bool = True, sill: bool = True, swing: float = 6.0):
    """A two-leaf casement with its lower left corner at (x, y) in a wall frame.

    The frame sits in the reveal. Each leaf has its own stiles and rails, held at the corners by flat irons painted over, and
    `bars` glazing bars. The panes show what is behind them (a curtain and a dark room) as one picture across the window.
    The lower rails and the sill take the weather.
    """
    rng = rng or random.Random(1)
    d = -reveal
    cx, cy = x + width / 2, y + height / 2
    low = paint + "Worn" if paint == "TrimJoinery:cream" else paint
    # What the glass shows sits just behind it; one picture spans both leaves.
    b.card([(x + 0.03, y + 0.03, d + 0.018), (x + width - 0.03, y + 0.03, d + 0.018), (x + width - 0.03, y + height - 0.03, d + 0.018), (x + 0.03, y + height - 0.03, d + 0.018)], f"TrimJoinery:{glass}")
    f = 0.034
    member(b, x, y, x + f, y + height, d, d + 0.076, paint)
    member(b, x + width - f, y, x + width, y + height, d, d + 0.076, paint)
    member(b, x + f, y + height - f, x + width - f, y + height, d, d + 0.074, paint)
    member(b, x + f, y, x + width - f, y + f, d, d + 0.074, low)
    s = 0.036 if width > 0.55 else 0.028  # stiles and rails of the leaves
    for side in (-1, 1):
        x0, x1 = (x + f + 0.002, cx - 0.001) if side < 0 else (cx + 0.001, x + width - f - 0.002)
        y0, y1, z = y + f + 0.002, y + height - f - 0.002, d + 0.056
        for a, c in ((x0, x0 + s), (x1 - s, x1)):
            member(b, a, y0, c, y1, d + 0.012, z, paint, 0.005)
        member(b, x0 + s, y1 - s, x1 - s, y1, d + 0.012, z, paint, 0.005)
        member(b, x0 + s, y0, x1 - s, y0 + s * 1.35, d + 0.012, z, low, 0.005)
        for k in range(bars):
            at = y0 + s + (y1 - y0 - 2 * s) * (k + 1) / (bars + 1)
            member(b, x0 + s, at - 0.011, x1 - s, at + 0.011, d + 0.020, z - 0.012, paint, 0.005)
        if width > 0.55:  # the corner irons, under the same paint
            reach, w = 0.085, 0.017
            for px, ux in ((x0 + 0.008, 1), (x1 - 0.008, -1)):
                for py, uy in ((y0 + 0.010, 1), (y1 - 0.008, -1)):
                    ring = [(px, py), (px + ux * reach, py), (px + ux * reach, py + uy * w), (px + ux * w, py + uy * w), (px + ux * w, py + uy * reach), (px, py + uy * reach)]
                    b.poly([(qx, qy, z + 0.003) for qx, qy in (ring if ux * uy > 0 else ring[::-1])], low if uy > 0 else paint)
    b.box((cx, cy, d + 0.064), (0.016, 0.085, 0.014), "TrimJoinery:brass")
    if casing:
        c = 0.10
        for a in (x - c + 0.012, x + width - 0.012):
            member(b, a, y - 0.02, a + c, y + height + 0.022, 0.0, 0.031, "TrimJoinery:stain", 0.007)
        member(b, x - c - 0.025, y + height - 0.012, x + width + c + 0.025, y + height + c, 0.0, 0.039, "TrimJoinery:stain", 0.008)
        for a in (x - c / 2 + 0.012, x + width + c / 2 - 0.012):
            bolt(b, (a, y + height + c / 2 - 0.006, 0.038), (0, 0, 1), 0.009)
    if sill:
        # A weathered board, tilted to shed water, its front edge worn round; it overhangs a drip groove.
        with b.push_axes((cx, y - 0.042, (0.055 - reveal + 0.105) / 2), (1, 0, 0), (0, 1, 0.18)):
            plank(b, (0, 0, 0), (width + 0.26, 0.036, reveal + 0.055), rng.choice(GREY), rng, bevel=0.009)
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
        # No two bars share a plane where they cross, or the crossing flickers between them.
        for cx, cy, sx, sy, sz in ((mx, light[0], lx1 - lx0 + 0.06, 0.035, 0.022), (mx, light[1], lx1 - lx0 + 0.06, 0.035, 0.022), (lx0, my, 0.035, 0.386, 0.020), (lx1, my, 0.035, 0.386, 0.020), (mx, my, 0.02, 0.386, 0.018), (mx, my, lx1 - lx0 - 0.034, 0.02, 0.014)):
            b.box((cx, cy, d + 0.05 + sz / 2), (sx, sy, sz), f"{paint}0", bevel=0.003 if min(sx, sy) > 0.03 else 0.0)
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


def shingles(b: Builder, roof: Roof, rng: random.Random, over: float = 0.05, covered: bool = False, piece: float = 0.46):
    """Courses of split shingles. The map draws each shingle, ragged and lifted; the geometry gives a course its step and its
    uneven line, single shingles along the eave where they show against the sky, and a few that have worked loose.

    Each course takes its own row of the map at its own offset, so nothing repeats up the roof; the lowest courses take the
    damp, mossy rows. `covered`: under snow only the two courses at the eave are laid.
    """
    courses = math.ceil((roof.length + over) / COURSE)
    run = roof.z1 - roof.z0
    for side in (-1, 1):
        last = [0, 0]
        for c in range(max(0, courses - 2) if covered else 0, courses):
            s0, s1 = c * COURSE, min((c + 1) * COURSE, roof.length + over)
            damp = SHINGLE_ROWS - SHINGLE_DAMP
            wet = c >= courses - SHINGLE_DAMP and courses > 6
            row = damp + (c + courses) % SHINGLE_DAMP if wet else rng.choice([r for r in range(damp) if r not in last])
            last = [last[1], row]
            shift = rng.random()
            v1, v0 = 1 - (row + 0.01) / SHINGLE_ROWS, 1 - (row + 0.995 * (s1 - s0) / COURSE) / SHINGLE_ROWS
            u = lambda z, side=side, shift=shift: z / 2.4 * side + shift  # noqa: E731
            eave = c == courses - 1
            size = 0.145 if eave else piece
            parts = max(4, round(run / size))
            edges = [roof.z0 + run * k / parts + (rng.uniform(-0.3, 0.3) * size if 0 < k < parts else 0.0) for k in range(parts + 1)]
            for za, zb in zip(edges, edges[1:]):
                butt = 0.017 + rng.uniform(-0.004, 0.007) + (0.014 if eave else 0.0)
                foot = s1 + (rng.uniform(-0.028, 0.026) if eave else rng.uniform(-0.012, 0.014))
                skew, lift = rng.uniform(-0.009, 0.009), rng.uniform(-0.004, 0.006)
                back = max(0.0, s0 - 0.02)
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
    """A settle against a wall: two seat boards worn round in front, a slatted back pegged to weathered posts, and splayed plank
    ends that reach `below` the ground's level."""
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
        b.plate([(sx - 0.025, y - below, z + 0.03), (sx - 0.025, y - below, z + 0.40), (sx - 0.025, y, z + 0.40), (sx - 0.025, y + 0.424, z + 0.34), (sx - 0.025, y + 0.424, z + 0.03)], (1, 0, 0), 0.05, HEWN, bevel=0.009)
        faces = b.box((sx, y + 0.70, z + 0.004), (0.072, 0.56, 0.040), HEWN, bevel=0.010)
        end_grain(b, [faces[3]], rng)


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
    """One settled blanket over both slopes: full at mid-slope, rounded over the rakes, rolling out over the eaves.

    `holes` are (x, z, radius) melt rings around chimneys. `nz` by `ns` cells cover it, along the ridge and across both
    slopes: 16 by 22 is enough for a hut of 3 m.
    """
    z0, z1 = roof.z0 - over * 0.6, roof.z1 + over * 0.6
    reach = roof.length + over

    def thickness(side: int, s: float, z: float) -> float:
        edge = min(z - z0, z1 - z)
        t = depth * (1 + 0.16 * ripple(s * 0.9, z * 0.8, seed) + 0.05 * ripple(s * 3.1, z * 2.7, seed + 2))
        t *= math.sqrt(max(0.0, 1 - (1 - min(1.0, edge / 0.26)) ** 2)) if edge < 0.26 else 1.0
        for hx, hz, r in holes:
            if (hx >= 0) == (side > 0):
                t *= smooth01((math.hypot(s * math.cos(roof.pitch) - abs(hx), z - hz) - r * 0.75) / (r * 0.8))
        return max(0.006, t)

    def spaced(v: float) -> float:  # denser towards the edges, where the snow turns over
        return 0.5 - 0.5 * math.copysign(abs(math.cos(math.pi * v)) ** 0.72, math.cos(math.pi * v))

    turn = min(0.34, 0.2 * reach)  # the last stretch before the eave, where the blanket turns over
    edge_cells = max(2, round(ns * 0.17)) / (ns / 2)  # and the share of a slope's cells it gets

    def point(u: float, v: float):
        z = z0 + (z1 - z0) * spaced(u)
        w = 2 * v - 1
        side = 1 if w >= 0 else -1
        along = abs(w) / (1 - edge_cells)
        if along <= 1:
            s = (reach - turn) * along
            t, out = thickness(side, s, z), 0.0
        else:  # an arc: out past the eave by a third of the depth, and a little under it
            q = (along - 1) * (1 - edge_cells) / edge_cells
            full = thickness(side, reach - turn, z)
            s = reach - turn + (turn + 0.30 * full) * math.sin(min(q * 1.75, math.pi / 2)) - 0.06 * smooth01((q - 0.9) / 0.1)
            t, out = full * (math.cos(q * 1.62) if q < 0.97 else 0.0), 0.0
        x, y, _ = roof.at(side, s + out, z, 0.03 + max(0.0, t))
        ridge = smooth01(1 - s / 0.55)  # the ridge line is buried: round it over
        droop = 0.05 * smooth01((s - reach + 0.35) / 0.45)
        return (x if s > 0 else 0.0, y - 0.045 * ridge * ridge - droop + 0.02 * ridge * ripple(z, 0.3, seed), z)

    b.sheet(point, nz, ns, SNOW, facing=(0, 1, 0))
    # The underside of the overhanging lip, so the eave shows snow and not a paper edge.
    for side in (-1, 1):
        def lip(u: float, v: float, side=side):
            z = z0 + (z1 - z0) * spaced(u)
            top = point(u, 1.0 if side > 0 else 0.0)
            inner = roof.at(side, roof.length - 0.02, z, 0.02)
            return tuple(a + (c - a) * v for a, c in zip(top, inner))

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


def sill_snow(b: Builder, x0: float, x1: float, y: float, seed: float, depth: float = 0.075, reveal: float = 0.13):
    """Snow on the sill `casement` puts under an opening from x0 to x1 whose lower edge is at y; it lies on the sill's own slope."""
    snow_cap(b, x0 - 0.11, x1 + 0.11, 0.055 - reveal, 0.085, y + 0.036 - 0.045 + 0.004, depth, seed, tilt=-0.030 / (reveal + 0.055), n=5)


LOW_CORNER = 0.55  # how high a drift stands at a corner, as a share of its height along the wall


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
            # The wind scours corners: a bank as high there as along the wall would stand up as a spike.
            calm = LOW_CORNER + (1 - LOW_CORNER) * smooth01(min(x, length - x) / 0.9)
            foot.append(((origin[0] + along[0] * x, origin[1] + along[1] * x), out, calm * height(name, x)))
        after = sides[(k + 1) % 4]
        corner = foot[-1][0]
        for i in (1, 2, 3, 4):
            t = math.pi / 2 * i / 5
            turn = (out[0] * math.cos(t) + after[3][0] * math.sin(t), out[1] * math.cos(t) + after[3][1] * math.sin(t))
            foot.append((corner, turn, LOW_CORNER * 0.5 * (height(name, length) + height(after[0], 0.0))))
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
