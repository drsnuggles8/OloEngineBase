"""The moving carpet of 1996 (#2353): lower end, middle piece, upper end with the drive, the belt, and what stands beside it.

Uphill is +Z. A carpet is one lower end with its pivot at the first joint, middle pieces every `PIECE` metres from there and an upper end at the last joint; all of them
stand on the ground's line, tilted with the slope. The belt is a mesh of its own under each piece: the game moves it uphill by 0 to `PITCH` metres and starts again,
and because the pattern repeats after `PITCH` nobody sees the jump. Both ends lie under a plate that covers the way.
Measures, photographs and the source of each: OloEditor/KestrelProject/docs/content/reference/moving-carpet-1996.md.
"""

from __future__ import annotations

import math

import kestrel_lift_kit as lift
import kestrel_modern_sheets  # noqa: F401  (adds the galvanised sheet and the ribbed panels)
import kestrel_ropeway_sheets  # noqa: F401  (adds the sign over the entry)
import kestrel_slope_kit as slope
from kestrel_art import Builder
from kestrel_gondola_1986_kit import ENAMEL as RED, WHITE
from kestrel_materials import LIBRARY, _m
from kestrel_snow import SNOW, smooth01, snow_cap, wild

LIBRARY["CarpetYellow"] = _m("CarpetYellow", "Factory enamel of a moving carpet, traffic yellow", color=(0.720, 0.400, 0.012), metallic=0.0, roughness=0.36)
LIBRARY["CarpetBlue"] = _m("CarpetBlue", "Factory enamel and padding of a moving carpet, blue", color=(0.012, 0.075, 0.260), metallic=0.0, roughness=0.42)

SHEET, PANEL, SMOOTH = "TrimModern:galvanised", "TrimModern:panel", "BlackRubber"
RUBBER, ZINC, STEEL = lift.RUBBER, lift.ZINC, lift.STEEL
YELLOW, BLUE, LARCH, PLANKS = "CarpetYellow", "CarpetBlue", slope.LARCH, slope.PLANKS

PIECE, PITCH = 4.0, 0.25
LOWER, UPPER = 2.4, 2.4  # the lengths of the two ends
HALF, BELT = 0.725, 0.365  # half the width of a piece, and of the belt
TOP, BELT_TOP = 0.200, 0.172  # the covers' tops, and the belt between its cleats
BELT_FOOT = BELT_TOP - 0.012
ENTRY, EXIT = -1.15, 1.45  # where the belt comes out of the lower plate, and where it goes under the upper one
WIDE = 0.95  # half the width of both ends
SUNK = 0.12  # in winter the pieces lie this much lower: the snow's surface is 0.08 m under the covers and `apron` closes the rest
FOOT = -0.40  # how far the feet reach into the ground: the slope is not quite even


def cover(b: Builder, side: int, z0: float, z1: float, half: float = HALF):
    """One folded sheet beside the belt with ribs along it, on which helpers walk, and the yellow line at its inner edge."""
    inner, outer = BELT + 0.052, half - 0.004
    mid, w = (inner + outer) / 2, (outer - inner) / 2
    top = [(-w, -0.034), (-w, -0.006), (-w + 0.006, 0.0)]
    ribs = max(3, round(2 * w / 0.062))
    for k in range(ribs):
        x = -w + 2 * w * (k + 0.5) / ribs
        top += [(x - 0.013, 0.0), (x - 0.008, 0.005), (x + 0.008, 0.005), (x + 0.013, 0.0)]
    top += [(w - 0.006, 0.0), (w, -0.006), (w, -0.034)]
    b.section((side * mid, TOP, z0 + 0.004), (side * mid, TOP, z1 - 0.004), top, SHEET)
    b.box((side * (BELT + 0.031), TOP - 0.012, (z0 + z1) / 2), (0.036, 0.030, z1 - z0 - 0.008), YELLOW, bevel=0.005)


