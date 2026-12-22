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

FRONT, REAR = 0.85, -0.83  # the axles
RADIUS, RIM, TRACK_FRONT, TRACK_REAR = 0.238, 0.140, 0.580, 0.560
AXLE = RADIUS - kit.SUNK
LAMP = (0.435, 0.640)
CHORD = 0.0030
CHART = dict(axis=(-0.55, 0.55), height=0.5, radius=0.62)


def body() -> Field:
    egg = Solid(
        top=Spline((-1.2, 1.31), (-0.2, 1.375), (0.5, 1.365), (1.2, 1.30)), waist=flat(0.60), base=flat(-0.05), half=Spline((-1.3, 0.545), (-0.4, 0.640), (0.3, 0.640), (1.3, 0.550)),
        front=Spline((0.15, 1.17), (0.40, 1.255), (0.60, 1.260), (0.80, 1.170), (1.00, 0.955), (1.20, 0.690), (1.36, 0.455)), back=Spline((0.15, -1.19), (0.40, -1.270), (0.62, -1.275), (0.85, -1.175), (1.05, -1.015), (1.25, -0.795), (1.36, -0.640)),
        side=2.7, up=3.2, down=2.8, nose=3.2, tail=3.0, taper=0.16, tuck=0.03)
    wing = Solid(
        top=Spline((0.1, 0.52), (0.5, 0.655), (0.86, 0.700), (1.2, 0.640)), waist=flat(0.42), base=flat(-0.1), half=Spline((0.1, 0.14), (0.86, 0.175), (1.3, 0.165)), front=Spline((0.15, 1.20), (0.45, 1.270), (0.7, 1.18)), back=flat(-0.05),
        middle=0.80, centre=0.500, side=2.4, up=2.3, down=2.6, nose=2.8, tail=2.6, blend=0.24)
    hip = Solid(
        top=Spline((-1.2, 0.56), (-0.85, 0.665), (-0.4, 0.60), (0.0, 0.48)), waist=flat(0.40), base=flat(-0.1), half=Spline((-1.3, 0.155), (-0.85, 0.170), (0.0, 0.14)), front=flat(0.15), back=Spline((0.15, -1.18), (0.45, -1.255), (0.7, -1.13)),
        middle=-0.80, centre=0.500, side=2.4, up=2.3, down=2.6, nose=2.6, tail=2.8, blend=0.26)
    pod = Solid(top=flat(LAMP[1] + 0.103), waist=flat(LAMP[1]), base=flat(LAMP[1] - 0.103), half=flat(0.103), front=flat(1.250), back=flat(0.10), middle=0.95, centre=LAMP[0], side=2.0, up=2.0, down=2.0, nose=10.0, tail=2.0, blend=0.10)

    def flare(p):
        out = 0
        for z, x in ((FRONT, 0.40), (REAR, 0.40)):
            away = np.hypot(p[:, 2] - z, p[:, 1] - 0.235) - 0.285
            out = out + 0.009 * np.exp(-((away / 0.050) ** 2)) * (np.abs(p[:, 0]) > x) * np.clip((p[:, 1] - 0.20) / 0.18, 0, 1) ** 2
        return out

    return Field(egg, wing, hip, pod, features=[flare])


def windows(s: kit.BodyShell) -> dict:
    return {
        "door glass": (s.side([(0.375, 0.825, 0.035), (-0.335, 0.815, 0.05), (-0.275, 1.205, 0.08), (0.145, 1.215, 0.10)]), True, None),
        "quarter": (s.side([(-0.470, 0.815, 0.05), (-0.800, 0.825, 0.09), (-0.650, 1.140, 0.11), (-0.415, 1.200, 0.06)]), True, None),
        "screen": (s.pane("front", 0.830, 1.225, 0.475, 0.345, 0.10, (0.022, 0.030)), False, (0, 1.05, 0.9)),
        "backlight": (s.pane("rear", 0.920, 1.180, 0.350, 0.275, 0.09, (0.014, 0.024)), False, (0, 1.05, -1.0)),
    }


