"""KESTREL small three-door hatchback of the early 1980s.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_square_hatchback.py

An invented car; README.md beside this file says what makes it its own shape. It drives to +Z.
"""

import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_modern_car_kit as modern  # noqa: E402
import kestrel_vehicle_kit as kit  # noqa: E402
from kestrel_shell import Faces, Field, Leg, Solid, Spline, arc, flat, unit  # noqa: E402

FRONT, REAR = 1.155, -1.225  # the axles
RADIUS, RIM, TRACK = 0.282, 0.170, 0.668
AXLE = RADIUS - kit.SUNK
ARCH = 0.325
CHORD, TURN = 0.0016, 0.200
CHART = dict(axis=(-1.14, 1.14), height=0.36, radius=0.68)
NOSE = Spline((0.15, 1.735), (0.35, 1.815), (0.52, 1.835), (0.68, 1.818), (0.80, 1.785), (0.88, 1.720))
TAIL = Spline((0.15, -1.750), (0.38, -1.830), (0.55, -1.840), (0.80, -1.818), (0.98, -1.785))
SHOULDER = Spline((-1.95, 0.900), (-1.0, 0.905), (0.0, 0.897), (0.7, 0.886), (1.2, 0.862), (1.6, 0.832), (1.90, 0.806))  # the body's upper line under the windows, falling to the nose
PROUD = 0.021  # how far the plastic stands out
BUMPER, SKIRT = 0.552, 0.585  # the upper edge of the plastic, in front and behind

SKIS = ((-0.30, 1.75, (0.043, 0.034, 0.040), "lampred"), (-0.14, 1.70, (0.043, 0.034, 0.040), "plastic"), (0.18, 1.65, (0.043, 0.034, 0.040), "lampamber"))  # pairs on the roof: (x, length, half widths at tip, waist and tail, colour)


def body() -> Field:
    hull = Solid(
        top=SHOULDER, waist=flat(0.58), base=flat(-0.25),
        half=Spline((-1.95, 0.735), (-1.0, 0.768), (0.0, 0.778), (0.9, 0.770), (1.4, 0.752), (1.90, 0.716)), front=NOSE, back=TAIL,
        side=6.5, up=11.0, down=3.0, nose=18.0, tail=26.0, tuck=0.06)
    cabin = Solid(
        top=Spline((-1.85, 1.350), (-1.2, 1.385), (-0.5, 1.400), (0.1, 1.386), (0.6, 1.330)), waist=flat(0.80), base=flat(0.1), half=Spline((-1.85, 0.682), (-1.0, 0.714), (-0.1, 0.724), (0.8, 0.690)),
        front=Spline((0.90, 0.985), (1.00, 0.832), (1.18, 0.562), (1.32, 0.350), (1.42, 0.205)), back=Spline((0.90, -1.822), (1.02, -1.782), (1.20, -1.700), (1.34, -1.628), (1.45, -1.568)),
        middle=-0.45, side=6.5, up=8.5, nose=11.0, tail=22.0, taper=0.200, blend=0.035)
    return Field(hull, cabin)


def windows(s: kit.BodyShell) -> dict:
    return {
        "front glass": (s.side([(0.622, 0.930, 0.030), (-0.395, 0.926, 0.024), (-0.395, 1.312, 0.030), (0.138, 1.310, 0.060)]), True, None),
        "rear glass": (s.side([(-0.500, 0.926, 0.024), (-1.510, 0.936, 0.045), (-1.385, 1.280, 0.050), (-0.500, 1.310, 0.030)]), True, None),
        "screen": (s.pane("front", 0.936, 1.306, 0.662, 0.520, 0.045, (0.014, 0.018)), False, (0, 1.18, 0.5)),
        "backlight": (s.pane("rear", 0.968, 1.256, 0.578, 0.466, 0.055, (0.004, 0.014)), False, (0, 1.15, -1.7)),
    }


