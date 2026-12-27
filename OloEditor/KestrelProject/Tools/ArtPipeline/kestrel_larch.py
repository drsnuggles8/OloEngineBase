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
from kestrel_conifer import UP, Mesh, Patch, TreeShape, _unit, _uv, trunk_axis

SEASONS = ("Green", "Gold", "Bare", "Snow")

# Linear albedo: (needles in the shade of others, needles in the open, this year's needles at a shoot's end)
NEEDLES = {
    "Green": ((0.110, 0.180, 0.026), (0.275, 0.415, 0.062), (0.370, 0.490, 0.100)),
    "Gold": ((0.640, 0.285, 0.014), (0.880, 0.545, 0.040), (0.900, 0.660, 0.085)),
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

    def strokes(self, season: str, tint=(1.0, 1.0, 1.0)) -> needles.Strokes:
        """`tint` shifts the needles' colour: no two branches of a tree turn on the same day."""
        out = needles.Strokes()
        for a, b, width, tone, normal in self.parts.get("wood", []):
            out.add(a, b, width, tone, normal, 0)
        for a, b, width, tone, normal in self.parts.get("fine", []) if season not in NEEDLES else ():
            out.add(a, b, width, tone, normal, 0)
        for a, b, width, tone, normal in self.parts.get("cone", []):
            out.add(a, b, width, tone, normal, 0)
        if season in NEEDLES:
            deep, open_, fresh = (np.array(c) for c in NEEDLES[season])
            for a, b, width, tone, normal in self.parts.get("needle", []):
                light, young, shade = tone[:, 0:1], tone[:, 1:2], tone[:, 2:3]
                color = deep * (1 - light) + open_ * light
                out.add(a, b, width, np.minimum((color * (1 - young) + fresh * young) * shade * np.array(tint), 0.92), normal, 1)
        if season == "Snow":
            for a, b, width, tone, normal in self.parts.get("snow", []):
                out.add(a, b, width, np.array(SNOW) * tone, normal, 0)
        return out


def tufts(spray: Spray, points, radius: float, rng, *, wood=STRAW, every: float = 0.031, count=(17, 26), length: float = 0.034, start: float = 0.0, shoot: float = 0.0, cones: float = 0.0, snow: float = 0.0, deep: float = 0.0, bare: bool = False):
    """A twig with a spur every `every` metres and a tuft of needles on each; the last `shoot` of it is this year's, with single needles. `deep` 0..1: how far
    behind other twigs it hangs, and so in their shade. `bare`: drawn only in the pictures without needles; among needles nobody would see it."""
    points = np.asarray(points, np.float64)
    seg = np.diff(points, axis=0)
    run = np.linalg.norm(seg, axis=1)
    total = run.sum()
    taper = np.linspace(1.0, 0.5, len(seg))
    tone = np.asarray(wood) * rng.uniform(0.8, 1.2) * (1 - 0.45 * deep)
    spray.add("fine" if bare else "wood", points[:-1], points[1:], 2 * radius * taper, tone, (0, 0, 1))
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
        spray.add("fine" if bare else "wood", base, knob, 0.0044, np.asarray(TWIG) * 0.75, needles._unit(out + [0, 0, 0.6]))
        if bare:
            return
        many = rng.integers(count[0], count[1], len(spurs))
        which = np.repeat(np.arange(len(spurs)), many)
        n = len(which)
        # A tuft is a little shuttlecock: its needles spread round the spur's own direction.
        axis = out[which]
        a = needles._unit(np.cross(axis, along[which]))
        b = np.cross(axis, a)
        turn, open_ = rng.uniform(0, math.tau, n), np.radians(rng.uniform(30, 92, n))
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
            for _ in range(rng.poisson(reach / 0.075)):
                way = (rng.choice((-1, 1)) * rng.uniform(0.3, 1.0), rng.uniform(-0.9, 0.1), rng.uniform(-0.4, 0.4))
                tufts(s, needles._curve(path[rng.integers(0, 8)], way, reach * rng.uniform(0.18, 0.55), rng, steps=5, bend=(0, -0.7, 0)), 0.0015, rng, deep=deep, bare=True)
            for _ in range(rng.poisson(reach / 0.20)):
                way = (rng.choice((-1, 1)) * rng.uniform(0.4, 1.0), -0.7, rng.uniform(-0.4, 0.4))
                tufts(s, needles._curve(path[rng.integers(0, 7)], way, reach * rng.uniform(0.16, 0.45), rng, steps=5, bend=(0, -0.8, 0)), 0.0015, rng, shoot=0.2, cones=cones * 0.6, deep=deep)
        x += spacing * rng.uniform(0.5, 1.5)


RISE = 0.17  # metres: how far over its line a side branch's own shoots reach in the picture from beside


def beside(rng, length: float, drop: float, *, cones: float = 0.050, thin: float = 0.0) -> Spray:
    """A side branch seen from beside it. Shoots leave it in every direction: short ones up and ahead, long ones that fall like a curtain, others towards the eye
    or away from it. x along the branch, y = -RISE its line."""
    s = Spray()
    line = needles._curve((0, -RISE, 0), (1, 0.02, 0), length, rng, steps=14, bend=(0, 0.10, 0), wobble=0.05)
    line[:, 0] *= length / line[-1, 0]
    line[:, 1] = -RISE + (line[:, 1] + RISE) * 0.25 - 0.035 * np.sin(np.linspace(0, math.pi, len(line)))
    tufts(s, line, 0.0062, rng, wood=WOOD, every=0.030, start=0.10, shoot=0.08, cones=cones, snow=0.9)
    _fringe(s, rng, line, drop, 0.078, cones, thin, deep=0.10)
    x = 0.04
    while x < length * 0.97:  # up and ahead
        f = x / length
        start, _ = _at(line, f)
        if rng.random() > thin:
            reach = rng.uniform(0.07, 0.20) * (1.05 - 0.45 * f)
            z = rng.uniform(-0.7, 0.7)
            path = needles._curve(start, (rng.uniform(0.35, 1.1), rng.uniform(0.35, 1.0), z), reach, rng, steps=5, bend=(0.2, 0.1, 0), wobble=0.07)
            path[:, 1] = np.minimum(path[:, 1], -0.012)
            tufts(s, path, 0.0019, rng, shoot=rng.choice((0.15, 0.3)), cones=cones * 0.5, snow=0.4, deep=max(0.0, -z))
        x += rng.uniform(0.045, 0.130)
    for k in range(5):  # its own side branches, foreshortened
        f = 0.05 + 0.80 * (k + rng.uniform(0, 0.8)) / 5
        start, _ = _at(line, f)
        long = min(length * (0.34 - 0.18 * f), length * (0.96 - f) / 1.3) * rng.uniform(0.7, 1.0)
        z = (1 if k % 2 else -1) * rng.uniform(0.5, 1.0)
        twig = needles._curve(start, (0.9, rng.uniform(-0.35, 0.25), z), long * 1.25, rng, steps=8, bend=(0.1, -0.25, 0), wobble=0.06)
        twig[:, 0], twig[:, 1] = np.minimum(twig[:, 0], length), np.minimum(twig[:, 1], -0.02)
        away = 0.0 if z > 0 else 0.7
        tufts(s, twig, 0.0030, rng, wood=TWIG, every=0.030, start=0.1, shoot=0.10, cones=cones, snow=0.7, deep=away)
        _fringe(s, rng, twig, drop * rng.uniform(0.40, 0.75), 0.100, cones, thin, deep=away)
    return s


def around(rng, length: float, width: float, *, cones: float = 0.040, thin: float = 0.06, slender: bool = False) -> Spray:
    """A side branch in any plane through its own line: shoots left and right, pointing ahead, most of them single, their ends bent to the light. `slender`: the
    long bare shoot at a tree's top."""
    s = Spray()
    line = needles._curve((0, 0, 0), (1, 0, 0), length, rng, steps=12, wobble=0.02 if slender else 0.045)
    line[:, 1] -= np.linspace(0, line[-1, 1], len(line))
    line *= length / line[-1, 0]
    tufts(s, line, 0.0048 if slender else 0.0058, rng, wood=TWIG if slender else WOOD, every=0.030, start=0.05, shoot=0.22 if slender else 0.10, cones=cones, snow=0.95)
    x, sign = 0.03 * length, 1
    while x < length * 0.985:
        f = x / length
        start, _ = _at(line, f)
        reach = (0.44 * (1 - f) ** 0.9 if slender else min((f / 0.16) ** 0.5, 1.0) * (1 - 0.62 * f)) * width / 2
        if rng.random() > thin:
            angle = math.radians(rng.uniform(26, 62)) * sign
            size = max(reach * rng.uniform(0.55, 1.25), 0.045) / math.sin(math.radians(48))
            z = rng.uniform(-0.55, 0.55)
            path = needles._curve(start, (math.cos(angle), math.sin(angle), z), size, rng, steps=8, bend=(0.35, 0, -0.1), wobble=0.075)
            deep = max(0.0, -1.3 * z)
            tufts(s, path, 0.0021, rng, wood=TWIG, shoot=rng.choice((0.0, 0.14, 0.25)), start=0.03, cones=cones, snow=0.60, deep=deep)
            for _ in range(rng.poisson(size / 0.07)):
                p, d = _at(path, rng.uniform(0.0, 0.85))
                turn = rng.choice((-1, 1)) * rng.uniform(0.4, 1.1)
                tufts(s, needles._curve(p, (d[0] * math.cos(turn) - d[1] * math.sin(turn), d[0] * math.sin(turn) + d[1] * math.cos(turn), rng.uniform(-0.5, 0.4)), size * rng.uniform(0.2, 0.55), rng, steps=5), 0.0015, rng, deep=deep, bare=True)
            for _ in range(rng.poisson(size / 0.20)):
                p, d = _at(path, rng.uniform(0.05, 0.75))
                turn = rng.choice((-1, 1)) * rng.uniform(0.5, 1.0)
                tufts(s, needles._curve(p, (d[0] * math.cos(turn) - d[1] * math.sin(turn), d[0] * math.sin(turn) + d[1] * math.cos(turn), rng.uniform(-0.5, 0.4)), size * rng.uniform(0.2, 0.5), rng, steps=5, bend=(0.2, 0, 0)), 0.0016, rng, shoot=0.2, cones=cones * 0.5, snow=0.3, deep=deep)
        x += rng.uniform(0.040, 0.105) * (0.8 if slender else 1.0)
        sign = -sign
    return s


# --- the tree -----------------------------------------------------------------------------------


@dataclass(frozen=True)
class Habit:
    """How a larch wears its side branches. Lengths in metres."""

    spacing: float = 0.20  # from one side branch to the next along the wood
    longest: float = 1.25
    shortest: float = 0.45
    share: float = 0.42  # a side branch's length as a share of its limb's
    curtain: float = 1.0  # scale of what hangs
    beside: float = 1.0  # share of side branches with the card from beside
    around: float = 1.0  # and with one in another plane
    size: float = 1.0  # scale of the pictures: a young tree's twigs are shorter and finer


@dataclass
class Limb:
    """One piece of wood that carries side branches."""

    path: np.ndarray
    radius: float
    level: float  # 0 low in the crown .. 1 at its top
    first: float  # where along it the side branches begin
    key: int
    heavy: bool = False
    sparse: float = 1.0  # its side branches stand this many times farther apart

    @property
    def length(self) -> float:
        return float(np.linalg.norm(np.diff(self.path, axis=0), axis=1).sum())


def swing(rng, start, azimuth: float, length: float, leave: float, droop: float, rise: float, crook: float, stations: int = 11) -> np.ndarray:
    """A limb's line: it leaves at `leave` degrees over the level, sinks by `droop` in its middle, lifts its end by `rise`, and wanders."""
    s = np.linspace(0, 1, stations)
    p = rng.uniform(0, math.tau, 6)
    elevation = np.radians(leave * (1 - 0.75 * s) - droop * np.sin(math.pi * np.minimum(s * 1.15, 1)) + rise * s**2.4 + crook * 0.8 * (np.sin(5.0 * s + p[0]) + 0.7 * np.sin(11 * s + p[1])))
    elevation = np.where(elevation < -0.45, -0.45 + (elevation + 0.45) * 0.3, elevation)  # wood does not hang like twigs
    heading = azimuth + np.radians(crook * (np.sin(4.2 * s + p[2]) - math.sin(p[2]) + 0.7 * (np.sin(9.5 * s + p[3]) - math.sin(p[3]))))
    d = np.stack([np.cos(elevation) * np.cos(heading), np.sin(elevation), np.cos(elevation) * np.sin(heading)], -1)
    steps = (d[:-1] + d[1:]) / 2 * (length / (stations - 1))
    return np.concatenate([[np.asarray(start, float)], np.asarray(start, float) + np.cumsum(steps, 0)])


def old_tree(shape: TreeShape, twin: bool = True) -> tuple[list[Limb], np.ndarray | None]:
    """Few heavy limbs that bend, each with limbs of its own; thinner ones between them; gaps; and, if `twin`, a second leader.
    Returns the limbs and the leader's line."""
    rng = np.random.default_rng(shape.seed)
    H, R, out = shape.height, shape.crown_radius, []

    def crown(y):  # how far the crown reaches at a height: widest low down, round at the top
        t = np.clip((y / H - 0.06) / 0.94, 0, 1)
        return R * float(np.interp(t, (0.0, 0.16, 0.34, 0.55, 0.75, 0.90, 1.0), (0.80, 1.0, 0.96, 0.76, 0.50, 0.25, 0.05)))

    def heavy(start, azimuth, length, level, radius, leave, droop, rise, crook, many):
        key = int(rng.integers(1 << 30))
        path = swing(rng, start, azimuth, length, leave, droop, rise, crook)
        out.append(Limb(path, radius, level, 0.42 if length > 3 else 0.20, key, length > 2.4))
        for k in range(many):
            f = 0.24 + 0.62 * (k + rng.uniform(0.1, 0.9)) / many
            i = min(int(f * 10), 9)
            here = path[i] + (path[i + 1] - path[i]) * (f * 10 - i)
            along = _unit(path[i + 1] - path[i])
            turn = math.radians(rng.uniform(38, 78)) * (1 if (k + key) % 2 else -1)
            long = length * (1 - f) * rng.uniform(0.75, 1.15) + 0.35
            if long < 0.8:
                continue
            up = math.degrees(math.asin(np.clip(along[1], -1, 1)))
            sub = swing(rng, here, math.atan2(along[2], along[0]) + turn, long, up + rng.uniform(-14, 26), droop * 0.7, rise * 0.9, crook * 1.1, 7)
            out.append(Limb(sub, max(radius * (1 - 0.72 * f) * 0.62, 0.010), level, 0.10, int(rng.integers(1 << 30))))

    y, turn = shape.crown_base * H, rng.uniform(0, math.tau)
    while y < H * 0.955:
        level = (y / H - shape.crown_base) / (1 - shape.crown_base)
        turn += 2.39996 + rng.normal(0, 0.30)
        start = trunk_axis(shape, y)
        reach = crown(y + 0.04 * H) * rng.uniform(0.82, 1.10)
        big = rng.random() < 0.72
        if not big:
            reach *= rng.uniform(0.40, 0.70)
        leave = float(np.interp(level, (0, 0.35, 0.7, 1), (4, 20, 34, 44))) + rng.normal(0, 9)
        heavy(start, turn, reach * 1.10, level, 0.009 + 0.0125 * reach, leave, float(np.interp(level, (0, 0.5, 1), (30, 24, 10))) * rng.uniform(0.6, 1.3), rng.uniform(18, 46), 13 if big else 9, int(round(reach * 0.95)) if big else 1)
        y += float(np.interp(level, (0, 0.4, 1), (0.40, 0.29, 0.20))) * rng.uniform(0.45, 1.65)
    if not twin:
        return out, None
    # The second leader: it leaves the stem low, swings out and climbs beside it.
    foot = trunk_axis(shape, 0.36 * H)
    leader = swing(rng, foot, 0.7, 0.50 * H, 60, 0, 68, 5, 13)
    for k in range(17):
        f = 0.24 + 0.74 * k / 16
        i = min(int(f * 12), 11)
        here = leader[i] + (leader[i + 1] - leader[i]) * (f * 12 - i)
        reach = max(crown(here[1]) * 0.62 * rng.uniform(0.7, 1.1), 0.5)
        away = 0.7 + (k * 2.39996) % math.tau
        heavy(here, away, reach * (1.0 if math.cos(away - 0.7) > -0.3 else 0.6), f, 0.010 + 0.011 * reach, float(np.interp(f, (0.2, 1), (22, 55))) + rng.normal(0, 8), 18, rng.uniform(15, 40), 11, int(reach > 1.3) * 2)
    return out, leader


def slender_tree(shape: TreeShape, leader: float, step: float = 1.0, foot: float = 0.74, droop: float = 19.0, lone: int = 0) -> list[Limb]:
    """A slender cone of many thin branches at every angle: steep near the top, level in the middle, hanging and lifting their ends below. `leader`: how much of the
    top is a bare shoot. `step`: scale of the gaps between branches. `foot`: how long the lowest branches are, as a share of the longest.
    `lone`: thin living branches far apart on the stem below the crown."""
    rng = np.random.default_rng(shape.seed)
    H, out, y, turn = shape.height, [], shape.crown_base * shape.height, 0.0
    while y < H - 0.42 * leader:
        level = (y / H - shape.crown_base) / (1 - shape.crown_base)
        turn += 2.39996 + rng.normal(0, 0.25)
        down = max(H - leader * 0.62 - y, 0.0) / H
        reach = shape.crown_radius * min(1.0, (down / 0.74) ** shape.fullness) * float(np.interp(level, (0, 0.14, 1), (foot, 1, 1))) * rng.uniform(0.80, 1.12)
        leave = float(np.interp(level, (0, 0.35, 0.75, 1), (6, 18, 38, 60))) + rng.normal(0, 12)
        path = swing(rng, trunk_axis(shape, y), turn, max(reach, 0.16) * 1.12, leave, float(np.interp(level, (0, 0.6, 1), (droop, 14, 2))) * rng.uniform(0.6, 1.3), rng.uniform(22, 48), 8, 9)
        out.append(Limb(path, 0.0055 + 0.0068 * reach, level, 0.10, int(rng.integers(1 << 30))))
        y += float(np.interp(level, (0, 0.5, 1), (0.062, 0.050, 0.075))) * step * rng.uniform(0.5, 1.5)
    for k in range(lone):
        y = shape.crown_base * H * (0.42 + 0.56 * (k + rng.uniform(0.1, 0.9)) / lone)
        path = swing(rng, trunk_axis(shape, y), rng.uniform(0, math.tau), shape.crown_radius * rng.uniform(0.70, 1.05), rng.normal(0, 8), 18, rng.uniform(15, 40), 13, 9)
        out.append(Limb(path, 0.024, 0.0, 0.34, int(rng.integers(1 << 30)), sparse=4.5))
    return out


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


def _outwards(p, center, direction):
    out = p - center
    out[1] = 0
    return _unit(out) if np.linalg.norm(out) > 1e-6 else direction


def _on_ground(mesh: Mesh, rows):
    """Twigs that reach the ground lie on it; a hand's breadth lower, because a slope falls away."""
    for row in rows:
        for v in row:
            mesh.position[v][1] = max(mesh.position[v][1], -0.20)


def _beside_card(mesh: Mesh, start, direction, length: float, patch: Patch, size: int, material: str, center, curtain: float, rng, segments: int, big: float):
    """A side branch from beside, at its true size: a card shorter than the picture shows its outer end. It stands upright and hangs straight down."""
    side = _unit(np.cross(direction, UP))
    turn, rows = rng.normal(0, 0.16), []
    part = min(length / big / patch.length, 1.0)
    below = (patch.width - RISE) * curtain * big
    # Straight down from a level branch; on a steep one across it, or the picture would be squeezed into a dark clump.
    down = _unit(direction * (0.85 * direction[1]) - UP)
    for i in range(segments + 1):
        t = i / segments
        p = start + direction * (length * t) - UP * (0.05 * length * math.sin(math.pi * t))
        out = _outwards(p.copy(), center, direction)
        swing_ = side * (below * (turn + 0.12 * math.sin(3 * t + turn * 40))) + out * (below * 0.05)
        face = side if np.dot(side, out) >= 0 else -side
        rows.append((mesh.vertex(p - down * RISE * big - swing_ * 0.3, out * 0.75 + face * 0.20 + UP * 0.65, _uv(patch, size, 1 - part + part * t, 0.0)),
                     mesh.vertex(p + down * below + swing_, out * 0.95 + face * 0.22 + UP * 0.12, _uv(patch, size, 1 - part + part * t, 1.0))))
    _on_ground(mesh, rows)
    for a, b in zip(rows, rows[1:]):
        mesh.quad(material, a[0], a[1], b[1], b[0])


def _around_card(mesh: Mesh, start, direction, length: float, patch: Patch, size: int, material: str, center, roll: float, big: float):
    """The same branch in a plane turned by `roll` about its own line: 0 is level. Never near 0, or a crown becomes a set of shelves."""
    part, half = min(length / big / patch.length, 1.0), patch.width / 2 * big
    side = _unit(np.cross(direction, UP))
    lift = np.cross(side, direction)
    across = side * math.cos(roll) + lift * math.sin(roll)
    face = np.cross(across, direction)
    face = face if face[1] >= 0 else -face
    rows = []
    for t in (0.0, 1.0):
        p = start + direction * (length * t)
        normal = _outwards(p.copy(), center, direction) * 0.85 + face * 0.25 + UP * 0.35
        rows.append([mesh.vertex(p + across * (u * half), normal + across * (0.30 * u), _uv(patch, size, 1 - part + part * t, 0.5 - u / 2)) for u in (-1.0, 1.0)])
    _on_ground(mesh, rows)
    mesh.quad(material, rows[0][0], rows[1][0], rows[1][1], rows[0][1])


def dress(mesh: Mesh, shape: TreeShape, habit: Habit, limb: Limb, besides, arounds, size: int, material: str, near: bool = True):
    """Side branches all round a limb, thicker towards its end, each on one card from beside and one in another plane."""
    rng = np.random.default_rng([shape.seed, limb.key])
    n, L, low = len(limb.path) - 1, limb.length, 1 - limb.level
    big, spacing = (habit.size, habit.spacing) if near else (1.55 * habit.size, habit.spacing * 3.0)
    count = max(1, round(L * (1 - limb.first) / (spacing * (1.35 if limb.heavy else 1.0) * limb.sparse)))
    for k in range(count + 1):
        last = k == count
        s = 0.97 if last else limb.first + (0.98 - limb.first) * ((k + rng.uniform(0.1, 0.9)) / count) ** 0.85
        i = min(int(s * n), n - 1)
        start = limb.path[i] + (limb.path[i + 1] - limb.path[i]) * (s * n - i)
        along = _unit(limb.path[i + 1] - limb.path[i])
        side = _unit(np.cross(along, UP))
        lift = np.cross(side, along)
        phi = k * 2.39996 + rng.normal(0, 0.4)
        open_ = math.radians(rng.uniform(4, 14) if last else rng.uniform(40, 82) * (1.0 - 0.35 * s))
        d = _unit(along * math.cos(open_) + (side * math.cos(phi) + lift * (math.sin(phi) * 0.62)) * math.sin(open_) + UP * 0.05)
        long = float(np.clip(habit.share * L * (1.25 - 0.70 * s) + 0.12, habit.shortest * min(1.0, 0.35 + L / 1.2), habit.longest)) * rng.uniform(0.78, 1.18) * (1.0 if near else 1.55)
        long = min(long, besides[0].length * big)
        center = trunk_axis(shape, float(np.clip(start[1], 0, shape.height)))
        start = start - d * (0.10 * long if last else 0.0)
        if rng.random() < habit.beside:
            _beside_card(mesh, start, d, long, besides[rng.integers(len(besides))], size, material, center, habit.curtain * (0.40 + 0.75 * low**1.3) * rng.uniform(0.75, 1.15), rng, 2 if near and long > 0.95 else 1, big)
        if rng.random() < habit.around:
            _around_card(mesh, start, d, min(long * 0.92, arounds[0].length * big), arounds[rng.integers(len(arounds))], size, material, center, rng.choice((-1, 1)) * math.radians(rng.uniform(32, 75)), big)


def add_shoot(mesh: Mesh, shape: TreeShape, patch: Patch, size: int, material: str, length: float, sheets: int):
    """The long thin shoot at the top: upright sheets through the stem's end."""
    for k in range(sheets):
        a = k * math.pi / sheets + 0.4
        d, half, rows = np.array([math.cos(a), 0, math.sin(a)]), patch.width / 2 * length / patch.length, []
        for t in (0.0, 1.0):
            c = trunk_axis(shape, shape.height - length * (1 - t))
            rows.append([mesh.vertex(c + d * (u * half), d * (u * 0.7) + UP * 0.6 + np.array([-d[2], 0, d[0]]) * 0.3, _uv(patch, size, t, 0.5 - u / 2)) for u in (-1.0, 1.0)])
        mesh.quad(material, rows[0][0], rows[0][1], rows[1][1], rows[1][0])
