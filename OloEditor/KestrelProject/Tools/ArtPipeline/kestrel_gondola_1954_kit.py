"""The small gondola of 1954 (#2353): a cabin for four on thin rods, a detachable grip closed by the cabin's weight, and a lattice tower.

Measures: gondola_1954_numbers.py; photographs and what each shows: OloEditor/KestrelProject/docs/content/reference/gondola-1954.md. The design is our own (D-009).
Frames: Assets/Models/Lifts/README.md. The cabin's wall is one curved surface, `BODY`, from which panels, panes and the door are cut.
"""

from __future__ import annotations

import math
import random

import gondola_1954_numbers as q
import kestrel_alpine_kit as kit
import kestrel_fastlift_kit as fast
import kestrel_gondola_1986_kit as big  # walls and panes cut from one curved surface
import kestrel_lift_kit as lift
import kestrel_slope_kit as slope
import kestrel_station_kit as st
from kestrel_art import Builder, to_blender
from kestrel_materials import LIBRARY, _m
from kestrel_snow import wild

LIBRARY["CabinIvory"] = _m("CabinIvory", "Gloss enamel of a small cabin, ivory", color=(0.640, 0.585, 0.430), metallic=0.0, roughness=0.26)
LIBRARY["CabinSky"] = _m("CabinSky", "Gloss enamel of a small cabin, muted light blue", color=(0.085, 0.195, 0.275), metallic=0.0, roughness=0.24)
IVORY, SKY, CANVAS = "CabinIvory", "CabinSky", "TrimSlope:tarp"
HEM = "TrimTimber:dark0"
ALU, RUBBER, STEEL, ZINC, SLAT = big.ALU, big.VINYL, lift.STEEL, lift.ZINC, "TrimTimber:brown0"
GLASS = "CarGlass"
FRAME, MAST = lift.GREY, lift.GREEN  # the cabin's rods; towers
DOOR, BACK, FAR, FRONT = big.DOOR, big.BACK, big.FAR, big.FRONT
BODY = big.Shape(q)
FOOT = q.FOOT
LOW = (0.02, 0.05, 0.12, 0.30, 0.44, 0.62, q.SILL)
HIGH = (q.SILL, 1.10, 1.22, 1.30, q.HEAD)
TALL = (*HIGH, 1.43, q.SIDE_HEAD)
END, SIDE_A, SIDE_C, LONG = 0.40, q.DOOR_HALF + 0.055, 0.60, 0.60  # windows: half the ends', the door side's from and to, half the far side's
WAIST = 0.54  # below it the cabin's colour, above it ivory
ROOF = [(1.535, 0.001), (1.550, 0.004), (1.582, 0.030), (1.608, 0.062), (1.630, 0.105), (1.650, 0.170), (1.665, 0.260)]


def _slab(b, cols, rows, name, **kw):
    big.slab(b, cols, rows, name, IVORY, body=BODY, edge=RUBBER, **kw)


def _pane(b, a, c, side, y0, y1, levels=(), **kw):
    """A pane bent at the same heights as the wall beside it."""
    big.pane(b, a, c, side, y0, y1, body=BODY, glass=GLASS, enamel=IVORY, levels=[y for y in levels if y0 - 1e-6 <= y <= y1 + 1e-6], **kw)


def shell(b: Builder, paint: str = SKY):
    """Walls, windows, roof and floor, with the doorway left open."""
    cols = lambda a, c: big.columns(a, c, body=BODY, grid=(-0.40, 0.0, 0.40))  # noqa: E731
    g = q.DOOR_HALF + 0.008
    around = cols((DOOR, g), (DOOR, -g))
    split = [y for y in LOW if y < WAIST]
    _slab(b, around, (*split, WAIST), paint)
    _slab(b, around, (WAIST, 0.62, q.SILL), IVORY)
    for a, c in (((DOOR, g), (DOOR, SIDE_A)), ((DOOR, -SIDE_A), (DOOR, -g))):
        _slab(b, cols(a, c), TALL, IVORY)
    for a, c in (((DOOR, SIDE_C), (BACK, -END)), ((BACK, END), (FAR, -LONG)), ((FAR, -0.035), (FAR, 0.035)), ((FAR, LONG), (FRONT, -END)), ((FRONT, END), (DOOR, -SIDE_C))):
        _slab(b, cols(a, c), HIGH, IVORY)
    everything = cols((DOOR, 0.001), (DOOR, 0.0))[:-1]
    _slab(b, cols((DOOR, SIDE_C), (DOOR, -SIDE_C)), (q.HEAD, 1.43, q.SIDE_HEAD), IVORY)
    _slab(b, everything, (q.SIDE_HEAD, q.EAVE), IVORY, closed=True)
    for a, c in ((SIDE_A, SIDE_C), (-SIDE_C, -SIDE_A)):
        _pane(b, a, c, DOOR, q.SILL, q.SIDE_HEAD, across=1, levels=TALL, round_=0.056)
    edge = [BODY.at((DOOR, -g), y, 0.002) for y in (*[y for y in LOW if y > 0.10], *HIGH[1:], 1.43)]
    b.pipe([*edge, BODY.at((DOOR, -g), q.SIDE_HEAD + 0.018, 0.002), BODY.at((DOOR, g), q.SIDE_HEAD + 0.018, 0.002), *[(x, y, -z) for x, y, z in reversed(edge)]], 0.0055, RUBBER, sides=5)  # the door's rubber, all round
    for side in (BACK, FRONT):  # a bead along the end walls' edges, where the sheets are folded over one another
        for k in (0.0, 1.0):
            col = (side if k == 0.0 else (side - 1) % 4, "c", k)
            b.pipe([BODY.at(col, y, 0.001) for y in (0.05, *[y for y in LOW if 0.05 < y < WAIST], WAIST)], 0.0065, paint, sides=5)
            b.pipe([BODY.at(col, y, 0.001) for y in (WAIST, 0.62, *HIGH, 1.43, q.SIDE_HEAD, 1.545)], 0.0065, IVORY, sides=5)
    for a, c in ((-LONG, -0.035), (0.035, LONG)):
        _pane(b, a, c, FAR, q.SILL, q.HEAD, across=2, levels=HIGH)
    for side in (BACK, FRONT):
        _pane(b, -END, END, side, q.SILL, q.HEAD, across=2, levels=HIGH, round_=0.060)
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


