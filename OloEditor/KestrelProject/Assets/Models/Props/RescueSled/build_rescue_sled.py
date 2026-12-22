"""KESTREL rescue sled: the light-metal trough with four handles that mountain rescuers of the 1950s steered on skis.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_rescue_sled.py

Empty, and packed for a call-out. No emblem: the red cross is a protected sign. See README.md beside this file.
"""

import math
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_prop_kit as props  # noqa: E402
import kestrel_slope_kit as slope  # noqa: E402

LENGTH, WIDE, DEEP = 2.12, 0.27, 0.225
TIN, BEECH, HOOP, BLANKET = props.TIN, props.BEECH, props.HOOP, props.BLANKET


def hull_at(t: float):
    """(half width, depth, rise of the keel) at t in -1..1 from stern to bow: a boat that is nearly the same both ways."""
    e = abs(t)
    end = max(0.0, (e - 0.62) / 0.38)
    return WIDE * (1 - 0.48 * end**2.0), DEEP * (1 - 0.62 * end**2.2), 0.200 * end**2.1 + 0.012


def trough(b: art.Builder):
    """The trough: outside and inside skins, a rolled rim, three pressed keels, ribs riveted across."""
    profile = [(-1.0, 1.0), (-0.97, 0.55), (-0.86, 0.16), (-0.66, 0.0), (-0.22, 0.0), (0.22, 0.0), (0.66, 0.0), (0.86, 0.16), (0.97, 0.55), (1.0, 1.0)]
    half = LENGTH / 2

    def skin(u: float, v: float, inset: float):
        k = round(u * (len(profile) - 1))
        px, py = profile[k]
        w, d, y = hull_at(2 * v - 1)
        return (px * (w - inset), y + inset + py * (d - inset), (2 * v - 1) * half)

    _, v0, _, v1 = b._band_rect(TIN)
    for inset, facing in ((0.0, (0, -1, 0)), (0.005, (0, 1, 0))):
        b.sheet(lambda u, v, i=inset: skin(u, v, i), len(profile) - 1, 16, TIN, facing=facing, uv=lambda u, v: (v * LENGTH / 2.0, v0 + (v1 - v0) * u))
    rim = lambda side: [(side * (hull_at(t)[0] + 0.004), hull_at(t)[2] + hull_at(t)[1], t * half) for t in [k / 9 for k in range(-9, 10)]]  # noqa: E731
    for side in (-1, 1):
        b.pipe(rim(side), 0.0095, TIN, sides=7)
    for end in (-1, 1):  # the transoms
        w, d, y = hull_at(end)
        ring = [(px * w, y + py * d, end * half) for px, py in profile]
        b.poly(ring[::-1] if end < 0 else ring, TIN)
        inside = [(x * 0.985, y_ + 0.003, z_ - end * 0.004) for x, y_, z_ in ring]
        b.poly(inside if end < 0 else inside[::-1], TIN)
        b.tube((-w - 0.004, y + d, end * half), (w + 0.004, y + d, end * half), 0.0095, TIN, sides=7)
    for x in (-0.115, 0.0, 0.115):
        b.beam((x, 0.006, -0.62 * half), (x, 0.006, 0.62 * half), 0.012, 0.022, props.HOOP, up=(0, 1, 0))
    for z in (-0.62, -0.21, 0.21, 0.62):
        w, d, y = hull_at(z / half)
        pts = [(px * (w - 0.008), y + 0.008 + py * (d - 0.02), z) for px, py in profile]
        for a, c in zip(pts, pts[1:]):
            b.beam(a, c, 0.004, 0.026, TIN, up=(-(c[1] - a[1]), c[0] - a[0], 0))


def handles(b: art.Builder):
    """Two pairs of poles: the front pair for the one who steers, the rear pair for the one who brakes."""
    half = LENGTH / 2
    for end in (-1, 1):
        for side in (-1, 1):
            w, d, y = hull_at(end * 0.86)
            root = (side * (w + 0.012), y + d * 0.86, end * half * 0.80)
            mid = (side * (w + 0.030), y + d + 0.055, end * half * 1.10)
            grip = (side * (w + 0.075), 0.800, end * (half + 0.72))
            b.pipe([root, mid, grip], 0.0135, HOOP, sides=8, bend=0.16, steps=3)
            u = tuple((g - m) / math.dist(grip, mid) for g, m in zip(grip, mid))
            b.tube(tuple(g - 0.17 * q for g, q in zip(grip, u)), tuple(g + 0.012 * q for g, q in zip(grip, u)), 0.0185, BEECH, sides=9)
            for t in (0.74, 0.88):
                ww, dd, yy = hull_at(end * t)
                b.box((side * (ww + 0.010), yy + dd * 0.82, end * half * t), (0.030, 0.042, 0.050), HOOP, bevel=0.005)


