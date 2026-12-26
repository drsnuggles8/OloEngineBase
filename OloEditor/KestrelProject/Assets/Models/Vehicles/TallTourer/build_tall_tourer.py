"""KESTREL tall five-door car of about 2015.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_tall_tourer.py

An invented car; README.md beside this file says what makes it its own shape. It drives to +Z.
"""

import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_modern_car_kit as modern  # noqa: E402
import kestrel_vehicle_kit as kit  # noqa: E402
from kestrel_shell import Faces, Field, Leg, Solid, Spline, arc, flat, unit  # noqa: E402

FRONT, REAR = 1.330, -1.315  # the axles
RADIUS, RIM, TRACK = 0.352, 0.238, 0.768
AXLE = RADIUS - kit.SUNK
ARCH, RIMMED = 0.398, 0.452  # the opening, and the outer edge of the plastic round it
CHORD, TURN = 0.0018, 0.280
CHART = dict(axis=(-1.46, 1.46), height=0.44, radius=0.78)
NOSE = Spline((0.20, 2.060), (0.38, 2.150), (0.62, 2.185), (0.82, 2.180), (0.98, 2.130), (1.08, 2.020))
TAIL = Spline((0.20, -2.050), (0.40, -2.185), (0.62, -2.215), (0.90, -2.200), (1.10, -2.150))
SHOULDER = Spline((-2.1, 1.000), (-1.3, 0.985), (-0.3, 0.950), (0.8, 0.915), (1.8, 0.880))  # the swell that rises to the tail lamp

SKIS = ((-0.32, 1.70, (0.062, 0.038, 0.055), "lampred"), (-0.13, 1.65, (0.062, 0.038, 0.055), "plastic"), (0.22, 1.60, (0.062, 0.038, 0.055), "alloy"))  # pairs on the roof: (x, length, half widths at tip, waist and tail, colour)


def body() -> Field:
    hull = Solid(
        top=Spline((-2.30, 1.060), (-1.2, 1.060), (0.0, 1.030), (0.8, 1.026), (1.3, 1.015), (1.8, 0.988), (2.20, 0.945)), waist=flat(0.66), base=flat(-0.20),
        half=Spline((-2.30, 0.835), (-1.4, 0.895), (-0.4, 0.895), (0.7, 0.892), (1.4, 0.890), (1.9, 0.850), (2.25, 0.780)), front=NOSE, back=TAIL,
        side=4.4, up=5.2, down=3.6, nose=8.0, tail=11.0, tuck=0.04)
    cabin = Solid(
        top=Spline((-2.20, 1.570), (-1.4, 1.638), (-0.5, 1.672), (0.1, 1.662), (0.7, 1.585)), waist=flat(0.90), base=flat(0.1), half=Spline((-2.20, 0.725), (-1.3, 0.780), (-0.2, 0.798), (0.9, 0.750)),
        front=Spline((1.02, 1.210), (1.14, 1.000), (1.34, 0.665), (1.52, 0.350), (1.66, 0.110)), back=Spline((1.00, -2.165), (1.14, -2.125), (1.34, -2.040), (1.52, -1.935), (1.66, -1.820)),
        middle=-0.5, side=5.5, up=6.5, nose=9.0, tail=18.0, taper=0.205, blend=0.055)

    def swell(p):
        return 0.013 * np.exp(-(((p[:, 1] - SHOULDER.near(p[:, 2])) / 0.050) ** 2)) * (np.abs(p[:, 0]) > 0.3)

    def hollow(p):  # the doors draw in above the sill
        return -0.012 * np.exp(-(((p[:, 1] - 0.62) / 0.110) ** 2)) * np.exp(-((p[:, 2] / 0.85) ** 4)) * (np.abs(p[:, 0]) > 0.3)

    def ridge(p):  # two creases over the bonnet, from the windscreen's corners towards the grille's
        x, z = np.abs(p[:, 0]), p[:, 2]
        return 0.010 * np.exp(-(((x - np.interp(z, [1.0, 2.1], [0.600, 0.400])) / 0.040) ** 2)) * np.clip((z - 1.10) / 0.35, 0, 1) * (p[:, 1] > 0.80)

    return Field(hull, cabin, features=[swell, hollow, ridge])


