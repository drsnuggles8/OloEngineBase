"""Cabins of the 1950s for people: the small gondola's and the cable car's, with what they hang from (#2147).

A cabin is a rounded rectangle in plan. Its wall is one skin that follows that outline: a lower part that curves in at the foot, posts, a header; what lies
between the posts is window, and a gap in the lower part is the door. One material (TrimRopeway) and its glass.

Frame of a carrier: the pivot is the haul rope (gondola) or the track rope (cable car) in the grip or the carriage, it travels towards -Z and hangs on -X,
the side away from the towers. The door is on -X as well, where the platform is. Conventions: Assets/Models/Lifts/README.md.
Photographs and what each one shows: Assets/Models/Lifts/Gondola/README.md and CableCar/README.md.
"""

from __future__ import annotations

import math

import bmesh

import kestrel_lift_kit as lift
import kestrel_machine_kit  # noqa: F401  (glass one sees through)
import kestrel_ropeway_sheets  # noqa: F401  (adds TrimRopeway)
from kestrel_art import SHEET_METRES, Builder, to_blender

RED, CREAM, BLUE, ALU, LINO, SLAT = (f"TrimRopeway:{n}" for n in ("cabRed", "cabCream", "cabBlue", "aluminium", "linoleum", "slat"))
GREEN, GREY, ZINC, STEEL, RUBBER = lift.GREEN, lift.GREY, lift.ZINC, lift.STEEL, lift.RUBBER
DARK = LINO
GLASS = "CarGlass"


class Outline:
    """A rounded rectangle, walked from the middle of its -X side towards +Z. A place on it is its distance along that walk; it may be negative."""

    def __init__(self, hx: float, hz: float, r: float, arc: int = 5):
        self.hx, self.hz, self.r = hx, hz, r
        points = [((-hx, 0.0), (-1.0, 0.0))]
        for cx, cz, a0 in ((-hx + r, hz - r, math.pi), (hx - r, hz - r, math.pi / 2), (hx - r, -hz + r, 0.0), (-hx + r, -hz + r, -math.pi / 2)):
            for k in range(arc + 1):
                a = a0 - math.pi / 2 * k / arc
                points.append(((cx + r * math.cos(a), cz + r * math.sin(a)), (math.cos(a), math.sin(a))))
        points.append(points[0])
        self.points, self.along = points, [0.0]
        for (p, _), (q, _) in zip(points, points[1:]):
            self.along.append(self.along[-1] + math.dist(p, q))
        self.length = self.along[-1]

    def at(self, s: float):
        s %= self.length
        for k in range(len(self.along) - 1):
            if s <= self.along[k + 1] + 1e-9:
                t = (s - self.along[k]) / max(1e-9, self.along[k + 1] - self.along[k])
                (p, n), (q, m) = self.points[k], self.points[k + 1]
                nx, nz = n[0] + (m[0] - n[0]) * t, n[1] + (m[1] - n[1]) * t
                d = math.hypot(nx, nz)
                return (p[0] + (q[0] - p[0]) * t, p[1] + (q[1] - p[1]) * t), (nx / d, nz / d)
        return self.points[-1]

    def walk(self, a: float, b: float):
        """(distance, point, normal) from a to b, with every corner point between them."""
        out = [a]
        for turn in range(-2, 3):
            out += [s + turn * self.length for s in self.along if a + 1e-4 < s + turn * self.length < b - 1e-4]
        return [(s, *self.at(s)) for s in sorted({round(s, 6) for s in out} | {b})]

    def side(self, name: str) -> float:
        """The distance of the middle of a side: 'door' (-X), 'back' (+Z), 'far' (+X), 'front' (-Z)."""
        near = {"door": (-self.hx, 0.0), "back": (0.0, self.hz), "far": (self.hx, 0.0), "front": (0.0, -self.hz)}[name]
        return min((k * self.length / 4000 for k in range(4000)), key=lambda s: math.dist(self.at(s)[0], near))


