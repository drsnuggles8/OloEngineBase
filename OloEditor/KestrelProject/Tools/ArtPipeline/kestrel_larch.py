"""What a larch has and a spruce has not (#2166): needles in tufts on spurs along thin hanging twigs, four faces in a year, and a crown one looks through, so
that its branches must be real wood. No Blender: numpy and Pillow. The drawing and the stem are kestrel_needles' and kestrel_conifer's.

A spray is grown once and drawn once for each season: the needles green, golden or gone, snow on the wood or none. So the pictures of all seasons lie on
the same cards, and a tree changes with the year by changing one texture.
"""

from __future__ import annotations

import math
from dataclasses import dataclass, field

import numpy as np

import kestrel_conifer as tree
import kestrel_needles as needles
from kestrel_conifer import UP, Branch, Mesh, Patch, TreeShape, _unit, _uv, branch_path, trunk_axis

SEASONS = ("Green", "Gold", "Bare", "Snow")

# Linear albedo: (needles in the shade of others, needles in the open, this year's needles at a shoot's end)
NEEDLES = {
    "Green": ((0.046, 0.084, 0.018), (0.150, 0.238, 0.046), (0.235, 0.315, 0.075)),
    "Gold": ((0.500, 0.255, 0.015), (0.780, 0.515, 0.042), (0.800, 0.600, 0.075)),
}
STRAW, TWIG, WOOD, CONE = (0.225, 0.122, 0.062), (0.125, 0.074, 0.044), (0.090, 0.066, 0.049), (0.066, 0.036, 0.022)
SNOW = (0.80, 0.83, 0.88)


@dataclass
class Spray:
    """Strokes by what they are, in card space: x along the card, y across it, z towards the viewer (metres)."""

    parts: dict = field(default_factory=dict)

    def add(self, kind: str, a, b, width, tone, normal):
        a = np.asarray(a, np.float64).reshape(-1, 3)
        n = len(a)
        self.parts.setdefault(kind, []).append((a, np.asarray(b, np.float64).reshape(-1, 3), np.broadcast_to(np.asarray(width, np.float64), (n,)),
                                                np.broadcast_to(np.asarray(tone, np.float64), (n, np.asarray(tone).shape[-1] if np.ndim(tone) else 1)),
                                                np.broadcast_to(np.asarray(normal, np.float64), (n, 3))))

    def strokes(self, season: str) -> needles.Strokes:
        out = needles.Strokes()
        for a, b, width, tone, normal in self.parts.get("wood", []):
            out.add(a, b, width, tone, normal, 0)
        for a, b, width, tone, normal in self.parts.get("cone", []):
            out.add(a, b, width, tone, normal, 0)
        if season in NEEDLES:
            deep, open_, fresh = (np.array(c) for c in NEEDLES[season])
            for a, b, width, tone, normal in self.parts.get("needle", []):
                light, young, shade = tone[:, 0:1], tone[:, 1:2], tone[:, 2:3]
                color = deep * (1 - light) + open_ * light
                out.add(a, b, width, (color * (1 - young) + fresh * young) * shade, normal, 1)
        if season == "Snow":
            for a, b, width, tone, normal in self.parts.get("snow", []):
                out.add(a, b, width, np.array(SNOW) * tone, normal, 0)
        return out


