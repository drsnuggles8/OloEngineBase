"""KESTREL post coach of the early 1950s: the bus that brings the guests up the valley.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_post_coach.py

An invented body in the period's proportions; README.md beside this file says what makes it its own shape. It drives to +Z.
It is two bodies, as a real one is: the box for the passengers, and before its bulkhead the bonnet with the wings.
"""

import math
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_vehicle_kit as kit  # noqa: E402
from kestrel_shell import Faces, Field, Leg, Solid, Spline, arc, flat, flowing, rounded, unit  # noqa: E402

FRONT, REAR = 3.110, -1.62  # the axles
RADIUS, RIM, TYRE = 0.470, 0.270, 0.225
TRACK_FRONT, TRACK_REAR, TWIN = 0.985, 1.030, 0.260
AXLE = RADIUS - kit.SUNK
ARCH = 0.555
HUB = AXLE + 0.020
LAMP = (0.830, 0.925)
BULKHEAD = 2.385  # where bonnet and wings meet the box
SILL, TAIL_SILL = 0.480, 0.520
FLOOR = 0.950
RAIL = 2.300  # the gutter: over it the roof begins
BOX = dict(axis=(-3.25, 1.55), height=1.42, radius=0.90, far=4.6)
NOSE = dict(axis=(2.30, 3.25), height=0.35, radius=0.62, far=4.6)  # low: from higher up the wings hide the valleys beside the bonnet
WINDOWS = [(1.185 - 0.945 * k, 1.185 - 0.945 * k - 0.862) for k in range(5)]
DOOR = [(2.085, 0.640, 0.060), (1.305, 0.640, 0.060), (1.305, 2.252, 0.075), (2.035, 2.252, 0.110), (2.100, 1.500, 0.700)]


def box() -> Field:
    return Field(Solid(
        top=Spline((-4.15, 2.640), (-3.4, 2.775), (-1.6, 2.835), (0.6, 2.835), (1.7, 2.775), (2.45, 2.620)), waist=flat(1.30), base=flat(-0.10),
        half=Spline((-4.15, 1.105), (-3.2, 1.172), (-1.2, 1.185), (0.9, 1.185), (1.9, 1.150), (2.45, 1.090)),
        front=Spline((0.3, 2.390), (1.2, 2.405), (1.62, 2.385), (2.05, 2.270), (2.40, 2.110), (2.65, 1.920), (2.85, 1.700)),
        back=Spline((0.3, -4.000), (0.8, -4.075), (1.4, -4.080), (1.9, -3.985), (2.3, -3.800), (2.6, -3.560), (2.85, -3.250)),
        middle=-0.8, side=6.5, up=4.4, down=6.0, nose=9.0, tail=8.0, taper=0.055, tuck=0.03))


def nose() -> Field:
    bonnet = Solid(
        top=Spline((2.1, 1.672), (2.6, 1.660), (3.1, 1.628), (3.6, 1.562), (4.05, 1.450)), waist=flat(1.00), base=flat(0.15), half=Spline((2.1, 0.700), (2.6, 0.650), (3.2, 0.580), (3.8, 0.510), (4.05, 0.480)),
        front=Spline((0.40, 3.910), (0.75, 3.965), (1.10, 3.980), (1.34, 3.950), (1.50, 3.880), (1.66, 3.720)), back=flat(1.0), middle=2.6, side=4.6, up=3.8, down=3.4, nose=9.0)
    wing = Solid(
        top=Spline((2.1, 0.965), (2.5, 1.085), (2.95, 1.165), (3.35, 1.150), (3.70, 1.055), (4.05, 0.900)), waist=flat(0.72), base=flat(-0.10), half=Spline((2.1, 0.250), (2.8, 0.268), (3.4, 0.262), (4.05, 0.240)),
        front=Spline((0.30, 3.800), (0.60, 3.875), (0.85, 3.880), (1.05, 3.800), (1.20, 3.640)), back=flat(1.0), middle=2.9, centre=0.880, side=3.6, up=2.8, down=3.4, nose=5.0, blend=0.140)
    pod = Solid(top=flat(LAMP[1] + 0.142), waist=flat(LAMP[1]), base=flat(LAMP[1] - 0.142), half=flat(0.142), front=flat(3.925), back=flat(2.95), middle=3.50, centre=LAMP[0], side=2.0, up=2.0, down=2.0, nose=14.0, tail=2.0, blend=0.080)
    valance = Solid(  # closes the space between bonnet and wings, in front and on top
        top=Spline((2.1, 1.000), (2.8, 1.055), (3.3, 1.065), (3.7, 1.045), (4.05, 0.985)), waist=flat(0.52), base=flat(-0.10), half=flat(0.940), front=Spline((0.30, 3.790), (0.55, 3.862), (0.80, 3.868), (0.95, 3.845), (1.10, 3.750)), back=flat(1.0), middle=2.9, side=6.0, up=3.4, down=3.4, nose=9.0, blend=0.100)
    return Field(bonnet, wing, valance, pod, creases=[kit.arch_band(FRONT, HUB, ARCH + 0.045, 0.0100, 0.015)])


def openings(s: kit.BodyShell) -> dict:
    """Every window of the box, drawn once and lifted onto the skin and onto the lining: (line, closed, inside)."""
    out = {
        "door glass": (s.side([(2.022, 1.330, 0.050), (1.385, 1.330, 0.050), (1.385, 2.165, 0.060), (1.975, 2.165, 0.080)]), True, None),
        "screen": (s.pane("front", 1.742, 2.222, 0.925, 0.850, 0.110, (0.012, 0.018)), False, (0, 2.0, 2.2)),
        "backlight": (s.pane("rear", 1.590, 2.170, 0.790, 0.720, 0.140, (0.010, 0.020)), False, (0, 1.9, -4.0)),
    }
    for k, (a, b) in enumerate(WINDOWS):
        out[f"window {k}"] = (s.side([(a, 1.545, 0.055), (b, 1.545, 0.055), (b, 2.190, 0.060), (a, 2.190, 0.060)]), True, None)
    return out


