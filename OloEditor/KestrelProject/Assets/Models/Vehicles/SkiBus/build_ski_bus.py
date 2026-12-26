"""KESTREL ski bus of about 1975: free of charge from the car parks and the village to the lifts, the skis in a rack along its flank.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_ski_bus.py

An invented body in the period's proportions; README.md beside this file says what makes it its own shape. It drives to +Z, its doors are on the right (-X).
"""

import math
import random
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_vehicle_kit as kit  # noqa: E402
from kestrel_shell import Faces, Field, Leg, Solid, Spline, arc, flat, rounded, unit  # noqa: E402

FRONT, REAR = 2.550, -2.450  # the axles
RADIUS, RIM, TYRE = 0.500, 0.286, 0.270
TRACK_FRONT, TRACK_REAR, TWIN = 1.030, 1.010, 0.310
AXLE = RADIUS - kit.SUNK
ARCH = 0.590
HUB = AXLE + 0.030
SILL, TAIL_SILL = 0.360, 0.360
FLOOR = 0.740  # low, as in a town bus: one step up from the door's sill
LAMPS = ((0.800, 0.745), (0.985, 0.745))
CHART = dict(axis=(-4.15, 3.95), height=1.08, radius=1.00, far=5.6)
# From the front: the panes of each side, (from z, to z, sill). The driver's own window reaches lower than the rest.
DRIVER = (4.300, 3.270, 1.255)
PANES = [(3.130 - 1.500 * k, 3.130 - 1.500 * k - 1.430) for k in range(5)]
SILL_GLASS, HEAD_GLASS = 1.375, 2.330
DOORS = {"front": (4.420, 3.360), "rear": (-3.180, -4.240)}
DOOR_FOOT, DOOR_HEAD = 0.430, 2.350
STRIPES = ((0.960, "second"), (1.000, "paint"), (1.130, "orange"), (1.170, "paint"), (1.235, "second"))  # (up to here, colour), from the ground
TURN, SLOPE = -2.950, 1.45  # behind this the stripes climb over the roof, as steep as this


def box() -> Field:
    return Field(Solid(
        top=Spline((-5.25, 2.830), (-4.6, 2.920), (-2.0, 2.945), (2.0, 2.945), (4.2, 2.935), (4.75, 2.890), (5.10, 2.800)), waist=flat(1.30), base=flat(-0.10),
        half=Spline((-5.25, 1.165), (-4.6, 1.225), (-2.0, 1.245), (2.0, 1.245), (4.0, 1.232), (4.6, 1.195), (5.10, 1.130)),
        front=Spline((0.3, 4.900), (0.8, 4.950), (1.2, 4.945), (1.6, 4.880), (2.1, 4.760), (2.55, 4.640), (2.80, 4.560), (3.05, 4.460)),
        back=Spline((0.3, -5.050), (0.8, -5.105), (1.4, -5.105), (2.0, -5.060), (2.5, -4.985), (2.80, -4.910), (3.05, -4.820)),
        middle=-0.3, side=11.0, up=8.0, down=7.0, nose=17.0, tail=17.0, taper=0.035, tuck=0.020), reach=2.6)


def level(p: np.ndarray) -> np.ndarray:
    """How high a place lies in the pattern of stripes: over the ground, and behind TURN along a line that climbs."""
    behind = np.maximum(0.0, TURN - p[..., 2])
    return p[..., 1] - SLOPE * behind * behind / (behind + 0.22)


def stripe_line(s: kit.BodyShell, height: float) -> np.ndarray:
    """One edge of a stripe over half the body: round the front, along the flank and up behind the last axle, as far as the windows reach."""
    front = s.ends[1]
    corner = s.around(s.lift("side", [(3.9, height)])[0])
    low = s.lift("around", [(t, height) for t in np.linspace(front, corner, 150)])
    z = np.linspace(3.9, -5.0, 900)
    b = np.maximum(0.0, TURN - z)
    y = height + SLOPE * b * b / (b + 0.22)
    up = y < 2.42
    return np.concatenate([low, s.lift("side", np.stack([z[up], y[up]], -1))[1:]])


def striped(faces: Faces) -> Faces:
    """Gives every piece of the white paint its place in the pattern, and cuts those that lie across an edge of it."""
    (_, a0, _, a1), (_, b0, _, b1) = kit.rect("paint"), kit.rect("second")
    out = Faces()
    limits = [-9.0, *(limit for limit, _ in STRIPES), 99.0]
    colours = [*(colour for _, colour in STRIPES), "paint"]
    for points, normals, uvs, token in zip(faces.points, faces.normals, faces.uvs, faces.materials):
        if token != "paint":
            out.add(points, normals, uvs, token)
            continue
        whole = np.concatenate([np.asarray(points, float), np.asarray(normals, float), np.asarray(uvs, float)], -1)
        at = level(whole[:, :3])
        for limit in limits:  # a corner on an edge is on it
            at = np.where(np.abs(at - limit) < 0.003, limit, at)
        for low, high, colour in zip(limits, limits[1:], colours):
            if at.max() <= low or at.min() >= high:
                continue
            piece = [(*q, v) for q, v in zip(whole, at)]
            for bound, sign in ((low, 1), (high, -1)):
                kept = []
                for p, q in zip(piece, piece[1:] + piece[:1]):
                    da, db = sign * (p[-1] - bound), sign * (q[-1] - bound)
                    if da >= 0:
                        kept.append(p)
                    if (da > 0) != (db > 0) and da != 0 and db != 0:
                        t = da / (da - db)
                        kept.append(tuple(u + (v - u) * t for u, v in zip(p, q)))
                piece = kept
            if len(piece) < 3:
                continue
            c = np.array(piece)
            uv = c[:, 6:8].copy()
            if colour == "second":
                uv[:, 1] = b0 + (b1 - b0) * np.clip((uv[:, 1] - a0) / (a1 - a0), 0, 1)
            for k in range(1, len(c) - 1):
                tri = [0, k, k + 1]
                if np.linalg.norm(np.cross(c[k, :3] - c[0, :3], c[k + 1, :3] - c[0, :3])) > 1e-7:
                    out.add(c[tri, :3], unit(c[tri, 3:6]), uv[tri], colour)
    return out


