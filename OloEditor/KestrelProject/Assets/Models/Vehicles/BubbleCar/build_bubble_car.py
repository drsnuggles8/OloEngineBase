"""KESTREL bubble car of the 1950s: two seats, an engine behind them, the smallest thing with a roof.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_bubble_car.py

An invented body in the period's proportions; README.md beside this file says what makes it its own shape. It drives to +Z.
"""

import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_vehicle_kit as kit  # noqa: E402
from kestrel_shell import Faces, Field, Leg, Solid, Spline, arc, flat, flowing, unit  # noqa: E402

FRONT, REAR = 0.795, -0.785  # the axles
RADIUS, RIM, TRACK_FRONT, TRACK_REAR = 0.238, 0.140, 0.580, 0.560
AXLE = RADIUS - kit.SUNK
ARCH = 0.274
HUB = AXLE + 0.016  # the arches' middle: a little more air above the tyre than before it
LAMP = (0.432, 0.602)
CHORD, TURN = 0.0011, 0.235
CHART = dict(axis=(-0.58, 0.58), height=0.46, radius=0.62)
NOSE = Spline((0.12, 1.150), (0.32, 1.205), (0.50, 1.222), (0.64, 1.200), (0.80, 1.095))  # both wings and the front between them, from the side
BELT = Spline((-1.2, 0.728), (-0.6, 0.764), (0.0, 0.776), (0.5, 0.774), (1.15, 0.738))  # the pressed line under the windows


def body() -> Field:
    tub = Solid(  # doors and flanks
        top=Spline((-1.25, 0.735), (-0.8, 0.850), (0.0, 0.900), (0.7, 0.860), (1.25, 0.720)), waist=flat(0.46), base=flat(-0.15), half=Spline((-1.25, 0.520), (-0.5, 0.612), (0.2, 0.618), (0.7, 0.585), (1.25, 0.505)),
        front=NOSE, back=Spline((0.12, -1.165), (0.36, -1.232), (0.58, -1.240), (0.74, -1.190), (0.90, -1.060)),
        side=4.2, up=3.2, down=3.0, nose=5.0, tail=4.6, tuck=0.04)
    egg = Solid(  # one bow from the front over the roof to the engine
        top=Spline((-1.2, 1.265), (-0.7, 1.318), (-0.15, 1.342), (0.35, 1.330), (0.9, 1.255)), waist=flat(0.72), base=flat(0.0), half=Spline((-1.2, 0.500), (-0.5, 0.585), (0.2, 0.590), (0.8, 0.540), (1.2, 0.480)),
        front=Spline((0.55, 1.175), (0.70, 1.115), (0.86, 0.985), (1.02, 0.835), (1.18, 0.665), (1.32, 0.480)), back=Spline((0.55, -1.215), (0.76, -1.165), (0.92, -1.060), (1.08, -0.925), (1.22, -0.780), (1.34, -0.610)),
        side=3.8, up=3.6, nose=4.2, tail=4.0, taper=0.130, blend=0.070)
    wing = Solid(
        top=Spline((0.0, 0.500), (0.4, 0.612), (0.80, 0.660), (1.25, 0.625)), waist=flat(0.42), base=flat(-0.15), half=Spline((0.0, 0.130), (0.5, 0.146), (0.85, 0.152), (1.25, 0.142)), front=NOSE, back=flat(-0.12),
        middle=0.70, centre=0.505, side=3.0, up=2.8, down=3.0, nose=5.5, tail=2.6, blend=0.080)
    hip = Solid(
        top=Spline((-1.25, 0.560), (-1.0, 0.640), (-0.78, 0.660), (-0.4, 0.600), (0.0, 0.480)), waist=flat(0.42), base=flat(-0.15), half=Spline((-1.25, 0.138), (-0.85, 0.150), (0.0, 0.128)), front=flat(0.12), back=Spline((0.12, -1.150), (0.36, -1.215), (0.55, -1.218), (0.72, -1.130)),
        middle=-0.74, centre=0.505, side=3.0, up=2.8, down=3.0, nose=2.5, tail=4.2, blend=0.070)
    pod = Solid(top=flat(LAMP[1] + 0.090), waist=flat(LAMP[1]), base=flat(LAMP[1] - 0.090), half=flat(0.090), front=flat(1.250), back=flat(0.45), middle=0.95, centre=LAMP[0], side=2.0, up=2.0, down=2.0, nose=14.0, tail=2.0, blend=0.050)
    return Field(tub, egg, wing, hip, pod, creases=[
        kit.crest(BELT, 0.0060, 0.036, (-0.98, 0.98), 0.30), kit.arch_band(FRONT, HUB, ARCH + 0.032, 0.0075), kit.arch_band(REAR, HUB, ARCH + 0.032, 0.0075),
    ])


