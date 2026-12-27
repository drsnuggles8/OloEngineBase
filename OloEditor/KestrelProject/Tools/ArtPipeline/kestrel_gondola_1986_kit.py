"""The gondola with cabins for eight of 1986 (#2353): cabin with sliding doors, tower, and the hall whose chain takes the cabins past the platform.

All measures are gondola_1986_numbers.py's; how the real thing works and where that is shown: OloEditor/KestrelProject/docs/content/reference/gondola-1986.md. The design is our own:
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
import kestrel_machine_kit as machine
import kestrel_ropeway_sheets  # noqa: F401  (adds TrimRopeway)
import kestrel_slope_kit as slope
import kestrel_station_kit as st
from kestrel_art import SHEET_METRES, Builder, to_blender
from kestrel_materials import LIBRARY, _m
from kestrel_snow import smooth01, wild

RED, BLUE, ALU, FLOORING = (f"TrimRopeway:{n}" for n in ("cabRed", "cabBlue", "aluminium", "linoleum"))
RIB_WHITE, RIB_BROWN, PANEL, BROWN, VINYL, GALV, CAST, TYRE = fast.RIB_WHITE, fast.RIB_BROWN, fast.PANEL, fast.BROWN, fast.VINYL, fast.GALV, fast.CAST, fast.TYRE
GLASS, ZINC = "HoodGlass", lift.ZINC
# A cabin is washed and polished: gloss enamel without the streaks and chips of a trim sheet. Plain colours have no maps, so they cost no texture memory.
# `metallic` has to be named: a Material without it is all metal.
LIBRARY["CabinRed"] = _m("CabinRed", "Gloss enamel of a cabin, red", color=(0.430, 0.012, 0.011), metallic=0.0, roughness=0.20)
LIBRARY["CabinWhite"] = _m("CabinWhite", "Satin enamel of a cabin's roof and insides, white", color=(0.640, 0.640, 0.620), metallic=0.0, roughness=0.34)
LIBRARY["SeatCloth"] = _m("SeatCloth", "Grey needle felt on benches", color=(0.150, 0.154, 0.164), metallic=0.0, roughness=0.95)
LIBRARY["ColumnGrey"] = _m("ColumnGrey", "Satin grey: the round columns of a hall, the floor of a cabin", color=(0.300, 0.325, 0.350), metallic=0.0, roughness=0.42)
LIBRARY["CabinGlass"] = _m("CabinGlass", "Smoked acrylic of a cabin", color=(0.022, 0.025, 0.028), metallic=0.0, roughness=0.03)
machine.ALPHA["CabinGlass"] = 0.56
SMOKED = "CabinGlass"
ENAMEL, WHITE, CLOTH = "CabinRed", "CabinWhite", "SeatCloth"
FOOT, ROPE = q.FOOT, q.ROPE

# --- the cabin's body ------------------------------------------------------------------------------

DOOR, BACK, FAR, FRONT = range(4)  # its sides in the order one walks round it: -X, +Z, +X, -Z
OUT = ((-1.0, 0.0), (0.0, 1.0), (1.0, 0.0), (0.0, -1.0))  # where each looks (x, z)


class Shape:
    """The cabin's outer surface. A column is (side, metres from the side's middle) or (side, "c", share of the corner after that side)."""

    def __init__(self, numbers):
        self.n = numbers  # a module with HX, HZ, CORNER, CORNER_GROWS, BOW_SIDE, BOW_END, ENDS, FACE, FOOT, STRAIGHT and inset(y)

    def half(self, side: int, y: float) -> float:
        """From the cabin's middle to the middle of a side's face, where it stands out furthest."""
        return self.n.HX - self.n.inset(y) if side in (DOOR, FAR) else self.n.HZ - self.n.ENDS * self.n.inset(y)

    def bow(self, side: int) -> float:
        """How far a side's face has gone back where its corner begins: no wall of a cabin is flat."""
        return self.n.BOW_SIDE if side in (DOOR, FAR) else self.n.BOW_END

    def tilt(self, side: int) -> float:
        return math.atan(2 * self.bow(side) / self.n.FACE)

    def corner(self, y: float) -> float:
        return self.n.CORNER + self.n.CORNER_GROWS * self.n.inset(y)

    def reach(self, side: int, y: float) -> float:
        """Half the length of a side's face between its corners."""
        other = (side + 1) % 4
        return self.half(other, y) - self.bow(other) - self.corner(y) * (math.cos(self.tilt(other)) - math.sin(self.tilt(side)))

    def flat(self, column, y: float):
        """((x, z), (outward x, z)) of a column at a height over the foot."""
        side = column[0]
        n, t = OUT[side], OUT[(side + 1) % 4]
        if column[1] != "c":
            straight = self.n.STRAIGHT[side % 2]
            d, here = column[1], self.reach(side, y)
            if abs(d) > straight:
                wide = self.reach(side, 0.86)
                d = math.copysign(straight + (abs(d) - straight) * (here - straight) / (wide - straight), d)
            h, m = self.half(side, y) - self.bow(side) * (d / here) ** 2, 2 * self.bow(side) * d / here**2
            e = math.hypot(1.0, m)
            return (n[0] * h + t[0] * d, n[1] * h + t[1] * d), ((n[0] + t[0] * m) / e, (n[1] + t[1] * m) / e)
        other, r = (side + 1) % 4, self.corner(y)
        a0, a1 = self.tilt(side), math.pi / 2 - self.tilt(other)
        a = a0 + (a1 - a0) * column[2]
        h, d = self.half(side, y) - self.bow(side) - r * math.cos(a0), self.half(other, y) - self.bow(other) - r * math.sin(a1)
        c, s = math.cos(a), math.sin(a)
        nx, nz = n[0] * c + t[0] * s, n[1] * c + t[1] * s
        return (n[0] * h + t[0] * d + nx * r, n[1] * h + t[1] * d + nz * r), (nx, nz)

    def at(self, column, y: float, out: float = 0.0):
        """A point `out` metres off the surface, in the carrier's frame."""
        (x, z), (nx, nz) = self.flat(column, y)
        lean = (self.n.inset(y + 0.01) - self.n.inset(y - 0.01)) / 0.02 if out else 0.0
        d = math.hypot(1.0, lean)
        return x + nx * out / d, self.n.FOOT + y + out * lean / d, z + nz * out / d


Body = Shape(q)


def columns(a, c, arc: int = 5, body=None, grid=(-0.425, 0.0, 0.425)):
    """The columns from one place to another, walking door, back, far, front; a corner is cut `arc` times. Places are (side, metres)."""
    body = body or Body
    out, side = [a], a[0]
    while side != c[0] or (side == a[0] and len(out) == 1 and a[1] > c[1]):
        out += [(side, body.reach(side, 0.86)), *((side, "c", k / arc) for k in range(1, arc)), ((side + 1) % 4, -body.reach((side + 1) % 4, 0.86))]
        side = (side + 1) % 4
    out.append(c)
    full = []
    for p, n in zip(out, out[1:]):  # a bowed face needs places between its ends
        full.append(p)
        if p[1] != "c" and n[1] != "c" and p[0] == n[0]:
            full += [(p[0], d) for d in grid if p[1] + 0.05 < d < n[1] - 0.05]
    full.append(out[-1])
    return [p for k, p in enumerate(full) if not k or p != full[k - 1]]


def slab(b: Builder, cols, rows, outside: str, inside: str | None = None, out: float = 0.0, thick: float = 0.034, closed: bool = False, move=(0.0, 0.0), span=None, edge: str | None = None, body=None):
    """A piece of the wall: its outer face, its inner one and the edges between. `rows` are heights over the foot. `move` (x, z) shifts it as a door slides.
    `span`: the heights over which the enamel's strip runs, so that its dirt lies at the foot of the whole wall."""
    body = body or Body
    put = lambda p: b.bm.verts.new(to_blender(b.world((p[0] + move[0], p[1], p[2] + move[1]))))  # noqa: E731
    outer = [[put(body.at(c, y, out)) for c in cols] for y in rows]
    inner = [[put(body.at(c, y, out - thick)) for c in cols] for y in rows] if inside else None
    n = len(cols)
    along = [0.0]
    for c, d in zip(cols, cols[1:]):
        along.append(along[-1] + math.dist(body.at(c, 0.86), body.at(d, 0.86)))
    low, high = span or (rows[0], rows[-1])

    def skin(grid, name, flip):
        made = []
        _, v0, _, v1 = b._band_rect(name) if ":" in name else (0, 0, 0, 1)
        for j in range(len(rows) - 1):
            for k in range(n if closed else n - 1):
                m = (k + 1) % n
                ring = [grid[j][k], grid[j][m], grid[j + 1][m], grid[j + 1][k]]
                f = b.bm.faces.new(ring[::-1] if flip else ring)
                b._paint([f], name, True)
                made.append(f)
                if ":" not in name:
                    continue
                um = along[m] if m else along[-1] + math.dist(body.at(cols[-1], 0.86), body.at(cols[0], 0.86))
                v = [v0 + (v1 - v0) * min(0.98, max(0.02, (rows[i] - low) / (high - low))) for i in (j, j + 1)]
                b._set_uv(f, dict(zip(ring, ((along[k] / SHEET_METRES, v[0]), (um / SHEET_METRES, v[0]), (um / SHEET_METRES, v[1]), (along[k] / SHEET_METRES, v[1])))))
        return made

    skin(outer, outside, False)
    if inner:
        skin(inner, inside, True)
        rim = [([outer[0][k], inner[0][k], inner[0][m], outer[0][m]]) for k, m in _steps(n, closed)] + [([outer[-1][k], outer[-1][m], inner[-1][m], inner[-1][k]]) for k, m in _steps(n, closed)]
        if not closed:
            rim += [[outer[j][0], outer[j + 1][0], inner[j + 1][0], inner[j][0]] for j in range(len(rows) - 1)] + [[outer[j][-1], inner[j][-1], inner[j + 1][-1], outer[j + 1][-1]] for j in range(len(rows) - 1)]
        b._paint([b.bm.faces.new(r) for r in rim], edge or outside, False)


def _steps(n: int, closed: bool):
    return [(k, (k + 1) % n) for k in range(n if closed else n - 1)]


def pane(b: Builder, a: float, c: float, side: int, y0: float, y1: float, out: float = -0.010, move=(0.0, 0.0), rows: int = 4, seal: bool = True, across: int = 2, body=None, glass: str = "", enamel: str = "", round_: float = 0.048, levels=()):
    """A window: tinted acrylic bent like the wall, and the rubber profile that holds it."""
    body = body or Body
    ys = list(levels) or [y0 + (y1 - y0) * k / rows for k in range(rows + 1)]
    rows = len(ys) - 1
    cs = [(side, a + (c - a) * k / across) for k in range(across + 1)]
    put = lambda p: b.bm.verts.new(to_blender(b.world((p[0] + move[0], p[1], p[2] + move[1]))))  # noqa: E731
    for off, flip in ((out, False), (out - 0.004, True)):
        grid = [[put(body.at(k, y, off)) for k in cs] for y in ys]
        for j in range(rows):
            for k in range(across):
                ring = [grid[j][k], grid[j][k + 1], grid[j + 1][k + 1], grid[j + 1][k]]
                b._paint([b.bm.faces.new(ring[::-1] if flip else ring)], glass or SMOKED, True)
    if seal:
        g, leg = 0.004, 0.034 / 0.048 * round_
        off_ = 0.006 if round_ < 0.055 else 0.009  # a larger corner reaches over a bend
        for d, way in ((a, 1), (c, -1)):  # the wall's rounded corners behind the profile
            for y, up in ((y0, 1), (y1, -1)):
                ring = [(d, y), (d + way * leg, y), (d, y + up * leg)]
                for off, turn in ((out + off_, 1), (out - off_, -1)):
                    face = [body.at((side, m), h, off) for m, h in ring]
                    b.poly([(x + move[0], h, z + move[1]) for x, h, z in (face if way * up * turn > 0 else face[::-1])], (enamel or ENAMEL) if turn > 0 else VINYL)
        between = [m for _, m in cs[1:-1]] if across > 2 else []
        steps = [y for y in ys[1:-1] if y0 + 2 * round_ < y < y1 - 2 * round_] if levels else ys[1:-1]  # none so close to a corner that it could not be round
        ring = [body.at((side, d), y, out + 0.008) for d, y in (((a + c) / 2, y0 + g), *((m, y0 + g) for m in reversed(between) if m < (a + c) / 2 - 0.01), (a + g, y0 + g), *((a + g, y) for y in steps), (a + g, y1 - g), *((m, y1 - g) for m in between), (c - g, y1 - g), *((c - g, y) for y in reversed(steps)), (c - g, y0 + g), *((m, y0 + g) for m in reversed(between) if m > (a + c) / 2 + 0.01), ((a + c) / 2, y0 + g))]
        b.pipe([(x + move[0], y, z + move[1]) for x, y, z in ring], 0.0125, VINYL, sides=4, bend=round_, steps=3 if round_ < 0.06 else 5, caps=False)


LOW_ROWS = (0.02, 0.055, 0.11, 0.22, 0.34, 0.48, 0.63, q.SILL)
HIGH_ROWS = tuple(q.SILL + (q.HEAD - q.SILL) * k / 4 for k in range(5))  # as the panes between them are cut
END_SILL, END_HEAD = 0.768, 1.888  # the ends are glass from the white band to the roof
END_PANE, FAR_PANE, SIDE_PANE, FLAP = 0.850, 0.780, 0.785, 1.670  # half the width of the windows, and where the flap above the end's begins
LEAF_TOP = q.HEAD + 0.045
GAP = q.LEAF + 0.012  # half the doorway


ROOF = [(1.918, 0.001), (1.930, 0.004), (1.948, 0.012), (1.968, 0.032), (1.986, 0.066), (2.002, 0.120), (2.016, 0.220), (2.028, 0.420)]  # height over the foot, drawn in from the eaves


