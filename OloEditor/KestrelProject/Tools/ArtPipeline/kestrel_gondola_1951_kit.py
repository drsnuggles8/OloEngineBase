"""The small gondola of 1951 (#2353): a cabin for four on thin rods, a detachable grip closed by the cabin's weight, and a lattice tower.

Measures: gondola_1951_numbers.py; photographs and what each shows: OloEditor/KestrelProject/docs/content/reference/gondola-1951.md. The design is our own (D-009).
Frames: Assets/Models/Lifts/README.md. The cabin's wall is one curved surface, `BODY`, from which panels, panes and the door are cut.
"""

from __future__ import annotations

import gondola_1951_numbers as q
import kestrel_gondola_1986_kit as big  # walls and panes cut from one curved surface
import kestrel_lift_kit as lift
import kestrel_slope_kit as slope
from kestrel_art import Builder, to_blender
from kestrel_materials import LIBRARY, _m

LIBRARY["CabinIvory"] = _m("CabinIvory", "Gloss enamel of a small cabin, ivory", color=(0.640, 0.585, 0.430), metallic=0.0, roughness=0.26)
LIBRARY["CabinGreen"] = _m("CabinGreen", "Gloss enamel of a small cabin, bottle green", color=(0.012, 0.080, 0.045), metallic=0.0, roughness=0.24)
IVORY, GREEN, CANVAS = "CabinIvory", "CabinGreen", "SeatCloth"
ALU, RUBBER, STEEL, ZINC, SLAT = big.ALU, big.VINYL, lift.STEEL, lift.ZINC, "TrimRopeway:slat"
GLASS = "CarGlass"
FRAME = lift.GREEN  # rods and tower share one paint
DOOR, BACK, FAR, FRONT = big.DOOR, big.BACK, big.FAR, big.FRONT
BODY = big.Shape(q)
FOOT = q.FOOT
LOW = (0.02, 0.06, 0.13, 0.26, 0.42, 0.62, q.SILL)
HIGH = tuple(q.SILL + (q.HEAD - q.SILL) * k / 4 for k in range(5))
END, SIDE_A, SIDE_C, LONG = 0.40, q.DOOR_HALF + 0.055, 0.60, 0.60  # windows: half the ends', the door side's from and to, half the far side's
WAIST = 0.52  # below it green, above it ivory
ROOF = [(1.535, 0.001), (1.550, 0.004), (1.575, 0.018), (1.605, 0.050), (1.635, 0.100), (1.660, 0.170), (1.680, 0.260)]


def _slab(b, cols, rows, name, **kw):
    big.slab(b, cols, rows, name, IVORY, body=BODY, edge=RUBBER, **kw)


def _pane(b, a, c, side, y0, y1, **kw):
    big.pane(b, a, c, side, y0, y1, body=BODY, glass=GLASS, enamel=IVORY, **kw)


