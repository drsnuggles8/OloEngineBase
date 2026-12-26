"""KESTREL two-door fastback of about 1975.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_slant_fastback.py

An invented car; README.md beside this file says what makes it its own shape. It drives to +Z.
"""

import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_modern_car_kit as modern  # noqa: E402
import kestrel_vehicle_kit as kit  # noqa: E402
from kestrel_shell import Faces, Field, Leg, Solid, Spline, arc, flat, unit  # noqa: E402

FRONT, REAR = 1.262, -1.208  # the axles
RADIUS, RIM, TRACK = 0.296, 0.180, 0.672
AXLE = RADIUS - kit.SUNK
ARCH = 0.338
CHORD, TURN = 0.0015, 0.200
CHART = dict(axis=(-1.36, 1.36), height=0.34, radius=0.70)
NOSE = Spline((0.15, 1.930), (0.40, 2.015), (0.60, 2.035), (0.76, 2.005), (0.90, 1.920))  # leans back from the bumper up
TAIL = Spline((0.15, -1.930), (0.40, -2.020), (0.62, -2.045), (0.80, -2.020), (0.94, -1.950))
BELT = Spline((-2.0, 0.742), (-1.0, 0.752), (0.0, 0.754), (1.0, 0.748), (2.0, 0.722))  # one pressed line from lamp to lamp

SKIS = ((-0.30, 1.90, (0.041, 0.034, 0.038), "lampred"), (-0.15, 1.85, (0.041, 0.034, 0.038), "plastic"), (0.20, 1.80, (0.041, 0.034, 0.038), "lampamber"))  # pairs on the roof: (x, length, half widths at tip, waist and tail, colour)


def body() -> Field:
    hull = Solid(
        top=Spline((-2.10, 0.862), (-1.5, 0.880), (-1.0, 0.882), (0.0, 0.876), (0.8, 0.868), (1.4, 0.836), (2.10, 0.782)), waist=flat(0.62), base=flat(-0.25),
        half=Spline((-2.10, 0.752), (-1.2, 0.784), (0.0, 0.800), (0.9, 0.790), (1.5, 0.772), (2.10, 0.742)), front=NOSE, back=TAIL,
        side=8.0, up=12.0, down=3.0, nose=26.0, tail=34.0, tuck=0.05)
    cabin = Solid(
        top=Spline((-2.00, 1.225), (-1.3, 1.318), (-0.8, 1.352), (-0.2, 1.366), (0.2, 1.360), (0.8, 1.322)), waist=flat(0.78), base=flat(0.1), half=Spline((-2.00, 0.655), (-1.3, 0.700), (-0.6, 0.734), (-0.1, 0.744), (0.8, 0.708)),
        front=Spline((0.88, 1.075), (0.98, 0.915), (1.15, 0.662), (1.30, 0.440), (1.40, 0.310)), back=Spline((0.30, -1.780), (0.70, -1.880), (0.86, -1.930), (0.95, -1.820), (1.15, -1.420), (1.30, -1.090), (1.40, -0.870)),
        middle=-0.25, side=7.0, up=8.0, nose=11.0, tail=13.0, taper=0.205, blend=0.022)

    def ridge(p):  # the bonnet's middle, and one line to either side of it, run from the windscreen to the grille
        x, z = np.abs(p[:, 0]), p[:, 2]
        return (0.007 * np.exp(-((x / 0.055) ** 2)) + 0.005 * np.exp(-(((x - 0.47) / 0.040) ** 2))) * np.clip((z - 1.00) / 0.35, 0, 1) * (p[:, 1] > 0.70)

    return Field(hull, cabin, features=[ridge], creases=[kit.crest(BELT, 0.0060, 0.030, (-1.93, 1.93), 0.16), kit.arch_band(FRONT, AXLE + 0.012, ARCH + 0.040, 0.0070), kit.arch_band(REAR, AXLE + 0.012, ARCH + 0.040, 0.0070)])