def windows(s: kit.BodyShell) -> dict:
    return {
        "front glass": (s.side([(0.694, 1.092, 0.030), (-0.252, 1.098, 0.022), (-0.252, 1.522, 0.028), (0.078, 1.514, 0.080)]), True, None),
        "rear glass": (s.side([(-0.352, 1.100, 0.022), (-1.082, 1.122, 0.030), (-1.000, 1.518, 0.040), (-0.352, 1.534, 0.028)]), True, None),
        "last glass": (s.side([(-1.192, 1.130, 0.030), (-1.735, 1.226, 0.060), (-1.520, 1.450, 0.070), (-1.108, 1.505, 0.040)]), True, None),
        "screen": (s.pane("front", 1.106, 1.548, 0.728, 0.552, 0.055, (0.020, 0.024)), False, (0, 1.35, 0.5)),
        "backlight": (s.pane("rear", 1.140, 1.468, 0.606, 0.500, 0.070, (0.006, 0.020)), False, (0, 1.3, -2.0)),
    }


HEAD = [(0.432, 0.772, 0.018), (0.768, 0.798, 0.040), (0.792, 0.940, 0.018), (0.500, 0.892, 0.034)]
STERN = (("rear", 0.580, 0.850, 0.015), ("side", -1.985, 0.878, 0.030), ("side", -1.800, 1.005, 0.015), ("rear", 0.640, 0.998, 0.025))  # round the corner to a point on the wing
STERN_CLEAR = (("rear", 0.604, 0.874, 0.006), ("side", -2.030, 0.892, 0.012), ("side", -1.990, 0.925, 0.012), ("rear", 0.618, 0.914, 0.006))
STERN_LID = [(0.330, 0.912, 0.012), (0.526, 0.866, 0.014), (0.562, 0.982, 0.018), (0.350, 0.950, 0.012)]  # and its other half on the tailgate
SEAM = [Leg((-0.0016, 0.0), (0.0016, 0.0), "gap", (0, 1), (0, 1))]