def skin() -> tuple[kit.BodyShell, Faces]:
    s = kit.BodyShell(body(), chord=CHORD, sizes=(0.030, 0.22), turn=0.26, **CHART)
    r = 0.272
    line = [(FRONT + r + 0.014, 0.228), *arc((FRONT, 0.235), r, -3, 183), (FRONT - r - 0.02, 0.200, 0.03), (REAR + r + 0.02, 0.200, 0.03), *arc((REAR, 0.235), r, -3, 183), (REAR - r - 0.014, 0.235)]
    low = s.side(line, closed=False)
    rear, front = s.ends
    nose = s.lift("around", [(x, 0.225) for x in np.linspace(front, s.around(low[0]), 160)[:-1]])
    stern = s.lift("around", [(x, 0.235) for x in np.linspace(s.around(low[-1]), rear, 160)[1:]])
    s.curve("lower edge", np.concatenate([nose, low, stern]), kit.LIP, 0.0, closed=False, inside=(0.5, 0.05, 0), chord=0.0048)
    s.curve("door", s.side([(0.485, 0.260, 0.06), (-0.375, 0.260, 0.09), (-0.392, 0.76, 0.5), (-0.315, 1.240, 0.09), (0.165, 1.250, 0.13), (0.475, 0.800, 0.10)]), kit.GAP, *kit.GAP_AT, chord=0.004)
    glass = {name: s.curve(name, line, kit.SEAL, *kit.SEAL_AT, closed=closed, inside=inside, chord=0.0020) for name, (line, closed, inside) in windows(s).items()}
    s.curve("engine lid", s.lift("near", flowing([(0, 0.850, -1.17), (0.20, 0.848, -1.16), (0.33, 0.815, -1.17), (0.385, 0.72, -1.21), (0.390, 0.58, -1.24), (0.345, 0.455, -1.25), (0.20, 0.430, -1.26), (0, 0.430, -1.26)])), kit.GAP, *kit.GAP_AT, closed=False, inside=(0, 0.65, -1.25), chord=0.0018)
    s.curve("front lid", s.lift("near", flowing([(0, 0.560, 1.27), (0.13, 0.562, 1.26), (0.235, 0.595, 1.23), (0.275, 0.665, 1.18), (0.245, 0.735, 1.14), (0.13, 0.762, 1.135), (0, 0.765, 1.14)])), kit.GAP, *kit.GAP_AT, closed=False, inside=(0, 0.66, 1.2), chord=0.0018)
    # A folding roof of cloth over a third of the car, in a rubber rim.
    top = s.path(("top", 0, 0.290), ("top", 0.300, 0.275, 0.08), ("top", 0.295, -0.500, 0.08), ("top", 0, -0.525))
    s.curve("folding roof", top, [Leg((-0.009, 0), (0, 0.009), "rubber", (-1, 0.4), (0, 1)), Leg((0, 0.009), (0.008, 0.005), "rubber", (0, 1), (0.8, 0.6))], -0.009, 0.008, closed=False, inside=(0, 1.4, -0.1), chord=0.0025)
    rail = s.beside(glass["screen"], glass["backlight"], 0.030, 0.697)
    s.curve("drip rail", rail, [Leg((-0.008, 0), (-0.003, 0.009), "paint", (-1, 0.5), (-0.3, 1)), Leg((-0.003, 0.009), (0.005, 0), "second", (0.2, 1), (0.8, 0.8))], -0.008, 0.005, closed=False, inside=(0, 1.45, -0.1), chord=0.003)
    for view, at, token, out in (
        ("side", (0.55, 0.60), "paint", 0), ("side", (0.0, 0.5), "paint", 0), ("front", (0.05, 0.66), "paint", 0), ("rear", (0.05, 0.66), "paint", 0), ("top", (0.35, -0.1), "second", 0), ("top", (0.05, -0.1), "cloth", 0.005),
        ("side", (0.0, 1.0), "glass", kit.GLASS_IN), ("side", (-0.6, 1.0), "glass", kit.GLASS_IN), ("front", (0.05, 1.05), "glass", kit.GLASS_IN), ("rear", (0.05, 1.05), "glass", kit.GLASS_IN),
    ):
        s.seed(view, at, token, out)
    return s, s.build()


def lining() -> Faces:
    s = kit.BodyShell(body().grown(-0.032), chord=0.014, sizes=(0.11, 0.45), **CHART)
    glass = {}
    for name, (line, closed, inside) in windows(s).items():
        glass[name] = s.curve(name, line, [Leg((-0.004, 0), (0.012, 0.024), "cloth", (0.7, -0.7), (1, 0))], -0.004, closed=closed, inside=inside, chord=0.008)
    s.curve("tub", s.tub(glass["screen"], glass["backlight"], 0.028, (0.66, 0.70), (0.52, 0.30), (-0.44, 0.30), (-0.52, 0.62)), [], 0.0, closed=False, inside=(0, 1.5, -0.1), chord=0.006)
    s.seed("top", (0.05, -0.1), "cloth", inwards=True)
    return s.build()


