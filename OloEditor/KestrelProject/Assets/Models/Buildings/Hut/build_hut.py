"""KESTREL 1950s Alpine hut (kestrel.building.hut, 7 x 4 x 7 m): of logs or of stone, each plain and under snow.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_hut.py

A shelter where skiers warm up (#2147): hewn logs with crossed corners on a rubble plinth, or rubble walls to the eaves, under a
shingle roof held down by poles and stones, after the alpine huts photographed at Baad in 1956.
"""

import math
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_alpine_kit as kit  # noqa: E402
import kestrel_art as art  # noqa: E402
import kestrel_village_kit as village  # noqa: E402

W, D, BACK = 5.30, 5.10, -0.38  # walls, and how far they stand back so the porch is deep
PLINTH, COURSE, COURSES = 0.45, 0.215, 10
ROOF = kit.Roof(ridge=3.88, pitch=21.0, half_width=3.43, z0=-3.42, z1=3.42)
CHIMNEY = (1.25, -1.35)


def at(course: float, offset: bool = False) -> float:
    """The height of a log's upper edge, so openings cut whole logs."""
    return PLINTH + COURSE * course + (COURSE / 2 if offset else 0.0)


def hut(snow: bool, stone: bool = False) -> art.Builder:
    b = art.Builder(finish=True)
    rng = random.Random(1874 if stone else 1861)
    front, rear = BACK + D / 2, BACK - D / 2
    walls = {
        "front": kit.Wall(b, (-W / 2, 0, front), 0, W),
        "right": kit.Wall(b, (W / 2, 0, front), 90, D),
        "back": kit.Wall(b, (W / 2, 0, rear), 180, W),
        "left": kit.Wall(b, (-W / 2, 0, rear), 270, D),
    }
    door = (0.72, PLINTH, 1.62, at(9))
    windows = {
        "front": [(2.38, at(4), 3.03, at(7)), (3.98, at(4), 4.63, at(7))],
        "right": [(1.10, at(4, True), 1.80, at(7, True)), (3.30, at(4, True), 4.00, at(7, True))],
        "back": [(2.30, at(5), 2.80, at(7))],
        "left": [(2.75, at(4, True), 3.45, at(7, True))],
    }
    if not stone:
        with b.push((0, 0, BACK)):
            kit.plinth(b, W + 0.06, D + 0.06, PLINTH, seed=5)
    for name, wall in walls.items():
        openings = [*windows[name], *([door] if name == "front" else [])]
        gable = name in ("front", "back")
        with wall as w:
            if stone:
                village.rubble_wall(b, w, 0.0, 2.62 if gable else 2.80, openings, reveal=0.24, below=kit.FOUNDATION, rough=0.030, seed=7)
            else:
                village.log_wall(b, w, PLINTH, COURSES, rng, openings, COURSE, offset=not gable)
            if gable:
                hatch = [(2.28, 2.86, 3.02, 3.36)] if name == "front" else []
                kit.board_wall(b, w, 2.56, lambda x: ROOF.y(x - W / 2) - 0.015, rng, openings=hatch, storey=2.2)
                if hatch:
                    hay_door(b, *hatch[0], rng)
            depth = 0.20 if stone else 0.11
            for x0, y0, x1, y1 in windows[name]:
                small = x1 - x0 < 0.6
                kit.casement(b, x0, y0, x1 - x0, y1 - y0, "glassDark" if small else "glassCheck", rng, shutters=not small, bars=1, reveal=depth, casing=not stone, sill=not stone, shutter="TrimJoinery:green")
                if stone:
                    kit.dressed(b, ((x0 + x1) / 2, y0 - 0.045, -0.03), (x1 - x0 + 0.24, 0.10, 0.24), rng.randrange(8))
                    b.box(((x0 + x1) / 2, y1 + 0.075, -0.09), (x1 - x0 + 0.36, 0.15, 0.22), kit.HEWN, bevel=0.012)
            if name == "front":
                kit.plank_door(b, door[0], door[1], door[2] - door[0], door[3] - door[1], rng, reveal=depth, paint="TrimTimber:grey")
                if stone:
                    b.box(((door[0] + door[2]) / 2, door[3] + 0.085, -0.09), (door[2] - door[0] + 0.44, 0.17, 0.22), kit.HEWN, bevel=0.012)
                village.steps(b, (door[0] + door[2]) / 2, 1.16, PLINTH - 0.01, 0.05, 2, rng, going=0.33)
                kit.lamp(b, door[2] + 0.28, 2.12, reach=0.32)
                kit.bench(b, 2.25, 0.0, 0.10, 2.35, rng)
            elif name == "left":
                kit.firewood(b, 0.35, 0.02, 0.10, 2.05, 1.20, rng)
            elif name == "right":
                fountain(b, 1.75, rng, frozen=snow)
    if stone:
        for x, z, yaw, seed in ((W / 2, front, 0, 1), (W / 2, rear, 90, 2), (-W / 2, rear, 180, 3), (-W / 2, front, 270, 4)):
            village.quoins(b, x, z, -kit.FOUNDATION, 2.55, yaw, seed)
    kit.roof_frame(b, ROOF, W / 2, rear, front, rng)
    kit.shingles(b, ROOF, rng, covered=snow)
    if not snow:  # under snow the stones are buried
        village.stone_weights(b, ROOF, rng, clear=[(1, CHIMNEY[0] / math.cos(ROOF.pitch), CHIMNEY[1], 0.75)])
    kit.chimney(b, *CHIMNEY, ROOF.y(CHIMNEY[0]) - 0.12, 4.12, size=0.50)
    if snow:
        under_snow(b, walls, windows, stone)
    b.settle(0.020, seed=9.0 if stone else 1.5, still=[((-9.0, 2.45, -9.0), (9.0, 9.0, 9.0))])
    return b


