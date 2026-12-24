"""KESTREL village church (scenery, #2147): plain and under snow.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_church.py

The landmark every valley picture needs: a slender rendered tower whose four gables carry a pointed shingle spire, as at Sistrans
and Hirschegg, and behind it a steep-roofed nave between buttresses with a three-sided choir. It copies no church in particular.
Seen from the pistes, so it stays under 40,000 triangles with its snow.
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
TOP, PEAK, RING, TIP = 16.4, 18.8, 19.8, 28.4  # corners of the tower, its gables' peaks, where the spire turns slender, its point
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
    b.settle(0.034, seed=2.0, still=[((-6.0, EAVE - 0.3, -12.0), (6.0, 12.0, NZ1 - 0.1)), ((-3.0, TOP - 0.2, TZ0 - 0.5), (3.0, 40.0, TZ1 + 0.5))])  # the roofs and the spire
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
            loop[b.bm.loops.layers.uv.active].uv = (x / 2, kit.lime_v(y - foot))


def nave(b, rng, snow):
    village_foot(b, -W, NZ0, W, NZ1, 0.62, 31)
    for name, wall in walls(-W, NZ0, W, NZ1, b).items():
        with wall as w:
            windows = [(c - 0.58, 2.30, c + 0.58, 5.35, "arch") for c in (2.10, 6.30, 10.50)] if name in ("left", "right") else []
            village.plaster_wall(b, w, 0.60, EAVE, windows, reveal=0.30, splay=0.09, foot=0.60, cell=0.95, soft=0.0, ledges=[(x0 - 0.17, x1 + 0.17, 2.13) for x0, _, x1, _, _ in windows])
            for x0, y0, x1, y1, _ in windows:
                village.surround(b, x0, y0, x1, y1)
                village.arched_window(b, x0 + 0.09, y0, x1 - 0.09, y1 - 0.09, reveal=0.30)
                if snow:
                    kit.snow_cap(b, x0 - 0.16, x1 + 0.16, -0.22, 0.09, y0 + 0.004, 0.10, x0, n=3, step=0.26)
            if name in ("left", "right"):
                for x in (0.42 if name == "left" else 0.86, 4.20, 8.40, 11.74 if name == "left" else 12.18):  # clear of the front corners
                    buttress(b, x, snow)
                b.box((w.length / 2, EAVE - 0.13, 0.05), (w.length, 0.22, 0.14), GREY, bevel=0.03)  # the cornice
            else:
                gable(b, w.length, EAVE, ROOF.ridge - 0.02, 0.60)
    kit.roof_frame(b, ROOF, W, NZ0, NZ1, rng, purlins=(), rafter=1.6, bevel=0.0)
    kit.shingles(b, ROOF, rng, covered=False, piece=2.6)


def village_foot(b, x0, z0, x1, z1, top, seed, door=None):
    with b.push(((x0 + x1) / 2, 0, (z0 + z1) / 2)):
        village.plain_foot(b, x1 - x0, z1 - z0, top, seed=seed, door=door)


def buttress(b, x, snow):
    """A pier against the thrust of the vault: a high step and a low one, each with a sloped stone on it."""
    own = random.Random(round(x * 100) + round(b.world((0, 0, 0))[0]))  # no two of them alike
    step, head = 2.35 + own.uniform(-0.09, 0.09), 4.75 + own.uniform(-0.07, 0.07)
    for width, deep, low, high in ((0.66 + own.uniform(-0.03, 0.03), 0.82 + own.uniform(-0.04, 0.05), -kit.FOUNDATION, step), (0.60 + own.uniform(-0.03, 0.03), 0.52, step, head)):
        for left, right in (((x - width / 2, deep), (x + width / 2, deep)), ((x + width / 2, deep), (x + width / 2, 0.0)), ((x - width / 2, 0.0), (x - width / 2, deep))):
            village.lime_face(b, left, right, low, high, 0.0, "LimeRender", along=x * 0.3 + left[1] * 0.5)
        rise, x0, x1 = 0.42, x - width / 2 - 0.05, x + width / 2 + 0.05
        b.plate([(x0, high - 0.02, 0.0), (x0, high - 0.02, deep + 0.06), (x0, high + 0.05, deep + 0.06), (x0, high + rise, 0.0)], (1, 0, 0), x1 - x0, "Granite")  # one sloping slab
        if snow:
            village.snow_slope(b, [((x0 + 0.01, high + 0.05, deep + 0.07), (x1 - 0.01, high + 0.05, deep + 0.07)), ((x0 + 0.01, high + rise, 0.0), (x1 - 0.01, high + rise, 0.0))], 0.17 + own.uniform(-0.05, 0.03), x + deep, hold=own.choice((0.45, 0.7, 1.0)))


def choir(b, rng, snow):
    for k, (a, c) in enumerate(zip(CHOIR, CHOIR[1:])):
        dx, dz = c[0] - a[0], c[1] - a[1]
        length = math.hypot(dx, dz)
        with kit.Wall(b, (a[0], 0, a[1]), math.degrees(math.atan2(-dz, dx)), length) as w:
            village.rubble_wall(b, w, 0.0, 0.62, (), below=kit.FOUNDATION, rough=0.016, seed=50 + k, cell=0.55)
            m = length / 2
            holes = [(m - 0.50, 2.45, m + 0.50, 5.25, "arch")] if k in (1, 3) else []
            village.plaster_wall(b, w, 0.60, CHOIR_EAVE, holes, reveal=0.30, splay=0.08, foot=0.60, cell=0.95, soft=0.0)
            b.box((m, CHOIR_EAVE - 0.12, 0.05), (length + 0.05, 0.20, 0.14), GREY, bevel=0.03)
            for x0, y0, x1, y1, _ in holes:
                village.surround(b, x0, y0, x1, y1)
                village.arched_window(b, x0 + 0.08, y0, x1 - 0.08, y1 - 0.08, reveal=0.30)
                if snow:
                    kit.snow_cap(b, x0 - 0.16, x1 + 0.16, -0.22, 0.09, y0 + 0.004, 0.10, x0, n=3, step=0.26)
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
    m = T  # the middle of each wall
    portal = (m - 0.95, 0.42, m + 0.95, 3.75, "arch")
    village_foot(b, -T, TZ0, T, TZ1, 0.62, 41, door=(portal[0] - 0.30, portal[2] + 0.30, 0.14))
    for name, wall in walls(-T, TZ0, T, TZ1, b).items():
        with wall as w:
            slits = [(m - 0.20, 6.9, m + 0.20, 8.2, "arch")] if name in ("front", "left", "right") else []
            bells = [(m - 1.02, 13.35, m - 0.16, 15.75, "arch"), (m + 0.16, 13.35, m + 1.02, 15.75, "arch")]
            holes = [*slits, *bells, *([(portal[0] - 0.29, portal[1], portal[2] + 0.29, portal[3] + 0.29, "arch", 0.0)] if name == "front" else [])]
            village.plaster_wall(b, w, 0.42 if name == "front" else 0.60, TOP, holes, reveal=0.34, splay=0.05, foot=0.60, cell=0.95, soft=0.0, flat=((0.0, 0.0, 0.44, TOP), (w.length - 0.44, 0.0, w.length, TOP)),
                                 ledges=[(0.0, w.length, 5.46), (0.0, w.length, 10.26), (m - 1.19, m + 1.19, 13.18), *((m - 0.37, m + 0.37, 6.73) for _ in slits)])
            gable(b, w.length, TOP, PEAK - 0.03, 0.60)
            for y in (5.55, 10.35, TOP - 0.05):  # string courses
                b.box((m, y, 0.045), (w.length + 0.18, 0.17, 0.17), GREY, bevel=0.025)
                if snow:
                    kit.snow_cap(b, -0.07, w.length + 0.07, 0.0, 0.13, y + 0.085, 0.075, y + len(name), n=3, step=0.46)
            for x0, y0, x1, y1, _ in slits:
                village.surround(b, x0, y0, x1, y1, width=0.12)
                village.arched_window(b, x0 + 0.05, y0, x1 - 0.05, y1 - 0.05, reveal=0.34, bars=1, upright=False)
            for x0, y0, x1, y1, _ in bells:
                village.louvres(b, x0 + 0.05, y0, x1 - 0.05, y1 - 0.05, reveal=0.34)
                village.surround(b, x0, y0, x1, y1, width=0.13, sill=False)
            b.lathe((m, 13.35, -0.12), (0, 1, 0), [(0.15, 0.0), (0.15, 0.12), (0.10, 0.18), (0.10, 1.75), (0.16, 1.90), (0.16, 2.02)], GREY, segments=8)  # the column between the twin arches
            b.box((m, 13.28, 0.02), (2.40, 0.14, 0.20), GREY, bevel=0.02)
            if snow:
                kit.snow_cap(b, m - 1.16, m + 1.16, 0.0, 0.11, 13.35, 0.09, 3.0 + len(name), n=3, step=0.34)
            if name != "back":
                village.dial(b, m, 11.85, 0.98)
            x0, y0, y1 = m, TOP + 0.55, TOP + 1.50  # a small light in the gable, blind
            village.surround(b, x0 - 0.20, y0, x0 + 0.20, y1, width=0.10, sill=False)
            for q in (-0.10, 0.10):  # closed with two boards
                high = y1 - 0.075
                b.poly([(x0 + q - 0.096, y0, 0.010), (x0 + q + 0.096, y0, 0.010), (x0 + q + 0.096, high if q < 0 else high - 0.11, 0.010), (x0 + q - 0.096, high - 0.11 if q < 0 else high, 0.010)], "TrimTimber:brown0")
            if name == "front":
                entrance(b, portal, rng, snow)
            if name == "right":  # the lightning conductor, down from the spire
                b.pipe([*((w.length - 0.80, y, z) for y, z in ((TOP - 0.1, 0.165), (10.62, 0.065), (10.46, 0.160), (10.22, 0.160), (10.06, 0.065), (5.82, 0.065), (5.66, 0.160), (5.42, 0.160), (5.26, 0.065), (0.75, 0.065), (0.58, 0.130), (-0.5, 0.130)))], 0.010, "TrimJoinery:iron", sides=5, bend=0.05, steps=2)
                for y in (2.4, 4.4, 7.2, 9.4, 12.2, 14.6):
                    b.box((w.length - 0.80, y, 0.036), (0.034, 0.030, 0.080), "TrimJoinery:iron")
    village.corner_bands(b, [(T, TZ1, -1, -1), (-T, TZ1, 1, -1), (T, TZ0, -1, 1), (-T, TZ0, 1, 1)], ((0.64, 5.47), (5.63, 10.27), (10.43, TOP - 0.13)), 0.60)
    village.corner_bands(b, [(W, NZ1, -1, -1), (-W, NZ1, 1, -1)], ((0.64, EAVE + 0.30),), 0.60, wide=0.34)
    spire(b, rng, snow)


def entrance(b, portal, rng, snow):
    x0, y0, x1, y1, _ = portal
    r, m, spring = (x1 - x0) / 2, (x0 + x1) / 2, y1 - (x1 - x0) / 2
    village.stone_arch(b, x0, y0, x1, y1, proud=0.022, back=-0.34)
    # A carved field in the arch: rays from a half sun, over the nailed door.
    d = -0.30
    b.poly([(x0, spring - 0.02, d), (x1, spring - 0.02, d), (x1, y1, d), (x0, y1, d)], "TrimTimber:dark1")
    for k in range(9):
        a = math.pi * (k + 0.5) / 9
        b.beam((m + 0.24 * math.cos(a), spring + 0.02 + 0.24 * math.sin(a), d + 0.020), (m + (r - 0.05) * math.cos(a), spring + 0.02 + (r - 0.05) * math.sin(a), d + 0.020), 0.060, 0.034, "TrimTimber:brown0", up=(0, 0, 1), bevel=0.006)
    village.arc_board(b, m, spring + 0.02, 0.16, 0.25, d + 0.050, d, "TrimTimber:brown0", n=10)
    b.box((m, spring - 0.05, d + 0.05), (x1 - x0, 0.12, 0.13), "TrimTimber:hewn", bevel=0.012)
    village.nailed_door(b, x0 + 0.02, y0, x1 - x0 - 0.04, spring - 0.11 - y0, rng, reveal=0.24)
    for side, at in ((1, x0 + 0.035), (-1, x1 - 0.035)):
        for y in (y0 + 0.135, spring - 0.225):
            village.strap(b, at, y, -0.208, 0.62, side)
    village.tread(b, x0 - 0.30, x1 + 0.30, -0.30, 0.16, y0 + 0.030, 0.30, 1.0, worn=0.022)  # one slab across the opening, through the foot of the wall
    for top, near, far, cuts in ((y0 - 0.010, 0.02, 0.60, (-1.40, 0.30, 1.40)), (y0 - 0.175, 0.02, 1.12, (-1.72, -0.62, 0.66, 1.72))):
        for k, (a, c) in enumerate(zip(cuts, cuts[1:])):
            village.tread(b, m + a + 0.004, m + c - 0.004, near, far, top + rng.uniform(-0.004, 0.004), 0.18 if far < 0.7 else 0.40, 3.0 * top + k, worn=0.018 if a < 0 < c else 0.008)
        b.box((m, (top - 0.14 - kit.FOUNDATION) / 2, (near + far) / 2 - 0.05), (cuts[-1] - cuts[0] - 0.05, top - 0.14 + kit.FOUNDATION, far - near - 0.10), "RubbleStone")
        if snow:
            kit.snow_film(b, m + cuts[0] + 0.03, m + cuts[-1] - 0.03, near + (0.10 if far < 0.7 else 0.60), far - 0.02, top - 0.002, 31.0 + top, cover=0.50, lanes=((m, 0.60),), step=0.100, thick=0.030)
    b.approach("steps", (m - 1.3, y0 + 0.15, 0.40), (m + 1.3, y0 + 1.55, 2.1))
    if snow:  # the sexton has shovelled the way to the door
        village.trodden(b, m - 0.95, m + 0.95, 1.08, 3.7, 5.1, [((m - 0.1, 1.1), (m + 0.1, 3.7)), ((m + 0.2, 1.1), (m - 0.2, 3.6))], step=0.100)
        village.windrow(b, m - 4.0, m - 1.35, 0.85, 2.15, 0.30, 6.0)
        village.windrow(b, m + 1.35, m + 4.1, 0.85, 2.15, 0.27, 7.0)


def spire(b, rng, snow):
    """Eight faces that begin on the gables' slopes, draw in to an octagon and run up to a point; ball and cross on it."""
    out = 1.045
    z = (TZ0 + TZ1) / 2
    with b.push((0, 0, z)):
        corner = lambda k: (T * out * math.copysign(1, math.cos(math.radians(45 + 90 * k))), TOP + 0.02, T * out * math.copysign(1, math.sin(math.radians(45 + 90 * k))))  # noqa: E731
        peak = lambda k: (round(math.cos(math.radians(90 * k))) * T * out * 1.03, PEAK + 0.03, round(math.sin(math.radians(90 * k))) * T * out * 1.03)  # noqa: E731
        r = 1.88  # nearly as broad as the tower: the spire grows out from between the gables
        ring = lambda deg: (r * math.cos(math.radians(deg)), RING, r * math.sin(math.radians(deg)))  # noqa: E731
        tip = (0.0, TIP, 0.0)
        for k in range(4):
            # Angles run from +X to +Z, clockwise seen from above; from outside the left edge has the larger angle.
            p, c, q = peak(k), corner(k), peak(k + 1)
            rp, rc, rq = ring(90 * k), ring(90 * k + 45), ring(90 * k + 90)
            for left, right, up_left, up_right in ((c, p, rc, rp), (q, c, rq, rc)):
                village.shingled_face(b, left, right, up_left, up_right, rng, course=0.24, damp=False, wide=1.8)
                village.shingled_face(b, up_left, up_right, tip, tip, rng, course=0.24, damp=False, wide=1.8)
            for a, d in ((p, rp), (rp, tip), (rc, tip), (c, rc)):
                village.hip_boards(b, (a[0], a[1] + 0.03, a[2]), (d[0], d[1] + 0.02, d[2]), width=0.08)
            # Boards along the gable's slopes, where the shingles end.
            for a, d in ((p, c), (q, c)):
                b.beam((a[0], a[1] - 0.05, a[2]), (d[0], d[1] - 0.05, d[2]), 0.17, 0.14, "TrimTimber:grey1")
                if snow:  # a line of snow on the edge of every gable
                    ledge(b, d, a, k + a[0])
        b.lathe((0, TIP - 0.35, 0), (0, 1, 0), [(0.13, 0.0), (0.05, 0.42), (0.05, 0.52), (0.17, 0.60), (0.22, 0.74), (0.17, 0.88), (0.05, 0.96), (0.035, 1.05), (0.0, 1.05)], "TrimJoinery:brass", segments=12)
        y = TIP + 0.70
        b.beam((0, y, 0), (0, y + 1.35, 0), 0.055, 0.055, "TrimJoinery:brass", up=(0, 0, 1), bevel=0.008)
        b.beam((-0.40, y + 0.90, 0), (0.40, y + 0.90, 0), 0.055, 0.055, "TrimJoinery:brass", bevel=0.008)


