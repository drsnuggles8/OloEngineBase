"""The platter lift's parts (#2147): the pole with its disc, the single large pulley on a braced arm, pipes that guide the poles, the track the
empty poles wait on, and the attendant's lean-to hut.

A lift of the detachable kind, as sold all over the Alps from the 1940s on: a pole hangs from a sleeve through which the haul rope runs. Standing square to
the rope the sleeve slides; pulled over by the rider it wedges and grips. Empty poles wait in a row on a sloping track at the valley station.
Photographs and what each one shows: Assets/Models/Lifts/Platter/README.md. Conventions: Assets/Models/Lifts/README.md.
"""

from __future__ import annotations

import math
import random

import kestrel_alpine_kit as kit
import kestrel_lift_kit as lift
import kestrel_slope_kit as slope
import kestrel_station_kit as st
from kestrel_art import Builder
from kestrel_prop_kit import eased

GREEN, GREY, ZINC, STEEL, RUBBER, WHITE = lift.GREEN, lift.GREY, lift.ZINC, lift.STEEL, lift.RUBBER, lift.WHITE

GAUGE = 2.4  # rope to rope
UP, BACK = 4.75, 5.95  # rope heights on a tower: riders are pulled by the lower rope, the empty poles come down on the higher one
PULLEY = 0.32  # radius on which the rope rests

# The pole in its own frame: the pivot is the rope in the sleeve, it travels towards -Z, and it hangs on -X, the side away from the towers.
OUT = -0.105
COLLAR, HEAD = -1.40, -1.44  # what is above COLLAR stays at the rope, what is below HEAD follows the rider; only the rod between them grows
DISC = -3.80  # the middle of the disc


