"""KESTREL 1950s first-aid hut (kestrel.building.first_aid_hut, 6 x 4 x 6 m).

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_first_aid_hut.py

White lime render and red shutters so it reads apart from the log hut. No protected emblem.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_building_parts as bp  # noqa: E402

W, D = 4.8, 4.6


def hut() -> art.Builder:
    b = art.Builder()
    bp.chalet(b, (6, 4, 6), W, D, 2.6, 2.6, plinth=0.45, stones=True, doors=[((0.0, 0.45, D / 2 + 0.02), "+z")], chimneys=[(-1.0, -1.1)], seed=41)
    for centre, facing in (((W / 2 + 0.03, 1.55, 0.6), "+x"), ((-W / 2 - 0.03, 1.55, 0.6), "-x"), ((1.5, 1.55, -D / 2 - 0.03), "-z")):
        bp.window(b, centre, facing, 0.7, 0.8, shutter="PaintedSteelRed")
    b.box((1.4, 1.75, D / 2 + 0.05), (0.8, 0.5, 0.04), "Signboard", bevel=0.01)
    # A rescue sledge (akja) leaning by the door.
    b.box((-1.35, 0.95, D / 2 + 0.28), (0.55, 1.9, 0.12), "PaintedSteelRed", bevel=0.04)
    bp.bench(b, (-W / 2 - 0.05, 0.45, -0.6), 1.3, facing="-x")
    return b


if __name__ == "__main__":
    art.run(__file__, {"FirstAidHut": hut()})
