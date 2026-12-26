"""KESTREL village Gasthof (scenery, #2147): plain and under snow.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_gasthof.py

The biggest house of the village and the finish the others are measured against. After the inn at Sistrans in 1960: walls thrown by
hand, round-headed dining-room windows in deep splayed reveals with a turned post, a nailed door in a stone portal, two carved bay
windows on plaster corbels with a small gallery of turned balusters, a painted garland, a gilded star on a wrought arm, slabs and
trodden snow along the street. It is called Stern after the star it hangs out, as inns everywhere are;
it means no real house. The player never enters it.
"""

import math
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_alpine_kit as kit  # noqa: E402
import kestrel_art as art  # noqa: E402
import kestrel_ski_kit as skis  # noqa: E402
import kestrel_village_kit as village  # noqa: E402

W, D, BACK = 14.40, 11.00, -0.55
BASE, FIRST, SECOND, EAVE = 0.38, 4.00, 6.95, 9.30  # top of the stone foot, the upper floors, where the gable's boards begin
ROOF = kit.Roof(ridge=12.35, pitch=22.0, half_width=8.10, z0=BACK - D / 2 - 0.75, z1=BACK + D / 2 + 1.35)
CHIMNEYS = ((-3.4, -2.2), (0.9, 1.4), (4.2, -3.6))
GREEN = "TrimJoinery:green"
kit.FOUNDATION = kit.foundation(W / 2 + 0.2, D / 2 + 1.6)

PORTAL = (6.25, BASE, 8.15, 3.28, "arch")
ARCHED = [(x - 0.74, 1.12, x + 0.74, 3.14, "arch") for x in (1.62, 4.22, 10.18, 12.78)]
BAYS = (2.92, 11.48)  # middles of the two bay windows
BALCONY = (2.48, 11.92)  # its five struts come down on the wall between the windows of the second floor
FRONT = {"first": [(x - 0.45, FIRST + 0.95, x + 0.45, FIRST + 2.30) for x in (5.55, 7.20, 8.85)],
         "second": [(x - 0.46, SECOND + 0.72, x + 0.46, SECOND + 1.86) for x in (1.45, 3.75, 6.05, 8.35, 10.65, 12.95)],
         "gable": [(6.72, EAVE + 0.10, 7.68, EAVE + 2.10), (4.75, EAVE + 0.55, 5.55, EAVE + 1.50), (8.85, EAVE + 0.55, 9.65, EAVE + 1.50)]}
SIDE = [(x - 0.48, y, x + 0.48, y + h) for y, h in ((1.45, 1.35), (FIRST + 0.95, 1.35), (SECOND + 0.72, 1.14)) for x in (1.70, 4.25, 6.80, 9.30)]
REAR = [(x - 0.44, y, x + 0.44, y + 1.15) for y in (1.60, FIRST + 1.05, SECOND + 0.75) for x in (2.2, 5.4, 9.0, 12.2) if (x, y) != (5.4, 1.60)]
# On the left is the kitchen: its door, a small larder window with a grille, and rooms whose windows are not all of one size.
KITCHEN = (6.45, BASE, 7.40, 2.48)
SIDE_LEFT = [(1.35, 1.45, 2.25, 2.75), (3.95, 1.85, 4.50, 2.50), (8.75, 1.40, 9.75, 2.75)] + [o for o in SIDE if o[1] > 3]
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
            holes = {"left": [KITCHEN, *SIDE_LEFT], "front": [(PORTAL[0] - 0.29, BASE, PORTAL[2] + 0.29, PORTAL[3] + 0.29, "arch", 0.0), *ARCHED, *FRONT["first"], *FRONT["second"]], "back": [*REAR, YARD]}.get(name, SIDE)
            village.plaster_wall(b, w, BASE, top, holes, reveal=0.24 if name != "front" else 0.30, foot=BASE, cell=0.85 if name == "front" else 1.6,
                                 flat=((0.3, SECOND, W - 0.3, SECOND + 0.45), (5.0, 1.2, 5.8, 2.3)) if name == "front" else ())
            if gabled:
                kit.board_wall(b, w, EAVE, lambda x: ROOF.y(x - W / 2) - 0.015, rng, openings=FRONT["gable"] if name == "front" else [(6.7, EAVE + 0.55, 7.7, EAVE + 1.5)], storey=EAVE - 0.95)
            if name == "front":
                facade(b, rng, snow)
            else:
                for box in {"back": REAR, "left": SIDE_LEFT}.get(name, SIDE):
                    low = box[1] < 3 and name != "back"
                    village.plain_window(b, box[0], box[1], box[2] - box[0], box[3] - box[1], reveal=0.24, shutter=GREEN if name != "back" and box[1] > 3 else None, snow=snow)
                    if low:
                        b.box(((box[0] + box[2]) / 2, box[1] - 0.045, 0.01), (box[2] - box[0] + 0.22, 0.09, 0.15), "LimeRenderGrey", bevel=0.014)
            if name == "back":
                village.plain_window(b, 6.7, EAVE + 0.55, 1.0, 0.95, reveal=0.05, casing="TrimJoinery:stain", snow=snow)
                kit.plank_door(b, YARD[0], YARD[1], YARD[2] - YARD[0], YARD[3] - YARD[1], rng, reveal=0.24, paint="TrimTimber:grey", glazed=False)
                village.steps(b, (YARD[0] + YARD[2]) / 2, 1.5, BASE - 0.01, 0.06, 2, rng, going=0.34, film=0.50 if snow else 0.0)
                for x, paint in ((7.4, "TrimJoinery:zinc"), (8.05, "TrimVillage:rust")):
                    village.drum(b, x, 0.0, 0.45, paint)
            elif name == "left":
                kitchen(b, rng, snow)
                kit.firewood(b, 2.45, 0.02, 0.12, 2.55, 1.15, rng, r=0.112)
    kit.roof_frame(b, ROOF, W / 2, rear, front, rng, purlins=(0.0, 0.34, 0.68, 0.98), rafter=0.95, bevel=0.0)
    kit.shingles(b, ROOF, rng, covered=snow, ridge_boards=not snow, piece=1.3)
    for side in (-1, 1):
        village.gutter(b, ROOF, side, down=front - 0.30 if side > 0 else rear + 0.25, foot=0.05, wall=W / 2)
    for x, z in CHIMNEYS:
        kit.chimney(b, x, z, ROOF.y(x) - 0.12, ROOF.y(x) + 1.30, size=0.70)
    if snow:
        under_snow(b, walls)
    b.settle(0.026, seed=4.0, still=[((-9.0, EAVE - 0.2, -8.0), (9.0, 15.0, 8.0))])  # the roof and its balcony
    return b


