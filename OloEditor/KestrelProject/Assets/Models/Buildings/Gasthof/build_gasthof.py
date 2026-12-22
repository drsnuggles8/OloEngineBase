"""KESTREL village Gasthof (scenery, #2147): plain and under snow.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_gasthof.py

The biggest house of the village, after the inn at Sistrans in 1960: thick rendered walls with round-headed windows on the ground
floor, two bay windows on carved brackets above them, a painted frieze, shutters, a balcony under the boarded gable and a gilded
star on a wrought-iron arm. Only GASTHOF is written on it, no name. The player never enters it.
"""

import math
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_alpine_kit as kit  # noqa: E402
import kestrel_art as art  # noqa: E402
import kestrel_village_kit as village  # noqa: E402

W, D, BACK = 14.40, 11.00, -0.55
BASE, FIRST, SECOND, EAVE = 0.38, 4.00, 6.95, 9.30  # top of the stone foot, the upper floors, where the gable's boards begin
ROOF = kit.Roof(ridge=12.35, pitch=22.0, half_width=8.10, z0=BACK - D / 2 - 0.75, z1=BACK + D / 2 + 1.35)
CHIMNEYS = ((-3.4, -2.2), (0.9, 1.4), (4.2, -3.6))
GREEN = "TrimJoinery:green"
kit.FOUNDATION = kit.foundation(W / 2 + 0.2, D / 2 + 1.6)

PORTAL = (6.25, BASE, 8.15, 3.30, "arch")
ARCHED = [(x - 0.72, 1.18, x + 0.72, 3.22, "arch") for x in (1.75, 4.25, 10.15, 12.65)]
BAYS = (2.60, 11.80)  # middles of the two bay windows
BALCONY = (3.90, 10.50)
FRONT = {"first": [(x - 0.45, FIRST + 0.95, x + 0.45, FIRST + 2.30) for x in (5.15, 7.20, 9.25)],
         "second": [(x - 0.46, SECOND + 0.72, x + 0.46, SECOND + 1.86) for x in (1.45, 3.75, 6.05, 8.35, 10.65, 12.95)],
         "gable": [(6.72, EAVE + 0.10, 7.68, EAVE + 2.10), (4.75, EAVE + 0.55, 5.55, EAVE + 1.50), (8.85, EAVE + 0.55, 9.65, EAVE + 1.50)]}
SIDE = [(x - 0.48, y, x + 0.48, y + h) for y, h in ((1.45, 1.35), (FIRST + 0.95, 1.35), (SECOND + 0.72, 1.14)) for x in (1.70, 4.25, 6.80, 9.30)]
REAR = [(x - 0.44, y, x + 0.44, y + 1.15) for y in (1.60, FIRST + 1.05, SECOND + 0.75) for x in (2.2, 5.4, 9.0, 12.2) if (x, y) != (5.4, 1.60)]
YARD = (4.90, BASE, 5.90, 2.45)  # the back door


