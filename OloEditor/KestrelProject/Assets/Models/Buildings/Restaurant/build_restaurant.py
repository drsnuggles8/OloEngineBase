"""KESTREL 1950s mountain restaurant with its sun terrace (kestrel.building.restaurant, 20 x 8 x 16 m), plain and under snow.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_restaurant.py

A chalet with a balcony across its gable, a lower wing with the glazed dining room beside it, and in front of both the
terrace people come for (#2147): paving on a rubble wall, round tables under checked cloths, folding chairs, parasols, as
photographed at Mittelberg in 1956 and Igls in 1960.
"""

import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_alpine_kit as kit  # noqa: E402
import kestrel_art as art  # noqa: E402
import kestrel_village_kit as village  # noqa: E402

# The house: its walls' rectangle, the level of the ground floor (and of the terrace), and the foot of the boarding.
HX0, HX1, HZ0, HZ1 = -8.95, 1.75, -7.30, 1.35
BASE, FLOOR = 0.60, 3.20
MID, HALF = (HX0 + HX1) / 2, (HX1 - HX0) / 2
ROOF = kit.Roof(ridge=7.78, pitch=24.0, half_width=6.32, z0=HZ0 - 0.62, z1=HZ1 + 1.55)
# The wing, its ridge along X.
GX0, GX1, GZ0, GZ1 = 1.75, 9.05, -5.90, 0.60
WING = kit.Roof(ridge=5.05, pitch=21.0, half_width=4.02, z0=-(9.92 - (GX0 + GX1) / 2), z1=(GX0 + GX1) / 2 - (GX0 - 0.05))
WX, WZ = (GX0 + GX1) / 2, (GZ0 + GZ1) / 2
TERRACE = (-9.55, 9.55, 7.05)  # x0, x1, front edge
CHIMNEYS = ((-1.6, -3.4), (3.1, -5.2))  # in the house roof's frame: x across, z along
kit.FOUNDATION = kit.foundation(9.6, 7.9)

DOORS = {"front": (4.80, BASE, 5.90, 2.78), "left": (6.1, BASE, 7.05, 2.62)}
HOUSE = {
    "front": [(0.80, 1.42, 1.80, 2.72), (2.98, 1.42, 3.98, 2.72), (6.72, 1.42, 7.72, 2.72), (8.90, 1.42, 9.90, 2.72)],
    "right": [(6.9, 1.5, 7.8, 2.6)],
    "back": [(1.5, 1.5, 2.4, 2.6), (4.9, 1.75, 5.45, 2.5), (8.3, 1.5, 9.2, 2.6)],
    "left": [(1.1, 1.5, 2.0, 2.6), (3.6, 1.5, 4.5, 2.6)],
}
UPPER = {
    "front": [(1.35, 3.86, 2.25, 4.92), (3.35, 3.86, 4.25, 4.92), (4.87, 3.36, 5.83, 5.32), (6.45, 3.86, 7.35, 4.92), (8.45, 3.86, 9.35, 4.92), (4.92, 5.95, 5.78, 6.72)],
    "right": [],
    "back": [(2.4, 3.86, 3.3, 4.92), (4.9, 3.86, 5.8, 4.92), (7.4, 3.86, 8.3, 4.92)],
    "left": [(1.1, 3.86, 2.0, 4.72), (3.6, 3.86, 4.5, 4.72), (6.1, 3.86, 7.0, 4.72)],
}


def restaurant(snow: bool) -> art.Builder:
    b = art.Builder(finish=True)
    rng = random.Random(1936)
    walls = house(b, rng, snow)
    wing = dining_room(b, rng, snow)
    terrace(b, rng, snow)
    if snow:
        under_snow(b, walls, wing)
    return b