def skin() -> tuple[kit.BodyShell, Faces]:
    s = kit.BodyShell(body(), chord=CHORD, sizes=(0.018, 0.180), turn=TURN, **CHART)
    s.wheels, s.splash = (FRONT, REAR), 0.05
    hub = AXLE + 0.008
    line = [(FRONT + ARCH + 0.028, 0.300), *arc((FRONT, hub), ARCH, -4, 184), (FRONT - ARCH - 0.004, 0.268, 0.045), (REAR + ARCH + 0.004, 0.268, 0.045), *arc((REAR, hub), ARCH, -4, 184), (REAR - ARCH - 0.028, 0.304)]
    low = s.side(line, closed=False)
    rear, front = s.ends
    nose = s.lift("around", [(x, 0.296) for x in np.linspace(front, s.around(low[0]), 200)[:-1]])
    stern = s.lift("around", [(x, 0.304) for x in np.linspace(s.around(low[-1]), rear, 200)[1:]])
    s.curve("lower edge", np.concatenate([nose, low, stern]), kit.EDGE, kit.EDGE_AT, closed=False, inside=(0.5, 0.05, 0), chord=0.0018)
    # One belt of black plastic all round: the lower bumper, an arch over each wheel, the sill between, and up the tail.
    legs, at = modern.step(0.010)
    round_front = [(x, 0.392) for x in np.linspace(front, s.around(s.lift("side", [(FRONT + RIMMED + 0.020, 0.392)])[0]), 60)]
    round_rear = [(x, 0.590 - 0.150 * k) for x, k in zip(np.linspace(s.around(s.lift("side", [(REAR - RIMMED - 0.030, 0.440)])[0]), rear, 60), np.linspace(1, 0, 60) ** 1.5)]
    flank = [(FRONT + RIMMED + 0.004, 0.392, 0.030), *arc((FRONT, hub), RIMMED, 12, 165), (FRONT - RIMMED - 0.008, 0.402, 0.030), (REAR + RIMMED + 0.008, 0.402, 0.030), *arc((REAR, hub), RIMMED, 15, 166), (REAR - RIMMED - 0.004, 0.440, 0.030)]
    belt = np.concatenate([s.lift("around", round_front)[:-1], s.side(flank, closed=False), s.lift("around", round_rear)[1:]])
    s.curve("belt", belt, legs, *at, closed=False, inside=(0.5, 0.05, 0), chord=0.0014)
    s.curve("front door", s.side([(0.862, 0.440, 0.040), (-0.290, 0.440, 0.026), (-0.290, 1.572, 0.035), (0.098, 1.566, 0.100), (0.780, 1.072, 0.080), (0.872, 0.950, 0.080)]), kit.GAP, *kit.GAP_AT)
    s.curve("rear door", s.side([(-0.316, 0.440, 0.026), (-0.790, 0.440, 0.040), (-0.905, 0.700, 0.220), (-1.120, 0.930, 0.160), (-1.140, 1.115, 0.060), (-1.048, 1.556, 0.040), (-0.316, 1.573, 0.030)]), kit.GAP, *kit.GAP_AT)
    glass = {name: s.curve(name, line, modern.RUBBER, *modern.RUBBER_AT, closed=closed, inside=inside, chord=0.0010) for name, (line, closed, inside) in windows(s).items()}
    s.curve("bonnet", s.path(("near", 0, 0.955, 2.080), ("near", 0.460, 0.953, 2.060), ("near", 0.700, 0.975, 1.900, 0.090), ("near", 0.775, 1.000, 1.450), ("near", 0.768, 1.022, 1.050, 0.060), ("near", 0.40, 1.040, 1.130), ("near", 0, 1.044, 1.155)), kit.GAP, *kit.GAP_AT, closed=False, inside=(0, 1.0, 1.7), chord=0.0010)
    s.curve("tailgate", s.lift("rear", kit.rounded([(0, 0.664), (0.530, 0.666, 0.040), (0.546, 0.840, 0.060), (0.606, 1.040, 0.060), (0.656, 1.110, 0.050), (0.545, 1.512, 0.060), (0, 1.538)], closed=False)), kit.GAP, *kit.GAP_AT, closed=False, inside=(0, 0.9, -2.2), chord=0.0010)
    s.curve("grille", s.lift("front", kit.rounded([(0, 0.682), (0.330, 0.686, 0.040), (0.430, 0.884, 0.040), (0, 0.890)], closed=False)), modern.JOINT[:2], modern.JOINT_AT[0], closed=False, inside=(0, 0.77, 2.1), chord=0.0008)
    s.curve("intake", s.lift("front", kit.rounded([(0, 0.428), (0.560, 0.432, 0.030), (0.500, 0.548, 0.030), (0, 0.552)], closed=False)), modern.JOINT[:2], modern.JOINT_AT[0], closed=False, inside=(0, 0.48, 2.1), chord=0.0008)
    for name, view, ring in (("head lamp", "front", HEAD), ("lid lamp", "rear", STERN_LID)):
        s.curve(name, s.lift(view, modern.outline(ring)), modern.JOINT, *modern.JOINT_AT, chord=0.0008)
    s.curve("tail lamp", s.path(*STERN, closed=True), modern.JOINT, *modern.JOINT_AT, chord=0.0008)
    s.curve("clear", s.path(*STERN_CLEAR, closed=True), SEAM, -0.0016, 0.0016, chord=0.0008)
    for view, at_, token, out in (("side", (0.3, 0.7), "paint", 0), ("side", (-0.6, 0.7), "paint", 0), ("side", (-1.9, 0.75), "paint", 0), ("top", (0.05, 1.6), "paint", 0), ("rear", (0.05, 0.80), "paint", 0),
            ("side", (0.0, 1.32), "glass", modern.RUBBER_GLASS), ("side", (-0.7, 1.32), "glass", modern.RUBBER_GLASS), ("side", (-1.35, 1.32), "glass", modern.RUBBER_GLASS), ("front", (0.05, 1.35), "glass", modern.RUBBER_GLASS), ("rear", (0.05, 1.32), "glass", modern.RUBBER_GLASS),
            ("side", (0.0, 0.33), "plastic", 0.010), ("front", (0.62, 0.855), "glass", modern.PANE_IN), ("rear", (0.68, 0.96), "lampred", modern.PANE_IN), ("rear", (0.68, 0.896), "silver", modern.PANE_IN), ("rear", (0.46, 0.93), "lampred", modern.PANE_IN)):
        s.seed(view, at_, token, out)
    return s, s.build()


def lining() -> Faces:
    s = kit.BodyShell(body().grown(-0.036), chord=0.007, sizes=(0.07, 0.34), **CHART)
    drawn = modern.moved_in(body(), windows(kit.BodyShell(body(), **CHART)), 0.036)
    glass = {name: s.curve(name, line, [Leg((-0.006, 0), (0.012, 0.024), "cloth", (0.7, -0.7), (1, 0))], -0.006, closed=closed, inside=inside, chord=0.0030) for name, (line, closed, inside) in drawn.items()}
    s.curve("tub", s.tub(glass["screen"], glass["backlight"], 0.024, (0.78, 0.86), (0.76, 0.42), (-0.80, 0.42), (-0.92, 0.84), (-1.84, 0.88)), [], 0.0, closed=False, inside=(0, 1.6, -0.3), chord=0.007)
    s.seed("top", (0.05, -0.3), "cloth", inwards=True)
    return s.build()


