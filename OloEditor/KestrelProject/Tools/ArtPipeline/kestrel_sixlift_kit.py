"""The detachable chairlift for six of about 1993 (#2353): its chair, and the round hall over the machinery it shares with the fast chairlift for four
(kestrel_fastlift_kit.py, built with the measures of fast_six_numbers.py). The design is our own (D-009). Frames: Assets/Models/Lifts/README.md.
"""

from __future__ import annotations

import math

import fast_six_numbers as q
import kestrel_alpine_kit as kit
import kestrel_fastlift_kit as fast
import kestrel_lift_kit as lift
import kestrel_nineties_sheets  # noqa: F401  (adds TrimNineties)
import kestrel_slope_kit as slope
from kestrel_art import SHEET_METRES, Builder, to_blender
from kestrel_snow import smooth01, wild

TURQUOISE, WHITE, RASPBERRY, CUSHION, ROOF, TINT = (f"TrimNineties:{n}" for n in ("turquoise", "white", "raspberry", "cushion", "roof", "darkGlass"))
GALV, CAST, VINYL, PANEL = "TrimNineties:zinc", fast.CAST, fast.VINYL, fast.PANEL
ROPE = q.ROPE


def dressed():
    """The shared parts with this lift's measures and colours."""
    return fast.measured(q, ORANGE=TURQUOISE, BROWN=ROOF, GALV=GALV, ZINC=GALV, TYRE_SIDES=14)  # rounder is not to be seen up under the hall


# --- the chair -------------------------------------------------------------------------------------

BAR_UP = 99.0


def place(b: Builder, x: float):
    """One guest's upholstery: seat and back in one run, thick and round at its edges, so that a seam lies between two guests."""
    s = q.SEAT
    run = [(-0.135, s - 0.055), (-0.150, s - 0.020), (-0.120, s + 0.004), (0.040, s), (0.200, s - 0.010), (0.300, s + 0.006), (0.350, s + 0.070), (0.385, s + 0.210), (0.410, s + 0.390), (0.424, s + 0.455), (0.446, s + 0.470), (0.470, s + 0.450)]
    half, across = 0.252, (-1.0, -0.94, -0.78, -0.40, 0.0, 0.40, 0.78, 0.94, 1.0)
    rings = []
    for k, (z, y) in enumerate(run):
        (z0, y0), (z1, y1) = run[max(0, k - 1)], run[min(len(run) - 1, k + 1)]
        d = math.hypot(z1 - z0, y1 - y0)
        nz, ny = -(y1 - y0) / d, (z1 - z0) / d  # towards the guest
        puff = [-0.030 * abs(u) ** 7 - 0.010 * (1 - abs(u)) ** 2 for u in across]
        thick = 0.045 if 0 < k < len(run) - 1 else 0.020
        rings.append([(x + half * u, y + ny * p, z + nz * p) for u, p in zip(across, puff)] + [(x + half * u, y - ny * thick, z - nz * thick) for u in reversed(across)])
    lift._loft(b, rings, CUSHION)
    n = len(across)
    for f in list(b.bm.faces)[-2:]:  # its two ends are bent strips: one flat face each would lie wrong
        ring = list(f.verts)
        b.bm.faces.remove(f)
        b._paint([b.bm.faces.new([ring[k], ring[k + 1], ring[2 * n - 2 - k], ring[2 * n - 1 - k]]) for k in range(n - 1)], CUSHION)


