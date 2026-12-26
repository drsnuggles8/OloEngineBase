"""KESTREL four-door saloon of about 1990.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_smooth_saloon.py

An invented car; README.md beside this file says what makes it its own shape. It drives to +Z.
"""

import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_modern_car_kit as modern  # noqa: E402
import kestrel_vehicle_kit as kit  # noqa: E402
from kestrel_shell import Faces, Field, Leg, Solid, Spline, arc, flat, unit  # noqa: E402

FRONT, REAR = 1.325, -1.275  # the axles
RADIUS, RIM, TRACK = 0.302, 0.192, 0.722
AXLE = RADIUS - kit.SUNK
ARCH = 0.347
CHORD, TURN = 0.0016, 0.200
CHART = dict(axis=(-1.47, 1.47), height=0.36, radius=0.72)
NOSE = Spline((0.15, 2.050), (0.35, 2.145), (0.52, 2.175), (0.68, 2.155), (0.78, 2.110), (0.86, 2.030))
TAIL = Spline((0.15, -2.080), (0.38, -2.180), (0.55, -2.200), (0.80, -2.180), (0.98, -2.110))
SHOULDER = Spline((-2.30, 0.930), (-1.6, 0.944), (-0.9, 0.926), (0.0, 0.900), (0.8, 0.886), (1.3, 0.862), (1.8, 0.822), (2.20, 0.780))  # the body's upper line, a wedge from the nose up to a high boot
PROUD = 0.016  # how far the bumpers stand out
BUMPER, SKIRT = 0.566, 0.606  # the upper edge of the plastic, in front and behind

SKIS = ((-0.32, 1.95, (0.043, 0.032, 0.039), "lampred"), (-0.16, 1.90, (0.043, 0.032, 0.039), "alloy"), (0.18, 1.80, (0.043, 0.032, 0.039), "lampamber"))  # pairs on the roof: (x, length, half widths at tip, waist and tail, colour)


def body() -> Field:
    hull = Solid(
        top=SHOULDER, waist=flat(0.60), base=flat(-0.25),
        half=Spline((-2.30, 0.775), (-1.2, 0.838), (0.0, 0.850), (0.9, 0.840), (1.6, 0.806), (2.20, 0.735)), front=NOSE, back=TAIL,
        side=5.2, up=8.0, down=3.0, nose=12.0, tail=18.0, tuck=0.06)
    cabin = Solid(
        top=Spline((-1.60, 1.325), (-1.0, 1.382), (-0.4, 1.404), (0.1, 1.398), (0.7, 1.345)), waist=flat(0.80), base=flat(0.1), half=Spline((-1.70, 0.690), (-1.0, 0.758), (-0.1, 0.790), (0.9, 0.748)),
        front=Spline((0.90, 1.080), (1.00, 0.912), (1.18, 0.618), (1.32, 0.375), (1.42, 0.200)), back=Spline((0.92, -1.830), (1.02, -1.660), (1.20, -1.365), (1.33, -1.130), (1.42, -0.970)),
        middle=-0.35, side=5.8, up=7.0, nose=10.0, tail=10.0, taper=0.225, blend=0.045)
    return Field(hull, cabin)


def windows(s: kit.BodyShell) -> dict:
    return {
        "front glass": (s.side([(0.690, 0.944, 0.030), (-0.232, 0.950, 0.024), (-0.232, 1.316, 0.030), (0.136, 1.312, 0.070)]), True, None),
        "rear glass": (s.side([(-0.336, 0.952, 0.024), (-0.990, 0.972, 0.030), (-0.868, 1.290, 0.060), (-0.336, 1.316, 0.030)]), True, None),
        "last glass": (s.side([(-1.118, 0.980, 0.022), (-1.420, 0.990, 0.022), (-1.110, 1.200, 0.030), (-1.032, 1.206, 0.022)]), True, None),
        "screen": (s.pane("front", 0.956, 1.312, 0.722, 0.560, 0.045, (0.014, 0.018)), False, (0, 1.20, 0.5)),
        "backlight": (s.pane("rear", 0.998, 1.284, 0.620, 0.520, 0.050, (0.010, 0.016)), False, (0, 1.15, -1.45)),
    }


