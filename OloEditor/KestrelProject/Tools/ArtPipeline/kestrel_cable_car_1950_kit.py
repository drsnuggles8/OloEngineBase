"""The small cable car of 1950 (#2353): an eight-sided cabin on an A-shaped hanger, a carriage of eight wheels, lattice towers with long steel shoes.

Measures and photographs: OloEditor/KestrelProject/docs/content/reference/cable-car-1950.md. The design is our own (D-009).
Frames: Assets/Models/Lifts/README.md, and for the parts that move Assets/Models/Lifts/CableCar1950/README.md. The cabin's wall is one curved surface, `BODY`,
from which panels, panes and doors are cut.
"""

from __future__ import annotations

import math

import kestrel_gondola_1986_kit as big  # walls and panes cut from one curved surface
import kestrel_lift_kit as lift
from kestrel_art import Builder, to_blender
from kestrel_materials import LIBRARY, _m
from kestrel_snow import wild

LIBRARY["CableGreen"] = _m("CableGreen", "Gloss enamel of a cable car's cabin, bottle green", color=(0.0105, 0.0560, 0.0330), metallic=0.0, roughness=0.24)
LIBRARY["CableCream"] = _m("CableCream", "Gloss enamel of a cable car's cabin, cream", color=(0.680, 0.610, 0.430), metallic=0.0, roughness=0.28)
GREEN, CREAM = "CableGreen", "CableCream"
ALU, RUBBER, STEEL, ZINC, GREY = big.ALU, big.VINYL, lift.STEEL, lift.ZINC, lift.GREY
GLASS, OAK, FLOORING = "CarGlass", "TrimTimber:brown0", "TrimRopeway:linoleum"
IRON = lift.GREEN  # hanger, carriage and towers

# --- measures -----------------------------------------------------------------------------------
GAUGE = 6.00  # track to track
HX, HZ, CUT = 0.90, 1.60, 0.42  # half the cabin's width and length; what its corners lose on each side
FILLET = 0.115  # the radius of its eight upright edges
AXLE = 0.16  # the hanger's joint over the track rope
FOOT = -(3.20 + 2.30 + AXLE)  # the cabin's lowest edge under the joint
WAIST, SILL, HEAD, EAVE = 0.90, 0.985, 1.880, 2.035
FLOOR = 0.085
DOOR_HALF = 0.450  # half the doorway, one in the middle of each long side
SLIDE = 0.440  # how far each of its two leaves goes to open
HANG = 0.300  # where the hanger passes the towers' shoes: outside the rope
PROFILE = ((0.0, 0.150), (0.03, 0.118), (0.10, 0.082), (0.22, 0.046), (0.38, 0.018), (0.56, 0.003), (0.75, 0.0), (1.10, 0.002), (1.50, 0.014), (2.035, 0.036))


def inset(y: float) -> float:
    """How far the wall stands back at `y` over the foot: pressed sheet, drawn in below, upright at the waist, leaning in a little above."""
    from gondola_1986_numbers import smooth_through

    return smooth_through(PROFILE, min(max(y, PROFILE[0][0]), PROFILE[-1][0]))