JAMB = [Leg((-0.0088, 0), (-0.0044, -0.0014), "paint", (0, 1), (0.58, 0.81)), Leg((-0.0044, -0.0014), (-0.0019, -0.0072), "paint", (0.58, 0.81), (1, 0.05)), Leg((-0.0019, -0.0072), (0.0010, -0.0600), "black", (1, 0), (1, 0))]
LEAF = [Leg((0.0019, -0.0292), (0.0019, -0.0072), "paint", (-1, 0), (-1, 0.05)), Leg((0.0019, -0.0072), (0.0044, -0.0014), "paint", (-1, 0.05), (-0.58, 0.81)), Leg((0.0044, -0.0014), (0.0088, 0), "paint", (-0.58, 0.81), (0, 1))]


def leaves(name: str) -> list[tuple[float, float]]:
    a, b = DOORS[name]
    m = (a + b) / 2
    return [(a, m + 0.014), (m - 0.014, b)]


def openings(s: kit.BodyShell, way: str) -> dict:
    """Every window of one side, drawn once and lifted onto the skin and onto the lining: (line, closed, inside, seed)."""
    out = {
        "screen": (s.pane("front", 1.255, 2.430, 0.985, 0.930, 0.120, (0.008, 0.012)), False, (0, 1.9, 2.2), ("front", (0.1, 1.9))),
        "backlight": (s.pane("rear", 1.560, 2.300, 0.860, 0.830, 0.120, (0.004, 0.008)), False, (0, 1.9, -4.0), ("rear", (0.1, 1.9))),
    }

    def pane(name, a, b, low, high, r=0.075):
        out[name] = (s.side([(a, low, r), (b, low, r), (b, high, r), (a, high, r)]), True, None, ("side", ((a + b) / 2, (low + high) / 2)))

    if way == "left":
        pane("driver", *DRIVER, HEAD_GLASS)
        for k, (a, b) in enumerate(PANES):
            pane(f"window {k}", a, b, SILL_GLASS, HEAD_GLASS)
    else:
        for k, (a, b) in enumerate(PANES[:4]):
            pane(f"window {k}", a, b if k < 3 else -3.035, SILL_GLASS, HEAD_GLASS)
        for name in DOORS if way == "right" else ():
            for k, (a, b) in enumerate(leaves(name)):
                pane(f"{name} door glass {k}", a - 0.075, b + 0.075, 0.780, 2.235, 0.055)
    return out


def skin(way: str) -> tuple[kit.BodyShell, Faces]:
    """Half the body, drawn on the left: `way` "left" with the driver's window, "right" with the two doors, shut (to be mirrored),
    "open" the same with two holes in their place."""
    s = kit.BodyShell(box(), chord=0.0018, sizes=(0.030, 0.360), turn=0.280, **CHART)
    s.wheels, s.splash = (FRONT, REAR), 0.42
    line = [(FRONT + ARCH + 0.30, SILL), (FRONT + ARCH + 0.006, SILL, 0.055), *arc((FRONT, HUB), ARCH, 8, 172), (FRONT - ARCH - 0.006, SILL, 0.055), (REAR + ARCH + 0.006, SILL, 0.055), *arc((REAR, HUB), ARCH, 8, 172), (REAR - ARCH - 0.006, TAIL_SILL, 0.055), (REAR - ARCH - 0.60, TAIL_SILL)]
    low = s.side(line, closed=False)
    rear, front = s.ends
    ahead = s.lift("around", [(x, SILL) for x in np.linspace(front, s.around(low[0]), 220)[:-1]])
    behind = s.lift("around", [(x, TAIL_SILL) for x in np.linspace(s.around(low[-1]), rear, 220)[1:]])
    s.curve("lower edge", np.concatenate([ahead, low, behind]), kit.EDGE, kit.EDGE_AT, closed=False, inside=(0.5, 0.1, 0), chord=0.0018)
    for name, (line, closed, inside, _) in openings(s, way).items():
        s.curve(name, line, kit.SEAL, *kit.SEAL_AT, closed=closed, inside=inside, chord=0.0012)
    if way == "open":
        for name, (a, b) in DOORS.items():
            s.curve(f"{name} door", s.side([(a, DOOR_FOOT, 0.030), (b, DOOR_FOOT, 0.030), (b, DOOR_HEAD, 0.045), (a, DOOR_HEAD, 0.045)]), JAMB, -0.0088)
    elif way == "right":
        for name in DOORS:
            for k, (a, b) in enumerate(leaves(name)):
                s.curve(f"{name} door {k}", s.side([(a, DOOR_FOOT, 0.030), (b, DOOR_FOOT, 0.030), (b, DOOR_HEAD, 0.045), (a, DOOR_HEAD, 0.045)]), kit.GAP, *kit.GAP_AT)
                s.seed("side", ((a + b) / 2, 0.62), "paint")
    else:
        for k, (a, b) in enumerate(((1.780, 0.720), (0.660, -0.400), (-0.460, -1.520), (-3.330, -4.420))):  # flaps for luggage, and one before the engine
            s.curve(f"flap {k}", s.side([(a, 0.470, 0.040), (b, 0.470, 0.040), (b, 0.900, 0.040), (a, 0.900, 0.040)]), kit.GAP, *kit.GAP_AT)
            s.seed("side", ((a + b) / 2, 0.68), "paint")
    s.curve("tail lid", s.pane("rear", 0.560, 1.330, 0.900, 0.900, 0.070), kit.GAP, *kit.GAP_AT, closed=False, inside=(0, 1.0, -4.3), chord=0.0010)
    for view, at in (("side", (0.6, 1.300)), ("rear", (0.1, 1.0))):
        s.seed(view, at, "paint")
    for name, (_, _, _, (view, at)) in openings(s, way).items():
        s.seed(view, at, "glass", kit.GLASS_IN)
    for height, _ in STRIPES:
        s.guide(stripe_line(s, height), clear=0.0085, longest=0.12)
    for y, end in ((2.600, -4.62), (2.730, -4.50), (2.810, -4.40), (2.865, -4.10)):  # along the turn of the roof, so that it bends in one clean line
        s.guide(s.lift("side", [(z, y) for z in np.linspace(4.15 if y < 2.8 else 3.80, end, 230)]), clear=0.012, longest=0.40)
    for x in (0.960, 0.780):
        s.guide(s.lift("top", [(x, z) for z in np.linspace(3.80, -4.20, 230)]), clear=0.012, longest=0.40)
    return s, striped(s.build())


