"""KESTREL snow roller, drawn by two men on skis: a slatted wooden drum in a frame with a drawbar.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_snow_roller.py

The whole roller as one part, and frame and drum apart, so that the drum can turn. See README.md beside this file.
"""

import math
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_slope_kit as slope  # noqa: E402

RADIUS, WIDTH, SLATS = 0.52, 1.52, 20
OLD, NEW, LARCH, IRON = slope.PLANKS[0], slope.PLANKS[1], slope.LARCH, slope.IRON


def drum(b: art.Builder):
    """Slats with a hand's breadth between them, on three felloe rims with spokes; the gaps leave the ribbed track a roller is for."""
    y, half = RADIUS, WIDTH / 2
    inner = RADIUS - 0.036
    for x in (-half + 0.12, 0.0, half - 0.12):
        # Each rim is sawn from boards in two layers and hooped with iron.
        b.lathe((x, y, 0), (1, 0, 0), [(inner - 0.075, -0.030), (inner, -0.030), (inner, 0.030), (inner - 0.075, 0.030), (inner - 0.075, -0.030)], [OLD, IRON, OLD, OLD], segments=28)
        for k in range(6 if x else 4):
            a = math.tau * (k + 0.25) / (6 if x else 4)
            c, s = math.cos(a), math.sin(a)
            b.beam((x, y + c * 0.055, s * 0.055), (x, y + c * (inner - 0.070), s * (inner - 0.070)), 0.062, 0.036, LARCH, up=(1, 0, 0), bevel=0.006)
        b.lathe((x, y, 0), (1, 0, 0), [(0.026, -0.052), (0.078, -0.050), (0.085, -0.030), (0.085, 0.030), (0.078, 0.050), (0.026, 0.052)], NEW, segments=14)
    for k in range(SLATS):
        a = math.tau * k / SLATS
        c, s = math.cos(a), math.sin(a)
        r = RADIUS - 0.018
        tone = (NEW, NEW, OLD, NEW, LARCH)[(k * 3) % 5] if k != 7 else LARCH
        b.beam((-half, y + c * r, s * r), (half, y + c * r, s * r), 0.036, 0.078, tone, up=(0, c, s), bevel=0.006)
        for x in (-half + 0.12, half - 0.12):
            slope.nail(b, (x, y + c * (RADIUS + 0.0002), s * (RADIUS + 0.0002)), (0, c, s), 0.0085)
    b.tube((-half - 0.105, y, 0), (half + 0.105, y, 0), 0.021, IRON, sides=10)