def door(b: Builder, opened: float = 0.0, paint: str = SKY):
    """One leaf, hinged at its rear edge; an attendant opens it by its handle. `opened` in degrees."""
    d = q.DOOR_HALF
    hx, _, hz = BODY.at((DOOR, d), 0.85, 0.024)  # one upright line for all hinges: a leaf cannot turn about a curved edge
    with b.push((hx, 0, hz), -opened):
        b.push((-hx, 0, -hz))
        a, c, post = -d + 0.004, d - 0.004, 0.050
        cols = [(DOOR, a), (DOOR, 0.0), (DOOR, c)]
        low = [y for y in (0.105, 0.30, 0.44, WAIST)]
        kw = dict(out=0.006, thick=0.028)
        _slab(b, cols, low, paint, **kw)
        _slab(b, cols, (WAIST, 0.62, q.SILL), IVORY, **kw)
        for d0, d1 in ((a, a + post), (c - post, c)):
            _slab(b, [(DOOR, d0), (DOOR, d1)], TALL[:-1], IVORY, **kw)
        _slab(b, cols, (TALL[-2], q.SIDE_HEAD + 0.014), IVORY, **kw)
        _pane(b, a + post, c - post, DOOR, q.SILL, TALL[-2], out=-0.004, across=2, levels=TALL[:-1], round_=0.056)
        big.slab(b, cols, (WAIST - 0.012, WAIST + 0.012), ALU, ALU, out=0.013, thick=0.012, body=BODY)
        big.slab(b, cols, (0.215, 0.270), RUBBER, RUBBER, out=0.026, thick=0.026, body=BODY)
        for y in (0.36, 0.85, 1.26):  # the hinges: pins in one line, on brackets where the wall draws back from it
            p = BODY.at((DOOR, d - 0.03), y, 0.004)
            b.tube((hx, FOOT + y - 0.045, hz), (hx, FOOT + y + 0.045, hz), 0.011, ALU, sides=8)
            b.box(((p[0] + hx) / 2, FOOT + y, hz - 0.018), (abs(p[0] - hx) + 0.012, 0.055, 0.050), ALU, bevel=0.004)
        x, y, z = BODY.at((DOOR, -d + 0.075), 0.72, 0.008)
        b.box((x, y, z), (0.012, 0.13, 0.038), ALU, bevel=0.003)
        b.pipe([(x, y + 0.02, z), (x - 0.042, y + 0.02, z), (x - 0.042, y + 0.02, z + 0.115)], 0.009, ALU, sides=8, bend=0.015, steps=2)
        b.pop()


def ski_pocket(b: Builder, z: float):
    """Skis stand outside beside the door: a sagging canvas bag on a wire ring below, a rack with fingers above."""
    wide, deep = 0.235, 0.120
    y0, y1 = FOOT + 0.15, FOOT + 0.60

    def bag(thin: float):
        def point(u: float, v: float):
            t = math.pi * u
            c, s = math.cos(t), math.sin(t)
            size = 1.0 + 0.20 * math.sin(math.pi * v) ** 1.4 * (1.25 - v) - 0.22 * (1.0 - v) ** 4  # the weight of the skis' ends: full low down, pulled in under the ring
            hang = math.sin(math.pi * min(1.0, 0.12 + 0.95 * v)) ** 0.6 * abs(s) ** 0.6
            fold = 0.017 * math.cos(math.tau * (2.6 * u + 0.28 * v)) + 0.010 * math.cos(math.tau * (5.3 * u - 0.5 * v) + 1.0)  # long folds that wander, short ones between
            crease = 0.009 * math.sin(math.tau * (2.7 * v + 0.5 * u)) * (1.0 - v)  # it buckles where it stands on its foot
            out = deep * size * abs(s) ** 0.62 + (fold + crease) * hang - thin
            y = y0 + (y1 - y0) * v - 0.050 * s * (1.0 - v) ** 2 + 0.014 * math.cos(math.tau * 1.5 * u + 0.6) * (1.0 - v) * s - 0.012 * v**6 * s * (0.5 + 0.5 * math.cos(math.tau * 3 * u))
            return BODY.at((DOOR, z), y - FOOT, 0.004)[0] - max(0.0, out), y, z + (wide / 2 * min(1.12, size) - thin) * math.copysign(abs(c) ** 0.62, c) + 0.010 * math.sin(math.pi * v) * s
        return point

    u0, v0, u1, v1 = b._band_rect(CANVAS)
    cloth = lambda u, v: (u0 + (u1 - u0) * (0.04 + 0.92 * u), v0 + (v1 - v0) * (0.04 + 0.92 * v))  # noqa: E731
    b.sheet(bag(0.0), 24, 9, CANVAS, uv=cloth, facing=(-1, 0, 0))
    b.sheet(bag(0.006), 24, 9, CANVAS, uv=cloth, facing=(1, 0, 0))
    foot = [bag(0.0)(k / 12, 0.0) for k in range(13)]
    for turn in (1, -1):
        big.turn_to(b, b.poly([(x, y + 0.003 * turn, zz) for x, y, zz in foot], CANVAS), (0, turn, 0))
    b.pipe([(x, max(y, y1 - 0.002), zz) for x, y, zz in (bag(0.0)(k / 12, 1.0) for k in range(13))], 0.0070, ALU, sides=6)
    b.pipe([bag(-0.001)(k / 14, 0.90) for k in range(15)], 0.0040, HEM, sides=4)  # the seam of its hem
    for u in (0.24, 0.76):  # and one down each front edge
        b.pipe([bag(-0.001)(u, v) for v in (0.02, 0.15, 0.3, 0.45, 0.6, 0.75, 0.9)], 0.0040, HEM, sides=4)
    wide = 0.332  # the rack is wider than the window behind it, so that it stands on sheet
    y = FOOT + 1.20
    x = BODY.at((DOOR, z), 1.20, -0.002)[0]
    for k in (-1, 1):
        b.box((x - 0.006, y, z + k * wide / 2), (0.014, 0.075, 0.040), ALU, bevel=0.004)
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
    for x in (-0.20, 0.20):  # two tubes along the roof, on pressed feet
        b.tube((x, crown + 0.030, -0.425), (x, crown + 0.030, 0.425), 0.020, FRAME, sides=12)
        for z in (-0.425, 0.425):
            b.lathe((x, crown + 0.030, z), (0, 0, math.copysign(1, z)), [(0.020, 0.0), (0.016, 0.008), (0.0, 0.012)], FRAME, segments=12)
        for z in (-0.35, 0.35):
            b.box((x, crown - 0.016, z), (0.112, 0.036, 0.078), RUBBER, bevel=0.004)  # a pad cut to the roof
            b.box((x, crown + 0.002, z), (0.120, 0.014, 0.085), FRAME, bevel=0.006)
            b.box((x, crown + 0.018, z), (0.052, 0.030, 0.060), FRAME, bevel=0.010)
            for sx in (-0.044, 0.044):
                b.tube((x + sx, crown + 0.006, z), (x + sx, crown + 0.018, z), 0.009, ZINC, sides=6)
    for sz in (-1, 1):
        for x in (-0.20, 0.20):
            end = (x, crown + 0.072, sz * 0.35)
            b.tube((node[0] + 0.012 * (1 if x > 0 else -1), node[1] - 0.05, sz * 0.030), end, 0.0130, FRAME, sides=8)
            for sx in (-0.014, 0.014):  # a forked eye with its pin
                b.box((x + sx, crown + 0.056, sz * 0.35), (0.008, 0.052, 0.034), FRAME, bevel=0.003)
            b.tube((x - 0.026, crown + 0.066, sz * 0.35), (x + 0.026, crown + 0.066, sz * 0.35), 0.007, ZINC, sides=8)
    b.lathe(node, (0, 1, 0), [(0.0, -0.105), (0.034, -0.100), (0.044, -0.060), (0.044, 0.030), (0.030, 0.070), (0.0, 0.070)], FRAME, segments=14)
    b.pipe([(node[0], node[1] + 0.05, 0), (node[0], NECK, 0), (-0.085, NECK, 0)], 0.0230, FRAME, sides=10, bend=0.085, steps=4)


