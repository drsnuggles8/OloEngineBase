"""KESTREL delivery lorry of about 1950: coal, wood, barrels and crates for the huts and the restaurant.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_delivery_lorry.py

An invented body in the period's proportions; README.md beside this file says what makes it its own shape. It drives to +Z.
It is three bodies: the bonnet with the wings, the cab behind its bulkhead, and the timber platform on the frame.
"""

import math
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_vehicle_kit as kit  # noqa: E402
from kestrel_shell import Faces, Field, Leg, Solid, Spline, arc, flat, flowing, rounded, unit  # noqa: E402

FRONT, REAR = 1.950, -1.560  # the axles
RADIUS, RIM, TYRE = 0.405, 0.245, 0.185
TRACK_FRONT, TRACK_REAR, TWIN = 0.790, 0.845, 0.215
AXLE = RADIUS - kit.SUNK
ARCH = 0.480
HUB = AXLE + 0.020
LAMP = np.array([0.690, 1.085, 2.300])  # free on the wing, on a foot of its own
BULKHEAD = 1.345  # where bonnet and wings meet the cab
SILL = 0.620
MIDDLE = 0.280  # drawn round the back of the cab, exported round the middle of the whole lorry: README.md gives the places as exported
FLOOR = 0.800
BOX = dict(axis=(0.42, 1.00), height=1.20, radius=0.55, far=3.6)
NOSE = dict(axis=(1.26, 2.05), height=0.28, radius=0.55, far=3.6)  # low: from higher up the wings hide the valleys beside the bonnet
DOOR = [(1.180, 0.700, 0.050), (0.330, 0.700, 0.050), (0.330, 1.945, 0.080), (1.000, 1.945, 0.110), (1.190, 1.380, 0.400)]
# The platform: its front and rear end, half its width, the floor's upper side, the height of its boards.
P0, P1, WIDE, DECK, SIDE = -0.130, -3.250, 1.070, 1.075, 0.440
# Where the load stands: README.md repeats it.
LOAD = np.array([0.0, DECK, -1.690])


def box() -> Field:
    return Field(Solid(
        top=Spline((-0.25, 2.060), (0.1, 2.135), (0.6, 2.170), (1.0, 2.145), (1.5, 2.030)), waist=flat(1.10), base=flat(0.0), half=Spline((-0.25, 0.842), (0.2, 0.872), (0.8, 0.872), (1.5, 0.830)),
        front=Spline((0.3, 1.425), (1.0, 1.440), (1.32, 1.425), (1.6, 1.352), (1.9, 1.225), (2.1, 1.130), (2.3, 1.050)), back=Spline((0.3, 0.000), (1.0, -0.030), (1.5, -0.018), (1.9, 0.045), (2.1, 0.100), (2.3, 0.160)),
        middle=0.70, side=5.0, up=3.5, down=6.0, nose=6.0, tail=6.0, taper=0.050, tuck=0.03))


def nose() -> Field:
    bonnet = Solid(  # a snout: it falls and narrows towards a round end
        top=Spline((1.15, 1.452), (1.6, 1.442), (2.0, 1.408), (2.4, 1.335), (2.8, 1.205)), waist=flat(0.84), base=flat(0.10), half=Spline((1.15, 0.620), (1.6, 0.566), (2.1, 0.482), (2.55, 0.405), (2.8, 0.365)),
        front=Spline((0.35, 2.585), (0.62, 2.662), (0.88, 2.690), (1.10, 2.660), (1.26, 2.580), (1.42, 2.420)), back=flat(0.2), middle=1.5, side=3.2, up=2.9, down=3.4, nose=5.0)
    wing = Solid(  # a helmet over the wheel
        top=Spline((1.0, 0.690), (1.35, 0.835), (1.65, 0.948), (1.95, 0.992), (2.25, 0.945), (2.50, 0.815), (2.75, 0.600)), waist=flat(0.62), base=flat(-0.10), half=Spline((1.0, 0.190), (1.6, 0.213), (2.1, 0.213), (2.75, 0.190)),
        front=Spline((0.30, 2.515), (0.50, 2.572), (0.72, 2.550), (0.90, 2.450), (1.02, 2.300)), back=flat(0.2), middle=1.8, centre=0.775, side=3.2, up=2.5, down=3.4, nose=4.0, blend=0.100)
    valance = Solid(  # closes the space between bonnet and wings, in front and on top
        top=Spline((1.0, 0.830), (1.6, 0.885), (2.0, 0.890), (2.4, 0.850), (2.75, 0.760)), waist=flat(0.46), base=flat(-0.10), half=flat(0.800), front=Spline((0.30, 2.490), (0.50, 2.548), (0.70, 2.545), (0.85, 2.500), (1.00, 2.400)), back=flat(0.2), middle=1.8, side=6.0, up=3.4, down=3.4, nose=8.0, blend=0.090)
    return Field(bonnet, wing, valance, creases=[kit.arch_band(FRONT, HUB, ARCH + 0.040, 0.0090, 0.013)])


def openings(s: kit.BodyShell) -> dict:
    """The cab's windows, drawn once and lifted onto the skin and onto the lining: (line, closed, inside)."""
    return {
        "door glass": (s.side([(1.100, 1.400, 0.040), (0.420, 1.400, 0.045), (0.420, 1.870, 0.060), (0.968, 1.870, 0.080)]), True, None),
        "screen": (s.pane("front", 1.478, 1.885, 0.722, 0.655, 0.095, (0.012, 0.020)), False, (0, 1.7, 1.3)),
        "backlight": (s.pane("rear", 1.500, 1.815, 0.430, 0.410, 0.080, (0.006, 0.012)), False, (0, 1.66, 0.0)),
    }


def passengers(way: str = "shut") -> tuple[kit.BodyShell, Faces]:
    """The cab's skin on one side."""
    s = kit.BodyShell(box(), chord=0.0015, sizes=(0.022, 0.240), turn=0.260, **BOX)
    s.wheels, s.splash = (FRONT, REAR), 0.36
    rear, front = s.ends
    s.curve("lower edge", s.lift("around", [(x, SILL) for x in np.linspace(front, rear, 500)]), kit.EDGE, kit.EDGE_AT, closed=False, inside=(0.5, 0.1, 0.7), chord=0.0015)
    s.curve("door", s.side(DOOR), kit.GAP, *kit.GAP_AT)
    for name, (line, closed, inside) in openings(s).items():
        s.curve(name, line, kit.SEAL, *kit.SEAL_AT, closed=closed, inside=inside, chord=0.0011)
    for view, at, token, out in (("side", (0.20, 1.3), "paint", 0), ("side", (0.75, 1.0), "paint", 0), ("side", (0.75, 1.65), "glass", kit.GLASS_IN), ("front", (0.1, 1.7), "glass", kit.GLASS_IN), ("rear", (0.1, 1.65), "glass", kit.GLASS_IN)):
        s.seed(view, at, token, out)
    return s, s.build()


