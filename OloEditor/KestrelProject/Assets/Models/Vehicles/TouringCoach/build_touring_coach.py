"""KESTREL touring coach of about 1975: the high-floor coach a ski club hires, with a hold for skis and cases.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_touring_coach.py

An own body in the period's proportions: OloEditor/KestrelProject/docs/content/reference/coach-1975.md has the measures and what it must not look like. It drives to +Z.
The door and the flaps of the hold that open are on the right (-X); every part is drawn on the left and mirrored.
"""

import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_modern_car_kit as modern  # noqa: E402
import kestrel_seventies_ski_kit as skis  # noqa: E402
import kestrel_vehicle_kit as kit  # noqa: E402
from kestrel_materials import LIBRARY, _m  # noqa: E402
from kestrel_shell import Faces, Field, Leg, Solid, Spline, arc, flat, rounded, unit  # noqa: E402

LIBRARY["CoachOrange"] = _m("CoachOrange", "The narrow orange band of the touring coach", color=(0.640, 0.185, 0.028), metallic=0.0, roughness=0.30)
LIBRARY["CoachBrown"] = _m("CoachBrown", "The broad brown band of the touring coach", color=(0.0578, 0.0194, 0.0080), metallic=0.0, roughness=0.435)
LIBRARY["CoachLinen"] = _m("CoachLinen", "White head covers on a coach's seats", color=(0.720, 0.700, 0.650), metallic=0.0, roughness=0.90)
kit.PLAIN.update(brown="CoachBrown", orange="CoachOrange", linen="CoachLinen")

PAINT = "Touring"
FRONT, REAR = 3.050, -2.550  # the axles
RADIUS, RIM, TYRE = 0.500, 0.290, 0.265
TRACK_FRONT, TRACK_REAR, TWIN = 1.040, 1.075, 0.300
AXLE = RADIUS - kit.SUNK
HUB, ARCH = AXLE + 0.020, 0.585
SILL = 0.360
FLOOR = 1.300
BOX = dict(axis=(-4.40, 4.40), height=1.60, radius=1.05, far=6.5)
LOW, HIGH = 1.850, 2.860  # the windows
WINDOWS = [(2.900 - 1.320 * k, 2.900 - 1.320 * k - 1.262) for k in range(6)]
SLANT = [(3.560, LOW, 0.060), (2.958, LOW, 0.060), (2.958, HIGH, 0.070), (3.260, HIGH, 0.090)]  # the short pane behind the door
DOOR = [(4.640, 0.440, 0.060), (3.740, 0.440, 0.060), (3.740, 2.830, 0.080), (4.560, 2.830, 0.120), (4.660, 1.900, 0.900)]
DOOR_GLASS = [(4.545, 1.560, 0.060), (3.835, 1.560, 0.060), (3.835, 2.735, 0.070), (4.475, 2.735, 0.100)]
DOOR_LOW = [(4.545, 0.840, 0.060), (3.835, 0.840, 0.060), (3.835, 1.330, 0.060), (4.545, 1.330, 0.060)]
FLAPS = [(2.370 - 1.440 * k, 2.370 - 1.440 * k - 1.400) for k in range(3)]  # of the hold, from axle to axle
FLAP_LOW, FLAP_HIGH = 0.430, 1.090
OPENING = FLAPS[1:]  # those that open, on the right
BANDS = {"brown": (1.420, 1.720), "orange": (1.315, 1.378)}  # painted under the windows: a broad one in brown, a narrow one in orange
LAMPS = [(0.865, 0.800), (0.865, 1.010)]  # two round ones, one over the other
LAMP = 0.083



def body() -> Field:
    return Field(Solid(
        top=Spline((-5.6, 3.090), (-4.8, 3.165), (-3.0, 3.200), (1.0, 3.200), (3.6, 3.190), (4.6, 3.160), (5.4, 3.080)), waist=flat(1.40), base=flat(-0.40),
        half=Spline((-5.6, 1.215), (-4.6, 1.245), (-2.0, 1.250), (3.0, 1.250), (4.4, 1.240), (5.6, 1.190)),
        front=Spline((0.3, 5.380), (0.8, 5.470), (1.25, 5.500), (1.60, 5.465), (2.20, 5.335), (2.75, 5.165), (3.05, 5.060), (3.30, 4.960)),
        back=Spline((0.3, -5.400), (0.9, -5.480), (1.6, -5.500), (2.2, -5.455), (2.7, -5.370), (3.0, -5.290), (3.3, -5.180)),
        middle=0.0, side=10.0, up=8.5, down=7.0, nose=15.0, tail=17.0, taper=0.045, tuck=0.02))


