"""The piste machine of about 1979 with a blade in front and a tiller behind (#2353).

How the parts work, their measures and where they are shown: OloEditor/KestrelProject/docs/content/reference/piste-machine-1979.md. Proportions and way of building follow photographs of machines of
the 1970s, measured with the camera solved from the picture; the tiller follows the drawings of a patent filed in 1980. The design is our own (D-009): face, colours, lamps,
deck and lettering follow no maker.

The cab is a pressed body like the cars' (kestrel_shell): two solids melted together, with doors, windows in rubber and a gutter drawn on them. Everything else is built from
plates, tubes and profiles.

Frame: engine space in metres, +Y up, the machine drives towards +Z, its pivot is the ground under the middle of the tracks. Blade and tiller are parts of their own; their
pivots are on the ground under the joint they are lifted by.
"""

from __future__ import annotations

import math
import random

import bmesh
import numpy as np

import kestrel_lift_kit as lift
import kestrel_modern_sheets  # noqa: F401  (adds TrimModern)
import kestrel_slope_kit as slope
import kestrel_vehicle_kit as kit
from kestrel_art import Builder, to_blender
from kestrel_load_kit import bar
from kestrel_shell import Faces, Field, Leg, Solid, Spline, flat, flowing, rounded, unit
from kestrel_snow import wild

PAINT = "Piste"  # kestrel_vehicle_sheets.WORK
ORANGE, CAST = "TrimModern:plasticOrange", "TrimModern:cast"
FRAME = "TrimModern:vinyl"  # satin black
ALLOY, STEEL, RUBBER = "Aluminium", "TrimVehicle:steel", "TrimVehicle:rubber"
BELT, BRIGHT = "TrimVehicle:rubber", "TrimVehicle:chrome"

TRACK_IN, TRACK_OUT = 0.45, 1.95  # from the middle: 3.90 m over both tracks
MID = (TRACK_IN + TRACK_OUT) / 2
WHEEL, AXLE = 0.300, 0.400  # the road wheels' radius and the height of their axles
SPROCKET, IDLER = (-1.555, 0.455, 0.300), (1.555, 0.440, 0.300)  # (z, y, radius)
ROAD = (-0.96, -0.32, 0.32, 0.96)
LANES = (-0.52, -0.27)  # the tyres' places from the track's middle: near the hull, so that they are deep in the shadow of the track
BAR = 0.125  # from bar to bar
SILL = 0.965  # the body's lower edge: a hand over the bars that come back on top
BLADE_AT, TILLER_AT = 2.36, -2.05  # the joints along Z
BLADE_JOINT, TILLER_JOINT = 0.36, 0.86  # and their heights
BLADE_HALF, BLADE_WING = 1.30, 0.86  # the blade's middle part to each side, and its wings
TILLER_HALF = 2.06
SHAFT_AT = (0.225, -1.02)  # the tiller's shaft: height, distance behind the joint
# The lifting rams' pins: (x, y, z) on the machine, and on the tool in the tool's own frame.
BLADE_RAMS = ((0.150, 0.840, 2.400), (0.235, 0.415, 0.800))
TILLER_RAMS = ((0.170, 0.560, -1.990), (0.240, 0.620, -0.720))


# --- the tracks ------------------------------------------------------------------------------------


def track_line():
    """The belts' inner face in (z, y), evenly spaced by one bar, with outward normals: round both end wheels, flat below, and on its way back resting on every tyre and
    hanging through between them."""
    top = [(IDLER[0], IDLER[1] + WHEEL), *((z, AXLE + WHEEL) for z in reversed(ROAD)), (SPROCKET[0], SPROCKET[1] + SPROCKET[2])]
    line = []
    for (z0, y0), (z1, y1) in zip(top, top[1:]):
        n = 24
        for k in range(n):
            u = k / n
            line.append((z0 + (z1 - z0) * u, y0 + (y1 - y0) * u - 0.034 * math.sin(math.pi * u) ** 2))
    low = AXLE - WHEEL
    for (zc, yc, r), a0, a1 in ((SPROCKET, 90, 262), (IDLER, 278, 450)):
        if zc > 0:  # along the ground to the front
            z0, y0 = line[-1]
            z1, y1 = zc + r * math.cos(math.radians(a0)), yc + r * math.sin(math.radians(a0))
            for k in range(1, 80):
                u = k / 80
                line.append((z0 + (z1 - z0) * u, max(low, min(y0, y1) - 0.10 * min(u, 1 - u) * 4)))
        for k in range(49):
            a = math.radians(a0 + (a1 - a0) * k / 48)
            line.append((zc + r * math.cos(a), yc + r * math.sin(a)))
    along = [0.0]
    ring = [*line, line[0]]
    for p, q in zip(ring, ring[1:]):
        along.append(along[-1] + math.dist(p, q))
    count = round(along[-1] / BAR)
    out = []
    for k in range(count):
        s = along[-1] * k / count
        i = max(j for j in range(len(along) - 1) if along[j] <= s)
        t = (s - along[i]) / max(along[i + 1] - along[i], 1e-9)
        out.append(tuple(a + (c - a) * t for a, c in zip(ring[i], ring[i + 1])))
    out = out[::-1]  # clockwise seen from +X, as the normals below want it
    normals = []
    for k in range(count):
        (z0, y0), (z1, y1) = out[k - 1], out[(k + 1) % count]
        d = math.hypot(z1 - z0, y1 - y0)
        normals.append((-(y1 - y0) / d, (z1 - z0) / d))
    cz, cy = sum(p[0] for p in out) / count, sum(p[1] for p in out) / count
    if sum((z - cz) * nz + (y - cy) * ny for (z, y), (nz, ny) in zip(out, normals)) < 0:
        normals = [(-a, -c) for a, c in normals]
    return out, normals


def link(b: Builder, turn: int = 0):
    """One bar's length of track, for the machine's left side (+X): five belts, across them outside an aluminium profile with a broad slanting blade, inside a flat steel,
    both held by bolts and clips. Its frame: x from the track's middle, +Y out of the track, z along it; the pivot is the belts' inner face."""
    half = (TRACK_OUT - TRACK_IN) / 2
    lanes = [-half + 0.11 + (2 * half - 0.22) * k / 4 for k in range(5)]
    h = BAR / 2 + 0.002
    for x in lanes:  # a belt: its flat sides and its two edges
        for ring in ([(-0.1, 0.014, h), (0.1, 0.014, h), (0.1, 0.014, -h), (-0.1, 0.014, -h)], [(-0.1, 0.0, -h), (0.1, 0.0, -h), (0.1, 0.0, h), (-0.1, 0.0, h)],
                     [(0.1, 0.0, h), (0.1, 0.0, -h), (0.1, 0.014, -h), (0.1, 0.014, h)], [(-0.1, 0.0, -h), (-0.1, 0.0, h), (-0.1, 0.014, h), (-0.1, 0.014, -h)]):
            b.poly([(x + p, q, r) for p, q, r in ring], BELT)
    b.box((0, 0.025, 0), (2 * half, 0.022, 0.036), ALLOY)  # the profile's foot, a small square tube as long as the track is wide
    # Its blade: a broad flange that leans, its ends cut slanting so that they do not catch.
    e = half - 0.055
    lean, tall = (0.080, 0.058), 0.0045
    outline = [(-e, 0.0), (e, 0.0), (e - 0.015, 0.40), (e - 0.17, 1.0), (-e + 0.17, 1.0), (-e + 0.015, 0.40)]
    b.plate([(x, 0.036 + lean[1] * t, 0.010 - lean[0] * t) for x, t in outline], (0, lean[0], lean[1]), tall, ALLOY)
    b.box((0, -0.004, 0), (2 * half - 0.05, 0.008, 0.034), FRAME)  # the flat steel inside
    for k, x in enumerate(lanes):
        b.tube((x - 0.055, -0.007, 0), (x - 0.055, -0.021, 0), 0.011, BRIGHT, sides=5)
        b.tube((x + 0.055, -0.007, 0), (x + 0.055, -0.021, 0), 0.011, BRIGHT, sides=5)
        if k % 2 == turn % 2:  # a clip outside
            b.plate([(x, 0.036, 0.026), (x, 0.036, -0.012), (x, 0.074, -0.026)], (1, 0, 0), 0.028, ALLOY)
    for x in (LANES[0] + 0.13, LANES[1] + 0.13):  # upright guides beside the tyres
        b.plate([(x, 0.0, -0.016), (x, 0.0, 0.016), (x + 0.020, -0.085, 0.010), (x + 0.020, -0.085, -0.010)], (1, 0, 0), 0.010, BRIGHT)