def hay_door(b, x0, y0, x1, y1, rng):
    """The hatch in the gable the hay went in by, now a shuttered light for the loft."""
    n = 4
    w = (x1 - x0) / n
    for k in range(n):
        b.box((x0 + w * (k + 0.5), (y0 + y1) / 2, 0.018), (w - 0.005, y1 - y0, 0.030), "TrimTimber:grey1", bevel=0.005)
    for y in (y0 + 0.09, y1 - 0.09):
        b.box(((x0 + x1) / 2, y, 0.044), (x1 - x0 - 0.04, 0.075, 0.024), "TrimTimber:grey0", bevel=0.006)
        b.box((x0 + 0.24, y, 0.060), (0.50, 0.030, 0.008), "TrimJoinery:iron", bevel=0.002)
    for sx in (x0 - 0.04, x1 + 0.04):
        b.box((sx, (y0 + y1) / 2, 0.030), (0.09, y1 - y0 + 0.16, 0.050), kit.DARK[1], bevel=0.007)
    b.box(((x0 + x1) / 2, y1 + 0.05, 0.036), (x1 - x0 + 0.24, 0.10, 0.062), kit.DARK[1], bevel=0.008)


def fountain(b, x, rng, frozen):
    """A hollowed log for a trough, and the post its spring runs from, beside the wall."""
    length, y, z = 1.75, 0.34, 0.42
    for px in (x + 0.25, x + length - 0.25):
        b.box((px, (y - 0.17 - kit.FOUNDATION) / 2, z), (0.20, y - 0.13 + kit.FOUNDATION, 0.36), "RubbleStone", bevel=0.02)
    for dz in (-0.165, 0.165):
        b.box((x + length / 2, y + 0.02, z + dz), (length, 0.34, 0.075), "TrimTimber:grey0", bevel=0.018)
    for px in (x + 0.05, x + length - 0.05):
        b.box((px, y + 0.02, z), (0.10, 0.34, 0.27), "TrimTimber:grey1", bevel=0.012)
    b.box((x + length / 2, y - 0.12, z), (length - 0.1, 0.06, 0.28), "TrimTimber:grey1")
    b.poly([(x + 0.09, y + 0.125, z + 0.13), (x + length - 0.09, y + 0.125, z + 0.13), (x + length - 0.09, y + 0.125, z - 0.13), (x + 0.09, y + 0.125, z - 0.13)], "Ice" if frozen else "WindowGlass")
    post = x + length + 0.16
    b.tube((post, -kit.FOUNDATION, z), (post, 1.12, z), 0.095, kit.HEWN, sides=9, radius_b=0.082, caps=False)
    b.lathe((post, 1.12, z), (0, 1, 0), [(0.082, 0.0), (0.060, 0.045), (0.0, 0.075)], "TrimTimber:grey1", segments=9)
    b.pipe([(post - 0.05, 0.86, z), (post - 0.26, 0.86, z), (post - 0.30, 0.80, z)], 0.017, "TrimJoinery:iron", sides=7, bend=0.03, steps=2)
    if frozen:
        b.tube((post - 0.30, 0.81, z), (post - 0.295, y + 0.12, z), 0.013, "Ice", sides=6, radius_b=0.045)
    else:
        b.tube((post - 0.30, 0.80, z), (post - 0.315, y + 0.12, z), 0.006, "Ice", sides=5)