def without_doors(faces: Faces) -> Faces:
    """The lining with the doorways cut out of it, right up to their frames."""
    out = Faces()

    def clip(c: np.ndarray, axis: int, bound: float, sign: int) -> np.ndarray:
        kept = []
        for p, q in zip(c, np.roll(c, -1, 0)):
            da, db = sign * (p[axis] - bound), sign * (q[axis] - bound)
            if da >= 0:
                kept.append(p)
            if (da > 0) != (db > 0) and da != 0 and db != 0:
                kept.append(p + (q - p) * da / (da - db))
        return np.array(kept) if len(kept) > 2 else np.empty((0, c.shape[1]))

    for points, normals, uvs, token in zip(faces.points, faces.normals, faces.uvs, faces.materials):
        rest, pieces = np.concatenate([np.asarray(points, float), np.asarray(normals, float), np.asarray(uvs, float)], -1), []
        for a, b in DOORS.values():
            if not len(rest):
                break
            pieces.append(clip(rest, 2, a, 1))
            inside = clip(rest, 2, a, -1)
            if len(inside):
                doorway = clip(inside, 2, b, 1)
                if len(doorway):
                    pieces.append(clip(doorway, 1, DOOR_HEAD, 1))
                rest = clip(inside, 2, b, -1)
            else:
                rest = inside
        for c in (*pieces, rest):
            for k in range(1, len(c) - 1):
                if np.linalg.norm(np.cross(c[k, :3] - c[0, :3], c[k + 1, :3] - c[0, :3])) > 1e-7:
                    tri = c[[0, k, k + 1]]
                    out.add(tri[:, :3], unit(tri[:, 3:6]), tri[:, 6:8], token)
    return out


def lining(way: str) -> Faces:
    """Roof lining, posts and wall panels, seen from the seats."""
    s = kit.BodyShell(box().grown(-0.055), chord=0.008, sizes=(0.08, 0.60), **CHART)
    turned_in = [Leg((-0.006, 0), (0.012, 0.044), "cloth", (0.7, -0.7), (1, 0))]
    for name, (line, closed, inside, _) in openings(s, way).items():
        s.curve(name, line, turned_in, -0.006, closed=closed, inside=inside, chord=0.0040)
    # Its lower edge: under the screen, along the flank and round the doors' panes, under the rear window.
    if way == "left":
        between = [(4.330, 1.190), (1.900, 1.190, 0.04), (1.850, 0.700, 0.04), (-1.750, 0.700, 0.04), (-1.800, 1.190, 0.04), (-3.100, 1.190, 0.04), (-3.150, 0.700, 0.04), (-4.300, 0.700, 0.05), (-4.560, 1.480)]
    else:
        between = [(4.440, 1.190), (4.400, 0.600, 0.05), (3.240, 0.600, 0.05), (3.190, 1.190, 0.03), (1.900, 1.190, 0.04), (1.850, 0.700, 0.04), (-1.750, 0.700, 0.04), (-1.800, 1.190, 0.04), (-3.070, 1.190, 0.03), (-3.120, 0.660, 0.03), (-4.330, 0.600, 0.05), (-4.560, 1.480)]
    rear, front = s.ends
    side = s.lift("side", [q[:2] for q in between])
    ahead = s.chart(s.lift("around", [(t, 1.190) for t in np.linspace(front, s.around(side[0]), 60)[:-1]]))
    behind = s.chart(s.lift("around", [(t, 1.480) for t in np.linspace(s.around(side[-1]), rear, 60)[1:]]))
    corners = [(*c, *q[2:]) for c, q in zip(s.chart(side), between)]
    s.curve("tub", s.from_chart(rounded([*map(tuple, ahead), *corners, *map(tuple, behind)], closed=False)), [], 0.0, closed=False, inside=(0, 2.0, -0.3), chord=0.006)
    s.seed("top", (0.1, -0.3), "cloth", inwards=True)
    return without_doors(s.build()) if way == "open" else s.build()


def leaf(name: str, k: int) -> tuple[Faces, np.ndarray]:
    """One leaf of a door by itself, drawn on the left: both faces, its pane, the rubber on its free edge. And its hinge, a little inside its outer edge."""
    a, b = leaves(name)[k]
    line = [(a, DOOR_FOOT, 0.030), (b, DOOR_FOOT, 0.030), (b, DOOR_HEAD, 0.045), (a, DOOR_HEAD, 0.045)]
    pane = [(a - 0.075, 0.780, 0.055), (b + 0.075, 0.780, 0.055), (b + 0.075, 2.235, 0.055), (a - 0.075, 2.235, 0.055)]
    z = (a + b) / 2
    s = kit.BodyShell(box(), chord=0.0018, sizes=(0.030, 0.360), turn=0.280, **CHART)
    s.wheels, s.splash = (FRONT, REAR), 0.42
    s.curve("leaf", s.side(line), LEAF, 0.0019, 0.0088)
    s.curve("pane", s.side(pane), kit.SEAL, *kit.SEAL_AT, chord=0.0012)
    s.seed("side", (z, 0.62), "paint")
    s.seed("side", (z, 1.5), "glass", kit.GLASS_IN)
    out = striped(s.build())
    t = kit.BodyShell(box().grown(-0.0295), chord=0.006, sizes=(0.06, 0.50), **CHART)
    t.curve("leaf", t.side(line), [], 0.0019, chord=0.0020)
    t.curve("pane", t.side(pane), [Leg((-0.006, 0), (0.012, 0.022), "cloth", (0.7, -0.7), (1, 0))], -0.006, chord=0.0025)
    t.seed("side", (z, 0.62), "cloth", inwards=True)
    t.seed("side", (z, 1.5), "glass", 0.0175, inwards=True)
    out.extend(t.build())
    grip = np.array([float(t.lift("side", [(z, 1.10)])[0][0]) - 0.045, 0.0, z])  # a bar across the pane to hold on to
    ends = [np.array([float(t.lift("side", [(q, 1.10)])[0][0]) - 0.004, 1.10, q]) for q in (a - 0.045, b + 0.045)]
    out.extend(kit.rod([ends[0], (grip[0], 1.10, ends[0][2] - 0.03), (grip[0], 1.10, ends[1][2] + 0.03), ends[1]], 0.0110, "chrome", 8))
    if k == 0:
        out.extend(door_rubber(s, name, 1))
    edge, way = (a, -1) if k == 0 else (b, 1)
    x = float(s.lift("side", [(edge + way * 0.014, 1.0)])[0][0]) - 0.015
    return out, np.array([x, DOOR_FOOT + 0.002, edge + way * 0.014])