HEAD = [(0.340, 0.622, 0.006), (0.640, 0.628, 0.006), (0.640, 0.750, 0.006), (0.340, 0.732, 0.006)]
SIGNAL = [(0.655, 0.629, 0.006), (0.724, 0.632, 0.010), (0.722, 0.752, 0.010), (0.655, 0.750, 0.006)]
STERN = (("rear", 0.360, 0.690, 0.012), ("side", -2.030, 0.690, 0.016), ("side", -2.000, 0.846, 0.020), ("rear", 0.360, 0.846, 0.012))  # a broad band round the corner
STERN_AMBER = (("rear", 0.610, 0.721, 0.004), ("side", -2.056, 0.721, 0.006), ("side", -2.036, 0.824, 0.006), ("rear", 0.610, 0.824, 0.004))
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
    s.curve("lower edge", np.concatenate([nose, low, stern]), kit.EDGE, kit.EDGE_AT, closed=False, inside=(0.5, 0.05, 0), chord=0.0015)
    for name, y, ahead, stop in (("front bumper", BUMPER, True, FRONT + ARCH + 0.032), ("rear bumper", SKIRT, False, REAR - ARCH - 0.032)):
        modern.cap(s, name, y, 0.273 if ahead else 0.327, stop, ahead, PROUD, token="paint")
    s.curve("front door", s.side([(0.846, 0.292, 0.045), (-0.277, 0.292, 0.030), (-0.277, 1.354, 0.035), (0.128, 1.350, 0.090), (0.760, 0.946, 0.060), (0.848, 0.845, 0.080)]), kit.GAP, *kit.GAP_AT)
    s.curve("rear door", s.side([(-0.302, 0.292, 0.030), (-0.795, 0.292, 0.060), (-0.895, 0.560, 0.200), (-1.040, 0.850, 0.140), (-1.054, 0.985, 0.060), (-0.925, 1.330, 0.060), (-0.302, 1.354, 0.030)]), kit.GAP, *kit.GAP_AT)
    glass = {name: s.curve(name, line, modern.RUBBER, *modern.RUBBER_AT, closed=closed, inside=inside, chord=0.0010) for name, (line, closed, inside) in windows(s).items()}
    s.curve("bonnet", s.path(("near", 0, 0.784, 2.080), ("near", 0.500, 0.782, 2.060), ("near", 0.690, 0.790, 1.980, 0.035), ("near", 0.748, 0.830, 1.70), ("near", 0.746, 0.874, 1.050, 0.050), ("near", 0.40, 0.886, 1.105), ("near", 0, 0.888, 1.118)), kit.GAP, *kit.GAP_AT, closed=False, inside=(0, 0.9, 1.6), chord=0.0010)
    s.curve("boot", s.path(("near", 0, 0.942, -1.880), ("near", 0.52, 0.940, -1.880), ("near", 0.708, 0.925, -1.905, 0.040), ("near", 0.690, 0.905, -2.090), ("rear", 0.655, 0.880, 0.020), ("rear", 0.322, 0.878, 0.020), ("rear", 0.318, 0.634, 0.030), ("rear", 0, 0.632)), kit.GAP, *kit.GAP_AT, closed=False, inside=(0, 0.9, -2.1), chord=0.0010)
    s.curve("grille", s.pane("front", 0.632, 0.734, 0.314, 0.314, 0.012), modern.JOINT[:2], modern.JOINT_AT[0], closed=False, inside=(0, 0.66, 2.1), chord=0.0008)
    for name, view, ring in (("head lamp", "front", HEAD), ("signal", "front", SIGNAL)):
        s.curve(name, s.lift(view, modern.outline(ring)), modern.JOINT, *modern.JOINT_AT, chord=0.0008)
    s.curve("tail lamp", s.path(*STERN, closed=True), modern.JOINT, *modern.JOINT_AT, chord=0.0008)
    s.curve("amber", s.path(*STERN_AMBER, closed=True), SEAM, -0.0016, 0.0016, chord=0.0008)
    for view, at, token, out in (("side", (0.3, 0.6), "paint", 0), ("side", (-0.6, 0.6), "paint", 0), ("side", (-1.7, 0.80), "paint", 0), ("top", (0.05, 1.5), "paint", 0), ("rear", (0.05, 0.80), "paint", 0),
            ("side", (0.0, 1.15), "glass", modern.RUBBER_GLASS), ("side", (-0.6, 1.15), "glass", modern.RUBBER_GLASS), ("side", (-1.16, 1.05), "glass", modern.RUBBER_GLASS), ("front", (0.05, 1.18), "glass", modern.RUBBER_GLASS), ("rear", (0.05, 1.15), "glass", modern.RUBBER_GLASS),
            ("front", (0.10, 0.42), "paint", PROUD), ("rear", (0.10, 0.42), "paint", PROUD), ("front", (0.50, 0.660), "glass", modern.PANE_IN), ("front", (0.690, 0.670), "lampamber", modern.PANE_IN),
            ("rear", (0.50, 0.75), "lampred", modern.PANE_IN), ("rear", (0.660, 0.765), "lampamber", modern.PANE_IN)):
        s.seed(view, at, token, out)
    modern.run_lines(s, [lambda z, d=d: SHOULDER(z) - d for d in (0.215, 0.170, 0.130, 0.095, 0.065, 0.040, 0.014)], -1.98, 1.72)
    return s, s.build()


