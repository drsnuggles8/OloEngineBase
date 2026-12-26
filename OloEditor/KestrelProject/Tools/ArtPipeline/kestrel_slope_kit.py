"""Parts for whatever stands on or beside a piste: posts, plank fences, signs, rope and the snow on them (#2147 part 2).

The shared kits (kestrel_alpine_kit, kestrel_lift_kit, kestrel_ski_kit) are only read here; this file and
kestrel_station_kit.py hold the slopes' own parts. Conventions are the builder's: engine space, metres,
+Y up. Whatever stands on the ground reaches `PROP_FOUNDATION` below it, because the game levels nothing.
"""

from __future__ import annotations

import math
import random

import bmesh

import kestrel_slope_sheets  # noqa: F401  (adds the slopes' trim sheets)
from kestrel_alpine_kit import RIM, ROCK, SKIRT, SNOW, ripple, run_out, snow_bank  # noqa: F401  (snow_bank and run_out for the generators)
from kestrel_art import Builder, from_blender, to_blender
from kestrel_snow import smooth01, snow_cap, snow_disc, wild

BLUE, RED, BLACK, WHITE, YELLOW = (f"TrimSlope:{n}" for n in ("blue", "red", "black", "white", "yellow"))
POLE, LARCH, CANE, ROPE, IRON, ZINC = (f"TrimSlope:{n}" for n in ("pole", "larch", "cane", "rope", "iron", "zinc"))
PLANKS = ("TrimSlope:plank0", "TrimSlope:plank1")
PROP_FOUNDATION = 0.44  # the validator's limit for a prop is 0.45 m


def _turned_outwards(lathe):
    """Builder.lathe with a rule for which side of an open surface is its outside.

    Blender's own guess is right for closed shapes only: a milk can without a bottom came out inside out, which the engine draws as
    a hole. Here the outside is on the right of a profile that runs upwards along the axis, and on the left of one that runs down.
    It is a wrapper, so it holds for every generator that imports this kit, and belongs in the builder itself (#2147).
    """
    def turned(self, center, axis, profile, material, segments: int = 24):
        faces = lathe(self, center, axis, profile, material, segments)
        if math.dist(profile[0], profile[-1]) < 1e-6 or (profile[0][0] < 1e-6 and profile[-1][0] < 1e-6):
            return faces  # closed: the guess is right
        climb = sum((hc - ha) * (ra + rc) for (ra, ha), (rc, hc) in zip(profile, profile[1:]))
        way = 1.0 if climb >= 0 else -1.0
        c, n = self.world(center), self.direction(axis).normalized()
        for i, ((ra, ha), (rc, hc)) in enumerate(zip(profile, profile[1:])):
            for f in faces[i * segments:(i + 1) * segments]:
                f.normal_update()
                middle = from_blender(f.calc_center_median()) - c
                out = middle - n * middle.dot(n)
                out = out.normalized() if out.length > 1e-9 else out
                if from_blender(f.normal).dot(out * ((hc - ha) * way) - n * ((rc - ra) * way)) < 0:
                    f.normal_flip()
        return faces

    return turned


if not getattr(Builder.lathe, "outwards", False):
    Builder.lathe = _turned_outwards(Builder.lathe)
    Builder.lathe.outwards = True


def _turn_out(self, faces, inside) -> None:
    """Turn the faces of a closed `sheet` away from a point inside it."""
    middle = self.world(inside)
    seen = 0.0
    for f in faces:
        f.normal_update()
        seen += from_blender(f.normal).dot(from_blender(f.calc_center_median()) - middle) * f.calc_area()
    if seen < 0:
        for f in faces:
            f.normal_flip()


if not hasattr(Builder, "turn_out"):
    Builder.turn_out = _turn_out


def turned(center, yaw: float, x: float, z: float) -> tuple[float, float]:
    """(x, z) of a point given in a frame at `center` turned by `yaw` degrees about +Y."""
    a = math.radians(yaw)
    return center[0] + x * math.cos(a) + z * math.sin(a), center[1] - x * math.sin(a) + z * math.cos(a)