def door_rubber(r: kit.BodyShell, name: str, shut: int = 0) -> Faces:
    """The rubber where two leaves meet; it is fixed to the front one. `shut` 1: with its back, which shows once the door opens."""
    z = sum(DOORS[name]) / 2
    q = r.lift("side", [(z, y) for y in np.linspace(DOOR_FOOT + 0.004, DOOR_HEAD - 0.004, 9)])
    return kit.swept(q, (0, 0, 1.0), np.array([1.0, 0, 0]), [(-0.019, -0.002), (-0.017, 0.010), (0.0, 0.013), (0.017, 0.010), (0.019, -0.002), (-0.019, -0.002)][:5 + shut][::-1], "rubber")


def outside(s: kit.BodyShell, r: kit.BodyShell) -> tuple[Faces, Faces, Faces, Faces]:
    """What is bolted on: (what both sides have, drawn on the left; what stands once; only on the left; only on the right, drawn on the left)."""
    both, once, left, right = Faces(), Faces(), Faces(), Faces()
    f, up, a = np.array([0, 0, 1.0]), np.array([0, 1.0, 0]), np.array([1.0, 0, 0])

    def framed(p, out, across, w, h, d, token, edge="black", rim=0.016):
        """A shallow box on the skin with a picture in it: `p` its middle, `w` and `h` half its size, `d` how far it stands out."""
        q = Faces()
        tall = unit(np.cross(out, across))
        ring = rounded([(-w, -h, 0.025), (w, -h, 0.025), (w, h, 0.025), (-w, h, 0.025)], step=0.012)
        line = np.array([p + across * x + tall * y for x, y in ring])
        along = np.roll(ring, -1, 0) - np.roll(ring, 1, 0)
        away = unit(np.array([across * v - tall * u for u, v in along]))
        q.extend(kit.swept(np.concatenate([line, line[:1]]), np.concatenate([away, away[:1]]), out, [(0.0, -0.10), (0.0, d), (-rim * 0.4, d + 0.005), (-rim, d + 0.003), (-rim, d - 0.006)], edge, caps=False))
        c = [p + across * x * (w - rim) + tall * y * (h - rim) + out * (d - 0.006) for x, y in ((-1, -1), (1, -1), (1, 1), (-1, 1))]
        return q.extend(kit.plate(c, token, out))

    # --- the front: a dark band with two round lamps on each side, a sign over the screen
    ring = rounded([(0.0, 0.625), (1.085, 0.625, 0.060), (1.085, 0.865, 0.060), (0.0, 0.865)], closed=False, step=0.02)
    band = s.lift("front", ring)
    x = np.linspace(0.0, 1.075, 22)
    for k in range(len(x) - 1):
        for lo, hi in ((0.632, 0.745), (0.745, 0.858)):
            q = s.lift("front", [(x[k], lo), (x[k + 1], lo), (x[k + 1], hi), (x[k], hi)])
            n = s.field.normal(q)
            both.add(q + n * 0.0045, n, [(u / 2, sum(kit.rect("black")[1::2]) / 2 + 0.002 * (u > 1)) for u in range(4)], "black")
    n = s.field.normal(band)
    both.extend(kit.swept(band, unit(np.cross(unit(np.gradient(band, axis=0)), n)), n, [(0.011, -0.002), (0.009, 0.010), (0.0, 0.0145), (-0.009, 0.010), (-0.011, 0.0)], "chrome", caps=False))
    for x_, y_ in LAMPS:
        p, _ = s.place("front", x_, y_)
        both.extend(kit.headlamp(p + f * 0.004, f, 0.080, stand=0.017, segments=22, depth=0.030, painted=False))
    for y in np.linspace(0.672, 0.818, 6):  # slats between the lamps
        q = s.lift("front", [(v, y) for v in np.linspace(0.0, 0.690, 8)])
        both.extend(kit.swept(q, (0, 1.0, 0), f, [(0.0055, 0.003), (0.0045, 0.013), (-0.0045, 0.013), (-0.0055, 0.003)], "steel", caps=False))
    p, m = s.place("front", 0.0, 1.085)
    once.extend(kit.turned(p, m, [("chrome", [(0.092, 0.001), (0.090, 0.009), (0.080, 0.012)]), ("night", [(0.080, 0.010), (0.0, 0.0115)])], 36))
    for k in range(6):  # a snow crystal
        t = math.tau * k / 6 + math.pi / 6
        d = a * math.cos(t) + up * math.sin(t)
        e = -a * math.sin(t) + up * math.cos(t)
        c = p + m * 0.0135
        once.extend(kit.rod([c, c + d * 0.066], 0.0042, "chrome", 5))
        for w in (-1, 1):
            once.extend(kit.rod([c + d * 0.036, c + d * 0.054 + e * w * 0.017], 0.0034, "chrome", 5))
    p, m = s.place("front", 1.095, 1.080)
    both.extend(kit.small_lamp(p, unit(m + f * 0.8), 0.036, "amber", (1.25, 0.8), segments=20))
    p, m = s.place("front", 0.0, 2.615)
    flat_out = unit(m * (0, 1, 1))
    once.extend(framed(p + flat_out * 0.004, flat_out, a, 0.660, 0.118, 0.016, "plate3"))
    once.extend(kit.on_glass(s, "front", [(0, y) for y in np.linspace(1.268, 2.436, 9)], 0.034, "rubber"))
    once.extend(kit.wipers(s, (0.500, 1.235), (0.600, 1.560), (0.640, 1.930)))
    once.extend(kit.wipers(s, (-0.330, 1.235), (-0.230, 1.560), (-0.190, 1.930)))
    blade, path = kit.bumper(s, True, 0.480, 0.040, 4.250, height=0.200, token="night")
    once.extend(blade)
    once.extend(kit.on_bumper(path, 0.480, "plate0", (0.52, 0.118)))
    for side, shell in ((left, s), (right, r)):  # mirrors on arms before the first post
        p, m = shell.place("side", 4.470, 2.260)
        head = p + (0.165, -0.300, 0.230)
        side.extend(kit.rod([p, p + (0.110, 0.030, 0.150), head + (0.0, 0.215, 0.012), head + (0.0, 0.0, 0.012)], 0.0100, "black", 8))
        side.extend(kit.cushion(head, (0.200, 0.340, 0.055), "black", 0.010, corner=0.030))
        side.extend(kit.sheet([head + (x * 0.085, y * 0.150, -0.0385) for x, y in ((-1, -1), (1, -1), (1, 1), (-1, 1))], "silver", (0, 0, -1)))
    # --- the flanks
    for k, (z0, z1) in enumerate(PANES[:4]):  # every second window slides open in its upper part
        if k % 2 == 0:
            both.extend(kit.on_glass(s, "side", [(z, 2.040) for z in np.linspace(z0 - 0.022, z1 + 0.022, 5)], 0.024, "steel"))
            both.extend(kit.on_glass(s, "side", [((z0 + z1) / 2, y) for y in (2.052, 2.180, 2.316)], 0.020, "steel"))
    left.extend(kit.on_glass(s, "side", [((DRIVER[0] + DRIVER[1]) / 2 - 0.06, y) for y in np.linspace(1.292, 2.310, 5)], 0.024, "steel"))
    for z0, z1 in ((1.780, 0.720), (0.660, -0.400), (-0.460, -1.520), (-3.330, -4.420)):
        p, m = s.place("side", (z0 + z1) / 2, 0.530)
        left.extend(kit.door_handle(p, m, (0, 0, 1), length=0.12))
    for z0 in (-3.480, -3.880):  # air for the engine
        q = [s.lift("side", [(z0 - 0.34 * u, 0.600 + 0.220 * v)])[0] + a * 0.0035 for u, v in ((0, 0), (1, 0), (1, 1), (0, 1))]
        left.extend(kit.plate(q, "louvres", a))
    q = [s.lift("side", [(1.150 - 0.950 * u, 1.252 + 0.095 * v)])[0] + a * 0.0026 for u, v in ((0, 0), (0.44, 0), (0.44, 1), (0, 1))]
    left.extend(kit.plate(q, "plate1", a))
    for name in DOORS:  # hinges, a lamp over each door, the step's edge under it
        for z in (DOORS[name][0] - 0.030, DOORS[name][1] + 0.030):
            for y in (0.60, 2.20):
                p, m = r.place("side", z + (0.028 if z > sum(DOORS[name]) / 2 else -0.028), y)
                right.extend(kit.rod([p + m * 0.006 - up * 0.045, p + m * 0.006 + up * 0.045], 0.0085, "black", 8))
        p, m = r.place("side", sum(DOORS[name]) / 2, 2.465)
        right.extend(kit.small_lamp(p, m, 0.026, "amber", (2.6, 0.8), segments=16))
        right.extend(kit.swept([(1.10, 0.392, DOORS[name][0] - 0.02), (1.10, 0.392, DOORS[name][1] + 0.02)], a, up, [(-0.24, -0.014), (0.105, -0.014), (0.115, 0.0), (0.105, 0.014), (-0.24, 0.014)], "steel"))
    right.extend(rack(r))
    # --- the tail
    p, m = s.place("rear", 0.0, 0.800)
    for y in (0.735, 0.945):
        for x in (-0.36, 0.36):
            q = [s.lift("rear", [(x + 0.30 * u, y + 0.090 * v)])[0] - f * 0.004 for u, v in ((1, -1), (-1, -1), (-1, 1), (1, 1))]
            once.extend(kit.plate(q, "louvres", -f))
    for y, token in ((0.640, "amber"), (0.795, "tail"), (0.950, "tail")):
        p, m = s.place("rear", 1.010, y)
        both.extend(kit.small_lamp(p, unit(m - f * 1.2), 0.056, token, (1.0, 1.0), stand=0.024, segments=24))
    p, m = s.place("rear", 0.0, 1.170)
    once.extend(kit.lens_plate(p + m * 0.012, m, (0, 1, 0), "plate0", (0.52, 0.118)))
    p, m = s.place("rear", 0.0, 1.262)
    once.extend(kit.plate_lamp(p, m))
    p, m = s.place("rear", 0.0, 0.600)
    once.extend(kit.door_handle(p, m, (1, 0, 0), length=0.13))
    for x in (0.38, 0.72):
        p, m = s.place("rear", x, 1.330)
        both.extend(kit.lid_hinge(p, m, np.cross(m, (1.0, 0, 0))))
    p, m = s.place("rear", 0.0, 2.520)
    out = unit(m * (0, 1, 1))
    once.extend(framed(p + out * 0.004, out, -a, 0.360, 0.080, 0.014, "plate3"))
    blade, _ = kit.bumper(s, False, 0.500, 0.040, -4.450, height=0.180, token="night")
    once.extend(blade)
    once.extend(kit.tail_pipe((0.72, 0.330, -4.30), (0.72, 0.320, -5.080), 0.045))
    # --- the roof: two hatches and the fan's hood
    for z in (2.150, -1.250):
        h = float(s.lift("top", [(0.0, z)])[0][1])
        once.extend(kit.cushion((0, h + 0.030, z), (0.780, 0.075, 0.780), "second", 0.012, corner=0.060))
    for z in (0.450, -3.000):
        p = s.lift("top", [(0.0, z)])[0]
        once.extend(kit.turned(p, up, [("steel", [(0.150, -0.02), (0.150, 0.030)]), ("steel", [(0.190, 0.034), (0.186, 0.060), (0.120, 0.085), (0.0, 0.092)])], 24))
    # --- below
    for z0, z1, w in ((-4.90, REAR - 0.66, 1.05), (REAR - 0.66, REAR + 0.66, 0.60), (REAR + 0.66, FRONT - 0.66, 1.12), (FRONT - 0.66, FRONT + 0.66, 0.60), (FRONT + 0.66, 4.60, 1.00)):  # clear of the wheels
        for y, way in ((0.500, -1), (0.503, 1)):
            once.extend(kit.sheet([(-w, y, z0), (w, y, z0), (w, y, z1), (-w, y, z1)], "black", (0, way, 0)))
    for z in (FRONT, REAR):
        both.extend(kit.rim_of(s, arc((z, HUB), ARCH + 0.022, 9, 171, step=0.09), 0.050, 0.020, "rubber"))
        both.extend(kit.wheel_well(0.62, 1.232, HUB, z, ARCH + 0.035, segments=24))
        x, y = 1.03, 0.62
        for d, way in ((0.0, -1), (0.006, 1)):
            both.extend(kit.sheet([(x - 0.19, 0.15, z - ARCH - 0.095 + d), (x + 0.16, 0.15, z - ARCH - 0.095 + d), (x + 0.16, y, z - ARCH - 0.045 + d), (x - 0.19, y, z - ARCH - 0.045 + d)], "rubber", (0, 0, way)))
        once.extend(kit.rod([(-0.90, AXLE, z), (0.90, AXLE, z)], 0.060, "black", 10, caps=False))
    once.extend(kit.turned((0, AXLE, REAR), f, [("black", [(0.0, -0.22), (0.13, -0.19), (0.21, 0.0), (0.13, 0.19), (0.0, 0.22)])], 16))
    return both, once, left, right