def shell(b: Builder):
    """The fixed body: lower wall, posts between the windows, header, roof and floor."""
    red = dict(edge=VINYL)  # what one sees of a wall's edge from inside is the windows' rubber
    slab(b, columns((DOOR, GAP), (DOOR, -GAP)), (*LOW_ROWS[:-1], END_SILL), ENAMEL, WHITE, span=(0.0, 0.9), **red)
    ends = (-END_PANE, END_PANE)
    for a, c in (((DOOR, GAP), (DOOR, GAP + 0.035)), ((DOOR, SIDE_PANE), (BACK, ends[0])), ((BACK, ends[1]), (FAR, -FAR_PANE)), ((FAR, FAR_PANE), (FRONT, ends[0])), ((FRONT, ends[1]), (DOOR, -SIDE_PANE)), ((DOOR, -GAP - 0.035), (DOOR, -GAP))):
        slab(b, columns(a, c), HIGH_ROWS, ENAMEL, WHITE, span=(0.5, 2.2), **red)
    for a, c in (((DOOR, GAP), (BACK, ends[0])), ((BACK, ends[1]), (FRONT, ends[0])), ((FRONT, ends[1]), (DOOR, -GAP))):  # the long sides keep a rail under and over their windows
        slab(b, columns(a, c), (END_SILL, q.SILL), ENAMEL, WHITE, span=(0.0, 0.9), **red)
    for a, c in (((FRONT, ends[1]), (BACK, ends[0])), ((BACK, ends[1]), (FRONT, ends[0]))):
        slab(b, columns(a, c), (q.HEAD, END_HEAD), ENAMEL, WHITE, span=(0.5, 2.2), **red)
    everything = columns((DOOR, 0.001), (DOOR, 0.0))[:-1]
    slab(b, everything, (END_HEAD, q.EAVE), ENAMEL, WHITE, closed=True, span=(0.5, 2.2), **red)
    pane(b, GAP + 0.035, SIDE_PANE, DOOR, q.SILL, q.HEAD, across=1)
    pane(b, -SIDE_PANE, -GAP - 0.035, DOOR, q.SILL, q.HEAD, across=1)
    pane(b, -FAR_PANE, FAR_PANE, FAR, q.SILL, q.HEAD, across=4)
    for side in (BACK, FRONT):  # one large pane, and a flap for air above it in an pale frame
        pane(b, -END_PANE, END_PANE, side, END_SILL, FLAP - 0.012, across=4)
        for y in (FLAP, END_HEAD - 0.012):
            b.pipe([Body.at((side, d), y, 0.002) for d in (-END_PANE, -END_PANE / 2, 0.0, END_PANE / 2, END_PANE)], 0.017, WHITE, sides=4)
        for d in (0.012 - END_PANE, 0.0, END_PANE - 0.012):
            b.pipe([Body.at((side, d), y, 0.002) for y in (FLAP, END_HEAD - 0.012)], 0.017, WHITE, sides=4)
        pane(b, 0.010 - END_PANE, END_PANE - 0.010, side, FLAP, END_HEAD - 0.012, rows=1, seal=False, across=4)
    # The white band under the windows, and the rubber fender that meets the next cabin in the shed.
    a, c = (DOOR, GAP + 0.03), (DOOR, -GAP - 0.03)
    slab(b, columns(a, c), (0.700, 0.752), WHITE, None, out=0.0035)
    # It stops short of the doors' side, where the leaves slide past.
    bar = ((-0.075, -0.004), (-0.062, 0.050), (-0.030, 0.072), (0.030, 0.072), (0.062, 0.050), (0.075, -0.004))
    for side, turn in ((BACK, 1), (FRONT, -1)):  # its ends are rounded off
        cols = columns((BACK, -0.80), (FAR, -0.66)) if turn > 0 else columns((FAR, 0.66), (FRONT, 0.80))[::-1]
        ends = [((side, -turn * d), full) for d, full in ((0.860, 0.25), (0.852, 0.62), (0.832, 0.90))]
        tail = [((FAR, -turn * d), full) for d, full in ((0.640, 0.90), (0.622, 0.62), (0.614, 0.25))]
        lift._loft(b, [[Body.at(k, 0.575 + up * (0.55 + 0.45 * full), out * full if out > 0 else out) for up, out in bar] for k, full in (*ends, *((k, 1.0) for k in cols), *tail)], VINYL)
    # The roof: the walls run up into it and round over; a flat dome.
    loops = [[b.bm.verts.new(to_blender(b.world(_drawn_in(k, y, by)))) for k in everything] for y, by in ROOF]
    for one, two in zip(loops, loops[1:]):
        for k, m in _steps(len(everything), True):
            f = b.bm.faces.new([one[k], one[m], two[m], two[k]])
            b._paint([f], WHITE, True)
    b._paint([b.bm.faces.new(loops[-1])], WHITE)
    ceiling = [Body.at(k, 1.90, -0.034) for k in everything]
    b.poly([(x, FOOT + 1.90, z) for x, _, z in reversed(ceiling)], WHITE)
    # The floor's tray and the ribbed covering on it.
    b.poly([(x, FOOT + q.FLOOR, z) for x, _, z in (Body.at(k, 0.12, -0.020) for k in everything)], "ColumnGrey")
    b.poly([(x, FOOT + 0.022, z) for x, _, z in (Body.at(k, 0.022, -0.002) for k in reversed(everything))], ALU)
    for z in (-0.40, 0.40):  # two skids under it, and the roller that runs along the rail in the station's floor
        b.box((0, FOOT + 0.006, z), (1.18, 0.036, 0.060), ALU)
    b.tube((0.42, FOOT + 0.02, 0), (0.42, FOOT - 0.085, 0), 0.020, GALV, sides=8)
    b.lathe((0.42, FOOT - 0.070, 0), (0, 1, 0), [(0.0, -0.022), (0.045, -0.022), (0.050, -0.014), (0.050, 0.014), (0.045, 0.022), (0.0, 0.022)], TYRE, segments=12)
    # The doorway: sill, the two rails the leaves hang and stand in.
    b.box((Body.at((DOOR, 0.0), 0.06)[0] + 0.046, FOOT + 0.062, 0), (0.100, 0.084, 2 * GAP), ALU, bevel=0.004)
    x = Body.at((DOOR, 0.0), 1.90)[0]
    b.box((x - 0.012, FOOT + 1.900, 0), (0.050, 0.036, 1.60), ALU)


def _drawn_in(column, y: float, by: float, body=None, eave: float = 1.94):
    """A point of the roof: the eaves' outline drawn in by `by` metres, at height y over the foot."""
    body = body or Body
    (x, z), (nx, nz) = body.flat(column, eave)
    hx, hz = body.half(DOOR, eave), body.half(BACK, eave)
    if by <= 0.02:
        return x - nx * by, body.n.FOOT + y, z - nz * by
    return x * (hx - by) / hx, body.n.FOOT + y, z * (hz - by) / hz


def leaf(b: Builder, way: int, opened: float):
    """One door leaf with its ski box. `way` +1 slides towards +Z. It comes out by PUSHED in the first fifth of its way and then slides over the wall beside the doorway."""
    move = (-q.PUSHED * min(1.0, opened / 0.2), way * q.OPENED * max(0.0, opened - 0.2) / 0.8)
    a, c = sorted((way * 0.004, way * q.LEAF))
    post = 0.060
    low = (0.105, 0.22, 0.34, 0.48, 0.63, q.SILL)
    slab(b, [(DOOR, a), (DOOR, c)], low, ENAMEL, WHITE, out=0.004, thick=0.030, move=move, edge=VINYL, span=(0.0, 0.9))
    slab(b, [(DOOR, a), (DOOR, c)], (0.700, 0.752), WHITE, None, out=0.0075, move=move)
    for d0, d1 in ((a, a + post), (c - post, c)):
        slab(b, [(DOOR, d0), (DOOR, d1)], (*HIGH_ROWS, LEAF_TOP), ENAMEL, WHITE, out=0.004, thick=0.030, move=move, edge=VINYL, span=(0.5, 2.2))
    slab(b, [(DOOR, a + post), (DOOR, c - post)], (q.HEAD, LEAF_TOP), ENAMEL, WHITE, out=0.004, thick=0.030, move=move, edge=VINYL, span=(0.5, 2.2))
    pane(b, a + post, c - post, DOOR, q.SILL, q.HEAD, out=-0.006, move=move, across=1)
    lips = (0.105, 0.22, 0.34, 0.48, 0.63, *HIGH_ROWS, LEAF_TOP)
    for d, way_in, broad in ((a, 1, 0.026 if way > 0 else 0.036), (c, -1, 0.036 if way > 0 else 0.026)):  # broad rubber down both edges: a hand can be caught in it without harm
        for out, inset in ((0.012, 0.0), (0.018, 0.006)):
            e0, e1 = sorted((d - way_in * (0.004 - inset), d + way_in * (broad - inset)))
            slab(b, [(DOOR, e0), (DOOR, e1)], lips, VINYL, None, out=out, thick=0.034, move=move)
    for d in (a + 0.12, c - 0.12):  # its two hangers on the rail under the roof's lip
        x, y, z = Body.at((DOOR, d), LEAF_TOP + 0.008, 0.000)
        b.box((x + move[0], y, z + move[1]), (0.012, 0.050, 0.050), GALV)
    ski_box(b, way * SKI_AT + move[1], move[0])


SKI_AT = 0.325  # the box's middle from the cabin's when shut: it reaches out over the leaf's outer edge
SKI_BOX = (0.620, 0.260)  # long, deep
SKI_BACK = -(q.HX - 0.055)  # its inner wall: against the leaf at the rim; below, the leaf curves in behind it
SKI_CELLS = (-0.222, -0.074, 0.074, 0.222)  # one pair of skis in each


def ski_box(b: Builder, z: float, dx: float):
    """The aluminium box on a door leaf in which the skis of four stand while their owners sit: rounded in front, a rubber grid on top, open for the snow below."""
    long, deep = SKI_BOX
    x1 = SKI_BACK + dx  # the inner wall
    x0 = x1 - deep
    y0, y1 = FOOT + 0.030, FOOT + q.SKI_TOP
    r = 0.110
    line = [((x1, z - long / 2), (0.0, -1.0))]
    for cx, cz, a0 in ((x0 + r, z - long / 2 + r, -90), (x0 + r, z + long / 2 - r, 180)):
        for k in range(7):
            a = math.radians(a0 - 90 * k / 6)
            line.append(((cx + r * math.cos(a), cz + r * math.sin(a)), (math.cos(a), math.sin(a))))
    line.append(((x1, z + long / 2), (0.0, 1.0)))
    wall = line + [line[0]]
    fast.sweep(b, wall[:-1], [(0.0, y0), (0.0, y1 - 0.012), (-0.010, y1 - 0.012), (-0.010, y0)], ALU)
    fast.sweep(b, line, [(0.004, y0), (0.004, y0 + 0.022), (-0.004, y0 + 0.022), (-0.004, y0)], ALU)  # its foot rim, and the joints of the panels it is bent from
    for k in (-0.16, 0.0, 0.16):
        b.box((x0 - 0.002, (y0 + y1) / 2, z + k), (0.006, y1 - y0 - 0.05, 0.016), GALV)
    b.box((x1 - 0.004, (y0 + y1) / 2 - 0.006, z), (0.010, y1 - y0 - 0.012, long), ALU)
    for y, way, name in ((y0 + 0.045, 1, FLOORING), (y0 + 0.012, -1, ALU)):
        turn_to(b, b.poly([(x, y, zz) for (x, zz), _ in line], name), (0, way, 0))
    # The grid: a rim, and bars between the pairs.
    fast.sweep(b, line, [(0.006, y1 - 0.024), (0.006, y1), (-0.022, y1), (-0.022, y1 - 0.024)], VINYL)
    b.box((x1 - 0.012, y1 - 0.012, z), (0.026, 0.024, long), VINYL)
    xs = (x0 + 0.062, x1 - 0.084)  # a slot in front and behind for a wide board, four wells between, all in one thick plate with round corners
    for x in xs:
        b.box((x, y1 - 0.012, z), (0.024, 0.024, long - (0.03 if x < x1 - 0.1 else 0.02)), VINYL)
    for x, w in ((x0 + 0.036, 0.034), (x1 - 0.048, 0.052)):  # the slots end where the wells do
        for zz in (-0.215, 0.215):
            b.box((x, y1 - 0.012, z + zz), (w, 0.024, 0.090), VINYL)
    lines = [z + k for k in (-0.292, -0.148, 0.0, 0.148, 0.292)]
    for zz in lines:
        b.box(((xs[0] + xs[1]) / 2, y1 - 0.012, zz), (xs[1] - xs[0], 0.024, 0.030), VINYL)
    for za, zc in zip(lines, lines[1:]):
        for x, dx_ in ((xs[0] + 0.012, 1), (xs[1] - 0.012, -1)):
            for zz, dz in ((za + 0.015, 1), (zc - 0.015, -1)):
                bend = (x + dx_ * 0.010, y1 - 0.001, zz + dz * 0.010)
                for m, n in (((x + dx_ * 0.030, y1 - 0.001, zz), bend), (bend, (x, y1 - 0.001, zz + dz * 0.030))):
                    turn_to(b, b.poly([(x, y1 - 0.001, zz), m, n], VINYL), (0, 1, 0))
    for zz in (-0.20, 0.12) if z > 0 else (-0.12, 0.20):  # brackets to the leaf, which curves in behind the box
        for y in (0.12, 0.27):
            back = -(q.HX - q.inset(y)) + dx
            b.box(((x1 + back) / 2, FOOT + y, z + zz), (back - x1 + 0.02, 0.030, 0.040), GALV)
    x, y, _ = Body.at((DOOR, 0.0), 0.66, 0.010)  # what the skis lean on
    b.box((x + dx - 0.004, FOOT + 0.655, z - math.copysign(SKI_AT - q.LEAF / 2, z)), (0.022, 0.034, 0.500), VINYL)