def fittings(s: kit.BodyShell) -> tuple[Faces, Faces]:
    """What is bolted to the body: (the left side's half, to be mirrored; what stands once)."""
    left, once = Faces(), Faces()
    left.extend(modern.lamp_box(s, modern.outline(HEAD), "front", 0.085, ((0.560, 0.834, 0.044), (0.690, 0.862, 0.042)), "plastic"))
    p = s.lift("front", [(0.480, 0.796), (0.752, 0.822)]) - (0, 0, 0.030)
    left.extend(kit.rod(np.linspace(p[0], p[1], 5), 0.0055, "alloy", 6))  # the bright line that lights by day
    # Grille: a frame of three broad bars; the lower intake with two.
    for half, y0, y1, bars, drop in (((0.324, 0.420), 0.692, 0.880, (0.730, 0.786, 0.842), 0.020), ((0.550, 0.494), 0.434, 0.546, (0.470, 0.510), 0.024)):
        back = float(s.lift("front", [(max(half), (y0 + y1) / 2)])[0][2]) - 0.090
        sides, box = modern.tray(s, half, y0, y1, back)
        left.extend(sides)
        once.extend(box)
        wide = max(half)
        once.extend(kit.plate([(-wide, y0, back + 0.004), (wide, y0, back + 0.004), (wide, y1, back + 0.004), (-wide, y1, back + 0.004)], "radiator", (0, 0, 1), (0.0, 0.0, 1.0, 0.4)))
        for y in bars:
            k = (y - y0) / (y1 - y0)
            reach = np.interp(k, [0, 1], half)
            x = reach * np.sin(np.linspace(-1, 1, 13) * np.pi / 2)
            bar = s.lift("front", np.stack([np.abs(x), np.full_like(x, y)], -1))
            bar[:, 0], bar[:, 2] = x, bar[:, 2] - drop
            once.extend(kit.swept(bar, (0, 0, 1), (0, 1, 0), [(-0.024, -0.0100), (0.002, -0.0090), (0.0085, -0.0040), (0.0085, 0.0040), (0.002, 0.0090), (-0.024, 0.0100)], "alloy" if y0 > 0.6 and y == bars[1] else "plastic", caps=False))
    p, n = s.place("front", 0.0, 0.610)
    once.extend(kit.lens_plate(p + n * 0.012, unit(n * (1, 0.4, 1)), (0, 1, 0), "plate2"))
    p, n = s.place("rear", 0.0, 0.770)
    once.extend(kit.lens_plate(p + n * 0.010, n, (0, 1, 0), "plate2"))
    p, n = s.place("rear", 0.0, 0.868)
    once.extend(modern.handle(p, n, (1, 0, 0), 0.420))
    for end, y, x, token in (("front", 0.470, 0.690, "silver"), ("rear", 0.395, 0.640, "lampred")):  # fog lamps in front, reflectors behind
        p, n = s.place(end, x, y)
        left.extend(kit.turned(p + n * 0.002, n, [("plastic", [(0.078, -0.004), (0.074, 0.006), (0.050, 0.002)]), ("chrome", [(0.050, 0.002), (0.046, 0.007), (0.042, 0.006)]), (token, [(0.042, 0.004), (0.028, 0.008), (0.0, 0.010)])], 20, (1.0, 1.0) if end == "front" else (1.5, 0.45)))
    # A skid plate of bright plastic under each bumper's middle.
    for end, y0, y1, half in (("front", 0.318, 0.372, 0.400), ("rear", 0.326, 0.396, 0.430)):
        x = half * np.linspace(-1, 1, 13)
        mid = s.lift(end, np.stack([np.abs(x), np.full_like(x, (y0 + y1) / 2)], -1))
        mid[:, 0] = x
        n = s.field.normal(mid)
        once.extend(kit.swept(mid + n * 0.0105, (0, 1, 0), n, [((y1 - y0) / 2, -0.001), ((y1 - y0) / 2 - 0.006, 0.006), (-(y1 - y0) / 2 + 0.006, 0.006), (-(y1 - y0) / 2, -0.001)], "alloy"))
    for z in (-0.185, -0.985):
        p, n = s.place("side", z, 0.965)
        left.extend(modern.bow_handle(p, n, (0, 0, 1)))
    once.extend(kit.wipers(s, (0.560, 1.072), (0.270, 1.150), (-0.060, 1.154)))
    once.extend(kit.wipers(s, (-0.080, 1.084), (-0.320, 1.150), (-0.600, 1.136)))
    left.extend(modern.door_mirror(s, 0.660, 1.080, (0.215, 0.150), 0.070, "paint"))
    # Bumpers against wings: joints from the lamp to the arch in front, and from the tailgate's foot to the arch behind. Black foil on the posts between the windows.
    left.extend(modern.seam(s, s.path(("front", 0.800, 0.795), ("side", FRONT + ARCH + 0.070, 0.735, 0.04), ("side", FRONT + RIMMED * 0.80, 0.640))))
    left.extend(modern.seam(s, s.path(("rear", 0.565, 0.690), ("rear", 0.760, 0.700), ("side", REAR - RIMMED * 0.78, 0.640))))
    for a, c, wide in (((-0.302, 1.095), (-0.302, 1.535), 0.066), ((-1.137, 1.128), (-1.054, 1.512), 0.074)):
        left.extend(modern.post(s, a, c, wide))
    # Roof rails that lie on the roof, the aerial's fin, the spoiler over the rear window with its lamp, a wiper there.
    zs = np.linspace(0.02, -1.72, 24)
    p = s.lift("top", np.stack([np.interp(zs, [-1.72, 0.02], [0.565, 0.600]), zs], -1))
    n = s.field.normal(p)
    t = np.linspace(0, 1, len(p))
    p = p + n * (0.030 * np.clip(np.minimum(t, 1 - t) / 0.06, 0, 1) ** 0.5)[:, None]
    left.extend(kit.swept(p, np.cross(n, (0, 0, 1.0)), n, [(0.013, -0.032), (0.013, 0.004), (0.007, 0.010), (-0.007, 0.010), (-0.013, 0.004), (-0.013, -0.032)], "alloy"))
    a = s.lift("top", [(0.0, -1.52)])[0]
    for side in (-1, 1):
        once.extend(kit.sheet([a + (side * 0.020, -0.004, 0.075), a + (side * 0.022, -0.006, -0.065), a + (side * 0.003, 0.058, -0.072), a + (side * 0.003, 0.050, -0.045)], "plastic", (side, 0.3, 0)))
    once.extend(kit.sheet([a + (0.022, -0.006, -0.065), a + (-0.022, -0.006, -0.065), a + (-0.003, 0.058, -0.072), a + (0.003, 0.058, -0.072)], "plastic", (0, 0, -1)))
    x = np.linspace(-0.500, 0.500, 13)
    edge = s.lift("rear", np.stack([np.abs(x), 1.518 - 0.09 * (x / 0.5) ** 4 * 0.3], -1))
    edge[:, 0] = x
    once.extend(kit.swept(edge + (0, 0.004, 0.020), (0, 0.10, -1), (0, 1, 0), [(-0.030, -0.016), (0.085, -0.010), (0.092, -0.002), (0.080, 0.006), (-0.030, 0.026)], "night"))
    once.extend(kit.sheet([(-0.110, 1.522, edge[6][2] - 0.066), (0.110, 1.522, edge[6][2] - 0.066), (0.110, 1.508, edge[6][2] - 0.071), (-0.110, 1.508, edge[6][2] - 0.071)], "lampred", (0, 0, -1)))
    pivot = s.lift("rear", [(0.0, 1.112)])[0]
    n = s.field.normal(pivot[None])[0]
    blade = s.lift("rear", np.linspace((0.02, 1.192), (0.36, 1.186), 7))
    once.extend(kit.turned(pivot, n, [("plastic", [(0.020, -0.002), (0.020, 0.022), (0.0, 0.026)])], 12)).extend(kit.rod([pivot + n * 0.020, blade[3] + n * 0.014], 0.006, "plastic", 6))
    once.extend(kit.swept(blade + n * modern.RUBBER_GLASS, (0, 1, 0), n, [(0.0035, 0.001), (0.0035, 0.014), (-0.0035, 0.014), (-0.0035, 0.001)], "rubber"))
    once.extend(kit.tail_pipe((-0.50, 0.290, -1.75), (-0.50, 0.285, -2.190), 0.026))
    once.extend(modern.flap(s, (-1.560, 0.890), 0.078, side=-1))
    pan = [(-0.74, -1.66), (-0.58, -2.06), (0.58, -2.06), (0.74, -1.66), (0.76, 1.68), (0.58, 2.04), (-0.58, 2.04), (-0.76, 1.68)]
    for y, way in ((0.304, -1), (0.307, 1)):
        once.extend(kit.sheet([(x_, y, z) for x_, z in pan], "black", (0, way, 0)))
    for z in (FRONT, REAR):
        left.extend(modern.well(s, z, AXLE + 0.008, ARCH + 0.013, 0.46, 0.315))
    return left, once


