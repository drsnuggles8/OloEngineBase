"""KESTREL tracked groomer of the early 1960s and the slatted drag it pulls.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_groomer.py

A design of our own: two tracks of belting with steel grousers, an engine under a louvred bonnet, a square cab with flat
panes, a flatbed with ash drop sides. No maker's shape, name or badge. It drives towards +Z; see README.md beside this file.
"""

import math
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_machine_kit as machine  # noqa: E402
import kestrel_slope_kit as slope  # noqa: E402

BODY, ROOF, FRAME, TRACK, STEEL, ASH, SEAT = (f"TrimMachine:{n}" for n in ("body", "roof", "frame", "track", "grouser", "ash", "seat"))
DECK = 0.90  # the fenders' upper face
TRACK_X, TRACK_WIDE = 0.80, 0.60
WHEEL = 0.225  # every wheel on the track's inside
# The track's corners as (z, y) of the wheels it runs round, clockwise from the rear top as seen from the left.
RUN = ((-1.40, 0.505), (1.40, 0.545), (0.96, 0.262), (-0.98, 0.262))
ROLLERS = ((-0.47, 0.066), (0.47, 0.066))  # the small wheels that carry the belt's way back: (z, radius)
BELT = 0.014  # its thickness


def track_path(radius: float, turn: float = 11.0):
    """The belt's line round the wheels: (z, y, outward normal) at every bend point. Above it runs over two rollers and sags between them."""
    out = []
    n = len(RUN)
    for k in range(n):
        a, p, c = RUN[k - 1], RUN[k], RUN[(k + 1) % n]
        normal = lambda q, r: ((-(r[1] - q[1])) / math.dist(q, r), (r[0] - q[0]) / math.dist(q, r))  # noqa: E731
        n0, n1 = normal(a, p), normal(p, c)
        a0 = math.atan2(n0[1], n0[0])
        sweep = (math.atan2(n1[1], n1[0]) - a0 + math.pi) % math.tau - math.pi
        steps = max(1, round(abs(sweep) / math.radians(turn)))
        for i in range(steps + 1):
            g = a0 + sweep * i / steps
            out.append((p[0] + math.cos(g) * radius, p[1] + math.sin(g) * radius, (math.cos(g), math.sin(g))))
        if k == 0:  # the way back, from the rear wheel to the sprocket
            (za, ya, _), zc, yc = out[-1], RUN[1][0] + n1[0] * radius, RUN[1][1] + n1[1] * radius
            stops = [za, *[z for z, _ in ROLLERS], zc]
            level = lambda z: ya + (yc - ya) * (z - za) / (zc - za)  # noqa: E731
            for z0, z1 in zip(stops, stops[1:]):
                for i in range(1, 9 if z1 != zc else 8):
                    t = i / 8
                    drop, tilt = 0.030 * 4 * t * (1 - t), -0.030 * 4 * (1 - 2 * t) / (z1 - z0) + (yc - ya) / (zc - za)
                    m = math.hypot(1.0, tilt)
                    out.append((z0 + (z1 - z0) * t, level(z0 + (z1 - z0) * t) - drop, (-tilt / m, 1.0 / m)))
    return out


def on_path(path, s: float):
    """The point `s` metres along a closed track path, with its outward normal."""
    for (z0, y0, n0), (z1, y1, n1) in zip(path, path[1:] + path[:1]):
        d = math.hypot(z1 - z0, y1 - y0)
        if s <= d and d > 1e-9:
            t = s / d
            nz, ny = n0[0] + (n1[0] - n0[0]) * t, n0[1] + (n1[1] - n0[1]) * t
            m = math.hypot(nz, ny)
            return z0 + (z1 - z0) * t, y0 + (y1 - y0) * t, nz / m, ny / m
        s -= d
    return on_path(path, 0.0)