def frame(b: Builder, z0: float, z1: float, half: float = HALF):
    """The tray: a slider bed under the belt, a channel each side."""
    b.box((0, 0.128, (z0 + z1) / 2), (2 * BELT + 0.10, 0.024, z1 - z0), STEEL)
    for s in (-1, 1):
        b.section((s * (half - 0.020), 0.092, z0), (s * (half - 0.020), 0.092, z1), lift.channel(0.146, 0.045, 0.006, flip=s > 0), ZINC)
        b.box((s * (BELT + 0.020), TOP - 0.040, (z0 + z1) / 2), (0.012, 0.062, z1 - z0), RUBBER)


def foot(b: Builder, x: float, z: float, y: float = 0.03):
    """A threaded foot with its plate, for a slope that is not quite even."""
    b.tube((x, FOOT + 0.02, z), (x, y + 0.05, z), 0.012, ZINC, sides=8)
    b.box((x, FOOT + 0.012, z), (0.14, 0.012, 0.14), ZINC)
    b.tube((x, y - 0.030, z), (x, y - 0.012, z), 0.022, ZINC, sides=6)


def crossbar(b: Builder, z: float, half: float = HALF):
    b.section((-half + 0.05, 0.055, z), (half - 0.05, 0.055, z), lift.angle(0.050, 0.006), ZINC)
    for s in (-1, 1):
        foot(b, s * (half - 0.09), z)


def rider(b: Builder, z0: float, z1: float):
    """Nothing may stand where people ride on their skis."""
    b.approach("a rider on skis", (-0.36, TOP + 0.05, z0), (0.36, 2.2, z1))


def middle(b: Builder, snow: float = 0.0):
    rider(b, 0.0, PIECE)
    frame(b, 0.0, PIECE)
    for s in (-1, 1):
        for z in (0.0, 2.0):
            cover(b, s, z, z + 2.0)
            for dz in (0.30, 1.70):
                lift.bolt(b, (s * (HALF - 0.014), 0.095, z + dz), (s, 0, 0), 0.014)
        for z in (2.0, PIECE):  # the dark strip that covers a joint
            b.box((s * (BELT + HALF + 0.048) / 2, TOP + 0.003, z), (HALF - BELT - 0.052, 0.008, 0.050), RUBBER, bevel=0.002)
    for z in (0.65, 2.0, 3.35):
        crossbar(b, z)
    if snow > 0.0:
        cover_snow(b, 0.03, PIECE - 0.03, snow, 3.1)
        for s in (-1, 1):
            apron(b, [((s * HALF, z), (s, 0)) for z in (0.0, 0.3, 0.7, 1.15, 1.6, 2.0, 2.4, 2.85, 3.3, 3.7, PIECE)], 3.1 + s)


def cover_snow(b: Builder, z0: float, z1: float, depth: float, seed: float, half: float = HALF):
    """What a night left on the covers. The belt runs, so it is bare."""
    for s in (-1, 1):
        x0, x1 = sorted((s * (BELT + 0.075), s * (half - 0.010)))
        snow_cap(b, x0, x1, z0, z1, TOP + 0.004, depth, seed + 2.3 * s, n=4, step=0.13)


def end_outline(way: int, wider: float, end: float):
    """The outline of an end for `apron`, from the joint on one side round to the joint on the other; `way` is the side of the joint it lies on, `wider` where it gets wider."""
    side = [(HALF, 0.0, 0), (HALF, 0.30, 0), (HALF + 0.01, wider - 0.05, 0), (WIDE, wider + 0.03, 0), (WIDE, 0.55 * wider + 0.45 * end, 0), (WIDE, end - 0.25, 0), (WIDE, end, 12), (WIDE, end, 45), (WIDE, end, 78), (0.60, end, 90), (0.30, end, 90)]
    points = [((-x, way * z), (-math.cos(math.radians(a)), way * math.sin(math.radians(a)))) for x, z, a in side] + [((0.0, way * end), (0.0, way))]
    return points + [((-x, z), (-dx, dz)) for (x, z), (dx, dz) in points[-2::-1]]