def tracks(b: Builder, snow: float = 0.0):
    """Both tracks standing still: a link at every place of track_line()."""
    line, normals = track_line()
    n = len(line)
    for sx in (-1, 1):
        for k, ((z, y), (nz, ny)) in enumerate(zip(line, normals)):
            b.push_axes((sx * MID, y, z), (sx, 0, 0), (0, ny, nz))
            link(b)
            b.pop()
        if snow:
            rng = random.Random(7 + sx)
            for k, ((z, y), (nz, ny)) in enumerate(zip(line, normals)):
                if rng.random() < 0.55:  # snow pressed between the bars
                    zz, yy = z + (line[(k + 1) % n][0] - z) / 2, y + (line[(k + 1) % n][1] - y) / 2
                    x0 = rng.uniform(TRACK_IN + 0.05, TRACK_OUT - 0.6)
                    b.push_axes((0, yy + ny * 0.014, zz + nz * 0.014), (1, 0, 0), (0, ny, nz))
                    wide, high = rng.uniform(0.25, 0.60), rng.uniform(0.012, 0.030)
                    b.box((sx * (x0 + wide / 2), high / 2, 0), (wide, high, BAR - 0.050), "SnowWorked", bevel=0.008)
                    b.pop()


# What turns, each with its pivot in the middle of its axle and its axle along X.


def wheel(b: Builder):
    """A road wheel: tyre and pressed disc with its nuts."""
    r = WHEEL
    b.lathe((0, 0, 0), (1, 0, 0), [(0.165, -0.075), (0.215, -0.092), (r - 0.030, -0.088), (r - 0.006, -0.066), (r, -0.030), (r, 0.030), (r - 0.006, 0.066), (r - 0.030, 0.088), (0.215, 0.092), (0.165, 0.075), (0.165, -0.075)], RUBBER, segments=28)
    b.lathe((0, 0, 0), (1, 0, 0), [(0.0, -0.030), (0.055, -0.045), (0.120, -0.020), (0.168, -0.055), (0.168, 0.055), (0.120, 0.020), (0.055, 0.045), (0.0, 0.030)], FRAME, segments=20)
    for sx in (-1, 1):
        for k in range(5):
            a = math.tau * k / 5
            b.tube((sx * 0.024, 0.088 * math.cos(a), 0.088 * math.sin(a)), (sx * 0.046, 0.088 * math.cos(a), 0.088 * math.sin(a)), 0.011, STEEL, sides=6)


def drive_wheel(b: Builder):
    """The toothed drive of one track: three discs on a shaft; their teeth reach through between the belts. The pivot is in the middle of the track."""
    r = SPROCKET[2]
    b.tube((-0.70, 0, 0), (0.26, 0, 0), 0.055, FRAME, sides=14)
    for x in (-0.48, -0.16, 0.16):
        b.lathe((x, 0, 0), (1, 0, 0), [(0.055, -0.016), (r - 0.035, -0.016), (r - 0.035, 0.016), (0.055, 0.016), (0.055, -0.016)], FRAME, segments=30)
        for t in range(15):
            a = math.tau * t / 15
            c, s = math.cos(a), math.sin(a)
            b.beam((x, (r - 0.050) * s, (r - 0.050) * c), (x, (r - 0.004) * s, (r - 0.004) * c), 0.050, 0.034, STEEL, up=(0, c, -s))


def idler(b: Builder):
    """The two front wheels of one track on their shaft. The pivot is in the middle of the track."""
    b.tube((-0.70, 0, 0), (0.05, 0, 0), 0.045, FRAME, sides=12)  # past the track's middle, where its pivot is
    for x in LANES:
        b.push((x, 0, 0))
        wheel(b)
        b.pop()


def turning(b: Builder):
    """Wheels, drives and idlers at their places."""
    for sx in (-1, 1):
        for z in ROAD:
            for x in LANES:
                b.push((sx * (MID + x), AXLE, z))
                wheel(b)
                b.pop()
        for part, (z, y, _) in ((drive_wheel, SPROCKET), (idler, IDLER)):
            b.push((sx * MID, y, z), 0.0 if sx > 0 else 180.0)
            part(b)
            b.pop()


def ram(b: Builder, a, c, bore: float = 0.045, rod: float = 0.022, share: float = 0.58):
    """A hydraulic ram between two pins: barrel, gland, bright rod, its two eyes, and the two hose stubs."""
    at = lambda t: tuple(p + (q - p) * t for p, q in zip(a, c))  # noqa: E731
    b.tube(a, at(share), bore, FRAME, sides=16)
    b.tube(at(share - 0.03), at(share + 0.03), bore + 0.009, FRAME, sides=16)
    b.tube(at(share), c, rod, BRIGHT, sides=12)
    for p in (a, c):
        b.tube((p[0] - 0.052, p[1], p[2]), (p[0] + 0.052, p[1], p[2]), 0.034, FRAME, sides=14)
        b.tube((p[0] - 0.062, p[1], p[2]), (p[0] + 0.062, p[1], p[2]), 0.016, STEEL, sides=8)
    for t in (0.10, share - 0.07):
        p = at(t)
        b.tube(p, (p[0], p[1] + bore + 0.022, p[2]), 0.012, STEEL, sides=6)


def ram_barrel(b: Builder, long: float = 0.52):
    """A lifting ram's barrel: the pivot is its pin, it lies along +Z."""
    b.tube((0, 0, 0), (0, 0, long), 0.046, FRAME, sides=16)
    b.tube((0, 0, long - 0.03), (0, 0, long + 0.02), 0.055, FRAME, sides=16)
    b.tube((-0.052, 0, 0), (0.052, 0, 0), 0.036, FRAME, sides=14)
    b.tube((-0.064, 0, 0), (0.064, 0, 0), 0.017, STEEL, sides=8)
    for z in (0.07, long - 0.07):
        b.tube((0, 0, z), (0, 0.070, z), 0.012, STEEL, sides=6)


def ram_rod(b: Builder, long: float = 0.52):
    """Its rod: the pivot is the pin at its far end, it lies along -Z, into the barrel."""
    b.tube((0, 0, 0), (0, 0, -long), 0.023, BRIGHT, sides=12)
    b.box((0, 0, -0.035), (0.050, 0.060, 0.075), FRAME, bevel=0.006)
    b.tube((-0.052, 0, 0), (0.052, 0, 0), 0.034, FRAME, sides=14)
    b.tube((-0.064, 0, 0), (0.064, 0, 0), 0.017, STEEL, sides=8)


def aimed(b: Builder, part, at, to, *args):
    """A part that lies along +Z put at `at` and turned towards `to`."""
    d = [q - p for p, q in zip(at, to)]
    n = math.sqrt(sum(v * v for v in d))
    z = [v / n for v in d]
    x = (z[2] / math.hypot(z[0], z[2]), 0.0, -z[0] / math.hypot(z[0], z[2]))
    y = (z[1] * x[2] - z[2] * x[1], z[2] * x[0] - z[0] * x[2], z[0] * x[1] - z[1] * x[0])
    b.push_axes(at, x, y)
    part(b, *args)
    b.pop()


def rams(b: Builder, pins, tool_at: float):
    """A pair of lifting rams between machine and tool, the tool down."""
    (x0, y0, z0), (x1, y1, z1) = pins
    for sx in (-1, 1):
        a, c = (sx * x0, y0, z0), (sx * x1, y1, tool_at + z1)
        aimed(b, ram_barrel, a, c, math.dist(a, c) * 0.56)
        aimed(b, lambda q: ram_rod(q, math.dist(a, c) * 0.52), c, tuple(2 * v - w for v, w in zip(c, a)))  # noqa: B023


# --- hull and what hangs on it -----------------------------------------------------------------------


def slab(b: Builder, side, half: float, material: str, bevel: float = 0.012):
    """A part from its outline seen from the side, ((z, y), ...), as wide as twice `half`."""
    b.plate([(-half, y, z) for z, y in side], (1, 0, 0), 2 * half, material, bevel=bevel)


def running_gear(b: Builder):
    """The hull between the tracks and what carries the wheels: axles on swing arms, hydraulic motors behind, tensioning screws in front."""
    slab(b, [(-1.96, 0.50), (-1.78, 0.34), (1.84, 0.34), (2.02, 0.50), (2.02, SILL - 0.02), (-1.96, SILL - 0.02)], 0.37, FRAME)
    b.box((0, SILL - 0.022, 0.42), (2.24, 0.036, 3.70), FRAME, bevel=0.004)  # the body's floor, dark from below
    for z in (-1.30, -0.50, 0.30, 1.10, 1.90):
        b.box((0, SILL - 0.062, z), (2.10, 0.060, 0.070), FRAME)
    for sx in (-1, 1):
        for z in ROAD:
            b.tube((sx * 0.36, AXLE, z), (sx * (MID + LANES[1] + 0.05), AXLE, z), 0.028, FRAME, sides=10)
            b.beam((sx * 0.40, AXLE, z), (sx * 0.40, 0.60, z + 0.24), 0.090, 0.046, FRAME, up=(0, 0, 1), bevel=0.006)
        z, y, _ = SPROCKET
        b.lathe((sx * 0.37, y, z), (sx, 0, 0), [(0.0, -0.02), (0.170, -0.02), (0.170, 0.05), (0.120, 0.08), (0.0, 0.08)], FRAME, segments=22)
        z, y, _ = IDLER
        b.tube((sx * 0.41, y, z - 0.05), (sx * 0.41, y - 0.02, z - 0.40), 0.030, STEEL, sides=10)