def running_gear(b: art.Builder, side: int):
    """One track: two belts, their steel bars with a guide between the tyres, four road wheels, the idler behind, the sprocket in front."""
    x = side * TRACK_X
    belt = track_path(WHEEL + 0.0015)
    _, v0, _, v1 = b._band_rect(TRACK)
    for off in (-0.175, 0.175):
        for up, sign in ((0.0, -1), (BELT, 1)):
            ring = [((z + n[0] * up, y + n[1] * up), n) for z, y, n in belt]
            walked = 0.0
            for ((za, ya), _), ((zb, yb), _) in zip(ring, ring[1:] + ring[:1]):
                d = math.hypot(zb - za, yb - ya)
                if d < 1e-6:
                    continue
                quad = [(x + off - 0.082, ya, za), (x + off + 0.082, ya, za), (x + off + 0.082, yb, zb), (x + off - 0.082, yb, zb)]
                uv = [(walked / 2.0, v0), (walked / 2.0, v0 + (v1 - v0) * 0.66), ((walked + d) / 2.0, v0 + (v1 - v0) * 0.66), ((walked + d) / 2.0, v0)]
                if sign > 0:
                    quad, uv = quad[::-1], uv[::-1]
                face = b.poly(quad, TRACK, smooth=True)
                b._set_uv(face, {loop.vert: uv[k] for k, loop in enumerate(face.loops)})
                walked += d
        for edge in (-0.082, 0.082):  # the belt's own thickness, seen from the side
            for (za, ya, na), (zb, yb, nb) in zip(belt, belt[1:] + belt[:1]):
                if math.hypot(yb - ya, zb - za) < 1e-6:
                    continue
                quad = [(x + off + edge, ya, za), (x + off + edge, yb, zb), (x + off + edge, yb + nb[1] * BELT, zb + nb[0] * BELT), (x + off + edge, ya + na[1] * BELT, za + na[0] * BELT)]
                b.poly(quad if edge < 0 else quad[::-1], FRAME)
    outer = track_path(WHEEL + 0.0015 + BELT)
    around = sum(math.hypot(q[0] - p[0], q[1] - p[1]) for p, q in zip(outer, outer[1:] + outer[:1]))
    count = round(around / 0.158)
    # A pressed bar of spring steel: a flat that lies on both belts, a blade that bites, its corners cut back at the ends.
    bar = [(-0.031, 0.0), (0.031, 0.0), (0.031, 0.0045), (0.0050, 0.0075), (0.0028, 0.036), (-0.0028, 0.036), (-0.0050, 0.0075), (-0.031, 0.0045)]
    for k in range(count):
        z, y, nz, ny = on_path(outer, around * k / count)
        b.section((x - TRACK_WIDE / 2, y, z), (x + TRACK_WIDE / 2, y, z), bar, STEEL, up=(0, ny, nz))
        tz, ty = ny, -nz  # along the belt
        for off in (-0.175, 0.175):
            for way in (-1, 1) if off * side > 0 else ():
                pz, py = z + tz * 0.0185 * way + nz * 0.004, y + ty * 0.0185 * way + ny * 0.004
                b.tube((x + off, py, pz), (x + off, py + ny * 0.0085, pz + nz * 0.0085), 0.0085, STEEL, sides=5)
        horn = [(0.028, -0.0155), (0.028, -0.032), (0.012, -0.062), (-0.012, -0.062), (-0.028, -0.032), (-0.028, -0.0155)]
        b.plate([(x - 0.007, y + ty * a + ny * c, z + tz * a + nz * c) for a, c in horn], (1, 0, 0), 0.014, STEEL)
    # Wheels: a pressed disc bolted to its hub, and two rubber tyres that leave room for the guides.
    for z, y in ((-0.98, 0.262), (-0.335, 0.262), (0.31, 0.262), (0.96, 0.262), RUN[0]):
        r = WHEEL
        for low, high, seg, rows in ((0.026, 0.128, 28, 1), (-0.128, -0.026, 16, 0)):
            tyre = [(r * 0.70, low + 0.010), (r * 0.80, low + 0.001), (r * 0.955, low + 0.004), (r, low + 0.018), (r, high - 0.018), (r * 0.955, high - 0.004), (r * 0.80, high - 0.001), (r * 0.70, high - 0.010)] if rows else [(r * 0.70, low), (r, low), (r, high), (r * 0.70, high)]
            b.lathe((x, y, z), (side, 0, 0), [*tyre], TRACK, segments=seg)
        b.lathe((x, y, z), (side, 0, 0), [(r * 0.712, 0.112), (r * 0.690, 0.120), (r * 0.655, 0.116), (r * 0.625, 0.086), (r * 0.42, 0.098), (r * 0.30, 0.112), (0.050, 0.116), (0.046, 0.150), (0.0, 0.158)], [BODY, BODY, BODY, BODY, BODY, BODY, FRAME, FRAME], segments=26)
        b.lathe((x, y, z), (side, 0, 0), [(0.0, -0.122), (r * 0.71, -0.118)], FRAME, segments=18)
        for k in range(6):
            a = math.tau * (k + 0.2) / 6
            c, q = math.cos(a) * r * 0.36, math.sin(a) * r * 0.36
            b.tube((x + side * 0.103, y + c, z + q), (x + side * 0.117, y + c, z + q), 0.0095, STEEL, sides=6)
        b.tube((x - side * 0.40, y, z), (x - side * 0.10, y, z), 0.026, STEEL, sides=10)
    for z, r in ROLLERS:
        y = RUN[0][1] + (RUN[1][1] - RUN[0][1]) * (z - RUN[0][0]) / (RUN[1][0] - RUN[0][0]) + WHEEL + 0.0015 - r
        for off in (-0.175, 0.175):
            b.lathe((x + off, y, z), (1, 0, 0), [(0.0, -0.036), (r * 0.9, -0.036), (r, -0.030), (r, 0.030), (r * 0.9, 0.036), (0.0, 0.036)], [FRAME, TRACK, TRACK, TRACK, FRAME], segments=20)
        b.tube((x - side * 0.37, y, z), (x + side * 0.205, y, z), 0.014, STEEL, sides=8)
    # The sprocket: two toothed rings on a drum that fills the belt's bend, so the belt lies on it.
    z, y = RUN[1]
    b.lathe((x, y, z), (side, 0, 0), [(0.0, 0.140), (0.046, 0.138), (0.060, 0.118), (0.085, 0.108), (0.150, 0.112), (0.205, 0.106), (WHEEL, 0.098), (WHEEL, 0.034), (0.196, 0.026), (0.196, -0.026), (WHEEL, -0.034), (WHEEL, -0.098), (0.060, -0.112)], [FRAME, FRAME, FRAME, FRAME, FRAME, STEEL, STEEL, FRAME, FRAME, FRAME, STEEL, FRAME], segments=36)
    for k in range(6):
        a = math.tau * k / 6
        b.tube((x + side * 0.106, y + math.cos(a) * 0.118, z + math.sin(a) * 0.118), (x + side * 0.124, y + math.cos(a) * 0.118, z + math.sin(a) * 0.118), 0.011, STEEL, sides=6)
    pitch = around / count
    teeth = round(math.tau * (WHEEL + BELT) / pitch)
    for k in range(teeth):
        a = math.tau * (k + 0.5) / teeth
        for off in (-0.066, 0.066):
            c, q = math.cos(a), math.sin(a)
            b.plate([(x + off - 0.009, y + q * 0.205 + c * 0.040, z + c * 0.205 - q * 0.040), (x + off - 0.009, y + q * 0.268 + c * 0.014, z + c * 0.268 - q * 0.014), (x + off - 0.009, y + q * 0.268 - c * 0.014, z + c * 0.268 + q * 0.014), (x + off - 0.009, y + q * 0.205 - c * 0.040, z + c * 0.205 + q * 0.040)], (1, 0, 0), 0.018, STEEL)
    b.tube((x - side * 0.40, y, z), (x - side * 0.10, y, z), 0.040, STEEL, sides=12)
    # The bogie beam that carries the road wheels, and its springs with their shackles.
    b.box((x - side * 0.235, 0.295, 0.0), (0.060, 0.115, 2.32), FRAME, bevel=0.010)
    for zz in (-0.66, 0.64):
        for k in range(5):
            b.box((x - side * 0.235, 0.372 + 0.0125 * k, zz), (0.060, 0.0105, 0.76 - 0.13 * k), STEEL)
        b.box((x - side * 0.235, 0.46, zz), (0.085, 0.060, 0.10), FRAME, bevel=0.006)
        for dz in (-0.034, 0.034):
            b.pipe([(x - side * 0.272, 0.300, zz + dz), (x - side * 0.272, 0.447, zz + dz), (x - side * 0.198, 0.447, zz + dz), (x - side * 0.198, 0.300, zz + dz)], 0.006, STEEL, sides=6, bend=0.012, steps=2)


