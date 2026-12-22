"""KESTREL 1950s rope tow: line post, drive with its engine shed, return with a box of stones for a weight, and the tow handle.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_rope_tow.py

The two ropes run at different heights, so the wheels at both ends stand tilted; see README.md beside this file.
"""

import math
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_alpine_kit as kit  # noqa: E402
import kestrel_art as art  # noqa: E402
import kestrel_lift_kit as lift  # noqa: E402
import kestrel_slope_kit as slope  # noqa: E402
import kestrel_station_kit as st  # noqa: E402

HALF = 0.9  # half the gauge
UPHILL, RETURN = 1.12, 2.37  # where the ropes rest on a post
LOW, RISE = 1.0, 1.25  # at a station: the uphill rope, and how much higher the other one runs
HUB = LOW + RISE / 2
RADIUS = math.hypot(HALF, RISE / 2)
AXLE = (RISE / 2 / RADIUS, HALF / RADIUS, 0.0)  # the wheel's axle leans towards the uphill rope
ACROSS = (HALF / RADIUS, -RISE / 2 / RADIUS, 0.0)
STOP, NOTICE = -0.80, -2.45  # the return's stop cord and its notice: riders let go before the notice, at z = -3.2, and leave to +x
WOOD, OLD, HEWN = kit.GREY[0], kit.GREY[1], kit.HEWN
BARK = "TrimTimber:brown0"


def pole(b: art.Builder, a, c, radius: float, taper: float = 0.88, material: str = WOOD, sides: int = 10):
    b.tube(a, c, radius, material, sides=sides, radius_b=radius * taper)


def pegged(b: art.Builder, at, axis, length: float, size: float = 0.012, material: str = lift.ZINC):
    """A threaded rod with washers and nuts through a joint."""
    ax = tuple(v / math.dist((0, 0, 0), axis) for v in axis)
    a, c = (tuple(p + s * v * length / 2 for p, v in zip(at, ax)) for s in (-1, 1))
    b.tube(a, c, size * 0.6, material, sides=6)
    for p, s in ((a, 1), (c, -1)):
        q = tuple(v + s * w * 0.018 for v, w in zip(p, ax))
        b.tube(tuple(v + s * w * 0.012 for v, w in zip(p, ax)), q, size, material, sides=6)


# The game draws all posts as one batch with one material, so a post takes everything from the slopes' own sheet.
ZINC, IRON, POLE = slope.ZINC, slope.IRON, slope.POLE


def tow_sheave(b: art.Builder, x: float, rope: float, radius: float = 0.15, out: int = 1):
    """A small cast wheel in a strap fork, and the bent bar that keeps the rope in and gloves out."""
    r, y = radius, rope - radius
    b.lathe((x, y, 0), (1, 0, 0), [(r + 0.022, -0.036), (r + 0.022, -0.028), (r, -0.010), (r, 0.010), (r + 0.022, 0.028), (r + 0.022, 0.036), (r - 0.030, 0.030), (r - 0.030, -0.030), (r + 0.022, -0.036)], [ZINC, IRON, IRON, IRON, ZINC, IRON, IRON, IRON], segments=22)
    for k in range(5):
        a = math.tau * (k + 0.3) / 5
        c, q = math.cos(a), math.sin(a)
        b.beam((x, y + c * 0.02, q * 0.02), (x, y + c * (r - 0.022), q * (r - 0.022)), 0.034, 0.016, IRON, up=(1, 0, 0))
    b.tube((x - 0.045, y, 0), (x + 0.045, y, 0), 0.030, IRON, sides=10)
    b.tube((x - 0.088, y, 0), (x + 0.088, y, 0), 0.012, ZINC, sides=7)
    for sx in (-1, 1):
        b.plate([(x + sx * 0.066, y - 0.215, -0.032), (x + sx * 0.066, y - 0.215, 0.032), (x + sx * 0.066, y + 0.030, 0.024), (x + sx * 0.066, y + 0.030, -0.024)], (sx, 0, 0), 0.007, IRON)
    b.pipe([(x + out * 0.080, y, 0.0), (x + out * 0.125, y + 0.02, -r * 0.7), (x + out * 0.125, y + r * 1.25, -r * 0.7), (x + out * 0.125, y + r * 1.25, r * 0.7), (x + out * 0.125, y + 0.02, r * 0.7), (x + out * 0.080, y, 0.0)], 0.007, ZINC, sides=5, bend=0.03, steps=1)


