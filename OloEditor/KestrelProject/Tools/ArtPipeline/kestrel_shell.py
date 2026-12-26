"""Smooth body shells: car bodies now, bonnets, cabins and gondolas later (#2147 part 2).

A car's paint is a mirror, so its body may not be modelled from boxes with chamfers. Here a body is

1. a `Field`: a few `Solid`s, each drawn by its side view, plan and roundness, melted into each other. The surface is where
   the field is zero, and the field's gradient is the exact surface normal at any point;
2. curves on that surface: door gaps, window openings, wheel arches, the sill. A curve is drawn in a view (from the side, the
   front, above) and lifted onto the surface, so a door's outline is typed in as one would draw it on paper;
3. guides: lines along which the field has an edge (a pressed crest, a raised band round a wheel arch). Triangle edges follow
   them and the two sides keep their own normals, so a crease is crisp while the panels beside it stay smooth;
4. a `Shell`: triangles for every piece between the curves, small where the surface bends and large where it is flat, and a
   strip along each curve with its own cross-section (a panel gap, a window rubber, a rolled wheel arch).

Every corner carries the exact normal, which is why a body of 4,000 triangles reflects like a smooth one. Only the half with
x >= 0 is computed; `Faces.mirrored` adds the other. Coordinates are the engine's: metres, +Y up, the vehicle drives to +Z.

Needs numpy and Blender's Delaunay triangulation; everything is deterministic.
"""

from __future__ import annotations

import math
from dataclasses import dataclass, field as dataclass_field

import numpy as np


# --- curves of one variable ---------------------------------------------------------------------


class Spline:
    """A natural cubic spline through (x, y) points: curvature is continuous, which reflections show. Straight beyond its ends."""

    def __init__(self, *points):
        points = sorted(points)
        self.x = np.array([p[0] for p in points], float)
        self.y = np.array([p[1] for p in points], float)
        n = len(points)
        self.m = np.zeros(n)  # second derivatives
        if n > 2:
            h = np.diff(self.x)
            a = np.zeros((n, n))
            r = np.zeros(n)
            a[0, 0] = a[-1, -1] = 1
            for i in range(1, n - 1):
                a[i, i - 1], a[i, i], a[i, i + 1] = h[i - 1], 2 * (h[i - 1] + h[i]), h[i]
                r[i] = 6 * ((self.y[i + 1] - self.y[i]) / h[i] - (self.y[i] - self.y[i - 1]) / h[i - 1])
            self.m = np.linalg.solve(a, r)

    def __call__(self, x):
        x = np.asarray(x, float)
        if len(self.x) == 1:
            return np.full(x.shape, self.y[0])
        i = np.clip(np.searchsorted(self.x, x) - 1, 0, len(self.x) - 2)
        h = self.x[i + 1] - self.x[i]
        inside = np.clip(x, self.x[0], self.x[-1])
        a, b = (self.x[i + 1] - inside) / h, (inside - self.x[i]) / h
        y = a * self.y[i] + b * self.y[i + 1] + ((a**3 - a) * self.m[i] + (b**3 - b) * self.m[i + 1]) * h * h / 6
        slope = (self.y[i + 1] - self.y[i]) / h + ((1 - 3 * a * a) * self.m[i] + (3 * b * b - 1) * self.m[i + 1]) * h / 6
        return y + (x - inside) * slope


    def near(self, x, slack: float = 0.1):
        """The spline without its long straight ends: a windscreen's line is not to meet the rear window's far above the roof."""
        x = np.asarray(x, float)
        low, high = np.minimum(x - self.x[0], 0) / slack, np.maximum(x - self.x[-1], 0) / slack
        return self(np.clip(x, self.x[0], self.x[-1]) + slack * (np.tanh(low) + np.tanh(high)))


def flat(value: float) -> Spline:
    return Spline((0.0, value))


# --- solids and their union ---------------------------------------------------------------------


def at_least(value, floor: float, soft: float = 0.03):
    """The larger of the two without a kink. A solid's distance is its value over its slope, so a kink in any of its curves would
    be a jump in the distance and a crease in the paint."""
    return 0.5 * (value + floor + np.sqrt((value - floor) ** 2 + soft * soft))


@dataclass
class Solid:
    """A rounded body drawn by its views.

    Along the car (functions of z): `top` and `base` are its upper and lower outline from the side, `waist` the height where it
    is widest, `half` its half width there. By height (functions of y): `front` and `back` are where it ends, so a windscreen's
    rake or a nose's lean is a line here. `middle` is the z between them.

    The section is |x / half|^side + |height|^up (or ^down below the waist) + |length|^nose (or ^tail) = 1: an exponent of 2 is an
    ellipse, 4 a soft box. `taper` leans the sides in towards the top, `tuck` towards the base. `centre` moves the solid out
    sideways, both ways: a pair of wings. `blend` is how softly it melts into the solids before it, in metres.
    """

    top: Spline
    waist: Spline
    base: Spline
    half: Spline
    front: Spline
    back: Spline
    middle: float = 0.0
    side: float = 2.6
    up: float = 2.6
    down: float = 2.6
    nose: float = 4.0
    tail: float = 4.0
    taper: float = 0.0
    tuck: float = 0.0
    centre: float = 0.0
    blend: float = 0.05

    def raw(self, p: np.ndarray) -> np.ndarray:
        x, y, z = np.abs(np.abs(p[:, 0]) - self.centre), p[:, 1], p[:, 2]
        waist = self.waist.near(z)
        # Never thinner than a hand: a solid ends by its `front` and `back`. As a sheet it would seem close to everything beside it.
        above = np.maximum(y - waist, 0) / at_least(self.top.near(z) - waist, 0.10)
        below = np.maximum(waist - y, 0) / at_least(waist - self.base.near(z), 0.10)
        ahead = np.maximum(z - self.middle, 0) / at_least(self.front.near(y) - self.middle, 0.10)
        behind = np.maximum(self.middle - z, 0) / at_least(self.middle - self.back.near(y), 0.10)
        lean = 1 - self.taper * 1.35 * above**3 / (0.35 + above * above) - self.tuck * below**3
        half = at_least(self.half.near(z) * lean, 0.05, 0.02)
        total = (x / half) ** self.side + above**self.up + below**self.down + ahead**self.nose + behind**self.tail
        return np.maximum(total, 1e-9) ** 0.4 - 1.0

    def distance(self, p: np.ndarray) -> np.ndarray:
        n, e = len(p), 5e-4
        raw = self.raw((p[None] + _STAR[:, None] * e).reshape(-1, 3)).reshape(7, n)
        slope = sum((raw[2 * k + 1] - raw[2 * k + 2]) ** 2 for k in range(3)) / (2 * e) ** 2
        return raw[0] / np.maximum(np.sqrt(slope), 0.2)


