"""KESTREL farm tractor of about 1952: 16 horse-powers for hay in summer and for whatever has to go up through the snow in winter.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_farm_tractor.py

An invented machine in the period's proportions; README.md beside this file says what makes it its own shape. It drives to +Z.
"""

import math
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_vehicle_kit as kit  # noqa: E402
from kestrel_load_kit import bar, chain  # noqa: E402
from kestrel_shell import Faces, Field, Leg, Solid, Spline, flat, rounded, unit  # noqa: E402

FRONT, REAR = 1.030, -0.690  # the axles
SMALL, LARGE = (0.330, 0.130, 0.215), (0.585, 0.260, 0.355)  # radius without lugs, width, rim
LUG = 0.030
TRACK_FRONT, TRACK_REAR = 0.610, 0.665
AXLE_FRONT, AXLE_REAR = SMALL[0] - kit.SUNK, LARGE[0] + LUG - kit.SUNK
MOUTH = (0.962, 0.140)  # height and radius of the round sieve in the nose
BULKHEAD = 0.010
NOSE = dict(axis=(0.10, 0.92), height=0.62, radius=0.42, far=2.2)
GUARD = (0.700, 0.470, 0.850)  # the guards over the large wheels: radius, inner and outer x


def nose() -> Field:
    return Field(Solid(  # a loaf: high and narrow, its end nearly flat
        top=Spline((-0.20, 1.246), (0.30, 1.240), (0.80, 1.214), (1.15, 1.176), (1.45, 1.120)), waist=flat(0.94), base=flat(0.28), half=Spline((-0.20, 0.252), (0.35, 0.250), (0.90, 0.238), (1.45, 0.216)),
        front=Spline((0.55, 1.322), (0.75, 1.356), (0.95, 1.364), (1.10, 1.338), (1.20, 1.285), (1.30, 1.200)), back=flat(-0.60), middle=0.45, side=4.0, up=3.3, down=6.0, nose=5.5))


def skin() -> tuple[kit.BodyShell, Faces, np.ndarray]:
    """The bonnet with its mouth: (shell, faces, the line of its rear edge from the foot up to the middle)."""
    s = kit.BodyShell(nose(), chord=0.0011, sizes=(0.014, 0.150), turn=0.240, **NOSE)
    s.wheels, s.splash = (FRONT, REAR), 0.10
    low = s.side([(1.120, 0.735), (0.960, 0.770, 0.080), (0.300, 0.800, 0.200), (BULKHEAD + 0.040, 0.800)], closed=False)
    front = s.ends[1]
    ahead = s.lift("around", [(x, 0.735) for x in np.linspace(front, s.around(low[0]), 160)[:-1]])
    foot, top = s.chart(low[-1:])[0], s.chart(s.lift("top", [(0.0, BULKHEAD)]))[0]
    up = s.from_chart(rounded([(foot[0], foot[1]), (top[0], foot[1], 0.020), (top[0], top[1])], closed=False)[1:])
    s.curve("lower edge", np.concatenate([ahead, low, up]), kit.EDGE, kit.EDGE_AT, closed=False, inside=(0.3, 0.1, 0.5), chord=0.0011)
    a = np.linspace(0, math.pi, 120)
    ring = s.lift("front", np.stack([MOUTH[1] * np.sin(a), MOUTH[0] - MOUTH[1] * np.cos(a)], -1))
    ring[[0, -1], 0] = 0.0
    frame = [Leg((-0.0260, 0), (-0.0235, 0.0080), "second", (-1, 0.2), (-0.85, 0.5)), Leg((-0.0235, 0.0080), (-0.0150, 0.0140), "second", (-0.85, 0.5), (-0.1, 1)), Leg((-0.0150, 0.0140), (-0.0060, 0.0100), "second", (-0.1, 1), (0.6, 0.8)), Leg((-0.0060, 0.0100), (0, -0.0060), "second", (0.6, 0.8), (1, 0.15)), Leg((0, -0.0060), (0.002, -0.050), "black", (1, 0), (1, 0))]
    s.curve("mouth", ring, frame, -0.0260, closed=False, inside=(0, MOUTH[0], 1.36), chord=0.0005)
    s.seed("side", (0.5, 1.0), "paint")
    return s, s.build(), up