class Octagon:
    """The cabin's outer surface. A column is (side, metres from the side's middle) or (side, "c", share of the rounded edge after that side). Sides are counted as
    one walks round: 0 looks to -X, 2 to +Z, 4 to +X, 6 to -Z, the odd ones are the cut corners. `at` is what the walls of kestrel_gondola_1986_kit ask for."""

    COS, SIN, TAN = math.cos(math.pi / 4), math.sin(math.pi / 4), math.tan(math.pi / 8)

    def off(self, side: int, by: float) -> float:
        return (HX if side % 4 == 0 else HZ if side % 2 == 0 else (HX + HZ - CUT) / math.sqrt(2)) - by

    def middle(self, side: int) -> float:
        """Where a cut corner's middle lies along its face, from the foot of the cabin's axis on it."""
        return 0.0 if side % 2 == 0 else (HZ - HX) / math.sqrt(2) * (1 if side in (1, 5) else -1)

    def ways(self, side: float):
        a = side * math.pi / 4
        return (-math.cos(a), math.sin(a)), (math.sin(a), math.cos(a))

    def plan(self, column, by: float):
        """((x, z), (outward x, z)) of a column where the wall stands back by `by`."""
        side = column[0]
        n, t = self.ways(side)
        h = self.off(side, by)
        if column[1] != "c":
            d = self.middle(side) + column[1]
            return (n[0] * h + t[0] * d, n[1] * h + t[1] * d), n
        r = FILLET
        d = (self.off((side + 1) % 8, by) - h * self.COS) / self.SIN - r * self.TAN
        m, _ = self.ways(side + column[2])
        return (n[0] * (h - r) + t[0] * d + m[0] * r, n[1] * (h - r) + t[1] * d + m[1] * r), m

    def at(self, column, y: float, out: float = 0.0):
        (x, z), (nx, nz) = self.plan(column, inset(y))
        lean = (inset(y + 0.01) - inset(y - 0.01)) / 0.02 if out else 0.0
        d = math.hypot(1.0, lean)
        return x + nx * out / d, FOOT + y + out * lean / d, z + nz * out / d


BODY = Octagon()
ARC = 4  # faces round each upright edge
SIDE_PANE = (DOOR_HALF + 0.085, 1.115)  # the windows beside a door, from and to
END_PANE, CORNER_PANE = 0.430, 0.222  # half the width of an end's window and of the narrow one in a corner
WINDOWS = [(0, SIDE_PANE[0], SIDE_PANE[1]), (1, -CORNER_PANE, CORNER_PANE), (2, -END_PANE, END_PANE), (3, -CORNER_PANE, CORNER_PANE), (4, -SIDE_PANE[1], -SIDE_PANE[0]),
           (4, SIDE_PANE[0], SIDE_PANE[1]), (5, -CORNER_PANE, CORNER_PANE), (6, -END_PANE, END_PANE), (7, -CORNER_PANE, CORNER_PANE), (0, -SIDE_PANE[1], -SIDE_PANE[0])]
LOW = (0.0, 0.03, 0.10, 0.22, 0.38, 0.56, WAIST)
HIGH = (SILL, 1.28, 1.58, HEAD)


def walk(a, c, closed: bool = False):
    """The columns from one place to another, the way one walks round."""
    out, side = [a], a[0]
    while closed or side != c[0]:
        out += [(side, "c", k / ARC) for k in range(ARC + 1)]
        side = (side + 1) % 8
        if side == c[0]:
            break
    return out if closed else [*out, c]


ROUND = [(s, "c", k / ARC) for s in range(8) for k in range(ARC + 1)]


def _slab(b, cols, rows, name, inside: str = CREAM, **kw):
    big.slab(b, cols, rows, name, inside, body=BODY, edge=kw.pop("edge", CREAM), **kw)


def _pane(b, a, c, side, **kw):
    big.pane(b, a, c, side, SILL, HEAD, body=BODY, glass=GLASS, enamel=CREAM, levels=HIGH, across=1, round_=0.062, **kw)


def ring(b: Builder, y: float, out: float, radius: float, name: str, gaps: bool = True, sides: int = 6):
    """A bead or a rail round the cabin; it stops at the doorways unless told otherwise."""
    g = DOOR_HALF + 0.03
    for a, c in (((0, g), (4, -g)), ((4, g), (0, -g))) if gaps else (((0, 0.0), (4, 0.0)), ((4, 0.0), (0, 0.0))):
        b.pipe([BODY.at(k, y, out) for k in walk(a, c)], radius, name, sides=sides, caps=gaps)


