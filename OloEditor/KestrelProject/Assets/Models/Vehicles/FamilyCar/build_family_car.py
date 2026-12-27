"""KESTREL family car of the later 1950s, as a four-door saloon and as an estate.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_family_car.py

One invented car with two tails; README.md beside this file says what makes it its own shape. It drives to +Z.
"""

import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_vehicle_kit as kit  # noqa: E402
from kestrel_shell import Faces, Field, Leg, Solid, Spline, arc, flat, flowing, unit  # noqa: E402

FRONT, REAR = 1.33, -1.24  # the axles
RADIUS, RIM, TRACK = 0.322, 0.200, 0.700
AXLE = RADIUS - kit.SUNK
ARCH = 0.372
LAMP = (0.612, 0.722)
CHORD, TURN = 0.0015, 0.260
CHART = dict(axis=(-1.42, 1.42), height=0.34, radius=0.70)
NOSE = Spline((0.15, 1.975), (0.38, 2.048), (0.62, 2.076), (0.80, 2.060), (0.95, 1.975))  # the front from the side, one line from wing to wing
TAIL = Spline((0.15, -2.030), (0.42, -2.105), (0.70, -2.118), (0.86, -2.080), (1.00, -1.960))
BELT = Spline((-2.05, 0.850), (-1.2, 0.892), (-0.3, 0.905), (0.5, 0.902), (1.2, 0.880), (2.02, 0.828))  # the pressed line under the windows


def body(estate: bool) -> Field:
    hull = Solid(
        top=Spline((-2.15, 0.870), (-1.75, 0.945), (-1.2, 0.978), (-0.3, 0.990), (0.45, 0.988), (0.95, 0.930), (1.4, 0.820), (2.10, 0.770)), waist=flat(0.60), base=flat(-0.20),
        half=Spline((-2.15, 0.690), (-1.2, 0.778), (-0.3, 0.798), (0.45, 0.798), (1.0, 0.750), (1.5, 0.680), (2.10, 0.640)), front=NOSE, back=TAIL,
        side=5.5, up=3.6, down=3.2, nose=7.5, tail=7.0, tuck=0.05)
    bonnet = Solid(
        top=Spline((0.7, 1.022), (1.1, 1.014), (1.5, 0.984), (1.85, 0.932), (2.15, 0.868)), waist=flat(0.62), base=flat(0.10), half=Spline((0.7, 0.535), (1.2, 0.515), (1.6, 0.480), (2.15, 0.410)),
        front=Spline((0.55, 2.025), (0.72, 2.066), (0.86, 2.062), (0.97, 2.010), (1.05, 1.900)), back=flat(-0.1), middle=1.1, side=4.4, up=3.2, down=3.0, nose=7.0, tail=4.0, blend=0.055)
    wing = Solid(
        top=Spline((-0.2, 0.760), (0.5, 0.872), (1.05, 0.920), (1.6, 0.914), (2.10, 0.858)), waist=flat(0.60), base=flat(-0.20), half=Spline((-0.2, 0.184), (0.6, 0.203), (1.35, 0.211), (2.10, 0.197)), front=NOSE, back=flat(-0.70),
        middle=1.15, centre=0.602, side=2.6, up=2.2, down=3.0, nose=7.0, tail=2.6, blend=0.110)
    hip = Solid(
        top=Spline((-2.15, 0.845), (-1.7, 0.900), (-1.2, 0.902), (-0.7, 0.845), (-0.2, 0.720)), waist=flat(0.58), base=flat(-0.20), half=Spline((-2.15, 0.188), (-1.2, 0.200), (-0.2, 0.175)), front=flat(0.25), back=TAIL,
        middle=-1.25, centre=0.610, side=3.4, up=2.9, down=3.0, nose=2.3, tail=6.5, blend=0.085)
    pod = Solid(top=flat(LAMP[1] + 0.118), waist=flat(LAMP[1]), base=flat(LAMP[1] - 0.118), half=flat(0.118), front=flat(2.114), back=flat(1.05), middle=1.75, centre=LAMP[0], side=2.0, up=2.0, down=2.0, nose=16.0, tail=2.0, blend=0.060)
    sides = Spline((-2.05, 0.660), (-1.2, 0.692), (-0.2, 0.702), (0.8, 0.668)) if estate else Spline((-1.45, 0.625), (-0.9, 0.680), (-0.1, 0.702), (0.8, 0.668))
    cabin = Solid(
        top=Spline((-2.05, 1.488), (-1.3, 1.530), (-0.4, 1.548), (0.2, 1.532), (0.8, 1.462)) if estate else Spline((-1.45, 1.408), (-0.95, 1.502), (-0.35, 1.546), (0.2, 1.532), (0.8, 1.462)), waist=flat(0.84), base=flat(0.1), half=sides,
        front=Spline((0.92, 1.005), (1.02, 0.945), (1.25, 0.785), (1.44, 0.645), (1.55, 0.565)),
        back=Spline((0.92, -2.095), (1.04, -2.080), (1.25, -2.020), (1.44, -1.950), (1.55, -1.905)) if estate else Spline((0.92, -1.525), (1.04, -1.445), (1.26, -1.275), (1.44, -1.130), (1.55, -1.035)),
        middle=-0.6 if estate else -0.3, side=4.4, up=4.4 if estate else 4.2, nose=6.6, tail=8.0 if estate else 5.8, taper=0.10, blend=0.060)
    return Field(hull, bonnet, wing, hip, pod, cabin, creases=[
        kit.crest(BELT, 0.0065, 0.042, (-1.95, 1.94), 0.40), kit.arch_band(FRONT, AXLE + 0.012, ARCH + 0.040, 0.0085), kit.arch_band(REAR, AXLE + 0.012, ARCH + 0.040, 0.0085),
    ])


