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
from kestrel_snow import smooth01, wild  # noqa: E402

MAST = 0.125
HEAD = platter.BACK - platter.PULLEY + 0.10


def drift(b: art.Builder):
    """The snow over the block, one sheet from the mast outwards: a shallow hollow at the steel, flat over the block so that its corners stay
    covered, a long tail on the lee side. Past its rim it runs on below the ground for a slope."""
    rows = (0.10, 0.16, 0.26, 0.40, 0.53, 0.66, 0.82, 1.00, 1.20, 1.38, 1.46, 1.50)
    lee = math.radians(-35)

    def point(u: float, v: float):
        a, k = math.tau * u, round(v * (len(rows) - 1))
        c, s, r = math.cos(a), math.sin(a), rows[k]
        blunt = 1.0 / (abs(c) ** 4 + abs(s) ** 4) ** 0.25  # as far out at the block's corners as its corners are
        near = min(1.0, max(0.0, (r - 0.30) / 0.23))
        x, z = c * r * (1 + (blunt - 1) * near * (1 if r < 0.7 else max(0.0, 1.40 - r) / 0.70)), s * r * (1 + (blunt - 1) * near * (1 if r < 0.7 else max(0.0, 1.40 - r) / 0.70))
        if k >= len(rows) - 2:
            return (x, -0.12 if k == len(rows) - 2 else -0.95, z)
        side = math.cos(a - lee)
        end = 1.12 + 0.22 * side + 0.16 * wild(c * 1.3, s * 1.3, 4.0)
        t = 1.0 - smooth01((r - 0.50) / (end - 0.50))
        top = 0.345 + 0.045 * side + 0.050 * wild(x * 2.2, z * 2.2, 5.0)
        y = top * t ** 1.15 * (1 + 0.12 * wild(x * 6.0, z * 6.0, 6.0)) - 0.05 * math.exp(-((r - 0.10) / 0.09) ** 2) - 0.03 * smooth01((r - 0.9) / 0.4)
        return (x, y, z)

    b.sheet(point, 30, len(rows) - 1, slope.SNOW, facing=(0, 1, 0))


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