def skylights(s: kit.BodyShell) -> dict:
    """The low panes in the turn of the roof: from a coach in the mountains one wants to see up."""
    return {f"skylight {k}": (s.side([(a - 0.060, 2.405, 0.045), (b + 0.060, 2.405, 0.045), (b + 0.060, 2.585, 0.045), (a - 0.060, 2.585, 0.045)]), True, None) for k, (a, b) in enumerate(WINDOWS[:4])}  # behind the fourth the roof comes down


JAMB = [Leg((-0.0088, 0), (-0.0044, -0.0014), "paint", (0, 1), (0.58, 0.81)), Leg((-0.0044, -0.0014), (-0.0019, -0.0072), "paint", (0.58, 0.81), (1, 0.05)), Leg((-0.0019, -0.0072), (0.0010, -0.0600), "black", (1, 0), (1, 0))]
LEAF = [Leg((0.0019, -0.0300), (0.0019, -0.0072), "paint", (-1, 0), (-1, 0.05)), Leg((0.0019, -0.0072), (0.0044, -0.0014), "paint", (-1, 0.05), (-0.58, 0.81)), Leg((0.0044, -0.0014), (0.0088, 0), "paint", (-0.58, 0.81), (0, 1))]


def passengers(way: str) -> tuple[kit.BodyShell, Faces]:
    """The box's skin on one side. `way`: "shut" with the door in its gap, "open" with the hole, "leaf" the door alone."""
    s = kit.BodyShell(box(), chord=0.0018, sizes=(0.026, 0.320), turn=0.280, **BOX)
    s.wheels, s.splash = (FRONT, REAR), 0.42
    door = s.side(DOOR)
    glass = {}
    if way == "leaf":
        s.curve("door", door, LEAF, 0.0019, 0.0088)
        line, closed, inside = openings(s)["door glass"]
        s.curve("door glass", line, kit.SEAL, *kit.SEAL_AT, closed=closed, inside=inside, chord=0.0011)
        s.seed("side", (1.7, 1.0), "paint")
        s.seed("side", (1.7, 1.8), "glass", kit.GLASS_IN)
        return s, s.build()
    line = [(1.15, SILL), (REAR + ARCH + 0.006, SILL, 0.055), *arc((REAR, HUB), ARCH, 3, 172), (REAR - ARCH - 0.006, TAIL_SILL, 0.055), (REAR - ARCH - 0.55, TAIL_SILL)]
    low = s.side(line, closed=False)
    rear, front = s.ends
    ahead = s.lift("around", [(x, SILL) for x in np.linspace(front, s.around(low[0]), 220)[:-1]])
    behind = s.lift("around", [(x, TAIL_SILL) for x in np.linspace(s.around(low[-1]), rear, 220)[1:]])
    s.curve("lower edge", np.concatenate([ahead, low, behind]), kit.EDGE, kit.EDGE_AT, closed=False, inside=(0.5, 0.1, 0), chord=0.0018)
    s.curve("door", door, *((kit.GAP, *kit.GAP_AT) if way == "shut" else (JAMB, -0.0088)))
    for name, (line, closed, inside) in {**openings(s), **skylights(s)}.items():
        if name != "door glass" or way == "shut":
            glass[name] = s.curve(name, line, kit.SEAL, *kit.SEAL_AT, closed=closed, inside=inside, chord=0.0012)
    # The gutter runs all round, over screen and rear window; above it the roof has its own colour.
    rail = s.lift("around", [(x, RAIL) for x in np.linspace(front, rear, 700)])
    s.curve("gutter", rail, [Leg((-0.0150, 0), (-0.0130, 0.0040), "gap", (-1, 0.4), (-1, 0.2)), Leg((-0.0130, 0.0040), (-0.0115, 0.0150), "paint", (-1, 0.1), (-0.8, 0.6)), Leg((-0.0115, 0.0150), (-0.0060, 0.0170), "paint", (-0.6, 0.8), (0.3, 1)), Leg((-0.0060, 0.0170), (0.0010, 0.0050), "second", (0.6, 0.8), (0.4, 0.9)), Leg((0.0010, 0.0050), (0.0120, 0), "second", (0.3, 1), (0.1, 1))], -0.0150, 0.0120, closed=False, inside=(0, 2.8, -0.8), chord=0.0016)
    # Flaps before the rear wheel for the luggage, one behind it, and the big lid in the tail.
    for name, a, b in (("flap 0", 1.060, 0.060), ("flap 1", -0.010, -0.960), ("flap 2", -2.330, -3.250)):
        s.curve(name, s.side([(a, 0.575, 0.040), (b, 0.575, 0.040), (b, 0.985, 0.040), (a, 0.985, 0.040)]), kit.GAP, *kit.GAP_AT)
        s.seed("side", ((a + b) / 2, 0.8), "paint")
    s.curve("tail lid", s.pane("rear", 0.700, 1.440, 0.760, 0.760, 0.090), kit.GAP, *kit.GAP_AT, closed=False, inside=(0, 1.1, -4.1), chord=0.0010)
    for view, at, token, out in (("side", (0.6, 1.3), "paint", 0), ("rear", (0.1, 1.1), "paint", 0), ("top", (0.1, -0.8), "second", 0), ("front", (0.1, 1.95), "glass", kit.GLASS_IN), ("rear", (0.1, 1.9), "glass", kit.GLASS_IN)):
        s.seed(view, at, token, out)
    for a, b in WINDOWS:
        s.seed("side", ((a + b) / 2, 1.9), "glass", kit.GLASS_IN)
    for a, b in WINDOWS[:4]:
        s.seed("side", ((a + b) / 2, 2.5), "glass", kit.GLASS_IN)
    if way == "shut":
        s.seed("side", (1.7, 1.0), "paint")
        s.seed("side", (1.7, 1.8), "glass", kit.GLASS_IN)
    return s, s.build()