def bonnet(b: art.Builder):
    """The bonnet: a shell with rounded shoulders that falls and narrows towards the front."""
    rings = [(0.40, 0.575, 1.335), (0.86, 0.565, 1.305), (1.24, 0.540, 1.255), (1.46, 0.515, 1.205), (1.545, 0.495, 1.165)]
    shoulder = 0.105
    _, v0, _, v1 = b._band_rect(BODY)

    def section(half: float, top: float):
        pts = [(-half - 0.004, DECK - 0.01), (-half, top - shoulder)]
        for k in range(1, 5):
            a = math.pi - math.pi / 2 * k / 4
            pts.append((-half + shoulder + math.cos(a) * shoulder, top - shoulder + math.sin(a) * shoulder))
        pts.append((0.0, top + 0.016))
        return pts + [(-x, y) for x, y in pts[-2::-1]]

    n = len(section(1, 1)) - 1

    def point(u: float, v: float):
        t = v * (len(rings) - 1)
        i = min(len(rings) - 2, int(t))
        f = t - i
        (za, ha, ta), (zb, hb, tb) = rings[i], rings[i + 1]
        x, y = section(ha + (hb - ha) * f, ta + (tb - ta) * f)[round(u * n)]
        return (x, y, za + (zb - za) * f)

    b.sheet(point, n, len(rings) - 1, BODY, facing=(0, 1, 0), uv=lambda u, v: (0.13 + u * 1.75 / 2.0, v1 - (v1 - v0) * (0.04 + 0.92 * v)))
    z, half, top = rings[-1]
    front = [(x, y, z) for x, y in section(half, top)]
    b.poly(front[::-1], BODY)
    # The grille in the middle of the front, side louvres, the bonnet's hinge line and its catches.
    y0, y1, w = DECK + 0.028, DECK + 0.232, 0.275
    b.poly([(-w, y0, z + 0.003), (w, y0, z + 0.003), (w, y1, z + 0.003), (-w, y1, z + 0.003)], "BlackRubber")
    for a, c, wide in (((-w - 0.012, (y0 + y1) / 2, z + 0.014), (w + 0.012, (y0 + y1) / 2, z + 0.014), 0),):
        for yy in (y0 - 0.006, y1 + 0.006):
            b.box((0, yy, z + 0.014), (2 * w + 0.048, 0.022, 0.030), FRAME, bevel=0.006)
        for xx in (-w - 0.013, w + 0.013):
            b.box((xx, (y0 + y1) / 2, z + 0.014), (0.022, y1 - y0 + 0.030, 0.030), FRAME, bevel=0.006)
    for k in range(8):  # bars of flat steel, each turned a little down against the snow
        yy = y0 + (y1 - y0) * (k + 0.5) / 8
        b.beam((-w, yy, z + 0.016), (w, yy, z + 0.016), 0.0035, 0.020, STEEL, up=(0, 1, 0.55), bevel=0.001)
    for xx in (-0.092, 0.092):
        b.box((xx, (y0 + y1) / 2, z + 0.022), (0.007, y1 - y0, 0.012), FRAME)
    for side in (-1, 1):
        with b.push((0, 0, 0), side * 90):
            for k in range(9):  # louvres pressed out of the sheet, open to the rear
                xx = -side * 0.93 - 0.205 + 0.051 * k
                b.poly([(xx - 0.015, DECK + 0.095, 0.5795), (xx + 0.015, DECK + 0.095, 0.5795), (xx + 0.015, DECK + 0.255, 0.5795), (xx - 0.015, DECK + 0.255, 0.5795)], "BlackRubber")
                blade = lambda u, v, xx=xx: (xx + side * (0.019 - 0.036 * u), DECK + 0.090 + 0.170 * v, 0.5785 + 0.017 * math.sin(math.pi / 2 * u) * min(1.0, 7 * v, 7 * (1 - v)) + 0.001)  # noqa: E731
                b.sheet(blade, 3, 6, BODY, facing=(0, 0, 1))
        for zz in (0.56, 1.34):
            b.box((side * 0.578 if zz < 1 else side * 0.541, DECK + 0.045, zz), (0.018, 0.075, 0.034), STEEL, bevel=0.003)
    crown = [(0, top + 0.0185, z) for z, _, top in rings]
    for a, c in zip(crown, crown[1:-1]):
        b.beam(a, c, 0.009, 0.022, STEEL, up=(0, 1, 0))
    b.lathe((0.0, 1.258, 1.36), (0, 1, 0.12), [(0.030, 0.0), (0.030, 0.020), (0.036, 0.022), (0.036, 0.042), (0.0, 0.048)], STEEL, segments=10)  # the radiator's cap