def windows(s: kit.BodyShell) -> dict:
    return {
        "front glass": (s.side([(0.668, 0.914, 0.030), (-0.365, 0.912, 0.026), (-0.365, 1.280, 0.030), (0.246, 1.280, 0.050)]), True, None),
        "rear glass": (s.side([(-0.467, 0.912, 0.026), (-1.390, 0.924, 0.040), (-0.965, 1.215, 0.070), (-0.467, 1.278, 0.030)]), True, None),
        "screen": (s.pane("front", 0.936, 1.296, 0.688, 0.552, 0.045, (0.012, 0.018)), False, (0, 1.15, 0.6)),
        "backlight": (s.pane("rear", 0.978, 1.262, 0.560, 0.478, 0.050, (0.010, 0.014)), False, (0, 1.12, -1.45)),
    }


HEAD = [(0.462, 0.592, 0.010), (0.690, 0.592, 0.014), (0.690, 0.726, 0.014), (0.462, 0.726, 0.010)]
TAIL_LAMP = [(0.330, 0.586, 0.010), (0.660, 0.586, 0.014), (0.660, 0.700, 0.014), (0.330, 0.700, 0.010)]
AMBER = [(0.562, 0.603, 0.005), (0.638, 0.604, 0.008), (0.638, 0.682, 0.008), (0.562, 0.684, 0.005)]
FRAME = [Leg((-0.0120, 0), (-0.0095, 0.0060), "chrome", (-1, 0.3), (-0.5, 0.85)), Leg((-0.0095, 0.0060), (-0.0030, 0.0070), "chrome", (-0.5, 0.85), (0.4, 0.9)), Leg((-0.0030, 0.0070), (0.0010, 0.0030), "chrome", (0.6, 0.8), (1, 0.1))]
DARK = [Leg(g.a, g.b, "plastic", g.lean_a, g.lean_b) for g in FRAME]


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
    s.curve("door", s.side([(0.772, 0.284, 0.045), (-0.416, 0.284, 0.035), (-0.416, 1.318, 0.035), (0.250, 1.320, 0.070), (0.738, 0.896, 0.060)]), kit.GAP, *kit.GAP_AT)
    glass = {name: s.curve(name, line, kit.SEAL, *kit.SEAL_AT, closed=closed, inside=inside, chord=0.0010) for name, (line, closed, inside) in windows(s).items()}
    s.curve("bonnet", s.path(("near", 0, 0.805, 1.960), ("near", 0.560, 0.802, 1.955), ("near", 0.680, 0.802, 1.910, 0.045), ("near", 0.708, 0.835, 1.35), ("near", 0.706, 0.866, 1.045, 0.040), ("near", 0.40, 0.876, 1.060), ("near", 0, 0.878, 1.064)), kit.GAP, *kit.GAP_AT, closed=False, inside=(0, 0.9, 1.5), chord=0.0010)
    s.curve("tailgate", s.lift("rear", kit.rounded([(0, 0.738), (0.600, 0.740, 0.030), (0.632, 0.850, 0.040), (0.610, 0.960, 0.050), (0.530, 1.296, 0.040), (0, 1.312)], closed=False)), kit.GAP, *kit.GAP_AT, closed=False, inside=(0, 0.82, -1.95), chord=0.0010)
    s.curve("mouth", s.pane("front", 0.594, 0.724, 0.428, 0.428, 0.014), FRAME, FRAME[0].a[0], closed=False, inside=(0, 0.66, 2.0), chord=0.0008)
    s.curve("head lamp", s.lift("front", modern.outline(HEAD)), modern.JOINT, *modern.JOINT_AT, chord=0.0008)
    s.curve("tail lamp", s.lift("rear", modern.outline(TAIL_LAMP)), DARK, FRAME[0].a[0], 0.0010, chord=0.0008)
    s.curve("amber", s.lift("rear", modern.outline(AMBER)), [Leg((-0.0020, 0.0030), (0.0020, 0.0030), "gap", (0, 1), (0, 1))], -0.0020, 0.0020, chord=0.0008)
    for view, at, token, out in (("side", (0.0, 0.6), "paint", 0), ("side", (-0.7, 0.6), "paint", 0), ("top", (0.05, 1.5), "paint", 0), ("rear", (0.05, 0.82), "paint", 0),
            ("side", (0.0, 1.10), "glass", kit.GLASS_IN), ("side", (-0.7, 1.10), "glass", kit.GLASS_IN), ("front", (0.05, 1.15), "glass", kit.GLASS_IN), ("rear", (0.05, 1.12), "glass", kit.GLASS_IN),
            ("front", (0.57, 0.66), "glass", modern.PANE_IN), ("rear", (0.45, 0.64), "lampred", 0.003), ("rear", (0.600, 0.64), "lampamber", 0.003)):
        s.seed(view, at, token, out)
    z = np.linspace(-1.95, 1.95, 700)
    s.guide(s.lift("side", np.stack([z, BELT(z)], -1)), chord=0.0010)
    for off in (-0.030, 0.030):
        s.guide(s.lift("side", np.stack([z, BELT(z) + off], -1)[(z > -1.80) & (z < 1.80)]), clear=0.006, chord=0.0014)
    for axle in (FRONT, REAR):
        for r in (ARCH + 0.040, ARCH + 0.050):
            s.guide(s.lift("side", np.array(arc((axle, hub), r, -2, 182))), clear=0.004, chord=0.0009)
    modern.run_ridges(s, (0.055, 0.110, 0.430, 0.470, 0.510), 1.10, 1.90)
    return s, s.build()


