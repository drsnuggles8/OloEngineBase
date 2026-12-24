"""KESTREL 1950s T-bar: the valley (drive) and top (return) stations, bare and under snow.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_t_bar_stations.py

The tower and the carrier are build_t_bar.py's. See README.md beside this file for the attachment points.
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

RADIUS = 1.5  # half the gauge: the rope leaves the wheel at x = +/-1.5
WHEEL = 5.0  # the height the game carries the rope at a T-bar station; the bar then hangs 2 m above the snow
BEAM = 5.98  # the middle of the portal's girder
DEPTH = 0.44
UNDER = BEAM - DEPTH / 2
GUIDE = 2.05  # the guide wheels hang this far before the axle: up to there the ropes run level
LEG = 2.72  # the portal's half width at the head: a bar passes 2.08 m from the wheel's axis


def portal(b: art.Builder, z: float, splices=(-1.35, 1.35), stiffeners=(-2.72, -2.05, -0.58, 0.58, 2.05, 2.72)):
    """The plate girder on its two splayed legs, standing across the line at `z`."""
    with b.push((0, 0, z)):
        st.girder(b, -LEG - 0.28, LEG + 0.28, BEAM, 0.0, DEPTH, 0.24, stiffeners=stiffeners, splices=splices)
        for sx in (-1, 1):
            st.splayed_leg(b, sx * LEG, 0.16, UNDER - 0.022, 0.56, 0.13, lean=0.10)


def guide_beams(b: art.Builder, way: int, girder: float, above: bool):
    """The small wheels before the big one, as in Constam's patent of 1935: they hang from beams that reach out from under the portal's girder at
    z = `girder`. In the valley they press the rope down to the wheel's level; at the top, where it arrives from below, they carry it."""
    z, end = way * GUIDE, way * (GUIDE + 0.36)
    back = girder - way * 0.55
    for sx in (-1, 1):
        x = sx * (RADIUS if above else RADIUS - 0.40)
        b.section((x, UNDER - 0.095, back), (x, UNDER - 0.095, end), lift.i_beam(0.18, 0.11, 0.009, 0.013), lift.GREEN)
        b.box((x, UNDER - 0.002, girder), (0.19, 0.014, 0.30), lift.GREEN, bevel=0.002)
        for dx, dz in ((-0.065, -0.10), (0.065, -0.10), (-0.065, 0.10), (0.065, 0.10)):
            lift.bolt(b, (x + dx, UNDER - 0.009, girder + dz), (0, -1, 0), 0.012)
        pin = WHEEL + (st.PIN_OFF if above else -st.PIN_OFF)
        if above:  # two hangers straight down to the pin
            for side in (-1, 1):
                b.plate([(x + side * 0.074, UNDER - 0.19, z - 0.085), (x + side * 0.074, UNDER - 0.19, z + 0.085), (x + side * 0.074, pin - 0.045, z + 0.045), (x + side * 0.074, pin - 0.045, z - 0.045)][:: side], (side, 0, 0), 0.010, lift.GREEN, bevel=0.002)
                lift.bolt(b, (x + side * 0.080, UNDER - 0.225, z), (side, 0, 0), 0.012)
            b.box((x, UNDER - 0.190, z), (0.160, 0.012, 0.19), lift.GREEN, bevel=0.002)
        else:  # a hanger inside the rope, and an arm out under it to the pin, so that the bars pass outside
            b.section((x, UNDER - 0.185, z), (x, pin - 0.07, z), lift.i_beam(0.13, 0.11, 0.008, 0.011), lift.GREEN, up=(0, 0, 1))
            b.box((x, UNDER - 0.190, z), (0.17, 0.012, 0.17), lift.GREEN, bevel=0.002)
            for sz in (-1, 1):
                b.section((x - sx * 0.10, pin, z + sz * 0.075), (sx * (RADIUS + 0.09), pin, z + sz * 0.075), lift.channel(0.11, 0.045, 0.008, flip=sz < 0), lift.GREEN)
            b.section((x, UNDER - 0.30, z - way * 0.05), (x, UNDER - 0.19, girder), lift.angle(0.05, 0.007), lift.GREEN, up=(sx, 0, 0))
        st.guide_train(b, sx * RADIUS, WHEEL, z, above)
    # A tie across keeps the beams' ends apart, a pair of rods keeps them square.
    x = RADIUS if above else RADIUS - 0.40
    b.section((-x, UNDER - 0.10, end - way * 0.05), (x, UNDER - 0.10, end - way * 0.05), lift.channel(0.12, 0.05, 0.008), lift.GREEN)
    for sx in (-1, 1):
        b.tube((sx * x, UNDER - 0.03, girder + way * 0.20), (-sx * x, UNDER - 0.03, end - way * 0.12), 0.009, lift.ZINC, sides=6)