def pane(b: art.Builder, corners, depth: float = 0.016, frame: float = 0.026):
    """A flat pane in its rubber: `corners` are lower left, lower right, upper right, upper left as seen from outside."""
    b.poly(corners, "CarGlass")
    mid = [sum(c[i] for c in corners) / 4 for i in range(3)]
    e0 = [corners[1][i] - corners[0][i] for i in range(3)]
    e1 = [corners[3][i] - corners[0][i] for i in range(3)]
    n = (e0[1] * e1[2] - e0[2] * e1[1], e0[2] * e1[0] - e0[0] * e1[2], e0[0] * e1[1] - e0[1] * e1[0])
    m = math.sqrt(sum(v * v for v in n))
    n = tuple(v / m for v in n)
    for a, c in zip(corners, corners[1:] + corners[:1]):
        out = [((a[i] + c[i]) / 2 - mid[i]) for i in range(3)]
        d = math.sqrt(sum(v * v for v in out)) or 1.0
        shift = [n[i] * depth * 0.35 + out[i] / d * frame * 0.25 for i in range(3)]
        long = [(c[i] - a[i]) * 0.5 * (frame * 0.6) / max(1e-6, math.dist(a, c)) for i in range(3)]
        b.beam(tuple(a[i] + shift[i] - long[i] for i in range(3)), tuple(c[i] + shift[i] + long[i] for i in range(3)), depth, frame, FRAME, up=n)


