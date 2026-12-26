"""The piste machine of about 1979 with a blade in front and a tiller behind (#2353): wide tracks of light-alloy bars, a square cab, hydraulics.

How the parts work and where that is shown: docs/content/reference/piste-machine-1979.md. The tiller follows the drawings of a patent filed in 1980, tracks and blade
photographs of machines of the 1970s. The design is our own (D-009): cab, nose, colours and proportions follow no maker.

Frame: engine space in metres, +Y up, the machine drives towards +Z, its pivot is the ground under the middle of the tracks. Blade and tiller are parts of their own; their
pivots are on the ground under the joint they are lifted by, so that a level machine and its tools stand together with nothing but an offset along Z.
"""

from __future__ import annotations

import math
import random

import kestrel_lift_kit as lift
import kestrel_machine_kit  # noqa: F401  (glass one sees through)
import kestrel_modern_sheets  # noqa: F401  (adds TrimModern)
import kestrel_slope_kit as slope
import kestrel_station_kit as st
from kestrel_art import SHEET_METRES, Builder, to_blender

WHITE, ORANGE, BROWN, VINYL, ALLOY, CAST, RUBBER = (f"TrimModern:{n}" for n in ("panel", "plasticOrange", "ribBrown", "vinyl", "galvanised", "cast", "tyre"))
FRAME, BELT, STEEL = "TrimMachine:frame", "TrimMachine:track", "TrimMachine:grouser"
LAMP, TAIL = "TrimMachine:lamp", "TrimMachine:tail"
GLASS = "CarGlass"

TRACK_IN, TRACK_OUT = 0.47, 1.95  # from the middle: 3.90 m over both tracks
WHEEL, AXLE = 0.330, 0.375  # the road wheels' radius and the height of their axles
SPROCKET, IDLER = (-1.78, 0.655, 0.300), (1.76, 0.640, 0.320)  # (z, y, radius)
ROAD = (-1.22, -0.61, 0.0, 0.61, 1.22)
BAR = 0.150  # from bar to bar
DECK = 1.12  # the body's lower edge: clear of the bars that come back on top
BLADE_AT, TILLER_AT = 1.95, -2.05  # the joints along Z
BLADE_JOINT, TILLER_JOINT = 0.52, 0.98  # and their heights
BLADE_HALF, BLADE_WING = 1.38, 0.78  # the blade's middle part to each side, and its wings
TILLER_HALF = 2.06


# --- the tracks ------------------------------------------------------------------------------------


def hull(points):
    """The convex outline of points in a plane, counter-clockwise."""
    points = sorted(set(points))

    def half(run):
        out = []
        for p in run:
            while len(out) > 1 and (out[-1][0] - out[-2][0]) * (p[1] - out[-2][1]) - (out[-1][1] - out[-2][1]) * (p[0] - out[-2][0]) <= 0:
                out.pop()
            out.append(p)
        return out[:-1]

    return half(points) + half(points[::-1])


def track_line():
    """The belt's inner face in (z, y), evenly spaced by one bar, with outward normals: round both end wheels, flat on the road wheels, sagging on its way back."""
    ring = []
    for z, y, r in (SPROCKET, IDLER, *((z, AXLE, WHEEL) for z in ROAD)):
        ring += [(round(z + r * math.cos(math.tau * k / 96), 5), round(y + r * math.sin(math.tau * k / 96), 5)) for k in range(96)]
    line = hull(ring)
    line.append(line[0])
    along = [0.0]
    for p, q in zip(line, line[1:]):
        along.append(along[-1] + math.dist(p, q))
    count = round(along[-1] / BAR)
    out = []
    for k in range(count):
        s = along[-1] * k / count
        i = max(j for j in range(len(along) - 1) if along[j] <= s)
        t = (s - along[i]) / (along[i + 1] - along[i])
        (z0, y0), (z1, y1) = line[i], line[i + 1]
        z, y = z0 + (z1 - z0) * t, y0 + (y1 - y0) * t
        a, c = SPROCKET[0] + 0.1, IDLER[0] - 0.1
        if y > 0.8 and a < z < c:  # between the return wheels it hangs through a little
            u = (z - a) / (c - a)
            y -= 0.022 * math.sin(math.pi * u) + 0.012 * math.sin(3 * math.pi * u) ** 2
        out.append((z, y))
    normals = []
    for k in range(count):
        (z0, y0), (z1, y1) = out[k - 1], out[(k + 1) % count]
        d = math.hypot(z1 - z0, y1 - y0)
        normals.append(((y1 - y0) / d, -(z1 - z0) / d))
    return out, normals


