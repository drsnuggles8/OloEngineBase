"""KESTREL barrels and crates: an oak barrel of twenty-two staves, standing, lying and in a group with bottle crates, and snowed.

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
END_GRAIN = "TrimSlope:splitEnd"
HEIGHT, BELLY, END = 0.86, 0.315, 0.262
WALL = 0.018  # a stave's thickness at the chime
HEAD = 0.034  # how deep the head lies below the staves' ends


def swell(t: float) -> float:
    """The barrel's radius at t of its height."""
    return END + (BELLY - END) * (1 - (2 * t - 1) ** 2)


def staves(b: art.Builder, rng: random.Random, bottom: bool):
    """Twenty-two staves, no two alike: each with worn arrises, a dark joint beside it, and its end grain at the rim."""
    count, rows = 22, 6
    _, v0, _, v1 = b._band_rect(OAK)
    widths = [rng.uniform(0.70, 1.30) for _ in range(count)]
    total, at = sum(widths), rng.uniform(0, math.tau)
    across = (0.0, 0.055, 0.5, 0.945, 1.0)
    for w in widths:
        wide = math.tau * w / total
        g0, g1 = at + 0.0030, at + wide - 0.0030  # the joint: a millimetre and a half that has opened in the sun
        at += wide
        shift, high = rng.random(), wide * BELLY / 2.0
        base = v0 + max(0.0, v1 - v0 - high) * rng.random()
        proud, top = rng.uniform(-0.0014, 0.0014), rng.uniform(-0.0030, 0.0010)

        def stave(u: float, v: float, g0=g0, g1=g1, proud=proud, top=top):
            f = across[round(u * 4)]
            r = swell(v) + proud - (0.0032 if f in (0.0, 1.0) else 0.0)
            g = g0 + (g1 - g0) * f
            return (math.sin(g) * r, HEIGHT * v + (top if v > 0.99 else 0.0), math.cos(g) * r)

        mid = (g0 + g1) / 2
        b.sheet(stave, 4, rows, OAK, facing=(math.sin(mid), 0, math.cos(mid)), uv=lambda u, v, s=shift, q=base, h=high: (s + v * HEIGHT / 2.0, q + h * across[round(u * 4)]))
        for y, way in ((0.0, -1), (HEIGHT + top, 1)) if bottom else ((HEIGHT + top, 1),):  # the chime: end grain, then a bevel down to the head
            def on(f: float, r: float, dy: float, y=y, way=way, g0=g0, g1=g1):
                g = g0 + (g1 - g0) * f
                return (math.sin(g) * r, y - way * dy, math.cos(g) * r)

            outer, inner = END + proud, END - WALL * 0.62
            for f0, f1 in ((0.0, 0.5), (0.5, 1.0)):
                rim = [on(f0, outer - 0.002, 0.0), on(f1, outer - 0.002, 0.0), on(f1, inner, 0.0), on(f0, inner, 0.0)]
                slope_ = [on(f0, inner, 0.0), on(f1, inner, 0.0), on(f1, END - WALL * 1.25, HEAD + 0.004), on(f0, END - WALL * 1.25, HEAD + 0.004)]
                b.poly(rim if way > 0 else rim[::-1], END_GRAIN)
                b.poly(slope_ if way > 0 else slope_[::-1], OAK)
    # What shows in the joints: the dark inside.
    b.lathe((0, 0, 0), (0, 1, 0), [(swell(t) - 0.0075, HEIGHT * t) for t in (0.012, 0.26, 0.5, 0.74, 0.988)], slope.IRON, segments=22)
    for y, way in ((0.0, 1), (HEIGHT, -1)):
        if way < 0 or bottom:
            props.spun(b, (0, y, 0), (0, way, 0), [(END - WALL * 1.05, HEAD + 0.006), (END - WALL * 0.45, 0.0050), (END + 0.001, 0.0050)], slope.IRON, 22, inside=True)