def windows(s: kit.BodyShell) -> dict:
    return {
        "door glass": (s.side([(0.452, 0.842, 0.024), (-0.318, 0.836, 0.036), (-0.272, 1.186, 0.050), (0.158, 1.196, 0.070)]), True, None),
        "quarter": (s.side([(-0.432, 0.836, 0.036), (-0.800, 0.846, 0.070), (-0.655, 1.140, 0.095), (-0.388, 1.184, 0.045)]), True, None),
        "screen": (s.pane("front", 0.858, 1.218, 0.512, 0.396, 0.060, (0.018, 0.024)), False, (0, 1.05, 0.9)),
        "backlight": (s.pane("rear", 0.915, 1.178, 0.405, 0.338, 0.075, (0.012, 0.022)), False, (0, 1.05, -1.0)),
    }


def skin() -> tuple[kit.BodyShell, Faces]:
    s = kit.BodyShell(body(), chord=CHORD, sizes=(0.015, 0.140), turn=TURN, **CHART)
    s.wheels = (FRONT, REAR)
    line = [(FRONT + ARCH + 0.024, 0.222), *arc((FRONT, HUB), ARCH, 1, 183), (FRONT - ARCH - 0.003, 0.192, 0.045), (REAR + ARCH + 0.003, 0.192, 0.045), *arc((REAR, HUB), ARCH, -3, 178), (REAR - ARCH - 0.024, 0.230)]
    low = s.side(line, closed=False)
    rear, front = s.ends
    nose = s.lift("around", [(x, 0.222) for x in np.linspace(front, s.around(low[0]), 180)[:-1]])
    stern = s.lift("around", [(x, 0.230) for x in np.linspace(s.around(low[-1]), rear, 180)[1:]])
    s.curve("lower edge", np.concatenate([nose, low, stern]), kit.EDGE, kit.EDGE_AT, closed=False, inside=(0.5, 0.05, 0), chord=0.0011)
    s.curve("door", s.side([(0.458, 0.250, 0.045), (-0.366, 0.250, 0.060), (-0.374, 0.780, 0.400), (-0.316, 1.232, 0.060), (0.178, 1.240, 0.082), (0.530, 0.812, 0.080)]), kit.GAP, *kit.GAP_AT)
    glass = {name: s.curve(name, line, kit.SEAL, *kit.SEAL_AT, closed=closed, inside=inside, chord=0.0008) for name, (line, closed, inside) in windows(s).items()}
    s.curve("engine lid", s.lift("near", flowing([(0, 0.838, -1.13), (0.21, 0.836, -1.12), (0.335, 0.812, -1.13), (0.388, 0.735, -1.18), (0.396, 0.590, -1.22), (0.360, 0.462, -1.23), (0.22, 0.436, -1.235), (0, 0.434, -1.235)])), kit.GAP, *kit.GAP_AT, closed=False, inside=(0, 0.65, -1.2), chord=0.0006)
    s.curve("front lid", s.lift("near", flowing([(0, 0.532, 1.21), (0.15, 0.534, 1.20), (0.245, 0.562, 1.19), (0.282, 0.635, 1.16), (0.258, 0.715, 1.11), (0.15, 0.752, 1.08), (0, 0.756, 1.08)])), kit.GAP, *kit.GAP_AT, closed=False, inside=(0, 0.64, 1.17), chord=0.0006)
    # A folding roof of cloth over a third of the car, in a rubber rim.
    top = s.path(("top", 0, 0.300), ("top", 0.300, 0.285, 0.060), ("top", 0.295, -0.500, 0.060), ("top", 0, -0.520))
    s.curve("folding roof", top, [Leg((-0.0090, 0), (-0.0070, 0.0070), "rubber", (-1, 0.3), (-0.7, 0.7)), Leg((-0.0070, 0.0070), (0.0, 0.0100), "rubber", (-0.7, 0.7), (0.1, 1)), Leg((0.0, 0.0100), (0.0080, 0.0050), "rubber", (0.1, 1), (0.8, 0.6))], -0.0090, 0.0080, closed=False, inside=(0, 1.4, -0.1), chord=0.0007, longest=0.05)
    rail = s.beside(glass["screen"], glass["backlight"], 0.032, 0.710)
    s.curve("drip rail", rail, [Leg((-0.0110, 0), (-0.0096, 0.0028), "gap", (-1, 0.4), (-1, 0.2)), Leg((-0.0096, 0.0028), (-0.0086, 0.0100), "chrome", (-1, 0.1), (-0.8, 0.6)), Leg((-0.0086, 0.0100), (-0.0045, 0.0114), "chrome", (-0.6, 0.8), (0.3, 1)), Leg((-0.0045, 0.0114), (0.0010, 0.0038), "second", (0.6, 0.8), (0.4, 0.9)), Leg((0.0010, 0.0038), (0.0092, 0), "second", (0.3, 1), (0.1, 1))], -0.0110, 0.0092, closed=False, inside=(0, 1.45, -0.1), chord=0.0010)
    kit.lamp_hole(s, LAMP, 0.071)
    z = np.linspace(-0.97, 0.97, 420)
    s.guide(s.lift("side", np.stack([z, BELT(z)], -1)), chord=0.0009)
    for off in (-0.036, 0.036):  # where the pressing begins and ends
        part = z[(z > -0.86) & (z < 0.86)]
        s.guide(s.lift("side", np.stack([part, BELT(part) + off], -1)), clear=0.006, chord=0.0012)
    for axle, start, stop in ((FRONT, 5, 184), (REAR, -4, 175)):  # the aprons end higher than the sill
        for r in (ARCH + 0.032, ARCH + 0.042):
            s.guide(s.lift("side", np.array(arc((axle, HUB), r, start, stop))), clear=0.005, chord=0.0007)
    for view, at, token, out in (
        ("side", (0.55, 0.60), "paint", 0), ("side", (0.0, 0.5), "paint", 0), ("front", (0.05, 0.64), "paint", 0), ("rear", (0.05, 0.66), "paint", 0), ("top", (0.35, -0.1), "second", 0), ("top", (0.05, -0.1), "cloth", 0.005),
        ("side", (0.0, 1.0), "glass", kit.GLASS_IN), ("side", (-0.6, 1.0), "glass", kit.GLASS_IN), ("front", (0.05, 1.05), "glass", kit.GLASS_IN), ("rear", (0.05, 1.05), "glass", kit.GLASS_IN),
    ):
        s.seed(view, at, token, out)
    return s, s.build()


