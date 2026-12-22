"""KESTREL village church (scenery, #2147): plain and under snow.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_church.py

The landmark every valley picture needs: a slender rendered tower whose four gables carry a pointed shingle spire, as at Sistrans
and Hirschegg, and behind it a steep-roofed nave between buttresses with a three-sided choir. It copies no church in particular.
Seen from the pistes, so it stays under 20,000 triangles.
"""

import math
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_alpine_kit as kit  # noqa: E402
import kestrel_art as art  # noqa: E402
import kestrel_village_kit as village  # noqa: E402

GREY = "LimeRenderGrey"
T, TZ0, TZ1 = 2.30, 5.30, 9.90  # the tower: half its width, back and front
TOP, PEAK, RING, TIP = 16.4, 18.8, 20.0, 27.8  # corners of the tower, its gables' peaks, where the spire turns slender, its point
W, NZ0, NZ1, EAVE = 4.40, -7.30, 5.30, 6.30  # the nave: half its width, back and front, its walls
ROOF = kit.Roof(ridge=11.15, pitch=47.0, half_width=4.92, z0=NZ0 - 0.28, z1=NZ1 + 0.10)
CHOIR = [(3.25, NZ0), (3.25, -9.0), (1.45, -10.9), (-1.45, -10.9), (-3.25, -9.0), (-3.25, NZ0)]  # its corners (x, z), from the right round the back
CHOIR_EAVE, CHOIR_TOP = 6.05, 10.55
kit.FOUNDATION = kit.foundation(5.0, 10.9)


def church(snow: bool) -> art.Builder:
    b = art.Builder(finish=True)
    rng = random.Random(1773)
    nave(b, rng, snow)
    choir(b, rng, snow)
    tower(b, rng, snow)
    if snow:
        under_snow(b)
    return b


def walls(x0, z0, x1, z1, b):
    return {"front": kit.Wall(b, (x0, 0, z1), 0, x1 - x0), "right": kit.Wall(b, (x1, 0, z1), 90, z1 - z0),
            "back": kit.Wall(b, (x1, 0, z0), 180, x1 - x0), "left": kit.Wall(b, (x0, 0, z0), 270, z1 - z0)}


def gable(b, length, y0, peak, foot, material="LimeRender", steps=1.2):
    """The rendered triangle over a wall of `length`, in level strips so that the map stays at its scale."""
    n = max(1, round((peak - y0) / steps))
    at = lambda y: (length / 2 * (y - y0) / (peak - y0), y)  # noqa: E731
    for k in range(n):
        (xa, ya), (xc, yc) = at(y0 + (peak - y0) * k / n), at(y0 + (peak - y0) * (k + 1) / n)
        points = [(xa, ya, 0), (length - xa, ya, 0), (length - xc, yc, 0), (xc, yc, 0)]
        face = b.poly(points if k < n - 1 else points[:3], material)
        for loop, (x, y, _) in zip(face.loops, points):
            loop[b.bm.loops.layers.uv.active].uv = (x / 2, 0.25 + 0.6 * abs(((y - foot) / 2.7) % 2 - 1))


def nave(b, rng, snow):
    village_foot(b, -W, NZ0, W, NZ1, 0.62, 31)
    for name, wall in walls(-W, NZ0, W, NZ1, b).items():
        with wall as w:
            windows = [(c - 0.58, 2.30, c + 0.58, 5.35, "arch") for c in (2.10, 6.30, 10.50)] if name in ("left", "right") else []
            kit.rendered_wall(b, w, 0.60, EAVE, windows, reveal=0.30, foot=0.60, tall=True)
            for x0, y0, x1, y1, _ in windows:
                village.surround(b, x0, y0, x1, y1)
                village.arched_window(b, x0, y0, x1, y1, reveal=0.30, crop=(0.0, 0.0, 1.0, 1.0))
                if snow:
                    kit.snow_cap(b, x0 - 0.16, x1 + 0.16, -0.22, 0.09, y0 + 0.004, 0.10, x0, n=3)
            if name in ("left", "right"):
                for x in (0.42, 4.20, 8.40, 12.18):
                    buttress(b, x, snow)
                b.box((w.length / 2, EAVE - 0.13, 0.05), (w.length, 0.22, 0.14), GREY, bevel=0.03)  # the cornice
            else:
                gable(b, w.length, EAVE, ROOF.ridge - 0.02, 0.60)
    kit.roof_frame(b, ROOF, W, NZ0, NZ1, rng, purlins=(), rafter=1.6, bevel=0.0)
    kit.shingles(b, ROOF, rng, covered=False, piece=2.6)


def village_foot(b, x0, z0, x1, z1, top, seed):
    with b.push(((x0 + x1) / 2, 0, (z0 + z1) / 2)):
        village.plain_foot(b, x1 - x0, z1 - z0, top, seed=seed)


