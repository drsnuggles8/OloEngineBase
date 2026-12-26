"""KESTREL two-door saloon of about 1975.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_angular_saloon.py

An invented car; README.md beside this file says what makes it its own shape. It drives to +Z.
"""

import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_modern_car_kit as modern  # noqa: E402
import kestrel_vehicle_kit as kit  # noqa: E402
from kestrel_shell import Faces, Field, Leg, Solid, Spline, arc, flat, unit  # noqa: E402

FRONT, REAR = 1.235, -1.185  # the axles
RADIUS, RIM, TRACK = 0.292, 0.178, 0.668
AXLE = RADIUS - kit.SUNK
ARCH = 0.335
LAMP = (0.560, 0.672)
CHORD, TURN = 0.0015, 0.200
CHART = dict(axis=(-1.35, 1.35), height=0.34, radius=0.70)
NOSE = Spline((0.15, 1.930), (0.40, 2.010), (0.62, 2.045), (0.80, 2.035), (0.92, 1.970))  # leans forward to the bonnet's edge
TAIL = Spline((0.15, -1.930), (0.40, -2.015), (0.65, -2.040), (0.82, -2.025), (0.95, -1.950))
BELT = Spline((-2.0, 0.776), (-1.0, 0.794), (0.0, 0.800), (1.0, 0.788), (2.0, 0.738))  # one straight pressed line from lamp to lamp

SKIS = ((-0.30, 1.95, (0.041, 0.034, 0.038), "lampred"), (-0.15, 1.90, (0.041, 0.034, 0.038), "lampred"), (0.20, 1.80, (0.041, 0.034, 0.038), "plastic"))  # pairs on the roof: (x, length, half widths at tip, waist and tail, colour)


def body() -> Field:
    hull = Solid(
        top=Spline((-2.10, 0.848), (-1.5, 0.868), (-1.0, 0.872), (0.0, 0.870), (0.8, 0.866), (1.4, 0.840), (2.10, 0.796)), waist=flat(0.62), base=flat(-0.25),
        half=Spline((-2.10, 0.758), (-1.2, 0.782), (0.0, 0.798), (0.9, 0.790), (1.5, 0.778), (2.10, 0.762)), front=NOSE, back=TAIL,
        side=9.0, up=15.0, down=3.0, nose=34.0, tail=40.0, tuck=0.05)
    cabin = Solid(
        top=Spline((-1.50, 1.290), (-0.9, 1.345), (-0.3, 1.372), (0.2, 1.368), (0.8, 1.335)), waist=flat(0.78), base=flat(0.1), half=Spline((-1.50, 0.680), (-0.8, 0.728), (-0.1, 0.742), (0.8, 0.708)),
        front=Spline((0.88, 1.075), (0.98, 0.915), (1.15, 0.670), (1.30, 0.455), (1.40, 0.330)), back=Spline((0.88, -1.640), (0.98, -1.500), (1.15, -1.285), (1.30, -1.095), (1.40, -0.980)),
        middle=-0.25, side=7.0, up=8.0, nose=11.0, tail=9.0, taper=0.205, blend=0.020)

    def ridge(p):  # the bonnet's middle, and one line to either side of it, run from the windscreen to the grille
        x, z = np.abs(p[:, 0]), p[:, 2]
        return (0.007 * np.exp(-((x / 0.055) ** 2)) + 0.005 * np.exp(-(((x - 0.47) / 0.040) ** 2))) * np.clip((z - 1.00) / 0.35, 0, 1) * (p[:, 1] > 0.70)

    return Field(hull, cabin, features=[ridge], creases=[kit.crest(BELT, 0.0055, 0.034, (-1.93, 1.93), 0.16), kit.arch_band(FRONT, AXLE + 0.012, ARCH + 0.040, 0.0070), kit.arch_band(REAR, AXLE + 0.012, ARCH + 0.040, 0.0070)])