def shell(b: Builder):
    """Walls, windows, floor and ceiling, both doorways open."""
    g = DOOR_HALF
    for a, c in (((0, g), (4, -g)), ((4, g), (0, -g))):
        cols = walk(a, c)
        _slab(b, cols, LOW, GREEN, edge=GREEN)
        _slab(b, cols, (WAIST, SILL), CREAM)
    for (s0, _, c0), (s1, a1, _) in zip([WINDOWS[-1], *WINDOWS[:-1]], WINDOWS):  # posts between the windows; the doorways lie between two of them
        if s0 == s1 and s0 in (0, 4):
            for p, q in ((c0, -g), (g, a1)):
                _slab(b, [(s0, p), (s0, q)], HIGH, CREAM)
        else:
            _slab(b, walk((s0, c0), (s1, a1)), HIGH, CREAM)
    _slab(b, ROUND, (HEAD, EAVE), CREAM, closed=True)
    for side, a, c in WINDOWS:
        _pane(b, a, c, side)
    ring(b, WAIST, 0.004, 0.0115, ALU)  # a bright bead where the colours meet
    ring(b, 0.265, 0.010, 0.0260, RUBBER, sides=8)  # rubber where the cabin meets the platform
    for low, high, name in ((-0.004, 0.0, GREEN), (FLOOR, 0.0, FLOORING), (1.985, 0.0, CREAM)):
        face = [(x, FOOT + low, z) for x, _, z in (BODY.at(k, max(low, 0.0), -0.020 if low > 0 else 0.0) for k in ROUND)]
        b.poly(face if low == FLOOR else face[::-1], name)
    for sx in (-1, 1):
        b.box((sx * (HX - 0.075), FOOT + FLOOR - 0.010, 0), (0.130, 0.050, 2 * g), ALU, bevel=0.004)  # a ribbed sill


ROOF = [(2.028, 0.040), (2.022, -0.060), (2.030, -0.084), (2.050, -0.088), (2.066, -0.074), (2.078, -0.030), (2.110, 0.070), (2.158, 0.220), (2.196, 0.400), (2.216, 0.600)]  # height, stands back by


def roof_height(by: float) -> float:
    top = ROOF[4:]
    return next((y0 + (y1 - y0) * max(0.0, by - d0) / (d1 - d0) for (y0, d0), (y1, d1) in zip(top, top[1:]) if by <= d1), top[-1][0])


def roof(b: Builder):
    """A low hipped roof of pressed sheet whose edge stands out like a hat's brim, folded seams along its eight hips, a hatch and what the hanger stands on."""
    rings = [[(x, FOOT + y, z) for (x, z), _ in (BODY.plan(k, by) for k in ROUND)] for y, by in ROOF]
    loops = [[b.bm.verts.new(to_blender(b.world(p))) for p in r] for r in rings]
    n = len(ROUND)
    for one, two in zip(loops, loops[1:]):
        b._paint([b.bm.faces.new([one[k], one[(k + 1) % n], two[(k + 1) % n], two[k]]) for k in range(n)], GREEN, True)
    b._paint([b.bm.faces.new(loops[-1])], GREEN)
    for s in range(8):
        b.pipe([(x, FOOT + y + 0.002, z) for y, by in ROOF[4:] for (x, z), _ in [BODY.plan((s, "c", 0.5), by)]], 0.0085, GREEN, sides=5)
    y = FOOT + 2.216
    b.box((0, y + 0.018, 0.0), (0.46, 0.050, 0.62), GREEN, bevel=0.012)  # the hatch, its handle and hinges
    b.pipe([(0.12, y + 0.040, 0.20), (0.12, y + 0.075, 0.20), (-0.12, y + 0.075, 0.20), (-0.12, y + 0.040, 0.20)], 0.007, ZINC, sides=6, bend=0.018, steps=2)
    for z in FEET:  # two channels across the roof carry the hanger
        for sx in (-1, 1):
            b.box((sx * 0.40, FOOT + roof_height(0.42) + 0.010, math.copysign(abs(z), z)), (0.13, 0.075, 0.13), IRON, bevel=0.008)
        b.box((0, FOOT + 2.250, z), (1.00, 0.070, 0.085), IRON, bevel=0.008)
    rail = [(-0.60, 0.80), (-0.60, -0.80), (0.60, -0.80), (0.60, 0.80)]  # a low rail for whoever rides on the roof to grease the shoes
    high = [(x, FOOT + 2.42, z) for x, z in rail]
    b.pipe([*high, high[0]], 0.0105, ZINC, sides=6, bend=0.10, steps=3)
    for x, z in ((-0.60, 0.45), (-0.60, -0.45), (0.60, -0.45), (0.60, 0.45), (0.0, 0.80), (0.0, -0.80)):
        by = min(HX - abs(x), HZ - abs(z))
        b.tube((x, FOOT + roof_height(by) - 0.01, z), (x, FOOT + 2.42, z), 0.0090, ZINC, sides=6, caps=False)