def bonnet_and_wings() -> tuple[kit.BodyShell, Faces]:
    s = kit.BodyShell(nose(), chord=0.0014, sizes=(0.017, 0.180), turn=0.250, **NOSE)
    s.wheels, s.splash = (FRONT, REAR), 0.14
    line = [(FRONT + ARCH + 0.034, 0.445), *arc((FRONT, HUB), ARCH, 6, 176), (FRONT - ARCH - 0.004, 0.425, 0.018), (BULKHEAD + 0.050, 0.425)]
    low = s.side(line, closed=False)
    front = s.ends[1]
    ahead = s.lift("around", [(x, 0.445) for x in np.linspace(front, s.around(low[0]), 200)[:-1]])
    # From the wing's foot up along the bulkhead to the middle of the bonnet: on the chart a level line.
    foot, top = s.chart(low[-1:])[0], s.chart(s.lift("top", [(0.0, BULKHEAD + 0.030)]))[0]
    up = s.from_chart(rounded([(foot[0], foot[1]), (top[0], foot[1], 0.030), (top[0], top[1])], closed=False)[1:])
    s.curve("lower edge", np.concatenate([ahead, low, up]), kit.EDGE, kit.EDGE_AT, closed=False, inside=(0.5, 0.1, 1.3), chord=0.0014)
    s.curve("bonnet", s.path(("near", 0, 1.262, 2.58), ("near", 0.250, 1.250, 2.49), ("near", 0.392, 1.165, 2.37, 0.070), ("near", 0.478, 1.085, 2.02), ("near", 0.566, 1.075, 1.450, 0.060), ("near", 0.430, 1.410, 1.440), ("near", 0, 1.444, 1.440)), kit.GAP, *kit.GAP_AT, closed=False, inside=(0, 1.38, 1.95), chord=0.0010)
    # The mouth is an egg on its small end, in a rolled frame of the second colour.
    frame = [Leg((-0.0340, 0), (-0.0310, 0.0090), "second", (-1, 0.2), (-0.85, 0.5)), Leg((-0.0310, 0.0090), (-0.0200, 0.0170), "second", (-0.85, 0.5), (-0.1, 1)), Leg((-0.0200, 0.0170), (-0.0080, 0.0125), "second", (-0.1, 1), (0.6, 0.8)), Leg((-0.0080, 0.0125), (0, -0.0070), "second", (0.6, 0.8), (1, 0.15)), Leg((0, -0.0070), (0.003, -0.070), "black", (1, 0), (1, 0))]
    s.curve("mouth", s.pane("front", 0.572, 1.108, 0.112, 0.200, 0.090, (-0.010, 0.030), 0.145), frame, -0.0340, closed=False, inside=(0, 0.9, 2.68), chord=0.0007)
    for r in (ARCH + 0.040, ARCH + 0.053):
        s.guide(s.lift("side", np.array(arc((FRONT, HUB), r, 9, 174))), clear=0.006, chord=0.0006)
    # The wings are bolted to the bonnet's foot and painted dark: triangle edges run along the joint, and a rubber bead covers it.
    z = np.linspace(2.440, BULKHEAD + 0.044, 90)
    joint = np.concatenate([
        s.lift("front", [(np.interp(y, [0.46, 0.84], [0.400, 0.452]), y) for y in np.linspace(0.457, 0.830, 30)]),
        s.lift("top", np.stack([np.interp(z, [1.38, 1.95, 2.44], [0.625, 0.540, 0.462]), z], -1))])
    s.guide(joint, clear=0.004, chord=0.0010, longest=0.05)
    s.seed("side", (1.85, 0.93), "paint")
    s.seed("top", (0.1, 1.95), "paint")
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
    bead = joint[::10]
    m = s.field.normal(bead)
    side = unit(np.cross(unit(np.gradient(bead, axis=0)), m))
    out.extend(kit.swept(bead, side, m, [(0.0070, -0.003), (0.0050, 0.0040), (0.0, 0.0060), (-0.0050, 0.0040), (-0.0070, -0.003)], "rubber"))
    return s, out


def lining() -> Faces:
    """The cab's inside, seen from the seats."""
    s = kit.BodyShell(box().grown(-0.045), chord=0.006, sizes=(0.06, 0.45), **BOX)
    turned_in = [Leg((-0.006, 0), (0.012, 0.034), "cloth", (0.7, -0.7), (1, 0))]
    glass = {name: s.curve(name, line, turned_in, -0.006, closed=closed, inside=inside, chord=0.0035) for name, (line, closed, inside) in openings(s).items()}
    s.curve("tub", s.tub(glass["screen"], glass["backlight"], 0.032, (1.315, 1.050), (1.290, 0.740), (0.110, 0.740), (0.060, 1.050)), [], 0.0, closed=False, inside=(0, 2.0, 0.6), chord=0.005)
    s.seed("top", (0.1, 0.6), "cloth", inwards=True)
    return s.build()


SHIFTS = iter(np.random.default_rng(1950).uniform(0, 1, 4000))


def bar(a, b, up, width: float, thick: float, token: str = "wood", soft: float = 0.004) -> Faces:
    """A board or beam from `a` to `b`: `width` along `up`, `thick` across, its edges broken. Every board has its own piece of grain."""
    a, b = np.asarray(a, float), np.asarray(b, float)
    along = unit(b - a)
    up = unit(np.asarray(up, float) - along * (np.asarray(up, float) @ along))
    side = np.cross(up, along)
    x, y, c = thick / 2, width / 2, min(soft, thick * 0.3)
    ring = [(-x + c, -y), (x - c, -y), (x, -y + c), (x, y - c), (x - c, y), (-x + c, y), (-x, y - c), (-x, -y + c), (-x + c, -y)] if soft else [(-x, -y), (x, -y), (x, y), (-x, y), (-x, -y)]
    if np.cross(side, up) @ along < 0:  # the ring runs round the other way as seen along the board
        side = -side
    out = kit.swept([a, b], side, up, ring, token, smooth=False)
    if token == "wood":
        shift = next(SHIFTS)
        for uv in out.uvs:
            uv[:, 0] += shift
    return out


