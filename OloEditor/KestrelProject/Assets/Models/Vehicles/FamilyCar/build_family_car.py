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

FRONT, REAR = 1.32, -1.24  # the axles
RADIUS, RIM, TRACK = 0.320, 0.198, 0.690
AXLE = RADIUS - kit.SUNK
LAMP = (0.590, 0.700)
CHORD = 0.0046
CHART = dict(axis=(-1.42, 1.38), height=0.52, radius=0.66)


def body(estate: bool) -> Field:
    hull = Solid(
        top=Spline((-2.15, 0.88), (-1.6, 0.955), (-1.0, 0.985), (0.0, 0.995), (0.9, 0.985), (1.4, 0.955), (1.8, 0.900), (2.15, 0.835)), waist=flat(0.60), base=flat(-0.1),
        half=Spline((-2.15, 0.660), (-1.1, 0.735), (0.0, 0.760), (1.1, 0.740), (2.15, 0.655)), front=Spline((0.2, 1.98), (0.45, 2.060), (0.68, 2.080), (0.95, 1.940)), back=Spline((0.2, -2.00), (0.5, -2.105), (0.75, -2.100), (1.0, -1.940)),
        side=3.4, up=2.6, down=2.8, nose=4.4, tail=4.6, tuck=0.05)
    wing = Solid(
        top=Spline((-0.4, 0.70), (0.4, 0.830), (1.1, 0.885), (1.7, 0.875), (2.1, 0.830)), waist=flat(0.58), base=flat(-0.1), half=Spline((-0.4, 0.17), (0.5, 0.195), (1.3, 0.210), (2.1, 0.200)), front=Spline((0.2, 1.97), (0.6, 2.085), (0.8, 2.085), (0.95, 1.960)), back=flat(-0.95),
        middle=1.2, centre=0.580, side=2.5, up=2.4, down=2.8, nose=4.0, tail=2.6, blend=0.32)
    hip = Solid(
        top=Spline((-2.15, 0.835), (-1.7, 0.880), (-1.1, 0.875), (-0.4, 0.810), (0.3, 0.70)), waist=flat(0.58), base=flat(-0.1), half=Spline((-2.15, 0.190), (-1.2, 0.205), (0.3, 0.17)), front=flat(0.85), back=Spline((0.2, -2.00), (0.55, -2.120), (0.85, -2.120), (1.0, -2.010)),
        middle=-1.2, centre=0.590, side=2.5, up=2.4, down=2.8, nose=2.6, tail=4.4, blend=0.32)
    pod = Solid(top=flat(LAMP[1] + 0.120), waist=flat(LAMP[1]), base=flat(LAMP[1] - 0.120), half=flat(0.120), front=flat(2.095), back=flat(1.0), middle=1.6, centre=LAMP[0], side=2.0, up=2.0, down=2.0, nose=10.0, tail=2.0, blend=0.11)
    if estate:
        cabin = Solid(
            top=Spline((-2.05, 1.475), (-1.3, 1.520), (-0.4, 1.535), (0.2, 1.518), (0.8, 1.440)), waist=flat(0.82), base=flat(0.1), half=Spline((-2.05, 0.645), (-1.2, 0.680), (-0.2, 0.690), (0.8, 0.655)),
            front=Spline((0.9, 0.985), (1.0, 0.915), (1.42, 0.590), (1.53, 0.500)), back=Spline((0.9, -2.080), (1.0, -2.065), (1.25, -2.000), (1.42, -1.930), (1.53, -1.880)), middle=-0.6, side=3.8, up=4.2, nose=5.4, tail=7.5, taper=0.10, blend=0.18)
    else:
        cabin = Solid(
            top=Spline((-1.45, 1.40), (-0.9, 1.495), (-0.3, 1.530), (0.2, 1.518), (0.8, 1.440)), waist=flat(0.82), base=flat(0.1), half=Spline((-1.45, 0.620), (-0.2, 0.690), (0.8, 0.655)),
            front=Spline((0.9, 0.985), (1.0, 0.915), (1.42, 0.590), (1.53, 0.500)), back=Spline((0.9, -1.500), (1.0, -1.440), (1.42, -1.130), (1.53, -1.030)), middle=-0.3, side=3.2, up=3.6, nose=5.2, tail=4.8, taper=0.12, blend=0.20)

    def flare(p):
        out = 0
        for z in (FRONT, REAR):
            away = np.hypot(p[:, 2] - z, p[:, 1] - 0.315) - 0.372
            out = out + 0.009 * np.exp(-((away / 0.060) ** 2)) * (np.abs(p[:, 0]) > 0.5) * np.clip((p[:, 1] - 0.26) / 0.2, 0, 1) ** 2
        return out

    return Field(hull, wing, hip, pod, cabin, features=[flare])