FEET = (-0.640, 0.640)


def bar(b: Builder, points, sizes, name: str = IRON, axis=(1.0, 0.0, 0.0)):
    """A riveted box girder through `points`, (along x, across) metres thick at each, its edges chamfered."""
    from mathutils import Vector

    rings = []
    p = [Vector(q) for q in points]
    for k, (q, (w, d)) in enumerate(zip(p, sizes)):
        t = (p[min(k + 1, len(p) - 1)] - p[max(k - 1, 0)]).normalized()
        u = Vector(axis)
        u = (u - t * u.dot(t)).normalized()
        v = t.cross(u)
        e = min(w, d) * 0.16
        rings.append([tuple(q + u * x + v * y) for x, y in ((w / 2 - e, -d / 2), (w / 2, -d / 2 + e), (w / 2, d / 2 - e), (w / 2 - e, d / 2), (-w / 2 + e, d / 2), (-w / 2, d / 2 - e), (-w / 2, -d / 2 + e), (-w / 2 + e, -d / 2))])
    lift._loft(b, rings, name)


def hanger(b: Builder):
    """Two box girders like an A from the roof to one joint. Beside the rope it stands outside, to pass the towers' shoes; below it comes in over the cabin's middle."""
    top = FOOT + 2.285
    path = lambda s: [(HANG, 0.02, s * 0.050), (HANG, -0.30, s * 0.105), (HANG, -0.62, s * 0.160), (HANG * 0.86, -0.86, s * 0.205), (HANG * 0.32, -1.24, s * 0.275), (HANG * 0.06, -1.50, s * 0.325), (0.0, -1.80, s * 0.380), (0.0, top + 0.10, s * 0.640)]  # noqa: E731
    sizes = [(0.075, 0.080), (0.078, 0.100), (0.080, 0.112), (0.082, 0.116), (0.082, 0.116), (0.080, 0.112), (0.078, 0.108), (0.066, 0.082)]

    def on(s: int, y: float):
        line = path(s)
        p, q = next((p, q) for p, q in zip(line, line[1:]) if q[1] <= y)
        t = (p[1] - y) / (p[1] - q[1])
        return tuple(u + (v - u) * t for u, v in zip(p, q))

    for s in (-1, 1):
        bar(b, path(s), sizes)
        for sx in (-1, 1):
            b.box((sx * 0.052, top + 0.055, s * 0.640), (0.018, 0.170, 0.120), IRON, bevel=0.005)  # a fork over each foot, with its pin
        b.lathe((0, top + 0.075, s * 0.640), (1, 0, 0), [(0.0, -0.085), (0.026, -0.085), (0.026, 0.085), (0.0, 0.085)], ZINC, segments=10)
    for sx in (-1, 1):  # gussets that tie the girders together under the joint
        x = HANG + sx * 0.042
        b.plate([(x, -0.06, -0.080), (x, -0.06, 0.080), (x, -0.50, 0.150), (x, -0.50, -0.150)][:: sx], (sx, 0, 0), 0.010, IRON, bevel=0.002)
        for y in (-0.12, -0.27, -0.42):
            for z in (-0.045 - 0.14 * abs(y), 0.045 + 0.14 * abs(y)):
                lift.bolt(b, (x + sx * 0.010, y, z), (sx, 0, 0), 0.011)
    for y in (-1.02, -1.92, -2.86):  # ties
        b.beam(on(-1, y), on(1, y), 0.060, 0.075, IRON, bevel=0.006)
    for k in range(7):  # and rungs between them: the attendant climbs up here
        y = -1.22 - 0.235 * k - 0.235 * (k > 2)
        if y > -2.80:
            p, q = on(-1, y), on(1, y)
            b.tube(p, q, 0.0125, ZINC, sides=6, caps=False)
    b.lathe((HANG, 0, 0), (1, 0, 0), [(0.0, -0.085), (0.084, -0.085), (0.097, -0.070), (0.097, 0.050), (0.082, 0.066), (0.050, 0.074), (0.0, 0.080)], IRON, segments=20)
    b.lathe((HANG, 0, 0), (1, 0, 0), [(0.0, 0.078), (0.034, 0.078), (0.034, 0.092), (0.0, 0.096)], ZINC, segments=8)
    b.tube((HANG - 0.06, 0, 0), (0.115, 0, 0), 0.044, STEEL, sides=12)