def tracks(b: Builder, snow: float = 0.0):
    """Five rubber belts to a side, light-alloy bars bolted across them, and in every second gap a guide that keeps the wheels in their lane."""
    line, normals = track_line()
    n = len(line)
    lanes = [TRACK_IN + 0.09 + (TRACK_OUT - TRACK_IN - 0.18) * k / 4 for k in range(5)]
    for sx in (-1, 1):
        for x in lanes:
            rings = []
            for (z, y), (nz, ny) in zip(line, normals):
                rings.append([b.bm.verts.new(to_blender(b.world((sx * x + dx, y + ny * o, z + nz * o)))) for dx, o in ((-0.062, 0.0), (0.062, 0.0), (0.062, 0.018), (-0.062, 0.018))])
            faces = []
            for one, two in zip(rings, rings[1:] + rings[:1]):
                faces += [b.bm.faces.new([one[k], one[(k + 1) % 4], two[(k + 1) % 4], two[k]]) for k in range(4)]
            b._paint(faces, BELT)
            import bmesh

            bmesh.ops.recalc_face_normals(b.bm, faces=faces)
        for k, ((z, y), (nz, ny)) in enumerate(zip(line, normals)):
            # A bar: a pressed channel with a blade along its back that bites into the snow. Its ends are cut slanting, one way and the other by turns.
            b.push_axes((sx * (TRACK_IN + TRACK_OUT) / 2, y + ny * 0.018, z + nz * 0.018), (1, 0, 0), (0, ny, nz))
            half = (TRACK_OUT - TRACK_IN) / 2
            skew = 0.020 if k % 2 else -0.020
            section = [(-0.043, 0.0), (0.043, 0.0), (0.036, 0.013), (0.010, 0.017), (0.005, 0.043), (-0.005, 0.043), (-0.010, 0.017), (-0.036, 0.013)]
            ends = [[b.bm.verts.new(to_blender(b.world((e * half + (skew if e > 0 else -skew) * q / 0.043, h, q)))) for q, h in section] for e in (-1, 1)]
            m = len(section)
            faces = [b.bm.faces.new([ends[0][i], ends[0][(i + 1) % m], ends[1][(i + 1) % m], ends[1][i]]) for i in range(m)]
            for end in ends:
                faces += [b.bm.faces.new([end[0], end[1], end[2], end[7]]), b.bm.faces.new([end[2], end[3], end[6], end[7]]), b.bm.faces.new([end[3], end[4], end[5], end[6]])]
            b._paint(faces, ALLOY)
            import bmesh

            bmesh.ops.recalc_face_normals(b.bm, faces=faces)
            if k % 2 == 0:  # guides inwards, beside the wheels' two lanes
                for x in (lanes[1], lanes[3]):
                    for off in (-0.105, 0.105):
                        b.box((sx * x - sx * (TRACK_IN + TRACK_OUT) / 2 + off, -0.050, 0), (0.014, 0.075, 0.040), STEEL)
            b.pop()
        if snow:
            rng = random.Random(7 + sx)
            for k, ((z, y), (nz, ny)) in enumerate(zip(line, normals)):
                if rng.random() < 0.62:  # snow pressed between the bars
                    zz, yy = z + (line[(k + 1) % n][0] - z) / 2, y + (line[(k + 1) % n][1] - y) / 2
                    x0 = rng.uniform(TRACK_IN + 0.05, TRACK_OUT - 0.6)
                    b.push_axes((0, yy + ny * 0.018, zz + nz * 0.018), (1, 0, 0), (0, ny, nz))
                    wide, high = rng.uniform(0.25, 0.60), rng.uniform(0.016, 0.034)
                    b.box((sx * (x0 + wide / 2), high / 2, 0), (wide, high, BAR - 0.088), "SnowWorked", bevel=0.008)
                    b.pop()


def running_gear(b: Builder):
    """Five wheels with tyres to a side on swing arms, a toothed drive wheel behind with its hydraulic motor, an idler in front on a tensioning screw."""
    for sx in (-1, 1):
        for x in (TRACK_IN + 0.40, TRACK_OUT - 0.40):
            for z in ROAD:
                b.lathe((sx * x, AXLE, z), (1, 0, 0), [(0.165, -0.075), (0.235, -0.088), (WHEEL - 0.025, -0.080), (WHEEL, -0.050), (WHEEL, 0.050), (WHEEL - 0.025, 0.080), (0.235, 0.088), (0.165, 0.075), (0.165, -0.075)], RUBBER, segments=24)
                b.lathe((sx * x, AXLE, z), (1, 0, 0), [(0.0, -0.030), (0.055, -0.045), (0.120, -0.020), (0.168, -0.055), (0.168, 0.055), (0.120, 0.020), (0.055, 0.045), (0.0, 0.030)], WHITE, segments=20)
        for z in ROAD:
            b.tube((sx * 0.40, AXLE, z), (sx * (TRACK_OUT - 0.33), AXLE, z), 0.030, FRAME, sides=10)
            b.beam((sx * 0.42, AXLE, z), (sx * 0.42, 0.62, z + 0.26), 0.090, 0.050, FRAME, up=(0, 0, 1), bevel=0.006)
        z, y, r = SPROCKET
        b.tube((sx * 0.38, y, z), (sx * (TRACK_OUT - 0.25), y, z), 0.060, FRAME, sides=14)
        for k in range(3):
            x = sx * (TRACK_IN + 0.24 + 0.50 * k)
            b.lathe((x, y, z), (1, 0, 0), [(0.060, -0.022), (r - 0.035, -0.022), (r - 0.035, 0.022), (0.060, 0.022), (0.060, -0.022)], CAST, segments=26)
            for t in range(13):
                a = math.tau * t / 13
                b.box((x, y + (r - 0.030) * math.sin(a), z + (r - 0.030) * math.cos(a)), (0.040, 0.050, 0.050), CAST)
        b.lathe((sx * 0.40, y, z), (sx, 0, 0), [(0.0, -0.10), (0.150, -0.10), (0.170, -0.07), (0.170, 0.02), (0.120, 0.05), (0.0, 0.05)], FRAME, segments=22)
        z, y, r = IDLER
        b.tube((sx * 0.38, y, z), (sx * (TRACK_OUT - 0.25), y, z), 0.045, FRAME, sides=12)
        for x in (TRACK_IN + 0.40, TRACK_OUT - 0.40):
            b.lathe((sx * x, y, z), (1, 0, 0), [(0.045, -0.060), (r - 0.04, -0.075), (r, -0.055), (r, 0.055), (r - 0.04, 0.075), (0.045, 0.060)], RUBBER, segments=24)
        b.tube((sx * 0.44, y, z - 0.05), (sx * 0.44, y - 0.02, z - 0.42), 0.032, STEEL, sides=10)