def tufts(spray: Spray, points, radius: float, rng, *, wood=STRAW, every: float = 0.023, count=(20, 32), length: float = 0.027, start: float = 0.0, shoot: float = 0.0, cones: float = 0.0, snow: float = 0.0, deep: float = 0.0):
    """A twig with a spur every `every` metres and a tuft of needles on each; the last `shoot` of it is this year's, with single needles. `deep` 0..1: how far
    behind other twigs it hangs, and so in their shade."""
    points = np.asarray(points, np.float64)
    seg = np.diff(points, axis=0)
    run = np.linalg.norm(seg, axis=1)
    total = run.sum()
    taper = np.linspace(1.0, 0.5, len(seg))
    tone = np.asarray(wood) * rng.uniform(0.8, 1.2) * (1 - 0.45 * deep)
    spray.add("wood", points[:-1], points[1:], 2 * radius * taper, tone, (0, 0, 1))
    cumulative = np.concatenate([[0], np.cumsum(run)])

    def on(at):
        i = np.clip(np.searchsorted(cumulative, at, side="right") - 1, 0, len(seg) - 1)
        return points[i] + seg[i] * ((at - cumulative[i]) / np.maximum(run[i], 1e-9))[:, None], needles._unit(seg[i])

    if snow:  # it lies along the upper side of what is thick enough and nearly level
        level = np.abs(seg[:, 0]) / np.maximum(run, 1e-9)
        for i in range(len(seg)):
            if level[i] > 0.55 and rng.random() < snow:
                up = np.array([0, radius * 1.1 + 0.003, 0.012])
                cuts = np.linspace(0, 1, 5)
                a = points[i] + seg[i] * cuts[:-1, None] + up
                fat = 1.5 * radius * taper[i] + rng.uniform(0.004, 0.009) * (0.55 + rng.random(4))
                spray.add("snow", a, a + seg[i] * 0.29, fat, np.repeat(rng.uniform(0.90, 1.05, (4, 1)), 3, 1), (0, 0.7, 0.7))
    spurs = np.arange(start * total + every * rng.uniform(0.2, 0.8), total * (1 - shoot), every)
    lit = float(np.clip(rng.normal(1.0, 0.20), 0.55, 1.4)) * (1 - 0.42 * deep)  # strands differ, or a spray looks like felt
    if len(spurs):
        spurs = spurs + rng.normal(0, every * 0.18, len(spurs))
        base, along = on(np.clip(spurs, 0, total))
        # Each spur points another way round the twig.
        phi = np.cumsum(rng.uniform(1.9, 2.9, len(spurs)))
        helper = np.where(np.abs(along[:, 2:3]) < 0.9, [[0.0, 0.0, 1.0]], [[1.0, 0.0, 0.0]])
        side = needles._unit(np.cross(along, helper))
        lift = np.cross(side, along)
        out = side * np.cos(phi)[:, None] + lift * np.sin(phi)[:, None]
        knob = base + out * (radius + 0.0035)
        spray.add("wood", base, knob, 0.0044, np.asarray(TWIG) * 0.75, needles._unit(out + [0, 0, 0.6]))
        many = rng.integers(count[0], count[1], len(spurs))
        which = np.repeat(np.arange(len(spurs)), many)
        n = len(which)
        # A tuft is a little shuttlecock: its needles spread round the spur's own direction.
        axis = out[which]
        a = needles._unit(np.cross(axis, along[which]))
        b = np.cross(axis, a)
        turn, open_ = rng.uniform(0, math.tau, n), np.radians(rng.uniform(18, 84, n))
        d = axis * np.cos(open_)[:, None] + (a * np.cos(turn)[:, None] + b * np.sin(turn)[:, None]) * np.sin(open_)[:, None]
        size = length * rng.uniform(0.72, 1.18, n)[:, None]
        middle = knob[which] + d * size * 0.55
        tip = middle + needles._unit(d + [0, -0.22, 0]) * size * 0.45
        light = np.clip(0.50 + 0.55 * d[:, 2] + 0.18 * d[:, 1] + rng.normal(0, 0.14, n) - 0.55 * deep, 0, 1)
        tone = np.stack([light, np.clip(rng.normal(0.10, 0.12, n), 0, 1), lit * rng.uniform(0.82, 1.16, n)], -1)
        normal = needles._unit(d * 0.8 + [0, 0.1, 0.6])
        spray.add("needle", knob[which], middle, 0.00125, tone, normal)
        spray.add("needle", middle, tip, 0.00115, tone, normal)
        for k in np.nonzero(rng.random(len(spurs)) < cones)[0]:
            up = needles._unit(out[k] + [0, 0.9, 0.3])
            c = knob[k]
            for t0, t1, w in ((0.0, 0.008, 0.012), (0.006, 0.020, 0.019), (0.018, 0.027, 0.012)):
                spray.add("cone", c + up * t0, c + up * t1, w, np.asarray(CONE) * rng.uniform(0.8, 1.35), needles._unit(up + [0, 0, 0.8]))
    if shoot:
        n = int(total * shoot * 620)
        at = np.sort(rng.uniform(1 - shoot, 1, n)) * total
        base, along = on(at)
        phi = rng.uniform(0, math.tau, n)
        helper = np.where(np.abs(along[:, 2:3]) < 0.9, [[0.0, 0.0, 1.0]], [[1.0, 0.0, 0.0]])
        side = needles._unit(np.cross(along, helper))
        d = needles._unit(along * 0.85 + side * np.cos(phi)[:, None] + np.cross(side, along) * np.sin(phi)[:, None])
        tone = np.stack([np.clip(0.55 + 0.4 * d[:, 2], 0, 1), rng.uniform(0.5, 1.0, n), lit * rng.uniform(0.85, 1.15, n)], -1)
        spray.add("needle", base, base + d * (length * 0.80 * rng.uniform(0.7, 1.1, n))[:, None], 0.0012, tone, needles._unit(d + [0, 0, 0.6]))