def frame(b: Builder):
    """A thick tube each side, from the joint in the middle out over the guests and down in one wide bend, round under the seat and forward; a beam under the
    bench; the joint that lets the chair hang plumb."""
    f, s, top = q.FRAME, q.SEAT, q.TOP
    for sx in (-1, 1):
        b.pipe([(sx * 0.20, top + 0.010, 0.050), (sx * f, top - 0.110, 0.060), (sx * f, s + 0.30, 0.430), (sx * f, s - 0.075, 0.400), (sx * f, s - 0.075, -0.090)], 0.0320, GALV, sides=12, bend=0.34, steps=6)
        b.lathe((sx * f, s - 0.075, -0.088), (0, 0, -1), [(0.033, -0.010), (0.034, 0.006), (0.026, 0.014), (0.0, 0.016)], VINYL, segments=12)
        # What one holds on to beside the outer guests: a bow with a pad.
        b.pipe([(sx * f, s + 0.330, 0.400), (sx * (f - 0.012), s + 0.285, 0.02), (sx * f, s - 0.060, -0.040)], 0.0170, GALV, sides=8, bend=0.13, steps=4)
        b.tube((sx * (f - 0.002), s + 0.320, 0.315), (sx * (f - 0.010), s + 0.294, 0.120), 0.0250, VINYL, sides=10)
    b.box((0, s - 0.105, 0.215), (2 * f, 0.070, 0.090), GALV, bevel=0.014)  # the beam
    b.tube((-f, s - 0.078, -0.060), (f, s - 0.078, -0.060), 0.0190, GALV, sides=10, caps=False)
    b.tube((-f, s + 0.310, 0.462), (f, s + 0.310, 0.462), 0.0190, GALV, sides=10, caps=False)
    for x in (-1.275, -0.510, 0.510, 1.275):  # brackets from the beam round to the back rail
        b.pipe([(x, s - 0.100, -0.050), (x, s - 0.094, 0.445), (x, s + 0.310, 0.478)], 0.0120, GALV, sides=6, bend=0.10, steps=3)
    # The joint: two plates with bolts, the head of the frame between them.
    b.box((0, top + 0.004, 0.050), (0.62, 0.105, 0.072), GALV, bevel=0.012)
    for sz in (-1, 1):
        b.plate([(sz * -0.27, top - 0.075, 0.050 + sz * 0.040), (sz * 0.27, top - 0.075, 0.050 + sz * 0.040), (sz * 0.27, top + 0.050, 0.050 + sz * 0.040), (sz * 0.12, top + 0.120, 0.050 + sz * 0.040), (sz * -0.12, top + 0.120, 0.050 + sz * 0.040), (sz * -0.27, top + 0.050, 0.050 + sz * 0.040)], (0, 0, sz), 0.012, GALV)
        for x in (-0.22, 0.0, 0.22):
            b.tube((x, top + 0.008, 0.050 + sz * 0.040), (x, top + 0.008, 0.050 + sz * 0.064), 0.017, CAST, sides=6)
    # Hanger: out from the grip past the wheels of the towers, then back under the rope.
    b.pipe([(-0.085, -0.110, 0), (-0.560, -0.110, 0), (-0.585, -0.66, 0.010), (0.0, -0.98, 0.045), (0.0, top + 0.05, 0.050)], 0.0380, GALV, sides=14, bend=0.24, steps=6)
    b.box((-0.095, -0.090, 0), (0.090, 0.100, 0.110), CAST, bevel=0.012)
    # The number hangs under the joint. **Blank on purpose**: no two chairs may carry the same number.
    for yaw in (0, 180):
        with b.push((0, top - 0.195, 0.050), yaw):
            b.picture(-0.085, -0.085, 0.170, 0.170, 0.012, 0.010, "TrimModern:chairNumber", GALV, margin=0.005, chamfer=0.002)
    b.box((0, top - 0.079, 0.050), (0.05, 0.053, 0.012), GALV)


