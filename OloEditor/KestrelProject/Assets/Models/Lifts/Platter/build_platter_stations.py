"""KESTREL platter lift of about 1955: the valley station with its drive and the row of waiting poles, and the return at the top, bare and under snow.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_platter_stations.py

The tower and the pole are build_platter.py's. See README.md beside this file for the attachment points and the photographs.
"""

import math
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_alpine_kit as kit  # noqa: E402
import kestrel_art as art  # noqa: E402
import kestrel_lift_kit as lift  # noqa: E402
import kestrel_platter_kit as platter  # noqa: E402
import kestrel_slope_kit as slope  # noqa: E402
import kestrel_snow as kit_snow  # noqa: E402
import kestrel_station_kit as st  # noqa: E402

RADIUS = platter.GAUGE / 2
DRIVE = 5.00  # the axle of the drive wheel
FALL = 7.0  # degrees: the wheel and the track beside it lean towards the line, so that the empty poles slide down to the guest by themselves
FRONT = 4.75  # the pulley at the track's end, from which the rope climbs to the first tower
RETURN = 5.20  # the wheel at the top
MAST_FOOT, MAST_HEAD = 3.20, 4.72  # the raking mast behind it

# Where people walk and ski; kestrel_station_kit.keep_clear holds the snow to it. Not in station_ways.json: the game has no platter lift yet.
st.WAYS["PlatterValley"] = {
    "in": [[2.45, 0.0, -1.2], [2.35, 0.0, 2.4], [1.45, 0.0, 4.1]],
    "queue": [[2.45, 0.0, -1.2], [2.7, 0.0, -2.8], [3.4, 0.0, -6.5]],
    "track": [[1.3, 0.0, 4.4], [1.3, 0.0, 9.0]],
}
st.WAYS["PlatterTop"] = {
    "track": [[1.3, 0.0, -9.0], [1.3, 0.0, -3.4]],
    "out": [[1.3, 0.0, -3.4], [1.5, 0.0, -2.6], [2.4, 0.0, -1.9], [4.6, 0.0, -1.5]],
}


def on_rope(z: float, up: float = 0.0):
    """A point `z` down the valley station's track, `up` above the rope (square to it), as (y, z) of the station."""
    a = math.radians(FALL)
    return DRIVE + up * math.cos(a) - z * math.sin(a), up * math.sin(a) + z * math.cos(a)


def drive(b: art.Builder):
    """The column, on its head the gearbox with the motor behind it, and the wheel."""
    st.block(b, 0, 0, 0.24, 1.30, 1.30, 0.045)
    r, foot, head = 0.19, 0.24, DRIVE - 0.86
    b.box((0, foot + 0.014, 0), (0.78, 0.028, 0.78), lift.GREEN, bevel=0.005)
    st.anchor_bolts(b, 0, foot + 0.028, 0, 0.62, 0.62, 0.020)
    for k in range(8):
        with b.push((0, 0, 0), 22.5 + 45 * k):
            b.plate([(r - 0.01, foot + 0.026, -0.006), (0.36, foot + 0.026, -0.006), (0.36, foot + 0.06, -0.006), (r - 0.01, foot + 0.34, -0.006)], (0, 0, 1), 0.012, lift.GREEN, bevel=0.002)
    b.tube((0, foot + 0.02, 0), (0, head, 0), r, lift.GREEN, sides=36)
    b.lathe((0, head, 0), (0, 1, 0), [(r - 0.01, -0.030), (r + 0.075, -0.030), (r + 0.080, -0.025), (r + 0.080, 0.028), (r + 0.075, 0.033), (0.0, 0.033)], lift.GREEN, segments=36)
    for k in range(10):
        a = math.tau * (k + 0.5) / 10
        lift.bolt(b, (math.cos(a) * (r + 0.045), head + 0.033, math.sin(a) * (r + 0.045)), (0, 1, 0), 0.013)
    st.gearbox(b, (0, head + 0.255, 0), (0.44, 0.40, 0.42), flange_top=False)
    b.lathe((0, head + 0.255, -0.20), (0, 0, -1), [(0.0, 0.0), (0.17, 0.0), (0.17, 0.028), (0.120, 0.040), (0.112, 0.085), (0.15, 0.092), (0.15, 0.112), (0.0, 0.112)], lift.GREY, segments=24)
    st.motor(b, (0, head + 0.255, -0.305), length=0.56, radius=0.165, axis=(0, 0, -1), box_side=(1, 0, 0))
    b.box((0, head + 0.040, -0.56), (0.24, 0.024, 0.52), lift.GREEN, bevel=0.004)
    for sx in (-1, 1):
        b.section((sx * 0.09, head + 0.02, -0.76), (sx * 0.09, head - 0.46, -r + 0.01), lift.angle(0.05, 0.007), lift.GREEN, up=(1, 0, 0))
        b.box((sx * 0.09, head + 0.075, -0.56), (0.035, 0.06, 0.34), lift.GREY, bevel=0.006)
    platter.tilted(b, DRIVE, FALL)
    b.lathe((0, -0.445, 0), (0, 1, 0), [(0.0, 0.0), (0.175, 0.0), (0.175, 0.024), (0.125, 0.040), (0.110, 0.150), (0.135, 0.165), (0.135, 0.215), (0.09, 0.225), (0.075, 0.262)], lift.GREY, segments=28)
    st.spoked_wheel(b, 0.0, RADIUS, spokes=9)
    b.lathe((0, 0.195, 0), (0, 1, 0), [(0.085, 0.0), (0.085, 0.045), (0.070, 0.070), (0.030, 0.082), (0.0, 0.083)], lift.GREY, segments=20)
    b.pop()
    lift.ladder(b, -0.10, r + 0.095, 0.30, head - 0.10, width=0.32)
    # The cable comes up the column from the switch at its foot.
    b.pipe([(-r - 0.022, 0.05, 0.03), (-r - 0.022, head - 0.10, 0.03), (-r - 0.022, head + 0.20, -0.30), (-0.13, head + 0.26, -0.55), (0.10, head + 0.44, -0.58), (0.185, head + 0.36, -0.585)], 0.014, lift.RUBBER, sides=7, bend=0.08, steps=3)
    for y in (0.8, 1.9, 2.9, 3.8):
        b.box((-r - 0.018, y, 0.03), (0.050, 0.030, 0.055), lift.ZINC, bevel=0.003)
    b.box((-r - 0.085, 1.46, 0.03), (0.13, 0.36, 0.26), lift.GREY, bevel=0.010)
    b.box((-r - 0.153, 1.46, 0.03), (0.010, 0.32, 0.22), lift.GREY, bevel=0.003)
    b.lathe((-r - 0.157, 1.52, 0.03), (-1, 0, 0), [(0.040, 0.0), (0.040, 0.008), (0.016, 0.012), (0.014, 0.030), (0.0, 0.032)], lift.RED, segments=16)
    b.beam((-r - 0.180, 1.485, 0.03), (-r - 0.180, 1.585, 0.03), 0.018, 0.012, lift.STEEL, bevel=0.003)


