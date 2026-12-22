"""KESTREL round small saloon of the 1950s: the first car, and the reference for all others.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_round_saloon.py

An invented body in the period's proportions; README.md beside this file says what makes it its own shape. It drives to +Z.
"""

import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_vehicle_kit as kit  # noqa: E402
from kestrel_shell import Faces, Field, Leg, Solid, Spline, arc, flat, flowing, unit  # noqa: E402

FRONT, REAR = 1.12, -1.08  # the axles
RADIUS, RIM, TRACK = 0.300, 0.184, 0.632
AXLE = RADIUS - kit.SUNK
CHORD = 0.0032
CHART = dict(axis=(-1.05, 1.05), height=0.5, radius=0.6)
LAMP = (0.535, 0.665)  # the headlamps' middle, seen from the front


def body() -> Field:
    hull = Solid(
        top=Spline((-1.80, 0.76), (-1.45, 0.86), (-1.0, 0.915), (-0.4, 0.94), (0.3, 0.945), (0.75, 0.94), (1.15, 0.915), (1.5, 0.86), (1.80, 0.79)),
        waist=Spline((-1.8, 0.54), (0, 0.58), (1.8, 0.55)), base=flat(-0.1), half=Spline((-1.8, 0.585), (-1.0, 0.650), (0.0, 0.690), (0.8, 0.655), (1.8, 0.585)),
        front=Spline((0.2, 1.66), (0.45, 1.735), (0.66, 1.745), (0.95, 1.59)), back=Spline((0.2, -1.68), (0.5, -1.76), (0.7, -1.73), (0.95, -1.53)),
        side=3.0, up=2.4, down=2.6, nose=4.0, tail=3.8, tuck=0.04)
    wing = Solid(
        top=Spline((-0.4, 0.60), (0.2, 0.735), (0.7, 0.815), (1.2, 0.835), (1.55, 0.805), (1.8, 0.75)), waist=flat(0.55), base=flat(-0.1),
        half=Spline((-0.4, 0.15), (0.4, 0.185), (1.1, 0.205), (1.8, 0.195)), front=Spline((0.2, 1.65), (0.55, 1.755), (0.72, 1.76), (0.9, 1.61)), back=flat(-0.75),
        middle=1.0, centre=0.515, side=2.4, up=2.3, down=2.6, nose=3.6, tail=2.6, blend=0.32)
    hip = Solid(
        top=Spline((-1.8, 0.64), (-1.4, 0.755), (-1.0, 0.79), (-0.5, 0.745), (0.1, 0.62)), waist=flat(0.52), base=flat(-0.1), half=Spline((-1.8, 0.18), (-1.0, 0.195), (0.0, 0.16)),
        front=flat(0.55), back=Spline((0.2, -1.65), (0.5, -1.75), (0.8, -1.61)), middle=-1.0, centre=0.525, side=2.4, up=2.3, down=2.6, nose=2.6, tail=3.4, blend=0.32)
    # The headlamp's pod: a short barrel lying in the wing, its flat front standing upright.
    pod = Solid(top=flat(LAMP[1] + 0.124), waist=flat(LAMP[1]), base=flat(LAMP[1] - 0.124), half=flat(0.124), front=flat(1.775), back=flat(0.95), middle=1.35, centre=LAMP[0], side=2.0, up=2.0, down=2.0, nose=10.0, tail=2.0, blend=0.10)
    cabin = Solid(
        top=Spline((-1.3, 1.31), (-0.8, 1.405), (-0.25, 1.445), (0.2, 1.425), (0.7, 1.35)), waist=flat(0.80), base=flat(0.2), half=Spline((-1.3, 0.580), (-0.3, 0.640), (0.7, 0.612)),
        front=Spline((0.85, 0.82), (0.95, 0.755), (1.36, 0.46), (1.45, 0.40)), back=Spline((0.85, -1.47), (0.98, -1.37), (1.3, -1.09), (1.45, -0.94)),
        middle=-0.3, side=3.0, up=3.2, nose=4.8, tail=4.0, taper=0.13, blend=0.24)

    def flare(p):  # the front arch's rolled edge stands out a little
        away = np.hypot(p[:, 2] - FRONT, p[:, 1] - 0.30) - 0.350
        return 0.010 * np.exp(-((away / 0.060) ** 2)) * (np.abs(p[:, 0]) > 0.45) * np.clip((p[:, 1] - 0.24) / 0.2, 0, 1) ** 2

    return Field(hull, wing, hip, pod, cabin, features=[flare])