# The ski rack: between the wheels on the side of the doors, as wide as four panes of the garage door it has to pass.
RACK = (1.790, -1.690)
PLACES = 23
TRAY, BAR = 0.415, 1.285  # what the skis stand on, and the bar with fingers they lean into


# Where the load stands in the bus: README.md repeats it.
LOAD = np.array([-1.370, TRAY + 0.014, 0.100])  # inside what it carries, as the engine wants a pivot


def rack_places(s: kit.BodyShell):
    """The middle of every place, on the tray, drawn on the left."""
    for k in range(PLACES):
        z = RACK[0] - 0.085 - (RACK[0] - RACK[1] - 0.17) * k / (PLACES - 1)
        yield np.array([float(s.lift("side", [(z, BAR)])[0][0]) + 0.085, TRAY + 0.014, z])


def rack(s: kit.BodyShell) -> Faces:
    out = Faces()
    a, up = np.array([1.0, 0, 0]), np.array([0, 1.0, 0])
    x0 = float(s.lift("side", [(0.0, TRAY)])[0][0])
    x1 = float(s.lift("side", [(0.0, BAR)])[0][0])
    # The tray: chequered sheet with a lip, on brackets.
    out.extend(kit.swept([(x0, TRAY, RACK[0]), (x0, TRAY, RACK[1])], a, up, [(-0.03, -0.018), (0.176, -0.018), (0.176, 0.058), (0.170, 0.063), (0.164, 0.058), (0.164, 0.006), (-0.03, 0.006)], "steel", smooth=False))
    for z in np.linspace(RACK[0] - 0.10, RACK[1] + 0.10, 6):
        out.extend(kit.sheet([(x0 - 0.06, TRAY - 0.018, z), (x0 + 0.150, TRAY - 0.018, z), (x0 - 0.06, TRAY - 0.150, z)], "black", (0, 0, 1)))
        out.extend(kit.sheet([(x0 - 0.06, TRAY - 0.018, z - 0.004), (x0 + 0.150, TRAY - 0.018, z - 0.004), (x0 - 0.06, TRAY - 0.150, z - 0.004)], "black", (0, 0, -1)))
    # The rail along the wall with a rubber strip, and from it the fingers between the pairs.
    out.extend(kit.swept([(x1 + 0.012, BAR, RACK[0]), (x1 + 0.012, BAR, RACK[1])], a, up, [(-0.012, -0.045), (0.020, -0.045), (0.024, -0.040), (0.024, 0.040), (0.020, 0.045), (-0.012, 0.045)], "steel", smooth=False))
    out.extend(kit.swept([(x1 + 0.036, BAR, RACK[0] - 0.01), (x1 + 0.036, BAR, RACK[1] + 0.01)], a, up, [(-0.002, -0.022), (0.006, -0.018), (0.006, 0.018), (-0.002, 0.022)], "rubber"))
    at = list(rack_places(s))
    pitch = float(at[0][2] - at[1][2])
    for k in range(PLACES + 1):
        z = float(at[0][2]) + pitch / 2 - pitch * k
        out.extend(kit.rod([(x1 + 0.020, BAR, z), (x1 + 0.150, BAR, z), (x1 + 0.172, BAR + 0.030, z)], 0.0085, "rubber", 5))
    # A frame at each end, and a strap across that a hook holds.
    for z in RACK:
        out.extend(kit.rod([(x0 + 0.170, TRAY, z), (x0 + 0.170, BAR - 0.25, z), (x0 + 0.150, BAR, z), (x1 + 0.010, BAR, z)], 0.0140, "steel", 8))
    return out