def bonnet_and_wings() -> tuple[kit.BodyShell, Faces]:
    s = kit.BodyShell(nose(), chord=0.0015, sizes=(0.019, 0.200), turn=0.250, **NOSE)
    s.wheels, s.splash = (FRONT, REAR), 0.30
    line = [(FRONT + ARCH + 0.045, 0.510), *arc((FRONT, HUB), ARCH, 6, 178), (FRONT - ARCH - 0.004, 0.475, 0.020), (BULKHEAD + 0.055, 0.475)]
    low = s.side(line, closed=False)
    front = s.ends[1]
    ahead = s.lift("around", [(x, 0.510) for x in np.linspace(front, s.around(low[0]), 200)[:-1]])
    # From the wing's foot up along the bulkhead to the middle of the bonnet: on the chart a level line.
    foot, top = s.chart(low[-1:])[0], s.chart(s.lift("top", [(0.0, BULKHEAD + 0.030)]))[0]
    up = s.from_chart(rounded([(foot[0], foot[1]), (top[0], foot[1], 0.030), (top[0], top[1])], closed=False)[1:])
    s.curve("lower edge", np.concatenate([ahead, low, up]), kit.EDGE, kit.EDGE_AT, closed=False, inside=(0.5, 0.1, 2.3), chord=0.0015)
    s.curve("bonnet", s.path(("near", 0, 1.462, 3.90), ("near", 0.36, 1.455, 3.88), ("near", 0.520, 1.385, 3.78, 0.080), ("near", 0.605, 1.320, 3.20), ("near", 0.672, 1.300, 2.480, 0.070), ("near", 0.48, 1.640, 2.475), ("near", 0, 1.668, 2.475)), kit.GAP, *kit.GAP_AT, closed=False, inside=(0, 1.5, 3.1), chord=0.0010)
    frame = [Leg((-0.0300, 0), (-0.0275, 0.0080), "chrome", (-1, 0.2), (-0.85, 0.5)), Leg((-0.0275, 0.0080), (-0.0180, 0.0150), "chrome", (-0.85, 0.5), (-0.1, 1)), Leg((-0.0180, 0.0150), (-0.0075, 0.0110), "chrome", (-0.1, 1), (0.6, 0.8)), Leg((-0.0075, 0.0110), (0, -0.0070), "chrome", (0.6, 0.8), (1, 0.15)), Leg((0, -0.0070), (0.003, -0.080), "black", (1, 0), (1, 0))]
    s.curve("mouth", s.pane("front", 0.690, 1.300, 0.300, 0.352, 0.105, (-0.006, 0.026), 0.125), frame, -0.0300, closed=False, inside=(0, 1.0, 3.95), chord=0.0007)
    kit.lamp_hole(s, LAMP, 0.112)
    for r in (ARCH + 0.045, ARCH + 0.060):
        s.guide(s.lift("side", np.array(arc((FRONT, HUB), r, 8, 176))), clear=0.006, chord=0.0006)
    # The wings are bolted to the bonnet's foot and painted dark: triangle edges run along the joint, and a rubber bead covers it.
    z = np.linspace(3.740, BULKHEAD + 0.044, 90)
    joint = np.concatenate([
        s.lift("front", [(np.interp(y, [0.52, 0.98], [0.545, 0.572]), y) for y in np.linspace(0.522, 0.980, 36)]),
        s.lift("top", np.stack([np.interp(z, [2.43, 3.10, 3.74], [0.735, 0.665, 0.592]), z], -1))])
    s.guide(joint, clear=0.004, chord=0.0010, longest=0.05)
    s.seed("side", (3.0, 1.10), "paint")
    s.seed("top", (0.1, 3.1), "paint")
    out = s.build()
    line = s.chart(s.guides[-1])  # as it was meshed: straight from point to point on the chart, so no triangle lies across it
    # The wing's outline: the joint, carried on at both ends, and closed far behind and below.
    ends = [line[0] + unit(line[0] - line[1]) * 9, line[-1] + unit(line[-1] - line[-2]) * 9]
    outline = np.array([ends[0], *line, ends[1], (-30.0, -30.0)])
    a, b = outline, np.roll(outline, -1, 0)
    for k, (p, token) in enumerate(zip(out.points, out.materials)):
        if token == "paint":
            u, v = s.chart(p).mean(0)
            crossed = (a[:, 1] > v) != (b[:, 1] > v)
            at = a[crossed, 0] + (v - a[crossed, 1]) / (b[crossed, 1] - a[crossed, 1]) * (b[crossed, 0] - a[crossed, 0])
            if (at > u).sum() % 2:
                out.materials[k] = "night"
    bead = joint[:: 12]
    m = s.field.normal(bead)
    side = unit(np.cross(unit(np.gradient(bead, axis=0)), m))
    out.extend(kit.swept(bead, side, m, [(0.0070, -0.003), (0.0050, 0.0040), (0.0, 0.0060), (-0.0050, 0.0040), (-0.0070, -0.003)], "rubber"))
    return s, out


def lining(way: str) -> Faces:
    """Roof lining, posts and wall panels, seen from the seats; without its door on the open side."""
    s = kit.BodyShell(box().grown(-0.055), chord=0.008, sizes=(0.08, 0.60), **BOX)
    turned_in = [Leg((-0.006, 0), (0.012, 0.044), "cloth", (0.7, -0.7), (1, 0))]
    glass = {name: s.curve(name, line, turned_in, -0.006, closed=closed, inside=inside, chord=0.0040) for name, (line, closed, inside) in {**openings(s), **skylights(s)}.items() if name != "door glass" or way == "shut"}
    if way == "open":
        frame = [(2.050, 0.660, 0.050), (1.325, 0.660, 0.050), (1.325, 2.205, 0.065), (1.965, 2.205, 0.100), (2.050, 1.500, 0.700)]
        s.curve("door", s.side(frame), [Leg((-0.006, 0), (0.0, 0.040), "black", (0.7, -0.7), (1, 0))], -0.006, chord=0.004)
    s.curve("tub", s.tub(glass["screen"], glass["backlight"], 0.035, (2.215, 0.900), (2.190, 0.560), (1.250, 0.560), (1.000, 0.900), (-3.45, 0.930)), [], 0.0, closed=False, inside=(0, 2.0, -0.8), chord=0.006)
    s.seed("top", (0.1, -0.8), "cloth", inwards=True)
    return s.build()