# Every opening, drawn once and lifted onto the skin and onto the lining.
def windows(s: kit.BodyShell) -> dict:
    return {
        "door glass": (s.side([(0.42, 0.935, 0.03), (-0.455, 0.925, 0.05), (-0.385, 1.285, 0.07), (0.105, 1.295, 0.09)]), True, None),
        "quarter": (s.side([(-0.585, 0.925, 0.05), (-1.045, 0.942, 0.09), (-0.835, 1.258, 0.12), (-0.52, 1.285, 0.06)]), True, None),
        "screen": (s.pane("front", 0.972, 1.318, 0.505, 0.385, 0.075, (0.018, 0.028)), False, (0, 1.15, 0.6)),
        "backlight": (s.pane("rear", 1.005, 1.262, 0.420, 0.352, 0.09, (0.012, 0.028)), False, (0, 1.15, -1.1)),
    }


def skin() -> tuple[kit.BodyShell, Faces]:
    s = kit.BodyShell(body(), chord=CHORD, sizes=(0.034, 0.24), **CHART)
    # The lower edge in one line: apron, front arch, sill, the half-covered rear arch, apron.
    r = 0.345
    line = [(FRONT + r + 0.035, 0.27), *arc((FRONT, 0.30), r, -6, 186), (FRONT - 0.35, 0.235, 0.05), (REAR + 0.335, 0.235, 0.05), (REAR + 0.30, 0.525, 0.16), (REAR - 0.30, 0.515, 0.16), (REAR - 0.335, 0.28, 0.05), (REAR - 0.40, 0.28)]
    low = s.side(line, closed=False)
    rear, front = s.ends
    nose = s.lift("around", [(x, 0.27) for x in np.linspace(front, s.around(low[0]), 160)[:-1]])
    stern = s.lift("around", [(x, 0.28) for x in np.linspace(s.around(low[-1]), rear, 160)[1:]])
    s.curve("lower edge", np.concatenate([nose, low, stern]), kit.LIP, 0.0, closed=False, inside=(0.5, 0.05, 0), chord=0.0055)
    s.curve("door", s.side([(0.50, 0.29, 0.06), (-0.50, 0.29, 0.10), (-0.52, 0.85, 0.5), (-0.43, 1.335, 0.09), (0.125, 1.338, 0.12), (0.53, 0.90, 0.10)]), kit.GAP, *kit.GAP_AT, chord=0.004)
    glass = {name: s.curve(name, line, kit.SEAL, *kit.SEAL_AT, closed=closed, inside=inside, chord=0.0020) for name, (line, closed, inside) in windows(s).items()}
    s.curve("bonnet", s.lift("near", flowing([(0, 0.80, 1.66), (0.18, 0.80, 1.655), (0.315, 0.82, 1.58), (0.385, 0.84, 1.42), (0.43, 0.87, 1.12), (0.445, 0.89, 0.93), (0.40, 0.92, 0.868), (0.2, 0.94, 0.860), (0, 0.945, 0.860)])), kit.GAP, *kit.GAP_AT, closed=False, inside=(0, 0.9, 1.2), chord=0.0016)
    s.curve("boot", s.lift("near", flowing([(0, 0.88, -1.49), (0.2, 0.88, -1.49), (0.36, 0.865, -1.51), (0.43, 0.81, -1.58), (0.445, 0.72, -1.70), (0.43, 0.60, -1.76), (0.36, 0.525, -1.77), (0.2, 0.51, -1.77), (0, 0.51, -1.77)])), kit.GAP, *kit.GAP_AT, closed=False, inside=(0, 0.7, -1.7), chord=0.0018)
    s.curve("mouth", s.pane("front", 0.500, 0.640, 0.285, 0.325, 0.068, (-0.010, 0.012)), [Leg((-0.016, 0), (-0.009, 0.009), "chrome", (-1, 0.4), (-0.3, 1)), Leg((-0.009, 0.009), (0.002, 0.007), "chrome", (-0.3, 1), (0.7, 0.7)), Leg((0.002, 0.007), (0.006, -0.09), "gap")], -0.016, closed=False, inside=(0, 0.57, 1.75), chord=0.0011)
    # The drip rail: over the doors and round both screens. It carries the roof's second colour.
    rail = s.beside(glass["screen"], glass["backlight"], 0.032, 0.700)
    s.curve("drip rail", rail, [Leg((-0.008, 0), (-0.003, 0.009), "paint", (-1, 0.5), (-0.3, 1)), Leg((-0.003, 0.009), (0.005, 0), "second", (0.2, 1), (0.8, 0.8))], -0.008, 0.005, closed=False, inside=(0, 1.45, -0.3), chord=0.003)
    for view, at, token, out in (
        ("side", (0.62, 0.7), "paint", 0), ("side", (0.0, 0.6), "paint", 0), ("top", (0.1, 1.2), "paint", 0), ("rear", (0.1, 0.7), "paint", 0), ("top", (0.1, -0.3), "second", 0),
        ("side", (0.0, 1.1), "glass", kit.GLASS_IN), ("side", (-0.8, 1.1), "glass", kit.GLASS_IN), ("front", (0.1, 1.15), "glass", kit.GLASS_IN), ("rear", (0.1, 1.15), "glass", kit.GLASS_IN),
    ):
        s.seed(view, at, token, out)
    return s, s.build()