def shell(b: Builder):
    """Walls, windows, roof and floor, with the doorway left open."""
    cols = lambda a, c: big.columns(a, c, body=BODY, grid=(-0.40, 0.0, 0.40))  # noqa: E731
    g = q.DOOR_HALF + 0.008
    around = cols((DOOR, g), (DOOR, -g))
    split = [y for y in LOW if y < WAIST]
    _slab(b, around, (*split, WAIST), GREEN)
    _slab(b, around, (WAIST, 0.62, q.SILL), IVORY)
    for a, c in (((DOOR, g), (DOOR, SIDE_A)), ((DOOR, SIDE_C), (BACK, -END)), ((BACK, END), (FAR, -LONG)), ((FAR, -0.035), (FAR, 0.035)), ((FAR, LONG), (FRONT, -END)), ((FRONT, END), (DOOR, -SIDE_C)), ((DOOR, -SIDE_A), (DOOR, -g))):
        _slab(b, cols(a, c), HIGH, IVORY)
    everything = cols((DOOR, 0.001), (DOOR, 0.0))[:-1]
    _slab(b, everything, (q.HEAD, 1.49, q.EAVE), IVORY, closed=True)
    _pane(b, SIDE_A, SIDE_C, DOOR, q.SILL, q.HEAD, across=1)
    _pane(b, -SIDE_C, -SIDE_A, DOOR, q.SILL, q.HEAD, across=1)
    for a, c in ((-LONG, -0.035), (0.035, LONG)):
        _pane(b, a, c, FAR, q.SILL, q.HEAD, across=2)
    for side in (BACK, FRONT):
        _pane(b, -END, END, side, q.SILL, q.HEAD, across=2)
    big.slab(b, around, (WAIST - 0.012, WAIST + 0.012), ALU, ALU, out=0.007, thick=0.012, body=BODY)  # a half-round strip where the colours meet
    big.slab(b, around, (0.215, 0.270), RUBBER, RUBBER, out=0.020, thick=0.026, body=BODY)  # and rubber where the cabin meets the platform
    loops = [[b.bm.verts.new(to_blender(b.world(big._drawn_in(k, y, by, body=BODY, eave=q.EAVE)))) for k in everything] for y, by in ROOF]
    for one, two in zip(loops, loops[1:]):
        for k, m in big._steps(len(everything), True):
            b._paint([b.bm.faces.new([one[k], one[m], two[m], two[k]])], IVORY, True)
    b._paint([b.bm.faces.new(loops[-1])], IVORY)
    b.poly([(x, FOOT + 1.52, z) for x, _, z in reversed([BODY.at(k, 1.52, -0.034) for k in everything])], IVORY)
    b.poly([(x, FOOT + q.FLOOR, z) for x, _, z in (BODY.at(k, 0.10, -0.020) for k in everything)], "TrimRopeway:linoleum")
    b.poly([(x, FOOT + 0.022, z) for x, _, z in (BODY.at(k, 0.022, -0.002) for k in reversed(everything))], ALU)
    for z in (-0.36, 0.36):  # two rubber-shod skids
        b.box((0, FOOT + 0.004, z), (0.80, 0.040, 0.050), RUBBER, bevel=0.008)
    x = BODY.at((DOOR, 0.0), 0.08, 0.004)[0]
    b.box((x + 0.030, FOOT + 0.070, 0), (0.070, 0.050, 2 * q.DOOR_HALF), ALU, bevel=0.004)


def door(b: Builder, opened: float = 0.0):
    """One leaf, hinged at its rear edge; an attendant opens it by its handle. `opened` in degrees."""
    d = q.DOOR_HALF
    hx, _, hz = BODY.at((DOOR, d), 0.85, 0.012)
    with b.push((hx, 0, hz), -opened):
        b.push((-hx, 0, -hz))
        a, c, post = -d + 0.004, d - 0.004, 0.050
        cols = [(DOOR, a), (DOOR, 0.0), (DOOR, c)]
        low = [y for y in (0.105, 0.26, 0.42, WAIST) if y <= WAIST]
        kw = dict(out=0.006, thick=0.028)
        _slab(b, cols, low, GREEN, **kw)
        _slab(b, cols, (WAIST, 0.62, q.SILL), IVORY, **kw)
        for d0, d1 in ((a, a + post), (c - post, c)):
            _slab(b, [(DOOR, d0), (DOOR, d1)], HIGH, IVORY, **kw)
        _slab(b, cols, (q.HEAD, q.HEAD + 0.055), IVORY, **kw)
        _pane(b, a + post, c - post, DOOR, q.SILL, q.HEAD, out=-0.004, across=2)
        big.slab(b, cols, (WAIST - 0.012, WAIST + 0.012), ALU, ALU, out=0.013, thick=0.012, body=BODY)
        big.slab(b, cols, (0.215, 0.270), RUBBER, RUBBER, out=0.026, thick=0.026, body=BODY)
        for y in (0.30, 0.78, 1.30):  # hinges
            p = BODY.at((DOOR, d), y, 0.014)
            b.tube((p[0], p[1] - 0.045, p[2]), (p[0], p[1] + 0.045, p[2]), 0.010, ALU, sides=8)
        x, y, z = BODY.at((DOOR, -d + 0.075), 0.72, 0.008)
        b.box((x, y, z), (0.012, 0.13, 0.038), ALU, bevel=0.003)
        b.pipe([(x, y + 0.02, z), (x - 0.042, y + 0.02, z), (x - 0.042, y + 0.02, z + 0.115)], 0.009, ALU, sides=8, bend=0.015, steps=2)
        b.pop()