HEAD = [(0.372, 0.602, 0.006), (0.626, 0.602, 0.006), (0.626, 0.752, 0.006), (0.372, 0.752, 0.006)]
SIGNAL = [(0.640, 0.602, 0.006), (0.708, 0.602, 0.010), (0.706, 0.752, 0.010), (0.640, 0.752, 0.006)]
STERN = (("rear", 0.556, 0.636, 0.012), ("side", -1.740, 0.636, 0.012), ("side", -1.728, 0.846, 0.012), ("rear", 0.556, 0.846, 0.012))  # round the corner
STERN_AMBER = (("rear", 0.574, 0.780, 0.004), ("side", -1.758, 0.780, 0.004), ("side", -1.754, 0.830, 0.004), ("rear", 0.574, 0.830, 0.004))
SEAM = [Leg((-0.0016, 0.0), (0.0016, 0.0), "gap", (0, 1), (0, 1))]


def skin() -> tuple[kit.BodyShell, Faces]:
    s = kit.BodyShell(body(), chord=CHORD, sizes=(0.018, 0.180), turn=TURN, **CHART)
    s.wheels = (FRONT, REAR)
    hub = AXLE + 0.010
    line = [(FRONT + ARCH + 0.028, 0.255), *arc((FRONT, hub), ARCH, -4, 184), (FRONT - ARCH - 0.004, 0.228, 0.045), (REAR + ARCH + 0.004, 0.228, 0.045), *arc((REAR, hub), ARCH, -4, 178), (REAR - ARCH - 0.030, 0.300)]
    low = s.side(line, closed=False)
    rear, front = s.ends
    nose = s.lift("around", [(x, 0.250) for x in np.linspace(front, s.around(low[0]), 200)[:-1]])
    stern = s.lift("around", [(x, 0.300) for x in np.linspace(s.around(low[-1]), rear, 200)[1:]])
    s.curve("lower edge", np.concatenate([nose, low, stern]), modern.PLASTIC_EDGE, kit.EDGE_AT, closed=False, inside=(0.5, 0.05, 0), chord=0.0015)
    for name, y, ahead, stop in (("front bumper", BUMPER, True, FRONT + ARCH + 0.032), ("rear bumper", SKIRT, False, REAR - ARCH - 0.032)):
        modern.cap(s, name, y, 0.273 if ahead else 0.327, stop, ahead, PROUD)
    s.curve("door", s.side([(0.792, 0.288, 0.045), (-0.446, 0.288, 0.030), (-0.446, 1.346, 0.035), (0.130, 1.346, 0.080), (0.690, 0.932, 0.060), (0.788, 0.835, 0.080)]), kit.GAP, *kit.GAP_AT)
    glass = {name: s.curve(name, line, modern.RUBBER, *modern.RUBBER_AT, closed=closed, inside=inside, chord=0.0010) for name, (line, closed, inside) in windows(s).items()}
    s.curve("bonnet", s.path(("near", 0, 0.800, 1.760), ("near", 0.480, 0.798, 1.752), ("near", 0.668, 0.800, 1.690, 0.035), ("near", 0.697, 0.834, 1.42), ("near", 0.690, 0.872, 0.930, 0.050), ("near", 0.38, 0.886, 0.990), ("near", 0, 0.888, 1.002)), kit.GAP, *kit.GAP_AT, closed=False, inside=(0, 0.9, 1.4), chord=0.0010)
    s.curve("tailgate", s.lift("rear", kit.rounded([(0, 0.616), (0.516, 0.616, 0.030), (0.520, 0.876, 0.026), (0.625, 0.908, 0.034), (0.506, 1.298, 0.050), (0, 1.314)], closed=False)), kit.GAP, *kit.GAP_AT, closed=False, inside=(0, 0.8, -1.8), chord=0.0010)
    s.curve("grille", s.pane("front", 0.614, 0.740, 0.348, 0.348, 0.012), modern.JOINT[:2], modern.JOINT_AT[0], closed=False, inside=(0, 0.64, 1.8), chord=0.0008)
    for name, view, ring in (("head lamp", "front", HEAD), ("signal", "front", SIGNAL)):
        s.curve(name, s.lift(view, modern.outline(ring)), modern.JOINT, *modern.JOINT_AT, chord=0.0008)
    s.curve("tail lamp", s.path(*STERN, closed=True), modern.JOINT, *modern.JOINT_AT, chord=0.0008)
    s.curve("amber", s.path(*STERN_AMBER, closed=True), SEAM, -0.0016, 0.0016, chord=0.0008)
    for view, at, token, out in (("side", (0.2, 0.6), "paint", 0), ("side", (-0.7, 0.6), "paint", 0), ("top", (0.05, 1.4), "paint", 0), ("rear", (0.05, 0.80), "paint", 0),
            ("side", (0.0, 1.15), "glass", modern.RUBBER_GLASS), ("side", (-0.9, 1.15), "glass", modern.RUBBER_GLASS), ("front", (0.05, 1.18), "glass", modern.RUBBER_GLASS), ("rear", (0.05, 1.15), "glass", modern.RUBBER_GLASS),
            ("front", (0.10, 0.42), "plastic", PROUD), ("rear", (0.10, 0.42), "plastic", PROUD), ("front", (0.50, 0.645), "glass", modern.PANE_IN), ("front", (0.675, 0.650), "lampamber", modern.PANE_IN),
            ("rear", (0.62, 0.70), "lampred", modern.PANE_IN), ("rear", (0.62, 0.807), "lampamber", modern.PANE_IN)):
        s.seed(view, at, token, out)
    modern.run_lines(s, [lambda z, d=d: SHOULDER(z) - d for d in (0.215, 0.170, 0.130, 0.095, 0.065, 0.040, 0.014)], -1.62, 1.42)
    return s, s.build()


