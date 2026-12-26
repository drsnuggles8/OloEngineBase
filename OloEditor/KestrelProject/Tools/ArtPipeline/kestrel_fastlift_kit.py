"""The fast chairlift for four of about 1981 (#2353): chair with bar and hood, tower, and the coupling station with its rail, tyres and chain.

All measures are fast_quad_numbers.py's; how the real thing works and where that is shown: OloEditor/KestrelProject/docs/content/reference/fast-chairlift-1981.md. The design is our
own: seats, hood, colours and lettering follow no maker (D-009). Frames: Assets/Models/Lifts/README.md. A station is built with its line towards +Z.
"""

from __future__ import annotations

import contextlib
import math
import random

import bmesh

import fast_quad_numbers as q
import kestrel_alpine_kit as kit
import kestrel_lift_kit as lift
import kestrel_machine_kit as machine  # glass one sees through
import kestrel_modern_sheets  # noqa: F401  (adds TrimModern)
import kestrel_slope_kit as slope
import kestrel_station_kit as st
from kestrel_art import SHEET_METRES, Builder, to_blender
from kestrel_snow import smooth01, wild

machine.ALPHA["HoodGlass"] = 0.36

RIB_WHITE, RIB_ORANGE, RIB_BROWN, PANEL, ORANGE, BROWN, VINYL, GALV, CAST, TYRE = (
    f"TrimModern:{n}" for n in ("ribWhite", "ribOrange", "ribBrown", "panel", "plasticOrange", "plasticBrown", "vinyl", "galvanised", "cast", "tyre"))
HOOD = "HoodGlass"
ROPE = q.ROPE
TYRE_SIDES = 18


@contextlib.contextmanager
def measured(numbers, **materials):
    """Builds with the measures of another lift of this kind (a module like fast_quad_numbers) and, by the names above, with other materials."""
    new = {"q": numbers, "ROPE": numbers.ROPE, **materials}
    old = {name: globals()[name] for name in new}
    globals().update(new)
    try:
        yield
    finally:
        globals().update(old)


def turned(point, pivot, degrees: float):
    """A point (y, z) of a chair turned about `pivot` (y, z); a positive angle takes what is in front of the guests up and over to the back."""
    a = math.radians(degrees)
    dy, dz = point[0] - pivot[0], point[1] - pivot[1]
    return pivot[0] + dy * math.cos(a) - dz * math.sin(a), pivot[1] + dz * math.cos(a) + dy * math.sin(a)


# --- the chair -------------------------------------------------------------------------------------


def grip(b: Builder):
    """The grip that lets go: jaws on the rope, two rollers for the station's rail, a flat plate on top for the tyres, a lever with its own roller."""
    b.box((-0.080, -0.018, 0), (0.080, 0.066, 0.26), CAST, bevel=0.014)
    b.box((-0.110, 0.035, 0), (0.090, 0.070, 0.26), CAST, bevel=0.014)
    b.box((-0.008, -0.012, 0), (0.060, 0.074, 0.20), CAST, bevel=0.014)
    for sz in (-1, 1):  # tongues, so that the wheels of a tower run up on the grip without a knock
        b.beam((0, 0.0, sz * 0.09), (0, 0.004, sz * 0.20), 0.056, 0.044, CAST, bevel=0.011)
    b.box((-q.PLATE_OUT, q.PLATE - 0.007, 0), (0.115, 0.014, 0.50), GALV, bevel=0.003)
    for sz in (-1, 1):
        b.beam((-q.PLATE_OUT, q.PLATE - 0.007, sz * 0.245), (-q.PLATE_OUT, q.PLATE - 0.035, sz * 0.330), 0.014, 0.115, GALV, up=(0, 1, 0))
        b.box((-q.PLATE_OUT, 0.076, sz * 0.085), (0.026, 0.040, 0.034), CAST)
    y = q.RAIL_TOP + 0.055
    for z in (-0.155, 0.155):
        b.tube((-0.100, y, z), (-q.RAIL_OUT - 0.030, y, z), 0.013, GALV, sides=8)
        b.lathe((-q.RAIL_OUT, y, z), (1, 0, 0), [(0.0, -0.020), (0.042, -0.020), (0.055, -0.016), (0.055, 0.016), (0.042, 0.020), (0.0, 0.020)], [CAST, TYRE, TYRE, TYRE, CAST], segments=16)
        b.beam((-0.110, 0.020, z * 0.75), (-0.110, y, z), 0.050, 0.022, CAST, up=(0, 1, 0), bevel=0.004)
    b.beam((-0.110, 0.045, 0.0), (-0.300, 0.042, 0.0), 0.034, 0.022, GALV, up=(0, 1, 0), bevel=0.004)
    b.lathe((-0.305, 0.044, 0.0), (0, 0, 1), [(0.0, -0.018), (0.034, -0.018), (0.040, -0.012), (0.040, 0.012), (0.034, 0.018), (0.0, 0.018)], TYRE, segments=12)
    b.tube((-0.105, -0.050, -0.105), (-0.105, -0.050, 0.105), 0.026, GALV, sides=10)  # the spring in its sleeve


def seat(b: Builder, x: float):
    """One moulded shell: a dished seat that turns up into the back, its rim rolled over."""
    s = q.SEAT
    run = [(-0.145, s - 0.050), (-0.135, s - 0.012), (-0.090, s + 0.006), (0.040, s - 0.004), (0.200, s - 0.020), (0.310, s - 0.004), (0.365, s + 0.070), (0.392, s + 0.210), (0.415, s + 0.380), (0.440, s + 0.440), (0.462, s + 0.430)]
    half, thick, across = 0.236, 0.011, (-1.0, -0.88, -0.45, 0.0, 0.45, 0.88, 1.0)
    rings = []
    for k, (z, y) in enumerate(run):
        (z0, y0), (z1, y1) = run[max(0, k - 1)], run[min(len(run) - 1, k + 1)]
        d = math.hypot(z1 - z0, y1 - y0)
        nz, ny = -(y1 - y0) / d, (z1 - z0) / d  # towards the guest
        up = [(x + half * u, y + ny * 0.026 * abs(u) ** 3, z + nz * 0.026 * abs(u) ** 3) for u in across]
        down = [(px, py - ny * thick, pz - nz * thick) for px, py, pz in reversed(up)]
        rings.append(up + down)
    lift._loft(b, rings, ORANGE)
    n = len(across)
    for f in list(b.bm.faces)[-2:]:  # its two ends are bent strips: one flat face each would lie wrong
        ring = list(f.verts)
        b.bm.faces.remove(f)
        made = [b.bm.faces.new([ring[k], ring[k + 1], ring[2 * n - 2 - k], ring[2 * n - 1 - k]]) for k in range(n - 1)]
        b._paint(made, ORANGE)