def facade(b, rng, snow):
    for x0, y0, x1, y1, _ in ARCHED:
        dining_window(b, x0, y0, x1, y1)
        if snow:
            kit.snow_cap(b, x0 - 0.05, x1 + 0.05, -0.17, 0.10, y0 - 0.013, 0.075, x0)
    entrance(b, rng)
    for x in BAYS:
        bay(b, x, rng, snow)
    for x0, y0, x1, y1 in FRONT["first"]:
        kit.casement(b, x0, y0, x1 - x0, y1 - y0, "glassLace", rng, reveal=0.20, shutters=False, bars=2)
        cornice(b, x0, x1, y1)
        if snow:
            kit.sill_snow(b, x0, x1, y0, x0, reveal=0.20)
            kit.snow_cap(b, x0 - 0.15, x1 + 0.15, 0.01, 0.11, y1 + 0.158, 0.05, x0 + 2)
    for x0, y0, x1, y1 in FRONT["second"]:
        kit.casement(b, x0, y0, x1 - x0, y1 - y0, "glassLace", rng, reveal=0.20, shutter=GREEN, bars=1, far=True, casing=False)
        if snow:
            kit.sill_snow(b, x0, x1, y0, x0, reveal=0.20)
    for k, (x0, y0, x1, y1) in enumerate(FRONT["gable"]):
        if k == 0:
            kit.plank_door(b, x0, y0, x1 - x0, y1 - y0, rng, reveal=0.05, way=0.9)
        else:
            village.plain_window(b, x0, y0, x1 - x0, y1 - y0, reveal=0.05, casing="TrimJoinery:stain", shutter=GREEN, snow=snow)
    # Painted on the wall: the inn's name over its door and a garland along the upper floor.
    for k in range(6):
        a, c = W / 2 - 2.05 + 4.10 * k / 6, W / 2 - 2.05 + 4.10 * (k + 1) / 6
        b.card([(a, FIRST - 0.17, 0.034), (c, FIRST - 0.17, 0.034), (c, FIRST + 0.3425, 0.034), (a, FIRST + 0.3425, 0.034)], "TrimWindow:innName", (k / 6, 0.0, (k + 1) / 6, 1.0))
    village.stucco_frame(b, W / 2 - 2.05, FIRST - 0.17, W / 2 + 2.05, FIRST + 0.3425)
    village.garland_strip(b, 0.45, W - 0.45, SECOND + 0.06, 0.36, 0.018)
    village.balcony(b, *BALCONY, EAVE + 0.08, 1.15, rng, brackets=2.3, post_top=None)
    for x in (5.38, 9.02):
        kit.lamp(b, x, 3.02, reach=0.36)
    star(b, 0.66, 6.02)
    b.picture(5.10, 1.32, 0.56, 0.815, 0.062, 0.040, "TrimVillage:menu", "TrimJoinery:stain", margin=0.035)
    street(b, rng, snow)
    for x in (1.95, 10.15):
        with b.push((0, 0.085, 0.10)):
            kit.bench(b, x, 0.0, 0.10, 2.2, rng)
            if snow:
                kit.snow_cap(b, x, x + 2.2, 0.09, 0.43, 0.466, 0.085, x)