def post(snow: float = 0.0) -> art.Builder:
    """A larch pole with a high arm for the returning rope and a low bracket for the rope the skiers hold."""
    b = art.Builder(finish=True)
    rng = random.Random(1950)
    foot, x = -lift.TOWER_FOUNDATION, 0.0
    b.tube((x, foot, 0), (x, 0.06, 0), 0.150, POLE, sides=11, radius_b=0.146)
    # What the lift tool stretches is the plain middle of the pole.
    b.tube((x, 0.06, 0), (x, 0.60, 0), 0.146, POLE, sides=11, radius_b=0.140, caps=False)
    b.tube((x, 0.60, 0), (x, 2.78, 0), 0.140, POLE, sides=11, radius_b=0.112)
    b.lathe((x, 2.775, 0), (0, 1, 0), [(0.128, -0.05), (0.150, 0.0), (0.150, 0.012), (0.0, 0.085)], ZINC, segments=12)  # a tin hat against the rain
    for k in range(6):  # oak wedges driven round the foot
        a = math.tau * (k + 0.4 * rng.random()) / 6
        c, q = math.cos(a), math.sin(a)
        b.beam((x + c * 0.170, -0.40, q * 0.170), (x + c * 0.205, 0.10 + 0.05 * rng.random(), q * 0.205), 0.085, 0.050, slope.PLANKS[k % 2], up=(-q, 0, c), bevel=0.006)
    b.lathe((x, 1.50, 0), (0, 1, 0), [(0.128, 0.0), (0.1325, 0.002), (0.1300, 0.118), (0.1255, 0.12)], slope.RED, segments=14)  # a painted ring at eye height
    # The high arm: two halved beams clamped round the pole, a strut under the long side.
    arm = RETURN - 0.15 - 0.235
    for sz in (-1, 1):
        b.box((-0.50, arm, sz * 0.155), (1.34, 0.14, 0.055), slope.PLANKS[1], bevel=0.007)
        for px in (-0.16, 0.05):
            pegged(b, (px, arm, 0), (0, 0, 1), 0.44, material=ZINC)
        b.beam((x, arm - 0.62, sz * 0.130), (-0.70, arm - 0.05, sz * 0.100), 0.080, 0.050, slope.PLANKS[1], up=(0, 0, 1), bevel=0.006)
        pegged(b, (x, arm - 0.60, sz * 0.13), (0, 0, 1), 0.10, material=ZINC)
    b.box((-HALF, arm + 0.085, 0), (0.17, 0.035, 0.37), IRON, bevel=0.004)
    tow_sheave(b, -HALF, RETURN, out=-1)
    # The low bracket: one beam past the pole and a strut under it, open on the skiers' side.
    low = UPHILL - 0.15 - 0.235
    b.box((0.50, low, 0.172), (1.24, 0.13, 0.060), slope.PLANKS[1], bevel=0.007)
    b.beam((x + 0.02, low - 0.42, 0.165), (0.62, low - 0.05, 0.165), 0.080, 0.050, slope.PLANKS[1], up=(0, 0, 1), bevel=0.006)
    for px in (-0.10, 0.02):
        pegged(b, (px, low, 0.02), (0, 0, 1), 0.42, material=ZINC)
    b.box((HALF, low + 0.078, 0.06), (0.17, 0.030, 0.30), IRON, bevel=0.004)
    b.box((HALF, low + 0.03, 0.137), (0.17, 0.13, 0.012), IRON, bevel=0.003)
    tow_sheave(b, HALF, UPHILL, out=-1)
    if snow:
        slope.snow_pad(b, -1.16, -0.24, -0.18, 0.18, arm + 0.07, snow * 0.45, 2.0)
        slope.snow_pad(b, 0.12, 0.76, 0.145, 0.20, low + 0.065, snow * 0.35, 3.0, nx=7, nz=5)
        b.lathe((x, 2.79, 0), (0, 1, 0), [(0.150, 0.0), (0.158, snow * 0.25), (0.115, snow * 0.55), (0.0, snow * 0.72)], kit.SNOW, segments=12)
        slope.snow_mound(b, x, 0, 0.62, 0.58, 0.26, 4.0, below=lift.TOWER_FOUNDATION * 0.45)
    return b


def tilted(b: art.Builder):
    """The wheel's own frame: +Y up its axle, the hub at the origin."""
    return b.push_axes((0, HUB, 0), ACROSS, AXLE)


