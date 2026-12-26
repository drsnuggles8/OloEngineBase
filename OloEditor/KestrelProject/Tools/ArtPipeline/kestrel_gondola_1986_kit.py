"""The gondola with cabins for eight of 1986 (#2353): cabin with sliding doors, tower, and the hall whose chain takes the cabins past the platform.

All measures are gondola_1986_numbers.py's; how the real thing works and where that is shown: docs/content/reference/gondola-1986.md. The design is our own:
body, colours, hall and lettering follow no maker (D-009). Frames: Assets/Models/Lifts/README.md. A station is built with its line towards +Z.

A cabin's wall is one curved surface, `Body.at`: panels, panes, seals and door leaves are all cut from it, so nothing on it can stand off or sink in.
"""

from __future__ import annotations

import math
import random

import bmesh

import gondola_1986_numbers as q
import kestrel_alpine_kit as kit
import kestrel_fastlift_kit as fast  # the grip, round masts, swept rails, HoodGlass: the same years, the same parts
import kestrel_lift_kit as lift
import kestrel_ropeway_sheets  # noqa: F401  (adds TrimRopeway)
import kestrel_slope_kit as slope
import kestrel_station_kit as st
from kestrel_art import SHEET_METRES, Builder, to_blender
from kestrel_snow import smooth01, wild

RED, CREAM, BLUE, ALU, FLOORING, SLAT = (f"TrimRopeway:{n}" for n in ("cabRed", "cabCream", "cabBlue", "aluminium", "linoleum", "slat"))
RIB_WHITE, RIB_BROWN, PANEL, BROWN, VINYL, GALV, CAST, TYRE = fast.RIB_WHITE, fast.RIB_BROWN, fast.PANEL, fast.BROWN, fast.VINYL, fast.GALV, fast.CAST, fast.TYRE
GLASS, ZINC = "HoodGlass", lift.ZINC
FOOT, ROPE = q.FOOT, q.ROPE

# --- the cabin's body ------------------------------------------------------------------------------

DOOR, BACK, FAR, FRONT = range(4)  # its sides in the order one walks round it: -X, +Z, +X, -Z
OUT = ((-1.0, 0.0), (0.0, 1.0), (1.0, 0.0), (0.0, -1.0))  # where each looks (x, z)
STRAIGHT = 0.50  # this far from a side's middle, a place keeps its distance at every height; beyond, it follows the narrowing corner


class Body:
    """The cabin's outer surface. A column is (side, metres from the side's middle) or (side, "c", share of the corner after that side)."""

    @staticmethod
    def half(side: int, y: float) -> float:
        """From the cabin's middle to a side's face."""
        return q.HX - q.inset(y) if side in (DOOR, FAR) else q.HZ - q.ENDS * q.inset(y)

    @staticmethod
    def corner(y: float) -> float:
        return q.CORNER - 0.30 * q.inset(y)

    @staticmethod
    def reach(side: int, y: float) -> float:
        """Half the length of a side's straight part."""
        return Body.half((side + 1) % 4, y) - Body.corner(y)

    @staticmethod
    def flat(column, y: float):
        """((x, z), (outward x, z)) of a column at a height over the foot."""
        side = column[0]
        n, t = OUT[side], OUT[(side + 1) % 4]
        if column[1] != "c":
            d = column[1]
            if abs(d) > STRAIGHT:
                wide, here = Body.reach(side, 0.86), Body.reach(side, y)
                d = math.copysign(STRAIGHT + (abs(d) - STRAIGHT) * (here - STRAIGHT) / (wide - STRAIGHT), d)
            h = Body.half(side, y)
            return (n[0] * h + t[0] * d, n[1] * h + t[1] * d), n
        a, r = math.pi / 2 * column[2], Body.corner(y)
        h, d = Body.half(side, y) - r, Body.reach(side, y)
        c, s = math.cos(a), math.sin(a)
        nx, nz = n[0] * c + t[0] * s, n[1] * c + t[1] * s
        return (n[0] * h + t[0] * d + nx * r, n[1] * h + t[1] * d + nz * r), (nx, nz)

    @staticmethod
    def at(column, y: float, out: float = 0.0):
        """A point `out` metres off the surface, in the carrier's frame."""
        (x, z), (nx, nz) = Body.flat(column, y)
        lean = (q.inset(y + 0.01) - q.inset(y - 0.01)) / 0.02 if out else 0.0
        d = math.hypot(1.0, lean)
        return x + nx * out / d, FOOT + y + out * lean / d, z + nz * out / d


