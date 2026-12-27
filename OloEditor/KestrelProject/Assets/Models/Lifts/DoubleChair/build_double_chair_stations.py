"""KESTREL 1950s double chairlift: the valley (drive) and top (return) stations, bare and under snow.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_double_chair_stations.py

The tower and the chair are build_double_chair.py's. See README.md beside this file for the attachment points.
"""

import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_alpine_kit as kit  # noqa: E402
import kestrel_art as art  # noqa: E402
import kestrel_lift_kit as lift  # noqa: E402
import kestrel_slope_kit as slope  # noqa: E402
import kestrel_station_kit as st  # noqa: E402

WHEEL = 3.6  # the bullwheel's plane
RADIUS = 2.1  # half the gauge
HALF = 3.36  # the halls' posts: a chair passes 2.85 m from the wheel's axis
FLOOR = 0.46
PLATE = 4.42
GUIDE = 2.70  # the guide wheels stand this far before the axle: up to there the ropes run level
DECK = 1.06  # the boarding deck: the seat is then 0.62 m above it


EDGE = 1.80  # where the ramp ends and the deck begins
CRIB = 1.72  # the boards that hold the ramp towards the wheel


def crib(b: art.Builder, level, tones):
    """The boards that hold the ramp's snow inside the hall: three courses on edge, nailed to stakes, their upper one following the slope."""
    for (xa, za), (xc, zc) in (((HALF - 0.12, 0.05), (CRIB - 0.03, 0.05)), ((CRIB - 0.03, 0.05), (CRIB - 0.03, EDGE + 0.05))):
        ya, yc = level(xa, za) + 0.05, level(xc, zc) + 0.05
        along = zc == za
        n = 3
        for k in range(n):  # the courses share the height at each end, so none of them shows a wedge
            fa, fc = FLOOR + 0.03 + (ya - FLOOR - 0.03) * (k + 0.5) / n, FLOOR + 0.03 + (yc - FLOOR - 0.03) * (k + 0.5) / n
            ha = (min(ya, yc) - FLOOR - 0.03) / n
            b.beam((xa, fa, za), (xc, fc, zc), max(ha, 0.09), 0.032, tones[k % len(tones)], up=(0, 1, 0), bevel=0.006)
        for f in (0.06, 0.52, 0.95):
            x, z = xa + (xc - xa) * f, za + (zc - za) * f
            y = ya + (yc - ya) * f + 0.03
            off = (0.0, -0.045) if along else (-0.045, 0.0)
            b.box((x + off[0], (FLOOR + 0.03 + y) / 2, z + off[1]), (0.07, y - FLOOR - 0.03, 0.055) if along else (0.055, y - FLOOR - 0.03, 0.07), kit.HEWN, bevel=0.006)