def linkage(b: Builder):
    """What carries the blade: a frame of thick plates under the nose with the ears for arms and rams, and the couplings of the hoses."""
    for sx in (-1, 1):
        b.plate([(sx * 0.355, 0.24, 1.96), (sx * 0.355, 0.24, 2.30), (sx * 0.355, 0.34, 2.46), (sx * 0.355, 0.46, 2.45), (sx * 0.355, 0.94, 2.20), (sx * 0.355, 0.94, 1.96)], (sx, 0, 0), 0.030, FRAME, bevel=0.003)
        b.plate([(sx * 0.230, 0.26, 2.14), (sx * 0.230, 0.30, 2.42), (sx * 0.230, 0.44, 2.42), (sx * 0.230, 0.52, 2.14)], (sx, 0, 0), 0.022, FRAME, bevel=0.003)
        b.tube((sx * 0.215, BLADE_JOINT, BLADE_AT), (sx * 0.405, BLADE_JOINT, BLADE_AT), 0.026, STEEL, sides=12)
        x, y, z = BLADE_RAMS[0]
        for off in (-0.066, 0.048):
            b.plate([(sx * x + off, y - 0.06, 2.20), (sx * x + off, y - 0.05, z + 0.02), (sx * x + off, y + 0.03, z + 0.05), (sx * x + off, y + 0.06, z), (sx * x + off, y + 0.07, 2.20)], (1, 0, 0), 0.018, FRAME)
    b.box((0, 0.845, 2.165), (0.71, 0.150, 0.110), FRAME, bevel=0.008)
    b.box((0, 0.300, 2.120), (0.71, 0.110, 0.140), FRAME, bevel=0.008)
    b.box((0, 0.640, 2.040), (0.71, 0.300, 0.030), FRAME)
    b.box((0, 0.690, 2.150), (0.40, 0.060, 0.050), FRAME, bevel=0.004)
    for k in range(6):
        b.tube((-0.15 + 0.06 * k, 0.690, 2.170), (-0.15 + 0.06 * k, 0.690, 2.215), 0.015, STEEL, sides=6)


def rear_hitch(b: Builder):
    """Ears behind for the tiller's arms and rams, and its hose couplings."""
    j, z = TILLER_JOINT, TILLER_AT
    for sx in (-1, 1):
        for off in (-0.055, 0.037):
            b.plate([(sx * 0.300 + off, j - 0.10, -1.93), (sx * 0.300 + off, j + 0.08, -1.93), (sx * 0.300 + off, j + 0.055, z - 0.02), (sx * 0.300 + off, j - 0.02, z - 0.055), (sx * 0.300 + off, j - 0.08, z)], (1, 0, 0), 0.018, FRAME)
        x, y, zz = TILLER_RAMS[0]
        for off in (-0.068, 0.050):
            b.plate([(sx * x + off, y - 0.08, -1.90), (sx * x + off, y + 0.08, -1.94), (sx * x + off, y + 0.045, zz - 0.04), (sx * x + off, y - 0.045, zz - 0.04)], (1, 0, 0), 0.018, FRAME)
    for k in range(4):
        b.tube((-0.12 + 0.08 * k, 0.800, -1.94), (-0.12 + 0.08 * k, 0.800, -1.99), 0.015, STEEL, sides=6)


# --- the body: a pressed cab with a short nose -------------------------------------------------------

BOX = dict(axis=(1.15, 1.62), height=1.36, radius=0.55, far=3.6)
CAB_REAR = 0.70
RUBBER_SEAL = [Leg((-0.0150, 0), (-0.0125, 0.0055), "rubber", (-1, 0.3), (-0.6, 0.8)), Leg((-0.0125, 0.0055), (-0.0045, 0.0080), "rubber", (-0.6, 0.8), (0.1, 1)), Leg((-0.0045, 0.0080), (0.0110, -0.0090), "rubber", (0.1, 1), (0.8, 0.6))]
SEAL_AT = (-0.0150, 0.0110)
DOOR = [(1.930, 1.015, 0.050), (0.850, 1.015, 0.050), (0.850, 2.285, 0.090), (1.690, 2.285, 0.120), (1.930, 1.700, 0.300)]
FACE = (1.150, 1.505)  # the grille's mouth in the nose, from y to y
LAMP = (0.845, 1.330, 0.112)  # the round headlamps outside it: x, y, radius


def form(nose: bool = True) -> Field:
    """The body; without its nose it is what the cab's lining follows."""
    cab = Solid(
        top=Spline((0.4, 2.400), (0.9, 2.462), (1.35, 2.478), (1.8, 2.450), (2.1, 2.400)), waist=flat(1.45), base=flat(0.30), half=Spline((0.5, 1.165), (1.2, 1.180), (2.1, 1.172)),
        front=Spline((0.9, 2.050), (1.4, 2.085), (1.72, 2.030), (2.30, 1.785), (2.5, 1.690)), back=Spline((0.9, CAB_REAR), (1.7, CAB_REAR), (2.4, CAB_REAR + 0.060)),
        middle=1.32, side=18.0, up=8.0, down=16.0, nose=20.0, tail=20.0, taper=0.085)
    if not nose:
        return Field(cab)
    front = Solid(
        top=Spline((0.6, 1.730), (1.6, 1.728), (2.0, 1.706), (2.2, 1.670), (2.42, 1.610)), waist=flat(1.30), base=flat(0.30), half=Spline((0.6, 1.040), (1.6, 1.090), (2.0, 1.166), (2.42, 1.160)),
        front=Spline((0.9, 2.376), (1.2, 2.386), (1.45, 2.376), (1.62, 2.352), (1.75, 2.325)), back=flat(1.0), middle=1.75, side=22.0, up=12.0, down=16.0, nose=20.0, blend=0.030)
    return Field(cab, front)


def openings(s: kit.BodyShell) -> dict:
    return {
        "door glass": (s.side([(1.812, 1.735, 0.035), (0.925, 1.735, 0.035), (0.925, 2.238, 0.045), (1.625, 2.238, 0.050)]), True, None),
        "screen": (s.pane("front", 1.768, 2.282, 1.085, 1.005, 0.060, (0.006, 0.016)), False, (0, 2.0, 1.9)),
        "backlight": (s.pane("rear", 1.780, 2.235, 0.860, 0.820, 0.060, (0.004, 0.010)), False, (0, 2.0, CAB_REAR)),
    }


def skin() -> tuple[kit.BodyShell, Faces]:
    s = kit.BodyShell(form(), chord=0.0015, sizes=(0.015, 0.240), turn=0.280, **BOX)
    s.splash = -0.4  # it never drives on a wet road
    rear, front = s.ends
    s.curve("lower edge", s.lift("around", [(x, SILL) for x in np.linspace(front, rear, 600)]), kit.EDGE, kit.EDGE_AT, closed=False, inside=(0.5, 0.1, 1.5), chord=0.0015)
    gutter = [Leg((-0.0170, 0), (-0.0165, 0.0130), "paint", (-1, 0.1), (-1, 0.1)), Leg((-0.0165, 0.0130), (-0.0110, 0.0175), "paint", (-0.6, 0.8), (0.2, 1)), Leg((-0.0110, 0.0175), (-0.0050, 0.0040), "paint", (1, 0.2), (1, 0.3)), Leg((-0.0050, 0.0040), (0.0060, 0), "second", (0.2, 1), (0, 1))]
    s.curve("gutter", s.lift("around", [(x, 2.345) for x in np.linspace(front, rear, 600)]), gutter, -0.0170, 0.0060, closed=False, inside=(0, 2.6, 1.3), chord=0.0015)
    s.curve("door", s.side(DOOR), kit.GAP, *kit.GAP_AT)
    for name, (line, closed, inside) in openings(s).items():
        s.curve(name, line, RUBBER_SEAL, *SEAL_AT, closed=closed, inside=inside, chord=0.0011)
    # The face, our own: a mouth that widens downwards in a rolled white frame, a round lamp to each side.
    frame = [Leg((-0.0340, 0), (-0.0310, 0.0090), "second", (-1, 0.2), (-0.85, 0.5)), Leg((-0.0310, 0.0090), (-0.0200, 0.0160), "second", (-0.85, 0.5), (-0.1, 1)), Leg((-0.0200, 0.0160), (-0.0080, 0.0120), "second", (-0.1, 1), (0.6, 0.8)), Leg((-0.0080, 0.0120), (0, -0.0070), "second", (0.6, 0.8), (1, 0.15)), Leg((0, -0.0070), (0.003, -0.070), "black", (1, 0), (1, 0))]
    s.curve("face", s.pane("front", *FACE, 0.600, 0.500, 0.075), frame, -0.0340, closed=False, inside=(0, 1.32, 2.4), chord=0.0009)
    kit.lamp_hole(s, LAMP[:2], LAMP[2])
    s.curve("lid", s.lift("top", rounded([(0.0, 2.315), (0.900, 2.305, 0.050), (0.900, 2.105, 0.050), (0.0, 2.115)], closed=False)), kit.GAP, *kit.GAP_AT, closed=False, inside=(0, 1.7, 2.2), chord=0.0010)
    for view, at, token, out in (("side", (0.78, 1.40), "paint", 0), ("side", (1.40, 1.35), "paint", 0), ("top", (0.1, 1.35), "second", 0), ("top", (0.1, 2.21), "paint", 0), ("side", (1.30, 1.95), "glass", kit.GLASS_IN), ("front", (0.5, 2.03), "glass", kit.GLASS_IN), ("rear", (0.1, 2.0), "glass", kit.GLASS_IN)):
        s.seed(view, at, token, out)
    return s, s.build()