def inside(b: Builder):
    """Twenty-five people stand: rails to hold on to, two posts, a slatted shelf at each end, and the attendant's corner with telephone and brake wheel."""
    floor, ceiling = FOOT + FLOOR, FOOT + 1.985
    for z in (-0.62, 0.62):
        b.tube((0, floor, z), (0, ceiling, z), 0.0165, ALU, sides=10, caps=False)
        for y, up in ((floor, 1), (ceiling, -1)):
            b.lathe((0, y, z), (0, up, 0), [(0.052, 0.0), (0.048, 0.008), (0.018, 0.020)], ALU, segments=12)
    g = SIDE_PANE[0] - 0.04
    for a, c in (((0, g), (4, -g)), ((4, g), (0, -g))):
        line = [BODY.at(k, 1.03, -0.085) for k in walk(a, c)]
        b.pipe(line, 0.0130, OAK, sides=7)
        for k in walk(a, c)[2:: 5]:
            b.tube(BODY.at(k, 1.03, -0.085), BODY.at(k, 1.00, -0.030), 0.0070, ALU, sides=5, caps=False)
    for s in (-1, 1):  # shelves
        for k in range(4):
            b.box((0, FOOT + 0.52, s * (1.515 - 0.075 * k)), (0.96 + 0.13 * k, 0.020, 0.062), OAK, bevel=0.005)
        for x in (-0.40, 0.40):
            b.beam((x, FOOT + 0.502, s * 1.535), (x, FOOT + 0.502, s * 1.26), 0.024, 0.022, ALU)
            b.beam((x, FOOT + 0.495, s * 1.28), (x, FOOT + 0.24, s * 1.545), 0.020, 0.020, ALU)
    x, z = 0.515, 1.215  # the attendant's corner
    with b.push((x, FOOT, z), 45):
        b.box((0, 0.62, 0.075), (0.34, 0.60, 0.16), GREEN, bevel=0.012)
        b.box((0, 0.93, 0.060), (0.38, 0.026, 0.22), OAK, bevel=0.006)
        b.lathe((0, 0.72, -0.012), (0, 0, -1), [(0.022, 0.0), (0.022, 0.050), (0.0, 0.055)], ZINC, segments=10)
        b.torus((0, 0.72, -0.060), (0, 0, 1), 0.120, 0.0095, RUBBER, segments=20, sides=5)
        for k in range(3):
            a = math.tau * k / 3
            b.tube((0, 0.72, -0.060), (0.118 * math.cos(a), 0.72 + 0.118 * math.sin(a), -0.060), 0.0065, ZINC, sides=5, caps=False)
    b.box((0, ceiling - 0.018, 0), (0.17, 0.036, 0.30), ALU, bevel=0.010)  # the lamp
    b.box((0, ceiling - 0.044, 0), (0.13, 0.024, 0.26), "TrimLift:white", bevel=0.010)


