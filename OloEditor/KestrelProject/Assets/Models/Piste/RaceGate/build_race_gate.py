"""KESTREL 1950s race course (#2292): slalom gates in two colours, and the banner over the finish.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_race_gate.py

A slalom gate is two bamboo canes with a cloth flag each, 3.4 m apart; the racer passes between them. The finish is a painted
cloth between two spruce poles, stayed with rope.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_slope_kit as slope  # noqa: E402
import kestrel_slope_sheets  # noqa: E402,F401

APART, TALL = 3.40, 1.82
SPAN, BANNER = 7.0, 3.05  # between the finish poles, the banner's lower edge


def gate(cloth: str, band: str) -> art.Builder:
    b = art.Builder(finish=False)
    for k, sx in enumerate((-1, 1)):
        x, lean = sx * APART / 2, sx * 0.03
        b.tube((x, -0.42, 0), (x + lean, TALL, 0), 0.0165, "TrimSki:bamboo", sides=6, radius_b=0.0125)
        b.tube((x + lean * 0.985, TALL - 0.055, 0), (x + lean, TALL + 0.006, 0), 0.0150, band, sides=6)
        slope.flag(b, (x + lean + 0.012, TALL - 0.06, 0.0), 0.44, 0.34, cloth, wave=0.040, sagging=0.10, seed=1.0 + 2.3 * k, nu=5, nv=3)
    return b


def finish(snow: float = 0.0) -> art.Builder:
    b = art.Builder(finish=True)
    half = SPAN / 2
    for sx in (-1, 1):
        slope.round_post(b, sx * half, 0, 4.30, 0.070, lean=(sx * 0.02, 0.0), sides=10)
        for z in (-1.35, 1.35):  # stays to pegs
            slope.hang(b, (sx * (half + 0.02), 4.02, 0), (sx * (half + 0.62), 0.05, z), 0.05, 0.008, slope.ROPE, n=6, sides=4)
            b.tube((sx * (half + 0.66), -0.34, z * 1.03), (sx * (half + 0.60), 0.14, z * 0.985), 0.020, slope.POLE, sides=6)
        slope.tied(b, sx * (half + 0.018), 3.98, 0, 0.066, 0.009)
    wide, high = SPAN - 0.75, (SPAN - 0.75) * 88 / 512 * 0.80
    drop = 0.11

    def at(u, v, side):
        x = (u - 0.5) * wide
        y = BANNER + v * high - drop * (1 - (2 * u - 1) ** 2)
        return (x, y, 0.05 * (1 - (2 * u - 1) ** 2) * (1 - v) + side * 0.002)

    name = "TrimBoards:banner"
    u0, v0, u1, v1 = b._band_rect(name)
    b.sheet(lambda u, v: at(u, v, 1), 18, 2, name, uv=lambda u, v: (u0 + (u1 - u0) * u, v0 + (v1 - v0) * v), facing=(0, 0, 1))
    b.sheet(lambda u, v: at(u, v, -1), 18, 2, name, uv=lambda u, v: (u1 + (u0 - u1) * u, v0 + (v1 - v0) * v), facing=(0, 0, -1))
    for v in (0.0, 1.0):
        points = [(-half + 0.05, BANNER + v * high + 0.03, 0), *(at(k / 14, v, 0) for k in range(15)), (half - 0.05, BANNER + v * high + 0.03, 0)]
        b.pipe(points, 0.008, slope.ROPE, sides=5, caps=False)
    if snow:
        for k, sx in enumerate((-1, 1)):
            slope.snow_ball(b, sx * (half + 0.02), 4.29, 0, 0.072, snow * 0.26, k)
            slope.snow_mound(b, sx * half, 0, 0.50, 0.46, 0.22, 3.0 + k)
    return b


if __name__ == "__main__":
    art.run(__file__, {"RaceGateRed": gate("TrimSlope:flagRed", slope.RED), "RaceGateBlue": gate("TrimBoards:flagBlue", "TrimSlope:blue"), "FinishBanner": finish(), "FinishBannerSnow": finish(0.34)})