def lining() -> Faces:
    """The cab's inside, seen from the seats."""
    s = kit.BodyShell(form(False).grown(-0.050), chord=0.006, sizes=(0.06, 0.45), **BOX)
    turned_in = [Leg((-0.006, 0), (0.010, 0.038), "mat", (0.7, -0.7), (1, 0))]
    for name, (line, closed, inside) in openings(s).items():
        s.curve(name, line, turned_in, -0.006, closed=closed, inside=inside, chord=0.0035)
    rear, front = s.ends
    s.curve("belt", s.lift("around", [(x, 1.10) for x in np.linspace(front, rear, 200)]), [], 0.0, closed=False, inside=(0, 2.4, 1.3), chord=0.005)
    s.seed("top", (0.1, 1.4), "cloth", inwards=True)
    return s.build()


def box_lamp(centre, wide: float, high: float, radius: float, depth: float = 0.050, rim: str = "chrome", glass: str = "headlamp") -> Faces:
    """A headlamp with round corners: a bright rim, ribbed glass in it, slightly domed. With other surfaces it is a mirror in its shell."""
    out = Faces()
    line = np.array(rounded([(-wide / 2, -high / 2, radius), (wide / 2, -high / 2, radius), (wide / 2, high / 2, radius), (-wide / 2, high / 2, radius)], step=0.012))
    line = np.concatenate([line, line[:1]])
    across = unit(line * [1 / wide, 1 / high])
    c = np.asarray(centre, float)
    s = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(line, axis=0), axis=1))])

    def ring(shrink: float, z: float):
        k = np.array([1 - shrink / wide * 2, 1 - shrink / high * 2])
        return np.concatenate([line * k, np.full((len(line), 1), z)], -1) + c

    u0, v0, _, v1 = kit.rect(rim)
    steps = [(0.0, -depth, (1, 0)), (0.0, 0.004, (1, 0.1)), (0.004, 0.012, (0.6, 0.8)), (0.012, 0.012, (-0.5, 0.85)), (0.016, 0.002, (-1, 0.2))]
    points = np.array([ring(a, z) for a, z, _ in steps])
    normals = unit(np.array([[(*(q * n[0]), n[1]) for q in across] for _, _, n in steps]))
    out.grid(points, normals, np.array([[(q / 2, v0 + (v1 - v0) * 0.2 * k) for q in s] for k in range(len(steps))]), rim)
    u0, v0, u1, v1 = kit.rect(glass)
    at = lambda p: (u0 + (u1 - u0) * (0.5 + 0.62 * (p[0] - c[0]) / wide), v0 + (v1 - v0) * (0.5 + 0.62 * (p[1] - c[1]) / high))  # noqa: E731
    rows = [ring(0.016, 0.002), ring(0.040, 0.010), ring(min(wide, high) * 0.30, 0.016)]
    lean = [0.35, 0.18, 0.05]
    out.grid(np.array(rows), unit(np.array([[(*(q * k), 1.0) for q in across] for k in lean])), np.array([[at(p) for p in row] for row in rows]), glass)
    ring_ = rows[-1][:-1]
    out.add(ring_, [(0, 0, 1)] * len(ring_), [at(p) for p in ring_], glass)
    return out


def block(a, c, high: float, deep: float, radius: float, token: str = "paint") -> Faces:
    """A pressed box along a level line, its long edges rounded: painted, so its edges have to shine as a body's do."""
    a, c = np.asarray(a, float), np.asarray(c, float)
    ring = np.array(rounded([(-deep / 2, -high / 2, radius), (deep / 2, -high / 2, radius), (deep / 2, high / 2, radius), (-deep / 2, high / 2, radius)], step=max(0.012, radius * 0.45)))
    keep = [k for k in range(len(ring)) if np.linalg.norm(unit(ring[k] - ring[k - 1]) - unit(ring[(k + 1) % len(ring)] - ring[k])) > 1e-6]
    ring = ring[keep]
    ring = np.concatenate([ring, ring[:1]])
    side = unit(np.cross((0.0, 1.0, 0.0), c - a))
    n = 5
    path = np.stack([a + (c - a) * k / n for k in range(n + 1)])
    out = kit.swept(path, side, (0, 1, 0), ring, token)
    # its outside is on the right of the ring's run or on the left, depending on the way the line goes
    mid = (a + c) / 2
    p, m = out.points[0], out.normals[0]
    if (np.mean(p, 0) - mid) @ np.mean(m, 0) < 0:
        out = kit.swept(path, side, (0, 1, 0), ring[::-1], token)
    v1 = kit.rect(token)[3]
    for k in (-1, -2):  # the ends: on the clean part of the paint
        y = out.points[k][:, 1]
        out.uvs[k] = np.stack([out.points[k][:, 2] / 2, v1 - 0.006 - 0.06 * (y.max() - y) / max(high, 1e-6)], -1)
    return out