def lining() -> Faces:
    s = kit.BodyShell(body().grown(-0.034), chord=0.006, sizes=(0.07, 0.32), **CHART)
    drawn = modern.moved_in(body(), windows(kit.BodyShell(body(), **CHART)), 0.034)
    glass = {name: s.curve(name, line, [Leg((-0.006, 0), (0.012, 0.024), "cloth", (0.7, -0.7), (1, 0))], -0.006, closed=closed, inside=inside, chord=0.0026) for name, (line, closed, inside) in drawn.items()}
    s.curve("tub", s.tub(glass["screen"], glass["backlight"], 0.024, (0.70, 0.76), (0.68, 0.34), (-0.74, 0.34), (-0.86, 0.74), (-1.50, 0.76)), [], 0.0, closed=False, inside=(0, 1.4, -0.3), chord=0.006)
    s.seed("top", (0.05, -0.3), "cloth", inwards=True)
    return s.build()


def fittings(s: kit.BodyShell) -> tuple[Faces, Faces]:
    """What is bolted to the body: (the left side's half, to be mirrored; what stands once)."""
    left, once = Faces(), Faces()
    left.extend(modern.fluted(s, modern.outline(HEAD)))
    # Grille: a dark opening with three level bars in the body's colour.
    deep = float(s.lift("front", [(0.348, 0.66)])[0][2]) - 0.080
    sides, box = modern.tray(s, 0.346, 0.616, 0.736, deep)
    left.extend(sides)
    once.extend(box)
    once.extend(kit.plate([(-0.346, 0.616, deep + 0.004), (0.346, 0.616, deep + 0.004), (0.346, 0.736, deep + 0.004), (-0.346, 0.736, deep + 0.004)], "radiator", (0, 0, 1), (0.0, 0.0, 1.0, 0.3)))
    x = 0.346 * np.sin(np.linspace(-1, 1, 13) * np.pi / 2)
    for y in (0.634, 0.656, 0.678, 0.700, 0.722):
        bar = s.lift("front", np.stack([np.abs(x), np.full_like(x, y)], -1))
        bar[:, 0], bar[:, 2] = x, bar[:, 2] - 0.014
        once.extend(kit.swept(bar, (0, 0, 1), (0, 1, 0), [(-0.022, -0.0062), (0.002, -0.0056), (0.0072, -0.0020), (0.0072, 0.0020), (0.002, 0.0056), (-0.022, 0.0062)], "plastic", caps=False))
    # The bumpers' lower mouth, plates, a rubbing strip along the doors.
    p, n = s.place("front", 0.0, 0.330)
    for y in (0.315, 0.345):
        bar = s.lift("front", np.stack([np.abs(x), np.full_like(x, y)], -1))
        bar[:, 0] = x
        once.extend(kit.swept(bar + s.field.normal(bar) * (PROUD + 0.0005), (0, 0, 1), (0, 1, 0), [(-0.004, -0.010), (0.0035, -0.008), (0.0035, 0.008), (-0.004, 0.010)], "black"))
    p, n = s.place("front", 0.0, 0.440)
    once.extend(kit.lens_plate(p + n * (PROUD + 0.012), unit(n * (1, 0.3, 1)), (0, 1, 0), "plate0"))
    for ahead, y in ((True, 0.505), (False, 0.512)):  # a rib all round the upper third of each
        reach = FRONT + ARCH + 0.055 if ahead else REAR - ARCH - 0.055
        rib, _ = kit.bumper(s, ahead, y, PROUD - 0.006, reach, height=0.050, token="plastic", stiff=11)
        once.extend(rib)
        for down in (0.054, 0.082):  # and two thin ones under it
            rib, _ = kit.bumper(s, ahead, y - down, PROUD - 0.017, reach, height=0.013, token="plastic", stiff=11, count=16)
            s.bumpers.pop()
            once.extend(rib)
    p, n = s.place("rear", 0.0, 0.745)
    once.extend(kit.lens_plate(p + n * 0.010, n, (0, 1, 0), "plate0"))
    p, n = s.place("rear", 0.0, 0.842)
    once.extend(modern.handle(p, n, (1, 0, 0), 0.300))
    for z0, z1 in ((0.770, -0.430), (-0.462, -0.875)):
        zs = np.linspace(z0, z1, max(4, round((z0 - z1) / 0.06)))
        lead = s.lift("side", np.stack([zs, np.full_like(zs, 0.532)], -1))
        left.extend(kit.swept(lead, s.field.normal(lead), (0, 1, 0), [(-0.003, -0.030), (0.007, -0.027), (0.0115, -0.018), (0.0115, 0.018), (0.007, 0.027), (-0.003, 0.030)], "plastic"))
    for z in (-0.330,):
        p, n = s.place("side", z, 0.848)
        left.extend(modern.handle(p, n, (0, 0, 1)))
    once.extend(modern.dark(kit.wipers(s, (0.460, 0.922), (0.225, 0.990), (-0.030, 0.992))))
    once.extend(modern.dark(kit.wipers(s, (-0.020, 0.926), (-0.265, 0.990), (-0.520, 0.982))))
    left.extend(modern.door_mirror(s, 0.505, 0.958, (0.170, 0.105), 0.030))
    left.extend(modern.sail(s, [(0.604, 0.918), (0.460, 0.918), (0.460, 1.034)]))
    # The aerial over the windscreen, the wiper on the tailgate.
    a = s.lift("top", [(0.0, 0.10)])[0]
    once.extend(kit.rod([a, a + (0, 0.012, 0), a + (0, 0.30, -0.42)], 0.0028, "black", 5)).extend(kit.dome(a, (0, 1, 0), 0.018, "plastic"))
    pivot = s.lift("rear", [(0.0, 0.932)])[0]
    n = s.field.normal(pivot[None])[0]
    blade = s.lift("rear", np.linspace((0.02, 1.018), (0.38, 1.010), 7))
    once.extend(kit.turned(pivot, n, [("plastic", [(0.018, -0.002), (0.018, 0.022), (0.0, 0.026)])], 12)).extend(kit.rod([pivot + n * 0.020, blade[3] + n * 0.014], 0.006, "plastic", 6))
    once.extend(kit.swept(blade + n * modern.RUBBER_GLASS, (0, 1, 0), n, [(0.0035, 0.001), (0.0035, 0.014), (-0.0035, 0.014), (-0.0035, 0.001)], "rubber"))
    once.extend(kit.tail_pipe((-0.40, 0.225, -1.40), (-0.40, 0.218, -1.800), 0.017))
    once.extend(modern.flap(s, (-1.225, 0.806), 0.066, side=-1))
    once.extend(modern.floor(s, 0.300, ARCH, 0.575))
    for z in (FRONT, REAR):
        left.extend(modern.well(s, z, AXLE + 0.010, ARCH + 0.013, 0.385, 0.270))
    return left, once