def _at(line, f):
    n = len(line) - 1
    i = min(int(f * n), n - 1)
    return line[i] + (line[i + 1] - line[i]) * (f * n - i), needles._unit(line[i + 1] - line[i])


def _fringe(s: Spray, rng, line, drop: float, spacing: float, cones: float, thin: float, first: float = 0.02, deep: float = 0.0):
    """Long thin twigs falling from a line of wood, each with a few of its own."""
    length = np.linalg.norm(np.diff(line, axis=0), axis=1).sum()
    x = first * length + 0.01
    while x < length * 0.99:
        f = x / length
        start, _ = _at(line, f)
        reach = drop * (0.34 + 0.66 * math.sin(math.pi * min(0.18 + 0.70 * f, 1.0))) * rng.uniform(0.30, 1.05)
        if rng.random() > thin:
            ahead = rng.uniform(-0.15, 0.95)
            path = needles._curve(start, (ahead, -0.50, rng.uniform(-0.6, 0.6)), reach, rng, steps=8, bend=(-0.70 * ahead + rng.uniform(-0.1, 0.2), -1.10, 0), wobble=0.065)
            tufts(s, path, 0.0019, rng, shoot=rng.choice((0.0, 0.14, 0.24)), start=0.03, cones=cones, snow=0.10, deep=deep)
            for _ in range(rng.poisson(reach / 0.14)):
                way = (rng.choice((-1, 1)) * rng.uniform(0.4, 1.0), -0.7, rng.uniform(-0.4, 0.4))
                tufts(s, needles._curve(path[rng.integers(0, 7)], way, reach * rng.uniform(0.16, 0.45), rng, steps=5, bend=(0, -0.8, 0)), 0.0015, rng, shoot=0.2, cones=cones * 0.6, deep=deep)
        x += spacing * rng.uniform(0.5, 1.5)


def hanging(rng, length: float, drop: float, *, spacing: float = 0.062, thick: float = 0.017, cones: float = 0.030, thin: float = 0.0) -> Spray:
    """A side branch seen from beside it: its wood along the top, twigs falling from it like fringes, and behind and before it the fringes of its own side
    branches. x along the branch, y = 0 its line, -y down."""
    s = Spray()
    line = needles._curve((0, -0.012, 0), (1, 0.02, 0), length, rng, steps=14, bend=(0, 0.06, 0), wobble=0.045)
    line[:, 0] *= length / line[-1, 0]
    line[:, 1] = np.minimum(line[:, 1], -0.010) - 0.085 * np.sin(np.linspace(0, math.pi, len(line)))
    tufts(s, line, thick / 2, rng, wood=WOOD, every=0.034, start=0.25, shoot=0.06, cones=cones * 1.5, snow=0.9)
    _fringe(s, rng, line, drop, spacing, cones, thin, deep=0.25)
    for k in range(7):  # side branches that come towards the eye or go away from it, foreshortened
        f = 0.06 + 0.80 * (k + rng.uniform(0, 0.8)) / 7
        start, _ = _at(line, f)
        long = min(length * (0.34 - 0.18 * f), length * (0.985 - f)) * rng.uniform(0.7, 1.1)
        z = (1 if k % 2 else -1) * rng.uniform(0.5, 1.0)
        twig = needles._curve(start, (0.9, -0.12, z), long * 1.25, rng, steps=8, bend=(0.1, -0.25, 0), wobble=0.06)
        twig[:, 0] = np.minimum(twig[:, 0], length)
        tufts(s, twig, 0.0034, rng, wood=TWIG, every=0.030, start=0.1, shoot=0.10, cones=cones, snow=0.7, deep=0.0 if z > 0 else 0.7)
        _fringe(s, rng, twig, drop * rng.uniform(0.62, 0.95), spacing * 1.15, cones, thin, deep=0.0 if z > 0 else 0.55 + 0.45 * min(-z, 1.0))
    return s