def fittings(s: kit.BodyShell) -> tuple[Faces, Faces]:
    """What is bolted to the body: (the left half, to be mirrored; what stands once)."""
    left, once = Faces(), Faces()
    # --- the face
    lo, hi = FACE
    z = 2.312
    once.extend(kit.plate([(-0.640, lo - 0.02, z), (0.640, lo - 0.02, z), (0.640, hi + 0.02, z), (-0.640, hi + 0.02, z)], "mesh", (0, 0, 1)))
    for k in range(15):  # fins before the mesh, held by one rail behind them: upright in the middle, the outer ones follow the mouth's slant
        t = (k - 7) / 7
        once.extend(bar((t * 0.562, lo + 0.002, z + 0.044), (t * 0.466, hi - 0.002, z + 0.044), (0, 0, 1), 0.046, 0.011, "aluminium", 0.0025))
    once.extend(bar((-0.590, (lo + hi) / 2, z + 0.022), (0.590, (lo + hi) / 2, z + 0.022), (0, 1, 0), 0.030, 0.014, "black", 0.003))
    p, m = s.place("front", *LAMP[:2])
    left.extend(kit.headlamp(p - (0, 0, 0.018), (0.0, 0.0, 1.0), LAMP[2], stand=0.022, segments=40, painted=False))
    # --- a white beam under it, with a rubber strip, bent back at its ends
    x = np.linspace(-1.115, 1.115, 25)
    q = np.stack([x, np.full(25, 1.040), 2.394 - 0.060 * (np.abs(x) / 1.115) ** 10], -1)
    ahead = np.broadcast_to((0.0, 0.0, 1.0), q.shape)
    once.extend(kit.swept(q, ahead, (0, 1, 0), [(-0.040, -0.062), (0.022, -0.062), (0.034, -0.050), (0.034, 0.030), (0.022, 0.042), (-0.040, 0.042)], "second"))
    once.extend(kit.swept(q[1:-1], ahead[1:-1], (0, 1, 0), [(0.030, -0.030), (0.044, -0.022), (0.044, 0.002), (0.030, 0.010)], "rubber"))
    for xx in (0.62,):  # towing eyes
        left.extend(bar((xx, 0.935, 2.30), (xx, 0.935, 2.420), (0, 1, 0), 0.070, 0.026, "black", 0.006))
        left.extend(kit.turned((xx - 0.0145, 0.935, 2.395), (1, 0, 0), [("steel", [(0.022, 0.0), (0.022, 0.029), (0.0, 0.029)])], 12))
    p, m = s.place("top", 0.0, 2.345)
    once.extend(kit.badge(p, m, 0.022))
    # --- flank: indicator, handle, hinges, grab rail, the machine's name and number
    p, m = s.place("side", 2.215, 1.480)
    left.extend(kit.small_lamp(p, m, 0.040, "amber", stretch=(0.75, 1.5), stand=0.030, segments=20))
    p, m = s.place("side", 0.945, 1.600)
    left.extend(kit.door_handle(p, m, (0, 0, 1), "chrome", 0.165))
    p, m = s.place("side", 0.945, 1.530)
    left.extend(kit.lock(p, m))
    for y in (1.180, 1.560):
        p, m = s.place("side", 1.938, y)
        left.extend(bar(p + m * 0.012 - (0, 0.040, 0), p + m * 0.012 + (0, 0.040, 0), (0, 0, 1), 0.056, 0.016, "paint", 0.004))
        left.extend(kit.rod([p + m * 0.020 - (0, 0.046, 0), p + m * 0.020 + (0, 0.046, 0)], 0.0105, "steel", 8))
    a, m = s.place("side", 2.030, 1.330)
    c, _ = s.place("side", 2.030, 1.640)
    left.extend(kit.rod([a, a + m * 0.045 + (0, 0.02, 0), c + m * 0.045 - (0, 0.02, 0), c], 0.0095, "chrome", 8, caps=False))
    for side in (1, -1):
        name = kit.lettering(s, "plate0", 1.400, 1.300, 0.360, 0.0820)
        once.extend(name) if side == 1 else None
    # --- windows: the sliding pane's rail and catch, the wipers, the gutter's corner is part of the skin
    line = [(0.0, y) for y in np.linspace(1.762, 2.310, 9)]  # the post of the divided screen, in rubber on both sides
    once.extend(kit.on_glass(s, "front", line, 0.080, "rubber", kit.GLASS_IN))
    once.extend(kit.on_glass(s, "front", line, 0.054, "paint", kit.GLASS_IN + 0.0065))
    left.extend(kit.on_glass(s, "side", [(1.335, y) for y in np.linspace(1.748, 2.224, 7)], 0.030, "rubber"))
    p, m = s.place("side", 1.395, 1.960)
    left.extend(bar(p - (0, 0.030, 0), p + (0, 0.030, 0), (0, 0, 1), 0.018, 0.016, "black", 0.004))
    for way in (1, -1):
        once.extend(kit.wipers(s, (way * 0.520, 1.748), (way * 0.330, 1.850), (way * 0.140, 1.930)))
    # --- mirrors: white shells on a bent arm from the fender
    p, m = s.place("side", 2.130, 1.600)
    head = np.array([p[0] + 0.180, 1.860, 2.120])
    left.extend(kit.rod([p, p + (0.090, 0.030, 0.030), (head[0] - 0.02, 1.740, 2.150), head + (-0.015, -0.03, 0.020)], 0.0090, "chrome", 8))
    left.extend(kit.turned(p, m, [("chrome", [(0.024, -0.004), (0.022, 0.012), (0.012, 0.020)])], 14))
    turn = kit.frame((-0.10, 0.0, -1.0))
    case = box_lamp((0, 0, 0), 0.165, 0.255, 0.030, 0.030, "second", "silver")
    back = [(-0.0825, -0.1275), (0.0825, -0.1275), (0.0825, 0.1275), (-0.0825, 0.1275)]
    line = np.array(rounded([(*p, 0.030) for p in back], step=0.012))
    rows = [(0.0, -0.030), (0.10, -0.044), (0.45, -0.050)]
    tone = kit.rect("second")
    for (k0, z0), (k1, z1) in zip(rows, rows[1:]):
        ring = np.concatenate([line, line[:1]])
        pts = np.array([np.concatenate([ring * (1 - k), np.full((len(ring), 1), z)], -1) for k, z in ((k1, z1), (k0, z0))])
        nor = unit(np.concatenate([np.array([ring * 4, ring * 6]) * [1.0, 0.7], np.full((2, len(ring), 1), -1.0)], -1))
        case.grid(pts, nor, np.stack([pts[..., 0], np.full(pts.shape[:2], tone[3] - 0.01) - 0.03 * (pts[..., 1] + 0.13)], -1), "second")
    cap = np.concatenate([line * 0.55, np.full((len(line), 1), -0.050)], -1)[::-1]
    case.add(cap, [(0, 0, -1)] * len(cap), np.stack([cap[:, 0], tone[3] - 0.01 - 0.03 * (cap[:, 1] + 0.13)], -1), "second")
    left.extend(case.moved(head, turn))
    # --- the roof: two lamps in front, two behind, a beacon
    for xx, zz, way in ((0.780, 1.690, 1), (0.780, 0.860, -1)):
        p, m = s.place("top", xx, zz)
        c = p + (0, 0.072, 0)
        left.extend(bar(p + (-0.034, 0.004, 0), p + (0.034, 0.004, 0), (0, 0, 1), 0.060, 0.012, "black", 0.003))
        left.extend(kit.rod([p - (0, 0.004, 0), c - (0, 0.03, 0)], 0.010, "black", 8))
        left.extend(kit.turned(c, (0.0, -0.10, way), [("chrome", [(0.0, -0.052), (0.036, -0.047), (0.051, -0.024), (0.056, 0.010)]), ("chrome", [(0.056, 0.010), (0.060, 0.017), (0.053, 0.023)]), ("headlamp", [(0.053, 0.020), (0.030, 0.028), (0.0, 0.031)])], 22, (1.35, 0.85)))
    p, m = s.place("top", 0.0, 1.180)
    once.extend(kit.turned(p, (0, 1, 0), [("black", [(0.090, -0.006), (0.088, 0.028), (0.074, 0.036)]), ("chrome", [(0.074, 0.036), (0.060, 0.044), (0.0, 0.044)])], 22))
    return left, once


def deck() -> tuple[Faces, Faces]:
    """Behind the cab: engine cover, spare wheel, a floor with drop sides."""
    left, once = Faces(), Faces()
    z0, z1, half = 0.665, -1.500, 1.165
    left.extend(block((half - 0.030, SILL + 0.052, z0), (half - 0.030, SILL + 0.052, z1 + 0.020), 0.115, 0.060, 0.012))
    once.extend(block((-half, SILL + 0.052, z1 - 0.004), (half, SILL + 0.052, z1 - 0.004), 0.115, 0.060, 0.012))
    for k in range(9):  # boards of aluminium
        z = z0 - 0.12 - 0.236 * k
        once.extend(bar((-half + 0.05, SILL + 0.100, z), (half - 0.05, SILL + 0.100, z), (0, 0, 1), 0.228, 0.022, "aluminium", 0.004))
    left.extend(bar((half - 0.016, SILL + 0.255, 0.060), (half - 0.016, SILL + 0.255, z1 + 0.01), (0, 1, 0), 0.270, 0.026, "aluminium", 0.006))
    once.extend(bar((-half + 0.03, SILL + 0.255, z1 + 0.002), (half - 0.03, SILL + 0.255, z1 + 0.002), (0, 1, 0), 0.270, 0.026, "aluminium", 0.006))
    for z in (0.02, -0.70, z1 + 0.05):
        left.extend(bar((half + 0.004, SILL + 0.115, z), (half + 0.004, SILL + 0.395, z), (0, 0, 1), 0.050, 0.020, "aluminium", 0.003))
        left.extend(kit.dome((half + 0.0140, SILL + 0.170, z), (1, 0, 0), 0.010, "chrome", 8))
    # The engine cover against the cab's rear wall.
    c = np.array([0.0, SILL + 0.375, 0.385])
    once.extend(block(c - (1.060, 0, 0), c + (1.060, 0, 0), 0.560, 0.560, 0.055))
    for x in (-0.62, 0.0, 0.62):
        once.extend(kit.plate([(x + 0.260, c[1] - 0.170, 0.103), (x - 0.260, c[1] - 0.170, 0.103), (x - 0.260, c[1] + 0.150, 0.103), (x + 0.260, c[1] + 0.150, 0.103)], "louvres", (0, 0, -1)))
    once.extend(kit.rod([(-0.86, SILL + 0.65, 0.30), (-0.86, 2.28, 0.30), (-0.86, 2.42, 0.20)], 0.042, "steel", 14))
    once.extend(kit.turned((-0.86, SILL + 0.70, 0.30), (0, 1, 0), [("black", [(0.045, 0.0), (0.085, 0.03), (0.085, 0.42), (0.045, 0.46)])], 20))
    spare = kit.heavy_wheel(WHEEL, 0.180, 0.185, disc="black", nuts=5)
    once.extend(spare.moved((0.72, SILL + 0.115 + WHEEL, -0.060), kit.frame((0.0, 0.18, -1.0))))
    hub = (0.72, SILL + 0.115 + WHEEL)  # its bracket: an arm from the engine cover, a clamp over the hub, chocks at its foot
    once.extend(bar((hub[0], hub[1] + 0.02, 0.110), (hub[0], hub[1] + 0.005, -0.120), (0, 1, 0), 0.070, 0.050, "black", 0.006))
    once.extend(kit.turned((hub[0], hub[1], -0.150), (0.0, 0.18, -1.0), [("black", [(0.095, -0.010), (0.095, 0.004), (0.040, 0.012)]), ("steel", [(0.028, 0.012), (0.028, 0.034), (0.0, 0.034)])], 18))
    for x in (-0.150, 0.150):
        once.extend(bar((hub[0] + x, SILL + 0.112, 0.060), (hub[0] + x, SILL + 0.112, -0.190), (0, 1, 0), 0.090, 0.040, "black", 0.006))
    # Lamps and a plate behind.
    left.extend(kit.small_lamp((0.980, SILL + 0.052, z1 - 0.036), (0, 0, -1), 0.040, "tail", stretch=(1.5, 0.8), stand=0.026, segments=20))
    left.extend(kit.small_lamp((0.820, SILL + 0.052, z1 - 0.036), (0, 0, -1), 0.034, "amber", stretch=(1.2, 0.9), stand=0.026, segments=20))
    return left, once