def floor(b: art.Builder):
    for k in range(5):
        x = -0.150 + 0.075 * k
        b.box((x, 0.036, 0.0), (0.060, 0.014, 1.34), BEECH, bevel=0.003)
    for z in (-0.52, 0.52):
        b.box((0, 0.026, z), (0.38, 0.012, 0.045), BEECH)


def straps(b: art.Builder, zs, over: float):
    """Webbing over the load, from rim to rim, with its buckle."""
    for z in zs:
        w, d, y = hull_at(z / (LENGTH / 2))
        top = y + d
        pts = [(-w - 0.012, top - 0.06, z), (-w - 0.004, top + 0.012, z), (-w * 0.62, top + over * 0.80, z), (0.0, top + over, z), (w * 0.62, top + over * 0.80, z), (w + 0.004, top + 0.012, z), (w + 0.012, top - 0.06, z)]
        for a, c in zip(pts, pts[1:]):
            b.beam(a, c, 0.0035, 0.038, "TrimSlope:burlap", up=(-(c[1] - a[1]), c[0] - a[0], 0))
        b.box((w * 0.40, top + over * 0.90 + 0.006, z), (0.042, 0.010, 0.052), HOOP, yaw=0, bevel=0.002)


def sled(packed: bool = False) -> art.Builder:
    b = art.Builder(finish=True)
    trough(b)
    handles(b)
    floor(b)
    if packed:
        # Two folded blankets, a third rolled for a pillow, splints and a rope: ready to go.
        for k, (y, wide, long) in enumerate(((0.060, 0.40, 1.42), (0.105, 0.38, 1.36))):
            b.box((0.004 * k, y + 0.018, -0.02 * k), (wide, 0.042, long), BLANKET, yaw=0.8 * k, bevel=0.016)
        props.blanket_roll(b, (-0.185, 0.235, 0.545), (0.185, 0.235, 0.545), 0.085)
        for k in range(3):
            b.box((-0.075 + 0.055 * k, 0.158, -0.20 + 0.03 * k), (0.045, 0.010, 0.86), BEECH, yaw=2.0 - 2.0 * k, bevel=0.002)
        for k in range(4):
            b.torus((0.075, 0.170 + 0.014 * k, -0.44), (0.06 * (-1) ** k, 1, 0.05), 0.088 - 0.004 * k, 0.0085, slope.ROPE, segments=14, sides=5)
        straps(b, (-0.60, 0.02, 0.66), 0.045)
    else:
        for z in (-0.62, -0.05):  # the straps lie open across the floor, over the rim on both sides
            w, d, y = hull_at(z / (LENGTH / 2))
            top = y + d
            pts = [(-w - 0.014, top - 0.075, z), (-w - 0.012, top + 0.004, z), (-w + 0.012, top + 0.013, z), (-w + 0.018, top - 0.05, z + 0.004), (-w * 0.84, y + 0.055, z + 0.010), (-w * 0.55, 0.051, z + 0.012), (0.0, 0.049, z + 0.004), (w * 0.55, 0.051, z - 0.006), (w * 0.84, y + 0.055, z - 0.006), (w - 0.018, top - 0.05, z), (w - 0.012, top + 0.013, z), (w + 0.012, top + 0.004, z), (w + 0.014, top - 0.055, z)]
            props.bent_bar(b, pts, (0, 0, 1), 0.0040, 0.036, "TrimSlope:plank1")
            b.box((w * 0.20, 0.054, z), (0.040, 0.008, 0.050), HOOP, bevel=0.002)
        props.blanket_roll(b, (-0.17, 0.125, 0.62), (0.17, 0.125, 0.62), 0.078)
    return b


if __name__ == "__main__":
    art.run(__file__, {"RescueSled": sled(), "RescueSledPacked": sled(True)})