def under_snow(b, walls, windows, stone):
    kit.snow_roof(b, ROOF, 0.34, seed=2.7, holes=[(*CHIMNEY, 0.40)], nz=22, ns=28)
    kit.icicles(b, ROOF, random.Random(5))
    h = 0.25 + 0.10
    kit.snow_cap(b, CHIMNEY[0] - h, CHIMNEY[0] + h, CHIMNEY[1] - h, CHIMNEY[1] + h, 4.085, 0.16, 1.4, n=7)

    def drift(side, x):
        """Knee-high where nobody walks; trodden down before the door, the bench, the trough and the firewood."""
        if side == "front":
            return 0.05 + 0.34 * kit.smooth01((0.40 - x) / 0.35) + 0.42 * kit.smooth01((x - 4.75) / 0.4)
        if side == "left":
            return 0.16 + 0.40 * kit.smooth01((x - 2.6) / 0.6)
        if side == "right":
            return 0.12 + 0.36 * kit.smooth01((1.5 - x) / 0.5) + 0.40 * kit.smooth01((x - 3.9) / 0.5)
        return 0.66

    kit.snow_bank(b, (-W / 2, BACK - D / 2, W / 2, BACK + D / 2), (-3.5, -3.5, 3.5, 3.5), drift, 3.1)
    for name, wall in walls.items():
        with wall:
            for x0, y0, x1, _ in windows[name]:
                if stone:
                    kit.snow_cap(b, x0 - 0.09, x1 + 0.09, -0.14, 0.08, y0 + 0.004, 0.075, x0, n=5)
                else:
                    kit.sill_snow(b, x0, x1, y0, x0, reveal=0.11)
            if name == "front":
                kit.snow_cap(b, 2.27, 4.58, 0.09, 0.42, 0.466, 0.11, 3.1)
                for k, y in enumerate((PLINTH - 0.01, (PLINTH - 0.01) / 2)):  # swept in the middle, left at the ends
                    for x in (0.64, 1.70):
                        kit.snow_cap(b, x - 0.05, x + 0.05, 0.07 + 0.33 * k, 0.36 + 0.33 * k, y, 0.06, x + k, n=4)
            elif name == "left":
                kit.snow_cap(b, 0.34, 2.42, 0.10, 0.46, 1.265, 0.13, 2.7)
            elif name == "right":
                for dz in (-0.165, 0.165):
                    kit.snow_cap(b, 1.76, 3.49, 0.42 + dz - 0.03, 0.42 + dz + 0.03, 0.53, 0.07, 1.9 + dz, n=3)
                kit.snow_cap(b, 3.58, 3.74, 0.34, 0.50, 1.18, 0.10, 0.4, n=4)


if __name__ == "__main__":
    art.run(__file__, {"Hut": hut(False), "HutSnow": hut(True), "HutStone": hut(False, stone=True), "HutStoneSnow": hut(True, stone=True)})