def ski_pocket(b: Builder, z: float):
    """Skis stand outside beside the door: a canvas pocket in a wire frame below, a tube with fingers above."""
    wide, deep = 0.235, 0.120
    y0, y1 = FOOT + 0.16, FOOT + 0.60
    wall = lambda y: BODY.at((DOOR, z), y - FOOT, 0.006)[0]  # noqa: E731
    rings = []
    for y, s in ((y0, 0.80), (y0 + 0.10, 0.93), (y1, 1.0)):
        w, x, e = wide / 2 * s, wall(y), deep * s
        rings.append([(x, y, z - w), (x, y, z + w), (x - e * 0.75, y, z + w), (x - e, y, z + w * 0.72), (x - e, y, z - w * 0.72), (x - e * 0.75, y, z - w)])
    middle = [((min(p[0] for p in r) + max(p[0] for p in r)) / 2, z) for r in rings]
    for thin, turn in ((0.0, -1), (0.007, 1)):  # the canvas from outside and from inside
        verts = [[b.bm.verts.new(to_blender(b.world((x + thin * (1 if x < mx else -1) * (0 if abs(x - rings_x) < 1e-6 else 1), y, zz + thin * (1 if zz < mz else -1))))) for x, y, zz in ring] for ring, (mx, mz), rings_x in zip(rings, middle, (r[0][0] for r in rings))]
        for one, two in zip(verts, verts[1:]):
            for k in range(1, 6):
                m = (k + 1) % 6
                b._paint([b.bm.faces.new([one[k], one[m], two[m], two[k]][::turn])], CANVAS, True)
    b.poly(rings[0], CANVAS)
    b.poly([(x, y + 0.004, zz) for x, y, zz in reversed(rings[0])], CANVAS)
    b.pipe([*rings[-1][1:], rings[-1][0]], 0.0075, ALU, sides=6, bend=0.02, steps=2)
    y = FOOT + 1.20
    x = BODY.at((DOOR, z), 1.20, -0.002)[0]
    b.pipe([(x, y, z - wide / 2), (x - deep - 0.02, y, z - wide / 2), (x - deep - 0.02, y, z + wide / 2), (x, y, z + wide / 2)], 0.0085, ALU, sides=6, bend=0.03, steps=2)
    for k in (-1, 0, 1):
        b.tube((x, y, z + k * wide / 4), (x - deep - 0.02, y, z + k * wide / 4), 0.0055, RUBBER, sides=6)


def inside(b: Builder):
    """Two slatted benches across, two guests on each, looking at one another."""
    seat = FOOT + q.SEAT
    for s in (-1, 1):
        for k in range(4):
            b.box((0, seat - 0.006 * (k in (1, 2)), s * (0.385 + 0.085 * k)), (1.04 - 0.05 * (k == 3), 0.020, 0.074), SLAT, bevel=0.005)
        for k in range(3):
            b.box((0, seat + 0.10 + 0.10 * k, s * (0.700 + 0.010 * k)), (0.96, 0.075, 0.018), SLAT, bevel=0.005)
        for x in (-0.44, 0.44):
            b.box((x, seat - 0.022, s * 0.52), (0.028, 0.024, 0.34), ALU)
            b.beam((x, seat - 0.03, s * 0.42), (x, FOOT + q.FLOOR, s * 0.50), 0.026, 0.026, ALU)


def numbers(b: Builder):
    """A blank plate on both ends, for the game to write each cabin's own number on."""
    for side in (BACK, FRONT):
        p, up = BODY.at((side, 0.0), 0.66, 0.004), [m - n for m, n in zip(BODY.at((side, 0.0), 0.72), BODY.at((side, 0.0), 0.60))]
        with b.push_axes(p, (1, 0, 0) if side == BACK else (-1, 0, 0), up):
            b.picture(-0.095, -0.095, 0.190, 0.190, 0.010, 0.012, "TrimModern:chairNumber", ALU, margin=0.005, chamfer=0.002)