def track(b: art.Builder, snow: float):
    """The beam that carries the track: the rope runs through the sleeves of the waiting poles, their pegs lie on two rails with a slot between them."""
    head = DRIVE - 0.86
    # What it hangs on: a clamp round the column, two arms, posts up to the beams.
    b.lathe((0, head - 0.20, 0), (0, 1, 0), [(0.188, -0.09), (0.206, -0.09), (0.206, 0.09), (0.188, 0.09)], lift.GREEN, segments=32)
    for sz in (-1, 1):
        b.section((-1.02, head - 0.20, sz * 0.225), (1.02, head - 0.20, sz * 0.225), lift.channel(0.15, 0.06, 0.009, flip=sz < 0), lift.GREEN)
        for sx in (-1, 1):
            b.section((sx * 0.20, head - 0.95, sz * 0.225), (sx * 0.80, head - 0.27, sz * 0.225), lift.angle(0.06, 0.008), lift.GREEN, up=(0, 0, sz))
            lift.bolt(b, (sx * 0.29, head - 0.20, sz * 0.236), (0, 0, sz), 0.016)
        b.lathe((0, head - 0.95, 0), (0, 1, 0), [(0.188, -0.05), (0.204, -0.05), (0.204, 0.05), (0.188, 0.05)], lift.GREEN, segments=32)
    for x in (-0.98, 0.72, 0.98):
        for z in (-0.225, 0.225):
            y, _ = on_rope(z, -0.36)
            b.section((x, head - 0.13, z), (x, y, z), lift.channel(0.10, 0.045, 0.008), lift.GREEN, up=(1, 0, 0))
    platter.tilted(b, DRIVE, FALL)
    last = FRONT + 0.18
    for x, flip in ((0.70, True), (1.00, False)):
        b.section((x, -0.36, -0.35), (x, -0.36, last), lift.channel(0.18, 0.065, 0.010, flip=flip), lift.GREEN)
    for z in (0.62, 1.30, 1.98, 2.66, 3.34, 4.02, 4.60):
        b.section((0.711, -0.40, z), (0.989, -0.40, z), lift.channel(0.10, 0.045, 0.008), lift.GREEN)
    for z0, z1 in ((0.62, 1.30), (1.30, 1.98), (1.98, 2.66), (2.66, 3.34), (3.34, 4.02)):
        b.section((0.72, -0.452, z0), (0.98, -0.452, z1), lift.angle(0.045, 0.006), lift.GREEN)
    # The rails with their run-on at the wheel, where a sleeve comes off the rim, and the stop at the lower end.
    slot = RADIUS - platter.OUT
    for x in (slot - 0.052, slot + 0.052):
        b.pipe([(x, -0.215, 0.18), (x, -0.130, 0.62), (x, -0.130, FRONT - 0.62), (x, -0.165, FRONT - 0.44)], 0.0125, lift.STEEL, sides=8, bend=0.4, steps=3)
        b.section((x, -0.170, 0.62), (x, -0.170, FRONT - 0.60), lift.angle(0.045, 0.006, flip=x > slot), lift.GREEN)
    for z in (0.75, 1.75, 2.75, 3.75):  # brackets: the inner rail from the beam, the outer one from above, round the sleeves
        b.box(((1.00 + slot - 0.05) / 2, -0.205, z), (slot - 0.95, 0.018, 0.060), lift.GREEN, bevel=0.002)
        b.box((1.012, -0.245, z), (0.018, 0.10, 0.060), lift.GREEN, bevel=0.002)
        b.pipe([(0.955, -0.27, z), (0.955, 0.185, z), (slot + 0.135, 0.185, z), (slot + 0.135, -0.175, z), (slot + 0.050, -0.175, z)], 0.0165, lift.GREEN, sides=9, bend=0.09, steps=4)
    # A sheet of zinc over the waiting poles keeps snow and ice off the sleeves.
    b.plate([(0.93, 0.215, 1.35), (0.93, 0.215, FRONT - 0.60), (slot + 0.17, 0.195, FRONT - 0.60), (slot + 0.17, 0.195, 1.35)], (0, 1, 0), 0.006, lift.ZINC)
    for x, y in ((0.93, 0.190), (slot + 0.17, 0.170)):
        b.box((x, y, (1.35 + FRONT - 0.60) / 2), (0.006, 0.055, FRONT - 1.95), lift.ZINC)
    # The end pulley holds the rope down before it climbs; it runs on an axle in two cheeks.
    r = 0.46
    for x in (0.78, 1.02):
        b.plate([(x, -0.27, FRONT - 0.36), (x, -0.27, last - 0.01), (x, r - 0.05, FRONT + 0.10), (x, r + 0.09, FRONT + 0.05), (x, r + 0.09, FRONT - 0.05), (x, r - 0.05, FRONT - 0.10)], (1, 0, 0), 0.012, lift.GREEN, bevel=0.002)
        b.box((x + 0.006, r, FRONT), (0.055, 0.13, 0.15), lift.GREY, bevel=0.010)
    b.tube((0.74, r, FRONT), (RADIUS + 0.085, r, FRONT), 0.026, lift.STEEL, sides=12)
    platter.pulley(b, (RADIUS, r, FRONT), r, spokes=8, segments=40, hub=0.075, wide=1.15)
    # The gate: a finger that holds the first pole, its lever and the cord the attendant pulls.
    z = FRONT - 0.50
    b.box((0.93, -0.18, z), (0.16, 0.15, 0.22), lift.GREY, bevel=0.012)
    b.tube((1.00, -0.18, z + 0.03), (slot + 0.09, -0.18, z + 0.03), 0.014, lift.STEEL, sides=8)
    b.beam((slot + 0.075, -0.20, z + 0.03), (slot + 0.075, -0.075, z - 0.03), 0.030, 0.012, lift.STEEL, bevel=0.003)
    b.pipe([(0.88, -0.12, z + 0.06), (0.88, 0.02, z + 0.10), (0.88, 0.04, z + 0.36)], 0.011, lift.RED, sides=7, bend=0.05, steps=3)
    b.pop()
    # The props from the beam's far end down to the column's foot, as at Oberstdorf in 1962.
    for z, size in ((2.05, 0.044), (4.12, 0.052)):
        y, zz = on_rope(z, -0.47)
        a, c = (0.85, y, zz), (0.24, 0.40, 0.40 if z < 3 else 0.52)
        b.tube(a, c, size, lift.GREEN, sides=16)
        b.box((0.85, y + 0.03, zz), (0.30, 0.020, 0.20), lift.GREEN, bevel=0.003)
        b.box((c[0], 0.255, c[2] + 0.02), (0.20, 0.030, 0.20), lift.GREEN, bevel=0.003)
        b.box((c[0], 0.32, c[2] + 0.01), (0.016, 0.16, 0.14), lift.GREEN, bevel=0.003)
    # The wing for the returning rope: a small pulley presses it down to the wheel's plane.
    platter.tilted(b, DRIVE, FALL)
    b.section((-0.98, -0.36, -0.35), (-0.98, -0.36, 1.52), lift.channel(0.18, 0.065, 0.010, flip=True), lift.GREEN)
    b.section((-0.969, -0.40, 1.34), (0.689, -0.40, 1.34), lift.channel(0.12, 0.050, 0.009), lift.GREEN)
    b.section((-0.94, -0.45, 1.30), (-0.20, -0.45, 0.0), lift.angle(0.05, 0.007), lift.GREEN)
    small = 0.34
    b.plate([(-0.99, -0.27, 0.98), (-0.99, -0.27, 1.50), (-0.99, small + 0.08, 1.29), (-0.99, small + 0.08, 1.19)], (1, 0, 0), 0.014, lift.GREEN, bevel=0.002)
    b.box((-0.985, small, 1.24), (0.07, 0.13, 0.14), lift.GREY, bevel=0.010)
    b.tube((-0.93, small, 1.24), (-RADIUS - 0.080, small, 1.24), 0.022, lift.STEEL, sides=12)
    platter.pulley(b, (-RADIUS, small, 1.24), small)
    b.pop()
    # The row of poles, hanging straight down from the falling rope. No two hang quite alike.
    rng = random.Random(1955)
    z = FRONT - 0.66
    for k in range(11):
        y, zz = on_rope(z)
        sway = (rng.uniform(-0.022, 0.030), rng.uniform(-0.030, 0.030)) if k else (0.0, 0.0)
        with b.push((RADIUS, y, zz), 180 + (rng.uniform(-17, 17) if k else 0.0)):
            b.push_axes((0, 0, 0), (1, 0, 0), (sway[0], 1, sway[1]))
            platter.pole(b, sides=6)
            b.pop()
        z -= rng.uniform(0.078, 0.150) + (0.16 if k == 6 else 0.0)  # and here one has not slid down yet
    if snow:
        platter.tilted(b, DRIVE, FALL)
        slope.snow_pad(b, 0.94, slot + 0.16, 1.37, FRONT - 0.62, 0.222, snow * 0.60, 3.0, n=5)
        slope.snow_line(b, (0.735, -0.268, 0.95), (0.735, -0.268, last - 0.50), 0.066, snow * 0.16, 7.0)
        slope.snow_line(b, (-0.955, -0.268, 0.30), (-0.955, -0.268, 0.95), 0.060, snow * 0.15, 9.0)
        b.pop()