def pole(b: Builder, coils: int = 20, sides: int = 12):
    """Sleeve, lever, spring, rod and tube with the disc. With fewer than 12 `sides` it is the plain one for the row in the station, where eleven hang
    side by side: about a fifth of the triangles, the same outline."""
    x = OUT
    fine = sides >= 12
    b.lathe((0, 0, 0), (0, 0, 1), [(0.0185, -0.042), (0.027, -0.042), (0.031, -0.036), (0.031, 0.036), (0.027, 0.042), (0.0185, 0.042), (0.0185, -0.042)], STEEL, segments=14 if fine else 8)
    if fine:
        for z in (-0.020, 0.020):
            b.tube((0.026, 0.006, z), (0.036, 0.008, z), 0.008, ZINC, sides=6)
    # The cranked arm down to the peg that rides on the station's rails, and the lever from there to the pole.
    b.beam((-0.022, -0.010, 0.0), (-0.052, -0.055, 0.016), 0.034, 0.018, STEEL, up=(0, 0, 1), bevel=0.004 if fine else 0.0)
    b.beam((-0.050, -0.048, 0.014), (-0.062, -0.118, 0.045), 0.034, 0.016, STEEL, up=(0, 0, 1), bevel=0.004 if fine else 0.0)
    b.tube((-0.045, -0.105, 0.040), (-0.165, -0.105, 0.040), 0.012, STEEL, sides=8)
    b.beam((x + 0.016, -0.090, 0.046), (x + 0.004, -0.395, -0.004), 0.036, 0.013, STEEL, up=(0, 0, 1), bevel=0.004 if fine else 0.0)
    if fine:
        b.tube((x + 0.030, -0.105, 0.040), (x - 0.006, -0.105, 0.040), 0.021, STEEL, sides=10)
        b.torus((x, -0.405, 0.0), (1, 0, 0), 0.016, 0.0055, STEEL, segments=12, sides=5)
        b.torus((x, -0.428, 0.0), (0, 0, 1), 0.017, 0.0055, STEEL, segments=12, sides=5)
    else:
        b.tube((x, -0.390, 0.0), (x, -0.445, 0.0), 0.009, STEEL, sides=5, caps=False)
    # The spring that softens the start: a close coil round the rod, between two cups.
    b.lathe((x, 0, 0), (0, -1, 0), [(0.0, 0.440), (0.012, 0.442), (0.014, 0.462), (0.027, 0.470), (0.029, 0.500), (0.024, 0.504)] if fine else [(0.0, 0.440), (0.013, 0.455), (0.028, 0.470), (0.028, 0.502)], GREY, segments=sides)
    top, low = 0.502, 1.318
    profile = [(0.0150, top)] if fine else [(0.0150, top), (0.0225, top + 0.006), (0.0225, low - 0.006), (0.0150, low)]
    for k in range(coils if fine else 0):
        a, c = top + (low - top) * k / coils, top + (low - top) * (k + 1) / coils
        profile += [(0.0235, a * 0.70 + c * 0.30), (0.0235, a * 0.30 + c * 0.70), (0.0175, c)]
    b.lathe((x, 0, 0), (0, -1, 0), profile, RUBBER, segments=max(7, sides - 4))
    b.lathe((x, 0, 0), (0, -1, 0), [(0.018, 1.314), (0.029, 1.318), (0.029, 1.352), (0.020, 1.362), (0.0135, -COLLAR)] if fine else [(0.018, 1.314), (0.029, 1.318), (0.029, 1.352), (0.0135, -COLLAR)], GREY, segments=sides)
    b.tube((x, COLLAR, 0), (x, HEAD, 0), 0.0120, ZINC, sides=8, caps=False)
    # The tube: a clamped collar at its head, straight, then the curve that takes the disc behind the rider.
    b.lathe((x, 0, 0), (0, -1, 0), [(0.0125, -HEAD), (0.0235, -HEAD + 0.002), (0.0295, -HEAD + 0.012), (0.0295, -HEAD + 0.062), (0.0205, -HEAD + 0.074)] if fine else [(0.0125, -HEAD), (0.0290, -HEAD + 0.008), (0.0290, -HEAD + 0.064), (0.0205, -HEAD + 0.074)], GREY, segments=sides)
    if fine:
        b.tube((x - 0.040, HEAD - 0.037, 0), (x + 0.040, HEAD - 0.037, 0), 0.0065, ZINC, sides=6)
    curve = eased([(x, -3.02, 0.0), (x, -3.20, -0.022), (x, -3.38, -0.072), (x, -3.55, -0.078), (x, -3.70, -0.012), (x, DISC, 0.085)], 3 if fine else 1)
    path = [(x, HEAD - 0.070, 0.0), *([(x, -2.25, 0.0)] if fine else []), *curve]
    b.pipe(path, 0.0210, ZINC, sides=max(6, sides - 2))
    (_, y0, z0), (_, y1, z1) = path[-2], path[-1]
    n = math.hypot(y1 - y0, z1 - z0)
    way = (0.0, (y1 - y0) / n, (z1 - z0) / n)
    if fine:
        b.lathe((x, y1, z1), way, [(0.0215, -0.085), (0.0275, -0.080), (0.0290, -0.030), (0.052, -0.012), (0.118, -0.006), (0.142, -0.013), (0.153, -0.006), (0.155, 0.006), (0.148, 0.018), (0.110, 0.027), (0.045, 0.034), (0.030, 0.046), (0.0, 0.048)],
                [GREY, GREY, *[RUBBER] * 9, ZINC], segments=24)
    else:
        b.lathe((x, y1, z1), way, [(0.0220, -0.085), (0.0285, -0.075), (0.034, -0.014), (0.142, -0.010), (0.155, 0.002), (0.142, 0.018), (0.0, 0.036)], [GREY, GREY, RUBBER, RUBBER, RUBBER, RUBBER], segments=14)
    if fine:
        b.lathe((x, y1, z1), way, [(0.022, 0.040), (0.022, 0.054), (0.012, 0.055), (0.012, 0.066), (0.0, 0.067)], ZINC, segments=8)


