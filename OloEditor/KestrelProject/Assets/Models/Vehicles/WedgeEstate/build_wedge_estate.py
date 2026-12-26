"""KESTREL five-door estate of about 1990.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_wedge_estate.py

An invented car; README.md beside this file says what makes it its own shape. It drives to +Z.
"""

import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_modern_car_kit as modern  # noqa: E402
import kestrel_vehicle_kit as kit  # noqa: E402
from kestrel_shell import Faces, Field, Leg, Solid, Spline, arc, flat, unit  # noqa: E402

FRONT, REAR = 1.335, -1.285  # the axles
RADIUS, RIM, TRACK = 0.305, 0.192, 0.722
AXLE = RADIUS - kit.SUNK
ARCH = 0.352
CHORD, TURN = 0.0016, 0.200
CHART = dict(axis=(-1.48, 1.48), height=0.36, radius=0.72)
NOSE = Spline((0.15, 2.080), (0.35, 2.160), (0.52, 2.180), (0.68, 2.168), (0.78, 2.145), (0.86, 2.090))
TAIL = Spline((0.15, -2.110), (0.38, -2.215), (0.55, -2.225), (0.80, -2.190), (0.98, -2.155))
SHOULDER = Spline((-2.30, 0.892), (-1.2, 0.896), (0.0, 0.890), (0.8, 0.884), (1.3, 0.864), (1.8, 0.828), (2.20, 0.790))  # the body's upper line under the windows, falling to the nose
PROUD = 0.030  # how far the plastic stands out
BUMPER, SKIRT = 0.552, 0.602  # the upper edge of the plastic, in front and behind

SKIS = ((-0.32, 1.95, (0.043, 0.032, 0.039), "lampred"), (-0.16, 1.90, (0.043, 0.032, 0.039), "alloy"), (0.18, 1.80, (0.043, 0.032, 0.039), "lampamber"))  # pairs on the roof: (x, length, half widths at tip, waist and tail, colour)


def body() -> Field:
    hull = Solid(
        top=SHOULDER, waist=flat(0.58), base=flat(-0.25),
        half=Spline((-2.30, 0.800), (-1.2, 0.835), (0.0, 0.845), (0.9, 0.836), (1.6, 0.810), (2.20, 0.760)), front=NOSE, back=TAIL,
        side=6.5, up=11.0, down=3.0, nose=18.0, tail=30.0, tuck=0.06)
    cabin = Solid(
        top=Spline((-2.20, 1.392), (-1.5, 1.428), (-0.6, 1.447), (0.1, 1.435), (0.7, 1.375)), waist=flat(0.80), base=flat(0.1), half=Spline((-2.20, 0.745), (-1.2, 0.778), (-0.1, 0.788), (0.9, 0.748)),
        front=Spline((0.90, 1.030), (1.00, 0.872), (1.18, 0.590), (1.34, 0.338), (1.45, 0.165)), back=Spline((0.90, -2.200), (1.02, -2.172), (1.20, -2.110), (1.36, -2.048), (1.48, -1.996)),
        middle=-0.6, side=6.5, up=8.5, nose=11.0, tail=30.0, taper=0.225, blend=0.035)
    return Field(hull, cabin)


def windows(s: kit.BodyShell) -> dict:
    return {
        "front glass": (s.side([(0.650, 0.918, 0.030), (-0.232, 0.916, 0.024), (-0.232, 1.352, 0.030), (0.125, 1.350, 0.060)]), True, None),
        "rear glass": (s.side([(-0.336, 0.916, 0.024), (-1.068, 0.922, 0.030), (-0.972, 1.350, 0.035), (-0.336, 1.350, 0.030)]), True, None),
        "load glass": (s.side([(-1.186, 0.924, 0.030), (-1.940, 0.932, 0.045), (-1.775, 1.330, 0.050), (-1.090, 1.350, 0.035)]), True, None),
        "screen": (s.pane("front", 0.932, 1.348, 0.695, 0.518, 0.045, (0.014, 0.018)), False, (0, 1.20, 0.5)),
        "backlight": (s.pane("rear", 0.960, 1.292, 0.640, 0.505, 0.055, (0.004, 0.014)), False, (0, 1.2, -2.0)),
    }