# --- body and cab ----------------------------------------------------------------------------------


def slab(b: Builder, side, half: float, material: str, bevel: float = 0.012):
    """A body part from its outline seen from the side, ((z, y), ...), as wide as twice `half`."""
    b.plate([(-half, y, z) for z, y in side], (1, 0, 0), 2 * half, material, bevel=bevel)


def pane(b: Builder, corners, frame: float = 0.022):
    """Glass between four corners in its rubber, seen from both sides."""
    b.poly(corners, GLASS)
    b.poly([tuple(c - 0.004 * n for c, n in zip(p, _normal(corners))) for p in reversed(corners)], GLASS)
    n = _normal(corners)
    for p, q in zip(corners, corners[1:] + corners[:1]):
        b.beam(p, q, frame, 0.016, VINYL, up=_across(p, q, n))


def _normal(ring):
    a, b_, c = ring[:3]
    u, v = [q - p for p, q in zip(a, b_)], [q - p for p, q in zip(a, c)]
    n = (u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0])
    d = math.sqrt(sum(k * k for k in n))
    return tuple(k / d for k in n)


def _across(p, q, n):
    u = [b_ - a for a, b_ in zip(p, q)]
    return (u[1] * n[2] - u[2] * n[1], u[2] * n[0] - u[0] * n[2], u[0] * n[1] - u[1] * n[0])


BODY, CAB = 0.98, 0.93  # half widths
SILL, ROOF = 1.70, 2.56


def body(b: Builder):
    """The tub between the tracks, the nose over the engine, the deck behind and the cab in between."""
    slab(b, [(-2.02, 0.62), (-1.80, 0.44), (1.62, 0.44), (1.90, 0.62), (1.90, DECK), (-2.02, DECK)], 0.38, FRAME)
    # The nose: a flat bonnet that falls to the front, a brown grille between square lamps in an orange front.
    nose = [(0.62, DECK), (1.98, DECK), (2.06, DECK + 0.10), (2.02, 1.50), (1.92, 1.56), (0.62, SILL - 0.02)]
    slab(b, nose, BODY, ORANGE, bevel=0.020)
    b.beam((0, 1.585, 1.90), (0, SILL + 0.012, 0.66), 0.012, 1.50, WHITE, up=(0, 1, 0.1), bevel=0.004)
    slab(b, [(1.985, DECK + 0.13), (2.060, DECK + 0.13), (2.036, 1.47), (1.985, 1.47)], BODY - 0.10, BROWN, bevel=0.004)
    for k in range(6):
        y = DECK + 0.165 + 0.048 * k
        b.box((0, y, 2.064 - 0.075 * (y - DECK - 0.13)), (0.98, 0.014, 0.022), ALLOY)
    for sx in (-1, 1):
        with b.push((sx * 0.695, DECK + 0.28, 2.052)):
            b.picture(-0.115, -0.085, 0.230, 0.170, 0.030, 0.030, LAMP, ALLOY, margin=0.014, chamfer=0.004)
        b.box((sx * 0.885, DECK + 0.28, 2.060), (0.060, 0.120, 0.030), ORANGE, bevel=0.006)
        for k in range(7):  # louvres in the bonnet's side
            b.box((sx * (BODY + 0.004), 1.30, 1.00 + 0.085 * k), (0.016, 0.200, 0.030), BROWN, bevel=0.003)
    # Behind the cab: a deck of light-alloy plank with drop sides, the tank and the oil cooler under it.
    b.box((0, DECK + 0.045, -1.38), (2 * BODY, 0.090, 1.36), ORANGE, bevel=0.012)
    b.box((0, DECK + 0.097, -1.38), (2 * BODY - 0.06, 0.016, 1.32), ALLOY)
    for sx in (-1, 1):
        b.box((sx * (BODY - 0.018), DECK + 0.235, -1.38), (0.034, 0.270, 1.34), ALLOY, bevel=0.005)
        for z in (-1.98, -1.38, -0.78):
            b.box((sx * (BODY + 0.004), DECK + 0.225, z), (0.022, 0.300, 0.050), CAST, bevel=0.003)
    b.box((0, DECK + 0.235, -2.045), (2 * BODY - 0.08, 0.270, 0.034), ALLOY, bevel=0.005)
    for sx in (-1, 1):
        with b.push((sx * 0.80, DECK + 0.045, -2.066), 180):
            b.picture(-0.075, -0.035, 0.150, 0.070, 0.012, 0.012, TAIL, CAST, margin=0.004, chamfer=0.002)
    b.box((-0.52, DECK + 0.37, -0.94), (0.72, 0.52, 0.46), BROWN, bevel=0.020)  # the oil cooler with its grille
    for k in range(8):
        b.box((-0.52, DECK + 0.17 + 0.055 * k, -1.176), (0.62, 0.016, 0.014), ALLOY)
    b.pipe([(0.62, DECK + 0.10, -0.80), (0.62, 2.02, -0.80), (0.62, 2.16, -0.90)], 0.050, STEEL, sides=12, bend=0.10, steps=3)  # exhaust
    b.lathe((0.62, 1.40, -0.80), (0, 1, 0), [(0.050, 0.0), (0.095, 0.03), (0.095, 0.46), (0.050, 0.50)], STEEL, segments=16)
    # A step to the cab on each side, over the track.
    for sx in (-1, 1):
        b.box((sx * (BODY + 0.14), DECK + 0.02, 0.05), (0.26, 0.030, 0.62), CAST, bevel=0.004)
        b.box((sx * (BODY + 0.02), DECK + 0.02, 0.05), (0.04, 0.060, 0.66), CAST)