def apron(b: Builder, outline, seed: float):
    """Snow pushed up against a piece, level with its covers and running out below the ground: a beginner slides on without a step. `outline`: points (x, z) and the way out from each.

    At a joint every piece has the same section, so that the next one goes on without an edge."""
    out = (0.0, 0.10, 0.28, 0.55, 0.95, 1.45, 2.00)

    def point(u: float, v: float):
        (x, z), (dx, dz) = outline[round(u * (len(outline) - 1))]
        d = out[round(v * (len(out) - 1))]
        x, z = x + dx * d, z + dz * d
        near_joint = min(1.0, abs(z) / 0.6, abs(PIECE - z) / 0.6)
        high = TOP - 0.006 - 0.022 * d - 0.150 * smooth01((d - 0.10) / 1.6) - 0.16 * smooth01((d - 1.2) / 0.8)
        return (x, high + 0.022 * near_joint * min(1.0, d / 0.2) * wild(x / 0.7, z / 0.7, seed), z)

    b.sheet(point, len(outline) - 1, len(out) - 1, SNOW, facing=(0, 1, 0))


def mat(b: Builder, z0: float, z1: float, y0: float, y1: float, half: float):
    """A thick ribbed rubber mat from (z0, y0) to (z1, y1) that one slides over."""
    n, thick = 9, 0.022
    b.plate([(-half, y0 - thick, z0), (-half, y1 - thick, z1), (-half, y1, z1), (-half, y0, z0)], (1, 0, 0), 2 * half, SMOOTH, bevel=0.004)
    for k in range(n):
        t = (k + 0.5) / n
        y, z = y0 + (y1 - y0) * t, z0 + (z1 - z0) * t
        b.box((0, y + 0.002, z), (2 * half - 0.06, 0.010, 0.016), RUBBER, bevel=0.003)


def platform(b: Builder, z0: float, z1: float, half: float):
    """A deck across the whole width, folded down at its edges."""
    b.box((0, TOP + 0.006, (z0 + z1) / 2), (2 * half, 0.012, z1 - z0), SHEET, bevel=0.004)
    n = max(3, round((z1 - z0) / 0.062))
    for k in range(n):
        z = z0 + (z1 - z0) * (k + 0.5) / n
        b.box((0, TOP + 0.013, z), (2 * half - 0.08, 0.008, 0.020), SHEET, bevel=0.003)


def tray(b: Builder, z0: float, z1: float, half: float):
    """The box under an end: folded side sheets with a rounded upper edge, a stiffening bead and bolts."""
    for s in (-1, 1):
        b.box((s * (half - 0.012), 0.070, (z0 + z1) / 2), (0.020, 0.250, z1 - z0), PANEL, bevel=0.006)
        b.box((s * (half + 0.001), 0.090, (z0 + z1) / 2), (0.012, 0.030, z1 - z0 - 0.10), PANEL, bevel=0.005)
        for z in (z0 + 0.10, z1 - 0.10):
            lift.bolt(b, (s * (half - 0.002), 0.155, z), (s, 0, 0), 0.016)
            foot(b, s * (half - 0.10), z, -0.02)
    for z in (z0 + 0.012, z1 - 0.012):
        b.box((0, 0.028, z), (2 * half - 0.05, 0.190, 0.020), PANEL, bevel=0.005)
        for s in (-1, 1):  # beside the belt it reaches up to the covers
            b.box((s * (BELT + 0.045 + half) / 2, 0.150, z), (half - BELT - 0.060, 0.080, 0.018), PANEL, bevel=0.004)


def guard(b: Builder, side: int, z: float, way: int):
    """The rounded white guard where the belt goes under a plate: no glove or strap gets in there."""
    x = side * (BELT + 0.075)
    b.pipe([(x, TOP - 0.01, z - way * 0.14), (x, TOP + 0.085, z - way * 0.09), (x, TOP + 0.085, z + way * 0.12), (x, TOP - 0.01, z + way * 0.24)], 0.024, WHITE, sides=10, bend=0.07, steps=5)
    b.box((x, TOP + 0.030, z + way * 0.02), (0.018, 0.090, 0.21), RED, bevel=0.006)