def lining() -> Faces:
    s = kit.BodyShell(body().grown(-0.034), chord=0.006, sizes=(0.07, 0.32), **CHART)
    drawn = modern.moved_in(body(), windows(kit.BodyShell(body(), **CHART)), 0.034)
    glass = {name: s.curve(name, line, [Leg((-0.006, 0), (0.012, 0.024), "cloth", (0.7, -0.7), (1, 0))], -0.006, closed=closed, inside=inside, chord=0.0026) for name, (line, closed, inside) in drawn.items()}
    s.curve("tub", s.tub(glass["screen"], glass["backlight"], 0.024, (0.74, 0.76), (0.72, 0.34), (-0.80, 0.34), (-0.90, 0.76), (-1.42, 0.82)), [], 0.0, closed=False, inside=(0, 1.4, -0.3), chord=0.006)
    s.seed("top", (0.05, -0.3), "cloth", inwards=True)
    return s.build()


def fittings(s: kit.BodyShell) -> tuple[Faces, Faces]:
    """What is bolted to the body: (the left side's half, to be mirrored; what stands once)."""
    left, once = Faces(), Faces()
    left.extend(modern.fluted(s, modern.outline(HEAD)))
    # Grille: a dark opening with three level bars in the body's colour.
    deep = float(s.lift("front", [(0.314, 0.68)])[0][2]) - 0.080
    sides, box = modern.tray(s, 0.312, 0.634, 0.732, deep)
    left.extend(sides)
    once.extend(box)
    once.extend(kit.plate([(-0.312, 0.634, deep + 0.004), (0.312, 0.634, deep + 0.004), (0.312, 0.732, deep + 0.004), (-0.312, 0.732, deep + 0.004)], "radiator", (0, 0, 1), (0.0, 0.0, 1.0, 0.3)))
    x = 0.312 * np.sin(np.linspace(-1, 1, 13) * np.pi / 2)
    for y in (0.658, 0.683, 0.708):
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
    once.extend(kit.lens_plate(p + n * (PROUD + 0.012), unit(n * (1, 0.3, 1)), (0, 1, 0), "plate2"))
    for ahead, y in ((True, 0.520), (False, 0.548)):  # a black strip all round each
        reach = FRONT + ARCH + 0.055 if ahead else REAR - ARCH - 0.055
        rib, _ = kit.bumper(s, ahead, y, PROUD - 0.006, reach, height=0.050, token="plastic", stiff=11)
        once.extend(rib)
    p, n = s.place("rear", 0.0, 0.752)
    once.extend(kit.lens_plate(p + n * 0.010, n, (0, 1, 0), "plate2"))
    p, n = s.place("rear", 0.0, 0.862)
    once.extend(modern.handle(p, n, (1, 0, 0), 0.300))
    for z0, z1 in ((0.944, 0.868), (0.826, -0.262), (-0.317, -0.870)):
        zs = np.linspace(z0, z1, max(4, round((z0 - z1) / 0.06)))
        lead = s.lift("side", np.stack([zs, np.full_like(zs, 0.532)], -1))
        left.extend(kit.swept(lead, s.field.normal(lead), (0, 1, 0), [(-0.003, -0.030), (0.007, -0.027), (0.0115, -0.018), (0.0115, 0.018), (0.007, 0.027), (-0.003, 0.030)], "plastic"))
    for z in (-0.165, -0.915):
        p, n = s.place("side", z, 0.862)
        left.extend(modern.handle(p, n, (0, 0, 1)))
    once.extend(modern.dark(kit.wipers(s, (0.500, 0.940), (0.255, 1.008), (-0.010, 1.010))))
    once.extend(modern.dark(kit.wipers(s, (-0.020, 0.944), (-0.275, 1.008), (-0.560, 1.000))))
    left.extend(modern.door_mirror(s, 0.575, 0.968, (0.200, 0.125), 0.030, "paint"))
    left.extend(modern.sail(s, [(0.672, 0.932), (0.520, 0.932), (0.520, 1.050)]))
    # The aerial.
    a = s.lift("top", [(0.0, -0.05)])[0]
    once.extend(kit.rod([a, a + (0, 0.012, 0), a + (0, 0.30, -0.42)], 0.0028, "black", 5)).extend(kit.dome(a, (0, 1, 0), 0.018, "plastic"))
    once.extend(kit.tail_pipe((-0.46, 0.225, -1.70), (-0.46, 0.218, -2.140), 0.020))
    once.extend(modern.flap(s, (-1.560, 0.830), 0.066, side=-1))
    once.extend(modern.floor(s, 0.306, ARCH, 0.63))
    for z in (FRONT, REAR):
        left.extend(modern.well(s, z, AXLE + 0.010, ARCH + 0.013, 0.43, 0.275))
    return left, once