def inside(b: Builder):
    """Two benches across, four guests on each, looking at one another; a grab rail over each door post."""
    seat, wide = FOOT + q.SEAT, 0.905
    for s in (-1, 1):
        b.tube((-0.89, seat - 0.030, s * (q.SEAT_FRONT - 0.010)), (0.89, seat - 0.030, s * (q.SEAT_FRONT - 0.010)), 0.0150, ALU, sides=8)  # the tube along its front edge
        run = [(q.SEAT_FRONT - 0.012, -0.045), (q.SEAT_FRONT, -0.008), (q.SEAT_FRONT + 0.03, 0.004), (0.70, -0.004), (q.SEAT_BACK - 0.03, 0.002), (q.SEAT_BACK - 0.002, 0.030)]
        for (z0, y0), (z1, y1) in zip(run, run[1:]):
            w0, w1 = (wide - 0.125 * smooth01((z - 0.70) / 0.20) for z in (z0, z1))  # cut to the body's round corners
            ring = [(-w0, seat + y0, s * z0), (w0, seat + y0, s * z0), (w1, seat + y1, s * z1), (-w1, seat + y1, s * z1)]
            b.poly(ring if s < 0 else ring[::-1], CLOTH)
        under = [(-wide, seat - 0.045, s * (q.SEAT_FRONT - 0.012)), (wide, seat - 0.045, s * (q.SEAT_FRONT - 0.012)), (wide - 0.125, seat - 0.022, s * q.SEAT_BACK), (0.125 - wide, seat - 0.022, s * q.SEAT_BACK)]
        b.poly(under[::-1] if s < 0 else under, ALU)
        for x in (-1, 1):  # the bench's ends, cut to the same line
            edge = [(x * (wide - 0.125 * smooth01((z - 0.70) / 0.20)), seat + y, s * z) for z, y in (*run, (q.SEAT_BACK, -0.022))]
            for k in range(1, len(edge) - 1):
                turn_to(b, b.poly([edge[0], edge[k], edge[k + 1]], CLOTH), (x, 0, 0))
        # The backrest, padded, up to the window's sill.
        b.box((0, seat + 0.150, s * (q.SEAT_BACK - 0.012)), (1.500, 0.24, 0.036), CLOTH, bevel=0.010)
        for x in (-0.62, 0.62):  # struts to the wall's foot: the floor below stays free for boots
            b.beam((x, seat - 0.040, s * (q.SEAT_FRONT + 0.05)), (x, FOOT + 0.20, s * 0.75), 0.036, 0.020, ALU)
        x, _, z = Body.at((DOOR, s * (GAP + 0.022)), 1.35, -0.075)
        b.pipe([Body.at((DOOR, s * (GAP + 0.022)), 1.02, -0.034), (x, FOOT + 1.05, z), (x, FOOT + 1.58, z), Body.at((DOOR, s * (GAP + 0.022)), 1.62, -0.034)], 0.0125, ALU, sides=6, bend=0.03, steps=2)


HANG = -0.270  # where the arm meets the grip: past the towers' wheels and rope catchers, inside the girder of the station's rail


def _curve(p0, p1, p2, p3, n: int):
    """n + 1 points of a cubic from p0 to p3 with the handles p1 and p2."""
    return [tuple((1 - t) ** 3 * a + 3 * t * (1 - t) ** 2 * b + 3 * t * t * (1 - t) * c + t**3 * d for a, b, c, d in zip(p0, p1, p2, p3)) for t in (k / n for k in range(n + 1))]


ARCH = [(-0.68, 0.082, 0.030), (-0.62, 0.084, 0.034), (-0.42, 0.098, 0.048), (-0.16, 0.116, 0.072), (0.16, 0.116, 0.072), (0.42, 0.098, 0.048), (0.62, 0.084, 0.034), (0.68, 0.082, 0.030)]  # a carrier: z, its middle over the roof, half its depth


def arch(z: float) -> float:
    """The height of a carrier's upper edge."""
    for (z0, y0, h0), (z1, y1, h1) in zip(ARCH, ARCH[1:]):
        if z <= z1:
            t = (z - z0) / (z1 - z0)
            return y0 + h0 + t * (y1 + h1 - y0 - h0)
    return ARCH[-1][1] + ARCH[-1][2]


def hanger(b: Builder):
    """Two arched carriers on four rubber buffers, a forked casting across them, and one bent box-section arm up to the grip."""
    roof = FOOT + 2.03
    for sx in (-1, 1):
        x = sx * 0.545
        section = ((-1, -0.75), (-0.70, -1), (0.70, -1), (1, -0.75), (1, 0.75), (0.70, 1), (-0.70, 1), (-1, 0.75))  # cast: deep in the middle, its edges rounded
        lift._loft(b, [[(x + 0.029 * i, roof + y + h * j, z) for i, j in section] for z, y, h in ARCH], ALU)
        for z in (-0.62, 0.62):
            b.lathe((x, roof, z), (0, 1, 0), [(0.0, -0.075), (0.056, -0.075), (0.056, -0.012), (0.044, 0.0), (0.050, 0.022), (0.044, 0.045), (0.0, 0.046)], [CAST, CAST, VINYL, VINYL, VINYL, CAST], segments=10)
            b.lathe((x, roof + 0.084, z), (0, 1, 0), [(0.0, -0.036), (0.052, -0.036), (0.052, 0.034), (0.0, 0.034)], ALU, segments=12)
            b.lathe((x, roof + 0.114, z), (0, 1, 0), [(0.0, 0.0), (0.036, 0.0), (0.036, 0.030), (0.017, 0.032), (0.017, 0.056), (0.0, 0.058)], [VINYL, VINYL, CAST, GALV, GALV], segments=8)
    top = roof + 0.33  # the pin about which the cabin may swing along the line
    flank = [(0.560, 0.086), (0.560, 0.142), (0.400, 0.158), (0.270, 0.196), (0.175, 0.258), (0.112, 0.340), (0.076, 0.378)]  # hollow curves up to the pin
    ring = [(x, roof + y) for x, y in flank] + [(-x, roof + y) for x, y in reversed(flank)]
    b.plate([(x, y, -0.062) for x, y in ring], (0, 0, 1), 0.124, ALU, bevel=0.013)
    for z in (-1, 1):
        for x in (-0.235, -0.105, 0.105, 0.235):  # its ribs
            b.beam((x, roof + 0.100, z * 0.064), (x * 0.42, roof + (0.205 if abs(x) > 0.2 else 0.290), z * 0.064), 0.022, 0.024, ALU, up=(1, 0, 0))
    b.lathe((0, top, 0), (0, 0, 1), [(0.0, -0.105), (0.024, -0.105), (0.030, -0.085), (0.052, -0.080), (0.052, 0.080), (0.030, 0.085), (0.024, 0.105), (0.0, 0.105)], GALV, segments=14)
    # The arm: out past the wheels of the towers and back in under the rope; thick below, slender above.
    path = [(0.0, top - 0.02), *_curve((-0.05, top + 0.02), (HANG - 0.16, top + 0.12), (HANG - 0.21, top + 0.42), (HANG - 0.175, top + 0.82), 9), *_curve((HANG - 0.150, top + 0.96), (HANG - 0.09, -0.70), (HANG - 0.03, -0.45), (HANG, -0.115), 5)]
    rings = []
    for k, (x, y) in enumerate(path):
        (xa, ya), (xb, yb) = path[max(0, k - 1)], path[min(len(path) - 1, k + 1)]
        d = math.hypot(xb - xa, yb - ya)
        nx, ny = -(yb - ya) / d, (xb - xa) / d
        share = min(1.0, max(0.0, (y - top) / 1.3))
        w, t = 0.086 - 0.030 * share, 0.052 - 0.010 * share  # a flat-sided box, deep in the plane of its bend
        rings.append([(x + nx * w * i, y + ny * w * i, j * t) for i, j in ((-1, -0.72), (-0.84, -1), (0.84, -1), (1, -0.72), (1, 0.72), (0.84, 1), (-0.84, 1), (-1, 0.72))])
    lift._loft(b, rings, ALU)
    b.beam((HANG - 0.052, -0.66, 0), (HANG - 0.026, -0.40, 0), 0.150, 0.110, ALU, up=(1, 0, 0), bevel=0.008)  # the sleeve in which its two lengths meet
    b.box((-0.204, -0.116, 0), (0.252, 0.104, 0.150), CAST, bevel=0.016)  # the head: from the arm in under the rope
    # On the roof over the doors: the crank that turns with a roller in the station's rail, and the rods to both leaves.
    y = FOOT + 1.975
    b.lathe((-0.660, y - 0.02, 0), (0, 1, 0), [(0.0, 0.0), (0.046, 0.0), (0.046, 0.030), (0.020, 0.034), (0.020, 0.105), (0.0, 0.106)], CAST, segments=12)
    b.beam((-0.660, y + 0.062, 0.0), (-0.850, y + 0.062, 0.070), 0.034, 0.014, GALV)
    b.lathe((-0.850, y + 0.075, 0.070), (0, 1, 0), [(0.0, 0.0), (0.030, 0.0), (0.030, 0.026), (0.0, 0.026)], TYRE, segments=10)


def grip(b: Builder):
    """Two pairs of jaws under one friction plate: a cabin with eight weighs twice what a chair does. Rollers, plate and lever are where the fast chair has them."""
    for z in (-0.205, 0.205):
        b.box((-0.008, -0.012, z), (0.060, 0.074, 0.190), CAST, bevel=0.014)
        b.box((-0.092, 0.012, z), (0.078, 0.120, 0.190), CAST, bevel=0.014)
        b.lathe((-0.100, 0.026, z * 1.02), (0, 0, 1), [(0.0, -0.125), (0.046, -0.120), *((0.052 if k % 2 else 0.039, -0.105 + 0.030 * k) for k in range(8)), (0.046, 0.120), (0.0, 0.125)], [CAST, CAST, *[BLUE] * 7, CAST, CAST], segments=8)  # coiled springs between two plates
        b.beam((0, 0.0, z * 1.30), (0, 0.004, z * 1.98), 0.056, 0.044, CAST)
        b.box((-0.075, 0.070, z), (0.026, 0.040, 0.034), CAST)
        y = q.RAIL_TOP + 0.055
        zz = z * 1.46
        b.tube((-0.100, y, zz), (-q.RAIL_OUT - 0.030, y, zz), 0.014, GALV, sides=8)
        b.lathe((-q.RAIL_OUT, y, zz), (1, 0, 0), [(0.0, -0.026), (0.040, -0.026), (0.055, -0.022), (0.055, 0.022), (0.040, 0.026), (0.0, 0.026)], [CAST, TYRE, TYRE, TYRE, CAST], segments=14)
    b.box((-0.098, 0.005, 0), (0.080, 0.100, 0.30), CAST, bevel=0.010)
    b.box((-0.105, -0.055, 0), (0.084, 0.060, 0.150), CAST, bevel=0.008)  # the neck: everything below the rope stays outside the towers' wheels
    b.box((-q.PLATE_OUT, q.PLATE - 0.007, 0), (0.115, 0.014, 0.88), GALV)  # outside the wheels that press on the rope before the station
    for s in (-1, 1):
        b.beam((-q.PLATE_OUT, q.PLATE - 0.007, s * 0.435), (-q.PLATE_OUT, q.PLATE - 0.035, s * 0.520), 0.014, 0.115, GALV, up=(0, 1, 0))
    b.beam((-0.110, 0.045, 0.0), (-0.310, 0.042, 0.0), 0.036, 0.024, GALV, up=(0, 1, 0))
    b.lathe((-0.315, 0.044, 0.0), (0, 0, 1), [(0.0, -0.018), (0.034, -0.018), (0.040, -0.012), (0.040, 0.012), (0.034, 0.018), (0.0, 0.018)], TYRE, segments=12)


def numbers(b: Builder):
    """A blank plate at each end: the game writes every cabin's own number on it."""
    for side in (BACK, FRONT):
        y = 0.33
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
    hx, hz = Body.half(DOOR, 1.94) - 0.055, Body.half(BACK, 1.94) - 0.075

    def skin(x: float, z: float) -> float:
        """The roof's own height: its rings, by how far a place is drawn in."""
        by = min(Body.half(DOOR, 1.94) - q.BOW_SIDE * (z / 0.75) ** 2 - abs(x), Body.half(BACK, 1.94) - q.BOW_END * (x / 0.75) ** 2 - abs(z))
        for (y0, d0), (y1, d1) in zip(ROOF, ROOF[1:]):
            if by <= d1:
                return FOOT + y0 + (y1 - y0) * max(0.0, by - d0) / (d1 - d0)
        return FOOT + ROOF[-1][0]

    def point(u: float, v: float):
        t, v = math.tau * u, 1.0 - (1.0 - v) ** 1.9  # rows close together where it rounds over
        c, s = math.cos(t), math.sin(t)
        k = (abs(c) ** 4 + abs(s) ** 4) ** (-1 / 4)  # a square with soft corners
        x, z = c * k * hx * v, s * k * hz * v
        share = min(1.0, (1.0 - v) * 0.85 / (0.085 + 0.05 * wild(x / 0.3, z / 0.3, 7.0)))  # one cushion, round at its rim, which lies under the roof's skin all the way round
        return x, skin(x, z) - 0.008 + (depth * (0.85 + 0.35 * wild(x / 0.5, z / 0.5, 3.0)) + 0.012) * math.sqrt(1.0 - (1.0 - share) ** 2), z

    b.sheet(point, 28, 6, kit.SNOW, facing=(0, 1, 0))
    for sx in (-1, 1):  # a round ridge on each carrier, following its arch
        def ridge(u: float, v: float, x=sx * 0.545):
            z, across = 1.10 * (u - 0.5), 2.0 * v - 1.0
            full = depth * 0.42 * (0.8 + 0.3 * wild(z / 0.3, x, 5.0)) * math.sqrt(1.0 - (2.0 * abs(u - 0.5)) ** 6)
            return x + across * 0.034, FOOT + 2.03 + arch(z) - 0.006 + full * math.sqrt(max(0.0, 1.0 - across**2)), z

        b.sheet(ridge, 8, 4, kit.SNOW, facing=(0, 1, 0))


# --- the tower -------------------------------------------------------------------------------------