def door(b: Builder, way: int, leaf: int, opened: float = 0.0):
    """One leaf of the sliding doors on the side that looks to -X (`way` -1) or +X, drawn where it closes; `leaf` 1 is the one towards +Z. `opened` 0 to 1: the two
    leaves part, and each slides over the wall beside the doorway."""
    side = 0 if way < 0 else 4
    lie = leaf if way < 0 else -leaf  # which half of its side, the way one walks round
    shift = SLIDE * opened * leaf
    kw = dict(out=0.046, thick=0.030, move=(0.0, shift))
    a, c = sorted((lie * 0.004, lie * (DOOR_HALF + 0.026)))
    cols = [(side, a), (side, (a + c) / 2), (side, c)]
    _slab(b, cols, (0.060, *[y for y in LOW if y > 0.06]), GREEN, edge=GREEN, **kw)
    _slab(b, cols, (WAIST, SILL), CREAM, **kw)
    post = 0.062
    for m, n in ((a, a + post), (c - post, c)):
        _slab(b, [(side, m), (side, n)], HIGH, CREAM, **kw)
    _slab(b, cols, (HEAD, HEAD + 0.075), CREAM, **kw)
    big.pane(b, a + post, c - post, side, SILL, HEAD, out=0.034, body=BODY, glass=GLASS, enamel=CREAM, levels=HIGH, across=1, round_=0.062, move=(0.0, shift))

    def at(d: float, y: float, out: float):
        x, h, z = BODY.at((side, d), y, out)
        return x, h, z + shift

    b.tube(at(a, WAIST, 0.049), at(c, WAIST, 0.049), 0.0115, ALU, sides=6)
    b.tube(at(a, 0.265, 0.056), at(c, 0.265, 0.056), 0.0220, RUBBER, sides=8)
    b.tube(at(lie * 0.003, 0.075, 0.034), at(lie * 0.003, WAIST, 0.034), 0.0095, RUBBER, sides=6)  # the soft edge where the leaves meet
    b.tube(at(lie * 0.003, WAIST, 0.034), at(lie * 0.003, HEAD + 0.07, 0.034), 0.0095, RUBBER, sides=6)
    d = lie * 0.085
    p, q = at(d, 0.84, 0.046), at(d, 0.62, 0.046)
    b.pipe([p, (p[0] + 0.045 * way, p[1], p[2]), (q[0] + 0.045 * way, q[1], q[2]), q], 0.0095, ZINC, sides=8, bend=0.020, steps=2)
    for m in (0.25, 0.75):  # what it hangs on
        x, y, z = at(a + (c - a) * m, HEAD + 0.075, 0.032)
        b.box((x, y + 0.020, z), (0.012, 0.060, 0.050), ZINC, bevel=0.002)


def door_rails(b: Builder):
    """What stays on the cabin: a bar over each doorway on which the leaves hang, under a small roof of its own, and a guide at its foot."""
    half = DOOR_HALF + SLIDE + 0.040
    for way in (-1, 1):
        side = 0 if way < 0 else 4
        x = BODY.at((side, 0.0), HEAD + 0.12, 0.0)[0]
        b.box((x + way * 0.034, FOOT + HEAD + 0.110, 0), (0.080, 0.012, 2 * half), CREAM, bevel=0.004)
        b.box((x + way * 0.072, FOOT + HEAD + 0.090, 0), (0.010, 0.048, 2 * half), CREAM, bevel=0.004)
        for s in (-1, 1):
            b.box((x + way * 0.036, FOOT + HEAD + 0.090, s * (half - 0.005)), (0.076, 0.048, 0.010), CREAM, bevel=0.003)
        x = BODY.at((side, 0.0), 0.045, 0.0)[0]
        b.box((x + way * 0.030, FOOT + 0.042, 0), (0.080, 0.016, 2 * half), ALU, bevel=0.003)