def columns(a, c, arc: int = 3):
    """The columns from one place to another, walking door, back, far, front; a corner is cut `arc` times. Places are (side, metres)."""
    out, side = [a], a[0]
    while side != c[0] or (side == a[0] and len(out) == 1 and a[1] > c[1]):
        out += [(side, Body.reach(side, 0.86)), *((side, "c", k / arc) for k in range(1, arc)), ((side + 1) % 4, -Body.reach((side + 1) % 4, 0.86))]
        side = (side + 1) % 4
    out.append(c)
    return [p for k, p in enumerate(out) if not k or p != out[k - 1]]


def slab(b: Builder, cols, rows, outside: str, inside: str | None = None, out: float = 0.0, thick: float = 0.034, closed: bool = False, move=(0.0, 0.0), span=None):
    """A piece of the wall: its outer face, its inner one and the edges between. `rows` are heights over the foot. `move` (x, z) shifts it as a door slides.
    `span`: the heights over which the enamel's strip runs, so that its dirt lies at the foot of the whole wall."""
    put = lambda p: b.bm.verts.new(to_blender(b.world((p[0] + move[0], p[1], p[2] + move[1]))))  # noqa: E731
    outer = [[put(Body.at(c, y, out)) for c in cols] for y in rows]
    inner = [[put(Body.at(c, y, out - thick)) for c in cols] for y in rows] if inside else None
    n = len(cols)
    along = [0.0]
    for c, d in zip(cols, cols[1:]):
        along.append(along[-1] + math.dist(Body.at(c, 0.86), Body.at(d, 0.86)))
    low, high = span or (rows[0], rows[-1])

    def skin(grid, name, flip):
        made = []
        _, v0, _, v1 = b._band_rect(name)
        for j in range(len(rows) - 1):
            for k in range(n if closed else n - 1):
                m = (k + 1) % n
                ring = [grid[j][k], grid[j][m], grid[j + 1][m], grid[j + 1][k]]
                f = b.bm.faces.new(ring[::-1] if flip else ring)
                b._paint([f], name, True)
                um = along[m] if m else along[-1] + math.dist(Body.at(cols[-1], 0.86), Body.at(cols[0], 0.86))
                v = [v0 + (v1 - v0) * min(0.98, max(0.02, (rows[i] - low) / (high - low))) for i in (j, j + 1)]
                b._set_uv(f, dict(zip(ring, ((along[k] / SHEET_METRES, v[0]), (um / SHEET_METRES, v[0]), (um / SHEET_METRES, v[1]), (along[k] / SHEET_METRES, v[1])))))
                made.append(f)
        return made

    skin(outer, outside, False)
    if inner:
        skin(inner, inside, True)
        rim = [([outer[0][k], inner[0][k], inner[0][m], outer[0][m]]) for k, m in _steps(n, closed)] + [([outer[-1][k], outer[-1][m], inner[-1][m], inner[-1][k]]) for k, m in _steps(n, closed)]
        if not closed:
            rim += [[outer[j][0], outer[j + 1][0], inner[j + 1][0], inner[j][0]] for j in range(len(rows) - 1)] + [[outer[j][-1], inner[j][-1], inner[j + 1][-1], outer[j + 1][-1]] for j in range(len(rows) - 1)]
        b._paint([b.bm.faces.new(r) for r in rim], outside, False)


def _steps(n: int, closed: bool):
    return [(k, (k + 1) % n) for k in range(n if closed else n - 1)]