def round_post(b: Builder, x: float, z: float, top: float, radius: float = 0.055, below: float = PROP_FOUNDATION, ground: float = 0.0, lean=(0.0, 0.0), material: str = POLE, sides: int = 9):
    """A peeled pole driven into the ground: a little thicker at the foot, its head axed to a low cone."""
    lx, lz = lean
    foot = (x - lx * (below / max(top, 0.1)), ground - below, z - lz * (below / max(top, 0.1)))
    head = (x + lx, ground + top, z + lz)
    neck = tuple(h + (f - h) * (0.55 * radius / (top + below)) for h, f in zip(head, foot))
    b.tube(foot, neck, radius * 1.06, material, sides=sides, radius_b=radius * 0.93, caps=False)
    b.tube(neck, head, radius * 0.93, material, sides=sides, radius_b=radius * 0.62)


def log(b: Builder, a, c, radius: float, radius_c: float, material: str = POLE, sides: int = 18, seed: float = 1.0, step: float = 0.16, bow: float = 0.012, chamfer: float = 0.02, painted=None, cracks=()):
    """A peeled trunk from a to c as it grew: not quite straight, not quite round, a swelling where a branch sat, its edges axed off.
    `painted` is (from, to, material): a ring of paint, in metres from a. `cracks` are (angle in degrees, from, to): the long checks that open as
    a trunk dries, a finger's breadth deep."""
    p, q = b.world(a), b.world(c)
    axis = (q - p).normalized()
    u = axis.cross(b.direction((1, 0, 0)) if abs(axis.x) < 0.9 else b.direction((0, 0, 1))).normalized()
    v = axis.cross(u)
    length = (q - p).length
    n = max(3, round((length - 2 * chamfer) / step))
    at = [0.0, *[chamfer + (length - 2 * chamfer) * k / n for k in range(n + 1)], length]
    if painted:
        at = sorted([d for d in at if min(abs(d - painted[0]), abs(d - painted[1])) > 0.03] + list(painted[:2]))
    turns = [(math.tau * k / sides, -1, 0.0) for k in range(sides)]  # (angle, which crack, side of it)
    for c, (degrees, _, _) in enumerate(cracks):
        w = math.radians(degrees) % math.tau
        turns = [q for q in turns if q[1] >= 0 or abs((q[0] - w + math.pi) % math.tau - math.pi) > 0.17] + [(w, c, -0.040), (w, c, 0.0), (w, c, 0.040)]
    turns = sorted(turns, key=lambda q: (q[0] % math.tau + q[2]) % math.tau)
    sides = len(turns)
    knots = [(length * (0.10 + 0.86 * (0.5 + 0.69 * wild(k * 3.7, 1.0, seed + 8))), math.tau * (0.5 + 0.69 * wild(k * 5.1, 2.0, seed + 9))) for k in range(max(2, round(length / 0.55)))]
    rings = []
    for d in at:
        t = d / length
        r = radius + (radius_c - radius) * t
        end = 1.0 - (0.13 if d in (0.0, length) else 0.0)
        off = u * (bow * length * 0.5 * wild(d / 1.9, 1.0, seed)) + v * (bow * length * 0.5 * wild(d / 1.6, 5.0, seed))
        ring = []
        for w, c, aside in turns:
            g = 1 + 0.060 * wild(math.cos(w) * 0.8, d / 0.7 + math.sin(w), seed + 1)
            if c >= 0:  # a crack follows the grain: it wanders a little, and opens and closes gently
                _, low, high = cracks[c]
                open_ = smooth01((d - low) / 0.25) * smooth01((high - d) / 0.25)
                w += 0.16 * wild(d / 0.65, c * 3.0, seed + 6) + aside * open_
                g -= 0.017 / r * open_ if aside == 0.0 else 0.0
            for low, turn in knots:  # where a branch sat: a swelling as wide as a hand
                near = ((d - low) / 0.075) ** 2 + (((w - turn + math.pi) % math.tau - math.pi) * r / 0.050) ** 2
                g += 0.075 * math.exp(-near)
            ring.append(b.bm.verts.new(to_blender(p + axis * d + off + (u * math.cos(w) + v * math.sin(w)) * r * g * end)))
        rings.append(ring)
    faces = [b.bm.faces.new([m[k], m[(k + 1) % sides], o[(k + 1) % sides], o[k]]) for m, o in zip(rings, rings[1:]) for k in range(sides)]
    b._paint(faces, material, True)
    b._wrap(faces, rings, at, material, max(radius, radius_c))
    if painted:
        ring = [f for i, d in enumerate(at[:-1]) if painted[0] <= d < painted[1] for f in faces[i * sides:(i + 1) * sides]]
        first, last = at.index(painted[0]), at.index(painted[1])
        b._paint(ring, painted[2], True)
        b._wrap(ring, rings[first:last + 1], at[first:last + 1], painted[2], radius)
    ends = [b.bm.faces.new(list(reversed(rings[0]))), b.bm.faces.new(rings[-1])]
    b._paint(ends, material)
    bmesh.ops.recalc_face_normals(b.bm, faces=faces + ends)