def cornice(b, x0, x1, y):
    """The small roof over an upper window: a moulding in two steps."""
    kit.member(b, x0 - 0.13, y + 0.095, x1 + 0.13, y + 0.128, -0.01, 0.075, "TrimJoinery:stain", 0.008)
    kit.member(b, x0 - 0.16, y + 0.128, x1 + 0.16, y + 0.156, -0.01, 0.112, "TrimJoinery:stain", 0.008)


def kitchen(b, rng, snow):
    """The untidy side: the kitchen door with a lamp, the range's pipe up the wall, a grille before the larder, tubs that wait to be washed."""
    x0, y0, x1, y1 = KITCHEN
    kit.plank_door(b, x0, y0, x1 - x0, y1 - y0, rng, reveal=0.24, paint="TrimTimber:grey")
    village.tread(b, x0 - 0.22, x1 + 0.22, 0.02, 0.50, BASE - 0.02, 0.40, 2.2)
    kit.lamp(b, x1 + 0.34, 2.62, reach=0.30)
    a, c, e, g = SIDE_LEFT[1]
    for k in range(4):
        x = a + (e - a) * (k + 0.5) / 4
        b.tube((x, c - 0.03, 0.03), (x, g + 0.03, 0.03), 0.008, "TrimJoinery:iron", sides=6)
    for y in (c + 0.12, g - 0.12):
        b.box(((a + e) / 2, y, 0.03), (e - a + 0.14, 0.022, 0.010), "TrimJoinery:iron")
    px = 5.45  # the pipe of the kitchen range, held off the wall, up past the eave of the first floor
    b.pipe([(px, 1.75, -0.05), (px, 1.75, 0.20), (px, 4.02, 0.20)], 0.062, "TrimVillage:rust", sides=10, bend=0.09, steps=3)
    b.lathe((px, 4.02, 0.20), (0, 1, 0), [(0.062, 0.0), (0.062, 0.03), (0.125, 0.05), (0.0, 0.13)], "TrimVillage:rust", segments=10)
    for y in (2.35, 3.55):
        b.torus((px, y, 0.20), (0, 1, 0), 0.067, 0.007, "TrimJoinery:iron", segments=12, sides=5)
        b.tube((px, y, 0.13), (px, y, 0.0), 0.007, "TrimJoinery:iron", sides=5)
    for x, r, h, paint in ((8.10, 0.27, 0.42, "TrimJoinery:zinc"), (8.62, 0.20, 0.34, "TrimTimber:grey0")):
        b.lathe((x, 0.0, 0.38), (0, 1, 0), [(r * 0.86, -0.1), (r * 0.86, 0.0), (r, h), (r + 0.012, h + 0.012), (r - 0.012, h + 0.012), (r - 0.02, h - 0.03), (0.0, h - 0.05)], paint, segments=16)
        if snow:
            kit.snow_disc(b, x, h - 0.045, 0.38, r - 0.03, 0.10, x, over=0.0, sides=16)
    if snow:
        kit.snow_cap(b, x0 - 0.16, x0 + 0.12, 0.10, 0.44, BASE - 0.022, 0.05, 1.5)


def street(b, rng, snow):
    """Stone slabs along the front, laid by hand and worn, with what the feet of a winter's day leave before the door."""
    m = (PORTAL[0] + PORTAL[2]) / 2
    for low, high in ((-0.12, m - 1.67), (m + 1.67, W + 0.12)):  # up to the steps on both sides
        x = low
        while x < high - 0.01:
            long = rng.uniform(0.85, 1.45)
            long = high - x if high - x - long < 0.5 else long
            top = 0.085 + rng.uniform(-0.008, 0.008)
            village.tread(b, x + 0.005, x + long - 0.005, 0.04, 1.22 + rng.uniform(-0.03, 0.03), top, 0.34, x, worn=0.005)
            x += long
        b.box(((low + high) / 2, (-0.06 - kit.FOUNDATION) / 2, 0.61), (high - low - 0.06, -0.06 + kit.FOUNDATION, 1.04), "RubbleStone")
    if snow:
        # Shovelled to the edge of the street in a bank that opens before the door; thin remains where the shovel did not scrape.
        village.windrow(b, -0.95, m - 1.75, 1.12, 2.30, 0.27, 1.0, inner=0.06, ends=(True, True))
        village.windrow(b, m + 1.75, W + 0.80, 1.12, 2.30, 0.30, 2.0, inner=0.06, ends=(True, True))
        village.trodden(b, m - 1.95, m + 1.95, 0.98, 2.95, 4.2, [((m - 0.2, 0.95), (m + 0.3, 3.0)), ((m + 0.2, 0.95), (m - 1.2, 2.8)), ((m, 1.0), (m + 1.3, 2.7))], step=0.100)
        # Slabs and steps carry a trodden film, worn through where everybody walks.
        kit.snow_film(b, -0.10, m - 1.70, 0.05, 1.20, 0.086, 21.0, cover=0.50, step=0.140)
        kit.snow_film(b, m + 1.70, W + 0.10, 0.05, 1.20, 0.086, 22.0, cover=0.54, step=0.140)
        kit.snow_film(b, m - 1.42, m + 1.42, 0.12, 0.50, BASE - 0.012, 23.0, cover=0.44, lanes=((m, 0.55),), step=0.076, thick=0.014)
        kit.snow_film(b, m - 1.63, m + 1.63, 0.54, 0.96, BASE - 0.160, 24.0, cover=0.52, lanes=((m, 0.60),), step=0.076, thick=0.016)
        rng2 = random.Random(77)
        village.clods(b, [(rng2.uniform(m - 1.6, m + 1.6), rng2.uniform(1.15, 2.6)) for _ in range(5)] + [(rng2.uniform(-1.3, 0.0), rng2.uniform(-1.5, 1.4)) for _ in range(5)], rng2)
    # Who is inside has left these outside.
    for k, (x, long, paint) in enumerate(((9.40, 1.92, "honey"), (9.60, 2.10, "redLacquer"))):
        for side in (-1, 1):
            foot, lean, roll = (x + side * 0.046, 0.088 + (0.035 if side > 0 else 0.0), 0.46 - 0.05 * k), 0.40 - 0.05 * k, 0.020 * side + 0.05 * (k - 0.5)
            up = (roll, 1.0, -lean / 1.95)
            with b.push_axes(foot, (1, -roll, 0), up):
                skis.ski(b, long, paint, line=False, plain=True)
    village.broom(b, (5.32, 0.09, 0.30), (5.22, 1.255, 0.045), rng)