def bar(b: Builder, up: float = 0.0):
    """The safety bar over all six, with three legs that fork into a footrest for two each, turned `up` degrees about its joints at the frame."""
    f, s = q.FRAME - 0.062, q.SEAT
    p = lambda x, y, z: (x, *fast.turned((y, z), q.BAR_PIVOT, up))  # noqa: E731
    lap = s + 0.405
    b.pipe([p(-f, *q.BAR_PIVOT), p(-f + 0.02, lap, -0.260), p(f - 0.02, lap, -0.260), p(f, *q.BAR_PIVOT)], 0.0200, GALV, sides=10, bend=0.20, steps=5)
    for x in (-1.02, 0.0, 1.02):
        b.tube(p(x - 0.36, lap, -0.260), p(x + 0.36, lap, -0.260), 0.0290, VINYL, sides=10)
        b.pipe([p(x, lap, -0.260), p(x, s - 0.10, -0.330), p(x, s - 0.300, -0.375)], 0.0160, GALV, sides=8, bend=0.05, steps=2)
        for sx in (-1, 1):  # the fork
            b.pipe([p(x, s - 0.250, -0.364), p(x + sx * 0.10, s - 0.360, -0.390), p(x + sx * 0.235, s - 0.440, -0.405)], 0.0130, GALV, sides=8, bend=0.08, steps=3)
            b.tube(p(x + sx * 0.075, s - 0.445, -0.405), p(x + sx * 0.405, s - 0.445, -0.405), 0.0210, VINYL, sides=8)
    y, z = q.BAR_PIVOT
    for sx in (-1, 1):  # joints: a lug on the frame's tube, a disc
        b.beam((sx * (f + 0.012), y, z + 0.005), (sx * q.FRAME, y - 0.02, 0.290), 0.060, 0.020, CAST, up=(1, 0, 0), bevel=0.004)
        b.lathe((sx * (f - 0.026), y, z), (sx, 0, 0), [(0.0, 0.0), (0.036, 0.0), (0.040, 0.006), (0.040, 0.040), (0.0, 0.044)], CAST, segments=16)


def chair(b: Builder, bar_up: bool = False, snow: float = 0.0):
    with dressed():
        fast.grip(b)
    frame(b)
    for x in q.PLACES:
        place(b, x)
    bar(b, BAR_UP if bar_up else 0.0)
    if snow:
        for k, x in enumerate(q.PLACES):
            slope.snow_pad(b, x - 0.225, x + 0.225, -0.10, 0.30, q.SEAT - 0.006, snow * (0.8 + 0.3 * (k * 7 % 3) / 2), 3.0 + k, n=4)
        for sx in (-1, 1):
            slope.snow_line(b, (sx * 0.34, q.TOP + 0.026, 0.052), (sx * 1.20, q.TOP - 0.052, 0.058), 0.044, 0.034, 9.0 + sx)


# --- the hall --------------------------------------------------------------------------------------

# Its section, half: (from the middle, over the rope), from the foot of the belly to the ridge.
BELLY = ((3.72, 0.02), (3.93, 0.055), (4.08, 0.14), (4.17, 0.27), (4.21, 0.43), (4.22, 0.60))
STRIPE = ((4.22, 0.60), (4.215, 0.70))
GLASS = ((4.205, 0.74), (4.15, 1.05), (4.06, 1.36))
VAULT = ((4.13, 1.42), (3.96, 1.60), (3.64, 1.80), (3.20, 1.98), (2.60, 2.15), (1.80, 2.30), (0.90, 2.385), (0.0, 2.41))
LINING = ((3.72, 0.02), (3.98, 0.20), (4.08, 0.45), (4.09, 0.75), (3.98, 1.33))
WINDOW = 1.46  # from bar to bar


def plan(z1: float | None = None, steps: int = 24):
    """The hall seen from above: (axis x, axis z, outward x, outward z). Down +X from the line, in half a circle round the end, and up -X."""
    z1 = q.COUPLE_TO if z1 is None else z1
    n = round((z1 - q.ROUND) / WINDOW)
    zs = [z1 + (q.ROUND - z1) * k / n for k in range(n + 1)]
    out = [(0.0, z, 1.0, 0.0) for z in zs]
    out += [(0.0, q.ROUND, math.cos(math.pi * k / steps), -math.sin(math.pi * k / steps)) for k in range(1, steps)]
    return out + [(0.0, z, -1.0, 0.0) for z in reversed(zs)]


def at(p, out: float, y: float):
    x, z, nx, nz = p
    return x + nx * out, ROPE + y, z + nz * out