def outside(s: kit.BodyShell, n: kit.BodyShell) -> tuple[Faces, Faces, Faces]:
    """What is bolted on: (the left half, to be mirrored; what stands once; what belongs to the right side only, drawn on the left)."""
    left, once, right = Faces(), Faces(), Faces()
    # --- the front
    p, _ = n.place("front", *LAMP)
    left.extend(kit.headlamp(p - (0, 0, 0.022), (0.0, 0.0, 1.0), 0.112, stand=0.020, painted=False))
    p, m = n.place("front", 0.985, 0.680)
    left.extend(kit.small_lamp(p, unit(m + (0, 0, 0.6)), 0.030, "amber", (1.0, 1.0), segments=20))
    for x in np.linspace(0.0, 0.312, 8):  # a harp of upright bars
        top = 1.287 - 0.10 * (x / 0.33) ** 4
        q = n.lift("front", [(x, y) for y in np.linspace(0.700, top, 9)])
        # Bent once, not along every fold of the sheet behind it.
        q[:, 2] = np.polyval(np.polyfit(q[:, 1], q[:, 2], 2), q[:, 1]) - 0.014
        bar = kit.swept(q, (0, 0, 1), (1, 0, 0), [(-0.014, 0.0056), (0.002, 0.0052), (0.0060, 0.0030), (0.0072, 0.0), (0.0060, -0.0030), (0.002, -0.0052), (-0.014, -0.0056)][::-1], "chrome", caps=False)
        (once if x == 0 else left).extend(bar)
    once.extend(kit.plate([(-0.335, 0.655, 3.800), (0.335, 0.655, 3.800), (0.350, 1.315, 3.780), (-0.350, 1.315, 3.780)], "radiator", (0, 0, 1), (0.0, 0.0, 1.0, 1.0)))
    z = np.concatenate([np.linspace(3.885, 3.84, 6), np.linspace(3.78, 2.52, 26)])
    crown = n.lift("top", np.stack([np.zeros_like(z), z], -1))
    once.extend(kit.spear(crown, n.field.normal(crown), 0.030, 0.0150, tail=0.40))
    p, m = n.place("front", 0.0, 1.392)
    once.extend(kit.badge(p, m, 0.034))
    for z in np.linspace(2.66, 3.40, 9):  # slits in the bonnet's flank, each with its pressed hood
        q = n.lift("side", [(z - 0.012, 1.375), (z + 0.004, 1.525)])
        m = n.field.normal(q)
        left.extend(kit.swept(q, unit(np.cross(unit(q[1] - q[0]), m)), m, [(0.018, -0.002), (0.014, 0.011), (0.004, 0.014), (-0.012, 0.004), (-0.018, -0.002)], "paint"))
    p, m = n.place("side", 3.02, 1.335)
    left.extend(kit.door_handle(p, m, (0, 0, 1), length=0.10))
    blade, path = kit.bumper(n, True, 0.600, 0.120, 3.560, height=0.165, token="night")
    once.extend(blade)
    once.extend(bright_edge(path))
    for x in (0.34, 0.86):
        q = np.array([np.interp(x, path[:, 0], path[:, k]) for k in range(3)])
        left.extend(kit.dome(q + (0, 0, 0.0262), (0.05, 0, 1), 0.014))
        left.extend(kit.rod([q + (0, 0, -0.012), q + (-0.02, 0, -0.26)], 0.024, "black", 8, caps=False))
    once.extend(kit.on_bumper(path, 0.600, "plate0", (0.52, 0.118)))
    # --- the gutter's level and what hangs from it
    p, m = s.place("front", 0.0, 2.405)  # the sign box over the screen
    c = p + unit(m * (1, 0, 1)) * 0.035
    f, up, a = np.array([0, 0, 1.0]), np.array([0, 1.0, 0]), np.array([1.0, 0, 0])
    w, h, d = 0.560, 0.095, 0.055
    ring = rounded([(-w, -h, 0.03), (w, -h, 0.03), (w, h, 0.03), (-w, h, 0.03)], step=0.008)
    edge = np.array([c + a * x + up * y for x, y in ring])
    along = np.roll(ring, -1, 0) - np.roll(ring, 1, 0)
    out = np.array([a * v - up * u for u, v in along])
    once.extend(kit.swept(np.concatenate([edge, edge[:1]]), unit(np.concatenate([out, out[:1]])), f, [(0.0, -0.16), (0.0, d), (-0.010, d + 0.006), (-0.018, d - 0.004)], "paint", caps=False))
    q = [c + a * x * (w - 0.017) + up * y * (h - 0.017) + f * (d - 0.004) for x, y in ((-1, -1), (1, -1), (1, 1), (-1, 1))]
    once.extend(kit.plate(q, "plate2", (0, 0, 1)))
    # Screen: a post in the middle, two wipers that hang from above.
    once.extend(kit.on_glass(s, "front", [(0, y) for y in np.linspace(1.755, 2.239, 7)], 0.030, "chrome"))
    once.extend(kit.wipers(s, (0.470, 2.248), (0.455, 2.040), (0.440, 1.835)))
    once.extend(kit.wipers(s, (-0.470, 2.248), (-0.485, 2.040), (-0.500, 1.835)))
    # Mirrors on arms before the first post.
    p, m = s.place("side", 2.090, 1.860)
    head = p + (0.170, 0.060, 0.170)
    left.extend(kit.rod([p, p + (0.100, 0.015, 0.110), head + (-0.012, 0, 0.012)], 0.0085, "chrome", 8))
    left.extend(kit.turned(head, unit((-0.22, 0, -1)), [("black", [(0.0, -0.034), (0.060, -0.020), (0.078, 0.0), (0.078, 0.006)]), ("chrome", [(0.078, 0.006), (0.071, 0.008)]), ("silver", [(0.071, 0.008), (0.0, 0.008)])], 20, (1.0, 1.35)))
    # --- the flanks
    for y, width in ((1.475, 0.030), (1.075, 0.024)):  # both begin behind the door, which carries its own piece of the lower one
        left.extend(kit.flank_line(s, flowing([(1.291, y), (0.0, y), (-3.88, y)]), (), width, 0.009, tips=(0.0, 0.10), clear=0.014))
    for a_, b_ in WINDOWS:  # the upper third of a window slides
        left.extend(kit.on_glass(s, "side", [(z, 1.975) for z in np.linspace(a_ - 0.022, b_ + 0.022, 5)], 0.022))
        left.extend(kit.on_glass(s, "side", [((a_ + b_) / 2 + 0.01, y) for y in (1.985, 2.075, 2.168)], 0.018))
    for a_, b_ in ((1.060, 0.060), (-0.010, -0.960), (-2.330, -3.250)):
        p, m = s.place("side", (a_ + b_) / 2, 0.930)
        left.extend(kit.door_handle(p, m, (0, 0, 1), length=0.10))
        for z in (a_ - 0.16, b_ + 0.16):
            p, m = s.place("side", z, 0.985)
            left.extend(kit.rod([p + m * 0.007 - (0, 0, 0.045), p + m * 0.007 + (0, 0, 0.045)], 0.0075, "paint", 8))
    p, m = s.place("side", 0.12, 1.270)  # painted on the panel under the windows
    side = np.array([0, 0, -1.0])
    for sign in (1, -1):  # the name reads forwards on both sides
        q = [p + side * sign * x * 0.52 + up * y * 0.118 for x, y in ((-1, -1), (1, -1), (1, 1), (-1, 1))]
        q = [np.array([(s.lift("side", [(k[2], k[1])])[0][0] + 0.0022) * sign, k[1], k[2]]) for k in q]
        once.extend(kit.plate(q, "plate1", m * (sign, 1, 1)))
    # --- the tail
    once.extend(kit.on_glass(s, "rear", [(0, y) for y in np.linspace(1.602, 2.186, 6)], 0.030, "chrome"))
    for y in (0.735, 0.900):
        p, m = s.place("rear", 0.925, y)
        left.extend(kit.small_lamp(p, unit(m + (0, 0, -1.2)), 0.040, "tail" if y > 0.8 else "amber", (1.0, 1.0), stand=0.034, segments=24))
    p, m = s.place("rear", 0.0, 0.905)
    once.extend(kit.lens_plate(p + m * 0.012, m, (0, 1, 0), "plate0", (0.52, 0.118)))
    p, m = s.place("rear", 0.0, 1.005)
    once.extend(kit.plate_lamp(p, m))
    p, m = s.place("rear", 0.0, 0.775)
    once.extend(kit.door_handle(p, m, (1, 0, 0), length=0.13))
    for x in (0.30, 0.62):
        p, m = s.place("rear", x, 1.440)
        left.extend(kit.lid_hinge(p, m, np.cross(m, (1.0, 0, 0))))
    blade, path = kit.bumper(s, False, 0.590, 0.085, -3.560, height=0.130, token="night")
    once.extend(blade)
    once.extend(bright_edge(path))
    once.extend(kit.tail_pipe((-0.62, 0.470, -3.30), (-0.62, 0.455, -4.020), 0.030))
    # A ladder up the tail, on the left, and the rail round the luggage on the roof.
    rungs = np.linspace(1.02, 2.52, 7)
    for x in (0.845, 1.005):
        q = s.lift("rear", [(min(x, 0.985), y) for y in np.linspace(0.90, 2.62, 12)])
        q = q + unit(s.field.normal(q) * (0.2, 1, 1)) * 0.075
        q[:, 0] = x
        over = q[-1] + np.array([[0, 0.115, 0.03], [0, 0.150, 0.14], [0, 0.120, 0.27]])
        once.extend(kit.rod([q[0] + (0, -0.02, 0.085), *q, *over], 0.0125, "steel", 8))
    for y in rungs:
        k = s.lift("rear", [(0.90, y)])
        k = (k + unit(s.field.normal(k) * (0.2, 1, 1)) * 0.075)[0]
        once.extend(kit.rod([(0.845, k[1], k[2]), (1.005, k[1], k[2])], 0.0100, "steel", 6))
    rail = rounded([(0.0, 0.42), (0.80, 0.42, 0.16), (0.80, -3.28, 0.16), (0.0, -3.28)], closed=False, step=0.03)
    foot = s.lift("top", rail)
    over = np.stack([foot[:, 0], np.full(len(foot), float(foot[:, 1].max()) + 0.150), foot[:, 2]], -1)
    keep = kit_thin(over)
    left.extend(kit.rod(over[keep], 0.0130, "steel", 8, caps=False))
    left.extend(kit.rod(over[keep] - (0, 0.075, 0), 0.0100, "steel", 6, caps=False))
    for x, z in ((0.80, 0.22), (0.80, -0.48), (0.80, -1.18), (0.80, -1.88), (0.80, -2.58), (0.80, -3.08), (0.40, 0.42), (0.40, -3.28)):
        p = s.lift("top", [(x, z)])[0]
        left.extend(kit.rod([p - (0, 0.004, 0), (x, over[0, 1], z)], 0.0110, "steel", 6, caps=False))
        left.extend(kit.turned(p, (0, 1, 0), [("steel", [(0.030, -0.004), (0.028, 0.008), (0.012, 0.012)])], 10))
    for x in (0.14, 0.38, 0.62):  # slats the luggage lies on
        q = s.lift("top", [(x, z) for z in np.linspace(0.36, -3.22, 9)]) + (0, 0.030, 0)
        left.extend(kit.swept(q, (1, 0, 0), (0, 1, 0), [(0.045, -0.032), (0.045, 0.008), (0.040, 0.012), (-0.040, 0.012), (-0.045, 0.008), (-0.045, -0.032)], "wood", smooth=False))
    for z in (0.92, -0.30):  # two air scoops: one before the rack, one in it
        p = s.lift("top", [(0.0, z)])[0]
        if z > 0.5:
            once.extend(kit.turned(p, (0, 1, 0), [("second", [(0.150, -0.02), (0.150, 0.030)]), ("second", [(0.190, 0.034), (0.186, 0.060), (0.120, 0.085), (0.0, 0.092)])], 24))
    # --- below: floor, wells, tank, shafts
    for y, way in ((0.560, -1), (0.563, 1)):
        once.extend(kit.sheet([(x, y, z) for x, z in ((-0.80, -3.80), (0.80, -3.80), (1.00, -3.45), (1.04, 1.85), (0.82, 2.20), (-0.82, 2.20), (-1.04, 1.85), (-1.00, -3.45))], "black", (0, way, 0)))
        once.extend(kit.sheet([(x, y + 0.02, z) for x, z in ((-0.50, 2.30), (0.50, 2.30), (0.42, 3.80), (-0.42, 3.80))], "black", (0, way, 0)))
    left.extend(kit.rim_of(s, arc((REAR, HUB), ARCH + 0.024, 5, 171, step=0.09), 0.062, 0.030))
    for z, x, y in ((FRONT - ARCH - 0.045, 0.985, 0.60), (REAR - ARCH - 0.045, 0.930, 0.66)):  # rubber flaps behind the wheels
        left.extend(kit.sheet([(x - 0.17, 0.17, z - 0.05), (x + 0.15, 0.17, z - 0.05), (x + 0.15, y, z), (x - 0.17, y, z)], "rubber", (0, 0, -1)))
        left.extend(kit.sheet([(x - 0.17, 0.17, z - 0.044), (x + 0.15, 0.17, z - 0.044), (x + 0.15, y, z + 0.006), (x - 0.17, y, z + 0.006)], "rubber", (0, 0, 1)))
    left.extend(kit.wheel_well(0.60, 1.110, HUB, FRONT, ARCH + 0.035, segments=24))
    left.extend(kit.wheel_well(0.52, 1.130, HUB, REAR, ARCH + 0.035, segments=24))
    once.extend(kit.turned((0.55, 0.42, 0.20), (0, 0, 1), [("black", [(0.0, -0.42), (0.150, -0.42)]), ("black", [(0.150, -0.42), (0.150, 0.42)]), ("black", [(0.150, 0.42), (0.0, 0.42)])], 20))
    once.extend(kit.rod([(0, 0.44, 2.2), (0, 0.44, REAR)], 0.045, "steel", 10, caps=False))
    for z, x in ((FRONT, 0.90), (REAR, 0.74)):
        once.extend(kit.rod([(-x, AXLE, z), (x, AXLE, z)], 0.055, "black", 10, caps=False))
    once.extend(kit.turned((0, AXLE, REAR), (0, 0, 1), [("black", [(0.0, -0.20), (0.12, -0.17), (0.19, 0.0), (0.12, 0.17), (0.0, 0.20)])], 16))
    # The step under the passengers' door.
    right.extend(kit.swept([(1.02, 0.462, 2.03), (1.02, 0.462, 1.36)], (1, 0, 0), (0, 1, 0), [(-0.20, -0.016), (0.130, -0.016), (0.140, 0.0), (0.130, 0.016), (-0.20, 0.016)][::1], "steel"))
    return left, once, right


