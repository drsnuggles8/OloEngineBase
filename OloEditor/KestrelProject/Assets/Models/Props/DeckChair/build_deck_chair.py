"""KESTREL deck chair of the sun terrace: a folding beech frame with arms, a striped canvas, and a blanket left on it.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_deck_chair.py

Three canvases, and one folded against a wall. See README.md beside this file.
"""

import math
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_prop_kit as props  # noqa: E402

HALF = 0.285  # half the frame's width
BEECH, IRON = props.BEECH, "TrimProps:hoop"


def rod(b, y, z, half, radius=0.0125):
    b.tube((-half, y, z), (half, y, z), radius, BEECH, sides=8)


def open_chair(colour: str, blanket: bool = False) -> art.Builder:
    """As in the Igls photograph: a long frame that carries the canvas, a shorter one that props it, arms between them."""
    b = art.Builder(finish=True)
    # Side view in (y, z), +Z to the sitter's feet. The sling frame runs from the head, behind, down to the feet in front.
    head, foot = (0.955, -0.560), (0.030, 0.600)
    at = lambda t: (head[0] + (foot[0] - head[0]) * t, head[1] + (foot[1] - head[1]) * t)  # noqa: E731
    prop_top, prop_foot = (0.560, 0.235), (0.020, -0.470)
    pivot_t = 0.545
    for side in (-1, 1):
        x = side * HALF
        props.lath(b, (x, *head), (x, *foot), 0.042, 0.022, up=(0, 0.6, 0.8))
        xi = side * (HALF - 0.027)
        props.lath(b, (xi, *prop_top), (xi, *prop_foot), 0.040, 0.022, up=(0, 0.6, -0.8))
        py, pz = at(pivot_t)
        b.tube((side * (HALF - 0.045), py, pz), (side * (HALF + 0.020), py, pz), 0.0055, IRON, sides=6)
        b.lathe((side * (HALF + 0.011), py, pz), (side, 0, 0), [(0.0125, 0.0), (0.0125, 0.0035), (0.0, 0.006)], IRON, segments=8)
        # The arm: a flat board on the sling frame behind and a slim post in front.
        ay, az = at(0.27)
        xo = side * (HALF + 0.030)
        b.plate([(xo - 0.024, 0.655, az - 0.01), (xo + 0.024, 0.655, az - 0.01), (xo + 0.028, 0.640, 0.215), (xo + 0.016, 0.638, 0.262), (xo - 0.016, 0.638, 0.262), (xo - 0.028, 0.640, 0.215)], (0, 1, 0), 0.017, BEECH, bevel=0.005)
        props.lath(b, (side * (HALF + 0.004), prop_top[0] - 0.012, prop_top[1] + 0.004), (xo, 0.640, 0.225), 0.030, 0.018, up=(0, 0.2, 1))
        b.tube((side * (HALF + 0.004), ay - 0.004, az + 0.004), (xo + 0.004 * side, 0.660, az + 0.012), 0.006, IRON, sides=6)
    rod(b, *at(0.012), HALF + 0.020, 0.0145)
    rod(b, *at(0.985), HALF + 0.004, 0.0145)
    rod(b, *at(0.80), HALF - 0.004)
    rod(b, prop_foot[0] + 0.006, prop_foot[1] + 0.008, HALF - 0.018, 0.0135)
    # The prop frame's second bar runs under the canvas: above it, it would lie across the sitter's knees.
    rod(b, 0.262, -0.150, HALF - 0.018)
    # The notched rack on which the prop frame rests.
    for side in (-1, 1):
        x = side * (HALF - 0.004)
        a, c = at(0.88), (prop_foot[0] + 0.055, prop_foot[1] + 0.05)
        props.lath(b, (x, a[0] - 0.012, a[1]), (x, c[0], c[1]), 0.034, 0.016, up=(0, 1, 0))
        for k in range(3):
            t = 0.70 + 0.09 * k
            b.box((x, a[0] + (c[0] - a[0]) * t + 0.014, a[1] + (c[1] - a[1]) * t), (0.018, 0.014, 0.022), BEECH)
    # The canvas hangs between the end bars: a catenary with a dent where people sit.
    a, c = at(0.012), at(0.80)
    wide = HALF - 0.032

    def sling(u: float, v: float):
        t = v
        y = a[0] + (c[0] - a[0]) * t
        z = a[1] + (c[1] - a[1]) * t
        deep = 0.150 * math.sin(math.pi * t) ** 0.9 * (1 - 0.25 * (2 * t - 1))
        edge = abs(2 * u - 1)
        deep *= 1 - 0.13 * edge**2
        return ((2 * u - 1) * wide * (1 - 0.030 * math.sin(math.pi * t)), y - deep * 0.80, z - deep * 0.55)

    props.cloth(b, sling, 8, 16, props.CANVAS[colour], 1.34)
    for t_, y0, z0 in ((0, *a), (1, *c)):  # the hems, turned round their bars
        b.tube((-wide, y0, z0), (wide, y0, z0), 0.0178, props.CANVAS[colour], sides=10, caps=False)
    for x in (-wide + 0.03, 0.0, wide - 0.03):
        b.lathe((x, a[0] - 0.012, a[1] + 0.024), (0, -0.55, 0.8), [(0.0055, 0.0), (0.0045, 0.0025), (0.0, 0.003)], IRON, segments=6)
    if blanket:
        # Folded in four and thrown over the foot end.
        def fold(u: float, v: float):
            x = -0.235 + 0.44 * u + 0.012 * math.sin(7 * v)
            p = sling(0.5, 0.60 + 0.34 * min(1.0, v / 0.62)) if v < 0.62 else None
            if p:
                return (x, p[1] + 0.022 + 0.006 * math.sin(9 * u + 5 * v), p[2] + 0.012)
            q = sling(0.5, 0.94)
            w = (v - 0.62) / 0.38
            return (x, q[1] + 0.022 - 0.270 * w**1.25 + 0.006 * math.sin(9 * u + 5 * v), q[2] + 0.012 + 0.070 * math.sin(math.pi * min(1, w * 0.9)) + 0.020 * math.sin(8 * u) * w)

        props.cloth(b, fold, 9, 14, props.BLANKET, 0.95, thick=0.009)
    return b


