"""KESTREL 1950s mountain restaurant (kestrel.building.restaurant, 20 x 8 x 16 m).

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_restaurant.py
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_building_parts as bp  # noqa: E402

W, D = 16.4, 11.0


def restaurant() -> art.Builder:
    b = art.Builder()
    windows = []
    for x in (-6.0, -3.6, -1.2, 1.2, 3.6, 6.0):
        windows.append(((x, 2.0, D / 2 + 0.03), "+z", 1.1, 1.4))
        windows.append(((x, 2.0, -D / 2 - 0.03), "-z", 1.1, 1.4))
    for z in (-3.6, -1.2, 1.2, 3.6):
        windows.append(((W / 2 + 0.03, 2.0, z), "+x", 1.1, 1.4))
        windows.append(((-W / 2 - 0.03, 2.0, z), "-x", 1.1, 1.4))
        windows.append(((W / 2 + 0.06, 4.6, z), "+x", 0.9, 1.0))
        windows.append(((-W / 2 - 0.06, 4.6, z), "-x", 0.9, 1.0))
    bp.chalet(b, (20, 8, 16), W, D, 3.4, 5.4, plinth=0.6, windows=windows,
              doors=[((-2.4, 0.6, D / 2 + 0.02), "+z"), ((2.4, 0.6, D / 2 + 0.02), "+z")],
              chimneys=[(-3.0, -3.4), (3.4, 2.6)], balcony=(3.55, 1.2), seed=31)
    # The sun terrace in front: a boarded deck on stone, a railing, tables and benches.
    z0, z1 = D / 2, D / 2 + 2.4
    b.box((0, 0.3, (z0 + z1) / 2), (W, 0.6, z1 - z0), "Fieldstone", bevel=0.03)
    b.box((0, 0.63, (z0 + z1) / 2), (W, 0.06, z1 - z0), "LarchBoardsDark", bevel=0.01)
    for x in (-W / 2 + 0.05, W / 2 - 0.05):
        b.box((x, 1.15, (z0 + z1) / 2), (0.06, 0.06, z1 - z0), "LarchBoardsDark")
    b.box((0, 1.15, z1 - 0.05), (W, 0.07, 0.06), "LarchBoardsDark")
    for k in range(int(W / 1.6) + 1):
        x = -W / 2 + 0.05 + k * (W - 0.1) / int(W / 1.6)
        b.box((x, 0.9, z1 - 0.05), (0.06, 0.5, 0.06), "LarchBoardsDark")
    for x in (-5.4, -1.8, 1.8, 5.4):
        z = (z0 + z1) / 2
        b.box((x, 1.36, z), (1.4, 0.05, 0.8), "LarchBoards", bevel=0.01)
        b.box((x, 1.0, z), (0.1, 0.7, 0.1), "LarchBoardsDark")
        for side in (-0.7, 0.7):
            b.box((x, 1.08, z + side), (1.4, 0.04, 0.3), "LarchBoards", bevel=0.008)
            b.box((x, 0.86, z + side), (1.2, 0.44, 0.06), "LarchBoardsDark")
    b.box((0, 3.25, D / 2 + 0.08), (4.0, 0.5, 0.05), "Signboard", bevel=0.01)
    return b


if __name__ == "__main__":
    art.run(__file__, {"Restaurant": restaurant()})