def bright_edge(path: np.ndarray) -> Faces:
    """A thin bright strip along the middle of a dark bumper, over both sides."""
    whole = np.concatenate([path[:0:-1] * (-1, 1, 1), path])[3:-3]
    along = unit(np.gradient(whole, axis=0))
    out = unit(np.cross(along, (0, 1.0, 0)))
    if out[len(out) // 2][2] * whole[len(whole) // 2][2] < 0:
        out = -out
    return kit.swept(whole + out * 0.0255, (0, 1.0, 0) * np.ones_like(whole), out, [(0.0110, -0.002), (0.0085, 0.0045), (0.0, 0.0065), (-0.0085, 0.0045), (-0.0110, -0.002)], "chrome")


def kit_thin(line: np.ndarray, bend: float = 0.12) -> np.ndarray:
    """The points of a line worth keeping: both ends and wherever it has turned by `bend`."""
    d = unit(np.diff(line, axis=0))
    keep, last = [0], d[0]
    for k in range(1, len(d)):
        if math.acos(float(np.clip(d[k] @ last, -1, 1))) > bend:
            keep.append(k)
            last = d[k]
    return np.array(sorted({*keep, len(line) - 1}))


def door_strip(s: kit.BodyShell) -> Faces:
    return kit.flank_line(s, flowing([(2.076, 1.075), (1.70, 1.075), (1.319, 1.075)]), (), 0.024, 0.009, clear=0.014)


def door_fittings(s: kit.BodyShell) -> Faces:
    """On the passengers' door, drawn on the left: its handle, its lock, its hinges and its piece of the bright strip."""
    out = door_strip(s)
    p, m = s.place("side", 1.375, 1.210)
    out.extend(kit.door_handle(p, m, (0, 0, 1), length=0.13))
    p, m = s.place("side", 1.375, 1.135)
    out.extend(kit.lock(p, m))
    for y in (0.86, 1.92):
        p, m = s.place("side", 2.092, y)
        out.extend(kit.rod([p + m * 0.008 - (0, 0.05, 0), p + m * 0.008 + (0, 0.05, 0)], 0.0085, "paint", 8))
    return out


def door_back() -> Faces:
    """The leaf from within: the same curve 3 cm further in, cut out round its window."""
    s = kit.BodyShell(box().grown(-0.0295), chord=0.006, sizes=(0.06, 0.50), **BOX)
    s.curve("door", s.side(DOOR), [], 0.0019, chord=0.0020)
    line, closed, inside = openings(s)["door glass"]
    s.curve("door glass", line, [Leg((-0.006, 0), (0.012, 0.022), "cloth", (0.7, -0.7), (1, 0))], -0.006, closed=closed, inside=inside, chord=0.0025)
    s.seed("side", (1.7, 1.0), "cloth", inwards=True)
    s.seed("side", (1.7, 1.8), "glass", 0.0175, inwards=True)  # the pane has two faces: by itself the door is seen from both sides
    return s.build()


def saloon() -> tuple[Faces, Faces]:
    """Seven rows of benches, the driver's place, the floor and the steps."""
    left, once = Faces(), Faces()
    once.extend(kit.sheet([(-0.84, FLOOR, -3.72), (-1.05, FLOOR, -3.30), (-1.09, FLOOR, -2.60), (-1.09, FLOOR, 1.22), (1.09, FLOOR, 1.22), (1.09, FLOOR, -2.60), (1.05, FLOOR, -3.30), (0.84, FLOOR, -3.72)], "mat", (0, 1, 0)))
    once.extend(kit.sheet([(-0.35, FLOOR, 1.22), (-0.35, FLOOR, 2.16), (0.86, FLOOR, 2.16), (1.02, FLOOR, 1.88), (1.06, FLOOR, 1.22)], "mat", (0, 1, 0)))
    once.extend(kit.sheet([(-1.09, 0.680, 1.22), (-1.04, 0.680, 1.88), (-0.86, 0.680, 2.16), (-0.35, 0.680, 2.16), (-0.35, 0.680, 1.22)], "mat", (0, 1, 0)))
    once.extend(kit.sheet([(-0.35, 0.680, 1.22), (-0.35, 0.680, 2.16), (-0.35, FLOOR, 2.16), (-0.35, FLOOR, 1.22)], "cloth", (-1, 0, 0)))
    once.extend(kit.sheet([(-1.09, 0.680, 1.22), (-0.35, 0.680, 1.22), (-0.35, FLOOR, 1.22), (-1.09, FLOOR, 1.22)], "cloth", (0, 0, 1)))
    once.extend(kit.sheet([(-0.88, 0.66, 2.16), (0.88, 0.66, 2.16), (0.86, 1.60, 2.17), (-0.86, 1.60, 2.17)], "black", (0, 0, -1)))
    once.extend(kit.dashboard(0.930, 2.085, 1.640, 0.200, 0.110, 0.860, 0.560))
    once.extend(kit.steering_wheel((0.560, 1.520, 1.830), (0, 0.80, -0.60), 0.245))
    once.extend(kit.cushion((0.560, 1.330, 1.390), (0.50, 0.14, 0.46), "seat", 0.022))
    once.extend(kit.cushion((0.560, 1.620, 1.140), (0.48, 0.10, 0.56), "seat", 0.022, kit.pitched(80)))
    once.extend(kit.rod([(0.560, FLOOR, 1.390), (0.560, 1.270, 1.390)], 0.050, "black", 10, caps=False))
    for k in range(6):
        z = 0.660 - 0.705 * k
        left.extend(kit.cushion((0.700, 1.360, z), (0.840, 0.130, 0.430), "seat", 0.022))
        left.extend(kit.cushion((0.700, 1.650, z - 0.255), (0.840, 0.090, 0.620), "seat", 0.022, kit.pitched(78)))
        left.extend(kit.sheet([(0.300, FLOOR, z + 0.12), (0.300, FLOOR, z - 0.20), (0.300, 1.300, z - 0.20), (0.300, 1.300, z + 0.12)], "steel", (-1, 0, 0)))
        q = np.array([(0.300, 1.925, z - 0.300), (0.330, 1.968, z - 0.309), (1.060, 1.968, z - 0.309), (1.085, 1.925, z - 0.300)])
        left.extend(kit.rod(q, 0.0100, "chrome", 6))
    once.extend(kit.cushion((0, 1.360, -3.420), (1.940, 0.130, 0.430), "seat", 0.022))
    once.extend(kit.cushion((0, 1.640, -3.640), (1.780, 0.090, 0.580), "seat", 0.022, kit.pitched(80)))
    for x in (0.86,):  # the nets over the seats
        q = [(x, 2.235, z) for z in np.linspace(1.05, -3.35, 3)]
        left.extend(kit.rod(q, 0.0090, "chrome", 6))
    return left, once


# Where the load stands in the coach: README.md repeats it.
LOAD = np.array([0.0, 2.862, -1.430])


def roof_load(s: kit.BodyShell) -> kit.VehicleBuilder:
    """A Saturday's load for the rail on the roof, a part of its own: eighteen pairs of skis in three layers, tips up behind, roped
    down to the rail, and before them the guests' cases and rucksacks. Its pivot is LOAD, on the slats."""
    import kestrel_ski_kit as skis

    b = kit.VehicleBuilder()
    slats = max(float(p[1]) for x in (0.14, 0.38, 0.62) for p in s.lift("top", [(x, z) for z in np.linspace(-0.6, -2.9, 9)])) + 0.042
    colours = ("honey", "redLacquer", "hickory", "blackLacquer", "honey", "blueLacquer", "hickory", "redLacquer", "honey", "hickory", "blueLacquer")
    layers = ((0.002, -0.630, 0.210, 7), (0.071, -0.520, 0.208, 6), (0.140, -0.425, 0.212, 5))
    n = 0
    for up, first, step, count in layers:
        for k in range(count):
            length = (2.05, 1.95, 2.10, 1.90, 2.00)[(n * 3 + 1) % 5]
            x, front = first + step * k, -0.735 - 0.055 * ((n * 7) % 5) / 4
            yaw = 0.020 * math.sin(2.1 * n + 0.6)
            for side in (-1, 1):
                turn = yaw + side * 0.005
                with b.push_axes(tuple(np.array([x + side * 0.0465, slats + up, front - 0.012 * side]) - LOAD), (1, 0, turn), (turn, 0.0, -1)):
                    skis.ski(b, length, colours[n % len(colours)], line=False, binding=False, plain=True)
                    toe = 0.505 * length
                    _, thick, rise = skis.ski_section(toe, length)
                    b.box((0, toe, rise + thick + 0.012), (0.078, 0.050, 0.026), skis.STEEL)
            n += 1
    faces = Faces()
    # Three ropes from rail to rail, tight over the stack.
    for z in (-1.02, -1.72, -2.34):
        rail = float(s.lift("top", [(0.80, z)])[0][1]) + 0.115
        crown = slats + layers[-1][0] + 0.052
        q = np.array([(-0.800, rail, z + 0.01), (-0.700, slats + 0.060, z), (-0.500, crown - 0.004, z), (0.0, crown + 0.003, z), (0.500, crown - 0.004, z), (0.700, slats + 0.060, z), (0.800, rail, z - 0.01)])
        faces.extend(kit.rod(q, 0.0065, "cloth", 6))
        for x in (-0.800, 0.800):  # its hitch round the rail
            faces.extend(kit.turned((x, rail, z), (0, 0, 1), [("cloth", [(0.0132, -0.016), (0.0205, -0.012), (0.0205, 0.012), (0.0132, 0.016)])], 10))

    def upright(yaw: float) -> np.ndarray:
        a = math.radians(yaw)
        return np.array([[math.cos(a), 0, math.sin(a)], [0, 1, 0], [-math.sin(a), 0, math.cos(a)]])

    # Cases: (middle x, z), size, height over the slats, turned by degrees, leather or wood.
    for x, z, (w, h, d), up, yaw, token in ((-0.440, -0.165, (0.660, 0.200, 0.440), 0.0, 4, "strap"), (0.300, -0.185, (0.700, 0.220, 0.450), 0.0, -3, "strap"), (-0.420, -0.150, (0.560, 0.170, 0.380), 0.200, -6, "wood")):
        case = kit.cushion((0, 0, 0), (w, h, d), token, 0.004, corner=0.018)
        for q in (-0.28, 0.28):  # the bands round it
            case.extend(kit.swept([(w * q, h / 2 + 0.006, -d / 2), (w * q, h / 2 + 0.008, d / 2)], (1, 0, 0), (0, 1, 0), [(0.016, -0.004), (0.015, 0.002), (-0.015, 0.002), (-0.016, -0.004)], "black"))
            for way in (-1, 1):
                case.extend(kit.sheet([(w * q - 0.016, -h / 2, way * (d / 2 + 0.003)), (w * q + 0.016, -h / 2, way * (d / 2 + 0.003)), (w * q + 0.016, h / 2 - 0.004, way * (d / 2 + 0.003)), (w * q - 0.016, h / 2 - 0.004, way * (d / 2 + 0.003))], "black", (0, 0, way)))
        grip = np.array([(-0.07, 0.02, d / 2), (-0.055, 0.02, d / 2 + 0.028), (0.055, 0.02, d / 2 + 0.028), (0.07, 0.02, d / 2)])
        case.extend(kit.rod(grip, 0.0075, "bakelite", 6, caps=False))
        faces.extend(case.moved((x, slats + up + h / 2, z), upright(yaw)))
    # Two rucksacks lying on the case: a bag, its flap with two straps, a pocket.
    for x, z, yaw in ((0.140, -0.170, 14), (0.470, -0.200, -9)):
        bag = kit.cushion((0, 0, 0), (0.300, 0.190, 0.390), "cloth", 0.035, corner=0.075)
        bag.extend(kit.cushion((0, 0.082, 0.085), (0.262, 0.060, 0.215), "strap", 0.014, corner=0.050))
        bag.extend(kit.cushion((0, 0.080, -0.100), (0.170, 0.075, 0.130), "cloth", 0.016, corner=0.040))
        for q in (-0.070, 0.070):
            bag.extend(kit.swept([(q, 0.119, 0.150), (q, 0.127, 0.070), (q, 0.122, -0.010), (q, 0.133, -0.060), (q, 0.128, -0.140)], (1, 0, 0), (0, 1, 0), [(0.011, -0.006), (0.010, 0.002), (-0.010, 0.002), (-0.011, -0.006)], "black"))
        faces.extend(bag.moved((x, slats + 0.220 + 0.098, z), upright(yaw)))
    b.put(faces.moved(-LOAD), "Post")
    return b


def build() -> None:
    shell, shut = passengers("shut")
    _, hole = passengers("open")
    leaf_shell, leaf = passengers("leaf")
    front, skin = bonnet_and_wings()
    left, once, right = outside(shell, front)
    seats, furniture = saloon()
    both = Faces().extend(skin).extend(left).extend(seats)
    shared = Faces().extend(both).extend(both.mirrored()).extend(once).extend(furniture).extend(right.mirrored())
    whole = Faces().extend(shared).extend(shut).extend(lining("shut")).extend(Faces().extend(shut).extend(lining("shut")).extend(door_fittings(shell)).mirrored())
    p, m = shell.place("side", 1.375, 1.210)  # the driver's own door has a handle too
    driver = kit.door_handle(p, m, (0, 0, 1), length=0.11).extend(door_strip(shell))
    whole.extend(driver)
    doorless = Faces().extend(shared).extend(shut).extend(lining("shut")).extend(driver).extend(Faces().extend(hole).extend(lining("open")).mirrored())
    # The door by itself hangs on the origin: its hinge line, at its front edge, stands on the Y axis.
    # The door's place in the body is this point, mirrored to the right side: README.md repeats it.
    hinge = np.array([float(shell.lift("side", [(2.092, 1.0)])[0][0]), DOOR[0][1], 2.092])
    door = Faces().extend(leaf).extend(door_fittings(leaf_shell)).extend(door_back()).moved(-hinge).mirrored()

    wheel, twin = kit.heavy_wheel(RADIUS, TYRE, RIM), kit.heavy_wheel(RADIUS, TYRE, RIM, TWIN)
    rolling = kit.set_of_wheels((FRONT,), (TRACK_FRONT,), AXLE, wheel).extend(kit.set_of_wheels((REAR,), (TRACK_REAR,), AXLE, twin))
    roof = kit.night_of_snow(box(), BOX, shell, ((0.0, -0.930), (0.960, 2.580), 0.105, 5.0, ((3, 0.008, 0.4), (7, 0.006, 2.0), (13, 0.005, 1.0))))
    lid = kit.night_of_snow(nose(), NOSE, front, ((0.0, 3.120), (0.440, 0.560), 0.050, 3.4, ((3, 0.020, 1.2), (5, 0.024, 0.3), (8, 0.016, 2.2))), ((0.880, 3.060), (0.190, 0.420), 0.036, 2.8, ((3, 0.030, 0.2), (5, 0.03, 1.4))))
    under = kit.uncovered(kit.uncovered(whole, roof), lid)

    def of(*faces: Faces) -> kit.VehicleBuilder:
        b = kit.VehicleBuilder()
        for f in faces:
            b.put(f, "Post")
        return b

    print("the door hangs at x", round(-hinge[0], 3), "y", hinge[1], "z", hinge[2])
    print("triangles: body", whole.triangles(), "wheels", rolling.triangles(), "snow", roof.triangles() + lid.triangles())
    kit.run(__file__, {
        "PostCoach": of(whole, rolling), "PostCoachSnow": of(under, rolling, roof, lid), "PostCoachLoad": roof_load(shell), "PostCoachBody": of(doorless), "PostCoachDoor": of(door),
        "PostCoachWheelFront": of(wheel), "PostCoachWheelRear": of(twin)}, {})


if __name__ == "__main__":
    build()