def pane(b: Builder, a: float, c: float, side: int, y0: float, y1: float, out: float = -0.010, move=(0.0, 0.0), rows: int = 3, seal: bool = True, across: int = 2):
    """A window: tinted acrylic bent like the wall, and the rubber profile that holds it."""
    ys = [y0 + (y1 - y0) * k / rows for k in range(rows + 1)]
    cs = [(side, a + (c - a) * k / across) for k in range(across + 1)]
    put = lambda p: b.bm.verts.new(to_blender(b.world((p[0] + move[0], p[1], p[2] + move[1]))))  # noqa: E731
    for off, flip in ((out, False), (out - 0.004, True)):
        grid = [[put(Body.at(k, y, off)) for k in cs] for y in ys]
        for j in range(rows):
            for k in range(across):
                ring = [grid[j][k], grid[j][k + 1], grid[j + 1][k + 1], grid[j + 1][k]]
                b._paint([b.bm.faces.new(ring[::-1] if flip else ring)], GLASS, True)
    if seal:
        g = 0.004
        for d, way in ((a, 1), (c, -1)):  # the wall's rounded corners behind the profile
            for y, up in ((y0, 1), (y1, -1)):
                ring = [(d, y), (d + way * 0.034, y), (d, y + up * 0.034)]
                for off, turn in ((out + 0.006, 1), (out - 0.006, -1)):
                    face = [Body.at((side, m), h, off) for m, h in ring]
                    b.poly([(x + move[0], h, z + move[1]) for x, h, z in (face if way * up * turn > 0 else face[::-1])], RED)
        ring = [Body.at((side, d), y, out + 0.008) for d, y in ((((a + c) / 2, y0 + g), (a + g, y0 + g), *((a + g, y) for y in ys[1:-1]), (a + g, y1 - g), (c - g, y1 - g), *((c - g, y) for y in reversed(ys[1:-1])), (c - g, y0 + g), ((a + c) / 2, y0 + g)))]
        b.pipe([(x + move[0], y, z + move[1]) for x, y, z in ring], 0.0125, VINYL, sides=5, bend=0.045, steps=2, caps=False)


LOW_ROWS = (0.02, 0.09, 0.27, 0.45, 0.62, q.SILL)
HIGH_ROWS = (q.SILL, 1.13, 1.48, q.HEAD)
END_PANE, FAR_PANE, FLAP = 0.700, 0.680, 1.630  # half the width of the windows, and where the flap above the end's begins
LEAF_TOP = q.HEAD + 0.045
GAP = q.LEAF + 0.012  # half the doorway


