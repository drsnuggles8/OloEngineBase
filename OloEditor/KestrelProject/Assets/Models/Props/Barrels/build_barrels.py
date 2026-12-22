"""KESTREL barrels and crates: an oak barrel of twenty staves, standing, lying and in a group with bottle crates, and snowed.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_barrels.py

See README.md beside this file.
"""

import math
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_prop_kit as props  # noqa: E402
import kestrel_slope_kit as slope  # noqa: E402

OAK, HOOP, BEECH = props.OAK, props.HOOP, props.BEECH
HEIGHT, BELLY, END = 0.86, 0.315, 0.262


def swell(t: float) -> float:
    """The barrel's radius at t of its height."""
    return END + (BELLY - END) * (1 - (2 * t - 1) ** 2)


def barrel(b: art.Builder, seed: int, bung: float | None = 90.0):
    """A barrel standing at the frame's origin: staves with their grain upright and a joint between them, five hoops, two heads."""
    rng = random.Random(seed)
    staves, rows = 20, 7
    _, v0, _, v1 = b._band_rect(OAK)
    wide = math.tau * BELLY / staves / 2.0  # in tiles
    edges, at = [], 0.0
    widths = [rng.uniform(0.75, 1.25) for _ in range(staves)]
    for w in widths:
        edges.append(at / sum(widths) * math.tau)
        at += w
    edges.append(math.tau)
    for k in range(staves):
        g0, g1 = edges[k] + 0.006, edges[k + 1] - 0.006
        shift, base = rng.random(), v0 + (v1 - v0 - wide) * rng.random()
        proud = rng.uniform(-0.0012, 0.0012)

        def stave(u: float, v: float, g0=g0, g1=g1, proud=proud):
            r = swell(v) + proud - 0.0035 * abs(2 * u - 1) ** 6
            g = g0 + (g1 - g0) * u
            return (math.sin(g) * r, HEIGHT * v, math.cos(g) * r)

        mid = (g0 + g1) / 2
        b.sheet(stave, 2, rows, OAK, facing=(math.sin(mid), 0, math.cos(mid)), uv=lambda u, v, s=shift, q=base: (s + v * HEIGHT / 2.0, q + wide * u))
    b.lathe((0, 0, 0), (0, 1, 0), [(END - 0.006, 0.0), (BELLY * 0.90, HEIGHT * 0.25), (BELLY * 0.955, HEIGHT * 0.5), (BELLY * 0.90, HEIGHT * 0.75), (END - 0.006, HEIGHT)], "TrimSlope:iron", segments=20)  # the dark between the staves
    for t in (0.030, 0.155, 0.335, 0.665, 0.845, 0.970):
        w = 0.021 if 0.1 < t < 0.9 else 0.025
        lo, hi = max(0.0, t - w / HEIGHT), min(1.0, t + w / HEIGHT)
        b.lathe((0, 0, 0), (0, 1, 0), [(swell(lo) - 0.002, HEIGHT * lo), (swell(lo) + 0.0045, HEIGHT * lo), (swell(hi) + 0.0045, HEIGHT * hi), (swell(hi) - 0.002, HEIGHT * hi)], HOOP, segments=24)
    for y, up in ((0.028, -1), (HEIGHT - 0.028, 1)):  # the heads lie in a groove below the chimes; four boards each
        r = END - 0.012
        for k in range(4):
            x0, x1 = -r + 2 * r * k / 4 + 0.0015, -r + 2 * r * (k + 1) / 4 - 0.0015
            pts = [(x0 + (x1 - x0) * i / 4, math.sqrt(max(0.0, r * r - (x0 + (x1 - x0) * i / 4) ** 2))) for i in range(5)]
            outline = [(x, y, z) for x, z in pts] + [(x, y, -z) for x, z in pts[::-1] if z > 1e-6]
            keep = []
            for p in outline:
                if not keep or math.dist(p, keep[-1]) > 1e-4:
                    keep.append(p)
            face = b.poly(keep, OAK)
            face.normal_update()
            if face.normal.z * up < 0:
                face.normal_flip()
        ring = [(END - 0.004, HEIGHT if up > 0 else 0.0), (END - 0.012, HEIGHT if up > 0 else 0.0), (END - 0.012, y)]
        b.lathe((0, 0, 0), (0, 1, 0), ring, OAK, segments=20)
    if bung is not None:
        a = math.radians(bung)
        b.lathe((math.sin(a) * BELLY, HEIGHT / 2, math.cos(a) * BELLY), (math.sin(a), 0, math.cos(a)), [(0.027, -0.006), (0.025, 0.012), (0.0, 0.014)], BEECH, segments=10)


def standing(snow: float = 0.0) -> art.Builder:
    b = art.Builder(finish=True)
    barrel(b, 1)
    if snow:
        b.lathe((0, HEIGHT - 0.030, 0), (0, 1, 0), [(END - 0.014, 0.0), (END - 0.010, 0.034), (END + 0.006, 0.036 + snow * 0.10), (END * 0.82, 0.036 + snow * 0.30), (END * 0.45, 0.036 + snow * 0.40), (0.0, 0.036 + snow * 0.42)], "SnowSettled", segments=18)
        slope.snow_mound(b, 0, 0, 0.74, 0.70, 0.26, 2.0)
    return b