def openings(s: kit.BodyShell, wrap: float = 0.0) -> dict:
    """Every window, drawn once and lifted onto the skin and onto the lining: (line, closed, inside)."""
    out = {
        "door glass": (s.side(DOOR_GLASS), True, None),
        "door low glass": (s.side(DOOR_LOW), True, None),
        "slant": (s.side(SLANT), True, None),
        "screen": (s.pane("front", 1.480, 2.900, 1.165 + wrap, 1.085 + wrap, 0.120, (0.0, 0.020)), False, (0, 2.2, 5.0)),
        "backlight": (s.pane("rear", 1.930, 2.850, 1.060, 1.000, 0.150, (0.0, 0.020)), False, (0, 2.4, -5.2)),
    }
    for k, (a, b) in enumerate(WINDOWS):
        out[f"window {k}"] = (s.side([(a, LOW, 0.060), (b, LOW, 0.060), (b, HIGH, 0.070), (a, HIGH, 0.070)]), True, None)
    return out


def flat_joint(inner: str, outer: str = "paint") -> list[Leg]:
    """Where two colours meet: no step, only triangle edges."""
    return [Leg((-0.0020, 0), (0.0, 0.0), outer, (0, 1), (0, 1)), Leg((0.0, 0.0), (0.0020, 0), inner, (0, 1), (0, 1))]


def skin(way: str) -> tuple[kit.BodyShell, Faces]:
    """One side of the body. `way`: "shut", or "open" with the holes of door and flaps."""
    s = kit.BodyShell(body(), chord=0.0018, sizes=(0.030, 0.400), turn=0.280, **BOX)
    s.wheels, s.splash = (FRONT, REAR), 0.30
    line = [(FRONT + ARCH + 0.10, SILL), (FRONT + ARCH + 0.006, SILL, 0.050), *arc((FRONT, HUB), ARCH, 8, 172), (FRONT - ARCH - 0.006, SILL, 0.050), (REAR + ARCH + 0.006, SILL, 0.050), *arc((REAR, HUB), ARCH, 8, 172), (REAR - ARCH - 0.006, SILL, 0.050), (REAR - ARCH - 0.30, SILL)]
    low = s.side(line, closed=False)
    rear, front = s.ends
    ahead = s.lift("around", [(x, SILL) for x in np.linspace(front, s.around(low[0]), 260)[:-1]])
    behind = s.lift("around", [(x, SILL) for x in np.linspace(s.around(low[-1]), rear, 260)[1:]])
    s.curve("lower edge", np.concatenate([ahead, low, behind]), kit.EDGE, kit.EDGE_AT, closed=False, inside=(0.5, 0.0, 0), chord=0.0018)
    s.curve("door", s.side(DOOR), *((kit.GAP, *kit.GAP_AT) if way == "shut" else (kit.JAMB, -0.0088)))
    for name, (outline, closed, inside) in openings(s, 0.038).items():  # the lining is narrower than the skin: its screen does not reach as far round the corner
        if way == "shut" or not name.startswith("door"):
            s.curve(name, outline, kit.SEAL, *kit.SEAL_AT, closed=closed, inside=inside, chord=0.0012)
    for k, (a, b) in enumerate(FLAPS):
        hole = way == "open" and k > 0
        s.curve(f"flap {k}", s.side([(a, FLAP_LOW, 0.035), (b, FLAP_LOW, 0.035), (b, FLAP_HIGH, 0.035), (a, FLAP_HIGH, 0.035)]), *((kit.JAMB, -0.0088) if hole else (kit.GAP, *kit.GAP_AT)))
        if not hole:
            s.seed("side", ((a + b) / 2, 0.75), "alloy")
    for token, (y0, y1) in BANDS.items():  # both begin slanting behind the door and run straight to the tail
        cut = 0.5 * (y1 - y0)
        s.curve(f"band {token}", s.side([(3.560 - cut, y0, 0.012), (-5.060, y0, 0.012), (-5.060, y1, 0.012), (3.560, y1, 0.012)]), flat_joint(token), -0.0020, 0.0020, chord=0.0014)
        s.seed("side", (0.0, (y0 + y1) / 2), token)
    s.curve("lamp panel", s.lift("front", rounded([(0.740, 0.675, 0.045), (0.990, 0.675, 0.045), (0.990, 1.135, 0.045), (0.740, 1.135, 0.045)])), modern.JOINT, *modern.JOINT_AT, chord=0.0010)
    s.seed("front", (0.765, 0.905), "plastic", modern.PANE_IN)
    for at in LAMPS:
        kit.lamp_hole(s, at, LAMP)
    s.curve("front band", s.pane("front", 1.200, 1.400, 1.010, 1.010, 0.012), flat_joint("brown"), -0.0020, 0.0020, closed=False, inside=(0, 1.30, 5.5), chord=0.0014)
    s.seed("front", (0.6, 1.30), "brown")
    s.curve("engine lid", s.pane("rear", 0.620, 1.720, 0.900, 0.900, 0.070), kit.GAP, *kit.GAP_AT, closed=False, inside=(0, 1.2, -5.5), chord=0.0010)
    for view, at, token, out in (("side", (0.0, 1.20), "paint", 0), ("rear", (0.1, 1.2), "paint", 0), ("front", (0.1, 2.2), "glass", kit.GLASS_IN), ("rear", (0.1, 2.4), "glass", kit.GLASS_IN), ("side", (3.20, 2.2), "glass", kit.GLASS_IN)):
        s.seed(view, at, token, out)
    for a, b in WINDOWS:
        s.seed("side", ((a + b) / 2, 2.35), "glass", kit.GLASS_IN)
    if way == "shut":
        s.seed("side", (4.20, 1.45), "paint")
        s.seed("side", (4.20, 2.2), "glass", kit.GLASS_IN)
        s.seed("side", (4.20, 1.1), "glass", kit.GLASS_IN)
    modern.run_lines(s, (1.840,), -5.0, 3.5)
    return s, s.build()