def dining_window(b, x0, y0, x1, y1):
    """A round-headed window of the dining room, deep in its splay: a dark oak frame, a turned post and a transom that carry four
    lights, thin cream sashes with small panes, and curtains behind the glass."""
    back, splay = -0.30, 0.10
    x0, x1, y1 = x0 + splay, x1 - splay, y1 - splay
    r, m = (x1 - x0) / 2, (x0 + x1) / 2
    spring = y1 - r
    oak, sash, f = "TrimJoinery:stain", "TrimJoinery:cream", 0.075
    kit.glazing(b, x0, y0, x1, y1, back + 0.028, "glassLace", 4, 5, backing=True)
    front = back + 0.105
    for a, c, e, g, z, sides in ((x0, y0, x0 + f, spring, front, "r"), (x1 - f, y0, x1, spring, front, "l"), (x0 + f, y0, x1 - f, y0 + f, front - 0.004, "t"), (x0, spring - 0.055, x1, spring + 0.055, front + 0.022, "tb")):
        kit.member(b, a, c, e, g, back, z, oak, 0.008, sides=sides)
    village.arc_board(b, m, spring, r - f, r, front, back, oak, n=20)
    # The post: square block, turned shaft with a swelling and two rings, square block.
    b.box((m, y0 + 0.13, front - 0.01), (0.10, 0.26, 0.10), oak, bevel=0.010)
    b.box((m, spring - 0.13, front - 0.01), (0.10, 0.15, 0.10), oak, bevel=0.010)
    low, high = y0 + 0.26, spring - 0.205
    shape = [(0.040, 0.0), (0.046, 0.02), (0.040, 0.045), (0.043, 0.5), (0.038, 0.955), (0.045, 0.98), (0.038, 1.0)]
    b.lathe((m, low, front - 0.01), (0, 1, 0), [(q, (high - low) * h) for q, h in shape], oak, segments=12)
    b.beam((m, spring + 0.05, front - 0.022), (m, y1 - f + 0.01, front - 0.022), 0.055, 0.05, oak)
    for side in (-1, 1):
        a0, a1 = sorted((m + side * 0.050, m + side * (r - f)))
        s, z = 0.034, back + 0.072
        for a, c, e, g, sides in ((a0, y0 + f, a0 + s, spring - 0.055, "r"), (a1 - s, y0 + f, a1, spring - 0.055, "l"), (a0 + s, y0 + f, a1 - s, y0 + f + s * 1.3, "t"), (a0 + s, spring - 0.055 - s, a1 - s, spring - 0.055, "b")):
            kit.member(b, a, c, e, g, back + 0.02, z, sash, 0.005, sides=sides)
        q0, q1 = y0 + f + s * 1.3, spring - 0.055 - s
        for k in (1, 2):
            y = q0 + (q1 - q0) * k / 3
            kit.member(b, a0 + s, y - 0.011, a1 - s, y + 0.011, back + 0.022, z - 0.012, sash, 0.004, sides="tb")
        kit.member(b, (a0 + a1) / 2 - 0.010, q0, (a0 + a1) / 2 + 0.010, q1, back + 0.022, z - 0.015, sash, 0.004, sides="lr")
        b.box((a0 + 0.018 if side > 0 else a1 - 0.018, (q0 + q1) / 2, z + 0.006), (0.014, 0.075, 0.013), "TrimJoinery:brass", bevel=0.003)
        # The head's quarter light: a sash that follows the curve, one bar fanning out.
        rq = r - f
        a0, a1 = (0.0, math.pi / 2) if side > 0 else (math.pi / 2, math.pi)
        village.arc_board(b, m, spring, rq - s, rq, z, back + 0.02, sash, a0, a1, n=9, inner=False)
        kit.member(b, *sorted((m + side * 0.028, m + side * rq))[:1], spring + 0.055, sorted((m + side * 0.028, m + side * rq))[1], spring + 0.055 + s, back + 0.02, z - 0.002, sash, 0.004, sides="t")
        b.beam((m + side * 0.05, spring + 0.075, z - 0.018), (m + side * rq * math.cos(0.80), spring + rq * math.sin(0.80), z - 0.018), 0.022, 0.028, sash, up=(0, 0, 1))
    b.box((m, y0 - 0.055, -0.10), (x1 - x0 + 2 * splay + 0.16, 0.085, 0.42), "LimeRenderGrey", bevel=0.016)  # the stone sill


