"""KESTREL 1950s patrol lookout at the summit (kestrel.building.summit_lookout), plain and under snow.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_summit_lookout.py

A boarded cabin on a high foot of rubble, so that it stays above the drifts (#2292): windows on every side for whoever watches the
runs, a gallery along the front, the rescue sled at hand, an alarm bell by the door and wire stays against the storm.
"""

import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_alpine_kit as kit  # noqa: E402
import kestrel_art as art  # noqa: E402
import kestrel_slope_sheets  # noqa: E402,F401  the sign's sheet
import kestrel_village_kit as village  # noqa: E402

W, D, BACK = 3.60, 3.20, -0.42
PIVOT = 0.46  # gallery and steps reach far out in front: all of it stands so much further back, and the pivot is the middle of the footprint
FOOT = 1.05  # the floor: a winter's drifts stay below it
ROOF = kit.Roof(ridge=4.20, pitch=21.0, half_width=2.38, z0=-2.42, z1=1.92)
PIPE = (0.95, -1.15)
kit.FOUNDATION = kit.foundation(W / 2 + 0.7, D / 2 + 1.0)
RED = "TrimVillage:red"

DOOR = (2.45, FOOT, 3.25, FOOT + 1.92)
LOOK = {"front": [(0.35, FOOT + 0.90, 1.22, FOOT + 1.70), (1.34, FOOT + 0.90, 2.21, FOOT + 1.70)], "right": [(0.40, FOOT + 0.90, 1.32, FOOT + 1.70), (1.85, FOOT + 0.90, 2.77, FOOT + 1.70)],
        "left": [(0.42, FOOT + 0.90, 1.34, FOOT + 1.70), (1.86, FOOT + 0.90, 2.78, FOOT + 1.70)], "back": [(1.35, FOOT + 0.95, 2.25, FOOT + 1.65)]}
GALLERY = 0.98


def lookout(snow: bool) -> art.Builder:
    b = art.Builder(finish=True)
    rng = random.Random(1955)
    front, rear = BACK + D / 2, BACK - D / 2
    walls = {"front": kit.Wall(b, (-W / 2, 0, front), 0, W), "right": kit.Wall(b, (W / 2, 0, front), 90, D),
             "back": kit.Wall(b, (W / 2, 0, rear), 180, W), "left": kit.Wall(b, (-W / 2, 0, rear), 270, D)}
    for name, wall in walls.items():
        gable = name in ("front", "back")
        long = W if gable else D
        with wall as w:
            village.rubble_wall(b, w, 0.0, FOOT - 0.08, (), below=kit.FOUNDATION, rough=0.026, cell=0.42, seed={"front": 3, "right": 5, "back": 6, "left": 7}[name])
            b.box((long / 2, FOOT - 0.03, -0.02), (long + (0.10 if gable else 0.0), 0.15, 0.20), kit.HEWN, bevel=0.012)
            openings = [*LOOK[name], *([DOOR] if name == "front" else [])]
            kit.board_wall(b, w, FOOT + 0.03, (lambda x: ROOF.y(x - W / 2) - 0.015) if gable else (lambda x: ROOF.y(W / 2) - 0.015), rng, openings=openings, tip=0.0, storey=FOOT - 0.6, board=0.20)
            for x0, y0, x1, y1 in LOOK[name]:
                kit.casement(b, x0, y0, x1 - x0, y1 - y0, "glassDark", rng, shutters=False, bars=1, reveal=0.05, far=name == "back")
            if name == "front":
                facade(b, rng, snow)
            elif name == "right":
                with b.push_axes((1.62, 1.06, 0.36), (0.0, 1.0, -0.13), (0, 0.13, 1.0)):  # the sled on its tail, runners out
                    village.toboggan(b, rng)
            elif name == "left":
                kit.firewood(b, 0.75, 0.02, 0.12, 1.5, 0.80, rng)
    for x, z, yaw, seed in ((W / 2, front, 0, 1), (W / 2, rear, 90, 2), (-W / 2, rear, 180, 3), (-W / 2, front, 270, 4)):
        village.quoins(b, x, z, -kit.FOUNDATION, FOOT - 0.12, yaw, seed)
    kit.roof_frame(b, ROOF, W / 2, rear, front, rng, purlins=(0.0, 0.97), rafter=0.85)
    kit.shingles(b, ROOF, rng, covered=snow, ridge_boards=not snow)
    village.stove_pipe(b, ROOF, *PIPE)
    stays(b)
    if snow:
        under_snow(b, walls)
    b.settle(0.010, seed=9.0, still=[((-9.0, FOOT + 1.75, -9.0), (9.0, 9.0, 9.0))])
    for v in b.bm.verts:  # last of all: where a window stands decides which room it shows
        v.co += art.to_blender((0, 0, -PIVOT))
    return b