def lining() -> Faces:
    """Roof lining, pillars and door cards: the same body 3 cm further in, seen from the seats."""
    s = kit.BodyShell(body().grown(-0.034), chord=0.014, sizes=(0.11, 0.45), **CHART)
    glass = {}
    for name, (line, closed, inside) in windows(s).items():
        glass[name] = s.curve(name, line, [Leg((-0.004, 0), (0.012, 0.026), "cloth", (0.7, -0.7), (1, 0))], -0.004, closed=closed, inside=inside, chord=0.008)
    tub = s.tub(glass["screen"], glass["backlight"], 0.028, (0.60, 0.70), (0.58, 0.32), (-0.62, 0.32), (-0.70, 0.67), (-1.04, 0.875))
    s.curve("tub", tub, [], 0.0, closed=False, inside=(0, 1.5, -0.3), chord=0.006)
    s.seed("top", (0.1, -0.3), "cloth", inwards=True)
    return s.build()


def fittings(s: kit.BodyShell) -> tuple[Faces, Faces]:
    """What is bolted to the body: (the left side's half, to be mirrored; what stands once)."""
    left, once = Faces(), Faces()
    f = s.field
    # Lamps.
    p, n = s.place("front", *LAMP)
    left.extend(kit.headlamp(p + (0, 0, 0.001), (0.02, 0.0, 1.0), 0.090))
    p, n = s.place("front", 0.565, 0.515)
    left.extend(kit.small_lamp(p, unit(n + (0, 0, 0.6)), 0.026, "amber"))
    p, n = s.place("rear", 0.575, 0.640)
    left.extend(kit.small_lamp(p, unit(n + (0, 0, -0.8)), 0.036, "tail", (1.0, 1.75), stand=0.030, segments=14))
    # The falling line: from the headlamp down over the door to the rear arch, broken at the door's gaps.
    left.extend(kit.flank_line(s, flowing([(1.52, 0.690), (1.0, 0.672), (0.4, 0.612), (-0.2, 0.530), (-0.655, 0.462)]), (0.5, -0.509)))
    p, n = s.place("side", -0.405, 0.795)
    left.extend(kit.door_handle(p, n, (0, 0, 1)))
    left.extend(kit.hinges(s, 0.523, (0.40, 0.86)))
    left.extend(kit.wipers(s, (0.10, 0.962), (0.215, 0.998), (0.43, 1.012)))
    # Grille: three bars that follow the nose, and the core behind them.
    for y in (0.537, 0.573, 0.609):
        x = np.linspace(-0.322, 0.322, 7)
        bar = s.lift("front", np.stack([np.abs(x), np.full_like(x, y)], -1))
        bar[:, 0] = x
        bar[:, 2] -= 0.014
        once.extend(kit.swept(bar, (0, 0, 1), (0, 1, 0), [(-0.012, -0.0085), (0.005, -0.0065), (0.005, 0.0065), (-0.012, 0.0085)], "chrome", caps=False))
    once.extend(kit.plate([(-0.34, 0.47, 1.635), (0.34, 0.47, 1.635), (0.34, 0.665, 1.635), (-0.34, 0.665, 1.635)], "radiator", (0, 0, 1), (0.0, 0.2, 1.0, 0.5)))
    # A bright line down the bonnet, ending in its handle.
    z = np.linspace(1.635, 0.895, 9)
    crown = s.lift("top", np.stack([np.zeros_like(z), z], -1))
    once.extend(kit.swept(crown, (1, 0, 0), f.normal(crown), [(0.009, 0), (0.006, 0.008), (-0.006, 0.008), (-0.009, 0)], "chrome"))
    # Bumpers with their overriders and irons.
    for ahead, y, off, reach in ((True, 0.385, 0.060, 1.47), (False, 0.400, 0.055, -1.47)):
        blade, path = kit.bumper(s, ahead, y, off, reach)
        once.extend(blade)
        sign = 1 if ahead else -1
        at = np.array([np.interp(0.29, path[:, 0], path[:, k]) for k in range(3)])
        left.extend(kit.overrider(at + (0, 0.004, sign * 0.012)))
        left.extend(kit.rod([at + (0.05, -0.01, 0), at + (0.03, -0.02, -sign * 0.16)], 0.014, "black", 5, caps=False))
        if ahead:
            once.extend(kit.on_bumper(path, y, "plate0"))
    # The rear plate, its lamp, the boot's handle.
    p, n = s.place("rear", 0.0, 0.625)
    once.extend(kit.lens_plate(p + n * 0.012, n, (0, 1, 0), "plate0"))
    p, n = s.place("rear", 0.0, 0.715)
    once.extend(kit.plate_lamp(p, n))
    p, n = s.place("rear", 0.0, 0.542)
    once.extend(kit.door_handle(p, n, (1, 0, 0), length=0.08))
    once.extend(kit.rod([(-0.34, 0.215, -1.30), (-0.34, 0.205, -1.735)], 0.021, "steel", 9))
    once.extend(kit.mirror(s, 0.40, 0.905))
    # Under it all: floor pan and wheel arches.
    pan = [(-0.60, -1.36), (-0.40, -1.62), (0.40, -1.62), (0.60, -1.36), (0.62, 1.34), (0.38, 1.60), (-0.38, 1.60), (-0.62, 1.34)]
    for y, way in ((0.268, -1), (0.271, 1)):
        once.extend(kit.sheet([(x, y, z) for x, z in pan], "black", (0, way, 0)))
    for z in (FRONT, REAR):
        left.extend(kit.wheel_well(0.36, 0.70, AXLE, z, 0.372))
    return left, once