def cabin() -> tuple[Faces, Faces]:
    left, once = Faces(), Faces()
    once.extend(kit.sheet([(-0.70, 0.320, -1.10), (-0.70, 0.320, 0.74), (0.70, 0.320, 0.74), (0.70, 0.320, -1.10)], "mat", (0, 1, 0)))
    once.extend(kit.sheet([(-0.67, 0.320, 0.735), (0.67, 0.320, 0.735), (0.64, 0.84, 0.760), (-0.64, 0.84, 0.760)], "black", (0, 0, -1)))
    once.extend(kit.dashboard(0.660, 0.560, 0.945, 0.200, 0.340, 0.56, 0.35, token="plastic"))
    once.extend(kit.inside_mirror((0.0, 1.268, 0.330)).repainted({"bakelite": "plastic"}))
    left.extend(kit.sun_visor((0.270, 1.305, 0.225), 0.32))
    once.extend(modern.dark(kit.steering_wheel((0.35, 0.900, 0.310), (0, 0.42, -0.91), 0.185)))
    left.extend(modern.seat(0.350, 0.150, 0.500, 0.520, 68, 0.58))
    once.extend(kit.cushion((0, 0.510, -0.800), (1.28, 0.18, 0.48), "seat", 0.025))
    once.extend(kit.cushion((0, 0.790, -1.060), (1.24, 0.12, 0.54), "seat", 0.030, kit.pitched(70)))
    left.extend(kit.cushion((0.33, 1.055, -1.165), (0.26, 0.08, 0.09), "seat", 0.015, kit.pitched(70)))
    once.extend(kit.sheet([(-0.60, 0.975, -1.14), (0.60, 0.975, -1.14), (0.54, 0.985, -1.62), (-0.54, 0.985, -1.62)], "cloth", (0, 1, 0)))  # the shelf behind the bench
    return left, once


def parts() -> tuple:
    """(shell, whole body, one wheel)"""
    shell, half = skin()
    left, once = fittings(shell)
    inside, furniture = cabin()
    half.extend(left).extend(lining()).extend(inside)
    return shell, Faces().extend(half).extend(half.mirrored()).extend(once).extend(furniture), modern.trim_wheel(RADIUS, 0.180, RIM, holes=20)


def look(paint: str = "Mandarin") -> kit.VehicleBuilder:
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
    modern.ski_rack(b, shell, paint, (0.02, -0.75), 0.54, 0.95, SKIS, 0.0, "alloy")
    return b


def build() -> None:
    shell, whole, wheel = parts()
    lids = [((0.0, 1.520), (0.720, 0.460), 0.046, 4.2, ((2, 0.020, 0.7), (5, 0.026, 1.3), (7, 0.018, 0.2), (11, 0.010, 1.1))), ((0.0, -0.420), (0.570, 0.580), 0.075, 4.0, ((3, 0.016, 1.9), (5, 0.012, 1.0), (9, 0.010, 0.4))),
        ((0.0, -1.985), (0.640, 0.100), 0.034, 3.6, ((2, 0.03, 0.2), (5, 0.03, 1.4), (8, 0.02, 0.6)))]
    kit.states(__file__, "SmoothSaloon", whole, kit.set_of_wheels((FRONT, REAR), (TRACK, TRACK), AXLE, wheel), wheel, kit.night_of_snow(body(), CHART, shell, *lids),
        lambda b, paint: modern.ski_rack(b, shell, paint, (0.02, -0.75), 0.54, 0.95, SKIS, 0.0, "alloy"), first=("Mandarin", "Marine", "Silver"), paints=("Mandarin", "Marine", "Silver"))


if __name__ == "__main__":
    build()