def drive_pedestal(b: art.Builder, rng: random.Random):
    """The motor's frame under the wheel, boarded in against the weather, with the shaft going up out of it."""
    h = 0.40
    st.block(b, 0, 0, 0.20, 1.36, 1.24, 0.045)
    for sz in (-1, 1):
        b.section((-0.62, 0.27, sz * h), (0.62, 0.27, sz * h), lift.channel(0.14, 0.06, 0.010, flip=sz < 0), lift.GREEN)
        st.anchor_bolts(b, 0, 0.33, sz * (h + 0.03), 1.08, 0.0)
    for sx in (-1, 1):
        for sz in (-1, 1):
            b.section((sx * h, 0.34, sz * h), (sx * h, 4.36, sz * h), lift.angle(0.075, 0.009, flip=sx * sz > 0), lift.GREEN, up=(0, 0, -sz))
    for side in range(4):
        with b.push((0, 0, 0), side * 90):
            for y0, y1, lean in ((0.40, 1.16, 1), (2.36, 3.36, -1), (3.36, 4.30, 1)):
                b.section((-lean * (h - 0.02), y0, h + 0.004), (lean * (h - 0.02), y1, h + 0.004), lift.angle(0.048, 0.007), lift.GREEN, up=(0, 0, 1))
            for y in (1.20, 2.33, 3.36, 4.33):
                b.section((-h, y, h + 0.004), (h, y, h + 0.004), lift.angle(0.052, 0.007), lift.GREEN, up=(0, 0, 1))
    # The boards that keep the snow off the motor, on battens, and a lid of zinc.
    for side in range(4):
        with b.push((0, 0, 0), side * 90):
            for k in range(5):
                x = -0.40 + 0.20 * k
                tall = 1.02 + rng.uniform(-0.02, 0.02)
                b.box((x, 1.24 + tall / 2, h + 0.045 + rng.uniform(-0.003, 0.003)), (0.194, tall, 0.022), rng.choice(st.PLANKS), bevel=0.004)
            for y in (1.42, 2.06):
                b.box((0, y, h + 0.070), (0.98, 0.075, 0.024), st.PLANKS[0], bevel=0.004)
                for k in range(5 if side < 2 else 0):  # on the two sides a guest sees
                    slope.nail(b, (-0.40 + 0.20 * k, y + 0.012 * (-1) ** k, h + 0.082), (0, 0, 1), material="TrimJoinery:iron")
    b.box((0, 2.30, 0), (0.98, 0.020, 0.98), lift.ZINC, bevel=0.004)
    # Below the boards the brake and the drive's belly show; above them the gearbox and the shaft.
    st.motor(b, (0.0, 0.42, 0.0), length=0.74, radius=0.23, box_side=(1, 0, 0))
    st.gearbox(b, (0.0, 2.62, 0.0), (0.50, 0.56, 0.44))
    b.tube((0, 2.95, 0), (0, WHEEL - 0.12, 0), 0.050, lift.STEEL, sides=12)
    for y in (3.10, 4.42):
        st.coupling(b, (0, y, 0), (0, 1, 0), 0.10)
    b.box((0, 4.345, 0), (0.86, 0.022, 0.86), lift.GREEN, bevel=0.003)
    b.lathe((0, 4.355, 0), (0, 1, 0), [(0.17, 0.0), (0.17, 0.022), (0.105, 0.035), (0.095, 0.10), (0.052, 0.105)], lift.GREY, segments=16)
    # The hand crank that brings the last guests up when the current fails.
    b.pipe([(0.25, 2.60, 0.0), (0.46, 2.60, 0.0), (0.46, 2.60, 0.28), (0.60, 2.60, 0.28)], 0.014, lift.STEEL, sides=6, bend=0.03, steps=2)
    b.tube((0.52, 2.60, 0.28), (0.64, 2.60, 0.28), 0.021, lift.SLATS[0], sides=8)