def wheel_stand(b: art.Builder, base_y: float, base_x: float, gear: bool):
    """The wheel on its leaning axle: a bearing tube welded to a base plate and held by four raking channels."""
    with tilted(b):
        st.spoked_wheel(b, 0.0, RADIUS, spokes=8, hub=0.15, rise=0.13)
        b.tube((0, -0.16, 0), (0, -0.90, 0), 0.085, lift.GREEN, sides=14)
        for y in (-0.17, -0.86):
            b.lathe((0, y, 0), (0, 1, 0), [(0.080, -0.035), (0.125, -0.035), (0.125, 0.035), (0.080, 0.035)], lift.GREY, segments=16)
        b.tube((0, 0.16, 0), (0, 0.235, 0), 0.045, lift.STEEL, sides=10)
        b.lathe((0, 0.20, 0), (0, 1, 0), [(0.0, -0.02), (0.060, -0.02), (0.060, 0.02), (0.0, 0.02)], lift.ZINC, segments=6)
        top = [b.world((sx * 0.10, -0.22, sz * 0.09)) for sx in (-1, 1) for sz in (-1, 1)]
    for k, (sx, sz) in enumerate((sx, sz) for sx in (-1, 1) for sz in (-1, 1)):
        a = (base_x + sx * 0.40, base_y + 0.02, sz * 0.42)
        b.section(a, tuple(top[k]), lift.channel(0.10, 0.05, 0.009, flip=sx * sz > 0), lift.GREEN, up=(0, 0, sz))
        b.box((a[0], base_y + 0.012, a[2]), (0.20, 0.022, 0.18), lift.GREEN, bevel=0.003)
        st.anchor_bolts(b, a[0], base_y + 0.02, a[2], 0.13, 0.11, 0.012)
    for sz in (-1, 1):
        b.section((base_x - 0.36, base_y + 0.36, sz * 0.36), (base_x + 0.36, base_y + 0.36, sz * 0.36), lift.angle(0.05, 0.007), lift.GREEN, up=(0, 0, -sz))
    if gear:
        with tilted(b):
            low = b.world((0, -1.02, 0))
        st.gearbox(b, (low[0], low[1] + 0.02, 0), (0.34, 0.34, 0.34), flange_top=False)
        return tuple(low)
    return None


def engine(b: art.Builder, x: float, y: float, z: float):
    """A petrol engine of the 1930s out of a lorry, bedded on two sleepers, radiator to the back wall. Its shaft leaves along +Z."""
    with b.push((x, y, z)):
        for sx in (-1, 1):
            b.box((sx * 0.24, 0.09, -0.05), (0.15, 0.18, 1.45), HEWN, bevel=0.010)
        b.box((0, 0.30, 0), (0.36, 0.24, 0.80), lift.GREY, bevel=0.030)  # the sump and crankcase
        b.box((0, 0.545, -0.02), (0.27, 0.27, 0.70), lift.GREY, bevel=0.018)
        b.box((0, 0.715, -0.02), (0.25, 0.075, 0.68), "TrimJoinery:iron", bevel=0.012)
        for k in range(4):  # plugs with their leads, and the manifold's four branches
            zz = -0.26 + 0.16 * k
            b.tube((0.05, 0.75, zz), (0.05, 0.81, zz), 0.011, lift.ZINC, sides=6)
            b.pipe([(0.05, 0.81, zz), (0.10, 0.88, zz), (0.15, 0.86, 0.02), (0.17, 0.62, 0.02)], 0.005, st.CABLE, sides=4, bend=0.04, steps=1, caps=False)
            b.pipe([(-0.13, 0.62, zz), (-0.22, 0.62, zz), (-0.24, 0.55, zz)], 0.022, "TrimJoinery:iron", sides=7, bend=0.03, steps=1)
        b.tube((-0.24, 0.55, -0.34), (-0.24, 0.55, 0.30), 0.032, "TrimJoinery:iron", sides=8)
        b.pipe([(-0.24, 0.55, -0.32), (-0.24, 0.55, -0.50), (-0.24, 1.30, -0.50), (-0.24, 2.9, -0.50)], 0.028, "TrimJoinery:iron", sides=8, bend=0.10, steps=2)
        b.lathe((0.17, 0.50, 0.02), (0, 1, 0), [(0.045, 0.0), (0.045, 0.07), (0.055, 0.075), (0.055, 0.13), (0.0, 0.145)], "TrimJoinery:iron", segments=10)  # distributor
        b.lathe((0.0, 0.80, 0.22), (0, 1, 0), [(0.030, -0.04), (0.030, 0.02), (0.080, 0.035), (0.080, 0.105), (0.0, 0.13)], lift.GREEN, segments=14)  # carburettor and its air cleaner
        # Radiator, its header tank and the fan.
        b.box((0, 0.56, -0.62), (0.56, 0.60, 0.075), "TrimJoinery:iron", bevel=0.008)
        for k in range(9):
            b.box((-0.24 + 0.06 * k, 0.54, -0.578), (0.012, 0.50, 0.012), lift.ZINC)
        b.box((0, 0.885, -0.62), (0.58, 0.085, 0.10), "TrimLift:brass", bevel=0.014)
        b.lathe((0, 0.925, -0.62), (0, 1, 0), [(0.028, 0.0), (0.028, 0.03), (0.036, 0.032), (0.036, 0.052), (0.0, 0.058)], "TrimLift:brass", segments=10)
        b.tube((0, 0.53, -0.38), (0, 0.53, -0.50), 0.030, lift.STEEL, sides=8)
        for k in range(4):
            a = math.tau * k / 4 + 0.3
            b.beam((0, 0.53, -0.49), (math.cos(a) * 0.20, 0.53 + math.sin(a) * 0.20, -0.485), 0.060, 0.006, lift.GREEN, up=(0.5, 0.2, 1))
        # Bell housing, gearbox with its lever, and the drum brake.
        b.lathe((0, 0.36, 0.38), (0, 0, 1), [(0.0, 0.0), (0.20, 0.0), (0.21, 0.04), (0.17, 0.14), (0.0, 0.15)], lift.GREY, segments=18)
        b.box((0, 0.34, 0.62), (0.21, 0.24, 0.30), lift.GREY, bevel=0.020)
        b.pipe([(0.02, 0.46, 0.60), (0.04, 0.72, 0.56), (0.03, 0.92, 0.64)], 0.010, lift.STEEL, sides=6, bend=0.08, steps=2)
        b.lathe((0.03, 0.935, 0.645), (0, 1, 0), [(0.0, -0.022), (0.018, -0.016), (0.024, 0.0), (0.018, 0.016), (0.0, 0.022)], "TrimLift:black", segments=9)