def cab(b: Builder):
    """A square cab: white over orange, large panes with a middle post, a flat roof with work lamps and a beacon."""
    z0, z1, top = -0.62, 0.62, ROOF - 0.05
    lean = 0.34  # how far the windscreen's upper edge stands behind its foot
    rear = 0.06
    t = 0.045
    for sx in (-1, 1):
        x = sx * (CAB - t / 2)
        b.box((x, (DECK + SILL) / 2, (z0 + z1) / 2), (t, SILL - DECK, z1 - z0), ORANGE, bevel=0.010)
        b.box((sx * CAB, SILL - 0.022, (z0 + z1) / 2), (0.018, 0.044, z1 - z0 - 0.02), WHITE, bevel=0.003)
        for a, c, w in (((z1 - 0.03, SILL), (z1 - lean, top), 0.070), ((z0 + 0.035, SILL), (z0 + rear + 0.03, top), 0.075), ((z0 + 0.42, SILL), (z0 + 0.42, top), 0.050)):
            b.beam((x, a[1], a[0]), (x, c[1], c[0]), w, t + 0.012, WHITE, up=(0, 0, 1), bevel=0.008)
        for (za, zb), (zc, zd) in (((z0 + 0.445, z1 - 0.070), (z0 + 0.445, z1 - lean - 0.035)), ((z0 + 0.075, z0 + 0.395), (z0 + rear + 0.065, z0 + 0.395))):
            ring = [(x, SILL + 0.010, za), (x, SILL + 0.010, zb), (x, top - 0.030, zd), (x, top - 0.030, zc)]
            pane(b, ring if sx < 0 else ring[::-1])
        # The door: its gap, handle and hinges on the side's front two thirds.
        for z in (z0 + 0.42, z1 - 0.045):
            b.box((sx * (CAB + 0.001), (DECK + SILL) / 2 + 0.02, z), (0.006, SILL - DECK - 0.10, 0.012), VINYL)
        b.box((sx * (CAB + 0.018), SILL - 0.13, z0 + 0.52), (0.030, 0.030, 0.150), ALLOY, bevel=0.006)
        for y in (DECK + 0.16, SILL - 0.12):
            b.tube((sx * (CAB + 0.012), y - 0.045, z1 - 0.030), (sx * (CAB + 0.012), y + 0.045, z1 - 0.030), 0.012, ALLOY, sides=8)
        # Mirrors on long arms: the tracks are a metre wider than the cab.
        b.pipe([(sx * CAB, SILL + 0.10, z1 - 0.02), (sx * (CAB + 0.34), SILL + 0.16, z1 + 0.10), (sx * (CAB + 0.34), SILL + 0.62, z1 + 0.10), (sx * CAB, SILL + 0.60, z1 - 0.20)], 0.011, VINYL, sides=6, bend=0.06, steps=2)
        b.box((sx * (CAB + 0.34), SILL + 0.38, z1 + 0.115), (0.170, 0.300, 0.050), VINYL, bevel=0.016)
        b.box((sx * (CAB + 0.34), SILL + 0.38, z1 + 0.087), (0.145, 0.272, 0.004), "Reflector")
    f = lambda y: z1 - lean * (y - SILL) / (top - SILL)  # noqa: E731
    b.box((0, SILL + 0.005, z1 - 0.015), (2 * CAB - 0.02, 0.050, 0.075), WHITE, bevel=0.008)
    b.beam((0, SILL + 0.02, f(SILL + 0.02)), (0, top, f(top)), 0.040, 0.040, WHITE, up=(0, 0, 1), bevel=0.006)
    for sx in (-1, 1):
        x0, x1 = (0.024, CAB - 0.055) if sx > 0 else (-CAB + 0.055, -0.024)
        y0, y1 = SILL + 0.040, top - 0.030
        pane(b, [(x0, y0, f(y0)), (x1, y0, f(y0)), (x1, y1, f(y1)), (x0, y1, f(y1))])
        w = sx * 0.12  # a wiper on each pane
        b.beam((w, SILL + 0.035, f(SILL + 0.035) + 0.030), (w + sx * 0.34, SILL + 0.30, f(SILL + 0.30) + 0.026), 0.012, 0.008, VINYL, up=(0, 0, 1))
        b.beam((w + sx * 0.10, SILL + 0.155, f(SILL + 0.155) + 0.016), (w + sx * 0.58, SILL + 0.40, f(SILL + 0.40) + 0.016), 0.016, 0.010, VINYL, up=(0, 0, 1))
    y0, y1 = SILL + 0.030, top - 0.030
    g = lambda y: z0 + rear * (y - SILL) / (top - SILL) + 0.02  # noqa: E731
    b.box((0, (DECK + SILL) / 2, z0 + t / 2), (2 * CAB - 0.04, SILL - DECK, t), ORANGE, bevel=0.008)
    pane(b, [(CAB - 0.09, y0, g(y0)), (-CAB + 0.09, y0, g(y0)), (-CAB + 0.09, y1, g(y1)), (CAB - 0.09, y1, g(y1))])
    # The roof, its lining, the lamps on it.
    b.box((0, ROOF, (z0 + z1 - lean) / 2 + 0.045), (2 * CAB + 0.07, 0.100, z1 - lean - z0 + 0.21), WHITE, bevel=0.030)
    b.box((0, ROOF - 0.056, (z0 + z1 - lean) / 2 + 0.02), (2 * CAB - 0.10, 0.012, z1 - lean - z0 - 0.02), VINYL)
    front = z1 - lean + 0.10
    for x in (-0.68, -0.30, 0.30, 0.68):
        b.box((x, ROOF + 0.115, front - 0.06), (0.200, 0.130, 0.090), VINYL, bevel=0.016)
        with b.push((x, ROOF + 0.115, front - 0.015)):
            b.picture(-0.085, -0.050, 0.170, 0.100, 0.012, 0.012, LAMP, ALLOY, margin=0.006, chamfer=0.003)
        b.box((x, ROOF + 0.050, front - 0.06), (0.030, 0.030, 0.030), ALLOY)
    b.lathe((0.0, ROOF + 0.048, z0 + 0.42), (0, 1, 0), [(0.0, 0.0), (0.085, 0.0), (0.085, 0.030), (0.070, 0.034), (0.066, 0.150), (0.050, 0.172), (0.0, 0.178)], [VINYL, VINYL, VINYL, ORANGE, ORANGE, ORANGE], segments=20)
    for x in (-0.66, 0.66):  # two lamps that light the tiller
        b.box((x, ROOF + 0.105, z0 + 0.075), (0.170, 0.110, 0.080), VINYL, bevel=0.014)
        with b.push((x, ROOF + 0.105, z0 + 0.034), 180):
            b.picture(-0.070, -0.042, 0.140, 0.084, 0.012, 0.012, LAMP, ALLOY, margin=0.006, chamfer=0.003)
    inside(b, z0, z1)