def valley(snow: float = 0.0) -> art.Builder:
    """The drive: portal, hung wheel, boarded motor, switch cabinet, the queue's planks and the attendant's hut."""
    b = art.Builder(finish=True)
    rng = random.Random(1960)
    portal(b, 0.0)
    for sx in (-1, 1):  # the thin braces from the legs' heads to the bearing
        for sz in (-1, 1):
            b.section((sx * (LEG - 0.12), UNDER - 0.42, sz * 0.07), (sx * 0.72, UNDER - 0.02, sz * 0.10), lift.angle(0.05, 0.007), lift.GREEN, up=(0, 0, sz))
    st.hung_bearing(b, UNDER, WHEEL)
    st.spoked_wheel(b, WHEEL, RADIUS)
    guide_beams(b, 1, 0.0, above=True)
    drive_pedestal(b, rng)
    st.switch_cabinet(b, -2.72, 2.05, faces=90, cable_to=[(-2.60, 6.24, 0.05), (-0.95, 6.24, 0.08), (0.36, 6.24, 0.10)], drop=0.55, snow=snow * 0.7)
    # The planks that lead the queue to the track, and the short rail on the other side of it.
    st.fence(b, [(2.86, 0.62), (2.90, 2.10), (2.88, 3.55)], rng, side=-1, snow=snow * 0.35)
    st.fence(b, [(-2.74, 2.55), (-2.80, 3.70)], rng, side=1, snow=snow * 0.35)
    with b.push((-0.10, 0, -3.95)):
        walls, roof = st.hut(b, rng, 2.7, 2.3, 2.70, 3.60, 0.36, [("front", 0.75, 1.20, 1.20, 0.90), ("left", 0.70, 1.20, 0.80, 0.85)], ("right", 0.62, 0.30, 0.86, 1.90),
                             stovepipe=(-0.72, -0.35), snow=snow, limit=(-2.75, -2.55, 2.75, 1.95) if snow else None, trodden=True, seed=11.0)
        with walls["back"]:
            b.picture(0.72, 1.70, 1.25, 0.25, 0.066, 0.028, "TrimSigns:schlepplift", "TrimJoinery:stain", margin=0.03)
            kit.lamp(b, 1.35, 2.42)
        with walls["left"]:
            b.pipe([(0.30, 0.10, 0.075), (0.30, 1.60, 0.075), (0.30, 1.98, 0.075)], 0.022, lift.ZINC, sides=7)
    if snow:
        st.snow_on_girder(b, -LEG - 0.27, LEG + 0.27, BEAM + DEPTH / 2, 0.0, 0.23, snow * 0.55, 1.0, gaps=((-0.12, 0.46),))
        b.lathe((0, 2.305, 0), (0, 1, 0), [(0.60, -0.02), (0.58, snow * 0.22), (0.46, snow * 0.42), (0.28, snow * 0.40)], kit.SNOW, segments=14)
        for sx in (-1, 1):
            slope.snow_mound(b, sx * (LEG + 0.10), 0.0, 0.72, 1.25, 0.34, 3.0 + sx, below=st.DEEP * 0.5)
        slope.snow_mound(b, 0.0, 0.0, 1.15, 1.10, 0.36, 7.0, below=st.DEEP * 0.4)
        slope.snow_mound(b, -2.72, 2.05, 0.55, 0.60, 0.24, 9.0, below=st.DEEP * 0.4)
        for k, (x, z) in enumerate(((2.86, 0.62), (2.90, 2.10), (2.88, 3.55), (-2.74, 2.55), (-2.80, 3.70))):
            slope.snow_mound(b, x, z, 0.36, 0.40, 0.16, 12.0 + k, below=0.8)
    st.snow_shovel(b, (1.42, 0.0, -2.72), (1.36, 1.30, -2.92))
    if snow:
        st.rime(b, WHEEL, RADIUS, top=0.053, wide=0.085, seed=5.0)
        for side in (-1, 1):
            slope.snow_line(b, (side * RADIUS, UNDER - 0.004, 0.35), (side * RADIUS, UNDER - 0.004, GUIDE + 0.32), 0.095, snow * 0.16, 41.0 + side)
        slope.snow_heap(b, 3.85, 1.75, 0.55, 1.25, 0.46, 23.0, yaw=4.0, below=1.2, rings=14, sides=36)  # thrown over the fence, out of the queue's way
        slope.snow_heap(b, -1.75, 3.9, 1.05, 0.50, 0.34, 26.0, yaw=-8.0, below=1.2, rings=11, sides=28)
        for cx, cz, spread, count, size in ((4.0, 1.6, 0.9, 10, 0.080), (-1.7, 3.8, 0.9, 7, 0.060)):
            slope.snow_clods(b, rng, cx, cz, spread, count, size)
    return st.keep_clear(b, "TBarValley")