def frame(b: Builder, hooded: bool = False):
    """One bent tube down one side, under the seats and up the other, two stays behind the guests, and the joint that lets the chair hang plumb.
    `hooded`: nothing may cross the way of the shell, which turns between the side tubes and under the upper one. So there are no stays, and what carries backrest and
    bar comes from below and stays inside the shell."""
    f, s, top = q.FRAME, q.SEAT, q.TOP
    side = lambda x: [(x, s - 0.062, -0.10), (x, s - 0.062, 0.440), (x, -1.72, 0.440), (x, top, 0.050)]  # noqa: E731
    b.pipe([*side(-f), *reversed(side(f))], 0.0220, GALV, sides=10, bend=0.16, steps=3)
    for x in (-0.50, 0.50):
        if hooded:
            b.tube((x, s - 0.062, 0.452), (x, s + 0.345, 0.452), 0.0150, GALV, sides=8)
        else:
            b.pipe([(x, top, 0.050), (x, -1.72, 0.452), (x, s - 0.062, 0.452)], 0.0150, GALV, sides=8, bend=0.16, steps=3)
        b.tube((x, s - 0.062, 0.452), (x, s - 0.062, -0.095), 0.0150, GALV, sides=8)
    for y, z in ((s - 0.040, -0.075), (s - 0.052, 0.300), (s + 0.330, 0.438)):
        half = INSIDE if hooded and y > s else f
        b.tube((-half, y, z), (half, y, z), 0.0165, GALV, sides=8, caps=hooded)
    if hooded:
        py, pz = q.HOOD_PIVOT
        for sx in (-1, 1):
            x = sx * INSIDE  # an upright beside the backrest carries the bar's joint
            b.pipe([(x, s - 0.052, 0.300), (x, s - 0.052, 0.445), (x, q.BAR_PIVOT[0] - 0.03, 0.445)], 0.0165, GALV, sides=8, bend=0.06, steps=3)
            b.beam((sx * f, py, 0.44), (sx * f, py, pz - 0.035), 0.085, 0.024, CAST, up=(0, 1, 0), bevel=0.005)  # the hinge's lug on the frame
    for x in (-f, f):  # what one holds on to
        b.pipe([(x, s + 0.34, 0.440), (x, s + 0.26, 0.05), (x, s - 0.05, -0.06)], 0.0140, GALV, sides=8, bend=0.10, steps=2)
        b.tube((x, s + 0.318, 0.33), (x, s + 0.272, 0.11), 0.0210, VINYL, sides=8)
    # Hanger: out from the grip past the wheels of the towers, then back under the rope.
    b.pipe([(-0.085, -0.118, 0), (-0.560, -0.118, 0), (-0.585, -0.62, 0.010), (0.0, -0.93, 0.045), (0.0, top + 0.02, 0.050)], 0.0330, GALV, sides=12, bend=0.20, steps=4)
    b.box((-0.095, -0.090, 0), (0.090, 0.100, 0.110), CAST, bevel=0.012)
    b.box((0, top + 0.005, 0.050), (0.300, 0.110, 0.130), CAST, bevel=0.014)
    for x in (-0.105, 0.105):
        b.tube((x, top + 0.005, -0.022), (x, top + 0.005, 0.122), 0.020, GALV, sides=6)
    # The number: under the frame, or standing on it where a hood turns below.
    y = top + 0.150 if hooded else top - 0.165
    x = 0.42 if hooded else 0.0
    for yaw in (0, 180):
        with b.push((x, y, 0.050), yaw):
            b.picture(-0.085, -0.085, 0.170, 0.170, 0.012, 0.010, "TrimModern:chairNumber", GALV, margin=0.005, chamfer=0.002)
    b.box((x, top + 0.042 if hooded else top - 0.058, 0.050), (0.05, 0.040 if hooded else 0.032, 0.012), GALV)


INSIDE = 0.955  # what stands inside a hood stays this near to the middle


def bar(b: Builder, up: float = 0.0, hooded: bool = False):
    """The safety bar and its two footrests, turned `up` degrees about its joints: at the frame, or under a hood at the uprights inside it."""
    f, s = INSIDE - 0.034 if hooded else q.FRAME - 0.034, q.SEAT
    at = lambda y, z: turned((y, z), q.BAR_PIVOT, up)  # noqa: E731
    p = lambda x, y, z: (x, *at(y, z))  # noqa: E731
    b.pipe([p(-f, *q.BAR_PIVOT), p(-f + 0.02, s + 0.400, -0.260), p(f - 0.02, s + 0.400, -0.260), p(f, *q.BAR_PIVOT)], 0.0170, GALV, sides=8, bend=0.12, steps=3)
    b.tube(p(-f + 0.20, s + 0.400, -0.260), p(f - 0.20, s + 0.400, -0.260), 0.0270, VINYL, sides=10)
    for x in (-0.50, 0.50):
        b.tube(p(x, s + 0.400, -0.260), p(x, s - 0.440, -0.400), 0.0145, GALV, sides=8)
        b.tube(p(x - 0.42, s - 0.440, -0.400), p(x + 0.42, s - 0.440, -0.400), 0.0190, VINYL, sides=8)
    side = INSIDE if hooded else q.FRAME
    for x in (-side, side):
        b.tube((x * 0.962, *q.BAR_PIVOT), (x * (1.012 if hooded else 1.030), *q.BAR_PIVOT), 0.030, CAST, sides=12)
        b.beam((x, q.BAR_PIVOT[0], q.BAR_PIVOT[1]), (x, q.BAR_PIVOT[0] - 0.01, 0.44), 0.050, 0.030, CAST, up=(1, 0, 0), bevel=0.004)


def hood_path(angle: float, inner: float = 0.0):
    """The shell cut at one angle about the hinges, from one hinge to the other: (x, distance from the hinge line). Up the closed side, round the corner,
    across with a slight bulge, and down again: the same curve on both sides."""
    r = q.hood_reach(angle)
    w, c = q.HOOD_HALF, 0.215 - 0.075 * smooth01((angle - 90.0) / 30.0)  # tighter corners at the back: there the open shell passes the backrest
    base = r - c
    side = [(w, 0.060), (w + 0.002, 0.060 + (base - 0.060) * 0.40), (w - 0.004, 0.060 + (base - 0.060) * 0.75), (w - 0.016, base)]
    corner = [(w - 0.018 - c * (1 - math.cos(a)), base + (c - 0.012) * math.sin(a)) for a in (math.radians(d) for d in (22, 45, 68, 90))]
    flat = [(x, r - 0.012 * (x / 0.75) ** 2) for x in (0.42, 0.0)]
    half = side + corner + flat
    if inner:
        half = [(x - inner if k < 5 else x, d - (inner if k > 5 else inner * 0.5 if k > 3 else 0.0)) for k, (x, d) in enumerate(half)]
    return half + [(-x, d) for x, d in reversed(half[:-1])]