def cabin() -> Faces:
    """What stands in the cab: floor, two seats, the console with its levers, dashboard and wheel."""
    out = Faces()
    out.extend(kit.sheet([(-1.09, 1.10, 0.76), (1.09, 1.10, 0.76), (1.09, 1.10, 2.02), (-1.09, 1.10, 2.02)][::-1], "mat", (0, 1, 0)))
    for x in (-0.560, 0.560):
        out.extend(kit.cushion((x, 1.500, 1.130), (0.540, 0.140, 0.500), "seat", 0.026))
        out.extend(kit.cushion((x, 1.800, 0.880), (0.520, 0.120, 0.600), "seat", 0.030, kit.pitched(80)))
        out.extend(bar((x, 1.10, 1.12), (x, 1.44, 1.12), (1, 0, 0), 0.340, 0.340, "black", 0.010))
    out.extend(bar((0, 1.10, 1.24), (0, 1.62, 1.24), (1, 0, 0), 0.300, 0.620, "mat", 0.016))
    for k, x in enumerate((-0.075, -0.025, 0.025, 0.075)):
        out.extend(kit.rod([(x, 1.60, 1.42), (x, 1.76, 1.45 - 0.03 * (k % 2))], 0.0070, "steel", 6))
        out.extend(kit.dome((x, 1.770, 1.452 - 0.03 * (k % 2)), (0, 1, 0), 0.018, "bakelite", 10))
    out.extend(kit.dashboard(1.000, 1.800, 1.640, 0.170, 0.110, 0.960, 0.560, token="black"))
    out.extend(kit.steering_wheel((0.560, 1.690, 1.500), (0, 0.80, -0.60), 0.190))
    out.extend(kit.inside_mirror((0, 2.215, 1.660)))
    return out


def body(b: kit.VehicleBuilder, snow: float = 0.0):
    """Cab, nose and deck."""
    s, half = skin()
    left, once = fittings(s)
    dleft, donce = deck()
    half = Faces().extend(half).extend(lining()).extend(left).extend(dleft)
    b.put(half, PAINT)
    b.put(half.mirrored(), PAINT)
    for f in (once, donce, cabin()):
        b.put(f, PAINT)
    # The beacon: a lamp before a bright mirror, under a cap of amber plastic.
    b.lathe((0, 2.505, 1.180), (0, 1, 0), [(0.0, 0.004), (0.046, 0.006), (0.046, 0.022), (0.020, 0.030), (0.018, 0.075), (0.012, 0.088), (0.0, 0.090)], BRIGHT, segments=16)
    b.plate([(-0.038, 2.530, 1.155), (0.038, 2.530, 1.155), (0.038, 2.612, 1.155), (-0.038, 2.612, 1.155)], (0, 0, 1), 0.004, BRIGHT)
    b.lathe((0, 2.505, 1.180), (0, 1, 0), [(0.062, 0.0), (0.066, 0.010), (0.063, 0.110), (0.054, 0.134), (0.030, 0.147), (0.0, 0.150)], "AmberPlastic", segments=24)


# --- the machine --------------------------------------------------------------------------------------


def machine(b: Builder, snow: float = 0.0, still: bool = True):
    """The machine; `still=False` leaves out what turns: tracks, wheels, drives and idlers."""
    if still:
        tracks(b, snow)
        turning(b)
    running_gear(b)
    linkage(b)
    rear_hitch(b)
    body(b, snow)
    if snow:
        slope.snow_pad(b, -0.90, 0.90, 0.86, 1.62, 2.468, snow * 0.8, 3.0)
        slope.snow_pad(b, -1.10, 0.35, -1.46, -0.42, SILL + 0.112, snow * 1.4, 5.0)
        slope.snow_pad(b, 0.20, 1.10, -1.46, -0.70, SILL + 0.112, snow * 1.2, 6.0)


# --- the blade -------------------------------------------------------------------------------------