def tractor_wheel(size, lugs: int = 0, chained: bool = False) -> Faces:
    """A wheel round the origin, its outer side to +X. `lugs`: the bars of a field tyre, this many on each side; `chained`: with a snow chain."""
    radius, width, rim = size
    out = kit.heavy_wheel(radius, width, rim, disc="second", segments=40 if lugs else 32, nuts=8 if lugs else 5, tread="rubber" if lugs else "tread", drum=True)
    w = width / 2
    for way in (-1, 1):
        for k in range(lugs):
            a = math.tau * (k + (0.25 if way > 0 else -0.25)) / lugs
            path, up = [], []
            for x, r, lag in ((0.004, radius - 0.002, 0.0), (w * 0.52, radius - 0.003, 0.105), (w * 0.90, radius - 0.012, 0.185), (w * 1.02, radius - 0.075, 0.205)):
                d = np.array([0.0, math.cos(a - lag), math.sin(a - lag)])  # the points of the V touch the ground first
                path.append(d * r + (x * way, 0, 0))
                up.append(unit(d + (0.0, 0, 0)) if x < w * 0.8 else unit(d + np.array([way * (0.7 if x < w else 2.6), 0, 0])))
            path, up = np.array(path), np.array(up)
            along = unit(np.gradient(path, axis=0))
            side = unit(np.cross(up, along))
            size_ = np.array([1.0, 1.0, 0.95, 0.55])[:, None]
            out.extend(kit.swept(path, side, up * size_, [(0.0190, -0.006), (0.0130, LUG), (-0.0130, LUG), (-0.0190, -0.006)], "rubber", smooth=False))
    if chained:
        top, side = radius + LUG + 0.006, w + 0.020
        for way in (-1, 1):
            a = np.linspace(0, math.tau, 61)
            out.extend(chain(np.stack([np.full(61, way * side), np.cos(a) * (radius - 0.085), np.sin(a) * (radius - 0.085)], -1), (way, 0, 0), 0.046, 0.0185, 0.0062))
        for k in range(14):
            a = math.tau * (k + 0.5) / 14
            d, t = np.array([0, math.cos(a), math.sin(a)]), np.array([0, -math.sin(a), math.cos(a)])
            lean = 0.05 * (-1) ** k
            line = np.array([d * (radius - 0.085) + (-side, 0, 0) - t * lean, d * (radius - 0.010) + (-side + 0.004, 0, 0) - t * lean * 0.9, d * top + (-w * 0.80, 0, 0) - t * lean * 0.6, d * top + (w * 0.80, 0, 0) + t * lean * 0.6, d * (radius - 0.010) + (side - 0.004, 0, 0) + t * lean * 0.9, d * (radius - 0.085) + (side, 0, 0) + t * lean])
            n = np.array([(-1.0, 0, 0), (-1.0, 0, 0) + d * 0.6, d, d, (1.0, 0, 0) + d * 0.6, (1.0, 0, 0)])
            out.extend(chain(line, n, 0.038, 0.0195, 0.0068))
    return out


def two_faced(points: np.ndarray, normal, token: str, thick: float = 0.004) -> Faces:
    """Sheet metal over a grid of points (rows, columns, 3), seen from both sides."""
    points = np.asarray(points, float)
    n = np.broadcast_to(np.asarray(normal, float), points.shape)
    out = Faces()
    rows, columns = points.shape[:2]
    for way in (1, -1):
        p = points + n * way * thick / 2
        flat_ = p.reshape(-1, 3)
        across = np.linalg.norm(p - p[:1], axis=-1).ravel()
        along = np.linalg.norm(p - p[:, :1], axis=-1).ravel()
        if token in ("paint", "second", "night"):
            uv = kit.strip_uv(token, flat_, (n * way).reshape(-1, 3), along, across)
        else:
            u0, v0, u1, v1 = kit.rect(token)
            uv = np.stack([along / 2, v0 + (v1 - v0) * (0.02 + 0.96 * across / max(across.max(), 1e-6))], -1)
        q, m, t = p, n * way, uv.reshape(rows, columns, 2)
        out.grid(q if way > 0 else q[:, ::-1], m if way > 0 else m[:, ::-1], t if way > 0 else t[:, ::-1], token)
    return out