def hoop(b: art.Builder, t: float, wide: float, lap: float):
    """A riveted hoop at t of the height: 2 mm of iron standing 4 mm proud of the staves, its ends lapped at angle `lap`."""
    lo, hi = max(0.002, t - wide / 2 / HEIGHT), min(0.998, t + wide / 2 / HEIGHT)
    r0, r1, y0, y1 = swell(lo) + 0.0042, swell(hi) + 0.0042, HEIGHT * lo, HEIGHT * hi
    props.spun(b, (0, 0, 0), (0, 1, 0), [(r0 - 0.0130, y0), (r0, y0 + 0.0006), (r1, y1 - 0.0006), (r1 - 0.0130, y1)], HOOP, 36)
    n, length = 3, 0.115
    ring = [lap + (k / n - 0.5) * length / r0 for k in range(n + 1)]
    out = 0.0024
    p = lambda g, r, y: (math.sin(g) * r, y, math.cos(g) * r)  # noqa: E731
    for ga, gc in zip(ring, ring[1:]):
        b.poly([p(ga, r0 + out, y0 + 0.001), p(gc, r0 + out, y0 + 0.001), p(gc, r1 + out, y1 - 0.001), p(ga, r1 + out, y1 - 0.001)], HOOP)
        b.poly([p(gc, r0 - 0.001, y0 + 0.001), p(gc, r0 + out, y0 + 0.001), p(ga, r0 + out, y0 + 0.001), p(ga, r0 - 0.001, y0 + 0.001)], HOOP)
        b.poly([p(ga, r1 - 0.001, y1 - 0.001), p(ga, r1 + out, y1 - 0.001), p(gc, r1 + out, y1 - 0.001), p(gc, r1 - 0.001, y1 - 0.001)], HOOP)
    for g, way in ((ring[0], 1), (ring[-1], -1)):
        b.poly([p(g, r0 - 0.001, y0 + 0.001), p(g, r0 + out, y0 + 0.001), p(g, r1 + out, y1 - 0.001), p(g, r1 - 0.001, y1 - 0.001)][::way], HOOP)
    for k in (-1, 1):
        g = lap + k * 0.034 / r0
        r, y = (r0 + r1) / 2 + out, (y0 + y1) / 2
        b.lathe(p(g, r, y), (math.sin(g), (r0 - r1) / (y1 - y0), math.cos(g)), [(0.0062, -0.001), (0.0050, 0.0028), (0.0, 0.0040)], HOOP, segments=6)


def head(b: art.Builder, rng: random.Random, y: float, up: int, bar: bool):
    """The head: five boards with open joints in the staves' groove; a pegged bar across the one that is opened."""
    r = END - WALL * 1.10
    cuts = [-r]
    while cuts[-1] < r - 0.075:
        cuts.append(cuts[-1] + rng.uniform(0.080, 0.125))
    cuts[-1] = r
    turn = rng.uniform(0, 180)
    with b.push((0, 0, 0), turn):
        for x0, x1 in zip(cuts, cuts[1:]):
            level = y + rng.uniform(-0.0012, 0.0012)
            a0, a1 = x0 + (0.0011 if x0 > -r else 0.0), x1 - (0.0011 if x1 < r else 0.0)
            top = [(a0 + (a1 - a0) * i / 5, math.sqrt(max(0.0, r * r - (a0 + (a1 - a0) * i / 5) ** 2))) for i in range(6)]
            outline = [(x, level, z) for x, z in top] + [(x, level, -z) for x, z in top[::-1]]
            kept = [p for k, p in enumerate(outline) if math.dist(p, outline[k - 1]) > 1e-4]
            face = b.poly(kept, OAK)
            face.normal_update()
            if art.from_blender(face.normal).dot(b.direction((0, up, 0))) < 0:
                face.normal_flip()
        b.lathe((0, y - up * 0.004, 0), (0, up, 0), [(r, 0.0), (0.0, 0.0)], slope.IRON, segments=20)
        if bar:
            b.box((0, y + up * 0.011, 0), (2 * r - 0.012, 0.022, 0.066), OAK, bevel=0.005)
            for x in (-0.72, -0.24, 0.24, 0.72):
                b.lathe((x * r, y + up * 0.022, 0.012 * (-1 if x in (-0.72, 0.24) else 1)), (0, up, 0), [(0.0085, -0.002), (0.0080, 0.0016), (0.0, 0.0022)], BEECH, segments=8)


def barrel(b: art.Builder, seed: int, bung: float | None = 90.0, bottom: bool = True):
    """A barrel standing at the frame's origin; without its `bottom` where nobody can see that it has none."""
    rng = random.Random(seed)
    staves(b, rng, bottom)
    lap = rng.uniform(0, math.tau)
    for t, wide in ((0.026, 0.040), (0.128, 0.034), (0.330, 0.034), (0.670, 0.034), (0.872, 0.034), (0.974, 0.040)):
        hoop(b, t, wide, lap + rng.uniform(-0.5, 0.5))
    if bottom:
        head(b, rng, HEAD, -1, False)
    head(b, rng, HEIGHT - HEAD, 1, True)
    if bung is not None:  # the hole in the widest stave, and the bung somebody has knocked in with a mallet
        a = math.radians(bung)
        at = (math.sin(a) * (BELLY - 0.001), HEIGHT / 2, math.cos(a) * (BELLY - 0.001))
        n = (math.sin(a), 0, math.cos(a))
        b.lathe(at, n, [(0.036, -0.002), (0.036, 0.0032), (0.027, 0.0036), (0.027, -0.002)], slope.IRON, segments=16)
        b.lathe(at, n, [(0.0245, -0.002), (0.0235, 0.017), (0.0205, 0.0205), (0.0, 0.0215)], BEECH, segments=16)