def lining(way: str) -> Faces:
    """Roof lining, posts and panels under the windows, seen from the seats."""
    s = kit.BodyShell(body().grown(-0.060), chord=0.009, sizes=(0.10, 0.80), **BOX)
    turned_in = [Leg((-0.006, 0), (0.012, 0.048), "cloth", (0.7, -0.7), (1, 0))]
    glass = {name: s.curve(name, line, turned_in, -0.006, closed=closed, inside=inside, chord=0.0040) for name, (line, closed, inside) in openings(s).items() if name != "door low glass" and (name != "door glass" or way == "shut")}
    if way == "open":
        frame = [(4.600, 1.380, 0.040), (3.780, 1.380, 0.040), (3.780, 2.785, 0.070), (4.520, 2.785, 0.110)]
        s.curve("door", s.side(frame), [Leg((-0.006, 0), (0.0, 0.045), "black", (0.7, -0.7), (1, 0))], -0.006, chord=0.004)
    s.curve("tub", s.tub(glass["screen"], glass["backlight"], 0.035, (4.65, 1.300), (3.70, 1.300), (-4.90, 1.300)), [], 0.0, closed=False, inside=(0, 2.4, 0), chord=0.006)
    s.seed("top", (0.1, 0.0), "cloth", inwards=True)
    return s.build()


def ribs(s: kit.BodyShell, a: float, b: float) -> Faces:
    """Pressed bright metal on a flap of the hold: ribs along it, and a recessed handle's lever in the middle."""
    out = Faces()
    for y in np.arange(FLAP_LOW + 0.050, FLAP_HIGH - 0.030, 0.046):
        if abs(y - 0.985) < 0.036:
            ends = [(a - 0.045, (a + b) / 2 + 0.125), ((a + b) / 2 - 0.125, b + 0.045)]
        else:
            ends = [(a - 0.045, b + 0.045)]
        for z0, z1 in ends:
            q = s.lift("side", [(z, y) for z in np.linspace(z0, z1, 3)])
            n = s.field.normal(q)
            out.extend(kit.swept(q, (0, 1, 0) * np.ones_like(q), n, [(0.0150, -0.001), (0.0085, 0.0075), (-0.0085, 0.0075), (-0.0150, -0.001)], "alloy"))
    p, m = s.place("side", (a + b) / 2, 0.985)
    return out.extend(kit.door_handle(p, m, (0, 0, 1), length=0.150))