def lining() -> Faces:
    s = kit.BodyShell(body().grown(-0.034), chord=0.006, sizes=(0.07, 0.32), **CHART)
    drawn = modern.moved_in(body(), windows(kit.BodyShell(body(), **CHART)), 0.034)
    glass = {name: s.curve(name, line, [Leg((-0.006, 0), (0.012, 0.024), "cloth", (0.7, -0.7), (1, 0))], -0.006, closed=closed, inside=inside, chord=0.0026) for name, (line, closed, inside) in drawn.items()}
    s.curve("tub", s.tub(glass["screen"], glass["backlight"], 0.022, (0.68, 0.72), (0.66, 0.34), (-0.74, 0.34), (-0.86, 0.76), (-1.60, 0.82)), [], 0.0, closed=False, inside=(0, 1.4, -0.3), chord=0.006)
    s.seed("top", (0.05, -0.3), "cloth", inwards=True)
    return s.build()


def fittings(s: kit.BodyShell) -> tuple[Faces, Faces]:
    """What is bolted to the body: (the left side's half, to be mirrored; what stands once)."""
    left, once = Faces(), Faces()
    left.extend(modern.fluted(s, modern.outline(HEAD)))
    # A narrow grille between two broad lamps: five level bars behind a bright frame.
    face = float(s.place("front", 0.426, 0.66)[0][2])
    once.extend(kit.plate([(-0.426, 0.594, face - 0.078), (0.426, 0.594, face - 0.078), (0.426, 0.724, face - 0.078), (-0.426, 0.724, face - 0.078)], "radiator", (0, 0, 1), (0.0, 0.0, 1.0, 0.3)))
    sides, box = modern.tray(s, 0.425, 0.596, 0.722, face - 0.080)
    left.extend(sides)
    once.extend(box)
    x = 0.425 * np.sin(np.linspace(-1, 1, 9) * np.pi / 2)
    for y in np.linspace(0.612, 0.706, 5):
        bar = s.lift("front", np.stack([np.abs(x), np.full_like(x, y)], -1))
        bar[:, 0], bar[:, 2] = x, bar[:, 2] - 0.012
        once.extend(kit.swept(bar, (0, 0, 1), (0, 1, 0), [(-0.022, -0.0062), (0.002, -0.0052), (0.0072, 0.0), (0.002, 0.0052), (-0.022, 0.0062)], "plastic", caps=False))
    # Blades of chrome with a rubber along their middle, round to the wheel arches; the indicators hang under the front one.
    for ahead, y, off, reach in ((True, 0.462, 0.052, 1.760), (False, 0.470, 0.052, -1.735)):
        blade, path = kit.bumper(s, ahead, y, off, reach, height=0.082, stiff=11)
        once.extend(blade)
        strip, _ = kit.bumper(s, ahead, y, off + 0.0215, reach + (0.03 if ahead else -0.03), height=0.044, token="rubber", stiff=11)
        s.bumpers.pop()
        once.extend(strip)
        sign = 1 if ahead else -1
        at = np.array([np.interp(0.42, path[:, 0], path[:, k]) for k in range(3)])
        left.extend(kit.rod([at + (0.0, -0.005, 0), at + (0.0, -0.02, -sign * 0.16)], 0.016, "black", 5, caps=False))
        if ahead:
            c = np.array([np.interp(0.56, path[:, 0], path[:, k]) for k in range(3)])
            left.extend(kit.cushion(c + (0, -0.086, -0.028), (0.150, 0.050, 0.050), "lampamber", 0.004, corner=0.012))
    p, n = s.place("front", 0.0, 0.345)
    once.extend(kit.lens_plate(p + n * 0.012, unit(n * (1, 0.2, 1)), (0, 1, 0), "plate3"))
    p, n = s.place("rear", 0.0, 0.632)
    once.extend(kit.lens_plate(p + n * 0.010, n, (0, 1, 0), "plate3"))
    p, n = s.place("rear", 0.0, 0.708)
    once.extend(kit.plate_lamp(p, n))
    p, n = s.place("rear", 0.0, 0.790)
    once.extend(kit.lock(p, n))
    # A black strip along the pressed line, a bright gutter over the doors and down beside the rear window.
    zs = np.linspace(1.92, -1.92, 90)
    left.extend(kit.flank_line(s, np.stack([zs, BELT(zs) + 0.034], -1), (0.755, -0.416), 0.018, 0.0060, tips=(0.03, 0.03)).repainted({"chrome": "plastic"}))
    rail = s.path(("side", 0.310, 1.310), ("side", 0.140, 1.342), ("side", -0.45, 1.344), ("side", -0.86, 1.312, 0.12), ("side", -1.000, 1.246, 0.12), ("side", -1.500, 0.935))
    left.extend(s.strip(s.curve("rail", rail, kit.moulding(0.013, 0.010, "chrome"), 0, closed=False, cuts=False, inside=(0, 1.5, -0.4), chord=0.003)))
    p, n = s.place("side", -0.305, 0.846)
    left.extend(kit.door_handle(p, n, (0, 0, 1), length=0.125))
    p, n = s.place("side", -0.305, 0.815)
    left.extend(kit.lock(p, n))
    once.extend(kit.wipers(s, (0.420, 0.914), (0.200, 0.976), (-0.040, 0.976)))
    once.extend(kit.wipers(s, (-0.060, 0.918), (-0.280, 0.976), (-0.520, 0.969)))
    once.extend(modern.door_mirror(s, 0.600, 0.898, (0.140, 0.095), 0.055, "plastic", 0.05))
    once.extend(kit.tail_pipe((-0.42, 0.212, -1.55), (-0.42, 0.205, -2.065), 0.018))
    once.extend(modern.flap(s, (-1.600, 0.830), 0.052, side=-1))
    once.extend(modern.floor(s, 0.262, ARCH, 0.60))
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
    once.extend(kit.sheet([(-0.55, 0.905, -1.04), (0.55, 0.905, -1.04), (0.52, 0.905, -1.70), (-0.52, 0.905, -1.70)], "cloth", (0, 1, 0)))
    return left, once