def buttress(b, x, snow):
    """A pier against the thrust of the vault: a high step and a low one, each with a sloped stone on it."""
    for width, deep, low, high in ((0.66, 0.82, -kit.FOUNDATION, 2.35), (0.62, 0.52, 2.35, 4.75)):
        b.box((x, (low + high) / 2, deep / 2), (width, high - low, deep), GREY if low < 0 else "LimeRender", bevel=0.0)
        rise, x0, x1 = 0.42, x - width / 2 - 0.05, x + width / 2 + 0.05
        b.plate([(x0, high - 0.02, 0.0), (x0, high - 0.02, deep + 0.06), (x0, high + 0.05, deep + 0.06), (x0, high + rise, 0.0)], (1, 0, 0), x1 - x0, "RubbleStone")
        if snow:
            b.poly([(x0 + 0.02, high + 0.10, deep + 0.03), (x1 - 0.02, high + 0.10, deep + 0.03), (x1 - 0.05, high + rise + 0.12, 0.0), (x0 + 0.05, high + rise + 0.12, 0.0)], kit.SNOW)
            b.poly([(x0 + 0.02, high + 0.02, deep + 0.05), (x1 - 0.02, high + 0.02, deep + 0.05), (x1 - 0.02, high + 0.10, deep + 0.03), (x0 + 0.02, high + 0.10, deep + 0.03)], kit.SNOW)
            for a, sign in ((x0 + 0.02, -1), (x1 - 0.02, 1)):
                side = [(a, high + 0.02, deep + 0.05), (a, high + 0.10, deep + 0.03), (a - sign * 0.03, high + rise + 0.12, 0.0), (a, high + rise - 0.02, 0.0)]
                b.poly(side if sign > 0 else side[::-1], kit.SNOW)


def choir(b, rng, snow):
    for k, (a, c) in enumerate(zip(CHOIR, CHOIR[1:])):
        dx, dz = c[0] - a[0], c[1] - a[1]
        length = math.hypot(dx, dz)
        with kit.Wall(b, (a[0], 0, a[1]), math.degrees(math.atan2(-dz, dx)), length) as w:
            village.rubble_wall(b, w, 0.0, 0.62, (), below=kit.FOUNDATION, rough=0.016, seed=50 + k, cell=0.55)
            m = length / 2
            holes = [(m - 0.50, 2.45, m + 0.50, 5.25, "arch")] if k in (1, 3) else []
            kit.rendered_wall(b, w, 0.60, CHOIR_EAVE, holes, reveal=0.30, foot=0.60, tall=True)
            b.box((m, CHOIR_EAVE - 0.12, 0.05), (length + 0.05, 0.20, 0.14), GREY, bevel=0.03)
            for x0, y0, x1, y1, _ in holes:
                village.surround(b, x0, y0, x1, y1)
                village.arched_window(b, x0, y0, x1, y1, reveal=0.30)
                if snow:
                    kit.snow_cap(b, x0 - 0.16, x1 + 0.16, -0.22, 0.09, y0 + 0.004, 0.10, x0, n=3)
    # Its roof: five faces up to one point on the nave's gable.
    out = 1.10
    foot = [(x * out if abs(x) > 2 else x * out * 1.02, CHOIR_EAVE - 0.05, z if abs(z - NZ0) < 0.01 else z - 0.34) for x, z in CHOIR]
    top = (0.0, CHOIR_TOP, NZ0 - 0.02)
    for a, c in zip(foot, foot[1:]):
        village.shingled_face(b, a, c, top, top, rng)
        b.poly([a, (a[0] * 0.80, a[1], a[2] * 0.93), (c[0] * 0.80, c[1], c[2] * 0.93), c], kit.DARK[1])  # the eave from below
    if snow:
        for a, c in zip(foot, foot[1:]):
            village.snow_face(b, a, c, top, 0.62, 0.16)
    for p in [] if snow else foot[1:-1]:
        village.hip_boards(b, (p[0], p[1] + 0.05, p[2]), (top[0], top[1] + 0.03, top[2] - 0.03))
    b.lathe((0, CHOIR_TOP + 0.02, NZ0 - 0.10), (0, 1, 0), [(0.10, -0.12), (0.06, 0.12), (0.13, 0.24), (0.06, 0.36), (0.0, 0.52)], "TrimJoinery:iron", segments=8)