def windows(s: kit.BodyShell) -> dict:
    return {
        "front glass": (s.side([(0.650, 0.905, 0.030), (-0.405, 0.903, 0.026), (-0.405, 1.284, 0.030), (0.250, 1.286, 0.050)]), True, None),
        "rear glass": (s.side([(-0.507, 0.903, 0.026), (-1.200, 0.909, 0.040), (-0.930, 1.246, 0.090), (-0.507, 1.282, 0.030)]), True, None),
        "screen": (s.pane("front", 0.928, 1.302, 0.655, 0.525, 0.045, (0.012, 0.018)), False, (0, 1.15, 0.6)),
        "backlight": (s.pane("rear", 0.930, 1.268, 0.630, 0.515, 0.050, (0.010, 0.018)), False, (0, 1.13, -1.2)),
    }


TAIL_LAMP = [(0.425, 0.592, 0.012), (0.690, 0.592, 0.012), (0.690, 0.726, 0.012), (0.425, 0.726, 0.012)]
AMBER = [(0.612, 0.608, 0.006), (0.673, 0.608, 0.006), (0.673, 0.710, 0.006), (0.612, 0.710, 0.006)]
FRAME = [Leg((-0.0120, 0), (-0.0095, 0.0060), "chrome", (-1, 0.3), (-0.5, 0.85)), Leg((-0.0095, 0.0060), (-0.0030, 0.0070), "chrome", (-0.5, 0.85), (0.4, 0.9)), Leg((-0.0030, 0.0070), (0.0010, 0.0030), "chrome", (0.6, 0.8), (1, 0.1))]


def skin() -> tuple[kit.BodyShell, Faces]:
    s = kit.BodyShell(body(), chord=CHORD, sizes=(0.018, 0.170), turn=TURN, **CHART)
    s.wheels = (FRONT, REAR)
    hub = AXLE + 0.012
    line = [(FRONT + ARCH + 0.028, 0.250), *arc((FRONT, hub), ARCH, -4, 184), (FRONT - ARCH - 0.004, 0.225, 0.045), (REAR + ARCH + 0.004, 0.225, 0.045), *arc((REAR, hub), ARCH, -4, 184), (REAR - ARCH - 0.028, 0.253)]
    low = s.side(line, closed=False)
    rear, front = s.ends
    nose = s.lift("around", [(x, 0.250) for x in np.linspace(front, s.around(low[0]), 200)[:-1]])
    stern = s.lift("around", [(x, 0.253) for x in np.linspace(s.around(low[-1]), rear, 200)[1:]])
    s.curve("lower edge", np.concatenate([nose, low, stern]), kit.EDGE, kit.EDGE_AT, closed=False, inside=(0.5, 0.05, 0), chord=0.0015)
    s.curve("door", s.side([(0.755, 0.280, 0.045), (-0.456, 0.280, 0.035), (-0.456, 1.322, 0.035), (0.262, 1.326, 0.070), (0.746, 0.888, 0.060)]), kit.GAP, *kit.GAP_AT)
    glass = {name: s.curve(name, line, kit.SEAL, *kit.SEAL_AT, closed=closed, inside=inside, chord=0.0010) for name, (line, closed, inside) in windows(s).items()}
    s.curve("bonnet", s.path(("near", 0, 0.825, 1.965), ("near", 0.560, 0.822, 1.960), ("near", 0.690, 0.820, 1.920, 0.045), ("near", 0.712, 0.840, 1.35), ("near", 0.710, 0.864, 1.045, 0.040), ("near", 0.40, 0.870, 1.055), ("near", 0, 0.872, 1.058)), kit.GAP, *kit.GAP_AT, closed=False, inside=(0, 0.9, 1.5), chord=0.0010)
    s.curve("boot", s.path(("near", 0, 0.868, -1.690), ("near", 0.52, 0.866, -1.690), ("near", 0.706, 0.860, -1.715, 0.040), ("near", 0.698, 0.850, -1.945), ("near", 0.690, 0.775, -2.03, 0.030), ("near", 0.392, 0.762, -2.035, 0.020), ("near", 0.388, 0.590, -2.035, 0.030), ("near", 0, 0.585, -2.035)), kit.GAP, *kit.GAP_AT, closed=False, inside=(0, 0.8, -1.9), chord=0.0010)
    s.curve("mouth", s.pane("front", 0.572, 0.774, 0.682, 0.682, 0.022), FRAME, FRAME[0].a[0], closed=False, inside=(0, 0.67, 2.0), chord=0.0008)
    s.curve("tail lamp", s.lift("rear", modern.outline(TAIL_LAMP)), FRAME, FRAME[0].a[0], 0.0010, chord=0.0008)
    s.curve("amber", s.lift("rear", modern.outline(AMBER)), [Leg((-0.0020, 0.0030), (0.0020, 0.0030), "gap", (0, 1), (0, 1))], -0.0020, 0.0020, chord=0.0008)
    for view, at, token, out in (("side", (0.0, 0.6), "paint", 0), ("side", (-0.7, 0.6), "paint", 0), ("top", (0.05, 1.5), "paint", 0), ("top", (0.05, -1.85), "paint", 0),
            ("side", (0.0, 1.12), "glass", kit.GLASS_IN), ("side", (-0.7, 1.12), "glass", kit.GLASS_IN), ("front", (0.05, 1.15), "glass", kit.GLASS_IN), ("rear", (0.05, 1.13), "glass", kit.GLASS_IN),
            ("rear", (0.50, 0.66), "lampred", 0.003), ("rear", (0.645, 0.66), "lampamber", 0.003)):
        s.seed(view, at, token, out)
    z = np.linspace(-1.95, 1.95, 700)
    s.guide(s.lift("side", np.stack([z, BELT(z)], -1)), chord=0.0010)
    for off in (-0.034, 0.034):
        s.guide(s.lift("side", np.stack([z, BELT(z) + off], -1)[(z > -1.80) & (z < 1.80)]), clear=0.006, chord=0.0014)
    for axle in (FRONT, REAR):
        for r in (ARCH + 0.040, ARCH + 0.050):
            s.guide(s.lift("side", np.array(arc((axle, hub), r, -2, 182))), clear=0.004, chord=0.0009)
    return s, s.build()


