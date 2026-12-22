"""KESTREL snow gun of the early 1960s: compressed air and water meet in a nozzle on a tripod, fed by two hoses.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_snow_gun.py

Bare, and iced up after a night's work. The nozzle's mouth, where the plume starts, is in README.md.
"""

import math
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_machine_kit as mk  # noqa: E402
import kestrel_slope_kit as slope  # noqa: E402

APEX = 0.92  # the swivel over the pivot
RAISE = 38.0  # degrees the gun points above level, towards +Z
DIRECTION = (0.0, math.sin(math.radians(RAISE)), math.cos(math.radians(RAISE)))


def on_gun(t: float, up: float = 0.0):
    """A point on the gun's axis, `t` metres in front of the swivel, `up` above the axis."""
    _, sy, cz = DIRECTION
    return (0.0, APEX + 0.085 + sy * t + cz * up, cz * t - sy * up)


def gun(iced: bool = False) -> art.Builder:
    b = art.Builder(finish=True)
    rng = random.Random(1963)
    # The tripod: three gas pipes with flattened feet, one ahead and two behind, tied by a chain so they cannot spread.
    feet = [(0.0, 0.62), (-0.56, -0.44), (0.56, -0.44)]
    for x, z in feet:
        d = math.hypot(x, z)
        ux, uz = x / d, z / d
        b.tube((ux * 0.045, APEX - 0.035, uz * 0.045), (x * 0.97, 0.03, z * 0.97), 0.0175, mk.ZINC, sides=9)
        b.tube((x * 0.97, 0.03, z * 0.97), (x * 1.06, -0.20, z * 1.06), 0.0135, mk.STEEL, sides=7, radius_b=0.004)
        b.lathe((x * 0.985, 0.012, z * 0.985), (0, 1, 0), [(0.0, -0.006), (0.055, -0.006), (0.055, 0.003), (0.018, 0.010)], mk.GREY, segments=12)
        b.box((ux * 0.050, APEX - 0.040, uz * 0.050), (0.052, 0.062, 0.030), mk.GREY, yaw=math.degrees(math.atan2(ux, uz)) + 90, bevel=0.006)
        b.tube((ux * 0.050 - uz * 0.024, APEX - 0.045, uz * 0.050 + ux * 0.024), (ux * 0.050 + uz * 0.024, APEX - 0.045, uz * 0.050 - ux * 0.024), 0.008, mk.ZINC, sides=6)
    mids = [(x * 0.62, 0.36, z * 0.62) for x, z in feet]
    for a, c in zip(mids, mids[1:] + mids[:1]):
        slope.hang(b, a, c, 0.045, 0.0042, mk.STEEL, n=6, sides=4)
    # The swivel: a turntable with a clamp, and a fork the gun tilts in.
    b.lathe((0, APEX - 0.055, 0), (0, 1, 0), [(0.0, 0.0), (0.050, 0.0), (0.062, 0.012), (0.062, 0.040), (0.040, 0.050), (0.040, 0.058), (0.0, 0.060)], mk.GREY, segments=16)
    for sx in (-1, 1):
        b.plate([(sx * 0.066, APEX, -0.030), (sx * 0.066, APEX, 0.030), (sx * 0.066, APEX + 0.115, 0.020), (sx * 0.066, APEX + 0.115, -0.020)][:: sx], (sx, 0, 0), 0.009, mk.GREY, bevel=0.002)
    b.box((0, APEX + 0.006, 0), (0.142, 0.012, 0.060), mk.GREY, bevel=0.002)
    b.tube((-0.094, APEX + 0.085, 0), (0.088, APEX + 0.085, 0), 0.0095, mk.ZINC, sides=8)
    b.beam((-0.098, APEX + 0.060, 0.012), (-0.098, APEX + 0.125, -0.022), 0.018, 0.008, mk.ZINC, up=(1, 0, 0), bevel=0.002)
    # The gun: rear cap, mixing chamber, cone and brass nozzle, all turned on one axis.
    b.lathe(on_gun(0.0), DIRECTION, [(0.0, -0.205), (0.040, -0.205), (0.052, -0.195), (0.052, -0.160), (0.060, -0.155), (0.060, -0.120), (0.052, -0.115), (0.0525, 0.085), (0.060, 0.090), (0.060, 0.122), (0.050, 0.128)], mk.GREY, segments=20)
    b.lathe(on_gun(0.0), DIRECTION, [(0.050, 0.128), (0.030, 0.235), (0.030, 0.262)], mk.RED, segments=20)
    b.lathe(on_gun(0.0), DIRECTION, [(0.030, 0.262), (0.037, 0.264), (0.037, 0.296), (0.031, 0.300), (0.022, 0.296), (0.016, 0.262), (0.0, 0.255)], mk.BRASS, segments=18)
    b.push_axes(on_gun(0.106), (1, 0, 0), DIRECTION)
    for k in range(6):
        a = math.tau * (k + 0.5) / 6
        b.tube((math.cos(a) * 0.0535, -0.024, math.sin(a) * 0.0535), (math.cos(a) * 0.0535, 0.026, math.sin(a) * 0.0535), 0.0052, mk.ZINC, sides=6)
    b.pop()
    b.box((0.0, on_gun(0.0)[1], on_gun(0.0)[2]), (0.124, 0.040, 0.040), mk.GREY, bevel=0.008)  # the trunnions
    # Water comes in from below, air from behind; each has its valve, and a gauge reads the water.
    back = tuple(-v for v in DIRECTION)
    tail = on_gun(-0.205)
    b.tube(tail, mk.along(tail, back, 0.045), 0.026, mk.ZINC, sides=10)
    mk.gate_valve(b, mk.along(tail, back, 0.115), DIRECTION, (0.0, DIRECTION[2], -DIRECTION[1]), 0.031, 0.060)
    air_end = mk.along(tail, back, 0.225)
    mk.hose_coupling(b, air_end, DIRECTION)
    elbow = on_gun(-0.055)
    b.pipe([elbow, (0.110, elbow[1] - 0.010, elbow[2]), (0.150, elbow[1] - 0.060, elbow[2] - 0.050), (0.150, elbow[1] - 0.115, elbow[2] - 0.110)], 0.026, mk.ZINC, sides=10, bend=0.05, steps=3)
    down = mk.unit((0.0, -0.055, -0.060))
    water = mk.along((0.150, elbow[1] - 0.115, elbow[2] - 0.110), down, 0.065)
    mk.gate_valve(b, water, down, (1.0, 0.0, 0.0), 0.031, 0.060)
    water_end = mk.along(water, down, 0.105)
    mk.hose_coupling(b, water_end, down)
    mk.gauge(b, (0.112, elbow[1] + 0.082, elbow[2] - 0.004), (0.55, 0.0, -1.0))
    b.tube((0.112, elbow[1] + 0.020, elbow[2]), (0.112, elbow[1] + 0.050, elbow[2] - 0.002), 0.009, mk.ZINC, sides=7)
    # The hoses fall to the snow and run off behind, one over the other as they were dragged.
    y = mk.HOSE + 0.004
    mk.hose(b, [mk.along(air_end, DIRECTION, -0.05), mk.along(air_end, back, 0.22), (-0.10, 0.10, -0.92), (-0.16, y, -1.12), (-0.05, y, -1.62), (0.10, y, -2.10), (0.06, y, -2.42)], bend=0.20)
    mk.hose(b, [mk.along(water_end, down, -0.05), mk.along(water_end, down, 0.22), (0.17, 0.10, -0.66), (0.22, y, -0.86), (0.34, y, -1.40), (0.24, y, -1.92), (0.36, y, -2.42)], material=mk.GREY, bend=0.20)
    mk.hose_coupling(b, (0.0585, y, -2.44), (0.12, 0, 1))
    mk.hose_coupling(b, (0.3635, y, -2.44), (-0.20, 0, 1))
    if iced:
        # Fine spray freezes on whatever faces the plume: the nozzle grows a collar, the legs sleeves, the chain a fringe.
        b.lathe(on_gun(0.0), DIRECTION, [(0.053, 0.135), (0.068, 0.165), (0.058, 0.205), (0.070, 0.245), (0.062, 0.285), (0.045, 0.312), (0.030, 0.306)], "Ice", segments=11)
        for x, z in feet:
            for t in (0.18, 0.34, 0.52, 0.70, 0.86):
                p = (x * 0.97 * t + 0.045 * x * (1 - t), (APEX - 0.035) * (1 - t) + 0.03 * t, z * 0.97 * t + 0.045 * z * (1 - t))
                r = rng.uniform(0.024, 0.036)
                b.lathe(p, (x * 0.92, 0.03 - APEX, z * 0.92), [(0.017, -0.055), (r, -0.020), (r * 0.85, 0.020), (0.017, 0.060)], "Ice", segments=8)
        for a, c in zip(mids, mids[1:] + mids[:1]):
            for k in range(1, 6):
                u = k / 6
                p = tuple(q + (w - q) * u for q, w in zip(a, c))
                b.tube((p[0], p[1] - 0.045 * 4 * u * (1 - u), p[2]), (p[0], p[1] - 0.045 * 4 * u * (1 - u) - rng.uniform(0.03, 0.11), p[2]), 0.0075, "Ice", sides=5, radius_b=0.0012, caps=False)
        for t in (-0.16, -0.08, 0.02, 0.11, 0.20):
            p = on_gun(t, -0.050 if t < 0.1 else -0.036)
            b.tube(p, (p[0] + rng.uniform(-0.01, 0.01), p[1] - rng.uniform(0.05, 0.15), p[2]), 0.009, "Ice", sides=5, radius_b=0.0015, caps=False)
        for k, (x, z) in enumerate(feet):
            slope.snow_mound(b, x, z, 0.24, 0.24, 0.13, 3.0 + k, below=0.30, sides=9, rings=3)
        slope.snow_mound(b, 0.02, -1.15, 0.42, 0.34, 0.085, 7.0, below=0.30, sides=10, rings=3)
        slope.snow_mound(b, 0.22, -2.05, 0.38, 0.30, 0.075, 8.0, below=0.30, sides=10, rings=3)
    return b


if __name__ == "__main__":
    art.run(__file__, {"SnowGun": gun(), "SnowGunIced": gun(True)})
