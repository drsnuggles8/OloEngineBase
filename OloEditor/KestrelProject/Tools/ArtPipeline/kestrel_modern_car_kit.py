"""What cars after 1965 have that those of the 1950s have not (#2353): lamps as panes of the body, bumpers of plastic, wheel trims, belts and head rests.

The body itself is kestrel_shell's and kestrel_vehicle_kit's. Importing this module adds five materials without maps, so they cost no texture memory, and their tokens for
`BodyShell.seed`, `Leg` and the small faces: "plastic", "lampred", "lampamber", "alloy", "darkglass".
"""

from __future__ import annotations

import math

import numpy as np

import kestrel_vehicle_kit as kit
from kestrel_materials import LIBRARY, _m
from kestrel_shell import Faces, Leg, rounded, unit

# `metallic` has to be named: without it a material is metal.
LIBRARY["CarPlastic"] = _m("CarPlastic", "Grained black plastic of bumpers and sills, a little bleached", color=(0.040, 0.041, 0.043), metallic=0.0, roughness=0.56)
LIBRARY["LampRed"] = _m("LampRed", "Tail lamp, red", color=(0.330, 0.010, 0.012), metallic=0.0, roughness=0.09)
LIBRARY["LampAmber"] = _m("LampAmber", "Indicator, amber", color=(0.780, 0.230, 0.015), metallic=0.0, roughness=0.09)
LIBRARY["CarAlloy"] = _m("CarAlloy", "Painted light alloy and wheel trims", color=(0.360, 0.368, 0.378), metallic=0.55, roughness=0.34)
LIBRARY["CarGlassDark"] = _m("CarGlassDark", "Darkened window glass behind the front doors, from about 2005 on", color=(0.020, 0.023, 0.024), metallic=0.0, roughness=0.03)
kit.PLAIN.update(plastic="CarPlastic", lampred="LampRed", lampamber="LampAmber", alloy="CarAlloy", darkglass="CarGlassDark")
kit.ALPHA["CarGlassDark"] = 0.80

# A pane set flush into the body: a dark joint of 4 mm round it, the pane 2 mm in. For lamps from 1980 on and for windows glued in.
JOINT = [Leg((-0.0050, 0), (-0.0020, -0.0030), "paint", (0, 1), (0.7, 0.7)), Leg((-0.0020, -0.0030), (0.0020, -0.0075), "gap", (0, 1), (0, 1)), Leg((0.0020, -0.0075), (0.0040, -0.0020), "gap", (-1, 0.2), (-0.7, 0.7))]
JOINT_AT, PANE_IN = (-0.0050, 0.0040), -0.0020
# A window with a plain black rubber: the bright frame is gone from about 1980 on.
RUBBER = [Leg((-0.0160, 0), (-0.0130, 0.0035), "rubber", (-1, 0.3), (-0.2, 1)), Leg((-0.0130, 0.0035), (-0.0030, 0.0040), "rubber", (-0.2, 1), (0.3, 1)), Leg((-0.0030, 0.0040), (0.0110, -0.0070), "rubber", (0.3, 1), (0.8, 0.6))]
RUBBER_AT, RUBBER_GLASS = (-0.0160, 0.0110), -0.0070
kit.SILLS.append(RUBBER)


# A hollow in a bumper, 30 mm deep, for a fog lamp. Its floor: seed it with "plastic" at POCKET_IN.
POCKET = [Leg((-0.0050, 0), (-0.0005, -0.0025), "paint", (0, 1), (0.8, 0.6)), Leg((-0.0005, -0.0025), (0.0050, -0.0300), "plastic", (1, 0.1), (1, 0.1))]
POCKET_AT, POCKET_IN = (-0.0050, 0.0050), -0.0300
# The body's lower edge where the skin above it is plastic, not paint.
PLASTIC_EDGE = [Leg(g.a, g.b, "plastic" if g.material == "paint" else g.material, g.lean_a, g.lean_b) for g in kit.EDGE]


def raised(legs, high: float, token: str = "plastic") -> list[Leg]:
    """A strip's cross-section for a curve in a piece that stands `high` metres out of the paint: `step`, `cap`."""
    return [Leg((g.a[0], g.a[1] + high), (g.b[0], g.b[1] + high), token if g.material == "paint" else g.material, g.lean_a, g.lean_b) for g in legs]


def dark(faces: Faces) -> Faces:
    """The small parts of kestrel_vehicle_kit, bright or ivory in the 1950s, in the black plastic of later years: wipers, steering wheel, mirror."""
    return faces.repainted({"chrome": "plastic", "steel": "plastic", "bakelite": "plastic"})