def outside(s: kit.BodyShell) -> tuple[Faces, Faces]:
    """What is bolted on: (the left half, to be mirrored; what stands once)."""
    left, once = Faces(), Faces()
    # --- the front: lamps in pairs, one bright bar between them, a deep bumper with the plate
    for at in LAMPS:
        p, _ = s.place("front", *at)
        left.extend(kit.headlamp(p, (0.0, 0.0, 1.0), LAMP, stand=0.020, painted=False))
    q = s.lift("front", [(x, 0.905) for x in np.linspace(-0.690, 0.690, 13)])
    once.extend(kit.swept(q, (0, 1, 0) * np.ones_like(q), s.field.normal(q), [(0.0260, -0.002), (0.0210, 0.0120), (0.0, 0.0170), (-0.0210, 0.0120), (-0.0260, -0.002)], "chrome"))
    p, m = s.place("front", 1.095, 1.030)
    left.extend(kit.small_lamp(p, unit(m + (0, 0, 0.5)), 0.036, "amber", (0.8, 1.9), segments=24))
    blade, path = kit.bumper(s, True, 0.490, 0.022, 4.74, height=0.270, token="brown")
    once.extend(blade)
    once.extend(edge_strip(path))
    once.extend(kit.on_bumper(path + (0, 0, 0.014), 0.490, "plate0", (0.52, 0.118)))
    air = s.lift("front", [(-0.270, 1.262), (0.270, 1.262), (0.270, 1.338), (-0.270, 1.338)])
    once.extend(kit.plate(air + (0, 0, 0.004), "louvres", (0, 0, 1), (0, 0, 1, 0.5)))
    # --- the screen: a bar between its halves, two wipers, and the roof's peak over it
    once.extend(kit.on_glass(s, "front", [(0, y) for y in np.linspace(1.495, 2.908, 7)], 0.036, "rubber"))
    for sign_ in (1, -1):
        once.extend(kit.wipers(s, (sign_ * 0.300, 1.445), (sign_ * 0.560, 1.700), (sign_ * 0.820, 1.960)))
    left.extend(visor(s))
    # --- mirrors on arms before the doors
    p, m = s.place("side", 4.720, 2.560)
    head = p + (0.230, -0.180, 0.300)
    left.extend(kit.rod([p, p + (0.120, 0.010, 0.190), head + (0, 0.200, 0)], 0.0110, "chrome", 8))
    left.extend(kit.cushion(head, (0.190, 0.360, 0.055), "plastic", 0.010, corner=0.035))
    left.extend(kit.plate([head + (x, y, -0.0300) for x, y in ((0.080, -0.160), (-0.080, -0.160), (-0.080, 0.160), (0.080, 0.160))], "silver", (0, 0, -1)))
    # --- the flanks
    left.extend(strip(s, 1.235, 3.545, -5.060, 0.030, 0.009))
    for a, b in WINDOWS[::2]:  # every second window has a vent that slides
        left.extend(kit.on_glass(s, "side", [(z, 2.620) for z in np.linspace(a - 0.022, b + 0.022, 5)], 0.024, "rubber"))
        left.extend(kit.on_glass(s, "side", [((a + b) / 2, y) for y in (2.632, 2.735, 2.838)], 0.020, "rubber"))
    # Air for the engine behind the last wheel.
    g = s.lift("side", [(z, y) for y in np.linspace(0.62, 1.08, 4) for z in np.linspace(-3.62, -4.62, 7)])
    n = s.field.normal(g)
    u0, v0, u1, v1 = kit.rect("louvres")
    uv = np.array([[(u0 + (u1 - u0) * f, v0 + (v1 - v0) * h) for f in np.linspace(0, 1, 7)] for h in np.linspace(0, 1, 4)])
    left.grid((g + n * 0.003).reshape(4, 7, 3), n.reshape(4, 7, 3), uv, "louvres")
    for z in (2.55, 0.0, -2.0, -4.95):  # small amber markers
        p, m = s.place("side", z, 1.165)
        left.extend(kit.small_lamp(p, m, 0.020, "amber", (1.6, 0.8), stand=0.012, segments=14))
    # --- the tail
    for y, token in ((0.800, "amber"), (0.955, "tail"), (1.110, "tail")):
        p, m = s.place("rear", 1.050, y)
        left.extend(kit.small_lamp(p, unit(m + (0, 0, -0.8)), 0.062, token, (1.0, 1.0), stand=0.022, segments=24))
    p, m = s.place("rear", 0.0, 0.830)
    once.extend(kit.lens_plate(p + m * 0.012, m, (0, 1, 0), "plate0", (0.52, 0.118)))
    p, m = s.place("rear", 0.0, 0.935)
    once.extend(kit.plate_lamp(p, m))
    p, m = s.place("rear", 0.0, 0.700)
    once.extend(kit.door_handle(p, m, (1, 0, 0), length=0.140))
    q = np.array([s.lift("rear", [(x, y)])[0] for x, y in ((0.560, 1.180), (-0.560, 1.180), (-0.560, 1.560), (0.560, 1.560))])
    once.extend(kit.plate(q - (0, 0, 0.010), "louvres", (0, 0, -1)))
    for x in (0.420, 0.760):
        p, m = s.place("rear", x, 1.720)
        left.extend(kit.lid_hinge(p, m, np.cross(m, (1.0, 0, 0))))
    blade, path = kit.bumper(s, False, 0.470, 0.020, -4.80, height=0.230, token="brown")
    once.extend(blade)
    once.extend(edge_strip(path))
    once.extend(kit.tail_pipe((-0.72, 0.330, -4.80), (-0.72, 0.320, -5.560), 0.050))
    # --- the roof: two hatches and the gutters
    for z in (2.30, -2.60):
        p = s.lift("top", [(0.0, z)])[0]
        once.extend(kit.cushion(p + (0, 0.020, 0), (0.860, 0.070, 0.760), "paint", 0.010, corner=0.070))
    left.extend(strip(s, 2.945, 4.600, -5.000, 0.022, 0.014))
    # --- below
    for y, way in ((0.385, -1), (0.388, 1)):
        once.extend(kit.sheet([(x, y, z) for x, z in ((-1.02, -5.34), (1.02, -5.34), (1.18, -4.9), (1.19, -3.2), (0.64, -3.15), (0.64, -1.95), (1.19, -1.90), (1.19, 2.42), (0.70, 2.45), (0.70, 3.65), (1.18, 3.70), (1.10, 5.05), (0.90, 5.36), (-0.90, 5.36), (-1.10, 5.05), (-1.18, 3.70), (-0.70, 3.65), (-0.70, 2.45), (-1.19, 2.42), (-1.19, -1.90), (-0.64, -1.95), (-0.64, -3.15), (-1.19, -3.2), (-1.18, -4.9))], "black", (0, way, 0)))
    for z, x_in in ((FRONT, 0.72), (REAR, 0.60)):
        left.extend(kit.rim_of(s, arc((z, HUB), ARCH + 0.022, 6, 174, step=0.09), 0.052, 0.012, "rubber"))
        left.extend(kit.wheel_well(x_in, 1.205, HUB, z, ARCH + 0.035, segments=24))
        once.extend(kit.rod([(-0.95, AXLE, z), (0.95, AXLE, z)], 0.060, "black", 10, caps=False))
        left.extend(kit.sheet([(0.84, 0.15, z - ARCH - 0.10), (1.20, 0.15, z - ARCH - 0.10), (1.20, 0.42, z - ARCH - 0.05), (0.84, 0.42, z - ARCH - 0.05)], "rubber", (0, 0, 1)))
        left.extend(kit.sheet([(0.84, 0.15, z - ARCH - 0.106), (1.20, 0.15, z - ARCH - 0.106), (1.20, 0.42, z - ARCH - 0.056), (0.84, 0.42, z - ARCH - 0.056)], "rubber", (0, 0, -1)))
    once.extend(kit.turned((0, AXLE, REAR), (0, 0, 1), [("black", [(0.0, -0.22), (0.13, -0.18), (0.21, 0.0), (0.13, 0.18), (0.0, 0.22)])], 16))
    once.extend(kit.sign_writing(s, "ANNA FAHRT REISEN", -0.45, sum(BANDS["brown"]) / 2, 0.170, "paint"))
    return left, once