def inside(b: Builder, z0: float, z1: float):
    """What one sees through the panes: floor, two seats, the desk with its console, two steering levers and the joystick for blade and tiller."""
    b.box((0, DECK + 0.02, 0), (2 * CAB - 0.10, 0.030, z1 - z0 - 0.09), RUBBER)
    b.box((0, SILL - 0.12, z1 - 0.18), (2 * CAB - 0.12, 0.20, 0.24), BROWN, bevel=0.020)
    with b.push_axes((-0.36, SILL + 0.003, z1 - 0.235), (-1, 0, 0), (0, 0.40, 0.90)):
        b.picture(-0.12, -0.075, 0.24, 0.15, 0.012, 0.012, "TrimModern:console", VINYL, margin=0.010, chamfer=0.002)
    for x in (-0.42, 0.42):
        b.box((x, DECK + 0.17, -0.18), (0.36, 0.26, 0.34), FRAME, bevel=0.010)
        b.box((x, DECK + 0.355, -0.16), (0.50, 0.12, 0.48), VINYL, bevel=0.040)
        with b.push_axes((x, DECK + 0.70, -0.42), (1, 0, 0), (0, 1, -0.16)):
            b.box((0, 0, 0), (0.48, 0.62, 0.11), VINYL, bevel=0.036)
    for x in (-0.54, -0.30):
        b.pipe([(x, DECK + 0.05, 0.22), (x, DECK + 0.62, 0.16), (x, DECK + 0.70, 0.10)], 0.012, ALLOY, sides=6, bend=0.05, steps=2)
        b.lathe((x, DECK + 0.70, 0.10), (0, 0.8, -0.6), [(0.0, -0.01), (0.022, 0.0), (0.024, 0.06), (0.018, 0.10), (0.0, 0.11)], VINYL, segments=10)
    b.box((0.0, DECK + 0.42, -0.06), (0.17, 0.10, 0.42), BROWN, bevel=0.012)
    b.tube((0.0, DECK + 0.47, 0.06), (0.0, DECK + 0.60, 0.08), 0.010, ALLOY, sides=6)
    b.lathe((0.0, DECK + 0.60, 0.08), (0, 1, 0.1), [(0.0, 0.0), (0.024, 0.004), (0.026, 0.06), (0.0, 0.07)], VINYL, segments=10)


def ram(b: Builder, a, c, bore: float = 0.045, rod: float = 0.022, share: float = 0.58):
    """A hydraulic ram between two pins: barrel, gland, bright rod, and its two eyes."""
    at = lambda t: tuple(p + (q - p) * t for p, q in zip(a, c))  # noqa: E731
    b.tube(a, at(share), bore, FRAME, sides=14)
    b.tube(at(share - 0.02), at(share + 0.03), bore + 0.008, CAST, sides=14)
    b.tube(at(share), c, rod, ALLOY, sides=10)
    for p in (a, c):
        b.tube((p[0] - 0.050, p[1], p[2]), (p[0] + 0.050, p[1], p[2]), 0.032, CAST, sides=12)


def hitches(b: Builder):
    """What stays on the machine when its tools are off: the ears for blade and tiller and the hose couplings beside them."""
    for sx in (-1, 1):
        for y, z, dz in ((BLADE_JOINT, 1.80, BLADE_AT), (TILLER_JOINT, -1.95, TILLER_AT)):
            for off in (-0.045, 0.045):
                b.beam((sx * 0.30 + off, y, z), (sx * 0.30 + off, y, dz), 0.140, 0.022, FRAME, up=(0, 1, 0), bevel=0.004)
    for k in range(4):
        x = -0.12 + 0.08 * k
        b.lathe((x, 0.86, 1.900), (0, 0, 1), [(0.0, 0.0), (0.020, 0.0), (0.024, 0.012), (0.024, 0.045), (0.016, 0.050), (0.0, 0.050)], ALLOY, segments=10)
        b.lathe((x, 0.80, -2.020), (0, 0, -1), [(0.0, 0.0), (0.020, 0.0), (0.024, 0.012), (0.024, 0.045), (0.016, 0.050), (0.0, 0.050)], ALLOY, segments=10)