def entrance(b, rng):
    x0, y0, x1, y1, _ = PORTAL
    r, m, spring, d = (x1 - x0) / 2, (x0 + x1) / 2, y1 - (x1 - x0) / 2, -0.24
    village.stone_arch(b, x0, y0, x1, y1, back=-0.30)
    kit.glazing(b, x0, spring, x1, y1, d - 0.03, "glassDark", 4, 1, backing=True)
    # One wrought design before the glass: a half sun, its rays ending in pairs of curls, inside a double ring.
    iron, z = "TrimJoinery:iron", d + 0.035
    for q, thick in ((r - 0.035, 0.011), (r - 0.085, 0.007), (0.15, 0.010)):
        b.pipe([(m + q * math.cos(math.pi * k / 20), spring + 0.02 + q * math.sin(math.pi * k / 20), z) for k in range(21)], thick, iron, sides=6, caps=False)
    for k in range(7):
        a = math.pi * (k + 0.5) / 7
        c, s = math.cos(a), math.sin(a)
        b.tube((m + 0.15 * c, spring + 0.02 + 0.15 * s, z), (m + (r - 0.09) * c, spring + 0.02 + (r - 0.09) * s, z), 0.0085, iron, sides=6)
        for way in (-1, 1):
            village.scroll(b, (m + 0.42 * c, spring + 0.02 + 0.42 * s, z), math.degrees(a) + way * 24, 0.155, way, 0.0065, iron, coils=1.25, plane="xy", fine=10)
    b.box((m, spring - 0.05, d + 0.045), (x1 - x0, 0.12, 0.12), "TrimTimber:hewn", bevel=0.012)
    village.nailed_door(b, x0 + 0.02, y0, x1 - x0 - 0.04, spring - 0.11 - y0, rng, reveal=0.20, opens="GasthofDoor")
    village.tread(b, x0 - 0.05, x1 + 0.05, -0.26, 0.10, BASE + 0.030, 0.26, 1.0, worn=0.020)  # the threshold
    for top, near, far, cuts in ((BASE - 0.010, 0.02, 0.52, (-1.45, 0.38, 1.45)), (BASE - 0.158, 0.02, 0.98, (-1.66, -0.55, 0.72, 1.66))):
        for k, (a, c) in enumerate(zip(cuts, cuts[1:])):
            village.tread(b, m + a + 0.004, m + c - 0.004, near, far, top + rng.uniform(-0.004, 0.004), 0.17 if far < 0.7 else 0.40, 3.0 * top + k, worn=0.016 if a < 0 < c else 0.007)
        b.box((m, (top - 0.13 - kit.FOUNDATION) / 2, (near + far) / 2 - 0.03), (cuts[-1] - cuts[0] - 0.05, top - 0.13 + kit.FOUNDATION, far - near - 0.10), "RubbleStone")
    for side, at in ((1, x0 + 0.035), (-1, x1 - 0.035)):
        for y in (y0 + 0.135, spring - 0.225):
            with b.part(kit.LEAF if side < 0 else kit.HOUSE):  # the right-hand leaf is the one that opens
                village.strap(b, at, y, -0.168, 0.60, side)
    b.approach("steps", (m - 1.3, BASE + 0.15, 0.40), (m + 1.3, BASE + 1.55, 1.95))