def inside(b: art.Builder, back: float, front: float, half: float, sill: float):
    """What one sees through the panes: a bench with a worn leather back, the dash with its dials, steering levers, a gear stick."""
    seat = DECK + 0.300
    b.box((0, DECK + 0.140, back + 0.255), (2 * half - 0.10, 0.26, 0.40), FRAME, bevel=0.010)
    for x in (-0.36, 0.36):
        b.box((x, seat + 0.045, back + 0.275), (0.69, 0.115, 0.455), SEAT, bevel=0.034)
        b.beam((x, seat + 0.085, back + 0.075), (x, seat + 0.485, back + 0.022), 0.69, 0.085, SEAT, up=(1, 0, 0), bevel=0.030)
        for k in (-1, 0, 1):  # the seams that divide the cushion
            b.beam((x + k * 0.17, seat + 0.1035, back + 0.090), (x + k * 0.17, seat + 0.1035, back + 0.470), 0.004, 0.007, FRAME, up=(0, 1, 0))
    # The dash: a pressed shelf under the windscreen, the dials in front of the driver, two switches and a grab rail.
    b.box((0, sill - 0.075, front - 0.075), (2 * half - 0.02, 0.150, 0.150), BODY, bevel=0.022)
    with b.push((0.36, 0, front - 0.150), 180):
        b.picture(-0.140, sill - 0.135, 0.280, 0.120, 0.010, 0.012, "TrimMachine:dash", FRAME, margin=0.008, chamfer=0.003)
    for k in range(4):
        b.lathe((0.10 - 0.055 * k, sill - 0.075, front - 0.151), (0, 0, -1), [(0.011, 0.0), (0.011, 0.012), (0.007, 0.016), (0.007, 0.030), (0.0, 0.032)], STEEL if k % 2 else FRAME, segments=10)
    b.pipe([(-0.62, sill - 0.045, front - 0.150), (-0.62, sill - 0.045, front - 0.200), (-0.20, sill - 0.045, front - 0.200), (-0.20, sill - 0.045, front - 0.150)], 0.009, STEEL, sides=8, bend=0.02, steps=3)
    # Steering: a lever for each track's brake, curved towards the driver, with a black grip; the gear stick between the seats.
    for x in (0.265, 0.455):
        b.pipe([(x, DECK + 0.02, front - 0.330), (x, DECK + 0.30, front - 0.330), (x, sill + 0.090, front - 0.440)], 0.0125, STEEL, sides=10, bend=0.12, steps=4)
        b.lathe((x, sill + 0.060, front - 0.4300), (0, 0.946, -0.325), [(0.0135, 0.0), (0.0185, 0.008), (0.0165, 0.050), (0.0190, 0.110), (0.012, 0.124), (0.0, 0.126)], FRAME, segments=12)
        b.lathe((x, DECK + 0.026, front - 0.330), (0, 1, 0), [(0.045, 0.0), (0.038, 0.022), (0.018, 0.050)], "BlackRubber", segments=14)
    b.pipe([(0.02, DECK + 0.02, front - 0.400), (0.02, DECK + 0.26, front - 0.420), (0.05, sill - 0.060, front - 0.500)], 0.0095, STEEL, sides=8, bend=0.10, steps=3)
    b.lathe((0.05, sill - 0.045, front - 0.505), (0, 1, -0.1), [(0.0, -0.022), (0.017, -0.016), (0.023, 0.0), (0.017, 0.016), (0.0, 0.022)], FRAME, segments=12)
    for x in (0.24, 0.36, 0.48):  # pedals
        b.box((x, DECK + 0.135, front - 0.115), (0.062, 0.012, 0.078), STEEL, bevel=0.002)
        b.tube((x, DECK + 0.130, front - 0.100), (x, DECK + 0.03, front - 0.02), 0.008, FRAME, sides=6)
    b.lathe((-half + 0.085, DECK + 0.05, back + 0.62), (0, 1, 0), [(0.0, 0.0), (0.048, 0.0), (0.050, 0.010), (0.050, 0.300), (0.036, 0.335), (0.016, 0.345), (0.016, 0.385), (0.0, 0.388)], BODY, segments=20)  # the extinguisher
    # A map and gloves on the shelf, a coat hook would be next.
    b.box((-0.42, sill + 0.004, front - 0.085), (0.230, 0.008, 0.120), ASH, yaw=9.0, bevel=0.002)


