"""Stations of the small cable car of 1950 (#2353): a rendered hall for both cabins under a low gable, one platform between the two bays, lower wings beside it.

What is measured and what is reasoned: OloEditor/KestrelProject/docs/content/reference/cable-car-1950.md. Frame: the line leaves towards +Z, a cabin at rest has its
middle at z = 0, the tracks lie at x = -3 and +3, the ground at y = 0.
"""

from __future__ import annotations

import math
import random

import kestrel_alpine_kit as kit
import kestrel_cable_car_1950_kit as car
import kestrel_cable_car_1950_tower as tw
import kestrel_gondola_1954_kit as small  # rendered walls that keep their sheet's courses
import kestrel_gondola_1986_kit as big
import kestrel_lift_kit as lift
import kestrel_slope_kit as slope
import kestrel_station_kit as st
from kestrel_art import Builder

IRON, ZINC, STEEL, GREY, OAK = car.IRON, car.ZINC, car.STEEL, car.GREY, kit.HEWN
BOARDS = ("TrimTimber:grey0", "TrimTimber:grey1")
HALF = car.GAUGE / 2
small.LEVELS = (0.0, 1.05, *(2.10 + 0.69 * k for k in range(12)))  # this hall is taller than the one the list was made for: the same courses, further up
big.STROKES.setdefault("S", ([(0.60, 0.84), (0.48, 0.97), (0.32, 1.0), (0.13, 0.94), (0.04, 0.78), (0.11, 0.62), (0.32, 0.52), (0.52, 0.41), (0.62, 0.24), (0.54, 0.07), (0.33, 0.0), (0.12, 0.04), (0.0, 0.18)],))
big.STROKES.setdefault("I", ([(0.05, 0.0), (0.05, 1.0)],))

PLATFORM = 0.90  # over the ground
ROPE = PLATFORM - 0.015 - car.FLOOR - car.FOOT - car.AXLE  # so that the cabin's floor and the platform are level
SIDE, BACK, FRONT, THICK = 5.50, -6.60, 3.40, small.THICK  # the hall's outer faces
WALL, PITCH = 7.95, 13.0  # its eaves, its roof's slope
OPEN, OPEN_TOP = 4.55, ROPE + 0.95  # half the opening, and its head
INNER, OUTER = 1.93, 4.09  # the platform's edge and the outer walk's: a bay lies between them
BUFFER = -2.12  # z of a bay's rear end
WHEEL, WHEEL_AT, HAUL = 1.30, -4.70, 3.168  # the haul rope's wheel in the top station, and where that rope runs
ARC, ARC_AT = 2.00, -3.70  # the shoe over which a track rope leaves the hall, its middle
WING, WING_BACK, WING_FRONT, WING_WALL = 4.60, -5.70, 1.90, 4.35  # a wing's length, its long walls, its eaves
ENTRY = 1.10  # half the doorway behind


def rope_y(z: float) -> float:
    return ROPE if z > ARC_AT else ROPE - ARC + math.sqrt(max(0.0, ARC * ARC - (z - ARC_AT) ** 2))


# --- the shell -------------------------------------------------------------------------------------


def high_window(b: Builder, x0: float, y0: float, x1: float, y1: float, bars: int):
    """An iron-framed window of small panes, set in the wall: light for the hall."""
    z = -0.15
    for x in (x0 + 0.025, x1 - 0.025):
        b.box((x, (y0 + y1) / 2, z), (0.05, y1 - y0, 0.06), IRON)
    for y in (y0 + 0.025, y1 - 0.025):
        b.box(((x0 + x1) / 2, y, z), (x1 - x0, 0.05, 0.06), IRON)
    for k in range(1, bars):
        b.box((x0 + (x1 - x0) * k / bars, (y0 + y1) / 2, z), (0.026, y1 - y0, 0.040), IRON)
    if y1 - y0 > 1.1:
        b.box(((x0 + x1) / 2, y0 + (y1 - y0) * 0.62, z), (x1 - x0, 0.026, 0.040), IRON)
    for off, way in ((0.003, 1), (-0.003, -1)):
        b.poly([(x0, y0, z + off), (x1, y0, z + off), (x1, y1, z + off), (x0, y1, z + off)][::way], car.GLASS)
    b.box(((x0 + x1) / 2, y0 - 0.025, -0.02), (x1 - x0 + 0.12, 0.05, 0.22), "Concrete", bevel=0.008)