def cage(b: art.Builder, snow: float):
    """The pipes the poles swing along while the wheel carries them round, and the trestle behind that holds them."""
    back, high = -2.35, 2.55
    pads = 1.02
    pipe = lambda points, r=0.0165, bend=0.3: b.pipe(points, r, lift.WORN, sides=7, bend=bend, steps=4)  # noqa: E731
    # The trestle: angle iron, crossed on its rear face.
    for sx in (-1, 1):
        for sz in (-1, 1):
            z = back + sz * 0.36
            st.block(b, sx * (pads + 0.10), z, 0.10, 0.36, 0.36, 0.03)
            b.section((sx * (pads + 0.10), 0.10, z), (sx * pads, high - 0.06, back + sz * 0.10), lift.angle(0.075, 0.009, flip=sx * sz > 0), lift.GREEN, up=(0, 0, -sz))
            b.box((sx * (pads + 0.10), 0.106, z), (0.20, 0.012, 0.20), lift.GREEN, bevel=0.002)
        b.section((sx * (pads + 0.055), 1.18, back - 0.23), (sx * (pads + 0.055), 1.18, back + 0.23), lift.angle(0.055, 0.007), lift.GREEN)
    for sx in (-1, 1):
        b.section((sx * (pads + 0.07), 0.34, back - 0.335 + (sx > 0) * 0.014), (-sx * (pads - 0.03), high - 0.16, back - 0.125 + (sx > 0) * 0.014), lift.angle(0.060, 0.008), lift.GREEN, up=(0, 0, -1))
    for z in (-0.10, 0.10):
        b.section((-pads - 0.16, high, back + z), (pads + 0.16, high, back + z), lift.channel(0.12, 0.055, 0.008, flip=z < 0), lift.GREEN)
    b.box((0, high + 0.064, back), (2 * pads + 0.36, 0.010, 0.30), lift.GREEN, bevel=0.002)
    # Outer rails: from beside the wheel's front down to the trestle, in pairs, and hoops between them.
    y0 = DRIVE + 0.05
    for sx in (-1, 1):
        for off in (0.0, 0.16):
            pipe([(sx * 1.66, y0 - off, 0.95), (sx * (1.66 - 0.02), y0 - 0.10 - off, 0.45), (sx * 1.02, high + 0.20 - off * 0.9, back + 0.05), (sx * 0.98, high + 0.075, back - 0.05)], 0.0175)
        for t in (0.25, 0.55, 0.85):
            at = lambda s, o: (sx * (1.64 - 0.62 * s), y0 - 0.10 - o + (high + 0.20 - y0 + 0.10) * s, 0.45 + (back - 0.40) * s)  # noqa: E731, B023
            b.tube(at(t, 0.0), at(t, 0.155), 0.010, lift.WORN, sides=6)
        b.box((sx * 0.99, high + 0.080, back), (0.17, 0.022, 0.24), lift.GREEN, bevel=0.003)
        for off in (0.0, 0.16):
            b.box((sx * 0.985, high + 0.115 + 0.02 * (off > 0), back + 0.03 - off * 0.35), (0.10, 0.060, 0.030), lift.GREEN, bevel=0.004)
        for z in (-0.09, 0.09):
            lift.bolt(b, (sx * 1.055, high + 0.091, back + z), (0, 1, 0), 0.012)
    # What carries their upper ends: arches over the ropes, off the beams.
    for sx, z in ((1, 0.92), (-1, 0.92)):
        y, zz = on_rope(z, -0.30)
        pipe([(sx * 0.985, y, zz), (sx * 0.985, y + 0.66, zz), (sx * 1.66, y + 0.66, zz), (sx * 1.66, y0 - 0.22, zz)], 0.0185, 0.16)
    for share, bulge in ((0.24, 1.60), (0.68, 1.62)):
        x, y, z = 1.64 - 0.62 * share, y0 - 0.10 + (high + 0.20 - y0 + 0.10) * share, 0.45 + (back - 0.40) * share
        turn = math.degrees(math.atan2(-z, x))
        arc = platter.ring(bulge, y, turn, 180 - turn, 14)
        pipe([(x, y, z), *arc[1:-1], (-x, y, z)], 0.0150, 0.0)
        for sx in (-1, 1):  # clamped to the slanting rails
            b.box((sx * x, y, z), (0.075, 0.075, 0.060), lift.GREEN, bevel=0.008)
            lift.bolt(b, (sx * (x + 0.037), y, z), (sx, 0, 0), 0.011)
    y = y0 - 0.10 + (high + 0.20 - y0 + 0.10) * 0.68
    for sx in (-1, 1):  # and held up from the trestle
        b.tube((sx * 0.42, high + 0.06, back + 0.08), (sx * 0.42, y, -1.565), 0.014, lift.WORN, sides=7)
        b.box((sx * 0.42, y, -1.565), (0.060, 0.060, 0.060), lift.GREEN, bevel=0.006)
    # Low hoop, at the height of a rider's hip: it keeps the discs from swinging out over the fence.
    pipe([(1.62, 1.55, 2.4), (1.62, 1.55, 0.2), *platter.ring(1.64, 1.55, 14, 166, 14), (-1.62, 1.55, 0.2), (-1.62, 1.62, 1.6)], 0.0175, 0.0)
    for sx in (-1, 1):
        for sz in (-1, 1):
            if sz > 0:
                b.section((sx * 1.10, 1.55, back + 0.23), (sx * 0.98, 1.55, -1.30), lift.angle(0.045, 0.006), lift.GREEN)
    b.tube((1.62, 1.55, 2.35), (1.62, 0.0 - 0.9, 2.35), 0.022, lift.WORN, sides=9)
    b.tube((-1.62, 1.62, 1.55), (-1.62, 0.0 - 0.9, 1.55), 0.022, lift.WORN, sides=9)
    b.tube((1.62, 1.55, 0.55), (1.62, 0.0 - 0.9, 0.55), 0.022, lift.WORN, sides=9)
    # Inner hoops, on spokes from the column.
    for y, r in ((2.35, 1.02),):
        pipe([(r - 0.02, y - 0.05, 1.05), (r, y, 0.45), *platter.ring(r, y, 8, 172, 14), (-r, y, 0.45), (-r + 0.02, y - 0.02, 0.9)], 0.0150, 0.0)
        for turn in (20, 90, 160):
            a = math.radians(turn)
            b.tube((0.17 * math.cos(a), y - 0.03, -0.17 * math.sin(a)), (r * math.cos(a), y - 0.02, -r * math.sin(a)), 0.0135, lift.WORN, sides=8)
        b.lathe((0, y - 0.03, 0), (0, 1, 0), [(0.188, -0.03), (0.202, -0.03), (0.202, 0.03), (0.188, 0.03)], lift.GREEN, segments=28)
    # Along the waiting poles: a pipe on each side keeps the wind from tangling them.
    slot = RADIUS - platter.OUT
    for off, fall in ((-0.115, 2.05), (0.115, 2.05)):
        ya, za = on_rope(1.35, -fall)
        yb, zb = on_rope(FRONT - 0.40, -fall)
        pipe([(slot + off * 1.5, ya + 0.10, za - 0.35), (slot + off, ya, za), (slot + off, yb, zb), (slot + off * 1.9, yb + 0.02, zb + 0.30)], 0.0150, 0.25)
        for z in (1.75, 3.75):
            y1, z1 = on_rope(z, -fall)
            y2, z2 = on_rope(z, -0.20 if off > 0 else -0.44)
            if off > 0:
                b.tube((slot + 0.135, y2, z2), (slot + off, y1, z1), 0.0115, lift.WORN, sides=7)
            else:
                b.tube((1.005, y2, z2), (slot + off, y1, z1), 0.0115, lift.WORN, sides=7)
    if snow:
        kit_snow.snow_cap(b, -pads - 0.17, pads + 0.17, back - 0.15, back + 0.15, high + 0.069, snow * 0.72, 5.0, n=7, whole=True)
        for sx in (-1, 1):
            for k, (t0, t1) in enumerate(((0.03, 0.30), (0.36, 0.52), (0.60, 0.95))):  # in lengths, as it slides off a sloping pipe
                at = lambda t, sx=sx: (sx * (1.64 - 0.62 * t), y0 - 0.085 + (high + 0.20 - y0 + 0.10) * t, 0.45 + (back - 0.40) * t)  # noqa: E731
                slope.snow_line(b, at(t0), at(t1), 0.036, snow * 0.12, 21.0 + sx + 3 * k, step=0.14)
            slope.snow_line(b, (sx * 0.93, 0.535, back - 0.345), (0.07 * sx, 1.385, back - 0.255), 0.044, snow * 0.11, 23.0 + sx, step=0.10)
            slope.snow_mound(b, sx * (pads + 0.10), back, 0.62, 0.95, 0.62, 25.0 + sx * 3, below=0.9, rings=9, sides=22)
        for share in (0.24, 0.68):
            y = y0 - 0.10 + (high + 0.20 - y0 + 0.10) * share
            arc = platter.ring(1.60 if share < 0.5 else 1.62, y + 0.012, 55, 125, 3)
            for k, (p, q) in enumerate(zip(arc, arc[1:])):
                slope.snow_line(b, p, q, 0.046, snow * 0.18, 31.0 + k + 9 * share, step=0.10)