# A point and its six neighbours along the axes, for differences in one call: many small calls are what takes the time.
_STAR = np.array([(0, 0, 0), (1, 0, 0), (-1, 0, 0), (0, 1, 0), (0, -1, 0), (0, 0, 1), (0, 0, -1)], float)


def _melt(a, b, k: float):
    """The smaller of two distances, rounded over `k` metres with continuous curvature."""
    h = np.maximum(k - np.abs(a - b), 0) / k
    return np.minimum(a, b) - h * h * h * k / 6


class Field:
    """A body: solids melted together, plus `features`: functions (points) -> metres outward, for swage lines, flares or lying snow."""

    def __init__(self, *solids: Solid, features=(), creases=(), reach: float = 2.0):
        """`creases` are features with an edge in them: each needs a `Shell.guide` along it. `reach`: how far from the chart's axis the
        body is looked for, looking back from there. All of it has to lie within: a bus's upper corner is 2.2 m away."""
        self.reach = reach
        self.solids, self.features, self.creases = solids, list(features), list(creases)

    def smooth(self) -> "Field":
        """The body without its creases: how far it bends between them, which is what decides the triangles' size."""
        return Field(*self.solids, features=self.features, reach=self.reach) if self.creases else self

    def __call__(self, p: np.ndarray) -> np.ndarray:
        p = np.atleast_2d(np.asarray(p, float))
        d = self.solids[0].distance(p)
        for s in self.solids[1:]:
            d = _melt(d, s.distance(p), s.blend)
        for f in (*self.features, *self.creases):
            d = d - f(p)
        return d

    def grown(self, *features) -> "Field":
        """The same body with more on it, or less: `lambda p: -0.03` is the surface 3 cm further in."""
        return Field(*self.solids, features=[*self.features, *[f if callable(f) else (lambda p, d=f: np.full(len(p), d)) for f in features]], creases=self.creases, reach=self.reach)

    def normal(self, p: np.ndarray, e: float = 1.5e-3) -> np.ndarray:
        p = np.atleast_2d(np.asarray(p, float))
        d = self((p[None] + _STAR[1:, None] * e).reshape(-1, 3)).reshape(6, len(p))
        g = np.stack([d[0] - d[1], d[2] - d[3], d[4] - d[5]], -1)
        g[np.abs(p[:, 0]) < 1e-7, 0] = 0.0  # on the middle plane the two halves share one normal
        return g / np.linalg.norm(g, axis=1, keepdims=True)

    def onto(self, p: np.ndarray, n: np.ndarray | None = None, times: int = 4) -> np.ndarray:
        """Points near the surface, moved onto it."""
        p = np.array(p, float)
        for _ in range(times):
            m = self.normal(p) if n is None else n
            p = p - m * self(p)[:, None]
        return p

    def trace(self, origin: np.ndarray, direction: np.ndarray, reach: float | None = None) -> np.ndarray:
        """The outermost surface point on each ray origin + t * direction, 0 <= t <= reach, looking back from its far end."""
        reach = reach or self.reach
        t = np.full(len(origin), reach)
        if reach == self.reach and (self(origin + direction * reach) < 0).any():
            raise ValueError(f"the body reaches further than {reach} m from the chart's axis: give its Field a longer `reach`")
        near, d_near = t.copy(), np.ones(len(origin))
        d_in = -np.ones(len(origin))
        found = np.zeros(len(origin), bool)
        active = np.arange(len(origin))
        for _ in range(300):
            d = self(origin[active] + direction[active] * t[active, None])
            hit = d <= 0
            found[active[hit]], d_in[active[hit]] = True, d[hit]
            active, d = active[~hit], d[~hit]
            if not len(active):
                break
            near[active], d_near[active] = t[active], d
            t[active] -= np.clip(d * 0.75, 0.0015, 0.25)
            active = active[t[active] > 0]
        if not found.all():
            bad = np.nonzero(~found)[0][0]
            raise ValueError(f"no surface on the ray from {origin[bad].round(3)} along {direction[bad].round(3)} ({(~found).sum()} rays miss)")
        low, high = t, near  # inside, outside
        for k in range(12):  # false position, with every third step a halving so that neither end gets stuck
            part = np.full(len(t), 0.5) if k % 3 == 2 else np.clip(d_in / np.minimum(d_in - d_near, -1e-12), 0.02, 0.98)
            mid = low + (high - low) * part
            d = self(origin + direction * mid[:, None])
            inside = d <= 0
            low, d_in = np.where(inside, mid, low), np.where(inside, d, d_in)
            high, d_near = np.where(inside, high, mid), np.where(inside, d_near, d)
        return origin + direction * np.where(np.abs(d_in) < np.abs(d_near), low, high)[:, None]


# --- faces with exact normals -------------------------------------------------------------------