def lower(b: Builder, snow: float = 0.0):
    """The lower end: a mat to slide onto, a plate, and the belt that comes out from under it."""
    rider(b, -LOWER, 0.0)
    if snow <= 0.0:  # in winter it lies under the apron
        mat(b, -LOWER, -2.00, 0.012, TOP + 0.012, 0.62)
    platform(b, -2.02, ENTRY, WIDE)
    tray(b, -2.02, -0.62, WIDE)
    frame(b, -0.62, 0.0)
    b.box((0, 0.128, (-1.60 - 0.64) / 2), (2 * BELT + 0.10, 0.024, 0.96), STEEL)
    b.box((0, TOP - 0.006, ENTRY + 0.006), (2 * BELT + 0.02, 0.030, 0.012), RUBBER, bevel=0.003)
    for s in (-1, 1):
        b.box((s * (BELT + 0.020), TOP - 0.040, (ENTRY - 0.62) / 2), (0.012, 0.062, -0.62 - ENTRY), RUBBER)
        cover(b, s, ENTRY, -0.62, WIDE)
        cover(b, s, -0.62, 0.0)
        b.box((s * (BELT + HALF + 0.048) / 2, TOP + 0.003, 0.0), (HALF - BELT - 0.052, 0.008, 0.050), RUBBER, bevel=0.002)
        guard(b, s, ENTRY, 1)
    crossbar(b, -0.30)
    if snow > 0.0:
        cover_snow(b, ENTRY + 0.28, -0.66, snow, 1.9, WIDE)
        cover_snow(b, -0.58, -0.03, snow, 5.3)
        apron(b, end_outline(-1, 0.62, 2.0), 5.7)


def hood(b: Builder, x: float, z: float, w: float, d: float, h: float, material: str):
    """A moulded cover with round shoulders: the motor's."""
    profile = [(-d / 2, 0.0), (-d / 2, h * 0.58)]
    for k in range(1, 6):
        a = math.pi * k / 6
        profile.append((-math.cos(a) * d / 2, h * 0.58 + math.sin(a) * h * 0.42))
    profile += [(d / 2, h * 0.58), (d / 2, 0.0)]
    b.plate([(x - w / 2, FOOT * 0.3 + y + 0.10, z + u) for u, y in profile], (1, 0, 0), w, material, bevel=0.022)


def upper(b: Builder, snow: float = 0.0):
    """The upper end: the belt goes down round the driven drum under a plate, a mat leads off. The flap over the gap is a part of its own."""
    rider(b, 0.0, UPPER)
    frame(b, 0.0, 0.80)
    tray(b, 0.80, 2.00, WIDE)
    b.box((0, 0.128, 1.14), (2 * BELT + 0.10, 0.024, 0.68), STEEL)
    platform(b, EXIT + 0.32, 2.00, WIDE)
    if snow <= 0.0:
        mat(b, UPPER, 1.98, 0.012, TOP + 0.012, 0.62)
    b.tube((-BELT, BELT_FOOT - 0.151, EXIT + 0.17), (BELT, BELT_FOOT - 0.151, EXIT + 0.17), 0.150, RUBBER, sides=20)
    for s in (-1, 1):
        b.box((s * (BELT + 0.020), TOP - 0.040, (0.80 + EXIT + 0.32) / 2), (0.012, 0.062, EXIT + 0.32 - 0.80), RUBBER)
        cover(b, s, 0.0, 0.80)
        cover(b, s, 0.80, EXIT + 0.32, WIDE)
        guard(b, s, EXIT, -1)
    crossbar(b, 0.40)
    hood(b, WIDE + 0.19, EXIT + 0.17, 0.36, 0.44, 0.40, YELLOW)
    for k in range(5):  # the motor's air slots
        b.box((WIDE + 0.372, 0.10 + 0.026 * k, EXIT + 0.17), (0.008, 0.010, 0.22), RUBBER)
    b.pipe([(WIDE + 0.19, 0.06, EXIT - 0.03), (WIDE + 0.19, 0.03, EXIT - 0.25), (WIDE + 0.19, -0.20, EXIT - 0.42)], 0.013, RUBBER, sides=8, bend=0.08, steps=4)
    if snow > 0.0:
        cover_snow(b, 0.03, 0.76, snow, 2.7)
        apron(b, end_outline(1, 0.80, 1.98), 9.2)
        cover_snow(b, 0.84, EXIT - 0.28, snow, 6.1, WIDE)
        snow_cap(b, WIDE + 0.03, WIDE + 0.35, EXIT + 0.02, EXIT + 0.32, 0.372, 0.06, 9.4, n=4, step=0.07)