def cabin() -> tuple[Faces, Faces]:
    left, once = Faces(), Faces()
    once.extend(kit.sheet([(-0.74, 0.400, -1.10), (-0.74, 0.400, 0.80), (0.74, 0.400, 0.80), (0.74, 0.400, -1.10)], "mat", (0, 1, 0)))
    once.extend(kit.sheet([(-0.70, 0.400, 0.795), (0.70, 0.400, 0.795), (0.66, 0.94, 0.820), (-0.66, 0.94, 0.820)], "black", (0, 0, -1)))
    once.extend(kit.dashboard(0.690, 0.560, 1.070, 0.220, 0.400, 0.58, 0.37, token="plastic"))
    once.extend(kit.sheet([(-0.12, 1.02, 0.528), (0.12, 1.02, 0.528), (0.12, 1.13, 0.545), (-0.12, 1.13, 0.545)], "gap", (0, 0, -1)))  # a screen in the middle
    once.extend(kit.inside_mirror((0.0, 1.480, 0.330)))
    left.extend(kit.sun_visor((0.290, 1.530, 0.240), 0.34))
    once.extend(kit.steering_wheel((0.37, 1.010, 0.320), (0, 0.42, -0.91), 0.185))
    left.extend(modern.seat(0.370, 0.130, 0.620, 0.530, 70, 0.62))
    once.extend(kit.cushion((0, 0.640, -0.820), (1.32, 0.18, 0.48), "seat", 0.025))
    once.extend(kit.cushion((0, 0.950, -1.105), (1.28, 0.12, 0.60), "seat", 0.030, kit.pitched(70)))
    left.extend(kit.cushion((0.40, 1.270, -1.240), (0.27, 0.08, 0.14), "seat", 0.015, kit.pitched(70)))
    once.extend(kit.sheet([(-0.66, 1.070, -1.26), (0.66, 1.070, -1.26), (0.62, 1.070, -2.02), (-0.62, 1.070, -2.02)], "plastic", (0, 1, 0)))
    return left, once


