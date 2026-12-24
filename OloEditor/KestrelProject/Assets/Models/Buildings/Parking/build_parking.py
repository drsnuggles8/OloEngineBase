"""KESTREL 1950s car park (kestrel.building.parking, 32 x 0.55 x 24 m): gravel in summer, ploughed in winter.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_parking.py

Two rows of twelve bays along one aisle (#2147), as at the Patscherkofel cable car in January 1960: a yard of rolled gravel on a
rubble wall, a log to stop the wheels in each bay, whitewashed stones between them; in winter the same yard ploughed down to
packed snow, wheel tracks in the aisle, and what the plough moved in long ridges behind the cars.
"""

import math
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_alpine_kit as kit  # noqa: E402
import kestrel_art as art  # noqa: E402
import kestrel_village_kit as village  # noqa: E402

HX, HZ = 15.92, 11.92  # half the yard
BAYS, BAY = 12, 2.5
STOP = 10.35  # |z| of the wheel stops
kit.FOUNDATION = kit.foundation(HX, HZ)
RUTS = (-2.55, -1.25, 1.15, 2.45)  # z of the wheel tracks, two vehicles' worth


def lines(half, coarse, fine):
    """Grid lines from -half to half: `coarse` metres apart, and a rut's own five lines at each place in `fine`."""
    out = {round(-half + 2 * half * k / round(2 * half / coarse), 3) for k in range(round(2 * half / coarse) + 1)}
    for z in fine:
        out = {v for v in out if abs(v - z) > 0.30 or abs(v) == half} | {round(z + d, 3) for d in (-0.24, -0.11, 0.0, 0.11, 0.24)}
    return sorted(out)


def surface(b, xs, zs, height, material, warp=lambda x, z: (x, z)):
    """The yard as one sheet over the grid, `material(x, z)` for each cell; `warp` moves the grid's points sideways."""
    at = [[warp(x, z) for x in xs] for z in zs]
    verts = [[b.bm.verts.new(art.to_blender(b.world((x, height(x, z), z)))) for x, z in row] for row in at]
    for j in range(len(zs) - 1):
        for i in range(len(xs) - 1):
            face = b.bm.faces.new([verts[j + 1][i], verts[j + 1][i + 1], verts[j][i + 1], verts[j][i]])
            corners = (at[j][i], at[j][i + 1], at[j + 1][i], at[j + 1][i + 1])
            b._paint([face], material(sum(x for x, _ in corners) / 4, sum(z for _, z in corners) / 4), True)


def rut(z, deep):
    return -deep * sum(math.exp(-(((z - r) / 0.12) ** 2)) - 0.35 * math.exp(-(((abs(z - r) - 0.21) / 0.07) ** 2)) for r in RUTS)


def border(b, top=0.075):
    """The rubble wall the yard stands on where the ground falls away."""
    for origin, yaw, length in (((-HX, 0, HZ), 0, 2 * HX), ((HX, 0, HZ), 90, 2 * HZ), ((HX, 0, -HZ), 180, 2 * HX), ((-HX, 0, -HZ), 270, 2 * HZ)):
        with kit.Wall(b, origin, yaw, length) as w:
            village.rubble_wall(b, w, min(0.0, top - 0.05), top, (), below=kit.FOUNDATION, rough=0.0, cell=2.4, proud=0.0)


def summer() -> art.Builder:
    b = art.Builder(finish=True)
    rng = random.Random(1956)
    border(b)

    def height(x, z):
        edge = min(HX - abs(x), HZ - abs(z))
        return 0.075 + (0.035 * kit.ripple(x * 0.35, z * 0.35, 2.0) + 0.05 * (1 - (z / HZ) ** 2) + rut(z, 0.030 * (0.7 + 0.3 * kit.ripple(x * 0.5, z, 4.0)))) * kit.smooth01(edge / 1.2)

    surface(b, lines(HX, 1.33, ()), lines(HZ, 1.2, RUTS), height, lambda x, z: "GravelYard")
    for side in (-1, 1):
        for k in range(BAYS):
            x = (k - (BAYS - 1) / 2) * BAY + rng.uniform(-0.05, 0.05)
            z = side * STOP + rng.uniform(-0.05, 0.05)
            y = height(x, z)
            turn = rng.uniform(-1.6, 1.6)
            with b.push((x, y + 0.095, z), turn):
                half = rng.uniform(0.88, 1.0)
                b.tube((-half, 0, 0), (half, rng.uniform(-0.01, 0.01), 0), 0.115, rng.choice(("TrimTimber:grey0", "TrimTimber:grey1", "TrimTimber:hewn")), sides=9, radius_b=0.10, caps=False)
                for end, out in ((-half, -1), (half, 1)):
                    r = 0.115 if out < 0 else 0.10
                    village.log_end(b, [(end, r * math.sin(math.tau * i / 9), r * math.cos(math.tau * i / 9)) for i in range(9)], (out, 0, 0), rng.random())
                for px in (-half + 0.28, half - 0.28):  # the iron pins that hold it
                    b.tube((px, 0.09, 0), (px, 0.135, 0), 0.014, "TrimJoinery:iron", sides=6)
        for k in range(BAYS + 1):  # whitewashed stones between the bays
            x = (k - BAYS / 2) * BAY + rng.uniform(-0.06, 0.06)
            z = side * (STOP - 0.1) + rng.uniform(-0.08, 0.08)
            made = village.boulder(b, (x, height(x, z) + 0.075, z), (rng.uniform(0.24, 0.32), 0.21, rng.uniform(0.22, 0.30)), rng.randrange(10**6), steps=1)
            b._paint(made, "TrimJoinery:white", True)
            for f in made:
                f[b._explicit] = 0
        # A low rail of poles along both long edges, on stub posts.
        z, n = side * (HZ - 0.42), 12
        for k in range(n + 1):
            x = -HX + 0.5 + (2 * HX - 1.0) * k / n
            b.box((x, 0.18, z), (0.15, 0.66, 0.15), kit.HEWN, bevel=0.012)
        for k in range(n):
            a, c = (-HX + 0.5 + (2 * HX - 1.0) * i / n for i in (k, k + 1))
            b.tube((a - 0.12, 0.43 + rng.uniform(-0.015, 0.015), z - side * 0.115), (c + 0.12, 0.43 + rng.uniform(-0.015, 0.015), z - side * 0.115), 0.062, rng.choice(kit.GREY), sides=7, radius_b=0.050)
    for x, z in ((-HX + 0.55, 4.2), (-HX + 0.55, -4.2), (HX - 0.55, 4.2), (HX - 0.55, -4.2)):  # stones at the two ways in
        village.boulder(b, (x, 0.20, z), (0.75, 0.55, 0.62), round(abs(x * 100 + z)), steps=2)
    return b