def shell(b: Builder):
    """The fixed body: lower wall, posts between the windows, header, roof and floor."""
    fixed = q.HZ - q.CORNER  # the straight part of the door's side ends here
    slab(b, columns((DOOR, GAP), (DOOR, -GAP)), LOW_ROWS, RED, CREAM, span=(0.0, 0.9))
    ends = (-END_PANE, END_PANE)
    for a, c in (((DOOR, GAP), (DOOR, GAP + 0.045)), ((DOOR, fixed - 0.035), (BACK, ends[0])), ((BACK, ends[1]), (FAR, -FAR_PANE)), ((FAR, FAR_PANE), (FRONT, ends[0])), ((FRONT, ends[1]), (DOOR, -fixed + 0.035)), ((DOOR, -GAP - 0.045), (DOOR, -GAP))):
        slab(b, columns(a, c), HIGH_ROWS, RED, CREAM, span=(0.5, 2.2))
    everything = columns((DOOR, 0.001), (DOOR, 0.0))[:-1]
    slab(b, everything, (q.HEAD, 1.88, q.EAVE), RED, CREAM, closed=True, span=(0.5, 2.2))
    pane(b, GAP + 0.045, fixed - 0.035, DOOR, q.SILL, q.HEAD, across=1)
    pane(b, -fixed + 0.035, -GAP - 0.045, DOOR, q.SILL, q.HEAD, across=1)
    pane(b, -FAR_PANE, FAR_PANE, FAR, q.SILL, q.HEAD, rows=3)
    for side in (BACK, FRONT):  # one large pane, and a flap for air above it in an aluminium frame
        pane(b, -END_PANE, END_PANE, side, q.SILL, FLAP - 0.012, rows=3)
        for y in (FLAP, q.HEAD - 0.012):
            b.pipe([Body.at((side, d), y, 0.002) for d in (-END_PANE, END_PANE)], 0.013, ALU, sides=4)
        for d in (0.012 - END_PANE, 0.0, END_PANE - 0.012):
            b.pipe([Body.at((side, d), y, 0.002) for y in (FLAP, q.HEAD - 0.012)], 0.012, ALU, sides=4)
        pane(b, 0.010 - END_PANE, END_PANE - 0.010, side, FLAP, q.HEAD - 0.012, rows=1, seal=False)
    # The cream band under the windows, and the rubber fender that meets the next cabin in the shed.
    a, c = (DOOR, GAP + 0.03), (DOOR, -GAP - 0.03)
    slab(b, columns(a, c), (0.700, 0.752), CREAM, None, out=0.0035)
    b.pipe([Body.at(k, 0.585, 0.014) for k in columns((DOOR, fixed - 0.03), (FAR, -0.55))], 0.030, VINYL, sides=6)
    b.pipe([Body.at(k, 0.585, 0.014) for k in columns((FAR, 0.55), (DOOR, -fixed + 0.03))], 0.030, VINYL, sides=6)
    # The roof: a gutter's lip, then a flat dome.
    rings = [(1.915, -0.004), (1.930, -0.024), (1.958, -0.022), (1.985, 0.030), (2.015, 0.140), (2.042, 0.400)]
    loops = [[b.bm.verts.new(to_blender(b.world(_drawn_in(k, y, by)))) for k in everything] for y, by in rings]
    for one, two in zip(loops, loops[1:]):
        for k, m in _steps(len(everything), True):
            f = b.bm.faces.new([one[k], one[m], two[m], two[k]])
            b._paint([f], CREAM, True)
    b._paint([b.bm.faces.new(loops[-1])], CREAM)
    ceiling = [Body.at(k, 1.90, -0.034) for k in everything]
    b.poly([(x, FOOT + 1.90, z) for x, _, z in reversed(ceiling)], PANEL)
    # The floor's tray and the ribbed covering on it.
    b.poly([(x, FOOT + q.FLOOR, z) for x, _, z in (Body.at(k, 0.12, -0.020) for k in everything)], FLOORING)
    b.poly([(x, FOOT + 0.022, z) for x, _, z in (Body.at(k, 0.022, -0.002) for k in reversed(everything))], ALU)
    for z in (-0.40, 0.40):  # two skids under it, and the roller that runs along the rail in the station's floor
        b.box((0, FOOT + 0.006, z), (1.18, 0.036, 0.060), ALU)
    b.tube((0.42, FOOT + 0.02, 0), (0.42, FOOT - 0.085, 0), 0.020, GALV, sides=8)
    b.lathe((0.42, FOOT - 0.070, 0), (0, 1, 0), [(0.0, -0.022), (0.045, -0.022), (0.050, -0.014), (0.050, 0.014), (0.045, 0.022), (0.0, 0.022)], TYRE, segments=12)
    # The doorway: sill, the two rails the leaves hang and stand in.
    b.box((Body.at((DOOR, 0.0), 0.06)[0] + 0.028, FOOT + 0.062, 0), (0.100, 0.084, 2 * GAP), ALU, bevel=0.004)
    x = Body.at((DOOR, 0.0), 1.90)[0]
    b.box((x - 0.050, FOOT + 1.897, 0), (0.052, 0.050, 2 * (GAP + q.OPENED)), ALU)


def _drawn_in(column, y: float, by: float):
    """A point of the roof: the eaves' outline drawn in by `by` metres, at height y over the foot."""
    (x, z), (nx, nz) = Body.flat(column, 1.94)
    hx, hz = Body.half(DOOR, 1.94), Body.half(BACK, 1.94)
    if by <= 0.03:
        return x - nx * by, FOOT + y, z - nz * by
    return x * (hx - by) / hx, FOOT + y, z * (hz - by) / hz