def fittings(s: kit.BodyShell) -> tuple[Faces, Faces]:
    """What is bolted to the body: (the left side's half, to be mirrored; what stands once)."""
    left, once = Faces(), Faces()
    f = s.field
    p, n = s.place("front", *LAMP)
    left.extend(kit.headlamp(p + (0, 0, 0.001), (0.03, 0.02, 1.0), 0.074))
    p, n = s.place("front", 0.500, 0.480)
    left.extend(kit.small_lamp(p, unit(n + (0, 0, 0.5)), 0.022, "amber"))
    p, n = s.place("rear", 0.455, 0.560)
    left.extend(kit.small_lamp(p, unit(n + (0, 0, -0.8)), 0.032, "tail", stand=0.026))
    # A bright line between the headlamps: up in the middle, over the lid's lower edge.
    x = np.linspace(-0.325, 0.325, 13)
    line = s.lift("front", np.stack([np.abs(x), np.full_like(x, 0.523)], -1))
    line[:, 0] = x
    out = f.normal(np.stack([np.abs(line[:, 0]), line[:, 1], line[:, 2]], -1))
    out[:, 0] *= np.sign(x)
    once.extend(kit.swept(line, (0, 1, 0), out, [(0.010, 0), (0.006, 0.008), (-0.006, 0.008), (-0.010, 0)], "chrome"))
    left.extend(kit.flank_line(s, flowing([(1.02, 0.545), (0.45, 0.560), (-0.2, 0.560), (-0.80, 0.560)]), (0.484, -0.386), 0.015))
    p, n = s.place("side", -0.285, 0.715)
    left.extend(kit.door_handle(p, n, (0, 0, 1), length=0.10))
    left.extend(kit.hinges(s, 0.494, (0.36, 0.70)))
    left.extend(kit.wipers(s, (0.09, 0.822), (0.200, 0.858), (0.385, 0.872)))
    # Air for the engine: five pressed slats on each side of its lid.
    for k in range(5):
        y = 0.590 + 0.032 * k
        a, b = (s.place("rear", q, y) for q in (0.110, 0.285))
        n = unit(a[1] + b[1])
        left.extend(kit.swept([a[0], b[0]], n, np.cross(n, unit(b[0] - a[0])) * (1 if np.cross(n, unit(b[0] - a[0]))[1] > 0 else -1), [(-0.002, -0.011), (0.011, -0.009), (0.009, -0.004), (-0.002, 0.012)], "paint"))
    # Thin bumpers.
    for ahead, y, off, reach in ((True, 0.330, 0.042, 1.135), (False, 0.345, 0.042, -1.115)):
        blade, path = kit.bumper(s, ahead, y, off, reach, count=9, height=0.062, stiff=5)
        once.extend(blade)
        sign = 1 if ahead else -1
        at = np.array([np.interp(0.25, path[:, 0], path[:, k]) for k in range(3)])
        left.extend(kit.rod([at + (0.0, 0, 0), at + (-0.02, -0.01, -sign * 0.16)], 0.012, "black", 5, caps=False))
        if ahead:
            once.extend(kit.on_bumper(path, y, "plate1"))
    p, n = s.place("rear", 0.0, 0.500)
    once.extend(kit.lens_plate(p + n * 0.012, n, (0, 1, 0), "plate1"))
    p, n = s.place("rear", 0.0, 0.592)
    once.extend(kit.plate_lamp(p, n))
    p, n = s.place("rear", 0.0, 0.800)
    once.extend(kit.door_handle(p, n, (1, 0, 0), length=0.08))
    p, n = s.place("front", 0.0, 0.595)
    once.extend(kit.door_handle(p, n, (1, 0, 0), length=0.07))
    once.extend(kit.rod([(-0.20, 0.185, -0.95), (-0.20, 0.178, -1.245)], 0.017, "steel", 8))
    once.extend(kit.mirror(s, 0.37, 0.795))
    pan = [(-0.52, -0.98), (-0.34, -1.12), (0.34, -1.12), (0.52, -0.98), (0.53, 0.98), (0.34, 1.12), (-0.34, 1.12), (-0.53, 0.98)]
    for y, way in ((0.226, -1), (0.229, 1)):
        once.extend(kit.sheet([(x, y, z) for x, z in pan], "black", (0, way, 0)))
    for z in (FRONT, REAR):
        left.extend(kit.wheel_well(0.34, 0.61, AXLE + 0.012, z, 0.292))
    return left, once


def cabin() -> tuple[Faces, Faces]:
    left, once = Faces(), Faces()
    once.extend(kit.sheet([(-0.58, 0.292, -0.52), (-0.58, 0.292, 0.66), (0.58, 0.292, 0.66), (0.58, 0.292, -0.52)], "mat", (0, 1, 0)))
    once.extend(kit.sheet([(-0.56, 0.292, 0.655), (0.56, 0.292, 0.655), (0.52, 0.70, 0.700), (-0.52, 0.70, 0.700)], "black", (0, 0, -1)))
    once.extend(kit.dashboard(0.510, 0.640, 0.790, 0.135, 0.160, 0.36, 0.26))
    once.extend(kit.steering_wheel((0.27, 0.735, 0.400), (0, 0.55, -0.83), 0.180))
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
    wheel = kit.wheel(RADIUS, 0.115, RIM, segments=22)
    snow = kit.snow_caps(body(), CHART, ((0.0, -0.12), (0.440, 0.510), 0.090, 3.0, ((3, 0.020, 0.9), (5, 0.014, 1.0), (8, 0.010, 0.3))))
    skis = ((-0.23, 1.90, "blackLacquer", 0.008), (-0.14, 1.90, "blackLacquer", -0.010), (0.12, 1.80, "blueLacquer", 0.012), (0.21, 1.80, "blueLacquer", -0.006))
    kit.states(__file__, "BubbleCar", whole, kit.set_of_wheels((FRONT, REAR), (TRACK_FRONT, TRACK_REAR), AXLE, wheel), wheel, snow,
        lambda b, paint: kit.ski_rack(b, shell, paint, (0.18, -0.44), 1.300, 0.78, skis), first=("Ivory", "Dove", "Fawn"))


if __name__ == "__main__":
    build()