def lining() -> Faces:
    s = kit.BodyShell(body().grown(-0.034), chord=0.006, sizes=(0.07, 0.32), **CHART)
    drawn = modern.moved_in(body(), windows(kit.BodyShell(body(), **CHART)), 0.034)
    glass = {name: s.curve(name, line, [Leg((-0.006, 0), (0.012, 0.024), "cloth", (0.7, -0.7), (1, 0))], -0.006, closed=closed, inside=inside, chord=0.0026) for name, (line, closed, inside) in drawn.items()}
    s.curve("tub", s.tub(glass["screen"], glass["backlight"], 0.022, (0.68, 0.72), (0.66, 0.34), (-0.74, 0.34), (-0.86, 0.74), (-1.22, 0.86)), [], 0.0, closed=False, inside=(0, 1.4, -0.3), chord=0.006)
    s.seed("top", (0.05, -0.3), "cloth", inwards=True)
    return s.build()


def fittings(s: kit.BodyShell) -> tuple[Faces, Faces]:
    """What is bolted to the body: (the left side's half, to be mirrored; what stands once)."""
    left, once = Faces(), Faces()
    p, _ = s.place("front", 0.560, 0.780)
    face = float(p[2])  # the grille and the lamps stand in one plane, a hand's breadth behind the bonnet's edge
    left.extend(kit.headlamp((LAMP[0], LAMP[1], face - 0.030), (0, 0, 1), 0.086, depth=0.046, painted=False))
    once.extend(kit.plate([(-0.678, 0.570, face - 0.085), (0.678, 0.570, face - 0.085), (0.678, 0.776, face - 0.085), (-0.678, 0.776, face - 0.085)], "radiator", (0, 0, 1)))
    sides, box = modern.tray(s, 0.678, 0.574, 0.772, face - 0.088)
    left.extend(sides)
    once.extend(box)
    for y in np.linspace(0.594, 0.752, 6):  # five slim level bars, two of them bright
        bright = y in (0.594, 0.752)
        once.extend(kit.swept([(-0.452, y, face - 0.052), (0.452, y, face - 0.052)], (0, 0, 1), (0, 1, 0), [(-0.020, -0.0060), (0.004, -0.0048), (0.0075, 0.0), (0.004, 0.0048), (-0.020, 0.0060)], "chrome" if bright else "plastic", caps=False))
    left.extend(kit.sheet([(0.455, 0.574, face - 0.074), (0.676, 0.574, face - 0.074), (0.676, 0.772, face - 0.074), (0.455, 0.772, face - 0.074)], "plastic", (0, 0, 1)))
    once.extend(kit.rod([(0.0, 0.590, face - 0.045), (0.0, 0.756, face - 0.045)], 0.008, "chrome", 6))
    # Blades of chrome with a rubber along their middle, round to the wheel arches; the indicators hang under the front one.
    for ahead, y, off, reach in ((True, 0.452, 0.052, 1.700), (False, 0.462, 0.052, -1.690)):
        blade, path = kit.bumper(s, ahead, y, off, reach, height=0.105, stiff=11)
        once.extend(blade)
        strip, _ = kit.bumper(s, ahead, y, off + 0.0215, reach + (0.03 if ahead else -0.03), height=0.034, token="rubber", stiff=11)
        s.bumpers.pop()
        once.extend(strip)
        sign = 1 if ahead else -1
        at = np.array([np.interp(0.42, path[:, 0], path[:, k]) for k in range(3)])
        left.extend(kit.rod([at + (0.0, -0.005, 0), at + (0.0, -0.02, -sign * 0.16)], 0.016, "black", 5, caps=False))
        if ahead:
            c = np.array([np.interp(0.56, path[:, 0], path[:, k]) for k in range(3)])
            left.extend(kit.cushion(c + (0, -0.086, -0.028), (0.150, 0.050, 0.050), "lampamber", 0.004, corner=0.012))
    p, n = s.place("front", 0.0, 0.345)
    once.extend(kit.lens_plate(p + n * 0.012, unit(n * (1, 0.2, 1)), (0, 1, 0), "plate0"))
    p, n = s.place("rear", 0.0, 0.668)
    once.extend(kit.lens_plate(p + n * 0.010, n, (0, 1, 0), "plate0"))
    p, n = s.place("rear", 0.0, 0.748)
    once.extend(kit.plate_lamp(p, n))
    p, n = s.place("rear", 0.0, 0.800)
    once.extend(kit.lock(p, n))
    # A bright line along the pressed edge, one along the sill, one over the doors.
    zs = np.linspace(1.92, -1.92, 90)
    left.extend(kit.flank_line(s, np.stack([zs, BELT(zs) - 0.040], -1), (0.755, -0.456), 0.012, 0.0055, tips=(0.03, 0.03)))
    rail = s.path(("side", 0.330, 1.318), ("side", 0.150, 1.349), ("side", -0.45, 1.350), ("side", -0.88, 1.322), ("side", -1.02, 1.250))
    left.extend(s.strip(s.curve("rail", rail, kit.moulding(0.013, 0.010, "chrome"), 0, closed=False, cuts=False, inside=(0, 1.5, -0.4), chord=0.003)))
    p, n = s.place("side", -0.345, 0.838)
    left.extend(kit.door_handle(p, n, (0, 0, 1), length=0.125))
    p, n = s.place("side", -0.345, 0.806)
    left.extend(kit.lock(p, n))
    once.extend(kit.wipers(s, (0.420, 0.907), (0.200, 0.970), (-0.040, 0.970)))
    once.extend(kit.wipers(s, (-0.060, 0.911), (-0.280, 0.970), (-0.520, 0.963)))
    once.extend(modern.door_mirror(s, 0.610, 0.890, (0.135, 0.090), 0.060, "chrome", 0.05))
    once.extend(kit.tail_pipe((-0.42, 0.212, -1.55), (-0.42, 0.205, -2.060), 0.018))
    p, n = s.place("side", -1.560, 0.742)
    once.extend(kit.filler_cap(p, n))
    pan = [(-0.66, -1.50), (-0.50, -1.88), (0.50, -1.88), (0.66, -1.50), (0.67, 1.52), (0.50, 1.88), (-0.50, 1.88), (-0.67, 1.52)]
    for y, way in ((0.262, -1), (0.265, 1)):
        once.extend(kit.sheet([(x, y, z) for x, z in pan], "black", (0, way, 0)))
    for up, way in ((0.258, -1), (0.261, 1)):  # out to the sills between the wheels
        once.extend(kit.sheet([(-0.750, up, REAR + ARCH + 0.03), (-0.750, up, FRONT - ARCH - 0.03), (0.750, up, FRONT - ARCH - 0.03), (0.750, up, REAR + ARCH + 0.03)], "black", (0, way, 0)))
    for z in (FRONT, REAR):
        left.extend(modern.well(s, z, AXLE + 0.012, ARCH + 0.013, 0.40, 0.270))
    return left, once