NECK = -0.092  # the hanger's tube comes in under the rail at this height
RAIL_OUT, RAIL_TOP = 0.175, -0.024  # where the grip's rollers run in a station: this far outside the rope, this far above it


def grip(b: Builder):
    """The cabin's own weight keeps it shut: jaws on the rope, a lever down to the hanger, two rollers that lift it on the station's rail. What stands above the rope
    stays outside the wheels that press on the rope before the valley station."""
    grey = lift.GREY
    b.box((-0.006, -0.014, 0), (0.064, 0.082, 0.23), grey, bevel=0.014)
    for sz in (-1, 1):
        b.beam((0, 0.0, sz * 0.105), (0, 0.004, sz * 0.205), 0.056, 0.044, grey, bevel=0.011)
    b.box((-0.060, -0.030, 0), (0.070, 0.044, 0.17), grey, bevel=0.010)
    b.box((-0.079, -0.020, 0), (0.030, 0.190, 0.24), grey, bevel=0.010)  # the bracket that carries both axles and the hanger
    y = RAIL_TOP + 0.056
    for sz in (-0.090, 0.090):
        b.tube((-0.062, y, sz), (-RAIL_OUT - 0.030, y, sz), 0.0120, STEEL, sides=8)
        b.lathe((-RAIL_OUT, y, sz), (1, 0, 0), [(0.0, -0.022), (0.040, -0.022), (0.056, -0.018), (0.056, 0.018), (0.062, 0.020), (0.062, 0.026), (0.040, 0.026), (0.0, 0.026)], [grey, grey, lift.RUBBER, grey, grey, grey, grey], segments=18)
    b.beam((-0.100, 0.060, 0.0), (-0.112, -0.080, 0.0), 0.036, 0.020, STEEL, up=(0, 0, 1), bevel=0.004)
    b.lathe((-0.100, 0.058, 0), (0, 0, 1), [(0.0, -0.08), (0.015, -0.08), (0.015, 0.08), (0.0, 0.08)], ZINC, segments=8)


def cap_snow(b: Builder, depth: float):
    """A night's snow: one cushion on the narrow roof, round at its rim."""
    hx, hz = 0.405, 0.625

    def point(u: float, v: float):
        t, v = math.tau * u, 1.0 - (1.0 - v) ** 1.9
        c, s = math.cos(t), math.sin(t)
        k = (abs(c) ** 4 + abs(s) ** 4) ** (-1 / 4)
        x, z = c * k * hx * v, s * k * hz * v
        by = min(q.HX - q.inset(q.EAVE) - abs(x), q.HZ - q.ENDS * q.inset(q.EAVE) - abs(z))
        skin = next((y0 + (y1 - y0) * max(0.0, by - d0) / (d1 - d0) for (y0, d0), (y1, d1) in zip(ROOF, ROOF[1:]) if by <= d1), ROOF[-1][0])
        share = min(1.0, (1.0 - v) * 0.50 / (0.12 + 0.12 * wild(x / 0.16, z / 0.16, 7.0)))
        return x, FOOT + skin - 0.008 + depth * (0.85 + 0.35 * wild(x / 0.5, z / 0.5, 3.0)) * math.sqrt(1.0 - (1.0 - share) ** 2), z

    b.sheet(point, 24, 5, "SnowSettled", facing=(0, 1, 0))


def cabin(b: Builder, opened: float = 0.0, snow: float = 0.0, paint: str = SKY):
    """The whole cabin. `opened`: its door, in degrees; `paint`: the colour below the waist."""
    for part in (grip, hanger, inside, numbers):
        part(b)
    shell(b, paint)
    door(b, opened, paint)
    if snow:
        cap_snow(b, snow)
    ski_pocket(b, -0.485)


