"""The fan snow gun of the late 1970s (#2353): a head that turns, a carriage on two wheels and a tower that carry the same head.

How it works and where that is shown: OloEditor/KestrelProject/docs/content/reference/fan-snow-gun-1977.md. Fan, stator, motor and nozzle ring follow the drawings of patents of 1976 to 1978. The
design is our own (D-009): colours, yoke, carriage and tower follow no maker.

Frame: engine space in metres, +Y up, the gun blows towards +Z. The head's pivot is the middle of its turning ring; the carriage's ring is at (0, CARRIAGE_RING, 0), the
tower's at (0, TOWER_RING, 0), so that a head stands on either with nothing but an offset along Y and turns about it.
"""

from __future__ import annotations

import math
import random
import re

import kestrel_art as art
import kestrel_lift_kit as lift
import kestrel_machine_kit as mk
import kestrel_modern_sheets  # noqa: F401  (adds TrimModern)
import kestrel_slope_kit as slope
import kestrel_vehicle_sheets  # noqa: F401  (adds the enamels)
from kestrel_art import Builder, to_blender
from kestrel_snow import wild


def _shared_maps(bind):
    """All paints share one relief and one ORM map (kestrel_vehicle_sheets); the plain exporter would look for the type plate's under its paint's name."""
    def bound(descriptor, destination):
        bind(descriptor, destination)
        text = descriptor.read_text(encoding="utf-8")
        fixed = re.sub(r"CarPaint[A-Z][a-z]+(Normal|ORM)\.", r"CarPaint\1.", text)
        if fixed != text:
            descriptor.write_text(fixed, encoding="utf-8", newline="\n")

    bound.shared = True
    return bound


if not getattr(art.bind_library, "shared", False):
    art.bind_library = _shared_maps(art.bind_library)

WHITE, ORANGE = "EnamelWhite", "EnamelOrange"
DARK = "TrimModern:vinyl"
ALLOY, CAST, RUBBER = "ZincPlain", "TrimModern:cast", "TrimModern:tyre"
BRASS, ICE = mk.BRASS, "Ice"

CARRIAGE_RING, TOWER_RING = 0.95, 3.40
AXIS = 0.80  # the duct's trunnions over the ring
RAISE = 30.0  # degrees above level
BORE = 0.350  # the duct's inner radius
COLLAR = 0.312  # and at the mouth, where it narrows
FRONT, REAR = 0.52, -0.50  # its ends along its axis
WATER_RING, AIR_RING = (0.395, 0.505), (0.462, 0.440)  # (radius, place along the axis)
FAN = -0.270  # the fan's place along the axis
S, C = math.sin(math.radians(RAISE)), math.cos(math.radians(RAISE))


def spot(r: float, a: float, h: float):
    """A point in the duct's own frame (x, along the axis, z): `a` in radians from the top, clockwise seen from behind."""
    return (r * math.sin(a), h, -r * math.cos(a))


def nozzle(b: Builder, r: float, a: float, h: float, inward: float, size: float, material: str):
    """A jet on a ring: its socket, a nut and a tip, pointing forward and in towards the air."""
    t = math.radians(inward)
    d = (-math.sin(t) * math.sin(a), math.cos(t), math.sin(t) * math.cos(a))
    k = size
    b.lathe(spot(r, a, h), d, [(0.0, 0.008 * k), (0.010 * k, 0.010 * k), (0.010 * k, 0.036 * k), (0.0155 * k, 0.038 * k), (0.0155 * k, 0.054 * k), (0.009 * k, 0.057 * k), (0.006 * k, 0.074 * k), (0.0, 0.072 * k)], material, segments=7)


def arc(b: Builder, r: float, h: float, a0: float, a1: float, radius: float, material: str, n: int):
    b.pipe([spot(r, math.radians(a0 + (a1 - a0) * k / n), h) for k in range(n + 1)], radius, material, sides=8)