def step(high: float, token: str = "plastic") -> tuple[list[Leg], tuple[float, float]]:
    """The edge of a part that stands `high` metres proud of the paint on the curve's inner side: a bumper, a sill, an arch's rim."""
    return [Leg((-0.0060, 0), (-0.0015, -0.0020), "paint", (0, 1), (0.7, 0.7)), Leg((-0.0015, -0.0020), (0.0010, -0.0050), "gap", (0.6, 0.8), (0, 1)), Leg((0.0010, -0.0050), (0.0020, high - 0.0050), token, (-1, 0), (-1, 0.1)),
            Leg((0.0020, high - 0.0050), (0.0080, high), token, (-1, 0.1), (0, 1))], (-0.0060, 0.0080)


def cap(shell, name: str, high: float, low: float, stop: float, ahead: bool, proud: float, corner: float = 0.022, token: str = "plastic"):
    """A plastic bumper that is part of the body's skin, `proud` metres before it: from the height `high` down to `low`, from the middle round to z = `stop` before the wheel.
    `high` may be a function of the way round, 0 in the middle to 1 at the stop. Seed the piece with `token` at `proud`."""
    height = high if callable(high) else (lambda t: high)
    middle = shell.ends[1 if ahead else 0]
    top = shell.around(shell.lift("side", [(stop, height(1.0))])[0])
    foot = shell.around(shell.lift("side", [(stop, low)])[0])
    t = np.linspace(0, 1, 41)
    upper = shell.chart(shell.lift("around", np.stack([middle + (top - middle) * t, [height(k) for k in t]], -1)))
    lower = shell.chart(shell.lift("around", np.stack([foot + (middle - foot) * t, np.full_like(t, low)], -1)))
    ring = [*(tuple(c) for c in upper[:-1]), (*upper[-1], corner), (*lower[0], corner), *(tuple(c) for c in lower[1:])]
    legs, at = step(proud, token)
    return shell.curve(name, shell.from_chart(rounded(ring, closed=False)), legs, *at, closed=False, inside=(0.5, (height(0.5) + low) / 2, 2.1 if ahead else -2.1), chord=0.0012)


def moved_in(body, lines: dict, depth: float) -> dict:
    """The windows of a body `depth` metres further in, for its lining: {name: (line, closed, inside)}. Drawn anew on the smaller body, a pillar's two sides would slide together
    where the body turns away from the view."""
    inner = body.grown(-depth)
    return {name: (inner.onto(line - body.normal(line) * depth), closed, inside) for name, (line, closed, inside) in lines.items()}


def outline(corners, centre=(0.0, 0.0)) -> np.ndarray:
    """A closed ring of (a, b[, radius]) corners, moved by `centre`."""
    return rounded([(c[0] + centre[0], c[1] + centre[1], *c[2:]) for c in corners], closed=True)


def run_lines(shell, heights, z0: float, z1: float, chord: float = 0.0006) -> None:
    """Triangle edges along the flank at each of `heights`, numbers or functions of z: a horizon mirrored in the shoulder then runs level instead of in steps."""
    z = np.linspace(z0, z1, 500)
    for y in heights:
        shell.guide(shell.lift("side", np.stack([z, y(z) if callable(y) else np.full_like(z, y)], -1)), clear=0.012, chord=chord, longest=0.12)


def run_ridges(shell, across, z0: float, z1: float, chord: float = 0.0008) -> None:
    """The same along the bonnet, at each of `across`: x, or a function of z."""
    z = np.linspace(z0, z1, 300)
    for x in across:
        shell.guide(shell.lift("top", np.stack([x(z) if callable(x) else np.full_like(z, x), z], -1)), clear=0.012, chord=chord, longest=0.12)