def flap(b: Builder):
    """The plate over the gap at the upper end. It lifts when something is drawn in, and the belt stops. Its pivot is its hinge, at its uphill edge."""
    w = BELT + 0.012
    b.box((0, 0.004, -0.165), (2 * w, 0.010, 0.300), YELLOW, bevel=0.003)
    b.box((0, -0.002, -0.317), (2 * w, 0.024, 0.014), RUBBER, bevel=0.004)
    for k in range(4):
        b.box((0, 0.011, -0.060 - 0.065 * k), (2 * w - 0.10, 0.008, 0.018), RUBBER, bevel=0.002)
    b.tube((-w, 0.0, 0.0), (w, 0.0, 0.0), 0.010, ZINC, sides=10)
    for x in (-0.27, 0.0, 0.27):
        b.tube((x - 0.05, 0.0, 0.0), (x + 0.05, 0.0, 0.0), 0.0145, ZINC, sides=10)


def belt(b: Builder, z0: float, z1: float):
    """The rubber belt from z0 to z1 with raised bars in rows, every other row set over; the pattern is the same again after `PITCH`. Its underside is `BELT_FOOT` over the ground.

    Bars and belt are of one material on purpose: from afar the engine drops all bars at once and the plain belt stays. As a part of their own nothing would be left of them, and then
    it drops none (MeshOptimization::BuildAutoLODChain, PruneIslands)."""
    b.box((0, BELT_TOP - 0.006, (z0 + z1) / 2), (2 * BELT, 0.012, z1 - z0), SMOOTH)
    step = PITCH / 4
    for k in range(math.ceil(z0 / step - 1e-6), math.floor(z1 / step + 1e-6)):
        z = (k + 0.5) * step
        if z + 0.012 > z1 or z - 0.012 < z0:
            continue
        for x in ((-0.255, -0.085, 0.085, 0.255) if k % 2 == 0 else (-0.170, 0.0, 0.170)):
            w, y0, y1 = 0.060, BELT_TOP - 0.001, BELT_TOP + 0.008
            low = [(x - w, y0, z - 0.012), (x + w, y0, z - 0.012), (x + w, y0, z + 0.012), (x - w, y0, z + 0.012)]
            high = [(x - w + 0.004, y1, z - 0.007), (x + w - 0.004, y1, z - 0.007), (x + w - 0.004, y1, z + 0.007), (x - w + 0.004, y1, z + 0.007)]
            b.poly(high[::-1], SMOOTH)
            for i in range(4):
                j = (i + 1) % 4
                b.poly([low[j], low[i], high[i], high[j]], SMOOTH)