def skin(b: Builder, section, material: str, inwards: bool = False, spread=(0.04, 0.96)):
    """One material of the hall: `section` led round the plan, smooth, its sheet lying lengthways."""
    line = plan()
    rows = [[b.bm.verts.new(to_blender(b.world(at(p, o, y)))) for o, y in section] for p in line]
    high = [0.0]
    for a, c in zip(section, section[1:]):
        high.append(high[-1] + math.dist(a, c))
    _, v0, _, v1 = b._band_rect(material)
    wide = max(o for o, _ in section)
    along, faces = 0.0, []
    for i, (p, r) in enumerate(zip(line, line[1:])):
        step = math.dist(at(p, wide, 0), at(r, wide, 0)) / SHEET_METRES
        for k in range(len(section) - 1):
            ring = [(rows[i][k], along, k), (rows[i + 1][k], along + step, k), (rows[i + 1][k + 1], along + step, k + 1), (rows[i][k + 1], along, k + 1)]
            kept = []
            for item in ring:  # at the ridge the half circle's corners fall together
                if all((item[0].co - other[0].co).length > 1e-6 for other in kept):
                    kept.append(item)
            if len(kept) < 3:
                continue
            f = b.bm.faces.new([v for v, _, _ in kept])
            b._paint([f], material, True)
            low, top = spread
            b._set_uv(f, {v: (u, v0 + (v1 - v0) * (low + (top - low) * high[m] / high[-1])) for v, u, m in kept})
            f.normal_update()
            o0, y0 = section[k]
            o1, y1 = section[k + 1]
            nx, nz = p[2] + r[2], p[3] + r[3]
            d = math.hypot(nx, nz)
            want = to_blender(b.world((nx / d * (y1 - y0), o0 - o1, nz / d * (y1 - y0)))) - to_blender(b.world((0, 0, 0)))
            if (f.normal.dot(want) < 0) != inwards:
                f.normal_flip()
            faces.append(f)
        along += step
    return faces


def rib(b: Builder, p, section, out: float, wide: float, thick: float, material: str):
    """A bar up the hall's skin at one place of the plan."""
    for (oa, ya), (oc, yc) in zip(section, section[1:]):
        b.beam(at(p, oa + out, ya), at(p, oc + out, yc), wide, thick, material, up=(p[2] * (yc - ya), oa - oc, p[3] * (yc - ya)))

def seam(b: Builder, p, section):
    """A standing seam of the roof's sheets: two sides and a narrow top."""
    tx, tz = -p[3], p[2]
    up = 0.030

    def point(o, y, side, high):
        x, h, z = at(p, o, y + high)
        return x + tx * side, h, z + tz * side

    for (oa, ya), (oc, yc) in zip(section, section[1:]):
        for s0, h0, s1, h1 in ((0.012, 0.0, 0.012, up), (0.012, up, -0.012, up), (-0.012, up, -0.012, 0.0)):
            b.poly([point(oa, ya, s0, h0), point(oa, ya, s1, h1), point(oc, yc, s1, h1), point(oc, yc, s0, h0)], ROOF)


def edge(b: Builder, out: float, y: float, radius: float, material: str):
    """A round profile along the whole hall."""
    line = plan()
    straight = [k for k, p in enumerate(line) if abs(p[2]) > 0.999]
    keep = {0, len(line) - 1, *(k for k in straight if k - 1 not in straight or k + 1 not in straight)}
    b.pipe([at(p, out, y) for k, p in enumerate(line) if k in keep or k not in straight], radius, material, sides=6)


