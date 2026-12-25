"""KESTREL 1950s ski rental (kestrel.building.ski_rental), plain and under snow.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_ski_rental.py

A boarded shop by the practice slope (#2292): one storey on a stone foot, its whole front under a shingled canopy so that people
try boots and skis in the dry. Left of the door the shop window, right of it the racks with what is for hire, and a bench.
"""

import math
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_alpine_kit as kit  # noqa: E402
import kestrel_art as art  # noqa: E402
import kestrel_ski_kit as skis  # noqa: E402
import kestrel_slope_sheets  # noqa: E402,F401  the sign's sheet
import kestrel_village_kit as village  # noqa: E402

W, D, BACK = 8.4, 5.4, -0.70
PLINTH, CANOPY = 0.32, 2.82
ROOF = kit.Roof(ridge=5.02, pitch=24.0, half_width=4.95, z0=-3.98, z1=3.50)
STOVE = (-2.2, -1.9)
kit.FOUNDATION = kit.foundation(W / 2 + 0.2, D / 2 + 0.9)

DOOR = (3.45, PLINTH, 4.55, 2.40)
SHOP = (0.62, 1.02, 2.90, 2.22)  # the shop window: three lights side by side
SIDES = {"right": [(1.0, 1.22, 1.9, 2.12), (3.3, 1.22, 4.2, 2.12)], "left": [(1.1, 1.22, 2.0, 2.12), (3.4, 1.22, 4.3, 2.12)], "back": [(1.3, 1.22, 2.2, 2.12), (3.95, 1.50, 4.45, 2.12), (6.2, 1.22, 7.1, 2.12)]}
RACK = (4.98, 8.12)
RAIL_Y, RAIL_Z, FOOT_Z = 1.30, 0.225, 0.40  # so steep that the longest ski ends before the wall


def rental(snow: bool) -> art.Builder:
    b = art.Builder(finish=True)
    rng = random.Random(1953)
    front, rear = BACK + D / 2, BACK - D / 2
    with b.push((0, 0, BACK)):
        kit.plinth(b, W + 0.10, D + 0.10, PLINTH, seed=21)
    walls = {"front": kit.Wall(b, (-W / 2, 0, front), 0, W), "right": kit.Wall(b, (W / 2, 0, front), 90, D),
             "back": kit.Wall(b, (W / 2, 0, rear), 180, W), "left": kit.Wall(b, (-W / 2, 0, rear), 270, D)}
    for name, wall in walls.items():
        gable = name in ("front", "back")
        openings = [DOOR, SHOP] if name == "front" else SIDES[name]
        with wall as w:
            kit.board_wall(b, w, PLINTH, (lambda x: ROOF.y(x - W / 2) - 0.015) if gable else (lambda x: ROOF.y(W / 2) - 0.015), rng, openings=openings, tip=0.0, storey=0.10)
            if name == "front":
                facade(b, rng, snow)
            for x0, y0, x1, y1 in SIDES.get(name, ()):
                small = x1 - x0 < 0.6
                kit.casement(b, x0, y0, x1 - x0, y1 - y0, "glassDark" if small else "glassCheck", rng, shutters=not small, bars=1, reveal=0.05, shutter="TrimVillage:red", far=name == "back")
            if name == "left":
                kit.firewood(b, 2.15, 0.02, 0.10, 1.1, 0.95, rng)
    kit.roof_frame(b, ROOF, W / 2, rear, front, rng)
    kit.shingles(b, ROOF, rng, covered=snow, ridge_boards=not snow)
    kit.snow_guard(b, ROOF, ROOF.length - 0.62, rng)
    kit.chimney(b, *STOVE, ROOF.y(STOVE[0]) - 0.12, ROOF.y(STOVE[0]) + 1.05, size=0.52)
    if snow:
        under_snow(b, walls)
    b.settle(0.012, seed=5.0, still=[((-9.0, CANOPY - 0.3, -9.0), (9.0, 9.0, 9.0))])
    return b