def flat(rng, length: float, width: float, *, spacing: float = 0.055, full: float = 0.34, cones: float = 0.025, thin: float = 0.06) -> Spray:
    """A side branch seen from above: side twigs left and right, twigs on those, gaps between them."""
    s = Spray()
    line = needles._curve((0, 0, 0), (1, 0, 0), length, rng, steps=12, wobble=0.045)
    line[:, 1] -= np.linspace(0, line[-1, 1], len(line))
    line *= length / line[-1, 0]
    tufts(s, line, 0.0062, rng, wood=WOOD, every=0.030, start=0.14, shoot=0.10, cones=cones, snow=0.95)
    x, sign = 0.04 * length, 1
    while x < length * 0.98:
        f = x / length
        reach = min((f / full) ** 0.55 if f < full else ((1 - f) / (1 - full)) ** 0.7, 1.0)
        start, _ = _at(line, f)
        if rng.random() > thin:
            angle = math.radians(rng.uniform(40, 66)) * sign
            size = max(width / 2 * reach * rng.uniform(0.85, 1.45), 0.05) / math.sin(math.radians(58))
            path = needles._curve(start, (math.cos(angle), math.sin(angle), rng.uniform(-0.15, 0.12)), size, rng, steps=8, bend=(0.42, 0, -0.25), wobble=0.07)
            tufts(s, path, 0.0026, rng, wood=TWIG, shoot=rng.choice((0.0, 0.12, 0.2)), start=0.04, cones=cones, snow=0.60)
            t, way = 0.03, rng.choice((-1, 1))
            while t < size * 0.92:
                g = t / size
                p, d = _at(path, g)
                turn = way * rng.uniform(0.6, 1.05)
                long = (0.55 * size * (1 - g) + 0.03) * rng.uniform(0.4, 1.0)
                tufts(s, needles._curve(p, (d[0] * math.cos(turn) - d[1] * math.sin(turn), d[0] * math.sin(turn) + d[1] * math.cos(turn), (dz := rng.uniform(-0.5, 0.25))), long, rng, steps=5, bend=(0.15, 0, -0.2)), 0.0016, rng, shoot=0.18, cones=cones * 0.5, snow=0.3, deep=max(0.0, -1.4 * dz))
                t += rng.uniform(0.050, 0.115)
                way = -way
        x += spacing * rng.uniform(0.55, 1.4)
        sign = -sign
    return s


# --- the tree -----------------------------------------------------------------------------------


@dataclass(frozen=True)
class Habit:
    """How a larch wears its sprays. Lengths in metres."""

    spacing: float = 0.44  # between two side branches on one side of a limb
    reach: float = 0.36  # a side branch's length as a share of its limb's
    longest: float = 1.30
    shortest: float = 0.45
    drop: float = 1.0  # scale of the hanging twigs
    limb: float = 0.0115  # a limb's radius grows by this for each metre of its length
    crook: float = 0.05  # how crooked limbs are, as a share of their length
    hangs: float = 1.0  # share of side branches that have a hanging card
    flats: float = 0.75  # share of side branches that also have a card seen from above


def limb_path(shape: TreeShape, habit: Habit, branch: Branch, stations: int) -> np.ndarray:
    path = branch_path(shape, branch, stations)
    s = np.linspace(0, 1, stations)
    rng = np.random.default_rng([shape.seed, int(branch.pick * 1e9), 3])
    out = np.array([math.cos(branch.azimuth), 0, math.sin(branch.azimuth)])
    side = np.array([-out[2], 0, out[0]])
    p = rng.uniform(0, math.tau, 4)
    wave = habit.crook * branch.length * np.sin(math.pi * np.minimum(s * 1.3, 1)) ** 0.6
    path = path + np.outer(branch.length * rng.normal(0, 0.055) * s, UP)  # no two limbs of a tier lie in one plane
    path = path + np.outer(wave * (0.6 * np.sin(s * 7 + p[0]) + 0.4 * np.sin(s * 13 + p[1])), side) + np.outer(wave * 0.6 * np.sin(s * 9 + p[2]), UP)
    return path