def blade(b: Builder, snow: float = 0.0):
    """A blade that lifts, tilts and swings, with two wings that turn forward: a hollow mouldboard on a thick box, carried by arms, a head with its king pin, and rams.
    The pivot is on the ground under the joint at BLADE_JOINT; the blade is down. The two lifting rams are parts of their own (BLADE_RAMS)."""
    j = BLADE_JOINT
    face = 1.34  # where the mouldboard stands before the joint
    curve = [(0.045, 0.300), (-0.030, 0.400), (-0.060, 0.530), (-0.050, 0.660), (-0.010, 0.780), (0.055, 0.880)]
    thick = 0.040

    def board(x0: float, x1: float, place, cut: float = 0.0):
        # the mouldboard: a hollow plate one sees the thickness of, all round
        rows = [[place(x, y, z) for z, y in curve] for x in (x0, x1)]
        back = [[place(x, y, z - thick) for z, y in curve] for x in (x0, x1)]
        rings = [rows[0] + back[0][::-1], rows[1] + back[1][::-1]]
        verts = [[b.bm.verts.new(to_blender(b.world(p))) for p in ring] for ring in rings]
        n, m = len(verts[0]), len(curve)
        faces = [b.bm.faces.new([verts[0][k], verts[0][(k + 1) % n], verts[1][(k + 1) % n], verts[1][k]]) for k in range(n)]
        for ring in verts:
            faces += [b.bm.faces.new([ring[k], ring[k + 1], ring[n - 2 - k], ring[n - 1 - k]]) for k in range(m - 1)]
        b._paint(faces, FRAME)
        bmesh.ops.recalc_face_normals(b.bm, faces=faces)
        # the box below it, with the edge that wears
        low = [(0.105, 0.070), (0.115, 0.250), (0.060, 0.305), (-0.075, 0.305), (-0.075, 0.110), (0.020, 0.040)]
        ends = [[b.bm.verts.new(to_blender(b.world(place(x, y, z)))) for z, y in low] for x in (x0, x1)]
        faces = [b.bm.faces.new([ends[0][k], ends[0][(k + 1) % 6], ends[1][(k + 1) % 6], ends[1][k]]) for k in range(6)] + [b.bm.faces.new(e) for e in ends]
        b._paint(faces[1:], FRAME)
        b._paint(faces[:1], STEEL)  # where the snow slides under pressure the paint is gone
        bmesh.ops.recalc_face_normals(b.bm, faces=faces)
        b.beam(place(x0 + 0.004, 0.066, 0.115), place(x1 - 0.004, 0.066, 0.115), 0.130, 0.018, STEEL, up=(0, 1, 0.12), bevel=0.003)
        count = max(2, round((x1 - x0) / 0.30))
        for k in range(count):
            x = x0 + (x1 - x0) * (k + 0.5) / count
            p, q = place(x, 0.090, 0.122), place(x, 0.090, 0.140)
            b.tube(p, q, 0.014, STEEL, sides=6)
        for k in range(3):  # ribs behind
            x = x0 + (x1 - x0) * (k + 0.5) / 3
            y0, y1 = 0.300, 0.840
            b.beam(place(x, y0, -0.100), place(x, y1, -0.050), 0.060, 0.022, FRAME, up=(1, 0, 0))

    board(-BLADE_HALF, BLADE_HALF, lambda x, y, z: (x, y, face + z))
    a = math.radians(30)
    for sx in (-1, 1):
        def wing(x, y, z, sx=sx):
            u = x - BLADE_HALF
            return sx * (BLADE_HALF + u * math.cos(a) - z * math.sin(a)), y, face + u * math.sin(a) + z * math.cos(a)

        board(BLADE_HALF + 0.014, BLADE_HALF + BLADE_WING, wing)
        b.tube((sx * BLADE_HALF, 0.110, face - 0.055), (sx * BLADE_HALF, 0.900, face - 0.055), 0.040, FRAME, sides=14)  # the hinge: one long pin in its sleeves
        b.tube((sx * BLADE_HALF, 0.895, face - 0.055), (sx * BLADE_HALF, 0.935, face - 0.055), 0.022, STEEL, sides=10)
        end = wing(BLADE_HALF + 0.34, 0.500, -0.210)
        b.beam(wing(BLADE_HALF + 0.34, 0.500, -0.050), end, 0.130, 0.040, FRAME, up=(0, 1, 0), bevel=0.004)
        ram(b, (sx * 0.62, 0.500, face - 0.250), end, bore=0.042, rod=0.021)
        b.box((sx * 0.62, 0.500, face - 0.165), (0.070, 0.130, 0.190), FRAME, bevel=0.005)
        tip = wing(BLADE_HALF + BLADE_WING - 0.03, 0.0, -0.03)
        b.tube((tip[0], 0.84, tip[2]), (tip[0], 1.20, tip[2]), 0.010, ORANGE, sides=6)
        b.lathe((tip[0], 1.20, tip[2]), (0, 1, 0), [(0.0, -0.02), (0.022, -0.012), (0.026, 0.008), (0.018, 0.026), (0.0, 0.032)], ORANGE, segments=10)
    # The arms: two box beams that run together towards the head, a cross-beam with the lifting rams' ears.
    for sx in (-1, 1):
        b.beam((sx * 0.295, j, 0.0), (sx * 0.300, 0.300, 0.62), 0.130, 0.090, FRAME, up=(0, 1, 0), bevel=0.008)
        b.beam((sx * 0.300, 0.300, 0.60), (sx * 0.130, 0.300, 1.02), 0.130, 0.090, FRAME, up=(0, 1, 0), bevel=0.008)
        b.tube((sx * 0.245, j, 0.0), (sx * 0.345, j, 0.0), 0.062, FRAME, sides=16)
        x, y, z = BLADE_RAMS[1]
        for off in (-0.066, 0.048):
            b.plate([(sx * x + off, 0.330, z - 0.09), (sx * x + off, 0.330, z + 0.09), (sx * x + off, y + 0.035, z + 0.035), (sx * x + off, y + 0.035, z - 0.035)], (1, 0, 0), 0.018, FRAME)
        # the rams that swing the blade, low outside
        ram(b, (sx * 0.430, 0.330, 0.10), (sx * 0.520, 0.330, face - 0.230), bore=0.042, rod=0.021)
        b.box((sx * 0.385, 0.330, 0.10), (0.110, 0.090, 0.090), FRAME, bevel=0.005)
        b.box((sx * 0.520, 0.330, face - 0.155), (0.090, 0.120, 0.170), FRAME, bevel=0.005)
    b.box((0, 0.300, 0.760), (0.640, 0.130, 0.120), FRAME, bevel=0.008)
    b.plate([(-0.200, 0.360, 0.72), (0.200, 0.360, 0.72), (0.140, 0.360, 1.06), (-0.140, 0.360, 1.06)], (0, 1, 0), 0.024, FRAME, bevel=0.003)
    # The head: king pin, a mast behind the blade, the ram that tilts it.
    b.lathe((0, 0.170, 1.090), (0, 1, 0), [(0.0, 0.0), (0.095, 0.0), (0.095, 0.060), (0.075, 0.070), (0.075, 0.210), (0.095, 0.220), (0.095, 0.280), (0.0, 0.280)], FRAME, segments=22)
    b.tube((0, 0.440, 1.090), (0, 0.480, 1.090), 0.045, STEEL, sides=14)
    b.box((0, 0.500, 1.185), (0.460, 0.620, 0.060), FRAME, bevel=0.008)
    for x in (-0.200, 0.180):
        b.plate([(x, 0.200, 1.160), (x, 0.820, 1.160), (x, 0.780, 1.080), (x, 0.240, 1.020)], (1, 0, 0), 0.022, FRAME)
    ram(b, (-0.110, 0.760, 1.110), (-0.330, 0.380, 1.130), bore=0.038, rod=0.019, share=0.62)
    b.tube((0.120, 0.800, 1.130), (0.120, 1.020, 1.130), 0.024, FRAME, sides=10)
    b.tube((0.120, 1.020, 1.130), (0.120, 1.060, 1.130), 0.014, STEEL, sides=8)
    # Hoses in bows from the machine's couplings to the rams, long enough for every movement.
    rng = random.Random(11)
    ends = [(-0.476, 0.394, 0.615), (0.476, 0.394, 0.615), (-0.439, 0.394, 0.201), (0.439, 0.394, 0.201), (-0.133, 0.784, 1.112), (0.700, 0.566, 1.115)]  # the rams' own stubs
    from kestrel_machine_kit import limp

    for k, end in enumerate(ends):
        x = -0.15 + 0.06 * k
        up = 0.74 + rng.uniform(-0.03, 0.10)
        way = [(x, 0.690, -0.145), (x * 1.3, up, 0.02), (x * 1.8 + end[0] * 0.2, up - 0.06, 0.24), (end[0] * 0.75 + x * 0.3, 0.46 + 0.05 * (k % 3), max(0.14, end[2] * 0.62)), (end[0], end[1] + 0.05, end[2]), end]
        b.pipe(limp(way, 0.055), 0.0125, RUBBER, sides=8)
        b.tube((end[0], end[1] - 0.030, end[2]), (end[0], end[1] + 0.045, end[2]), 0.0175, STEEL, sides=6)  # the pressed fitting on the ram's port
        b.tube((x, 0.690, -0.150), (x, 0.692, -0.095), 0.0175, STEEL, sides=6)
    if snow:
        # A roll of snow as wide as blade and wings, highest in the middle, lying against the steel.
        end = BLADE_HALF + 0.66
        line = [(0.115, 0.05), (0.115, 0.26), *curve]

        def steel(x: float, y: float) -> float:  # the blade's face at a height, also where the wings turn forward
            y = min(max(y, line[0][1]), line[-1][1])
            k = max(i for i in range(len(line) - 1) if line[i][1] <= y)
            (z0, y0), (z1, y1) = line[k], line[k + 1]
            return face + z0 + (z1 - z0) * (y - y0) / (y1 - y0) + max(0.0, abs(x) - BLADE_HALF) * math.tan(a)

        def roll(u, v):
            x = -end + 2 * end * u
            side = 1 - abs(2 * u - 1)
            high = (0.20 + 0.44 * (1 - (2 * u - 1) ** 2)) * min(1.0, side * 7) ** 0.5
            high *= 1 + 0.16 * wild(x * 1.4, 0.0, 3.0) + 0.07 * wild(x * 4.5, 2.0, 4.0)
            q = math.radians(90 * v)
            y = high * math.cos(q) ** 0.75
            z = steel(x, high) - 0.006 + (0.16 + 1.05 * high) * math.sin(q) ** 0.85
            rough = 0.030 * math.sin(math.pi * v) * (wild(x * 5.0, v * 4.0, 5.0) + 0.6 * wild(x * 13.0, v * 9.0, 6.0))
            return x, y + rough - 0.012 * v, z + rough

        b.sheet(roll, 64, 12, "SnowSettled", facing=(0, 1, 1))
        rng = random.Random(3)
        for k in range(9):  # crumbs that fell off the roll, half sunk in
            x = rng.uniform(-1.5, 1.5)
            b.push((0, -0.018, 0))
            slope.snow_lump(b, x, steel(x, 0.3) + 0.14 + 0.66 * (1 - 0.35 * (x / 1.9) ** 2) + rng.uniform(0.02, 0.16), rng.uniform(0.022, 0.045), 20.0 + k)
            b.pop()
        slope.snow_line(b, (-BLADE_HALF + 0.1, 0.882, face + 0.035), (BLADE_HALF - 0.1, 0.882, face + 0.035), 0.036, 0.022, 5.0)


# --- the tiller ------------------------------------------------------------------------------------


def shaft(b: Builder):
    """What turns under the hood. The pivot is in the middle of its axle, which lies along X."""
    axis, half = (0.0, 0.0), TILLER_HALF
    # Two shafts with a coupling between them, after the patent; the teeth stand in a double screw that carries the snow towards the middle.
    r = 0.075
    for sx in (-1, 1):
        b.tube((sx * 0.035, *axis), (sx * (half - 0.075), *axis), r, STEEL, sides=16)
        count = 44
        for k in range(count):
            x = sx * (0.10 + (half - 0.22) * k / (count - 1))
            for turn in (0, 1):
                a = math.radians(k * 41 + 180 * turn) * sx
                c, s = math.cos(a), math.sin(a)
                reach = 0.205 if (k + turn) % 2 else 0.190  # long and short by turns: coarser levels then lose the short ones first
                b.beam((x, axis[0] + (r - 0.01) * s, axis[1] + (r - 0.01) * c), (x + sx * 0.012, axis[0] + reach * s, axis[1] + reach * c), 0.050, 0.010, STEEL, up=(0.25, c, -s))  # bare steel, as the shaft: one group of faces, which the coarser levels need
    b.lathe((0, *axis), (1, 0, 0), [(0.0, -0.050), (0.095, -0.050), (0.095, 0.050), (0.0, 0.050)], RUBBER, segments=16)