def cabin() -> tuple[Faces, Faces]:
    left, once = Faces(), Faces()
    once.extend(kit.sheet([(-0.65, 0.310, -1.05), (-0.65, 0.310, 0.68), (0.65, 0.310, 0.68), (0.65, 0.310, -1.05)], "mat", (0, 1, 0)))
    once.extend(kit.sheet([(-0.63, 0.310, 0.675), (0.63, 0.310, 0.675), (0.60, 0.80, 0.700), (-0.60, 0.80, 0.700)], "black", (0, 0, -1)))
    once.extend(kit.dashboard(0.610, 0.660, 0.925, 0.170, 0.260, 0.52, 0.33, token="plastic"))
    once.extend(kit.inside_mirror((0.0, 1.250, 0.400)))
    left.extend(kit.sun_visor((0.250, 1.285, 0.320), 0.30))
    once.extend(modern.dark(kit.steering_wheel((0.33, 0.870, 0.370), (0, 0.45, -0.89), 0.190)))
    left.extend(modern.seat(0.320, 0.140, 0.470, 0.500, 70, 0.56))
    once.extend(kit.cushion((0, 0.480, -0.730), (1.16, 0.18, 0.48), "seat", 0.025))
    once.extend(kit.cushion((0, 0.755, -1.010), (1.10, 0.12, 0.52), "seat", 0.030, kit.pitched(70)))
    once.extend(kit.sheet([(-0.55, 0.925, -1.03), (0.55, 0.925, -1.03), (0.50, 0.935, -1.44), (-0.50, 0.935, -1.44)], "cloth", (0, 1, 0)))
    return left, once