def six_wheels(b: Builder, x: float, rope_y: float, pin_y: float, material: str = lift.GREEN):
    """`lift.six_sheave_train` with its rope catchers 0.13 m lower: the cabins' hangers come in over them."""
    pitch, radius = 0.50, 0.205
    axle, out = rope_y - radius, math.copysign(1, x)
    bogie, half = axle - 0.105, axle - 0.215
    for sz in (-1, 1):
        for k in (0.5, 1.5, 2.5):
            lift.sheave(b, (x, axle, sz * k * pitch), radius, segments=20)
        lift.link(b, x, *sorted(((sz * 1.5 * pitch, axle), (sz * 2.5 * pitch, axle))), (sz * 2.0 * pitch, bogie), 0.060, material)
        lift.link(b, x, *sorted(((sz * 0.5 * pitch, axle), (sz * 2.0 * pitch, bogie))), (sz * 1.5 * pitch, half), 0.082, material)
        lift.rope_catcher(b, x, rope_y - 0.13, axle, sz * 1.5 * pitch, out, 0.145, 2.2 * pitch)
    lift.link(b, x, (-1.5 * pitch, half), (1.5 * pitch, half), (0.0, pin_y), 0.104, material)


def tower(b: Builder, snow: float = 0.0):
    """A lattice mast that narrows upwards, its head spread like a Y under the arm, six wheels a side, a pole for hoisting the rope."""
    rope, half = q.TOWER_ROPE, 0.26
    pin = rope - 0.62
    lift.cast(b, (0, (0.26 - lift.TOWER_FOUNDATION) / 2, 0), (1.90, 0.26 + lift.TOWER_FOUNDATION, 1.90), 0.04)
    lift.tapered_mast(b, 0.62, half, 0.26, pin - 0.10, 7)
    lift.tower_head(b, half, q.GAUGE, rope, pin, six_wheels, 0.20, 1.15, 0.80, 1.05)
    b.tube((0, pin, 0), (0, rope + 1.25, 0), 0.040, MAST, sides=10)
    for sx in (-1, 1):
        b.tube((0, rope + 1.18, 0), (sx * (q.HALF - 0.10), pin + 0.11, 0), 0.011, ZINC, sides=6)
    lift.ladder(b, 0.0, -0.70, 0.40, pin + 0.30)
    lift.tower_plates(b, 2.8, -0.52)
    if snow:
        slope.snow_mound(b, 0.0, 0.0, 1.60, 1.50, 0.30, 5.0, below=1.2, rings=7, sides=18)


# --- the station -----------------------------------------------------------------------------------
# A low rendered hall under a shallow gable with two openings that widen to the ground, after the photograph of Schatzalp. What happens inside is reasoned.

LIME, INSIDE, OAK, THICK = "LimeRender", "LimePlaster", kit.HEWN, 0.30
OPEN_TOP, OPEN_HIGH, OPEN_LOW = q.ROPE + 0.62, 0.92, 1.22  # the openings' head; half their width there and at the ground
WINDOW = (1.25, 2.35)  # sill and head


LEVELS = (0.0, 1.05, 2.10, 2.79, 3.48, 4.17, 4.86, 5.55)  # with the heights at which the sheet turns round (kestrel_alpine_kit.lime_v)


def lime(b: Builder, corners, us, facing):
    """A face of limewashed render, cut at the same heights everywhere: the sheet's height does not run evenly, so a tall face beside a short one would show a step."""
    low, high = min(c[1] for c in corners), max(c[1] for c in corners)
    cuts = [low, *(y for y in LEVELS if low + 0.01 < y < high - 0.01), high]
    if len(cuts) < 3:
        return _lime(b, corners, us, facing)
    ring = [(*c, u) for c, u in zip(corners, us)]
    for y0, y1 in zip(cuts, cuts[1:]):
        part = ring
        for at, sign in ((y0, 1), (y1, -1)):
            kept = []
            for p, n in zip(part, part[1:] + part[:1]):
                dp, dn = sign * (p[1] - at), sign * (n[1] - at)
                if dp >= -1e-9:
                    kept.append(p)
                if (dp > 1e-9 and dn < -1e-9) or (dp < -1e-9 and dn > 1e-9):
                    t = dp / (dp - dn)
                    kept.append(tuple(a + (c - a) * t for a, c in zip(p, n)))
            part = kept
        if len(part) >= 3:
            _lime(b, [p[:3] for p in part], [p[3] for p in part], facing)


def _lime(b: Builder, corners, us, facing):
    verts = [b.bm.verts.new(to_blender(b.world(c))) for c in corners]
    f = b.bm.faces.new(verts)
    b._paint([f], LIME)
    level = max(c[1] for c in corners) - min(c[1] for c in corners) < 1e-6  # the top of an opening: its depth stands in for the height; below the ground the sheet runs back
    b._set_uv(f, {v: (c[0] / 2.0, 0.45 - c[2] / 3.0) if level else (u / 2.0, kit.lime_v(abs(c[1]))) for v, u, c in zip(verts, us, corners)})
    big.turn_to(b, f, facing)


def face(b: Builder, corners, way: int):
    """One face of the front wall: render outside, plaster inside."""
    if way > 0:
        lime(b, corners, [c[0] for c in corners], (0, 0, 1))
    else:
        big.turn_to(b, b.poly(corners, INSIDE), (0, 0, -1))