def rack_load(s: kit.BodyShell) -> kit.VehicleBuilder:
    """Skis and poles of a full bus in the rack, a part of its own: its pivot is LOAD, in the middle of the rack at the height of the tray. Put in by many hands: they
    lean against the bar, most of them backwards like the first ones, some the other way, long and short, one pair shoved up on the lip."""
    import kestrel_seventies_ski_kit as skis

    b = kit.VehicleBuilder()
    rng = random.Random(1974)
    order = ("schuss", "slalom", "pulver", "firn", "grat", "wedel", "sturm", "schuss", "gipfel", "slalom", "firn", "grat", "pulver", "schuss", "wedel", "sturm", "slalom", "grat", "firn", "schuss", "gipfel", "pulver", "wedel")
    shafts = (skis.RED, skis.ALLOY, skis.BLACK, skis.YELLOW, skis.ALLOY)
    reach = BAR - TRAY
    drift = -0.085
    for k, p in enumerate(rack_places(s)):
        drift = 0.72 * drift + 0.28 * rng.choice((-0.150, -0.110, -0.060, 0.050))
        if k in (6, 15):  # two places are free
            drift = 0.02
            continue
        length = rng.choice((1.75, 1.80, 1.85, 1.90, 1.95, 2.00, 2.05))
        lean = drift + rng.uniform(-0.025, 0.025)
        foot, up = p[2] + rng.uniform(-0.010, 0.010) - lean * reach, 0.050 if k in (4, 18) else rng.uniform(0.0, 0.006)
        inwards = 0.036 + rng.uniform(-0.006, 0.010)
        for side in (-1, 1):
            slip = rng.uniform(0.0, 0.028)
            base = (-(p[0] + 0.022 + side * 0.0085) - LOAD[0], p[1] - LOAD[1] + up + slip, foot - LOAD[2])
            with b.push_axes(base, (0, -lean * side, side), (inwards, 1, lean)):
                skis.ski(b, length, order[k], binding=side > 0 or k % 4 == 0)
        tall = rng.choice((1.15, 1.20, 1.25, 1.30))
        way = lean + rng.uniform(-0.03, 0.05)
        with b.push_axes((-(p[0] + 0.052) - LOAD[0], p[1] - LOAD[1], p[2] + 0.050 - way * reach - LOAD[2]), (0, -way, 1), (inwards + 0.012, 1, way)):
            skis.poles(b, tall, shafts[(k * 2) % 5])
    return b