def cabin() -> tuple[Faces, Faces]:
    left, once = Faces(), Faces()
    once.extend(kit.sheet([(-0.63, 0.320, -1.05), (-0.63, 0.320, 0.66), (0.63, 0.320, 0.66), (0.63, 0.320, -1.05)], "mat", (0, 1, 0)))
    once.extend(kit.sheet([(-0.61, 0.320, 0.655), (0.61, 0.320, 0.655), (0.58, 0.84, 0.680), (-0.58, 0.84, 0.680)], "black", (0, 0, -1)))
    once.extend(kit.dashboard(0.600, 0.560, 0.948, 0.200, 0.300, 0.50, 0.32, token="plastic"))
    once.extend(kit.inside_mirror((0.0, 1.265, 0.310)).repainted({"bakelite": "plastic"}))
    left.extend(kit.sun_visor((0.250, 1.305, 0.215), 0.29))
    once.extend(modern.dark(kit.steering_wheel((0.32, 0.900, 0.310), (0, 0.42, -0.91), 0.182)))
    left.extend(modern.seat(0.320, 0.130, 0.500, 0.480, 70, 0.56))
    once.extend(kit.cushion((0, 0.510, -0.740), (1.14, 0.17, 0.44), "seat", 0.025))
    once.extend(kit.cushion((0, 0.790, -1.000), (1.12, 0.11, 0.54), "seat", 0.030, kit.pitched(72)))
    once.extend(kit.sheet([(-0.55, 0.935, -1.10), (0.55, 0.935, -1.10), (0.53, 0.935, -1.68), (-0.53, 0.935, -1.68)], "plastic", (0, 1, 0)))  # the shelf behind the bench
    return left, once