def closed(b: Builder, faces, around: int, ahead):
    """Turn a sheet that runs once round a section (`around` cells) outwards: its first half looks along `ahead`."""
    for f in faces:
        f.normal_update()
    d = to_blender(b.direction(ahead))
    if sum(f.normal.dot(d) * f.calc_area() for k, f in enumerate(faces) if k % around < around // 2) < 0:
        for f in faces:
            f.normal_flip()


def blades(b: Builder):
    """The fan, which turns: eight cast blades on a hub, steep at the hub and flat at the tip. The pivot is in the middle of its axle, which lies along Z; it blows to +Z."""
    r, h0 = BORE, FAN
    b.push_axes((0, 0, 0), (1, 0, 0), (0, 0, 1))
    b.push((0, -h0, 0))
    b.lathe((0, 0, 0), (0, 1, 0), [(0.0, -0.395), (0.055, -0.385), (0.095, -0.350), (0.108, -0.315), (0.108, -0.215), (0.0, -0.215)], CAST, segments=28)
    for k in range(8):
        a = math.tau * k / 8

        def blade(u, v):  # once round the blade's section: over its front, back along its rear, closed at both edges, thin at the tip
            rr, t = 0.100 + (r - 0.112) * v, math.radians(52 - 27 * v)
            s = (abs(2 * u - 1) - 0.5) * (0.120 + 0.030 * v)
            off = 0.006 * math.sin(math.tau * u) * (1 - 0.6 * v ** 6)
            px, ph, pz = spot(rr, a, h0)
            along, up = s * math.cos(t), s * math.sin(t)
            return (px + along * math.cos(a) - off * math.sin(t) * math.cos(a), ph + up + off * math.cos(t), pz + along * math.sin(a) - off * math.sin(t) * math.sin(a))

        closed(b, b.sheet(blade, 6, 4, ALLOY), 6, (0, 1, 0))
    b.pop()
    b.pop()


def duct(b: Builder):
    """The housing with what stands still in it: the guard behind, the motor in the middle on its guide vanes, rings of nozzles in front. Drawn along +Y."""
    r = BORE
    # The barrel in sections: an inlet that opens to the back, two straight ones, and a collar that narrows to the mouth and speeds up the air. One closed skin: inside, dark,
    # from front to rear, round the inlet's lip, back outside.
    b.lathe((0, 0, 0), (0, 1, 0), [(COLLAR, FRONT), (r, 0.30), (r, 0.125), (r - 0.007, 0.118), (r - 0.007, -0.160), (r, -0.167), (r, -0.34), (r + 0.030, -0.44), (r + 0.075, REAR), (r + 0.092, REAR + 0.006), (r + 0.094, REAR + 0.026), (r + 0.050, -0.42), (r + 0.016, -0.33), (r + 0.014, 0.30), (COLLAR + 0.014, FRONT - 0.004), (COLLAR + 0.006, FRONT + 0.004), (COLLAR, FRONT)],
            [DARK, DARK, ALLOY, WHITE, ALLOY, DARK, DARK, DARK, CAST, CAST, ORANGE, ORANGE, ORANGE, ORANGE, CAST, CAST], segments=48)  # white: the ring the vanes are welded into
    for h in (-0.315, -0.02, 0.300):  # two flanges bolted together at every joint
        b.lathe((0, 0, 0), (0, 1, 0), [(r + 0.010, h - 0.013), (r + 0.044, h - 0.013), (r + 0.044, h - 0.001), (r + 0.044, h + 0.001), (r + 0.044, h + 0.013), (r + 0.010, h + 0.013)], ORANGE, segments=40)
        for k in range(12):
            a = math.tau * (k + 0.5) / 12
            b.tube(spot(r + 0.030, a, h - 0.021), spot(r + 0.030, a, h + 0.021), 0.0090, ALLOY, sides=5)
    b.beam(spot(r + 0.016, math.radians(152), -0.300), spot(r + 0.016, math.radians(152), -0.035), 0.030, 0.006, ORANGE, up=(math.cos(math.radians(152)), 0, math.sin(math.radians(152))))  # the lap where the sheet is joined
    b.beam(spot(r + 0.016, math.radians(-152), -0.005), spot(r + 0.016, math.radians(-152), 0.285), 0.030, 0.006, ORANGE, up=(math.cos(math.radians(-152)), 0, math.sin(math.radians(-152))))
    b.torus(spot(r + 0.074, 0.0, -0.02), (1, 0, 0), 0.030, 0.008, ALLOY, segments=18, sides=6)  # the lifting eye, over the point where it balances
    # The motor in the middle: a long barrel with a domed end one looks at from the front, held by the vanes.
    b.lathe((0, 0, 0), (0, 1, 0), [(0.0, -0.20), (0.122, -0.20), (0.128, -0.19), (0.128, 0.120), (0.120, 0.135), (0.105, 0.140), (0.103, 0.150), (0.080, 0.176), (0.042, 0.190), (0.0, 0.193)], [CAST, CAST, CAST, CAST, CAST, ALLOY, ALLOY, ALLOY, ALLOY], segments=28)
    for k in range(6):
        a = math.tau * k / 6
        b.tube(spot(0.113, a, 0.132), spot(0.113, a, 0.147), 0.008, ALLOY, sides=6)
    # The guide vanes, a dense wreath of bent plates: at their rear edge they take up the turning air, at the front they let it go straight.
    count = 17
    for k in range(count):
        a0 = math.tau * (k + 0.5) / count

        def vane(u, v):  # once round its section, from the rear edge to the front one and back on the other side
            along, off = 1 - abs(2 * u - 1), 0.0035 * math.sin(math.tau * u)
            rr = 0.126 + (r - 0.131) * v
            x, h, z = spot(rr, a0 + 0.085 * (1 - along) ** 2 / rr, -0.150 + 0.250 * along)  # bent back by 8.5 cm at the rear edge
            return (x + off * math.cos(a0), h, z + off * math.sin(a0))  # noqa: B023

        closed(b, b.sheet(vane, 6, 1, WHITE), 6, (math.cos(a0), 0, math.sin(a0)))
    # The guard over the inlet: wire hoops on wire ribs.
    dome = [(0.436, -0.505), (0.395, -0.545), (0.300, -0.580), (0.180, -0.600), (0.070, -0.606)]
    for rr, h in dome[1:]:
        b.torus((0, h, 0), (0, 1, 0), rr, 0.0035, ALLOY, segments=30, sides=3)
    for rr, h in ((0.350, -0.565), (0.240, -0.592), (0.125, -0.604)):
        b.torus((0, h, 0), (0, 1, 0), rr, 0.0025, ALLOY, segments=26, sides=3)
    for k in range(12):
        b.pipe([spot(rr, math.tau * k / 12, h) for rr, h in dome], 0.0035, ALLOY, sides=4)
    # The water ring all round the mouth, and over it the second ring, fed with water and air, that makes the first small ice grains.
    b.torus((0, WATER_RING[1], 0), (0, 1, 0), WATER_RING[0], 0.026, ALLOY, segments=52, sides=8)
    for k in range(24):
        nozzle(b, WATER_RING[0], math.tau * (k + 0.5) / 24, WATER_RING[1] + 0.012, 24, 1.45, BRASS)
    arc(b, AIR_RING[0], AIR_RING[1], -118, 118, 0.017, ALLOY, 40)
    for deg in (-118, 118):  # one end takes the air hose, the other is closed with a cap
        p, q = spot(AIR_RING[0], math.radians(deg - math.copysign(3.5, deg)), AIR_RING[1]), spot(AIR_RING[0], math.radians(deg + math.copysign(1.5, deg)), AIR_RING[1])
        b.tube(p, q, 0.024, CAST, sides=10)
    for k in range(9):
        nozzle(b, AIR_RING[0], math.radians(-104 + 26 * k), AIR_RING[1], 34, 2.0, CAST)
    for deg in (-110, -66, -22, 22, 66, 110, 180):
        a = math.radians(deg)
        q = (math.cos(a), 0.0, math.sin(a))
        reach = AIR_RING[0] if deg != 180 else WATER_RING[0]
        b.beam(spot(r - 0.012, a, 0.440), spot(reach - 0.010, a, 0.440), 0.034, 0.010, ALLOY, up=q)
        b.beam(spot(WATER_RING[0], a, 0.440), spot(WATER_RING[0], a, WATER_RING[1] - 0.012), 0.034, 0.010, ALLOY, up=q)


def tilted(b: Builder):
    """The duct's own frame: its origin on the trunnions, +Y along the air, -Z on top."""
    return b.push_axes((0, AXIS, 0), (1, 0, 0), (0, S, C))


def out(x: float, h: float, z: float):
    """A point of the duct's frame in the head's."""
    return (x, AXIS + h * S - z * C, h * C + z * S)


FAN_AT = out(0, FAN, 0)  # the fan's middle in the head's frame


LAMP_AT = tuple(p + q for p, q in zip(out(0, 0.30, -BORE - 0.024), (0.0, 0.150, 0.050)))  # the work lamp's middle


def points() -> dict:
    """What the game fixes to the head, in the head's own frame, metres: where the plume starts and which way it goes, the lamp, the fan with its axle."""
    r = lambda v: [round(float(q), 4) for q in v]  # noqa: E731
    return {
        "Mouth": {"Point": r(out(0, FRONT, 0)), "Direction": r((0, S, C)), "Radius": COLLAR, "NozzleRingRadius": WATER_RING[0]},
        "Lamp": {"Point": r(LAMP_AT), "Direction": r(mk.unit((0, 0.10, 1))), "Radius": 0.072},
        "Fan": {"Part": "SnowFanBlades", "Point": r(FAN_AT), "Axle": r((0, S, C)), "TiltAboutX": -RAISE},
        "HeadOnCarriage": [0, CARRIAGE_RING, 0], "HeadOnTower": [0, TOWER_RING, 0],
    }


def head(b: Builder, ice: float = 0.0):
    """Everything that turns: the ring's upper half, the yoke with its screw for the height, the duct."""
    b.lathe((0, 0, 0), (0, 1, 0), [(0.0, 0.002), (0.205, 0.002), (0.205, 0.030), (0.165, 0.036), (0.150, 0.062), (0.0, 0.062)], CAST, segments=32)
    for k in range(10):
        a = math.tau * k / 10
        lift.bolt(b, (0.185 * math.cos(a), 0.033, 0.185 * math.sin(a)), (0, 1, 0), 0.012)
    arm = BORE + 0.090
    b.box((0, 0.090, 0), (2 * arm + 0.060, 0.060, 0.170), ALLOY, bevel=0.008)
    for sx in (-1, 1):
        b.plate([(sx * (arm - 0.004), 0.070, -0.110), (sx * (arm - 0.004), 0.070, 0.110), (sx * (arm - 0.004), AXIS + 0.050, 0.055), (sx * (arm - 0.004), AXIS + 0.050, -0.055)], (sx, 0, 0), 0.012, ALLOY, bevel=0.002)
        b.beam((sx * (arm + 0.030), 0.115, 0), (sx * (arm + 0.030), AXIS - 0.060, 0), 0.044, 0.048, ALLOY, up=(0, 0, 1))  # a rib outside
        b.lathe((0, AXIS, 0), (sx, 0, 0), [(0.0, BORE + 0.010), (0.062, BORE + 0.010), (0.062, arm - 0.008), (0.034, arm - 0.006), (0.034, arm + 0.052), (0.0, arm + 0.052)], CAST, segments=18)
    # The screw that sets the height, on the right: turned with a crank, it pushes the duct's belly.
    foot, eye = (0.21, 0.135, 0.075), out(0.21, 0.30, 0.335)
    at = lambda t: tuple(p + (q - p) * t for p, q in zip(foot, eye))  # noqa: E731
    b.box((0.21, 0.120, 0.075), (0.070, 0.050, 0.070), CAST, bevel=0.006)
    b.tube(foot, at(0.60), 0.024, CAST, sides=12)
    b.tube(at(0.58), eye, 0.014, ALLOY, sides=8)
    b.tube((0.21 - 0.045, *eye[1:]), (0.21 + 0.045, *eye[1:]), 0.010, ALLOY, sides=8)  # its pin, in a fork on a pad that is welded to the duct
    b.tube((0.21 - 0.022, *eye[1:]), (0.21 + 0.022, *eye[1:]), 0.024, CAST, sides=12)
    with tilted(b):
        for off in (-0.036, 0.026):
            b.plate([(0.21 + off, 0.25, 0.270), (0.21 + off, 0.35, 0.270), (0.21 + off, 0.322, 0.360), (0.21 + off, 0.278, 0.360)], (1, 0, 0), 0.010, CAST)
        b.plate([(0.163, 0.235, 0.337), (0.163, 0.365, 0.337), (0.261, 0.365, 0.268), (0.261, 0.235, 0.268)], (0.574, 0, 0.819), 0.009, CAST)
    b.pipe([at(0.16), tuple(p + q for p, q in zip(at(0.16), (0.10, 0, 0))), tuple(p + q for p, q in zip(at(0.16), (0.10, 0.10, 0.02)))], 0.008, ALLOY, sides=6)
    b.tube(tuple(p + q for p, q in zip(at(0.16), (0.10, 0.10, 0.02))), tuple(p + q for p, q in zip(at(0.16), (0.17, 0.10, 0.02))), 0.013, RUBBER, sides=8)
    # Water comes up through the middle of the ring and goes round to the front in a hose; air takes the thin one, current the cable to the box on the arm.
    b.pipe([(0, 0.05, 0.035), (0, 0.150, 0.035), (0, 0.170, 0.13)], 0.030, ALLOY, sides=12, bend=0.05)
    mk.hose_coupling(b, (0, 0.170, 0.155), (0, 0, 1), 0.030)
    inlet = out(0, WATER_RING[1], WATER_RING[0] + 0.018)
    b.pipe(mk.limp([(0, 0.170, 0.17), (0.0, 0.180, 0.34), (0.0, 0.265, 0.55), (0.0, 0.420, 0.700), (inlet[0], inlet[1] - 0.12, inlet[2] + 0.070), (inlet[0], inlet[1] - 0.015, inlet[2] + 0.009)], 0.034), 0.030, RUBBER, sides=12)
    mk.hose_coupling(b, (inlet[0], inlet[1] - 0.020, inlet[2] + 0.012), (0, C, -S), 0.030)
    air = out(*spot(AIR_RING[0], math.radians(-118), AIR_RING[1]))
    b.pipe(mk.limp([(-0.17, 0.155, 0.045), (-0.175, 0.215, 0.075), (-0.235, 0.265, 0.210), (-0.37, 0.380, 0.360), (air[0] - 0.02, air[1] - 0.10, air[2] - 0.02), air], 0.05), 0.013, RUBBER, sides=7)
    b.lathe((-0.17, 0.120, 0.045), (0, 1, 0), [(0.0, 0.0), (0.030, 0.0), (0.030, 0.014), (0.021, 0.018), (0.021, 0.044), (0.016, 0.050), (0.0, 0.050)], mk.BRASS, segments=10)  # its union on the yoke
    b.box((-arm - 0.085, 0.440, 0.0), (0.110, 0.260, 0.190), WHITE, bevel=0.010)
    b.box((-arm - 0.143, 0.440, 0.0), (0.008, 0.220, 0.150), CAST, bevel=0.002)
    b.pipe(mk.limp([(-arm - 0.085, 0.575, 0.0), (-arm - 0.085, 0.70, -0.05), out(-arm - 0.02, -0.20, 0.03), out(-BORE - 0.012, -0.12, 0.02)], 0.05), 0.011, RUBBER, sides=7)
    b.tube((-arm - 0.02, 0.440, 0.0), (-arm + 0.01, 0.440, 0.0), 0.030, CAST, sides=8)
    with tilted(b):
        duct(b)
        a = math.radians(-74)  # a sign and the type plate on the left flank
        for h0, h1, high, cell in ((0.045, 0.255, 0.048, "CarPaintPiste:plate2"),):
            top, low = a + high / 2 / (BORE + 0.017), a - high / 2 / (BORE + 0.017)
            b.card([spot(BORE + 0.0175, low, h0), spot(BORE + 0.0175, low, h1), spot(BORE + 0.0175, top, h1), spot(BORE + 0.0175, top, h0)], cell)
        for sx in (-1, 1):  # two handles behind to turn it by
            b.pipe([(sx * (BORE + 0.02), -0.20, -0.13), (sx * (BORE + 0.13), -0.26, -0.13), (sx * (BORE + 0.13), -0.40, -0.13), (sx * (BORE + 0.050), -0.43, -0.13)], 0.012, ALLOY, sides=8, bend=0.04)
    # A work lamp over the mouth, so that one sees at night what comes out.
    foot, lamp = out(0, 0.30, -BORE - 0.024), LAMP_AT
    b.pipe([foot, (0.0, foot[1] + 0.09, foot[2] + 0.010), lamp], 0.011, ALLOY, sides=8)
    b.lathe(lamp, (0, 0.10, 1), [(0.0, -0.060), (0.045, -0.052), (0.068, -0.022), (0.072, 0.012), (0.076, 0.018), (0.070, 0.026)], CAST, segments=20)
    b.lathe(lamp, (0, 0.10, 1), [(0.072, 0.024), (0.036, 0.034), (0.0, 0.037)], "Reflector", segments=20)
    if ice:
        rng = random.Random(77)
        # Spray freezes on the lower half of the mouth and hangs down from it; snow lies on top.
        for k in range(32):
            a = math.radians(98 + 164 * (k + rng.uniform(-0.3, 0.3)) / 31)
            p = out(*spot(WATER_RING[0] + rng.uniform(-0.012, 0.022), a, WATER_RING[1] - rng.uniform(0.0, 0.05)))
            long = rng.uniform(0.02, 0.15) * rng.uniform(0.6, 1.3) + 0.16 * max(0.0, wild(k * 0.35, 1.0, 5.0)) + 0.05 * abs(math.cos(a))
            b.tube((p[0], p[1] + 0.012, p[2]), (p[0] + rng.uniform(-0.006, 0.006), p[1] - long, p[2] + rng.uniform(-0.004, 0.010)), rng.uniform(0.006, 0.018), ICE, sides=6, radius_b=0.0015, caps=False)
        with tilted(b):
            for k in range(15):
                a = math.radians(96 + 168 * k / 14)
                b.rock(spot(WATER_RING[0] + 0.004, a, WATER_RING[1] - 0.012), 0.046 + 0.014 * wild(k * 0.8, 3.0, 2.0), ICE, 100 + k, squash=(1.0, 0.8, 1.0))

        def top(u, v):
            a, h = math.radians(-62 + 124 * u), -0.40 + 0.80 * v
            grow = BORE + 0.018 + 0.034 * max(0.0, (-0.33 - h) / 0.10)
            n = (math.sin(a), 0.0, -math.cos(a))
            x, y, z = out(*spot(grow, a, h))
            return (x, y, z), (n[0], -n[2] * C, n[2] * S)

        def deep(u, v):
            side = min(1.0, (1 - abs(2 * u - 1)) * 2.2)
            end = min(1.0, min(v, 1 - v) * 7)
            return ice * (side * (0.75 + 0.55 * wild(u * 3.0, v * 3.5, 6.0)) + 0.12 * wild(u * 11, v * 13, 3.0) - 0.75 * (1 - end) - 0.20)

        slope.snow_field(b, top, deep, 18, 16)
        for sx in (-1, 1):
            slope.snow_pad(b, *sorted((sx * 0.12, sx * (arm - 0.03))), -0.075, 0.070, 0.120, ice * 0.55, 3.0 + sx)


def wheel(b: Builder, x: float, y: float, z: float, r: float = 0.300):
    """A farm trailer's wheel: tyre, pressed disc, hub."""
    sx = 1 if x > 0 else -1
    b.lathe((x, y, z), (sx, 0, 0), [(r * 0.60, -0.060), (r * 0.74, -0.080), (r * 0.92, -0.078), (r * 0.985, -0.050), (r, 0.0), (r * 0.985, 0.050), (r * 0.92, 0.078), (r * 0.74, 0.080), (r * 0.60, 0.060), (r * 0.60, -0.060)], RUBBER, segments=36)
    b.lathe((x, y, z), (sx, 0, 0), [(0.0, -0.050), (r * 0.60, -0.050), (r * 0.615, 0.052), (r * 0.55, 0.050), (r * 0.52, 0.020), (r * 0.26, 0.032), (r * 0.20, 0.060), (0.0, 0.064)], WHITE, segments=30)
    for k in range(5):
        a = math.tau * k / 5
        lift.bolt(b, (x + sx * 0.028, y + r * 0.36 * math.cos(a), z + r * 0.36 * math.sin(a)), (sx, 0, 0), 0.012)


def jack(b: Builder, x: float, z: float, top: float = 0.80):
    """A screw jack that takes the weight off the wheels, with its foot plate and crank."""
    b.tube((x, 0.26, z), (x, top, z), 0.032, ALLOY, sides=14)
    b.tube((x, 0.02, z), (x, 0.28, z), 0.023, ALLOY, sides=12)
    b.lathe((x, 0, z), (0, 1, 0), [(0.0, -0.012), (0.095, -0.012), (0.095, 0.006), (0.040, 0.022), (0.030, 0.050), (0.0, 0.050)], CAST, segments=20)
    b.lathe((x, top, z), (0, 1, 0), [(0.036, -0.030), (0.036, 0.006), (0.012, 0.012), (0.012, 0.034), (0.0, 0.034)], CAST, segments=14)
    b.pipe([(x, top + 0.028, z), (x + 0.12, top + 0.028, z), (x + 0.12, top + 0.10, z)], 0.0075, ALLOY, sides=6)


def ring_seat(b: Builder, y: float):
    b.lathe((0, y, 0), (0, 1, 0), [(0.0, -0.045), (0.150, -0.045), (0.205, -0.030), (0.205, 0.0), (0.0, 0.0)], CAST, segments=32)


def carriage(b: Builder, snow: float = 0.0):
    """Two wheels, a drawbar and three jacks under a frame of square tube; on it the switch cabinet, the small compressor, the water valve. The pivot is the ground
    under the ring; hose and cable leave towards -Z and end where the hydrant's hose run begins."""
    y = 0.440
    for sx in (-1, 1):
        b.beam((sx * 0.340, y, 0.66), (sx * 0.340, y, -0.52), 0.070, 0.070, ALLOY, bevel=0.006)
        b.beam((sx * 0.340, y, -0.50), (sx * 0.045, y, -1.34), 0.070, 0.070, ALLOY, bevel=0.006)
        b.beam((sx * 0.340, y, 0.62), (sx * 0.640, y, 0.70), 0.060, 0.060, ALLOY, bevel=0.005)
        jack(b, sx * 0.670, 0.705)
        wheel(b, sx * 0.560, 0.300, -0.02)
        b.beam((sx * 0.375, y - 0.035, 0.12), (sx * 0.375, 0.300, -0.02), 0.050, 0.022, ALLOY, up=(1, 0, 0))
        b.beam((sx * 0.375, y - 0.035, -0.16), (sx * 0.375, 0.300, -0.02), 0.050, 0.022, ALLOY, up=(1, 0, 0))
    b.tube((-0.50, 0.300, -0.02), (0.50, 0.300, -0.02), 0.026, CAST, sides=12)
    for z in (0.625, 0.14, -0.14, -0.50):
        b.beam((-0.31, y, z), (0.31, y, z), 0.060, 0.060, ALLOY, bevel=0.005)
    b.beam((0, y, -1.30), (0, y, -1.66), 0.070, 0.070, ALLOY, bevel=0.006)
    b.torus((0, y, -1.72), (0, 1, 0), 0.046, 0.017, CAST, segments=20, sides=8)
    jack(b, 0.0, -1.16, 0.74)
    # The column under the ring; the water goes up inside.
    b.lathe((0, 0, 0), (0, 1, 0), [(0.0, y + 0.02), (0.170, y + 0.02), (0.170, y + 0.045), (0.095, y + 0.055), (0.090, CARRIAGE_RING - 0.040), (0.0, CARRIAGE_RING - 0.040)], ALLOY, segments=28)
    ring_seat(b, CARRIAGE_RING)
    # Behind: the switch cabinet with its door towards whoever comes along the hose.
    b.box((0, 0.715, -0.375), (0.560, 0.440, 0.270), WHITE, bevel=0.014)
    b.box((0, 0.722, -0.514), (0.480, 0.370, 0.012), ORANGE, bevel=0.004)
    b.box((0, 0.948, -0.390), (0.600, 0.022, 0.330), CAST, bevel=0.006)  # the rain lid
    for k, x in enumerate((-0.15, -0.075, 0.0)):
        b.tube((x, 0.815, -0.520), (x, 0.815, -0.536), 0.017, (mk.RED, ALLOY, ALLOY)[k], sides=12)
    b.box((0.150, 0.815, -0.526), (0.060, 0.090, 0.018), CAST, bevel=0.003)
    b.beam((0.150, 0.795, -0.542), (0.150, 0.850, -0.548), 0.016, 0.014, mk.RED)
    b.box((0.205, 0.700, -0.528), (0.022, 0.080, 0.020), CAST, bevel=0.003)
    # In front: the compressor on its tank.
    b.lathe((0, 0.575, 0.400), (1, 0, 0), [(0.0, -0.330), (0.060, -0.322), (0.095, -0.290), (0.105, -0.250), (0.105, 0.250), (0.095, 0.290), (0.060, 0.322), (0.0, 0.330)], ORANGE, segments=26)
    for sx in (-1, 1):
        b.box((sx * 0.200, 0.485, 0.400), (0.040, 0.050, 0.150), CAST, bevel=0.004)
    b.box((0, 0.690, 0.400), (0.500, 0.014, 0.200), CAST, bevel=0.003)
    b.lathe((0.130, 0.785, 0.400), (1, 0, 0), [(0.0, -0.110), (0.078, -0.110), (0.082, -0.095), (0.082, 0.090), (0.060, 0.110), (0.0, 0.110)], CAST, segments=20)
    b.box((-0.130, 0.745, 0.400), (0.130, 0.100, 0.130), CAST, bevel=0.012)
    for k in range(6):
        b.box((-0.130, 0.805 + 0.016 * k, 0.400), (0.120, 0.006, 0.120), ALLOY)
    b.tube((-0.130, 0.795, 0.400), (-0.130, 0.905, 0.400), 0.042, CAST, sides=14)
    b.pipe([(-0.130, 0.890, 0.460), (-0.130, 0.890, 0.520), (-0.240, 0.780, 0.520), (-0.240, 0.640, 0.450)], 0.010, ALLOY, sides=7, bend=0.03)
    b.pipe(mk.limp([(0.250, 0.660, 0.36), (0.280, 0.700, 0.26), (0.180, 0.830, 0.16), (0.080, 0.870, 0.075)], 0.05), 0.012, RUBBER, sides=7)
    # Water: hose, coupling, valve and strainer, then into the column.
    ground = mk.HOSE + 0.004
    mk.gate_valve(b, (0.170, 0.300, -0.700), (0, 0, 1), (0, 1, 0), 0.034, 0.070)
    b.pipe([(0.170, 0.300, -0.63), (0.170, 0.300, -0.20), (0.0, 0.300, -0.10), (0.0, y + 0.03, 0.0)], 0.034, ALLOY, sides=12, bend=0.07)
    b.tube((0.170, 0.300, -0.50), (0.170, 0.185, -0.39), 0.046, CAST, sides=14)  # the strainer's leg
    b.beam((0.170, 0.330, -0.50), (0.170, y - 0.02, -0.50), 0.040, 0.012, ALLOY, up=(1, 0, 0))
    mk.gauge(b, (0.245, 0.395, -0.60), (0.3, 0, -1))
    b.pipe([(0.170, 0.320, -0.58), (0.245, 0.320, -0.58), (0.245, 0.355, -0.60)], 0.007, ALLOY, sides=6)
    mk.hose_coupling(b, (0.170, 0.300, -0.825), (0, 0, 1))
    mk.hose(b, [(0.170, 0.300, -0.80), (0.170, 0.285, -0.98), (0.180, ground + 0.10, -1.24), (0.200, ground, -1.46), (0.215, ground, -1.85), (0.172, ground, -2.30), (0.170, ground, -2.42)], material=mk.CANVAS, seed=6.0)
    mk.hose_coupling(b, (0.170, ground, -2.44), (0, 0, 1))
    cable = 0.016
    b.pipe(mk.limp([(-0.120, 0.505, -0.40), (-0.130, 0.360, -0.56), (-0.150, 0.110, -0.74), (-0.190, cable, -0.98), (-0.260, cable, -1.45), (-0.130, cable, -1.95), (-0.170, cable, -2.44)], 0.07, 0.03, 9.0), 0.0145, RUBBER, sides=8)
    if snow:
        slope.snow_on(b, -0.285, 0.285, -0.545, -0.235, 0.960, snow, 2.0, bare=0.05)
        for k, (x, z) in enumerate(((-0.670, 0.705), (0.670, 0.705), (0.0, -1.16))):
            slope.snow_mound(b, x, z, 0.27, 0.25, 0.10, 3.0 + k, below=0.30)
        for sx in (-1, 1):
            slope.snow_mound(b, sx * 0.560, -0.05, 0.27, 0.48, 0.17, 8.0 + sx, below=0.30)
        slope.snow_mound(b, 0.17, -1.62, 0.36, 0.30, 0.10, 12.0, below=0.30)
        slope.snow_clods(b, random.Random(5), 0.0, 0.95, 0.75, 8, 0.030)


def tower(b: Builder, snow: float = 0.0):
    """A steel tube on a concrete foot that lifts the head over the piste's edge, so that the drops have longer to freeze: ladder, a place to stand, cabinet, riser and valve."""
    top = TOWER_RING
    b.box((0, (0.10 - 0.44) / 2, 0), (1.05, 0.54, 1.05), lift.CONCRETE, bevel=0.018)  # cast in a frame of boards: straight, its edges broken
    b.lathe((0, 0.10, 0), (0, 1, 0), [(0.0, 0.0), (0.330, 0.0), (0.330, 0.026), (0.175, 0.028), (0.170, 0.06), (0.150, top - 0.17), (0.0, top - 0.17)], ALLOY, segments=32)
    for k in range(8):
        a = math.tau * (k + 0.5) / 8
        c, s = math.cos(a), math.sin(a)
        lift.bolt(b, (0.275 * c, 0.126, 0.275 * s), (0, 1, 0), 0.026, height=0.030)
        a = math.tau * k / 8
        c, s = math.cos(a), math.sin(a)
        b.plate([(0.162 * c, 0.126, 0.162 * s), (0.315 * c, 0.126, 0.315 * s), (0.315 * c, 0.150, 0.315 * s), (0.162 * c, 0.330, 0.162 * s)], (-s, 0, c), 0.010, ALLOY)
    b.lathe((0, top - 0.09, 0), (0, 1, 0), [(0.150, -0.030), (0.235, -0.030), (0.235, -0.006), (0.150, -0.006)], ALLOY, segments=28)
    b.tube((0, top - 0.10, 0), (0, top - 0.03, 0), 0.140, CAST, sides=24)
    ring_seat(b, top)
    # Where one stands to clear the nozzles: a grating behind the column, with a rail and a ladder up to it.
    floor, back = top - 1.12, -1.10
    for sx in (-1, 1):
        b.beam((sx * 0.440, floor - 0.040, -0.14), (sx * 0.440, floor - 0.040, back), 0.045, 0.070, ALLOY, bevel=0.004)
        b.beam((sx * 0.120, floor - 0.72, -0.09), (sx * 0.420, floor - 0.070, -0.84), 0.050, 0.050, ALLOY, bevel=0.004)
    b.beam((-0.440, floor - 0.040, -0.17), (0.440, floor - 0.040, -0.17), 0.045, 0.070, ALLOY, bevel=0.004)
    b.beam((-0.440, floor - 0.040, back + 0.02), (0.440, floor - 0.040, back + 0.02), 0.045, 0.070, ALLOY, bevel=0.004)
    b.lathe((0, floor - 0.04, 0), (0, 1, 0), [(0.150, -0.045), (0.185, -0.045), (0.185, 0.045), (0.150, 0.045)], CAST, segments=26)
    b.beam((0, floor - 0.040, -0.17), (0, floor - 0.040, -0.19), 0.300, 0.080, ALLOY)
    bars = 22
    for k in range(bars):  # the grating is open, so that snow falls through
        z = -0.215 + (back + 0.075 + 0.215) * k / (bars - 1)
        if k < 13:
            b.box((0, floor + 0.006, z), (0.880, 0.026, 0.007), ALLOY)
        else:
            b.box((-0.215, floor + 0.006, z), (0.450, 0.026, 0.007), ALLOY)  # the ladder's hatch is on the right
    b.beam((0.015, floor - 0.040, back + 0.02), (0.015, floor - 0.040, -0.70), 0.035, 0.050, ALLOY)
    for x in (-0.42, -0.21, 0.0, 0.21, 0.42):
        end = -0.70 if x > 0.1 else back + 0.04
        b.box((x, floor + 0.006, (-0.19 + end) / 2), (0.007, 0.024, abs(end + 0.19)), ALLOY)
    lift.railing(b, [(0.440, floor, -0.20), (0.440, floor, back), (-0.440, floor, back), (-0.440, floor, -0.20)], 1.0, ALLOY)
    x, z = 0.225, -0.955
    for sx in (-1, 1):
        b.box((x + sx * 0.170, (floor - 0.12) / 2, z), (0.014, floor + 0.08, 0.050), ALLOY)
    for k in range(int(floor / 0.28)):
        b.tube((x - 0.170, 0.24 + 0.28 * k, z), (x + 0.170, 0.24 + 0.28 * k, z), 0.012, ALLOY, sides=6, caps=False)
    for h in (0.80, 1.64):  # stays to the column
        b.beam((0.060, h, -0.12), (x - 0.160, h, z), 0.040, 0.012, ALLOY, up=(0, 1, 0))
    # On the piste's side nothing sticks out: cabinet and riser are left and right of the column.
    b.box((-0.335, 1.240, 0.0), (0.260, 0.560, 0.360), WHITE, bevel=0.014)
    b.box((-0.470, 1.240, 0.0), (0.012, 0.480, 0.290), ORANGE, bevel=0.004)
    b.box((-0.340, 1.530, 0.0), (0.310, 0.022, 0.410), CAST, bevel=0.006)
    b.box((-0.482, 1.240, -0.105), (0.018, 0.080, 0.022), CAST, bevel=0.003)
    for h in (1.06, 1.42):
        b.box((-0.180, h, 0.0), (0.070, 0.050, 0.200), CAST, bevel=0.004)
    b.pipe([(-0.300, 0.965, 0.05), (-0.300, 0.420, 0.05), (-0.300, 0.020, 0.05)], 0.021, ALLOY, sides=8)
    b.pipe([(-0.300, 1.52, -0.08), (-0.300, 1.62, -0.08), (-0.165, 1.70, -0.03), (-0.160, top - 0.30, -0.03), (-0.13, top - 0.12, -0.02)], 0.012, RUBBER, sides=7, bend=0.05)
    b.pipe([(0.260, 0.02, 0.0), (0.260, 0.46, 0.0)], 0.034, ALLOY, sides=12)
    mk.gate_valve(b, (0.260, 0.530, 0.0), (0, 1, 0), (1, 0, 0), 0.034, 0.080)
    b.pipe([(0.260, 0.60, 0.0), (0.260, top - 0.42, 0.0), (0.12, top - 0.26, 0.0)], 0.034, ALLOY, sides=12, bend=0.08)
    for h in (1.10, 2.00, 2.75):
        b.box((0.200, h, 0.0), (0.110, 0.034, 0.030), CAST, bevel=0.003)
        b.lathe((0.260, h, 0.0), (0, 1, 0), [(0.034, -0.018), (0.041, -0.018), (0.041, 0.018), (0.034, 0.018)], CAST, segments=14)
    if snow:
        slope.snow_mound(b, 0.05, 0.05, 1.05, 0.98, 0.26, 5.0, below=0.44)
        slope.snow_on(b, -0.455, 0.455, -0.455, 0.455, 0.100, snow * 1.2, 9.0, bare=0.10,  # inside the rim: over the edge it would make a straight block look bent
                       foot=lambda x, z: max(0.0, 1 - math.hypot(x, z) / 0.5), cell=0.055)
        slope.snow_on(b, -0.480, -0.195, -0.195, 0.195, 1.542, snow, 4.0, bare=0.05)
        slope.snow_on(b, -0.415, 0.010, -0.95, -0.25, floor + 0.018, snow * 0.8, 7.0, bare=0.45)


CARRIERS = {"carriage": (carriage, CARRIAGE_RING), "tower": (tower, TOWER_RING)}


def gun(b: Builder, carrier: str = "carriage", turn: float = 0.0, snow: float = 0.0):
    """Head and carrier together, for looking at."""
    part, y = CARRIERS[carrier]
    part(b, snow)
    b.push((0, y, 0), turn)
    head(b, snow)
    b.push_axes(FAN_AT, (1, 0, 0), (0, C, -S))
    blades(b)
    b.pop()
    b.pop()