HEAD = [(0.368, 0.602, 0.006), (0.676, 0.602, 0.006), (0.676, 0.748, 0.006), (0.368, 0.748, 0.006)]
SIGNAL = [(0.690, 0.602, 0.006), (0.764, 0.602, 0.010), (0.762, 0.748, 0.010), (0.690, 0.748, 0.006)]
STERN = (("rear", 0.590, 0.648, 0.012), ("side", -2.085, 0.648, 0.012), ("side", -2.065, 0.858, 0.012), ("rear", 0.590, 0.858, 0.012))  # round the corner
STERN_AMBER = (("rear", 0.602, 0.738, 0.004), ("side", -2.108, 0.738, 0.004), ("side", -2.104, 0.792, 0.004), ("rear", 0.602, 0.792, 0.004))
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
        modern.cap(s, name, y, 0.273 if ahead else 0.327, stop, ahead, PROUD)
    s.curve("front door", s.side([(0.846, 0.292, 0.045), (-0.277, 0.292, 0.030), (-0.277, 1.388, 0.035), (0.112, 1.388, 0.080), (0.742, 0.920, 0.060), (0.842, 0.830, 0.080)]), kit.GAP, *kit.GAP_AT)
    s.curve("rear door", s.side([(-0.302, 0.292, 0.030), (-0.800, 0.292, 0.060), (-0.905, 0.560, 0.200), (-1.112, 0.830, 0.140), (-1.122, 0.950, 0.060), (-1.022, 1.386, 0.035), (-0.302, 1.388, 0.030)]), kit.GAP, *kit.GAP_AT)
    glass = {name: s.curve(name, line, modern.RUBBER, *modern.RUBBER_AT, closed=closed, inside=inside, chord=0.0010) for name, (line, closed, inside) in windows(s).items()}
    s.curve("bonnet", s.path(("near", 0, 0.786, 2.105), ("near", 0.500, 0.784, 2.095), ("near", 0.712, 0.788, 2.030, 0.035), ("near", 0.752, 0.828, 1.72), ("near", 0.746, 0.872, 0.985, 0.050), ("near", 0.40, 0.884, 1.040), ("near", 0, 0.886, 1.052)), kit.GAP, *kit.GAP_AT, closed=False, inside=(0, 0.9, 1.6), chord=0.0010)
    s.curve("tailgate", s.lift("rear", kit.rounded([(0, 0.628), (0.550, 0.628, 0.030), (0.554, 0.880, 0.026), (0.678, 0.906, 0.034), (0.545, 1.334, 0.050), (0, 1.350)], closed=False)), kit.GAP, *kit.GAP_AT, closed=False, inside=(0, 0.8, -2.2), chord=0.0010)
    s.curve("grille", s.pane("front", 0.614, 0.738, 0.344, 0.344, 0.012), modern.JOINT[:2], modern.JOINT_AT[0], closed=False, inside=(0, 0.64, 2.1), chord=0.0008)
    for name, view, ring in (("head lamp", "front", HEAD), ("signal", "front", SIGNAL)):
        s.curve(name, s.lift(view, modern.outline(ring)), modern.JOINT, *modern.JOINT_AT, chord=0.0008)
    s.curve("tail lamp", s.path(*STERN, closed=True), modern.JOINT, *modern.JOINT_AT, chord=0.0008)
    s.curve("amber", s.path(*STERN_AMBER, closed=True), SEAM, -0.0016, 0.0016, chord=0.0008)
    for view, at, token, out in (("side", (0.3, 0.6), "paint", 0), ("side", (-0.6, 0.6), "paint", 0), ("side", (-1.7, 0.80), "paint", 0), ("top", (0.05, 1.5), "paint", 0), ("rear", (0.05, 0.80), "paint", 0),
            ("side", (0.0, 1.18), "glass", modern.RUBBER_GLASS), ("side", (-0.7, 1.18), "glass", modern.RUBBER_GLASS), ("side", (-1.5, 1.18), "glass", modern.RUBBER_GLASS), ("front", (0.05, 1.20), "glass", modern.RUBBER_GLASS), ("rear", (0.05, 1.20), "glass", modern.RUBBER_GLASS),
            ("front", (0.10, 0.42), "plastic", PROUD), ("rear", (0.10, 0.42), "plastic", PROUD), ("front", (0.55, 0.645), "glass", modern.PANE_IN), ("front", (0.735, 0.650), "lampamber", modern.PANE_IN),
            ("rear", (0.66, 0.70), "lampred", modern.PANE_IN), ("rear", (0.66, 0.765), "lampamber", modern.PANE_IN)):
        s.seed(view, at, token, out)
    modern.run_lines(s, [lambda z, d=d: SHOULDER(z) - d for d in (0.215, 0.170, 0.130, 0.095, 0.065, 0.040)], -1.98, 1.72)
    return s, s.build()