def platform() -> tuple[Faces, Faces]:
    """Frame, floor and boards behind the cab: (the left half, to be mirrored; what stands once)."""
    left, once = Faces(), Faces()
    # The frame: two channels from the front bumper to the tail, cross members, two sills of oak on it, bearers across them.
    left.extend(bar((0.360, 0.590, 2.45), (0.360, 0.590, P1 + 0.06), (0, 1, 0), 0.150, 0.060, "black", 0.006))
    for z in (0.90, -0.40, -2.35, P1 + 0.10):
        once.extend(bar((-0.360, 0.590, z), (0.360, 0.590, z), (0, 1, 0), 0.110, 0.060, "black", 0.006))
    left.extend(bar((0.360, 0.740, P0 - 0.02), (0.360, 0.740, P1 + 0.03), (0, 1, 0), 0.150, 0.075))
    for z in np.linspace(P0 - 0.07, P1 + 0.07, 7):
        once.extend(bar((-WIDE + 0.03, 0.930 - 0.030, z), (WIDE - 0.03, 0.930 - 0.030, z), (0, 1, 0), 0.170, 0.075))
    for z in (-0.62, -2.50):  # bolts that hold it to the frame
        left.extend(kit.rod([(0.405, 0.500, z), (0.405, 0.830, z)], 0.0080, "steel", 6))
        left.extend(bar((0.330, 0.505, z), (0.430, 0.505, z), (0, 1, 0), 0.012, 0.050, "steel", 0.002))
    # The floor: boards with a finger's gap that the weather has moved a little.
    count = 8
    step = 2 * (WIDE - 0.012) / count
    for k in range(count):
        x = -WIDE + 0.012 + step * (k + 0.5)
        lift = 0.0025 * math.sin(3.7 * k + 1.0)
        once.extend(bar((x, DECK - 0.020 + lift, P0 - 0.01 * (k % 2)), (x, DECK - 0.020 + lift, P1 + 0.008 * (k % 3)), (1, 0, 0), step - 0.008, 0.036))
    # A steel edge round the floor.
    left.extend(bar((WIDE + 0.004, DECK - 0.036, P0), (WIDE + 0.004, DECK - 0.036, P1), (0, 1, 0), 0.090, 0.014, "black", 0.003))
    for z in (P0 + 0.004, P1 - 0.004):
        once.extend(bar((-WIDE - 0.010, DECK - 0.036, z), (WIDE + 0.010, DECK - 0.036, z), (0, 1, 0), 0.090, 0.014, "black", 0.003))
    # Drop sides and tail board: three boards each, held by flat irons that end in hinges.
    board = (SIDE - 0.024) / 3
    low = DECK + 0.012
    x = WIDE - 0.016
    for k in range(3):
        y = low + board * (k + 0.5) + 0.006 * k
        left.extend(bar((x, y, P0 - 0.045), (x, y, P1 + 0.050), (0, 1, 0), board, 0.028))
        once.extend(bar((-WIDE + 0.055, y, P1 + 0.016), (WIDE - 0.055, y, P1 + 0.016), (0, 1, 0), board, 0.028))
    for z in (P0 - 0.36, P0 - 1.16, P0 - 1.96, P0 - 2.76):
        left.extend(bar((x + 0.019, low - 0.055, z), (x + 0.019, low + SIDE - 0.020, z), (0, 0, 1), 0.050, 0.009, "black", 0.002))
        left.extend(kit.rod([(x + 0.024, low - 0.020, z - 0.045), (x + 0.024, low - 0.020, z + 0.045)], 0.0125, "black", 8))
        for y in (low + board * 0.5, low + board * 1.5, low + board * 2.5):
            left.extend(kit.dome((x + 0.0235, y, z), (1, 0, 0), 0.009, "black", 6))
    for q in (0.33, 0.82):
        left.extend(bar((q, low - 0.055, P1 - 0.003), (q, low + SIDE - 0.020, P1 - 0.003), (1, 0, 0), 0.050, 0.009, "black", 0.002))
        left.extend(kit.rod([(q - 0.045, low - 0.020, P1 - 0.008), (q + 0.045, low - 0.020, P1 - 0.008)], 0.0125, "black", 8))
    # Corner posts, and the hooks that hold the boards up.
    for z, way in ((P0 - 0.018, 1), (P1 + 0.024, -1)):
        left.extend(bar((WIDE - 0.018, DECK - 0.075, z), (WIDE - 0.018, DECK + SIDE + 0.030, z), (0, 0, 1), 0.042, 0.042, "black", 0.004))
        hook = np.array([(WIDE + 0.012, low + SIDE - 0.110, z), (WIDE + 0.026, low + SIDE - 0.112, z - way * 0.030), (WIDE + 0.026, low + SIDE - 0.112, z - way * 0.105), (WIDE + 0.014, low + SIDE - 0.150, z - way * 0.120)])
        left.extend(kit.rod(hook, 0.0075, "steel", 6))
    # The head board behind the cab: boards between three posts, and a rail that keeps long loads off the roof.
    for k in range(4):
        y = low + board * (k + 0.5) + 0.006 * k
        once.extend(bar((-WIDE + 0.045, y, P0 - 0.018), (WIDE - 0.045, y, P0 - 0.018), (0, 1, 0), board, 0.028))
    top = 2.020
    for q in (0.500,):
        left.extend(bar((q, DECK - 0.03, P0 + 0.006), (q, top, P0 + 0.006), (1, 0, 0), 0.050, 0.014, "black", 0.003))
    hoop = rounded([(0.0, top), (0.860, top, 0.10), (0.860, low + SIDE + 0.13)], closed=False, step=0.03)
    q = np.stack([hoop[:, 0], hoop[:, 1], np.full(len(hoop), P0 - 0.012)], -1)
    left.extend(kit.rod(q[[0, *[k for k in range(1, len(q) - 1) if 0.755 < q[k, 0] and q[k, 1] > top - 0.105], len(q) - 1]], 0.0160, "black", 8, caps=False))
    for y in (1.800, 1.905):
        left.extend(kit.rod([(0, y, P0 - 0.012), (0.860, y, P0 - 0.012)], 0.0100, "black", 6, caps=False))
    # --- under it: guards over the twin wheels, flaps, tank, box, lamps, the bar at the tail
    a = np.radians(np.linspace(14, 168, 15))
    r = 0.468
    path = np.stack([np.full(len(a), 0.845 - TWIN / 2), HUB + r * np.sin(a), REAR + r * np.cos(a)], -1)
    radial = np.stack([np.zeros(len(a)), np.sin(a), np.cos(a)], -1)
    left.extend(kit.swept(path, (-1, 0, 0), radial, [(-0.235, -0.030), (-0.232, -0.030), (-0.222, -0.003), (0.222, -0.003), (0.222, 0.0), (-0.224, 0.0), (-0.235, -0.030)][::1], "night"))
    for z in (REAR + 0.33, REAR - 0.33):
        left.extend(kit.rod([(0.400, 0.640, z), (0.900, HUB + math.sqrt(r * r - 0.33**2) + 0.004, z)], 0.011, "black", 6))
    z = REAR + r * math.cos(a[-1]) - 0.004
    for way, off in ((-1, 0.0), (1, 0.007)):
        left.extend(kit.sheet([(0.520, 0.200, z + off), (0.960, 0.200, z + off), (0.960, 0.500, z + off), (0.520, 0.500, z + off)], "rubber", (0, 0, way)))
    tank = kit.turned((0.640, 0.600, -0.420), (0, 0, 1), [("black", [(0.0, -0.330), (0.130, -0.330), (0.150, -0.322)]), ("black", [(0.150, -0.322), (0.156, -0.300), (0.156, 0.300), (0.150, 0.322)]), ("black", [(0.150, 0.322), (0.130, 0.330), (0.0, 0.330)])], 20)
    for z in (-0.20, 0.20):
        tank.extend(kit.turned((0.640, 0.600, -0.420), (0, 0, 1), [("steel", [(0.158, z - 0.018), (0.1605, z - 0.015), (0.1605, z + 0.015), (0.158, z + 0.018)])], 20))
    tank.extend(kit.turned((0.720, 0.734, -0.600), unit((0.45, 1.0, 0)), [("steel", [(0.032, -0.02), (0.032, 0.020), (0.042, 0.022), (0.042, 0.038), (0.034, 0.044), (0.0, 0.046)])], 12))
    once.extend(tank)
    once.extend(bar((-0.640, 0.600, -0.140), (-0.640, 0.600, -0.680), (0, 1, 0), 0.250, 0.300, "black", 0.010))  # the tool box
    once.extend(bar((-0.640, 0.732, -0.130), (-0.640, 0.732, -0.690), (0, 1, 0), 0.014, 0.316, "night", 0.004))
    p = np.array([-0.795, 0.665, -0.410])
    once.extend(kit.door_handle(p, np.array([-1.0, 0, 0]), (0, 0, 1), "steel", 0.09))
    left.extend(bar((0.0, 0.520, P1 + 0.020), (0.860, 0.520, P1 + 0.020), (0, 1, 0), 0.090, 0.050, "black", 0.006))
    left.extend(bar((0.360, 0.480, P1 + 0.055), (0.360, 0.900, P1 + 0.055), (0, 0, 1), 0.060, 0.030, "black", 0.004))
    left.extend(kit.small_lamp((0.760, 0.640, P1 + 0.004), (0, 0, -1), 0.042, "tail", stand=0.034, segments=20))
    left.extend(bar((0.760, 0.570, P1 + 0.020), (0.760, 0.900, P1 + 0.020), (1, 0, 0), 0.075, 0.016, "black", 0.003))
    left.extend(kit.small_lamp((0.880, 0.640, P1 + 0.004), (0, 0, -1), 0.030, "amber", stand=0.030, segments=16))
    left.extend(bar((0.860, 0.640, P1 + 0.018), (0.915, 0.640, P1 + 0.018), (0, 1, 0), 0.060, 0.012, "black", 0.003))
    once.extend(kit.lens_plate((-0.330, 0.640, P1 - 0.012), (0, 0, -1.0), (0, 1, 0), "plate0", (0.46, 0.105)))
    once.extend(kit.plate_lamp(np.array([-0.330, 0.715, P1 - 0.006]), np.array([0, 0, -1.0])))
    once.extend(kit.rod([(0, 0.560, P1 + 0.05), (0, 0.560, P1 - 0.035), (0, 0.528, P1 - 0.075), (0, 0.488, P1 - 0.060), (0, 0.486, P1 - 0.020)], 0.0130, "steel", 8))
    once.extend(kit.tail_pipe((-0.480, 0.470, 0.90), (-0.480, 0.455, -2.05), 0.026))
    once.extend(kit.rod([(0, 0.470, 1.30), (0, 0.410, REAR)], 0.036, "steel", 10, caps=False))
    for z, reach in ((FRONT, 0.72), (REAR, 0.56)):
        once.extend(kit.rod([(-reach, AXLE, z), (reach, AXLE, z)], 0.045, "black", 10, caps=False))
        for x_ in (0.400,):  # leaf springs under the frame
            for k, (half, y) in enumerate(((0.46, 0.0), (0.34, -0.014), (0.22, -0.028))):
                q = [(x_, AXLE + 0.085 + y + 0.055 * (t / 0.46) ** 2, z + t) for t in np.linspace(-half, half, 5)]
                left.extend(kit.swept(q, (1, 0, 0), (0, 1, 0), [(0.030, -0.006), (0.030, 0.006), (-0.030, 0.006), (-0.030, -0.006), (0.030, -0.006)], "black", smooth=False))
    once.extend(kit.turned((0, AXLE, REAR), (0, 0, 1), [("black", [(0.0, -0.17), (0.10, -0.145), (0.16, 0.0), (0.10, 0.145), (0.0, 0.17)])], 14))
    return left, once