def lamp_box(shell, ring: np.ndarray, view: str, deep: float, bulbs, token: str = "silver") -> Faces:
    """What one sees through a lamp's clear pane: a bright tray `deep` metres behind it, and a round reflector with its bulb for each of `bulbs` (a, b, radius).
    `ring` is the pane's outline, in the view or already on the surface."""
    out = Faces()
    front = ring[:: max(1, len(ring) // 36)]
    front = front if ring.shape[1] == 3 else shell.lift(view, front)
    way = np.array([0, 0, 1.0 if view == "front" else -1.0])
    n = shell.field.normal(front)
    rim = front - n * 0.010
    middle = rim.mean(0)
    back = rim * 0.90 + middle * 0.10
    back[:, 2] = np.minimum(back[:, 2], rim[:, 2].min() + 0.01) - deep if way[2] > 0 else np.maximum(back[:, 2], rim[:, 2].max() - 0.01) + deep
    for k in range(len(rim)):
        j = (k + 1) % len(rim)
        q = [rim[k], rim[j], back[j], back[k]]
        out.extend(kit.sheet(q, token, unit(middle - (rim[k] + rim[j]) / 2 + 1e-6)))
        out.extend(kit.sheet([back[k], back[j], (back[:].mean(0))], token, way))
    for a, b, r in bulbs:
        at = shell.lift(view, [(a, b)])[0] - way * (deep * 0.35 + 0.012)
        out.extend(kit.turned(at, way, [("silver", [(r, 0.0), (r * 0.86, -r * 0.30), (r * 0.55, -r * 0.55), (0.0, -r * 0.66)])], 20))
        out.extend(kit.turned(at, way, [("chrome", [(r * 1.06, -0.004), (r * 1.06, 0.003), (r, 0.0)])], 20))
        out.extend(kit.turned(at - way * r * 0.4, way, [("silver", [(0.010, 0.0), (0.011, 0.020), (0.0, 0.028)])], 8))
    return out


def tray(shell, half, y0: float, y1: float, back: float, token: str = "black") -> tuple[Faces, Faces]:
    """The dark box behind an opening in the nose from y0 to y1, back to z = `back`: (left side, middle). `half` is the opening's half width, or that at y0 and at y1.
    Its front edges follow the nose."""
    left, once = Faces(), Faces()
    halves = half if isinstance(half, tuple) else (half, half)
    for y, way, wide in ((y0, 1, halves[0]), (y1, -1, halves[1])):
        x = np.linspace(-wide, wide, 17)
        front = shell.lift("front", np.stack([np.abs(x), np.full_like(x, y)], -1))
        front[:, 0] = x
        front[:, 2] -= 0.004
        for p, q in zip(front, front[1:]):
            once.extend(kit.sheet([(p[0], y, back), (q[0], y, back), tuple(q), tuple(p)], token, (0, way, 0)))
    ys, xs = np.linspace(y0, y1, 5), np.linspace(*halves, 5)
    front = shell.lift("front", np.stack([xs, ys], -1)) - (0, 0, 0.004)
    for p, q in zip(front, front[1:]):
        left.extend(kit.sheet([(p[0], p[1], back), (q[0], q[1], back), tuple(q), tuple(p)], token, (-1, 0, 0)))
    return left, once


def floor(shell, y: float, arch: float, between: float) -> Faces:
    """The dark floor at height `y`, seen from above and below: out to 25 mm behind the skin, and `between` metres to each side where the wheels are (`arch`: their openings' radius)."""
    rear, front = shell.ends
    edge = shell.lift("around", [(s, y) for s in np.linspace(rear, front, 181)])
    n = shell.field.normal(edge)
    n[:, 1] = 0
    edge = edge - unit(n) * 0.025
    z = edge[:, 2]
    stops = np.unique(np.concatenate([np.linspace(z.min(), z.min() + 0.16, 7), np.linspace(z.max() - 0.16, z.max(), 7), np.linspace(z.min() + 0.16, z.max() - 0.16, 9), *[(w - arch - 0.012, w - arch - 0.010, w + arch + 0.010, w + arch + 0.012) for w in shell.wheels]]))
    order = np.argsort(z)
    half = np.maximum(np.interp(stops, z[order], edge[order, 0]), 0.010)  # the ends are edges, not points
    for w in shell.wheels:
        half = np.where(np.abs(stops - w) < arch + 0.011, np.minimum(half, between), half)
    out = Faces()
    for z0, z1, a, b in zip(stops, stops[1:], half, half[1:]):
        for up, way in ((y - 0.0015, -1), (y + 0.0015, 1)):
            out.extend(kit.sheet([(-a, up, z0), (a, up, z0), (b, up, z1), (-b, up, z1)], "black", (0, way, 0)))
    return out


def well(shell, axle: float, height: float, radius: float, x_in: float, foot: float, segments: int = 20) -> Faces:
    """The dark well over a wheel. `kit.wheel_well` is as wide everywhere; here its outer edge stays 14 mm behind the skin, which draws in towards the nose and the tail."""
    a = np.radians(np.linspace(-2, 182, segments + 1))
    ring = np.stack([np.zeros_like(a), height + np.sin(a) * radius, axle + np.cos(a) * radius], -1)
    skin = shell.lift("side", np.stack([ring[:, 2], np.maximum(ring[:, 1], foot)], -1))[:, 0] - 0.014
    inward = np.stack([np.zeros_like(a), -np.sin(a), -np.cos(a)], -1)
    inner, outer = ring + (x_in, 0, 0), ring + np.stack([skin, np.zeros_like(a), np.zeros_like(a)], -1)
    _, v0, _, v1 = kit.rect("black")
    s = a * radius / 2
    out = Faces()
    out.grid([inner, outer], [inward, inward], [np.stack([s, np.full_like(s, v0 + 0.004)], -1), np.stack([s, np.full_like(s, v1 - 0.004)], -1)], "black")
    return out.extend(kit.sheet(inner if np.cross(inner[1] - inner[0], inner[2] - inner[0])[0] > 0 else inner[::-1], "black", (1, 0, 0)))


def fluted(shell, ring: np.ndarray, deep: float = 0.010, pitch: float = 0.013, rows: int = 3) -> Faces:
    """The pressed glass of a lamp before about 1992: upright flutes, too coarse to look through. A bright pleated sheet `deep` metres behind the pane; `ring` is the
    pane's outline seen from the front (x, y)."""
    out = Faces()
    x = np.arange(ring[:, 0].min() + 0.004, ring[:, 0].max() - 0.004, pitch / 2)
    closed = np.concatenate([ring, ring[:1]])
    columns = []
    for at in x:
        cut = [a[1] + (b[1] - a[1]) * (at - a[0]) / (b[0] - a[0]) for a, b in zip(closed, closed[1:]) if (a[0] <= at) != (b[0] <= at)]
        columns.append(np.stack([np.full(rows, at), np.linspace(min(cut), max(cut), rows)], -1))
    front = shell.lift("front", np.concatenate(columns)).reshape(len(x), rows, 3)
    front[:, :, 2] -= deep + np.where(np.arange(len(x)) % 2, 0.0035, 0.0)[:, None]
    for a, b in zip(front, front[1:]):
        n = unit(np.cross(b[0] - a[0], a[-1] - a[0]))
        n = n if n[2] > 0 else -n
        for k in range(rows - 1):
            out.extend(kit.sheet([a[k], b[k], b[k + 1], a[k + 1]], "silver", n))
    return out


def sail(shell, corners, token: str = "plastic", off: float = 0.0055) -> Faces:
    """The black triangle in the front corner of a door's window that carries the mirror: three places (z, y) on the side."""
    p = shell.lift("side", corners)
    n = shell.field.normal(p)
    out = kit.sheet(p + n * off, token, unit(n.sum(0)))
    for k in range(3):
        j, m = (k + 1) % 3, p.mean(0)
        out.extend(kit.sheet([p[k] - n[k] * 0.004, p[j] - n[j] * 0.004, p[j] + n[j] * off, p[k] + n[k] * off], token, unit((p[k] + p[j]) / 2 - m)))
    return out


def handle(p, n, along, length: float = 0.150, token: str = "plastic") -> Faces:
    """A flap handle in its shallow dish, flush with the door: 1975 to 2000."""
    p, n, a = np.asarray(p, float), unit(n), unit(along)
    up = np.cross(n, a)
    q = [(0.021, -0.002), (0.0195, 0.0055), (0.010, 0.0095), (-0.012, 0.0095), (-0.0195, 0.0050), (-0.021, -0.002)]
    line = [p - a * length / 2 + n * 0.001, p + a * length / 2 + n * 0.001]
    return kit.swept(line, up, n, q, token)


def bow_handle(p, n, along, length: float = 0.190, token: str = "paint") -> Faces:
    """A bow handle one puts a hand through, in the body's colour: from about 2000 on."""
    p, n, a = np.asarray(p, float), unit(n), unit(along)
    up = np.cross(n, a)
    t = np.linspace(-1, 1, 11)
    line = np.array([p + a * k * length / 2 + n * (0.004 + 0.034 * (1 - abs(k) ** 3.2)) for k in t])
    along_ = unit(np.gradient(line, axis=0))
    out = np.cross(up, along_)
    out *= np.sign(out @ n)[:, None]
    q = [(0.013, -0.006), (0.0135, 0.002), (0.008, 0.007), (-0.008, 0.007), (-0.0135, 0.002), (-0.013, -0.006), (0.013, -0.006)]
    return kit.swept(line, np.broadcast_to(up, line.shape), out, q, token).extend(kit.sheet([p + a * x * 0.055 + up * y * 0.022 + n * 0.0012 for x, y in ((-1, -1), (1, -1), (1, 1), (-1, 1))], "gap", n))


def door_mirror(shell, z: float, y: float, size=(0.190, 0.120), reach: float = 0.075, token: str = "plastic", foot=0.085) -> Faces:
    """A mirror in a housing on the corner of the front door's window: a rounded shell, open to the driver, and the glass in it."""
    p, n = shell.place("side", z, y)
    w, h = size
    c = p + np.array([reach + w / 2, 0.045, -0.010])
    out = Faces()
    rows, around = [], 28
    for grow, back in ((1.0, -0.028), (1.0, 0.008), (0.94, 0.032), (0.76, 0.052), (0.44, 0.064), (0.0, 0.068)):
        ring = []
        for t in np.linspace(0, math.tau, around + 1)[:-1]:
            a, b = math.cos(t), math.sin(t)
            s = (abs(a) ** 3.2 + abs(b) ** 3.2) ** (-1 / 3.2)
            ring.append(c + np.array([a * s * w / 2 * grow, b * s * h / 2 * grow, back - 0.02 * a * s * grow]))
        rows.append(np.array(ring))
    points = np.stack(rows)
    turn = np.roll(points, -1, 1) - np.roll(points, 1, 1)
    turn[-1] = turn[-2]  # the last ring is one point
    normals = unit(np.cross(turn, np.gradient(points, axis=0)))
    normals *= np.sign(np.sum(normals * (points - points.mean((0, 1))), -1).mean())
    normals[-1] = (0, 0, 1)
    round_, deep = np.linspace(0, 2 * (w + h), around + 1), np.linspace(0, 0.10, len(rows))
    u0, v0, _, v1 = kit.rect(token)
    uv = np.stack([np.tile(u0 + np.linspace(0, 0.2, around), (len(rows), 1)), np.tile(v0 + (v1 - v0) * np.linspace(0.2, 0.8, len(rows))[:, None], (1, around))], -1)
    for j in range(len(rows) - 1):
        for k in range(around):
            i = (k + 1) % around
            q, qn, qt = points[[j, j, j + 1, j + 1], [k, i, i, k]], normals[[j, j, j + 1, j + 1], [k, i, i, k]], uv[[j, j, j + 1, j + 1], [k, i, i, k]]
            if token == "paint":
                # Laid round the housing, not projected from the side: faces that look ahead or back would get no width there.
                qt = kit.body_uv("paint", q, qn, np.stack([round_[[k, k + 1, k + 1, k]], 0.2 + 2 * deep[[j, j, j + 1, j + 1]]], -1))
            if np.cross(q[1] - q[0], q[2] - q[0]) @ qn.sum(0) + np.cross(q[2] - q[0], q[3] - q[0]) @ qn.sum(0) < 0:
                q, qn, qt = q[::-1], qn[::-1], qt[::-1]
            out.add(q, qn, qt, token)
    glass = [c + np.array([a * w * 0.44, b * h * 0.42, -0.021 - 0.02 * a * 0.88]) for a, b in ((-0.9, -1), (0.9, -1), (1, -0.8), (1, 0.8), (0.9, 1), (-0.9, 1), (-1, 0.8), (-1, -0.8))]
    out.extend(kit.sheet(glass, "silver", (0.1, 0, -1)))
    out.extend(kit.sheet((rows[0] - c) * (0.985, 0.985, 1) + c + (0, 0, 0.012), "black", (0, 0, -1)))
    line = [p - n * 0.004, p + np.array([reach * 0.55, 0.012, 0.0]), c + np.array([-w * 0.42, -0.020, 0.012])]
    return out.extend(kit.swept(line, (0, 1, 0), (0, 0, 1), [(0.022, -foot * 0.32), (0.022, foot * 0.32), (-0.018, foot * 0.32), (-0.018, -foot * 0.32)], token))


def seat(x: float, z: float, y: float = 0.50, wide: float = 0.50, lean: float = 72.0, tall: float = 0.60, rest: bool = True) -> Faces:
    """A single front seat: cushion, back and, if `rest`, a head rest on two rods."""
    out = kit.cushion((x, y, z), (wide, 0.17, 0.50), "seat", 0.030)
    a = math.radians(90 - lean)
    c = np.array([x, y + 0.05 + tall / 2, z - 0.255 - math.tan(a) * tall / 2])
    out.extend(kit.cushion(c, (wide * 0.95, 0.12, tall), "seat", 0.030, kit.pitched(lean)))
    if rest:
        h = np.array([x, c[1] + tall / 2 + 0.085, c[2] - math.tan(a) * (tall / 2 + 0.085)])
        out.extend(kit.cushion(h, (0.26, 0.085, 0.165), "seat", 0.020, kit.pitched(lean)))
        for s in (-0.055, 0.055):
            out.extend(kit.rod([h + (s, -0.13, 0.03), h + (s, -0.03, 0.005)], 0.006, "steel", 5, caps=False))
    return out


def trim_wheel(radius: float, width: float, rim: float, holes: int = 14, token: str = "alloy", segments: int = 36) -> Faces:
    """A steel wheel under a full plastic trim, a ring of openings near its edge: the 1980s."""
    out = _tyre(radius, width, rim, segments)
    w, x = width / 2, (1, 0, 0)
    out.extend(kit.turned((0, 0, 0), x, [("alloy", [(rim + 0.004, w * 0.62), (rim + 0.008, w * 0.76), (rim, w * 0.82), (rim - 0.010, w * 0.80), (rim - 0.020, w * 0.80)]), (token, [(rim - 0.020, w * 0.80), (rim * 0.86, w * 0.84)])], segments))
    out.extend(_pierced(rim * 0.86, rim * 0.68, w * 0.84, w * 0.88, holes, token, 0.50))
    return out.extend(kit.turned((0, 0, 0), x, [(token, [(rim * 0.68, w * 0.88), (rim * 0.45, w * 0.90), (rim * 0.30, w * 0.84)]), (token, [(rim * 0.30, w * 0.84), (rim * 0.27, w * 0.93), (rim * 0.12, w * 0.96), (0.0, w * 0.96)])], segments)).extend(
        kit.turned((0, 0, 0), (-1, 0, 0), [("black", [(rim + 0.004, w * 0.62), (0.0, w * 0.45)])], 12))  # seen from under the car


def alloy_wheel(radius: float, width: float, rim: float, spokes: int = 5, segments: int = 40) -> Faces:
    """A cast wheel: pairs of spokes from the hub to a deep rim, the brake disc behind them. The disc is dark, for it stands in the wheel's
    shadow: the game does not darken it, and bright it runs together with the spokes."""
    out = _tyre(radius, width, rim, segments)
    w, x = width / 2, (1, 0, 0)
    out.extend(kit.turned((0, 0, 0), x, [("alloy", [(rim + 0.004, w * 0.60), (rim + 0.009, w * 0.76), (rim + 0.001, w * 0.82), (rim - 0.012, w * 0.72)]), ("alloy", [(rim - 0.012, w * 0.72), (rim - 0.020, w * 0.30), (rim - 0.022, -w * 0.30)])], segments))
    for k in range(spokes):
        for s in (-1, 1):
            a = math.tau * k / spokes + math.pi / 2
            inner, outer = a + s * 0.17, a + s * 0.27
            r = np.array([0.050, rim * 0.40, rim * 0.72, rim - 0.012])
            t = np.interp(r, [0.05, rim], [inner, outer])
            line = np.stack([np.interp(r, [0.05, rim], [w * 0.60, w * 0.66]), np.sin(t) * r, np.cos(t) * r], -1)
            half = np.interp(r, [0.05, rim * 0.4, rim], [0.024, 0.017, 0.021])[:, None]
            along = unit(np.gradient(line, axis=0))
            side = unit(np.cross(along, (1.0, 0, 0)))
            out.extend(kit.swept(line, side * half, np.broadcast_to(np.array([1.0, 0, 0]), line.shape), [(1.0, -0.026), (0.92, 0.002), (0.60, 0.010), (-0.60, 0.010), (-0.92, 0.002), (-1.0, -0.026)], "alloy", caps=False))
    out.extend(kit.turned((0, 0, 0), x, [("alloy", [(0.072, w * 0.34), (0.070, w * 0.62), (0.060, w * 0.70), (0.034, w * 0.70)]), ("plastic", [(0.034, w * 0.70), (0.030, w * 0.73), (0.0, w * 0.735)])], 20))
    return out.extend(kit.turned((0, 0, 0), x, [("plastic", [(rim * 0.76, w * 0.02), (rim * 0.40, w * 0.02)]), ("black", [(rim - 0.022, -w * 0.10), (rim * 0.70, -w * 0.10)]), ("black", [(rim * 0.42, w * 0.04), (0.0, w * 0.10)])], 24)).extend(kit.turned((0, 0, 0), (-1, 0, 0), [("black", [(rim + 0.004, w * 0.60), (0.0, w * 0.45)])], 12))


def _tyre(radius: float, width: float, rim: float, segments: int) -> Faces:
    """A radial tyre: a flat tread as wide as the tyre, low walls with one scuff rib."""
    w, r = width / 2, radius
    h = r - rim
    return kit.turned((0, 0, 0), (1, 0, 0), [
        ("tyre", [(rim, -w * 0.66), (rim + h * 0.55, -w), (r - 0.012, -w * 0.88), (r - 0.004, -w * 0.80)]),
        ("tread", [(r - 0.004, -w * 0.80), (r, -w * 0.45), (r, w * 0.45), (r - 0.004, w * 0.80)]),
        ("tyre", [(r - 0.004, w * 0.80), (r - 0.012, w * 0.90), (rim + h * 0.66, w * 1.000), (rim + h * 0.45, w * 0.995), (rim + h * 0.24, w * 0.930), (rim + h * 0.20, w * 0.880), (rim + 0.006, w * 0.70), (rim + 0.004, w * 0.62)]),
    ], segments)


def _pierced(outer: float, inner: float, x_out: float, x_in: float, holes: int, token: str, open_: float) -> Faces:
    """A ring of plate from radius `outer` to `inner` with `holes` openings, `open_` of the way round, and the dark behind them."""
    out = Faces()
    span = math.tau / holes
    a, b = outer - (outer - inner) * 0.16, inner + (outer - inner) * 0.16
    at = lambda r, t: np.array([np.interp(r, [inner, outer], [x_in, x_out]), math.sin(t) * r, math.cos(t) * r])  # noqa: E731
    for k in range(holes):
        t0 = k * span
        cuts = [t0, t0 + span * (1 - open_) / 2, t0 + span * (1 + open_) / 2, t0 + span]
        for p, q in zip(cuts, cuts[1:]):
            out.extend(kit.sheet([at(outer, p), at(outer, q), at(a, q), at(a, p)], token, (1, 0, 0)))
            out.extend(kit.sheet([at(b, p), at(b, q), at(inner, q), at(inner, p)], token, (1, 0, 0)))
        for p, q in ((cuts[0], cuts[1]), (cuts[2], cuts[3])):
            out.extend(kit.sheet([at(a, p), at(a, q), at(b, q), at(b, p)], token, (1, 0, 0)))
    # The dark behind them: one ring, wider than they are, so that no slanting look gets past it.
    ring = np.linspace(0, math.tau, 25)
    for p, q in zip(ring, ring[1:]):
        out.extend(kit.sheet([at(outer, p) - (0.016, 0, 0), at(outer, q) - (0.016, 0, 0), at(inner, q) - (0.016, 0, 0), at(inner, p) - (0.016, 0, 0)], "black", (1, 0, 0)))
    return out


def seam(shell, line, width: float = 0.0045) -> Faces:
    """A dark joint between two panels that only shows on the skin: `line` on the surface. For what never opens, such as a bumper against its wing."""
    line = np.asarray(line, float)
    n = shell.field.normal(line)
    return kit.swept(line + n * 0.0016, unit(np.cross(n, unit(np.gradient(line, axis=0)))), n, [(width / 2, 0.0), (-width / 2, 0.0)], "gap", caps=False)  # above the skin's flat triangles too


def post(shell, a, c, wide: float, token: str = "plastic") -> Faces:
    """The black foil on a pillar between two side windows, from (z, y) to (z, y), so that the glass reads as one band."""
    t = np.linspace(0, 1, 9)
    line = shell.lift("side", np.stack([a[0] + (c[0] - a[0]) * t, a[1] + (c[1] - a[1]) * t], -1))
    n = shell.field.normal(line)
    return kit.swept(line + n * 0.0012, unit(np.cross(n, unit(np.gradient(line, axis=0)))), n, [(wide / 2, 0.0), (-wide / 2, 0.0)], token, caps=False)


def flap(shell, at, radius: float, side: int = 1, square: float = 5.0) -> Faces:
    """The filler's flap: a dark joint line in the shape of a soft square round the place (z, y) on the side."""
    t = np.linspace(0, math.tau, 41)
    c, s = np.cos(t), np.sin(t)
    k = (np.abs(c) ** square + np.abs(s) ** square) ** (-1 / square)
    line = shell.lift("side", np.stack([at[0] + radius * c * k, at[1] + radius * s * k], -1))
    n = shell.field.normal(line)
    across = unit(np.cross(n, unit(np.gradient(line, axis=0))))
    out = kit.swept(line + n * 0.0006, across, n, [(0.0022, 0.0), (-0.0022, 0.0)], "gap", caps=False)
    return out if side > 0 else out.mirrored()


def pair_of_skis(x: float, y: float, tail: float, length: float, halves, token: str, lift: float = 0.055, soles: bool = False) -> Faces:
    """Two skis tied base to base, tips to the rear, lying level at height `y` (their bases): `halves` are half the widths at tip, waist and tail. With their bindings.
    `soles` closes their running surfaces: for a pair one sees from close by, where the tips part."""
    out = Faces()
    s = np.concatenate([np.linspace(0, 0.03, 3)[:-1], np.linspace(0.03, 0.88, 11)[:-1], np.linspace(0.88, 1.0, 7)])
    tip, waist, end = halves
    half = np.interp(s, [0.0, 0.03, 0.12, 0.45, 0.88, 0.95, 0.985, 1.0], [end * 0.80, end, end * 0.97, waist, tip, tip * 0.86, tip * 0.48, tip * 0.10])
    rise = lift * np.clip((s - 0.86) / 0.14, 0, 1) ** 2
    thick = np.interp(s, [0, 0.12, 0.45, 0.62, 0.86, 1.0], [0.006, 0.010, 0.019, 0.018, 0.009, 0.005])
    z = tail - s * length
    for way in (1, -1):
        p = np.stack([np.full_like(s, x), y + way * (rise + 0.001), z], -1)
        side = np.stack([half, np.zeros_like(s), np.zeros_like(s)], -1)
        up = np.stack([np.zeros_like(s), way * thick, np.zeros_like(s)], -1)
        out.extend(kit.swept(p, side, up, [(1.0, 0.0), (0.97, 0.75), (0.86, 1.0), (-0.86, 1.0), (-0.97, 0.75), (-1.0, 0.0)], token))
        if soles:
            out.extend(kit.swept(p, side, up, [(-1.0, 0.0), (1.0, 0.0)], "gap", caps=False))
        for at, long, high in ((0.555, 0.085, 0.052), (0.415, 0.105, 0.062)):  # toe piece and heel piece
            c = np.array([x, y + way * (0.020 + high / 2), tail - at * length])
            out.extend(kit.cushion(c, (0.062, high, long), "plastic", 0.004, None if way > 0 else np.diag([1.0, -1.0, -1.0]), corner=0.014))
    return out


def ski_rack(b, shell, paint: str, bars, half: float, tail: float, pairs, rails: float = 0.0, token: str = "alloy") -> None:
    """Two bars of light metal across the roof, `half` to each side, on feet at the gutter or, `rails` metres over the roof, clamped to its rails; the skis lie in rubber
    jaws on them. `bars`: their z; `pairs`: (x, length, halves, token) each."""
    once = Faces()
    high = max(float(shell.lift("top", [(0.0, z)])[0][1]) for z in bars) + 0.085
    for z in bars:
        once.extend(kit.swept([(-half - 0.03, high, z), (half + 0.03, high, z)], (0, 0, 1), (0, 1, 0), [(0.024, -0.002), (0.018, 0.009), (-0.010, 0.012), (-0.026, 0.002), (-0.018, -0.008), (0.012, -0.010), (0.024, -0.002)], token))
        for side in (-1, 1):
            foot = shell.lift("top", [(half, z)])[0] * (side, 1, 1) + (0, rails, 0)
            top = np.array([side * half, high - 0.006, z])
            once.extend(kit.swept([foot - (0, 0.004, 0), top], (0, 0, 1), (side, 0, 0), [(0.036, -0.014), (0.036, 0.014), (-0.036, 0.014), (-0.036, -0.014), (0.036, -0.014)], "plastic"))
        for x, _, halves, _ in pairs:
            for y in (high + 0.016, high + 0.086):
                once.extend(kit.cushion((x, y, z), (2 * max(halves) + 0.05, 0.014, 0.042), "rubber", 0.003, corner=0.006))
            for side in (-1, 1):
                once.extend(kit.rod([(x + side * (max(halves) + 0.018), high, z), (x + side * (max(halves) + 0.018), high + 0.090, z)], 0.007, "plastic", 6))
    for x, length, halves, colour in pairs:
        once.extend(pair_of_skis(x, high + 0.051, tail, length, halves, colour))
    b.put(once, paint)