def grating(b: Builder, x0: float, x1: float, z0: float, z1: float, y: float, along_x: bool = False):
    """An open grating one looks through from below: bars the long way between two frames, bearers across."""
    a, c, low, high = (z0, z1, x0, x1) if along_x else (x0, x1, z0, z1)
    n = max(3, round((c - a) / 0.080))
    put = (lambda p, q0, s, t, w: b.box((q0, y - t / 2, p), (s, t, w), ZINC)) if along_x else (lambda p, q0, s, t, w: b.box((p, y - t / 2, q0), (w, t, s), ZINC))
    for k in range(n + 1):
        put(a + (c - a) * k / n, (low + high) / 2, high - low, 0.045 if k in (0, n) else 0.028, 0.020)
    m = max(2, round((high - low) / 0.95))
    for k in range(m + 1):
        q0 = low + (high - low) * k / m
        b.box((q0, y - 0.050, (a + c) / 2) if along_x else ((a + c) / 2, y - 0.050, q0), (0.030, 0.030, c - a) if along_x else (c - a, 0.030, 0.030), ZINC)


def disc_wheel(b: Builder, x: float, y: float, z: float, radius: float = 0.215, segments: int = 30):
    """A tower's wheel of these years: an aluminium flange, the rubber lining's edge inside it, a web set back, a hub with its bolt."""
    r = radius
    half = [(0.0, 0.052), (0.052, 0.048), (0.060, 0.012), (r - 0.056, 0.012), (r - 0.016, 0.036), (r + 0.022, 0.038), (r, 0.013)]
    names = [ZINC, ZINC, lift.GREY, lift.RUBBER, ZINC, ZINC]  # all of one sheet: rings of several cannot be simplified together, and the tower had no third level of detail
    b.lathe((x, y, z), (1, 0, 0), [(d, -o) for d, o in half] + [(d, o) for d, o in reversed(half)], [*names, lift.RUBBER, *reversed(names)], segments=segments)


def rocker(b: Builder, x: float, a, c, pin, gap: float, deep: float, sides=(-1, 1), material: str = ZINC):
    """Two slender side plates that bend down to a pin, with a wheel's axle or a smaller rocker's pin at each end: points are (z, y).
    `sides`: only one plate where a grip has to pass on the other side."""
    e, f = min(0.046, deep * 0.52), 0.014  # the small ones stay low: a swung cabin's grip passes over them
    for side in sides:
        ring = [(pin[0] - 0.07, pin[1] + deep), (a[0] - f, a[1] + e), (a[0] - e, a[1] + f), (a[0] - e, a[1] - f), (a[0] - f, a[1] - e), (pin[0] - 0.07, pin[1] - deep), (pin[0] + 0.07, pin[1] - deep),
                (c[0] + f, c[1] - e), (c[0] + e, c[1] - f), (c[0] + e, c[1] + f), (c[0] + f, c[1] + e), (pin[0] + 0.07, pin[1] + deep)]
        b.plate([(x + side * gap + 0.007, y, z) for z, y in ring], (-1, 0, 0), 0.014, material, bevel=0.004)
    low, high = (gap + 0.026 if side in sides else 0.050 for side in (-1, 1))
    for z, y in (a, c, pin):
        b.tube((x - low, y, z), (x + high, y, z), 0.021, lift.STEEL, sides=6)


def eight_wheels(b: Builder, x: float, rope_y: float, pin_y: float, pitch: float = 0.57, radius: float = 0.215):
    """Eight wheels a side: pairs on short rockers, two of those on a longer one, both on the main beam, so that each carries an eighth of the load."""
    axle, out = rope_y - radius, math.copysign(1, x)
    pair, four = axle - 0.045, axle - 0.165
    for sz in (-1, 1):
        for m in (1.0, 3.0):
            z = sz * m * pitch
            for k in (-0.5, 0.5):
                disc_wheel(b, x, axle, z + k * pitch)
            rocker(b, x, (z - pitch / 2, axle), (z + pitch / 2, axle), (z, pair), 0.066, 0.060)
        rocker(b, x, (sz * 2 * pitch - pitch, pair), (sz * 2 * pitch + pitch, pair), (sz * 2 * pitch, four), 0.090, 0.082)
        mid, low = sz * 2 * pitch, rope_y - 0.205  # a bar below the grips' way that catches a rope which jumps the flange
        b.pipe([(x + out * 0.07, axle - 0.05, mid - 0.10), (x + out * 0.135, axle - 0.05, mid - 0.10), (x + out * 0.135, low, mid - 0.32), (x + out * 0.135, low, mid + 0.32), (x + out * 0.135, axle - 0.05, mid + 0.10), (x + out * 0.07, axle - 0.05, mid + 0.10)], 0.012, ZINC, sides=5, bend=0.04, steps=1)
    rocker(b, x, (-2 * pitch, four), (2 * pitch, four), (0.0, pin_y), 0.112, 0.115)


def tower(b: Builder, snow: float = 0.0):
    """A round mast with a box beam across, eight wheels a side, gratings one reaches from the ladder, and the portal above from which the rope is lifted."""
    rope, h = q.TOWER_ROPE, q.HALF
    pin = rope - 0.62
    lift.cast(b, (0, (0.28 - lift.TOWER_FOUNDATION) / 2, 0), (1.90, 0.28 + lift.TOWER_FOUNDATION, 1.90), 0.04)
    fast.mast(b, 0.28, pin - 0.14, 0.47, 0.330)
    b.box((0, pin - 0.130, 0), (0.92, 0.03, 0.72), ZINC, bevel=0.004)
    reach = h - 0.17
    b.box((0, pin, 0), (2 * reach, 0.30, 0.28), ZINC, bevel=0.010)
    for sx in (-1, 1):
        for z in (-0.10, 0.10):  # brackets under the beam
            b.plate([(sx * 0.30, pin - 0.15, z - 0.008), (sx * 1.05, pin - 0.15, z - 0.008), (sx * 0.30, pin - 0.72, z - 0.008)][:: sx], (0, 0, 1), 0.016, ZINC)
        b.box((sx * reach, pin, 0), (0.024, 0.40, 0.40), ZINC, bevel=0.003)
        for y in (-0.15, 0.15):
            for z in (-0.15, 0.15):
                lift.bolt(b, (sx * (reach + 0.012), pin + y, z), (sx, 0, 0), 0.020)
        b.tube((sx * (reach - 0.05), pin, 0), (sx * (h + 0.128), pin, 0), 0.046, lift.STEEL, sides=12)
        eight_wheels(b, sx * h, rope, pin)
        # The gratings: one beside the wheels as long as their row, on struts from the beam; one along the beam that joins both to the ladder.
        x = sx * (h - 0.50)
        grating(b, x - 0.24, x + 0.24, -2.20, 2.20, pin + 0.185)
        for s in (-1, 1):
            b.beam((x, pin - 0.05, s * 0.14), (x, pin + 0.13, s * 1.75), 0.060, 0.050, ZINC)
            rail = x - sx * 0.23
            b.pipe([(rail, pin + 0.19, s * 0.75), (rail, pin + 1.24, s * 0.75), (rail, pin + 1.24, s * 2.17), (rail, pin + 0.19, s * 2.17)], 0.0160, ZINC, sides=5, bend=0.12, steps=2)
            b.tube((rail, pin + 0.72, s * 0.75), (rail, pin + 0.72, s * 2.17), 0.0130, ZINC, sides=5)
        # The lifting portal: a leg on each side, a beam over both ropes with an eye for the hoist above each.
        b.section((sx * 1.36, pin + 0.14, 0), (sx * 1.92, rope + 1.10, 0), lift.i_beam(0.15, 0.13, 0.008, 0.011), ZINC, up=(0, 0, 1))
        b.beam((sx * 0.62, pin + 0.13, 0), (sx * 1.66, rope + 0.42, 0), 0.055, 0.055, ZINC)
        b.plate([(sx * h - 0.07, rope + 1.05, -0.010), (sx * h + 0.07, rope + 1.05, -0.010), (sx * h + 0.035, rope + 0.90, -0.010), (sx * h - 0.035, rope + 0.90, -0.010)], (0, 0, 1), 0.020, ZINC)
    b.section((-h - 0.22, rope + 1.15, 0), (h + 0.22, rope + 1.15, 0), lift.i_beam(0.18, 0.13, 0.008, 0.012), ZINC)
    inner = h - 0.74
    grating(b, -inner, inner, -0.66, -0.17, pin + 0.185, along_x=True)
    b.pipe([(-inner, pin + 0.19, -0.67), (-inner, pin + 1.24, -0.67), (-0.24, pin + 1.24, -0.67), (-0.24, pin + 0.19, -0.67)], 0.0160, ZINC, sides=5, bend=0.12, steps=2)  # open where the ladder arrives
    b.pipe([(inner, pin + 0.19, -0.67), (inner, pin + 1.24, -0.67), (0.24, pin + 1.24, -0.67), (0.24, pin + 0.19, -0.67)], 0.0160, ZINC, sides=5, bend=0.12, steps=2)
    lift.ladder(b, 0.0, -0.74, 0.50, pin + 1.24)
    lift.tower_plates(b, 2.95, -0.79)
    if snow:
        slope.snow_line(b, (-1.2, pin + 0.153, 0), (1.2, pin + 0.153, 0), 0.24, snow * 0.5, 3.0, n=4, step=0.24)
        for sx in (-1, 1):
            slope.snow_pad(b, sx * (h - 0.50) - 0.18, sx * (h - 0.50) + 0.20, -2.10, 2.10, pin + 0.200, snow * 0.4, 7.0 + sx, n=3)
        slope.snow_mound(b, 0.0, 0.0, 1.75, 1.65, 0.34, 5.0, below=1.2, rings=7, sides=18)


# --- the station: what carries, turns and moves -------------------------------------------------------


def loop(off: float, z1: float, steps: int = 26):
    """A rail's line `off` metres outside the rope: up the arriving side (-X) from z1, round the bend, back along the leaving side. Points with their outward direction."""
    r = q.HALF + off
    line = [((-r, z1), (-1.0, 0.0)), ((-r, q.SLOW_TO), (-1.0, 0.0)), ((-r, -0.5), (-1.0, 0.0))]
    for k in range(steps + 1):
        a = math.pi * k / steps
        line.append(((-r * math.cos(a), q.TURN - r * math.sin(a)), (-math.cos(a), -math.sin(a))))
    return line + [((r, -0.5), (1.0, 0.0)), ((r, q.SLOW_TO), (1.0, 0.0)), ((r, z1), (1.0, 0.0))]


def along(line, s: float):
    """(point, outward direction) `s` metres along a line."""
    for (p, n), (r, m) in zip(line, line[1:]):
        d = math.dist(p, r)
        if s <= d:
            t = s / d
            nx, nz = n[0] + (m[0] - n[0]) * t, n[1] + (m[1] - n[1]) * t
            e = math.hypot(nx, nz)
            return (p[0] + (r[0] - p[0]) * t, p[1] + (r[1] - p[1]) * t), (nx / e, nz / e)
        s -= d
    return line[-1]


def length(line) -> float:
    return sum(math.dist(p, r) for (p, _), (r, _) in zip(line, line[1:]))


BEAM = ROPE + 1.02  # the middle of the two main beams
CARRIER = 0.44  # the box girder that carries the rail: this far outside the rope


def column(b: Builder, z: float, top: float, radius: float):
    """A round column of painted steel: a bolted foot with gussets on its block, a head that carries both main beams."""
    paint = "ColumnGrey"
    st.block(b, 0, z, 0.16, 1.50, 1.50)
    b.lathe((0, 0.16, z), (0, 1, 0), [(radius, 0.0), (radius + 0.17, 0.0), (radius + 0.17, 0.035), (radius, 0.040)], paint, segments=28)
    for k in range(10):
        a = math.tau * (k + 0.5) / 10
        c, s = math.cos(a), math.sin(a)
        b.tube((c * (radius + 0.10), 0.19, z + s * (radius + 0.10)), (c * (radius + 0.10), 0.26, z + s * (radius + 0.10)), 0.024, ZINC, sides=6)
        a += math.tau / 20
        c, s = math.cos(a), math.sin(a)
        b.plate([(c * d + s * 0.006, y, z + s * d - c * 0.006) for d, y in ((radius - 0.01, 0.195), (radius + 0.15, 0.195), (radius + 0.15, 0.22), (radius - 0.01, 0.42))], (-s, 0, c), 0.012, paint)
    b.tube((0, 0.18, z), (0, top - 0.16, z), radius, paint, sides=28)
    b.box((0, top - 0.09, z), (1.52, 0.18, 0.46), paint, bevel=0.010)
    for sx in (-1, 1):
        b.plate([(sx * (radius - 0.01), top - 0.18, z - 0.010), (sx * 0.70, top - 0.18, z - 0.010), (sx * (radius - 0.01), top - 0.62, z - 0.010)][:: sx], (0, 0, 1), 0.020, paint)


def frame(b: Builder):
    """The main beams over the wheel from the back of the bend to the line, on two columns in the hall and two under the hood."""
    top = BEAM - 0.19
    for z in (q.TURN, q.SLOW_TO - 0.6, *q.COLUMNS):
        column(b, z, top, 0.36)
    for sx in (-1, 1):
        b.section((sx * 0.55, BEAM, q.TURN - 1.6), (sx * 0.55, BEAM, q.GUIDE + 0.35), lift.i_beam(0.36, 0.18, 0.012, 0.018), BLUE)
    arm = ROPE + 0.735
    for z in (-2.2, 0.0, 2.2, 4.6, 6.3, 8.0, 9.7, 11.4, 13.1, 14.8):
        b.section((-q.HALF - 0.62, arm, z), (q.HALF + 0.62, arm, z), lift.i_beam(0.17, 0.11, 0.008, 0.011), BLUE)
    for k in range(5):  # spokes from the bend's column to its rail
        a = math.pi * k / 4
        c, s = -math.cos(a), -math.sin(a)
        r0 = 0.0 if k not in (0, 4) else 0.55
        b.section((c * r0, arm, q.TURN + s * r0), (c * (q.HALF + 0.62), arm, q.TURN + s * (q.HALF + 0.62)), lift.i_beam(0.17, 0.11, 0.008, 0.011), BLUE)