def wall(b: Builder, long: float, top, openings, seed: float):
    """One rendered wall in its own frame (x along it, z outwards, its outer face at z = 0), outside, inside and the reveals of `openings` (x0, y0, x1, y1)."""
    marks = sorted({0.0, long, *(v for o in openings for v in (o[0], o[2]))})
    for a, c in zip(marks, marks[1:]):
        holes = sorted((o[1], o[3]) for o in openings if o[0] < (a + c) / 2 < o[2])
        start = -0.40
        for low, high in [*holes, (None, None)]:
            ends = (top(a), top(c)) if low is None else (low, low)
            peak = [] if low is not None or not a < long / 2 < c else [long / 2]
            if min(ends) - start > 0.02:
                ring = [(a, start), (c, start), (c, ends[1]), *((x, top(x)) for x in peak), (a, ends[0])]
                for z, way in ((0.0, 1), (-THICK, -1)):
                    if way > 0:
                        lime(b, [(x, y, z) for x, y in ring], [x + seed for x, _ in ring], (0, 0, 1))
                    else:
                        big.turn_to(b, b.poly([(x, y, z) for x, y in ring], INSIDE), (0, 0, -1))
            start = high if high is not None else start
    for x0, y0, x1, y1 in openings:
        for (xa, ya), (xc, yc), way in (((x0, y0), (x0, y1), (1, 0, 0)), ((x1, y0), (x1, y1), (-1, 0, 0)), ((x0, y1), (x1, y1), (0, -1, 0)), ((x0, y0), (x1, y0), (0, 1, 0))):
            if y0 > 0.1 or way[1] <= 0:
                lime(b, [(xa, ya, 0), (xc, yc, 0), (xc, yc, -THICK), (xa, ya, -THICK)], [0, 0, 0.3, 0.3], way)
    b.box((long / 2, -st.DEEP / 2 - 0.05, -THICK / 2), (long, st.DEEP - 0.1, THICK - 0.02), "Concrete")
    doors = sorted((o[0], o[2]) for o in openings if o[1] < 0.1)
    x = 0.0
    for a, c in [*doors, (long, long)]:
        if a - x > 0.05:
            b.box(((x + a) / 2, 0.02, 0.010), (a - x, 0.64, 0.034), "LimeRenderGrey", bevel=0.006)  # a cement skirting against the splash
        x = c


def window(b: Builder, x0: float, x1: float, snow: float):
    """A wooden window with a mullion, a glazing bar and a stone sill."""
    y0, y1 = WINDOW
    z = -0.14
    for x in (x0 + 0.035, (x0 + x1) / 2, x1 - 0.035):
        b.box((x, (y0 + y1) / 2, z), (0.07, y1 - y0, 0.07), OAK, bevel=0.006)
    for y, tall in ((y0 + 0.035, 0.07), (y0 + (y1 - y0) * 0.68, 0.032), (y1 - 0.035, 0.07)):
        b.box(((x0 + x1) / 2, y, z), (x1 - x0, tall, 0.062), OAK, bevel=0.004)
    for off, turn in ((z + 0.003, 1), (z - 0.003, -1)):
        b.poly([(x0 + 0.03, y0 + 0.03, off), (x1 - 0.03, y0 + 0.03, off), (x1 - 0.03, y1 - 0.03, off), (x0 + 0.03, y1 - 0.03, off)][::turn], GLASS)
    b.box(((x0 + x1) / 2, y0 - 0.025, -0.02), (x1 - x0 + 0.12, 0.05, 0.20), "Concrete", bevel=0.008)
    if snow:
        kit.sill_snow(b, x0, x1, y0, x0 * 1.7, depth=snow * 0.2, reveal=0.10)


def doorway(b: Builder, a: float, c: float, high: float):
    """A timber frame round an opening without a leaf."""
    for x in (a + 0.06, c - 0.06):
        b.box((x, high / 2, -THICK / 2), (0.12, high, THICK + 0.05), OAK, bevel=0.008)
    b.box(((a + c) / 2, high - 0.07, -THICK / 2), (c - a + 0.06, 0.15, THICK + 0.07), OAK, bevel=0.008)
    lift.cast(b, ((a + c) / 2, (q.PLATFORM - 0.594) / 2, -THICK / 2 + 0.02), (c - a - 0.02, q.PLATFORM + 0.606, THICK + 0.14), 0.012)  # the threshold, through the whole wall


def front(b: Builder, top):
    """The wall towards the line, with the cabins' two openings."""
    s, h = q.SIDE, OPEN_TOP
    xs = [(-q.HALF - OPEN_LOW, -q.HALF - OPEN_HIGH), (-q.HALF + OPEN_LOW, -q.HALF + OPEN_HIGH), (q.HALF - OPEN_LOW, q.HALF - OPEN_HIGH), (q.HALF + OPEN_LOW, q.HALF + OPEN_HIGH)]  # each edge: at the ground, at the head
    for z, way in ((0.0, 1), (-THICK, -1)):
        for (a0, a1), (c0, c1) in (((-s, -s), xs[0]), (xs[1], xs[2]), (xs[3], (s, s))):
            face(b, [(a0, -0.40, z), (c0, -0.40, z), (c1, h, z), (a1, h, z)], way)
        face(b, [(-s, h, z), (s, h, z), (s, top(s), z), (0, top(0), z), (-s, top(s), z)], way)
    for k, (low, high) in enumerate(xs):
        lime(b, [(low, -0.40, 0), (high, h, 0), (high, h, -THICK), (low, -0.40, -THICK)], [0, 0, 0.3, 0.3], (1 if k % 2 == 0 else -1, 0, 0))
        b.beam((low, 0.0, 0.012), (high, h, 0.012), 0.10, 0.030, MAST, up=(0, 0, 1))  # an iron edge where a swinging cabin would chip the render
    for sx in (-1, 1):
        lime(b, [(sx * q.HALF - OPEN_HIGH, h, 0), (sx * q.HALF + OPEN_HIGH, h, 0), (sx * q.HALF + OPEN_HIGH, h, -THICK), (sx * q.HALF - OPEN_HIGH, h, -THICK)], [0, 1.8, 1.8, 0], (0, -1, 0))
        b.box((sx * q.HALF, h, 0.012), (2 * OPEN_HIGH + 0.10, 0.10, 0.030), MAST, bevel=0.004)
    b.box((0, -st.DEEP / 2 - 0.05, -THICK / 2), (2 * s, st.DEEP - 0.1, THICK - 0.02), "Concrete")
    for x0, x1 in ((-s, xs[0][0]), (xs[1][0], xs[2][0]), (xs[3][0], s)):
        b.box(((x0 + x1) / 2, 0.02, 0.010), (abs(x1 - x0) - 0.06, 0.64, 0.034), "LimeRenderGrey", bevel=0.006)