def skin(b: Builder, path, profile, materials, closed: bool = False, foot: float | None = None, tall: float | None = None):
    """A closed profile ((outwards, height), ...) swept along a walk. `materials` names one enamel per side of the profile. With `foot` and `tall` an enamel's
    strip spans that height, so its dirt lies at the foot of the whole wall and not at every joint."""
    rings = []
    for _, (x, z), (nx, nz) in path:
        rings.append([b.bm.verts.new(to_blender(b.world((x + nx * o, y, z + nz * o)))) for o, y in profile])
    if closed:
        rings.pop()
    n, faces = len(profile), []
    pairs = list(zip(rings, rings[1:] + rings[:1])) if closed else list(zip(rings, rings[1:]))
    for j, (one, two) in enumerate(pairs):
        s0, s1 = path[j][0], path[j + 1][0]
        for k in range(n):
            m = (k + 1) % n
            f = b.bm.faces.new([one[k], two[k], two[m], one[m]])
            name = materials[k] if not isinstance(materials, str) else materials
            b._paint([f], name)
            _, v0, _, v1 = b._band_rect(name)
            low, high = (foot, tall) if foot is not None else (min(y for _, y in profile), max(0.10, max(y for _, y in profile) - min(y for _, y in profile)))
            at = {}
            flat = abs(profile[k][1] - profile[m][1]) < 0.3 * abs(profile[k][0] - profile[m][0])
            for vert, s, q in ((one[k], s0, k), (two[k], s1, k), (two[m], s1, m), (one[m], s0, m)):
                o, y = profile[q]
                share = min(1.0, max(0.0, (y - low) / high)) if not flat else 0.5 + max(-0.4, min(0.4, o * 2))
                at[vert] = (s / SHEET_METRES, v0 + (v1 - v0) * share)
            b._set_uv(f, at)
            faces.append(f)
    if not closed:
        for ring, name in ((rings[0], materials if isinstance(materials, str) else materials[0]), (rings[-1], materials if isinstance(materials, str) else materials[0])):
            f = b.bm.faces.new(ring)
            b._paint([f], name)
            faces.append(f)
    bmesh.ops.recalc_face_normals(b.bm, faces=faces)
    return faces