def cab(b: art.Builder):
    """The cab: pressed lower panels, square pillars, flat panes set back in them, and a cream roof with a gutter."""
    back, front, lean = -0.74, 0.42, 0.10
    half, sill, head = 0.80, 1.40, 1.99
    # Lower panels stand on the deck, with a rib along their middle.
    skin, mid, length = 0.034, (back + front) / 2, front - back
    for side in (-1, 1):
        b.box((side * (half - skin / 2), (DECK + sill) / 2, mid), (skin, sill - DECK, length), BODY, bevel=0.014)
        b.box((0, (DECK + sill) / 2, (front - skin / 2) if side > 0 else (back + skin / 2)), (2 * half - 0.02, sill - DECK, skin), BODY, bevel=0.012)
    b.box((0, DECK + 0.012, mid), (2 * half - 0.06, 0.024, length - 0.06), TRACK)  # a rubber mat
    inside(b, back + skin, front - skin, half - skin, sill)
    for side in (-1, 1):
        b.box((side * (half + 0.004), DECK + 0.10, (back + front) / 2), (0.012, 0.030, front - back - 0.10), STEEL, bevel=0.003)
    front_at = lambda y: front - lean * (y - sill) / (head - sill)  # noqa: E731
    for side in (-1, 1):
        x = side * (half - 0.032)
        b.beam((x, sill - 0.02, front - 0.032), (x, head + 0.01, front - lean - 0.032), 0.064, 0.064, BODY, up=(1, 0, 0), bevel=0.010)
        b.box((x, (sill + head) / 2, back + 0.032), (0.064, head - sill + 0.04, 0.064), BODY, bevel=0.010)
        b.box((x, (sill + head) / 2, -0.335), (0.050, head - sill + 0.04, 0.056), BODY, bevel=0.007)
    b.beam((0, sill - 0.02, front - 0.030), (0, head + 0.01, front - lean - 0.030), 0.040, 0.040, BODY, up=(1, 0, 0), bevel=0.006)
    # Windscreen in two halves, each with its wiper; then doors, quarter lights and the rear window.
    for side in (-1, 1):
        x0, x1 = (-half + 0.075, -0.030) if side < 0 else (0.030, half - 0.075)
        y0, y1 = sill + 0.035, head - 0.035
        pane(b, [(x0, y0, front_at(y0) - 0.030), (x1, y0, front_at(y0) - 0.030), (x1, y1, front_at(y1) - 0.030), (x0, y1, front_at(y1) - 0.030)])
        pivot = ((x0 + x1) / 2 + 0.10, y1 + 0.02, front_at(y1) - 0.006)
        tip = (pivot[0] - 0.16, y0 + 0.13, front_at(y0 + 0.13) - 0.010)
        b.tube(pivot, tip, 0.0055, FRAME, sides=5)
        b.beam((tip[0] + 0.030, tip[1] + 0.15, front_at(tip[1] + 0.15) - 0.018), (tip[0] - 0.020, tip[1] - 0.10, front_at(tip[1] - 0.10) - 0.018), 0.014, 0.012, FRAME, up=(0, 0, 1))
        with b.push((side * (half - 0.020), 0, 0), side * 90):
            lo, hi = sorted((-side * front + side * 0.095, -side * -0.300))
            pane(b, [(lo, sill + 0.035, 0.0), (hi, sill + 0.035, 0.0), (hi, head - 0.035, 0.0), (lo, head - 0.035, 0.0)])
            lo2, hi2 = sorted((-side * -0.370, -side * back - side * 0.075))
            pane(b, [(lo2, sill + 0.035, 0.0), (hi2, sill + 0.035, 0.0), (hi2, head - 0.035, 0.0), (lo2, head - 0.035, 0.0)])
            # The door: a panel that stands proud, its handle and two hinges.
            b.box(((lo + hi) / 2, (DECK + 0.075 + sill) / 2, 0.026), (hi - lo + 0.020, sill - DECK - 0.095, 0.014), BODY, bevel=0.006)
            handle, hinge = (hi - 0.055, lo - 0.004) if side > 0 else (lo + 0.055, hi + 0.004)
            b.box((handle, sill - 0.085, 0.042), (0.020, 0.028, 0.022), STEEL, bevel=0.004)
            b.box((handle + (0.045 if side < 0 else -0.045), sill - 0.085, 0.055), (0.115, 0.020, 0.012), STEEL, bevel=0.004)
            for y in (DECK + 0.17, sill - 0.12):
                b.tube((hinge, y - 0.030, 0.036), (hinge, y + 0.030, 0.036), 0.011, STEEL, sides=7)
        # A mirror on its arm.
        b.pipe([(side * (half - 0.01), sill + 0.30, front - 0.09), (side * (half + 0.15), sill + 0.33, front - 0.02), (side * (half + 0.17), sill + 0.27, front - 0.02)], 0.007, STEEL, sides=5, bend=0.03, steps=2)
        b.box((side * (half + 0.17), sill + 0.20, front - 0.02), (0.105, 0.150, 0.022), FRAME, bevel=0.007)
    pane(b, [(0.46, sill + 0.045, back + 0.012), (-0.46, sill + 0.045, back + 0.012), (-0.46, head - 0.045, back + 0.012), (0.46, head - 0.045, back + 0.012)])
    for side in (-1, 1):
        b.box((side * 0.625, (sill + head) / 2, back + 0.020), (0.29, head - sill, 0.030), BODY, bevel=0.005)
    b.box((0, sill + 0.004, back + 0.020), (1.02, 0.05, 0.030), BODY)
    b.box((0, head - 0.004, back + 0.020), (1.02, 0.06, 0.030), BODY)
    # A header and a sill close the gaps above and below the panes on every side.
    b.box((0, sill + 0.012, front - 0.036), (2 * half - 0.084, 0.054, 0.056), BODY, bevel=0.004)
    for side in (-1, 1):
        b.box((side * (half - 0.034), sill + 0.012, (back + front) / 2), (0.060, 0.054, front - back - 0.03), BODY, bevel=0.004)
        b.box((side * (half - 0.032), head - 0.004, (back + front - lean) / 2), (0.058, 0.078, front - back - lean - 0.03), BODY, bevel=0.004)
    b.box((0, head - 0.004, front - lean - 0.036), (2 * half - 0.084, 0.078, 0.052), BODY, bevel=0.004)
    # Roof: a shallow pressing with a rolled gutter.
    b.box((0, head + 0.045, (back + front - lean) / 2 + 0.030), (2 * half + 0.09, 0.060, front - back - lean + 0.19), ROOF, bevel=0.026)
    b.box((0, head + 0.082, (back + front - lean) / 2 + 0.020), (2 * half - 0.12, 0.030, front - back - lean - 0.02), ROOF, bevel=0.014)
    for k in (-1, 0, 1):
        b.box((k * 0.42, head + 0.099, (back + front - lean) / 2 + 0.020), (0.050, 0.012, front - back - lean - 0.16), ROOF, bevel=0.005)
    b.tube((0.46, head + 0.09, front - 0.195), (0.46, head + 0.20, front - 0.195), 0.012, STEEL, sides=7)
    machine.headlamp(b, (0.46, head + 0.265, front - 0.13), radius=0.078, segments=20)