def parts() -> tuple:
    """(shell, whole body, one wheel)"""
    shell, half = skin()
    left, once = fittings(shell)
    inside, furniture = cabin()
    half.extend(left).extend(lining()).extend(inside)
    return shell, Faces().extend(half).extend(half.mirrored()).extend(once).extend(furniture), modern.alloy_wheel(RADIUS, 0.215, RIM)


def look(paint: str = "Silver") -> kit.VehicleBuilder:
    """The bare car, for Tools/ArtPipeline/dry/dry_run.py."""
    _, whole, wheel = parts()
    b = kit.VehicleBuilder()
    b.put(whole, paint)
    b.put(kit.set_of_wheels((FRONT, REAR), (TRACK, TRACK), AXLE, wheel), paint)
    return b


def with_skis(paint: str) -> kit.VehicleBuilder:
    """The skis and their rack alone over the bare body, for dry_run.py."""
    shell, half = skin()
    b = kit.VehicleBuilder()
    b.put(half.extend(half.mirrored()), paint)
    modern.ski_rack(b, shell, paint, (-0.15, -1.05), 0.58, 0.36, SKIS, 0.030, "alloy")
    return b


def build() -> None:
    shell, whole, wheel = parts()
    lids = [((0.0, 1.600), (0.720, 0.440), 0.046, 4.0, ((2, 0.020, 0.7), (5, 0.026, 1.3), (7, 0.018, 0.2), (11, 0.010, 1.1))), ((0.0, -0.780), (0.520, 0.900), 0.075, 4.2, ((3, 0.012, 1.9), (5, 0.012, 1.0), (9, 0.010, 0.4)))]
    kit.states(__file__, "TallTourer", whole, kit.set_of_wheels((FRONT, REAR), (TRACK, TRACK), AXLE, wheel), wheel, kit.night_of_snow(body(), CHART, shell, *lids),
        lambda b, paint: modern.ski_rack(b, shell, paint, (-0.15, -1.05), 0.58, 0.36, SKIS, 0.030, "alloy"), first=("Silver", "Mandarin", "Marine"), paints=("Mandarin", "Marine", "Silver"))


if __name__ == "__main__":
    build()