def tiller(b: Builder, snow: float = 0.0, still: bool = True):
    """A shaft with hundreds of teeth under a hood, driven by a hydraulic motor at each end, then an apron that presses the snow down and a comb that leaves the ribs.
    The pivot is on the ground under the joint at TILLER_JOINT; behind the machine is -Z; the tiller is down. `still=False` leaves out the shaft, which turns."""
    j, half = TILLER_JOINT, TILLER_HALF
    axis = SHAFT_AT
    if still:
        b.push((0, *axis))
        shaft(b)
        b.pop()
    # The hood over the shaft: a bent plate, open below and to the front, stiffened by ribs.
    arch = [(axis[1] + 0.300 * math.cos(math.radians(d)), axis[0] + 0.300 * math.sin(math.radians(d))) for d in range(28, 208, 18)]
    t = 0.010
    strip = arch + [(axis[1] + (0.300 - t) * math.cos(math.radians(d)), axis[0] + (0.300 - t) * math.sin(math.radians(d))) for d in reversed(range(28, 208, 18))]
    n, m = len(strip), len(arch)
    ends = [[b.bm.verts.new(to_blender(b.world((x, y, z)))) for z, y in strip] for x in (-half, half)]
    faces = [b.bm.faces.new([ends[0][k], ends[0][(k + 1) % n], ends[1][(k + 1) % n], ends[1][k]]) for k in range(n)]
    for end in ends:
        faces += [b.bm.faces.new([end[k], end[k + 1], end[n - 2 - k], end[n - 1 - k]]) for k in range(m - 1)]
    b._paint(faces, ORANGE)
    bmesh.ops.recalc_face_normals(b.bm, faces=faces)
    for k in range(9):
        x = -half + 0.06 + (2 * half - 0.12) * k / 8
        ribs = [(x - 0.005, y + (y - axis[0]) * 0.10, z + (z - axis[1]) * 0.10) for z, y in arch] + [(x - 0.005, y, z) for z, y in reversed(arch)]
        for q in range(m - 1):
            b.plate([ribs[q], ribs[q + 1], ribs[len(ribs) - 2 - q], ribs[len(ribs) - 1 - q]], (1, 0, 0), 0.010, FRAME)
    # The side plates with their slanting wings that gather the snow in, and a motor on each.
    for sx in (-1, 1):
        outline = [(axis[1] + 0.40, 0.055), (axis[1] - 0.30, 0.040), (axis[1] - 0.33, 0.30), (axis[1] - 0.05, 0.540), (axis[1] + 0.20, 0.500), (axis[1] + 0.42, 0.300)]
        b.plate([(sx * (half + 0.004), y, z) for z, y in outline], (sx, 0, 0), 0.012, FRAME, bevel=0.0)
        b.plate([(sx * (half + 0.012), 0.050, axis[1] + 0.40), (sx * (half + 0.012), 0.300, axis[1] + 0.42), (sx * (half + 0.200), 0.300, axis[1] + 0.62), (sx * (half + 0.200), 0.050, axis[1] + 0.62)], (sx * 0.7, 0, -0.7), 0.012, FRAME)
        b.lathe((sx * (half + 0.012), *axis), (sx, 0, 0), [(0.0, 0.0), (0.135, 0.0), (0.135, 0.022), (0.092, 0.030), (0.092, 0.140), (0.070, 0.165), (0.0, 0.165)], CAST, segments=20)
        b.box((sx * (half + 0.105), axis[0] + 0.115, axis[1] + 0.02), (0.090, 0.080, 0.120), CAST, bevel=0.010)
        for k in (-1, 1):
            b.pipe([(sx * (half + 0.105), axis[0] + 0.150, axis[1] + 0.02 + 0.035 * k), (sx * (half + 0.090), 0.640, axis[1] + 0.05 * k), (sx * (half - 0.35), 0.745, axis[1] + 0.12 + 0.045 * k), (sx * 0.40, 0.760, axis[1] + 0.20 + 0.045 * k), (sx * 0.16, 0.86, -0.30), (sx * (0.07 + 0.025 * k), 0.81, -0.02)], 0.0135, RUBBER, sides=6, bend=0.14, steps=3)
    # Behind the hood the apron of flexible plastic lies on the snow and presses it; the comb at its end leaves the ribs.
    back = axis[1] - 0.292
    run = [(back + 0.02, 0.150), (back - 0.12, 0.085), (back - 0.30, 0.036), (back - 0.46, 0.022), (back - 0.56, 0.030)]
    piece = (2 * half + 0.24) / 3
    for k in range(3):  # three pieces side by side, so that it follows the ground
        x0 = -half - 0.12 + piece * k + 0.006
        x1 = x0 + piece - 0.012
        ring = [(z, y) for z, y in run] + [(z, y - 0.011) for z, y in reversed(run)]
        ends = [[b.bm.verts.new(to_blender(b.world((x, y, z)))) for z, y in ring] for x in (x0, x1)]
        c, m = len(ring), len(run)
        faces = [b.bm.faces.new([ends[0][i], ends[0][(i + 1) % c], ends[1][(i + 1) % c], ends[1][i]]) for i in range(c)]
        for end in ends:
            faces += [b.bm.faces.new([end[i], end[i + 1], end[c - 2 - i], end[c - 1 - i]]) for i in range(m - 1)]
        b._paint(faces, ORANGE)
        bmesh.ops.recalc_face_normals(b.bm, faces=faces)
        teeth = round((x1 - x0) / 0.046)
        for i in range(teeth):
            x = x0 + (x1 - x0) * (i + 0.5) / teeth
            b.beam((x, 0.024, back - 0.545), (x, 0.004, back - 0.625), 0.024, 0.020, ORANGE, up=(0, 1, 0))
        for i in range(4):  # flat springs on top press it down
            x = x0 + piece * (i + 0.5) / 4
            b.beam((x, 0.170, back + 0.015), (x, 0.062, back - 0.250), 0.045, 0.008, STEEL, up=(1, 0, 0))
        b.beam((x0 + 0.01, 0.166, back + 0.010), (x1 - 0.01, 0.166, back + 0.010), 0.050, 0.020, STEEL, up=(0, 1, 0.5))
    # The carrying frame: a tube along the whole tiller, two arms to the machine, the lifting rams, a hinge in the middle that lets it lie on the slope.
    y, z = 0.640, axis[1] + 0.06
    b.tube((-half + 0.25, y, z), (half - 0.25, y, z), 0.060, FRAME, sides=16)
    for x in (-1.45, -0.62, 0.62, 1.45):
        b.plate([(x - 0.010, y + 0.075, z + 0.06), (x - 0.010, y + 0.075, z - 0.06), (x - 0.010, 0.505, z - 0.13), (x - 0.010, 0.505, z + 0.13)], (1, 0, 0), 0.020, FRAME)
    b.box((0, y + 0.02, z + 0.115), (0.62, 0.180, 0.100), FRAME, bevel=0.010)
    b.lathe((0, y + 0.02, z + 0.13), (0, 0, 1), [(0.0, 0.0), (0.085, 0.0), (0.085, 0.090), (0.055, 0.100), (0.0, 0.100)], CAST, segments=18)
    b.box((0, y + 0.03, z + 0.235), (0.74, 0.130, 0.080), FRAME, bevel=0.008)
    for sx in (-1, 1):
        b.beam((sx * 0.30, j, 0.0), (sx * 0.30, y + 0.03, z + 0.25), 0.120, 0.060, FRAME, up=(0, 1, 0), bevel=0.008)
        b.tube((sx * 0.30 - 0.075, j, 0.0), (sx * 0.30 + 0.075, j, 0.0), 0.034, CAST, sides=14)
    if snow:
        for k in range(4):
            x0 = -half + 0.10 + k * (2 * half - 0.2) / 4
            slope.snow_on(b, x0, x0 + (2 * half - 0.2) / 4 - 0.02, axis[1] - 0.150, axis[1] + 0.165, axis[0] + 0.296, snow * 0.75, 4.0 + k, bare=0.42, cell=0.036)
        slope.snow_clods(b, random.Random(9), 0.0, back - 0.30, 1.9, 22, 0.022)


# --- what it leaves, for pictures ------------------------------------------------------------------


def trail(b: Builder, z0: float = -9.0, z1: float = 9.0):
    """The snow round a machine at work, for previews only (the game's snow draws its own): ribs behind the comb, the tracks' prints between tracks and tiller, the last
    lane beside it, and loose snow that is still to be done."""
    comb = TILLER_AT + SHAFT_AT[1] - 0.292 - 0.60
    half = TILLER_HALF + 0.12

    def ribs(x0, x1, za, zb):
        n = round((x1 - x0) / 0.046)
        b.sheet(lambda u, v: (x0 + (x1 - x0) * u, 0.012 + 0.009 * math.cos(math.tau * n * u) + 0.004 * wild(u * 9, v * 14, 2.0), za + (zb - za) * v), n * 4, 40, "SnowWorked", facing=(0, 1, 0))

    ribs(-half, half, z0, comb)
    ribs(half + 0.04, 3 * half + 0.04, z0, z1)
    for sx in (-1, 1):  # prints: a groove for every bar
        xa, xb, za, zb = sx * TRACK_IN, sx * TRACK_OUT, comb + 0.4, 1.7
        n = round((zb - za) / BAR)
        b.sheet(lambda u, v: (xa + (xb - xa) * u, 0.016 - 0.014 * max(0.0, math.cos(math.tau * n * v)) ** 6 + 0.003 * wild(u * 8, v * 30, 3.0), za + (zb - za) * v), 12, n * 8, "SnowWorked", facing=(0, 1, 0))  # noqa: B023

    def loose(u, v):
        x, z = -7.0 + (7.0 + half) * u, z0 + (z1 - z0) * v
        done = min(1.0, max(0.0, (-half - x) / 0.25)) if z < BLADE_AT + 1.45 else 1.0
        return x, (0.055 + 0.030 * wild(x * 0.9, z * 0.8, 7.0) + 0.012 * wild(x * 3.5, z * 3.5, 8.0)) * done - 0.03 * (1 - done), z

    b.sheet(loose, 120, 160, "SnowSettled", facing=(0, 1, 0))