def add_limb(mesh: Mesh, path, radius: float, strip: Patch, size: int, material: str, sides: int, end: float = 0.18):
    """A limb of real wood: a tapering tube with `sides` faces that closes in a point's breadth inside its last spray.
    The strip's two edges meet on the upper side: there lies the snow of the winter picture."""
    rows, n, along = [], len(path) - 1, 0.0
    for i, p in enumerate(path):
        d = _unit(path[min(i + 1, n)] - path[max(i - 1, 0)])
        side = _unit(np.cross(d, UP))
        lift = np.cross(side, d)
        r = radius * (1 - (1 - end) * (i / n) ** 0.8) * (1.35 if i == 0 else 1.0)
        along += np.linalg.norm(p - path[i - 1]) if i else 0
        row = []
        for k in range(sides + 1):
            a = k * math.tau / sides + math.pi / 2
            o = side * math.cos(a) + lift * math.sin(a)
            row.append(mesh.vertex(p + o * r, o, ((strip.x0 + 2 + (strip.x1 - strip.x0 - 4) * k / sides) / size, along / 4.0)))
        rows.append(row)
    for a, b in zip(rows, rows[1:]):
        for k in range(sides):
            mesh.quad(material, a[k], b[k], b[k + 1], a[k + 1])


def add_stem(mesh: Mesh, shape: TreeShape, strip: Patch, size: int, material: str, sides: int, rings: list[float], bark_metres: float, lobes: float = 0.24):
    """The stem. The strip goes once round one half and back round the other, so that bark on a stout tree is not drawn out sideways."""
    rng = np.random.default_rng(shape.seed + 77)
    phase, rows = rng.uniform(0, math.tau, 3), []
    for y in rings:
        c, r = trunk_axis(shape, max(y, 0)) + UP * min(y, 0), tree.trunk_radius(shape, max(y, 0))
        flare = lobes * math.exp(-max(y, 0) / 0.32)
        row = []
        for s in range(sides + 1):
            a = (s % sides) * math.tau / sides
            root = 1 + flare * (math.cos(5 * a + phase[0]) + 0.6 * math.cos(3 * a + phase[1])) + 0.035 * math.sin(2 * a + 1.3 * y + phase[2])
            d = np.array([math.cos(a), 0, math.sin(a)])
            there = 1 - abs(2 * s / sides - 1)
            row.append(mesh.vertex(c + d * r * root, d + UP * (0.05 + 0.5 * flare), ((strip.x0 + 2 + (strip.x1 - strip.x0 - 4) * there) / size, -y / bark_metres)))
        rows.append(row)
    for a, b in zip(rows, rows[1:]):
        for s in range(sides):
            mesh.quad(material, a[s], b[s], b[s + 1], a[s + 1])


def _hang_card(mesh: Mesh, start, direction, length: float, patch: Patch, size: int, material: str, center, drop: float, rng, segments: int = 2, rise: float = 0.0):
    """A side branch from beside: its line runs along `direction`, sags a little and lifts its end; the picture hangs straight down from it."""
    tall = patch.width * length / patch.length * drop
    side = _unit(np.cross(direction, UP))
    turn = rng.normal(0, 0.10)
    rows = []
    for i in range(segments + 1):
        t = i / segments
        p = start + direction * (length * t) + UP * (length * (-0.16 * math.sin(math.pi * t * 0.85) + rise * t * t))
        out = p - center
        out[1] = 0
        out = _unit(out) if np.linalg.norm(out) > 1e-6 else direction
        swing = side * (tall * (turn + 0.10 * math.sin(3 * t + turn * 40))) + direction * (tall * 0.05)
        face = side if np.dot(side, out) >= 0 else -side
        upper, lower = out * 0.80 + face * 0.18 + UP * 0.60, out * 0.95 + face * 0.20 + UP * 0.15
        rows.append((mesh.vertex(p + UP * tall * 0.035, upper, _uv(patch, size, t, 0.0)), mesh.vertex(p - UP * tall + swing, lower, _uv(patch, size, t, 1.0))))
    for a, b in zip(rows, rows[1:]):
        mesh.quad(material, a[0], a[1], b[1], b[0])


