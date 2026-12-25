"""KESTREL 1950s maintenance workshop (kestrel.building.workshop), plain and under snow.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_workshop.py

Where lift parts, rollers and later the groomer are mended (#2292): limewashed masonry with one wide gate and a band of
many-paned windows for the bench behind it, a boarded gable, roofing iron. What waits to be mended or used stands outside:
a rope reel, a sheave from a lift tower, drums, a stack of timber under the lean-to.
"""

import math
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_alpine_kit as kit  # noqa: E402
import kestrel_art as art  # noqa: E402
import kestrel_slope_sheets  # noqa: E402,F401  the sign's sheet
import kestrel_village_kit as village  # noqa: E402

W, D, X, BACK = 9.0, 6.4, -0.90, -0.40  # the walls stand left of the middle: the lean-to is on the right
PLINTH, HEAD = 0.40, 3.10
ROOF = kit.Roof(ridge=5.02, pitch=17.5, half_width=5.15, z0=-3.95, z1=3.45)
SHED = 1.95  # how far the lean-to reaches out
PIPE = (-2.6, -1.6)
kit.FOUNDATION = kit.foundation(W / 2 + 1.6, D / 2 + 0.6)

GATE = (0.70, 0.06, 3.90, 2.84)
BENCH = (4.75, 1.18, 7.55, 2.38)  # the windows over the workbench
ATTIC = (W / 2 - 0.42, 4.08, W / 2 + 0.42, 4.60)
SIDES = {"right": [(4.75, 1.45, 5.65, 2.30)], "back": [(1.4, 1.40, 2.6, 2.35), (4.0, 1.40, 5.2, 2.35), (6.6, 1.40, 7.8, 2.35)], "left": [(1.1, 1.40, 2.3, 2.35), (4.0, 1.40, 5.2, 2.35)]}


def workshop(snow: bool) -> art.Builder:
    b = art.Builder(finish=True)
    rng = random.Random(1954)
    front, rear = BACK + D / 2, BACK - D / 2
    with b.push((X, 0, 0)):
        with b.push((0, 0, BACK)):
            village.plain_foot(b, W, D, PLINTH, seed=31, door=(GATE[0], GATE[2], 0.05))
        walls = {"front": kit.Wall(b, (-W / 2, 0, front), 0, W), "right": kit.Wall(b, (W / 2, 0, front), 90, D),
                 "back": kit.Wall(b, (W / 2, 0, rear), 180, W), "left": kit.Wall(b, (-W / 2, 0, rear), 270, D)}
        for name, wall in walls.items():
            gable = name in ("front", "back")
            openings = [GATE, BENCH] if name == "front" else SIDES[name]
            top = (lambda x: ROOF.y(x - W / 2) - 0.015) if gable else (lambda x: ROOF.y(W / 2) - 0.015)
            with wall as w:
                village.plaster_wall(b, w, GATE[1] if name == "front" else PLINTH, HEAD + 0.05, openings, reveal=0.16, uneven=0.012, foot=PLINTH, cell=0.8 if name == "front" else 1.4)
                kit.board_wall(b, w, HEAD, top, rng, storey=HEAD - 1.0, board=0.22, openings=[ATTIC] if name == "front" else ())
                for x0, y0, x1, y1 in openings:
                    if (x0, y1) != (GATE[0], GATE[3]):
                        lights(b, x0, y0, x1 - x0, y1 - y0, rng)
                if name == "front":
                    facade(b, rng)
                elif name == "right":
                    shed(b, rng, snow)
                elif name == "left":
                    village.ladder(b, 0.7, 5.6, 2.80, 0.13, rng)
                    kit.firewood(b, 2.50, 0.02, 0.10, 1.3, 1.0, rng)
        kit.roof_frame(b, ROOF, W / 2, rear, front, rng, purlins=(0.0, 0.5, 0.97), rafter=0.95)
        village.corrugated(b, ROOF, rng, rusty=0.30)
        village.stove_pipe(b, ROOF, *PIPE)
        yard(b, front)
        if snow:
            under_snow(b, walls)
    b.settle(0.013, seed=4.5, still=[((-9.0, HEAD - 0.4, -9.0), (9.0, 9.0, 9.0))])
    return b