def windows(s: kit.BodyShell, estate: bool) -> dict:
    out = {
        "front glass": (s.side([(0.490, 1.000, 0.03), (-0.205, 0.990, 0.03), (-0.200, 1.385, 0.04), (0.125, 1.392, 0.09)]), True, None),
        "screen": (s.pane("front", 1.035, 1.402, 0.570, 0.455, 0.075, (0.016, 0.026)), False, (0, 1.22, 0.7)),
    }
    if estate:
        out["rear glass"] = (s.side([(-0.360, 0.990, 0.03), (-1.010, 0.995, 0.06), (-0.960, 1.385, 0.05), (-0.360, 1.388, 0.04)]), True, None)
        out["load glass"] = (s.side([(-1.115, 0.997, 0.05), (-1.720, 1.003, 0.07), (-1.630, 1.372, 0.08), (-1.070, 1.385, 0.05)]), True, None)
        out["backlight"] = (s.pane("rear", 1.045, 1.345, 0.480, 0.420, 0.070, (0.010, 0.022)), False, (0, 1.2, -2.0))
    else:
        out["rear glass"] = (s.side([(-0.360, 0.990, 0.03), (-0.945, 1.000, 0.05), (-0.775, 1.350, 0.10), (-0.360, 1.385, 0.04)]), True, None)
        out["backlight"] = (s.pane("rear", 1.060, 1.362, 0.530, 0.420, 0.100, (0.010, 0.028)), False, (0, 1.2, -1.2))
    return out