def nail(b: Builder, at, normal, size: float = 0.007, material: str = IRON):
    """A forged nail head."""
    n = b.direction(normal).normalized()
    p = b.world(at)
    b._stack.append((b._stack[0][0], b._stack[0][1]))
    b.tube(p, p + n * 0.004, size, material, sides=5, radius_b=size * 0.7)
    b._stack.pop()


def plank_fence(b: Builder, points, rng: random.Random, rails=(0.42, 0.86), board: float = 0.15, height: float = 1.05, side: int = 1, radius: float = 0.058, below: float = PROP_FOUNDATION, snow: float = 0.0, planks=PLANKS, post: str = POLE, iron: str = IRON, step: float = 0.060):
    """Round posts with sawn planks nailed to one side of them, as beside every lift queue of the period.

    `points` are (x, z) or (x, z, ground); `side` is +1 for planks on the left of the way from point to point. A station
    passes TrimTimber's boards, so that it does not load a sheet for a few metres of fence. `step` is `snow_ridge`'s, coarser for a station with
    many fences; past 0.1 the caps on the posts get plainer too.
    """
    posts = [(p[0], p[1], p[2] if len(p) > 2 else 0.0) for p in points]
    heads = []
    for x, z, ground in posts:
        heads.append(height + rng.uniform(-0.04, 0.07))
        round_post(b, x, z, heads[-1], radius * rng.uniform(0.9, 1.1), below, ground, (rng.uniform(-0.02, 0.02), rng.uniform(-0.02, 0.02)), post)
    for k, ((xa, za, ya), (xc, zc, yc)) in enumerate(zip(posts, posts[1:])):
        dx, dz = xc - xa, zc - za
        length = math.hypot(dx, dz)
        nx, nz = dz / length * side, -dx / length * side
        for r, level in enumerate(rails):
            out = radius + 0.012
            over = 0.10 + rng.uniform(0.0, 0.10)
            ja, jc = rng.uniform(-0.03, 0.03), rng.uniform(-0.03, 0.03)
            ux, uz = dx / length * over, dz / length * over
            a = (xa + nx * out - ux, ya + level + ja, za + nz * out - uz)
            c = (xc + nx * out + ux, yc + level + jc, zc + nz * out + uz)
            if (k + r) % 2:  # planks lap at the posts: every other one lies outside its neighbour
                a, c = tuple(v + n * 0.024 for v, n in zip(a, (nx, 0, nz))), tuple(v + n * 0.024 for v, n in zip(c, (nx, 0, nz)))
            wide = board * rng.uniform(0.88, 1.10)
            b.beam(a, c, wide, 0.024, planks[(k + r) % len(planks)], up=(0, 1, 0), bevel=0.004)
            for t, y0 in ((over / (length + 2 * over), a), (1 - over / (length + 2 * over), c)):
                p = [a[i] + (c[i] - a[i]) * t for i in range(3)]
                for up in (-0.03, 0.03):
                    nail(b, (p[0] + nx * 0.012, p[1] + up, p[2] + nz * 0.012), (nx, 0, nz), material=iron)
            if snow > 0 and r == len(rails) - 1:
                snow_line(b, (a[0], a[1] + wide / 2, a[2]), (c[0], c[1] + wide / 2, c[2]), 0.044, snow, k + r, step=step)
    if snow > 0:
        for k, ((x, z, ground), head) in enumerate(zip(posts, heads)):
            snow_ball(b, x, ground + head, z, radius * 1.15, snow * 0.8, k, sides=14 if step < 0.1 else 9)