def valley(snow: float = 0.0) -> art.Builder:
    b = art.Builder(finish=True)
    rng = random.Random(1962)
    drive(b)
    track(b, snow)
    cage(b, snow)
    # Fences: along the poles' way round the wheel, and beside the queue.
    st.fence(b, [(1.86, 2.52), (1.91, 0.75), (1.92, -0.95), (1.86, -2.50), (1.45, -3.12), (-0.05, -3.24), (-1.55, -3.10), (-1.94, -2.45), (-1.98, -0.60)], rng, side=1, snow=snow * 0.35, step=0.20)
    st.fence(b, [(3.32, -2.10), (3.27, -0.50), (3.30, 1.05)], rng, side=-1, snow=snow * 0.35, step=0.20)
    with b.push((-3.72, 0, 1.75)):
        bank = lambda side, x: 0.06 if side == "front" and 0.2 < x < 1.6 else 0.12 if side == "right" else 0.44  # noqa: E731
        walls = platter.shed(b, rng, 2.55, 2.30, 2.95, 2.38, windows=[("right", 0.62, 1.18, 1.05, 0.88), ("back", 1.48, 1.30, 0.62, 0.72)], door=("front", 0.45, 0.30, 0.86, 1.90),
                             snow=snow, limit=(-2.55, -2.45, 2.10, 2.55), bank=bank, seed=13.0)
        with walls["back"]:
            b.picture(1.17, 2.17, 1.25, 0.25, 0.066, 0.028, "TrimSigns:schlepplift", "TrimJoinery:stain", margin=0.03)
        with walls["front"]:
            kit.lamp(b, 1.85, 2.02, reach=0.36)
        with walls["right"]:  # the telephone wire comes in under the eave
            b.lathe((0.30, 2.20, 0.055), (0, 0, 1), [(0.0, 0.0), (0.030, 0.0), (0.026, 0.03), (0.032, 0.05), (0.0, 0.06)], lift.WHITE, segments=10)
    # The rules for the ride, where one waits.
    for x in (2.98, 3.82):
        slope.round_post(b, x, 1.95, 2.05, 0.045, below=st.DEEP)
    with b.push((3.40, 0, 1.895), 180):
        b.picture(-0.21, 1.42, 0.4375, 0.4375, 0.0, 0.026, "TrimSigns:queue", st.PLANKS[1], margin=0.03)
        b.box((0, 1.86, -0.030), (1.0, 0.075, 0.022), st.PLANKS[0], bevel=0.004)
        b.box((0, 1.47, -0.030), (1.0, 0.075, 0.022), st.PLANKS[1], bevel=0.004)
    lift.signal_post(b, -0.20, 0.0, 4.95)
    lift.cast(b, (-0.20, -st.DEEP / 2, 4.95), (0.18, st.DEEP, 0.18), 0.012)
    if snow:
        platter.tilted(b, DRIVE, FALL)
        st.rime(b, 0.0, RADIUS, top=0.053, wide=0.085, seed=6.0)
        b.pop()
        slope.snow_mound(b, 0.0, 0.0, 1.22, 1.22, 1.05, 7.0, below=st.DEEP * 0.4, rings=9, sides=22)
        for k, (x, z) in enumerate(((1.91, 0.75), (1.86, -2.50), (-1.94, -2.45), (3.30, 1.05))):
            slope.snow_mound(b, x, z, 0.34, 0.40, 0.13, 12.0 + k, below=0.8, rings=8, sides=18)
        slope.snow_ball(b, 2.98, 2.05, 1.95, 0.048, 0.05, 3, sides=9)
        slope.snow_ball(b, 3.82, 2.05, 1.95, 0.048, 0.05, 5, sides=9)
        # What the shovels threw out of the lane and off the hut's door: one long bank behind the fence, one before the hut.
        slope.snow_heap(b, -0.25, -4.05, 2.05, 0.78, 0.50, 23.0, yaw=3.0, below=1.2, rings=10, sides=30)
        slope.snow_heap(b, -5.35, 4.15, 1.15, 0.72, 0.46, 26.0, yaw=-24.0, below=1.2, rings=10, sides=26)
    return st.keep_clear(b, "PlatterValley")