def house(b, rng, snow):
    width, depth = HX1 - HX0, HZ1 - HZ0
    with b.push((MID, 0, (HZ0 + HZ1) / 2)):
        kit.plinth(b, width + 0.12, depth + 0.12, BASE, seed=21, hidden=("front", "right"))
    walls = {"front": kit.Wall(b, (HX0, 0, HZ1), 0, width), "right": kit.Wall(b, (HX1, 0, HZ1), 90, depth), "back": kit.Wall(b, (HX1, 0, HZ0), 180, width), "left": kit.Wall(b, (HX0, 0, HZ0), 270, depth)}
    for name, wall in walls.items():
        gable = name in ("front", "back")
        with wall as w:
            door = [DOORS[name]] if name in DOORS else []
            village.plaster_wall(b, w, BASE - 0.04, FLOOR + 0.06, [*HOUSE[name], *door], reveal=0.13, uneven=0.008, cell=0.9 if name == "front" else 1.6, foot=BASE - 0.05)  # down past the paving, so no light shows between
            kit.board_wall(b, w, FLOOR, (lambda x: ROOF.y(x - HALF) - 0.015) if gable else (lambda x: ROOF.y(HALF) - 0.015), rng, openings=UPPER[name], storey=FLOOR - 0.7, board=0.235)
            for x0, y0, x1, y1 in HOUSE[name]:
                small = x1 - x0 < 0.65
                kit.casement(b, x0, y0, x1 - x0, y1 - y0, "glassDark" if small else "glassCheck" if name == "front" else "glassLace", rng, shutters=not small, bars=1 if small else 2, far=name != "front")
            for x0, y0, x1, y1 in UPPER[name]:
                if y1 - y0 > 1.5:
                    kit.plank_door(b, x0, y0, x1 - x0, y1 - y0, rng, reveal=0.05, way=1.0)  # onto the balcony
                else:
                    kit.casement(b, x0, y0, x1 - x0, y1 - y0, "glassLace", rng, bars=1, reveal=0.05, far=True)
            for x0, y0, x1, y1 in door:
                kit.plank_door(b, x0, y0, x1 - x0, y1 - y0, rng, opens="RestaurantDoor" if name == "front" else None)
            if name == "front":
                village.balcony(b, 0.55, width - 0.55, FLOOR + 0.14, 1.22, rng, brackets=1.92, post_top=lambda x: ROOF.y(x - HALF) - 0.30 if abs(x - HALF) > 4.0 else None)
                b.picture(width / 2 - 1.55, FLOOR + 0.38, 3.10, 0.58125, 1.272, 0.036, "TrimVillage:signRestaurant", "TrimJoinery:stain", margin=0.045)
                for x in (4.68, 6.02):
                    kit.lamp(b, x, 2.86, reach=0.34)
            elif name == "left":
                village.steps(b, (DOORS["left"][0] + DOORS["left"][2]) / 2, 1.25, BASE - 0.01, 0.06, 3, rng, going=0.22, film=0.50 if snow else 0.0)
                kit.firewood(b, 2.35, 0.02, 0.10, 0.95, 1.15, rng)
    with b.push((MID, 0, 0)):
        kit.roof_frame(b, ROOF, HALF, HZ0, HZ1, rng, purlins=(0.0, 0.42, 0.97), rafter=0.92, bevel=0.0)
        kit.shingles(b, ROOF, rng, covered=snow, ridge_boards=not snow, piece=0.85)
        for x, z in CHIMNEYS:
            kit.chimney(b, x, z, ROOF.y(x) - 0.12, ROOF.y(x) + 1.05, size=0.62)
        if not snow:
            village.gutter(b, ROOF, -1, down=HZ0 + 0.16, foot=0.05, wall=HALF)
    return walls


