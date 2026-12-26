"""KESTREL 1950s single chairlift: tower, chair, valley (drive) station and top (return) station.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_single_chair.py

The lift of the three reference assets that set the quality bar (#2147,
OloEditor/KestrelProject/docs/content/asset-quality-standard.md); see README.md beside this file for the attachment points.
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

GAUGE = 2.4  # rope centre to rope centre, metres
ROPE = 8.91  # rope contact on a tower
PIN = 8.46  # the crossarm and the main pins of its sheave trains
HALF = 0.36  # the mast's half width
WHEEL_HEIGHT = 3.2  # bullwheel plane above station ground
GUIDE = 1.42  # the guide wheels stand this far before the axle (0.35 m more at the top, where the wheel moves on its carriage)
WHEEL_RADIUS = GAUGE / 2
DECK = 0.62  # what the guests stand on: packed snow, 5 cm over the planks
DEEP = lift.STATION_FOUNDATION


def tower() -> art.Builder:
    b = art.Builder(finish=True)
    for sx in (-1, 1):
        for sz in (-1, 1):
            lift.footing(b, sx * 0.96, sz * 0.96, 0.44, 0.20)
    lift.footing(b, 0, 0, 0.98, 0.16)
    # The lift tool stretches a tower between 0.25 m and 1.6 m under the rope: only the mast and
    # the raking legs are there, so a tall tower stays in proportion.
    lift.lattice_mast(b, HALF, 0.16, PIN - 0.05, panels=9)
    lift.outrigger(b, HALF, 0.96, 0.20, 3.75)
    lift.crossarm(b, HALF, GAUGE, ROPE, PIN)
    lift.ladder(b, 0.0, -HALF - 0.13, 0.35, PIN + 0.02)
    lift.tower_plates(b, 2.75, -HALF - 0.17)
    return b


def chair() -> art.Builder:
    b = art.Builder(finish=True)
    lift.chair(b)
    return b


def base(b: art.Builder, x: float, z: float, top: float, width: float, depth: float, bevel: float):
    """A concrete foundation block from `top` down to wherever sloping ground may lie."""
    lift.cast(b, (x, (top - DEEP) / 2, z), (width, top + DEEP, depth), bevel)


def hut(b: art.Builder, rng, width: float, depth: float, wall: float, ridge: float, over: float, windows, door, storey: float | None = None, plinth: float = 0.35, snow: float = 0.0, seed: float = 5.0, limit=None, clear=(0.0, 0.0), melt=()):
    """A boarded machine house or attendant's hut centred on the frame, ridge along Z.

    `windows` and `door` are (wall name, x, y, width, height) in that wall's frame. `storey` is board_wall's: below the ground
    the boards show their sheltered brown, at the ground their silver. `snow` metres lie on the roof and drift against the walls inside `limit`;
    `clear` is (from, to) along the door's wall, where people walk.
    """
    pitch = 27.0
    roof = kit.Roof(ridge=ridge, pitch=pitch, half_width=width / 2 + over, z0=-depth / 2 - over, z1=depth / 2 + over)
    kit.plinth(b, width + 0.08, depth + 0.08, plinth, below=DEEP, seed=round(width * 10))
    walls = {
        "front": kit.Wall(b, (-width / 2, 0, depth / 2), 0, width),
        "right": kit.Wall(b, (width / 2, 0, depth / 2), 90, depth),
        "back": kit.Wall(b, (width / 2, 0, -depth / 2), 180, width),
        "left": kit.Wall(b, (-width / 2, 0, -depth / 2), 270, depth),
    }
    for name, w in walls.items():
        holes = [(x, y, x + ww, y + hh) for where, x, y, ww, hh in windows if where == name]
        if door[0] == name:
            holes.append((door[1], door[2], door[1] + door[3], door[2] + door[4]))
        top = (lambda x: roof.y(x - width / 2) - 0.015) if name in ("front", "back") else (lambda x: roof.y(width / 2) - 0.015)
        with w:
            kit.board_wall(b, w, plinth - 0.06, top, rng, openings=holes, tip=0.03, storey=storey)
            for where, x, y, ww, hh in windows:
                if where == name:
                    kit.casement(b, x, y, ww, hh, "glassDark", rng, shutters=False, reveal=0.05, bars=1)
            if door[0] == name:
                kit.plank_door(b, door[1], door[2], door[3], door[4], rng, reveal=0.07)
                b.box((door[1] + door[3] / 2, (plinth - 0.01 - DEEP) / 2, 0.24), (door[3] + 0.3, plinth - 0.01 + DEEP, 0.42), "RubbleStone", bevel=0.025)
    kit.roof_frame(b, roof, width / 2, -depth / 2, depth / 2, rng, purlins=(0.0, 0.96), rafter=0.72)
    kit.shingles(b, roof, rng, piece=0.80 if snow else 0.46, ridge_boards=not snow)
    if snow:
        kit.snow_roof(b, roof, snow, seed, holes=melt)
        kit.icicles(b, roof, rng, longest=0.26)
        slope.snow_bank(b, (-width / 2 - 0.06, -depth / 2 - 0.06, width / 2 + 0.06, depth / 2 + 0.06), limit, lambda side, x: 0.04 if side == door[0] and clear[0] < x < clear[1] else 0.30, seed, step=0.30, rows=12, below=1.6)
        for where, x, y, ww, _ in windows:
            with walls[where]:
                kit.sill_snow(b, x, x + ww, y, seed + x, depth=0.05, reveal=0.05)
    return walls, roof


def valley(snow: float = 0.0) -> art.Builder:
    """The drive station: the bullwheel on its stand, a loading platform, and the machine house beside it."""
    b = art.Builder(finish=True)
    rng = random.Random(1955)
    base(b, 0, -0.35, 0.35, 3.7, 3.9, 0.05)
    slab = 0.35
    lift.pedestal(b, WHEEL_HEIGHT, 0.95, 0.95, slab)
    lift.bullwheel(b, WHEEL_HEIGHT, WHEEL_RADIUS)
    st.guide_post(b, WHEEL_RADIUS, WHEEL_HEIGHT, GUIDE, slab, above=True, way=1, rake=-0.62)
    # The bevel gearbox at the shaft's foot, and the cardan shaft from the house under its guard.
    b.lathe((0, slab, 0), (0, 1, 0), [(0.34, 0.0), (0.34, 0.05), (0.28, 0.08), (0.27, 0.42), (0.20, 0.52), (0.10, 0.56), (0.10, 0.66), (0.0, 0.66)], lift.GREY, segments=20)
    b.box((-0.38, slab + 0.27, 0), (0.30, 0.34, 0.34), lift.GREY, bevel=0.03)
    for k in range(6):
        b.box((-0.30 - k * 0.035, slab + 0.445, 0), (0.012, 0.05, 0.30), lift.GREY)
    b.tube((-0.50, slab + 0.27, 0), (-2.78, slab + 0.27, 0), 0.045, lift.STEEL, sides=10, caps=False)
    for x in (-0.62, -2.05):
        b.lathe((x, slab + 0.27, 0), (1, 0, 0), [(0.045, -0.06), (0.105, -0.05), (0.105, -0.012), (0.115, -0.012), (0.115, 0.012), (0.105, 0.012), (0.105, 0.05), (0.045, 0.06)], lift.GREY, segments=14)
    for x in (-0.95, -1.75):
        b.box((x, slab + 0.13, 0), (0.05, 0.26, 0.16), lift.GREEN, bevel=0.006)
    # Loading: guests come on their skis (#2332), up a ramp of packed snow to the deck's front edge and over packed snow to the mark.
    way = st.WAYS["SingleChairValley"]["in"]
    level = st.heights_of(way)
    lift.deck(b, 0.10, 2.30, 1.65, 4.15, DECK - 0.05, 15, kit.GREY + ("TrimTimber:brown0",))
    st.trodden_floor(b, (0.12, 1.68, 2.27, 4.12), lambda x, z: level(x, z)[0] + (DECK - level(x, z)[0]) * kit.smooth01((4.12 - z) / 0.5), 5.0, rims=(1, 1, 1, 0), step=0.16)
    st.snow_ramp(b, way, (-0.7, 4.12, 4.6, 7.4), 0.66, 6.0, step=0.165, lane=st.lane_of(st.WAYS["SingleChairValley"]["queue"], 0.30), sunk=0.03)
    lift.railing(b, [(2.24, DECK - 0.05, 1.75), (2.24, DECK - 0.05, 2.95), (2.24, DECK - 0.05, 4.08)])
    lift.railing(b, [(-1.72, slab, 1.50), (-0.45, slab, 1.50), (0.02, slab, 1.50)])
    lift.railing(b, [(1.75, slab, 1.45), (1.75, slab, -0.4), (1.75, slab, -2.2), (0.2, slab, -2.2), (-1.45, slab, -2.2)])
    lift.signal_post(b, 2.02, DECK - 0.05, 1.95)
    with b.push((-4.45, 0, -0.45)):
        walls, roof = hut(b, rng, 3.3, 4.3, 2.55, 4.35, 0.52, [("right", 0.85, 1.45, 1.25, 0.95), ("left", 1.6, 1.45, 0.9, 0.95), ("back", 1.15, 1.45, 1.0, 0.9)], ("front", 1.95, 0.35, 0.95, 2.0), snow=snow * 0.72, seed=24.0, limit=(-3.0, -3.6, 2.35, 3.1), clear=(1.4, 3.3), melt=((-0.7, -1.2, 0.22),))
        with walls["front"]:
            b.picture(0.80, 2.68, 1.70, 0.567, 0.066, 0.028, "TrimJoinery:signLift", "TrimJoinery:stain", margin=0.03)
            kit.lamp(b, 0.42, 2.45)
            kit.bench(b, 0.18, 0.0, 0.07, 1.45, rng, below=DEEP)
        with walls["right"]:
            b.box((2.75, slab + 0.27, 0.045), (0.34, 0.34, 0.02), "TrimJoinery:iron", bevel=0.004)
        # The exhaust of the reserve diesel.
        b.pipe([(-0.7, roof.y(-0.7) - 0.05, -1.2), (-0.7, roof.y(-0.7) + 0.80, -1.2)], 0.055, "TrimJoinery:iron", sides=10)
        b.lathe((-0.7, roof.y(-0.7) + 0.80, -1.2), (0, 1, 0), [(0.055, 0.0), (0.055, 0.03), (0.13, 0.05), (0.0, 0.13)], "TrimJoinery:iron", segments=10)
        b.box((-0.7, roof.y(-0.7) + 0.05, -1.2), (0.30, 0.06, 0.30), "TrimJoinery:zinc", bevel=0.02)
    st.snow_shovel(b, (-1.98, 0.0, 1.32), (-2.16, 1.30, 1.42))
    if snow:
        st.rime(b, WHEEL_HEIGHT, WHEEL_RADIUS, wide=0.105, seed=3.0)
        slope.snow_line(b, (-WHEEL_RADIUS - 0.10, WHEEL_HEIGHT + st.PIN_OFF + 0.080, GUIDE + 0.085), (WHEEL_RADIUS + 0.10, WHEEL_HEIGHT + st.PIN_OFF + 0.080, GUIDE + 0.085), 0.050, 0.045, 2.0)
        slope.snow_line(b, (-WHEEL_RADIUS + 0.20, WHEEL_HEIGHT + st.PIN_OFF + 0.080, GUIDE - 0.085), (WHEEL_RADIUS - 0.05, WHEEL_HEIGHT + st.PIN_OFF + 0.080, GUIDE - 0.085), 0.050, 0.035, 5.0)
        for k, (x0, x1, z0, z1, deep) in enumerate(((-1.80, -1.05, -2.25, -1.30, 0.13), (-1.80, -1.25, 0.90, 1.55, 0.10), (0.95, 1.80, -2.25, -1.55, 0.12), (-0.50, 0.70, -2.28, -1.75, 0.09))):
            slope.snow_pad(b, x0, x1, z0, z1, slab, deep, 10.0 + k)
        for k, (x0, x1, z0, z1, y, deep) in enumerate(((2.08, 2.29, 2.05, 2.90, 0.595, 0.07), (0.12, 0.42, 1.68, 2.70, 0.595, 0.06))):
            slope.snow_pad(b, x0, x1, z0, z1, y, deep, 20.0 + k)
        for k, (a, c) in enumerate((((2.24, 1.573, 1.80), (2.24, 1.573, 2.90)), ((1.75, 1.373, 1.40), (1.75, 1.373, -0.30)), ((1.75, 1.373, -0.60), (1.75, 1.373, -2.10)), ((-1.40, 1.373, -2.2), (0.10, 1.373, -2.2)))):
            slope.snow_line(b, a, c, 0.036, 0.022, 30.0 + k)
        slope.snow_bank(b, (-1.86, -2.31, 1.86, 1.61), (-2.9, -3.5, 3.0, 2.0), lambda side, x: 0.05 if side == "front" else 0.20, 7.0, step=0.26, rows=11, below=1.4)
        slope.snow_heap(b, -0.1, -4.15, 1.45, 0.60, 0.50, 15.0, yaw=5.0, below=1.2, rings=14, sides=36)  # thrown off the slab's back: the queue waits on the other sides
        slope.snow_heap(b, -0.95, 3.3, 0.55, 1.05, 0.34, 18.0, yaw=-14.0, below=1.2, rings=11, sides=28)
        for cx, cz, spread, count, size in ((-0.1, -4.0, 1.30, 11, 0.080), (-0.9, 3.4, 0.9, 7, 0.065)):
            slope.snow_clods(b, rng, cx, cz, spread, count, size)
    return st.keep_clear(b, "SingleChairValley")


def top(snow: float = 0.0) -> art.Builder:
    """The return station: the wheel on a carriage that a hanging weight pulls uphill, an unloading ramp, a shelter."""
    b = art.Builder(finish=True)
    rng = random.Random(1956)
    # The carriage runs on two rails; the counterweight keeps the rope's tension whatever the load.
    for sx in (-1, 1):
        base(b, sx * 0.98, 0.35, 0.34, 0.42, 4.3, 0.04)
        b.section((sx * 0.98, 0.43, -1.7), (sx * 0.98, 0.43, 2.45), lift.i_beam(0.18, 0.12, 0.016, 0.018), lift.WORN)
        for z in (-0.80, 0.80):
            b.lathe((sx * 0.98, 0.625, z), (1, 0, 0), [(0.0, -0.05), (0.105, -0.05), (0.105, 0.05), (0.0, 0.05)], lift.STEEL, segments=14)
            b.box((sx * 0.98, 0.66, z), (0.17, 0.13, 0.30), lift.GREEN, bevel=0.012)
    for z in (-0.80, 0.80):
        b.section((-1.05, 0.79, z), (1.05, 0.79, z), lift.i_beam(0.16, 0.12, 0.014, 0.016), lift.GREEN)
    for sx in (-1, 1):
        b.section((sx * 0.98, 0.79, -1.0), (sx * 0.98, 0.79, 1.0), lift.i_beam(0.16, 0.12, 0.014, 0.016), lift.GREEN)
    lift.pedestal(b, WHEEL_HEIGHT, 0.80, 0.80, 0.86)
    lift.bullwheel(b, WHEEL_HEIGHT, WHEEL_RADIUS)
    st.guide_post(b, WHEEL_RADIUS, WHEEL_HEIGHT, -GUIDE - 0.35, 0.16, above=False, way=-1, rake=0.80, deep=DEEP)
    # The weight tower stands uphill of the wheel.
    z = 3.05
    base(b, 0, z, 0.20, 1.75, 1.35, 0.05)
    for sx in (-1, 1):
        for sz in (-1, 1):
            b.section((sx * 0.62, 0.20, z + sz * 0.44), (sx * 0.62, 4.65, z + sz * 0.44), lift.angle(0.09, 0.010, flip=sx * sz > 0), lift.GREEN, up=(0, 0, -sz))
        for y0, y1 in ((0.35, 1.75), (1.75, 3.15), (3.15, 4.55)):
            b.section((sx * 0.625, y0, z - 0.42), (sx * 0.625, y1, z + 0.42), lift.angle(0.05, 0.007), lift.GREEN, up=(sx, 0, 0))
            b.section((sx * 0.625, y1, z - 0.42), (sx * 0.625, y1, z + 0.42), lift.angle(0.05, 0.007), lift.GREEN, up=(sx, 0, 0))
    for sz in (-1, 1):
        b.section((-0.70, 4.70, z + sz * 0.40), (0.70, 4.70, z + sz * 0.40), lift.channel(0.16, 0.06, 0.010, flip=sz < 0), lift.GREEN)
        b.section((-0.62, 2.45, z + sz * 0.44), (0.62, 2.45, z + sz * 0.44), lift.angle(0.05, 0.007), lift.GREEN, up=(0, 0, sz))
    lift.sheave(b, (0, 4.86, z - 0.02), 0.24, spokes=6, segments=22)
    b.box((0, 4.86, z - 0.02), (0.03, 0.03, 0.03), lift.ZINC)
    for sx in (-0.09, 0.09):
        b.box((sx, 4.84, z - 0.02), (0.02, 0.26, 0.30), lift.GREEN, bevel=0.004)
    for k in range(4):
        lift.cast(b, (0, 1.15 + k * 0.30, z), (0.98, 0.285, 0.62), 0.022)
    b.tube((0, 1.0, z), (0, 2.55, z), 0.028, lift.ZINC, sides=8)
    b.tube((0, 2.55, z), (0, 4.70, z + 0.21), 0.013, "TrimLift:rope", sides=6, caps=False)
    b.pipe([(0, 5.10, z - 0.02), (0, 1.02, 1.05)], 0.013, "TrimLift:rope", sides=6, caps=False)
    lift.sheave(b, (0, 0.98, 1.22), 0.17, spokes=4, segments=16)
    # Unloading: a deck the skis touch down on and a ramp that carries the rider away to the side.
    lift.deck(b, 0.55, 2.55, -4.30, -1.95, DECK - 0.05, 14, kit.GREY)
    ramp = kit.GREY + ("TrimTimber:brown0",)
    n = 11
    for k in range(n):
        x = 2.55 + 0.19 * (k + 0.5)
        with b.push((x, 0.60 * (1 - (k + 0.5) / n) - 0.045, -3.12)):
            b.beam((0, 0, -1.15), (0, 0, 1.15), 0.040, 0.182, ramp[k % 3], up=(0.30, 1, 0), bevel=0.005)
    for zr in (-4.1, -2.15):
        b.beam((2.5, 0.45, zr), (4.62, -0.11, zr), 0.12, 0.09, "TrimTimber:hewn", bevel=0.007)
        for x in (3.3, 4.45):
            b.box((x, (0.24 - 0.26 * (x - 3.3) - DEEP) / 2, zr), (0.11, 0.24 - 0.26 * (x - 3.3) + DEEP, 0.09), "TrimTimber:hewn")
    # Packed snow over both, for the skis that touch down and slide out.
    way = lambda x, z: DECK if x < 2.7 else DECK * (4.7 - x) / 2.0 if x < 4.7 else 0.0  # noqa: E731
    st.trodden_floor(b, (0.57, -4.28, 2.70, -1.97), way, 8.0, rims=(1, 1, 0, 1))
    st.trodden_floor(b, (2.70, -4.25, 5.10, -1.99), way, 8.0, rims=(0, 1, 1, 1))
    lift.railing(b, [(0.62, DECK - 0.05, -4.24), (0.62, DECK - 0.05, -3.1), (0.62, DECK - 0.05, -2.02)])
    lift.signal_post(b, 0.80, DECK - 0.05, -1.98)
    with b.push((3.35, 0, 0.55), 180):
        hut(b, rng, 2.2, 2.5, 2.2, 3.35, 0.38, [("right", 0.75, 1.30, 0.9, 0.8), ("back", 0.65, 1.30, 0.9, 0.8)], ("front", 0.30, 0.30, 0.85, 1.92), storey=0.0, plinth=0.30, snow=snow * 0.72, seed=29.0, limit=(-1.75, -2.2, 2.2, 2.1), clear=(0.1, 1.4))
    if snow:
        st.rime(b, WHEEL_HEIGHT, WHEEL_RADIUS, wide=0.105, seed=9.0)
        for k, (sz, w) in enumerate(((0.085, 0.09), (-0.085, 0.30))):
            slope.snow_line(b, (-WHEEL_RADIUS + w, WHEEL_HEIGHT - st.PIN_OFF + 0.080, -GUIDE - 0.35 + sz), (WHEEL_RADIUS - w, WHEEL_HEIGHT - st.PIN_OFF + 0.080, -GUIDE - 0.35 + sz), 0.050, 0.040, 2.0 + 3 * k)
        for sx in (-1, 1):
            slope.snow_bank(b, (sx * 0.98 - 0.22, -1.81, sx * 0.98 + 0.22, 2.51), (sx * 0.98 - 0.75, -2.35, sx * 0.98 + 0.75, 3.1), lambda side, x: 0.17, 11.0 + sx, step=0.24, rows=10, below=1.2)
            slope.snow_pad(b, sx * 0.98 - 0.19, sx * 0.98 + 0.19, 1.25, 2.45, 0.342, 0.09, 14.0 + sx)
        slope.snow_pad(b, -0.47, 0.47, 3.05 - 0.29, 3.05 + 0.29, 1.15 + 4 * 0.30 - 0.008, 0.11, 17.0)
        slope.snow_mound(b, 0.0, 3.05, 1.15, 0.95, 0.34, 6.0, below=1.2)
        for k, (x0, x1, z0, z1, deep) in enumerate(((0.58, 0.95, -4.26, -3.20, 0.08), (2.05, 2.52, -2.11, -1.97, 0.05), (0.60, 0.86, -2.60, -2.00, 0.06))):
            slope.snow_pad(b, x0, x1, z0, z1, 0.595, deep, 40.0 + k)
        slope.snow_line(b, (0.62, 1.593, -4.15), (0.62, 1.593, -2.15), 0.036, 0.022, 50.0)
        slope.snow_heap(b, 3.5, -4.75, 1.35, 0.50, 0.42, 19.0, yaw=6.0, below=1.2)
        for cx, cz, spread, count, size in ((3.4, -4.6, 1.2, 13, 0.075), (-1.9, -1.0, 0.8, 7, 0.055)):
            slope.snow_clods(b, rng, cx, cz, spread, count, size)
    return st.keep_clear(b, "SingleChairTop")


if __name__ == "__main__":
    art.run(
        __file__,
        {
            "SingleChairTower": tower(),
            "SingleChairCarrier": chair(),
            "SingleChairValleyStation": valley(),
            "SingleChairValleyStationSnow": valley(0.34),
            "SingleChairTopStation": top(),
            "SingleChairTopStationSnow": top(0.34),
        },
    )