def windows(s: kit.BodyShell, estate: bool) -> dict:
    out = {
        "front glass": (s.side([(0.560, 1.005, 0.026), (-0.212, 0.995, 0.028), (-0.207, 1.402, 0.036), (0.180, 1.410, 0.080)]), True, None),
        "screen": (s.pane("front", 1.046, 1.440, 0.612, 0.470, 0.055, (0.014, 0.024)), False, (0, 1.22, 0.7)),
    }
    if estate:
        out["rear glass"] = (s.side([(-0.352, 0.995, 0.028), (-1.012, 1.000, 0.05), (-0.962, 1.402, 0.05), (-0.352, 1.404, 0.036)]), True, None)
        out["load glass"] = (s.side([(-1.118, 1.002, 0.045), (-1.760, 1.008, 0.070), (-1.690, 1.385, 0.080), (-1.072, 1.402, 0.045)]), True, None)
        out["backlight"] = (s.pane("rear", 1.050, 1.368, 0.500, 0.445, 0.065, (0.010, 0.020)), False, (0, 1.2, -2.0))
    else:
        out["rear glass"] = (s.side([(-0.352, 0.995, 0.028), (-0.985, 1.008, 0.05), (-0.808, 1.368, 0.10), (-0.352, 1.402, 0.036)]), True, None)
        out["backlight"] = (s.pane("rear", 1.070, 1.392, 0.552, 0.440, 0.095, (0.010, 0.026)), False, (0, 1.2, -1.2))
    return out