def dining_room(b, rng, snow):
    """One low storey, glazed towards the terrace from corner to corner."""
    width, depth = GX1 - GX0, GZ1 - GZ0
    with b.push((WX + 0.06, 0, WZ)):
        kit.plinth(b, width + 0.12, depth + 0.12, BASE, seed=22, hidden=("front", "left"))
    walls = {"front": kit.Wall(b, (GX0, 0, GZ1), 0, width), "right": kit.Wall(b, (GX1, 0, GZ1), 90, depth), "back": kit.Wall(b, (GX1, 0, GZ0), 180, width)}
    n, sill, head = 5, 1.32, 2.98
    pane = (width - 0.30) / n
    bays = [(0.15 + k * pane + 0.09, sill, 0.15 + (k + 1) * pane - 0.09, head) for k in range(n)]
    eave = WING.y(depth / 2) - 0.015
    with walls["front"] as w:
        kit.rendered_wall(b, w, BASE - 0.04, sill - 0.06, [], foot=BASE - 0.05)
        b.box((width / 2, sill - 0.03, 0.03), (width + 0.06, 0.10, 0.26), kit.HEWN, bevel=0.012)
        for x0, y0, x1, y1 in bays:
            kit.casement(b, x0, y0, x1 - x0, y1 - y0, "glassLace", rng, shutters=False, bars=2, reveal=0.05, casing=False, sill=False)
        for k in range(n + 1):
            b.box((0.15 + k * pane, (sill + head) / 2 + 0.03, -0.02), (0.19, head - sill + 0.04, 0.17), kit.HEWN, bevel=0.012)
        b.box((width / 2, (head + eave) / 2 + 0.03, 0.0), (width + 0.06, eave - head + 0.04, 0.20), kit.HEWN, bevel=0.014)
    for name in ("right", "back"):
        with walls[name] as w:
            gable = name == "right"
            holes = [(1.05, 1.45, 1.95, 2.65), (4.4, 1.45, 5.3, 2.65)] if gable else [(1.2, 1.5, 2.1, 2.6), (4.6, 1.5, 5.5, 2.6)]
            village.plaster_wall(b, w, BASE, FLOOR + 0.05 if gable else eave, holes, reveal=0.13, uneven=0.008, cell=1.6, foot=BASE)
            if gable:
                kit.board_wall(b, w, FLOOR, lambda x: WING.y(x - depth / 2) - 0.015, rng, storey=FLOOR - 0.8, board=0.235)
            for x0, y0, x1, y1 in holes:
                kit.casement(b, x0, y0, x1 - x0, y1 - y0, "glassLace", rng, far=True)
    with b.push((WX, 0, WZ), yaw=90):
        kit.roof_frame(b, WING, depth / 2, -(GX1 - WX), WX - GX0, rng, purlins=(0.0, 0.97), rafter=0.92, bevel=0.0)
        kit.shingles(b, WING, rng, covered=snow, ridge_boards=not snow, piece=0.85)
    return walls


def terrace(b, rng, snow):
    x0, x1, z1 = TERRACE
    top, back = BASE - 0.02, HZ1 + 0.02
    gap = (-1.25, 1.35)  # where the steps come up
    # Its walls: the front in two lengths beside the steps, and the two ends; a coping of slabs on top.
    for wall in (kit.Wall(b, (x0, 0, z1), 0, gap[0] - x0), kit.Wall(b, (gap[1], 0, z1), 0, x1 - gap[1]), kit.Wall(b, (x1, 0, z1), 90, z1 - GZ1), kit.Wall(b, (x0, 0, back), 270, z1 - back)):
        with wall as w:
            village.rubble_wall(b, w, 0.0, top, (), below=kit.FOUNDATION, rough=0.022, seed=4, cell=0.5)
    # Flagstones: the rubble map laid flat is the crazy paving of the time.
    for ax0, ax1, az0 in ((x0 + 0.02, HX1, back - 0.02), (HX1, x1 - 0.02, GZ1 - 0.02)):
        b.poly([(ax0, top, z1 - 0.02), (ax1, top, z1 - 0.02), (ax1, top, az0), (ax0, top, az0)], "RubbleStone")
    for a, c in ((x0, gap[0]), (gap[1], x1)):
        n = round((c - a) / 1.15)
        for k in range(n):
            kit.dressed(b, (a + (c - a) * (k + 0.5) / n, top + 0.012, z1 - 0.13), ((c - a) / n - 0.012, 0.075, 0.36), k + 3, bevel=0.012)
    village.steps(b, (gap[0] + gap[1]) / 2, gap[1] - gap[0] - 0.12, top + 0.02, z1 - 0.26, 4, rng, going=0.27, film=0.45 if snow else 0.0)
    for a, c in ((x0 + 0.12, gap[0] - 0.06), (gap[1] + 0.06, x1 - 0.12)):
        village.fence_rail(b, a, c, top + 0.04, z1 - 0.15, rng, step=2.4)
    for x, yaw, length, at in ((x0 + 0.14, -90, z1 - back - 0.4, (z1 + back) / 2), (x1 - 0.14, 90, z1 - GZ1 - 0.5, (z1 + GZ1) / 2)):
        with b.push((x, 0, at), yaw):
            village.fence_rail(b, -length / 2, length / 2, top + 0.02, 0.0, rng, step=2.4)
    village.signpost(b, 2.15, z1 - 1.15, 24.0, "TrimVillage:menu", 0.66, 0.96, top + 0.72, rng)
    # The furniture. In winter the snow lies on what nobody has wiped, and the parasols are furled.
    tables = [(-7.9, 3.0, 3), (-5.5, 5.3, 4), (-7.7, 5.7, 3), (-1.9, 3.9, 3), (4.4, 4.9, 3), (7.3, 3.6, 4)]
    shade = {1: False, 3: True, 5: False}
    for k, (x, z, seats) in enumerate(tables):
        village.table(b, x, top, z, k * 7 + 1, cloth=None if snow and k % 3 == 0 else "check" if k % 2 == 0 else "linen")
        first, seats = rng.uniform(0, 360), 3 if snow else seats
        for s in range(seats):
            turn = first + 360 / seats * s + rng.uniform(-14, 14)
            with b.push((x, top, z), turn):
                village.chair(b, 0, 0, -0.74 - rng.uniform(0, 0.12), rng.uniform(-9, 9), rng)
        if k in shade:
            village.parasol(b, x + 0.75, top, z - 0.75, k, closed=snow or shade[k])
    if snow:
        for k, (x, z, _) in enumerate(tables):
            if k % 3 == 0:
                kit.snow_cap(b, x - 0.42, x + 0.42, z - 0.42, z + 0.42, top + 0.742, 0.11, k + 0.5, n=6)