def shed(b: art.Builder, rng: random.Random, snow: float):
    """The engine shed: boarded, its double door standing open towards the wheel so the driver sees the line."""
    w, d, wall, ridge, plinth = 2.30, 2.15, 2.02, 2.86, 0.16
    pitch = math.degrees(math.atan2(ridge - wall, w / 2))
    roof = kit.Roof(ridge=ridge, pitch=pitch, half_width=w / 2 + 0.30, z0=-d / 2 - 0.30, z1=d / 2 + 0.34)
    kit.plinth(b, w + 0.06, d + 0.06, plinth, below=st.DEEP, seed=21)
    tones = kit.GREY * 3 + ("TrimTimber:brown0",)
    walls = {"front": kit.Wall(b, (-w / 2, 0, d / 2), 0, w), "right": kit.Wall(b, (w / 2, 0, d / 2), 90, d), "back": kit.Wall(b, (w / 2, 0, -d / 2), 180, w), "left": kit.Wall(b, (-w / 2, 0, -d / 2), 270, d)}
    x0, x1, head = 0.22, 1.52, 1.86  # the doorway
    holes = {"front": [(x0, plinth - 0.05, x1, head)], "right": [(0.62, 1.05, 1.32, 1.65)]}
    for name, frame in walls.items():
        gable = name in ("front", "back")
        top = (lambda x: roof.y(x - w / 2) - 0.015) if gable else (lambda x: roof.y(w / 2) - 0.015)
        with frame:
            st.clad(b, frame, plinth - 0.05, top, rng, 0.02, board=0.23, openings=holes.get(name, ()), storey=0.0)
            seen = [(a, c, e - a, f - c) for a, c, e, f in holes.get(name, ())] if name == "right" else []
            if name == "front":  # the inside of the wall either side of the doorway
                for a, e in ((0.0, x0), (x1, w)):
                    b.poly([(e, plinth, -0.012), (a, plinth, -0.012), (a, top(a), -0.012), (e, top(e), -0.012)], tones[0])
            else:
                st.lining(b, frame.length, plinth, top, seen, rng, tones)
            for a, c, ww, hh in seen:
                kit.casement(b, a, c, ww, hh, "glassDark", rng, shutters=False, reveal=0.05, bars=1)
    b.poly([(-w / 2, plinth + 0.005, d / 2), (w / 2, plinth + 0.005, d / 2), (w / 2, plinth + 0.005, -d / 2), (-w / 2, plinth + 0.005, -d / 2)], HEWN)
    kit.roof_frame(b, roof, w / 2, -d / 2, d / 2, rng, purlins=(0.0, 0.94), rafter=0.72)
    if snow:
        for side in (-1, 1):
            edge = [roof.at(side, roof.length + 0.04, roof.z0, 0.035), roof.at(side, roof.length + 0.04, roof.z1, 0.035), roof.at(side, 0.0, roof.z1, 0.035), roof.at(side, 0.0, roof.z0, 0.035)]
            b.roof_plane(*(edge if side > 0 else [edge[1], edge[0], edge[3], edge[2]]), 0.034, "ShingleRoof")
        st.snow_blanket(b, roof, snow, 17.0, holes=((-0.45, -0.35, 0.16),))
        kit.icicles(b, roof, rng, longest=0.20)
    else:
        st.sheathing(b, roof)
        kit.shingles(b, roof, rng)
    # Two ledged leaves folded back against the front, on strap hinges.
    with walls["front"]:
        for hinge, side, yaw in ((x0 - 0.02, -1, 9.0), (x1 + 0.02, 1, -14.0)):
            leaf = (x1 - x0) / 2
            with b.push((hinge, 0, 0.055), yaw=yaw):
                for k in range(3):
                    b.box((side * leaf * (k + 0.5) / 3, (plinth + head) / 2 - 0.01, 0.0), (leaf / 3 - 0.004, head - plinth - 0.04, 0.026), tones[k], bevel=0.004)
                for y in (plinth + 0.25, head - 0.25):
                    b.box((side * leaf / 2, y, 0.025), (leaf - 0.05, 0.095, 0.024), tones[1], bevel=0.005)
                    b.plate([(0, y - 0.018, 0.038), (side * leaf * 0.80, y - 0.008, 0.038), (side * leaf * 0.86, y, 0.038), (side * leaf * 0.80, y + 0.008, 0.038), (0, y + 0.018, 0.038)][:: side], (0, 0, 1), 0.006, "TrimJoinery:iron")
                b.beam((side * 0.05, plinth + 0.32, 0.026), (side * (leaf - 0.05), head - 0.32, 0.026), 0.085, 0.022, tones[0], up=(0, 0, 1), bevel=0.004)
        b.picture(w / 2 - 0.42, 2.06, 0.75, 0.25, 0.066, 0.024, "TrimSigns:seillift", "TrimJoinery:stain", margin=0.02)
    return walls, roof


