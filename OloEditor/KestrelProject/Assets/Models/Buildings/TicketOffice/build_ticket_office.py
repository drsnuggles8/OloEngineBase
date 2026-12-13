"""KESTREL 1950s ticket office (kestrel.building.ticket_office, 10 x 5 x 8 m).

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_ticket_office.py
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_building_parts as bp  # noqa: E402

W, D = 8.0, 5.0


def office() -> art.Builder:
    b = art.Builder()
    windows = [((x, 1.6, D / 2 + 0.03), "+z", 0.9, 0.9) for x in (-2.4, 0.0, 2.4)]
    windows += [((W / 2 + 0.03, 1.7, z), "+x", 0.8, 1.0) for z in (-1.5, 1.5)]
    windows += [((-W / 2 - 0.03, 1.7, 0.0), "-x", 0.8, 1.0)]
    bp.chalet(b, (10, 5, 8), W, D, 2.9, 3.1, plinth=0.4, windows=windows, doors=[((-W / 2 - 0.02, 0.4, -1.6), "-x")], chimneys=[(1.8, -1.2)], seed=11)
    # The ticket windows' counter and canopy, and the board over them.
    b.box((0, 1.12, D / 2 + 0.18), (6.4, 0.06, 0.34), "LarchBoardsDark", bevel=0.01)
    b.box((0, 2.55, D / 2 + 0.45), (7.0, 0.08, 0.9), "LarchShingles", bevel=0.01)
    for x in (-3.3, 3.3):
        b.beam((x, 2.4, D / 2 + 0.02), (x, 2.55, D / 2 + 0.85), 0.08, 0.08, "LarchBoardsDark")
    b.box((0, 2.85, D / 2 + 0.06), (3.2, 0.45, 0.04), "Signboard", bevel=0.01)
    # Queue rails in front of the windows.
    for x in (-1.2, 1.2):
        for z in (D / 2 + 0.6, D / 2 + 1.35):
            b.tube((x, 0.0, z), (x, 1.0, z), 0.03, "GalvanisedSteel", sides=8)
        b.tube((x, 1.0, D / 2 + 0.6), (x, 1.0, D / 2 + 1.35), 0.025, "GalvanisedSteel", sides=8)
    return b


if __name__ == "__main__":
    art.run(__file__, {"TicketOffice": office()})