def under_snow(b, walls, wing):
    with b.push((MID, 0, 0)):
        kit.snow_roof(b, ROOF, 0.36, seed=5.5, holes=[(x, z, 0.48) for x, z in CHIMNEYS], nz=22, ns=32)
        kit.icicles(b, ROOF, random.Random(6), count=20)
        for x, z in CHIMNEYS:
            h = 0.31 + 0.10
            kit.snow_cap(b, x - h, x + h, z - h, z + h, ROOF.y(x) + 1.015, 0.16, 1.1 + x, n=7)
    with b.push((WX, 0, WZ), yaw=90):
        kit.snow_roof(b, WING, 0.33, seed=8.1, nz=16, ns=22)
    x0, x1, z1 = TERRACE
    top = BASE - 0.02

    def bank(side, x):
        """High behind the house; along the terrace wall what was shovelled over the railing; the steps clear."""
        if side == "front":
            return 0.52 * (1 - kit.smooth01((2.6 - abs(x - (x1 - x0) / 2 + 0.05)) / 0.9))
        return {"right": 0.60, "back": 0.95, "left": 0.55}[side]

    kit.snow_bank(b, (x0, HZ0, x1, z1), (-10.0, -8.0, 10.0, 8.0), bank, 4.4, step=1.15, rows=7)
    for name, wall in walls.items():
        with wall:
            for wx0, y0, wx1, _ in HOUSE[name]:  # the roof shelters the upper floor's sills
                kit.sill_snow(b, wx0, wx1, y0, wx0)
            if name == "front":
                y, width = FLOOR + 0.14, HX1 - HX0
                kit.snow_cap(b, 0.62, width - 0.62, 0.05, 1.06, y + 0.02, 0.12, 7.0, n=6)
                for a, c in ((0.65, 3.65), (7.05, width - 0.65)):
                    kit.snow_cap(b, a, c, 1.13, 1.24, y + 0.985, 0.075, a, n=4)
            elif name == "left":
                kit.snow_cap(b, 2.34, 3.33, 0.10, 0.46, 1.215, 0.13, 2.7)
    # Shovelled ridges against the railing and the house, and the caps on the rail.
    for a, c, za, zb, depth, seed in ((x0 + 0.25, -1.45, z1 - 0.95, z1 - 0.28, 0.34, 1.0), (1.55, x1 - 0.25, z1 - 0.95, z1 - 0.28, 0.38, 2.0), (x0 + 0.2, x0 + 0.95, HZ1 + 0.5, z1 - 0.9, 0.36, 3.0), (x1 - 0.95, x1 - 0.2, GZ1 + 0.4, z1 - 0.9, 0.40, 4.0)):
        kit.snow_cap(b, a, c, za, zb, top, depth, seed, n=6)
    for a, c in ((x0 + 0.10, -1.34), (1.44, x1 - 0.10)):
        kit.snow_cap(b, a, c, z1 - 0.23, z1 - 0.07, top + 0.04 + 0.98, 0.09, a, n=4)


if __name__ == "__main__":
    art.run(__file__, kit.door_parts(restaurant(False), "Restaurant", "RestaurantDoor") | kit.door_parts(restaurant(True), "Restaurant", "RestaurantDoor", snow="Snow"))