def cabinet(b: Builder, snow: float = 0.0):
    """The controls: a yellow cabinet on two feet with a blue lid that keeps the snow off, buttons towards the belt's lower end (-Z)."""
    w, d, y0, y1 = 0.56, 0.36, 0.16, 1.36
    b.box((0, (y0 + y1) / 2, 0), (w, y1 - y0, d), YELLOW, bevel=0.022)
    for s in (-1, 1):
        b.box((s * 0.20, -0.10, 0), (0.06, 0.54, 0.24), ZINC, bevel=0.006)
    b.box((0, -0.36, 0), (0.62, 0.05, 0.42), ZINC, bevel=0.006)
    b.plate([(-w / 2 - 0.045, y1 - 0.045, -d / 2 - 0.075), (-w / 2 - 0.045, y1 + 0.055, -d / 2 - 0.050), (-w / 2 - 0.045, y1 + 0.130, d / 2 + 0.030), (-w / 2 - 0.045, y1 - 0.045, d / 2 + 0.045)], (1, 0, 0), w + 0.09, BLUE, bevel=0.020)
    with b.push((0, 0, -d / 2), 180):
        b.box((0, 0.56, 0.004), (w - 0.09, 0.66, 0.014), YELLOW, bevel=0.005)  # the door
        for y in (0.33, 0.79):
            b.tube((-w / 2 + 0.040, y - 0.035, 0.012), (-w / 2 + 0.040, y + 0.035, 0.012), 0.009, ZINC, sides=8)
        b.box((w / 2 - 0.085, 0.57, 0.020), (0.026, 0.13, 0.020), RUBBER, bevel=0.005)
        b.box((0, 1.10, 0.006), (w - 0.10, 0.28, 0.020), ZINC, bevel=0.005)  # the panel
        b.lathe((-0.13, 1.09, 0.015), (0, 0, 1), [(0.052, 0.0), (0.052, 0.008), (0.024, 0.010), (0.022, 0.024), (0.040, 0.028), (0.042, 0.040), (0.030, 0.050), (0.0, 0.053)], [YELLOW, YELLOW, RED, RED, RED, RED, RED], segments=20)
        for x, y, colour in ((0.02, 1.15, lift.GREEN), (0.02, 1.05, RUBBER), (0.10, 1.05, WHITE)):
            b.lathe((x, y, 0.015), (0, 0, 1), [(0.021, 0.0), (0.021, 0.008), (0.014, 0.010), (0.013, 0.016), (0.0, 0.018)], [ZINC, ZINC, colour, colour], segments=14)
        b.lathe((0.10, 1.15, 0.015), (0, 0, 1), [(0.020, 0.0), (0.020, 0.010), (0.0, 0.011)], ZINC, segments=14)  # the lock, with its key
        b.box((0.10, 1.150, 0.038), (0.006, 0.022, 0.034), STEEL)
        b.box((0.175, 1.10, 0.017), (0.050, 0.16, 0.010), WHITE, bevel=0.003)
    b.lathe((0.17, y1 + 0.090, 0.04), (0, 1, 0), [(0.045, 0.0), (0.045, 0.018), (0.038, 0.022), (0.038, 0.075), (0.028, 0.098), (0.0, 0.104)], [RUBBER, RUBBER, RED, RED, RED], segments=16)
    b.pipe([(-0.17, 0.20, d / 2 - 0.02), (-0.17, 0.16, d / 2 + 0.05), (-0.17, -0.10, d / 2 + 0.06), (-0.17, -0.38, d / 2 + 0.04)], 0.016, RUBBER, sides=8, bend=0.05, steps=4)
    if snow > 0.0:
        snow_cap(b, -w / 2 - 0.03, 0.115, -d / 2 - 0.040, d / 2 + 0.030, y1 + 0.060, snow, 3.3, tilt=0.175, n=6)


def stop_post(b: Builder, snow: float = 0.0):
    """A padded post with the button that stops the belt; one stands beside each end, more along a long carpet."""
    b.tube((0, FOOT, 0), (0, 1.30, 0), 0.024, ZINC, sides=12)
    b.lathe((0, 0.14, 0), (0, 1, 0), [(0.026, 0.0), (0.058, 0.004), (0.070, 0.020), (0.070, 0.800), (0.058, 0.822), (0.026, 0.826)], BLUE, segments=18)
    for y in (0.30, 0.78):
        b.lathe((0, y, 0), (0, 1, 0), [(0.0705, 0.0), (0.0735, 0.003), (0.0735, 0.037), (0.0705, 0.040)], YELLOW, segments=18)
    b.box((0, 1.20, -0.050), (0.13, 0.20, 0.080), YELLOW, bevel=0.012)
    b.lathe((0, 1.20, -0.090), (0, 0, -1), [(0.046, 0.0), (0.046, 0.006), (0.024, 0.008), (0.022, 0.022), (0.040, 0.026), (0.042, 0.038), (0.030, 0.048), (0.0, 0.051)], [WHITE, WHITE, RED, RED, RED, RED, RED], segments=18)
    b.lathe((0, 1.30, 0), (0, 1, 0), [(0.029, -0.010), (0.029, 0.010), (0.020, 0.018), (0.0, 0.020)], RUBBER, segments=12)
    if snow > 0.0:
        snow_cap(b, -0.058, 0.058, -0.086, -0.022, 1.302, snow, 5.1, n=6)