def lining() -> Faces:
    s = kit.BodyShell(body().grown(-0.032), chord=0.006, sizes=(0.06, 0.28), **CHART)
    glass = {}
    for name, (line, closed, inside) in windows(s).items():
        glass[name] = s.curve(name, line, [Leg((-0.006, 0), (0.012, 0.022), "cloth", (0.7, -0.7), (1, 0))], -0.006, closed=closed, inside=inside, chord=0.0020)
    s.curve("tub", s.tub(glass["screen"], glass["backlight"], 0.024, (0.66, 0.72), (0.53, 0.30), (-0.44, 0.30), (-0.52, 0.64)), [], 0.0, closed=False, inside=(0, 1.5, -0.1), chord=0.004)
    s.seed("top", (0.05, -0.1), "cloth", inwards=True)
    return s.build()


def fittings(s: kit.BodyShell) -> tuple[Faces, Faces]:
    """What is bolted to the body: (the left side's half, to be mirrored; what stands once)."""
    left, once = Faces(), Faces()
    f = s.field
    p, n = s.place("front", *LAMP)
    left.extend(kit.headlamp(p - (0, 0, 0.016), (0.0, 0.0, 1.0), 0.071, stand=0.015))
    p, n = s.place("front", 0.520, 0.452)
    left.extend(kit.small_lamp(p, unit(n + (0, 0, 0.6)), 0.020, "amber", (1.3, 1.0), segments=16))
    p, n = s.place("rear", 0.500, 0.545)
    left.extend(kit.small_lamp(p, unit(n + (0, 0, -0.8)), 0.030, "tail", (1.0, 1.35), stand=0.026, segments=18))
    # A bright line between the headlamps: up in the middle, over the lid's lower edge.
    x = np.linspace(-0.318, 0.318, 23)
    line = s.lift("front", np.stack([np.abs(x), np.full_like(x, 0.492)], -1))
    line[:, 0] = x
    out = f.normal(np.stack([np.abs(line[:, 0]), line[:, 1], line[:, 2]], -1))
    out[:, 0] *= np.sign(x)
    once.extend(kit.swept(line, (0, 1, 0), out, [(0.0085, -0.001), (0.0068, 0.0050), (0.0026, 0.0072), (-0.0026, 0.0072), (-0.0068, 0.0050), (-0.0085, -0.001)], "chrome"))
    p, n = s.place("front", 0.0, 0.640)
    once.extend(kit.badge(p, n, 0.024))
    left.extend(kit.flank_line(s, flowing([(1.02, 0.548), (0.45, 0.560), (-0.2, 0.552), (-0.96, 0.520)]), (0.4985, -0.3745), 0.015, 0.0062, tips=(0.12, 0.12)))
    p, n = s.place("side", -0.282, 0.722)
    left.extend(kit.door_handle(p, n, (0, 0, 1), length=0.10))
    p, n = s.place("side", -0.282, 0.680)
    left.extend(kit.lock(p, n))
    left.extend(kit.quarter_light(s, (0.232, 0.842), (0.190, 1.196)))
    left.extend(kit.hinges(s, 0.492, (0.40, 0.70)))
    once.extend(kit.wipers(s, (0.345, 0.842), (0.190, 0.900), (0.005, 0.904)))
    once.extend(kit.wipers(s, (-0.075, 0.844), (-0.235, 0.900), (-0.415, 0.896)))
    p, n = s.place("near", 0.185, 0.838, -1.125)
    left.extend(kit.lid_hinge(p, n, np.cross(n, (1.0, 0, 0))))
    p, n = s.place("near", 0.560, 0.690, -1.020)  # the tank stands over the engine
    once.extend(kit.filler_cap(p * (-1, 1, 1), n * (-1, 1, 1)))
    # Air for the engine: five pressed slats on each side of its lid.
    for k in range(5):
        y = 0.590 + 0.032 * k
        a, b = (s.place("rear", q, y) for q in (0.110, 0.285))
        n = unit(a[1] + b[1])
        left.extend(kit.swept([a[0], b[0]], n, np.cross(n, unit(b[0] - a[0])) * (1 if np.cross(n, unit(b[0] - a[0]))[1] > 0 else -1), [(-0.002, -0.011), (0.011, -0.009), (0.009, -0.004), (-0.002, 0.012)], "paint"))
    # Thin bumpers.
    for ahead, y, off, reach in ((True, 0.318, 0.046, 1.060), (False, 0.332, 0.046, -1.050)):
        blade, path = kit.bumper(s, ahead, y, off, reach, count=16, height=0.060)
        once.extend(blade)
        sign = 1 if ahead else -1
        at = np.array([np.interp(0.25, path[:, 0], path[:, k]) for k in range(3)])
        left.extend(kit.rod([at + (0.0, 0, 0), at + (-0.02, -0.01, -sign * 0.16)], 0.012, "black", 8, caps=False))
        for x in (0.40, 0.17):
            q = np.array([np.interp(x, path[:, 0], path[:, k]) for k in range(3)])
            left.extend(kit.dome(q + (0, 0, sign * 0.0262), (0.10, 0, sign), 0.0075))
        if ahead:
            once.extend(kit.on_bumper(path, y, "plate1"))
    p, n = s.place("rear", 0.0, 0.500)
    once.extend(kit.lens_plate(p + n * 0.012, n, (0, 1, 0), "plate1"))
    p, n = s.place("rear", 0.0, 0.592)
    once.extend(kit.plate_lamp(p, n))
    p, n = s.place("rear", 0.0, 0.800)
    once.extend(kit.door_handle(p, n, (1, 0, 0), length=0.08))
    p, n = s.place("front", 0.0, 0.580)
    once.extend(kit.door_handle(p, n, (1, 0, 0), length=0.07))
    once.extend(kit.tail_pipe((-0.20, 0.180, -0.95), (-0.20, 0.172, -1.215), 0.0130))
    once.extend(kit.mirror(s, 0.405, 0.800))
    pan = [(-0.46, -0.95), (-0.28, -1.09), (0.28, -1.09), (0.46, -0.95), (0.46, 0.94), (0.28, 1.08), (-0.28, 1.08), (-0.46, 0.94)]
    for y, way in ((0.238, -1), (0.241, 1)):
        once.extend(kit.sheet([(x, y, z) for x, z in pan], "black", (0, way, 0)))
    for z in (FRONT, REAR):
        left.extend(kit.wheel_well(0.34, 0.622, HUB, z, ARCH + 0.030, segments=16))
    return left, once


