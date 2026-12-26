"""KESTREL 1950s ski school with its meeting place (kestrel.building.ski_school, 15 x 7 x 11 m), plain and under snow.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_ski_school.py

The largest house on the practice slope (#2147), after the chalets at Igls in 1960: a limewashed ground floor with the office
windows, the course board and the ski workshop's gate, a boarded storey with a balcony across the gable, and in front of it
the board where classes gather, with pupils' skis leaning on a rail.
"""

import math
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_alpine_kit as kit  # noqa: E402
import kestrel_art as art  # noqa: E402
import kestrel_ski_kit as skis  # noqa: E402
import kestrel_village_kit as village  # noqa: E402

W, D, BACK = 11.8, 8.3, -0.62
PLINTH, FLOOR = 0.45, 2.98  # top of the stone, foot of the boarding
ROOF = kit.Roof(ridge=6.88, pitch=22.0, half_width=7.40, z0=-5.40, z1=5.40)
CHIMNEYS = ((2.6, -2.2), (-3.4, -0.6))
kit.FOUNDATION = kit.foundation(W / 2 + 0.2, D / 2 + 0.7)

SIGN = (-6.68, 4.05)  # beside the house, where a class has room to gather; it hides no door and no window
DOOR = (1.55, PLINTH, 2.60, 2.52)
GATE = (10.05, PLINTH, 11.55, 2.50)
GROUND = {
    "front": [(3.72, 1.22, 4.67, 2.32), (5.92, 1.22, 6.87, 2.32)],
    "right": [(1.3, 1.22, 2.2, 2.22), (3.7, 1.22, 4.6, 2.22), (6.1, 1.22, 7.0, 2.22)],
    "back": [(1.6, 1.22, 2.5, 2.22), (4.4, 1.55, 4.9, 2.2), (7.3, 1.22, 8.2, 2.22), (9.7, 1.22, 10.6, 2.22)],
    "left": [(1.3, 1.22, 2.2, 2.22), (3.7, 1.22, 4.6, 2.22), (6.1, 1.22, 7.0, 2.22)],
}
UPPER = {"front": [(2.55, 3.62, 3.45, 4.62), (5.42, 3.10, 6.38, 5.02), (8.35, 3.62, 9.25, 4.62), (5.55, 5.42, 6.25, 5.98)],
         "back": [(2.80, 3.62, 3.70, 4.62), (5.45, 3.62, 6.35, 4.62), (8.10, 3.62, 9.00, 4.62)], "right": [], "left": []}


def school(snow: bool) -> art.Builder:
    b = art.Builder(finish=True)
    rng = random.Random(1934)
    front, rear = BACK + D / 2, BACK - D / 2
    with b.push((0, 0, BACK)):
        kit.plinth(b, W + 0.12, D + 0.12, PLINTH, seed=12)
    walls = {"front": kit.Wall(b, (-W / 2, 0, front), 0, W), "right": kit.Wall(b, (W / 2, 0, front), 90, D),
             "back": kit.Wall(b, (W / 2, 0, rear), 180, W), "left": kit.Wall(b, (-W / 2, 0, rear), 270, D)}
    for name, wall in walls.items():
        gable = name in ("front", "back")
        with wall as w:
            village.plaster_wall(b, w, PLINTH, FLOOR + 0.06, [*GROUND[name], *([DOOR, GATE] if name == "front" else [])], reveal=0.13, foot=PLINTH, cell=0.75 if name == "front" else 1.4)
            kit.board_wall(b, w, FLOOR, (lambda x: ROOF.y(x - W / 2) - 0.015) if gable else (lambda x: ROOF.y(W / 2) - 0.015), rng, openings=UPPER[name], storey=FLOOR - 0.8)
            for x0, y0, x1, y1 in GROUND[name]:
                small = x1 - x0 < 0.65
                kit.casement(b, x0, y0, x1 - x0, y1 - y0, "glassDark" if small else "glassCheck" if name == "front" else "glassLace", rng, shutters=not small, bars=1 if small else 2, far=name == "back")
            for x0, y0, x1, y1 in UPPER[name]:
                if y1 - y0 > 1.5:
                    kit.plank_door(b, x0, y0, x1 - x0, y1 - y0, rng, reveal=0.05, way=1.0)  # onto the balcony
                else:
                    kit.casement(b, x0, y0, x1 - x0, y1 - y0, "glassLace", rng, bars=1, reveal=0.05, shutters=y1 - y0 > 0.7, far=True)
            if name == "front":
                facade(b, rng, snow)
            elif name == "left":
                kit.firewood(b, 4.95, 0.02, 0.10, 0.92, 1.0, rng)
    kit.roof_frame(b, ROOF, W / 2, rear, front, rng, purlins=(0.0, 0.42, 0.97), rafter=0.86)
    kit.shingles(b, ROOF, rng, covered=snow, ridge_boards=not snow, piece=0.62)
    kit.snow_guard(b, ROOF, ROOF.length - 0.72, rng)
    for x, z in CHIMNEYS:
        kit.chimney(b, x, z, ROOF.y(x) - 0.12, ROOF.y(x) + 1.15, size=0.60)
    if not snow:
        for side, pipe in ((-1, rear + 0.16), (1, rear + 0.16)):
            village.gutter(b, ROOF, side, down=pipe, foot=0.05, wall=W / 2)
    meeting_place(b, rng, snow)
    if snow:
        under_snow(b, walls)
    b.settle(0.014, seed=7.0, still=[((-8.0, FLOOR - 0.1, -6.0), (8.0, 8.0, 4.8))])  # from the balcony up
    return b


