"""KESTREL piste marker: an enamelled disc in the run's colour on a peeled larch pole, bare and snowed,
and the same without a number, for the one the game writes.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_piste_marker.py

See README.md beside this file.
"""

import math
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_slope_kit as slope  # noqa: E402
from kestrel_alpine_kit import SNOW  # noqa: E402

RADIUS, CENTRE, TOP = 0.1875, 1.90, 2.16


def marker(colour: str, snow: float = 0.0, blank: bool = False) -> art.Builder:
    """`blank` leaves the number out and takes everything from TrimBoards, so that a thousand markers are one material."""
    b = art.Builder(finish=True)
    pole, zinc, rim, disc = ("TrimBoards:pole", "TrimBoards:zinc", "TrimBoards:iron", "TrimBoards") if blank else (slope.POLE, slope.ZINC, slope.IRON, "TrimSigns")
    b.tube((0.006, -slope.PROP_FOUNDATION, 0), (0, 1.15, 0), 0.027, pole, sides=7, radius_b=0.024, caps=False)
    b.tube((0, 1.15, 0), (-0.004, TOP - 0.03, 0), 0.024, pole, sides=7, radius_b=0.021, caps=False)
    b.tube((-0.004, TOP - 0.03, 0), (-0.004, TOP, 0), 0.021, pole, sides=7, radius_b=0.012)
    # One disc each way: a skier meets it from above, a walker from below. A bolt goes through both.
    for yaw in (0, 180):
        with b.push((0, 0, 0), yaw):
            slope.disc(b, (0, CENTRE, 0.031), RADIUS, f"{disc}:disc{colour}", back=None, rim=rim, segments=28, plain=True)
            for y in (CENTRE - 0.124, CENTRE + 0.124):
                b.tube((0, y, 0.036), (0, y, 0.044), 0.009, zinc, sides=5)
    if snow:
        # What the wind leaves: a crest on the disc's upper rim, a cap on the pole, a mound at the foot.
        def crest(u: float, v: float):
            a = math.radians(42 + 96 * u)
            thick = snow * 0.17 * math.sin(math.pi * u) ** 0.6
            t = math.pi * v
            r = RADIUS + 0.001 + thick * math.sin(t)
            return (math.cos(a) * r, CENTRE + math.sin(a) * r, -math.cos(t) * 0.040)

        b.sheet(crest, 7, 4, SNOW, facing=(0, 1, 0), uv=lambda u, v: (u * 0.18, v * 0.06))
        slope.snow_ball(b, -0.004, TOP - 0.012, 0, 0.026, snow * 0.14, 1)
        slope.snow_mound(b, 0, 0, 0.30, 0.27, 0.14, 2.0)
    return b


if __name__ == "__main__":
    art.run(__file__, {f"PisteMarker{c}{'Blank' if k else ''}{'Snow' if s else ''}": marker(c, s, k) for k in (False, True) for c in ("Blue", "Red", "Black") for s in (0.0, 0.34)})