def valley(snow: float = 0.0) -> art.Builder:
    """The drive under a boarded timber hall: guests come in at the side, up a snow ramp to the deck, and leave through the open front."""
    b = art.Builder(finish=True)
    rng = random.Random(1958)
    z0, z1 = -3.32, 3.32
    full = z1 - z0 + 0.22
    sides = {
        "front": [(0.0, 2 * HALF + 0.22, PLATE + 0.02, None, ())],
        "back": [(0.0, 2 * HALF + 0.22, FLOOR - 0.10, None, ((0.95, 1.55, 1.30, 1.15), (4.70, 1.55, 1.30, 1.15)))],
        "left": [(0.0, full, FLOOR - 0.10, None, ((1.12, 1.55, 1.30, 1.15),))],
        # The right wall's frame starts at the front: a parapet beside the deck, the way in, then boards to the back.
        "right": [(0.0, 1.98, FLOOR - 0.10, 2.12, ()), (3.42, full, FLOOR - 0.10, None, ((0.95, 1.55, 1.30, 1.15),))],
    }
    walls, roof = st.hall(b, rng, HALF, z0, z1, PLATE, 24.0, sides, storey=FLOOR - 0.75, floor=FLOOR, snow=snow, seed=8.0)
    # The drive in the middle of the floor: motor, brake, bevel gear and the shaft up to the wheel.
    lift.pedestal(b, WHEEL, 0.98, 0.98, FLOOR + 0.03)
    lift.bullwheel(b, WHEEL, RADIUS, spokes=10)
    st.guide_post(b, RADIUS, WHEEL, GUIDE, FLOOR + 0.03, above=True, way=1, rake=-0.85)
    y = FLOOR + 0.03
    b.lathe((0, y, 0), (0, 1, 0), [(0.40, 0.0), (0.40, 0.05), (0.33, 0.09), (0.31, 0.46), (0.23, 0.58), (0.11, 0.62), (0.11, 0.72), (0.0, 0.72)], lift.GREY, segments=22)
    st.gearbox(b, (0, y + 0.33, -0.52), (0.42, 0.46, 0.44), flange_top=False)
    b.tube((0, y + 0.36, -0.72), (0, y + 0.36, -1.25), 0.042, lift.STEEL, sides=10, caps=False)
    st.coupling(b, (0, y + 0.36, -0.98), (0, 0, 1), 0.105)
    b.lathe((0, y + 0.36, -1.12), (0, 0, 1), [(0.05, -0.05), (0.19, -0.05), (0.19, 0.05), (0.05, 0.05)], lift.STEEL, segments=22)  # the brake drum
    for sx in (-1, 1):
        b.box((sx * 0.215, y + 0.33, -1.12), (0.045, 0.34, 0.085), lift.GREEN, bevel=0.006)
        b.box((sx * 0.215, y + 0.08, -1.12), (0.07, 0.16, 0.11), lift.GREEN, bevel=0.006)
    b.box((0, y + 0.53, -1.12), (0.50, 0.035, 0.05), lift.GREEN, bevel=0.005)
    st.motor(b, (0, y + 0.36, -1.22), length=0.78, radius=0.27, axis=(0, 0, -1), box_side=(1, 0, 0))
    b.box((0, y + 0.055, -1.58), (0.56, 0.11, 0.62), lift.GREEN, bevel=0.008)
    # Boarding: guests stay on their skis (#2332). A ramp of packed snow comes in at the side door, over the sill and up to the deck, between boards; the
    # deck lies under packed snow as well. The heights are the way's, in station_ways.json.
    grey = kit.GREY + ("TrimTimber:brown0",)
    way = st.WAYS["DoubleChairValley"]["in"]
    inside, outside = st.heights_of(way), st.heights_of(way[:6])  # behind the wall the deck stands higher than the ramp beside it

    def level(x: float, z: float) -> float:
        a, c = inside(x, z)[0], outside(x, z)[0]
        return a + (c - a) * kit.smooth01((x - 2.75) / 0.60) * kit.smooth01((1.75 - z) / 0.4)

    lift.deck(b, 1.02, 3.22, EDGE, 3.62, DECK - 0.05, 8, grey, ground=-FLOOR)
    st.trodden_floor(b, (1.04, EDGE - 0.02, 3.20, 3.60), lambda x, z: level(x, z) + (DECK - level(x, z)) * kit.smooth01((z - EDGE) / 0.5), 5.0, rims=(1, 0, 1, 1))
    st.trodden_floor(b, (CRIB, 0.075, HALF + 0.12, EDGE), level, 5.0, rims=(0, 0, 0, 0))
    crib(b, level, grey)
    st.snow_ramp(b, way[:6], (HALF + 0.12, -1.75, 6.3, 2.75), 0.66, 6.0, lane=st.lane_of(st.WAYS["DoubleChairValley"]["queue"], 0.62))
    st.snow_seam(b, (HALF + 0.09, 0.075, HALF + 0.36, 1.42), level, lambda x, z: outside(x, z)[0], 5.0)  # the two meet in the doorway, which ends there
    lift.railing(b, [(1.50, FLOOR + 0.03, 0.42), (1.50, FLOOR + 0.03, 1.30)])
    lift.railing(b, [(3.12, DECK - 0.05, EDGE + 0.08), (3.12, DECK - 0.05, 3.50)])
    lift.railing(b, [(-1.45, FLOOR + 0.03, 1.42), (-0.2, FLOOR + 0.03, 1.42), (0.92, FLOOR + 0.03, 1.42)])
    lift.signal_post(b, 1.13, DECK - 0.05, 3.46)  # beside the attendant, out of the guests' way
    # The way in: a lamp, the sign, and a notice for the queue.
    with walls["right"]:
        cx = 2.70
        b.box((cx, 3.02, 0.0), (1.62, 0.18, 0.17), kit.HEWN, bevel=0.010)
        b.picture(cx - 0.80, 3.24, 1.60, 0.32, 0.075, 0.030, "TrimSigns:doppellift", "TrimJoinery:stain", margin=0.035)
        kit.lamp(b, cx, 3.78, reach=0.40)
        b.picture(1.36, 1.42, 0.44, 0.4375, 0.072, 0.024, "TrimSigns:queue", st.PLANKS[1], margin=0.015)
        kit.bench(b, 4.30, 0.0, 0.07, 1.45, rng, below=st.DEEP)
    with walls["back"]:
        b.picture(HALF + 0.11 - 0.95, PLATE + 0.28, 1.90, 0.38, 0.070, 0.030, "TrimSigns:doppellift", "TrimJoinery:stain", margin=0.035)
    # What the attendant left inside: a shovel at the post, a coil of rope, a stack of blankets on the bench.
    with b.push((-HALF + 0.30, 0, 2.2), 90):
        kit.bench(b, -0.7, FLOOR + 0.02, -0.12, 1.40, rng, below=0.0)
        for k in range(4):
            b.box((-0.32 + rng.uniform(-0.02, 0.02), FLOOR + 0.515 + 0.055 * k, 0.14 + rng.uniform(-0.01, 0.01)), (0.46, 0.052, 0.34), "TrimJoinery:red" if k % 2 else "TrimJoinery:stain", yaw=rng.uniform(-4, 4), bevel=0.018)
    if snow:
        limit = (-HALF - 2.05, z0 - 2.05, HALF + 2.05, z1 + 0.95)

        def height(side: str, x: float) -> float:
            if side == "front":
                return 0.10
            if side == "right":
                way = min(1.0, max(0.0, (abs(x - 2.70) - 0.75) / 1.1))
                bench = min(1.0, max(0.0, (abs(x - 5.0) - 0.75) / 0.9))
                return 0.06 + 0.42 * kit.smooth01(way) * kit.smooth01(bench)
            return 0.50

        slope.snow_bank(b, (-HALF - 0.19, z0 - 0.19, HALF + 0.19, z1 + 0.19), limit, height, 4.0, below=2.05)
        with walls["right"]:
            slope.snow_pad(b, 4.36, 5.68, 0.10, 0.46, 0.468, 0.10, 3.0)
            slope.snow_line(b, (0.05, 2.12, 0.03), (1.95, 2.12, 0.03), 0.10, 0.12, 2.0)
    st.snow_shovel(b, (HALF + 0.42, 0.0, -1.70), (HALF + 0.17, 1.30, -1.78))
    if snow:
        slope.snow_heap(b, HALF + 1.55, 2.35, 0.55, 1.05, 0.44, 33.0, yaw=-5.0, below=1.4, rings=14, sides=36)
        for cx, cz, spread, count, size in ((HALF + 1.4, 2.2, 1.2, 9, 0.080), (0.5, z1 + 0.75, 1.6, 7, 0.055)):
            slope.snow_clods(b, rng, cx, cz, spread, count, size)
    return st.keep_clear(b, "DoubleChairValley")