def sag(a, c, drop: float, n: int = 10):
    """Points of a hanging cable or rope from a to c, `drop` below the straight line at its middle."""
    return [tuple(p + (q - p) * k / n - (4 * drop * (k / n) * (1 - k / n) if i == 1 else 0.0) for i, (p, q) in enumerate(zip(a, c))) for k in range(n + 1)]


def hang(b: Builder, a, c, drop: float, radius: float, material: str, n: int = 10, sides: int = 6):
    b.pipe(sag(a, c, drop, n), radius, material, sides=sides, caps=False)


def pictured(b: Builder, outline, material: str, rect, smooth: bool = False):
    """A flat face of any outline that shows a cell of a sheet; `rect` (x0, y0, x1, y1) is the picture's place in the outline's first two axes."""
    from kestrel_art import to_blender

    u0, v0, u1, v1 = b._band_rect(material)
    x0, y0, x1, y1 = rect
    verts = [b.bm.verts.new(to_blender(b.world(p))) for p in outline]
    face = b.bm.faces.new(verts)
    b._paint([face], material, smooth)
    b._set_uv(face, {v: (u0 + (u1 - u0) * (p[0] - x0) / (x1 - x0), v0 + (v1 - v0) * (p[1] - y0) / (y1 - y0)) for v, p in zip(verts, outline)})
    return face


def arrow(b: Builder, x: float, y: float, picture: str, point: int = 1, length: float = 0.875, height: float = 0.1875, thick: float = 0.026, front: float = 0.0):
    """A finger board facing +Z, sawn to a point; `x` is its square end. TrimSigns paints the border along the point, so a
    picture made for a point on the right (`point` +1) or the left has to be used that way. Its back is bare board."""
    tip = 0.52 * height
    end, neck = x + point * length, x + point * (length - tip)
    rim = [(x, y), (neck, y), (end, y + height / 2), (neck, y + height), (x, y + height)]
    if point < 0:
        rim = rim[::-1]
    left = min(x, end)
    pictured(b, [(px, py, front) for px, py in rim], picture, (left, y, left + length, y + height))
    b.poly([(px, py, front - thick) for px, py in rim[::-1]], PLANKS[1])
    for (xa, ya), (xb, yb) in zip(rim, rim[1:] + rim[:1]):
        b.poly([(xa, ya, front - thick), (xb, yb, front - thick), (xb, yb, front), (xa, ya, front)], LARCH)


def disc(b: Builder, center, radius: float, picture: str, back: str | None = "TrimSigns:discBack", thick: float = 0.004, rim: str = IRON, segments: int = 24, dome: float = 0.05, plain: bool = False):
    """An enamelled disc facing +Z, domed by `dome` of its radius as pressed steel is; the picture fills it to the edge. `back` is
    a picture for its other side, `plain` gives that side the rim's material; without either it must not be seen."""
    cx, cy, z = center
    ring = lambda r, zz: [(cx + math.cos(math.tau * (k + 0.5) / segments) * r, cy + math.sin(math.tau * (k + 0.5) / segments) * r, zz) for k in range(segments)]  # noqa: E731
    rect = (cx - radius, cy - radius, cx + radius, cy + radius)
    outer, inner = ring(radius, z), ring(radius * 0.55, z + dome * radius)
    pictured(b, inner, picture, rect)
    for k in range(segments):
        j = (k + 1) % segments
        pictured(b, [outer[k], outer[j], inner[j], inner[k]], picture, rect)
        b.poly([(*outer[k][:2], z - thick), (*outer[j][:2], z - thick), outer[j], outer[k]], rim)
    if back:
        pictured(b, [(x, y, z - thick) for x, y, _ in outer[::-1]], back, rect)
    elif plain:
        b.poly([(x, y, z - thick) for x, y, _ in outer[::-1]], rim)