def rails(b: Builder):
    """The girder all the way round, with the ledge on its inner side on which the grips' rollers run, and the posts it hangs from. The cabins' arms pass below it."""
    y = ROPE + q.RAIL_TOP
    end = q.COUPLE_TO - 0.05
    fast.sweep(b, loop(CARRIER, end), [(-0.065, y - 0.045), (0.065, y - 0.045), (0.065, y + 0.250), (-0.065, y + 0.250)], BLUE)
    fast.sweep(b, loop(q.RAIL_OUT, end), [(-0.010, y - 0.024), (CARRIER - q.RAIL_OUT - 0.060, y - 0.024), (CARRIER - q.RAIL_OUT - 0.060, y), (-0.010, y)], GALV)
    line = loop(CARRIER, end)
    total = length(line)
    count = round((total - 1.0) / 1.72)
    low, high = y + 0.240, ROPE + 0.660
    for k in range(count + 1):
        (x, z), (nx, nz) = along(line, 0.5 + (total - 1.0) * k / count)
        yaw = math.degrees(math.atan2(-nz, nx))
        b.box((x, (low + high) / 2, z), (0.110, high - low, 0.110), BLUE, yaw=yaw)
        b.box((x, low + 0.008, z), (0.125, 0.018, 0.22), BLUE, yaw=yaw)
        b.box((x, high - 0.008, z), (0.150, 0.018, 0.24), BLUE, yaw=yaw)


def tyres(b: Builder):
    """The two rows that slow the cabins and send them off again, each tyre on its own axle in a long beam, with belts from one to the next."""
    y, r, pitch = ROPE + q.PLATE + 0.233, 0.235, 0.54
    count = round((q.TYRES_TO - q.SLOW_TO) / pitch)
    for sx in (-1, 1):
        x, inner = sx * (q.HALF + q.PLATE_OUT), sx * (q.HALF - 0.180)
        b.section((inner, y, q.SLOW_TO - 0.1), (inner, y, q.TYRES_TO + 0.1), lift.channel(0.18, 0.065, 0.008, flip=sx > 0), BLUE)
        for k in range(count):
            z = q.SLOW_TO + pitch * (k + 0.5)
            b.lathe((x, y, z), (1, 0, 0), [(0.120, -0.040), (r - 0.012, -0.048), (r, 0.0), (r - 0.012, 0.048), (0.120, 0.040)], TYRE, segments=12)
            b.lathe((x, y, z), (1, 0, 0), [(0.0, -0.030), (0.122, -0.034), (0.122, 0.034), (0.0, 0.030)], CAST, segments=7)
            b.tube((x - sx * 0.03, y, z), (inner - sx * 0.035, y, z), 0.022, GALV, sides=5, caps=False)
            b.lathe((x - sx * 0.125, y, z), (sx, 0, 0), [(0.0, -0.020), (0.064, -0.020), (0.064, 0.020), (0.0, 0.020)], CAST, segments=7)
            if k + 1 < count:
                for up in (-1, 1):
                    b.beam((x - sx * (0.117 + 0.016 * (k % 2)), y + up * 0.060, z), (x - sx * (0.117 + 0.016 * (k % 2)), y + up * 0.060, z + pitch), 0.007, 0.013, TYRE)
        for z in (4.6, 6.3, 8.0, 9.7, 11.4, 13.1):
            b.box((inner, ROPE + 0.560, z), (0.060, 0.25, 0.080), GALV)


def chain(b: Builder):
    """The chain past the platform and round the bend: it runs under the girder, beside the cabins' arms, and pushes them with a finger every 0.20 m."""
    line = loop(CARRIER, q.SLOW_TO)
    y = ROPE + q.RAIL_TOP - 0.045
    fast.sweep(b, line, [(-0.050, y - 0.012), (0.050, y - 0.012), (0.050, y), (-0.050, y)], GALV)
    fast.sweep(b, line, [(-0.022, y - 0.052), (0.022, y - 0.052), (0.022, y - 0.012), (-0.022, y - 0.012)], TYRE)
    total = length(line)
    for k in range(int((total - 0.2) / 0.20)):
        (x, z), (nx, nz) = along(line, 0.1 + 0.20 * k)
        tx, tz = nz, -nx
        b.beam((x - nx * 0.010, y - 0.034, z - nz * 0.010), (x - nx * 0.092 + tx * 0.045, y - 0.060, z - nz * 0.092 + tz * 0.045), 0.040, 0.026, TYRE if k % 14 else fast.ORANGE)


def plated_wheel(b: Builder):
    """The rope's wheel: a disc of plate between hub and rim with ribs above and below, holes to lift it by, the groove lined with rubber."""
    r, y = q.WHEEL, ROPE
    b.lathe((0, y, 0), (0, 1, 0), [(0.20, -0.012), (r - 0.13, -0.012), (r - 0.13, -0.085), (r + 0.030, -0.085), (r + 0.050, -0.055), (r + 0.008, -0.018), (r - 0.018, 0.0), (r + 0.008, 0.018), (r + 0.050, 0.055), (r + 0.030, 0.085), (r - 0.13, 0.085), (r - 0.13, 0.012), (0.20, 0.012)],
            [BLUE, CAST, CAST, CAST, TYRE, TYRE, TYRE, TYRE, CAST, CAST, CAST, BLUE], segments=64)
    b.lathe((0, y, 0), (0, 1, 0), [(0.0, -0.200), (0.150, -0.200), (0.165, -0.180), (0.210, -0.160), (0.210, 0.160), (0.165, 0.170), (0.0, 0.170)], CAST, segments=24)
    for k in range(10):
        a = math.tau * k / 10
        c, s = math.cos(a), math.sin(a)
        for up in (-1, 1):
            b.plate([(c * d + s * 0.008, y + up * h, s * d - c * 0.008) for d, h in ((0.20, 0.010), (r - 0.128, 0.010), (r - 0.128, 0.060), (0.20, 0.145))], (-s, 0, c), 0.016, BLUE)
        a += math.pi / 10
        for up in (-1, 1):  # the holes: dark discs a hair off the plate, for nobody comes near enough to look through
            b.lathe((math.cos(a) * r * 0.62, y + up * 0.0125, math.sin(a) * r * 0.62), (0, up, 0), [(0.130, 0.0), (0.130, 0.006), (0.105, 0.006), (0.100, 0.001), (0.0, 0.001)], [BLUE, BLUE, BLUE, TYRE], segments=12)


def wheel(b: Builder, driven: bool):
    """The rope's wheel in front of the bend. Driven: gearbox and motor stand under it in a cage. Otherwise its bearing slides on the main beams, held by a ram."""
    plated_wheel(b)
    top = BEAM - 0.18
    b.box((0, top - 0.03, 0), (1.36, 0.06, 1.05), GALV, bevel=0.006)
    b.lathe((0, top - 0.06, 0), (0, -1, 0), [(0.0, 0.0), (0.33, 0.0), (0.33, 0.032), (0.235, 0.055), (0.220, 0.330), (0.165, 0.365), (0.165, top - 0.06 - ROPE - 0.16), (0.0, top - 0.06 - ROPE - 0.16)], CAST, segments=26)
    if driven:
        # The gearbox stands upright under the wheel, as thick as a barrel: two housings bolted together, the motor's bevel gear in its foot.
        b.lathe((0, 0, 0), (0, 1, 0), [(0.0, 1.60), (0.44, 1.60), (0.44, 2.14), (0.52, 2.16), (0.52, 2.26), (0.46, 2.28), (0.46, 3.06), (0.52, 3.08), (0.52, 3.18), (0.40, 3.24), (0.36, 3.66), (0.27, 3.74), (0.27, ROPE - 0.19), (0.0, ROPE - 0.19)], BLUE, segments=28)
        for y in (2.15, 3.07):
            for k in range(14):
                a = math.tau * k / 14
                lift.bolt(b, (math.cos(a) * 0.49, y + 0.115, math.sin(a) * 0.49), (0, 1, 0), 0.020)
        st.block(b, 0, 0.30, 0.24, 1.70, 2.40)
        for sx in (-1, 1):
            b.section((sx * 0.45, 0.45, -0.70), (sx * 0.45, 0.45, 1.40), lift.i_beam(0.42, 0.19, 0.012, 0.018), BLUE)
        st.gearbox(b, (0, 1.14, 0), (1.00, 0.96, 0.94), flange_top=True)
        st.motor(b, (0, 1.06, 0.54), length=0.98, radius=0.30, axis=(0, 0, 1), box_side=(1, 0, 0))
        cage(b, 1.02, -0.95, 1.72, 2.30)
    else:
        b.tube((0, top + 0.06, 0.50), (0, top + 0.06, 1.75), 0.085, BLUE, sides=14)
        b.tube((0, top + 0.06, 1.70), (0, top + 0.06, 2.85), 0.050, lift.STEEL, sides=12)
        b.box((0, top + 0.06, 2.92), (1.20, 0.22, 0.15), BLUE, bevel=0.008)
        b.pipe([(0.08, top + 0.09, 0.66), (0.27, top + 0.18, 0.9), (0.44, top + 0.11, 3.0)], 0.015, TYRE, sides=6, bend=0.1, steps=2)


def cage(b: Builder, x: float, z0: float, z1: float, top: float):
    """The fence round what turns. A mesh would be a picture; bars tell the same from three metres."""
    for s in (-1, 1):
        for z in (z0, z1):
            b.box((s * x, (top + 0.10) / 2, z), (0.05, top - 0.10, 0.05), GALV)
        for y in (0.26, 1.20, top - 0.02):
            b.box((s * x, y, (z0 + z1) / 2), (0.035, 0.035, z1 - z0), GALV)
        for k in range(1, 14):
            b.tube((s * x, 0.26, z0 + (z1 - z0) * k / 14), (s * x, top - 0.02, z0 + (z1 - z0) * k / 14), 0.0055, GALV, sides=4, caps=False)
    for z in (z0, z1):
        for y in (0.26, 1.20, top - 0.02):
            b.box((0, y, z), (2 * x, 0.035, 0.035), GALV)
        for k in range(1, 11):
            b.tube((-x + 2 * x * k / 11, 0.26, z), (-x + 2 * x * k / 11, top - 0.02, z), 0.0055, GALV, sides=4, caps=False)


def guides(b: Builder, above: bool):
    """The wheels that lead the rope in level: on its back where it climbs away from the station, under it where it falls."""
    arm, z = ROPE + (st.PIN_OFF if above else -st.PIN_OFF), q.GUIDE
    b.box((0, arm, z), (2 * q.HALF + 0.20, 0.18, 0.16), GALV, bevel=0.008)
    for sx in (-1, 1):
        b.box((sx * 0.55, (BEAM - 0.18 + arm) / 2, z), (0.16, abs(BEAM - 0.18 - arm) + 0.10, 0.16), GALV, bevel=0.006)
        b.beam((sx * 0.62, max(arm, BEAM - 0.26), z), (sx * 1.70, arm + (0.02 if above else 0.06), z), 0.09, 0.07, GALV)
        if above:  # the train of a tower, turned over
            b.push_axes((0, 2 * ROPE, z), (1, 0, 0), (0, -1, 0))
        else:
            b.push((0, 0, z))
        for k in (-0.5, 0.5):
            disc_wheel(b, sx * q.HALF, ROPE - 0.215, k * 0.52, segments=14)
        rocker(b, sx * q.HALF, (-0.26, ROPE - 0.215), (0.26, ROPE - 0.215), (0.0, ROPE - st.PIN_OFF), 0.062, 0.050, sides=(-sx,) if above else (-1, 1))
        b.pop()


GUIDE_RAIL = q.HALF - 0.42 - 0.075  # where the roller under a cabin runs along: inside the bend


def floor_rail(b: Builder):
    """The red rail in the floor that keeps a cabin from swinging while people get in, on feet, from the line round to the line; and a second one at the fender's height
    round the back of the wheel's cage where nobody walks."""
    off = GUIDE_RAIL - q.HALF
    line = loop(off, q.GUIDE + 0.6)
    y = ROPE + FOOT - 0.070
    fast.sweep(b, line, [(-0.014, y - 0.055), (0.014, y - 0.055), (0.014, y + 0.045), (-0.014, y + 0.045)], RED)
    total = length(line)
    for k in range(26):
        (x, z), (nx, nz) = along(line, 0.5 + (total - 1.0) * k / 25)
        b.box((x - nx * 0.055, 0.042, z - nz * 0.055), (0.13, 0.060, 0.090), RED, yaw=math.degrees(math.atan2(-nz, nx)))


# --- the hall -----------------------------------------------------------------------------------------

OVER, SHEET = 1.15, 0.10  # the roof's reach over the walls; its thickness
SLOPE = math.tan(math.radians(q.PITCH))


def roof_y(x: float) -> float:
    """The roof's upper side."""
    return q.WALL + 0.34 + (q.HALL_SIDE - abs(x)) * SLOPE


def turn_to(b: Builder, face, way):
    """Makes a face look the way it is seen from."""
    face.normal_update()
    if face.normal.dot(to_blender(b.direction(way))) < 0:
        face.normal_flip()


def flat(b: Builder, corners, material: str, us, vs, facing):
    """A flat face with its own place on a strip: `us` in metres along it, `vs` shares of its height."""
    verts = [b.bm.verts.new(to_blender(b.world(c))) for c in corners]
    f = b.bm.faces.new(verts)
    b._paint([f], material)
    _, v0, _, v1 = b._band_rect(material)
    b._set_uv(f, {v: (u / SHEET_METRES, v0 + (v1 - v0) * t) for v, u, t in zip(verts, us, vs)})
    turn_to(b, f, facing)