def leaf(b: Builder, way: int, opened: float):
    """One door leaf with its ski box. `way` +1 slides towards +Z. It comes out by PUSHED in the first fifth of its way and then slides over the wall beside the doorway."""
    move = (-q.PUSHED * min(1.0, opened / 0.2), way * q.OPENED * max(0.0, opened - 0.2) / 0.8)
    a, c = sorted((way * 0.004, way * q.LEAF))
    post = 0.044
    low = (0.105, 0.27, 0.45, 0.62, q.SILL)
    slab(b, [(DOOR, a), (DOOR, c)], low, RED, CREAM, out=0.004, thick=0.030, move=move, span=(0.0, 0.9))
    slab(b, [(DOOR, a), (DOOR, c)], (0.700, 0.752), CREAM, None, out=0.0075, move=move)
    for d0, d1 in ((a, a + post), (c - post, c)):
        slab(b, [(DOOR, d0), (DOOR, d1)], (*HIGH_ROWS, LEAF_TOP), RED, CREAM, out=0.004, thick=0.030, move=move, span=(0.5, 2.2))
    slab(b, [(DOOR, a + post), (DOOR, c - post)], (q.HEAD, LEAF_TOP), RED, CREAM, out=0.004, thick=0.030, move=move, span=(0.5, 2.2))
    pane(b, a + post, c - post, DOOR, q.SILL, q.HEAD, out=-0.006, move=move, across=1)
    for d in (a, c):  # the rubber lips a hand can be caught in without harm
        b.pipe([(x + move[0], y, z + move[1]) for x, y, z in (Body.at((DOOR, d), y, -0.010) for y in (0.105, 0.27, 0.45, 0.62, 0.80, 1.13, 1.48, LEAF_TOP))], 0.014, VINYL, sides=5)
    for y in (LEAF_TOP + 0.012,):  # its two hangers on the rail
        for d in (a + 0.09, c - 0.09):
            x, yy, z = Body.at((DOOR, d), y, 0.004)
            b.box((x + move[0] - 0.004, yy, z + move[1]), (0.014, 0.085, 0.050), GALV)
    ski_box(b, way * (q.LEAF / 2 + 0.002) + move[1], move[0])


SKI_BOX = (0.335, 0.175)  # long, deep
SKI_BACK = -(q.HX - 0.050)  # its inner wall
SKI_CELLS = (-0.120, -0.040, 0.040, 0.120)  # one pair of skis in each


def ski_box(b: Builder, z: float, dx: float):
    """The aluminium box on a door leaf in which the skis of four stand while their owners sit: rounded in front, a rubber grid on top, open for the snow below."""
    long, deep = SKI_BOX
    x1 = SKI_BACK + dx  # the inner wall
    x0 = x1 - deep
    y0, y1 = FOOT + 0.030, FOOT + q.SKI_TOP
    r = 0.075
    line = [((x1, z - long / 2), (0.0, -1.0))]
    for cx, cz, a0 in ((x0 + r, z - long / 2 + r, -90), (x0 + r, z + long / 2 - r, 180)):
        for k in range(5):
            a = math.radians(a0 - 90 * k / 4)
            line.append(((cx + r * math.cos(a), cz + r * math.sin(a)), (math.cos(a), math.sin(a))))
    line.append(((x1, z + long / 2), (0.0, 1.0)))
    wall = line + [line[0]]
    fast.sweep(b, wall[:-1], [(0.0, y0), (0.0, y1 - 0.012), (-0.010, y1 - 0.012), (-0.010, y0)], ALU)
    b.box((x1 - 0.004, (y0 + y1) / 2 - 0.006, z), (0.010, y1 - y0 - 0.012, long), ALU)
    for y in (y0 + 0.045,):
        b.poly([(x, y, zz) for (x, zz), _ in reversed(line)], FLOORING).normal_update()
        fast.down(b, 1)
        f = list(b.bm.faces)[-1]
        f.normal_flip()
    # The grid: a rim, and bars between the pairs.
    fast.sweep(b, line, [(0.006, y1 - 0.024), (0.006, y1), (-0.022, y1), (-0.022, y1 - 0.024)], VINYL)
    b.box((x1 - 0.012, y1 - 0.012, z), (0.026, 0.024, long), VINYL)
    for k in (-0.080, 0.0, 0.080):
        b.box(((x0 + x1) / 2, y1 - 0.012, z + k), (deep - 0.012, 0.024, 0.020), VINYL)
    for zz in (-0.09, 0.09):  # brackets to the leaf, which curves in behind the box
        for y in (0.13, 0.38):
            back = -(q.HX - q.inset(y)) + dx
            b.box(((x1 + back) / 2, FOOT + y, z + zz), (back - x1 + 0.02, 0.030, 0.040), GALV)
    x, y, _ = Body.at((DOOR, 0.0), 0.66, 0.010)  # what the skis lean on
    b.box((x + dx - 0.004, FOOT + 0.655, z), (0.022, 0.034, long - 0.02), VINYL)