def drive(snow: float = 0.0) -> art.Builder:
    """The drive: the tilted wheel on its pier, a cardan shaft, and the shed with the engine that turns it."""
    b = art.Builder(finish=True)
    rng = random.Random(1949)
    base_x, pier = -0.58, 0.42
    b.box((base_x, (pier - st.DEEP) / 2, 0), (1.18, pier + st.DEEP, 1.16), lift.CONCRETE, bevel=0.045)
    low = wheel_stand(b, pier, base_x, gear=True)
    with b.push((-0.42, 0, -2.52)):
        shed(b, rng, snow)
    ex, ey, ez = low[0], low[1] + 0.02, -2.75
    engine(b, ex, ey - 0.34, ez)
    b.tube((ex, ey, ez + 0.77), (ex, ey, -0.17), 0.030, lift.STEEL, sides=10, caps=False)
    for z in (ez + 0.90, -0.34):
        st.coupling(b, (ex, ey, z), (0, 0, 1), 0.075)
    for z in (-1.28, -0.62):  # the trough of boards over the turning shaft
        b.box((ex, (ey - 0.13 - st.DEEP) / 2, z), (0.30, ey - 0.13 + st.DEEP, 0.07), HEWN)
    for sx in (-1, 1):
        b.box((ex + sx * 0.135, ey + 0.02, -0.86), (0.024, 0.24, 0.96), WOOD if sx > 0 else OLD, bevel=0.004)
    # Petrol, a filling can and a funnel by the door; a stop cord on a post at the skiers' side.
    with b.push((-1.95, 0, -1.20)):
        st.block(b, 0, 0, 0.05, 0.72, 0.72, 0.02)
        for y0, y1 in ((0.05, 0.93),):
            b.lathe((0, y0, 0), (0, 1, 0), [(0.0, 0.012), (0.275, 0.012), (0.290, 0.0), (0.292, 0.02), (0.285, 0.04), (0.285, 0.28), (0.297, 0.295), (0.285, 0.31), (0.285, 0.57), (0.297, 0.585), (0.285, 0.60), (0.285, 0.84), (0.292, 0.86), (0.290, y1 - y0), (0.275, y1 - y0 - 0.012), (0.0, y1 - y0 - 0.012)], "TrimLift:greenWorn", segments=20)
        b.lathe((0.13, 0.92, 0.10), (0, 1, 0), [(0.032, 0.0), (0.032, 0.022), (0.0, 0.026)], "TrimLift:brass", segments=8)
        b.pipe([(-0.10, 0.92, -0.08), (-0.10, 1.10, -0.08), (-0.10, 1.16, 0.02), (-0.10, 1.12, 0.30), (-0.10, 0.92, 0.38)], 0.016, lift.ZINC, sides=7, bend=0.05, steps=2)
        b.box((0.52, 0.17, 0.20), (0.17, 0.34, 0.30), "TrimLift:red", bevel=0.018)
        b.box((0.52, -0.03, 0.20), (0.24, 0.10, 0.38), WOOD, bevel=0.006)
        for z in (0.12, 0.28):
            b.tube((0.52, 0.335, z), (0.52, 0.365, z), 0.012, lift.STEEL, sides=6)
        b.tube((0.52, 0.365, 0.10), (0.52, 0.365, 0.30), 0.010, lift.STEEL, sides=6)
    slope.plank_fence(b, [(1.72, -1.10), (1.76, 0.30), (1.74, 1.60)], rng, below=st.DEEP, side=-1, snow=snow * 0.35, planks=st.PLANKS, post=kit.GREY[0], iron="TrimJoinery:iron")
    if snow:
        slope.snow_mound(b, base_x, 0, 1.05, 1.05, 0.40, 3.0, below=st.DEEP * 0.4)
        b.lathe((-1.95, 0.925, -1.20), (0, 1, 0), [(0.288, 0.0), (0.300, snow * 0.25), (0.22, snow * 0.50), (0.0, snow * 0.58)], kit.SNOW, segments=16)
        slope.snow_mound(b, -1.90, -1.30, 0.75, 0.62, 0.24, 5.0, below=st.DEEP * 0.3)
        for k, (x, z) in enumerate(((1.72, -1.10), (1.76, 0.30), (1.74, 1.60))):
            slope.snow_mound(b, x, z, 0.36, 0.40, 0.16, 12.0 + k, below=0.8, sides=12, rings=6)
        with b.push((-0.42, 0, -2.52)):
            slope.snow_bank(b, (-1.20, -1.125, 1.20, 1.125), (-1.95, -1.75, 2.0, 1.60), lambda side, x: 0.02 if side == "front" else 0.40, 6.0, step=0.36, rows=9)
    return b