def skin(estate: bool) -> tuple[kit.BodyShell, Faces]:
    s = kit.BodyShell(body(estate), chord=CHORD * (1.2 if estate else 1.0), sizes=(0.018, 0.170), turn=TURN, **CHART)
    s.wheels = (FRONT, REAR)
    s.focus = [((0.55, 0.94, 0.96), 0.17, 0.023)]  # where bonnet, wing and windscreen meet
    hub = AXLE + 0.012
    line = [(FRONT + ARCH + 0.028, 0.270), *arc((FRONT, hub), ARCH, -4, 184), (FRONT - ARCH - 0.004, 0.238, 0.055), (REAR + ARCH + 0.004, 0.238, 0.055), *arc((REAR, hub), ARCH, -4, 184), (REAR - ARCH - 0.028, 0.280)]
    low = s.side(line, closed=False)
    rear, front = s.ends
    nose = s.lift("around", [(x, 0.270) for x in np.linspace(front, s.around(low[0]), 200)[:-1]])
    stern = s.lift("around", [(x, 0.280) for x in np.linspace(s.around(low[-1]), rear, 200)[1:]])
    s.curve("lower edge", np.concatenate([nose, low, stern]), kit.EDGE, kit.EDGE_AT, closed=False, inside=(0.5, 0.05, 0), chord=0.0015)
    s.curve("front door", s.side([(0.655, 0.296, 0.055), (-0.258, 0.296, 0.040), (-0.258, 1.449, 0.045), (0.200, 1.456, 0.095), (0.668, 0.965, 0.075)]), kit.GAP, *kit.GAP_AT)
    if estate:
        rear_door = [(-0.302, 0.296, 0.040), (-0.735, 0.296, 0.070), (-0.900, 0.640, 0.300), (-1.066, 0.965, 0.250), (-1.012, 1.449, 0.055), (-0.302, 1.449, 0.045)]
    else:
        rear_door = [(-0.302, 0.296, 0.040), (-0.735, 0.296, 0.070), (-0.900, 0.640, 0.300), (-1.050, 0.985, 0.110), (-0.832, 1.416, 0.110), (-0.302, 1.449, 0.045)]
    s.curve("rear door", s.side(rear_door), kit.GAP, *kit.GAP_AT)
    glass = {name: s.curve(name, line, kit.SEAL, *kit.SEAL_AT, closed=closed, inside=inside, chord=0.0010) for name, (line, closed, inside) in windows(s, estate).items()}
    s.curve("bonnet", s.path(("near", 0, 0.825, 2.08), ("near", 0.330, 0.825, 2.07), ("near", 0.425, 0.842, 2.02, 0.080), ("near", 0.478, 0.898, 1.72), ("near", 0.512, 0.928, 1.32), ("near", 0.532, 0.945, 1.115, 0.060), ("near", 0.32, 1.000, 1.080), ("near", 0, 1.008, 1.078)), kit.GAP, *kit.GAP_AT, closed=False, inside=(0, 1.0, 1.5), chord=0.0009)
    if estate:
        s.curve("tailgate", s.pane("rear", 0.560, 1.438, 0.585, 0.490, 0.070, (0.004, 0.020)), kit.GAP, *kit.GAP_AT, closed=False, inside=(0, 1.0, -2.1), chord=0.0010)
    else:
        s.curve("boot", s.lift("near", flowing([(0, 0.965, -1.62), (0.30, 0.963, -1.62), (0.470, 0.948, -1.665), (0.515, 0.905, -1.86), (0.520, 0.800, -2.06), (0.490, 0.610, -2.11), (0.36, 0.545, -2.12), (0, 0.540, -2.12)])), kit.GAP, *kit.GAP_AT, closed=False, inside=(0, 0.8, -2.0), chord=0.0009)
    frame = [Leg((-0.0235, 0), (-0.0215, 0.0060), "chrome", (-1, 0.2), (-0.85, 0.5)), Leg((-0.0215, 0.0060), (-0.0140, 0.0115), "chrome", (-0.85, 0.5), (-0.1, 1)), Leg((-0.0140, 0.0115), (-0.0060, 0.0085), "chrome", (-0.1, 1), (0.6, 0.8)), Leg((-0.0060, 0.0085), (0, -0.0060), "chrome", (0.6, 0.8), (1, 0.15)), Leg((0, -0.0060), (0.003, -0.075), "black", (1, 0), (1, 0))]
    s.curve("mouth", s.pane("front", 0.500, 0.668, 0.378, 0.398, 0.058, (-0.006, 0.010)), frame, -0.0235, closed=False, inside=(0, 0.58, 2.05), chord=0.0005)
    seeds = [("side", (0.80, 0.80), "paint", 0), ("side", (0.0, 0.6), "paint", 0), ("side", (-0.6, 0.6), "paint", 0), ("top", (0.05, 1.5), "paint", 0), ("rear", (0.05, 0.75), "paint", 0),
        ("side", (0.0, 1.2), "glass", kit.GLASS_IN), ("side", (-0.6, 1.2), "glass", kit.GLASS_IN), ("front", (0.05, 1.22), "glass", kit.GLASS_IN), ("rear", (0.05, 1.22), "glass", kit.GLASS_IN)]
    if estate:
        seeds.append(("side", (-1.4, 1.2), "glass", kit.GLASS_IN))
    else:
        rail = s.beside(glass["screen"], glass["backlight"], 0.034, 0.838)
        s.curve("drip rail", rail, [Leg((-0.0120, 0), (-0.0105, 0.0030), "gap", (-1, 0.4), (-1, 0.2)), Leg((-0.0105, 0.0030), (-0.0095, 0.0110), "chrome", (-1, 0.1), (-0.8, 0.6)), Leg((-0.0095, 0.0110), (-0.0050, 0.0125), "chrome", (-0.6, 0.8), (0.3, 1)), Leg((-0.0050, 0.0125), (0.0010, 0.0040), "second", (0.6, 0.8), (0.4, 0.9)), Leg((0.0010, 0.0040), (0.0100, 0), "second", (0.3, 1), (0.1, 1))], -0.0120, 0.0100, closed=False, inside=(0, 1.6, -0.3), chord=0.0013)
        seeds.append(("top", (0.05, -0.3), "second", 0))
    kit.lamp_hole(s, LAMP, 0.092)
    z = np.linspace(-1.86, 1.88, 700)
    s.guide(s.lift("side", np.stack([z, BELT(z)], -1)), chord=0.0010)
    for off in (-0.042, 0.042):  # where the pressing begins and ends
        part = z[(z > -1.60) & (z < (0.98 if off > 0 else 1.70))]
        s.guide(s.lift("side", np.stack([part, BELT(part) + off], -1)), clear=0.006, chord=0.0014)
    for axle in (FRONT, REAR):
        for r in (ARCH + 0.040, ARCH + 0.050):
            s.guide(s.lift("side", np.array(arc((axle, hub), r, -6, 186))), clear=0.004, chord=0.0009)
    for view, at, token, out in seeds:
        s.seed(view, at, token, out)
    return s, s.build()