def inside(b: Builder):
    """Two benches across, four guests on each, looking at one another; a grab rail over each door post."""
    seat, wide = FOOT + q.SEAT, 0.905
    for s in (-1, 1):
        run = [(q.SEAT_FRONT - 0.012, -0.045), (q.SEAT_FRONT, -0.008), (q.SEAT_FRONT + 0.03, 0.004), (0.70, -0.004), (q.SEAT_BACK - 0.03, 0.002), (q.SEAT_BACK - 0.002, 0.030)]
        for (z0, y0), (z1, y1) in zip(run, run[1:]):
            w0, w1 = (wide - 0.125 * smooth01((z - 0.70) / 0.20) for z in (z0, z1))  # cut to the body's round corners
            ring = [(-w0, seat + y0, s * z0), (w0, seat + y0, s * z0), (w1, seat + y1, s * z1), (-w1, seat + y1, s * z1)]
            b.poly(ring if s < 0 else ring[::-1], BROWN)
        under = [(-wide, seat - 0.045, s * (q.SEAT_FRONT - 0.012)), (wide, seat - 0.045, s * (q.SEAT_FRONT - 0.012)), (wide - 0.125, seat - 0.022, s * q.SEAT_BACK), (0.125 - wide, seat - 0.022, s * q.SEAT_BACK)]
        b.poly(under[::-1] if s < 0 else under, ALU)
        # The backrest, padded, up to the window's sill.
        b.box((0, seat + 0.150, s * (q.SEAT_BACK + 0.008)), (1.560, 0.24, 0.036), BROWN, bevel=0.010)
        for x in (-0.62, 0.62):  # struts to the wall's foot: the floor below stays free for boots
            b.beam((x, seat - 0.040, s * (q.SEAT_FRONT + 0.05)), (x, FOOT + 0.20, s * 0.75), 0.036, 0.020, ALU)
        x, _, z = Body.at((DOOR, s * (GAP + 0.022)), 1.35, -0.075)
        b.pipe([Body.at((DOOR, s * (GAP + 0.022)), 1.02, -0.034), (x, FOOT + 1.05, z), (x, FOOT + 1.58, z), Body.at((DOOR, s * (GAP + 0.022)), 1.62, -0.034)], 0.0125, ALU, sides=6, bend=0.03, steps=2)


HANG = (-0.375, -0.020)  # how far out the arm passes the towers' wheels; the plane of its axis in z