def saloon() -> tuple[Faces, Faces, Faces]:
    """Seats, poles, the driver's place, floor and steps: (both sides, once, right side drawn on the left)."""
    both, once, right = Faces(), Faces(), Faces()
    w = 1.165
    f0, f1 = DOORS["front"]
    r0, r1 = DOORS["rear"]
    once.extend(kit.sheet([(-0.40, FLOOR, 4.55), (w - 0.10, FLOOR, 4.55), (w, FLOOR, 4.20), (w, FLOOR, -4.70), (-0.40, FLOOR, -4.70)], "mat", (0, 1, 0)))
    for z0, z1 in ((f1 - 0.045, r0 + 0.022), (r1 - 0.045, -4.70)):
        once.extend(kit.sheet([(-w, FLOOR, z0), (-0.40, FLOOR, z0), (-0.40, FLOOR, z1), (-w, FLOOR, z1)], "mat", (0, 1, 0)))
    for z0, z1 in ((f0 + 0.05, f1 - 0.045), (r0 + 0.022, r1 - 0.045)):  # the wells of the doors: one step inside, as deep as an open leaf is wide
        right.extend(kit.sheet([(0.655, 0.430, z0), (1.19, 0.430, z0), (1.19, 0.430, z1), (0.655, 0.430, z1)], "mat", (0, 1, 0)))
        right.extend(kit.sheet([(0.40, FLOOR, z0), (0.655, FLOOR, z0), (0.655, FLOOR, z1), (0.40, FLOOR, z1)], "mat", (0, 1, 0)))
        right.extend(kit.sheet([(0.655, 0.430, z0), (0.655, 0.430, z1), (0.655, FLOOR, z1), (0.655, FLOOR, z0)], "steel", (1, 0, 0)))
        for z, way in ((z0, -1), (z1, 1)):
            right.extend(kit.sheet([(0.655, 0.430, z), (1.19, 0.430, z), (1.19, FLOOR, z), (0.655, FLOOR, z)], "cloth", (0, 0, way)))
    for z in (FRONT, REAR):  # the boxes over the wheels
        lo, hi, top = z - 0.700, z + 0.700, 1.200
        both.extend(kit.sheet([(0.58, FLOOR, hi), (0.58, FLOOR, lo), (0.58, top, lo), (0.58, top, hi)], "cloth", (-1, 0, 0)))
        both.extend(kit.sheet([(0.58, top, hi), (0.58, top, lo), (1.19, top, lo), (1.19, top, hi)], "mat", (0, 1, 0)))
        for end, way in ((lo, -1), (hi, 1)):
            both.extend(kit.sheet([(0.58, FLOOR, end), (1.19, FLOOR, end), (1.19, top, end), (0.58, top, end)], "cloth", (0, 0, way)))
    # The driver: dashboard across, wheel nearly flat, a low wall behind.
    once.extend(kit.dashboard(1.000, 4.560, 1.190, 0.220, 0.340, 0.960, 0.560, "night"))
    once.extend(kit.sheet([(-1.02, 1.196, 4.420), (1.02, 1.196, 4.420), (0.98, 1.196, 4.820), (-0.98, 1.196, 4.820)], "black", (0, 1, 0)))
    once.extend(kit.steering_wheel((0.600, 1.330, 4.080), (0, 0.90, -0.44), 0.250))
    once.extend(kit.cushion((0.600, 1.180, 3.580), (0.50, 0.14, 0.48), "seat", 0.022))
    once.extend(kit.cushion((0.600, 1.560, 3.320), (0.48, 0.10, 0.70), "seat", 0.022, kit.pitched(82)))
    once.extend(kit.rod([(0.600, FLOOR, 3.580), (0.600, 1.120, 3.580)], 0.060, "black", 10, caps=False))
    for z, way in ((3.130, -1), (3.136, 1)):
        once.extend(kit.sheet([(0.26, FLOOR, z), (1.17, FLOOR, z), (1.17, 1.750, z), (0.26, 1.750, z)], "cloth", (0, 0, way)))

    def bench(to: Faces, z: float, x: float, width: float, up: float = 0.0):
        """A seat for two, `up` higher where it stands on a wheel's box."""
        y = FLOOR + up
        to.extend(kit.cushion((x, y + 0.430, z), (width, 0.110, 0.420), "seat", 0.020))
        to.extend(kit.cushion((x, y + 0.750, z - 0.235), (width, 0.075, 0.620), "seat", 0.020, kit.pitched(80)))
        q = [(x + v * (width / 2 + 0.002), y + 0.755 + w_ * 0.295, z - 0.281 - w_ * 0.052) for v, w_ in ((1, -1), (-1, -1), (-1, 1), (1, 1))]  # the board behind it
        to.extend(kit.sheet(q, "cloth", (0, -0.17, -0.98)))
        to.extend(kit.rod([(x - width / 2 + 0.03, y + 1.040, z - 0.290), (x - width / 2 + 0.05, y + 1.095, z - 0.300), (x + width / 2 - 0.05, y + 1.095, z - 0.300), (x + width / 2 - 0.03, y + 1.040, z - 0.290)], 0.0110, "chrome", 6))
        for way, off in ((-1, 0.0), (1, 0.006)):
            to.extend(kit.sheet([(x - width / 2 + 0.05 + off, y, z + 0.10), (x - width / 2 + 0.05 + off, y, z - 0.18), (x - width / 2 + 0.05 + off, y + 0.380, z - 0.18), (x - width / 2 + 0.05 + off, y + 0.380, z + 0.10)], "steel", (way, 0, 0)))

    for z, up in ((2.720, 0.10), (1.560, 0.0), (0.780, 0.0), (0.000, 0.0), (-0.780, 0.0), (-1.560, 0.0), (-2.480, 0.10), (-3.420, 0.0)):  # on the left; those at the wheels stand on the boxes' step
        bench(once, z, 0.760, 0.800, up if up == 0.0 else 1.200 - FLOOR - 0.260)
    for z, up in ((2.480, 1.0), (-2.350, 1.0)):  # on the right only over the wheels: between them people stand, with their backs to the skis
        bench(right, z, 0.760, 0.800, 1.200 - FLOOR - 0.260)
    for y in (1.330, 1.700):  # and hold on to a rail
        right.extend(kit.rod([(1.130, y, 1.700), (1.090, y, 1.600), (1.090, y, -1.600), (1.130, y, -1.700)], 0.0160, "chrome", 8))
    once.extend(kit.cushion((0.20, FLOOR + 0.440, -4.480), (1.900, 0.110, 0.400), "seat", 0.020))
    once.extend(kit.cushion((0.20, FLOOR + 0.750, -4.700), (1.860, 0.075, 0.580), "seat", 0.020, kit.pitched(82)))
    once.extend(kit.sheet([(0.20 + v * 0.90, FLOOR + 0.750 + w_ * 0.28, -4.745 - w_ * 0.040) for v, w_ in ((1, -1), (-1, -1), (-1, 1), (1, 1))], "cloth", (0, -0.14, -0.99)))
    once.extend(kit.sheet([(-1.12, 1.500, -4.700), (1.12, 1.500, -4.700), (1.06, 1.500, -5.030), (-1.06, 1.500, -5.030)], "cloth", (0, 1, 0)))  # the shelf over the engine
    once.extend(kit.sheet([(-1.12, FLOOR, -4.700), (1.12, FLOOR, -4.700), (1.12, 1.500, -4.700), (-1.12, 1.500, -4.700)], "cloth", (0, 0, 1)))
    for x in (0.330,):  # bars under the roof, and poles down to the floor at the doors
        both.extend(kit.rod([(x, 2.560, 3.05), (x, 2.560, -4.30)], 0.0150, "chrome", 8))
    for x, z in ((-0.330, f1 - 0.08), (-0.330, r0 + 0.08), (-0.330, r1 - 0.08), (0.330, 0.40), (0.330, -1.90)):
        once.extend(kit.rod([(x, FLOOR, z), (x, 2.560, z)], 0.0165, "chrome", 8, caps=False))
    return both, once, right