def strip(s: kit.BodyShell, y: float, z0: float, z1: float, width: float, height: float) -> Faces:
    """A bright strip along the flank from z0 back to z1. The side is almost straight: a point every metre and a half carries it, where kit.flank_line sets one every
    9 cm. Towards the front and the tail the body turns in, and there they stand closer."""
    q = s.lift("side", [(z, y) for z in np.concatenate([np.linspace(z0, z0 - 2.0, 11)[:-1], np.linspace(z0 - 2.0, z1 + 1.0, 6)[:-1], np.linspace(z1 + 1.0, z1, 11)])])
    w = width / 2
    return kit.swept(q, (0, 1, 0) * np.ones_like(q), s.field.normal(q), [(w, -0.002), (w * 0.8, height * 0.75), (0.0, height), (-w * 0.8, height * 0.75), (-w, -0.002)], "chrome")


def visor(s: kit.BodyShell) -> Faces:
    """The roof goes on 12 cm over the screen like the peak of a cap, round to the doors. Drawn on the left."""
    end = s.ends[1]
    stop = s.around(s.lift("side", [(4.72, 2.985)])[0])
    q = s.lift("around", [(x, 2.985) for x in np.linspace(end, stop, 26)])
    q[0, 0] = 0.0
    n = s.field.normal(q)
    out = unit(n * (1, 0, 1))
    reach = 0.120 * np.clip(np.linspace(1.6, 0.0, 26), 0.12, 1.0)[:, None]  # it runs out towards the doors
    up = np.array([0, 1.0, 0]) * np.ones_like(q)
    # Sections of their own along the line, since the peak's depth changes: top, rounded lip, underside.
    rows = [q + up * 0.050 - out * 0.004, q + up * 0.036 + out * reach * 0.62, q + up * 0.018 + out * reach * 0.94, q + out * reach, q - up * 0.012 + out * reach * 0.96, q - up * 0.020 - out * 0.004]
    lean = [up, unit(up + out * 0.35), unit(up + out * 1.2), out, unit(out - up * 1.2), -up]
    p, m = np.stack(rows), np.stack(lean)
    along = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(q, axis=0), axis=1))])
    u0, v0, u1, v1 = kit.rect("paint")
    uv = np.stack([np.stack([along / 2, np.full(26, v0 + (v1 - v0) * (0.92 - 0.02 * k))], -1) for k in range(len(rows))])
    faces = Faces()
    faces.grid(p, m, uv, "paint")
    return faces