def lining(estate: bool) -> Faces:
    s = kit.BodyShell(body(estate).grown(-0.034), chord=0.006, sizes=(0.07, 0.32), **CHART)
    glass = {}
    for name, (line, closed, inside) in windows(s, estate).items():
        glass[name] = s.curve(name, line, [Leg((-0.006, 0), (0.012, 0.024), "cloth", (0.7, -0.7), (1, 0))], -0.006, closed=closed, inside=inside, chord=0.0026)
    back = ((-0.76, 0.34), (-0.84, 0.74), (-1.80, 0.76)) if estate else ((-0.76, 0.34), (-0.84, 0.74), (-1.18, 0.95))
    s.curve("tub", s.tub(glass["screen"], glass["backlight"], 0.026, (0.72, 0.74), (0.69, 0.34), *back), [], 0.0, closed=False, inside=(0, 1.6, -0.3), chord=0.006)
    s.seed("top", (0.05, -0.3), "cloth", inwards=True)
    return s.build()


def fittings(s: kit.BodyShell, estate: bool) -> tuple[Faces, Faces]:
    """What is bolted to the body: (the left side's half, to be mirrored; what stands once)."""
    left, once = Faces(), Faces()
    f = s.field
    plate = "plate3" if estate else "plate2"
    p, n = s.place("front", *LAMP)
    left.extend(kit.headlamp(p - (0, 0, 0.020), (0.0, 0.0, 1.0), 0.092))
    p, n = s.place("front", 0.630, 0.515)
    left.extend(kit.small_lamp(p, unit(n + (0, 0, 0.6)), 0.023, "amber", (1.6, 1.0), segments=16))
    # Tail lamps: upright glasses at the wings' ends, a small amber one under each.
    p, n = s.place("rear", 0.655, 0.705)
    left.extend(kit.small_lamp(p, unit(n + (0, 0, -1.2)), 0.034, "tail", (1.0, 2.2), stand=0.030, segments=18))
    # The flank's bright line runs level from the lamp and drops in one step behind the front door.
    line = flowing([(1.88, 0.768), (1.0, 0.764), (0.15, 0.752), (-0.20, 0.728), (-0.52, 0.690), (-0.88, 0.728), (-1.30, 0.752), (-1.93, 0.748)])
    left.extend(kit.flank_line(s, line, (0.662, -0.2800, -0.951 if not estate else -0.957), 0.020, 0.0075, tips=(0.16, 0.16)))
    for z in (-0.165, -0.885):
        p, n = s.place("side", z, 0.855)
        left.extend(kit.door_handle(p, n, (0, 0, 1)))
    left.extend(kit.hinges(s, 0.660, (0.42, 0.80)))
    once.extend(kit.wipers(s, (0.430, 1.030), (0.245, 1.094), (0.010, 1.098)))
    once.extend(kit.wipers(s, (-0.080, 1.032), (-0.270, 1.094), (-0.500, 1.090)))
    left.extend(kit.quarter_light(s, (0.290, 1.005), (0.245, 1.408)))
    for z in (-0.165, -0.885):
        p, n = s.place("side", z, 0.812)
        left.extend(kit.lock(p, n))
    # Grille: upright bars across the whole mouth and one level one before them.
    for x in np.linspace(0.0, 0.363, 9):
        q = s.lift("front", [(x, 0.504), (x, 0.662)])
        q[:, 2] = q[:, 2].min() - 0.016
        bar = kit.swept(q, (0, 0, 1), (1, 0, 0), [(-0.012, 0.0062), (0.0015, 0.0058), (0.0058, 0.0032), (0.0070, 0.0), (0.0058, -0.0032), (0.0015, -0.0058), (-0.012, -0.0062)][::-1], "chrome", caps=False)
        (once if x == 0 else left).extend(bar)
    x = 0.402 * np.sin(np.linspace(-1, 1, 15) * np.pi / 2)
    bar = s.lift("front", np.stack([np.abs(x), np.full_like(x, 0.582)], -1))
    bar[:, 0], bar[:, 2] = x, bar[:, 2] - 0.006
    once.extend(kit.swept(bar, (0, 0, 1), (0, 1, 0), [(-0.012, -0.0125), (0.003, -0.0118), (0.0082, -0.0075), (0.0098, 0.0), (0.0082, 0.0075), (0.003, 0.0118), (-0.012, 0.0125)], "chrome", caps=False))
    once.extend(kit.plate([(-0.455, 0.440, 2.005), (0.455, 0.440, 2.005), (0.455, 0.700, 2.005), (-0.455, 0.700, 2.005)], "radiator", (0, 0, 1), (0.0, 0.0, 1.0, 1.0)))
    z = np.concatenate([np.linspace(2.030, 1.985, 6), np.linspace(1.95, 1.130, 22)])
    crown = s.lift("top", np.stack([np.zeros_like(z), z], -1))
    once.extend(kit.spear(crown, f.normal(crown), 0.028, 0.0130, tail=0.30))
    p, n = s.place("front", 0.0, 0.742)
    once.extend(kit.badge(p, n))
    for ahead, y, off, reach in ((True, 0.400, 0.062, 1.770), (False, 0.415, 0.060, -1.700)):
        blade, path = kit.bumper(s, ahead, y, off, reach, height=0.100)
        once.extend(blade)
        sign = 1 if ahead else -1
        at = np.array([np.interp(0.34, path[:, 0], path[:, k]) for k in range(3)])
        left.extend(kit.overrider(at + (0, 0.002, sign * 0.010), sign))
        left.extend(kit.rod([at + (0.05, -0.01, 0), at + (0.03, -0.02, -sign * 0.18)], 0.015, "black", 5, caps=False))
        if ahead:
            once.extend(kit.on_bumper(path, y, plate))
    p, n = s.place("rear", 0.0, 0.660)
    once.extend(kit.lens_plate(p + n * 0.012, n, (0, 1, 0), plate))
    p, n = s.place("rear", 0.0, 0.752)
    once.extend(kit.plate_lamp(p, n))
    p, n = s.place("rear", 0.0, 0.900 if estate else 0.590)
    once.extend(kit.door_handle(p, n, (1, 0, 0), length=0.10))
    once.extend(kit.tail_pipe((-0.40, 0.222, -1.60), (-0.40, 0.212, -2.085), 0.017))
    once.extend(kit.mirror(s, 0.52, 0.960))
    p, n = s.place("near", 0.700, 0.850, -1.560)
    once.extend(kit.filler_cap(p * (-1, 1, 1), n * (-1, 1, 1)))
    if estate:
        for y in (0.860, 1.180):  # the tailgate hangs on its left side
            p, n = s.place("rear", 0.572 - 0.10 * (y - 0.56), y)
            once.extend(kit.lid_hinge(p, n, np.cross(n, (0, 1.0, 0))))
    pan = [(-0.68, -1.60), (-0.46, -1.95), (0.46, -1.95), (0.68, -1.60), (0.69, 1.62), (0.46, 1.92), (-0.46, 1.92), (-0.69, 1.62)]
    for y, way in ((0.273, -1), (0.276, 1)):
        once.extend(kit.sheet([(x, y, z) for x, z in pan], "black", (0, way, 0)))
    for z in (FRONT, REAR):
        left.extend(kit.wheel_well(0.41, 0.778, AXLE + 0.012, z, 0.402, segments=16))
    if estate:  # a drip rail over the doors only: the car is one colour
        rail = s.path(("side", 0.180, 1.462), ("side", -0.4, 1.468), ("side", -1.2, 1.462), ("side", -1.70, 1.440))
        left.extend(s.strip(s.curve("rail", rail, kit.moulding(0.014, 0.010, "paint"), 0, closed=False, cuts=False, inside=(0, 1.6, -0.5), chord=0.003)))
    return left, once


