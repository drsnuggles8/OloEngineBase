"""KESTREL 1950s alpine hut, plain and snow-on-roof: Hut.gltf and HutSnow.gltf.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_hut.py

Pilot asset of #1930's art pipeline; fills the 7 x 4 x 7 m Size of kestrel.building.hut.
See README.md beside this file.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_building_parts as bp  # noqa: E402

WIDTH, DEPTH = 5.8, 5.6  # log walls, outer faces
HALF_X, HALF_Z = 3.5, 3.5  # roof edges: the 7 x 7 m footprint
PLINTH = 0.7
WALL_TOP = 2.6
EAVE_Y, RIDGE_Y = 2.54, 3.62


def hut(snow: bool) -> art.Builder:
    b = art.Builder()
    # The hut sits on a fieldstone plinth that levels the slope; steps lead to the door.
    b.box((0, PLINTH / 2, 0), (WIDTH + 0.12, PLINTH, DEPTH + 0.12), "Fieldstone", bevel=0.04)
    for k, (z, h) in enumerate(((DEPTH / 2 + 0.25, 0.47), (DEPTH / 2 + 0.55, 0.24))):
        b.box((0.0, h / 2, z), (1.3, h, 0.32), "Fieldstone", bevel=0.03)
    bp.log_walls(b, WIDTH, DEPTH, PLINTH, WALL_TOP)
    for z, facing in ((DEPTH / 2, "+z"), (-DEPTH / 2, "-z")):
        bp.gable_boards(b, WIDTH, z, WALL_TOP, bp.pitch_y(0, HALF_X, EAVE_Y, RIDGE_Y) - 0.1, facing)
    bp.door(b, (0.0, PLINTH, DEPTH / 2 + 0.02), "+z")
    bp.window(b, (1.75, PLINTH + 1.15, DEPTH / 2 + 0.03), "+z", width=0.6, height=0.7)
    bp.window(b, (-1.75, PLINTH + 1.15, DEPTH / 2 + 0.03), "+z", width=0.6, height=0.7)
    bp.window(b, (WIDTH / 2 + 0.03, PLINTH + 1.15, 0.9), "+x", width=0.6, height=0.7)
    bp.window(b, (WIDTH / 2 + 0.03, PLINTH + 1.15, -1.3), "+x", width=0.6, height=0.7)
    bp.window(b, (-WIDTH / 2 - 0.03, PLINTH + 1.15, 1.2), "-x", width=0.6, height=0.7, shutters=False)
    bp.stone_roof(b, HALF_X, HALF_Z, EAVE_Y, RIDGE_Y, snow=snow, rows=3, seed=7)
    bp.chimney(b, -1.1, -1.4, WALL_TOP - 0.3, 3.95)
    # Life around the door: a bench under the +x window, firewood under the -x eave.
    bp.bench(b, (WIDTH / 2 + 0.05, PLINTH, 0.9), 1.4, facing="+x")
    bp.woodpile(b, (-WIDTH / 2 - 0.32, PLINTH, -0.6), 2.2, 1.1, depth=0.42)
    return b


if __name__ == "__main__":
    art.run(__file__, {"Hut": hut(snow=False), "HutSnow": hut(snow=True)})