def parts() -> tuple:
    """(shell, whole body, one wheel)"""
    shell, half = skin()
    left, once = fittings(shell)
    inside, furniture = cabin()
    half.extend(left).extend(lining()).extend(inside)
    return shell, Faces().extend(half).extend(half.mirrored()).extend(once).extend(furniture), kit.wheel(RADIUS, 0.155, RIM, disc="silver", cap="bakelite")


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
    modern.ski_rack(b, shell, paint, (0.05, -0.62), 0.53, 0.98, SKIS, 0.0, "steel")
    return b


def build() -> None:
    shell, whole, wheel = parts()
    lids = [((0.0, 1.500), (0.700, 0.400), 0.046, 4.2, ((2, 0.020, 0.7), (5, 0.026, 1.3), (7, 0.018, 0.2), (11, 0.010, 1.1))), ((0.0, -0.330), (0.560, 0.600), 0.075, 4.0, ((3, 0.016, 1.9), (5, 0.012, 1.0), (9, 0.010, 0.4)))]
    kit.states(__file__, "SlantFastback", whole, kit.set_of_wheels((FRONT, REAR), (TRACK, TRACK), AXLE, wheel), wheel, kit.night_of_snow(body(), CHART, shell, *lids),
        lambda b, paint: modern.ski_rack(b, shell, paint, (0.05, -0.62), 0.53, 0.98, SKIS, 0.0, "steel"), first=("Marine", "Silver", "Mandarin"), paints=("Mandarin", "Marine", "Silver"))


if __name__ == "__main__":
    build()