def return_wheel(b: art.Builder, snow: float):
    """The wheel at the top hangs in the air: the haul rope pulls it down the hill, the tension rope up. A yoke holds it and the pipes that lead the
    empty poles round."""
    y = RETURN
    st.spoked_wheel(b, y, RADIUS, spokes=10)
    top, low = y + 0.30, y - 0.30
    for level in (top, low):
        for sx in (-1, 1):
            b.section((sx * 0.10, level, -0.55), (sx * 0.10, level, 1.78), lift.channel(0.14, 0.055, 0.009, flip=sx < 0), lift.GREEN)
        for z in (-0.52, 0.55, 1.45):
            b.box((0, level, z), (0.20, 0.10, 0.012), lift.GREEN)
        b.box((0, level, 0), (0.42, 0.15, 0.36), lift.GREY, bevel=0.014)
        for sx in (-1, 1):
            for sz in (-1, 1):
                lift.bolt(b, (sx * 0.17, level + math.copysign(0.075, level - y), sz * 0.14), (0, math.copysign(1, level - y), 0), 0.014)
    b.tube((0, low - 0.10, 0), (0, top + 0.11, 0), 0.045, lift.STEEL, sides=16)
    for sx in (-1, 1):  # behind the wheel the two halves are joined by plates, in which the rope's pulley sits
        b.plate([(sx * 0.105, low - 0.07, 1.42), (sx * 0.105, low - 0.07, 1.62), (sx * 0.105, y - 0.12, 2.14), (sx * 0.105, y + 0.12, 2.14), (sx * 0.105, top + 0.07, 1.62), (sx * 0.105, top + 0.07, 1.42)], (sx, 0, 0), 0.012, lift.GREEN, bevel=0.002)
        for dy in (-0.27, 0.27):
            lift.bolt(b, (sx * 0.117, y + dy, 1.50), (sx, 0, 0), 0.015)
    platter.pulley(b, (0, y, 1.93), 0.27, segments=32)
    b.tube((-0.15, y, 1.93), (0.15, y, 1.93), 0.024, lift.STEEL, sides=10)
    # Outriggers over the rim and the hoops under them.
    pipe = lambda points, r=0.0165, bend=0.2: b.pipe(points, r, lift.WORN, sides=7, bend=bend, steps=4)  # noqa: E731
    drop = y - 0.85
    for turn in (0, 180, 225, 315):
        a = math.radians(turn)
        c, s = math.cos(a), -math.sin(a)
        pipe([(c * 0.12, top + 0.09, s * 0.12), (c * 1.68, top + 0.09, s * 1.68), (c * 1.68, drop, s * 1.68)], 0.0185, 0.22)
    pipe([(1.50, drop + 0.12, -1.55), (1.68, drop, -0.70), *platter.ring(1.68, drop, 0, -180, 16), (-1.68, drop, -0.70), (-1.50, drop + 0.12, -1.55)], 0.0185, 0.0)
    for turn in (0, 180, 225, 315):  # each hanger ends in a clamp round the hoop
        a = math.radians(turn)
        b.box((1.68 * math.cos(a), drop, -1.68 * math.sin(a)), (0.070, 0.070, 0.070), lift.GREEN, bevel=0.008)
    if snow:
        st.rime(b, y, RADIUS, top=0.053, wide=0.085, seed=8.0)
        for sx in (-1, 1):
            slope.snow_line(b, (sx * 0.125, top + 0.071, 0.24), (sx * 0.125, top + 0.071, 1.40), 0.055, snow * 0.15, 41.0 + sx, step=0.10)
            slope.snow_line(b, (sx * 0.35, top + 0.107, 0), (sx * 1.46, top + 0.107, 0), 0.050, snow * 0.20, 44.0 + sx, step=0.10)