def roof(b: Builder):
    """Two slopes of brown ribbed sheet, white sheet under them, a fascia all round, and the ridge's cap."""
    z0, z1, half = q.HALL_BACK - OVER, q.HALL_FRONT + OVER + 0.25, q.HALL_SIDE + OVER
    pieces = 5
    for sx in (-1, 1):
        for k in range(pieces):  # sheets lapped down the slope: a strip of the texture each, so its ribs keep their size
            a, c = half * k / pieces, half * (k + 1) / pieces
            lap = 0.012
            flat(b, [(sx * c, roof_y(c) + lap * 0, z0), (sx * c, roof_y(c), z1), (sx * a, roof_y(a) + lap, z1), (sx * a, roof_y(a) + lap, z0)], RIB_BROWN, (z0, z1, z1, z0), (0.04, 0.04, 0.96, 0.96), (sx * 0.29, 1, 0))
        for k in range(16):  # raised ribs near the eaves and all the way up: what one sees from the piste above
            z = z0 + (z1 - z0) * (k + 0.5) / 16
            b.beam((sx * half, roof_y(half) + 0.022, z), (sx * 0.05, roof_y(0.05) + 0.030, z), 0.044, 0.050, BROWN)
        y = lambda x: roof_y(x) - SHEET  # noqa: E731
        for k in range(pieces):  # what one sees from the platform: white ribbed sheet, as on the hood
            a, c = half * k / pieces, half * (k + 1) / pieces
            flat(b, [(sx * a, y(a), z0), (sx * c, y(c), z0), (sx * c, y(c), z1), (sx * a, y(a), z1)], RIB_WHITE, (z0, z0, z1, z1), (0.96, 0.04, 0.04, 0.96), (0, -1, 0))
        b.box((sx * (half + 0.012), roof_y(half) - 0.085, (z0 + z1) / 2), (0.034, 0.23, z1 - z0), kit.HEWN, bevel=0.006)
        b.section((sx * (half + 0.095), roof_y(half) - 0.075, z0), (sx * (half + 0.095), roof_y(half) - 0.075, z1), [(-0.065, 0.05), (-0.060, -0.02), (-0.030, -0.055), (0.030, -0.055), (0.060, -0.02), (0.065, 0.05), (0.055, 0.05), (0.050, -0.015), (0.025, -0.045), (-0.025, -0.045), (-0.050, -0.015), (-0.055, 0.05)], BROWN)
        for k in range(13):  # the rafters' ends under the eaves
            z = q.HALL_BACK + 0.12 + (q.HALL_FRONT - q.HALL_BACK - 0.24) * k / 12
            b.beam((sx * (q.HALL_SIDE - 0.05), y(q.HALL_SIDE - 0.05) - 0.085, z), (sx * (half - 0.03), y(half - 0.03) - 0.085, z), 0.17, 0.11, kit.HEWN)
        for x in (0.25, 3.25, q.HALL_SIDE - 0.10):  # and the purlins' at the gables
            for za, zc in ((z0 + 0.03, q.HALL_BACK + 0.06), (q.HALL_FRONT - 0.06, z1 - 0.03)):
                b.box((sx * x, y(x) - 0.13, (za + zc) / 2), (0.14, 0.22, zc - za), kit.HEWN)
        for z in (z0, z1):
            s = 1 if z > 0 else -1
            b.beam((sx * half, roof_y(half) - 0.085, z + s * 0.012), (0.0, roof_y(0) - 0.085, z + s * 0.012), 0.23, 0.034, kit.HEWN)
    b.beam((0, roof_y(0) + 0.035, z0), (0, roof_y(0) + 0.035, z1), 0.05, 0.34, BROWN)


def trusses(b: Builder):
    """Steel frames of the hall: posts in the side walls, rafters, a tie with a middle post; and the purlins."""
    for z in (q.HALL_BACK + 0.32, -7.4, -3.6, 0.2, q.HALL_FRONT - 0.32):
        for sx in (-1, 1):
            x = sx * (q.HALL_SIDE - 0.27)
            b.section((x, 0.1, z), (x, roof_y(x) - 0.30, z), lift.i_beam(0.20, 0.18, 0.010, 0.014), BLUE, up=(1, 0, 0))
            b.section((sx * (q.HALL_SIDE - 0.10), roof_y(q.HALL_SIDE) - 0.33, z), (0.0, roof_y(0) - 0.33, z), lift.i_beam(0.24, 0.13, 0.009, 0.013), BLUE)
            b.beam((x, roof_y(x) - 1.05, z), (sx * (q.HALL_SIDE - 1.15), roof_y(q.HALL_SIDE - 1.15) - 0.42, z), 0.09, 0.09, BLUE)
        b.tube((-q.HALL_SIDE + 0.3, q.WALL + 0.16, z), (q.HALL_SIDE - 0.3, q.WALL + 0.16, z), 0.030, BLUE, sides=8)
        b.tube((0, q.WALL + 0.16, z), (0, roof_y(0) - 0.36, z), 0.026, BLUE, sides=8)
    for x in (-5.0, -3.4, -1.75, 0.0, 1.75, 3.4, 5.0):
        b.box((x, roof_y(x) - 0.165, (q.HALL_BACK + q.HALL_FRONT) / 2), (0.10, 0.13, q.HALL_FRONT - q.HALL_BACK - 0.1), kit.HEWN)


SILL_Y, GLASS_Y = 1.05, 3.15  # the concrete's top, the windows' head


def wall(b: Builder, rng: random.Random, length_: float, windows, doors, top, snow: float, between: bool = False):
    """One wall in its own frame (x along it, z outwards): concrete to the sill, boards above, a band of large windows, doorways (x0, x1) without a leaf.
    `between`: its concrete stands between that of its neighbours, so that no two faces lie in one plane at the corners."""
    t = 0.26
    cuts = sorted(doors)
    runs, x = [], 0.0
    for a, c in cuts:
        runs.append((x, a))
        x = c
    runs.append((x, length_))
    for a, c in runs:
        if between:
            a, c = a + (t + 0.004 if a == 0.0 else 0.0), c - (t + 0.004 if c == length_ else 0.0)
        if c - a > 0.02:
            lift.cast(b, ((a + c) / 2, (SILL_Y - st.DEEP) / 2, -t / 2), (c - a, SILL_Y + st.DEEP, t), 0.02)
            b.box(((a + c) / 2, SILL_Y + 0.014, -t / 2 + 0.030), (c - a, 0.030, t + 0.05), GALV, bevel=0.003)
    head = 2.70
    openings = [(a, SILL_Y, c, GLASS_Y) for a, c in windows] + [(a, 0.0, c, head) for a, c in cuts]
    for a, c in runs:
        inner = [(x0 - a, y0, x1 - a, y1) for x0, y0, x1, y1 in openings if y0 > 0.5 and x0 >= a - 0.01 and x1 <= c + 0.01]
        with b.push((a, 0, -0.020)):
            kit.board_wall(b, kit.Wall(b, (0, 0, 0), 0, c - a), SILL_Y + 0.03, lambda x, a=a: top(x + a), rng, tip=0.0, board=0.24, openings=inner, storey=SILL_Y - 1.0, corners=False)
    for a, c in cuts:
        with b.push((a, 0, -0.020)):
            kit.board_wall(b, kit.Wall(b, (0, 0, 0), 0, c - a), head, lambda x, a=a: top(x + a), rng, tip=0.0, board=0.24, storey=SILL_Y - 1.0, corners=False)
        for x in (a, c):  # the doorway's steel frame
            b.box((x + (0.03 if x == a else -0.03), head / 2, -t / 2), (0.07, head, t + 0.08), BLUE, bevel=0.004)
        b.box(((a + c) / 2, head - 0.035, -t / 2), (c - a, 0.09, t + 0.08), BLUE, bevel=0.004)
    # The inside: boards as well, cut round what is open.
    marks = sorted({0.0, length_, *(v for o in openings for v in (o[0], o[2]))})
    for a, c in zip(marks, marks[1:]):
        n = max(1, round((c - a) / 0.42))
        for k in range(n):
            x0, x1 = a + (c - a) * k / n, a + (c - a) * (k + 1) / n
            holes = sorted((o[1], o[3]) for o in openings if o[0] < (x0 + x1) / 2 < o[2])
            start = SILL_Y + 0.03
            for low, high in [*holes, (None, None)]:
                y0, y1 = (top(x0) - 0.05, top(x1) - 0.05) if low is None else (low, low)
                if min(y0, y1) - start > 0.03:
                    b.poly([(x1, start, -t + 0.02), (x0, start, -t + 0.02), (x0, y0, -t + 0.02), (x1, y1, -t + 0.02)], PANEL)
                start = high if high else start
    for a, c in windows:
        window(b, a, c, snow)


def window(b: Builder, a: float, c: float, snow: float):
    """Panes in a brown steel frame, a mullion every metre and a quarter."""
    n = max(1, round((c - a) / 1.25))
    z = -0.12
    for y in (SILL_Y + 0.055, GLASS_Y - 0.03):
        b.box(((a + c) / 2, y, z), (c - a, 0.06, 0.14), BROWN, bevel=0.004)
    b.box(((a + c) / 2, GLASS_Y - 0.62, z), (c - a, 0.045, 0.07), BROWN)
    for x in (a + 0.012, c - 0.012):  # the reveal through the wall
        b.box((x, (SILL_Y + GLASS_Y) / 2 + 0.01, -0.125), (0.026, GLASS_Y - SILL_Y - 0.02, 0.262), kit.HEWN)
    b.box(((a + c) / 2, GLASS_Y - 0.008, -0.125), (c - a, 0.022, 0.262), kit.HEWN)
    for k in range(n + 1):
        x = a + (c - a) * k / n
        b.box((min(c - 0.03, max(a + 0.03, x)), (SILL_Y + GLASS_Y) / 2, z), (0.06, GLASS_Y - SILL_Y - 0.09, 0.12), BROWN)
    for off, turn in ((z + 0.004, 1), (z - 0.004, -1)):
        b.poly([(a, SILL_Y + 0.05, off), (c, SILL_Y + 0.05, off), (c, GLASS_Y - 0.04, off), (a, GLASS_Y - 0.04, off)][::turn], "CarGlass")
    b.box(((a + c) / 2, GLASS_Y + 0.012, 0.020), (c - a + 0.10, 0.026, 0.15), kit.HEWN)  # a drip board over it
    if snow:
        slope.snow_pad(b, a + 0.03, c - 0.03, -0.05, 0.05, SILL_Y + 0.030, snow * 0.22, a * 1.7 + c, n=3)


STROKES = {  # letters 1 high on a base of 0.72, as polylines; built from flat bars
    "G": ([(0.70, 0.80), (0.55, 0.97), (0.36, 1.0), (0.16, 0.92), (0.03, 0.70), (0.0, 0.5), (0.03, 0.30), (0.16, 0.08), (0.36, 0.0), (0.58, 0.05), (0.70, 0.20), (0.70, 0.46), (0.40, 0.46)],),
    "O": ([(0.36, 1.0), (0.16, 0.92), (0.03, 0.70), (0.0, 0.5), (0.03, 0.30), (0.16, 0.08), (0.36, 0.0), (0.56, 0.08), (0.69, 0.30), (0.72, 0.5), (0.69, 0.70), (0.56, 0.92), (0.36, 1.0)],),
    "N": ([(0.0, 0.0), (0.0, 1.0)], [(0.66, 0.0), (0.66, 1.0)], [(0.02, 0.952), (0.64, 0.048)]),
    "D": ([(0.0, 0.0), (0.0, 1.0), (0.32, 1.0), (0.54, 0.90), (0.67, 0.68), (0.69, 0.5), (0.67, 0.32), (0.54, 0.10), (0.32, 0.0), (0.0, 0.0)],),
    "E": ([(0.58, 1.0), (0.0, 1.0), (0.0, 0.0), (0.58, 0.0)], [(0.0, 0.52), (0.50, 0.52)]),
    "L": ([(0.0, 1.0), (0.0, 0.0), (0.54, 0.0)],),
    "B": ([(0.0, 0.0), (0.0, 1.0), (0.36, 1.0), (0.54, 0.92), (0.58, 0.76), (0.52, 0.60), (0.36, 0.53), (0.0, 0.53)], [(0.36, 0.53), (0.58, 0.44), (0.65, 0.27), (0.57, 0.08), (0.38, 0.0), (0.0, 0.0)]),
    "A": ([(0.0, 0.0), (0.315, 0.972)], [(0.365, 0.972), (0.68, 0.0)], [(0.12, 0.32), (0.56, 0.32)]),
    "H": ([(0.0, 0.0), (0.0, 1.0)], [(0.64, 0.0), (0.64, 1.0)], [(0.0, 0.52), (0.64, 0.52)]),
}


def _rounder(points):
    """A bow drawn with few corners gets twice as many; a real corner stays."""
    closed = points[0] == points[-1]
    ring, out = points[:-1] if closed else points, []
    n = len(ring)
    for k, p in enumerate(ring):
        before, after = ring[k - 1], ring[(k + 1) % n]
        u, v = _unit(before, p), _unit(p, after)
        if (not closed and k in (0, n - 1)) or u[0] * v[0] + u[1] * v[1] < 0.55:
            out.append(p)
        else:
            out += [tuple(a + (c - a) * 0.25 for a, c in zip(p, q_)) for q_ in (before, after)]
    return [*out, out[0]] if closed else out


def lettering(b: Builder, words: str, x: float, y: float, z: float, tall: float, material: str):
    """Letters of folded sheet, each on its own on the wall, their middle at x. They face +Z."""
    wide = [max(p[0] for line in STROKES[c] for p in line) + 0.30 for c in words]
    at = x - (sum(wide) - 0.30) * tall / 2
    w = 0.155 * tall
    for c, step in zip(words, wide):
        for number, line in enumerate(STROKES[c]):
            d = 0.055 - 0.002 * number  # where two strokes cross, one lies behind the other
            points = [(at + px * tall, y + py * tall) for px, py in _rounder(line)]
            closed = points[0] == points[-1]
            left, right = [], []
            n = len(points)
            for k, p in enumerate(points):
                before = points[k - 1] if k else (points[-2] if closed else None)
                after = points[k + 1] if k + 1 < n else (points[1] if closed else None)
                u = _unit(before, p) if before else _unit(p, after)
                v = _unit(p, after) if after else u
                m = (-(u[1] + v[1]), u[0] + v[0])
                e = math.hypot(*m)
                m = (m[0] / e, m[1] / e)
                grow = min(1.25, 1.0 / max(0.45, m[0] * -u[1] + m[1] * u[0]))  # a sharp corner is cut off, not drawn out to a thorn
                left.append((p[0] + m[0] * w / 2 * grow, p[1] + m[1] * w / 2 * grow))
                right.append((p[0] - m[0] * w / 2 * grow, p[1] - m[1] * w / 2 * grow))
            for k in range(n - 1):
                front = [(*right[k], z + d), (*right[k + 1], z + d), (*left[k + 1], z + d), (*left[k], z + d)]
                b.poly(front, material)
                for e, f in ((right[k + 1], right[k]), (left[k], left[k + 1])):
                    b.poly([(*f, z), (*e, z), (*e, z + d), (*f, z + d)], GALV)
            if not closed:
                for p0, p1 in ((left[0], right[0]), (right[-1], left[-1])):
                    b.poly([(*p0, z), (*p1, z), (*p1, z + d), (*p0, z + d)], GALV)
        at += step * tall