def ret(snow: float = 0.0) -> art.Builder:
    """The return: the same wheel on a skid between logs, hauled uphill by a crate of stones on a gallows."""
    b = art.Builder(finish=True)
    rng = random.Random(1948)
    base_x = -0.58
    # The skid's bed: two logs along the line on cross sleepers that are let into the ground.
    for sx in (-1, 1):
        pole(b, (base_x + sx * 0.46, 0.20, -1.35), (base_x + sx * 0.46, 0.20, 1.55), 0.115, 0.92)
        for z in (-1.05, 1.25):  # stakes hold the logs
            for side in (-1, 1):
                pole(b, (base_x + sx * 0.46 + side * 0.165, -st.DEEP, z), (base_x + sx * 0.46 + side * 0.155, 0.40 + 0.04 * side, z), 0.045, 0.9, OLD, 8)
    for z in (-1.05, 0.10, 1.25):
        b.box((base_x, 0.03 - st.DEEP / 2 + 0.03, z), (1.55, st.DEEP + 0.06, 0.20), HEWN, bevel=0.012)
    skid = 0.42
    for sx in (-1, 1):
        b.box((base_x + sx * 0.46, 0.365, 0), (0.17, 0.11, 1.42), HEWN, bevel=0.012)
    for z in (-0.52, 0.0, 0.52):
        b.box((base_x, skid - 0.03, z), (1.16, 0.09, 0.20), WOOD, bevel=0.008)
    wheel_stand(b, skid + 0.015, base_x, gear=False)
    # The gallows and its box of stones.
    z = 2.62
    for sx in (-1, 1):
        pole(b, (base_x + sx * 0.66, -st.DEEP, z), (base_x + sx * 0.58, 2.92, z), 0.095, 0.82)
        pole(b, (base_x + sx * 0.62, -st.DEEP * 0.75, z + 1.32), (base_x + sx * 0.58, 2.35, z + 0.10), 0.070, 0.85, OLD, 9)
        pegged(b, (base_x + sx * 0.58, 2.38, z + 0.08), (1, 0, 0), 0.26)
    b.box((base_x, 2.80, z), (1.72, 0.17, 0.15), HEWN, bevel=0.010)
    for sx in (-1, 1):
        pegged(b, (base_x + sx * 0.585, 2.80, z), (0, 0, 1), 0.32)
        b.beam((base_x + sx * 0.60, 2.28, z), (base_x + sx * 0.18, 2.72, z), 0.075, 0.060, HEWN, up=(0, 0, 1), bevel=0.006)
    r = 0.13
    for dy, dz in ((2.80 - 0.085 - 0.20, 0.0),):
        lift.sheave(b, (base_x, dy, z + dz), r, spokes=4, segments=18)
        for sx in (-1, 1):
            b.box((base_x + sx * 0.068, dy + 0.075, z + dz), (0.010, 0.25, 0.055), lift.GREEN)
    top_y = 2.80 - 0.085 - 0.20
    low = (base_x, 0.60, z - 0.36)
    b.box((base_x, 0.24 - st.DEEP / 2, z - 0.36), (0.30, st.DEEP + 0.48, 0.26), HEWN, bevel=0.012)
    lift.sheave(b, low, r, spokes=4, segments=18)
    for sx in (-1, 1):
        b.box((base_x + sx * 0.068, 0.55, z - 0.36), (0.010, 0.24, 0.055), lift.GREEN)
    st.rope_run(b, [(base_x, 0.60 - r, 0.66), (base_x, 0.60 - r, z - 0.36)], 0.009)
    st.rope_run(b, [(base_x, 0.60, z - 0.36 + r), (base_x, top_y, z - r)], 0.009)
    b.pipe([(base_x - 0.05, skid, 0.60), (base_x - 0.05, 0.60 - r, 0.72), (base_x + 0.05, 0.60 - r, 0.72), (base_x + 0.05, skid, 0.60)], 0.013, lift.ZINC, sides=6, bend=0.03, steps=2)
    # The crate: slatted, strapped, full of stones from the slope.
    cx, cy, cz, w, h, d = base_x, 0.92, z + r, 0.74, 0.52, 0.56
    for sx in (-1, 1):
        for k in range(3):
            b.box((cx + sx * w / 2, cy + 0.09 + 0.165 * k, cz), (0.026, 0.135, d), rng.choice((WOOD, OLD, BARK)), bevel=0.004)
    for sz in (-1, 1):
        for k in range(3):
            b.box((cx, cy + 0.09 + 0.165 * k, cz + sz * d / 2), (w + 0.05, 0.135, 0.026), rng.choice((WOOD, OLD, BARK)), bevel=0.004)
        for sx in (-1, 1):
            b.box((cx + sx * (w / 2 - 0.055), cy + h / 2, cz + sz * (d / 2 + 0.022)), (0.075, h + 0.02, 0.022), OLD, bevel=0.004)
    b.box((cx, cy + 0.01, cz), (w, 0.03, d), OLD)
    b.box((cx, cy + 0.20, cz), (w - 0.04, 0.36, d - 0.04), "BlackRubber")
    for k in range(13):
        sx, sz = (k % 4 - 1.5) / 4 * (w - 0.10), (k // 4 - 1.1) / 3.2 * (d - 0.10)
        slope.stone(b, (cx + sx + rng.uniform(-0.03, 0.03), cy + h * 0.80 + rng.uniform(0, 0.07), cz + sz), rng.uniform(0.085, 0.135), 70 + k, squash=(1.0, 0.72, 0.9))
    for sx in (-1, 1):  # the iron strap that carries it
        b.box((cx + sx * (w / 2 + 0.017), cy + h / 2 + 0.03, cz), (0.008, h + 0.12, 0.055), "TrimJoinery:iron")
        b.beam((cx + sx * (w / 2 + 0.014), cy + h + 0.08, cz), (cx, cy + h + 0.44, cz), 0.050, 0.008, "TrimJoinery:iron", up=(0, 0, 1))
    b.box((cx, cy - 0.012, cz), (w + 0.04, 0.008, 0.055), "TrimJoinery:iron")
    b.lathe((cx, cy + h + 0.47, cz), (0, 0, 1), [(0.020, -0.010), (0.044, -0.010), (0.044, 0.010), (0.020, 0.010), (0.020, -0.010)], "TrimJoinery:iron", segments=12)
    st.rope_run(b, [(cx, cy + h + 0.50, cz), (cx, top_y, cz)], 0.009)
    # Where to let go: the notice, and a cord across the track that stops the engine.
    for x in (0.52, 1.72):
        slope.round_post(b, x, STOP, 1.16, 0.050, below=st.DEEP, material=WOOD)
    slope.hang(b, (0.54, 0.84, STOP), (1.70, 0.84, STOP), 0.09, 0.007, "TrimJoinery:red", n=8, sides=5)
    for k in range(3):
        u = (k + 1) / 4
        x, y = 0.54 + 1.16 * u, 0.84 - 4 * 0.09 * u * (1 - u)
        b.sheet(lambda s, t, x=x, y=y, k=k: (x - 0.05 + 0.10 * s, y - 0.16 * t, STOP + 0.018 * math.sin(3.0 * t + 5.0 * s + k) * t), 3, 3, "TrimJoinery:red", facing=(0, 0, -1))
        b.sheet(lambda s, t, x=x, y=y, k=k: (x - 0.05 + 0.10 * s, y - 0.16 * t, STOP + 0.001 + 0.018 * math.sin(3.0 * t + 5.0 * s + k) * t), 3, 3, "TrimJoinery:red", facing=(0, 0, 1))
    slope.round_post(b, 1.96, NOTICE, 1.86, 0.055, below=st.DEEP, material=WOOD)
    with b.push((1.96, 1.42, NOTICE - 0.055), 180):
        b.picture(-0.375, 0.0, 0.75, 0.25, 0.026, 0.026, "TrimSigns:loslassen", st.PLANKS[1], margin=0.018)
    if snow:
        slope.snow_pad(b, base_x - 0.86, base_x + 0.86, z - 0.075, z + 0.075, 2.885, snow * 0.45, 3.0, nx=14, nz=5)
        slope.snow_pad(b, cx - w / 2, cx + w / 2, cz - d / 2, cz + d / 2, cy + h + 0.02, snow * 0.6, 4.0)
        slope.snow_mound(b, base_x, 0.1, 1.15, 1.75, 0.34, 5.0, below=st.DEEP * 0.35)
        slope.snow_mound(b, base_x, z, 1.05, 0.70, 0.30, 7.0, below=st.DEEP * 0.4)
        for k, (x, zz) in enumerate(((0.52, STOP), (1.72, STOP), (1.96, NOTICE))):
            slope.snow_mound(b, x, zz, 0.34, 0.34, 0.15, 9.0 + k, below=0.8, sides=12, rings=6)
            slope.snow_ball(b, x, (1.16, 1.16, 1.86)[k], zz, 0.055, snow * 0.28, k)
        slope.snow_line(b, (1.585, 1.69, NOTICE - 0.068), (2.335, 1.69, NOTICE - 0.068), 0.040, snow * 0.22, 2.0)
    return b


def handle() -> art.Builder:
    """What a skier holds: a clamp on the rope, a leather strap and a turned crossbar to sit against."""
    b = art.Builder(finish=True)
    # The clamp: two hinged jaws on the rope with a wing nut; the pivot is the rope's own middle.
    b.box((0, 0.004, 0), (0.062, 0.066, 0.16), lift.GREY, bevel=0.013)
    b.box((0, -0.045, 0), (0.044, 0.045, 0.105), lift.GREY, bevel=0.009)
    for sz in (-1, 1):
        b.lathe((0, 0.0, sz * 0.078), (0, 0, sz), [(0.0, -0.004), (0.036, -0.004), (0.030, 0.026), (0.018, 0.040), (0.0, 0.040)], lift.GREY, segments=12)
    b.tube((-0.052, 0.008, 0), (0.060, 0.008, 0), 0.0085, lift.ZINC, sides=7)
    b.beam((0.054, -0.016, -0.022), (0.054, 0.034, 0.022), 0.016, 0.007, lift.ZINC, up=(1, 0, 0), bevel=0.002)
    b.lathe((0, -0.082, 0), (1, 0, 0), [(0.012, -0.0065), (0.026, -0.0065), (0.026, 0.0065), (0.012, 0.0065), (0.012, -0.0065)], lift.ZINC, segments=14)
    # The strap: a doubled belt that hangs from the ring and turns round the bar.
    wide = 0.019
    strap = [(0.0, -0.100), (0.006, -0.16), (0.010, -0.24), (0.008, -0.33), (0.0, -0.405)]
    for side in (-1, 1):
        pts = [(side * (0.0045 + 0.0035 * math.sin(math.pi * k / 4)) + x, y) for k, (x, y) in enumerate(strap)]
        for (xa, ya), (xb, yb) in zip(pts, pts[1:]):
            b.beam((xa, ya, 0), (xb, yb, 0), 2 * wide, 0.004, "TrimLift:rubber", up=(0, 0, 1))
    b.box((0.012, -0.155, 0), (0.012, 0.022, 0.046), lift.ZINC, bevel=0.003)
    for y in (-0.135, -0.335, -0.375):
        for sz in (-0.009, 0.009):
            b.lathe((0.019, y, sz), (1, 0, 0), [(0.0045, -0.008), (0.0045, 0.0), (0.0, 0.002)], "TrimLift:brass", segments=6)
    # The bar: turned beech, thicker where the thighs rest, shod with steel rings.
    y = -0.425
    b.lathe((0, y, 0), (1, 0, 0), [(0.0, -0.235), (0.017, -0.233), (0.0205, -0.222), (0.0185, -0.19), (0.0165, -0.12), (0.019, -0.045), (0.0165, -0.030), (0.0165, 0.030), (0.019, 0.045), (0.0165, 0.12), (0.0185, 0.19), (0.0205, 0.222), (0.017, 0.233), (0.0, 0.235)], lift.SLATS[0], segments=12)
    for sx in (-1, 1):
        b.lathe((sx * 0.207, y, 0), (1, 0, 0), [(0.0195, -0.009), (0.0225, -0.009), (0.0225, 0.009), (0.0195, 0.009)], lift.ZINC, segments=12)
    b.lathe((0, y, 0), (1, 0, 0), [(0.0150, -wide - 0.002), (0.0225, -wide - 0.002), (0.0225, wide + 0.002), (0.0150, wide + 0.002)], "TrimLift:rubber", segments=12)
    return b


if __name__ == "__main__":
    art.run(
        __file__,
        {"RopeTowPost": post(), "RopeTowPostSnow": post(0.34), "RopeTowDrive": drive(), "RopeTowDriveSnow": drive(0.34), "RopeTowReturn": ret(), "RopeTowReturnSnow": ret(0.34), "RopeTowHandle": handle()},
    )