def plates(b: Builder):
    """A blank plate on both ends, for the game to write the cabin's number on, and a lamp under each window."""
    for side in (2, 6):
        y = 0.60
        p, up = BODY.at((side, 0.0), y, 0.004), [m - n for m, n in zip(BODY.at((side, 0.0), y + 0.1), BODY.at((side, 0.0), y - 0.1))]
        with b.push_axes(p, (1, 0, 0) if side == 2 else (-1, 0, 0), up):
            b.picture(-0.135, -0.135, 0.270, 0.270, 0.010, 0.012, "TrimModern:chairNumber", ALU, margin=0.006, chamfer=0.002)


def cap_snow(b: Builder, depth: float):
    """A night's snow on the roof, thick in the middle and round at the brim."""
    n = len(ROUND)

    def point(u: float, v: float):
        k = min(n - 1, int(u * n))
        f = u * n - k
        by = -0.072 + 0.660 * (1.0 - (1.0 - v) ** 1.7)
        (x0, z0), _ = BODY.plan(ROUND[k % n], by)
        (x1, z1), _ = BODY.plan(ROUND[(k + 1) % n], by)
        x, z = x0 + (x1 - x0) * f, z0 + (z1 - z0) * f
        share = min(1.0, (by + 0.072) / (0.13 + 0.10 * wild(x / 0.22, z / 0.22, 7.0)))
        return x, FOOT + roof_height(by) - 0.006 + depth * (0.80 + 0.40 * wild(x / 0.6, z / 0.6, 3.0)) * math.sqrt(1.0 - (1.0 - share) ** 2), z

    b.sheet(point, n, 7, "SnowSettled", facing=(0, 1, 0))
    top = [point(k / n, 1.0) for k in range(n)]
    b.poly(top, "SnowSettled", smooth=True)


def cabin(b: Builder, doors: bool = True, opened: float = 0.0, snow: float = 0.0):
    """The cabin with its hanger; the origin is the hanger's joint."""
    for part in (hanger, shell, roof, inside, door_rails, plates):
        part(b)
    if doors:
        for way in (-1, 1):
            for leaf in (-1, 1):
                door(b, way, leaf, opened)
    if snow:
        cap_snow(b, snow)


# --- the carriage -------------------------------------------------------------------------------
WHEEL, PITCH = 0.120, 0.330


def wheel(b: Builder, z: float):
    r = WHEEL
    b.lathe((0, r, z), (1, 0, 0), [(0.0, -0.030), (0.045, -0.034), (0.050, -0.018), (r - 0.028, -0.018), (r - 0.016, -0.034), (r + 0.016, -0.034), (r + 0.016, -0.026), (r, -0.011), (r, 0.011), (r + 0.016, 0.026), (r + 0.016, 0.034),
                                       (r - 0.016, 0.034), (r - 0.028, 0.018), (0.050, 0.018), (0.045, 0.034), (0.0, 0.030)], STEEL, segments=18)


def web(b: Builder, x: float, outline, thick: float, name: str = IRON):
    """The two cheeks of a rocker, `x` either side of the rope; `outline` is (z, y)."""
    for sx in (-1, 1):
        b.plate([(sx * x, y, z) for z, y in outline][:: sx], (sx, 0, 0), thick, name, bevel=0.003)


