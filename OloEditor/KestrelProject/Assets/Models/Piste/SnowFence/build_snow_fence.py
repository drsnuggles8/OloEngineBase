"""KESTREL snow fence: split pickets woven into wire, on stakes, as sections of 3 m that join end to end.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_snow_fence.py

The bare one, and one that has done its work: half buried, with the drift it was put there to make. See README.md.
"""

import math
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_slope_kit as slope  # noqa: E402
from kestrel_alpine_kit import SNOW, ripple  # noqa: E402

LENGTH, HEIGHT, PITCH = 3.0, 1.22, 0.10
WIRES = (0.24, 0.66, 1.04)


def belly(x: float) -> float:
    """How far the wind has pushed the pickets out between two stakes; nothing at the stakes."""
    return 0.045 * math.sin(math.pi * ((x + LENGTH / 2) % (LENGTH / 2)) / (LENGTH / 2))


def fence(buried: bool) -> art.Builder:
    b = art.Builder(finish=True)
    rng = random.Random(1963)
    half = LENGTH / 2
    for x in (-half, 0.0, half):
        last = x > 0.1  # slimmer, so that in a row it disappears inside the next section's stake and no two faces coincide
        slope.round_post(b, x, -0.045, HEIGHT + (0.152 if last else 0.16), 0.0315 if last else 0.034, lean=(0.0, 0.02), sides=7)
    n, heads = round(LENGTH / PITCH), []
    for k in range(n):
        x = -half + PITCH * (k + 0.5)
        z = belly(x)
        lean, swing = rng.gauss(0, 0.018), rng.gauss(0, 0.012)
        foot = rng.uniform(-0.10, 0.03)
        head = HEIGHT * rng.uniform(0.95, 1.03)
        wide = rng.uniform(0.030, 0.042)
        if rng.random() < 0.05:  # one has snapped off at the upper wire
            head = WIRES[2] - rng.uniform(0.02, 0.10)
        a, c = (x - lean, foot, z - swing), (x + lean, head, z + swing)
        heads.append(c)
        # A split lath, three sides are enough: two faces and a narrow edge, closed at the top.
        tone = slope.PLANKS[0] if rng.random() < 0.72 else slope.PLANKS[1]
        b.beam(a, c, wide, 0.012, tone, up=(1, 0, 0))
    for y in WIRES:  # two strands twisted between the pickets: drawn as one that weaves
        pts = [(-half + LENGTH * k / 12, y - 0.012 * math.sin(math.pi * (k % 6) / 6), belly(-half + LENGTH * k / 12) + 0.0085 * (-1) ** k) for k in range(13)]
        b.pipe(pts, 0.0032, slope.ZINC, sides=4, caps=False)
    if buried:
        # The wind comes from -Z. It scours a trough at the laths and drops its snow behind them, deepest a little way off. The bank
        # rounds off a hand's breadth past the section's ends, so neighbours run into each other and the last one has an end.
        reach = half + 0.42

        def drift(u: float, v: float):
            x = -reach + 2 * reach * u
            z = -1.55 + 3.95 * v
            lee = 0.66 * math.exp(-(((z - 0.80) / (0.60 if z < 0.80 else 0.78)) ** 2))
            weather = 0.34 * math.exp(-(((z + 0.62) / 0.50) ** 2))
            y = (lee**3 + weather**3) ** (1 / 3) * (1 + 0.16 * ripple(x * 0.8, z * 0.9, 3.0))
            end = min(1.0, (reach - abs(x)) / 0.62)
            y *= 0.82 * math.sqrt(max(0.0, 1 - (1 - end) ** 2)) + 0.18 * end
            side = min(1.0, v / 0.16, (1 - v) / 0.16)
            return (x, y - 0.05 - 0.38 * max((1 - side) ** 1.5, 1 - end * 4, 0.0), z)

        b.sheet(drift, 16, 18, SNOW, facing=(0, 1, 0), uv=lambda u, v: (2 * reach * u / 2.0, 4.6 * v / 2.0))
        for x, head, z in heads:
            if rng.random() < 0.55:
                slope.snow_ball(b, x, head, z, 0.017, 0.042, int(x * 100))
        for k, x in enumerate((-half, 0.0, half)):
            slope.snow_ball(b, x, HEIGHT + 0.155, -0.025, 0.033 if k == 2 else 0.036, 0.069 if k == 2 else 0.075, k)
    return b


if __name__ == "__main__":
    art.run(__file__, {"SnowFence": fence(False), "SnowFenceSnow": fence(True)})