def loop(off: float, z1: float, steps: int = 24, m_=q):
    """A line `off` metres outside the rope: up the arriving side (-X), round the bend, back along the leaving side."""
    r = m_.HALF + off
    bend = [((-r * math.cos(math.pi * k / steps), m_.TURN - r * math.sin(math.pi * k / steps)), (-math.cos(math.pi * k / steps), -math.sin(math.pi * k / steps))) for k in range(steps + 1)]
    return [((-r, z1), (-1.0, 0.0)), *bend, ((r, z1), (1.0, 0.0))]


def rail(b: Builder, m_=q):
    """The rail on which the grips' two rollers run, in brackets under a beam that follows it, and the joists that carry the beam from wall to wall."""
    y, z1 = m_.ROPE + RAIL_TOP, m_.FRONT - 0.10
    fast.sweep(b, loop(RAIL_OUT, z1, m_=m_), [(-0.035, y - 0.014), (0.045, y - 0.014), (0.045, y), (-0.035, y)], STEEL)
    fast.sweep(b, loop(RAIL_OUT + 0.052, z1, m_=m_), [(-0.007, y - 0.014), (0.007, y - 0.014), (0.007, y + 0.150), (-0.007, y + 0.150)], MAST)
    high = m_.ROPE + 0.72
    fast.sweep(b, loop(RAIL_OUT + 0.10, z1, m_=m_), [(-0.06, high - 0.08), (0.06, high - 0.08), (0.06, high + 0.08), (-0.06, high + 0.08)], MAST)
    line = loop(RAIL_OUT + 0.082, z1 - 0.25, m_=m_)
    total = big.length(line)
    for k in range(17):
        (x, z), (nx, nz) = big.along(line, total * k / 16)
        yaw = math.degrees(math.atan2(-nz, nx))
        b.box((x, (y - 0.04 + high) / 2, z), (0.045, high - y + 0.04, 0.070), MAST, yaw=yaw)
    for z in m_.JOISTS:
        b.section((-m_.SIDE + 0.10, high + 0.17, z), (m_.SIDE - 0.10, high + 0.17, z), lift.i_beam(0.18, 0.12, 0.010, 0.014), MAST)


def drive(b: Builder, driven: bool, m_=q):
    """The big wheel on its four-legged stand; in the valley with gearbox and motor inside it, at the top with nothing but its bearing."""
    st.spoked_wheel(b, m_.ROPE, m_.WHEEL, material=lift.GREY)
    st.block(b, 0, 0, 0.18, 1.90, 1.90)
    lift.pedestal(b, m_.ROPE, 0.74, 0.74, 0.18, material=MAST)
    if driven:
        st.gearbox(b, (0, 0.62, 0), (0.50, 0.46, 0.52))
        b.box((0, 0.28, 0), (0.70, 0.20, 0.70), "Concrete", bevel=0.012)
        st.motor(b, (0, 0.62, -0.30), length=0.62, radius=0.20, axis=(0, 0, -1), box_side=(1, 0, 0))
        b.box((0, 0.32, -0.62), (0.44, 0.28, 0.50), "Concrete", bevel=0.012)
    for sx in (-1, 1):  # a railing keeps guests off the wheel
        b.pipe([(sx * 1.16, 0.05, 1.30), (sx * 1.16, 1.02, 1.30), (sx * 1.16, 1.02, -1.30), (sx * 1.16, 0.05, -1.30)], 0.021, MAST, sides=8, bend=0.10, steps=3)
        b.tube((sx * 1.16, 0.55, 1.30), (sx * 1.16, 0.55, -1.30), 0.016, MAST, sides=8)
        b.tube((sx * 1.16, 0.05, 0.0), (sx * 1.16, 1.02, 0.0), 0.021, MAST, sides=8)


def portal(b: Builder, z: float, foot: float, m_=q):
    """The post before the valley station: its wheels press the rope level. They hang from the inner side only, so that the grips pass outside."""
    rope, half = m_.ROPE, m_.HALF
    arm = rope + st.PIN_OFF
    for zz, size in ((z, 0.80), (z + 0.95, 0.60)):
        lift.cast(b, (0, (foot - 1.2) / 2, zz), (size, foot + 1.2, size), 0.035)
    b.section((0, foot, z), (0, arm + 0.12, z), lift.i_beam(0.20, 0.18, 0.010, 0.014), MAST, up=(0, 0, 1))
    b.box((0, foot + 0.011, z), (0.42, 0.022, 0.42), MAST, bevel=0.003)
    st.anchor_bolts(b, 0, foot + 0.022, z, 0.33, 0.33, 0.014)
    b.section((0, foot + 0.01, z + 0.95), (0, arm - 0.30, z + 0.10), lift.i_beam(0.13, 0.12, 0.008, 0.010), MAST, up=(0, 0, 1))
    b.box((0, foot + 0.010, z + 0.95), (0.30, 0.020, 0.30), MAST, bevel=0.003)
    st.anchor_bolts(b, 0, foot + 0.02, z + 0.95, 0.22, 0.22, 0.012)
    for sz in (-1, 1):
        b.section((-half + 0.10, arm, z + sz * 0.112), (half - 0.10, arm, z + sz * 0.112), lift.channel(0.16, 0.055, 0.009, flip=sz < 0), MAST)
        b.plate([(-0.30, arm - 0.075, z + sz * 0.112), (0.30, arm - 0.075, z + sz * 0.112), (0.11, arm - 0.34, z + sz * 0.112), (-0.11, arm - 0.34, z + sz * 0.112)][:: -sz], (0, 0, sz), 0.010, MAST, bevel=0.002)
    for sx in (-1, 1):
        for x in (half * 0.42, half * 0.72, half - 0.105):
            b.box((sx * x, arm, z), (0.012, 0.142, 0.212), MAST)
        b.push_axes((0, 2 * rope, z), (1, 0, 0), (0, -1, 0))
        r = 0.19
        for k in (-0.23, 0.23):
            lift.sheave(b, (sx * half, rope - r, k), r)
        big.rocker(b, sx * half, (-0.23, rope - r), (0.23, rope - r), (0.0, rope - st.PIN_OFF), 0.068, 0.055, sides=(-sx,), material=MAST)
        b.pop()