def vehicle() -> art.Builder:
    b = art.Builder(finish=True)
    rng = random.Random(1962)
    for side in (-1, 1):
        running_gear(b, side)
    # The hull between the tracks, its nose sloped so that it rides up on deep snow.
    b.plate([(-0.42, 0.40, -1.50), (-0.42, 0.36, -1.20), (-0.42, 0.36, 0.95), (-0.42, 0.62, 1.56), (-0.42, 0.875, 1.56), (-0.42, 0.875, -1.50)], (1, 0, 0), 0.84, FRAME, bevel=0.014)
    # Fenders over the tracks with a turned-down edge, a tread plate where the driver steps, mud flaps behind.
    b.box((0, DECK - 0.013, -0.03), (2.26, 0.026, 3.18), BODY, bevel=0.007)
    for side in (-1, 1):
        b.box((side * 1.122, DECK - 0.052, -0.03), (0.018, 0.082, 3.18), BODY, bevel=0.006)
        b.beam((side * 0.80, DECK - 0.024, 1.550), (side * 0.80, DECK - 0.150, 1.640), 0.64, 0.018, BODY, up=(1, 0, 0), bevel=0.005)
        b.box((side * 0.965, DECK + 0.004, 0.06), (0.25, 0.010, 0.70), STEEL, bevel=0.003)
        b.box((side * 0.80, DECK - 0.155, -1.600), (0.60, 0.29, 0.012), TRACK)
        b.box((side * 1.050, 0.60, 0.06), (0.20, 0.022, 0.30), STEEL, bevel=0.004)
        for z in (-0.06, 0.18):
            b.box((side * 1.105, 0.735, z), (0.012, 0.27, 0.030), STEEL)
        machine.headlamp(b, (side * 0.755, DECK + 0.168, 1.400), radius=0.098, segments=26)
        b.lathe((side * 0.755, DECK, 1.345), (0, 1, 0), [(0.045, 0.0), (0.045, 0.008), (0.019, 0.016), (0.015, 0.050), (0.026, 0.080)], STEEL, segments=14)
        with b.push((side * 0.93, DECK - 0.105, -1.633), 180):
            b.picture(-0.035, -0.045, 0.070, 0.090, 0.020, 0.030, "TrimMachine:tail", FRAME, margin=0.006, chamfer=0.003)
    # A bumper of channel with two hooks: this machine is dug out as often as it digs others out.
    b.box((0, 0.735, 1.610), (0.98, 0.095, 0.050), FRAME, bevel=0.010)
    for side in (-1, 1):
        b.box((side * 0.32, 0.735, 1.585), (0.060, 0.070, 0.070), FRAME)
        b.pipe([(side * 0.36, 0.700, 1.638), (side * 0.36, 0.700, 1.700), (side * 0.36, 0.765, 1.715), (side * 0.36, 0.775, 1.668)], 0.011, STEEL, sides=7, bend=0.022, steps=2)
    bonnet(b)
    cab(b)
    # The exhaust: up beside the bonnet, a silencer in its heat shield, a flap on top.
    b.pipe([(0.545, 1.02, 0.74), (0.665, 1.02, 0.74), (0.665, 1.02, 0.60), (0.665, 1.30, 0.545), (0.665, 2.13, 0.545)], 0.024, FRAME, sides=9, bend=0.055, steps=3)
    b.lathe((0.665, 1.42, 0.545), (0, 1, 0), [(0.024, 0.0), (0.058, 0.012), (0.062, 0.040), (0.062, 0.36), (0.058, 0.388), (0.024, 0.40)], STEEL, segments=14)
    b.beam((0.638, 2.130, 0.545), (0.694, 2.152, 0.545), 0.005, 0.054, FRAME, up=(-0.3, 1, 0))
    b.box((0.640, 2.118, 0.545), (0.012, 0.030, 0.030), FRAME)
    # The flatbed: ash floor and drop sides in iron corners, with what a crew carries.
    z0, z1, top = -1.585, -0.80, DECK + 0.30
    for k in range(5):
        z = z0 + (z1 - z0) * (k + 0.5) / 5
        b.box((0, DECK + 0.016, z), (2.12, 0.026, (z1 - z0) / 5 - 0.008), ASH, bevel=0.004)
    for y in (DECK + 0.10, DECK + 0.235):
        for side in (-1, 1):
            b.box((side * 1.060, y, (z0 + z1) / 2), (0.024, 0.118, z1 - z0), ASH, bevel=0.005)
        b.box((0, y, z0 - 0.006), (2.12, 0.118, 0.024), ASH, bevel=0.005)
    for side in (-1, 1):
        for z in (z0, z1 - 0.02):
            b.box((side * 1.068, DECK + 0.155, z), (0.040, 0.31, 0.044), FRAME, bevel=0.005)
        b.box((side * 0.42, DECK + 0.155, z0 - 0.022), (0.044, 0.30, 0.010), FRAME, bevel=0.002)
    b.tube((-0.95, top - 0.03, -1.15), (0.92, DECK + 0.20, -0.95), 0.016, ASH, sides=7)  # a shovel laid across
    b.plate([(0.72, DECK + 0.255, -1.10), (1.02, DECK + 0.215, -1.06), (1.02, DECK + 0.205, -0.86), (0.72, DECK + 0.245, -0.82)], (0, 1, 0), 0.004, STEEL)
    for k in range(3):  # spare slats for the drag
        b.box((-0.10 + 0.03 * k, DECK + 0.055 + 0.050 * k, -1.36 + 0.055 * (k % 2)), (1.70, 0.046, 0.135), ASH, yaw=rng.uniform(-2.5, 2.5), bevel=0.005)
    b.box((-0.86, DECK + 0.165, -0.96), (0.165, 0.27, 0.28), ROOF, bevel=0.020)  # a can
    b.tube((-0.86, DECK + 0.315, -1.03), (-0.86, DECK + 0.315, -0.90), 0.009, STEEL, sides=6)
    # The hitch: a jaw on a spring plate, with its pin on a chain.
    b.box((0, 0.545, -1.520), (0.30, 0.17, 0.034), STEEL, bevel=0.006)
    for y in (0.515, 0.585):
        b.plate([(-0.055, y, -1.53), (0.055, y, -1.53), (0.045, y, -1.655), (0.0, y, -1.685), (-0.045, y, -1.655)], (0, 1, 0), 0.013, STEEL)
    b.tube((0, 0.485, -1.635), (0, 0.645, -1.635), 0.012, FRAME, sides=8)
    slope.hang(b, (0, 0.64, -1.635), (0.12, 0.60, -1.54), 0.05, 0.0035, STEEL, n=5, sides=4)
    return b