def cabin(estate: bool) -> tuple[Faces, Faces]:
    left, once = Faces(), Faces()
    back = -1.12
    once.extend(kit.sheet([(-0.66, 0.330, back), (-0.66, 0.330, 0.72), (0.66, 0.330, 0.72), (0.66, 0.330, back)], "mat", (0, 1, 0)))
    once.extend(kit.sheet([(-0.64, 0.330, 0.715), (0.64, 0.330, 0.715), (0.60, 0.84, 0.740), (-0.60, 0.84, 0.740)], "black", (0, 0, -1)))
    once.extend(kit.dashboard(0.575, 0.700, 0.990, 0.185, 0.165, 0.47, 0.33))
    once.extend(kit.inside_mirror((0.0, 1.372, 0.440)))
    left.extend(kit.sun_visor((0.225, 1.420, 0.350), 0.29))
    once.extend(kit.steering_wheel((0.33, 0.935, 0.420), (0, 0.50, -0.86), 0.205))
    # A bench in front, a bench behind.
    for z in (0.090, -0.720):
        once.extend(kit.cushion((0, 0.515, z), (1.22, 0.18, 0.50), "seat", 0.025))
        once.extend(kit.cushion((0, 0.830, z - 0.290), (1.16 if z > 0 or estate else 1.02, 0.12, 0.58), "seat", 0.030, kit.pitched(75)))
    if estate:
        once.extend(kit.sheet([(-0.60, 0.735, -1.06), (0.60, 0.735, -1.06), (0.56, 0.735, -1.93), (-0.56, 0.735, -1.93)], "wood", (0, 1, 0)))
    else:
        once.extend(kit.sheet([(-0.50, 0.995, -1.03), (0.50, 0.995, -1.03), (0.42, 1.000, -1.32), (-0.42, 1.000, -1.32)], "cloth", (0, 1, 0)))
    return left, once