def gasthof(snow: bool) -> art.Builder:
    b = art.Builder(finish=True)
    rng = random.Random(1648)
    front, rear = BACK + D / 2, BACK - D / 2
    walls = {"front": kit.Wall(b, (-W / 2, 0, front), 0, W), "right": kit.Wall(b, (W / 2, 0, front), 90, D),
             "back": kit.Wall(b, (W / 2, 0, rear), 180, W), "left": kit.Wall(b, (-W / 2, 0, rear), 270, D)}
    with b.push((0, 0, BACK)):
        village.plain_foot(b, W, D, BASE - 0.02, seed=61)
    for name, wall in walls.items():
        gabled = name in ("front", "back")
        with wall as w:
            top = EAVE + 0.05 if gabled else ROOF.y(W / 2) - 0.02
            holes = {"front": [PORTAL, *ARCHED, *FRONT["first"], *FRONT["second"]], "back": [*REAR, YARD]}.get(name, SIDE)
            kit.rendered_wall(b, w, BASE, top, holes, reveal=0.24, foot=BASE, tall=True)
            if gabled:
                kit.board_wall(b, w, EAVE, lambda x: ROOF.y(x - W / 2) - 0.015, rng, openings=FRONT["gable"] if name == "front" else [(6.7, EAVE + 0.55, 7.7, EAVE + 1.5)], storey=EAVE - 0.95)
            if name == "front":
                facade(b, rng, snow)
            else:
                for box in SIDE if name != "back" else REAR:
                    low = box[1] < 3 and name != "back"
                    village.plain_window(b, box[0], box[1], box[2] - box[0], box[3] - box[1], reveal=0.24, shutter=GREEN if name != "back" and box[1] > 3 else None, snow=snow)
                    if low:
                        village.surround(b, *box, arch=False, width=0.13, sill=False)
            if name == "back":
                village.plain_window(b, 6.7, EAVE + 0.55, 1.0, 0.95, reveal=0.05, casing="TrimJoinery:stain", snow=snow)
                kit.plank_door(b, YARD[0], YARD[1], YARD[2] - YARD[0], YARD[3] - YARD[1], rng, reveal=0.24, paint="TrimTimber:grey", glazed=False)
                village.steps(b, (YARD[0] + YARD[2]) / 2, 1.5, BASE - 0.01, 0.06, 2, rng, going=0.34)
                for x, paint in ((7.4, "TrimJoinery:zinc"), (8.05, "TrimVillage:rust")):
                    village.drum(b, x, 0.0, 0.45, paint)
            elif name == "left":
                kit.firewood(b, 2.6, 0.02, 0.12, 3.0, 1.15, rng, r=0.10)
            corners(b, w.length)
    kit.roof_frame(b, ROOF, W / 2, rear, front, rng, purlins=(0.0, 0.34, 0.68, 0.98), rafter=0.95, bevel=0.0)
    kit.shingles(b, ROOF, rng, covered=snow, piece=1.3)
    if not snow:
        for side in (-1, 1):
            village.gutter(b, ROOF, side, down=rear + 0.25, foot=0.05, wall=W / 2)
    for x, z in CHIMNEYS:
        kit.chimney(b, x, z, ROOF.y(x) - 0.12, ROOF.y(x) + 1.30, size=0.70)
    if snow:
        under_snow(b, walls)
    return b


def corners(b, length):
    """Painted corner stones, long and short in turn, up to the gable."""
    y, k = BASE + 0.02, 0
    while y + 0.42 < EAVE - 0.1:
        wide = 0.52 if k % 2 else 0.34
        for x0, x1 in ((0.0, wide), (length - wide, length)):
            kit.member(b, x0, y, x1, y + 0.40, 0.0, 0.012, "LimeRenderGrey", 0.0, sides="lrbt")
        y, k = y + 0.46, k + 1


def facade(b, rng, snow):
    for x0, y0, x1, y1, _ in ARCHED:
        village.surround(b, x0, y0, x1, y1, width=0.17)
        dining_window(b, x0, y0, x1, y1)
        if snow:
            kit.snow_cap(b, x0 - 0.17, x1 + 0.17, -0.16, 0.09, y0 + 0.004, 0.09, x0, n=3)
    entrance(b, rng)
    for x in BAYS:
        bay(b, x, rng, snow)
    for x0, y0, x1, y1 in FRONT["first"]:
        kit.casement(b, x0, y0, x1 - x0, y1 - y0, "glassLace", rng, reveal=0.24, shutter=GREEN, bars=2, far=True, casing=False)
        village.surround(b, x0, y0, x1, y1, arch=False, width=0.13, sill=False)
        if snow:
            kit.sill_snow(b, x0, x1, y0, x0, reveal=0.24)
    for x0, y0, x1, y1 in FRONT["second"]:
        village.plain_window(b, x0, y0, x1 - x0, y1 - y0, reveal=0.24, shutter=GREEN, snow=snow)
    for k, (x0, y0, x1, y1) in enumerate(FRONT["gable"]):
        if k == 0:
            kit.plank_door(b, x0, y0, x1 - x0, y1 - y0, rng, reveal=0.05, way=0.9)
        else:
            village.plain_window(b, x0, y0, x1 - x0, y1 - y0, reveal=0.05, casing="TrimJoinery:stain", shutter=GREEN, snow=snow)
    # The painted frieze between the floors, stopping at the bays.
    for a, c in ((4.0, 6.2), (6.2, 8.2), (8.2, 10.4)):
        kit.member(b, a, SECOND - 0.22, c, SECOND + 0.10, 0.0, 0.010, "TrimVillage:fresco", 0.0, sides="")
    b.picture(W / 2 - 1.87, FIRST - 0.24, 3.74, 0.66, 0.062, 0.050, "TrimVillage:signGasthof", "TrimJoinery:stain", margin=0.05)
    village.balcony(b, *BALCONY, EAVE + 0.08, 1.15, rng, brackets=1.6, post_top=None)
    for x in (5.55, 8.85):
        kit.lamp(b, x, 3.05, reach=0.36)
    star(b, 0.70, 5.95)
    b.picture(5.18, 1.32, 0.56, 0.815, 0.062, 0.040, "TrimVillage:menu", "TrimJoinery:stain", margin=0.035)
    for x in (2.05, 9.95):
        kit.bench(b, x, 0.0, 0.14, 2.3, rng)
        if snow:
            kit.snow_cap(b, x, x + 2.3, 0.13, 0.47, 0.466, 0.10, x)


