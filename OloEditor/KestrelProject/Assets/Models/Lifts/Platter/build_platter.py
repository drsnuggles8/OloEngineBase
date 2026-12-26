"""KESTREL platter lift of about 1955: the line tower, bare and under snow, and the pole with its disc. The stations are build_platter_stations.py's.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_platter.py

See README.md beside this file for the attachment points and the photographs.
"""

import math
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_lift_kit as lift  # noqa: E402
import kestrel_platter_kit as platter  # noqa: E402
import kestrel_slope_kit as slope  # noqa: E402
from kestrel_alpine_kit import run_out  # noqa: E402
from kestrel_snow import smooth01, wild  # noqa: E402

MAST = 0.125
HEAD = platter.BACK - platter.PULLEY + 0.10


def drift(b: art.Builder):
    """The snow over the block, one sheet from the mast outwards: a shallow hollow at the steel, just over the block's corners, then a long run-out
    that meets the ground level, as at the huts. Short on the riders' side, whose skis keep the track open. Its rim lies under the snow of
    the ground and runs on below it for a slope."""
    shares = (0.10, 0.22, 0.34, 0.46, 0.59, 0.73, 0.87, 1.0)  # of the way from the block to the rim
    inside = (0.10, 0.17, 0.30, 0.44)

    def point(u: float, v: float):
        a, k = math.tau * u, round(v * 14)
        c, s = math.cos(a), math.sin(a)
        corner = 1.0 / (abs(c) ** 6 + abs(s) ** 6) ** (1 / 6)  # the block is square: the flat part reaches as far out at its corners
        # Metres from the mast to the rim: long down the wind, short where people ski past at x = 1.2.
        reach = 2.15 + 0.22 * math.cos(a - 2.6) + 0.26 * wild(c * 1.4, s * 1.4, 4.0) - 1.05 * smooth01((c - 0.05) / 0.75)
        if k < len(inside):
            r = inside[k] * (corner if k > 1 else 1.0)
            q = 0.0
        else:
            q = shares[min(k - len(inside), len(shares) - 1)]
            r = 0.47 * corner + (reach - 0.47 * corner) * q
        x, z = c * r, s * r
        if k == 14:  # deep down it is round the mast again: the part's middle has to be its pivot
            return (c * 2.50, -0.95, s * 2.50)
        if k in (12, 13):  # past the rim it bends down gently, for ground that falls away
            far = r + (0.22 if k == 12 else 0.50) * min(1.0, reach / 1.8)
            return (c * far, -0.085 if k == 12 else -0.24, s * far)
        crest = 0.300 + 0.030 * wild(x * 2.0, z * 2.0, 5.0)
        y = crest * run_out(q) * (1 + 0.16 * wild(x * 3.1, z * 3.1, 6.0) * min(1.0, 4 * q)) - 0.022 * q * q
        return (x, y - 0.045 * math.exp(-((math.hypot(x, z) - 0.10) / 0.09) ** 2), z)

    b.sheet(point, 32, 14, slope.SNOW, facing=(0, 1, 0))


def tower(snow: float = 0.0) -> art.Builder:
    """One round mast; the arm for the riders' rope lower, the arm for the returning poles higher, one pulley on each, as photographed in 1956."""
    b = art.Builder(finish=True)
    lift.footing(b, 0, 0, 0.90, 0.24)
    foot = 0.24
    b.box((0, foot + 0.011, 0), (0.50, 0.022, 0.50), lift.GREEN, bevel=0.004)
    for sx in (-1, 1):
        for sz in (-1, 1):
            b.tube((sx * 0.195, foot + 0.022, sz * 0.195), (sx * 0.195, foot + 0.030, sz * 0.195), 0.030, lift.ZINC, sides=12)
            b.tube((sx * 0.195, foot + 0.030, sz * 0.195), (sx * 0.195, foot + 0.052, sz * 0.195), 0.0185, lift.ZINC, sides=6)
            b.tube((sx * 0.195, foot + 0.052, sz * 0.195), (sx * 0.195, foot + 0.078, sz * 0.195), 0.011, lift.ZINC, sides=8)
    for k in range(4):
        with b.push((0, 0, 0), 90 * k):
            b.plate([(MAST - 0.008, foot + 0.020, -0.005), (0.235, foot + 0.020, -0.005), (0.235, foot + 0.045, -0.005), (MAST - 0.008, foot + 0.225, -0.005)], (0, 0, 1), 0.010, lift.GREEN, bevel=0.002)
    b.tube((0, foot + 0.02, 0), (0, HEAD, 0), MAST, lift.GREEN, sides=28)
    b.lathe((0, HEAD, 0), (0, 1, 0), [(MAST - 0.004, -0.030), (MAST + 0.010, -0.030), (MAST + 0.012, -0.026), (MAST + 0.012, 0.006), (MAST + 0.006, 0.012), (MAST * 0.5, 0.024), (0.0, 0.028)], lift.GREEN, segments=28)
    platter.arm(b, 1, platter.UP, MAST, snow=snow)
    platter.arm(b, -1, platter.BACK, MAST, wire=True, snow=snow)
    # Climbing irons, left and right in turn, from above a rider's reach to the upper arm.
    y, k = 1.95, 0
    while y < HEAD - 0.42:
        sz = 1 if k % 2 else -1
        if min(abs(y - (rope - platter.PULLEY - drop)) for rope in (platter.UP, platter.BACK) for drop in (0.0, 0.66)) > 0.09:
            z = sz * (MAST - 0.004)
            b.pipe([(-0.085, y, z * 0.72), (-0.085, y, z + sz * 0.150), (0.085, y, z + sz * 0.150), (0.085, y, z * 0.72)], 0.0095, lift.ZINC, sides=6, bend=0.03, steps=2)
        y, k = y + 0.27, k + 1
    with b.push((0, 0, -MAST - 0.032), 180):  # the tower's number, for whoever comes up
        b.picture(-0.17, 1.52, 0.34, 0.17, 0.0, 0.006, "TrimLift:plate", lift.ZINC, margin=0.005, chamfer=0.001)
        for up in (1.56, 1.65):
            b.box((0, up, -0.023), (0.20, 0.022, 0.022), lift.ZINC)
    if snow:
        slope.snow_ball(b, 0, HEAD + 0.030, 0, MAST + 0.014, 0.15, 4)
        drift(b)
        slope.snow_line(b, (-0.17, 1.697, -MAST - 0.029), (0.17, 1.697, -MAST - 0.029), 0.030, 0.030, 6.0)
    return b


def carrier() -> art.Builder:
    b = art.Builder(finish=True)
    platter.pole(b)
    return b


if __name__ == "__main__":
    art.run(__file__, {"PlatterTower": tower(), "PlatterTowerSnow": tower(0.21), "PlatterPole": carrier()})