def facade(b, rng, snow):
    village.balcony(b, 0.75, W - 0.75, FLOOR + 0.12, 1.28, rng, brackets=2.14, post_top=lambda x: ROOF.y(x - W / 2) - 0.30 if abs(x - W / 2) > 4.0 else None)
    b.picture(W / 2 - 1.50, FLOOR + 0.36, 3.00, 0.5625, 1.332, 0.036, "TrimVillage:signSkiSchool", "TrimJoinery:stain", margin=0.045)
    kit.plank_door(b, DOOR[0], DOOR[1], DOOR[2] - DOOR[0], DOOR[3] - DOOR[1], rng, opens="SkiSchoolDoor")
    village.steps(b, (DOOR[0] + DOOR[2]) / 2, 1.42, PLINTH - 0.01, 0.06, 3, rng, going=0.30, rail=-1, film=0.45 if snow else 0.0)
    village.gate(b, GATE[0], GATE[1], GATE[2] - GATE[0], GATE[3] - GATE[1], rng, tones=("TrimJoinery:green0", "TrimJoinery:green1"))
    b.box(((GATE[0] + GATE[2]) / 2, (PLINTH - 0.05 - kit.FOUNDATION) / 2, 0.40), (1.95, PLINTH - 0.05 + kit.FOUNDATION, 0.72), "RubbleStone", bevel=0.03)
    for x in (DOOR[2] + 0.30, 8.02):
        kit.lamp(b, x, 2.62, reach=0.36)
    # The courses hang by the door, the poster where nothing stands before it.
    x, width, height = 0.34, 0.79, 1.15
    b.picture(x, 1.22, width, height, 0.062, 0.050, "TrimVillage:courses", "TrimJoinery:stain", margin=0.050)
    kit.plank(b, (x + width / 2, 1.22 + height + 0.075, 0.085), (width + 0.26, 0.024, 0.15), "TrimTimber:grey1", rng, bevel=0.004)
    b.picture(7.56, 1.46, 0.40, 0.711, 0.052, 0.040, "TrimVillage:poster", "TrimJoinery:stain", margin=0.022)
    kit.bench(b, 3.12, 0.0, 0.12, 2.15, rng)
    kit.bench(b, 5.32, 0.0, 0.12, 1.45, rng)


def meeting_place(b, rng, snow):
    """The board the classes gather under, on open ground beside the way to the door, and a rail with their skis."""
    village.signpost(b, *SIGN, 0.0, "TrimVillage:signMeeting", 1.15, 0.30, 1.96, rng)
    x0, x1, z = 1.72, 3.34, 5.02
    for x in (x0 + 0.15, (x0 + x1) / 2, x1 - 0.15):
        b.box((x, (0.98 - kit.FOUNDATION) / 2, z), (0.095, 0.98 + kit.FOUNDATION, 0.095), kit.HEWN, bevel=0.010)
    b.tube((x0, 1.02, z), (x1, 1.02, z), 0.050, "TrimTimber:grey0", sides=9, radius_b=0.042)
    foot, reach = 0.02, 0.066
    pairs = ((2.24, 2.10, "redLacquer"), (2.66, 1.85, "honey"), (3.10, 2.00, "blueLacquer"))
    for x, length, lacquer in pairs:
        for side in (-1, 1):
            roll = rng.uniform(-0.02, 0.02) + side * 0.006
            dy, dz = 1.02 - foot, -(0.36 - reach)
            up = (math.sin(roll) * math.hypot(dy, dz), dy, dz)
            with b.push_axes((x + side * 0.05, foot + rng.uniform(0.0, 0.05), z + 0.36), (math.cos(roll), -math.sin(roll) * dy / math.hypot(dy, dz), 0), up):
                skis.ski(b, length, lacquer, line=False, plain=True)