def skin(estate: bool) -> tuple[kit.BodyShell, Faces]:
    s = kit.BodyShell(body(estate), chord=CHORD * (1.25 if estate else 1.0), sizes=(0.038, 0.30), turn=0.50, **CHART)
    r = 0.358
    line = [(FRONT + r + 0.030, 0.275), *arc((FRONT, 0.315), r, -5, 185), (FRONT - r - 0.01, 0.240, 0.05), (REAR + r + 0.01, 0.240, 0.05), (REAR + 0.330, 0.480, 0.14), (REAR + 0.150, 0.625, 0.20), (REAR - 0.170, 0.622, 0.20), (REAR - 0.340, 0.470, 0.14), (REAR - r - 0.005, 0.285, 0.05), (REAR - r - 0.060, 0.285)]
    low = s.side(line, closed=False)
    rear, front = s.ends
    nose = s.lift("around", [(x, 0.275) for x in np.linspace(front, s.around(low[0]), 160)[:-1]])
    stern = s.lift("around", [(x, 0.285) for x in np.linspace(s.around(low[-1]), rear, 160)[1:]])
    s.curve("lower edge", np.concatenate([nose, low, stern]), kit.LIP, 0.0, closed=False, inside=(0.5, 0.05, 0), chord=0.0070)
    s.curve("front door", s.side([(0.605, 0.300, 0.07), (-0.258, 0.300, 0.05), (-0.258, 1.430, 0.05), (0.150, 1.438, 0.12), (0.605, 0.960, 0.10)]), kit.GAP, *kit.GAP_AT, chord=0.0045)
    if estate:
        rear_door = [(-0.303, 0.300, 0.05), (-0.775, 0.300, 0.08), (-0.945, 0.620, 0.35), (-1.065, 0.960, 0.30), (-1.012, 1.428, 0.06), (-0.303, 1.430, 0.05)]
    else:
        rear_door = [(-0.303, 0.300, 0.05), (-0.775, 0.300, 0.08), (-0.945, 0.620, 0.35), (-1.010, 0.980, 0.12), (-0.800, 1.396, 0.11), (-0.303, 1.430, 0.05)]
    s.curve("rear door", s.side(rear_door), kit.GAP, *kit.GAP_AT, chord=0.0045)
    glass = {name: s.curve(name, line, kit.SEAL, *kit.SEAL_AT, closed=closed, inside=inside, chord=0.0030) for name, (line, closed, inside) in windows(s, estate).items()}
    s.curve("bonnet", s.lift("near", flowing([(0, 0.845, 2.02), (0.24, 0.848, 2.00), (0.385, 0.865, 1.90), (0.44, 0.895, 1.60), (0.475, 0.935, 1.25), (0.445, 0.965, 1.13), (0.24, 0.985, 1.105), (0, 0.990, 1.105)])), kit.GAP, *kit.GAP_AT, closed=False, inside=(0, 0.95, 1.5), chord=0.0030)
    if estate:
        s.curve("tailgate", s.pane("rear", 0.560, 1.408, 0.560, 0.445, 0.080, (0.004, 0.022)), kit.GAP, *kit.GAP_AT, closed=False, inside=(0, 1.0, -2.1), chord=0.0032)
    else:
        s.curve("boot", s.lift("near", flowing([(0, 0.955, -1.62), (0.28, 0.952, -1.62), (0.44, 0.935, -1.67), (0.49, 0.890, -1.85), (0.50, 0.790, -2.04), (0.47, 0.610, -2.11), (0.34, 0.545, -2.12), (0, 0.540, -2.12)])), kit.GAP, *kit.GAP_AT, closed=False, inside=(0, 0.8, -2.0), chord=0.0030)
    s.curve("mouth", s.pane("front", 0.500, 0.662, 0.395, 0.425, 0.060, (-0.006, 0.010)), [Leg((-0.018, 0), (-0.010, 0.010), "chrome", (-1, 0.4), (-0.3, 1)), Leg((-0.010, 0.010), (0.002, 0.008), "chrome", (-0.3, 1), (0.7, 0.7)), Leg((0.002, 0.008), (0.006, -0.09), "gap")], -0.018, closed=False, inside=(0, 0.58, 2.05), chord=0.0013)
    seeds = [("side", (0.75, 0.75), "paint", 0), ("side", (0.0, 0.6), "paint", 0), ("side", (-0.6, 0.6), "paint", 0), ("top", (0.05, 1.5), "paint", 0), ("rear", (0.05, 0.75), "paint", 0),
        ("side", (0.0, 1.2), "glass", kit.GLASS_IN), ("side", (-0.6, 1.2), "glass", kit.GLASS_IN), ("front", (0.05, 1.22), "glass", kit.GLASS_IN), ("rear", (0.05, 1.22), "glass", kit.GLASS_IN)]
    if estate:
        seeds.append(("side", (-1.4, 1.2), "glass", kit.GLASS_IN))
    else:
        rail = s.beside(glass["screen"], glass["backlight"], 0.032, 0.752)
        s.curve("drip rail", rail, [Leg((-0.008, 0), (-0.003, 0.009), "paint", (-1, 0.5), (-0.3, 1)), Leg((-0.003, 0.009), (0.005, 0), "second", (0.2, 1), (0.8, 0.8))], -0.008, 0.005, closed=False, inside=(0, 1.6, -0.3), chord=0.0045)
        seeds.append(("top", (0.05, -0.3), "second", 0))
    for view, at, token, out in seeds:
        s.seed(view, at, token, out)
    return s, s.build()


def lining(estate: bool) -> Faces:
    s = kit.BodyShell(body(estate).grown(-0.034), chord=0.016, sizes=(0.12, 0.5), **CHART)
    glass = {}
    for name, (line, closed, inside) in windows(s, estate).items():
        glass[name] = s.curve(name, line, [Leg((-0.004, 0), (0.012, 0.026), "cloth", (0.7, -0.7), (1, 0))], -0.004, closed=closed, inside=inside, chord=0.009)
    back = ((-0.80, 0.34), (-0.86, 0.72), (-1.80, 0.72)) if estate else ((-0.80, 0.34), (-0.86, 0.72), (-1.16, 0.94))
    s.curve("tub", s.tub(glass["screen"], glass["backlight"], 0.028, (0.70, 0.74), (0.68, 0.34), *back), [], 0.0, closed=False, inside=(0, 1.6, -0.3), chord=0.006)
    s.seed("top", (0.05, -0.3), "cloth", inwards=True)
    return s.build()