def hanger(b: Builder):
    """Two arched carriers on four rubber buffers, a forked casting across them, and one bent box-section arm up to the grip."""
    roof = FOOT + 2.03
    for sx in (-1, 1):
        x = sx * 0.545
        run = [(-0.68, 0.075, 0.030), (-0.50, 0.090, 0.040), (-0.20, 0.118, 0.052), (0.20, 0.118, 0.052), (0.50, 0.090, 0.040), (0.68, 0.075, 0.030)]
        lift._loft(b, [[(x - 0.030, roof + y - h, z), (x + 0.030, roof + y - h, z), (x + 0.030, roof + y + h * 0.7, z), (x - 0.030, roof + y + h * 0.7, z)] for z, y, h in run], ALU)
        for z in (-0.62, 0.62):
            b.lathe((x, roof, z), (0, 1, 0), [(0.0, -0.075), (0.056, -0.075), (0.056, -0.012), (0.044, 0.0), (0.050, 0.022), (0.044, 0.045), (0.0, 0.046)], [CAST, CAST, VINYL, VINYL, VINYL, CAST], segments=10)
            b.lathe((x, roof + 0.098, z), (0, 1, 0), [(0.0, 0.0), (0.036, 0.0), (0.036, 0.030), (0.017, 0.032), (0.017, 0.056), (0.0, 0.058)], [VINYL, VINYL, CAST, GALV, GALV], segments=8)
    top = roof + 0.33  # the pin about which the cabin may swing along the line
    for z in (-0.060, 0.060):
        b.plate([(-0.575, roof + 0.085, z - 0.009), (0.575, roof + 0.085, z - 0.009), (0.575, roof + 0.150, z - 0.009), (0.090, top + 0.050, z - 0.009), (-0.090, top + 0.050, z - 0.009), (-0.575, roof + 0.150, z - 0.009)], (0, 0, 1), 0.018, ALU, bevel=0.004)
    b.box((0, roof + 0.115, 0), (1.14, 0.060, 0.105), ALU, bevel=0.006)
    b.lathe((0, top, 0), (0, 0, 1), [(0.0, -0.105), (0.024, -0.105), (0.030, -0.085), (0.052, -0.080), (0.052, 0.080), (0.030, 0.085), (0.024, 0.105), (0.0, 0.105)], GALV, segments=14)
    # The arm: out past the wheels of the towers and back in under the rope; thick below, slender above.
    path = [(0.0, top - 0.015), (-0.130, top + 0.075), (-0.290, top + 0.215), (HANG[0] - 0.020, top + 0.420), (HANG[0] - 0.030, top + 0.70), (HANG[0] - 0.010, -0.52), (HANG[0], -0.30), (HANG[0] + 0.030, -0.185), (HANG[0] + 0.095, -0.135), (-0.190, -0.122), (-0.080, -0.120)]
    rings = []
    for k, (x, y) in enumerate(path):
        (xa, ya), (xb, yb) = path[max(0, k - 1)], path[min(len(path) - 1, k + 1)]
        d = math.hypot(xb - xa, yb - ya)
        nx, ny = -(yb - ya) / d, (xb - xa) / d
        share = k / (len(path) - 1)
        w, t = 0.060 - 0.024 * share, 0.044 - 0.012 * share
        rings.append([(x + nx * w * i, y + ny * w * i, j * t) for i, j in ((-1, -0.7), (-0.75, -1), (0.75, -1), (1, -0.7), (1, 0.7), (0.75, 1), (-0.75, 1), (-1, 0.7))])
    lift._loft(b, rings, ALU)
    b.box((-0.095, -0.092, 0), (0.090, 0.104, 0.130), CAST, bevel=0.012)
    # On the roof over the doors: the crank that turns with a roller in the station's rail, and the rods to both leaves.
    y = FOOT + 1.975
    b.lathe((-0.660, y - 0.02, 0), (0, 1, 0), [(0.0, 0.0), (0.046, 0.0), (0.046, 0.030), (0.020, 0.034), (0.020, 0.105), (0.0, 0.106)], CAST, segments=12)
    b.beam((-0.660, y + 0.062, 0.0), (-0.850, y + 0.062, 0.070), 0.034, 0.014, GALV)
    b.lathe((-0.850, y + 0.075, 0.070), (0, 1, 0), [(0.0, 0.0), (0.030, 0.0), (0.030, 0.026), (0.0, 0.026)], TYRE, segments=10)