def curved(points, steps: int = 4):
    """The outline drawn through `points` as a soft closed curve."""
    out, n = [], len(points)
    for i in range(n):
        p = [points[(i + k - 1) % n] for k in range(4)]
        for k in range(steps):
            t = k / steps
            out.append(tuple(0.5 * (2 * p[1][a] + (p[2][a] - p[0][a]) * t + (2 * p[0][a] - 5 * p[1][a] + 4 * p[2][a] - p[3][a]) * t * t + (3 * p[1][a] - p[0][a] - 3 * p[2][a] + p[3][a]) * t ** 3) for a in range(2)))
    return out


def child(b: Builder, x: float, y: float, z: float):
    """A child on skis, cut out of painted sheet: the sign of the carpet. It rides to the right and looks towards +Z."""
    thick = 0.014
    b.lathe((x + 0.052, y + 0.392, z), (0, 0, 1), [(0.056, 0.0), (0.056, thick), (0.0, thick)], WHITE, segments=22)
    # Leaning forward with bent knees, one arm held out; the helmet sits over the face, open to the front.
    helmet = curved([(-0.012, 0.385), (-0.004, 0.440), (0.050, 0.466), (0.104, 0.440), (0.112, 0.418), (0.060, 0.410), (0.030, 0.372), (0.004, 0.362)])
    body = curved([(-0.112, 0.196), (-0.062, 0.158), (0.004, 0.176), (0.040, 0.236), (0.106, 0.196), (0.176, 0.206), (0.180, 0.232), (0.120, 0.246), (0.082, 0.300), (0.046, 0.342), (-0.010, 0.334), (-0.074, 0.274)])
    legs = curved([(-0.108, 0.186), (-0.060, 0.132), (0.006, 0.112), (-0.034, 0.060), (-0.040, 0.034), (0.050, 0.034), (0.052, 0.058), (0.036, 0.072), (0.076, 0.128), (0.060, 0.156), (-0.010, 0.178), (-0.056, 0.204)])
    ski = [(-0.215, 0.000), (0.215, 0.000), (0.262, 0.014), (0.300, 0.050), (0.288, 0.058), (0.252, 0.032), (0.210, 0.022), (-0.215, 0.022)]
    for outline, colour, deep in ((legs, BLUE, thick), (body, RED, thick + 0.004), (helmet, BLUE, thick + 0.004), (ski, slope.BLACK, thick)):
        b.plate([(x + px, y + py, z) for px, py in outline], (0, 0, 1), deep, colour)


def board(b: Builder, snow: float = 0.0):
    """The board at the lower end, read on the way in (-Z): the child on skis over the word for the way in, on two larch posts."""
    for x in (-0.43, 0.43):
        b.tube((x, FOOT, 0.045), (x, 1.85, 0.040), 0.045, LARCH, sides=12, radius_b=0.040)
    for k in range(5):
        y = 0.915 + 0.182 * k
        b.box((0.006 * (-1) ** k, y, -0.014), (1.08 - 0.012 * (k % 3), 0.176, 0.030), PLANKS[k % 2], bevel=0.006)
        for x in (-0.43, 0.43):
            lift.bolt(b, (x, y, -0.029), (0, 0, -1), 0.012)
    with b.push((0, 0, -0.029), 180):
        child(b, -0.03, 1.215, -0.004)
        b.picture(-0.27, 0.90, 0.54, 0.24, 0.036, 0.020, "TrimRopeway:einstieg", ZINC, margin=0.012, chamfer=0.004)
        for x in (-0.20, 0.20):
            b.box((x, 1.02, 0.008), (0.03, 0.16, 0.018), ZINC)
    b.box((0, 1.862, -0.002), (1.16, 0.028, 0.17), PLANKS[0], bevel=0.006)
    if snow > 0.0:
        snow_cap(b, -0.57, 0.57, -0.080, 0.078, 1.877, snow, 6.6, n=6)