def lights(b, x, y, width, height, rng):
    """A workshop window: small panes in thin iron bars, one opening light, a sloped stone sill."""
    d = -0.10
    columns, rows = max(3, round(width / 0.30)), max(3, round(height / 0.30))
    b.card([(x, y, d), (x + width, y, d), (x + width, y + height, d), (x, y + height, d)], "TrimJoinery:glassDark", crop=(0.04, 0.02, 0.96, 0.66))  # below the picture's lace
    for sx in (x + 0.025, x + width - 0.025):
        b.box((sx, y + height / 2, d + 0.03), (0.05, height, 0.06), "TrimJoinery:iron", bevel=0.005)
    for sy in (y + 0.025, y + height - 0.025):
        b.box((x + width / 2, sy, d + 0.03), (width - 0.10, 0.05, 0.06), "TrimJoinery:iron", bevel=0.005)
    for k in range(1, columns):
        b.box((x + width * k / columns, y + height / 2, d + 0.022), (0.022, height - 0.09, 0.034), "TrimJoinery:iron")
    for k in range(1, rows):
        b.box((x + width / 2, y + height * k / rows, d + 0.020), (width - 0.09, 0.020, 0.030), "TrimJoinery:iron")
    b.box((x + width / 2, y - 0.045, 0.02), (width + 0.18, 0.075, 0.26), "Concrete", bevel=0.012)


def facade(b, rng):
    x0, y0, x1, y1 = GATE
    village.gate(b, x0, y0, x1 - x0, y1 - y0, rng, tones=("TrimJoinery:green0", "TrimJoinery:green1"))
    b.approach("gate", (x0, 0.45, 0.40), (x1, 2.2, 2.6))
    b.box(((x0 + x1) / 2, (0.05 - kit.FOUNDATION) / 2, 0.36), (x1 - x0 + 0.7, 0.05 + kit.FOUNDATION, 1.36), "Concrete", bevel=0.02)
    width = 2.70
    b.picture(W / 2 - width / 2, 3.42, width, width * 96 / 512, 0.085, 0.034, "TrimBoards:signWorkshop", "TrimJoinery:stain", margin=0.040)
    kit.casement(b, ATTIC[0], ATTIC[1], ATTIC[2] - ATTIC[0], ATTIC[3] - ATTIC[1], "glassDark", rng, bars=1, reveal=0.05, shutters=False)
    for x in ((x0 + x1) / 2, (BENCH[0] + BENCH[2]) / 2):
        kit.lamp(b, x, HEAD - 0.10, reach=0.46)


def yard(b, front):
    """What stands before the bench windows: a rope reel on its side and a worn sheave leaning on the wall."""
    x, z = 3.55, front + 0.62
    reel = 0.52
    for side in (-1, 1):
        at = side * 0.36
        b.lathe((x + at - 0.03, reel, z), (1, 0, 0), [(0.0, 0.0), (reel, 0.0), (reel, 0.06), (0.0, 0.06)], "TrimTimber:grey0", segments=24)
        for k in range(6):
            a = math.tau * k / 6
            b.lathe((x + at + side * 0.03, reel + 0.32 * math.sin(a), z + 0.32 * math.cos(a)), (side, 0, 0), [(0.017, 0.0), (0.012, 0.010), (0.0, 0.012)], "TrimJoinery:iron", segments=6)
    b.tube((x - 0.34, reel, z), (x + 0.34, reel, z), 0.35, "TrimLift:rope", sides=20, caps=False)
    for k in range(9):  # the last layer of wire rope, turn beside turn
        b.torus((x - 0.29 + 0.072 * k, reel, z), (1, 0, 0), 0.352, 0.030, "TrimLift:rope", segments=22, sides=5)
    b.tube((x - 0.40, reel, z), (x + 0.40, reel, z), 0.045, "TrimJoinery:iron", sides=8)
    for side in (-1, 1):  # chocks
        b.beam((x - 0.42, 0.045, z + side * 0.28), (x + 0.42, 0.045, z + side * 0.28), 0.10, 0.09, kit.HEWN, bevel=0.008)
    with b.push_axes((2.42, 0.44, front + 0.235), (1, 0, 0), (0, 1, -0.24)):
        r = 0.44
        b.torus((0, 0, 0), (0, 0, 1), r - 0.035, 0.036, "TrimLift:greenWorn", segments=28, sides=7)
        b.torus((0, 0, 0), (0, 0, 1), r - 0.012, 0.022, "TrimLift:rubber", segments=28, sides=6)
        b.lathe((0, 0, -0.055), (0, 0, 1), [(0.0, 0.0), (0.085, 0.0), (0.085, 0.11), (0.030, 0.11), (0.030, 0.06), (0.0, 0.06)], "TrimLift:steel", segments=14)
        for k in range(5):
            a = math.tau * k / 5
            c, s = math.cos(a), math.sin(a)
            b.beam((0.075 * c, 0.075 * s, 0), (0.375 * c, 0.375 * s, 0), 0.075, 0.026, "TrimLift:greenWorn", up=(0, 0, 1), bevel=0.005)