def bay(b, x, rng, snow):
    """A bay window: plaster swelling out of the wall as its corbel, and on it a carved timber box with a gallery of turned balusters,
    glazed on three sides, under a hood of shingles that turns up at its foot."""
    oak, sash = "TrimTimber:dark1", "TrimJoinery:cream"
    half, deep, floor = 0.86, 0.66, FIRST + 0.74
    # The corbel, drawn from below upwards: (height, half width, depth). Its three sides are one skin with soft corners.
    rings = [(FIRST - 0.62, 0.05, 0.004), (FIRST - 0.60, 0.115, 0.045), (FIRST - 0.55, 0.175, 0.090), (FIRST - 0.44, 0.255, 0.135), (FIRST - 0.30, 0.355, 0.205), (FIRST - 0.16, 0.470, 0.300), (FIRST - 0.03, 0.590, 0.415), (FIRST + 0.07, 0.690, 0.510), (FIRST + 0.14, 0.748, 0.568), (FIRST + 0.20, 0.770, 0.590), (floor - 0.03, 0.770, 0.590)]

    def skin(u, v):
        y, hx, dz = rings[round(v * (len(rings) - 1))]
        e = min(0.085, dz * 0.45)
        way = [(-hx, 0.0), (-hx, dz * 0.5), (-hx, dz - e), (-hx + 0.3 * e, dz - 0.3 * e), (-hx + e, dz), (0.0, dz), (hx - e, dz), (hx - 0.3 * e, dz - 0.3 * e), (hx, dz - e), (hx, dz * 0.5), (hx, 0.0)]
        px, pz = way[round(u * 10)]
        swell = 1 + 0.045 * kit.wild(px * 2.2, y * 2.6, x) + 0.02 * kit.wild(px * 7, y * 7, x + 1)
        return (x + px * swell, y, pz * swell - 0.012)

    b.sheet(skin, 10, len(rings) - 1, "LimeRender", facing=(0, 0, 1))
    with b.push((x, 0, deep)):
        village.garland_strip(b, -0.62, 0.62, FIRST + 0.27, 0.26, -0.069)
    # The platform and its carved apron.
    b.box((x, floor, (deep + 0.17) / 2), (2 * half + 0.34, 0.055, deep + 0.17), oak, bevel=0.012)
    b.box((x, floor - 0.05, (deep + 0.10) / 2), (2 * half + 0.20, 0.05, deep + 0.10), oak, bevel=0.010)
    village.scallops(b, x - half - 0.12, x + half + 0.12, floor - 0.072, deep + 0.125, oak)
    for side in (-1, 1):
        with b.push((x + side * (half + 0.12), 0, (deep + 0.13) / 2), yaw=90 * side):
            village.scallops(b, -(deep + 0.13) / 2, (deep + 0.13) / 2, floor - 0.072, 0.0, oak)
        px = x + side * (half - 0.03)  # a carved console under each corner
        outline = [(px - 0.045, floor - 0.07, 0.56), (px - 0.045, floor - 0.07, deep + 0.09), (px - 0.045, floor - 0.13, deep + 0.075), (px - 0.045, floor - 0.19, deep + 0.03), (px - 0.045, floor - 0.27, deep + 0.02), (px - 0.045, floor - 0.34, deep - 0.05), (px - 0.045, floor - 0.36, 0.56)]
        b.plate(outline, (1, 0, 0), 0.09, oak, bevel=0.008)
    # The gallery stands a hand's breadth before the glass.
    out, top = deep + 0.115, floor + 0.315
    for y, thick, wide in ((floor + 0.05, 0.030, 0.050), (top, 0.036, 0.075)):
        b.box((x, y, out), (2 * half + 0.26, thick, wide), oak, bevel=0.008)
        for side in (-1, 1):
            b.box((x + side * (half + 0.095), y, out / 2), (wide, thick, out), oak, bevel=0.008)
    turned = [(0.012, 0.0), (0.019, 0.06), (0.012, 0.14), (0.022, 0.38), (0.011, 0.68), (0.018, 0.80), (0.013, 1.0)]
    n = 17
    spots = [(x - half - 0.06 + (2 * half + 0.12) * k / (n - 1), out) for k in range(n)] + [(x + side * (half + 0.095), 0.10 + (out - 0.18) * k / 5) for side in (-1, 1) for k in range(6)]
    for px, pz in spots:
        b.lathe((px, floor + 0.065, pz), (0, 1, 0), [(q, 0.232 * h) for q, h in turned], oak, segments=5)
    # The box: posts, sill, head, and in each opening a sash with its own room behind it.
    sill, head = floor + 0.30, floor + 1.62
    for side in (-1, 1):
        for pz in (0.05, deep - 0.05):
            b.box((x + side * (half - 0.05), (floor + head + 0.10) / 2, pz), (0.10, head + 0.10 - floor, 0.10), oak, bevel=0.010)
    b.box((x, (floor + sill) / 2 + 0.02, deep / 2 - 0.02), (2 * half - 0.10, sill - floor, deep - 0.05), oak)
    with b.push((x, 0, deep - 0.07)):
        lights(b, -half + 0.10, half - 0.10, sill, head, 3, oak, sash)
    for side in (-1, 1):
        with b.push((x + side * (half - 0.07), 0, deep / 2), yaw=90 * side):
            lights(b, -deep / 2 + 0.10, deep / 2 - 0.10, sill, head, 1, oak, sash)
    # Head beam, a row of dentils, a cornice in two steps.
    b.box((x, head + 0.07, deep / 2), (2 * half + 0.02, 0.14, deep + 0.02), oak, bevel=0.010)
    b.box((x, head + 0.215, deep / 2 + 0.035), (2 * half + 0.16, 0.05, deep + 0.09), oak, bevel=0.010)
    b.box((x, head + 0.262, deep / 2 + 0.065), (2 * half + 0.27, 0.045, deep + 0.15), oak, bevel=0.010)
    b.box((x, head + 0.165, deep / 2), (2 * half - 0.01, 0.06, deep - 0.005), kit.DARK[2])
    for k in range(19):
        b.box((x - half + 0.02 + (2 * half - 0.04) * k / 18, head + 0.165, deep + 0.018), (0.042, 0.050, 0.050), oak)
    for side in (-1, 1):
        for k in range(6):
            b.box((x + side * (half + 0.018), head + 0.165, 0.05 + (deep - 0.10) * k / 5), (0.050, 0.050, 0.042), oak)
    # The hood: flat at its foot, steep above.
    y0, e = head + 0.285, 0.21
    foot = [(x - half - e, y0, 0.0), (x - half - e, y0, deep + e), (x + half + e, y0, deep + e), (x + half + e, y0, 0.0)]
    knee = [(x - half * 0.84, y0 + 0.17, 0.0), (x - half * 0.84, y0 + 0.17, deep * 0.80), (x + half * 0.84, y0 + 0.17, deep * 0.80), (x + half * 0.84, y0 + 0.17, 0.0)]
    peak = [(x - half * 0.40, y0 + 0.66, 0.0), (x - half * 0.40, y0 + 0.66, 0.03), (x + half * 0.40, y0 + 0.66, 0.03), (x + half * 0.40, y0 + 0.66, 0.0)]
    b.poly([foot[0], foot[3], foot[2], foot[1]], kit.DARK[1])
    for low, high in ((foot, knee), (knee, peak)):
        for k in range(3):
            village.shingled_face(b, low[k], low[k + 1], high[k], high[k + 1], rng, course=0.135, damp=False)
        for k in (1, 2):
            village.hip_boards(b, (low[k][0], low[k][1] + 0.012, low[k][2]), (high[k][0], high[k][1] + 0.012, high[k][2]), "TrimTimber:grey1", 0.055)
    if snow:
        for k in range(3):
            village.snow_slope(b, [(foot[k], foot[k + 1]), (knee[k], knee[k + 1]), (peak[k], peak[k + 1])], 0.085, x + k)
        kit.snow_cap(b, x - half - 0.12, x + half + 0.12, out - 0.036, out + 0.036, top + 0.018, 0.06, x + 1, n=5)
        for side in (-1, 1):
            kit.snow_cap(b, x + side * (half + 0.095) - 0.036, x + side * (half + 0.095) + 0.036, 0.05, out - 0.05, top + 0.018, 0.05, x + side, n=5)