def cabin() -> tuple[Faces, Faces]:
    """Dashboard, wheel, two front seats and a bench, plain but all there: the windows are clear."""
    left, once = Faces(), Faces()
    once.extend(kit.sheet([(-0.62, 0.318, -1.14), (-0.62, 0.318, 0.60), (0.62, 0.318, 0.60), (0.62, 0.318, -1.14)], "mat", (0, 1, 0)))
    once.extend(kit.sheet([(-0.62, 0.318, 0.59), (0.62, 0.318, 0.59), (0.56, 0.78, 0.60), (-0.56, 0.78, 0.60)], "black", (0, 0, -1)))
    once.extend(kit.dashboard(0.515, 0.540, 0.905, 0.165, 0.150, 0.40, 0.29))
    once.extend(kit.steering_wheel((0.29, 0.825, 0.290), (0, 0.50, -0.86)))
    once.extend(kit.rod([(0.0, 0.31, 0.22), (0.02, 0.56, 0.12)], 0.007, "chrome", 5))
    left.extend(kit.cushion((0.300, 0.455, -0.030), (0.52, 0.17, 0.50), "seat", 0.025))
    left.extend(kit.cushion((0.300, 0.780, -0.335), (0.50, 0.12, 0.60), "seat", 0.030, kit.pitched(76)))
    once.extend(kit.cushion((0, 0.475, -0.790), (1.02, 0.18, 0.48), "seat", 0.025))
    once.extend(kit.cushion((0, 0.735, -1.030), (0.94, 0.12, 0.54), "seat", 0.030, kit.pitched(72)))
    once.extend(kit.sheet([(-0.46, 0.945, -1.09), (0.46, 0.945, -1.09), (0.35, 0.950, -1.235), (-0.35, 0.950, -1.235)], "cloth", (0, 1, 0)))
    return left, once


def build() -> None:
    shell, half = skin()
    left, once = fittings(shell)
    inside, furniture = cabin()
    half.extend(left).extend(lining()).extend(inside)
    whole = Faces().extend(half).extend(half.mirrored()).extend(once).extend(furniture)
    wheel = kit.wheel(RADIUS, 0.138, RIM)
    # A night's snow: thick on the roof, thinner on the sloping lids, slipped off the glass.
    snow = kit.snow_caps(body(), CHART,
        ((0.0, -0.36), (0.505, 0.60), 0.085, 3.2, ((3, 0.018, 0.4), (5, 0.012, 2.0), (8, 0.010, 1.0))),
        ((0.0, 1.175), (0.640, 0.425), 0.055, 3.6, ((2, 0.020, 1.2), (5, 0.030, 0.3), (7, 0.020, 2.2), (11, 0.012, 1.1))),
        ((0.0, -1.555), (0.42, 0.105), 0.040, 2.6, ((3, 0.05, 0.8), (6, 0.03, 0.2))))
    skis = ((-0.27, 2.00, "redLacquer", 0.010), (-0.18, 2.00, "redLacquer", -0.006), (0.15, 1.90, "honey", 0.008), (0.24, 1.90, "honey", -0.012))
    kit.states(__file__, "RoundSaloon", whole, kit.set_of_wheels((FRONT, REAR), (TRACK, TRACK), AXLE, wheel), wheel, snow,
        lambda b, paint: kit.ski_rack(b, shell, paint, (0.02, -0.72), 1.385, 0.62, skis))


if __name__ == "__main__":
    build()