def lettering(s: kit.BodyShell, token: str, z: float, y: float, half: float, tall: float) -> Faces:
    """A painted sign on both flanks round (z, y): it follows the panel, and it reads forwards on either side."""
    u0, v0, u1, v1 = kit.rect(token)
    a, b = np.linspace(0, 1, 9), np.linspace(0, 1, 4)
    out = Faces()
    for sign in (1, -1):
        place = np.array([[(z - sign * (2 * p - 1) * half, y + (2 * q - 1) * tall) for p in a] for q in b])
        p = s.lift("side", place.reshape(-1, 2))
        n = s.field.normal(p)
        p = p + n * 0.0016
        uv = np.array([[(u0 + (u1 - u0) * f, v0 + (v1 - v0) * g) for f in a] for g in b])
        turn = np.array([sign, 1, 1])
        out.grid((p * turn).reshape(4, 9, 3), (n * turn).reshape(4, 9, 3), uv, token)
    return out


def outside(s: kit.BodyShell, n: kit.BodyShell) -> tuple[Faces, Faces]:
    """What is bolted to cab and bonnet: (the left half, to be mirrored; what stands once)."""
    left, once = Faces(), Faces()
    # --- the front: lamps on feet, the bar down the mouth, the bumper
    r = 0.098
    left.extend(kit.headlamp(LAMP, (0, 0, 1.0), r, stand=0.018))
    left.extend(kit.turned(LAMP, (0, 0, 1.0), [("paint", [(0.0, -0.170), (r * 0.30, -0.166), (r * 0.66, -0.142), (r * 0.94, -0.098), (r * 1.08, -0.052), (r * 1.118, -0.028)])], 24))
    p, m = n.place("top", LAMP[0], LAMP[2] - 0.050)
    left.extend(kit.rod([p - m * 0.004, (LAMP[0], LAMP[1] - r * 0.90, LAMP[2] - 0.050)], 0.0170, "night", 10, caps=False))
    left.extend(kit.turned(p, m, [("night", [(0.046, -0.004), (0.044, 0.007), (0.030, 0.012), (0.018, 0.026)])], 16))
    p, m = n.place("front", 0.860, 0.830)
    left.extend(kit.small_lamp(p, unit(m + (0, 0, 0.8)), 0.027, "amber", segments=16))
    y = np.linspace(0.585, 1.118, 9)
    q = n.lift("front", [(0.0, v) for v in y])
    q[:, 2] = np.polyval(np.polyfit(q[:, 1], q[:, 2], 2), q[:, 1]) - 0.002
    once.extend(kit.swept(q, (0, 0, 1), (1, 0, 0), [(-0.030, 0.0150), (0.004, 0.0140), (0.0120, 0.0080), (0.0145, 0.0), (0.0120, -0.0080), (0.004, -0.0140), (-0.030, -0.0150)][::-1], "second", caps=False))
    for v in np.linspace(0.640, 1.070, 8):  # thin bars across, a hand behind the frame
        half = float(np.interp(v, [0.57, 0.68, 0.97, 1.11], [0.100, 0.136, 0.190, 0.145]))
        back = float(np.interp(v, q[:, 1], q[:, 2])) - 0.030
        left.extend(kit.rod([(0.0, v, back), (half * 0.6, v, back - 0.008), (half + 0.012, v, back - 0.030)], 0.0055, "steel", 6, caps=False))
    once.extend(kit.plate([(-0.250, 0.560, 2.545), (0.250, 0.560, 2.545), (0.250, 1.140, 2.510), (-0.250, 1.140, 2.510)], "radiator", (0, 0, 1)))
    p, m = n.place("front", 0.0, 1.218)
    once.extend(kit.badge(p, m, 0.028))
    z = np.concatenate([np.linspace(2.545, 2.48, 6), np.linspace(2.40, 1.46, 16)])  # the long hinge of the two bonnet halves
    crown = n.lift("top", np.stack([np.zeros_like(z), z], -1))
    once.extend(kit.swept(crown, (1, 0, 0), n.field.normal(crown), [(0.0110, -0.003), (0.0085, 0.0055), (0.0, 0.0080), (-0.0085, 0.0055), (-0.0110, -0.003)], "steel"))
    for z in np.linspace(1.56, 2.06, 7):  # slits in the bonnet's flank, each with its pressed hood
        q = n.lift("side", [(z - 0.010 + 0.014 * t, 1.115 + 0.125 * t) for t in np.linspace(0, 1, 5)])
        m = n.field.normal(q)
        left.extend(kit.swept(q, unit(np.cross(unit(np.gradient(q, axis=0)), m)), m, [(0.016, -0.002), (0.0125, 0.010), (0.0035, 0.0125), (-0.0105, 0.0035), (-0.016, -0.002)], "paint"))
    p, m = n.place("side", 2.200, 1.110)
    left.extend(kit.door_handle(p, m, (0, 0, 1), "steel", 0.085))
    blade, path = kit.bumper(n, True, 0.540, 0.095, 2.330, height=0.150, token="night")
    once.extend(blade)
    for x in (0.36, 0.74):
        q = np.array([np.interp(x, path[:, 0], path[:, k]) for k in range(3)])
        left.extend(kit.dome(q + (0, 0, 0.0262), (0.05, 0, 1), 0.013, "steel"))
        left.extend(kit.rod([q + (0, 0, -0.012), (0.36, 0.560, 2.36)], 0.024, "black", 8, caps=False))
    once.extend(kit.on_bumper(path, 0.540, "plate0", (0.46, 0.105)))
    q = np.array([np.interp(0.930, path[:, 0], path[:, k]) for k in range(3)]) + (0, 0.070, -0.004)  # the rods that show the driver how wide the lorry is
    left.extend(kit.rod([q, q + (0.004, 0.560, -0.010)], 0.0050, "steel", 6, caps=False))
    left.extend(kit.turned(q + (0.004, 0.585, -0.010), (0, 1, 0), [("bakelite", [(0.0, -0.029), (0.020, -0.021), (0.029, 0.0), (0.020, 0.021), (0.0, 0.029)])], 12))
    # --- the cab: the peak over the screen, its post, wipers from above, mirrors, drip rails
    x = np.linspace(-0.700, 0.700, 21)
    q = s.lift("front", [(v, 1.930 + 0.020 * (1 - (v / 0.70) ** 2)) for v in x])
    reach = np.sqrt(np.clip(1 - (np.abs(x) / 0.72) ** 5, 0.02, 1))
    ahead = np.stack([np.zeros(21), np.zeros(21), reach], -1)
    once.extend(kit.swept(q, ahead, (0, 1, 0), [(-0.020, -0.004), (0.125, -0.046), (0.1295, -0.041), (0.120, -0.034), (-0.030, 0.016), (-0.020, -0.004)], "paint"))
    once.extend(kit.on_glass(s, "front", [(0, y) for y in np.linspace(1.490, 1.905, 6)], 0.026, "paint"))
    for way in (1, -1):
        once.extend(kit.wipers(s, (way * 0.350, 1.893), (way * 0.345, 1.740), (way * 0.340, 1.585)))
    p, m = s.place("side", 1.215, 1.560)
    head = p + (0.185, 0.050, 0.085)
    left.extend(kit.rod([p, p + (0.110, 0.010, 0.055), head + (-0.012, 0, 0.012)], 0.0080, "black", 8))
    left.extend(kit.turned(head, unit((-0.22, 0, -1)), [("black", [(0.0, -0.030), (0.058, -0.018), (0.074, 0.0), (0.074, 0.006)]), ("chrome", [(0.074, 0.006), (0.067, 0.008)]), ("silver", [(0.067, 0.008), (0.0, 0.008)])], 18, (1.0, 1.35)))
    line = s.lift("side", flowing([(1.045, 1.972), (0.80, 2.000), (0.45, 2.000), (0.270, 1.960)], step=0.05))
    m = s.field.normal(line)
    left.extend(kit.swept(line, unit(np.cross(unit(np.gradient(line, axis=0)), m)), m, [(0.0090, -0.003), (0.0075, 0.0120), (0.0, 0.0150), (-0.0060, 0.0080), (-0.0090, -0.003)], "paint"))
    p, m = s.place("side", 0.410, 1.185)
    left.extend(kit.door_handle(p, m, (0, 0, 1), "steel", 0.115))
    p, m = s.place("side", 0.410, 1.115)
    left.extend(kit.lock(p, m))
    for y in (0.90, 1.300):
        p, m = s.place("side", 1.178, y)
        left.extend(kit.rod([p + m * 0.010 - (0, 0.045, 0), p + m * 0.010 + (0, 0.045, 0)], 0.0095, "paint", 8))
    for token, mid, half, tall in (("plate1", 1.000, 0.265, 0.0600), ("plate3", 0.830, 0.105, 0.0240)):  # painted on the doors
        once.extend(lettering(s, token, 0.745, mid, half, tall))
    # --- steps and wells
    left.extend(kit.swept([(0.830, 0.420, 1.400), (0.830, 0.420, 0.260)], (1, 0, 0), (0, 1, 0), [(-0.170, -0.014), (0.115, -0.014), (0.128, -0.002), (0.118, 0.014), (-0.170, 0.014)], "steel"))
    left.extend(kit.sheet([(0.665, 0.425, 1.400), (0.665, 0.425, 0.200), (0.800, 0.625, 0.200), (0.800, 0.625, 1.400)], "black", (1, 0.4, 0)))
    for z in (0.34, 1.20):
        left.extend(bar((0.380, 0.560, z), (0.880, 0.398, z), (0, 1, 0), 0.050, 0.014, "black", 0.003))
    left.extend(kit.wheel_well(0.52, 0.900, HUB, FRONT, ARCH + 0.030, segments=20))
    for x in (0.790,):  # flaps behind the front wheels
        z = FRONT - ARCH - 0.035
        for way, off in ((-1, -0.007), (1, 0.0)):
            left.extend(kit.sheet([(x - 0.15, 0.180, z + off), (x + 0.15, 0.180, z + off), (x + 0.15, 0.470, z + off), (x - 0.15, 0.470, z + off)], "rubber", (0, 0, way)))
    return left, once