def facade(b, rng, snow):
    # The shop window: a deep frame, two mullions, and a sill broad enough to sit on.
    x0, y0, x1, y1 = SHOP
    third = (x1 - x0) / 3
    for k, glass in enumerate(("glassDark", "glassCheck", "glassDark")):
        kit.casement(b, x0 + k * third + 0.02, y0, third - 0.04, y1 - y0, glass, rng, shutters=False, bars=1, reveal=0.06, casing=False, sill=False)
    for k in range(4):
        b.box((x0 + k * third, (y0 + y1) / 2, 0.030), (0.10, y1 - y0 + 0.10, 0.075), "TrimVillage:red0", bevel=0.008)
    for y in (y0 - 0.05, y1 + 0.05):
        b.box(((x0 + x1) / 2, y, 0.034), (x1 - x0 + 0.20, 0.11, 0.085), "TrimVillage:red0", bevel=0.008)
    kit.plank(b, ((x0 + x1) / 2, y0 - 0.115, 0.17), (x1 - x0 + 0.34, 0.045, 0.34), "TrimTimber:brown0", rng, bevel=0.010)
    for x in (x0 + 0.2, x1 - 0.2):
        b.beam((x, y0 - 0.42, 0.02), (x, y0 - 0.15, 0.27), 0.055, 0.05, kit.HEWN, bevel=0.006)
    kit.plank_door(b, DOOR[0], DOOR[1], DOOR[2] - DOOR[0], DOOR[3] - DOOR[1], rng, reveal=0.06, paint="TrimVillage:red")
    # A plank floor under the canopy, on bearers that go on down where the ground falls away.
    n = 7
    for k in range(n):
        kit.plank(b, (W / 2, PLINTH - 0.045, 0.16 + 0.205 * k), (W - 0.10, 0.045, 0.190), rng.choice(kit.GREY), rng, bevel=0.007)
    for x in (0.35, 2.25, 4.0, 6.1, W - 0.35):
        b.box((x, (PLINTH - 0.07 - kit.FOUNDATION) / 2, 0.78), (0.17, PLINTH - 0.07 + kit.FOUNDATION, 1.36), "RubbleStone")
    village.steps(b, (DOOR[0] + DOOR[2]) / 2, 1.7, PLINTH - 0.03, 1.50, 1, rng, going=0.34, film=0.5 if snow else 0.0)
    canopy(b, rng, snow)
    width = 2.90
    b.picture(W / 2 - width / 2, 3.03, width, width * 96 / 512, 0.085, 0.034, "TrimBoards:signRental", "TrimJoinery:stain", margin=0.040)
    crossed(b, W / 2, 4.24)
    for x in (2.98, 5.02):
        kit.lamp(b, x, 2.50, reach=0.30)
    b.picture(2.98, 1.18, 0.34, 0.455, 0.040, 0.034, "TrimJoinery:prices", "TrimJoinery:stain", margin=0.028)
    with b.push((0, PLINTH - 0.02, 0)):
        kit.bench(b, 0.70, 0.0, 0.42, 1.9, rng, below=0.0)
    racks(b, rng)


def canopy(b, rng, snow):
    """The lean-to over the whole front, on four hewn posts."""
    reach, drop = 1.62, 0.28
    kit.lean_to(b, 0.0, W, CANOPY, reach, drop, rng, snow=0.20 if snow else 0.0, braces=2, seed=33.9)  # a seed whose snow has no bare patches: shingles would stick through
    y = CANOPY - drop - 0.13
    b.beam((-0.02, y, reach - 0.16), (W + 0.02, y, reach - 0.16), 0.13, 0.12, kit.HEWN, bevel=0.012)
    for x in (0.12, 2.96, 5.04, W - 0.12):
        b.box((x, (y + PLINTH - 0.05) / 2, reach - 0.16), (0.125, y - PLINTH + 0.05, 0.125), kit.HEWN, bevel=0.012)
        b.box((x, (PLINTH - 0.02 - kit.FOUNDATION) / 2, reach - 0.16), (0.26, PLINTH - 0.02 + kit.FOUNDATION, 0.26), "RubbleStone", bevel=0.02)
        for way in (-1, 1):
            if 0 < x + way * 0.5 < W:
                b.beam((x + way * 0.05, y - 0.52, reach - 0.16), (x + way * 0.50, y - 0.05, reach - 0.16), 0.07, 0.06, kit.HEWN, bevel=0.007)