def hall(b: Builder):
    """One skin like a hull: a turquoise belly that draws in under itself, a raspberry line, a band of dark glass, a vaulted roof; round at its end, glazed towards the line."""
    skin(b, BELLY, TURQUOISE)
    skin(b, STRIPE, RASPBERRY)
    skin(b, (STRIPE[-1], GLASS[0]), GALV)
    skin(b, GLASS, TINT)
    skin(b, (GLASS[-1], (4.13, 1.375), VAULT[0]), GALV)
    skin(b, VAULT, ROOF)
    skin(b, LINING, WHITE, inwards=True)
    edge(b, 3.72, 0.012, 0.030, GALV)
    edge(b, 4.225, 0.72, 0.022, GALV)
    edge(b, 4.135, 1.405, 0.040, GALV)
    line = plan()
    straight = [p for p in line if abs(p[2]) > 0.999]
    for k, p in enumerate(line):
        if p in straight or k % 4 == 0:
            rib(b, p, GLASS, 0.006, 0.050, 0.030, GALV)
            seam(b, p, VAULT[:-1] if p not in straight else VAULT)
    ceiling = [at(p, LINING[-1][0], LINING[-1][1]) for p in line]
    b.poly(ceiling, PANEL)
    fast.down(b, 1)
    # Towards the line: glass in the vault over a white beam with the number of seats, set back under the roof's edge.
    z, low = q.COUPLE_TO - 0.05, 0.80
    glass = [(o, y) for o, y in (*GLASS, *VAULT) if y >= 1.05]
    sill = 1.14
    arch = [(4.13, sill)] + [(o - 0.02, y - 0.01) for o, y in glass if y > sill]
    face = [(o, ROPE + y, z) for o, y in arch] + [(-o, ROPE + y, z) for o, y in reversed(arch[:-1])]
    b.poly(face, TINT)
    b.poly([(x, y, z - 0.05) for x, y, _ in reversed(face)], PANEL)
    b.box((0, ROPE + (low + sill) / 2, z), (2 * 4.16, sill - low, 0.10), WHITE, bevel=0.012)
    for y in (low, sill):
        b.beam((-4.17, ROPE + y, z + 0.03), (4.17, ROPE + y, z + 0.03), 0.045, 0.085, GALV, up=(0, 1, 0), bevel=0.006)
    for x in (-3.0, -1.8, -0.6, 0.6, 1.8, 3.0):
        top = roof_at(abs(x)) - 0.03
        b.beam((x, ROPE + sill, z + 0.012), (x, top, z + 0.012), 0.050, 0.045, GALV)
    b.beam((-3.55, ROPE + 1.72, z + 0.012), (3.55, ROPE + 1.72, z + 0.012), 0.045, 0.040, GALV, up=(0, 1, 0))
    rim = [(o, ROPE + y, q.COUPLE_TO) for o, y in (*BELLY, *GLASS, *VAULT)]
    b.pipe(rim + [(-x, y, w) for x, y, w in reversed(rim[:-1])], 0.045, GALV, sides=6)
    for sx in (-1, 1):  # closes the gap between skin and lining
        shell = [(o, y) for o, y in (*BELLY, *GLASS) if y <= 1.06]
        for (oa, ya), (oc, yc) in zip(shell, shell[1:]):
            la, lc = lined(ya), lined(yc)
            ring = [(sx * oa, ROPE + ya, z + 0.045), (sx * oc, ROPE + yc, z + 0.045), (sx * lc, ROPE + yc, z + 0.045), (sx * la, ROPE + ya, z + 0.045)]
            if math.dist(ring[0], ring[3]) < 1e-6:
                ring = ring[:3]
            b.poly(ring if sx > 0 else ring[::-1], GALV)
    b.picture(-0.150, ROPE + low + 0.030, 0.30, 0.30, q.COUPLE_TO + 0.020, 0.018, "TrimNineties:seats6", GALV, margin=0.01)
    # The brush strokes and the name along the belly's upright part.
    for yaw, z0 in ((90, 5.6), (270, 5.6)):
        with b.push((4.215 if yaw == 90 else -4.215, 0, z0), yaw):
            b.picture(-2.40, ROPE + 0.80, 3.60, 0.60, 0.050, 0.030, "TrimNineties:sesselbahn6", GALV, margin=0.02)
            b.picture(1.55, ROPE + 0.80, 3.84, 0.60, 0.050, 0.030, "TrimNineties:strokes", GALV, margin=0.02)
    # On the roof: two ventilators and the wind gauge every lift must have.
    for zz in (2.6, 11.0):
        b.lathe((0, ROPE + 2.40, zz), (0, 1, 0), [(0.20, 0.0), (0.20, 0.16), (0.34, 0.18), (0.34, 0.22), (0.20, 0.32), (0.0, 0.35)], GALV, segments=18)
    b.tube((0.9, ROPE + 2.36, 15.4), (0.9, ROPE + 3.35, 15.4), 0.022, GALV, sides=8)
    b.tube((0.62, ROPE + 3.18, 15.4), (1.18, ROPE + 3.18, 15.4), 0.012, GALV, sides=6)
    b.beam((0.62, ROPE + 3.20, 15.24), (0.62, ROPE + 3.20, 15.56), 0.006, 0.09, CAST, up=(0, 1, 0))
    for k in range(3):
        a = math.tau * k / 3
        c = (1.18 + 0.10 * math.cos(a), ROPE + 3.27, 15.4 + 0.10 * math.sin(a))
        b.tube((1.18, ROPE + 3.27, 15.4), c, 0.005, GALV, sides=4)
        b.lathe(c, (-math.sin(a), 0, math.cos(a)), [(0.0, -0.025), (0.022, -0.018), (0.032, 0.0), (0.0, 0.002)], CAST, segments=8)
    b.tube((1.18, ROPE + 3.18, 15.4), (1.18, ROPE + 3.28, 15.4), 0.010, GALV, sides=6)