def pulley(b: Builder, center, radius: float = PULLEY, spokes: int = 8, segments: int = 32, hub: float = 0.055, wide: float = 1.0):
    """A cast pulley turning about X, large enough to carry the rope alone: rubber-lined groove, T-shaped spokes, a hub with its grease nipple."""
    r, w = radius, wide
    b.lathe(center, (1, 0, 0), [(r + 0.034, -0.042 * w), (r + 0.036, -0.034 * w), (r + 0.004, -0.017 * w), (r, -0.010 * w), (r, 0.010 * w), (r + 0.004, 0.017 * w), (r + 0.036, 0.034 * w), (r + 0.034, 0.042 * w), (r - 0.018, 0.036 * w), (r - 0.044, 0.020 * w), (r - 0.044, -0.020 * w), (r - 0.018, -0.036 * w), (r + 0.034, -0.042 * w)],
            [GREY, GREY, RUBBER, RUBBER, RUBBER, GREY, GREY, GREY, GREY, GREY, GREY, GREY], segments=segments)
    cx, cy, cz = center
    for k in range(spokes):
        a = math.tau * (k + 0.3) / spokes
        c, s = math.cos(a), math.sin(a)
        at = lambda d, side, x=0.0, c=c, s=s: (cx + x, cy + c * d - s * side, cz + s * d + c * side)  # noqa: E731
        inner, outer, wi, wo = hub * 0.7, r - 0.038, hub * 0.52, hub * 0.36 + 0.004
        b.plate([at(inner, -wi, -0.007), at(outer, -wo, -0.007), at(outer, wo, -0.007), at(inner, wi, -0.007)], (1, 0, 0), 0.014, GREY)
        b.plate([at(inner, -0.005, -0.030 * w), at(outer, -0.005, -0.018 * w), at(outer, -0.005, 0.018 * w), at(inner, -0.005, 0.030 * w)], (0, -s, c), 0.010, GREY)
    b.lathe(center, (1, 0, 0), [(0.0, -0.058 * w), (hub * 0.86, -0.058 * w), (hub, -0.050 * w), (hub, 0.050 * w), (hub * 0.86, 0.058 * w), (hub * 0.55, 0.060 * w), (hub * 0.50, 0.078 * w), (0.0, 0.080 * w)], GREY, segments=16)


def clamp(b: Builder, y: float, radius: float, high: float = 0.10):
    """Two half bands bolted round a mast: what an arm hangs on, so that it can be set to the rope's height."""
    b.lathe((0, y, 0), (0, 1, 0), [(radius - 0.002, -high / 2), (radius + 0.011, -high / 2), (radius + 0.013, -high / 2 + 0.002), (radius + 0.013, high / 2 - 0.002), (radius + 0.011, high / 2), (radius - 0.002, high / 2)], GREEN, segments=28)
    for sz in (-1, 1):
        for x in (-0.012, 0.012):
            b.box((x, y, sz * (radius + 0.035)), (0.012, high, 0.055), GREEN, bevel=0.002)
        for up in (-0.26, 0.26):
            b.tube((-0.034, y + up * high, sz * (radius + 0.042)), (0.034, y + up * high, sz * (radius + 0.042)), 0.010, ZINC, sides=6)