def cab() -> Faces:
    """What stands in the cab: floor, bench, dashboard, wheel, levers."""
    once = Faces()
    once.extend(kit.sheet([(-0.80, FLOOR, 0.08), (0.80, FLOOR, 0.08), (0.80, FLOOR, 1.30), (-0.80, FLOOR, 1.30)][::-1], "mat", (0, 1, 0)))
    once.extend(kit.sheet([(-0.80, FLOOR - 0.10, 0.08), (0.80, FLOOR - 0.10, 0.08), (0.80, FLOOR - 0.10, 1.36), (-0.80, FLOOR - 0.10, 1.36)], "black", (0, -1, 0)))
    once.extend(kit.sheet([(-0.76, FLOOR - 0.04, 1.300), (0.76, FLOOR - 0.04, 1.300), (0.74, 1.36, 1.315), (-0.74, 1.36, 1.315)], "black", (0, 0, -1)))
    once.extend(kit.cushion((0, 1.120, 0.390), (1.460, 0.170, 0.470), "seat", 0.024))
    once.extend(kit.cushion((0, 1.390, 0.140), (1.420, 0.110, 0.480), "seat", 0.022, kit.pitched(80)))
    once.extend(kit.sheet([(-0.73, FLOOR, 0.600), (0.73, FLOOR, 0.600), (0.73, 1.050, 0.600), (-0.73, 1.050, 0.600)], "black", (0, 0, 1)))
    once.extend(kit.dashboard(0.720, 1.165, 1.420, 0.170, 0.110, 0.690, 0.360))
    once.extend(kit.steering_wheel((0.360, 1.375, 0.890), (0, 0.80, -0.60), 0.215))
    once.extend(kit.rod([(0.020, FLOOR, 0.95), (0.015, 1.06, 0.82), (0.010, 1.150, 0.800)], 0.0085, "steel", 6))
    once.extend(kit.dome((0.010, 1.160, 0.798), (0, 1, -0.2), 0.022, "bakelite", 10))
    once.extend(kit.inside_mirror((0, 1.905, 1.120)))
    return once