def guards() -> Faces:
    """The left guard: a shell over the large wheel with a rolled outer edge, its wall towards the driver, and the bench on it."""
    r, inner, outer = GUARD
    left = Faces()
    a = np.radians(np.linspace(16, 158, 19))
    radial = np.stack([np.zeros(19), np.sin(a), np.cos(a)], -1)
    at = np.array([0, AXLE_REAR, REAR])
    path = at + radial * r + ((inner + outer) / 2, 0, 0)
    h = (outer - inner) / 2
    left.extend(kit.swept(path, (-1, 0, 0), radial, [(h, -0.005), (h, 0.0), (h - 0.004, 0.0), (-h + 0.030, 0.0), (-h + 0.022, -0.0004), (-h + 0.006, -0.005), (-h, -0.020), (-h + 0.002, -0.036), (-h + 0.006, -0.036), (-h + 0.005, -0.020), (-h + 0.012, -0.009), (-h + 0.024, -0.005), (-h + 0.030, -0.005), (h - 0.004, -0.005), (h, -0.005)], "paint"))
    low = AXLE_REAR + 0.045  # the wall ends level, above the axle
    inside = np.clip((low - AXLE_REAR) / np.maximum(np.sin(a), 0.05), 0.0, r * 0.985)
    f = np.linspace(0, 1, 4)[:, None]
    reach = inside[None] + (r - 0.002 - inside[None]) * f
    wall = at + radial[None] * reach[..., None] + (inner, 0, 0)
    left.extend(two_faced(wall, (-1, 0, 0), "paint"))
    left.extend(kit.rod(wall[0] + (0, 0, 0), 0.0070, "paint", 6))
    for deg in (38, 128):  # the irons that carry it
        d = np.array([0, math.sin(math.radians(deg)), math.cos(math.radians(deg))])
        left.extend(bar((0.300, AXLE_REAR + 0.06, REAR + d[2] * 0.16), at + d * 0.330 + (inner - 0.012, 0, 0), (0, 0, 1), 0.050, 0.012, "black", 0.003))
    return left