def arm(b: Builder, side: int, rope: float, mast: float, wire: bool = False, snow: float = 0.0):
    """The braced bracket on one side of a mast with its one pulley, and the bent pipes that push the poles out past it."""
    pin = rope - PULLEY
    x = GAUGE / 2
    with b.push((0, 0, 0), 0 if side > 0 else 180):
        clamp(b, pin, mast)
        clamp(b, pin - 0.66, mast)
        end = x - 0.115
        for sz in (-1, 1):
            b.section((mast - 0.004, pin, sz * 0.030), (end, pin, sz * 0.030), lift.channel(0.10, 0.045, 0.008, flip=sz < 0), GREEN)
            b.section((mast + 0.002, pin - 0.66, sz * 0.036), (end - 0.20, pin - 0.045, sz * 0.036), lift.angle(0.050, 0.007, flip=sz < 0), GREEN, up=(0, 0, sz))
        b.section((mast + 0.10, pin - 0.565, 0.0), (mast + 0.10, pin - 0.045, 0.0), lift.angle(0.045, 0.006), GREEN, up=(0, 0, 1))
        t = 0.52
        b.section((mast + (end - 0.20 - mast) * t, pin - 0.66 + 0.615 * t, 0.0), (mast + 0.26, pin - 0.045, 0.0), lift.angle(0.045, 0.006), GREEN, up=(0, 0, 1))
        for at, up in ((mast + 0.075, -0.60), (end - 0.24, -0.075), (mast + 0.10, -0.03)):  # gussets where the members meet
            b.box((at, pin + up, 0.0), (0.15, 0.13, 0.010), GREEN, bevel=0.002)
            for sz in (-1, 1):
                for bx in (-0.04, 0.04):
                    lift.bolt(b, (at + bx, pin + up * 0.96, sz * 0.041), (0, 0, sz), 0.009)
        # The bearing block at the arm's end; the axle passes through it, the pulley runs on its free end.
        b.box((end - 0.035, pin, 0.0), (0.12, 0.13, 0.15), GREEN, bevel=0.010)
        b.tube((end - 0.12, pin, 0.0), (x + 0.075, pin, 0.0), 0.021, STEEL, sides=12)
        b.tube((end - 0.135, pin, 0.0), (end - 0.112, pin, 0.0), 0.032, ZINC, sides=6)
        pulley(b, (x, pin, 0.0))
        # Two spindles: from the mast's side under the rope and round outside the pulley, so that a pole that swings meets a slope and not a rim.
        for up, reach in ((0.10, 0.62), (-0.24, 0.52)):
            rod = [(x - 0.135, pin + up - 0.05, -reach - 0.16), (x - 0.050, pin + up - 0.02, -reach), (x + 0.066, pin + up, -0.27), (x + 0.066, pin + up, 0.27), (x - 0.050, pin + up - 0.02, reach), (x - 0.135, pin + up - 0.05, reach + 0.16)]
            b.pipe(rod, 0.0105, ZINC, sides=7, bend=0.22, steps=4)
        for sz in (-1, 1):
            b.pipe([(end - 0.03, pin - 0.02, sz * 0.07), (end - 0.03, pin - 0.02, sz * 0.60), (x - 0.095, pin + 0.055, sz * 0.70)], 0.0125, GREEN, sides=7, bend=0.10, steps=3)
            b.tube((end - 0.03, pin - 0.02, sz * 0.52), (x - 0.070, pin - 0.265, sz * 0.555), 0.0105, GREEN, sides=6)
        # A hook over the rope: where it would leave the groove, it cannot.
        b.pipe([(end - 0.02, pin + 0.06, 0.0), (end - 0.02, rope + 0.12, 0.0), (x + 0.012, rope + 0.12, 0.0), (x + 0.022, rope + 0.070, 0.0)], 0.0115, GREEN, sides=8, bend=0.055, steps=4)
        if wire:  # the signal wire beside the line
            b.tube((x * 0.52, pin + 0.04, 0.0), (x * 0.52, pin + 0.50, 0.0), 0.012, ZINC, sides=8)
            b.lathe((x * 0.52, pin + 0.47, 0.0), (0, 1, 0), [(0.0, -0.01), (0.040, -0.005), (0.032, 0.035), (0.040, 0.05), (0.026, 0.078), (0.031, 0.095), (0.0, 0.108)], WHITE, segments=12)
        if snow:
            slope.snow_line(b, (mast + 0.03, pin + 0.052, 0.0), (end - 0.02, pin + 0.050, 0.0), 0.112, snow * 0.62, 3.0 + side + rope)
            slope.snow_line(b, (mast + 0.05, pin - 0.61, 0.0), (end - 0.26, pin - 0.070, 0.0), 0.060, snow * 0.22, 8.0 + side)


def tilted(b: Builder, height: float, degrees: float):
    """The frame of a big wheel whose plane falls towards +Z by `degrees`: X across, Y along the axle, Z down the fall."""
    a = math.radians(degrees)
    return b.push_axes((0, height, 0), (1, 0, 0), (0, math.cos(a), math.sin(a)))


def ring(radius: float, y: float, a0: float, a1: float, n: int = 12, squeeze: float = 1.0):
    """Points of an arc round the axis, angles in degrees from +X towards -Z: 90 is behind the wheel."""
    return [(radius * math.cos(math.radians(a0 + (a1 - a0) * k / n)), y, -radius * squeeze * math.sin(math.radians(a0 + (a1 - a0) * k / n))) for k in range(n + 1)]