def tower(b, rng, snow):
    village_foot(b, -T, TZ0, T, TZ1, 0.62, 41)
    m = T  # the middle of each wall
    portal = (m - 0.95, 0.42, m + 0.95, 3.75, "arch")
    for name, wall in walls(-T, TZ0, T, TZ1, b).items():
        with wall as w:
            slits = [(m - 0.20, 6.9, m + 0.20, 8.2, "arch")] if name in ("front", "left", "right") else []
            bells = [(m - 1.02, 13.35, m - 0.16, 15.75, "arch"), (m + 0.16, 13.35, m + 1.02, 15.75, "arch")]
            holes = [*slits, *bells, *([portal] if name == "front" else [])]
            kit.rendered_wall(b, w, 0.42 if name == "front" else 0.60, TOP, holes, reveal=0.34, foot=0.60, tall=True)
            gable(b, w.length, TOP, PEAK - 0.03, 0.60)
            for y in (5.55, 10.35, TOP - 0.05):  # string courses
                b.box((m, y, 0.045), (w.length + 0.18, 0.17, 0.17), GREY, bevel=0.025)
                if snow:
                    b.poly([(-0.07, y + 0.087, 0.125), (w.length + 0.07, y + 0.087, 0.125), (w.length + 0.02, y + 0.16, 0.0), (-0.02, y + 0.16, 0.0)], kit.SNOW)
            for x in (0.0, w.length):  # smooth corners, as if of dressed stone
                x0, wide = x - (0.03 if x == 0 else 0.42), 0.45
                with b.push((x0, 0, 0.028)):
                    kit.rendered_wall(b, kit.Wall(b, (x0, 0, 0), 0, wide), 0.62, TOP - 0.14, (), foot=0.60, material=GREY, tall=True)
                    for sx, flip in ((0.0, 1), (wide, -1)):
                        b.poly([(sx, 0.62, -0.05), (sx, 0.62, 0.0), (sx, TOP - 0.14, 0.0), (sx, TOP - 0.14, -0.05)][::flip], GREY)
            for x0, y0, x1, y1, _ in slits:
                village.surround(b, x0, y0, x1, y1, width=0.12)
                village.arched_window(b, x0, y0, x1, y1, reveal=0.34, bars=1, upright=False)
            for x0, y0, x1, y1, _ in bells:
                village.louvres(b, x0, y0, x1, y1, reveal=0.34)
                village.surround(b, x0, y0, x1, y1, width=0.13, sill=False)
            b.lathe((m, 13.35, -0.12), (0, 1, 0), [(0.15, 0.0), (0.15, 0.12), (0.10, 0.18), (0.10, 1.75), (0.16, 1.90), (0.16, 2.02)], GREY, segments=8)  # the column between the twin arches
            b.box((m, 13.28, 0.02), (2.40, 0.14, 0.20), GREY, bevel=0.02)
            if name != "back":
                village.dial(b, m, 11.85, 0.98)
            x0, y0, y1 = m, TOP + 0.55, TOP + 1.50  # a small light in the gable, blind
            village.surround(b, x0 - 0.20, y0, x0 + 0.20, y1, width=0.10, sill=False)
            b.poly([(x0 - 0.20, y0, 0.006), (x0 + 0.20, y0, 0.006), (x0 + 0.20, y1 - 0.20, 0.006), (x0 + 0.14, y1 - 0.06, 0.006), (x0, y1, 0.006), (x0 - 0.14, y1 - 0.06, 0.006), (x0 - 0.20, y1 - 0.20, 0.006)], "BlackRubber")
            if name == "front":
                entrance(b, portal, rng, snow)
    spire(b, rng, snow)


def entrance(b, portal, rng, snow):
    x0, y0, x1, y1, _ = portal
    r, m, spring = (x1 - x0) / 2, (x0 + x1) / 2, y1 - (x1 - x0) / 2
    # Two leaves of upright boards up to the spring, a carved field in the arch over them.
    d = -0.34
    b.poly([(x0, spring, d + 0.02), (x1, spring, d + 0.02), (x1, y1, d + 0.02), (x0, y1, d + 0.02)], "TrimTimber:dark1")
    for k in range(7):  # rays of the tympanum
        a = math.pi * (k + 0.5) / 7
        b.beam((m + 0.26 * math.cos(a), spring + 0.06 + 0.26 * math.sin(a), d + 0.045), (m + (r - 0.05) * math.cos(a), spring + 0.06 + (r - 0.09) * math.sin(a), d + 0.045), 0.055, 0.045, "TrimTimber:brown0", up=(0, 0, 1))
    village.gate(b, x0, y0, x1 - x0, spring - y0 + 0.02, rng, reveal=0.30, tones=("TrimTimber:brown0", "TrimTimber:dark1"))
    # Dressed stone round it: jambs and voussoirs.
    for side in (-1, 1):
        for k in range(5):
            h = (spring - y0) / 5
            kit.dressed(b, (m + side * (r + 0.16), y0 + h * (k + 0.5), 0.02), (0.32 + 0.10 * (k % 2), h - 0.012, 0.20), 3 * k + side, bevel=0.018)
    for k in range(9):
        a = math.pi * (k + 0.5) / 9
        out = (math.cos(a), math.sin(a), 0.0)
        with b.push_axes((m + (r + 0.18) * out[0], spring + (r + 0.18) * out[1], 0.02), (out[1], -out[0], 0.0), out):
            kit.dressed(b, (0, 0, 0), (math.pi * (r + 0.18) / 9 - 0.014, 0.36 + 0.10 * (k == 4), 0.20 + 0.05 * (k == 4)), k + 20, bevel=0.018)
    village.steps(b, m, 2.9, y0 - 0.01, 0.10, 2, rng, going=0.42)