@dataclass
class Faces:
    """Polygons with a position, a normal and a texture coordinate per corner, and a material name each."""

    points: list = dataclass_field(default_factory=list)
    normals: list = dataclass_field(default_factory=list)
    uvs: list = dataclass_field(default_factory=list)
    materials: list = dataclass_field(default_factory=list)

    def add(self, points, normals, uvs, material: str) -> None:
        points = np.asarray(points, float)
        keep = [k for k in range(len(points)) if np.linalg.norm(points[k] - points[k - 1]) > 2e-6]
        if len(keep) < 3:
            return
        self.points.append(points[keep])
        self.normals.append(np.asarray(normals, float)[keep])
        self.uvs.append(np.asarray(uvs, float)[keep])
        self.materials.append(material)

    def extend(self, other: "Faces") -> "Faces":
        self.points += other.points
        self.normals += other.normals
        self.uvs += other.uvs
        self.materials += other.materials
        return self

    def mirrored(self) -> "Faces":
        """The same faces with x turned over. Lettering must not go through here."""
        out, flip = Faces(), np.array([-1.0, 1.0, 1.0])
        for p, n, t, m in zip(self.points, self.normals, self.uvs, self.materials):
            out.points.append(p[::-1] * flip)
            out.normals.append(n[::-1] * flip)
            out.uvs.append(t[::-1])
            out.materials.append(m)
        return out

    def moved(self, offset=(0, 0, 0), turn: np.ndarray | None = None) -> "Faces":
        out = Faces()
        for p, n, t, m in zip(self.points, self.normals, self.uvs, self.materials):
            q, k = (p, n) if turn is None else (p @ turn.T, n @ turn.T)
            out.points.append(q + np.asarray(offset, float))
            out.normals.append(k)
            out.uvs.append(t)
            out.materials.append(m)
        return out

    def repainted(self, swap: dict[str, str]) -> "Faces":
        return Faces(self.points, self.normals, self.uvs, [swap.get(m, m) for m in self.materials])

    def triangles(self) -> int:
        return sum(len(p) - 2 for p in self.points)

    def grid(self, points, normals, uvs, material: str, close: bool = False) -> None:
        """A sheet of quads over arrays shaped (rows, columns, ...). `close` joins the last column to the first."""
        points, normals, uvs = (np.asarray(a, float) for a in (points, normals, uvs))
        rows, columns = points.shape[:2]
        for i in range(rows - 1):
            for k in range(columns if close else columns - 1):
                j = (k + 1) % columns
                at = [(i, k), (i, j), (i + 1, j), (i + 1, k)]
                p, n = [points[a] for a in at], [normals[a] for a in at]
                t = [uvs[i, k], uvs[i, k + 1], uvs[i + 1, k + 1], uvs[i + 1, k]] if close else [uvs[a] for a in at]
                face = np.cross(p[2] - p[0], p[3] - p[1])
                if face @ sum(n) < 0:
                    p, n, t = p[::-1], n[::-1], t[::-1]
                self.add(p, n, t, material)


# --- drawing on the surface ---------------------------------------------------------------------


def unit(v):
    v = np.asarray(v, float)
    return v / np.maximum(np.linalg.norm(v, axis=-1, keepdims=True), 1e-12)


def rounded(points, closed: bool = True, step: float = 0.006) -> np.ndarray:
    """A polygon drawn as corners (a, b) or (a, b, radius), its corners rounded, as a dense line of points."""
    corners = [(np.array(p[:2], float), p[2] if len(p) > 2 else 0.0) for p in points]
    n = len(corners)
    out = []
    for k, (c, r) in enumerate(corners):
        if (not closed and k in (0, n - 1)) or r <= 0:
            out.append(c)
            continue
        a, b = corners[k - 1][0], corners[(k + 1) % n][0]
        u, v = unit(a - c), unit(b - c)
        half = math.acos(float(np.clip(u @ v, -1, 1))) / 2
        if half > math.pi / 2 - 0.01:
            out.append(c)
            continue
        cut = min(r / math.tan(half), 0.49 * np.linalg.norm(a - c), 0.49 * np.linalg.norm(b - c))
        r = cut * math.tan(half)
        centre = c + unit(u + v) * (r / math.sin(half))
        p, q = c + u * cut - centre, c + v * cut - centre
        sweep = math.pi - 2 * half
        steps = max(3, math.ceil(r * sweep / step))
        for i in range(steps + 1):
            t = i / steps
            out.append(centre + (p * math.sin((1 - t) * sweep) + q * math.sin(t * sweep)) / math.sin(sweep))
    if closed:
        out.append(out[0])
    dense = [out[0]]
    for a, b in zip(out, out[1:]):
        k = max(1, math.ceil(np.linalg.norm(b - a) / step))
        dense += [a + (b - a) * (i + 1) / k for i in range(k)]
    return np.array(dense[:-1] if closed else dense)


def arc(centre, radius: float, start: float, stop: float, step: float = 0.006) -> list:
    """Points on a circle from `start` to `stop` degrees."""
    n = max(4, math.ceil(abs(math.radians(stop - start)) * radius / step))
    return [(centre[0] + radius * math.cos(math.radians(start + (stop - start) * k / n)), centre[1] + radius * math.sin(math.radians(start + (stop - start) * k / n))) for k in range(n + 1)]


def flowing(points, step: float = 0.006) -> np.ndarray:
    """A smooth open curve through points in any number of dimensions."""
    p = np.array(points, float)
    s = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(p, axis=0), axis=1))])
    lines = [Spline(*zip(s, p[:, k])) for k in range(p.shape[1])]
    t = np.linspace(0, s[-1], max(2, math.ceil(s[-1] / step)) + 1)
    return np.stack([f(t) for f in lines], -1)


@dataclass
class Leg:
    """One piece of a strip's cross-section, from one edge line to the next.

    `at` = (inward, out) metres from the curve at each end, `lean` = the normal there as (inward, out) parts.
    """

    a: tuple[float, float]
    b: tuple[float, float]
    material: str
    lean_a: tuple[float, float] | None = None
    lean_b: tuple[float, float] | None = None