def winter() -> art.Builder:
    b = art.Builder(finish=True)
    border(b, top=-0.02)  # the snow runs out over it

    def foot(x, z):
        """How far the foot of the ridge behind a row wanders in z, and that of the heap in x: slowly, the grid is half a metre."""
        return 0.35 * kit.ripple(x * 0.18, 0.0, 3.0 if z > 0 else 7.0), 0.5 * kit.ripple(z * 0.16, 1.0, 5.0)

    def warp(x, z):
        """The grid follows the feet, so that packed and settled snow meet in a line and not in steps of one cell."""
        along, heap = foot(x, z)
        near = kit.smooth01((abs(z) - 8.0) / 1.8) * (1 - kit.smooth01((abs(z) - 10.6) / 1.1))
        far = kit.smooth01((x - 10.6) / 2.2) * (1 - kit.smooth01((x - 14.0) / 1.7))
        return x + heap * far, z + along * near * (1 if z > 0 else -1)

    def ridge(x, z):
        """0 in the yard, up to 1 on a ridge: behind both rows, and heaped at the closed end of the aisle."""
        wander, closed = foot(x, z)
        back = kit.smooth01((abs(z) - (STOP - 0.15 + wander)) / 0.75) * kit.smooth01((HZ + 0.10 - abs(z)) / 0.75)
        heap = kit.smooth01((x - (HX - 2.6 + closed)) / 0.9) * kit.smooth01((HX - 0.05 - x) / 0.6) * kit.smooth01((HZ - 0.4 - abs(z)) / 0.5)
        return max(back * kit.smooth01((HX - 0.1 - abs(x)) / 0.5), heap)

    def height(x, z):
        r = ridge(x, z)
        clods = 0.11 * kit.wild(x / 1.5, z / 1.1, 1.0) + 0.09 * kit.wild(x / 4.0, z / 3.0, 2.0)  # no finer than the grid can carry
        edge = min(HX - abs(x), HZ - abs(z))
        flat = 0.085 + (0.022 * kit.ripple(x * 0.5, z * 0.5, 6.0) + rut(z, 0.050 * (0.75 + 0.25 * kit.ripple(x * 0.4, z, 8.0))) * kit.smooth01((HX - 3.2 - x) / 1.5)) * kit.smooth01(edge / 0.6)
        return min(0.56, (flat + r * (0.40 + clods)) * kit.smooth01(edge / 0.5) - 0.012 * (1 - kit.smooth01(edge / 0.2)))

    surface(b, sorted({*lines(HX, 0.46, ()), *(s * v for s in (-1, 1) for v in (15.62, 15.80))}), sorted({*lines(HZ, 1.0, RUTS), *(s * v for s in (-1, 1) for v in (9.7, 10.1, 10.4, 10.75, 11.1, 11.4, 11.62, 11.80))}), height, lambda x, z: "SnowSettled" if ridge(x, z) > 0.12 else "SnowPacked", warp)
    # Lumps the plough broke off, along the foot of the ridges.
    rng = random.Random(1960)
    for _ in range(20):
        side = rng.choice((-1, 1))
        x, z = rng.uniform(-HX + 0.6, HX - 3.0), side * (STOP - rng.uniform(0.10, 0.80))
        village.clods(b, [(x, z)], rng, height(x, z))
    for x, z in ((-HX + 0.55, 4.2), (-HX + 0.55, -4.2)):
        village.boulder(b, (x, 0.20, z), (0.75, 0.55, 0.62), round(abs(x * 100 + z)), steps=2)
        kit.snow_foot(b, x, z, radius=0.42, height=0.13, y=0.07)
    return b


if __name__ == "__main__":
    art.run(__file__, {"Parking": summer(), "ParkingSnow": winter()})