def lining() -> Faces:
    s = kit.BodyShell(body().grown(-0.034), chord=0.006, sizes=(0.07, 0.32), **CHART)
    drawn = modern.moved_in(body(), windows(kit.BodyShell(body(), **CHART)), 0.034)
    glass = {name: s.curve(name, line, [Leg((-0.006, 0), (0.012, 0.024), "cloth", (0.7, -0.7), (1, 0))], -0.006, closed=closed, inside=inside, chord=0.0026) for name, (line, closed, inside) in drawn.items()}
    s.curve("tub", s.tub(glass["screen"], glass["backlight"], 0.024, (0.74, 0.76), (0.72, 0.34), (-0.80, 0.34), (-0.90, 0.74), (-1.86, 0.76)), [], 0.0, closed=False, inside=(0, 1.4, -0.3), chord=0.006)
    s.seed("top", (0.05, -0.3), "cloth", inwards=True)
    return s.build()


def fittings(s: kit.BodyShell) -> tuple[Faces, Faces]:
    """What is bolted to the body: (the left side's half, to be mirrored; what stands once)."""
    left, once = Faces(), Faces()
    left.extend(modern.fluted(s, modern.outline(HEAD)))
    # Grille: a dark opening with three level bars in the body's colour.
    deep = float(s.lift("front", [(0.344, 0.66)])[0][2]) - 0.080
    sides, box = modern.tray(s, 0.342, 0.616, 0.736, deep)
    left.extend(sides)
    once.extend(box)
    once.extend(kit.plate([(-0.342, 0.616, deep + 0.004), (0.342, 0.616, deep + 0.004), (0.342, 0.736, deep + 0.004), (-0.342, 0.736, deep + 0.004)], "radiator", (0, 0, 1), (0.0, 0.0, 1.0, 0.3)))
    x = 0.342 * np.sin(np.linspace(-1, 1, 13) * np.pi / 2)
    for y in (0.646, 0.676, 0.706):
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
    once.extend(kit.lens_plate(p + n * (PROUD + 0.012), unit(n * (1, 0.3, 1)), (0, 1, 0), "plate1"))
    for ahead, y in ((True, 0.505), (False, 0.530)):  # a rib all round the upper third of each
        reach = FRONT + ARCH + 0.055 if ahead else REAR - ARCH - 0.055
        rib, _ = kit.bumper(s, ahead, y, PROUD - 0.006, reach, height=0.050, token="plastic", stiff=11)
        once.extend(rib)
        for down in (0.052, 0.076, 0.100):  # and three thin ones under it
            rib, _ = kit.bumper(s, ahead, y - down, PROUD - 0.017, reach, height=0.013, token="plastic", stiff=11)
            s.bumpers.pop()
            once.extend(rib)
    p, n = s.place("rear", 0.0, 0.760)
    once.extend(kit.lens_plate(p + n * 0.010, n, (0, 1, 0), "plate1"))
    p, n = s.place("rear", 0.0, 0.852)
    once.extend(modern.handle(p, n, (1, 0, 0), 0.300))
    for z0, z1 in ((0.950, 0.866), (0.826, -0.262), (-0.317, -0.870)):
        zs = np.linspace(z0, z1, max(4, round((z0 - z1) / 0.06)))
        lead = s.lift("side", np.stack([zs, np.full_like(zs, 0.532)], -1))
        left.extend(kit.swept(lead, s.field.normal(lead), (0, 1, 0), [(-0.003, -0.030), (0.007, -0.027), (0.0115, -0.018), (0.0115, 0.018), (0.007, 0.027), (-0.003, 0.030)], "plastic"))
    for z in (-0.165, -0.945):
        p, n = s.place("side", z, 0.842)
        left.extend(modern.handle(p, n, (0, 0, 1)))
    once.extend(modern.dark(kit.wipers(s, (0.500, 0.918), (0.255, 0.988), (-0.010, 0.990))))
    once.extend(modern.dark(kit.wipers(s, (-0.020, 0.922), (-0.275, 0.988), (-0.560, 0.980))))
    left.extend(modern.door_mirror(s, 0.560, 0.946, (0.195, 0.118), 0.030))
    left.extend(modern.sail(s, [(0.655, 0.906), (0.500, 0.906), (0.500, 1.032)]))
    # Roof rails on three feet, the aerial, the wiper on the tailgate.
    rail = np.array([(z, 1.418) for z in np.linspace(0.02, -1.86, 24)])
    p = s.lift("top", [(0.560, z) for z, _ in rail])
    t = np.linspace(0, 1, len(p))
    p = p + np.array([0, 1.0, 0]) * (0.046 * np.clip(np.minimum(t, 1 - t) / 0.07, 0, 1) ** 0.5)[:, None]
    left.extend(kit.rod(p, 0.0135, "plastic", 8))
    foot = s.lift("top", [(0.560, -0.92)])[0]
    left.extend(kit.rod([foot, foot + (0, 0.046, 0)], 0.015, "plastic", 8, caps=False))
    a = s.lift("top", [(0.0, -0.05)])[0]
    once.extend(kit.rod([a, a + (0, 0.012, 0), a + (0, 0.30, -0.42)], 0.0028, "black", 5)).extend(kit.dome(a, (0, 1, 0), 0.018, "plastic"))
    pivot = s.lift("rear", [(0.0, 0.930)])[0]
    n = s.field.normal(pivot[None])[0]
    blade = s.lift("rear", np.linspace((0.02, 1.020), (0.42, 1.012), 7))
    once.extend(kit.turned(pivot, n, [("plastic", [(0.018, -0.002), (0.018, 0.022), (0.0, 0.026)])], 12)).extend(kit.rod([pivot + n * 0.020, blade[3] + n * 0.014], 0.006, "plastic", 6))
    once.extend(kit.swept(blade + n * modern.RUBBER_GLASS, (0, 1, 0), n, [(0.0035, 0.001), (0.0035, 0.014), (-0.0035, 0.014), (-0.0035, 0.001)], "rubber"))
    once.extend(kit.tail_pipe((-0.46, 0.225, -1.70), (-0.46, 0.218, -2.170), 0.020))
    once.extend(modern.flap(s, (-1.520, 0.800), 0.066, side=-1))
    pan = [(-0.70, -1.62), (-0.54, -2.06), (0.54, -2.06), (0.70, -1.62), (0.72, 1.64), (0.54, 2.02), (-0.54, 2.02), (-0.72, 1.64)]
    for y, way in ((0.262, -1), (0.265, 1)):
        once.extend(kit.sheet([(x_, y, z) for x_, z in pan], "black", (0, way, 0)))
    for up, way in ((0.258, -1), (0.261, 1)):  # out to the sills between the wheels
        once.extend(kit.sheet([(-0.800, up, REAR + ARCH + 0.03), (-0.800, up, FRONT - ARCH - 0.03), (0.800, up, FRONT - ARCH - 0.03), (0.800, up, REAR + ARCH + 0.03)], "black", (0, way, 0)))
    for z in (FRONT, REAR):
        left.extend(modern.well(s, z, AXLE + 0.010, ARCH + 0.013, 0.43, 0.275))
    return left, once