def body() -> tuple[kit.BodyShell, kit.BodyShell, Faces, Faces]:
    """The bus without its wheels: with its doors shut, and without its doors."""
    s, near = skin("left")
    r, far = skin("right")
    _, hole = skin("open")
    both, once, left, right = outside(s, r)
    seats, furniture, steps = saloon()
    shared = Faces().extend(near).extend(lining("left")).extend(both).extend(left).extend(seats).extend(once).extend(furniture)
    shared.extend(Faces().extend(both).extend(right).extend(seats).extend(steps).mirrored())
    shut = Faces().extend(far).extend(lining("right"))
    for name in DOORS:
        shut.extend(door_rubber(r, name))
    whole = Faces().extend(shared).extend(shut.mirrored())
    return s, r, whole, Faces().extend(shared).extend(Faces().extend(hole).extend(lining("open")).mirrored())


def of(*faces: Faces) -> kit.VehicleBuilder:
    b = kit.VehicleBuilder()
    for f in faces:
        b.put(f, "Skibus")
    return b


def wheels() -> tuple[Faces, Faces, Faces]:
    one, two = kit.heavy_wheel(RADIUS, TYRE, RIM), kit.heavy_wheel(RADIUS, TYRE, RIM, TWIN)
    return one, two, kit.set_of_wheels((FRONT,), (TRACK_FRONT,), AXLE, one).extend(kit.set_of_wheels((REAR,), (TRACK_REAR,), AXLE, two))


def night_of_snow(s: kit.BodyShell, r: kit.BodyShell) -> kit.Snow:
    """The kit's, for a body whose two sides differ: each window's ledge lies on its own side only."""
    out = kit.snow_caps(box(), CHART, ((0.0, -0.080), (0.985, 4.420), 0.110, 7.0, ((3, 0.006, 0.4), (7, 0.005, 2.0), (13, 0.004, 1.0))))
    for shell, side in ((s, 1), (r, -1)):
        for curve in shell.curves:
            if curve.legs is not kit.SEAL or (side < 0 and not curve.closed):
                continue  # screen and rear window lie across the middle: once is enough
            for points, normals, uvs, token in zip(*(getattr(kit.window_ledge(shell, curve), k) for k in ("points", "normals", "uvs", "materials"))):
                if not curve.closed or float(np.mean(np.asarray(points)[:, 0])) * side > 0:
                    out.add(points, normals, uvs, token)
    for path, front, height in s.bumpers:
        out.extend(kit.bumper_ledge(path, front, height))
    return out


def build() -> None:
    s, r, whole, doorless = body()
    doors = {}
    for name in DOORS:
        for k, which in enumerate("AB"):
            faces, hinge = leaf(name, k)
            doors[f"SkiBusDoor{name.title()}{which}"] = of(faces.moved(-hinge).mirrored())
            print(f"{name} door, leaf {which}: hinge at", ", ".join(f"{v:.3f}" for v in hinge * (-1, 1, 1)))
    one, two, rolling = wheels()
    roof = night_of_snow(s, r)
    print("triangles: body", whole.triangles(), "wheels", rolling.triangles(), "snow", roof.triangles())
    kit.run(__file__, {
        "SkiBus": of(whole, rolling), "SkiBusSnow": of(whole, rolling, roof), "SkiBusLoad": rack_load(r), "SkiBusBody": of(doorless), **doors, "SkiBusWheelFront": of(one), "SkiBusWheelRear": of(two)}, {})


if __name__ == "__main__":
    build()