def barrel(radius: float = 0.225, height: float = 0.600, staves: int = 15) -> Faces:
    """A beer barrel standing on the origin: oak staves along its height, four hoops, a head let in below the rim."""
    u0, v0, u1, v1 = kit.rect("wood")
    out = Faces()
    y = np.linspace(0, height, 5)
    r = radius * (1 - 0.17 * (2 * y / height - 1) ** 2)
    slope = -np.gradient(r, y)
    for k in range(staves):
        a = math.tau * (np.array([k, k + 1.0]) / staves)
        ring = np.stack([np.sin(a), np.zeros(2), np.cos(a)], -1)
        p = r[:, None, None] * ring[None] + y[:, None, None] * np.array([0, 1.0, 0])
        n = unit(ring[None] + slope[:, None, None] * np.array([0, 1.0, 0]))
        shift = next(SHIFTS)
        uv = np.stack(np.broadcast_arrays(y[:, None] / 2 + shift, np.array([v0 + (v1 - v0) * 0.06, v0 + (v1 - v0) * 0.94])[None]), -1)
        out.grid(p, n, uv, "wood")
    for f, wide in ((0.035, 0.034), (0.240, 0.030), (0.760, 0.030), (0.965, 0.034)):
        at = np.array([f * height - wide / 2, f * height + wide / 2])
        at = np.clip(at, 0.002, height - 0.002)
        q = np.interp(at, y, r) + 0.0035
        out.extend(kit.turned((0, 0, 0), (0, 1, 0), [("black", [(q[0], at[0]), (q[1], at[1]), (q[1] - 0.004, at[1])])], staves))
    inner = r[-1] - 0.024
    out.extend(kit.turned((0, 0, 0), (0, 1, 0), [("wood", [(r[-1], height), (inner, height)]), ("wood", [(inner, height), (inner, height - 0.035)]), ("wood", [(inner, height - 0.035), (0.0, height - 0.035)])], staves))
    p = np.array([0, height * 0.5, radius])
    return out.extend(kit.dome(p, (0, 0, 1), 0.026, "wood", 10))