def fittings(s: kit.BodyShell, estate: bool) -> tuple[Faces, Faces]:
    """What is bolted to the body: (the left side's half, to be mirrored; what stands once)."""
    left, once = Faces(), Faces()
    f = s.field
    plate = "plate3" if estate else "plate2"
    p, n = s.place("front", *LAMP)
    left.extend(kit.headlamp(p + (0, 0, 0.001), (0.02, 0.0, 1.0), 0.088))
    p, n = s.place("front", 0.600, 0.520)
    left.extend(kit.small_lamp(p, unit(n + (0, 0, 0.6)), 0.024, "amber", (1.7, 1.0)))
    # Tail lamps: upright glasses at the wings' ends, a small amber one under each.
    p, n = s.place("rear", 0.630, 0.700)
    left.extend(kit.small_lamp(p, unit(n + (0, 0, -1.2)), 0.034, "tail", (1.0, 2.3), stand=0.030, segments=14))
    # The flank's bright line runs level from the lamp and drops in one step behind the front door.
    line = flowing([(1.92, 0.760), (1.0, 0.752), (0.10, 0.735), (-0.28, 0.690), (-0.62, 0.640), (-1.10, 0.700), (-1.95, 0.715)])
    left.extend(kit.flank_line(s, line, (0.605, -0.2805, -0.978 if not estate else -0.985), 0.020, 0.007))
    for z in (-0.165, -0.885):
        p, n = s.place("side", z, 0.855)
        left.extend(kit.door_handle(p, n, (0, 0, 1)))
    left.extend(kit.hinges(s, 0.632, (0.42, 0.84)))
    left.extend(kit.wipers(s, (0.12, 1.012), (0.255, 1.056), (0.495, 1.070)))
    # Grille: upright bars across the whole mouth and one level one before them.
    for x in np.linspace(0.0, 0.392, 8):
        q = s.lift("front", [(x, 0.505), (x, 0.655)])
        q[:, 2] = q[:, 2].min() - 0.016
        bar = kit.swept(q, (0, 0, 1), (1, 0, 0), [(-0.012, 0.0065), (0.006, 0.0045), (0.006, -0.0045), (-0.012, -0.0065)][::-1], "chrome", caps=False)
        (once if x == 0 else left).extend(bar)
    x = np.linspace(-0.432, 0.432, 9)
    bar = s.lift("front", np.stack([np.abs(x), np.full_like(x, 0.582)], -1))
    bar[:, 0], bar[:, 2] = x, bar[:, 2] - 0.006
    once.extend(kit.swept(bar, (0, 0, 1), (0, 1, 0), [(-0.012, -0.013), (0.008, -0.010), (0.008, 0.010), (-0.012, 0.013)], "chrome", caps=False))
    once.extend(kit.plate([(-0.56, 0.390, 1.950), (0.56, 0.390, 1.950), (0.50, 0.700, 1.950), (-0.50, 0.700, 1.950)], "radiator", (0, 0, 1), (0.0, 0.1, 1.0, 0.5)))
    z = np.linspace(1.99, 1.145, 8)
    crown = s.lift("top", np.stack([np.zeros_like(z), z], -1))
    once.extend(kit.swept(crown, (1, 0, 0), f.normal(crown), [(0.010, 0), (0.007, 0.010), (-0.007, 0.010), (-0.010, 0)], "chrome"))
    for ahead, y, off, reach in ((True, 0.400, 0.062, 1.74), (False, 0.415, 0.060, -1.70)):
        blade, path = kit.bumper(s, ahead, y, off, reach, count=10, height=0.105)
        once.extend(blade)
        sign = 1 if ahead else -1
        at = np.array([np.interp(0.34, path[:, 0], path[:, k]) for k in range(3)])
        left.extend(kit.overrider(at + (0, 0.004, sign * 0.012)))
        left.extend(kit.rod([at + (0.05, -0.01, 0), at + (0.03, -0.02, -sign * 0.18)], 0.015, "black", 5, caps=False))
        if ahead:
            once.extend(kit.on_bumper(path, y, plate))
    p, n = s.place("rear", 0.0, 0.660)
    once.extend(kit.lens_plate(p + n * 0.012, n, (0, 1, 0), plate))
    p, n = s.place("rear", 0.0, 0.752)
    once.extend(kit.plate_lamp(p, n))
    p, n = s.place("rear", 0.0, 0.900 if estate else 0.590)
    once.extend(kit.door_handle(p, n, (1, 0, 0), length=0.10))
    once.extend(kit.rod([(-0.40, 0.225, -1.60), (-0.40, 0.215, -2.10)], 0.022, "steel", 9))
    once.extend(kit.mirror(s, 0.47, 0.965))
    pan = [(-0.68, -1.60), (-0.46, -1.95), (0.46, -1.95), (0.68, -1.60), (0.69, 1.62), (0.46, 1.92), (-0.46, 1.92), (-0.69, 1.62)]
    for y, way in ((0.273, -1), (0.276, 1)):
        once.extend(kit.sheet([(x, y, z) for x, z in pan], "black", (0, way, 0)))
    for z in (FRONT, REAR):
        left.extend(kit.wheel_well(0.40, 0.76, AXLE, z, 0.385))
    if estate:  # a drip rail over the doors only: the car is one colour
        rail = s.path(("side", 0.180, 1.462), ("side", -0.4, 1.468), ("side", -1.2, 1.462), ("side", -1.70, 1.440))
        left.extend(s.strip(s.curve("rail", rail, kit.moulding(0.014, 0.010, "paint"), 0, closed=False, cuts=False, inside=(0, 1.6, -0.5), chord=0.003)))
    return left, once