def frame(b: art.Builder):
    """Two side beams from the axle, a drawbar with a crossbar for two men, a scraper board, a brake pole and its rope."""
    y, half = RADIUS, WIDTH / 2
    side = half + 0.062
    front = 0.80
    for sx in (-1, 1):
        x = sx * side
        b.beam((x, y + 0.012, -0.74), (x, y + 0.055, front + 0.05), 0.100, 0.058, LARCH, up=(0, 1, 0), bevel=0.008)
        # The bearing: an iron strap bent over a greased block of beech.
        b.box((x, y - 0.045, 0), (0.060, 0.095, 0.150), OLD, bevel=0.007)
        b.pipe([(x, y + 0.085, -0.070), (x, y - 0.055, -0.070), (x, y - 0.100, -0.030), (x, y - 0.100, 0.030), (x, y - 0.055, 0.070), (x, y + 0.085, 0.070)], 0.0075, IRON, sides=6, bend=0.035, steps=2)
        b.lathe((x + sx * 0.030, y, 0), (sx, 0, 0), [(0.0, 0.026), (0.026, 0.026), (0.030, 0.018), (0.030, 0.0)], IRON, segments=10)
        # Knees tie the side beams to the drawbar.
        b.beam((sx * (side - 0.02), y + 0.070, front), (sx * 0.05, 0.700, 1.46), 0.070, 0.050, LARCH, up=(0, 1, 0), bevel=0.007)
    b.box((0, y + 0.062, front), (2 * side + 0.12, 0.095, 0.085), NEW, bevel=0.009)
    b.box((0, y + 0.010, -0.70), (2 * side + 0.12, 0.085, 0.075), NEW, bevel=0.009)
    # The drawbar rises to the hands; the men stand either side of it and push the crossbar with their hips.
    tip = (0.0, 0.965, 2.62)
    b.tube((0, y + 0.075, front - 0.18), tip, 0.040, slope.POLE, sides=10, radius_b=0.031)
    b.tube((-0.78, 0.965, 2.52), (0.78, 0.965, 2.52), 0.022, slope.POLE, sides=9)
    for sx in (-1, 1):
        b.beam((sx * 0.52, 0.955, 2.51), (0.0, 0.855, 1.98), 0.034, 0.028, LARCH, up=(0, 1, 0), bevel=0.004)
        for x0 in (0.30, 0.66):  # leather wound where they hold it
            b.lathe((sx * x0, 0.965, 2.52), (1, 0, 0), [(0.0225, -0.055), (0.0262, -0.050), (0.0262, 0.050), (0.0225, 0.055)], IRON, segments=9)
    slope.tied(b, 0.0, 0.965, 2.52, 0.030, 0.0075)
    b.lathe((0, y + 0.115, front), (0, 1, 0), [(0.0, 0.0), (0.026, 0.0), (0.024, 0.014), (0.0, 0.017)], slope.ZINC, segments=6)
    # A folding prop keeps the bar out of the snow while nobody holds it.
    b.tube((0.045, 0.875, 2.08), (0.060, -0.10, 2.20), 0.019, slope.POLE, sides=8, radius_b=0.015)
    b.tube((-0.055, 0.862, 2.08), (0.095, 0.862, 2.08), 0.0075, IRON, sides=6)
    # Behind: a scraper that keeps the drum from balling up, and two lines for the men who hold it back on a steep slope.
    with b.push((0, 0, -0.615)):
        b.beam((-half + 0.02, y - 0.105, 0.0), (half - 0.02, y - 0.105, 0.0), 0.165, 0.026, OLD, up=(0, 1, -0.28), bevel=0.004)
        for sx in (-1, 1):
            b.beam((sx * (half - 0.24), y + 0.020, -0.062), (sx * (half - 0.24), y - 0.160, 0.010), 0.044, 0.008, IRON, up=(1, 0, 0))
    for sx in (-1, 1):
        x = sx * (side - 0.18)
        b.lathe((x, y + 0.010, -0.742), (1, 0, 0), [(0.012, -0.006), (0.026, -0.006), (0.026, 0.006), (0.012, 0.006), (0.012, -0.006)], IRON, segments=10)
        b.pipe([(x, y - 0.005, -0.752), (x + sx * 0.03, 0.22, -0.90), (x + sx * 0.05, 0.016, -1.05), (x + sx * 0.16, 0.014, -1.38), (x - sx * 0.02, 0.014, -1.66), (x - sx * 0.17, 0.014, -1.50)], 0.0095, slope.ROPE, sides=6, bend=0.12, steps=3)
        slope.tied(b, x - sx * 0.168, 0.030, -1.50, 0.004, 0.0085, turns=2)
    # A shovel strapped to the side beam: a roller never went out without one.
    with b.push((side + 0.052, y + 0.085, -0.10)):
        b.tube((0, 0, -0.52), (0, 0.030, 0.62), 0.0155, LARCH, sides=8)
        b.plate([(-0.006, -0.115, 0.60), (-0.006, 0.150, 0.60), (-0.006, 0.150, 0.89), (-0.006, 0.020, 0.94), (-0.006, -0.115, 0.89)], (1, 0, 0), 0.004, slope.ZINC)
        for z in (-0.30, 0.34):
            b.torus((-0.022, 0.0, z), (0, 0, 1), 0.052, 0.0055, slope.ROPE, segments=10, sides=5)


def roller(parts) -> art.Builder:
    b = art.Builder(finish=True)
    for part in parts:
        part(b)
    return b


if __name__ == "__main__":
    art.run(__file__, {"SnowRoller": roller((drum, frame)), "SnowRollerDrum": roller((drum,)), "SnowRollerFrame": roller((frame,))})