def dining_window(b, x0, y0, x1, y1):
    """A round-headed window of the dining room: lace behind the lower panes, a fan of bars in the head."""
    d, r, m = -0.228, (x1 - x0) / 2, (x0 + x1) / 2
    spring = y1 - r
    b.card([(x0, y0, d), (x1, y0, d), (x1, y1, d), (x0, y1, d)], "TrimJoinery:glassLace")
    paint, f = "TrimJoinery:cream", 0.06
    for a, c, e, g, sides in ((x0, y0, x0 + f, spring, "r"), (x1 - f, y0, x1, spring, "l"), (x0 + f, y0, x1 - f, y0 + f, "t"), (m - 0.04, y0 + f, m + 0.04, spring, "lr"), (x0, spring - 0.04, x1, spring + 0.05, "tb")):
        kit.member(b, a, c, e, g, d, d + 0.075, paint, 0.0, sides=sides)
    for y in (y0 + (spring - y0) * 0.36, y0 + (spring - y0) * 0.68):
        kit.member(b, x0 + f, y - 0.015, x1 - f, y + 0.015, d, d + 0.050, paint, 0.0, sides="tb")
    for k in range(9):  # the round frame, just inside the soffit
        a, c = math.pi * k / 9, math.pi * (k + 1) / 9
        ring = [(m + q * math.cos(t), spring + q * math.sin(t)) for q, t in ((r - f, a), (r, a), (r, c), (r - f, c))]
        b.poly([(px, py, d + 0.075) for px, py in ring], paint)
        b.poly([(*ring[0], d), (*ring[0], d + 0.075), (*ring[3], d + 0.075), (*ring[3], d)][::-1], paint)
    for deg in (45, 90, 135):
        a = math.radians(deg)
        b.beam((m + 0.05 * math.cos(a), spring + 0.05 * math.sin(a), d + 0.03), (m + (r - 0.03) * math.cos(a), spring + (r - 0.03) * math.sin(a), d + 0.03), 0.032, 0.045, paint, up=(0, 0, 1))


def entrance(b, rng):
    x0, y0, x1, y1, _ = PORTAL
    r, m, spring, d = (x1 - x0) / 2, (x0 + x1) / 2, y1 - (x1 - x0) / 2, -0.24
    b.card([(x0, spring, d + 0.012), (x1, spring, d + 0.012), (x1, y1, d + 0.012), (x0, y1, d + 0.012)], "TrimVillage:leaded")
    for deg in (30, 60, 90, 120, 150):
        a = math.radians(deg)
        b.beam((m + 0.10 * math.cos(a), spring + 0.10 * math.sin(a), d + 0.04), (m + (r - 0.02) * math.cos(a), spring + (r - 0.02) * math.sin(a), d + 0.04), 0.03, 0.04, "TrimJoinery:iron", up=(0, 0, 1))
    village.gate(b, x0, y0, x1 - x0, spring - y0 + 0.02, rng, reveal=0.20, tones=("TrimTimber:brown0", "TrimTimber:hewn"))
    for side in (-1, 1):
        for k in range(4):
            h = (spring - y0) / 4
            kit.dressed(b, (m + side * (r + 0.17), y0 + h * (k + 0.5), 0.03), (0.34 + 0.10 * (k % 2), h - 0.012, 0.22), 5 * k + side, bevel=0.018)
    for k in range(9):
        a = math.pi * (k + 0.5) / 9
        out = (math.cos(a), math.sin(a), 0.0)
        with b.push_axes((m + (r + 0.18) * out[0], spring + (r + 0.18) * out[1], 0.03), (out[1], -out[0], 0.0), out):
            kit.dressed(b, (0, 0, 0), (math.pi * (r + 0.18) / 9 - 0.014, 0.34 + 0.10 * (k == 4), 0.22 + 0.05 * (k == 4)), k + 40, bevel=0.018)
    village.steps(b, m, 3.0, BASE - 0.01, 0.10, 2, rng, going=0.40)