def drag() -> art.Builder:
    """The slatted drag: ash planks on edge between two steel runners, that break the crust and leave the piste ribbed."""
    b = art.Builder(finish=True)
    half, z0, z1 = 1.12, -0.86, 0.62
    for side in (-1, 1):
        x = side * half
        # A runner bent up in front like a ski, a plate on edge above it.
        path = [(x, 0.014, z0), (x, 0.012, 0.30), (x, 0.050, 0.62), (x, 0.170, 0.86)]
        for a, c in zip(path, path[1:]):
            b.beam(a, c, 0.014, 0.110, STEEL, up=(0, 1, 0))
        b.plate([(x - 0.006, 0.020, z0), (x - 0.006, 0.020, 0.34), (x - 0.006, 0.060, 0.62), (x - 0.006, 0.255, 0.66), (x - 0.006, 0.255, z0)], (1, 0, 0), 0.012, FRAME)
        b.box((x, 0.268, (z0 + z1) / 2 + 0.02), (0.062, 0.030, z1 - z0 + 0.05), FRAME, bevel=0.004)
    n = 6
    for k in range(n):
        z = z0 + 0.10 + (z1 - z0 - 0.16) * k / (n - 1)
        lean = 0.030 if k % 2 else -0.030
        b.beam((-half + 0.010, 0.118, z), (half - 0.010, 0.118, z), 0.190, 0.044, ASH, up=(0, 1, lean / 0.10), bevel=0.006)
        b.beam((-half + 0.030, 0.020, z - lean), (half - 0.030, 0.020, z - lean), 0.040, 0.050, STEEL, up=(0, 1, lean / 0.10))  # the shoe that wears instead of the wood
        for side in (-1, 1):
            b.box((side * (half - 0.030), 0.135, z + 0.034), (0.050, 0.12, 0.012), FRAME)
    # Two boards over the slats for ballast: a crew stood on them, or laid stones there.
    for x in (-0.44, 0.44):
        b.box((x, 0.232, (z0 + z1) / 2), (0.26, 0.030, z1 - z0 - 0.06), ASH, bevel=0.005)
    for k, (x, z, r) in enumerate(((-0.44, -0.40, 0.155), (0.40, -0.12, 0.170), (0.50, -0.55, 0.130))):
        slope.stone(b, (x, 0.232 + r * 0.42, z), r, 90 + k, squash=(1.1, 0.62, 0.95))
        b.beam((x - 0.19, 0.250, z), (x - r * 0.55, 0.250 + r * 0.86, z), 0.026, 0.005, STEEL, up=(0, 0, 1))
        b.beam((x - r * 0.55, 0.250 + r * 0.86, z), (x + r * 0.55, 0.250 + r * 0.86, z), 0.026, 0.005, STEEL, up=(0, 0, 1))
        b.beam((x + r * 0.55, 0.250 + r * 0.86, z), (x + 0.19, 0.250, z), 0.026, 0.005, STEEL, up=(0, 0, 1))
    # The towing frame meets in a ring that drops over the vehicle's pin.
    for side in (-1, 1):
        b.beam((side * (half - 0.03), 0.200, 0.66), (side * 0.045, 0.545, 1.74), 0.050, 0.034, FRAME, up=(0, 1, 0), bevel=0.005)
        b.lathe((side * (half - 0.03), 0.200, 0.655), (1, 0, 0), [(0.0, -0.030), (0.034, -0.030), (0.034, 0.030), (0.0, 0.030)], STEEL, segments=10)
    b.beam((-0.56, 0.370, 1.20), (0.56, 0.370, 1.20), 0.042, 0.030, FRAME, up=(0, 1, 0), bevel=0.004)
    b.lathe((0, 0.550, 1.795), (0, 1, 0), [(0.018, -0.014), (0.045, -0.014), (0.045, 0.014), (0.018, 0.014), (0.018, -0.014)], STEEL, segments=14)
    # A comb of spring-steel rods behind the last slat leaves the surface ribbed.
    b.box((0, 0.150, z0 - 0.055), (2 * half - 0.10, 0.040, 0.040), FRAME, bevel=0.004)
    for k in range(17):
        x = -half + 0.12 + (2 * half - 0.24) * k / 16
        b.pipe([(x, 0.140, z0 - 0.060), (x, 0.030, z0 - 0.110), (x + 0.012 * (-1) ** k, 0.013, z0 - 0.30), (x, 0.013, z0 - 0.62)], 0.0095, STEEL, sides=5, bend=0.05, steps=2)
    b.tube((-half + 0.08, 0.018, z0 - 0.62), (half - 0.08, 0.018, z0 - 0.62), 0.011, STEEL, sides=6)
    return b


if __name__ == "__main__":
    art.run(__file__, {"Groomer": vehicle(), "GroomerDrag": drag()})