def lights(b, x0, x1, y0, y1, count, oak, sash):
    """`count` tall lights side by side between dark posts, each with a cream sash of six panes."""
    for k in range(count):
        a, c = x0 + (x1 - x0) * k / count, x0 + (x1 - x0) * (k + 1) / count
        if k:
            kit.member(b, a - 0.032, y0, a + 0.032, y1, 0.0, 0.082, oak, 0.007, sides="lr")
        a, c = a + (0.032 if k else 0.0), c - (0.032 if k < count - 1 else 0.0)
        kit.glazing(b, a, y0, c, y1, 0.012, "glassLace", 2, 3, backing=True)
        s, z = 0.036, 0.050
        for p, q, u, v, sides in ((a, y0, a + s, y1, "r"), (c - s, y0, c, y1, "l"), (a + s, y0, c - s, y0 + s * 1.3, "t"), (a + s, y1 - s, c - s, y1, "b")):
            kit.member(b, p, q, u, v, 0.0, z, sash, 0.005, sides=sides)
        kit.member(b, (a + c) / 2 - 0.011, y0 + s, (a + c) / 2 + 0.011, y1 - s, 0.004, z - 0.013, sash, 0.004, sides="lr")
        for t in (0.36, 0.70):
            y = y0 + (y1 - y0) * t
            kit.member(b, a + s, y - 0.011, c - s, y + 0.011, 0.004, z - 0.010, sash, 0.004, sides="tb")