def flag(b: Builder, at, width: float, height: float, material: str, wave: float = 0.05, sagging: float = 0.12, seed: float = 1.0, nu: int = 7, nv: int = 4):
    """A cloth flag flying towards +X from its hoist at `at` (the upper corner), both sides drawn."""
    x0, y0, z0 = at

    def point(u: float, v: float, off: float = 0.0):
        swing = wave * u**0.8 * math.sin(6.5 * u + 1.1 * v + seed)
        return (x0 + width * u * (1 - 0.06 * u), y0 - height * v * (1 - 0.05 * u) - sagging * width * u**2 * (0.6 + 0.4 * v), z0 + swing + off)

    u0, v0, u1, v1 = b._band_rect(material)
    for side in (1, -1):
        b.sheet(lambda u, v, side=side: point(u, v, side * 0.0012), nu, nv, material, facing=(0, 0, side), uv=lambda u, v: (u0 + (u1 - u0) * u, v1 - (v1 - v0) * v))


def pennant(b: Builder, x: float, y: float, z: float, width: float, drop: float, material: str = "TrimSlope:flagRed", seed: float = 0.0, facing=(0, 0, 1)):
    """A rag tied on a line: a narrow triangle of cloth, both sides drawn."""
    fx, _, fz = facing
    ax, az = fz, -fx  # along the line
    s = 0.015 * math.sin(seed * 2.3)
    pts = [(x - ax * width / 2, y, z - az * width / 2), (x + fx * s, y - drop, z + fz * s), (x + ax * width / 2, y, z + az * width / 2)]
    for off, ring in ((0.001, pts), (-0.001, pts[::-1])):
        b.poly([(px + fx * off, py, pz + fz * off) for px, py, pz in ring], material)


def tied(b: Builder, x: float, y: float, z: float, radius: float, rope: float = 0.009, material: str = ROPE, turns: int = 2):
    """Turns of rope round a post."""
    for k in range(turns):
        b.torus((x, y + (k - (turns - 1) / 2) * rope * 2.0, z), (0.05 * (-1) ** k, 1, 0.04), radius + rope * 0.7, rope, material, segments=10, sides=5)


def stone(b: Builder, center, radius: float, seed: int, squash=(1.0, 0.65, 1.0)):
    """A field stone, as laid on a lid or thrown into a crate."""
    return b.rock(center, radius, ROCK, seed, squash=squash)


# --- snow -----------------------------------------------------------------------------------------


def snow_line(b: Builder, a, c, width: float, depth: float, seed: float, n: int = 6, step: float = 0.060):
    """The snow that stayed on a rail or a beam from a to c, `width` wide: kestrel_snow.snow_cap along any direction, sloping or not."""
    along = tuple(q - p for p, q in zip(a, c))
    length = math.dist(a, c)
    flat = math.hypot(along[0], along[2]) or 1e-6
    up = (-along[0] * along[1] / (flat * length), flat / length, -along[2] * along[1] / (flat * length))
    b.push_axes(a, tuple(v / length for v in along), up)
    if width < 0.10:
        snow_ridge(b, length, width, depth, seed, step)
    else:
        snow_cap(b, 0.0, length, -width / 2, width / 2, 0.0, depth, seed, n=n)
    b.pop()