def cap(b: Builder, plan: Outline, rings, material: str, top: str | None = None):
    """A closed lid or floor: `rings` of (outwards, height), the first and the last closed by a flat face."""
    loops = []
    for o, y in rings:
        inner = Outline(plan.hx + o, plan.hz + o, max(0.02, plan.r + o), arc=(len(plan.points) - 2) // 4 - 1)
        loops.append([b.bm.verts.new(to_blender(b.world((x, y, z)))) for (x, z), _ in inner.points[1:-1]])
    n, faces = len(loops[0]), []
    for one, two in zip(loops, loops[1:]):
        for k in range(n):
            m = (k + 1) % n
            faces.append(b.bm.faces.new([one[k], one[m], two[m], two[k]]))
    b._paint(faces, material)
    ends = [b.bm.faces.new(loops[0]), b.bm.faces.new(loops[-1])]
    b._paint(ends[:1], material)
    b._paint(ends[1:], top or material)
    bmesh.ops.recalc_face_normals(b.bm, faces=faces + ends)


def pane(b: Builder, plan: Outline, a: float, c: float, y0: float, y1: float, deep: float = 0.016, seal: str = LINO, bar: float | None = None):
    """A window on a straight side: glass in a rubber seal, `deep` behind the wall's face. `bar`: the height of a sliding upper light's rail."""
    (ax, az), n = plan.at(a)
    (cx, cz), _ = plan.at(c)
    at = lambda p, o: (p[0] + n[0] * o, p[1] + n[1] * o)  # noqa: E731
    tx, tz = (cx - ax) / math.dist((ax, az), (cx, cz)), (cz - az) / math.dist((ax, az), (cx, cz))
    glass = 0.004
    for o, turn in ((-deep, False), (-deep - glass, True)):
        (px, pz), (qx, qz) = at((ax, az), o), at((cx, cz), o)
        ring = [(px, y0, pz), (qx, y0, qz), (qx, y1, qz), (px, y1, pz)]
        # Seen from outside the walk runs from right to left or left to right, by the side: let the normal decide.
        f = b.poly(ring, GLASS)
        f.normal_update()
        want = to_blender(b.direction((n[0], 0, n[1]) if not turn else (-n[0], 0, -n[1])))
        if f.normal.dot(want) < 0:
            f.normal_flip()
    w = 0.013
    o = -deep + 0.004
    (px, pz), (qx, qz) = at((ax + tx * w / 2, az + tz * w / 2), o), at((cx - tx * w / 2, cz - tz * w / 2), o)
    up = (n[0], 0, n[1])
    for y in (y0 + w / 2, y1 - w / 2):
        b.beam((px - tx * w / 2, y, pz - tz * w / 2), (qx + tx * w / 2, y, qz + tz * w / 2), 0.024, w, seal, up=up)
    for x, z in ((px, pz), (qx, qz)):
        b.beam((x, y0 + w, z), (x, y1 - w, z), 0.024, w, seal, up=up)
    if bar is not None:
        b.beam((px, bar, pz), (qx, bar, qz), 0.020, 0.022, ALU, up=up)


def shell(b: Builder, plan: Outline, foot: float, floor: float, sill: float, head: float, eave: float, crown: float, low: str, high: str, roof: str, windows, doors, bars: bool = True, open_doors: float = 0.0, tuck: float = 0.075, thick: float = 0.034, belt: bool = True):
    """Floor, walls, windows, doors and roof. `windows` are (from, to) on the outline between sill and head; `doors` (from, to, hinge): a leaf that turns about
    its `from` (-1) or its `to` (+1) end by `open_doors` degrees."""
    t = thick
    tall = sill - foot
    # The lower wall, in one piece between the doors: it curves in under the floor.
    lower = [(-tuck, foot), (-0.030, foot + 0.030), (-0.008, foot + 0.085), (0.0, foot + 0.17), (0.0, sill), (-t, sill), (-t, foot + 0.17), (-tuck - 0.02, foot + 0.02)]
    inside = [low, low, low, low, ALU, CREAM, CREAM, low]
    gaps = sorted((d[0], d[1]) for d in doors)
    runs = [(gaps[k][1], gaps[k + 1][0]) for k in range(len(gaps) - 1)] + [(gaps[-1][1], gaps[0][0] + plan.length)]
    for a, c in runs:
        skin(b, plan.walk(a, c), lower, inside, foot=foot, tall=tall)
        if belt:  # a half-round aluminium strip under the windows, a rubber one where the cabin meets the platform
            skin(b, plan.walk(a + 0.004, c - 0.004), [(-0.002, sill - 0.045), (0.009, sill - 0.040), (0.009, sill - 0.022), (-0.002, sill - 0.017)], ALU)
            skin(b, plan.walk(a + 0.004, c - 0.004), [(-0.004, foot + 0.185), (0.022, foot + 0.195), (0.022, foot + 0.235), (-0.004, foot + 0.245)], LINO)
    # The upper wall: posts between windows and doors, and the header over all of them.
    holes = sorted([(w[0], w[1]) for w in windows] + gaps)
    posts = [(holes[k][1], holes[k + 1][0]) for k in range(len(holes) - 1)] + [(holes[-1][1], holes[0][0] + plan.length)]
    for a, c in posts:
        skin(b, plan.walk(a, c), [(0.0, sill), (0.0, head), (-t, head), (-t, sill)], [high, high, CREAM, CREAM], foot=sill - 0.1, tall=eave - sill + 0.1)
    skin(b, plan.walk(0.0, plan.length), [(0.0, head), (0.0, eave), (-t, eave), (-t, head)], [high, high, CREAM, CREAM], closed=True, foot=sill - 0.1, tall=eave - sill + 0.1)
    for a, c in windows:
        pane(b, plan, a, c, sill, head, bar=head - 0.20 * (head - sill) - 0.03 if bars else None)
    # The floor, and the roof with its gutter's edge.
    cap(b, plan, [(-tuck, foot + 0.012), (-t - 0.002, foot + 0.05), (-t - 0.002, floor)], DARK, LINO)
    cap(b, plan, [(-t * 0.5, eave - 0.012), (0.030, eave - 0.012), (0.036, eave + 0.004), (0.030, eave + 0.020), (0.0, eave + 0.034), (-0.10, eave + 0.45 * (crown - eave) + 0.02), (-0.24, eave + 0.82 * (crown - eave)), (-0.40, crown)], roof)
    for a, c, hinge in doors:
        leaf(b, plan, a, c, hinge, foot, sill, head, low, high, open_doors, t)


def leaf(b: Builder, plan: Outline, a: float, c: float, hinge: int, foot: float, sill: float, head: float, low: str, high: str, turn: float, t: float):
    """A door: panel, window, handle, hinges. It stands 5 mm proud of the wall in a gap one sees, and turns outwards about its edge."""
    (px, pz), n = plan.at(a if hinge < 0 else c)
    wide = c - a
    # In the leaf's frame +X runs from the hinge to the lock and +Z looks out.
    way = (plan.at(c)[0][0] - plan.at(a)[0][0], plan.at(c)[0][1] - plan.at(a)[0][1])
    d = math.hypot(*way) * (1 if hinge < 0 else -1)
    x = (way[0] / d, 0, way[1] / d)
    right = x[2] * n[0] - x[0] * n[1]  # x cross up, along the outward normal: +1 if the frame is right-handed with +Z outwards
    b.push_axes((px + n[0] * 0.006, 0.0, pz + n[1] * 0.006), (n[0], 0, n[1]), (0, 1, 0))  # +X outwards, +Z = X cross Y
    side = 1.0 if (n[0] * 0 + (n[1] * 0) + (x[0] * -n[1] + x[2] * n[0])) > 0 else -1.0
    b.push((0, 0, 0), side * turn)
    g = 0.006
    low_y, z0, z1 = foot + 0.055, side * g, side * (wide - g)
    if z0 > z1:
        z0, z1 = z1, z0
    mid, w = (z0 + z1) / 2, z1 - z0
    panel(b, (-t, low_y, z0), (0.0, sill - 0.004, z1), low, CREAM, foot, sill - foot)
    s = 0.052
    for z in (z0 + s / 2, z1 - s / 2):
        b.box((-t / 2, (sill + head) / 2, z), (t, head - sill - g, s), high, bevel=0.004)
    b.box((-t / 2, head - 0.036, mid), (t, 0.060, w - 2 * s), high, bevel=0.004)
    b.box((-t / 2, sill + 0.022, mid), (t, 0.052, w - 2 * s), high, bevel=0.004)
    y0, y1 = sill + 0.048, head - 0.066
    for q, turned in ((-0.013, False), (-0.017, True)):
        ring = [(q, y0, z0 + s), (q, y1, z0 + s), (q, y1, z1 - s), (q, y0, z1 - s)]
        b.poly(ring if turned else ring[::-1], GLASS)
    for z in (z0 + s + 0.006, z1 - s - 0.006):
        b.box((-0.012, (y0 + y1) / 2, z), (0.022, y1 - y0, 0.012), LINO)
    for y in (y0 + 0.006, y1 - 0.006):
        b.box((-0.012, y, mid), (0.022, 0.012, w - 2 * s - 0.024), LINO)
    lock = side * (wide - 0.075)
    b.box((0.004, sill - 0.13, lock), (0.012, 0.15, 0.040), ALU, bevel=0.003)
    b.tube((0.008, sill - 0.10, lock), (0.042, sill - 0.10, lock), 0.0085, ALU, sides=8)
    b.tube((0.040, sill - 0.10, lock + side * 0.012), (0.040, sill - 0.10, lock - side * 0.105), 0.0090, ALU, sides=8)
    for y in (foot + 0.24, sill - 0.10, head - 0.09):
        b.tube((0.006, y - 0.045, side * 0.004), (0.006, y + 0.045, side * 0.004), 0.0095, ALU, sides=8)
    b.box((0.006, foot + 0.215, mid), (0.032, 0.050, w), LINO, bevel=0.006)
    b.box((0.003, sill - 0.031, mid), (0.012, 0.023, w), ALU, bevel=0.003)
    b.pop()
    b.pop()
    return right


def panel(b: Builder, low, high, outside: str, inside: str, foot: float, tall: float):
    """A pressed sheet panel: its enamel takes the wall's own heights, so that the dirt runs on."""
    (x0, y0, z0), (x1, y1, z1) = low, high
    e = 0.005
    faces = b.box(((x0 + x1) / 2, (y0 + y1) / 2, (z0 + z1) / 2), (x1 - x0, y1 - y0, z1 - z0), outside, bevel=e)
    b._paint(faces[:1], inside)
    _, v0, _, v1 = b._band_rect(outside)
    f = faces[1]
    base = b.world((0, 0, 0))
    axis = b.direction((0, 0, 1))
    from kestrel_art import from_blender

    b._set_uv(f, {v: ((from_blender(v.co) - base).dot(axis) / SHEET_METRES + 0.31, v0 + (v1 - v0) * min(1.0, max(0.0, (from_blender(v.co).y - base.y - foot) / tall))) for v in f.verts})


def bench(b: Builder, x0: float, x1: float, z: float, facing: int, floor: float, deep: float = 0.36, high: float = 0.43, back: float = 0.36):
    """A slatted seat across the cabin with its back against the end wall; `facing` is the way the guests look along Z."""
    for k in range(4):
        zz = z + facing * (0.055 + (deep - 0.05) * k / 3)
        b.box(((x0 + x1) / 2, floor + high - 0.010 * math.sin(math.pi * k / 3), zz), (x1 - x0, 0.020, 0.074), SLAT, bevel=0.005)
    for k in range(3):
        b.box(((x0 + x1) / 2, floor + high + 0.10 + back * k / 3, z + facing * (0.012 + 0.012 * (2 - k))), (x1 - x0, 0.080, 0.018), SLAT, bevel=0.005)
    for x in (x0 + 0.06, x1 - 0.06):
        b.box((x, floor + high / 2 - 0.01, z + facing * (deep * 0.55)), (0.030, high - 0.02, 0.030), ALU)
        b.box((x, floor + high - 0.026, z + facing * (deep * 0.5)), (0.030, 0.014, deep), ALU)


def ski_holder(b: Builder, plan: Outline, a: float, c: float, y0: float, y1: float, reach: float = 0.115, cells: int = 4):
    """Where the skis stand outside while their owners sit: a sheet-iron shoe below, a tube with fingers above."""
    (ax, az), n = plan.at(a)
    (cx, cz), _ = plan.at(c)
    m = ((ax + cx) / 2, (az + cz) / 2)
    out = lambda p, o: (p[0] + n[0] * o, p[1] + n[1] * o)  # noqa: E731
    long = math.dist((ax, az), (cx, cz))
    yaw = math.degrees(math.atan2(n[0], n[1]))
    b.push((*(m[0] + n[0] * 0.0,), 0.0, m[1] + n[1] * 0.0), yaw)  # +Z outwards
    b.box((0, y0, reach / 2 + 0.018), (long, 0.012, reach), ALU, bevel=0.002)
    b.box((0, y0 + 0.065, reach + 0.018), (long, 0.13, 0.010), ALU, bevel=0.002)
    for x in (-long / 2 + 0.005, long / 2 - 0.005):
        b.box((x, y0 + 0.065, reach / 2 + 0.018), (0.010, 0.13, reach), ALU, bevel=0.002)
    b.pipe([(-long / 2, y1, -0.002), (-long / 2, y1, reach + 0.02), (long / 2, y1, reach + 0.02), (long / 2, y1, -0.002)], 0.0095, ALU, sides=8, bend=0.03, steps=2)
    for k in range(1, cells):
        x = -long / 2 + long * k / cells
        b.tube((x, y1, 0.004), (x, y1, reach + 0.02), 0.0060, LINO, sides=6)
    b.pop()
    return out


# --- the small gondola -----------------------------------------------------------------------------

ROOM = Outline(0.55, 0.75, 0.15)
FOOT = -2.85  # the cabin's lowest edge under the rope
FLOOR, SILL, HEAD, EAVE, CROWN = FOOT + 0.10, FOOT + 0.90, FOOT + 1.50, FOOT + 1.57, FOOT + 1.70
RAIL_OUT, RAIL_TOP = 0.175, 0.105  # where the grip's rollers run in a station: this far outside the rope, this far above it


def gondola(b: Builder, open_doors: float = 0.0):
    """Four seats, two and two face to face, skis outside beside the door: a square cabin on a hanger off to one side, as at Wasserfallen in 1956."""
    p = ROOM
    back, far, front = p.side("back"), p.side("far"), p.side("front")
    windows = [(back - 0.355, back + 0.355), (far - 0.555, far - 0.022), (far + 0.022, far + 0.555), (front - 0.355, front + 0.355)]
    shell(b, p, FOOT, FLOOR, SILL, HEAD, EAVE, CROWN, BLUE, CREAM, CREAM, windows, [(-0.235, 0.385, 1)], open_doors=open_doors)
    for sz in (-1, 1):
        bench(b, -0.50, 0.50, sz * 0.708, -sz, FLOOR)
    ski_holder(b, p, -0.585, -0.265, FOOT + 0.27, FOOT + 1.27)
    with b.push((p.hx, 0, 0), 90):  # number and load plate, on the side towards the tower and at both ends
        b.picture(-0.10, FOOT + 0.42, 0.20, 0.20, 0.006, 0.008, "TrimRopeway:cab7", CREAM, margin=0.004, chamfer=0.002)
    for yaw in (0, 180):
        with b.push((0, 0, 0), yaw):
            b.picture(-0.10, FOOT + 0.42, 0.20, 0.20, p.hz + 0.006, 0.008, "TrimRopeway:cab7", CREAM, margin=0.004, chamfer=0.002)
    with b.push((-p.hx, 0, 0), 270):
        b.picture(-0.52, FOOT + 1.535 - 0.022, 0.12, 0.052, 0.005, 0.006, "TrimRopeway:persons4", ALU, margin=0.002, chamfer=0.001)
    # The roof's frame: two channels across, and the hanger's feet on them.
    for sz in (-1, 1):
        b.section((-0.40, CROWN + 0.012, sz * 0.36), (0.40, CROWN + 0.012, sz * 0.36), lift.channel(0.050, 0.030, 0.005, flip=sz < 0), GREY)
        for x in (-0.37, 0.37):
            b.box((x, CROWN - 0.022, sz * 0.36), (0.05, 0.05, 0.05), GREY)
    out = -0.245
    node = (out, -0.50, 0.0)
    for sz in (-1, 1):
        b.pipe([(node[0], node[1] + 0.03, 0.0), (out - 0.01, -0.62, sz * 0.05), (out - 0.055, CROWN + 0.03, sz * 0.36)], 0.0155, GREEN, sides=8, bend=0.10, steps=2)
        b.tube((node[0] + 0.02, node[1] - 0.06, sz * 0.02), (0.33, CROWN + 0.03, sz * 0.36), 0.0135, GREEN, sides=8)
        for x in (out - 0.055, 0.33):
            b.box((x, CROWN + 0.030, sz * 0.36), (0.07, 0.014, 0.06), GREEN, bevel=0.002)
    b.lathe((node[0], node[1], 0), (0, 1, 0), [(0.0, -0.09), (0.030, -0.085), (0.036, -0.04), (0.036, 0.05), (0.028, 0.07), (0.0, 0.07)], GREEN, segments=12)
    b.pipe([(node[0], node[1] + 0.05, 0), (out, -0.035, 0), (-0.02, -0.035, 0)], 0.0200, GREEN, sides=10, bend=0.07, steps=3)
    detachable_grip(b, out)


def detachable_grip(b: Builder, out: float):
    """The grip the cabin's own weight keeps shut: jaws on the rope, a lever down to the hanger, and two rollers that lift it on the station's rail."""
    b.box((-0.006, -0.014, 0), (0.064, 0.082, 0.23), GREY, bevel=0.014)
    for sz in (-1, 1):
        b.beam((0, 0.0, sz * 0.105), (0, 0.004, sz * 0.205), 0.056, 0.044, GREY, bevel=0.011)
    b.box((-0.050, 0.030, 0), (0.030, 0.150, 0.16), GREY, bevel=0.010)
    b.box((0.032, -0.020, 0), (0.018, 0.050, 0.11), STEEL, bevel=0.004)
    y = RAIL_TOP + 0.056
    for sz in (-0.085, 0.085):
        b.tube((-0.040, y, sz), (-RAIL_OUT - 0.030, y, sz), 0.0120, STEEL, sides=8)
        b.lathe((-RAIL_OUT, y, sz), (1, 0, 0), [(0.0, -0.022), (0.040, -0.022), (0.056, -0.018), (0.056, 0.018), (0.062, 0.020), (0.062, 0.026), (0.040, 0.026), (0.0, 0.026)], [GREY, GREY, RUBBER, GREY, GREY, GREY, GREY], segments=16)
    b.beam((-0.055, 0.075, 0.0), (-0.115, -0.035, 0.0), 0.040, 0.022, STEEL, up=(0, 0, 1), bevel=0.004)  # the lever the weight pulls
    b.lathe((-0.052, 0.062, 0), (0, 0, 1), [(0.0, -0.10), (0.017, -0.10), (0.017, 0.10), (0.0, 0.10)], ZINC, segments=8)