def parts() -> tuple:
    """(shell, whole body, one wheel)"""
    shell, half = skin()
    left, once = fittings(shell)
    inside, furniture = cabin()
    half.extend(left).extend(lining()).extend(inside)
    return shell, Faces().extend(half).extend(half.mirrored()).extend(once).extend(furniture), modern.trim_wheel(RADIUS, 0.150, RIM, holes=8)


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
    modern.ski_rack(b, shell, paint, (-0.10, -0.95), 0.50, 0.42, SKIS, 0.0, "steel")
    return b


def build() -> None:
    shell, whole, wheel = parts()
    lids = [((0.0, 1.340), (0.640, 0.360), 0.046, 4.2, ((2, 0.020, 0.7), (5, 0.026, 1.3), (7, 0.018, 0.2), (11, 0.010, 1.1))), ((0.0, -0.700), (0.540, 0.800), 0.075, 4.4, ((3, 0.012, 1.9), (5, 0.012, 1.0), (9, 0.010, 0.4)))]
    kit.states(__file__, "SquareHatchback", whole, kit.set_of_wheels((FRONT, REAR), (TRACK, TRACK), AXLE, wheel), wheel, kit.night_of_snow(body(), CHART, shell, *lids),
        lambda b, paint: modern.ski_rack(b, shell, paint, (-0.10, -0.95), 0.50, 0.42, SKIS, 0.0, "steel"), first=("Silver", "Mandarin", "Marine"), paints=("Mandarin", "Marine", "Silver"))


if __name__ == "__main__":
    build()