def facade(b, rng, snow):
    kit.plank_door(b, DOOR[0], DOOR[1], DOOR[2] - DOOR[0], DOOR[3] - DOOR[1], rng, reveal=0.05, paint=RED, way=0.9)
    # The gallery: joists out of the foot, boards, a rail with a place to rest the field glasses on.
    for x in (0.12, W / 2, W - 0.12):
        b.beam((x, FOOT - 0.13, -0.10), (x, FOOT - 0.13, GALLERY), 0.13, 0.11, kit.HEWN, bevel=0.010)
        b.beam((x, FOOT - 0.72, 0.03), (x, FOOT - 0.18, GALLERY - 0.28), 0.09, 0.08, kit.HEWN, bevel=0.008)
    for k in range(5):
        kit.plank(b, (W / 2, FOOT - 0.045, 0.11 + 0.196 * k), (W + 0.06, 0.045, 0.182), rng.choice(kit.GREY), rng, bevel=0.007)
    steps_at = 2.85
    village.fence_rail(b, 0.05, steps_at - 0.55, FOOT - 0.02, GALLERY - 0.07, rng, height=0.96, step=1.1, below=0.12)
    b.box((W - 0.06, FOOT + 0.45, GALLERY - 0.07), (0.09, 1.02, 0.09), kit.HEWN, bevel=0.010)
    for y in (FOOT + 0.45, FOOT + 0.90):
        b.beam((W - 0.06, y, 0.04), (W - 0.06, y, GALLERY - 0.07), 0.075, 0.050, "TrimTimber:grey0", bevel=0.007)
        b.beam((0.06, y, 0.04), (0.06, y, GALLERY - 0.07), 0.075, 0.050, "TrimTimber:grey1", bevel=0.007)
    with b.push((0, 0, GALLERY - 0.02)):
        village.steps(b, steps_at + 0.16, 0.96, FOOT - 0.05, 0.02, 5, rng, going=0.27, rail=1, film=0.5 if snow else 0.0)
    width = 1.80
    b.picture(W / 2 - width / 2, FOOT + 2.08, width, width * 88 / 512, 0.080, 0.030, "TrimBoards:signLookout", "TrimJoinery:stain", margin=0.034)
    with b.push((0, 0, 0)):
        village.alarm_bell(b, 2.33, FOOT + 1.45)


def stays(b):
    """Four wire ropes from the eaves to the rock: at the top the wind is stronger than nails."""
    for sx in (-1, 1):
        for z in (ROOF.z0 + 0.35, ROOF.z1 - 0.35):
            top = (sx * (ROOF.hx - 0.16), ROOF.y(ROOF.hx - 0.16) - 0.06, z)
            foot = (sx * (ROOF.hx + 0.42), -0.05, z)
            b.tube(top, foot, 0.007, "TrimLift:rope", sides=5, caps=False)
            b.tube((foot[0] - sx * 0.02, -kit.FOUNDATION * 0.5, z), (foot[0], 0.16, z), 0.020, "TrimJoinery:iron", sides=6)
            b.torus((foot[0] - sx * 0.01, 0.17, z), (0, 0, 1), 0.030, 0.008, "TrimJoinery:iron", segments=10, sides=5)


def under_snow(b, walls):
    kit.snow_roof(b, ROOF, 0.24, seed=2.2, nz=18, ns=22, bare=0.9)
    kit.icicles(b, ROOF, random.Random(5), count=16, longest=0.30)

    def bank(side, x):
        """The wind scours the weather side and piles it up behind."""
        return {"front": 0.12, "right": 0.35 if x > 2.4 else 0.14, "back": 0.86, "left": 0.30}[side]

    kit.snow_bank(b, (-W / 2, BACK - D / 2, W / 2, BACK + D / 2), (-3.0, -2.9, 3.0, 2.9), bank, 6.6, below=kit.foundation(3.0, 2.9 + PIVOT))
    for name, wall in walls.items():
        with wall:
            for x0, y0, x1, _ in LOOK[name]:
                kit.sill_snow(b, x0, x1, y0, x0, reveal=0.05, depth=0.05)
            if name == "left":
                kit.snow_cap(b, 0.74, 2.27, 0.12, 0.48, 0.87, 0.12, 2.7)
            elif name == "front":
                kit.snow_cap(b, 0.06, 2.28, GALLERY - 0.15, GALLERY + 0.01, FOOT + 0.965, 0.05, 3.0, n=4)


if __name__ == "__main__":
    art.run(__file__, {"SummitLookout": lookout(False), "SummitLookoutSnow": lookout(True)})