def lined(y: float) -> float:
    for (oa, ya), (oc, yc) in zip(LINING, LINING[1:]):
        if y <= yc:
            return oa + (oc - oa) * max(0.0, y - ya) / (yc - ya)
    return LINING[-1][0]


def roof_at(out: float) -> float:
    """The vault's height at a distance from its middle line."""
    if out >= VAULT[0][0]:
        return ROPE + VAULT[0][1]
    for (oa, ya), (oc, yc) in zip(VAULT, VAULT[1:]):
        if out >= oc:
            return ROPE + ya + (yc - ya) * (oa - out) / (oa - oc)
    return ROPE + VAULT[-1][1]


def hall_snow(b: Builder, depth: float, seed: float):
    """Snow on the vault: deep along the ridge, gone where the roof grows too steep, its edge torn."""
    edge_ = 3.62
    z0, z1 = q.ROUND - edge_, q.COUPLE_TO + 0.02

    def point(u: float, v: float):
        if v < 0.24:  # the round end: rows drawn as chords of the circle
            z = q.ROUND - edge_ * math.cos(math.pi / 2 * v / 0.24)
            half = math.sqrt(max(0.0, edge_ ** 2 - (z - q.ROUND) ** 2))
        else:
            z, half = q.ROUND + (z1 - q.ROUND) * (v - 0.24) / 0.76, edge_
        x = (2 * u - 1) * half
        out = math.hypot(x, min(0.0, z - q.ROUND))
        torn = edge_ - out - 0.26 * wild(x / 0.9 + z / 1.3, z / 0.8, seed + 3)
        t = smooth01(torn / 0.42) * smooth01((z1 - z + 0.05) / 0.25)
        full = depth * (0.72 + 0.40 * wild(x / 2.4, z / 3.1, seed)) * (1 - 0.45 * (out / edge_) ** 2)
        return x, roof_at(out) + full * t - 0.035 * (1 - t) + 0.010 * t * wild(x / 0.3, z / 0.3, seed + 5), z

    assert z0 < z1
    b.sheet(point, 22, 60, kit.SNOW, facing=(0, 1, 0))


def station(b: Builder, driven: bool, boarding: int, snow: float = 0.0):
    with dressed():
        fast.station(b, driven, boarding, snow, hood=hall, hood_snow=hall_snow)


def tower(b: Builder, snow: float = 0.0):
    with dressed():
        fast.tower(b, snow, radius=0.46, narrow=0.32)