def _unit(a, c):
    d = math.dist(a, c)
    return (c[0] - a[0]) / d, (c[1] - a[1]) / d


DOORS = {"out": (-3.35, -0.05), "in": (-3.35, -0.05)}  # z of the doorways in the side walls


def hall(b: Builder, rng: random.Random, driven: bool, snow: float):
    """The building over the bend: open towards the line, a doorway for guests in each side wall and, in the valley, a wide one behind."""
    s, z0, z1 = q.HALL_SIDE, q.HALL_BACK, q.HALL_FRONT
    depth = z1 - z0
    eave = lambda x: roof_y(s) - 0.12  # noqa: E731
    gable = lambda x: roof_y(x - s) - 0.12  # noqa: E731
    da, dc = DOORS["out"]
    with b.push((s, 0, z1), 90):  # the leaving side; x runs from the line to the back
        wall(b, rng, depth, [(1.0, z1 - dc - 0.55), (z1 - da + 0.55, depth - 0.8)], [(z1 - dc, z1 - da)], eave, snow)
    with b.push((-s, 0, z0), 270):
        wall(b, rng, depth, [(0.8, da - z0 - 0.55), (dc - z0 + 0.55, depth - 1.0)], [(da - z0, dc - z0)], eave, snow)
    with b.push((s, 0, z0), 180):
        back = [(1.0, 4.2), (8.7, 11.9)] if driven else [(1.0, 6.0), (6.9, 11.9)]
        wall(b, rng, 2 * s, back, [(4.45, 8.45)] if driven else [], gable, snow, between=True)
    for sx in (-1, 1):  # a board on each side of the two rear corners
        b.box((sx * (s + 0.030), (SILL_Y + roof_y(s)) / 2 - 0.03, z0 + 0.075), (0.075, roof_y(s) - SILL_Y - 0.16, 0.210), kit.HEWN, bevel=0.006)
        b.box((sx * (s - 0.075), (SILL_Y + roof_y(s)) / 2 - 0.03, z0 - 0.030), (0.200, roof_y(s) - SILL_Y - 0.16, 0.070), kit.HEWN, bevel=0.006)
    # Towards the line: a gable of boards over the opening, a post and a piece of wall beside it.
    low = ROPE + 1.35
    with b.push((-s, 0, z1), 0):
        kit.board_wall(b, kit.Wall(b, (0, 0, 0), 0, 2 * s), low, gable, rng, tip=0.0, board=0.24, storey=2.0, corners=False)
        for k in range(24):
            x0, x1 = 2 * s * k / 24, 2 * s * (k + 1) / 24
            b.poly([(x1, low, -0.10), (x0, low, -0.10), (x0, gable(x0) - 0.03, -0.10), (x1, gable(x1) - 0.03, -0.10)], PANEL)
        b.box((s, low + 0.02, -0.04), (2 * s, 0.12, 0.20), BLUE, bevel=0.006)
        for x in (0.10, 2 * s - 0.10):
            b.box((x, low / 2, -0.08), (0.22, low, 0.24), BLUE, bevel=0.006)
        for x0, x1 in ((0.0, s - q.HALF - 1.62), (s + q.HALF + 1.62, 2 * s)):
            lift.cast(b, ((x0 + x1) / 2, (SILL_Y - st.DEEP) / 2, -0.13), (x1 - x0, SILL_Y + st.DEEP, 0.26), 0.02)
            for off, turn in ((-0.10, 1), (-0.11, -1)):
                b.poly([(x0 + 0.05, SILL_Y, off), (x1 - 0.05, SILL_Y, off), (x1 - 0.05, low - 0.03, off), (x0 + 0.05, low - 0.03, off)][::turn], "CarGlass")
            for x in (x0 + 0.24 if x0 < 1 else x0 + 0.03, x1 - 0.03 if x0 < 1 else x1 - 0.24):
                b.box((x, (SILL_Y + low) / 2, -0.105), (0.06, low - SILL_Y, 0.11), BROWN)
            for y in (SILL_Y + 0.03, 2.75):
                b.box(((x0 + x1) / 2, y, -0.105), (x1 - x0, 0.06, 0.11), BROWN)


def floors(b: Builder):
    """The cabins' track of bare concrete, the platform round it a hand higher with ribbed rubber on it, and its yellow edge."""
    s, z0, z1 = q.HALL_SIDE - 0.24, q.HALL_BACK + 0.24, q.HALL_FRONT - 0.02
    # The slab under everything, as deep as sloping ground asks for.
    lift.cast(b, (0, (0.045 - st.DEEP) / 2, (z0 + z1) / 2), (2 * s, 0.045 + st.DEEP, z1 - z0), 0.01)
    r, top, n = q.EDGE, q.PLATFORM, 22
    rim = [(-r, z1), (-r, q.TURN), *[(-r * math.cos(math.pi * k / n), q.TURN - r * math.sin(math.pi * k / n)) for k in range(1, n)], (r, q.TURN), (r, z1)]

    def outer(p):
        """Where a line from the bend's middle through a point of the rim meets the wall."""
        x, z = p
        if z >= q.TURN:
            return math.copysign(s, x), z
        dx, dz = x, z - q.TURN
        k = min(s / abs(dx) if abs(dx) > 1e-6 else 99.0, (z0 - q.TURN) / dz)
        return dx * k, q.TURN + dz * k

    for p, c in zip(rim, rim[1:]):
        a, e = outer(p), outer(c)
        ring = [(p[0], top, p[1]), (c[0], top, c[1]), (e[0], top, e[1])]
        if abs(a[0] - e[0]) > 0.02 and abs(a[1] - e[1]) > 0.02:  # the hall's corner
            ring.append((math.copysign(s, a[0]), top, z0))
        ring.append((a[0], top, a[1]))
        for k in range(1, len(ring) - 1):
            turn_to(b, b.poly([ring[0], ring[k], ring[k + 1]], "Concrete"), (0, 1, 0))
        turn_to(b, b.poly([(p[0], 0.03, p[1]), (c[0], 0.03, c[1]), (c[0], top, c[1]), (p[0], top, p[1])], "Concrete"), (-p[0] - c[0], 0, min(0.0, q.TURN * 2 - p[1] - c[1]) * -1 if min(p[1], c[1]) < q.TURN else 0.0))
    line = [((x, z), ((math.copysign(1, x), 0.0) if z >= q.TURN else (x / r, (z - q.TURN) / r))) for x, z in rim]
    fast.sweep(b, line, [(0.0, top - 0.05), (0.0, top + 0.012), (0.090, top + 0.012), (0.090, top - 0.05)], GALV)
    # The deck under the hood: the cabins leave a hand's breadth over the ground, so snow must not lie here, nor anybody stand here.
    zc, wide = q.GUIDE + 0.9, q.HALF + 1.62
    lift.cast(b, (0, (0.045 - st.DEEP) / 2, (z1 + zc) / 2), (2 * wide, 0.045 + st.DEEP, zc - z1), 0.02)
    for sx in (-1, 1):
        x = sx * (wide - 0.09)
        for y in (0.60, 1.10):
            b.tube((x, y, z1 + 0.10), (x, y, zc - 0.10), 0.0210, GALV, sides=7)
        for k in range(8):
            z = z1 + 0.10 + (zc - z1 - 0.20) * k / 7
            b.tube((x, 0.04, z), (x, 1.10, z), 0.0210, GALV, sides=7)
            b.box((x, 0.052, z), (0.13, 0.014, 0.13), GALV)
    # Rubber matting along the edge, where boots are wet, in mats a metre long.
    path = [((x + nx * 0.11, z + nz * 0.11), (nx, nz)) for (x, z), (nx, nz) in line]
    total = length(path)
    count = round(total / 1.0)
    for k in range(count):
        (xa, za), (na, ma) = along(path, total * k / count + 0.006)
        (xc, zc), (nc, mc) = along(path, total * (k + 1) / count - 0.006)
        for m in range(6):  # six strips of 0.25 m, or the ribs of the sheet would grow as broad as planks
            w0, w1 = 0.25 * m, 0.25 * (m + 1)
            ring = [(xa + na * w0, top + 0.012, za + ma * w0), (xc + nc * w0, top + 0.012, zc + mc * w0), (xc + nc * w1, top + 0.012, zc + mc * w1), (xa + na * w1, top + 0.012, za + ma * w1)]
            turn_to(b, b.poly(ring, FLOORING), (0, 1, 0))


def threshold(b: Builder, side: int, way: str):
    """The ramp of concrete outside a doorway: nobody meets a step with skis on the shoulder."""
    a, c = DOORS[way]
    x0, x1 = q.HALL_SIDE + 0.02, q.HALL_SIDE + 1.55
    m = [(side * x0, q.PLATFORM, a + 0.08), (side * x0, q.PLATFORM, c - 0.08), (side * x1, 0.012, c - 0.08), (side * x1, 0.012, a + 0.08)]
    turn_to(b, b.poly(m, "Concrete"), (0, 1, 0))
    for z, way_out in ((a + 0.08, -1), (c - 0.08, 1)):
        turn_to(b, b.poly([(side * x0, q.PLATFORM, z), (side * x1, 0.012, z), (side * x1, -0.6, z), (side * x0, -0.6, z)], "Concrete"), (0, 0, way_out))
    turn_to(b, b.poly([(side * x1, 0.012, a + 0.08), (side * x1, 0.012, c - 0.08), (side * x1, -0.6, c - 0.08), (side * x1, -0.6, a + 0.08)], "Concrete"), (side, 0, 0))
    b.box((side * (q.HALL_SIDE - 0.12), q.PLATFORM - 0.030, (a + c) / 2), (0.36, 0.062, c - a - 0.14), GALV)


# --- the hood towards the line -----------------------------------------------------------------------

HOOD_LOW, HOOD_EAVE, HOOD_TOP = ROPE - 0.12, ROPE + 1.16, ROPE + 2.02


ROLL, NOSE = 0.55, 0.38  # the radius of the hood's eaves, and of its front edge
HOOD_FALL = (HOOD_TOP - HOOD_EAVE) / q.HOOD_SIDE


def hood_section(e: float):
    """Half the hood's outline, drawn in by `e`: (white points from the foot up and round the eaves, brown ones on to the ridge)."""
    s, lean, r = q.HOOD_SIDE, math.atan(HOOD_FALL), ROLL
    turn = math.pi / 2 - lean
    y0 = HOOD_TOP - (s - r + r * math.cos(turn)) * HOOD_FALL - r * math.sin(turn)
    side = [(s - e, HOOD_LOW), (s - e, y0), *((s - r + (r - e) * math.cos(turn * k / 6), y0 + (r - e) * math.sin(turn * k / 6)) for k in range(1, 7))]
    top = HOOD_TOP - e / math.cos(lean)
    return side, [(side[-1][0] * (1 - k / 3), side[-1][1] + (top - side[-1][1]) * k / 3) for k in range(4)]


def hood_y(x: float) -> float:
    """The hood's upper side."""
    side, _ = hood_section(0.0)
    x = abs(x)
    if x <= side[-1][0]:
        return HOOD_TOP - x * HOOD_FALL
    return side[1][1] + math.sqrt(max(0.0, ROLL**2 - (x - q.HOOD_SIDE + ROLL) ** 2))