def shed(b, rng, snow):
    """The lean-to on the right-hand wall: timber on bearers, drums, a grindstone's place out of the snow."""
    x0, x1 = 0.55, 4.30
    kit.lean_to(b, x0, x1, 2.62, SHED, 0.52, rng, snow=0.16 if snow else 0.0, braces=2, seed=5.0)
    y = 2.62 - 0.52 - 0.12
    b.beam((x0, y, SHED - 0.16), (x1, y, SHED - 0.16), 0.13, 0.12, kit.HEWN, bevel=0.012)
    for x in (x0 + 0.10, (x0 + x1) / 2, x1 - 0.10):
        b.box((x, (y - kit.FOUNDATION) / 2, SHED - 0.16), (0.13, y + kit.FOUNDATION, 0.13), kit.HEWN, bevel=0.012)
    for x in (x0 + 0.35, x1 - 1.35):
        b.box((x, (0.12 - kit.FOUNDATION) / 2, 0.62), (0.14, 0.12 + kit.FOUNDATION, 0.95), kit.HEWN, bevel=0.010)
    for row in range(4):  # squared timber for a platform, silvered at the ends
        for k in range(5 - row % 2):
            z = 0.28 + 0.175 * k + 0.08 * (row % 2)
            kit.plank(b, (x0 + 1.45 + rng.uniform(-0.12, 0.12), 0.19 + 0.135 * row, z), (2.75, 0.115, 0.145), rng.choice(kit.GREY), rng, bevel=0.008)
    village.drum(b, x1 - 0.42, 0.0, 0.42, "TrimJoinery:green0")
    village.drum(b, x1 - 0.44, 0.0, 1.06, "TrimVillage:rust")


def under_snow(b, walls):
    kit.snow_roof(b, ROOF, 0.32, seed=7.7, nz=26, ns=36, bare=1.05)
    kit.icicles(b, ROOF, random.Random(15), count=30, longest=0.40)

    def bank(side, x):
        """Cleared before the gate and the bench windows; what slid off the roof lies on the left."""
        if side == "front":
            return 0.05 + 0.40 * kit.smooth01((x - W + 0.9) / 0.6)
        return {"right": 0.10 if x < 4.6 else 0.45, "back": 0.80, "left": 0.35 if 2.3 < x < 4.0 else 0.74}[side]

    kit.snow_bank(b, (-W / 2, BACK - D / 2, W / 2, BACK + D / 2), (-5.3, -4.0, 6.6, 4.0), bank, 8.3)
    for name in ("right", "back", "left"):
        with walls[name]:
            for x0, y0, x1, _ in SIDES[name]:
                kit.snow_cap(b, x0 - 0.05, x1 + 0.05, -0.06, 0.14, y0 - 0.008, 0.07, x0, n=5)
            if name == "left":
                kit.snow_cap(b, 0.7, 5.6, 0.10, 0.17, 3.20, 0.06, 3.0, n=3)
                kit.snow_cap(b, 2.49, 3.82, 0.10, 0.46, 1.065, 0.13, 2.7)
    with walls["front"]:
        kit.snow_cap(b, BENCH[0] - 0.05, BENCH[2] + 0.05, -0.06, 0.14, BENCH[1] - 0.008, 0.07, 1.0, n=5)
    x, z = 3.55, BACK + D / 2 + 0.62
    for side in (-1, 1):
        kit.snow_cap(b, x + side * 0.36 - 0.045, x + side * 0.36 + 0.045, z - 0.24, z + 0.24, 1.022, 0.07, 2.0 + side, n=4)


if __name__ == "__main__":
    art.run(__file__, {"Workshop": workshop(False), "WorkshopSnow": workshop(True)})