def cabin() -> tuple[Faces, Faces]:
    left, once = Faces(), Faces()
    once.extend(kit.sheet([(-0.58, 0.292, -0.52), (-0.58, 0.292, 0.66), (0.58, 0.292, 0.66), (0.58, 0.292, -0.52)], "mat", (0, 1, 0)))
    once.extend(kit.sheet([(-0.56, 0.292, 0.655), (0.56, 0.292, 0.655), (0.52, 0.70, 0.700), (-0.52, 0.70, 0.700)], "black", (0, 0, -1)))
    once.extend(kit.dashboard(0.505, 0.690, 0.815, 0.140, 0.160, 0.38, 0.26))
    once.extend(kit.inside_mirror((0.0, 1.160, 0.500)))
    left.extend(kit.sun_visor((0.185, 1.205, 0.400), 0.24))
    once.extend(kit.steering_wheel((0.27, 0.775, 0.410), (0, 0.55, -0.83), 0.180))
    # One bench for two.
    once.extend(kit.cushion((0, 0.425, -0.080), (1.06, 0.17, 0.48), "seat", 0.025))
    once.extend(kit.cushion((0, 0.710, -0.360), (1.02, 0.12, 0.56), "seat", 0.030, kit.pitched(75)))
    once.extend(kit.sheet([(-0.44, 0.850, -0.47), (0.44, 0.850, -0.47), (0.36, 0.870, -0.90), (-0.36, 0.870, -0.90)], "cloth", (0, 1, 0)))
    return left, once


def build() -> None:
    shell, half = skin()
    left, once = fittings(shell)
    inside, furniture = cabin()
    half.extend(left).extend(lining()).extend(inside)
    whole = Faces().extend(half).extend(half.mirrored()).extend(once).extend(furniture)
    wheel = kit.wheel(RADIUS, 0.115, RIM)
    snow = kit.night_of_snow(body(), CHART, shell, ((0.0, -0.13), (0.485, 0.565), 0.072, 3.2, ((3, 0.020, 0.9), (5, 0.014, 1.0), (8, 0.010, 0.3))))
    skis = ((-0.23, 1.90, "blackLacquer", 0.008), (-0.14, 1.90, "blackLacquer", -0.010), (0.12, 1.80, "blueLacquer", 0.012), (0.21, 1.80, "blueLacquer", -0.006))
    kit.states(__file__, "BubbleCar", whole, kit.set_of_wheels((FRONT, REAR), (TRACK_FRONT, TRACK_REAR), AXLE, wheel), wheel, snow,
        lambda b, paint: kit.ski_rack(b, shell, paint, (0.16, -0.44), 1.270, 0.78, skis), first=("Ivory", "Dove", "Fawn"))


if __name__ == "__main__":
    build()