def crate(b: art.Builder, x: float, y: float, z: float, yaw: float, bottles: int = 0):
    """A bottle crate of beech slats with iron corners."""
    w, d, h = 0.42, 0.31, 0.255
    with b.push((x, y, z), yaw):
        for k in range(4):
            b.box((-w / 2 + w * (k + 0.5) / 4, 0.010, 0), (w / 4 - 0.008, 0.014, d), BEECH, bevel=0.002)
        for yy in (0.055, 0.135, 0.215):
            for side in (-1, 1):
                b.box((0, yy, side * (d / 2 - 0.006)), (w, 0.062, 0.012), BEECH, bevel=0.002)
                if not (yy > 0.2):
                    b.box((side * (w / 2 - 0.006), yy, 0), (0.012, 0.062, d - 0.024), BEECH, bevel=0.002)
        for side in (-1, 1):
            b.box((side * (w / 2 - 0.006), h - 0.020, 0), (0.014, 0.038, d - 0.024), BEECH, bevel=0.003)
            for s2 in (-1, 1):
                b.box((side * (w / 2 - 0.020), h / 2, s2 * (d / 2 + 0.0015)), (0.036, h, 0.003), HOOP)
                b.box((side * (w / 2 + 0.0015), h / 2, s2 * (d / 2 - 0.020)), (0.003, h, 0.036), HOOP)
        b.box((0, h - 0.060, 0), (0.010, 0.09, d - 0.024), BEECH)
        for k in range(bottles):
            bx, bz = -w / 2 + 0.062 + 0.099 * (k % 4), -0.092 + 0.092 * (k // 4)
            b.lathe((bx, 0.018, bz), (0, 1, 0), [(0.0, 0.0), (0.034, 0.0), (0.035, 0.010), (0.035, 0.155), (0.014, 0.215), (0.0135, 0.262), (0.016, 0.264), (0.016, 0.278), (0.0, 0.279)], "TrimJoinery:green1", segments=9)


def group(snow: float = 0.0) -> art.Builder:
    """Behind the restaurant: two barrels standing, one on its side on wedges, crates with empties."""
    b = art.Builder(finish=True)
    b.push((0, 0, -0.19))
    with b.push((-0.62, 0, -0.10), 25):
        barrel(b, 2)
    with b.push((0.04, 0, -0.22), 160):
        barrel(b, 3)
    c, s = math.cos(math.radians(14)), math.sin(math.radians(14))
    b.push_axes((0.30 - 0.43 * c, BELLY + 0.012, 0.50 + 0.43 * s), (0, 0, 1), (c, 0, -s))
    barrel(b, 4, bung=None)
    b.pop()
    for t in (0.14, 0.72):  # the lying barrel's wedges
        x, z = 0.30 - 0.43 * c + 0.86 * t * c, 0.50 + 0.43 * s - 0.86 * t * s
        for side in (-1, 1):
            b.plate([(x + side * 0.12 * s - 0.03, 0.0, z + side * 0.12 * c), (x + side * 0.27 * s - 0.03, 0.0, z + side * 0.27 * c), (x + side * 0.27 * s - 0.03, 0.105, z + side * 0.27 * c)][:: -side], (c, 0, -s), 0.06, BEECH)
    crate(b, 0.72, 0.0, -0.20, 8, bottles=0)
    crate(b, 0.735, 0.262, -0.19, -5, bottles=10)
    if snow:
        for x, z, k in ((-0.62, -0.10, 1.0), (0.04, -0.22, 2.0)):
            b.lathe((x, HEIGHT - 0.030, z), (0, 1, 0), [(END - 0.014, 0.0), (END - 0.010, 0.034), (END + 0.006, 0.036 + snow * 0.10), (END * 0.82, 0.036 + snow * (0.28 + 0.03 * k)), (END * 0.45, 0.036 + snow * 0.40), (0.0, 0.036 + snow * 0.42)], "SnowSettled", segments=18)

        def saddle(u: float, v: float):
            """Snow along the lying barrel's back, thinning out to nothing down its flanks and towards its ends."""
            t, g = 0.03 + 0.94 * u, math.radians(-50 + 100 * v)
            thick = snow * 0.42 * slope.run_out(abs(2 * v - 1)) * slope.run_out(max(0.0, abs(2 * u - 1) - 0.72) / 0.28) - 0.004
            r = swell(t) + 0.004 + thick
            along = -0.43 + HEIGHT * t
            return (0.30 + c * along + s * math.sin(g) * r, BELLY + 0.012 + math.cos(g) * r, 0.50 - s * along + c * math.sin(g) * r)

        b.sheet(saddle, 14, 10, "SnowSettled", facing=(0, 1, 0))
        slope.snow_pad(b, 0.52, 0.95, -0.35, -0.03, 0.52, snow * 0.40, 4.0, nx=9, nz=8)
        slope.snow_mound(b, 0.05, 0.24, 1.40, 1.00, 0.20, 8.0, sides=26, hollow=0.7)
    b.pop()
    return b


if __name__ == "__main__":
    art.run(__file__, {"Barrel": standing(), "BarrelSnow": standing(0.34), "BarrelGroup": group(), "BarrelGroupSnow": group(0.34)})