def hanger(b: Builder):
    """Four thin rods from the roof's corners to one joint beside the rope, and a bent tube from there up to the grip."""
    crown, node = FOOT + 1.672, (q.OUT, -0.52, 0.0)
    for x in (-0.24, 0.24):  # two rails on the roof
        b.section((x, crown + 0.030, -0.47), (x, crown + 0.030, 0.47), lift.channel(0.050, 0.030, 0.005, flip=x < 0), FRAME)
        for z in (-0.44, 0.44):
            b.box((x, crown - 0.006, z), (0.055, 0.050, 0.055), FRAME)
    for sz in (-1, 1):
        for x in (-0.24, 0.24):
            b.tube((node[0] + 0.012 * (1 if x > 0 else -1), node[1] - 0.05, sz * 0.030), (x, crown + 0.045, sz * 0.44), 0.0130, FRAME, sides=8)
            b.box((x, crown + 0.056, sz * 0.44), (0.060, 0.012, 0.060), FRAME, bevel=0.002)
    b.lathe(node, (0, 1, 0), [(0.0, -0.105), (0.034, -0.100), (0.044, -0.060), (0.044, 0.030), (0.030, 0.070), (0.0, 0.070)], FRAME, segments=14)
    b.pipe([(node[0], node[1] + 0.05, 0), (node[0], -0.030, 0), (-0.040, -0.030, 0)], 0.0230, FRAME, sides=10, bend=0.085, steps=4)


RAIL_OUT, RAIL_TOP = 0.175, 0.105  # where the grip's rollers run in a station: this far outside the rope, this far above it


def grip(b: Builder):
    """The cabin's own weight keeps it shut: jaws on the rope, a lever down to the hanger, two rollers that lift it on the station's rail."""
    grey = lift.GREY
    b.box((-0.006, -0.014, 0), (0.064, 0.082, 0.23), grey, bevel=0.014)
    for sz in (-1, 1):
        b.beam((0, 0.0, sz * 0.105), (0, 0.004, sz * 0.205), 0.056, 0.044, grey, bevel=0.011)
    b.box((-0.050, 0.030, 0), (0.030, 0.150, 0.16), grey, bevel=0.010)
    y = RAIL_TOP + 0.056
    for sz in (-0.085, 0.085):
        b.tube((-0.040, y, sz), (-RAIL_OUT - 0.030, y, sz), 0.0120, STEEL, sides=8)
        b.lathe((-RAIL_OUT, y, sz), (1, 0, 0), [(0.0, -0.022), (0.040, -0.022), (0.056, -0.018), (0.056, 0.018), (0.062, 0.020), (0.062, 0.026), (0.040, 0.026), (0.0, 0.026)], [grey, grey, lift.RUBBER, grey, grey, grey, grey], segments=18)
    b.beam((-0.055, 0.075, 0.0), (-0.115, -0.030, 0.0), 0.040, 0.022, STEEL, up=(0, 0, 1), bevel=0.004)
    b.lathe((-0.052, 0.062, 0), (0, 0, 1), [(0.0, -0.10), (0.017, -0.10), (0.017, 0.10), (0.0, 0.10)], ZINC, segments=8)


def cabin(b: Builder, opened: float = 0.0):
    for part in (grip, hanger, shell, inside, numbers):
        part(b)
    door(b, opened)
    ski_pocket(b, -0.485)


def tower(b: Builder, snow: float = 0.0):
    """A lattice mast that narrows upwards, its head spread like a Y under the arm, six wheels a side, a pole for hoisting the rope."""
    rope, half = q.TOWER_ROPE, 0.26
    pin = rope - 0.62
    lift.cast(b, (0, (0.26 - lift.TOWER_FOUNDATION) / 2, 0), (1.90, 0.26 + lift.TOWER_FOUNDATION, 1.90), 0.04)
    lift.tapered_mast(b, 0.62, half, 0.26, pin - 0.10, 7)
    lift.tower_head(b, half, q.GAUGE, rope, pin, lift.six_sheave_train, 0.20, 1.15, 0.80, 1.05)
    b.tube((0, pin, 0), (0, rope + 1.25, 0), 0.040, FRAME, sides=10)
    for sx in (-1, 1):
        b.tube((0, rope + 1.18, 0), (sx * (q.HALF - 0.10), pin + 0.11, 0), 0.011, ZINC, sides=6)
    lift.ladder(b, 0.0, -0.70, 0.40, pin + 0.30)
    lift.tower_plates(b, 2.8, -0.52)
    if snow:
        slope.snow_mound(b, 0.0, 0.0, 1.60, 1.50, 0.30, 5.0, below=1.2, rings=7, sides=18)