def grip(b: Builder):
    """Two pairs of jaws under one friction plate: a cabin with eight weighs twice what a chair does. Rollers, plate and lever are where the fast chair has them."""
    for z in (-0.205, 0.205):
        b.box((-0.008, -0.012, z), (0.060, 0.074, 0.190), CAST, bevel=0.014)
        b.box((-0.095, 0.012, z), (0.105, 0.104, 0.170), CAST, bevel=0.014)
        b.tube((-0.105, -0.046, z - 0.075), (-0.105, -0.046, z + 0.075), 0.027, BLUE, sides=10)  # the spring in its sleeve
        b.beam((0, 0.0, z * 1.30), (0, 0.004, z * 1.98), 0.056, 0.044, CAST)
        b.box((-0.075, 0.070, z), (0.026, 0.040, 0.034), CAST)
        y = q.RAIL_TOP + 0.055
        zz = z * 1.46
        b.tube((-0.100, y, zz), (-q.RAIL_OUT - 0.030, y, zz), 0.014, GALV, sides=8)
        b.lathe((-q.RAIL_OUT, y, zz), (1, 0, 0), [(0.0, -0.020), (0.042, -0.020), (0.055, -0.016), (0.055, 0.016), (0.042, 0.020), (0.0, 0.020)], [CAST, TYRE, TYRE, TYRE, CAST], segments=14)
    b.box((-0.095, 0.0, 0), (0.080, 0.074, 0.30), CAST, bevel=0.010)
    b.box((-0.060, q.PLATE - 0.007, 0), (0.115, 0.014, 0.88), GALV)
    for s in (-1, 1):
        b.beam((-0.060, q.PLATE - 0.007, s * 0.435), (-0.060, q.PLATE - 0.035, s * 0.520), 0.014, 0.115, GALV, up=(0, 1, 0))
    b.beam((-0.110, 0.045, 0.0), (-0.310, 0.042, 0.0), 0.036, 0.024, GALV, up=(0, 1, 0))
    b.lathe((-0.315, 0.044, 0.0), (0, 0, 1), [(0.0, -0.018), (0.034, -0.018), (0.040, -0.012), (0.040, 0.012), (0.034, 0.018), (0.0, 0.018)], TYRE, segments=12)


def numbers(b: Builder):
    """A blank plate at each end: the game writes every cabin's own number on it."""
    for side in (BACK, FRONT):
        y = 0.40
        p, up = Body.at((side, 0.0), y, 0.004), [m - n for m, n in zip(Body.at((side, 0.0), y + 0.1), Body.at((side, 0.0), y - 0.1))]
        with b.push_axes(p, (1, 0, 0) if side == BACK else (-1, 0, 0), up):
            b.picture(-0.115, -0.115, 0.230, 0.230, 0.010, 0.012, "TrimModern:chairNumber", ALU, margin=0.006, chamfer=0.002)


def cabin(b: Builder, opened: float = 0.0, snow: float = 0.0):
    """The whole carrier; `opened` 0 to 1 is how far its doors are."""
    grip(b)
    hanger(b)
    shell(b)
    inside(b)
    for way in (-1, 1):
        leaf(b, way, opened)
    numbers(b)
    if snow:
        cap_snow(b, snow)


def cap_snow(b: Builder, depth: float):
    """A night's snow on the roof, round the carriers and thinner towards the edge; a little in the ski boxes' grid."""
    hx, hz = Body.half(DOOR, 1.94) - 0.02, Body.half(BACK, 1.94) - 0.02

    def height(x: float, z: float) -> float:
        edge = min(hx - abs(x), hz - abs(z))
        full = depth * (0.75 + 0.5 * wild(x / 0.5, z / 0.5, 3.0)) * smooth01((edge + 0.01) / (0.13 + 0.09 * wild(x / 0.17, z / 0.17, 7.0)))
        return FOOT + 1.955 + 0.09 * smooth01(edge / 0.45) + full

    def point(u: float, v: float):
        t = math.tau * u
        c, s = math.cos(t), math.sin(t)
        k = (abs(c) ** 5 + abs(s) ** 5) ** (-1 / 5)  # a square with soft corners
        return c * k * hx * v, height(c * k * hx * v, s * k * hz * v), s * k * hz * v

    b.sheet(point, 40, 9, kit.SNOW, facing=(0, 1, 0))
    for sx in (-1, 1):
        slope.snow_line(b, (sx * 0.545, FOOT + 2.03 + 0.150, -0.50), (sx * 0.545, FOOT + 2.03 + 0.150, 0.50), 0.055, depth * 0.45, 5.0 + sx)