def folded(colour: str) -> art.Builder:
    """Folded flat and leaned against a wall, which stands at z = -0.16; the canvas hangs in a loop."""
    b = art.Builder(finish=True)
    lean = 0.115
    for layer, (half, top) in enumerate(((HALF, 1.47), (HALF - 0.027, 0.98))):
        z = 0.030 * layer
        for side in (-1, 1):
            props.lath(b, (side * half, 0.0, 0.08 + z), (side * half, top, 0.08 + z - lean * top), 0.022, 0.042 if layer == 0 else 0.040, up=(1, 0, 0))
        for y in (0.05, top - 0.04) if layer else (0.05, 0.42, top - 0.015):
            b.tube((-half, y, 0.08 + z - lean * y), (half, y, 0.08 + z - lean * y), 0.0135, BEECH, sides=8)
    for side in (-1, 1):
        b.tube((side * (HALF - 0.05), 0.66, 0.112 - lean * 0.66), (side * (HALF + 0.018), 0.66, 0.095 - lean * 0.66), 0.0055, IRON, sides=6)
        b.plate([(side * (HALF + 0.030) - 0.024, 0.34, 0.098 - lean * 0.34), (side * (HALF + 0.030) + 0.024, 0.34, 0.098 - lean * 0.34), (side * (HALF + 0.030) + 0.020, 0.86, 0.098 - lean * 0.86), (side * (HALF + 0.030) - 0.020, 0.86, 0.098 - lean * 0.86)], (0, 0.1, 1), 0.016, BEECH, bevel=0.004)
    wide = HALF - 0.032

    def loop(u: float, v: float):
        y = 1.455 - 1.035 * v
        sag = 0.115 * math.sin(math.pi * v) + 0.012 * math.sin(3 * math.pi * v + 4 * u)
        return ((2 * u - 1) * wide * (1 - 0.05 * math.sin(math.pi * v)), y, 0.080 - lean * y + 0.018 + sag)

    props.cloth(b, loop, 7, 12, props.CANVAS[colour], 1.34)
    return b


if __name__ == "__main__":
    art.run(__file__, {"DeckChairRed": open_chair("Red"), "DeckChairBlue": open_chair("Blue", blanket=True), "DeckChairGreen": open_chair("Green"), "DeckChairFolded": folded("Red")})