def anchor(b: art.Builder, snow: float):
    """The raking mast behind the wheel with its guys, and the weight on the end of the tension rope."""
    foot, head = (0.0, 0.34, MAST_FOOT), (0.0, 6.55, MAST_HEAD)
    length = math.dist(foot, head)
    up = tuple((q - p) / length for p, q in zip(foot, head))
    st.block(b, 0, MAST_FOOT, 0.22, 1.15, 1.15, 0.045)
    b.push_axes(foot, (1, 0, 0), up)
    r = 0.165
    b.box((0, -0.075, 0), (0.62, 0.030, 0.58), lift.GREEN, bevel=0.005)
    for sx in (-1, 1):
        for sz in (-1, 1):
            b.tube((sx * 0.24, -0.16, sz * 0.22), (sx * 0.24, 0.0, sz * 0.22), 0.013, lift.ZINC, sides=8)
            b.tube((sx * 0.24, -0.060, sz * 0.22), (sx * 0.24, -0.036, sz * 0.22), 0.024, lift.ZINC, sides=6)
    for k in range(4):
        with b.push((0, 0, 0), 45 + 90 * k):
            b.plate([(r - 0.01, -0.062, -0.006), (0.30, -0.062, -0.006), (0.30, -0.030, -0.006), (r - 0.01, 0.22, -0.006)], (0, 0, 1), 0.012, lift.GREEN, bevel=0.002)
    b.tube((0, -0.07, 0), (0, length, 0), r, lift.GREEN, sides=32, radius_b=0.135)
    for y in (length - 0.12, length - 1.46):
        b.lathe((0, y, 0), (0, 1, 0), [(0.13, -0.06), (0.158, -0.06), (0.160, -0.057), (0.160, 0.057), (0.158, 0.06), (0.13, 0.06)], lift.GREEN, segments=30)
    b.lathe((0, length, 0), (0, 1, 0), [(0.134, -0.01), (0.146, -0.01), (0.146, 0.010), (0.0, 0.016)], lift.GREEN, segments=28)
    with b.push((0, 0, 0), -90):  # on its side, clear of the weight
        lift.ladder(b, 0.0, 0.29, 0.55, length - 0.55, width=0.32)
    b.pop()
    # The head: two cheeks with the pulley over which the rope drops to the weight.
    hx, hy, hz = head
    big = 0.30
    cy, cz = hy + 0.26, hz + 0.10
    for sx in (-1, 1):
        b.plate([(sx * 0.080, hy - 0.10, hz - 0.12), (sx * 0.080, hy - 0.10, hz + 0.13), (sx * 0.080, cy + 0.07, cz + 0.07), (sx * 0.080, cy + 0.07, cz - 0.07)], (sx, 0, 0), 0.014, lift.GREEN, bevel=0.002)
    b.tube((-0.14, cy, cz), (0.14, cy, cz), 0.024, lift.STEEL, sides=10)
    platter.pulley(b, (0, cy, cz), big, segments=34)
    # The tension rope: from a lug on the mast round the yoke's pulley, back over the head, down to the weight. It pulls the wheel twice.
    share = (length - 1.46) / length
    lug = tuple(p + (q - p) * share for p, q in zip(foot, head))
    b.box((0, lug[1], lug[2] - 0.19), (0.030, 0.12, 0.14), lift.GREEN, bevel=0.006)
    y = RETURN
    st.rope_run(b, [(0, lug[1], lug[2] - 0.22), (0, y - 0.27, 1.93)], 0.011)
    b.lathe((0, lug[1] - 0.018, lug[2] - 0.34), (0, (y - 0.27 - lug[1]), 1.93 - lug[2]), [(0.0, -0.05), (0.022, -0.045), (0.024, 0.05), (0.012, 0.10), (0.0, 0.10)], lift.ZINC, segments=10)
    # Tangents: from the top of the yoke's pulley to the top of the mast's one.
    gap = math.hypot(cz - 1.93, cy - y)
    lean = math.atan2(cy - y, cz - 1.93) - math.asin((big - 0.27) / gap) * -1
    n = (-math.sin(lean), math.cos(lean))
    st.rope_run(b, [(0, y + n[1] * 0.27, 1.93 + n[0] * 0.27), (0, cy + n[1] * big, cz + n[0] * big)], 0.011)
    wz = cz + big
    eye = st.weight_stack(b, 0.0, wz + 0.0, 1.30, 4, width=0.92, depth=0.72, tall=0.25)
    b.box((0, 1.285, wz), (0.94, 0.028, 0.74), lift.GREEN, bevel=0.004)
    st.rope_run(b, [(0, cy, wz), (0, eye - 0.06, wz)], 0.011)
    # The guys, to four anchor blocks, with turnbuckles.
    for sx, ax, az in ((-1, -1.75, MAST_HEAD + 2.75), (1, 1.75, MAST_HEAD + 2.75), (-1, -3.10, MAST_HEAD + 0.55), (1, 3.10, MAST_HEAD + 0.55)):
        st.block(b, ax, az, 0.26, 0.62, 0.62, 0.04)
        a, c = (sx * 0.150, hy - 0.12, hz + 0.05), (ax, 0.46, az - 0.05)
        st.rope_run(b, [a, tuple(p + (q - p) * 0.90 for p, q in zip(a, c))], 0.009)
        p, q = tuple(p + (q - p) * 0.90 for p, q in zip(a, c)), tuple(p + (q - p) * 0.985 for p, q in zip(a, c))
        way = tuple(v - u for u, v in zip(p, q))
        b.lathe(p, way, [(0.0, -0.02), (0.011, -0.01), (0.011, 0.10), (0.021, 0.11), (0.021, 0.42), (0.011, 0.43), (0.011, 0.56), (0.0, 0.57)], lift.ZINC, segments=10)
        b.torus((ax, 0.40, az - 0.03), (1, 0, 0), 0.055, 0.013, lift.STEEL, segments=16, sides=7)
        b.box((ax, 0.30, az), (0.20, 0.03, 0.20), lift.GREEN, bevel=0.004)
        if snow:
            slope.snow_mound(b, ax, az, 0.78, 0.80, 0.80, 51.0 + ax, below=st.DEEP * 0.4, rings=9, sides=20)
    if snow:
        slope.snow_mound(b, 0.0, MAST_FOOT, 1.10, 1.08, 0.95, 55.0, below=st.DEEP * 0.4)
        slope.snow_pad(b, -0.45, -0.32, wz - 0.35, wz + 0.35, 2.295, snow * 0.36, 56.0)
        slope.snow_pad(b, 0.32, 0.45, wz - 0.35, wz + 0.35, 2.295, snow * 0.36, 57.0)
        slope.snow_pad(b, -0.28, 0.28, wz + 0.05, wz + 0.35, 2.295, snow * 0.36, 58.0)