def bonnet_parts(s: kit.BodyShell, edge: np.ndarray) -> tuple[Faces, Faces]:
    """What sits on and in the bonnet: (the left half, what stands once)."""
    left, once = Faces(), Faces()
    once.extend(kit.turned((0, MOUTH[0], 1.312), (0, 0, 1), [("mesh", [(MOUTH[1] + 0.012, 0.0), (0.0, 0.0)])], 32))
    for x in (0.047,):  # two bars before the sieve
        tall = math.sqrt(MOUTH[1] ** 2 - x * x) + 0.004
        left.extend(kit.rod([(x, MOUTH[0] + tall * t, 1.337 - 0.013 * t * t - 0.002 * t) for t in np.linspace(-1, 1, 7)], 0.0060, "second", 8, caps=False))
    p, m = s.place("front", 0.0, 1.160)
    once.extend(kit.badge(p, m, 0.023))
    z = np.linspace(1.215, BULKHEAD + 0.03, 18)
    crown = s.lift("top", np.stack([np.zeros_like(z), z], -1))
    once.extend(kit.swept(crown, (1, 0, 0), s.field.normal(crown), [(0.0100, -0.003), (0.0078, 0.0050), (0.0, 0.0072), (-0.0078, 0.0050), (-0.0100, -0.003)], "steel"))
    for y in (0.880, 0.925, 0.970, 1.015):  # long slits along the flank, each under its pressed hood
        q = s.lift("side", [(v, y) for v in np.linspace(0.93, 0.34, 7)])
        m = s.field.normal(q)
        size = np.array([0.25, 0.9, 1, 1, 1, 0.9, 0.25])[:, None]
        side = unit(np.cross(unit(np.gradient(q, axis=0)), m))
        side = side * np.sign(-side[:, 1:2])  # the hood opens downwards
        left.extend(kit.swept(q, side * size, m * size, [(0.0150, -0.002), (0.0125, 0.0100), (0.0040, 0.0125), (-0.0100, 0.0035), (-0.0150, -0.002)][:: 1 if np.cross(side[3], m[3]) @ (q[4] - q[3]) < 0 else -1], "paint"))
    left.extend(kit.lettering(s, "plate2", 0.170, 0.985, 0.088, 0.020))
    p, m = s.place("side", 0.640, 0.830)
    left.extend(kit.door_handle(p, m, (0, 0, 1), "steel", 0.070))
    lamp = np.array([0.352, 0.985, 1.170])
    left.extend(kit.free_lamp(lamp, (0, 0, 1.0), 0.080))
    p, m = s.place("side", 1.060, 0.905)
    left.extend(kit.rod([p - m * 0.004, p + m * 0.050, (lamp[0], lamp[1] - 0.120, lamp[2] - 0.040), (lamp[0], lamp[1] - 0.078, lamp[2] - 0.040)], 0.0110, "black", 8, caps=False))
    left.extend(kit.turned(p, m, [("black", [(0.026, -0.003), (0.024, 0.006), (0.012, 0.010)])], 12))
    # The exhaust, right of the middle, with its rain flap; the air filter's pot on the left; the fuel cap.
    p, m = s.place("top", -0.105, 0.900)
    once.extend(kit.turned(p, (0, 1, 0), [("steel", [(0.044, -0.006), (0.042, 0.008), (0.026, 0.012)]), ("black", [(0.025, 0.010), (0.025, 0.080), (0.046, 0.100), (0.050, 0.120), (0.050, 0.330), (0.046, 0.350), (0.023, 0.370), (0.023, 0.560)]), ("black", [(0.023, 0.560), (0.019, 0.560)]), ("black", [(0.019, 0.560), (0.019, 0.520), (0.0, 0.520)])], 18))
    once.extend(kit.turned(p + (0, 0.574, 0.004), unit((0, 1, -0.55)), [("steel", [(0.0, -0.003), (0.027, -0.003)]), ("steel", [(0.027, -0.003), (0.027, 0.002)]), ("steel", [(0.027, 0.002), (0.0, 0.004)])], 14))
    p, m = s.place("top", 0.110, 0.560)
    once.extend(kit.turned(p, (0, 1, 0), [("black", [(0.024, -0.004), (0.022, 0.060), (0.050, 0.070), (0.054, 0.082), (0.054, 0.150)]), ("steel", [(0.056, 0.150), (0.056, 0.160), (0.040, 0.176), (0.0, 0.180)])], 16))
    p, m = s.place("top", 0.0, 0.130)
    once.extend(kit.filler_cap(p, m))
    # The dashboard closes the rear end.
    ring = [(q[0], q[1]) for q in edge[:: max(1, len(edge) // 26)]] + [(0.0, float(edge[-1][1]))]
    ring = [(x * 0.985, y - 0.004) for x, y in ring]
    whole = [*ring, *[(-x, y) for x, y in ring[-2::-1]]]
    z = BULKHEAD + 0.018
    once.extend(kit.sheet([(x, y, z) for x, y in whole], "black", (0, 0, -1)))
    once.extend(kit.plate([(0.115, 1.050, z - 0.004), (-0.115, 1.050, z - 0.004), (-0.115, 1.165, z - 0.004), (0.115, 1.165, z - 0.004)], "instruments", (0, 0, -1)))
    return left, once


def machine() -> tuple[Faces, Faces]:
    """Engine, gearbox, axles, steering, seat, drawbar: (the left half, what stands once)."""
    left, once = Faces(), Faces()
    # Engine: crankcase, two cylinders with cooling fins, the head's cover above them, flywheel housing.
    once.extend(bar((0, 0.520, 0.120), (0, 0.520, 1.080), (0, 1, 0), 0.250, 0.300, "black", 0.022))
    once.extend(bar((0, 0.400, 0.200), (0, 0.400, 0.940), (1, 0, 0), 0.250, 0.060, "steel", 0.012))
    for z in (0.360, 0.690):
        fins = [("black", [(0.095, 0.640), (0.095, 0.652)])]
        for k in range(7):
            y = 0.652 + 0.030 * k
            fins += [("steel", [(0.095, y), (0.132, y)][:: 1]), ("steel", [(0.132, y), (0.132, y + 0.007)]), ("steel", [(0.132, y + 0.007), (0.095, y + 0.007)]), ("black", [(0.095, y + 0.007), (0.095, y + 0.030)])]
        once.extend(kit.turned((0, 0, z), (0, 1, 0), fins, 18))
    once.extend(bar((0, 0.880, 0.200), (0, 0.880, 0.860), (0, 1, 0), 0.090, 0.240, "black", 0.012))
    once.extend(kit.turned((0, 0.590, 0.0), (0, 0, 1), [("black", [(0.0, -0.030), (0.170, -0.030), (0.212, -0.010), (0.222, 0.030), (0.222, 0.110), (0.205, 0.135), (0.150, 0.140)])], 24))
    once.extend(bar((0, 0.665, 1.150), (0, 0.860, 1.150), (1, 0, 0), 0.300, 0.070, "black", 0.010))  # the cooler's foot
    once.extend(kit.turned((0, 0.560, 1.078), (0, 0, 1), [("black", [(0.070, 0.0), (0.066, 0.030), (0.034, 0.040), (0.032, 0.075)]), ("steel", [(0.032, 0.075), (0.017, 0.078)]), ("gap", [(0.017, 0.078), (0.0, 0.070)])], 16))  # where the starting handle goes in
    once.extend(kit.turned((0.205, 0.640, 0.830), (0, 0, 1), [("black", [(0.0, -0.110), (0.055, -0.105), (0.058, 0.080), (0.045, 0.095), (0.0, 0.097)])], 14))  # the dynamo
    once.extend(kit.rod([(-0.150, 0.800, 0.880), (-0.210, 0.830, 0.760), (-0.210, 0.830, 0.360), (-0.150, 0.800, 0.260)], 0.0260, "steel", 8))
    for k in range(3):  # injection pipes and a filter on the right
        once.extend(kit.rod([(-0.158, 0.560, 0.50 + 0.03 * k), (-0.185, 0.660, 0.49 + 0.02 * k), (-0.150, 0.790, 0.36 + 0.16 * k)], 0.0042, "steel", 5, caps=False))
    once.extend(kit.turned((-0.200, 0.560, 0.330), (0, 1, 0), [("black", [(0.0, -0.090), (0.040, -0.085), (0.043, 0.050)]), ("steel", [(0.046, 0.050), (0.046, 0.075), (0.0, 0.082)])], 14))
    # On the left the injection pump, driven from the front, with a pipe to each cylinder; ribs and bolts on the crankcase.
    once.extend(bar((0.185, 0.660, 0.470), (0.185, 0.660, 0.650), (0, 1, 0), 0.110, 0.070, "steel", 0.010))
    once.extend(kit.turned((0.185, 0.650, 0.650), (0, 0, 1), [("black", [(0.042, 0.0), (0.042, 0.030), (0.020, 0.036), (0.018, 0.090)])], 14))
    for z, head in ((0.515, 0.400), (0.600, 0.730)):
        once.extend(kit.turned((0.185, 0.715, z), (0, 1, 0), [("steel", [(0.014, 0.0), (0.014, 0.018), (0.009, 0.022), (0.0, 0.024)])], 8))
        once.extend(kit.rod([(0.185, 0.735, z), (0.192, 0.785, z + (head - z) * 0.25), (0.178, 0.835, z + (head - z) * 0.75), (0.118, 0.862, head)], 0.0042, "steel", 5, caps=False))
    for z in (0.200, 0.330, 0.900, 1.020):
        left.extend(bar((0.128, 0.420, z), (0.128, 0.630, z), (0, 0, 1), 0.014, 0.016, "black", 0.003))
    left.extend(bar((0.128, 0.418, 0.130), (0.128, 0.418, 1.070), (0, 1, 0), 0.026, 0.034, "black", 0.004))
    for z in np.linspace(0.17, 1.03, 8):
        left.extend(kit.dome((0.133, 0.432, z), (0, 1, 0), 0.0085, "steel", 6))
    for x, z in ((0.075, 0.085), (0.150, 0.085), (0.190, 0.085)):  # bolts round the flywheel housing
        left.extend(kit.dome((x, 0.590 + math.sqrt(0.196**2 - x * x), 0.112), (0, 0.4, 1), 0.0090, "steel", 6))
    # Gearbox and rear axle in one casting.
    once.extend(bar((0, 0.570, 0.020), (0, 0.570, -0.480), (0, 1, 0), 0.300, 0.260, "black", 0.035))
    once.extend(bar((0, 0.730, -0.240), (0, 0.730, -0.860), (1, 0, 0), 0.240, 0.060, "black", 0.012))
    once.extend(kit.turned((0, AXLE_REAR, REAR), (1, 0, 0), [("black", [(0.0, -0.215), (0.140, -0.210), (0.188, -0.150), (0.198, 0.0), (0.188, 0.150), (0.140, 0.210), (0.0, 0.215)])], 22))
    left.extend(kit.turned((0, AXLE_REAR, REAR), (1, 0, 0), [("black", [(0.110, 0.190), (0.082, 0.260), (0.078, 0.430), (0.120, 0.440), (0.120, 0.470), (0.0, 0.475)])], 18))
    # Front axle: a beam that swings on a pin, two king pins, the steering's rods.
    once.extend(bar((0, 0.450, 0.930), (0, 0.450, 1.150), (1, 0, 0), 0.160, 0.130, "black", 0.014))
    left.extend(bar((0.0, 0.372, FRONT), (0.500, 0.335, FRONT), (0, 1, 0), 0.085, 0.060, "black", 0.010))
    left.extend(kit.rod([(0.505, 0.245, FRONT), (0.505, 0.430, FRONT)], 0.0290, "black", 10))
    left.extend(kit.rod([(0.500, AXLE_FRONT, FRONT), (0.590, AXLE_FRONT, FRONT)], 0.0270, "black", 10, caps=False))
    left.extend(bar((0.505, 0.418, FRONT), (0.480, 0.418, FRONT - 0.170), (1, 0, 0), 0.045, 0.016, "black", 0.004))
    left.extend(kit.rod([(0.0, 0.430, FRONT - 0.165), (0.480, 0.430, FRONT - 0.165)], 0.0100, "steel", 8))
    once.extend(kit.rod([(0.455, 0.440, FRONT - 0.150), (0.300, 0.520, 0.150)], 0.0100, "steel", 8))
    once.extend(bar((0.300, 0.500, 0.150), (0.190, 0.780, 0.080), (0, 0, 1), 0.040, 0.018, "black", 0.004))
    # The driver's place: column and wheel, levers, foot plates, pedals, the seat on its spring.
    once.extend(kit.rod([(0, 1.020, 0.030), (0, 1.265, -0.300)], 0.0170, "black", 10, caps=False))
    once.extend(kit.steering_wheel((0, 1.290, -0.332), unit((0, 0.80, -0.60)), 0.200, segments=30))
    for x, z, lean, top in ((0.030, -0.300, 0.05, 1.000), (-0.075, -0.260, -0.03, 0.930)):
        once.extend(kit.rod([(x, 0.740, z), (x + lean * 0.4, 0.860, z + 0.01), (x + lean, top, z - 0.03)], 0.0080, "steel", 6))
        once.extend(kit.dome((x + lean, top + 0.004, z - 0.031), (0, 1, 0), 0.021, "bakelite", 10))
    left.extend(bar((0.330, 0.470, 0.120), (0.330, 0.470, -0.330), (1, 0, 0), 0.270, 0.012, "steel", 0.003))
    left.extend(bar((0.120, 0.448, -0.100), (0.450, 0.448, -0.100), (0, 1, 0), 0.035, 0.030, "black", 0.004))
    left.extend(kit.rod([(0.190, 0.500, -0.120), (0.215, 0.560, 0.000), (0.235, 0.640, 0.045)], 0.0085, "black", 6))
    left.extend(bar((0.200, 0.650, 0.045), (0.275, 0.650, 0.045), (0, 0.8, -0.6), 0.060, 0.010, "steel", 0.002))
    once.extend(kit.swept([(0, 0.768, -0.520), (0, 0.775, -0.660), (0, 0.800, -0.790), (0, 0.865, -0.860), (0, 0.930, -0.850), (0, 0.957, -0.790)], (1, 0, 0), unit(np.array([(0, 1.0, 0.0), (0, 1, 0.1), (0, 1, 0.4), (0, 0.2, 1.0), (0, -0.5, 1), (0, -1, 0.5)])), [(0.030, -0.005), (0.030, 0.005), (-0.030, 0.005), (-0.030, -0.005), (0.030, -0.005)], "steel", smooth=False))
    u, v = np.meshgrid(np.linspace(-1, 1, 11), np.linspace(-1, 1, 10))
    wide = 0.215 * np.sqrt(np.clip(1 - 0.42 * np.clip(-v, 0, 1) ** 3 - 0.30 * np.clip(v, 0, 1) ** 3, 0, 1))
    pan = np.stack([u * wide, 0.965 + 0.040 * np.abs(u) ** 2.6 + 0.135 * np.clip(-v - 0.35, 0, 1) ** 1.5 / 0.65**1.5 - 0.020 * np.clip(v - 0.4, 0, 1) - 0.012 * np.cos(u * 1.6) ** 2 * (v > -0.3), -0.755 + v * 0.185], -1)
    n = unit(np.cross(np.gradient(pan, axis=1), np.gradient(pan, axis=0)))
    once.extend(two_faced(pan, n * np.sign(n[5, 5, 1]), "second", 0.004))
    once.extend(kit.cushion((0, 0.984, -0.735), (0.300, 0.030, 0.250), "cloth", 0.010, corner=0.030))  # a folded blanket
    # The bench on the left guard, its rail, the tool box on the right one.
    r, inner, outer = GUARD
    top = AXLE_REAR + r
    once.extend(kit.cushion(((inner + outer) / 2 + 0.01, top + 0.036, REAR + 0.02), (0.290, 0.055, 0.360), "seat", 0.016))
    once.extend(kit.rod([(outer - 0.03, top - 0.03, REAR - 0.24), (outer - 0.03, top + 0.165, REAR - 0.20), (outer - 0.03, top + 0.165, REAR + 0.20), (outer - 0.03, top - 0.03, REAR + 0.24)], 0.0100, "black", 8))
    once.extend(kit.rod([(outer - 0.03, top + 0.165, REAR - 0.19), (inner + 0.03, top + 0.165, REAR - 0.205), (inner + 0.03, top - 0.02, REAR - 0.225)], 0.0100, "black", 8))
    once.extend(bar((-(inner + outer) / 2, top + 0.058, REAR + 0.19), (-(inner + outer) / 2, top + 0.058, REAR - 0.17), (0, 1, 0), 0.100, 0.200, "paint", 0.006))
    once.extend(bar((-(inner + outer) / 2, top + 0.112, REAR + 0.196), (-(inner + outer) / 2, top + 0.112, REAR - 0.176), (0, 1, 0), 0.010, 0.212, "paint", 0.003))
    once.extend(kit.door_handle(np.array([-inner - 0.077, top + 0.080, REAR + 0.01]), np.array([1.0, 0, 0]), (0, 0, 1), "steel", 0.060))
    # Behind: lamps and plate on the guards, two links, the drawbar with its holes and pin, a hook of chain.
    for deg, token, x, size in ((150, "tail", 0.700, 0.036), (150, "amber", 0.790, 0.024)):
        d = np.array([0, math.sin(math.radians(deg)), math.cos(math.radians(deg))])
        left.extend(kit.small_lamp(np.array([x, AXLE_REAR, REAR]) + d * r, unit(d + (0, -0.35, 0)), size, token, stand=0.030, segments=18))
    d = np.array([0, math.sin(math.radians(147)), math.cos(math.radians(147))])
    once.extend(kit.lens_plate(np.array([-0.590, AXLE_REAR, REAR]) + d * (r + 0.008), d, np.cross((1.0, 0, 0), d) * np.sign(np.cross((1.0, 0, 0), d)[1]), "plate0", (0.190, 0.0432)))
    left.extend(bar((0.200, 0.440, REAR + 0.02), (0.330, 0.400, REAR - 0.560), (0, 1, 0), 0.060, 0.018, "black", 0.004))
    left.extend(kit.rod([(0.300, 0.420, REAR - 0.36), (0.200, 0.740, REAR - 0.17)], 0.0110, "steel", 8))
    once.extend(bar((-0.370, 0.400, REAR - 0.565), (0.370, 0.400, REAR - 0.565), (0, 0, 1), 0.075, 0.018, "black", 0.004))
    for x in (0.10, 0.20):
        left.extend(kit.turned((x, 0.4095, REAR - 0.565), (0, 1, 0), [("gap", [(0.013, 0.0), (0.0, 0.0)])], 10))
    once.extend(kit.rod([(0, 0.350, REAR - 0.565), (0, 0.475, REAR - 0.565), (0.012, 0.500, REAR - 0.565), (0.030, 0.490, REAR - 0.565), (0.030, 0.460, REAR - 0.565)], 0.0095, "steel", 8))
    once.extend(kit.turned((0, 0.630, REAR - 0.170), (0, 0, -1), [("black", [(0.080, -0.02), (0.080, 0.030), (0.060, 0.045)]), ("steel", [(0.022, 0.030), (0.022, 0.120), (0.0, 0.122)])], 16))
    once.extend(kit.rod([(0, 0.430, 1.140), (0, 0.430, 1.215), (0, 0.395, 1.262), (0, 0.350, 1.250), (0, 0.342, 1.205)], 0.0120, "steel", 8))
    once.extend(kit.turned((0, 0.430, 1.148), (0, 0, 1), [("steel", [(0.030, 0.0), (0.028, 0.012), (0.013, 0.016)])], 12))
    return left, once


def heap(centre, half, height: float, seed: float) -> Faces:
    """A small cushion of snow: `half` (x, z), rounded at its rim, not quite even."""
    u, v = np.meshgrid(np.linspace(-1, 1, 11), np.linspace(-1, 1, 11))
    # From a square net to a rounded outline.
    x, z = u * np.sqrt(1 - 0.30 * v * v), v * np.sqrt(1 - 0.30 * u * u)
    rim = np.clip(1 - np.maximum(np.abs(u), np.abs(v)), 0, 1)
    y = height * np.sqrt(np.clip(1 - (1 - np.clip(rim / 0.45, 0, 1)) ** 2, 0, 1)) * (1 + 0.10 * np.sin(4 * u + seed) * np.cos(3 * v - seed))
    p = np.stack([centre[0] + x * half[0], centre[1] + y - 0.004, centre[2] + z * half[1]], -1)
    n = unit(np.cross(np.gradient(p, axis=1), np.gradient(p, axis=0)))
    out = Faces()
    out.grid(p, n * np.sign(n[5, 5, 1]), np.stack([p[..., 0] / 2, p[..., 2] / 2], -1), "snow")
    return out


def night(s: kit.BodyShell) -> kit.Snow:
    """What lies on it in the morning: on the bonnet, on both guards with bench and box, on the seat."""
    snow = kit.night_of_snow(nose(), NOSE, s, ((0.0, 0.590), (0.185, 0.480), 0.058, 3.2, ((3, 0.016, 1.2), (5, 0.014, 0.3), (8, 0.010, 2.2))))
    r, inner, outer = GUARD
    x, top = (inner + outer) / 2, AXLE_REAR + r
    snow.extend(heap((x + 0.01, top + 0.078, REAR + 0.02), (0.140, 0.178), 0.060, 0.4))
    snow.extend(heap((-x, top + 0.117, REAR + 0.01), (0.104, 0.182), 0.055, 1.9))
    snow.extend(heap((0, 1.000, -0.740), (0.165, 0.140), 0.050, 3.1))
    for start, stop in ((40, 71), (107, 134)):  # before and behind bench and box
        a = np.radians(np.linspace(start, stop, 9))
        path = np.stack([np.full(9, x), AXLE_REAR + r * np.sin(a), REAR + r * np.cos(a)], -1)
        for sign in (1, -1):
            up = np.stack([np.zeros(9), np.sin(a), np.cos(a)], -1)
            size = np.sqrt(np.clip(np.sin(np.linspace(0.06, math.pi - 0.06, 9)), 0, 1))[:, None]
            half = 0.165
            ring = [(half, -0.004), (half - 0.012, 0.022), (half - 0.050, 0.036), (0.0, 0.040), (-half + 0.050, 0.036), (-half + 0.012, 0.022), (-half, -0.004)]
            side = np.array([1.0, 0, 0]) if np.cross((1.0, 0, 0), up[4]) @ (path[5] - path[4]) < 0 else np.array([-1.0, 0, 0])
            snow.extend(kit.swept(path * (sign, 1, 1), side * (0.75 + 0.25 * size), up * size, ring, "snow", caps=False))
    return snow


def build() -> None:
    shell, half, edge = skin()
    left, once = bonnet_parts(shell, edge)
    iron, across = machine()
    mine = Faces().extend(half).extend(left).extend(iron).extend(guards())
    whole = Faces().extend(mine).extend(mine.mirrored()).extend(once).extend(across)
    small, large = tractor_wheel(SMALL), tractor_wheel(LARGE, 16, True)
    rolling = kit.set_of_wheels((FRONT,), (TRACK_FRONT,), AXLE_FRONT, small).extend(kit.set_of_wheels((REAR,), (TRACK_REAR,), AXLE_REAR, large))
    snow = night(shell)

    def of(*faces: Faces) -> kit.VehicleBuilder:
        b = kit.VehicleBuilder()
        for f in faces:
            b.put(f, "Farm")
        return b

    print("triangles: body", whole.triangles(), "wheels", rolling.triangles(), "bonnet", half.triangles() * 2)
    kit.run(__file__, {
        "FarmTractor": of(whole, rolling), "FarmTractorSnow": of(kit.uncovered(whole, snow), rolling, snow), "FarmTractorBody": of(whole),
        "FarmTractorWheelFront": of(small), "FarmTractorWheelRear": of(large)}, {})


if __name__ == "__main__":
    build()