def hall(b: Builder, rng: random.Random, top: bool, wings, snow: float):
    """Walls and roof. The front is open as wide as both bays; over the opening the gable is boarded."""
    s, z0, z1 = SIDE, BACK, FRONT
    roof = kit.Roof(ridge=WALL + 0.16 + s * math.tan(math.radians(PITCH)), pitch=PITCH, half_width=s + 0.85, z0=z0 - 0.75, z1=z1 + 1.05)
    eave = lambda x: roof.y(s) - 0.05  # noqa: E731
    gable = lambda x: roof.y(abs(x - s)) - 0.05  # noqa: E731
    deep = z1 - z0
    for way, yaw, at in ((1, 90, z1), (-1, 270, z0)):
        panes = [(m - 0.80, 6.35, m + 0.80, 7.25) for m in (1.7, 5.0, 8.3)] if way in wings else [(m - 0.75, 2.45, m + 0.75, 4.45) for m in (1.7, 5.0, 8.3)]
        with b.push((way * s, 0, at), yaw):
            small.wall(b, deep, eave, panes, 3.0 * way)
            for p in panes:
                high_window(b, *p, 4)
                if snow:
                    sill_pad(b, p[0] - 0.05, p[2] + 0.05, -0.11, 0.085, p[1], snow * 0.24, p[0])
    head = PLATFORM + 2.45
    with b.push((s, 0, z0), 180):
        holes = [(s - ENTRY, -0.40, s + ENTRY, head), (1.35, 2.45, 2.65, 4.45), (2 * s - 2.65, 2.45, 2 * s - 1.35, 4.45)]
        small.wall(b, 2 * s, gable, holes, 7.0)
        for p in holes[1:]:
            high_window(b, *p, 3)
        entry(b, rng, s, head, snow)
    with b.push((-s, 0, z1), 0):
        small.wall(b, 2 * s, lambda x: OPEN_TOP + 0.02, [(s - OPEN, -0.40, s + OPEN, OPEN_TOP)], 11.0)
    for x in (-OPEN + 0.11, OPEN - 0.11):  # timber round the opening
        b.box((x, (PLATFORM + OPEN_TOP) / 2 - 0.06, z1 - THICK / 2), (0.22, OPEN_TOP - PLATFORM - 0.12, THICK + 0.10), OAK, bevel=0.018)
    b.box((0, OPEN_TOP + 0.02, z1 - THICK / 2), (2 * OPEN + 0.50, 0.30, THICK + 0.14), OAK, bevel=0.020)
    for sx in (-1, 1):
        b.beam((sx * (OPEN - 0.20), OPEN_TOP - 1.05, z1 - THICK / 2), (sx * (OPEN - 1.10), OPEN_TOP - 0.10, z1 - THICK / 2), 0.17, 0.16, OAK, up=(0, 0, 1), bevel=0.012)
    boarding(b, rng, roof, z1)
    kit.roof_frame(b, roof, s, z0, z1, rng, bevel=0.010)
    kit.shingles(b, roof, rng, covered=snow > 0, piece=0.62)
    if snow:
        st.snow_blanket(b, roof, snow, 5.0)
        if not top:
            kit.icicles(b, roof, rng, 8, 0.32)
    inner = s - THICK
    for way in (-1, 1):  # boards under the rafters
        n = round(inner / 0.26)
        for k in range(n):
            x0, x1 = inner * k / n + 0.005, inner * (k + 1) / n - 0.005
            big.turn_to(b, b.poly([(way * x0, roof.y(x0) - 0.19, z1 - THICK), (way * x1, roof.y(x1) - 0.19, z1 - THICK), (way * x1, roof.y(x1) - 0.19, z0 + THICK), (way * x0, roof.y(x0) - 0.19, z0 + THICK)], BOARDS[(k * 5 + k // 3) % 2]), (0, -1, 0))
        big.turn_to(b, b.poly([(0, roof.y(0) - 0.17, z0 + THICK), (way * inner, roof.y(inner) - 0.17, z0 + THICK), (way * inner, roof.y(inner) - 0.17, z1 - THICK), (0, roof.y(0) - 0.17, z1 - THICK)], "BlackRubber"), (0, -1, 0))
    for z in (-4.6, -1.4, 1.8):  # trusses: a tie beam, a king post, two struts
        y = WALL - 0.12
        b.box((0, y, z), (2 * inner + 0.10, 0.24, 0.18), OAK, bevel=0.014)
        b.box((0, (y + roof.y(0) - 0.19) / 2, z), (0.18, roof.y(0) - 0.19 - y, 0.16), OAK, bevel=0.010)
        for way in (-1, 1):
            b.beam((way * 0.10, y + 0.16, z), (way * 2.6, roof.y(2.6) - 0.26, z), 0.14, 0.13, OAK, up=(0, 0, 1), bevel=0.010)
            b.beam((way * 0.05, roof.y(0) - 0.30, z), (way * (inner - 0.02), roof.y(inner) - 0.27, z), 0.16, 0.15, OAK, up=(0, 0, 1), bevel=0.010)


def boarding(b: Builder, rng: random.Random, roof, z1: float):
    """Upright boards over the opening, their lower ends cut to points in turn, the clock among them."""
    n = 52
    wide = 2 * SIDE + 0.04
    for k in range(n):
        x0, x1 = -wide / 2 + wide * k / n + 0.005, -wide / 2 + wide * (k + 1) / n - 0.005
        low = OPEN_TOP + 0.10 - 0.030 * rng.random()
        t0, t1 = roof.y(x0) - 0.10, roof.y(x1) - 0.10
        z = z1 + 0.052 + 0.006 * rng.random()
        name = kit.DARK[rng.randrange(3)]
        m = (x0 + x1) / 2
        ring = [(x0, low + 0.05, z), (m, low, z), (x1, low + 0.05, z), (x1, t1, z), (x0, t0, z)]
        b.poly(ring, name)
        for p, q in ((ring[0], ring[1]), (ring[1], ring[2]), (ring[2], ring[3]), (ring[4], ring[0])):
            b.poly([(p[0], p[1], z - 0.032), (q[0], q[1], z - 0.032), q, p], name)
    b.poly([(-SIDE, OPEN_TOP + 0.06, z1 + 0.022), (SIDE, OPEN_TOP + 0.06, z1 + 0.022), (SIDE, roof.y(SIDE) - 0.08, z1 + 0.022), (0, roof.y(0) - 0.08, z1 + 0.022), (-SIDE, roof.y(SIDE) - 0.08, z1 + 0.022)], kit.DARK[2])
    b.poly([(-SIDE + THICK, OPEN_TOP + 0.12, z1 - THICK), (SIDE - THICK, OPEN_TOP + 0.12, z1 - THICK), (SIDE - THICK, roof.y(SIDE - THICK) - 0.12, z1 - THICK), (0, roof.y(0) - 0.12, z1 - THICK), (-SIDE + THICK, roof.y(SIDE - THICK) - 0.12, z1 - THICK)][::-1], BOARDS[0])
    y = OPEN_TOP + 0.92
    b.lathe((0, y, z1 + 0.05), (0, 0, 1), [(0.50, 0.0), (0.50, 0.075), (0.455, 0.090), (0.440, 0.070)], IRON, segments=32)  # open behind: the dial closes it
    slope.disc(b, (0, y, z1 + 0.124), 0.443, "TrimSigns:clock", back=None, dome=0.0)
    for turn, long, tail, wide, off in ((305.0, 0.235, 0.060, 0.040, 0.014), (60.0, 0.360, 0.090, 0.026, 0.022)):  # ten past ten
        a = math.radians(turn)
        c, sn = math.cos(a), math.sin(a)
        ring = [(-wide / 2, -tail), (wide / 2, -tail), (wide * 0.34, long), (-wide * 0.34, long)]
        b.plate([(px * c + py * sn, y - px * sn + py * c, z1 + 0.124 + off) for px, py in ring], (0, 0, 1), 0.005, car.RUBBER)
    b.lathe((0, y, z1 + 0.125), (0, 0, 1), [(0.024, 0.0), (0.024, 0.026), (0.0, 0.028)], car.RUBBER, segments=12)


def entry(b: Builder, rng: random.Random, s: float, head: float, snow: float):
    """The guests' way in or out behind, in that wall's frame: steps, a landing, a frame with both leaves folded back, a small roof, the lift's sign."""
    w = ENTRY
    for x in (s - w + 0.08, s + w - 0.08):
        b.box((x, (PLATFORM + head) / 2, -THICK / 2), (0.16, head - PLATFORM, THICK + 0.05), OAK, bevel=0.010)
    b.box((s, head - 0.08, -THICK / 2), (2 * w + 0.10, 0.18, THICK + 0.08), OAK, bevel=0.010)
    for side in (-1, 1):  # leaves of boards, folded back against the wall
        x0 = s + side * (w + 0.04)
        for k in range(5):
            x = x0 + side * (0.09 + 0.182 * k)
            b.box((x, (PLATFORM + head) / 2 - 0.05, 0.060), (0.176, head - PLATFORM - 0.24, 0.036), f"TrimJoinery:green{rng.randrange(2)}", bevel=0.005)
        for y in (PLATFORM + 0.40, head - 0.55):
            b.box((x0 + side * 0.45, y, 0.088), (0.88, 0.11, 0.024), "TrimJoinery:green0", bevel=0.004)
            b.box((x0 + side * 0.24, y, 0.103), (0.46, 0.045, 0.008), "TrimJoinery:iron", bevel=0.002)
        b.tube((x0 + side * 0.80, PLATFORM + 0.95, 0.10), (x0 + side * 0.80, PLATFORM + 1.20, 0.10), 0.012, "TrimJoinery:iron", sides=6)
    n, tread = 5, 0.32
    deep = 1.35
    lift.cast(b, (s, (PLATFORM - st.DEEP) / 2, deep / 2 - THICK / 2), (2 * w + 0.70, PLATFORM + st.DEEP, deep + THICK), 0.014)
    for k in range(1, n):
        y = PLATFORM * (1 - k / n)
        lift.cast(b, (s, (y - 0.8) / 2, deep + tread * (k - 0.5) - 0.01), (2 * w + 0.70, y + 0.8, tread + 0.02), 0.012)
    foot = deep + tread * (n - 1)
    for side in (-1, 1):
        x = s + side * (w + 0.24)
        lift.railing(b, [(x, PLATFORM, 0.10), (x, PLATFORM, deep - 0.08), (x, 0.18, foot - 0.10)], 0.98, IRON)
    kit.lean_to(b, s - w - 0.75, s + w + 0.75, head + 0.95, 1.75, 0.46, rng, snow=snow * 0.6, braces=3, seed=31.0)
    big.lettering(b, "SEILBAHN", s, head + 1.45, 0.02, 0.52, IRON)
    if snow:
        for side in (-1, 1):
            slope.snow_heap(b, s + side * (w + 1.45), deep + 0.75, 0.85, 1.10, 0.62, 40.0 + side, below=1.0, rings=6, sides=16)


def wing(b: Builder, rng: random.Random, way: int, snow: float, office: bool):
    """A lower house beside the hall with a gable to the side: windows with green shutters, a small one under the gable, a door behind."""
    long, wide = WING, WING_FRONT - WING_BACK
    mid = (WING_FRONT + WING_BACK) / 2
    with b.push((way * SIDE, 0, mid), 90 * way):  # now z runs away from the hall, x along its long wall; +x is the front for way < 0
        half = wide / 2
        roof = kit.Roof(ridge=WING_WALL + 0.16 + half * math.tan(math.radians(21.0)), pitch=21.0, half_width=half + 0.65, z0=0.02, z1=long + 0.65)
        eave = lambda x: roof.y(half) - 0.05  # noqa: E731
        gable = lambda x: roof.y(abs(x - half)) - 0.05  # noqa: E731
        low = (1.15, 2.45)
        front, rear = (1, -1) if way < 0 else (-1, 1)

        def windows(places, tall=low, width=1.05, far=False):  # `far`: nobody stands before it, so half the triangles do
            for x in places:
                kit.casement(b, x - width / 2, tall[0], width, tall[1] - tall[0], "glassLace" if tall is low else "glassDark", rng, shutters=True, reveal=0.13, far=far)
                if snow:
                    sill_pad(b, x - width / 2 - 0.10, x + width / 2 + 0.10, -0.08, 0.085, tall[0] - 0.012, snow * 0.20, x * 1.7 + tall[0])

        def holes(places, tall=low, width=1.05):
            return [(x - width / 2, tall[0], x + width / 2, tall[1]) for x in places]

        with b.push((-half, 0, long), 0):  # the gable
            attic = (3.15, 4.00)
            places, up = (1.75, half, wide - 1.75), (half - 1.15, half + 1.15)
            small.wall(b, wide, gable, [*holes(places), *holes(up, attic, 0.80)], 13.0 + way)
            windows(places, far=not office)
            windows(up, attic, 0.80, True)
        for side in (front, rear):
            with b.push((side * half, 0, long if side > 0 else 0.0), 90 * side):
                door = side == rear and office
                places = (1.35,) if door else (1.25, long - 1.25)
                at = long - 1.95
                small.wall(b, long, eave, holes(places) + ([(at, -0.40, at + 1.0, 2.16)] if door else []), 17.0 + side)
                windows(places, far=side == front)
                if door:
                    kit.plank_door(b, at, 0.16, 1.0, 2.0, rng)
                    lift.cast(b, (at + 0.5, -0.32, 0.40), (1.35, 0.95, 1.10), 0.016)
                    kit.lean_to(b, at - 0.30, at + 1.30, 2.85, 0.95, 0.28, rng, snow=snow * 0.5, seed=23.0)
                    b.picture(at - 1.02 + 0.40, 3.20, 1.04, 0.48, 0.050, 0.046, "TrimRopeway:kasse", OAK, margin=0.025, chamfer=0.006)
                    kit.bench(b, 0.40, 0.0, 0.05, 1.70, rng, below=0.5)
        kit.roof_frame(b, roof, half, 0.0, long, rng, bevel=0.010)
        kit.shingles(b, roof, rng, covered=snow > 0, piece=0.62)
        if snow:
            st.snow_blanket(b, roof, snow, 7.0 + way)
        kit.chimney(b, front * 1.2, long * 0.55, WING_WALL, roof.y(1.2) + 1.05) if not snow or office else None


# --- what the cabins need --------------------------------------------------------------------------


def slab(b: Builder, x0: float, x1: float, z0: float, z1: float, top: float = PLATFORM):
    lift.cast(b, ((x0 + x1) / 2, (top - st.DEEP) / 2, (z0 + z1) / 2), (x1 - x0, top + st.DEEP, z1 - z0), 0.010)


def floors(b: Builder, top: bool):
    """The platform between the bays and round behind them, a walk outside each, the bays themselves; timber where a cabin may touch."""
    s, back, front = SIDE - THICK + 0.01, BACK + THICK - 0.01, FRONT - 0.02
    slab(b, -s, s, back, BUFFER)
    slab(b, -INNER + 0.08, INNER - 0.08, BUFFER, front)
    for sx in (-1, 1):
        slab(b, *sorted((sx * (OUTER + 0.08), sx * s)), BUFFER, front)
        slab(b, *sorted((sx * (INNER - 0.08), sx * (OUTER + 0.08))), BUFFER, front + (0.0 if top else 2.6), 0.10)
        for x, way in ((sx * (INNER - 0.04), sx), (sx * (OUTER + 0.04), -sx)):  # planks along both edges
            for y, tall in ((PLATFORM - 0.10, 0.215), (PLATFORM - 0.36, 0.20)):
                b.box((x, y, (BUFFER + front) / 2), (0.080, tall, front - BUFFER), BOARDS[0 if y > 0.7 else 1], bevel=0.012)
        for k in range(3):  # the bay's rear end: planks and two rubber buffers
            b.box((sx * (INNER + OUTER) / 2, PLATFORM - 0.09 - 0.22 * k, BUFFER + 0.035), (OUTER - INNER, 0.205, 0.070), BOARDS[k % 2], bevel=0.010)
        for x in (-0.55, 0.55):
            b.lathe((sx * HALF + x, PLATFORM - 0.17, BUFFER + 0.068), (0, 0, 1), [(0.0, 0.0), (0.115, 0.0), (0.115, 0.05), (0.095, 0.17), (0.070, 0.20), (0.0, 0.205)], car.RUBBER, segments=16)
        for z0, z1 in ((0.86, front - 0.12), (BUFFER + 0.10, -0.86)):  # rails leave the doors free
            lift.railing(b, [(sx * (INNER - 0.24), PLATFORM, z0), (sx * (INNER - 0.24), PLATFORM, z1)], 1.0, IRON)
            x = sx * (OUTER + 0.22)  # the attendant's side: the same rail, plainer
            b.pipe([(x, PLATFORM, z0), (x, PLATFORM + 1.0, z0), (x, PLATFORM + 1.0, z1), (x, PLATFORM, z1)], 0.0205, IRON, sides=7, bend=0.07, steps=2)
            b.tube((x, PLATFORM + 0.52, z0), (x, PLATFORM + 0.52, z1), 0.0150, IRON, sides=6, caps=False)
        n = 9  # a chain across the doors' place
        x, y = sx * (INNER - 0.24), PLATFORM + 0.92
        b.pipe([(x, y - 0.17 * (1 - (2 * k / n - 1) ** 2), -0.86 + 1.72 * k / n) for k in range(n + 1)], 0.0085, ZINC, sides=5)
    lift.railing(b, [(-INNER + 0.24, PLATFORM, front - 0.12), (0, PLATFORM, front - 0.12), (INNER - 0.24, PLATFORM, front - 0.12)], 1.0, IRON)


def footwall(b: Builder):
    """The top hall stands on rubble stone where the slope falls away before it."""
    for x, wide in ((0.0, 2 * INNER - 0.20), (-(SIDE + OUTER) / 2 - 0.02, SIDE - OUTER + 0.06), ((SIDE + OUTER) / 2 + 0.02, SIDE - OUTER + 0.06)):
        with b.push((x, 0, FRONT - 0.06)):
            kit.plinth(b, wide, 0.30, PLATFORM - 0.055, below=2.0, seed=round(20 + 3 * x), hidden=("back",))


def funnel(b: Builder, snow: float):
    """Before the valley station: walls that sweep outwards and up from the bays, planked where a swinging cabin meets them."""
    from kestrel_snow import smooth01

    z0, long, thick, n = FRONT + 0.01, 2.70, 0.32, 7
    low, high = PLATFORM + 0.22, PLATFORM + 1.45
    for sx in (-1, 1):
        for x0, spread, way in ((INNER - 0.02, -0.50, 1), (OUTER + 0.02, 0.62, -1)):
            line = [(sx * (x0 + spread * (k / n) ** 1.7), low + (high - low) * smooth01(k / n), z0 + long * k / n) for k in range(n + 1)]
            side = sx * way  # +1 where the bay lies towards +x
            for p, q in zip(line, line[1:]):
                for off, facing in ((0.0, side), (-side * thick, -side)):
                    small.lime(b, [(p[0] + off, -0.5, p[2]), (q[0] + off, -0.5, q[2]), (q[0] + off, q[1], q[2]), (p[0] + off, p[1], p[2])], [p[2], q[2], q[2], p[2]], (facing, 0, 0))
            for (x, y, z), out in ((line[-1], 1), (line[0], -1)):
                small.lime(b, [(x, -0.5, z), (x - side * thick, -0.5, z), (x - side * thick, y, z), (x, y, z)], [0, thick, thick, 0], (0, 0, out))
            b.box((sx * (x0 + spread / 2) - side * thick / 2, -st.DEEP / 2 - 0.2, z0 + long / 2), (abs(spread) + thick, st.DEEP - 0.4, long), "Concrete")
            line = [(line[0][0], line[0][1], z0 - 0.03), *line[1:-1], (line[-1][0], line[-1][1], line[-1][2] + 0.05)]

            def strip(points, facing, name):
                """A band between two offsets (towards the bay, up) carried along the wall."""
                (a, u), (c, v_) = points
                b.sheet(lambda s, v: tuple(m + d for m, d in zip(line[round(s * n)], ((side * (a if v < 0.5 else c)), (u if v < 0.5 else v_), 0.0))), n, 1, name, facing=facing)

            for a, c, name in ((-thick - 0.05, -thick / 2 - 0.004, BOARDS[0]), (-thick / 2 + 0.004, 0.075, BOARDS[1])):  # two boards on top
                strip(((a, 0.058), (c, 0.058)), (0, 1, 0), name)
                strip(((a, 0.0), (a, 0.058)), (-side, 0, 0), name)
                strip(((c, 0.0), (c, 0.058)), (side, 0, 0), name)
                strip(((a, 0.0), (c, 0.0)), (0, -1, 0), name)
                for x, y, z, out in ((*line[-1], 1), (*line[0], -1)):
                    big.turn_to(b, b.poly([(x + side * a, y, z), (x + side * c, y, z), (x + side * c, y + 0.058, z), (x + side * a, y + 0.058, z)], name), (0, 0, out))
            for k in range(3):  # three along the face, following its sweep
                y1, y0 = -0.10 - 0.25 * k, -0.31 - 0.25 * k
                name = BOARDS[(k + 1) % 2]
                strip(((0.052, y0), (0.052, y1)), (side, 0, 0), name)
                strip(((0.0, y1), (0.052, y1)), (0, 1, 0), name)
                strip(((0.0, y0), (0.052, y0)), (0, -1, 0), name)
                for x, y, z, out in ((*line[-1], 1), (*line[0], -1)):
                    big.turn_to(b, b.poly([(x, y + y0, z), (x + side * 0.052, y + y0, z), (x + side * 0.052, y + y1, z), (x, y + y1, z)], name), (0, 0, out))
            if snow:
                cushion(b, [(x - side * (thick / 2 - 0.012), y + 0.058, z) for x, y, z in line], 0.165, snow * 0.36, 3.0 * x0 + sx)


def cushion(b: Builder, line, half: float, depth: float, seed: float):
    """Snow along the top of a wall."""
    from kestrel_snow import wild

    n = len(line) - 1

    def point(u: float, v: float):
        x, y, z = line[round(v * n)]
        end = min(1.0, min(v, 1 - v) * 9)
        return x - math.cos(math.pi * u) * half * (0.55 + 0.45 * end), y - 0.012 + depth * math.sin(math.pi * u) ** 0.6 * end * (0.8 + 0.5 * wild(v * 5, u, seed)), z

    b.sheet(point, 6, n, "SnowSettled", facing=(0, 1, 0))


def sill_pad(b: Builder, x0: float, x1: float, z0: float, z1: float, y: float, depth: float, seed: float):
    """Snow on a window sill: a cushion round on all sides, no finer than one sees at a wall."""
    from kestrel_snow import wild

    def point(u: float, v: float):
        side, end = math.sin(math.pi * v) ** 0.55, min(1.0, 5.0 * min(u, 1.0 - u)) ** 0.5
        return x0 + (x1 - x0) * u, y - 0.004 + depth * side * end * (0.75 + 0.5 * wild(u * (x1 - x0) * 3, v, seed)), z0 + (z1 - z0) * (1.0 - math.cos(math.pi * v)) / 2

    b.sheet(point, 7, 4, "SnowSettled", facing=(0, 1, 0))


def track(b: Builder, sx: int, top: bool):
    """A track rope's end: over a curved shoe down through the floor, to the weights in the valley and to its anchor at the top."""
    x = sx * HALF
    steps = 12
    points = [(x, ROPE - tw.ROPE_R - ARC + ARC * math.sin(a), ARC_AT - ARC * math.cos(a)) for a in (math.pi / 2 * k / steps for k in range(steps + 1))]
    points += [(x, ROPE - tw.ROPE_R, ARC_AT + 0.45)]
    tw.run(b, points, [(-0.034, -0.050), (0.034, -0.050), (0.034, 0.010), (0.020, 0.010), (0.012, -0.006), (-0.012, -0.006), (-0.020, 0.010), (-0.034, 0.010)], STEEL)
    tw.run(b, points, [(-0.009, -0.340), (0.009, -0.340), (0.009, -0.050), (-0.009, -0.050)], IRON)
    tw.run(b, points, [(-0.075, -0.358), (0.075, -0.358), (0.075, -0.340), (-0.075, -0.340)], IRON)
    for k in range(7):
        a = math.pi / 2 * (k + 0.5) / 7
        for s in (-1, 1):
            c, n = math.cos(a), math.sin(a)
            with b.push_axes((x + s * 0.040, ROPE - ARC + (ARC - 0.215) * n, ARC_AT - (ARC - 0.215) * c), (1, 0, 0), (0, n, -c)):
                b.box((0, 0, 0), (0.060, 0.285, 0.010), IRON)
    rope = [(x, ROPE, FRONT + 0.0), (x, ROPE, ARC_AT + 0.2)] + [(x, ROPE - ARC + ARC * math.sin(a), ARC_AT - ARC * math.cos(a)) for a in (math.pi / 2 * (1 - k / 10) for k in range(11))] + [(x, PLATFORM - 0.10, ARC_AT - ARC)]
    b.pipe(rope, tw.ROPE_R, STEEL, sides=8)
    for z, foot_z in ((ARC_AT + 0.20, ARC_AT + 0.35), (ARC_AT - 1.30, ARC_AT - 1.30)):  # its trestle
        y = ROPE - 0.40 if z > ARC_AT else ROPE - ARC + math.sqrt((ARC - 0.36) ** 2 - 1.30**2)
        for s in (-1, 1):
            b.section((x + s * 0.42, PLATFORM, foot_z), (x + s * 0.10, y - 0.05, z), lift.channel(0.14, 0.06, 0.009, flip=s > 0), IRON, up=(0, 0, 1))
            b.box((x + s * 0.42, PLATFORM + 0.010, foot_z), (0.26, 0.020, 0.26), IRON, bevel=0.003)
            st.anchor_bolts(b, x + s * 0.42, PLATFORM + 0.02, foot_z, 0.18, 0.18, 0.012)
        for share in (0.35, 0.70):
            h = PLATFORM + (y - PLATFORM) * share
            w = 0.42 - 0.32 * share
            zz = foot_z + (z - foot_z) * share
            b.section((x - w, h, zz), (x + w, h, zz), lift.angle(0.065, 0.008), IRON, up=(0, 0, 1))
        b.box((x, y - 0.02, z), (0.32, 0.060, 0.18), IRON, bevel=0.005)
    b.section((x, ROPE - 0.95, ARC_AT - 1.20), (x, PLATFORM + 1.9, ARC_AT + 0.32), lift.angle(0.07, 0.008), IRON)
    z = ARC_AT - ARC
    curb(b, x + sx * (0.0 if top else 0.05), z, 0.56, 0.52)
    if top:  # the anchor's clamps on the rope
        for y in (0.24, 0.40, 0.56):
            b.box((x, PLATFORM + y, z), (0.13, 0.095, 0.10), GREY, bevel=0.010)
            for s in (-1, 1):
                b.tube((x + s * 0.044, PLATFORM + y, z - 0.065), (x + s * 0.044, PLATFORM + y, z + 0.068), 0.010, ZINC, sides=6)
        b.box((x, PLATFORM + 0.150, z), (0.42, 0.040, 0.42), IRON, bevel=0.005)


def curb(b: Builder, x: float, z: float, wide: float, deep: float):
    """The rim of a shaft in the floor, dark inside."""
    for dx, dz, w, d in ((0, deep / 2, wide + 0.10, 0.10), (0, -deep / 2, wide + 0.10, 0.10), (wide / 2, 0, 0.10, deep - 0.10), (-wide / 2, 0, 0.10, deep - 0.10)):
        b.box((x + dx, PLATFORM + 0.055, z + dz), (w, 0.130, d), IRON, bevel=0.006)
    b.box((x, PLATFORM + 0.004, z), (wide - 0.10, 0.012, deep - 0.10), car.RUBBER)


def haul_down(b: Builder, sx: int):
    """In the valley the haul rope goes over a wheel and down to its own weight."""
    x, r, y = sx * HAUL, 0.50, ROPE + tw.HAUL_Y
    cy, cz = y - r, -3.05
    b.lathe((x, cy, cz), (1, 0, 0), [(r + 0.022, -0.040), (r + 0.022, -0.030), (r, -0.012), (r, 0.012), (r + 0.022, 0.030), (r + 0.022, 0.040), (r - 0.045, 0.036), (r - 0.045, -0.036), (r + 0.022, -0.040)], [GREY, lift.RUBBER, lift.RUBBER, lift.RUBBER, GREY, GREY, GREY, GREY], segments=36)
    for k in range(6):
        a = math.tau * k / 6
        b.beam((x, cy + 0.05 * math.sin(a), cz + 0.05 * math.cos(a)), (x, cy + (r - 0.04) * math.sin(a), cz + (r - 0.04) * math.cos(a)), 0.060, 0.030, GREY, up=(1, 0, 0))
    b.tube((x - 0.075, cy, cz), (x + 0.30, cy, cz), 0.045, GREY, sides=12)
    b.pipe([(x, y, FRONT), (x, y, cz), *[(x, cy + r * math.cos(math.pi / 2 * k / 8), cz - r * math.sin(math.pi / 2 * k / 8)) for k in range(1, 9)], (x, PLATFORM - 0.1, cz - r)], 0.0125, STEEL, sides=6)
    xx = x + sx * 0.26
    b.section((xx, PLATFORM, cz), (xx, cy + 0.12, cz), lift.i_beam(0.16, 0.14, 0.008, 0.011), IRON, up=(0, 0, 1))
    b.box((xx, PLATFORM + 0.010, cz), (0.34, 0.020, 0.34), IRON, bevel=0.003)
    st.anchor_bolts(b, xx, PLATFORM + 0.02, cz, 0.26, 0.26, 0.012)
    b.box((xx, cy, cz), (0.18, 0.20, 0.24), GREY, bevel=0.012)
    b.section((xx, PLATFORM, cz + 0.85), (xx, cy - 0.5, cz + 0.05), lift.i_beam(0.12, 0.11, 0.007, 0.009), IRON, up=(0, 0, 1))
    curb(b, x, cz - r, 0.36, 0.40)


def tangent():
    """Where the haul rope leaves a guide sheave and meets the big wheel, on the +x side: ((x, z), (x, z), the angle turned)."""
    r1, r2 = 0.45, WHEEL
    c1, c2 = (HAUL - r1, -2.75), (0.0, WHEEL_AT)
    dx, dz = c2[0] - c1[0], c2[1] - c1[1]
    far = math.hypot(dx, dz)
    base = math.atan2(dz, dx)
    a = base + math.acos((r1 - r2) / far)
    n = (math.cos(a), math.sin(a))
    if n[0] < 0:
        a = base - math.acos((r1 - r2) / far)
        n = (math.cos(a), math.sin(a))
    return c1, (c1[0] + r1 * n[0], c1[1] + r1 * n[1]), (c2[0] + r2 * n[0], c2[1] + r2 * n[1]), math.atan2(-n[1], n[0])


def wheel(b: Builder):
    """The wheel that pulls both cabins, turning about the upright axis through its origin."""
    st.spoked_wheel(b, 0.0, WHEEL, material=GREY)
    b.tube((0, 0.10, 0), (0, 0.42, 0), 0.060, STEEL, sides=16)


def haul_round(b: Builder):
    """At the top the haul rope goes round the driven wheel, which hangs with gearbox and motor from girders under the roof."""
    y = ROPE + tw.HAUL_Y
    c1, p, q, turned = tangent()
    r1 = HAUL - c1[0]
    beam = y + 1.02
    for z in (WHEEL_AT - 0.62, WHEEL_AT + 0.62):
        b.section((-SIDE + THICK - 0.05, beam + 0.12, z), (SIDE - THICK + 0.05, beam + 0.12, z), lift.i_beam(0.24, 0.16, 0.012, 0.016), IRON)
    for x in (-0.60, 0.60):
        b.section((x, beam + 0.10, WHEEL_AT - 0.56), (x, beam + 0.10, WHEEL_AT + 0.56), lift.i_beam(0.18, 0.12, 0.010, 0.013), IRON)
    with b.push((0, 0, WHEEL_AT)):
        st.hung_bearing(b, beam + 0.02, y + 0.10, material=IRON)
        st.gearbox(b, (0, beam + 0.50, 0), (0.62, 0.52, 0.70))
        st.motor(b, (0.36, beam + 0.50, 0), length=0.80, radius=0.24, axis=(1, 0, 0), box_side=(0, 0, 1))
        b.box((0.85, beam + 0.235, 0), (0.90, 0.030, 0.70), IRON, bevel=0.004)
    for sx in (-1, 1):
        b.lathe((sx * c1[0], y, c1[1]), (0, 1, 0), [(r1 + 0.022, -0.040), (r1 + 0.022, -0.030), (r1, -0.012), (r1, 0.012), (r1 + 0.022, 0.030), (r1 + 0.022, 0.040), (r1 - 0.05, 0.036), (r1 - 0.05, 0.006), (0.030, 0.006), (0.030, -0.006), (r1 - 0.05, -0.006), (r1 - 0.05, -0.036), (r1 + 0.022, -0.040)],
                [GREY, lift.RUBBER, lift.RUBBER, lift.RUBBER, GREY, GREY, GREY, GREY, GREY, GREY, GREY, GREY], segments=36)
        x = sx * (c1[0] - 0.06)
        b.tube((sx * c1[0], y - 0.22, c1[1]), (sx * c1[0], y + 0.05, c1[1]), 0.042, STEEL, sides=12)
        b.box((x, y - 0.25, c1[1]), (0.30, 0.10, 0.24), GREY, bevel=0.012)
        b.section((x, PLATFORM, c1[1]), (x, y - 0.29, c1[1]), lift.i_beam(0.18, 0.16, 0.009, 0.012), IRON, up=(0, 0, 1))
        b.box((x, PLATFORM + 0.010, c1[1]), (0.38, 0.020, 0.38), IRON, bevel=0.003)
        st.anchor_bolts(b, x, PLATFORM + 0.02, c1[1], 0.28, 0.28, 0.013)
        b.section((sx * 1.75, PLATFORM, c1[1] - 1.05), (x - sx * 0.05, y - 1.2, c1[1] - 0.03), lift.i_beam(0.13, 0.12, 0.007, 0.010), IRON, up=(0, 0, 1))
        line = [(sx * HAUL, y, FRONT), (sx * HAUL, y, c1[1])] + [(sx * (c1[0] + r1 * math.cos(turned * k / 6)), y, c1[1] - r1 * math.sin(turned * k / 6)) for k in range(1, 6)] + [(sx * p[0], y, p[1]), (sx * q[0], y, q[1])]
        b.pipe(line, 0.0125, STEEL, sides=6)


def fittings(b: Builder, rng: random.Random, top: bool, snow: float):
    """The attendant's desk and signals, benches along the rear wall, lamps."""
    x, z = 0.0, 2.35
    for dx in (-0.52, 0.52):  # posts, a skirting, boards between them, open towards the attendant with one shelf
        for dz in (-0.20, 0.20):
            b.box((x + dx, PLATFORM + 0.52, z + dz), (0.075, 1.04, 0.075), OAK, bevel=0.008)
        for k in range(4):
            b.box((x + dx, PLATFORM + 0.20 + 0.235 * k, z), (0.030, 0.225, 0.33), BOARDS[k % 2], bevel=0.006)
    for k in range(4):
        b.box((x, PLATFORM + 0.20 + 0.235 * k, z + 0.20), (0.97, 0.225, 0.030), BOARDS[(k + 1) % 2], bevel=0.006)
    b.box((x, PLATFORM + 0.48, z), (0.97, 0.030, 0.36), BOARDS[0], bevel=0.005)
    b.box((x, PLATFORM + 1.06, z - 0.02), (1.22, 0.045, 0.60), BOARDS[0], bevel=0.012)
    b.box((x - 0.22, PLATFORM + 1.20, z + 0.10), (0.46, 0.24, 0.20), IRON, bevel=0.030)
    b.lathe((x - 0.08, PLATFORM + 1.235, z), (0, 0, -1), [(0.052, 0.0), (0.052, 0.012), (0.044, 0.014), (0.042, 0.008), (0.0, 0.008)], [ZINC, ZINC, ZINC, "TrimLift:white"], segments=16)  # the speed
    for k, colour in enumerate(("TrimLift:red", "TrimLift:cream", "TrimLift:cream")):
        b.lathe((x - 0.36 + 0.14 * k, PLATFORM + 1.21, z - 0.002), (0, 0, -1), [(0.0, 0.0), (0.030, 0.0), (0.030, 0.014), (0.020, 0.024), (0.0, 0.026)], colour, segments=12)
    b.box((x + 0.28, PLATFORM + 1.15, z + 0.04), (0.20, 0.13, 0.24), car.RUBBER, bevel=0.025)  # the telephone and its receiver
    b.pipe([(x + 0.28, PLATFORM + 1.24, z - 0.10), (x + 0.28, PLATFORM + 1.27, z - 0.04), (x + 0.28, PLATFORM + 1.27, z + 0.12), (x + 0.28, PLATFORM + 1.24, z + 0.18)], 0.018, car.RUBBER, sides=8, bend=0.03, steps=2)
    lift.signal_post(b, -1.35, PLATFORM, 2.55)

    for zz in (-2.6, 1.0):
        for xx in (-0.95, 0.95):
            y = WALL - 0.24
            b.tube((xx, y, zz), (xx, y - 1.9, zz), 0.009, ZINC, sides=6)
            b.lathe((xx, y - 1.9, zz), (0, -1, 0), [(0.0, -0.03), (0.050, 0.0), (0.060, 0.09), (0.21, 0.20), (0.21, 0.215), (0.0, 0.19)], [ZINC, ZINC, IRON, IRON, "TrimLift:white"], segments=18)


def station(b: Builder, top: bool, snow: float = 0.0):
    """A whole station without the haul rope's wheel at the top, which is a part of its own (`wheel`). The valley has a wing on both sides, the top on one."""
    rng = random.Random(1951 if top else 1950)
    wings = (-1,) if top else (-1, 1)
    hall(b, rng, top, wings, snow)
    for way in wings:
        wing(b, rng, way, snow, office=way == (-1 if top else 1))
    floors(b, top)
    for sx in (-1, 1):
        track(b, sx, top)
        if not top:
            haul_down(b, sx)
    if top:
        haul_round(b)
        footwall(b)
    else:
        funnel(b, snow)
    fittings(b, rng, top, snow)