def edge_strip(path: np.ndarray) -> Faces:
    """A rubber strip along the middle of a bumper, over both sides."""
    whole = np.concatenate([path[:0:-1] * (-1, 1, 1), path])[3:-3]
    along = unit(np.gradient(whole, axis=0))
    out = unit(np.cross(along, (0, 1.0, 0)))
    if out[len(out) // 2][2] * whole[len(whole) // 2][2] < 0:
        out = -out
    return kit.swept(whole + out * 0.0255, (0, 1.0, 0) * np.ones_like(whole), out, [(0.0280, -0.002), (0.0230, 0.0100), (-0.0230, 0.0100), (-0.0280, -0.002)], "rubber")


def head_cover(x: float, z: float) -> Faces:
    """The white cloth over the top of a backrest, down before and behind; `z` is the backrest's middle."""
    turn = kit.pitched(76)
    q = np.array([(0.030, 0.070), (0.300, 0.060), (0.372, 0.040), (0.392, 0.0), (0.386, -0.054), (0.180, -0.060)])  # up along the back, out before it
    out = Faces()
    for (u0, o0), (u1, o1) in zip(q, q[1:]):
        # In the cushion's own frame its show face is +y and its upper end -z.
        ring = np.array([(-0.150, o0, -u0), (0.150, o0, -u0), (0.150, o1, -u1), (-0.150, o1, -u1)]) @ turn.T + (x, FLOOR + 0.800, z)
        middle = np.array([0.0, 0.0, -0.200]) @ turn.T + (x, FLOOR + 0.800, z)
        out.extend(kit.sheet(ring, "linen", unit(ring.mean(0) - middle)))
    return out


def saloon() -> tuple[Faces, Faces]:
    """Twelve rows of double seats with the aisle between, the driver's low place, the floor and the steps."""
    left, once = Faces(), Faces()
    once.extend(kit.sheet([(-1.17, FLOOR, -5.25), (1.17, FLOOR, -5.25), (1.18, FLOOR, 3.62), (-1.18, FLOOR, 3.62)], "mat", (0, 1, 0)))
    once.extend(kit.sheet([(-1.16, 0.80, 3.62), (1.16, 0.80, 3.62), (1.16, FLOOR, 3.62), (-1.16, FLOOR, 3.62)], "cloth", (0, 0, 1)))
    once.extend(kit.sheet([(-0.30, 0.80, 3.62), (1.16, 0.80, 3.62), (1.10, 0.80, 5.20), (-0.30, 0.80, 5.20)], "mat", (0, 1, 0)))
    for k, y in enumerate((0.430, 0.650, 0.870, 1.090)):  # four steps from the door, turning to the aisle
        x0, x1 = -1.16 + 0.22 * k, -0.30
        once.extend(kit.sheet([(x0, y, 3.72), (x1, y, 3.72), (x1, y, 4.70), (x0, y, 4.70)], "mat", (0, 1, 0)))
        once.extend(kit.sheet([(x0 + 0.22, y, 3.72), (x0 + 0.22, y, 4.70), (x0 + 0.22, y + 0.22, 4.70), (x0 + 0.22, y + 0.22, 3.72)], "steel", (-1, 0, 0)))
    # What closes the well of the steps: towards the wheel, towards the front, towards the driver.
    for z, way in ((3.715, 1), (4.705, -1)):
        once.extend(kit.sheet([(-1.200, 0.386, z), (-0.300, 0.386, z), (-0.300, FLOOR, z), (-1.200, FLOOR, z)], "cloth", (0, 0, way)))
    once.extend(kit.sheet([(-0.300, 0.386, 3.62), (-0.300, 0.386, 4.705), (-0.300, 1.090, 4.705), (-0.300, 1.090, 3.62)], "cloth", (-1, 0, 0)))
    once.extend(kit.dashboard(1.080, 5.020, 1.620, 0.240, 0.300, 0.960, 0.560))
    once.extend(kit.steering_wheel((0.620, 1.560, 4.660), (0, 0.90, -0.44), 0.260))
    once.extend(modern.seat(0.620, 4.080, 1.270, 0.54, 78.0, 0.66))
    once.extend(kit.rod([(0.620, 0.80, 4.080), (0.620, 1.240, 4.080)], 0.055, "black", 10, caps=False))
    for k in range(12):
        z = 3.240 - 0.708 * k
        left.extend(kit.cushion((0.690, FLOOR + 0.430, z), (0.900, 0.130, 0.440), "seat", 0.020))
        for x in (0.462, 0.918):
            left.extend(kit.cushion((x, FLOOR + 0.800, z - 0.270), (0.440, 0.105, 0.760), "seat", 0.022, kit.pitched(76)))
            left.extend(head_cover(x, z - 0.270))
        left.extend(kit.sheet([(0.250, FLOOR, z + 0.13), (0.250, FLOOR, z - 0.22), (0.250, FLOOR + 0.40, z - 0.22), (0.250, FLOOR + 0.40, z + 0.13)], "steel", (-1, 0, 0)))
    once.extend(kit.sheet([(0.72, 2.690, 3.40), (1.14, 2.720, 3.40), (1.14, 2.720, -5.05), (0.72, 2.690, -5.05)], "cloth", (0, -1, 0)).extend(kit.sheet([(-0.72, 2.690, 3.40), (-1.14, 2.720, 3.40), (-1.14, 2.720, -5.05), (-0.72, 2.690, -5.05)], "cloth", (0, -1, 0))))  # racks for bags
    return left, once


def hold() -> Faces:
    """The hold behind the flaps: seen when one is open, from the right."""
    z0, z1 = FLAPS[0][0] + 0.02, FLAPS[-1][1] - 0.02
    y0, y1, x = 0.400, 1.180, 1.170
    out = kit.sheet([(-x, y0, z0), (x, y0, z0), (x, y0, z1), (-x, y0, z1)], "mat", (0, 1, 0))
    out.extend(kit.sheet([(-x, y1, z0), (x, y1, z0), (x, y1, z1), (-x, y1, z1)], "black", (0, -1, 0)))
    out.extend(kit.sheet([(-x, y0, z0), (x, y0, z0), (x, y1, z0), (-x, y1, z0)], "wood", (0, 0, -1)))
    out.extend(kit.sheet([(-x, y0, z1), (x, y0, z1), (x, y1, z1), (-x, y1, z1)], "wood", (0, 0, 1)))
    return out.extend(kit.sheet([(x, y0, z0), (x, y0, z1), (x, y1, z1), (x, y1, z0)], "wood", (-1, 0, 0)))


# Where the load stands in the coach: README.md repeats it.
LOAD = np.array([-0.560, 0.400, -0.490])
SHELF = 0.330  # a board over half the hold's depth, for a second row


def put_skis(b: kit.VehicleBuilder) -> None:
    """Ten pairs standing on their edges like books, tips to the tail, the prints towards the flap: six on the floor, four on the board; a pair of poles by every other."""
    for n in range(10):
        row, k = (0, n) if n < 6 else (1, n - 6)
        x, foot = -1.030 + 0.105 * k + 0.008 * ((n * 5) % 3), 0.045 + (SHELF if row else 0.0)
        length, tail = (1.95, 1.85, 2.00, 1.80, 1.90)[(n * 3 + 1) % 5], 1.420 - 0.045 * ((n * 7) % 4)
        lean = (0.10, 0.17, 0.06, 0.13)[(n * 3) % 4]
        for side in (1, -1):  # base to base: +X of a ski is across it, +Y along it, its print faces +X x +Y
            with b.push_axes((x + side * -0.004, foot, tail - 0.012 * (side < 0)), (lean * side, side, 0), (0, 0, -1)):
                skis.ski(b, length, skis.DESIGNS[(n * 3 + row) % 8], binding=True)
        if n % 2 == 0:
            with b.push_axes((x - 0.045, foot + 0.030 + 0.012 * (n % 3), tail - 0.10), (0, 1, 0), (0, 0, -1)):
                skis.poles(b, 1.20 + 0.05 * (n % 3), (skis.RED, skis.ALLOY, skis.YELLOW)[(n // 2) % 3])


def hold_load() -> Faces:
    """What a ski club brings, behind the two flaps that open: the timbers and the board its skis stand on (`put_skis`), and cases. Its pivot is LOAD, on the hold's floor."""
    out = Faces()
    for z in (1.20, -0.30):
        for x in (-1.090, -0.390):  # posts of the board
            out.extend(kit.cushion((x, SHELF / 2, z), (0.036, SHELF, 0.050), "wood", 0.0, np.eye(3), corner=0.004))
    out.extend(kit.cushion((-0.740, SHELF - 0.012, 0.450), (0.750, 0.024, 1.750), "wood", 0.0, np.eye(3), corner=0.004))
    # Cases before them, two deep and stacked: middle (x, z), size, height of their foot, turned by degrees.
    for x, z, (w, h, d), up, yaw, token in (
            (-0.830, -0.920, (0.460, 0.230, 0.680), 0.0, 3, "strap"), (-0.850, -0.900, (0.430, 0.200, 0.620), 0.230, -4, "black"), (-0.820, -0.930, (0.400, 0.170, 0.560), 0.430, 5, "second"),
            (-0.300, -0.880, (0.480, 0.240, 0.700), 0.0, -3, "black"), (-0.280, -0.900, (0.440, 0.210, 0.640), 0.240, 2, "strap"), (-0.250, 0.600, (0.460, 0.230, 0.680), 0.0, 2, "second"), (-0.260, -0.150, (0.460, 0.230, 0.660), 0.0, -2, "strap")):
        a = np.radians(yaw)
        case = kit.cushion((0, 0, 0), (w, h, d), token, 0.004, np.eye(3), corner=0.020)  # turned by nothing: that closes its underside
        grip = np.array([(-w / 2, 0.02, -0.070), (-w / 2 - 0.028, 0.02, -0.055), (-w / 2 - 0.028, 0.02, 0.055), (-w / 2, 0.02, 0.070)])
        case.extend(kit.rod(grip, 0.0075, "bakelite", 6, caps=False))
        for q in (-0.30, 0.30):  # its two straps
            case.extend(kit.swept([(-w / 2 - 0.003, -h / 2, d * q), (-w / 2 - 0.003, h / 2 - 0.012, d * q)], (0, 0, 1), (-1, 0, 0), [(0.014, -0.004), (0.013, 0.003), (-0.013, 0.003), (-0.014, -0.004)], "rubber"))
        out.extend(case.moved((x, up + h / 2, z - (0.10 if z < -0.5 else 0.0)), np.array([[np.cos(a), 0, np.sin(a)], [0, 1, 0], [-np.sin(a), 0, np.cos(a)]])))
    return out


def leaf(outline, glass=(), token: str = "paint") -> tuple[kit.BodyShell, Faces]:
    """One moving panel by itself, drawn on the left: its outer face with the edges, and its inner face 3 cm further in."""
    s = kit.BodyShell(body(), chord=0.0018, sizes=(0.030, 0.400), turn=0.280, **BOX)
    s.wheels, s.splash = (FRONT, REAR), 0.30
    s.curve("leaf", s.side(outline), kit.LEAF, 0.0019, 0.0088)
    back = kit.BodyShell(body().grown(-0.0295), chord=0.006, sizes=(0.06, 0.60), **BOX)
    back.curve("leaf", back.side(outline), [], 0.0019, chord=0.0020)
    for k, ring in enumerate(glass):
        s.curve(f"glass {k}", s.side(ring), kit.SEAL, *kit.SEAL_AT, chord=0.0012)
        back.curve(f"glass {k}", back.side(ring), [Leg((-0.006, 0), (0.012, 0.022), "cloth", (0.7, -0.7), (1, 0))], -0.006, chord=0.0025)
        at = np.mean([p[:2] for p in ring], axis=0)
        s.seed("side", at, "glass", kit.GLASS_IN)
        back.seed("side", at, "glass", 0.0175, inwards=True)
    z, y = np.mean([p[0] for p in outline]), 1.445 if glass else np.mean([p[1] for p in outline])
    s.seed("side", (z, y), token)
    back.seed("side", (z, y), "cloth" if glass else "black", inwards=True)
    return s, s.build().extend(back.build())


def door_fittings(s: kit.BodyShell) -> Faces:
    p, m = s.place("side", 3.800, 1.440)
    return kit.door_handle(p, m, (0, 0, 1), length=0.120)


def build() -> None:
    shell, shut = skin("shut")
    _, holes = skin("open")
    left, once = outside(shell)
    seats, furniture = saloon()
    side = Faces().extend(left).extend(seats)
    flaps = [ribs(shell, a, b) for a, b in FLAPS]
    shared = Faces().extend(side).extend(side.mirrored()).extend(once).extend(furniture)
    near = Faces().extend(shut).extend(lining("shut")).extend(door_fittings(shell))  # the left side, always shut
    for f in flaps:
        near.extend(f)
    whole = Faces().extend(shared).extend(near).extend(near.mirrored())
    opened = Faces().extend(shared).extend(near).extend(hold()).extend(Faces().extend(holes).extend(lining("open")).extend(flaps[0]).mirrored())
    # Each moving part hangs on the origin by its hinge: the door at its front edge, the flaps at their upper edge. README.md repeats the places.
    parts = {}
    ls, door = leaf(DOOR, (DOOR_GLASS, DOOR_LOW))
    hinge = np.array([float(shell.lift("side", [(4.645, 1.445)])[0][0]), DOOR[0][1], 4.645])
    parts["TouringCoachDoor"] = door.extend(door_fittings(ls)).moved(-hinge).mirrored()
    print("the door hangs at", np.round(hinge * (-1, 1, 1), 3))
    a, b = OPENING[0]  # both are alike: the flank is straight there
    ls, flap = leaf([(a, FLAP_LOW, 0.035), (b, FLAP_LOW, 0.035), (b, FLAP_HIGH, 0.035), (a, FLAP_HIGH, 0.035)], token="alloy")
    top = np.array([float(shell.lift("side", [((a + b) / 2, FLAP_HIGH)])[0][0]), FLAP_HIGH, (a + b) / 2])
    parts["TouringCoachHoldFlap"] = flap.extend(ribs(ls, a, b)).moved(-top).mirrored()
    print("the flaps hang at", [np.round((-top[0], top[1], (c + d) / 2), 3) for c, d in OPENING])

    wheel, twin = kit.heavy_wheel(RADIUS, TYRE, RIM), kit.heavy_wheel(RADIUS, TYRE, RIM, TWIN)
    rolling = kit.set_of_wheels((FRONT,), (TRACK_FRONT,), AXLE, wheel).extend(kit.set_of_wheels((REAR,), (TRACK_REAR,), AXLE, twin))
    roof = kit.night_of_snow(body(), {**BOX, "sizes": (0.028, 0.340), "chord": 0.0028}, shell, ((0.0, -0.180), (1.020, 4.880), 0.115, 5.0, ((3, 0.006, 0.4), (7, 0.004, 2.0))))
    under = kit.uncovered(whole, roof)

    load = kit.VehicleBuilder()
    middle = np.array([LOAD[0], 0.0, 0.0])  # both are drawn from the coach's middle plane
    load.put(hold_load().moved(-middle), PAINT)
    with load.push(tuple(-middle), 0):
        put_skis(load)

    def of(*faces: Faces) -> kit.VehicleBuilder:
        out = kit.VehicleBuilder()
        for f in faces:
            out.put(f, PAINT)
        return out

    print("parts:", *(f"{n} {f.triangles()}" for n, f in (("skin", shut), ("lining", lining("shut")), ("left", left), ("once", once), ("seats", seats), ("furniture", furniture), ("flap", flaps[0]))))
    print("triangles: body", whole.triangles(), "open", opened.triangles(), "wheels", rolling.triangles(), "snow", roof.triangles())
    kit.run(__file__, {
        "TouringCoach": of(whole, rolling), "TouringCoachSnow": of(under, rolling, roof), "TouringCoachBody": of(opened), "TouringCoachLoad": load,
        **{name: of(f) for name, f in parts.items()}, "TouringCoachWheelFront": of(wheel), "TouringCoachWheelRear": of(twin)}, {})


if __name__ == "__main__":
    build()