def ledge(b, low, high, seed):
    """Snow on the sloping edge of a gable, from its foot up: thin, broken, thicker towards the foot."""
    a, c = art.Vector(low), art.Vector(high)
    run = c - a
    across = art.Vector((-run.z, 0.0, run.x)).normalized()

    def point(u, v):
        t = kit.smooth01((kit.wild(u * 4.2, 1.0, seed) + 0.42 - 0.25 * u) / 0.3) * kit.smooth01(u / 0.05) * kit.smooth01((1 - u) / 0.05)
        side, up = ((-0.075, -0.01), (-0.085, 0.045), (0.0, 0.085), (0.085, 0.045), (0.075, -0.01))[round(v * 4)]
        p = a + run * u + across * side
        return (p.x, p.y + 0.030 + (up - 0.012) * t * (1 + 0.4 * kit.wild(u * 13, v, seed + 1)) - 0.05 * (1 - t), p.z)

    b.sheet(point, 9, 4, kit.SNOW, facing=(0, 1, 0))


def under_snow(b):
    """A steep roof keeps a thin cover; the rest has slid down beside the walls."""
    kit.snow_roof(b, ROOF, 0.24, seed=7.9, nz=17, ns=22, held=0.72, relief=1.8)
    kit.icicles(b, ROOF, random.Random(6), count=10, longest=0.40)

    def bank(side, x):
        if side == "front":
            return 0.05 + 0.36 * kit.smooth01((1.3 - x) / 1.0) + 0.36 * kit.smooth01((x - 2 * W + 1.3) / 1.0)
        return {"right": 0.95, "back": 0.70, "left": 0.95}[side]

    kit.snow_bank(b, (-W - 0.05, NZ0 - 0.05, W + 0.05, NZ1 + 0.05), (-6.6, -11.9, 6.6, 7.4), bank, 5.5, step=0.74, rows=8, hollow=0.05)
    kit.snow_bank(b, (-2.2, -10.35, 2.2, NZ0 - 1.0), (-5.2, -12.3, 5.2, NZ0 + 0.2), lambda side, x: 0.75, 8.1, step=0.90, rows=7, hollow=0.05)
    kit.snow_bank(b, (-T - 0.05, TZ0, T + 0.05, TZ1 + 0.05), (-4.2, 3.2, 4.2, 11.6), lambda side, x: 0.03 if side == "front" else 0.40, 2.9, step=0.66, rows=7, hollow=0.05)
    for side in (-1, 1):  # between tower and nave
        kit.snow_drift(b, side * T, NZ1, side, 1, 2.6, 0.56, 3.0 + side)


if __name__ == "__main__":
    art.run(__file__, {"Church": church(False), "ChurchSnow": church(True)})