def cabin() -> tuple[Faces, Faces]:
    left, once = Faces(), Faces()
    once.extend(kit.sheet([(-0.70, 0.320, -1.10), (-0.70, 0.320, 0.74), (0.70, 0.320, 0.74), (0.70, 0.320, -1.10)], "mat", (0, 1, 0)))
    once.extend(kit.sheet([(-0.67, 0.320, 0.735), (0.67, 0.320, 0.735), (0.64, 0.84, 0.760), (-0.64, 0.84, 0.760)], "black", (0, 0, -1)))
    once.extend(kit.dashboard(0.660, 0.560, 0.945, 0.200, 0.340, 0.56, 0.35, token="plastic"))
    once.extend(kit.inside_mirror((0.0, 1.305, 0.300)).repainted({"bakelite": "plastic"}))
    left.extend(kit.sun_visor((0.270, 1.345, 0.200), 0.32))
    once.extend(modern.dark(kit.steering_wheel((0.35, 0.900, 0.310), (0, 0.42, -0.91), 0.185)))
    left.extend(modern.seat(0.350, 0.150, 0.500, 0.520, 68, 0.58))
    once.extend(kit.cushion((0, 0.510, -0.800), (1.28, 0.18, 0.48), "seat", 0.025))
    once.extend(kit.cushion((0, 0.800, -1.090), (1.24, 0.12, 0.56), "seat", 0.030, kit.pitched(70)))
    left.extend(kit.cushion((0.33, 1.090, -1.215), (0.26, 0.08, 0.13), "seat", 0.015, kit.pitched(70)))
    once.extend(kit.sheet([(-0.62, 0.930, -1.22), (0.62, 0.930, -1.22), (0.60, 0.930, -2.05), (-0.60, 0.930, -2.05)], "plastic", (0, 1, 0)))  # the cover over the luggage
    return left, once