def hood(b: Builder, back: float = 0.0):
    """The weather hood, turned `back` degrees from shut: after the Austrian patent AT 396 095 and photographs of such lifts, in a form of our own. One shell of acrylic glass,
    a rubber profile round its whole rim, a flat steel arm along the rim on each side from the hinge, and the rod that a rail in the station pushes."""
    py, pz = q.HOOD_PIVOT
    steps = 26

    def place(x: float, d: float, angle: float):
        a = math.radians(angle + back)
        return x, py + d * math.sin(a), pz - d * math.cos(a)

    turn = [q.HOOD_FROM + (q.HOOD_TO - q.HOOD_FROM) * k / steps for k in range(steps + 1)]
    for inner, sign in ((0.0, 1), (0.006, -1)):
        grid = [[b.bm.verts.new(to_blender(b.world(place(x, d, a)))) for x, d in hood_path(a, inner)] for a in turn]
        faces = [b.bm.faces.new([one[k], one[k + 1], two[k + 1], two[k]]) for one, two in zip(grid, grid[1:]) for k in range(len(one) - 1)]
        b._paint(faces, HOOD, True)
        away(b, faces, (0.0, py, pz), sign)
    for a in (q.HOOD_FROM, q.HOOD_TO):  # the rim: a round rubber profile over the edge, from hinge to hinge
        b.pipe([place(x, d, a) for x, d in hood_path(a, 0.003)], 0.0170, VINYL, sides=8)
    for sx in (-1, 1):
        x = sx * (q.HOOD_HALF - 0.016)
        for a, far in ((q.HOOD_FROM + 2.2, 0.62), (q.HOOD_TO - 3.0, 0.50)):  # the arms carry the shell: they are bolted to it all along
            b.beam(place(x, 0.02, a), place(x - sx * 0.006, far, a), 0.008, 0.052, GALV, up=(1, 0, 0))
            for d in (0.16, 0.34, far - 0.05):
                at = place(sx * (q.HOOD_HALF + 0.001), d, a)
                b.tube(at, (at[0] + sx * 0.007, at[1], at[2]), 0.011, GALV, sides=6)
        b.lathe((sx * (q.HOOD_HALF - 0.028), py, pz), (sx, 0, 0), [(0.0, 0.0), (0.072, 0.0), (0.072, 0.014), (0.0, 0.014)], CAST, segments=20)
        b.lathe((sx * (q.HOOD_HALF + 0.003), py, pz), (sx, 0, 0), [(0.0, 0.0), (0.066, 0.0), (0.060, 0.010), (0.026, 0.012), (0.026, 0.080), (0.036, 0.082), (0.036, 0.094), (0.0, 0.096)], CAST, segments=20)
    # The rod on the outer side: a crank on the hinge pin, the rod through an eye on the frame's shoulder, a roller on top.
    x = -(q.FRAME + 0.052)
    a = math.radians(125.0 + back)  # it points to the back and goes from up to down
    pin = (x, py + 0.115 * math.sin(a), pz - 0.115 * math.cos(a))
    b.beam((x, py, pz), pin, 0.036, 0.010, GALV, up=(1, 0, 0))
    head = (x, pin[1] + 1.36, 0.130)
    b.tube(pin, head, 0.0085, GALV, sides=8)
    b.tube((pin[0] - 0.014, pin[1], pin[2]), (pin[0] + 0.014, pin[1], pin[2]), 0.014, CAST, sides=8)
    b.lathe(head, (0, 1, 0), [(0.0, -0.030), (0.022, -0.024), (0.032, 0.0), (0.022, 0.024), (0.0, 0.030)], PANEL, segments=12)
    b.beam((-(q.FRAME - 0.010), -1.440, 0.262), (x, -1.440, 0.155), 0.022, 0.022, CAST, bevel=0.003)


def away(b: Builder, faces, middle, sign: int):
    """Turns faces away from a point (sign 1) or towards it (-1)."""
    centre = to_blender(b.world(middle))
    for f in faces:
        f.normal_update()
        if f.normal.dot(f.calc_center_median() - centre) * sign < 0:
            f.normal_flip()


BAR_UP, HOOD_BACK = 99.0, q.HOOD_TURN


def chair(b: Builder, bar_up: bool = False, hooded: bool = False, open_hood: bool = False, snow: float = 0.0, half_open: float | None = None):
    grip(b)
    frame(b, hooded)
    for x in q.PLACES:
        seat(b, x)
    bar(b, BAR_UP if bar_up else 0.0, hooded)
    if hooded:
        hood(b, half_open if half_open is not None else HOOD_BACK if open_hood else 0.0)
    if snow:
        for k, x in enumerate(q.PLACES):
            slope.snow_pad(b, x - 0.205, x + 0.205, -0.10, 0.31, q.SEAT - 0.004, snow * (0.8 + 0.3 * (k % 2)), 3.0 + k)
        slope.snow_line(b, (-0.62, q.TOP + 0.020, 0.050), (0.62, q.TOP + 0.020, 0.050), 0.034, 0.030, 9.0)


# --- the tower -------------------------------------------------------------------------------------

ZINC = lift.ZINC