def top(snow: float = 0.0) -> art.Builder:
    """The return: the wheel on a carriage that runs on rails overhead, pulled uphill by a hanging weight."""
    b = art.Builder(finish=True)
    rng = random.Random(1961)
    front, back = -1.35, 2.95
    rail = 0.34  # half the distance between the two overhead rails
    for z, splices in ((front, ()), (back, ())):
        portal(b, z, splices=splices, stiffeners=(-2.72, -1.6, -rail, rail, 1.6, 2.72))
    top_y = UNDER
    guide_beams(b, -1, front, above=False)
    for sx in (-1, 1):
        b.section((sx * rail, top_y - 0.11, front - 0.35), (sx * rail, top_y - 0.11, back + 0.35), lift.i_beam(0.20, 0.12, 0.012, 0.016), lift.GREEN)
        for z in (front, back):
            b.box((sx * rail, top_y - 0.005, z), (0.20, 0.014, 0.30), lift.GREEN)
        for z in (front - 0.30, back + 0.30):  # stops at the rails' ends
            b.box((sx * rail, top_y - 0.05, z), (0.13, 0.12, 0.05), "TrimLift:red", bevel=0.006)
        # Wind braces between the portals, outside the bars' way.
        b.section((sx * (LEG + 0.10), 1.30, front + 0.42), (sx * LEG, 4.55, back - 0.20), lift.angle(0.06, 0.008), lift.GREEN, up=(sx, 0, 0))
        b.section((sx * (LEG + 0.10), 1.30, back - 0.42), (sx * LEG, 4.55, front + 0.20), lift.angle(0.06, 0.008, flip=True), lift.GREEN, up=(sx, 0, 0))
        b.section((sx * LEG, 4.62, front + 0.15), (sx * LEG, 4.62, back - 0.15), lift.angle(0.07, 0.008), lift.GREEN, up=(sx, 0, 0))
    # The carriage: four flanged rollers on the rails' lower flanges and the shaft's housing between them.
    low = top_y - 0.20
    for sx in (-1, 1):
        for z in (-0.42, 0.42):
            b.lathe((sx * (rail - 0.055), low + 0.062, z), (1, 0, 0), [(0.0, -0.028), (0.056, -0.028), (0.056, 0.012), (0.070, 0.014), (0.070, 0.028), (0.0, 0.028)], lift.STEEL, segments=14)
            b.box((sx * (rail - 0.105), low - 0.005, z), (0.016, 0.24, 0.13), lift.GREEN, bevel=0.004)
            b.tube((sx * (rail - 0.13), low + 0.062, z), (sx * (rail - 0.03), low + 0.062, z), 0.018, lift.ZINC, sides=7)
        b.section((sx * (rail - 0.10), low - 0.12, -0.58), (sx * (rail - 0.10), low - 0.12, 0.58), lift.channel(0.12, 0.05, 0.009, flip=sx < 0), lift.GREEN, up=(0, 1, 0))
    b.box((0, low - 0.115, 0), (0.44, 0.10, 0.44), lift.GREEN, bevel=0.010)
    b.lathe((0, low - 0.16, 0), (0, -1, 0), [(0.0, 0.0), (0.17, 0.0), (0.17, 0.025), (0.125, 0.045), (0.105, 0.17), (0.08, 0.19)], lift.GREY, segments=18)
    st.spoked_wheel(b, WHEEL, RADIUS)
    b.lathe((0, WHEEL - 0.17, 0), (0, -1, 0), [(0.10, 0.03), (0.10, 0.06), (0.05, 0.085), (0.0, 0.09)], lift.GREY, segments=12)
    # The tension rope: from the carriage over a sheave behind the rear portal, down to the weight in its guides.
    wz = back + 0.62
    b.box((0, low - 0.12, 0.60), (0.05, 0.09, 0.12), lift.GREEN, bevel=0.008)
    r = 0.24
    sheave_y, sheave_z = low - 0.12 - r, wz - r
    lift.sheave(b, (0, sheave_y, sheave_z), r, spokes=5, segments=22)
    for sx in (-1, 1):
        b.plate([(sx * 0.075, sheave_y - 0.09, sheave_z - 0.09), (sx * 0.075, sheave_y - 0.09, sheave_z + 0.09), (sx * 0.075, top_y - 0.03, sheave_z + 0.16), (sx * 0.075, top_y - 0.03, sheave_z - 0.16)][:: sx], (sx, 0, 0), 0.012, lift.GREEN)
        b.box((sx * 0.21, top_y - 0.055, sheave_z), (0.30, 0.05, 0.20), lift.GREEN, bevel=0.004)
    eye = st.weight_stack(b, 0.0, wz, 1.15, 5, width=0.92, depth=0.46, tall=0.30)
    st.rope_run(b, [(0, low - 0.12, 0.64), (0, low - 0.12, sheave_z)])
    st.rope_run(b, [(0, sheave_y, wz), (0, eye, wz)])
    st.block(b, 0, wz, 0.18, 1.55, 0.80)
    for sx in (-1, 1):
        for sz in (-1, 1):  # the guides the weight slides in
            b.section((sx * 0.56, 0.18, wz + sz * 0.10), (sx * 0.56, 4.35, wz + sz * 0.10), lift.angle(0.06, 0.008, flip=sx * sz > 0), lift.GREEN, up=(0, 0, -sz))
        b.section((sx * 0.56, 4.35, wz), (sx * 0.30, top_y - 0.02, back + 0.08), lift.angle(0.06, 0.008), lift.GREEN, up=(0, 0, 1))
        for y in (0.9, 2.1, 3.2, 4.3):
            b.box((sx * 0.56, y, wz), (0.012, 0.07, 0.27), lift.GREEN)
    for y in (0.45, 4.32):
        b.section((-0.56, y, wz + 0.135), (0.56, y, wz + 0.135), lift.angle(0.05, 0.007), lift.GREEN, up=(0, 0, 1))
    for k in range(9):  # a white scale beside the weight shows how far the rope has stretched
        b.box((0.63, 1.2 + 0.3 * k, wz + 0.105), (0.055, 0.012 if k % 3 else 0.026, 0.008), "TrimLift:white")
    # Where the riders let go: the notice over the track and a sentry box with a window down the line.
    with b.push((1.55, UNDER - 0.34, front - 0.17), 180):
        b.picture(-0.375, 0.0, 0.75, 0.25, 0.0, 0.028, "TrimSigns:loslassen", st.PLANKS[1], margin=0.022)
        for sx in (-0.30, 0.30):
            b.box((sx, 0.31, -0.022), (0.035, 0.20, 0.006), lift.ZINC)
    with b.push((1.72, 0, 3.95), 180):
        st.shelter(b, rng, snow=snow * 0.8)
    lift.signal_post(b, 0.98, 0.0, 3.72)
    lift.cast(b, (0.98, -st.DEEP / 2, 3.72), (0.16, st.DEEP, 0.16), 0.012)
    st.fence(b, [(-2.84, -3.30), (-2.84, -2.05)], rng, side=1, snow=snow * 0.35)
    if snow:
        for z, seed in ((front, 1.0), (back, 4.0)):
            st.snow_on_girder(b, -LEG - 0.27, LEG + 0.27, BEAM + DEPTH / 2, z, 0.23, snow * 0.55, seed)
            for sx in (-1, 1):
                if sx > 0:  # riders pass between these two legs, side by side: only what the wind leaves right at the foot
                    slope.snow_mound(b, LEG + 0.16, z, 0.30, 0.55, 0.12, seed + sx, below=st.DEEP * 0.5)
                else:
                    slope.snow_mound(b, -LEG - 0.10, z, 0.70, 1.20, 0.34, seed + sx, below=st.DEEP * 0.5)
        for sx in (-1, 1):
            slope.snow_line(b, (sx * rail, top_y - 0.012, front + 0.25), (sx * rail, top_y - 0.012, back - 0.25), 0.12, snow * 0.35, 6.0 + sx)
            slope.snow_mound(b, -2.84, -2.67 + sx * 0.62, 0.36, 0.40, 0.16, 12.0 + sx, below=0.8)
        slope.snow_mound(b, 0.0, wz, 1.05, 0.70, 0.36, 8.0, below=st.DEEP * 0.4)
        slope.snow_pad(b, -0.44, 0.44, wz - 0.21, wz + 0.21, 1.15 + 5 * 0.30 - 0.01, snow * 0.3, 2.0)
    if snow:
        st.rime(b, WHEEL, RADIUS, top=0.053, wide=0.085, seed=8.0)
        for side in (-1, 1):
            slope.snow_line(b, (side * (RADIUS - 0.40), UNDER - 0.004, front - 0.20), (side * (RADIUS - 0.40), UNDER - 0.004, -GUIDE - 0.30), 0.095, snow * 0.16, 43.0 + side)
        slope.snow_heap(b, -3.55, 0.7, 0.50, 1.15, 0.42, 31.0, yaw=6.0, below=1.2, rings=14, sides=36)  # on the side where nobody leaves
        for cx, cz, spread, count, size in ((-3.5, 0.8, 1.0, 9, 0.075), (-3.6, -1.3, 0.8, 5, 0.050)):
            slope.snow_clods(b, rng, cx, cz, spread, count, size)
    return st.keep_clear(b, "TBarTop")


if __name__ == "__main__":
    art.run(__file__, {"TBarValleyStation": valley(), "TBarValleyStationSnow": valley(0.34), "TBarTopStation": top(), "TBarTopStationSnow": top(0.34)})