def build(estate: bool) -> None:
    shell, half = skin(estate)
    left, once = fittings(shell, estate)
    inside, furniture = cabin(estate)
    half.extend(left).extend(lining(estate)).extend(inside)
    whole = Faces().extend(half).extend(half.mirrored()).extend(once).extend(furniture)
    wheel = kit.wheel(RADIUS, 0.152, RIM)
    lids = [((0.0, 1.500), (0.690, 0.385), 0.046, 3.6, ((2, 0.020, 0.7), (5, 0.026, 1.3), (7, 0.018, 0.2), (11, 0.010, 1.1)))]
    if estate:
        lids.append(((0.0, -0.760), (0.575, 1.090), 0.075, 4.4, ((3, 0.012, 1.9), (5, 0.012, 1.0), (9, 0.010, 0.4))))
    else:
        lids += [((0.0, -0.360), (0.575, 0.690), 0.075, 3.6, ((3, 0.016, 1.9), (5, 0.012, 1.0), (9, 0.010, 0.4))), ((0.0, -1.800), (0.640, 0.215), 0.038, 3.4, ((2, 0.03, 0.2), (5, 0.03, 1.4), (8, 0.02, 0.6)))]
    skis = ((-0.30, 2.05, "blueLacquer", 0.008), (-0.21, 2.05, "blueLacquer", -0.010), (0.16, 2.00, "hickory", 0.010), (0.25, 2.00, "hickory", -0.006))
    kit.states(__file__, "FamilyEstate" if estate else "FamilySaloon", whole, kit.set_of_wheels((FRONT, REAR), (TRACK, TRACK), AXLE, wheel), wheel, kit.night_of_snow(body(estate), {**CHART, "sizes": (0.025, 0.100), "chord": 0.0024}, shell, *lids),
        lambda b, paint: kit.ski_rack(b, shell, paint, (0.02, -0.80), 1.490, 0.66, skis), first=("Fawn", "Night", "Ivory") if estate else ("Reed", "Dove", "Wine"))


if __name__ == "__main__":
    for tail in (False, True):
        build(tail)