@dataclass
class Curve:
    name: str
    points: np.ndarray  # on the surface
    normals: np.ndarray
    inward: np.ndarray  # in the surface, across the curve, to its inner side
    closed: bool
    legs: list
    outer: float  # where the outer piece ends, metres inward (negative: outside the curve)
    inner: float | None  # where the inner piece begins; None: there is none


class Shell:
    """The triangles of a body: pieces between curves, strips along them."""

    def __init__(self, field: Field, axis=(-1.0, 1.0), height: float = 0.5, radius: float = 0.55, chord: float = 0.0012, sizes=(0.03, 0.15), turn: float = 0.45, far: float = 2.6):
        """`axis`, `height`, `radius`: see `chart`. `chord`: how far a triangle may lie off the surface; `turn`: how far the normal may
        swing along one edge, in radians (a highlight breaks up over a triangle that bends further); `sizes`: the shortest and longest edge;
        `far`: no point of the body is further than this from its middle, for the views from the front and the rear."""
        self.field, self.z0, self.z1, self.height, self.radius = field, axis[0], axis[1], height, radius
        self.chord, self.sizes, self.turn, self.far = chord, sizes, turn, far
        self.curves: list[Curve] = []
        self.seeds: list[tuple[np.ndarray, str, float, bool]] = []
        self.guides: list[np.ndarray] = []
        self.focus: list[tuple] = []  # ((x, y, z), radius, size): no edge longer than `size` within `radius` of the place

    # A chart of the half body without a seam: a point is seen from the nearest point of an axis through the car, and its
    # direction, measured from the +X side, gives its place on the chart. The middle plane x = 0 is the chart's edge.
    def chart(self, p: np.ndarray) -> np.ndarray:
        p = np.atleast_2d(p)
        z = np.clip(p[:, 2], self.z0, self.z1)
        d = p - np.stack([np.zeros(len(p)), np.full(len(p), self.height), z], -1)
        around = np.hypot(d[:, 1], d[:, 2])
        angle = np.arctan2(around, np.maximum(d[:, 0], 0))
        k = self.radius * angle / np.maximum(around, 1e-12)
        return np.stack([z + k * d[:, 2], k * d[:, 1]], -1)

    def rays(self, c: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
        z = np.clip(c[:, 0], self.z0, self.z1)
        dz, dy = c[:, 0] - z, c[:, 1]
        m = np.hypot(dz, dy)
        angle = np.minimum(m / self.radius, math.pi / 2)
        cos = np.where(angle > math.pi / 2 - 1e-9, 0.0, np.cos(angle))
        k = np.sin(angle) / np.maximum(m, 1e-12)
        return np.stack([np.zeros(len(c)), np.full(len(c), self.height), z], -1), np.stack([cos, dy * k, dz * k], -1)

    def from_chart(self, c: np.ndarray) -> np.ndarray:
        return self.field.trace(*self.rays(np.atleast_2d(c)))

    def lift(self, view: str, ab) -> np.ndarray:
        """Points drawn in a view, on the surface. Views: side (z, y), front and rear (x, y), top (x, z), around (s, y) with s
        the way round the car at one height (z along the side, the middle plane at `ends`), near (x, y, z), a guess, and
        chart itself (see `chart`), for lines that keep their distance from others."""
        ab = np.atleast_2d(np.asarray(ab, float))
        n, zero = len(ab), np.zeros(len(ab))
        if view == "side":
            o, d = np.stack([zero, ab[:, 1], ab[:, 0]], -1), np.array([1.0, 0, 0])
        elif view == "front":
            o, d = np.stack([ab[:, 0], ab[:, 1], zero + min(0.0, self.z1)], -1), np.array([0, 0, 1.0])  # from inside the body, also where it lies all behind the origin
        elif view == "rear":
            o, d = np.stack([ab[:, 0], ab[:, 1], zero + max(0.0, self.z0)], -1), np.array([0, 0, -1.0])
        elif view == "top":
            o, d = np.stack([ab[:, 0], np.full(n, self.height), ab[:, 1]], -1), np.array([0, 1.0, 0])
        elif view == "around":
            z = np.clip(ab[:, 0], self.z0, self.z1)
            a = np.clip((ab[:, 0] - z) / self.radius, -math.pi / 2, math.pi / 2)
            cos = np.where(np.abs(a) > math.pi / 2 - 1e-9, 0.0, np.cos(a))
            o, d = np.stack([zero, ab[:, 1], z], -1), np.stack([cos, zero, np.sin(a)], -1)
        elif view == "near":
            return self.from_chart(self.chart(ab))
        elif view == "chart":
            return self.from_chart(ab)
        else:
            raise ValueError(view)
        return self.field.trace(o, np.broadcast_to(d, (n, 3)).copy(), self.far)

    @property
    def ends(self) -> tuple[float, float]:
        """The middle plane behind and in front, in the `around` view."""
        return self.z0 - self.radius * math.pi / 2, self.z1 + self.radius * math.pi / 2

    def around(self, p) -> float:
        """Where a point is in the `around` view."""
        z = min(max(p[2], self.z0), self.z1)
        return z + self.radius * math.atan2(p[2] - z, max(p[0], 0.0))

    def place(self, view: str, *at: float) -> tuple[np.ndarray, np.ndarray]:
        """One surface point and its normal, to fix a part to."""
        p = self.lift(view, [at])
        return p[0], self.field.normal(p)[0]

    # --- curves ---------------------------------------------------------------------------------
    def sampled(self, dense: np.ndarray, closed: bool, chord: float | None = None, longest: float | None = None) -> np.ndarray:
        """As few points of a dense line as keep it within `chord` of its curve."""
        chord, longest = chord or self.chord, longest or self.sizes[1]
        line = np.concatenate([dense, dense[:1]]) if closed else dense
        d = np.linalg.norm(np.diff(line, axis=0), axis=1)
        keep = np.concatenate([[True], d > 1e-7])
        line, d = line[keep], d[keep[1:]]
        s = np.concatenate([[0], np.cumsum(d)])
        t = np.linspace(0, s[-1], max(8, math.ceil(s[-1] / 0.004)) + 1)
        p = np.stack([np.interp(t, s, line[:, k]) for k in range(3)], -1)
        # Curvature over 2 cm, so that the dense line's own corners do not count.
        w = max(1, round(0.010 / (t[1] - t[0])))
        index = np.arange(len(t))
        if closed:
            m = len(t) - 1
            before, after = p[(index - w) % m], p[(index + w) % m]
        else:
            before, after = p[np.maximum(index - w, 0)], p[np.minimum(index + w, len(t) - 1)]
        turn = np.linalg.norm(unit(after - p) - unit(p - before), axis=1)
        if not closed:
            turn[:w], turn[-w:] = turn[min(w, len(turn) - 1)], turn[-w - 1]
        bend = turn / (w * (t[1] - t[0]))
        size = np.clip(np.sqrt(8 * chord / np.maximum(bend, 1e-6)), 0.012, longest)
        density = np.concatenate([[0], np.cumsum((t[1] - t[0]) * 0.5 * (1 / size[1:] + 1 / size[:-1]))])
        n = max(6 if closed else 1, math.ceil(density[-1] - 0.15))
        at = np.interp(np.linspace(0, density[-1], n + 1), density, t)
        out = np.stack([np.interp(at, t, p[:, k]) for k in range(3)], -1)
        return out[:-1] if closed else out

    def curve(self, name: str, dense: np.ndarray, legs, outer: float, inner: float | None = None, closed: bool = True, inside=None, chord: float | None = None, longest: float | None = None, cuts: bool = True) -> Curve:
        """Draw a curve on the surface. `inside` is a point (x, y, z) on its inner side. One that does not cut is a moulding: pass it to `strip`."""
        p = self.field.onto(self.sampled(dense, closed, chord, longest))
        on_plane = np.abs(p[:, 0]) < 2e-4
        p[on_plane, 0] = 0.0
        n = self.field.normal(p)
        if closed:
            before, after = np.roll(p, 1, 0), np.roll(p, -1, 0)
        else:
            before, after = np.concatenate([p[:1], p[:-1]]), np.concatenate([p[1:], p[-1:]])
        a, b = p - before, after - p
        if not closed:
            a[0], b[-1] = b[0], a[-1]
        a, b = unit(a), unit(b)
        t = unit(a + b)
        across = unit(np.cross(n, t))
        across[on_plane, 0] = 0.0
        across = unit(across)
        wide = 1 / np.clip(np.einsum("ij,ij->i", a, t), 0.5, 1)  # keep a strip's width round a corner
        centre = np.asarray(inside, float) if inside is not None else p.mean(0)
        votes = np.einsum("ij,ij->i", across, centre - p) * np.linalg.norm(b, axis=1)
        if votes.sum() < 0:
            across = -across
        curve = Curve(name, p, n, across * wide[:, None], closed, legs, outer, inner)
        if cuts:
            self.curves.append(curve)
        return curve

    def guide(self, dense: np.ndarray, clear: float = 0.010, chord: float | None = None, longest: float | None = None) -> None:
        """Let triangle edges follow this line, where the field itself has an edge. It may run across curves: it is cut at each,
        `clear` metres before its strip. Call it after all curves are drawn."""
        dense = self.field.onto(dense)
        far = np.full(len(dense), 9.0)
        for c in self.curves:
            for inward in {c.outer, c.inner if c.inner is not None else c.outer}:
                ring = self.edge(c, inward)
                a = ring if c.closed else ring[:-1]
                b = np.roll(ring, -1, 0) if c.closed else ring[1:]
                for q, r in zip(a, b):
                    along = np.clip(((dense - q) @ (r - q)) / max((r - q) @ (r - q), 1e-12), 0, 1)
                    far = np.minimum(far, np.linalg.norm(dense - q - along[:, None] * (r - q), axis=1))
        run: list[int] = []
        for k in [*range(len(dense)), None]:
            if k is not None and far[k] > clear:
                run.append(k)
                continue
            if len(run) > 3 and np.linalg.norm(np.diff(dense[run], axis=0), axis=1).sum() > 0.02:
                line = self.field.onto(self.sampled(dense[run], False, chord, longest))
                line[np.abs(line[:, 0]) < 2e-4, 0] = 0.0
                self.guides.append(line)
            run = []

    def edge(self, c: Curve, inward, out=0.0) -> np.ndarray:
        """The line `inward` metres beside a curve and `out` metres above the surface."""
        inward, out = np.broadcast_to(inward, len(c.points)), np.broadcast_to(out, len(c.points))
        p = c.points + c.inward * inward[:, None]
        if np.abs(inward).max() > 1e-9:
            p = self.field.onto(p, c.normals, 3)
        p[c.points[:, 0] == 0.0, 0] = 0.0
        return p + c.normals * out[:, None]

    def seed(self, view: str, at, material: str, offset: float = 0.0, inwards: bool = False) -> None:
        """Keep the piece that contains this point, `offset` metres off the surface; `inwards` turns it round (a lining)."""
        self.seeds.append((self.chart(self.lift(view, [at]))[0], material, offset, inwards))

    # --- meshing --------------------------------------------------------------------------------
    def _bend(self, p: np.ndarray, n: np.ndarray) -> np.ndarray:
        """The strongest curvature at each point, creases apart."""
        e, f = 0.012, self.field.smooth()
        helper = np.where(np.abs(n[:, 1:2]) < 0.9, np.array([[0, 1.0, 0]]), np.array([[1.0, 0, 0]]))
        u = unit(np.cross(n, helper))
        v = np.cross(n, u)
        worst = np.zeros(len(p))
        for d in (u, unit(u * 0.5 + v * 0.866), unit(u * 0.5 - v * 0.866)):
            worst = np.maximum(worst, np.linalg.norm(f.normal(p + d * e) - f.normal(p - d * e), axis=1) / (2 * e))
        return worst

    def _triangulate(self, points: np.ndarray, edges: np.ndarray, names=()):
        from mathutils import Vector
        from mathutils.geometry import delaunay_2d_cdt

        out, _, faces, origin, _, _ = delaunay_2d_cdt([Vector(p) for p in points], [tuple(int(i) for i in e) for e in edges], [], 0, 1e-7, True)
        if len(out) != len(points) or any(len(o) != 1 for o in origin):
            where = np.array([v[:] for v, o in zip(out, origin) if len(o) != 1])
            pairs = {}
            for v, q in zip(where, self.from_chart(where)):
                near = np.linalg.norm(points[: len(names)] - v, axis=1)
                pair = sorted(set(names), key=lambda name: (min(near[[k for k, n in enumerate(names) if n == name]]), name))[:2] if names else []
                pairs.setdefault(tuple(dict.fromkeys(pair)), [round(float(c), 2) for c in q])
            raise ValueError("curves cross or touch: " + "; ".join(f"{' and '.join(k)} near {v}" for k, v in pairs.items()))
        back = np.array([o[0] for o in origin])
        return back[np.array(faces, int)]

    @staticmethod
    def _regions(triangles: np.ndarray, walls: set) -> np.ndarray:
        """A number per triangle: triangles share it unless a wall runs between them."""
        beside: dict[tuple[int, int], list[int]] = {}
        for k, t in enumerate(triangles):
            for i in range(3):
                e = (int(t[i]), int(t[(i + 1) % 3]))
                beside.setdefault((min(e), max(e)), []).append(k)
        label = np.full(len(triangles), -1)
        count = 0
        for start in range(len(triangles)):
            if label[start] >= 0:
                continue
            label[start] = count
            stack = [start]
            while stack:
                k = stack.pop()
                for i in range(3):
                    e = (int(triangles[k][i]), int(triangles[k][(i + 1) % 3]))
                    e = (min(e), max(e))
                    if e in walls:
                        continue
                    for other in beside[e]:
                        if label[other] < 0:
                            label[other] = count
                            stack.append(other)
            count += 1
        return label

    @staticmethod
    def _within(points: np.ndarray, corners: np.ndarray, triangles: np.ndarray, slack: float = -1e-9) -> np.ndarray:
        """The triangle each point lies in, or -1."""
        a, b, c = (corners[triangles[:, k]] for k in range(3))
        area = (b[:, 0] - a[:, 0]) * (c[:, 1] - a[:, 1]) - (b[:, 1] - a[:, 1]) * (c[:, 0] - a[:, 0])
        out = np.full(len(points), -1)
        for first in range(0, len(points), 1500):
            x, y = (points[first : first + 1500, k][:, None] for k in range(2))
            u = ((b[:, 0] - x) * (c[:, 1] - y) - (b[:, 1] - y) * (c[:, 0] - x)) / area
            v = ((c[:, 0] - x) * (a[:, 1] - y) - (c[:, 1] - y) * (a[:, 0] - x)) / area
            low = np.minimum(np.minimum(u, v), 1 - u - v)
            best = np.argmax(low, axis=1)
            out[first : first + 1500] = np.where(low[np.arange(len(best)), best] >= slack, best, -1)
        return out

    def _sizes(self, inside) -> object:
        """The edge length each place wants, as a function of the chart: worked out on a coarse net, the smallest of its neighbours."""
        reach = self.radius * math.pi / 2
        g = 0.030
        us, vs = np.arange(self.z0 - reach - g, self.z1 + reach + 2 * g, g), np.arange(-reach - g, reach + 2 * g, g)
        net = np.stack(np.meshgrid(us, vs, indexing="ij"), -1).reshape(-1, 2)
        ok = np.hypot(net[:, 0] - np.clip(net[:, 0], self.z0, self.z1), net[:, 1]) < reach - 1e-6
        ok[ok] = inside(net[ok])
        p = self.from_chart(net[ok])
        bend = np.maximum(self._bend(p, self.field.normal(p)), 1e-6)
        want = np.full(len(net), np.inf)
        want[ok] = np.clip(np.minimum(np.sqrt(8 * self.chord / bend), self.turn / bend), *self.sizes)
        for at, radius, size in self.focus:
            want[ok] = np.minimum(want[ok], size + np.maximum(np.linalg.norm(p - np.asarray(at, float), axis=1) - radius, 0) * 0.5)
        want = want.reshape(len(us), len(vs))
        padded = np.pad(want, 1, constant_values=np.inf)
        least = np.min([padded[1 + i : padded.shape[0] - 1 + i, 1 + k : padded.shape[1] - 1 + k] for i in (-1, 0, 1) for k in (-1, 0, 1)], axis=0)
        least = np.where(np.isfinite(want), 0.5 * (want + least), least)
        least[~np.isfinite(least)] = self.sizes[1]

        def size(c):
            i = np.clip(np.round((c[:, 0] - us[0]) / g).astype(int), 0, len(us) - 1)
            k = np.clip(np.round((c[:, 1] - vs[0]) / g).astype(int), 0, len(vs) - 1)
            return least[i, k]

        return size

    def build(self, relax: int = 4) -> Faces:
        """Triangles for every seeded piece and every curve's strip."""
        rings, walls, names, at = [], [], [], 0
        lines = []
        for c in self.curves:
            sides = [self.edge(c, c.outer)] + ([self.edge(c, c.inner)] if c.inner is not None else [])
            if len(sides) == 2 and abs(c.inner - c.outer) < 1e-9:
                sides = sides[:1]
            for ring in sides:
                k = np.arange(len(ring)) + at
                walls += list(zip(k, k[1:])) + ([(k[-1], k[0])] if c.closed else [])
                rings.append(ring)
                names += [c.name] * len(ring)
                lines.append((ring, c.closed))
                at += len(ring)
        on_ring = at
        guides = []
        for ring in self.guides:
            k = np.arange(len(ring)) + at
            guides += list(zip(k, k[1:]))
            rings.append(ring)
            names += ["guide"] * len(ring)
            lines.append((ring, False))
            at += len(ring)
        edges = walls + guides
        fixed = np.concatenate(rings)
        fixed_chart = self.chart(fixed)

        # Candidates: a fine lattice over the chart, and a row along the middle plane, which is the chart's rim.
        pitch = self.sizes[0] * 0.8
        rim_radius = self.radius * math.pi / 2
        long = self.z1 - self.z0
        around = 2 * long + 2 * math.pi * rim_radius
        s = np.arange(0, around, pitch * 0.9)
        rim = np.zeros((len(s), 2))
        for k, d in enumerate(s):
            if d < long:
                rim[k] = (self.z0 + d, rim_radius)
            elif d < long + math.pi * rim_radius:
                a = math.pi / 2 - (d - long) / rim_radius
                rim[k] = (self.z1 + rim_radius * math.cos(a), rim_radius * math.sin(a))
            elif d < 2 * long + math.pi * rim_radius:
                rim[k] = (self.z1 - (d - long - math.pi * rim_radius), -rim_radius)
            else:
                a = -math.pi / 2 - (d - 2 * long - math.pi * rim_radius) / rim_radius
                rim[k] = (self.z0 + rim_radius * math.cos(a), rim_radius * math.sin(a))
        far = np.min(np.linalg.norm(rim[:, None] - fixed_chart[None], axis=2), axis=1)
        rim = rim[far > 0.004]

        corners = np.concatenate([fixed_chart, rim])
        rough = self._triangulate(corners, edges, names)
        wall_set = {(min(int(a), int(b)), max(int(a), int(b))) for a, b in walls}
        label = self._regions(rough, wall_set)
        seeds = np.array([s[0] for s in self.seeds])
        hit = self._within(seeds, corners, rough, -1e-6)
        if (hit < 0).any():
            raise ValueError(f"seed {int(np.argmin(hit))} is outside the body")
        wanted = {}
        for k, t in enumerate(hit):
            if label[t] in wanted:
                raise ValueError(f"seeds {wanted[label[t]]} and {k} ({self.seeds[k][1]}) are in one piece: a curve between them is open")
            wanted[int(label[t])] = k

        def inside(c):
            t = self._within(c, corners, rough)
            return np.array([k >= 0 and int(label[k]) in wanted for k in t], bool)

        size_at = self._sizes(inside)
        # One lattice per size class, each used only where that size is wanted: many small places, few large ones.
        lattice, level = [], 0
        while pitch * 2**level < self.sizes[1]:
            step = pitch * 2**level
            for j, v in enumerate(np.arange(-rim_radius, rim_radius, step * math.sqrt(3) / 2)):
                u = np.arange(self.z0 - rim_radius, self.z1 + rim_radius, step) + (step / 2 if j % 2 else 0)
                c = np.stack([u, np.full(len(u), v)], -1)
                want = size_at(c) * 0.8
                last = step * 2 >= self.sizes[1]
                lattice.append(c[((want >= step) | (level == 0)) & ((want < step * 2) | last)])
            level += 1
        lattice = np.concatenate(lattice)
        outside = np.hypot(lattice[:, 0] - np.clip(lattice[:, 0], self.z0, self.z1), lattice[:, 1]) > rim_radius - 0.35 * pitch
        lattice = lattice[~outside]
        at_triangle = self._within(lattice, corners, rough)
        piece = np.where(at_triangle >= 0, label[at_triangle], -1)
        keep = np.array([int(p) in wanted for p in piece])
        lattice, piece = lattice[keep], piece[keep]
        touching: dict[int, set] = {}
        for t, l in zip(rough, label):
            for i in t:
                touching.setdefault(int(i), set()).add(int(l))
        rim_piece = np.array([next(iter(touching[len(fixed_chart) + k])) if len(touching.get(len(fixed_chart) + k, ())) == 1 else -1 for k in range(len(rim))])
        keep = np.array([int(p) in wanted for p in rim_piece])
        rim, rim_piece = rim[keep], rim_piece[keep]

        chart = np.concatenate([rim, lattice])
        piece = np.concatenate([rim_piece, piece])
        p = self.from_chart(chart)
        p[: len(rim), 0] = 0.0
        size = size_at(chart)
        # The rim is an arc on the chart, and a long edge between two of its points would cut a piece off.
        size[: len(rim)] = np.minimum(size[: len(rim)], np.where(np.abs(rim[:, 1]) < rim_radius - 1e-6, 0.13, self.sizes[1]))
        # Clear of the strips: at least half an edge from every line.
        clear = np.full(len(p), 9.0)
        for ring, closed in lines:
            a = ring if closed else ring[:-1]
            b = np.roll(ring, -1, 0) if closed else ring[1:]
            for q, r in zip(a, b):
                along = np.clip(((p - q) @ (r - q)) / max((r - q) @ (r - q), 1e-12), 0, 1)
                clear = np.minimum(clear, np.linalg.norm(p - q - along[:, None] * (r - q), axis=1))
        # Smallest first, each where no other is nearer than its size. A grid of buckets finds the neighbours.
        order = np.lexsort((np.arange(len(p)), np.round(size, 3), np.arange(len(p)) >= len(rim)))
        chosen: list[int] = []
        box = self.sizes[1]
        cells: dict[tuple, list[int]] = {}
        where = np.floor(p / box).astype(int)
        spots, sizes, homes = p.tolist(), size.tolist(), [tuple(w) for w in where.tolist()]
        beside = [(i, j, k) for i in (-1, 0, 1) for j in (-1, 0, 1) for k in (-1, 0, 1)]
        for k in order.tolist():
            if clear[k] < 0.55 * sizes[k]:
                continue
            (x, y, z), own, (a, b, c) = spots[k], sizes[k], homes[k]
            free_here = True
            for i, j, l in beside:
                for m in cells.get((a + i, b + j, c + l), ()):
                    q = spots[m]
                    near = 0.49 * (sizes[m] + own)
                    if (q[0] - x) ** 2 + (q[1] - y) ** 2 + (q[2] - z) ** 2 < near * near and piece[m] == piece[k]:
                        free_here = False
                        break
                if not free_here:
                    break
            if free_here:
                chosen.append(k)
                cells.setdefault(homes[k], []).append(k)
        chosen = np.array(chosen, int)
        on_rim = chosen < len(rim)
        free = chart[chosen]
        for step in range(relax + 1):
            corners = np.concatenate([fixed_chart, free])
            triangles = self._triangulate(corners, edges, names)
            if step == relax:
                break
            total, weight = np.zeros((len(corners), 2)), np.zeros(len(corners))
            for i in range(3):
                np.add.at(total, triangles[:, i], corners[triangles[:, (i + 1) % 3]] + corners[triangles[:, (i + 2) % 3]])
                np.add.at(weight, triangles[:, i], 2)
            moved = total / np.maximum(weight, 1)[:, None]
            free = np.where(on_rim[:, None], free, 0.4 * free + 0.6 * moved[len(fixed_chart) :])
        label = self._regions(triangles, wall_set)
        hit = self._within(seeds, corners, triangles, -0.2)
        kept = [int(label[k]) if k >= 0 else None for k in hit]
        if None in kept or len(set(kept)) != len(kept):
            raise ValueError(f"seed {next(k for k, l in enumerate(kept) if l is None or kept.count(l) > 1)} lost its piece: put it further inside")
        p = np.concatenate([fixed, self.from_chart(free)]) if len(free) else fixed
        p[len(fixed) :][on_rim, 0] = 0.0
        n = self.field.normal(p)
        out = Faces()
        for k, (_, material, offset, inwards) in enumerate(self.seeds):
            q = p + n * offset
            mine = triangles[label == label[hit[k]]]
            # A corner on a guide has two normals: each triangle takes its own side's, read a little way into it.
            shade = n[mine].copy()
            creased = (mine >= on_ring) & (mine < len(fixed))
            if creased.any():
                f, c = np.nonzero(creased)
                centre = p[mine[f]].mean(1)
                step = centre - p[mine[f, c]]
                step *= np.minimum(1.0, 0.004 / np.maximum(np.linalg.norm(step, axis=1), 1e-9))[:, None]
                shade[f, c] = self.field.normal(p[mine[f, c]] + step, 6e-4)
            for t, m in zip(mine, shade):
                if np.cross(q[t[1]] - q[t[0]], q[t[2]] - q[t[0]]) @ n[t].sum(0) < 0:
                    t, m = t[::-1], m[::-1]
                if inwards:
                    t, m = t[::-1], -m[::-1]
                out.add(q[t], m, self.uv(material, q[t], n[t], corners[t]), material)
        for c in self.curves:
            out.extend(self.strip(c))
        return out

    def uv(self, material: str, p: np.ndarray, n: np.ndarray, chart: np.ndarray) -> np.ndarray:
        """Texture coordinates of a piece: replaced by whoever knows the materials."""
        return chart / 2.0

    def strip_uv(self, material: str, p: np.ndarray, n: np.ndarray, along: np.ndarray, across: np.ndarray) -> np.ndarray:
        """Texture coordinates in a strip; `along` in metres, `across` in metres from the leg's outer edge."""
        return np.stack([along / 2.0, across / 2.0], -1)

    def strip(self, c: Curve, size=1.0) -> Faces:
        """The cross-section `c.legs` swept along the curve, `size` times as large at each point (a moulding that tapers)."""
        out = Faces()
        lines: dict[tuple[float, float], np.ndarray] = {}

        def line(at):
            key = (round(at[0], 6), round(at[1], 6))
            if key not in lines:
                lines[key] = self.edge(c, at[0] * size, at[1] * size)
            return lines[key]

        side = unit(c.inward)
        s = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(np.concatenate([c.points, c.points[:1]]) if c.closed else c.points, axis=0), axis=1))])
        for leg in c.legs:
            a, b = line(leg.a), line(leg.b)
            step = np.array(leg.b) - np.array(leg.a)
            flat_lean = (-step[1], step[0])  # the leg's own normal, turned outwards or against the way in
            if flat_lean[1] < -1e-9 or (abs(flat_lean[1]) <= 1e-9 and flat_lean[0] > 0 and step[1] < 0):
                flat_lean = (-flat_lean[0], -flat_lean[1])
            na, nb = leg.lean_a or flat_lean, leg.lean_b or flat_lean
            wide = float(np.hypot(*step))
            m = len(c.points)
            for k in range(m if c.closed else m - 1):
                j = (k + 1) % m
                p = np.array([a[k], a[j], b[j], b[k]])
                normal = unit(np.array([side[k] * na[0] + c.normals[k] * na[1], side[j] * na[0] + c.normals[j] * na[1], side[j] * nb[0] + c.normals[j] * nb[1], side[k] * nb[0] + c.normals[k] * nb[1]]))
                t = self.strip_uv(leg.material, p, normal, np.array([s[k], s[k + 1], s[k + 1], s[k]]), np.array([0, 0, wide, wide]))
                if np.cross(p[2] - p[0], p[3] - p[1]) @ normal.sum(0) < 0:
                    p, normal, t = p[::-1], normal[::-1], t[::-1]
                out.add(p, normal, t, leg.material)
        return out