def cabin(estate: bool) -> tuple[Faces, Faces]:
    left, once = Faces(), Faces()
    back = -1.12
    once.extend(kit.sheet([(-0.66, 0.330, back), (-0.66, 0.330, 0.72), (0.66, 0.330, 0.72), (0.66, 0.330, back)], "mat", (0, 1, 0)))
    once.extend(kit.sheet([(-0.64, 0.330, 0.715), (0.64, 0.330, 0.715), (0.60, 0.84, 0.740), (-0.60, 0.84, 0.740)], "black", (0, 0, -1)))
    once.extend(kit.dashboard(0.560, 0.660, 0.965, 0.180, 0.165, 0.44, 0.33))
    once.extend(kit.steering_wheel((0.33, 0.880, 0.400), (0, 0.50, -0.86), 0.205))
    # A bench in front, a bench behind.
    for z in (0.090, -0.720):
        once.extend(kit.cushion((0, 0.500, z), (1.22, 0.18, 0.50), "seat", 0.025))
        once.extend(kit.cushion((0, 0.790, z - 0.285), (1.16 if z > 0 or estate else 1.02, 0.12, 0.58), "seat", 0.030, kit.pitched(75)))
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
    wheel = kit.wheel(RADIUS, 0.150, RIM, segments=22)
    lids = [((0.0, 1.560), (0.680, 0.420), 0.055, 3.8, ((2, 0.020, 0.7), (5, 0.026, 1.3), (7, 0.018, 0.2), (11, 0.010, 1.1)))]
    if estate:
        lids.append(((0.0, -0.760), (0.560, 1.060), 0.090, 4.2, ((3, 0.012, 1.9), (5, 0.012, 1.0), (9, 0.010, 0.4))))
    else:
        lids += [((0.0, -0.360), (0.560, 0.640), 0.090, 3.4, ((3, 0.016, 1.9), (5, 0.012, 1.0), (9, 0.010, 0.4))), ((0.0, -1.800), (0.610, 0.185), 0.055, 3.4, ((2, 0.03, 0.2), (5, 0.03, 1.4), (8, 0.02, 0.6)))]
    skis = ((-0.30, 2.05, "blueLacquer", 0.008), (-0.21, 2.05, "blueLacquer", -0.010), (0.16, 2.00, "hickory", 0.010), (0.25, 2.00, "hickory", -0.006))
    kit.states(__file__, "FamilyEstate" if estate else "FamilySaloon", whole, kit.set_of_wheels((FRONT, REAR), (TRACK, TRACK), AXLE, wheel), wheel, kit.snow_caps(body(estate), CHART, *lids),
        lambda b, paint: kit.ski_rack(b, shell, paint, (0.02, -0.80), 1.475, 0.66, skis), first=("Fawn", "Night", "Ivory") if estate else ("Reed", "Dove", "Wine"))


if __name__ == "__main__":
    for tail in (False, True):
        build(tail)
