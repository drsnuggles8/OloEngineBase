"""KESTREL 1950s first-aid hut (kestrel.building.first_aid_hut, 6 x 4 x 6 m), plain and under snow.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_first_aid_hut.py

The rescue service's post beside the runs (#2147): limewashed walls and red shutters, so it is found at a glance, a sign that
says what it is in words, the alarm bell, the distress card by the door and a rescue sledge standing ready. It shows no
emblem: the red cross and the mountain rescue's badge are both protected.
"""

import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_alpine_kit as kit  # noqa: E402
import kestrel_art as art  # noqa: E402
import kestrel_village_kit as village  # noqa: E402

W, D, BACK = 4.50, 4.30, -0.38
PLINTH, FLOOR = 0.40, 2.52
ROOF = kit.Roof(ridge=3.90, pitch=21.0, half_width=2.93, z0=-2.93, z1=2.93)
CHIMNEY = (-1.15, -1.25)
RED = "TrimVillage:red"


def hut(snow: bool) -> art.Builder:
    b = art.Builder(finish=True)
    rng = random.Random(1951)
    front, rear = BACK + D / 2, BACK - D / 2
    with b.push((0, 0, BACK)):
        kit.plinth(b, W + 0.10, D + 0.10, PLINTH, seed=9)
    walls = {"front": kit.Wall(b, (-W / 2, 0, front), 0, W), "right": kit.Wall(b, (W / 2, 0, front), 90, D),
             "back": kit.Wall(b, (W / 2, 0, rear), 180, W), "left": kit.Wall(b, (-W / 2, 0, rear), 270, D)}
    door = (1.72, PLINTH, 2.72, 2.42)
    windows = {"front": [(0.50, 1.20, 1.22, 2.05)], "right": [(2.75, 1.20, 3.55, 2.10)], "back": [(1.85, 1.35, 2.45, 2.05)], "left": [(0.75, 1.20, 1.55, 2.10), (2.75, 1.20, 3.55, 2.10)]}
    for name, wall in walls.items():
        gable = name in ("front", "back")
        with wall as w:
            village.plaster_wall(b, w, PLINTH, FLOOR + 0.06, [*windows[name], *([door] if name == "front" else [])], reveal=0.13, uneven=0.008, cell=0.8 if name == "front" else 1.4, foot=PLINTH)
            top = (lambda x: ROOF.y(x - W / 2) - 0.015) if gable else (lambda x: ROOF.y(W / 2) - 0.015)
            kit.board_wall(b, w, FLOOR, top, rng, board=0.19)
            for x0, y0, x1, y1 in windows[name]:
                small = x1 - x0 < 0.65
                kit.casement(b, x0, y0, x1 - x0, y1 - y0, "glassDark" if small else "glassLace", rng, shutters=not small, bars=1, shutter=RED)
            if name == "front":
                kit.plank_door(b, door[0], door[1], door[2] - door[0], door[3] - door[1], rng, paint=RED)
                village.steps(b, (door[0] + door[2]) / 2, 1.24, PLINTH - 0.01, 0.05, 2, rng, going=0.32)
                b.picture(1.30, 2.70, 1.84, 0.368, 0.080, 0.032, "TrimVillage:signFirstAid", "TrimJoinery:stain", margin=0.036)
                kit.lamp(b, 2.22, 3.20, reach=0.46)
                notice(b, 3.12, 1.20, 0.45, 0.80, "TrimVillage:rescue")
                bell(b, 3.92, 2.18)
                kit.bench(b, 2.98, 0.0, 0.09, 1.42, rng)
            elif name == "right":
                # The sledge stands on its tail against the wall, runners out.
                with b.push_axes((1.42, 1.02, 0.30), (0.10, 1.0, -0.115), (0, 0.115, 1.0)):
                    village.toboggan(b, rng)
            elif name == "left":
                kit.firewood(b, 1.72, 0.02, 0.10, 0.86, 0.95, rng)
    kit.roof_frame(b, ROOF, W / 2, rear, front, rng)
    kit.shingles(b, ROOF, rng, covered=snow)
    kit.snow_guard(b, ROOF, ROOF.length - 0.50, rng)
    kit.chimney(b, *CHIMNEY, ROOF.y(CHIMNEY[0]) - 0.12, 4.10, size=0.46)
    if snow:
        under_snow(b, walls, windows)
    b.settle(0.012, seed=6.0, still=[((-9.0, FLOOR - 0.1, -9.0), (9.0, 9.0, 9.0))])
    return b


