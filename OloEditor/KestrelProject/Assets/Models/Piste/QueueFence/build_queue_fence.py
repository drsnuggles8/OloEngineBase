"""KESTREL queue furniture: a plank fence, a rope lane on pickets and the lift's painted rail, as sections that join end to end.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_queue_fence.py

See README.md beside this file for how sections meet.
"""

import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_slope_kit as slope  # noqa: E402

SECTION = 2.5  # a section reaches from x = -1.25 to +1.25; the end posts of two neighbours fall on each other


def inner(x: float) -> float:
    """The right end's post is a little slimmer: in a row it disappears inside the next section's, so no two faces coincide and flicker."""
    return 0.93 if x > 0 else 1.0


def plank_section(snow: float = 0.0) -> art.Builder:
    """Two round posts and three sawn planks on the side of the queue, +Z."""
    b = art.Builder(finish=True)
    h = SECTION / 2
    for x in (-h, h):
        slope.round_post(b, x, 0, 1.10 - (0.008 if x > 0 else 0.0), 0.062 * inner(x))
    rng = random.Random(7)
    for k, (y, wide, tone) in enumerate(((0.34, 0.135, 1), (0.65, 0.150, 0), (0.96, 0.140, 1))):
        # Planks butt on the middle of the shared post: past it they would lie in the neighbour's.
        a = c = y + rng.uniform(-0.02, 0.02)
        z = 0.062 + 0.012
        b.beam((-h + 0.0015, a, z), (h - 0.0015, c, z), wide, 0.024, slope.PLANKS[tone], up=(0, 1, 0), bevel=0.004)
        for x, yy in ((-h + 0.026, a), (h - 0.026, c)):
            for up in (-0.034, 0.034):
                slope.nail(b, (x, yy + up, z + 0.012), (0, 0, 1))
        if snow and k == 2:
            slope.snow_line(b, (-h + 0.01, a + wide / 2, z), (h - 0.01, c + wide / 2, z), 0.040, snow * 0.24, 2.0)
    if snow:
        for k, x in enumerate((-h, h)):
            slope.snow_ball(b, x, 1.10, 0, 0.066 * inner(x), snow * 0.28 * inner(x), k)
            slope.snow_mound(b, x, 0, 0.40 * inner(x), 0.38 * inner(x), 0.19 * inner(x), 4.0)
    return b


def rope_section(snow: float = 0.0) -> art.Builder:
    """Three sawn pickets with a hemp rope hitched from one to the next."""
    b = art.Builder(finish=True)
    h = SECTION / 2
    y = 0.90
    stakes = ((-h, 0.0), (0.0, 0.012), (h, 0.0))
    for k, (x, lean) in enumerate(stakes):
        b.tube((x - lean, -slope.PROP_FOUNDATION, 0), (x + lean, 0.98, 0), 0.0245 * inner(x), slope.POLE, sides=7, radius_b=0.021 * inner(x), caps=False)
        b.tube((x + lean, 0.98, 0), (x + lean * 1.02, 1.02 - (0.004 if x > 0 else 0.0), 0), 0.021 * inner(x), slope.RED, sides=7, radius_b=0.017 * inner(x))
        slope.tied(b, x + lean * 0.9, y, 0, 0.0215 * inner(x), rope=0.009 * inner(x))
    for (xa, _), (xb, _), drop, seed in ((stakes[0], stakes[1], 0.085, 0), (stakes[1], stakes[2], 0.115, 1)):
        slope.hang(b, (xa, y, 0.030), (xb, y, 0.030), drop, 0.0095, slope.ROPE, n=8, sides=5)
        if snow:
            pts = slope.sag((xa, y, 0.030), (xb, y, 0.030), drop, 8)
            slope.snow_line(b, tuple(v + (0.0085 if i == 1 else 0) for i, v in enumerate(pts[1])), tuple(v + (0.0085 if i == 1 else 0) for i, v in enumerate(pts[4])), 0.020, snow * 0.06, 3.0 + seed)
    # The free end somebody left hanging from the middle picket.
    b.pipe([(0.02, y - 0.012, 0.030), (0.045, y - 0.05, 0.040), (0.052, y - 0.20, 0.036), (0.060, y - 0.31, 0.042)], 0.0088, slope.ROPE, sides=5, bend=0.03, steps=2)
    if snow:
        for k, (x, _) in enumerate(stakes):
            slope.snow_ball(b, x, 1.015, 0, 0.022 * inner(x), snow * 0.12 * inner(x), k)
            slope.snow_mound(b, x, 0, 0.26 * inner(x), 0.25 * inner(x), 0.12 * inner(x), 6.0)
    return b


def rail_section(snow: float = 0.0) -> art.Builder:
    """The station's own rail: a planed handrail on squared posts, whitewashed once and worn dark where gloves slide."""
    b = art.Builder(finish=True)
    h = SECTION / 2
    for x in (-h, 0.0, h):
        b.box((x, (0.98 - slope.PROP_FOUNDATION) / 2, 0), (0.075 * inner(x), 0.98 + slope.PROP_FOUNDATION, 0.075 * inner(x)), "TrimSlope:white", bevel=0.006)
        for z in (-1, 1):
            b.lathe((x, 0.56, z * 0.0375 * inner(x)), (0, 0, z), [(0.012, 0.0), (0.011, 0.004), (0.0, 0.006)], slope.ZINC, segments=6)
    b.box((0, 1.00, 0), (SECTION - 0.003, 0.045, 0.125), slope.PLANKS[1], bevel=0.010)
    b.box((0, 0.56, 0.050), (SECTION - 0.003, 0.095, 0.026), "TrimSlope:white", bevel=0.005)
    if snow:
        slope.snow_line(b, (-h, 1.0225, -0.01), (-0.15, 1.0225, -0.01), 0.105, snow * 0.28, 1.0)
        slope.snow_line(b, (0.30, 1.0225, 0.0), (h, 1.0225, 0.0), 0.110, snow * 0.24, 2.0)
        slope.snow_line(b, (-h, 0.6075, 0.05), (h, 0.6075, 0.05), 0.024, snow * 0.08, 3.0)
        for k, x in enumerate((-h, 0.0, h)):
            slope.snow_mound(b, x, 0, 0.36 * inner(x), 0.34 * inner(x), 0.16 * inner(x), 4.0 if k != 1 else 5.0)
    return b


if __name__ == "__main__":
    art.run(
        __file__,
        {
            "QueueFence": plank_section(),
            "QueueFenceSnow": plank_section(0.34),
            "RopeLane": rope_section(),
            "RopeLaneSnow": rope_section(0.34),
            "QueueRail": rail_section(),
            "QueueRailSnow": rail_section(0.34),
        },
    )