def top(snow: float = 0.0) -> art.Builder:
    b = art.Builder(finish=True)
    rng = random.Random(1963)
    return_wheel(b, snow)
    anchor(b, snow)
    # Where riders let go: the notice stands between the ropes, ahead of the wheel.
    z = -3.05
    for x in (-0.47, 0.47):
        slope.round_post(b, x, z, 2.52, 0.045, below=st.DEEP)
    with b.push((0, 0, z - 0.055), 180):
        b.picture(-0.375, 2.12, 0.75, 0.25, 0.0, 0.028, "TrimSigns:loslassen", st.PLANKS[1], margin=0.022)
        b.box((0, 1.72, 0.0), (1.02, 0.09, 0.024), st.PLANKS[0], bevel=0.004)
    # Nobody skis on under the wheel or stands under the weight.
    st.fence(b, [(2.15, 0.75), (0.75, 1.15), (-0.75, 1.15), (-2.15, 0.75)], rng, side=1, snow=snow * 0.35, step=0.11)
    st.fence(b, [(-1.10, 4.25), (-1.12, 6.10), (1.12, 6.10), (1.10, 4.25)], rng, side=1, snow=snow * 0.35, step=0.11)
    with b.push((-3.05, 0, -1.70), 90):
        st.shelter(b, rng, snow=snow * 0.8)
    lift.signal_post(b, -2.10, 0.0, -2.62)
    lift.cast(b, (-2.10, -st.DEEP / 2, -2.62), (0.18, st.DEEP, 0.18), 0.012)
    if snow:
        for x in (-0.47, 0.47):
            slope.snow_ball(b, x, 2.52, z, 0.048, 0.05, 7, sides=9)
        slope.snow_line(b, (-0.40, 2.392, z - 0.068), (0.40, 2.392, z - 0.068), 0.050, 0.05, 61.0)
        slope.snow_mound(b, -0.47, z, 0.32, 0.38, 0.15, 60.0, below=0.8)
        for k, (x, zz) in enumerate(((2.15, 0.75), (0.75, 1.15), (-0.75, 1.15), (-2.15, 0.75), (-1.12, 6.10), (1.12, 6.10))):
            slope.snow_mound(b, x, zz, 0.36, 0.38, 0.17, 62.0 + k, below=0.8, rings=8, sides=18)
        slope.snow_heap(b, -3.6, 2.4, 0.85, 1.35, 0.46, 31.0, yaw=6.0, below=1.2, rings=9, sides=22)
        slope.snow_clods(b, rng, -3.5, 2.4, 1.2, 9, 0.075)
    return st.keep_clear(b, "PlatterTop")


if __name__ == "__main__":
    art.run(__file__, {"PlatterValleyStation": valley(), "PlatterValleyStationSnow": valley(0.34), "PlatterTopStation": top(), "PlatterTopStationSnow": top(0.34)})
