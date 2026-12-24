"""KESTREL 1950s kiosk for tea and sausages, 4.1 x 3.4 x 3.7 m, plain and under snow.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_kiosk.py

A boarded stand by the lift queue (#2147) with a roof that falls to the back, like the small booth beside the practice slope at Igls
in 1960: a wide counter under a striped awning, shelves of bottles behind it, the day's offer on a slate and a table to stand at.
"""

import math
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_alpine_kit as kit  # noqa: E402
import kestrel_art as art  # noqa: E402
import kestrel_village_kit as village  # noqa: E402

W, D, BACK = 3.30, 2.20, -0.42
BASE = 0.22
FRONT, REAR = BACK + D / 2, BACK - D / 2
HIGH = 0.72  # how far the roof reaches out over the counter
ROOF = kit.Roof(ridge=3.24, pitch=15.0, half_width=D + HIGH + 0.34, z0=-W / 2 - 0.36, z1=W / 2 + 0.36)
ROOF.sides = (1,)
HATCH = (0.62, 1.08, 2.56, 2.18)
DOOR = (0.55, BASE, 1.35, 2.12)
kit.FOUNDATION = kit.foundation(W / 2 + 0.3, 1.6)


def roof_y(z):
    return ROOF.y(FRONT + HIGH - z)


def kiosk(snow: bool) -> art.Builder:
    b = art.Builder(finish=True)
    rng = random.Random(1957)
    with b.push((0, 0, BACK)):
        kit.plinth(b, W + 0.06, D + 0.06, BASE, seed=31)
    walls = {"front": kit.Wall(b, (-W / 2, 0, FRONT), 0, W), "right": kit.Wall(b, (W / 2, 0, FRONT), 90, D),
             "back": kit.Wall(b, (W / 2, 0, REAR), 180, W), "left": kit.Wall(b, (-W / 2, 0, REAR), 270, D)}
    tops = {"front": lambda x: roof_y(FRONT) - 0.02, "back": lambda x: roof_y(REAR) - 0.02, "right": lambda x: roof_y(FRONT - x) - 0.02, "left": lambda x: roof_y(REAR + x) - 0.02}
    holes = {"front": [HATCH], "left": [DOOR], "right": [(0.70, 1.35, 1.50, 2.05)], "back": []}
    for name, wall in walls.items():
        with wall as w:
            kit.board_wall(b, w, BASE - 0.04, tops[name], rng, openings=holes[name], tip=0.0, board=0.19, storey=-0.7)
            if name == "front":
                counter(b, rng)
            elif name == "left":
                kit.plank_door(b, DOOR[0], DOOR[1], DOOR[2] - DOOR[0], DOOR[3] - DOOR[1], rng, reveal=0.05, glazed=False)
                b.box(((DOOR[0] + DOOR[2]) / 2, (BASE - 0.04 - kit.FOUNDATION) / 2, 0.22), (1.0, BASE - 0.04 + kit.FOUNDATION, 0.38), "RubbleStone", bevel=0.02)
            elif name == "right":
                x0, y0, x1, y1 = holes[name][0]
                kit.casement(b, x0, y0, x1 - x0, y1 - y0, "glassCheck", rng, bars=1, reveal=0.05, shutter="TrimVillage:red")
            else:
                bottles_in_crates(b, rng)
    inside(b, rng)
    with b.push((0, 0, FRONT + HIGH), yaw=90):
        kit.roof_frame(b, ROOF, HIGH + D, -W / 2, W / 2, rng, purlins=(HIGH / (HIGH + D), 0.97), rafter=0.70)
        kit.shingles(b, ROOF, rng, covered=snow, ridge_boards=not snow, piece=0.40)
    stovepipe(b, 1.05, REAR + 0.42)
    # A table to stand at, off to the side of the queue.
    village.table(b, 1.62, 0.0, FRONT + 1.22, 3, radius=0.36, cloth=None if snow else "check", top=1.06, fold=0.04)
    if snow:
        under_snow(b, walls)
    return b