def notice(b, x, y, width, height, picture):
    b.picture(x, y, width, height, 0.036, 0.036, picture, "TrimJoinery:stain", margin=0.040)
    kit.plank(b, (x + width / 2, y + height + 0.062, 0.062), (width + 0.20, 0.020, 0.125), "TrimTimber:grey1", random.Random(3), bevel=0.004)


def bell(b, x, y):
    """The alarm bell on its bracket, with a cord to ring it by."""
    b.box((x, y + 0.02, 0.010), (0.075, 0.24, 0.014), "TrimJoinery:iron", bevel=0.003)
    b.pipe([(x, y + 0.08, 0.01), (x, y + 0.10, 0.22), (x, y + 0.055, 0.22)], 0.010, "TrimJoinery:iron", sides=6, bend=0.03, steps=2)
    b.lathe((x, y + 0.055, 0.22), (0, -1, 0), [(0.0, -0.008), (0.028, 0.0), (0.040, 0.030), (0.047, 0.090), (0.066, 0.135), (0.074, 0.146), (0.066, 0.150), (0.040, 0.10), (0.0, 0.05)], "TrimJoinery:brass", segments=14)
    b.tube((x, y - 0.06, 0.22), (x, y - 0.42, 0.215), 0.005, "TrimTimber:grey0", sides=5)
    b.lathe((x, y - 0.42, 0.215), (0, -1, 0), [(0.0, 0.0), (0.014, 0.008), (0.014, 0.030), (0.0, 0.042)], "TrimTimber:grey0", segments=7)


def under_snow(b, walls, windows):
    kit.snow_roof(b, ROOF, 0.30, seed=6.1, holes=[(*CHIMNEY, 0.38)], nz=20, ns=26)
    kit.icicles(b, ROOF, random.Random(8), count=20)
    h = 0.23 + 0.10
    kit.snow_cap(b, CHIMNEY[0] - h, CHIMNEY[0] + h, CHIMNEY[1] - h, CHIMNEY[1] + h, 4.065, 0.14, 1.4, n=7)

    def drift(side, x):
        """Kept clear at the door, the bench and the sledge."""
        if side == "front":
            return 0.05 + 0.30 * kit.smooth01((1.0 - x) / 0.7)
        if side == "right":
            return 0.10 + 0.42 * kit.smooth01((x - 2.2) / 0.6)
        return {"back": 0.62, "left": 0.36}[side]

    kit.snow_bank(b, (-W / 2, BACK - D / 2, W / 2, BACK + D / 2), (-3.0, -3.0, 3.0, 3.0), drift, 5.2)
    for name, wall in walls.items():
        with wall:
            for x0, y0, x1, _ in windows[name]:
                kit.sill_snow(b, x0, x1, y0, x0)
            if name == "front":
                kit.snow_cap(b, 3.00, 4.38, 0.08, 0.42, 0.466, 0.10, 3.1)
                kit.snow_cap(b, 3.03, 3.66, 0.0, 0.12, 2.074, 0.045, 5.0, n=4)
                for k, y in enumerate((PLINTH - 0.01, (PLINTH - 0.01) / 2)):
                    for x in (1.66, 2.80):
                        kit.snow_cap(b, x - 0.05, x + 0.05, 0.07 + 0.32 * k, 0.35 + 0.32 * k, y, 0.06, x + k, n=4)
            elif name == "left":
                kit.snow_cap(b, 1.71, 2.60, 0.10, 0.46, 1.02, 0.12, 2.7)


if __name__ == "__main__":
    art.run(__file__, {"FirstAidHut": hut(False), "FirstAidHutSnow": hut(True)})