def crate(bottles: bool) -> Faces:
    """A crate of beer, 50 x 32 x 27 cm, standing on the origin: boards with gaps, and on the upper ones the bottles' necks."""
    w, d, h = 0.250, 0.160, 0.270
    out = Faces()
    for k, y in enumerate((0.042, 0.135, 0.228)):
        for way in (-1, 1):
            out.extend(bar((-w, y, way * (d - 0.007)), (w, y, way * (d - 0.007)), (0, 1, 0), 0.078, 0.014, soft=0))
            out.extend(bar((way * (w - 0.009), y, -d + 0.014), (way * (w - 0.009), y, d - 0.014), (0, 1, 0), 0.078, 0.018, soft=0))
    out.extend(kit.sheet([(-w + 0.01, 0.150, d - 0.01), (w - 0.01, 0.150, d - 0.01), (w - 0.01, 0.150, -d + 0.01), (-w + 0.01, 0.150, -d + 0.01)], "black", (0, 1, 0)))
    for x in range(5 if bottles else 0):
        for z in range(3):
            c = np.array([(x - 2) * 0.092, 0.0, (z - 1) * 0.094])
            out.extend(kit.turned(c, (0, 1, 0), [("bakelite", [(0.035, 0.180), (0.017, 0.230), (0.0140, 0.264)]), ("steel", [(0.0155, 0.262), (0.0, 0.276)])], 6))
    return out


def churn() -> Faces:
    """A milk churn standing on the origin: 40 litres, a lid with its grip, two handles."""
    out = kit.turned((0, 0, 0), (0, 1, 0), [
        ("black", [(0.150, 0.0), (0.158, 0.010), (0.158, 0.034)]), ("steel", [(0.153, 0.034), (0.154, 0.360), (0.146, 0.405), (0.100, 0.475), (0.094, 0.500), (0.094, 0.540)]),
        ("steel", [(0.094, 0.540), (0.112, 0.546), (0.116, 0.562), (0.110, 0.578), (0.060, 0.590), (0.0, 0.592)])], 16)
    for a in (0, math.pi):
        d = np.array([math.sin(a), 0, math.cos(a)])
        out.extend(kit.rod([d * 0.118 + (0, 0.450, 0), d * 0.172 + (0, 0.462, 0), d * 0.178 + (0, 0.400, 0), d * 0.150 + (0, 0.385, 0)], 0.0085, "steel", 6))
    return out.extend(kit.rod([(-0.045, 0.588, 0), (-0.040, 0.618, 0), (0.040, 0.618, 0), (0.045, 0.588, 0)], 0.0080, "steel", 6))


def sack(size, seed: int) -> Faces:
    """A full sack of potatoes or flour lying down: soft in the middle, sewn flat at both ends, so that it has four ears."""
    w, h, d = size
    u0, v0, u1, v1 = kit.rect("cloth")
    f, a = np.array([-1.0, -0.955, -0.86, -0.66, -0.36, 0.0, 0.36, 0.66, 0.86, 0.955, 1.0]), np.linspace(0, math.tau, 15)
    r = np.random.default_rng(seed).uniform(0, 6, 6)
    full = np.clip(1 - np.abs(f) ** 3.4, 0, 1) ** 0.62
    tall, broad = 0.045 + 0.955 * full, 0.90 + 0.10 * full - 0.05 * np.exp(-(((np.abs(f) - 0.86) / 0.07) ** 2))
    c, s_ = np.cos(a), np.sin(a)
    x, y = np.sign(c) * np.abs(c) ** 0.80, np.sign(s_) * np.abs(s_) ** 0.72
    lumps = 1 + full[:, None] * (0.050 * np.sin(3 * a[None] + 4 * f[:, None] + r[0]) + 0.045 * np.sin(5 * f[:, None] + r[1]) + 0.035 * np.sin(2 * a[None] - 7 * f[:, None] + r[2]))
    level = h * 0.42 + h * 0.06 * np.sin(2.2 * f + r[4])  # the seams hang between top and bottom, not quite level
    up = np.where(y[None] > 0, (h - level[:, None]) * y[None] * tall[:, None], level[:, None] * y[None] * tall[:, None])
    length = 1 - 0.035 * np.abs(c)[None] * np.abs(f[:, None]) ** 6 * -1  # the ears stand out a little
    p = np.stack([f[:, None] * w / 2 * length, np.maximum(level[:, None] + up * lumps, 0.0), x[None] * d / 2 * broad[:, None] * lumps], -1)
    p[:, -1] = p[:, 0]
    du, dv = np.gradient(p, axis=0), np.gradient(p, axis=1)
    dv[:, 0] = dv[:, -1] = p[:, 1] - p[:, -2]
    n = unit(np.cross(dv, du))
    if n[5, 4] @ np.array([0, 1.0, 0]) < 0:
        n = -n
    uv = np.stack(np.broadcast_arrays(f[:, None] * w / 4 + r[3], v0 + (v1 - v0) * (0.04 + 0.92 * np.abs(np.linspace(-1, 1, 15)))[None]), -1)
    out = Faces()
    out.grid(p, n, uv, "cloth")
    return out