def top(snow: float = 0.0) -> art.Builder:
    """The return: the wheel on its carriage in a hall open to the line, the weight in a boarded shaft behind it."""
    b = art.Builder(finish=True)
    rng = random.Random(1959)
    z0, z1 = -3.10, 3.34
    full = z1 - z0 + 0.22
    grey = kit.GREY * 4 + ("TrimTimber:brown0",)  # silvered by the weather, a board or two renewed
    wide = 2 * HALF + 0.22
    sides = {
        "front": [(0.0, wide, FLOOR - 0.10, None, ((0.95, 1.55, 1.25, 1.05), (4.75, 1.55, 1.25, 1.05)))],
        "back": [(0.0, wide, PLATE + 0.02, None, ())],
        "left": [(0.0, full, FLOOR - 0.10, None, ())],
        # The right wall's frame starts uphill: boards beside the wheel, then the way out down the ramp.
        "right": [(0.0, 3.92, FLOOR - 0.10, None, ((1.35, 1.55, 1.25, 1.05),))],
    }
    walls, roof = st.hall(b, rng, HALF, z0, z1, PLATE, 24.0, sides, floor=FLOOR, snow=snow, seed=14.0)
    frame = st.tension_carriage(b, 1.02, -1.75, 1.95, FLOOR + 0.02)
    lift.pedestal(b, WHEEL, 0.82, 0.82, frame)
    lift.bullwheel(b, WHEEL, RADIUS, spokes=10)
    st.guide_post(b, RADIUS, WHEEL, -GUIDE, FLOOR + 0.02, above=False, way=-1, rake=-0.70)
    b.box((0, frame - 0.08, 0.98), (0.10, 0.10, 0.20), lift.GREEN, bevel=0.01)
    st.weight_tower(b, 4.30, 4.55, frame - 0.08, 3.62, 5, 0.95)
    # The shaft's boards: closed to the weather side, open to the south so the weight can be read against its scale.
    for k in range(6):
        x = -0.78 + 0.312 * k
        b.box((x, 2.55, 4.30 + 0.52), (0.304, 4.50, 0.024), rng.choice(grey), bevel=0.004)
    for k in range(5):
        z = 3.60 + 0.268 * k
        b.box((-0.80, 2.60, z), (0.024, 4.62, 0.262), rng.choice(grey), bevel=0.004)
    for y in (1.0, 2.6, 4.2):
        b.box((0, y, 4.30 + 0.495), (1.60, 0.09, 0.03), kit.HEWN, bevel=0.005)
    lid = [(-0.92, 5.06, 3.47), (0.96, 5.06, 3.47), (0.96, 4.80, 4.98), (-0.92, 4.80, 4.98)]
    b.plate(lid, (0, 1, 0.17), 0.030, "TrimJoinery:zinc", bevel=0.004)
    for z in (3.56, 4.80):  # the open side's posts carry the lid
        y = 5.05 - 0.26 * (z - 3.47) / 1.51
        b.box((0.84, (y - st.DEEP) / 2, z), (0.08, y + st.DEEP, 0.08), kit.HEWN, bevel=0.006)
    # Unloading: a deck where the skis touch down and a ramp out through the open bay.
    planks = kit.GREY * 2 + ("TrimTimber:brown0",)
    lift.deck(b, 1.02, 3.40, -3.52, -1.05, DECK - 0.05, 10, planks, ground=-FLOOR)
    n = 13
    for k in range(n):
        x = 3.42 + 0.19 * (k + 0.5)
        with b.push((x, (DECK - 0.03) * (1 - (k + 0.5) / n) - 0.045, -2.08)):
            b.beam((0, 0, -1.02), (0, 0, 1.02), 0.040, 0.182, planks[(k * 3) % 5], up=(0.42, 1, 0), bevel=0.005)
    for z in (-2.98, -1.18):
        b.beam((3.40, DECK - 0.18, z), (5.90, -0.12, z), 0.13, 0.09, kit.HEWN, up=(0.4, 1, 0), bevel=0.007)
        for x in (4.05, 4.95):
            y = (DECK - 0.13) - 0.41 * (x - 3.40)
            b.box((x, (y - st.DEEP) / 2, z), (0.11, y + st.DEEP, 0.09), kit.HEWN)
    # Packed snow over both, for the skis that touch down and slide out; it runs on over the ramp's foot.
    way = lambda x, z: DECK if x < 3.5 else DECK * (5.95 - x) / 2.45 if x < 5.95 else 0.0  # noqa: E731
    st.trodden_floor(b, (1.04, -3.50, 3.50, -1.07), way, 8.0, rims=(1, 1, 0, 1))
    st.trodden_floor(b, (3.50, -3.08, 6.35, -1.08), way, 8.0, rims=(0, 1, 1, 1))
    lift.railing(b, [(1.10, DECK - 0.05, -3.42), (1.10, DECK - 0.05, -2.3), (1.10, DECK - 0.05, -1.15)])
    lift.signal_post(b, 1.28, DECK - 0.05, -1.22)
    with walls["right"]:
        kit.bench(b, 0.45, 0.0, 0.07, 1.40, rng, below=st.DEEP)
    with walls["back"]:  # it faces the arriving chairs
        b.picture(HALF + 0.11 - 0.85, PLATE + 0.30, 1.70, 0.34, 0.070, 0.030, "TrimSigns:doppellift", "TrimJoinery:stain", margin=0.035)
    if snow:
        limit = (-HALF - 2.05, z0 - 0.75, HALF + 2.05, z1 + 2.05)

        def height(side: str, x: float) -> float:
            if side == "back":
                return 0.08
            if side == "right":
                way = min(1.0, max(0.0, (4.20 - x) / 1.3))
                bench = min(1.0, max(0.0, (abs(x - 1.15) - 0.75) / 0.9))
                return 0.05 + 0.45 * kit.smooth01(way) * kit.smooth01(bench)
            return 0.56

        slope.snow_bank(b, (-HALF - 0.19, z0 - 0.19, HALF + 0.19, z1 + 0.19), limit, height, 9.0, below=2.05)
        slope.snow_pad(b, -0.90, 0.94, 3.50, 4.96, 5.085, snow * 0.8, 6.0, tilt=-0.172)
        slope.snow_mound(b, 0.0, 4.42, 1.75, 1.25, 0.50, 7.0, below=st.DEEP * 0.4)
        with walls["right"]:
            slope.snow_pad(b, 0.50, 1.80, 0.10, 0.46, 0.468, 0.10, 3.0)
    st.snow_shovel(b, (HALF + 0.42, 0.0, 1.15), (HALF + 0.17, 1.30, 1.05))
    if snow:
        slope.snow_heap(b, 4.6, z0 - 1.25, 1.25, 0.50, 0.42, 36.0, yaw=4.0, below=1.4, rings=14, sides=36)
        for cx, cz, spread, count, size in ((4.4, z0 - 1.1, 1.3, 9, 0.075), (0.0, z0 - 0.6, 1.5, 6, 0.050)):
            slope.snow_clods(b, rng, cx, cz, spread, count, size)
    return st.keep_clear(b, "DoubleChairTop")


if __name__ == "__main__":
    art.run(__file__, {"DoubleChairValleyStation": valley(), "DoubleChairValleyStationSnow": valley(0.42), "DoubleChairTopStation": top(), "DoubleChairTopStationSnow": top(0.42)})