def hood(b: Builder):
    """White ribbed sheet over the tyres, from the hall to the line: its eaves and its front are rolled, as on covers of these years; two mouths in its end; inside a plain lining."""
    s, za, zc = q.HOOD_SIDE, q.HALL_FRONT + 0.05, q.COUPLE_TO
    path = [(za, 0.0), (zc - NOSE, 0.0), *((zc - NOSE + NOSE * math.sin(math.pi / 2 * k / 5), NOSE * (1 - math.cos(math.pi / 2 * k / 5))) for k in range(1, 6))]
    along_, gone = [0.0], 0.0
    for (z, e), (z2, e2) in zip(path, path[1:]):
        gone += math.hypot(z2 - z, e2 - e)
        along_.append(gone)
    for sx in (-1, 1):
        for deep, inwards in ((0.0, False), (0.05, True)):
            for part, name in ((0, PANEL if inwards else RIB_WHITE), (1, PANEL if inwards else RIB_BROWN)):
                rings = [hood_section(e + deep)[part] for _, e in path]
                if part and not inwards:  # each run of roof sheet has the band's whole height, or its ribs would grow
                    runs = [(k, k + 1) for k in range(3)]
                else:
                    runs = [(0, len(rings[0]) - 1)]
                for first, last in runs:
                    nv = last - first
                    share = [0.0]
                    for k in range(first, last):
                        share.append(share[-1] + math.dist(rings[0][k], rings[0][k + 1]))
                    _, v0, _, v1 = b._band_rect(name)
                    grid = lambda u, v, first=first, nv=nv, rings=rings: (rings[round(u * (len(path) - 1))][first + round(v * nv)], path[round(u * (len(path) - 1))][0])  # noqa: E731

                    def point(u, v, sx=sx, grid=grid, deep=deep):
                        (x, y), z = grid(u, v)
                        return sx * x, y, z - deep

                    def uv(u, v, share=share, nv=nv, v0=v0, v1=v1):
                        return along_[round(u * (len(path) - 1))] / SHEET_METRES, v0 + (v1 - v0) * (0.03 + 0.94 * share[round(v * nv)] / share[-1])

                    way = -1 if inwards else 1
                    b.sheet(point, len(path) - 1, nv, name, uv=uv, facing=(way * sx, 0, 0) if not part else (0, way, 0))
        b.box((sx * (s - 0.02), HOOD_LOW, (za + zc - NOSE) / 2), (0.09, 0.07, zc - NOSE - za), RED, bevel=0.005)  # the red line that runs round it
        for (z, e), (z2, e2) in zip(path[1:], path[2:]):
            b.beam((sx * (s - 0.02 - e), HOOD_LOW, z - 0.01), (sx * (s - 0.02 - e2), HOOD_LOW, z2 - 0.01), 0.07, 0.09, RED)
    b.beam((0, HOOD_TOP + 0.02, za), (0, HOOD_TOP + 0.02, zc - NOSE), 0.04, 0.26, BROWN)
    # The end: sheet round two mouths, through which cabins' grips and the rope pass.
    low, mouth = ROPE - 0.62, ROPE + 0.80
    inner, outer = q.HALF - 0.62, q.HALF + 0.78
    for off, name, face, e in ((zc, RIB_WHITE, 1, NOSE), (zc - 0.05, PANEL, -1, NOSE + 0.05)):
        side, up = hood_section(e)
        edge = side[0][0]
        flat(b, [(-inner, low, off), (inner, low, off), (inner, mouth, off), (-inner, mouth, off)], name, (-inner, inner, inner, -inner), (0.02, 0.02, 0.9, 0.9), (0, 0, face))
        high = [(edge, mouth), *((x, y) for x, y in side[1:] if y > mouth + 0.01), (0.0, up[-1][1])]
        ring = [(-edge, mouth), *high, *((-x, y) for x, y in reversed(high[1:-1]))]
        flat(b, [(x, y, off) for x, y in ring], name, [x for x, _ in ring], [0.02 + 0.96 * (y - mouth) / (HOOD_TOP - mouth) for _, y in ring], (0, 0, face))
        for sx in (-1, 1):
            flat(b, [(sx * outer, HOOD_LOW, off), (sx * edge, HOOD_LOW, off), (sx * edge, mouth, off), (sx * outer, mouth, off)], name, (outer, edge, edge, outer), (0.02, 0.02, 0.7, 0.7), (0, 0, face))
    for sx in (-1, 1):
        for x0, y0, x1, y1 in ((inner, low, inner, mouth), (outer, HOOD_LOW, outer, mouth), (inner, mouth, outer, mouth)):
            b.beam((sx * x0, y0, zc - 0.02), (sx * x1, y1, zc - 0.02), 0.08, 0.10, RED, up=(0, 0, 1))
    b.box((0, low, zc - 0.02), (2 * inner, 0.08, 0.10), RED, bevel=0.005)
    # A ceiling under the main beams keeps snow and grease off the cabins; wheel, tyres and rails stay open.
    b.box((0, ROPE + 0.60, (q.SLOW_TO + zc) / 2 + 0.3), (2 * q.HALF - 1.5, 0.035, zc - q.SLOW_TO - 1.6), PANEL, bevel=0.004)


# --- what is built on to the hall ---------------------------------------------------------------------


def lean_to(b: Builder, x0: float, x1: float, high: float, low: float, deep: float, snow: float, seed: float, braces: bool = True):
    """A small roof against a wall, in the wall's frame (x along it, z outwards): brown sheet over boards, a fascia round it, timber braces under it."""
    fall = (high - low) / deep
    for k in range(max(1, round(deep / 1.4))):
        n = max(1, round(deep / 1.4))
        za, zc = deep * k / n, deep * (k + 1) / n
        flat(b, [(x0, high - za * fall, za), (x1, high - za * fall, za), (x1, high - zc * fall, zc), (x0, high - zc * fall, zc)], RIB_BROWN, (x0, x1, x1, x0), (0.96, 0.96, 0.04, 0.04), (0, 1, 0))
    turn_to(b, b.poly([(x0, high - 0.09, 0), (x1, high - 0.09, 0), (x1, low - 0.09, deep), (x0, low - 0.09, deep)], "TrimTimber:grey0"), (0, -1, 0))
    b.box(((x0 + x1) / 2, low - 0.055, deep + 0.012), (x1 - x0 + 0.05, 0.17, 0.034), kit.HEWN, bevel=0.005)
    for x in (x0, x1):
        b.beam((x, high - 0.055, 0.0), (x, low - 0.055, deep), 0.17, 0.034, kit.HEWN)
    n = max(2, round((x1 - x0) / 0.9))
    for k in range(n + 1):
        x = x0 + 0.10 + (x1 - x0 - 0.20) * k / n
        b.beam((x, high - 0.15, 0.0), (x, low - 0.15, deep - 0.02), 0.12, 0.08, kit.HEWN)
    if braces:
        for x in (x0 + 0.10, x1 - 0.10):
            b.beam((x, high - 0.95, 0.02), (x, low - 0.17, deep * 0.82), 0.12, 0.10, kit.HEWN)
            b.box((x, high - 0.62, 0.05), (0.12, 0.92, 0.10), kit.HEWN)
    if snow:
        def point(u: float, v: float):
            x, z = x0 - 0.03 + (x1 - x0 + 0.06) * u, (deep + 0.05) * v
            edge = min(x - x0 + 0.03, x1 + 0.03 - x, deep + 0.05 - z)
            return x, high - z * fall - 0.006 + snow * 0.62 * (0.8 + 0.4 * wild(x / 0.9, z / 0.9, seed)) * smooth01(edge / (0.16 + 0.08 * wild(x / 0.4, z / 0.4, seed + 3))), z

        b.sheet(point, max(6, round((x1 - x0) / 0.35)), 5, kit.SNOW, facing=(0, 1, 0))


ROOM = (-10.9, -6.5, 2.7)  # the ticket desk's room beside the hall: from z to z, how far it stands out


def side_room(b: Builder, rng: random.Random, snow: float):
    """A low room built on to the hall's wall, where tickets are sold: it breaks the hall's long side and stands clear of the guests' way in."""
    za, zc, deep = ROOM
    s, x1 = q.HALL_SIDE, q.HALL_SIDE + deep
    high, low = 3.98, 3.42
    top = lambda x: high - (high - low) * (x - s) / deep - 0.10  # noqa: E731
    with b.push((s, 0, zc), 0):
        wall(b, rng, deep, [(0.55, deep - 0.55)], [], lambda x: top(s + x), snow)
        b.box((deep / 2, SILL_Y + 0.055, 0.13), (deep - 0.8, 0.045, 0.30), kit.HEWN, bevel=0.006)  # the desk's shelf under its window
    picture(b, s + 0.80, zc, 0, "TrimRopeway:kasse", 0.70, 0.323, 3.20)
    with b.push((x1, 0, zc), 90):
        wall(b, rng, zc - za, [(0.7, zc - za - 0.7)], [], lambda x: top(x1), snow, between=True)
    with b.push((x1, 0, za), 180):
        wall(b, rng, deep, [], [], lambda x: top(x1 - x), snow)
    lift.cast(b, ((s + x1) / 2, (q.PLATFORM - st.DEEP) / 2, (za + zc) / 2), (deep - 0.3, q.PLATFORM + st.DEEP, zc - za - 0.3), 0.01)
    for z in (za, zc):
        b.box((x1 - 0.02, (SILL_Y + low) / 2 - 0.05, z), (0.16, low - SILL_Y - 0.12, 0.16), kit.HEWN, bevel=0.006)
    with b.push((s, 0, za - 0.35), 90):
        lean_to(b, -(zc - za) - 0.70, 0.0, high + 0.02, low - 0.10, deep + 0.45, snow, 51.0, braces=False)


# --- the whole station -------------------------------------------------------------------------------


def roof_snow(b: Builder, depth: float, seed: float):
    """A winter's snow on the hall and on the hood: thick in the middle, thinning to the eaves, hanging over in places."""
    z0, z1, half = q.HALL_BACK - OVER - 0.05, q.HALL_FRONT + OVER + 0.30, q.HALL_SIDE + OVER + 0.05

    def main(u: float, v: float):
        x, z = (2 * u - 1) * half, z0 + (z1 - z0) * v
        edge = min(half - abs(x), z - z0, z1 - z)
        full = depth * (0.80 + 0.45 * wild(x / 2.6, z / 3.4, seed)) * smooth01((edge + 0.03) / (0.32 + 0.18 * wild(x / 0.6, z / 0.6, seed + 2)))
        ridge = SLOPE * (0.35 - abs(x)) * 0.5 if abs(x) < 0.35 else 0.0  # snow lies round over the ridge
        return x, roof_y(min(abs(x), q.HALL_SIDE + OVER)) + 0.030 - ridge + full + 0.012 * wild(x / 0.3, z / 0.3, seed + 5), z

    b.sheet(main, 36, 44, kit.SNOW, facing=(0, 1, 0))
    s, za, zc = q.HOOD_SIDE - 0.16, z1 - 0.15, q.COUPLE_TO - NOSE + 0.12

    def small(u: float, v: float):
        x, z = (2 * u - 1) * s, za + (zc - za) * v
        edge = min(s - abs(x), zc - z)
        full = depth * (0.75 + 0.45 * wild(x / 2.1, z / 2.9, seed + 9)) * smooth01(edge / (0.30 + 0.16 * wild(x / 0.6, z / 0.6, seed + 11)))
        return x, hood_y(x) - 0.010 + full, z

    b.sheet(small, 20, 26, kit.SNOW, facing=(0, 1, 0))


def picture(b: Builder, x: float, z: float, yaw: float, name: str, wide: float, tall: float, low: float, board: str = GALV):
    """A board on a wall or a glass, facing `yaw`."""
    with b.push((x, 0, z), yaw):
        b.picture(-wide / 2, low, wide, tall, 0.050, 0.046, name, board, margin=0.012, chamfer=0.004)  # well off the wall's battens


def hung(b: Builder, x: float, z: float, yaw: float, name: str, wide: float, tall: float, top: float):
    """A board over the platform on two rods, to be read from both sides."""
    for turn in (0, 180):
        with b.push((x, 0, z), yaw + turn):
            b.picture(-wide / 2, top - tall, wide, tall, 0.016, 0.016, name, GALV, margin=0.010, chamfer=0.003)
    with b.push((x, 0, z), yaw):
        for s in (-1, 1):
            b.tube((s * wide * 0.36, top + 0.004, 0), (s * wide * 0.36, q.WALL + 0.16, 0), 0.008, GALV, sides=6)


def station(b: Builder, driven: bool, snow: float = 0.0):
    """The whole station with its line towards +Z. Cabins come in on -X, open, go round behind the wheel and leave shut on +X."""
    rng = random.Random(1986 if driven else 1987)
    frame(b)
    wheel(b, driven)
    rails(b)
    tyres(b)
    chain(b)
    guides(b, above=driven)
    floor_rail(b)
    floors(b)
    hall(b, rng, driven, snow)
    trusses(b)
    roof(b)
    hood(b)
    for side, way in ((-1, "out"), (1, "in")):
        threshold(b, side, way)
    fast.booth(b, 5.02, 3.62, 270, rng)
    hung(b, 5.0, -1.7, 90, "TrimRopeway:einstieg", 1.05, 0.467, 3.35)
    hung(b, -5.0, -1.7, 90, "TrimRopeway:ausstieg", 1.05, 0.467, 3.35)
    s = q.HALL_SIDE
    for yaw, x, z in ((90, s, -7.6), (270, -s, -7.6)):
        with b.push((x, 0, z), yaw):
            lettering(b, "GONDELBAHN", 0.0, 4.62, 0.03, 0.62, PANEL)
    if driven:
        with b.push((0, 0, q.HALL_BACK), 180):
            lettering(b, "GONDELBAHN", 0.0, 4.55, 0.03, 0.82, PANEL)
        with b.push((0, 0, q.HALL_BACK), 180):
            lean_to(b, -2.35, 2.35, 3.46, 2.98, 1.60, snow, 41.0)
        side_room(b, rng, snow)
    for side, way in ((-1, "out"), (1, "in")):  # a small roof over each doorway in the long walls
        a, c = DOORS[way]
        with b.push((side * s, 0, (a + c) / 2), 90 * side):
            lean_to(b, (a - c) / 2 - 0.30, (c - a) / 2 + 0.30, 3.40, 3.04, 1.25, snow, 43.0 + side)
    for z in (-7.4, -3.6, 0.2):  # lamps on the trusses' ties
        for x in (-4.6, 4.6):
            b.tube((x, q.WALL + 0.14, z), (x, q.WALL - 0.12, z), 0.010, GALV, sides=6)
            b.lathe((x, q.WALL - 0.12, z), (0, -1, 0), [(0.0, 0.0), (0.05, 0.0), (0.06, 0.10), (0.20, 0.24), (0.20, 0.26), (0.0, 0.25)], [GALV, GALV, GALV, GALV, PANEL], segments=10)
    if snow:
        roof_snow(b, snow, 4.0)
        for sx in (-1, 1):  # what slid off the hall's roof
            if sx < 0 or not driven:
                slope.snow_heap(b, sx * (s + 1.45), -8.2, 0.80, 2.30, 0.70, 31.0 + sx, yaw=3.0, below=1.4, rings=9, sides=22)
            slope.snow_heap(b, sx * (s + 1.35), 3.1, 0.70, 1.55, 0.55, 37.0 + sx, yaw=-4.0, below=1.4, rings=9, sides=20)


def passing(b: Builder, s: float):
    """A cabin on its way through the station, `s` metres from where its grip lets go: shut on the tyres, open on the chain. For pictures and for touching.py."""
    line = loop(0.0, q.COUPLE_TO)
    (x, z), (nx, nz) = along(line, s)
    chained = min(s, length(line) - s) - (q.COUPLE_TO - q.SLOW_TO)
    with b.push((x, ROPE, z), math.degrees(math.atan2(nz, -nx))):
        cabin(b, opened=min(1.0, max(0.0, (chained - 0.5) / 1.5)))