def counter(b, rng):
    x0, y0, x1, y1 = HATCH
    mid, wide = (x0 + x1) / 2, x1 - x0
    for a, c, e, f in ((x0 - 0.09, y0 - 0.02, x0 + 0.015, y1 + 0.02), (x1 - 0.015, y0 - 0.02, x1 + 0.09, y1 + 0.02), (x0 - 0.13, y1 - 0.01, x1 + 0.13, y1 + 0.11)):
        kit.member(b, a, c, e, f, -0.06, 0.062, "TrimVillage:red0", 0.007)
    kit.plank(b, (mid, y0 - 0.03, 0.17), (wide + 0.42, 0.055, 0.50), "TrimTimber:brown0", rng, bevel=0.014)
    for x in (x0 + 0.02, mid, x1 - 0.02):
        b.pipe([(x, y0 - 0.46, 0.05), (x, y0 - 0.34, 0.12), (x, y0 - 0.06, 0.34)], 0.012, "TrimJoinery:iron", sides=5, bend=0.10, steps=2)
    b.approach("counter", (x0 + 0.05, 0.45, 0.50), (x1 - 0.05, 1.90, 1.55))
    village.awning(b, x0 - 0.16, x1 + 0.16, 2.47, 0.98, 0.26, valance=0.16)
    b.picture(mid - 0.62, 2.50, 1.24, 0.40, 0.082, 0.034, "TrimVillage:signKiosk", "TrimJoinery:stain", margin=0.030)
    b.picture(0.10, 1.34, 0.34, 0.604, 0.076, 0.030, "TrimVillage:poster", "TrimJoinery:stain", margin=0.022)
    b.picture(2.74, 1.22, 0.42, 0.611, 0.076, 0.032, "TrimVillage:menu", "TrimJoinery:stain", margin=0.026)
    # On the counter: a tea urn, a stack of cups, a jar of mustard with its spoon.
    y = y0 - 0.002
    b.lathe((x0 + 0.24, y, 0.10), (0, 1, 0), [(0.0, 0.0), (0.105, 0.0), (0.105, 0.03), (0.092, 0.04), (0.092, 0.30), (0.10, 0.31), (0.085, 0.35), (0.03, 0.385), (0.018, 0.41), (0.0, 0.415)], "TrimJoinery:brass", segments=14)
    b.pipe([(x0 + 0.24, y + 0.075, 0.19), (x0 + 0.24, y + 0.075, 0.245), (x0 + 0.24, y + 0.045, 0.25)], 0.009, "TrimJoinery:brass", sides=6, bend=0.015, steps=2)
    for k in range(5):
        cx, cz, level = x0 + 0.52 + 0.105 * (k % 3), 0.12 + 0.02 * (k % 2), 0.075 * (k // 3)
        b.lathe((cx, y + level, cz), (0, 1, 0), [(0.0, 0.004), (0.028, 0.0), (0.040, 0.02), (0.043, 0.072), (0.037, 0.072), (0.033, 0.02), (0.0, 0.014)], "TrimJoinery:white", segments=9)
    b.lathe((x1 - 0.30, y, 0.14), (0, 1, 0), [(0.0, 0.0), (0.045, 0.0), (0.050, 0.02), (0.050, 0.09), (0.040, 0.105), (0.0, 0.105)], "TrimJoinery:cream", segments=10)
    b.tube((x1 - 0.30, y + 0.10, 0.14), (x1 - 0.26, y + 0.17, 0.15), 0.004, "TrimTimber:grey0", sides=4)


def bottle(b, x, y, z, paint, size=1.0):
    r = 0.034 * size
    b.lathe((x, y, z), (0, 1, 0), [(0.0, 0.0), (r, 0.0), (r, 0.15 * size), (r * 0.38, 0.20 * size), (r * 0.36, 0.265 * size), (0.0, 0.265 * size)], paint, segments=7)


def inside(b, rng):
    """What the hatch shows: a boarded room a step deep, two shelves of bottles and jars, a lamp."""
    x0, x1, z0, z1 = -W / 2 + 0.05, W / 2 - 0.05, REAR + 0.06, FRONT - 0.02
    for origin, yaw, length in (((x0, 0, z0), 0, x1 - x0), ((x0, 0, z1), 90, z1 - z0), ((x1, 0, z0), 270, z1 - z0)):
        with kit.Wall(b, origin, yaw, length):
            n = round(length / 0.22)
            for k in range(n):
                a, c = length * k / n, length * (k + 1) / n
                b.poly([(a, BASE, 0), (c, BASE, 0), (c, 1.10, 0), (a, 1.10, 0)], "TrimJoinery:green0")
                b.poly([(a, 1.10, 0), (c, 1.10, 0), (c, 2.52, 0), (a, 2.52, 0)], "TrimJoinery:cream")  # painted light: the hatch is its only window
    b.poly([(x0, BASE + 0.02, z1), (x1, BASE + 0.02, z1), (x1, BASE + 0.02, z0), (x0, BASE + 0.02, z0)], "TrimTimber:grey1")
    for level in (1.28, 1.70):
        b.box((-0.05, level, z0 + 0.13), (2.6, 0.026, 0.23), "TrimJoinery:white")
        x = -1.22
        while x < 1.15:
            if rng.random() < 0.80:
                bottle(b, x, level + 0.013, z0 + 0.12 + rng.uniform(-0.02, 0.03), rng.choice(("TrimJoinery:green0", "TrimVillage:oxblood", "TrimVillage:red0", "TrimJoinery:stain", "TrimJoinery:brass")), rng.uniform(0.85, 1.15))
            x += rng.uniform(0.10, 0.17)
    b.tube((0.2, 2.50, z0 + 0.75), (0.2, 2.24, z0 + 0.75), 0.006, "TrimJoinery:iron", sides=5)
    b.lathe((0.2, 2.24, z0 + 0.75), (0, -1, 0), [(0.02, 0.0), (0.04, 0.02), (0.13, 0.085), (0.12, 0.085), (0.03, 0.03), (0.0, 0.03)], "TrimJoinery:white", segments=12)


def bottles_in_crates(b, rng):
    """Two crates of empties behind the stand."""
    for x, y, turn in ((0.55, 0.0, 4.0), (0.62, 0.29, -5.0)):
        with b.push((x, y, 0.42), turn):
            for z in (-0.14, 0.14):
                for up in (0.05, 0.17):
                    kit.member(b, -0.21, up - 0.035, 0.21, up + 0.035, z - 0.009, z + 0.009, "TrimTimber:grey0", 0.003)
            for px in (-0.20, 0.20):
                b.box((px, 0.12, 0), (0.022, 0.24, 0.30), "TrimTimber:grey1")
            b.box((0, 0.012, 0), (0.42, 0.02, 0.29), "TrimTimber:grey1")
            for i in range(4):
                for j in range(2):
                    if y > 0 and rng.random() < 0.85:
                        bottle(b, -0.14 + 0.094 * i, 0.024, -0.065 + 0.13 * j, rng.choice(("TrimJoinery:green0", "TrimVillage:oxblood")))


def stovepipe(b, x, z):
    y = roof_y(z)
    b.lathe((x, y - 0.04, z), (0, 1, 0), [(0.15, 0.0), (0.12, 0.08), (0.055, 0.13), (0.055, 0.70), (0.0, 0.70)], "TrimJoinery:zinc", segments=10)
    b.lathe((x, y + 0.70, z), (0, 1, 0), [(0.0, 0.004), (0.115, 0.0), (0.0, 0.075)], "TrimVillage:rust", segments=10)
    for k in range(3):
        a = math.tau * k / 3
        b.tube((x + 0.055 * math.cos(a), y + 0.62, z + 0.055 * math.sin(a)), (x + 0.07 * math.cos(a), y + 0.71, z + 0.07 * math.sin(a)), 0.005, "TrimJoinery:iron", sides=4, caps=False)


def under_snow(b, walls):
    with b.push((0, 0, FRONT + HIGH), yaw=90):
        kit.snow_roof(b, ROOF, 0.27, seed=6.6, nz=18, ns=26, holes=[(FRONT + HIGH - REAR - 0.42, 1.05, 0.22)])
        kit.icicles(b, ROOF, random.Random(2), count=12, longest=0.26)
    kit.snow_cap(b, 1.62 - 0.33, 1.62 + 0.33, FRONT + 0.89, FRONT + 1.55, 1.062, 0.11, 2.0, n=6)
    kit.snow_foot(b, 1.62, FRONT + 1.22, radius=0.62, height=0.27)
    with walls["right"]:
        kit.sill_snow(b, 0.70, 1.50, 1.35, 1.0, reveal=0.05)
    with walls["back"]:
        kit.snow_cap(b, 0.36, 0.88, 0.26, 0.60, 0.53, 0.12, 1.0)

    def bank(side, x):
        """The queue has trodden the front flat; the rest is as it fell."""
        if side == "front":
            return 0.03
        return {"right": 0.38, "back": 0.52, "left": 0.36 if x > 1.75 else 0.06}[side]

    kit.snow_bank(b, (-W / 2, REAR, W / 2, FRONT), (-2.35, -2.35, 2.35, 2.35), bank, 3.9, step=0.34, rows=9)


if __name__ == "__main__":
    art.run(__file__, {"Kiosk": kiosk(False), "KioskSnow": kiosk(True)})