def load() -> Faces:
    """What goes up to the restaurant on a Friday. It stands on the platform's floor, its pivot in the middle of it."""
    out = Faces()

    def put(thing: Faces, x: float, y: float, z: float, yaw: float = 0.0):
        a = math.radians(yaw)
        out.extend(thing.moved((x, y, z), np.array([[math.cos(a), 0, math.sin(a)], [0, 1, 0], [-math.sin(a), 0, math.cos(a)]])))

    for x, z, yaw in ((-0.780, 1.250, 20), (-0.290, 1.262, 75), (0.205, 1.245, 160), (-0.540, 0.790, 210), (-0.040, 0.800, 300)):
        put(barrel(), x, 0, z, yaw)
    for x, z, up, full, yaw in ((0.740, 1.330, 0, False, 1), (0.735, 0.985, 0, False, -2), (0.742, 1.325, 1, True, -3), (0.730, 0.990, 1, True, 2), (0.745, 0.640, 0, True, 3)):
        put(crate(full), x, 0.276 * up, z, yaw)
    for x, z, yaw in ((-0.820, 0.310, 10), (-0.470, 0.290, 70), (-0.840, -0.040, 140)):
        put(churn(), x, 0, z, yaw)
    for x, y, z, yaw, seed in ((0.560, 0.0, 0.130, 4, 1), (0.590, 0.0, -0.290, -5, 2), (0.540, 0.0, -0.700, 3, 3), (0.570, 0.185, -0.090, -3, 4), (0.560, 0.185, -0.500, 7, 5), (-0.480, 0.0, -0.780, 93, 6), (-0.840, 0.0, -0.760, 86, 7)):
        put(sack((0.820, 0.235, 0.440), seed), x, y, z, yaw)
    return out


def kit_of(faces: Faces) -> kit.VehicleBuilder:
    b = kit.VehicleBuilder()
    b.put(faces, "Lorry")
    return b


def snowfall(shell: kit.BodyShell, front: kit.BodyShell) -> list:
    """A night's snow on the cab, on bonnet and wings, and on the empty platform between its boards."""
    waves = ((3, 0.010, 0.4), (7, 0.007, 2.0), (13, 0.005, 1.0))
    roof = kit.night_of_snow(box(), BOX, shell, ((0.0, 0.600), (0.690, 0.420), 0.080, 3.6, waves))
    lid = kit.night_of_snow(nose(), NOSE, front, ((0.0, 1.900), (0.400, 0.430), 0.046, 3.2, ((3, 0.020, 1.2), (5, 0.024, 0.3), (8, 0.016, 2.2))), ((0.800, 1.880), (0.130, 0.300), 0.034, 2.6, ((3, 0.030, 0.2), (5, 0.03, 1.4))))
    # The bed: a blanket that the wind has smoothed, a little deeper behind the head board, hanging on to the boards all round.
    bed = Faces()
    edge = np.array([0.0, 0.004, 0.018, 0.05, 0.12])
    wide, long = 2 * (WIDE - 0.032), (P0 - 0.034) - (P1 + 0.032)
    a = np.concatenate([edge, np.linspace(0.24, wide - 0.24, 9), wide - edge[::-1]])
    b = np.concatenate([edge, np.linspace(0.26, long - 0.26, 14), long - edge[::-1]])
    x, z = np.meshgrid(a - wide / 2, P0 - 0.034 - b)
    near = np.minimum(np.minimum(a, wide - a)[None], np.minimum(b, long - b)[:, None])
    rise = np.sqrt(np.clip(1 - (1 - np.clip(near / 0.018, 0, 1)) ** 2, 0, 1))
    depth = 0.105 + 0.045 * np.exp(-b[:, None] / 0.45) + 0.020 * np.exp(-near / 0.10) + 0.012 * np.sin(2.3 * x + 1.1 * z) + 0.009 * np.sin(5.1 * z - 1.7 * x + 1.0) + 0.004 * np.sin(11.0 * x + 7.0 * z)
    p = np.stack([x, DECK + depth * rise, z], -1)
    n = unit(np.cross(np.gradient(p, axis=1), np.gradient(p, axis=0)))
    bed.grid(p, n * np.sign(n[10:11, 9:10, 1:2]), np.stack([x / 2, z / 2], -1), "snow")
    for z0, z1 in ((P0 - 0.06, P0 - 1.55), (P0 - 1.62, P1 + 0.07)):  # on the edges of the boards
        z = np.linspace(z0, z1, 15)
        bed.extend(kit.snow_ledge(np.stack([np.full(15, WIDE - 0.016), np.full(15, DECK + SIDE - 0.002), z], -1), (1, 0, 0), 0.024, 0.030))
    for z, y in ((P1 + 0.016, DECK + SIDE - 0.002), (P0 - 0.018, DECK + 0.012 + 4 * (SIDE - 0.024) / 3 + 0.016)):
        x = np.linspace(-WIDE + 0.08, WIDE - 0.08, 19)
        bed.extend(kit.snow_ledge(np.stack([x, np.full(19, y), np.full(19, z)], -1), (0, 0, -1), 0.024, 0.030, both=False))
    return [roof, lid, bed]


def build() -> None:
    shell, skin = passengers()
    front, hood = bonnet_and_wings()
    left, once = outside(shell, front)
    timber, across = platform()
    half = Faces().extend(skin).extend(hood).extend(lining()).extend(left).extend(timber)
    whole = Faces().extend(half).extend(half.mirrored()).extend(once).extend(across).extend(cab())
    wheel, twin = kit.heavy_wheel(RADIUS, TYRE, RIM, disc="second"), kit.heavy_wheel(RADIUS, TYRE, RIM, TWIN, disc="second")
    rolling = kit.set_of_wheels((FRONT,), (TRACK_FRONT,), AXLE, wheel).extend(kit.set_of_wheels((REAR,), (TRACK_REAR,), AXLE, twin))

    def of(*faces: Faces) -> kit.VehicleBuilder:
        b = kit.VehicleBuilder()
        for f in faces:
            b.put(f.moved((0, 0, MIDDLE)), "Lorry")
        return b

    print("triangles: body", whole.triangles(), "wheels", rolling.triangles(), "cab", skin.triangles() * 2, "bonnet", hood.triangles() * 2, "platform", timber.triangles() * 2 + across.triangles())
    snow = snowfall(shell, front)
    under = whole
    for fallen in snow[:2]:
        under = kit.uncovered(under, fallen)
    kit.run(__file__, {
        "DeliveryLorry": of(whole, rolling), "DeliveryLorrySnow": of(under, rolling, *snow), "DeliveryLorryBody": of(whole), "DeliveryLorryLoad": kit_of(load()),
        "DeliveryLorryWheelFront": kit_of(wheel), "DeliveryLorryWheelRear": kit_of(twin)}, {})


if __name__ == "__main__":
    build()