def carriage(b: Builder):
    """Eight wheels in a row on the track rope, carried in pairs, pairs of pairs and one main beam, so that each bears the same; the haul rope is held at both ends
    of a bar beside the rope. The origin is the rope under the middle; the hanger's joint is AXLE over it."""
    r = WHEEL
    for k in range(8):
        z = (k - 3.5) * PITCH
        wheel(b, z)
        b.tube((-0.062, r, z), (0.062, r, z), 0.020, ZINC, sides=8)
    for k in range(4):
        z = (2 * k - 3) * PITCH
        web(b, 0.042, [(z - PITCH / 2 - 0.045, r - 0.036), (z + PITCH / 2 + 0.045, r - 0.036), (z + PITCH / 2 + 0.045, r + 0.036), (z + 0.060, r + 0.120), (z - 0.060, r + 0.120), (z - PITCH / 2 - 0.045, r + 0.036)], 0.012)
        b.tube((-0.086, r + 0.080, z), (0.086, r + 0.080, z), 0.018, ZINC, sides=8)
    for s in (-1, 1):
        z = s * 2 * PITCH
        web(b, 0.060, [(z - PITCH - 0.055, r + 0.045), (z + PITCH + 0.055, r + 0.045), (z + PITCH + 0.055, r + 0.115), (z + 0.085, r + 0.215), (z - 0.085, r + 0.215), (z - PITCH - 0.055, r + 0.115)], 0.014)
        b.tube((-0.108, r + 0.165, z), (0.108, r + 0.165, z), 0.022, ZINC, sides=8)
    far = 2 * PITCH + 0.075
    web(b, 0.080, [(-far, r + 0.125), (-0.30, r + 0.075), (-0.115, AXLE - 0.075), (0.115, AXLE - 0.075), (0.30, r + 0.075), (far, r + 0.125), (far, r + 0.205), (0.30, r + 0.245), (-0.30, r + 0.245), (-far, r + 0.205)], 0.018)
    for z in (-0.33, 0.33):
        b.box((0, r + 0.225, z), (0.160, 0.030, 0.120), IRON, bevel=0.004)
    b.lathe((0, r + 0.285, 0), (0, 0, 1), [(0.0, -0.225), (0.044, -0.225), (0.050, -0.215), (0.050, 0.215), (0.044, 0.225), (0.0, 0.225)], GREY, segments=14)  # the spring of the brake that grips the track rope
    for z in (-0.20, 0.20):
        b.box((0, r + 0.250, z), (0.060, 0.050, 0.030), IRON, bevel=0.003)
    for sx in (-1, 1):
        b.lathe((sx * 0.098, AXLE, 0), (sx, 0, 0), [(0.088, 0.0), (0.084, 0.014), (0.058, 0.018), (0.0, 0.018)], IRON, segments=16)
    x, y, end = 0.168, -0.075, 1.330  # the bar for the haul rope, and the arms that hold it
    b.box((x, y, 0), (0.030, 0.060, 2 * end), IRON, bevel=0.004)
    for s in (-1, 1):
        z = s * 2 * PITCH
        b.box((0.116, r + 0.165, z), (0.050, 0.075, 0.075), IRON, bevel=0.005)
        b.beam((x - 0.018, r + 0.195, z), (x - 0.018, y - 0.020, z), 0.060, 0.022, IRON, up=(0, 0, 1), bevel=0.003)
        b.lathe((x, y, s * end), (0, 0, s), [(0.0, -0.05), (0.044, -0.05), (0.044, 0.020), (0.038, 0.050), (0.021, 0.230), (0.0, 0.230)], STEEL, segments=12)
        b.tube((x, y, s * (end + 0.20)), (x, y, s * (end + 0.52)), 0.0125, STEEL, sides=8)
        c = s * (3.5 * PITCH + 0.185)  # a scraper that clears ice off the rope before the first wheel
        b.beam((0.048, r + 0.010, s * (3.5 * PITCH + 0.03)), (0.048, 0.050, c), 0.034, 0.012, IRON, up=(1, 0, 0))
        b.beam((-0.048, r + 0.010, s * (3.5 * PITCH + 0.03)), (-0.048, 0.050, c), 0.034, 0.012, IRON, up=(1, 0, 0))
        b.box((0, 0.052, c), (0.120, 0.055, 0.030), GREY, bevel=0.004)