def _flat_card(mesh: Mesh, start, direction, length: float, patch: Patch, size: int, material: str, center, droop: float, roll: float, segments: int = 1, wide: float = 1.0):
    half = patch.width * length / patch.length / 2 * wide
    side = _unit(np.cross(direction, UP))
    rows, p = [], np.array(start, float)
    for k in range(segments + 1):
        pitch = math.radians(droop * (0.5 + k / segments) if segments > 1 else droop)
        d = _unit(direction * math.cos(pitch) - UP * math.sin(pitch))
        lift = np.cross(side, d)
        across = side * math.cos(roll) + lift * math.sin(roll)
        face = np.cross(across, d)
        face = face if face[1] >= 0 else -face
        out = p - center
        out[1] = 0
        out = _unit(out) if np.linalg.norm(out) > 1e-6 else direction
        normal = face * 0.35 + out * 0.70 + UP * 0.30
        t = k / segments
        rows.append([mesh.vertex(p + across * (u * half), normal + across * (0.35 * u), _uv(patch, size, t, 0.5 - u / 2)) for u in (-1.0, 1.0)])
        p = p + d * (length / segments)
    for a, b in zip(rows, rows[1:]):
        mesh.quad(material, a[0], b[0], b[1], a[1])


def dress(mesh: Mesh, shape: TreeShape, habit: Habit, branch: Branch, path, hangs, flats, tip: Patch, size: int, material: str, near: bool = True):
    """Side branches left and right along a limb, each hanging its fringe, and the limb's own end that rises."""
    rng = np.random.default_rng([shape.seed, int(branch.pick * 1e9), 7])
    center = trunk_axis(shape, branch.height)
    n = len(path) - 1

    def at(s):
        i = min(int(s * n), n - 1)
        return path[i] + (path[i + 1] - path[i]) * (s * n - i), _unit(path[i + 1] - path[i])

    L, low = branch.length, 1 - branch.level
    drop = habit.drop * (0.42 + 0.58 * low**0.7)
    count = max(1, round(L * 0.86 / (habit.spacing if near else habit.spacing * 2.6)))
    for sign in (-1, 1):
        for k in range(count):
            s = 0.14 + 0.80 * (k + rng.uniform(0.1, 0.9)) / count
            start, along = at(s)
            turn = math.radians(rng.uniform(34, 66)) * sign
            level = _unit(np.array([along[0], along[1] * 0.55, along[2]]))
            side = _unit(np.cross(level, UP))
            d = _unit(level * math.cos(turn) + side * math.sin(turn) + UP * rng.uniform(-0.12, 0.10))
            long = float(np.clip(habit.reach * L * (1.05 - 0.62 * s) * min(1.0, 0.55 + 1.9 * s), habit.shortest, habit.longest)) * rng.uniform(0.75, 1.20) * (1.0 if near else 1.45)
            droop = rng.random() < habit.hangs * (0.35 + 0.65 * low**0.5) or not habit.flats
            if droop:
                _hang_card(mesh, start, d, long, hangs[rng.integers(len(hangs))], size, material, center, drop * rng.uniform(0.8, 1.15), rng, 2 if near and long > 0.7 else 1, rise=0.10)
            if not droop or rng.random() < habit.flats:
                _flat_card(mesh, start, d, long * 0.95, flats[rng.integers(len(flats))], size, material, center, rng.uniform(4, 22) * (0.5 + low), rng.normal(0, 0.30), wide=1.0 if near else 1.25)
    # The fringe under the limb itself, and its end.
    pieces = max(1, round(L / 1.5)) if near else 1
    for k in range(pieces):
        s0 = 0.22 + 0.66 * k / pieces
        start, along = at(s0)
        long = min(0.70 * L / pieces, 1.5) * 1.15
        _hang_card(mesh, start, along, long, hangs[rng.integers(len(hangs))], size, material, center, drop * 0.85, rng, 1)
    start, along = at(0.80)
    _flat_card(mesh, start, along, max(0.30 * L, 0.40), tip, size, material, center, -4.0, rng.normal(0, 0.5))
    _hang_card(mesh, start, along, max(0.32 * L, 0.42), hangs[rng.integers(len(hangs))], size, material, center, drop * 0.8, rng, 1, rise=0.12)