def bay(b, x, rng, snow):
    """A bay window on the first floor: a rendered box on two carved brackets, glazed on three sides, under its own copper hood."""
    half, deep, y0, y1 = 0.98, 0.78, FIRST + 0.02, FIRST + 2.62
    sill, head = y0 + 0.86, y1 - 0.26
    for side in (-1, 1):  # brackets
        px = x + side * (half - 0.22)
        outline = [(px - 0.10, y0, 0.0), (px - 0.10, y0, deep - 0.06), (px - 0.10, y0 - 0.16, deep - 0.10), (px - 0.10, y0 - 0.30, deep * 0.62), (px - 0.10, y0 - 0.52, deep * 0.34), (px - 0.10, y0 - 0.80, 0.0)]
        b.plate(outline, (1, 0, 0), 0.20, kit.HEWN, bevel=0.012)
    b.box((x, y0 + 0.05, deep / 2 + 0.02), (2 * half + 0.10, 0.12, deep + 0.10), kit.HEWN, bevel=0.012)
    b.box((x, (y0 + 0.11 + sill) / 2, deep / 2), (2 * half, sill - y0 - 0.11, deep), "LimeRender")
    kit.member(b, x - half + 0.12, y0 + 0.22, x + half - 0.12, y0 + 0.62, deep, deep + 0.012, "TrimVillage:fresco", 0.0, sides="lrbt")
    b.box((x, sill + 0.02, deep / 2 + 0.02), (2 * half + 0.12, 0.07, deep + 0.12), "TrimJoinery:creamWorn", bevel=0.010)
    b.box((x, (head + y1) / 2 + 0.02, deep / 2), (2 * half, y1 - head + 0.02, deep), kit.DARK[1])
    # Glass on three sides behind posts and bars.
    lo, hi = sill + 0.055, head + 0.01
    with b.push((x, 0, deep - 0.06)):
        b.card([(-half + 0.05, lo, 0.0), (half - 0.05, lo, 0.0), (half - 0.05, hi, 0.0), (-half + 0.05, hi, 0.0)], "TrimJoinery:glassLace")
        for px in (-half + 0.055, -0.33, 0.33, half - 0.055):
            kit.member(b, px - 0.055, lo, px + 0.055, hi, -0.02, 0.06, kit.HEWN if abs(px) > 0.5 else "TrimJoinery:cream", 0.0, sides="lr")
        kit.member(b, -half + 0.1, lo + (hi - lo) * 0.66, half - 0.1, lo + (hi - lo) * 0.66 + 0.05, 0.0, 0.045, "TrimJoinery:cream", 0.0, sides="tb")
    for side in (-1, 1):
        with b.push((x + side * (half - 0.06), 0, deep / 2), yaw=90 * side):
            b.card([(-deep / 2 + 0.02, lo, 0.0), (deep / 2 - 0.02, lo, 0.0), (deep / 2 - 0.02, hi, 0.0), (-deep / 2 + 0.02, hi, 0.0)], "TrimJoinery:glassLace", (0.0, 0.0, 0.5, 1.0))
            for px in (-deep / 2 + 0.055, deep / 2 - 0.055):
                kit.member(b, px - 0.055, lo, px + 0.055, hi, -0.02, 0.06, kit.HEWN, 0.0, sides="lr")
            kit.member(b, -deep / 2 + 0.1, lo + (hi - lo) * 0.66, deep / 2 - 0.1, lo + (hi - lo) * 0.66 + 0.05, 0.0, 0.045, "TrimJoinery:cream", 0.0, sides="tb")
    # The hood: shingles on three slopes.
    e, rise = 0.16, 0.52
    a, c, p, q = (x - half - e, y1, deep + e), (x + half + e, y1, deep + e), (x - half * 0.62, y1 + rise, 0.0), (x + half * 0.62, y1 + rise, 0.0)
    village.shingled_face(b, a, c, p, q, rng, course=0.16, damp=False)
    village.shingled_face(b, (x - half - e, y1, 0.0), a, p, p, rng, course=0.16, damp=False)
    village.shingled_face(b, c, (x + half + e, y1, 0.0), q, q, rng, course=0.16, damp=False)
    b.poly([(x - half - e, y1, 0.0), (x + half + e, y1, 0.0), c, a], kit.DARK[1])
    for s, t in ((a, p), (c, q)):
        village.hip_boards(b, s, t, width=0.08)
    if snow:
        kit.snow_cap(b, x - half - 0.10, x + half + 0.10, 0.02, deep + 0.12, y1 + 0.42, 0.20, x, tilt=-rise / (deep + e) * 0.86, n=6)
        kit.snow_cap(b, x - half - 0.05, x + half + 0.05, deep + 0.01, deep + 0.07, sill + 0.055, 0.05, x + 1, n=3)