def parts() -> tuple:
    """(shell, whole body, one wheel)"""
    shell, half = skin()
    left, once = fittings(shell)
    inside, furniture = cabin()
    half.extend(left).extend(lining()).extend(inside)
    return shell, Faces().extend(half).extend(half.mirrored()).extend(once).extend(furniture), modern.trim_wheel(RADIUS, 0.180, RIM)


def look(paint: str = "Marine") -> kit.VehicleBuilder:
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
    modern.ski_rack(b, shell, paint, (-0.20, -1.20), 0.56, 0.42, SKIS, 0.046, "alloy")
    return b


def build() -> None:
    shell, whole, wheel = parts()
    lids = [((0.0, 1.520), (0.720, 0.460), 0.046, 4.2, ((2, 0.020, 0.7), (5, 0.026, 1.3), (7, 0.018, 0.2), (11, 0.010, 1.1))), ((0.0, -0.880), (0.500, 1.000), 0.075, 4.4, ((3, 0.012, 1.9), (5, 0.012, 1.0), (9, 0.010, 0.4)))]
    kit.states(__file__, "WedgeEstate", whole, kit.set_of_wheels((FRONT, REAR), (TRACK, TRACK), AXLE, wheel), wheel, kit.night_of_snow(body(), CHART, shell, *lids),
        lambda b, paint: modern.ski_rack(b, shell, paint, (-0.20, -1.20), 0.56, 0.42, SKIS, 0.046, "alloy"), first=("Marine", "Silver", "Mandarin"), paints=("Mandarin", "Marine", "Silver"))


if __name__ == "__main__":
    build()