def racks(b, rng):
    """What is for hire, in the order of its length: skis on pegs along the wall, poles between them."""
    x0, x1 = RACK
    b.beam((x0, RAIL_Y, RAIL_Z - 0.03), (x1, RAIL_Y, RAIL_Z - 0.03), 0.10, 0.045, "TrimTimber:brown0", bevel=0.007)
    for k in range(4):  # blocks that hold the rail off the wall
        b.box((x0 + 0.06 + (x1 - x0 - 0.12) * k / 3, RAIL_Y, (RAIL_Z - 0.05) / 2), (0.09, 0.085, RAIL_Z - 0.05), kit.HEWN, bevel=0.006)
    b.box(((x0 + x1) / 2, PLINTH + 0.05, FOOT_Z + 0.10), (x1 - x0, 0.10, 0.045), "TrimTimber:brown0", bevel=0.007)
    pairs = 9
    pitch = (x1 - x0 - 0.30) / (pairs - 1)
    lacquers = ("honey", "hickory", "redLacquer", "honey", "blueLacquer", "hickory", "redLacquer", "blackLacquer", "honey")
    for k in range(pairs):
        x, length = x0 + 0.15 + pitch * k, 1.62 + 0.055 * k + rng.uniform(-0.02, 0.02)
        b.tube((x + pitch / 2, RAIL_Y + 0.01, RAIL_Z - 0.02), (x + pitch / 2, RAIL_Y + 0.05, RAIL_Z + 0.13), 0.012, "TrimSki:hickory", sides=6)
        if k == 5:
            continue  # out on the slope
        roll = rng.uniform(-0.02, 0.02)
        for side in (-1, 1):
            dy, dz = RAIL_Y - PLINTH, RAIL_Z - FOOT_Z
            long = math.hypot(dy, dz)
            lean = roll + side * 0.006
            with b.push_axes((x + side * 0.047, PLINTH, FOOT_Z + rng.uniform(-0.015, 0.015)), (math.cos(lean), -math.sin(lean) * dy / long, 0), (math.sin(lean) * long, dy, dz)):
                skis.ski(b, length, lacquers[k], line=False, plain=True)
    for x in (x0 + 0.15 + pitch * 4.93, x0 + 0.15 + pitch * 5.10):
        with b.push_axes((x, PLINTH, FOOT_Z - 0.03), (1, 0, 0), (0.03, RAIL_Y - PLINTH, RAIL_Z - FOOT_Z + 0.05)):
            skis.pole(b, 1.25, 1)


def crossed(b, x, y):
    """Two worn-out skis nailed crosswise under the ridge: the oldest sign of the trade."""
    for turn, front in ((0.88, 0.050), (-0.88, 0.078)):
        c, s = math.cos(turn), math.sin(turn)
        long = 1.30
        with b.push_axes((x - s * long / 2, y - c * long / 2 - 0.10, front), (c, -s, 0), (s, c, 0)):
            skis.ski(b, long, "hickory", line=False, binding=False, plain=True)
    kit.bolt(b, (x, y - 0.10, 0.108), (0, 0, 1))


def under_snow(b, walls):
    kit.snow_roof(b, ROOF, 0.30, seed=6.1, holes=[(*STOVE, 0.42)])
    kit.icicles(b, ROOF, random.Random(12))
    x, z = STOVE
    kit.snow_cap(b, x - 0.36, x + 0.36, z - 0.36, z + 0.36, ROOF.y(x) + 1.015, 0.15, 1.4, n=7)

    def bank(side, x):
        """The front is a trodden yard; behind and beside the shop it lies as it fell."""
        if side == "front":
            return 0.05 + 0.30 * kit.smooth01((0.5 - x) / 0.5) + 0.34 * kit.smooth01((x - W + 0.6) / 0.6)
        return {"right": 0.50, "back": 0.74, "left": 0.55}[side]

    kit.snow_bank(b, (-W / 2, BACK - D / 2, W / 2, BACK + D / 2 + 1.56), (-5.1, -4.1, 5.1, 4.3), bank, 3.1)
    for name in ("right", "back", "left"):
        with walls[name]:
            for x0, y0, x1, _ in SIDES[name]:
                kit.sill_snow(b, x0, x1, y0, x0, reveal=0.05)
            if name == "left":
                kit.snow_cap(b, 2.14, 3.26, 0.10, 0.46, 1.015, 0.13, 2.7)


if __name__ == "__main__":
    art.run(__file__, {"SkiRental": rental(False), "SkiRentalSnow": rental(True)})