def parts() -> tuple:
    """(shell, whole body, one wheel)"""
    shell, half = skin()
    left, once = fittings(shell)
    inside, furniture = cabin()
    half.extend(left).extend(lining()).extend(inside)
    return shell, Faces().extend(half).extend(half.mirrored()).extend(once).extend(furniture), kit.wheel(RADIUS, 0.155, RIM, disc="silver")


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
    modern.ski_rack(b, shell, paint, (0.05, -0.70), 0.53, 1.02, SKIS, 0.0, "steel")
    return b


def build() -> None:
    shell, whole, wheel = parts()
    lids = [((0.0, 1.460), (0.700, 0.430), 0.046, 4.2, ((2, 0.020, 0.7), (5, 0.026, 1.3), (7, 0.018, 0.2), (11, 0.010, 1.1))), ((0.0, -0.330), (0.560, 0.640), 0.075, 4.0, ((3, 0.016, 1.9), (5, 0.012, 1.0), (9, 0.010, 0.4))),
        ((0.0, -1.800), (0.660, 0.150), 0.036, 3.6, ((2, 0.03, 0.2), (5, 0.03, 1.4), (8, 0.02, 0.6)))]
    kit.states(__file__, "AngularSaloon", whole, kit.set_of_wheels((FRONT, REAR), (TRACK, TRACK), AXLE, wheel), wheel, kit.night_of_snow(body(), CHART, shell, *lids),
        lambda b, paint: modern.ski_rack(b, shell, paint, (0.05, -0.70), 0.53, 1.02, SKIS, 0.0, "steel"), first=("Mandarin", "Marine", "Silver"), paints=("Mandarin", "Marine", "Silver"))


if __name__ == "__main__":
    build()