def snow_ridge(b: Builder, length: float, width: float, depth: float, seed: float, step: float = 0.060):
    """What stays on a rail or a plate's edge: a low back that swells and shrinks along the way, runs out thin at its ends and is missing where it fell off."""
    across = [(-0.30, None), (-0.50, 0.20), (-0.36, 0.72), (-0.02, 1.0), (0.34, 0.80), (0.50, 0.24), (0.30, None)]
    count = max(6, min(48, math.ceil(length / step) + 2))
    deep = []
    for i in range(count + 1):
        d = length * i / count
        lie = 0.66 + 1.05 * wild(d / 0.50, 0.0, seed) + 0.40 * wild(d / 0.14, 3.0, seed)
        t = depth * min(1.25, 1.3 * lie * smooth01(d / 0.07) * smooth01((length - d) / 0.07))
        deep.append(t if t > 0.0015 else 0.0)

    def row(i: int):
        d, t = length * i / count, deep[i]
        out = []
        for c, share in across:
            if share is None or t == 0.0:  # a hair above the board: below its edge it would stand close behind a painted face
                out.append((d, 0.0006 + 0.0016 * abs(c), (0.7 if t == 0.0 else 1.0) * c * width))
                continue
            over = 0.14 * t * (1 + 2.2 * wild(d / 0.10, c * 9, seed + 1)) * (1 if c > 0 else -1) if abs(c) == 0.50 else 0.0
            out.append((d, max(0.0020, t * share * (1 + 0.22 * wild(d / 0.08, c * 5, seed + 2))), c * width + over))
        return [b.bm.verts.new(to_blender(b.world(q))) for q in out]

    faces, last = [], None
    for i in range(count):  # where nothing lies nothing is built
        if deep[i] == 0.0 and deep[i + 1] == 0.0:
            last = None
            continue
        near, far = last or row(i), row(i + 1)
        for k in range(len(across) - 1):
            f = b.bm.faces.new([near[k], far[k], far[k + 1], near[k + 1]])
            faces.append(f)
        last = far
    up = to_blender(b.direction((0, 1, 0)))
    for f in faces:
        f.normal_update()
    if sum(f.normal.dot(up) * f.calc_area() for f in faces) < 0:
        for f in faces:
            f.normal_flip()
    b._paint(faces, SNOW, True)


def snow_ball(b: Builder, x: float, y: float, z: float, radius: float, depth: float, seed: int, sides: int = 14):
    """What lies on a post's head: a crooked cap that hangs over on one side, about half as high as the post is wide."""
    snow_disc(b, x, y - 0.35 * radius, z, radius * 0.96, min(depth, 1.05 * radius) + 0.35 * radius, seed * 1.37 + x, over=0.26 * radius, sides=sides)


def snow_pad(b: Builder, x0: float, x1: float, z0: float, z1: float, y: float, depth: float, seed: float, tilt: float = 0.0, n: int = 6, over: float = 0.014):
    """Snow on a small lid or shelf."""
    snow_cap(b, x0, x1, z0, z1, y, depth, seed, tilt=tilt, n=n, over=over)


def snow_gable(b: Builder, x0: float, x1: float, z: float, half: float, ridge: float, slope: float, depth: float, seed: float, nx: int = 11, nz: int = 9):
    """Snow over a little gable roof (a notice board's, a shrine's): `half` wide each side of its ridge at height `ridge`, falling by `slope`."""
    x0, x1, half = x0 - 0.012, x1 + 0.012, half + 0.012

    def point(u: float, v: float):
        a, c = -math.cos(math.pi * u), -math.cos(math.pi * v)
        x, off = (x0 + x1) / 2 + a * (x1 - x0) / 2, c * half
        t = depth * math.sqrt(max(0.0, 1 - abs(a) ** 6)) * math.sqrt(max(0.0, 1 - abs(c) ** 4)) * (1 + 0.16 * ripple(x * 2.6, off * 4.0, seed))
        return (x, ridge - math.hypot(off, 0.02) * slope + 0.02 * slope + t - 0.004, z + off)

    b.sheet(point, nx, nz, SNOW, facing=(0, 1, 0), uv=lambda u, v: (seed * 0.37 + u * (x1 - x0) / 2.0, seed * 0.21 + v * (2.4 * half + 2 * depth) / 2.0))