def cap(b: art.Builder, x: float, z: float, snow: float, more: float = 0.0):
    """Snow on a standing barrel: it fills the head and stands over the rim, round-shouldered."""
    d = snow * (0.42 + more)
    b.lathe((x, HEIGHT - 0.003, z), (0, 1, 0), [(END - 0.004, 0.0), (END + 0.006, 0.10 * d), (END + 0.003, 0.30 * d), (END * 0.93, 0.56 * d), (END * 0.78, 0.78 * d), (END * 0.55, 0.93 * d), (END * 0.28, 0.99 * d), (0.0, d)], "SnowSettled", segments=22)


def standing(snow: float = 0.0) -> art.Builder:
    b = art.Builder(finish=True)
    barrel(b, 1, bottom=False)
    if snow:
        cap(b, 0, 0, snow)
        slope.snow_mound(b, 0, 0, 0.74, 0.70, 0.26, 2.0)
    return b


def crate(b: art.Builder, x: float, y: float, z: float, yaw: float, bottles: int = 0, seed: int = 1):
    """A bottle crate of sawn slats, nailed to corner posts and bound with iron at the corners; the ends have a gap to grip it by."""
    w, d, h = 0.43, 0.32, 0.262
    rng = random.Random(seed)
    old, new = slope.PLANKS[1], slope.LARCH
    with b.push((x, y, z), yaw):
        for k in range(5):
            b.box((-w / 2 + w * (k + 0.5) / 5, 0.0095, 0), (w / 5 - rng.uniform(0.005, 0.010), 0.013, d - 0.004), old)
        for sx in (-1, 1):
            for sz in (-1, 1):
                b.box((sx * (w / 2 - 0.028), h / 2 + 0.004, sz * (d / 2 - 0.026)), (0.026, h - 0.012, 0.026), new)
        for r, yy in enumerate((0.048, 0.128, 0.208)):
            for side in (-1, 1):
                tone, wide = rng.choice((old, old, new)), rng.uniform(0.060, 0.068)
                lift_ = rng.uniform(-0.003, 0.003)
                b.box((rng.uniform(-0.002, 0.002), yy + lift_, side * (d / 2 - 0.0065)), (w - 0.002, wide, 0.012), tone, yaw=rng.uniform(-0.35, 0.35), bevel=0.0025)
                for sx in (-1, 1):
                    for dy in (-0.016, 0.016):
                        slope.nail(b, (sx * (w / 2 - 0.046), yy + lift_ + dy, side * (d / 2 - 0.0005)), (0, 0, side), 0.0036)
                if r != 2:
                    b.box((side * (w / 2 - 0.0065), yy + rng.uniform(-0.003, 0.003), 0), (0.012, wide, d - 0.026), rng.choice((old, new)), bevel=0.0025)
        for side in (-1, 1):
            b.box((side * (w / 2 - 0.0065), h - 0.021, 0), (0.014, 0.040, d - 0.026), old, bevel=0.004)
            for s2 in (-1, 1):  # corner irons, two nails each way
                b.box((side * (w / 2 - 0.021), h / 2 + 0.004, s2 * (d / 2 + 0.0008)), (0.042, h - 0.020, 0.0026), HOOP)
                b.box((side * (w / 2 + 0.0008), h / 2 + 0.004, s2 * (d / 2 - 0.021)), (0.0026, h - 0.020, 0.042), HOOP)
                for yy in (0.035, h - 0.035):
                    slope.nail(b, (side * (w / 2 - 0.022), yy, s2 * (d / 2 + 0.0021)), (0, 0, s2), 0.0042)
                    slope.nail(b, (side * (w / 2 + 0.0021), yy, s2 * (d / 2 - 0.022)), (side, 0, 0), 0.0042)
        b.box((0, h * 0.50, 0), (0.010, 0.15, d - 0.030), old)
        b.box((0, h * 0.50, 0.0), (w - 0.030, 0.15, 0.010), old)
        for k in range(bottles):  # empties with their porcelain stoppers hanging open
            bx, bz = -w / 2 + 0.062 + 0.102 * (k % 4), -0.094 + 0.094 * (k // 4) + (0.012 if k // 4 == 1 else 0.0)
            b.lathe((bx, 0.018, bz), (0, 1, 0), [(0.034, 0.0), (0.035, 0.150), (0.028, 0.182), (0.0145, 0.212), (0.0135, 0.258), (0.0165, 0.261), (0.0165, 0.276), (0.0, 0.272)], slope.BLACK, segments=9)
            a = rng.uniform(0, math.tau)
            c, s = math.cos(a), math.sin(a)
            b.tube((bx + c * 0.0165, 0.018 + 0.268, bz + s * 0.0165), (bx + c * 0.030, 0.018 + 0.252, bz + s * 0.030), 0.0016, slope.ZINC, sides=4)
            b.lathe((bx + c * 0.031, 0.018 + 0.248, bz + s * 0.031), (c, 0.4, s), [(0.0, -0.007), (0.0085, 0.0), (0.0, 0.007)], slope.WHITE, segments=6)


def group(snow: float = 0.0) -> art.Builder:
    """Behind the restaurant: two barrels standing, one on its side on wedges, crates with empties."""
    b = art.Builder(finish=True)
    b.push((0, 0, -0.19))
    with b.push((-0.62, 0, -0.10), 25):
        barrel(b, 2, bottom=False)
    with b.push((0.04, 0, -0.22), 160):
        barrel(b, 3, bottom=False)
    c, s = math.cos(math.radians(14)), math.sin(math.radians(14))
    b.push_axes((0.30 - 0.43 * c, BELLY + 0.012, 0.50 + 0.43 * s), (0, 0, 1), (c, 0, -s))
    barrel(b, 4, bung=None)
    b.pop()
    for t in (0.14, 0.72):  # the lying barrel's wedges
        x, z = 0.30 - 0.43 * c + 0.86 * t * c, 0.50 + 0.43 * s - 0.86 * t * s
        for side in (-1, 1):
            b.plate([(x + side * 0.12 * s - 0.03, 0.0, z + side * 0.12 * c), (x + side * 0.27 * s - 0.03, 0.0, z + side * 0.27 * c), (x + side * 0.27 * s - 0.03, 0.105, z + side * 0.27 * c)][:: -side], (c, 0, -s), 0.06, BEECH)
    crate(b, 0.72, 0.0, -0.20, 8, bottles=0, seed=3)
    crate(b, 0.735, 0.268, -0.19, -5, bottles=0 if snow else 9, seed=4)
    if snow:
        for x, z, k in ((-0.62, -0.10, 1.0), (0.04, -0.22, 2.0)):
            cap(b, x, z, snow, 0.04 * k)

        def back(u: float, v: float):
            """The lying barrel's upper side: along its length and 58 degrees down each flank."""
            t, g = 0.02 + 0.96 * u, math.radians(-58 + 116 * v)
            along, r = -0.43 + HEIGHT * t, swell(t) + 0.003
            return (0.30 + c * along + s * math.sin(g) * r, BELLY + 0.012 + math.cos(g) * r, 0.50 - s * along + c * math.sin(g) * r), (s * math.sin(g), math.cos(g), c * math.sin(g))

        def lies(u: float, v: float) -> float:
            """Deep on its back, thin and broken where the staves fall away; a hollow where a hand wiped it off."""
            side, end = abs(2 * v - 1), min(u, 1 - u) / 0.10
            wander = 0.30 * slope.wild(u * 3.1, v * 1.7, 8.0) + 0.16 * slope.wild(u * 9.0, v * 5.0, 9.0)
            full = 1 - (side / (0.80 + wander)) ** 2.4 - max(0.0, 1 - end * (0.75 + slope.wild(v * 4.0, u, 10.0))) ** 2 * 1.3
            return snow * 0.30 * math.copysign(abs(full) ** 0.62, full) * (1 + 0.35 * slope.wild(u * 5.0, v * 2.6, 11.0)) - 0.003

        slope.snow_field(b, back, lies, 20, 14, sink=0.010)
        slope.snow_pad(b, 0.52, 0.95, -0.35, -0.03, 0.52, snow * 0.40, 4.0)
        slope.snow_mound(b, 0.05, 0.24, 1.40, 1.00, 0.20, 8.0, hollow=0.7)
    b.pop()
    return b


if __name__ == "__main__":
    art.run(__file__, {"Barrel": standing(), "BarrelSnow": standing(0.34), "BarrelGroup": group(), "BarrelGroupSnow": group(0.34)})