def star(b, x, y):
    """The inn's sign: a gilded star in a ring, hung on two links from a wrought arm full of scrolls."""
    reach, iron = 1.62, "TrimJoinery:iron"
    b.box((x, y - 0.28, 0.010), (0.075, 1.10, 0.020), iron, bevel=0.004)
    for end in (0.24, -0.80):
        b.plate([(x - 0.037, y + end, 0.0), (x + 0.037, y + end, 0.0), (x + 0.05, y + end + 0.05 * (1 if end > 0 else -1), 0.0), (x, y + end + 0.12 * (1 if end > 0 else -1), 0.0), (x - 0.05, y + end + 0.05 * (1 if end > 0 else -1), 0.0)][:: 1 if end > 0 else -1], (0, 0, 1), 0.012, iron)
    for up in (0.12, -0.66):
        b.lathe((x, y + up, 0.018), (0, 0, 1), [(0.016, 0.0), (0.012, 0.010), (0.0, 0.013)], iron, segments=8)
    b.tube((x, y, 0.0), (x, y, reach), 0.016, iron, sides=8, radius_b=0.013)
    b.lathe((x, y, reach), (0, 0, 1), [(0.013, 0.0), (0.030, 0.014), (0.036, 0.040), (0.026, 0.066), (0.010, 0.085), (0.0, 0.115)], "TrimJoinery:brass", segments=12)
    b.pipe([(x, y - 0.74, 0.02), (x, y - 0.60, 0.42), (x, y - 0.30, 0.82), (x, y - 0.03, 1.06)], 0.012, iron, sides=7, bend=0.22, steps=4)
    # Scrolls above the arm and in the corner under it.
    for start, turn, size, way in (((x, y + 0.02, 0.10), 78, 0.30, -1), ((x, y + 0.02, 0.62), 78, 0.26, -1), ((x, y + 0.02, 1.06), 78, 0.21, -1), ((x, y - 0.03, 0.12), -62, 0.29, 1), ((x, y - 0.03, 0.80), 246, 0.24, -1), ((x, y - 0.50, 0.06), 40, 0.20, -1)):
        village.scroll(b, start, turn, size, way, 0.0095)
    z, low, ring = reach - 0.46, y - 0.62, 0.40
    for dz in (-0.17, 0.17):
        rise = math.sqrt(ring * ring - dz * dz)
        for k in range(3):  # links, each turned across the last
            h = (0.62 - rise) / 3
            b.torus((x, low + rise + h * (k + 0.5), z + dz), (1, 0, 0) if k % 2 else (0, 0, 1), h * 0.52, 0.0055, iron, segments=12, sides=5)
    b.torus((x, low, z), (1, 0, 0), ring, 0.017, "TrimJoinery:brass", segments=44, sides=8)
    b.torus((x, low, z), (1, 0, 0), ring - 0.032, 0.006, "TrimJoinery:brass", segments=44, sides=5)
    points = [(low + r * math.cos(math.tau * k / 16), z + r * math.sin(math.tau * k / 16)) for k in range(16) for r in (0.355 if k % 4 == 0 else 0.29 if k % 2 == 0 else 0.135,)]
    for side in (-1, 1):  # two flat pyramids back to back: every ray has an edge that catches the light
        tip = (x + side * 0.052, low, z)
        for s, t in zip(points, points[1:] + points[:1]):
            b.poly([tip, (x, *s), (x, *t)] if side > 0 else [tip, (x, *t), (x, *s)], "TrimJoinery:brass")
        b.lathe((x + side * 0.040, low, z), (side, 0, 0), [(0.050, 0.0), (0.046, 0.012), (0.024, 0.026), (0.0, 0.030)], "TrimJoinery:brass", segments=16)
    for k in range(0, 16, 4):  # it is held in the ring at four points
        a = math.tau * k / 16
        b.tube((x, low + 0.35 * math.cos(a), z + 0.35 * math.sin(a)), (x, low + 0.385 * math.cos(a), z + 0.385 * math.sin(a)), 0.006, "TrimJoinery:brass", sides=6)


def under_snow(b, walls):
    kit.snow_roof(b, ROOF, 0.38, seed=6.1, holes=[(x, z, 0.52) for x, z in CHIMNEYS], nz=26, ns=28)
    kit.icicles(b, ROOF, random.Random(4), count=11, longest=0.46)
    for x, z in CHIMNEYS:
        h = 0.35 + 0.10
        kit.snow_cap(b, x - h, x + h, z - h, z + h, ROOF.y(x) + 1.265, 0.17, 1.1 + x, n=6)

    def bank(side, x):
        """The village street runs along the front and is swept to the wall; the rest lies."""
        if side == "front":
            return 0.03
        # Beside the slabs it is shovelled away; the sides' frames begin and end at the kerb, 1.24 m before the house.
        open_ = kit.smooth01((x - 1.35) / 0.9) if side == "right" else kit.smooth01((D - 0.10 - x) / 0.9) if side == "left" else 1.0
        return 0.03 + open_ * {"right": 0.62, "back": 0.80 if x < 3.6 or x > 9.0 else 0.10, "left": 0.62 if x < 2.0 else 0.18 if x < 8.9 else 0.45}[side]

    kit.snow_bank(b, (-W / 2, BACK - D / 2, W / 2, BACK + D / 2 + 1.24), (-8.9, -7.7, 8.9, 7.9), bank, 3.8, step=0.80, rows=9)
    with walls["front"]:
        y = EAVE + 0.08
        kit.snow_cap(b, BALCONY[0] + 0.05, BALCONY[1] - 0.05, 0.05, 1.0, y + 0.02, 0.12, 7.0, n=6)
        kit.snow_cap(b, BALCONY[0] + 0.1, BALCONY[1] - 0.1, 1.06, 1.17, y + 0.985, 0.07, 3.0, n=4)
    with walls["left"]:
        kit.snow_cap(b, 2.44, 5.02, 0.12, 0.48, 1.215, 0.14, 2.7)
    with walls["back"]:
        for x in (7.4, 8.05):
            kit.snow_cap(b, x - 0.22, x + 0.22, 0.23, 0.67, 0.865, 0.11, x)


if __name__ == "__main__":
    art.run(__file__, kit.door_parts(gasthof(False), "Gasthof", "GasthofDoor", clear=BASE + 0.034) | kit.door_parts(gasthof(True), "Gasthof", "GasthofDoor", clear=BASE + 0.034, snow="Snow"))