def snow_mound(b: Builder, x: float, z: float, rx: float, rz: float, height: float, seed: float, below: float = PROP_FOUNDATION, rings: int = 11, sides: int = 26, reach: float = 1.30, hollow: float = 0.45):
    """What the wind leaves round something's foot: a low drift, higher on its lee side, a hollow at the wood, an uneven rim that runs
    out almost flat. Past the rim it goes on falling below the pivot's ground, about as steep as a black run: level snow hides that part, and on a slope
    the drift lies on the hill instead of standing out of it like a saucer."""
    heap = 0.60  # of the radius; the rest is skirt
    wide = reach * (rx + rz) / 2
    # Two rows as steep as a black run, then as steep as thrown snow holds, and never a wall: at a fence's downhill post the ground lies far below the pivot.
    drop = max(0.05, min(below, 0.43) - RIM - 0.184 * wide)  # in all no deeper than the thing's own foot
    rows = [0.0, *[heap * ((k + 1) / (rings - 3)) ** 0.90 for k in range(rings - 3)], 0.80, 1.0, 1.0 + drop / (1.15 * wide)]
    sunk = [0.0] * (rings - 3) + [RIM, RIM + 0.092 * wide, RIM + 0.184 * wide, RIM + 0.184 * wide + drop]
    lee = math.tau * (0.5 + 0.5 * wild(x * 1.3, z * 1.7, 3.0 + seed))

    def reach_at(a: float) -> float:
        c, s = math.cos(a), math.sin(a)
        return 1 + 0.34 * math.cos(a - lee) + 0.42 * wild(c * 1.2, s * 1.2, seed + 2) + 0.12 * wild(c * 4.0, s * 4.0, seed + 5)

    # The post stands in the middle of what is measured (a prop's pivot is its middle), however crooked the drift is: each half is scaled to its reach.
    rim = [(math.cos(math.tau * k / sides) * reach_at(math.tau * k / sides), math.sin(math.tau * k / sides) * reach_at(math.tau * k / sides)) for k in range(sides)]
    far = {(axis, way): max(way * p[axis] for p in rim) for axis in (0, 1) for way in (-1, 1)}

    def point(u: float, v: float):
        a = math.tau * u
        c, s = math.cos(a), math.sin(a)
        t = rows[round(v * rings)]
        side = math.cos(a - lee)
        wobble = reach_at(a)
        px, pz = c * wobble / far[0, 1 if c > 0 else -1], s * wobble / far[1, 1 if s > 0 else -1]
        q = t / heap
        shape = 0.55 * run_out(q) + 0.45 * run_out(min(1.0, q * 1.7))  # a small heap on a wide, flat run-out
        shape *= 1 - hollow * math.exp(-((t / 0.20) ** 2))
        up = 0.62 * height * shape * (1 + 0.75 * side * min(1.0, 3 * t) + 0.70 * wild(c * t * 2.6 + x, s * t * 2.6 + z, seed)) + 0.05 * height * wild(c * t * 9, s * t * 9, seed + 1) * run_out(q)
        up -= sunk[round(v * rings)]
        return (x + px * rx * t * reach, up, z + pz * rz * t * reach)

    b.sheet(point, sides, rings, SNOW, facing=(0, 1, 0))


def snow_heap(b: Builder, x: float, z: float, rx: float, rz: float, height: float, seed: float, yaw: float = 0.0, below: float = PROP_FOUNDATION, rings: int = 17, sides: int = 44):
    """Snow thrown up by shovels: broken blocks and hollows, no slope the same, its foot ragged. Lower and longer than one would draw it."""
    def point(u: float, v: float):
        a = math.tau * u
        t = v * 1.12
        c, s = math.cos(a), math.sin(a)
        ragged = 1 + 0.22 * wild(c * 1.5, s * 1.5, seed) + 0.16 * wild(c * 4.5, s * 4.5, seed + 1)
        px, pz = c * rx * t * ragged, s * rz * t * ragged
        lump = lambda size, k: 0.5 - abs(wild(px / size, pz / size, seed + k))  # noqa: E731  (ridged: edges where blocks broke)
        body = run_out(min(1.0, t)) ** 0.8 * (0.66 + 0.58 * wild(px / 0.50 + 3, pz / 0.50, seed + 2) + 0.10 * lump(0.40, 3) + 0.26 * wild(px / 0.23, pz / 0.23, seed + 4) + 0.09 * wild(px / 0.13, pz / 0.13, seed + 5))  # nothing finer than its cells: that would stand there as flat facets
        up = height * max(0.0, body) - 0.020 * min(1.0, t) ** 4
        if t > 1.0:
            up = -0.020 - (below - 0.020) * ((t - 1.0) / 0.12) ** 2
        return (px, up, pz)

    with b.push((x, 0, z), yaw):
        b.sheet(point, sides, rings, SNOW, facing=(0, 1, 0))