def floors(b: Builder, m_=q):
    """The cabins' way of bare concrete, the platform round it a hand higher, its edge of timber."""
    s, z0, z1 = m_.SIDE - THICK + 0.01, m_.BACK + THICK - 0.01, m_.FRONT - THICK + 0.01
    bend = max(0.0, getattr(m_, "ROUND", 0.0) - THICK)  # the radius of the hall's rear corners inside
    if bend:
        plan = [(s, m_.FRONT), (-s, m_.FRONT), *[(-s + bend - bend * math.cos(math.pi / 2 * k / 6), z0 + bend - bend * math.sin(math.pi / 2 * k / 6)) for k in range(7)], *[(s - bend + bend * math.sin(math.pi / 2 * k / 6), z0 + bend - bend * math.cos(math.pi / 2 * k / 6)) for k in range(7)]]
        b.plate([(x, -st.DEEP, z) for x, z in plan], (0, 1, 0), st.DEEP + 0.045, "Concrete")
    else:
        lift.cast(b, (0, (0.045 - st.DEEP) / 2, (z0 + m_.FRONT) / 2), (2 * s, 0.045 + st.DEEP, m_.FRONT - z0), 0.01)
    r, top, n = m_.EDGE, m_.PLATFORM, 20
    rim = [(-r, z1), *[(-r * math.cos(math.pi * k / n), m_.TURN - r * math.sin(math.pi * k / n)) for k in range(n + 1)], (r, z1)]

    def outer(p):
        x, z = p
        if z >= m_.TURN:
            return math.copysign(s, x), z
        dx, dz = x, z - m_.TURN
        k = min(s / abs(dx) if abs(dx) > 1e-6 else 99.0, (z0 - m_.TURN) / dz)
        px, pz = dx * k, m_.TURN + dz * k
        cx, cz = math.copysign(s - bend, px), z0 + bend
        if bend and abs(px) > s - bend and pz < cz:  # in a round corner: on to its arc instead
            low, high = 0.0, k
            for _ in range(30):
                mid = (low + high) / 2
                qx, qz = dx * mid, m_.TURN + dz * mid
                if abs(qx) > s - bend and qz < cz and math.hypot(qx - cx, qz - cz) > bend:
                    high = mid
                else:
                    low = mid
            return dx * low, m_.TURN + dz * low
        return px, pz

    for p, c in zip(rim, rim[1:]):
        a, e = outer(p), outer(c)
        ring = [(p[0], top, p[1]), (c[0], top, c[1]), (e[0], top, e[1])]
        if not bend and abs(a[0] - e[0]) > 0.02 and abs(a[1] - e[1]) > 0.02:
            ring.append((math.copysign(s, a[0]), top, z0))
        ring.append((a[0], top, a[1]))
        for k in range(1, len(ring) - 1):
            big.turn_to(b, b.poly([ring[0], ring[k], ring[k + 1]], "Concrete"), (0, 1, 0))
    line = [((x, z), ((math.copysign(1, x), 0.0) if z >= m_.TURN else (x / r, (z - m_.TURN) / r))) for x, z in rim]
    fast.sweep(b, line, [(0.0, 0.03), (0.0, top + 0.010), (0.11, top + 0.010), (0.11, 0.03)], "TrimTimber:grey0")
    lift.cast(b, (0, (0.030 - st.DEEP) / 2, m_.FRONT + 1.20), (2 * (m_.HALF + 1.35), 0.030 + st.DEEP, 2.40), 0.02)  # the apron before the openings


def booth(b: Builder, rng: random.Random):
    """Where the attendant stands: a desk with the stop button, a stove-pipe stool and a board for the skis."""
    x, z = q.SIDE - THICK - 0.32, 0.9
    b.box((x, q.PLATFORM + 0.50, z), (0.44, 1.00, 0.85), OAK, bevel=0.010)
    b.box((x - 0.02, q.PLATFORM + 1.03, z), (0.54, 0.05, 0.95), "TrimTimber:grey0", bevel=0.008)
    b.box((x + 0.02, q.PLATFORM + 1.17, z + 0.22), (0.20, 0.22, 0.26), MAST, bevel=0.012)
    b.lathe((x - 0.085, q.PLATFORM + 1.19, z + 0.22), (-1, 0, 0), [(0.0, 0.0), (0.030, 0.0), (0.030, 0.016), (0.022, 0.026), (0.0, 0.028)], "TrimLift:red", segments=14)


def notice_board(b: Builder, x: float, w: float, h: float, low: float):
    """A glazed box on the wall for timetable and piste map, under a little roof of its own."""
    b.box((x, low + h / 2, 0.045), (w, h, 0.07), OAK, bevel=0.006)
    b.box((x, low + h / 2, 0.084), (w - 0.12, h - 0.12, 0.010), "SeatCloth")
    for dx, dy, pw, ph, turn in ((-0.18, 0.01, 0.28, 0.42, 1.5), (0.17, 0.12, 0.25, 0.19, -2.0), (0.18, -0.12, 0.23, 0.20, 1.0)):  # printed sheets
        c, sn = math.cos(math.radians(turn)), math.sin(math.radians(turn))
        ring = [(x + dx + c * px - sn * py, low + h / 2 + dy + sn * px + c * py, 0.096) for px, py in ((-pw / 2, -ph / 2), (pw / 2, -ph / 2), (pw / 2, ph / 2), (-pw / 2, ph / 2))]
        b.poly(ring, "CabinWhite")
    b.beam((x - w / 2 - 0.06, low + h + 0.05, 0.10), (x + w / 2 + 0.06, low + h + 0.05, 0.10), 0.030, 0.22, OAK, bevel=0.005)