def thick_tube(b: Builder, a, c, radius: float, material: str, narrow: float | None = None, sides: int = 24):
    """A tube as thick as a tree: the zinc's grain goes round it again and again at its own size. `Builder.tube` lays one strip round half the turn, which draws
    stripes on anything thicker than a hand."""
    faces = b.tube(a, c, radius, material, sides=sides, radius_b=narrow)
    _, v0, _, v1 = b._band_rect(material)
    wide = max(1, round((v1 - v0) * SHEET_METRES / (math.tau * radius / sides)))
    for k, f in enumerate(faces[:sides]):
        low = [abs((k + d) % (2 * wide) - wide) / wide for d in (0, 1)]
        base = b.world(a)
        shift = 0.13 * ((k // wide) * 7 % 5)
        first = {v for v in f.verts if v in faces[k - 1].verts} if k else {v for v in f.verts if v in faces[sides - 1].verts}
        b._set_uv(f, {v: (shift + (where(v) - base).length / SHEET_METRES, v0 + (v1 - v0) * (low[0] if v in first else low[1])) for v in f.verts})


def where(v):
    """A vertex in the engine's space."""
    from kestrel_art import from_blender

    return from_blender(v.co)


def mast(b: Builder, foot: float, top: float, radius: float, narrow: float):
    """A round tapered mast of galvanised plate: a ring of anchor bolts with gussets at the foot, a flange where its two lengths meet."""
    b.lathe((0, foot, 0), (0, 1, 0), [(radius - 0.01, 0.0), (radius + 0.190, 0.0), (radius + 0.190, 0.032), (radius - 0.01, 0.036)], ZINC, segments=24)
    for k in range(12):
        a = math.tau * k / 12
        c, s = math.cos(a) * (radius + 0.115), math.sin(a) * (radius + 0.115)
        b.tube((c, foot + 0.030, s), (c, foot + 0.060, s), 0.030, ZINC, sides=6)
        b.tube((c, foot + 0.060, s), (c, foot + 0.105, s), 0.015, ZINC, sides=6)
        with b.push((0, 0, 0), -math.degrees(a + math.tau / 24)):
            b.plate([(radius - 0.012, foot + 0.034, -0.006), (radius + 0.170, foot + 0.034, -0.006), (radius + 0.170, foot + 0.060, -0.006), (radius - 0.012, foot + 0.300, -0.006)], (0, 0, 1), 0.012, ZINC)
    thick_tube(b, (0, foot + 0.02, 0), (0, top, 0), radius, ZINC, narrow)
    y = foot + (top - foot) * 0.52
    r = radius + (narrow - radius) * 0.52
    b.lathe((0, y, 0), (0, 1, 0), [(r - 0.005, -0.030), (r + 0.080, -0.030), (r + 0.080, 0.030), (r - 0.005, 0.030)], ZINC, segments=24)
    for k in range(12):
        a = math.tau * (k + 0.5) / 12
        b.tube((math.cos(a) * (r + 0.045), y - 0.048, math.sin(a) * (r + 0.045)), (math.cos(a) * (r + 0.045), y + 0.048, math.sin(a) * (r + 0.045)), 0.017, ZINC, sides=6)


def tower(b: Builder, snow: float = 0.0, radius: float = 0.40, narrow: float = 0.275):
    """A tube with a box beam across, six wheels a side, a grating to stand on beside them, and the frame one lifts the rope from."""
    rope, h = q.TOWER_ROPE, q.HALF
    more = h - 2.40  # how much wider than the lift for four
    pin = rope - 0.62
    lift.cast(b, (0, (0.28 - lift.TOWER_FOUNDATION) / 2, 0), (1.55, 0.28 + lift.TOWER_FOUNDATION, 1.55), 0.04)
    mast(b, 0.28, pin - 0.12, radius, narrow)
    b.box((0, pin - 0.115, 0), (0.78, 0.03, 0.62), ZINC, bevel=0.004)
    reach = h - 0.17
    b.box((0, pin, 0), (2 * reach, 0.26, 0.24), ZINC, bevel=0.010)
    for sx in (-1, 1):
        b.box((sx * 0.62, pin - 0.155, 0), (0.50, 0.05, 0.20), ZINC, bevel=0.004)
        b.box((sx * reach, pin, 0), (0.022, 0.36, 0.36), ZINC, bevel=0.003)
        for y in (-0.13, 0.13):
            for z in (-0.13, 0.13):
                lift.bolt(b, (sx * (reach + 0.011), pin + y, z), (sx, 0, 0), 0.018)
        b.tube((sx * (reach - 0.05), pin, 0), (sx * (h + 0.14), pin, 0), 0.042, lift.STEEL, sides=12)
        lift.six_sheave_train(b, sx * h, rope, pin, material=ZINC, drop=0.195)  # the chair's arm goes out 0.12 m under the rope: it passes 3 cm over the catchers
        # The lifting frame and the grating.
        foot, head = (sx * (1.05 + more), pin + 0.12, 0), (sx * (1.78 + more), rope + 0.95, 0)
        b.section(foot, head, lift.i_beam(0.14, 0.12, 0.008, 0.010), ZINC, up=(0, 0, 1))
        b.box((sx * (1.98 + more), rope + 0.99, 0), (0.62, 0.11, 0.11), ZINC, bevel=0.004)
        x = sx * (h - 0.50)
        b.box((x, pin + 0.150, 0), (0.42, 0.030, 3.20), ZINC, bevel=0.002)
        for z in (-1.50, -0.5, 0.5, 1.50):
            b.box((x, pin + 0.155, z), (0.43, 0.038, 0.035), ZINC)
            b.tube((x - sx * 0.19, pin + 0.16, z), (x - sx * 0.19, pin + 1.10, z), 0.0150, ZINC, sides=6)
        for y in (0.66, 1.10):
            b.tube((x - sx * 0.19, pin + y, -1.52), (x - sx * 0.19, pin + y, 1.52), 0.0150, ZINC, sides=6)
    b.section((-1.80 - more, rope + 0.99, 0), (1.80 + more, rope + 0.99, 0), lift.i_beam(0.12, 0.10, 0.008, 0.010), ZINC)
    lift.ladder(b, 0.0, -0.08 - radius, 0.50, pin - 0.15)
    lift.tower_plates(b, 2.85, -0.12 - radius)
    if snow:
        slope.snow_line(b, (-1.0, pin + 0.133, 0), (1.0, pin + 0.133, 0), 0.20, snow * 0.5, 3.0)
        for sx in (-1, 1):
            slope.snow_pad(b, sx * (h - 0.50) - 0.19, sx * (h - 0.50) + 0.19, -1.45, 1.45, pin + 0.170, snow * 0.4, 7.0 + sx)
        slope.snow_mound(b, 0.0, 0.0, 1.55, 1.45, 0.34, 5.0, below=1.2)


# --- the station -----------------------------------------------------------------------------------


def loop(off: float, z1: float, steps: int = 30, side_from: int = -1):
    """A rail's line `off` metres outside the rope: along one side from z1, round behind the wheel, back along the other. Points with their outward direction."""
    r = q.HALF + off
    line = [((side_from * r, z1), (side_from, 0.0)), ((side_from * r, q.SLOW_TO), (side_from, 0.0))]
    for k in range(steps + 1):
        a = math.pi * k / steps
        line.append(((side_from * r * math.cos(a), -r * math.sin(a)), (side_from * math.cos(a), -math.sin(a))))
    return line + [((-side_from * r, q.SLOW_TO), (-side_from, 0.0)), ((-side_from * r, z1), (-side_from, 0.0))]


def sweep(b: Builder, line, profile, material, closed_ends: bool = True, spread=None):
    """A profile ((outwards, height), ...) along a line in plan. `material` is one name or one per side of the profile. `spread` (v0, v1) per side: how its
    strip lies on the band, for sheets that must keep their ribs upright."""
    rings, along = [], [0.0]
    for i, ((x, z), (nx, nz)) in enumerate(line):
        rings.append([b.bm.verts.new(to_blender(b.world((x + nx * o, y, z + nz * o)))) for o, y in profile])
        if i:
            along.append(along[-1] + math.dist(line[i - 1][0], (x, z)))
    n, faces = len(profile), []
    sides = n if closed_ends else n - 1
    for i, (one, two) in enumerate(zip(rings, rings[1:])):
        for k in range(sides):
            m = (k + 1) % n
            f = b.bm.faces.new([one[k], two[k], two[m], one[m]])
            name = material if isinstance(material, str) else material[k]
            b._paint([f], name)
            _, v0, _, v1 = b._band_rect(name)
            low, high = spread[k] if spread else (0.05, min(0.95, 0.05 + math.dist(profile[k], profile[m]) / SHEET_METRES / (v1 - v0)))
            b._set_uv(f, {one[k]: (along[i] / SHEET_METRES, v0 + (v1 - v0) * low), two[k]: (along[i + 1] / SHEET_METRES, v0 + (v1 - v0) * low),
                          two[m]: (along[i + 1] / SHEET_METRES, v0 + (v1 - v0) * high), one[m]: (along[i] / SHEET_METRES, v0 + (v1 - v0) * high)})
            faces.append(f)
    if closed_ends:
        for ring in (rings[0], rings[-1]):
            f = b.bm.faces.new(ring)
            b._paint([f], material if isinstance(material, str) else material[0])
            faces.append(f)
        bmesh.ops.recalc_face_normals(b.bm, faces=faces)
    return faces


def outline(inset: float = 0.0):
    """The hood in plan, open at the line's end: down one side, across the back with its corners cut, up the other. The ends stay where they are."""
    s, back, cut = q.SIDE - inset, q.BACK + inset, 1.35
    z1 = q.COUPLE_TO
    c = cut - inset * 0.586  # so that the cut corner moves in by `inset` as well
    points = [(s, z1), (s, back + c), (s - c, back), (-s + c, back), (-s, back + c), (-s, z1)]
    d = math.sqrt(0.5)
    normals = [(1.0, 0.0), (1.0, 0.0), (d, -d), (-d, -d), (-1.0, 0.0), (-1.0, 0.0)]
    return points, normals


def cladding(b: Builder):
    """The hood of ribbed sheet: a dark foot, an orange band, white above and on the hipped roof; inside a plain lining, so nobody sees a sheet's back."""
    y0, y1, y2, y3, top = q.SKIRT, q.SKIRT + 0.20, q.SKIRT + 0.66, q.SHOULDER, q.RIDGE
    inset = 1.55
    points, _ = outline()
    inner, _ = outline(inset)
    rises = [(y0, y1, RIB_BROWN), (y1, y2, RIB_ORANGE), (y2, y3, RIB_WHITE)]
    spans = list(zip(range(5), range(1, 6)))
    walked = [0.0]
    for p, r in zip(points, points[1:]):
        walked.append(walked[-1] + math.dist(p, r))

    def quad(corners, name, us, flip):
        verts = [b.bm.verts.new(to_blender(b.world(c))) for c in corners]
        f = b.bm.faces.new(verts if not flip else verts[::-1])
        b._paint([f], name)
        _, v0, _, v1 = b._band_rect(name)
        b._set_uv(f, {v: (u / SHEET_METRES, v0 + (v1 - v0) * t) for v, u, t in zip(verts, us, (0.0, 0.0, 1.0, 1.0))})

    for i, j in spans:
        (xa, za), (xc, zc) = points[i], points[j]
        ua, uc = walked[i], walked[j]
        for low, high, name in rises:
            quad([(xa, low, za), (xc, low, zc), (xc, high, zc), (xa, high, za)], name, (ua, uc, uc, ua), False)
        (xb, zb), (xd, zd) = inner[i], inner[j]
        shift = lambda x, z, x0, z0, dx=(xc - xa) / math.dist((xa, za), (xc, zc)), dz=(zc - za) / math.dist((xa, za), (xc, zc)): (x - x0) * dx + (z - z0) * dz  # noqa: E731
        quad([(xa, y3, za), (xc, y3, zc), (xd, top, zd), (xb, top, zb)], RIB_WHITE, (ua, uc, ua + shift(xd, zd, xa, za), ua + shift(xb, zb, xa, za)), False)
        g = 0.05  # the lining
        (xe, ze), (xf, zf) = outline(g)[0][i], outline(g)[0][j]
        quad([(xe, y0, ze), (xf, y0, zf), (xf, y3 - 0.06, zf), (xe, y3 - 0.06, ze)], PANEL, (ua, uc, uc, ua), True)
    # The flat top, in strips across so that its ribs run on from the roof's.
    zs = [q.COUPLE_TO, *[q.COUPLE_TO - 2.0 * k for k in range(1, 9)], inner[1][1]]
    w = inner[0][0]
    for za, zc in zip(zs, zs[1:]):
        quad([(w, top, za), (w, top, zc), (-w, top, zc), (-w, top, za)], RIB_WHITE, (za, zc, zc, za), False)
    b.poly([(inner[1][0], top, inner[1][1]), (inner[2][0], top, inner[2][1]), (inner[3][0], top, inner[3][1]), (inner[4][0], top, inner[4][1])], PANEL)
    lining = [(x, y3 - 0.06, z) for x, z in outline(0.05)[0]]
    b.poly(lining, PANEL).normal_update()
    down(b, 1)
    # Flashings where two sheets meet, a drip edge below, a gutter's lip at the shoulder.
    for y, size in ((y0, (0.05, 0.07)), (y1, (0.030, 0.014)), (y2, (0.030, 0.014)), (y3, (0.055, 0.055))):
        for i, j in spans:
            (xa, za), (xc, zc) = points[i], points[j]
            b.beam((xa, y, za), (xc, y, zc), size[0], size[1], GALV if y in (y0, y3) else PANEL, up=(0, 1, 0))
    for i in range(1, 5):
        b.beam((points[i][0], y3, points[i][1]), (inner[i][0], top, inner[i][1]), 0.012, 0.10, PANEL)
    for i, j in spans:
        b.beam((inner[i][0], top, inner[i][1]), (inner[j][0], top, inner[j][1]), 0.014, 0.12, PANEL)
    # The end towards the line: a white field over the opening, its frame, and how many the chairs carry.
    z, low = q.COUPLE_TO, ROPE + 0.80
    s = q.SIDE
    face = [(-s, low, z), (s, low, z), (s, y3, z), (w, top, z), (-w, top, z), (-s, y3, z)]
    b.poly(face, PANEL)
    b.poly([(x, y, z - 0.05) for x, y, _ in reversed(face[:3] + face[5:])], PANEL)
    for p, r in zip(face, face[1:] + face[:1]):
        b.beam((p[0], p[1], z), (r[0], r[1], z), 0.06, 0.07, GALV, up=(0, 0, 1))
    for sx in (-1, 1):  # closes the gap between sheet and lining
        b.box((sx * (s - 0.025), (y0 + low) / 2, z - 0.02), (0.075, low - y0 + 0.05, 0.07), GALV, bevel=0.005)
    b.picture(-0.36, low + 0.12, 0.72, 0.72, z + 0.040, 0.030, "TrimModern:seats", GALV, margin=0.02)
    # The name, on both long sides and behind.
    for yaw, x, zz, along in ((90, s, 5.4, 4.3), (270, -s, 5.4, 4.3), (180, 0.0, q.BACK, 3.0)):
        with b.push((x, 0, zz), yaw):
            b.picture(-along / 2, q.SKIRT + 0.10, along, along / 5, 0.055, 0.035, "TrimModern:sesselbahn", GALV, margin=0.02)


def down(b: Builder, count: int):
    """Turns the last `count` faces downwards."""
    for f in list(b.bm.faces)[-count:]:
        f.normal_update()
        if f.normal.z > 0:
            f.normal_flip()


def column(b: Builder, z: float, top: float, radius: float = 0.34):
    """A round column on its block with a bolted foot and a head that carries both main beams."""
    st.block(b, 0, z, 0.16, 1.50, 1.50)
    b.lathe((0, 0.16, z), (0, 1, 0), [(radius, 0.0), (radius + 0.17, 0.0), (radius + 0.17, 0.035), (radius, 0.040)], GALV, segments=28)
    for k in range(10):
        a = math.tau * (k + 0.5) / 10
        b.tube((math.cos(a) * (radius + 0.10), 0.19, z + math.sin(a) * (radius + 0.10)), (math.cos(a) * (radius + 0.10), 0.26, z + math.sin(a) * (radius + 0.10)), 0.024, GALV, sides=6)
    thick_tube(b, (0, 0.18, z), (0, top - 0.16, z), radius, GALV)
    b.box((0, top - 0.09, z), (1.52, 0.18, 0.46), GALV, bevel=0.010)
    for sx in (-1, 1):
        b.plate([(sx * (radius - 0.01), top - 0.18, z - 0.010), (sx * 0.70, top - 0.18, z - 0.010), (sx * (radius - 0.01), top - 0.62, z - 0.010)][:: sx], (0, 0, 1), 0.020, GALV)


def steelwork(b: Builder, wheel_low: bool):
    """Four columns, two main beams over the wheel, and the cross-arms everything else hangs from."""
    beam = ROPE + 0.92
    for z in q.COLUMNS:
        column(b, z, beam - 0.18)
    for sx in (-1, 1):
        b.section((sx * 0.55, beam, q.BACK + 0.25), (sx * 0.55, beam, q.GUIDE + 0.35), lift.i_beam(0.34, 0.17, 0.012, 0.018), GALV)
    arm = ROPE + 0.665
    zs = [-2.45, -1.2, 0.0, 1.2, *[2.6 + 1.7 * k for k in range(9)]]
    for z in zs:
        half = q.SIDE - 0.10 if z > -2 else 2.9
        b.section((-half, arm, z), (half, arm, z), lift.i_beam(0.16, 0.10, 0.008, 0.011), GALV)
    return arm, zs


def rails(b: Builder):
    """The rail for the grips' rollers, its brackets, and the beam they hang from, all the way round."""
    y, off = q.RAIL_TOP, q.RAIL_OUT
    end = q.COUPLE_TO + 0.25
    line = loop(off, end)
    sweep(b, line, [(-0.024, ROPE + y - 0.040), (0.024, ROPE + y - 0.040), (0.024, ROPE + y), (-0.024, ROPE + y)], GALV)
    sweep(b, loop(off + 0.300, q.COUPLE_TO - 0.05), [(-0.035, ROPE + 0.455), (0.035, ROPE + 0.455), (0.035, ROPE + 0.585), (-0.035, ROPE + 0.585)], GALV)
    along = [0.0]
    for (p, _), (r, _) in zip(line, line[1:]):
        along.append(along[-1] + math.dist(p, r))
    count = round((along[-1] - 1.2) / 1.05)
    for k in range(count + 1):
        s = 0.6 + (along[-1] - 1.2) * k / count
        i = max(j for j in range(len(along) - 1) if along[j] <= s)
        t = (s - along[i]) / (along[i + 1] - along[i])
        (px, pz), (nx, nz) = line[i]
        (rx, rz), (mx, mz) = line[i + 1]
        x, z, nx, nz = px + (rx - px) * t, pz + (rz - pz) * t, nx + (mx - nx) * t, nz + (mz - nz) * t
        d = math.hypot(nx, nz)
        nx, nz = nx / d, nz / d
        low = ROPE + y - 0.052
        side = (-nz, 0, nx)
        b.beam((x - nx * 0.02, low, z - nz * 0.02), (x + nx * 0.300, low, z + nz * 0.300), 0.022, 0.050, GALV)
        b.beam((x + nx * 0.292, low - 0.011, z + nz * 0.292), (x + nx * 0.292, ROPE + 0.46, z + nz * 0.292), 0.050, 0.018, GALV, up=side)


def tyres(b: Builder):
    """The two rows that slow the chairs and send them off again: each tyre on its own axle in a long bearing beam, belts from one to the next."""
    y, r = ROPE + q.PLATE + 0.213, 0.215
    count = round((q.TYRES_TO - q.SLOW_TO) / q.PITCH)
    for sx in (-1, 1):
        x = sx * (q.HALF + q.PLATE_OUT)
        inner = sx * (q.HALF - 0.170)
        b.section((inner, y, q.SLOW_TO - 0.1), (inner, y, q.TYRES_TO + 0.1), lift.channel(0.16, 0.060, 0.008, flip=sx > 0), GALV)
        for k in range(count):
            z = q.SLOW_TO + q.PITCH * (k + 0.5)
            b.lathe((x, y, z), (1, 0, 0), [(0.120, -0.036), (0.180, -0.046), (r - 0.012, -0.044), (r, -0.026), (r, 0.026), (r - 0.012, 0.044), (0.180, 0.046), (0.120, 0.036)], TYRE, segments=TYRE_SIDES)
            b.lathe((x, y, z), (1, 0, 0), [(0.0, -0.030), (0.121, -0.030), (0.121, 0.030), (0.0, 0.030)], CAST, segments=12)
            b.tube((x - sx * 0.03, y, z), (inner - sx * 0.035, y, z), 0.020, GALV, sides=6)
            b.lathe((x - sx * 0.120, y, z), (sx, 0, 0), [(0.0, -0.020), (0.062, -0.020), (0.052, 0.0), (0.062, 0.020), (0.0, 0.020)], CAST, segments=10)
            if k + 1 < count:
                for up in (-1, 1):
                    b.beam((x - sx * (0.112 + 0.016 * (k % 2)), y + up * 0.056, z), (x - sx * (0.112 + 0.016 * (k % 2)), y + up * 0.056, z + q.PITCH), 0.007, 0.013, TYRE)
        for z in [q.SLOW_TO + 0.2 + 2.4 * k for k in range(5)]:
            b.box((inner, (y + 0.08 + ROPE + 0.585) / 2 + 0.02, z), (0.050, max(0.03, ROPE + 0.585 - y - 0.04), 0.070), GALV)


def chain(b: Builder):
    """The chain that takes the chairs round: its guide a little inside the rope, a driver every 0.75 m."""
    line = loop(-0.110, q.SLOW_TO)
    y = ROPE + 0.250
    sweep(b, line, [(-0.030, y - 0.030), (0.030, y - 0.030), (0.030, y + 0.045), (-0.030, y + 0.045)], GALV)
    sweep(b, [((x + nx * 0.036, z + nz * 0.036), (nx, nz)) for (x, z), (nx, nz) in line], [(-0.008, y - 0.014), (0.008, y - 0.014), (0.008, y + 0.014), (-0.008, y + 0.014)], CAST)
    along = [0.0]
    for (p, _), (r, _) in zip(line, line[1:]):
        along.append(along[-1] + math.dist(p, r))
    count = int(along[-1] / 0.75)
    for k in range(count):
        s = 0.3 + 0.75 * k
        i = max(j for j in range(len(along) - 1) if along[j] <= s)
        t = (s - along[i]) / (along[i + 1] - along[i])
        (px, pz), (nx, nz) = line[i]
        (rx, rz), _ = line[i + 1]
        x, z = px + (rx - px) * t, pz + (rz - pz) * t
        b.beam((x + nx * 0.02, y - 0.004, z + nz * 0.02), (x + nx * 0.125, y - 0.040, z + nz * 0.125), 0.045, 0.024, CAST)
    for k in range(9):  # it hangs from the cross-arms' level by flats
        a = math.pi * (k + 0.5) / 9
        r = q.HALF - 0.110
        x, z = r * math.cos(a), -r * math.sin(a)
        b.box((x, (y + 0.04 + ROPE + 0.60) / 2, z), (0.045, ROPE + 0.56 - y, 0.012), GALV, yaw=math.degrees(a))
    for sx in (-1, 1):
        for z in (0.6, 2.6, 4.3):
            b.box((sx * (q.HALF - 0.110), (y + 0.04 + ROPE + 0.60) / 2, z), (0.045, ROPE + 0.56 - y, 0.012), GALV)


def wheel(b: Builder, driven: bool):
    """The wheel hung under the main beams. Driven: a shaft down to gearbox and motor in a cage. Otherwise its bearing slides on the beams, held by a hydraulic ram."""
    lift.bullwheel(b, ROPE, q.HALF, spokes=10, material=GALV)
    top = ROPE + 0.75
    b.box((0, top - 0.03, 0), (1.36, 0.06, 0.95), GALV, bevel=0.006)
    b.lathe((0, top - 0.06, 0), (0, -1, 0), [(0.0, 0.0), (0.30, 0.0), (0.30, 0.030), (0.215, 0.050), (0.200, 0.330), (0.150, 0.360), (0.150, 0.480), (0.0, 0.480)], CAST, segments=26)
    if driven:
        b.tube((0, ROPE - 0.20, 0), (0, 1.52, 0), 0.060, lift.STEEL, sides=14)
        for y in (2.75, 1.72):
            b.lathe((0, y, 0), (0, 1, 0), [(0.06, -0.09), (0.115, -0.085), (0.115, -0.03), (0.09, 0.0), (0.115, 0.03), (0.115, 0.085), (0.06, 0.09)], CAST, segments=16)
        st.block(b, 0, 0.25, 0.22, 1.60, 2.10)
        for sx in (-1, 1):
            b.section((sx * 0.42, 0.42, -0.65), (sx * 0.42, 0.42, 1.20), lift.i_beam(0.40, 0.18, 0.012, 0.018), GALV)
        st.gearbox(b, (0, 1.05, 0), (0.92, 0.86, 0.86), flange_top=True)
        st.motor(b, (0, 0.98, 0.50), length=0.82, radius=0.26, axis=(0, 0, 1), box_side=(1, 0, 0))
        # The cage: posts, rails and wires. A mesh would be a picture; bars tell the same from three metres.
        xs, z0, z1 = (-0.86, 0.86), -0.86, 1.42
        for x in xs:
            for z in (z0, z1):
                b.box((x, 1.18, z), (0.05, 1.95, 0.05), GALV)
            for y in (0.24, 1.15, 2.13):
                b.box((x, y, (z0 + z1) / 2), (0.035, 0.035, z1 - z0), GALV)
            for k in range(1, 15):
                b.tube((x, 0.24, z0 + (z1 - z0) * k / 15), (x, 2.13, z0 + (z1 - z0) * k / 15), 0.0055, GALV, sides=4, caps=False)
        for z in (z0, z1):
            for y in (0.24, 1.15, 2.13):
                b.box((0, y, z), (xs[1] - xs[0], 0.035, 0.035), GALV)
            for k in range(1, 12):
                x = xs[0] + (xs[1] - xs[0]) * k / 12
                b.tube((x, 0.24, z), (x, 2.13, z), 0.0055, GALV, sides=4, caps=False)
    else:
        b.tube((0, top + 0.05, 0.45), (0, top + 0.05, 1.55), 0.075, GALV, sides=14)
        b.tube((0, top + 0.05, 1.50), (0, top + 0.05, 2.55), 0.045, lift.STEEL, sides=12)
        b.box((0, top + 0.05, 2.62), (1.20, 0.20, 0.14), GALV, bevel=0.008)
        b.pipe([(0.07, top + 0.08, 0.60), (0.25, top + 0.16, 0.8), (0.42, top + 0.10, 2.9)], 0.014, TYRE, sides=6, bend=0.1, steps=2)


def guides(b: Builder, above: bool):
    """The wheels that lead the rope in level: on its back where it climbs away from the station, under it where it falls."""
    beam = ROPE + 0.92
    arm = ROPE + (st.PIN_OFF if above else -st.PIN_OFF)
    z = q.GUIDE
    b.box((0, arm, z), (2 * q.HALF + 0.20, 0.17, 0.15), GALV, bevel=0.008)
    for sx in (-1, 1):
        b.box((sx * 0.55, (beam - 0.17 + arm) / 2, z), (0.15, beam - 0.17 - arm + 0.10, 0.15), GALV, bevel=0.006)
        b.beam((sx * 0.62, max(arm, beam - 0.25), z), (sx * (q.HALF - 0.85), arm + (0.02 if above else 0.06), z), 0.09, 0.07, GALV)
        st.guide_train(b, sx * q.HALF, ROPE, z, above, inner=True)


def booth(b: Builder, x: float, z: float, facing: float, rng: random.Random, snow: float = 0.0):
    """The attendant's cabin of prefabricated panels: windows on three sides, a desk with the controls, a flat roof. `facing` is where the desk looks."""
    w, d, h = 2.10, 2.00, 2.48
    with b.push((x, 0, z), facing):
        st.block(b, 0, 0, 0.14, w + 0.16, d + 0.16)
        floor, sill, head = 0.16, 1.02, 2.12
        for sx, sz, wide, yaw, door in ((0, 1, w, 0, False), (1, 0, d, 90, False), (0, -1, w, 180, True), (-1, 0, d, 270, False)):
            off = d / 2 if sx == 0 else w / 2
            with b.push((sx * off, 0, sz * off), yaw):
                half = wide / 2
                if door:
                    b.box((-0.50, (floor + head) / 2, -0.02), (wide / 2 - 0.05 + 0.0, head - floor, 0.05), PANEL, bevel=0.004)
                    b.box((0.44, (floor + head) / 2, -0.012), (0.82, head - floor - 0.02, 0.045), ORANGE, bevel=0.006)
                    b.box((0.44, 1.58, 0.013), (0.46, 0.62, 0.010), VINYL, bevel=0.003)
                    b.tube((0.12, 1.12, 0.02), (0.12, 1.12, 0.07), 0.010, GALV, sides=6)
                    b.tube((0.12, 1.12, 0.066), (0.24, 1.12, 0.066), 0.010, GALV, sides=6)
                else:
                    b.box((0, (floor + sill) / 2, -0.025), (wide - 0.10, sill - floor, 0.050), PANEL, bevel=0.004)
                    b.box((0, sill + 0.012, 0.0), (wide - 0.08, 0.035, 0.11), GALV, bevel=0.004)
                    for q0, turn in ((-0.022, False), (-0.028, True)):
                        ring = [(-half + 0.06, sill, q0), (half - 0.06, sill, q0), (half - 0.06, head, q0), (-half + 0.06, head, q0)]
                        b.poly(ring if not turn else ring[::-1], "CarGlass")
                    b.box((0, (sill + head) / 2, -0.025), (0.045, head - sill, 0.045), BROWN)
                b.box((0, head + 0.12, -0.02), (wide - 0.02, 0.24, 0.05), BROWN, bevel=0.004)
        for sx in (-1, 1):
            for sz in (-1, 1):
                b.box((sx * (w / 2 - 0.03), (floor + h) / 2 - 0.05, sz * (d / 2 - 0.03)), (0.075, h - floor - 0.10, 0.075), BROWN, bevel=0.010)
        b.box((0, h - 0.05, 0), (w + 0.34, 0.12, d + 0.34), PANEL, bevel=0.012)
        b.box((0, h - 0.055, 0), (w + 0.37, 0.05, d + 0.37), GALV, bevel=0.004)
        b.box((0, floor + 0.01, 0), (w - 0.10, 0.03, d - 0.10), TYRE)
        # The desk: a sloping board with lamps, knobs and the big stop button; a stool; a telephone.
        b.box((0, 0.58, d / 2 - 0.36), (1.50, 0.82, 0.46), PANEL, bevel=0.010)
        with b.push_axes((0, 1.03, d / 2 - 0.40), (-1, 0, 0), (0, 0.55, 0.83)):
            b.picture(-0.21, -0.20, 0.42, 0.42, 0.030, 0.028, "TrimModern:console", GALV, margin=0.02)
        b.box((0.52, 1.03, d / 2 - 0.36), (0.20, 0.07, 0.22), ORANGE, bevel=0.012)
        b.tube((0.45, 1.09, d / 2 - 0.40), (0.60, 1.09, d / 2 - 0.40), 0.020, ORANGE, sides=8)
        b.lathe((-0.15, 0.17, -0.12), (0, 1, 0), [(0.0, 0.0), (0.22, 0.0), (0.05, 0.05), (0.028, 0.08), (0.028, 0.50), (0.18, 0.52), (0.18, 0.57), (0.0, 0.58)], [GALV, GALV, GALV, GALV, VINYL, VINYL, VINYL], segments=14)
        b.box((w / 2 + 0.05, 2.28, d / 2 - 0.25), (0.14, 0.16, 0.20), GALV, bevel=0.010)  # a loudspeaker
        if snow:
            slope.snow_pad(b, -w / 2 - 0.13, w / 2 + 0.13, -d / 2 - 0.13, d / 2 + 0.13, h + 0.010, snow, 21.0)


def sign_post(b: Builder, x: float, z: float, yaw: float, picture: str, wide: float, tall: float, low: float = 1.55):
    with b.push((x, 0, z), yaw):
        b.tube((0, -st.DEEP, -0.03), (0, low + tall, -0.03), 0.028, GALV, sides=10)
        b.picture(-wide / 2, low, wide, tall, 0.018, 0.016, f"TrimModern:{picture}", GALV, margin=0.008, chamfer=0.003)


def hung_sign(b: Builder, x: float, z: float, yaw: float, picture: str, wide: float, tall: float, top: float):
    """A sign under the hood, on two rods from the cross-arms, over the heads of the guests who look at it."""
    with b.push((x, 0, z), yaw):
        b.picture(-wide / 2, top - tall, wide, tall, 0.014, 0.014, f"TrimModern:{picture}", GALV, margin=0.008, chamfer=0.003)
        for sx in (-1, 1):
            b.tube((sx * wide * 0.36, top - 0.02, 0.0), (sx * wide * 0.36, ROPE + 0.60, 0.0), 0.008, GALV, sides=6)


def roof_snow(b: Builder, depth: float, seed: float):
    """A winter's snow on the hood: it follows the hipped roof, is thickest in the middle and hangs a hand's breadth over the shoulder in places."""
    inset = 1.55
    rise = (q.RIDGE - q.SHOULDER) / inset
    s, z0, z1 = q.SIDE + 0.06, q.BACK - 0.06, q.COUPLE_TO + 0.05

    def surface(x: float, z: float):
        side = max(0.0, min(s - abs(x), z - z0, (s - abs(x) + z - z0 - 1.35) * math.sqrt(0.5)))  # to the nearest long side or the back
        edge = min(side, z1 - z)
        roof = q.SHOULDER + rise * min(inset, max(0.0, side - 0.06))
        full = depth * (0.80 + 0.45 * wild(x / 2.6, z / 3.4, seed)) * smooth01((edge + 0.03) / (0.30 + 0.16 * wild(x / 0.6, z / 0.6, seed + 2)))
        return roof + full - 0.03 + 0.012 * wild(x / 0.3, z / 0.3, seed + 5)

    def point(u: float, v: float):
        z = z0 + (z1 - z0) * v
        x = (2 * u - 1) * min(s, s - 1.35 + z - z0)  # the rows end on the cut corners, so the edge follows them without steps
        return x, surface(x, z), z

    b.sheet(point, 24, 70, kit.SNOW, facing=(0, 1, 0))


def station(b: Builder, driven: bool, boarding: int, snow: float = 0.0, hood=cladding, hood_snow=roof_snow):
    """The whole station with its line towards +Z. `boarding` is the side (+1: +X) on which guests get on, or at the top get off; there stand booth and signs.
    `hood` and `hood_snow` draw the shell over the machinery."""
    more = q.HALF - 2.40  # how much further out everything beside the chairs stands than at the lift for four
    rng = random.Random(1981 if driven else 1982)
    steelwork(b, driven)
    wheel(b, driven)
    rails(b)
    tyres(b)
    chain(b)
    guides(b, above=driven)
    hood(b)
    # A ceiling under the main beams keeps snow and grease off the guests; it leaves wheel and rails open.
    b.box((0, ROPE + 0.555, (q.SLOW_TO + q.COUPLE_TO) / 2 - 0.5), (2 * q.HALF - 1.9, 0.035, q.COUPLE_TO - q.SLOW_TO - 1.2), PANEL, bevel=0.004)
    for z in (6.4, 11.2):  # strip lights in it
        b.box((0, ROPE + 0.520, z), (0.16, 0.045, 1.30), GALV, bevel=0.004)
    s = boarding
    if driven:
        booth(b, s * (5.55 + more), 5.55, 180 + s * 38, rng, snow)
        sign_post(b, s * (5.05 + more), 0.95, 180, "wait", 0.42, 0.30)
        hung_sign(b, s * 1.55, 7.0, 180, "barShut", 0.56, 0.35, ROPE - 0.30)
        hung_sign(b, s * 1.55, 12.6, 180, "tipsUp", 0.63, 0.35, ROPE - 0.30)
    else:
        booth(b, s * (5.75 + more), 1.9, 180 if s > 0 else 180, rng, snow)
        hung_sign(b, s * 1.45, 13.2, 0, "barOpen", 0.56, 0.35, ROPE - 0.30)
        hung_sign(b, s * 1.45, 8.0, 0, "tipsUp", 0.63, 0.35, ROPE - 0.30)
    if snow:
        hood_snow(b, snow, 4.0)
        for k, z in enumerate(q.COLUMNS):
            slope.snow_mound(b, 0.0, z, 0.95, 0.85, 0.26, 11.0 + k, below=1.4)
        slope.snow_heap(b, -s * (4.7 + more), 8.5, 0.75, 2.20, 0.62, 31.0, yaw=4.0, below=1.4, rings=14, sides=36)  # what slid off the roof on the empty chairs' side
        for cz, count in ((8.0, 9), (1.0, 6)):
            slope.snow_clods(b, rng, -s * (4.6 + more), cz, 1.5, count, 0.080)