def machine(b: Builder, snow: float = 0.0):
    tracks(b, snow)
    running_gear(b)
    body(b)
    cab(b)
    hitches(b)
    if snow:
        slope.snow_pad(b, -CAB + 0.02, CAB - 0.02, -0.60, 0.14, ROOF + 0.052, snow, 3.0)
        slope.snow_pad(b, -0.10, BODY - 0.06, -2.00, -1.22, DECK + 0.106, snow * 1.4, 5.0)
        slope.snow_pad(b, -BODY + 0.06, 0.40, -2.00, -1.24, DECK + 0.106, snow * 1.2, 6.0)
        for sx in (-1, 1):
            slope.snow_pad(b, sx * (BODY + 0.14) - 0.12, sx * (BODY + 0.14) + 0.12, -0.24, 0.34, DECK + 0.036, snow * 0.7, 8.0 + sx)


# --- the blade -------------------------------------------------------------------------------------


def blade(b: Builder, snow: float = 0.0):
    """A blade that lifts, tilts and swings, with two wings that turn forward: a curved mouldboard with a steel edge below, on a pushing frame.
    The pivot is on the ground under the joint at BLADE_JOINT; the blade is down."""
    j = BLADE_JOINT
    face = 1.02  # where the mouldboard stands before the joint
    # The curve of the mouldboard: hollow to the front, its upper edge rolled forward.
    curve = [(0.055, 0.045), (0.010, 0.140), (-0.045, 0.290), (-0.062, 0.450), (-0.040, 0.610), (0.012, 0.740), (0.075, 0.830)]

    def board(x0: float, x1: float, place):
        t = 0.018
        rows = [[place(x, y, z) for z, y in curve] for x in (x0, x1)]
        back = [[place(x, y, z - t) for z, y in curve] for x in (x0, x1)]
        rings = [rows[0] + back[0][::-1], rows[1] + back[1][::-1]]
        verts = [[b.bm.verts.new(to_blender(b.world(p))) for p in ring] for ring in rings]
        n, m = len(verts[0]), len(curve)
        faces = [b.bm.faces.new([verts[0][k], verts[0][(k + 1) % n], verts[1][(k + 1) % n], verts[1][k]]) for k in range(n)]
        for ring in verts:
            faces += [b.bm.faces.new([ring[k], ring[k + 1], ring[n - 2 - k], ring[n - 1 - k]]) for k in range(m - 1)]
        b._paint(faces, FRAME)
        import bmesh

        bmesh.ops.recalc_face_normals(b.bm, faces=faces)
        b.beam(place(x0, 0.055, 0.062), place(x1, 0.055, 0.062), 0.110, 0.016, STEEL, up=(0, 1, 0.25), bevel=0.003)  # the edge that wears
        for k in range(2):
            y, z = (0.250, -0.100) if k == 0 else (0.620, -0.085)
            b.beam(place(x0 + 0.01, y, z), place(x1 - 0.01, y, z), 0.090, 0.070, FRAME, up=(0, 1, 0), bevel=0.006)

    board(-BLADE_HALF, BLADE_HALF, lambda x, y, z: (x, y, face + z))
    a = math.radians(24)
    for sx in (-1, 1):
        def wing(x, y, z, sx=sx):
            u = x - BLADE_HALF
            return sx * (BLADE_HALF + u * math.cos(a) - z * math.sin(a)), y, face + u * math.sin(a) + z * math.cos(a)

        board(BLADE_HALF + 0.002, BLADE_HALF + BLADE_WING, wing)
        for (za, ya), (zc, yc) in zip(curve, curve[1:]):  # the hinge follows the curve just behind the plates and closes the slit between them
            b.tube((sx * BLADE_HALF, ya, face + za - 0.026), (sx * BLADE_HALF, yc, face + zc - 0.026), 0.034, FRAME, sides=10)
        end = wing(BLADE_HALF + 0.24, 0.44, -0.265)  # the ram stays behind the blade and pushes a lug on the wing's back
        b.beam(wing(BLADE_HALF + 0.24, 0.44, -0.070), end, 0.110, 0.030, FRAME, up=(0, 1, 0), bevel=0.004)
        ram(b, (sx * 0.56, 0.44, face - 0.235), end, bore=0.036, rod=0.018)
        b.box((sx * 0.56, 0.44, face - 0.155), (0.060, 0.110, 0.170), FRAME, bevel=0.005)
        # A plate at the wing's end, taller than the blade, so the driver sees where it is.
        tip = wing(BLADE_HALF + BLADE_WING - 0.02, 0.0, -0.02)
        b.tube((tip[0], 0.80, tip[2]), (tip[0], 1.18, tip[2]), 0.010, ORANGE, sides=6)
        b.lathe((tip[0], 1.18, tip[2]), (0, 1, 0), [(0.0, -0.02), (0.022, -0.012), (0.026, 0.008), (0.018, 0.026), (0.0, 0.032)], ORANGE, segments=10)
    # The pushing frame: two arms from the ears to a cross-beam, the turntable on it, rams for lift, tilt and swing.
    for sx in (-1, 1):
        b.beam((sx * 0.30, j, 0.0), (sx * 0.34, 0.36, 0.66), 0.120, 0.080, FRAME, up=(0, 1, 0), bevel=0.008)
        b.tube((sx * 0.30 - 0.075, j, 0.0), (sx * 0.30 + 0.075, j, 0.0), 0.034, CAST, sides=14)
        ram(b, (sx * 0.17, 0.92, 0.02), (sx * 0.26, 0.46, 0.60), bore=0.044)
        ram(b, (sx * 0.34, 0.40, 0.52), (sx * 0.80, 0.42, face - 0.150), bore=0.036, rod=0.018)
    b.box((0, 0.37, 0.68), (0.92, 0.150, 0.130), FRAME, bevel=0.010)
    b.lathe((0, 0.30, 0.78), (0, 1, 0), [(0.0, 0.0), (0.140, 0.0), (0.140, 0.050), (0.090, 0.060), (0.090, 0.170), (0.140, 0.180), (0.140, 0.230), (0.0, 0.230)], CAST, segments=22)
    b.box((0, 0.42, 0.875), (0.40, 0.36, 0.060), FRAME, bevel=0.008)
    ram(b, (0.0, 0.62, 0.70), (0.0, 0.66, face - 0.130), bore=0.034, rod=0.018)
    for k, x in enumerate((-0.12, -0.04, 0.04, 0.12)):  # hoses with a slack loop, so the blade can move
        b.pipe([(x, 0.86, -0.02), (x * 1.2, 0.99 + 0.03 * (k % 2), 0.22), (x * 1.8, 0.70, 0.50), (x * 2.6, 0.52, face - 0.17)], 0.011, RUBBER, sides=6, bend=0.12, steps=3)
    if snow:
        rng = random.Random(3)
        slope.snow_heap(b, 0.15, face + 0.42, 1.55, 0.42, 0.40, 3.0, below=0.02, rings=10, sides=30)
        slope.snow_clods(b, rng, 0.0, face + 0.85, 1.4, 12, 0.070)
        slope.snow_line(b, (-BLADE_HALF + 0.1, 0.832, face + 0.055), (BLADE_HALF - 0.1, 0.832, face + 0.055), 0.036, 0.022, 5.0)


