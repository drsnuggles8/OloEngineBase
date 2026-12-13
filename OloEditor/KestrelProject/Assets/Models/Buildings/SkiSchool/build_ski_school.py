"""KESTREL 1950s ski school (kestrel.building.ski_school, 15 x 7 x 11 m).

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_ski_school.py
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_building_parts as bp  # noqa: E402

W, D = 12.4, 8.6


def school() -> art.Builder:
    b = art.Builder()
    windows = []
    for x in (-4.2, -1.4, 1.4, 4.2):
        windows.append(((x, 1.75, D / 2 + 0.03), "+z", 0.9, 1.1))
        windows.append(((x, 1.75, -D / 2 - 0.03), "-z", 0.9, 1.1))
    for z in (-2.4, 0.0, 2.4):
        windows.append(((W / 2 + 0.03, 1.75, z), "+x", 0.9, 1.1))
        windows.append(((-W / 2 - 0.03, 1.75, z), "-x", 0.9, 1.1))
        windows.append(((W / 2 + 0.06, 3.85, z), "+x", 0.8, 0.9))
        windows.append(((-W / 2 - 0.06, 3.85, z), "-x", 0.8, 0.9))
    bp.chalet(b, (15, 7, 11), W, D, 3.0, 4.6, plinth=0.5, windows=windows,
              doors=[((0.0, 0.5, D / 2 + 0.02), "+z")], chimneys=[(-2.6, -2.0)], balcony=(3.1, 1.1), seed=21)
    # Ski racks along the front and a noticeboard for the class times.
    for x0 in (-5.2, 2.6):
        b.beam((x0, 0.9, D / 2 + 0.85), (x0 + 2.6, 0.9, D / 2 + 0.85), 0.06, 0.08, "LarchBoardsDark")
        for k in range(8):
            x = x0 + 0.15 + k * 0.32
            b.box((x, 1.0, D / 2 + 0.79), (0.08, 1.9, 0.02), "LarchBoards", uv_axes=((1, 0, 0), (0, 1, 0)))
        for x in (x0, x0 + 2.6):
            b.tube((x, 0.0, D / 2 + 0.85), (x, 1.2, D / 2 + 0.85), 0.04, "LarchBoardsDark", sides=6)
    b.box((W / 2 - 0.6, 1.6, D / 2 + 0.06), (0.9, 1.2, 0.05), "Signboard", bevel=0.01)
    return b


if __name__ == "__main__":
    art.run(__file__, {"SkiSchool": school()})