def snow_field(b: Builder, surface, height, nu: int, nv: int, sink: float = 0.007, material: str = SNOW):
    """Snow lying on something: `surface(u, v)` is (point, normal), `height(u, v)` how deep it lies there in metres. Where that is negative there is none:
    the sheet dips under the surface, so the outline is where the two meet and nobody cuts it out. Cells that are wholly below are not built."""
    grid = {}

    def vertex(i: int, j: int):
        if (i, j) not in grid:
            u, v = i / nu, j / nv
            (x, y, z), (nx, ny, nz) = surface(u, v)
            h = max(depth[i, j], -sink)
            grid[i, j] = b.bm.verts.new(to_blender(b.world((x + nx * h, y + ny * h, z + nz * h))))
        return grid[i, j]

    depth = {(i, j): height(i / nu, j / nv) for i in range(nu + 1) for j in range(nv + 1)}
    faces = []
    for j in range(nv):
        for i in range(nu):
            corners = [(i, j), (i + 1, j), (i + 1, j + 1), (i, j + 1)]
            if max(depth[c] for c in corners) <= 0:
                continue
            f = b.bm.faces.new([vertex(*c) for c in corners])
            f.normal_update()
            if from_blender(f.normal).dot(b.direction(surface((i + 0.5) / nu, (j + 0.5) / nv)[1])) < 0:
                f.normal_flip()
            faces.append(f)
    b._paint(faces, material, True)
    return faces


def snow_on(b: Builder, x0: float, x1: float, z0: float, z1: float, y: float, depth: float, seed: float, bare: float = 0.5, foot=lambda x, z: 0.0, cell: float = 0.040):
    """Blown snow on a level surface, in patches as the wind left them: `bare` is about the share left free, `foot(x, z)` in 0..1 says where it gathers."""
    nu, nv = max(4, round((x1 - x0) / cell)), max(4, round((z1 - z0) / cell))

    def height(u: float, v: float) -> float:
        x, z = x0 + (x1 - x0) * u, z0 + (z1 - z0) * v
        rim = min(1.0, min(x - x0, x1 - x, z - z0, z1 - z) / 0.05)
        lie = 0.5 + 0.95 * wild(x * 2.3 + seed, z * 1.5, seed) + 0.30 * wild(x * 7.0, z * 5.0, seed + 1) + 0.9 * foot(x, z) - bare
        return depth * (min(1.0, lie * 1.5) - 0.9 * (1 - rim)) + (0.10 * depth * wild(x * 17, z * 13, seed + 2) if lie > 0 else 0.0)

    return snow_field(b, lambda u, v: ((x0 + (x1 - x0) * u, y, z0 + (z1 - z0) * v), (0.0, 1.0, 0.0)), height, nu, nv)


def snow_lump(b: Builder, x: float, z: float, r: float, seed: float, sides: int = 10, rings: int = 5):
    """A lump that fell off a shovel: crumbled round, never a stone with flat faces."""
    def point(u: float, v: float):
        a, q = math.tau * u, math.pi * (0.02 + 0.80 * v)
        n = (math.sin(q) * math.cos(a), math.cos(q), math.sin(q) * math.sin(a))
        g = r * (1 + 0.42 * wild(n[0] * 1.1 + n[1] * 0.6, n[2] * 1.1 - n[1] * 0.6, seed) + 0.09 * wild(n[0] * 2.6 + n[1], n[2] * 2.6, seed + 1))
        return (x + n[0] * g * 1.1, 0.42 * r + n[1] * g * 0.75, z + n[2] * g)

    b.turn_out(b.sheet(point, sides, rings, SNOW), (x, 0.42 * r, z))


def snow_clods(b: Builder, rng: random.Random, x: float, z: float, spread: float, count: int, size: float):
    """Lumps where snow was thrown from a shovel or fell off a roof, the small ones farthest out."""
    for _ in range(count):
        a, d = rng.uniform(0, math.tau), spread * rng.random() ** 0.6
        snow_lump(b, x + math.cos(a) * d, z + math.sin(a) * d, size * (1.15 - 0.75 * d / spread) * rng.uniform(0.55, 1.1), rng.uniform(1, 90))