# --- the tiller ------------------------------------------------------------------------------------


def tiller(b: Builder, snow: float = 0.0):
    """A shaft with hundreds of teeth under a hood, driven by a hydraulic motor at each end, then an apron that presses the snow down and a comb that leaves the ribs.
    The pivot is on the ground under the joint at TILLER_JOINT; behind the machine is -Z; the tiller is down."""
    j, half = TILLER_JOINT, TILLER_HALF
    axis = (0.225, -1.02)  # the shaft: height, distance behind the joint
    # Two shafts with a coupling between them, after the patent; the teeth stand in a double screw that carries the snow towards the middle.
    r = 0.075
    for sx in (-1, 1):
        b.tube((sx * 0.035, *axis), (sx * (half - 0.075), *axis), r, STEEL, sides=16)
        count = 44
        for k in range(count):
            x = sx * (0.10 + (half - 0.22) * k / (count - 1))
            for turn in (0, 1):
                a = math.radians(k * 41 + 180 * turn) * sx
                c, s = math.cos(a), math.sin(a)
                b.beam((x, axis[0] + (r - 0.01) * s, axis[1] + (r - 0.01) * c), (x + sx * 0.012, axis[0] + 0.205 * s, axis[1] + 0.205 * c), 0.050, 0.010, CAST, up=(0.25, c, -s))
    b.lathe((0, *axis), (1, 0, 0), [(0.0, -0.050), (0.095, -0.050), (0.095, 0.050), (0.0, 0.050)], RUBBER, segments=16)
    # The hood over the shaft: a bent plate, open below and to the front, stiffened by ribs.
    arch = [(axis[1] + 0.300 * math.cos(math.radians(d)), axis[0] + 0.300 * math.sin(math.radians(d))) for d in range(28, 208, 18)]
    t = 0.010
    strip = arch + [(axis[1] + (0.300 - t) * math.cos(math.radians(d)), axis[0] + (0.300 - t) * math.sin(math.radians(d))) for d in reversed(range(28, 208, 18))]
    n, m = len(strip), len(arch)
    ends = [[b.bm.verts.new(to_blender(b.world((x, y, z)))) for z, y in strip] for x in (-half, half)]
    faces = [b.bm.faces.new([ends[0][k], ends[0][(k + 1) % n], ends[1][(k + 1) % n], ends[1][k]]) for k in range(n)]
    for end in ends:
        faces += [b.bm.faces.new([end[k], end[k + 1], end[n - 2 - k], end[n - 1 - k]]) for k in range(m - 1)]
    b._paint(faces, ORANGE)
    import bmesh

    bmesh.ops.recalc_face_normals(b.bm, faces=faces)
    for k in range(9):
        x = -half + 0.06 + (2 * half - 0.12) * k / 8
        ribs = [(x - 0.005, y + (y - axis[0]) * 0.10, z + (z - axis[1]) * 0.10) for z, y in arch] + [(x - 0.005, y, z) for z, y in reversed(arch)]
        for q in range(m - 1):
            b.plate([ribs[q], ribs[q + 1], ribs[len(ribs) - 2 - q], ribs[len(ribs) - 1 - q]], (1, 0, 0), 0.010, FRAME)
    # The side plates with their slanting wings that gather the snow in, and a motor on each.
    for sx in (-1, 1):
        outline = [(axis[1] + 0.40, 0.055), (axis[1] - 0.30, 0.040), (axis[1] - 0.33, 0.30), (axis[1] - 0.05, 0.540), (axis[1] + 0.20, 0.500), (axis[1] + 0.42, 0.300)]
        b.plate([(sx * (half + 0.004), y, z) for z, y in outline], (sx, 0, 0), 0.012, FRAME, bevel=0.0)
        b.plate([(sx * (half + 0.012), 0.050, axis[1] + 0.40), (sx * (half + 0.012), 0.300, axis[1] + 0.42), (sx * (half + 0.200), 0.300, axis[1] + 0.62), (sx * (half + 0.200), 0.050, axis[1] + 0.62)], (sx * 0.7, 0, -0.7), 0.012, FRAME)
        b.lathe((sx * (half + 0.012), *axis), (sx, 0, 0), [(0.0, 0.0), (0.135, 0.0), (0.135, 0.022), (0.092, 0.030), (0.092, 0.140), (0.070, 0.165), (0.0, 0.165)], CAST, segments=20)
        b.box((sx * (half + 0.105), axis[0] + 0.115, axis[1] + 0.02), (0.090, 0.080, 0.120), CAST, bevel=0.010)
        for k in (-1, 1):
            b.pipe([(sx * (half + 0.105), axis[0] + 0.150, axis[1] + 0.02 + 0.035 * k), (sx * (half + 0.090), 0.640, axis[1] + 0.05 * k), (sx * (half - 0.35), 0.745, axis[1] + 0.12 + 0.045 * k), (sx * 0.40, 0.760, axis[1] + 0.20 + 0.045 * k), (sx * 0.16, 0.86, -0.30), (sx * (0.07 + 0.025 * k), 0.81, -0.02)], 0.0135, RUBBER, sides=6, bend=0.14, steps=3)
    # Behind the hood the apron of flexible plastic lies on the snow and presses it; the comb at its end leaves the ribs.
    back = axis[1] - 0.292
    run = [(back + 0.02, 0.150), (back - 0.12, 0.085), (back - 0.30, 0.036), (back - 0.46, 0.022), (back - 0.56, 0.030)]
    piece = (2 * half + 0.24) / 3
    for k in range(3):  # three pieces side by side, so that it follows the ground
        x0 = -half - 0.12 + piece * k + 0.006
        x1 = x0 + piece - 0.012
        ring = [(z, y) for z, y in run] + [(z, y - 0.011) for z, y in reversed(run)]
        ends = [[b.bm.verts.new(to_blender(b.world((x, y, z)))) for z, y in ring] for x in (x0, x1)]
        c, m = len(ring), len(run)
        faces = [b.bm.faces.new([ends[0][i], ends[0][(i + 1) % c], ends[1][(i + 1) % c], ends[1][i]]) for i in range(c)]
        for end in ends:
            faces += [b.bm.faces.new([end[i], end[i + 1], end[c - 2 - i], end[c - 1 - i]]) for i in range(m - 1)]
        b._paint(faces, ORANGE)
        bmesh.ops.recalc_face_normals(b.bm, faces=faces)
        teeth = round((x1 - x0) / 0.046)
        for i in range(teeth):
            x = x0 + (x1 - x0) * (i + 0.5) / teeth
            b.beam((x, 0.024, back - 0.545), (x, 0.004, back - 0.625), 0.024, 0.020, ORANGE, up=(0, 1, 0))
        for i in range(4):  # flat springs on top press it down
            x = x0 + piece * (i + 0.5) / 4
            b.beam((x, 0.170, back + 0.015), (x, 0.062, back - 0.250), 0.045, 0.008, STEEL, up=(1, 0, 0))
        b.beam((x0 + 0.01, 0.166, back + 0.010), (x1 - 0.01, 0.166, back + 0.010), 0.050, 0.020, STEEL, up=(0, 1, 0.5))
    # The carrying frame: a tube along the whole tiller, two arms to the machine, the lifting rams, a hinge in the middle that lets it lie on the slope.
    y, z = 0.640, axis[1] + 0.06
    b.tube((-half + 0.25, y, z), (half - 0.25, y, z), 0.060, FRAME, sides=16)
    for x in (-1.45, -0.62, 0.62, 1.45):
        b.plate([(x - 0.010, y + 0.075, z + 0.06), (x - 0.010, y + 0.075, z - 0.06), (x - 0.010, 0.505, z - 0.13), (x - 0.010, 0.505, z + 0.13)], (1, 0, 0), 0.020, FRAME)
    b.box((0, y + 0.02, z + 0.115), (0.62, 0.180, 0.100), FRAME, bevel=0.010)
    b.lathe((0, y + 0.02, z + 0.13), (0, 0, 1), [(0.0, 0.0), (0.085, 0.0), (0.085, 0.090), (0.055, 0.100), (0.0, 0.100)], CAST, segments=18)
    b.box((0, y + 0.03, z + 0.235), (0.74, 0.130, 0.080), FRAME, bevel=0.008)
    for sx in (-1, 1):
        b.beam((sx * 0.30, j, 0.0), (sx * 0.30, y + 0.03, z + 0.25), 0.120, 0.060, FRAME, up=(0, 1, 0), bevel=0.008)
        b.tube((sx * 0.30 - 0.075, j, 0.0), (sx * 0.30 + 0.075, j, 0.0), 0.034, CAST, sides=14)
        ram(b, (sx * 0.17, 0.60, 0.06), (sx * 0.24, y + 0.02, z + 0.29), bore=0.042)
    if snow:
        for k in range(4):
            x0 = -half + 0.10 + k * (2 * half - 0.2) / 4
            slope.snow_pad(b, x0, x0 + (2 * half - 0.2) / 4 - 0.05, axis[1] - 0.10, axis[1] + 0.12, axis[0] + 0.300, snow, 4.0 + k)
        slope.snow_clods(b, random.Random(9), 0.0, back - 0.30, 1.9, 14, 0.030)