def station(b: Builder, driven: bool, snow: float = 0.0):
    """The whole station with its line towards +Z. Cabins come in on -X, go round behind the wheel and leave on +X; attendants push them and open the doors."""
    rng = random.Random(1954 if driven else 1955)
    s, z0, z1 = q.SIDE, q.BACK, q.FRONT
    roof = kit.Roof(ridge=q.WALL + 0.16 + s * math.tan(math.radians(q.PITCH)), pitch=q.PITCH, half_width=s + 0.75, z0=z0 - 0.70, z1=z1 + 0.80)
    eave = lambda x: roof.y(s) - 0.05  # noqa: E731
    gable = lambda x: roof.y(abs(x)) - 0.05  # noqa: E731
    a, c = q.DOORS
    deep = z1 - z0
    high = 2.35
    y0, y1 = WINDOW
    for way, yaw, at in ((1, 90, z1), (-1, 270, z0)):  # the leaving side, the arriving side
        place = (lambda z: z1 - z) if way > 0 else (lambda z: z - z0)
        door = sorted((place(a), place(c)))
        panes = [sorted((place(m - 0.65), place(m + 0.65))) for m in (2.7, 0.55, -4.75)]
        with b.push((way * s, 0, at), yaw):
            wall(b, deep, eave, [(door[0], -0.40, door[1], high), *((p[0], y0, p[1], y1) for p in panes)], 3.0 * way)
            doorway(b, *door, high)
            for p in panes:
                window(b, *p, snow)
            kit.lean_to(b, door[0] - 0.40, door[1] + 0.40, high + 0.62, 1.15, 0.34, rng, snow=snow * 0.5, seed=21.0 + way)
            m = (door[0] + door[1]) / 2
            if way > 0:  # the side where guests come, in the valley, and leave, at the top
                b.picture(m - 1.15, high + 0.86, 2.30, 0.424, 0.050, 0.046, "TrimRopeway:gondelbahn", OAK, margin=0.030, chamfer=0.006)
                kit.bench(b, door[1] + 1.95, 0.0, 0.05, 1.70, rng, below=0.5)
                notice_board(b, door[1] + 0.60, 0.84, 0.70, 1.22)
    back = [(1.1, 2.5), (6.1, 7.5)] + ([] if driven else [(3.6, 5.0)])
    with b.push((s, 0, z0), 180):
        wall(b, 2 * s, lambda x: gable(x - s), [(p, y0, m, y1) for p, m in back] + ([(3.45, -0.40, 5.15, high)] if driven else []), 7.0)
        for p, m in back:
            window(b, p, m, snow)
        if driven:
            doorway(b, 3.45, 5.15, high)
            kit.lean_to(b, 3.05, 5.55, high + 0.62, 1.15, 0.34, rng, snow=snow * 0.5, seed=25.0)
            b.picture(4.30 - 0.52, high + 0.86, 1.04, 0.48, 0.050, 0.046, "TrimRopeway:kasse", OAK, margin=0.025, chamfer=0.006)
            lift.cast(b, (4.30, -0.27, 0.85), (1.9, 0.66, 1.70), 0.02)  # a landing before it, two fingers over the ground
    with b.push((0, 0, z1), 0):
        front(b, gable)
        big.lettering(b, "GONDELBAHN", 0.0, OPEN_TOP + 0.20, 0.03, 0.46, MAST)
    kit.roof_frame(b, roof, s, z0, z1, rng)
    kit.shingles(b, roof, rng, covered=snow > 0)
    if snow:
        st.snow_blanket(b, roof, snow, 5.0)
    for way in (-1, 1):  # boards under the rafters, as one sees them from the platform
        inner = s - THICK
        n = round(inner / 0.24)
        for k in range(n):
            x0, x1 = inner * k / n + 0.005, inner * (k + 1) / n - 0.005
            big.turn_to(b, b.poly([(way * x0, roof.y(x0) - 0.17, z1 - THICK), (way * x1, roof.y(x1) - 0.17, z1 - THICK), (way * x1, roof.y(x1) - 0.17, z0 + THICK), (way * x0, roof.y(x0) - 0.17, z0 + THICK)], kit.GREY[(k * 5 + k // 3) % 2]), (0, -1, 0))
        big.turn_to(b, b.poly([(0, roof.y(0) - 0.15, z0 + THICK), (way * inner, roof.y(inner) - 0.15, z0 + THICK), (way * inner, roof.y(inner) - 0.15, z1 - THICK), (0, roof.y(0) - 0.15, z1 - THICK)], "BlackRubber"), (0, -1, 0))  # dark behind the joints
    rail(b)
    drive(b, driven)
    floors(b)
    booth(b, rng)
    if driven:
        portal(b, q.GUIDE, 0.16)
    else:  # at the top the rope falls away: wheels under it
        st.guide_post(b, q.HALF, q.ROPE, q.GUIDE, 0.16, False, 1, deep=1.2)
    for z in (-4.4, -0.6, 2.9):  # lamps under the joists
        for x in (-3.1, 3.1):
            b.tube((x, q.ROPE + 0.80, z), (x, q.ROPE + 0.42, z), 0.010, ZINC, sides=6)
            b.lathe((x, q.ROPE + 0.42, z), (0, -1, 0), [(0.0, 0.0), (0.045, 0.0), (0.055, 0.08), (0.18, 0.17), (0.18, 0.185), (0.0, 0.17)], [ZINC, ZINC, MAST, MAST, IVORY], segments=12)
    for way in (-1, 1):  # a ramp of concrete outside each doorway
        big.turn_to(b, b.poly([(way * (s - 0.02), q.PLATFORM, a + 0.1), (way * (s - 0.02), q.PLATFORM, c - 0.1), (way * (s + 1.3), 0.012, c - 0.1), (way * (s + 1.3), 0.012, a + 0.1)], "Concrete"), (0, 1, 0))
        for z, out in ((a + 0.1, -1), (c - 0.1, 1)):
            big.turn_to(b, b.poly([(way * (s - 0.02), q.PLATFORM, z), (way * (s + 1.3), 0.012, z), (way * (s + 1.3), -0.6, z), (way * (s - 0.02), -0.6, z)], "Concrete"), (0, 0, out))
        big.turn_to(b, b.poly([(way * (s + 1.3), 0.012, a + 0.1), (way * (s + 1.3), 0.012, c - 0.1), (way * (s + 1.3), -0.6, c - 0.1), (way * (s + 1.3), -0.6, a + 0.1)], "Concrete"), (way, 0, 0))