def star(b, x, y):
    """The inn's sign: a gilded star in a ring, hung from a wrought-iron arm."""
    reach = 1.55
    b.tube((x, y, 0.0), (x, y, reach), 0.020, "TrimJoinery:iron", sides=7)
    b.box((x, y - 0.25, 0.012), (0.09, 0.95, 0.024), "TrimJoinery:iron", bevel=0.004)
    b.pipe([(x, y - 0.62, 0.02), (x, y - 0.42, 0.45), (x, y - 0.06, 0.98)], 0.014, "TrimJoinery:iron", sides=6, bend=0.25, steps=4)
    for z, r in ((0.38, 0.13), (1.40, 0.09)):
        b.torus((x, y + r + 0.02, z), (1, 0, 0), r, 0.011, "TrimJoinery:iron", segments=14, sides=5)
    z, low = reach - 0.52, y - 0.60
    for dz in (-0.20, 0.20):
        b.tube((x, y, z + dz), (x, low + 0.36, z + dz), 0.007, "TrimJoinery:iron", sides=4, caps=False)
    b.torus((x, low, z), (1, 0, 0), 0.40, 0.020, "TrimJoinery:brass", segments=24, sides=6)
    points = []
    for k in range(16):
        r = 0.36 if k % 2 == 0 else 0.15
        points.append((x - 0.012, low + r * math.cos(math.tau * k / 16), z + r * math.sin(math.tau * k / 16)))
    # Two pyramids back to back, so each ray has an edge that catches the light.
    for side in (-1, 1):
        tip = (x + side * 0.055, low, z)
        for s, t in zip(points, points[1:] + points[:1]):
            s, t = (x, *s[1:]), (x, *t[1:])
            b.poly([tip, s, t] if side > 0 else [tip, t, s], "TrimJoinery:brass")


def under_snow(b, walls):
    kit.snow_roof(b, ROOF, 0.38, seed=6.1, holes=[(x, z, 0.52) for x, z in CHIMNEYS], nz=24, ns=30)
    kit.icicles(b, ROOF, random.Random(4), count=22, longest=0.46)
    for x, z in CHIMNEYS:
        h = 0.35 + 0.10
        kit.snow_cap(b, x - h, x + h, z - h, z + h, ROOF.y(x) + 1.265, 0.17, 1.1 + x, n=6)

    def bank(side, x):
        """The village street runs along the front and is swept to the wall; the rest lies."""
        if side == "front":
            return 0.05
        return {"right": 0.62, "back": 0.80 if x < 3.6 or x > 9.0 else 0.10, "left": 0.62 if x < 2.0 or x > 6.2 else 0.18}[side]

    kit.snow_bank(b, (-W / 2, BACK - D / 2, W / 2, BACK + D / 2), (-8.9, -7.7, 8.9, 7.2), bank, 3.8, step=0.95, rows=8)
    with walls["front"]:
        y = EAVE + 0.08
        kit.snow_cap(b, BALCONY[0] + 0.05, BALCONY[1] - 0.05, 0.05, 1.0, y + 0.02, 0.12, 7.0, n=6)
        kit.snow_cap(b, BALCONY[0] + 0.1, BALCONY[1] - 0.1, 1.06, 1.17, y + 0.985, 0.07, 3.0, n=4)
    with walls["left"]:
        kit.snow_cap(b, 2.59, 5.62, 0.12, 0.48, 1.215, 0.14, 2.7)
    with walls["back"]:
        for x in (7.4, 8.05):
            kit.snow_cap(b, x - 0.22, x + 0.22, 0.23, 0.67, 0.865, 0.11, x)


if __name__ == "__main__":
    art.run(__file__, {"Gasthof": gasthof(False), "GasthofSnow": gasthof(True)})