def shed(b: Builder, rng: random.Random, width: float, depth: float, high: float, low: float, over: float = 0.34, windows=(), door=None, snow: float = 0.0, limit=None, bank=None, seed: float = 3.0):
    """The attendant's boarded hut under a roof that falls one way, from -X to +X; centred on the frame.

    `windows` are (wall, x, y, width, height), `door` (wall, x, y, width, height). `bank(side, x)` is the drift's height along each wall inside `limit`."""
    fall = (high - low) / width
    pitch = math.degrees(math.atan(fall))
    plinth = 0.30
    kit.plinth(b, width + 0.08, depth + 0.08, plinth, below=st.DEEP, seed=round(width * 10))
    up = lambda x: high - (x + width / 2) * fall  # the walls' top at x  # noqa: E731
    walls = {
        "front": kit.Wall(b, (-width / 2, 0, depth / 2), 0, width),
        "right": kit.Wall(b, (width / 2, 0, depth / 2), 90, depth),
        "back": kit.Wall(b, (width / 2, 0, -depth / 2), 180, width),
        "left": kit.Wall(b, (-width / 2, 0, -depth / 2), 270, depth),
    }
    tops = {"front": lambda x: up(x - width / 2), "right": lambda x: low, "back": lambda x: up(width / 2 - x), "left": lambda x: high}
    for name, w in walls.items():
        holes = [(x, y, x + ww, y + hh) for where, x, y, ww, hh in windows if where == name]
        if door and door[0] == name:
            holes.append((door[1], door[2], door[1] + door[3], door[2] + door[4]))
        with w:
            kit.board_wall(b, w, plinth - 0.06, tops[name], rng, openings=holes, tip=0.03)
            for where, x, y, ww, hh in windows:
                if where == name:
                    kit.casement(b, x, y, ww, hh, "glassDark", rng, shutters=ww > 0.7, reveal=0.05, bars=1, far=where != "right")
                    if snow:
                        slope.snow_pad(b, x - 0.10, x + ww + 0.10, -0.02, 0.10, y - 0.045, snow * 0.30, x + y)
            if door and door[0] == name:
                kit.plank_door(b, door[1], door[2], door[3], door[4], rng, reveal=0.07)
                kit.dressed(b, (door[1] + door[3] / 2, (plinth - 0.01 - st.DEEP) / 2, 0.24), (door[3] + 0.3, plinth - 0.01 + st.DEEP, 0.42), 3, uneven=0.008)
    with b.push((-width / 2 - over, 0, 0)):
        roof = kit.Roof(ridge=high + over * fall + 0.015, pitch=pitch, half_width=width + 2 * over, z0=-depth / 2 - over, z1=depth / 2 + over)
        roof.sides = (1,)
        kit.roof_frame(b, roof, width + over, -depth / 2, depth / 2, rng, purlins=(0.10, 0.94), rafter=0.66)
        # The high edge: a fascia under the first course, or one could look in between roof and wall.
        b.box((0.012, roof.y(0) - 0.085, 0), (0.030, 0.20, roof.z1 - roof.z0 - 0.02), kit.DARK[0], bevel=0.004)
        n = 5
        for k in range(n):  # the overhang's underside on the high side
            z0, z1 = roof.z0 + 0.04, roof.z1 - 0.04
            s0, s1 = 0.02 + (over + 0.02) * k / n, 0.02 + (over + 0.02) * (k + 1) / n - 0.003
            b.poly([(s0, roof.y(s0) - 0.03, z0), (s1, roof.y(s1) - 0.03, z0), (s1, roof.y(s1) - 0.03, z1), (s0, roof.y(s0) - 0.03, z1)], kit.DARK[k % 2])
        if snow:
            edge = [roof.at(1, roof.length + 0.04, roof.z0, 0.035), roof.at(1, roof.length + 0.04, roof.z1, 0.035), roof.at(1, 0.0, roof.z1, 0.035), roof.at(1, 0.0, roof.z0, 0.035)]
            b.roof_plane(*edge, 0.034, "ShingleRoof")
            kit.snow_roof(b, roof, snow, seed, nz=14, ns=16, held=0.35)
            kit.icicles(b, roof, rng, count=round(8.0 * (roof.z1 - roof.z0)), longest=0.16)
        else:
            kit.shingles(b, roof, rng)
    if snow and limit:
        slope.snow_bank(b, (-width / 2 - 0.05, -depth / 2 - 0.05, width / 2 + 0.05, depth / 2 + 0.05), limit, bank, seed + 5, step=0.50, rows=8)
    return walls