def spire(b, rng, snow):
    """Eight faces that begin on the gables' slopes, draw in to an octagon and run up to a point; ball and cross on it."""
    out = 1.045
    z = (TZ0 + TZ1) / 2
    with b.push((0, 0, z)):
        corner = lambda k: (T * out * math.copysign(1, math.cos(math.radians(45 + 90 * k))), TOP + 0.02, T * out * math.copysign(1, math.sin(math.radians(45 + 90 * k))))  # noqa: E731
        peak = lambda k: (round(math.cos(math.radians(90 * k))) * T * out * 1.03, PEAK + 0.03, round(math.sin(math.radians(90 * k))) * T * out * 1.03)  # noqa: E731
        r = 1.42
        ring = lambda deg: (r * math.cos(math.radians(deg)), RING, r * math.sin(math.radians(deg)))  # noqa: E731
        tip = (0.0, TIP, 0.0)
        for k in range(4):
            # Angles run from +X to +Z, clockwise seen from above; from outside the left edge has the larger angle.
            p, c, q = peak(k), corner(k), peak(k + 1)
            rp, rc, rq = ring(90 * k), ring(90 * k + 45), ring(90 * k + 90)
            for left, right, up_left, up_right in ((c, p, rc, rp), (q, c, rq, rc)):
                village.shingled_face(b, left, right, up_left, up_right, rng, course=0.29, damp=False)
                village.shingled_face(b, up_left, up_right, tip, tip, rng, course=0.31, damp=False)
            for a, d in ((p, rp), (rp, tip), (rc, tip), (c, rc)):
                village.hip_boards(b, (a[0], a[1] + 0.03, a[2]), (d[0], d[1] + 0.02, d[2]), width=0.08)
            # Boards along the gable's slopes, where the shingles end.
            for a, d in ((p, c), (q, c)):
                b.beam((a[0], a[1] - 0.05, a[2]), (d[0], d[1] - 0.05, d[2]), 0.07, 0.14, "TrimTimber:grey1")
        b.lathe((0, TIP - 0.35, 0), (0, 1, 0), [(0.13, 0.0), (0.05, 0.42), (0.05, 0.52), (0.17, 0.60), (0.22, 0.74), (0.17, 0.88), (0.05, 0.96), (0.035, 1.05), (0.0, 1.05)], "TrimJoinery:brass", segments=12)
        y = TIP + 0.70
        b.beam((0, y, 0), (0, y + 1.35, 0), 0.055, 0.055, "TrimJoinery:brass", up=(0, 0, 1), bevel=0.008)
        b.beam((-0.40, y + 0.90, 0), (0.40, y + 0.90, 0), 0.055, 0.055, "TrimJoinery:brass", bevel=0.008)


def under_snow(b):
    """A steep roof keeps little: a band above the eave and drifts in the valleys; the rest has slid down beside the walls."""
    kit.snow_roof(b, ROOF, 0.20, seed=4.4, nz=20, ns=26, bare=2.2)
    kit.icicles(b, ROOF, random.Random(6), count=10, longest=0.40)

    def bank(side, x):
        if side == "front":
            return 0.05 + 0.65 * kit.smooth01((0.9 - x) / 0.8) + 0.65 * kit.smooth01((x - 2 * W + 0.9) / 0.8)
        return {"right": 0.95, "back": 0.70, "left": 0.95}[side]

    kit.snow_bank(b, (-W - 0.05, NZ0 - 0.05, W + 0.05, NZ1 + 0.05), (-6.6, -11.9, 6.6, 7.4), bank, 5.5, step=1.3, rows=6)
    kit.snow_bank(b, (-2.2, -10.35, 2.2, NZ0 - 1.0), (-5.2, -12.3, 5.2, NZ0 + 0.2), lambda side, x: 0.75, 8.1, step=1.4, rows=6)
    kit.snow_bank(b, (-T - 0.05, TZ0, T + 0.05, TZ1 + 0.05), (-4.2, 3.2, 4.2, 11.6), lambda side, x: (0.04 if 0.8 < x < 3.8 else 0.35) if side == "front" else 0.55, 2.9, step=1.1, rows=6)


if __name__ == "__main__":
    art.run(__file__, {"Church": church(False), "ChurchSnow": church(True)})