def under_snow(b, walls):
    kit.snow_roof(b, ROOF, 0.34, seed=3.3, holes=[(x, z, 0.46) for x, z in CHIMNEYS], nz=30, ns=38)
    kit.icicles(b, ROOF, random.Random(4), count=34)
    for x, z in CHIMNEYS:
        h = 0.30 + 0.10
        kit.snow_cap(b, x - h, x + h, z - h, z + h, ROOF.y(x) + 1.115, 0.16, 1.1 + x, n=7)

    def bank(side, x):
        """Knee-high where nobody walks; the front is a trodden yard from the door to the workshop."""
        if side == "front":
            return 0.04 + 0.24 * kit.smooth01((0.7 - x) / 0.5)
        return {"right": 0.62, "back": 0.85, "left": 0.55 if x < 4.4 or x > 6.2 else 0.20}[side]

    kit.snow_bank(b, (-W / 2, BACK - D / 2, W / 2, BACK + D / 2), (-7.5, -5.5, 7.5, 5.5), bank, 2.4, step=0.60, rows=10)
    for name, wall in walls.items():
        with wall:
            for x0, y0, x1, y1 in (*GROUND[name], *UPPER[name]):
                if y1 - y0 < 1.5:
                    kit.sill_snow(b, x0, x1, y0, x0, reveal=0.13 if y0 < FLOOR else 0.05)
            if name == "front":
                y = FLOOR + 0.12
                kit.snow_cap(b, 0.80, W - 0.80, 0.05, 1.12, y + 0.02, 0.12, 7.0, n=6)
                for x0, x1 in ((0.85, 4.55), (7.65, W - 0.85)):
                    kit.snow_cap(b, x0, x1, 1.19, 1.30, y + 0.985, 0.075, x0, n=4)
                for x, long in ((3.12, 2.15), (5.32, 1.45)):
                    kit.snow_cap(b, x, x + long, 0.11, 0.45, 0.466, 0.10, x)
                kit.snow_cap(b, 0.22, 1.25, 0.01, 0.16, 2.46, 0.05, 5.0)
            elif name == "left":
                kit.snow_cap(b, 4.94, 5.90, 0.10, 0.46, 1.065, 0.13, 2.7)
    with b.push((SIGN[0], 0, SIGN[1])):
        for x in (-0.665, 0.665):
            kit.snow_foot(b, x, 0.0, radius=0.15, height=0.10)
        kit.snow_cap(b, -0.80, 0.80, -0.19, 0.19, 1.96 + 0.30 + 0.27, 0.13, 2.0, n=5)
    for x in (1.87, 2.53, 3.19):
        kit.snow_foot(b, x, 5.02, radius=0.26, height=0.13)
    kit.snow_cap(b, 1.70, 3.36, 4.98, 5.06, 1.055, 0.06, 1.0, n=4)
    # A morning's lessons have trodden the yard; what lay on the steps was shovelled to their side.
    front = BACK + D / 2
    middle = (DOOR[0] + DOOR[2]) / 2 - W / 2
    village.trodden(b, middle - 1.55, middle + 1.55, front + 0.98, 5.48, 3.7, [((middle, front + 1.0), (middle + 0.4, 5.4)), ((middle + 0.2, front + 1.0), (middle - 1.0, 5.2))])
    rng = random.Random(5)
    village.clods(b, [(rng.uniform(-6.9, -5.2), rng.uniform(4.3, 5.2)) for _ in range(4)] + [(rng.uniform(-0.6, 1.9), rng.uniform(4.6, 5.3)) for _ in range(4)], rng)


if __name__ == "__main__":
    art.run(__file__, kit.door_parts(school(False), "SkiSchool", "SkiSchoolDoor") | kit.door_parts(school(True), "SkiSchool", "SkiSchoolDoor", snow="Snow"))
