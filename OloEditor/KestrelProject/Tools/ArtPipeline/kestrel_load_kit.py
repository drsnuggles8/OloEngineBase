"""Things of wood, steel and sacking that are carried or stand about: boards, barrels, crates, milk churns, sacks (#2147 part 2).

Each stands on the origin, +Y up, as `Faces` on TrimVehicle's strips. Every board takes its own piece of grain from one running
list, so a generator that builds the same things in the same order gets the same file.
"""

from __future__ import annotations

import math

import numpy as np

import kestrel_vehicle_kit as kit
from kestrel_shell import Faces, unit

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
    _, v0, _, v1 = kit.rect(token)
    for k in (-2, -1):  # the two ends show the whole height of the strip, however wide the board is
        p = out.points[k] - a
        out.uvs[k] = np.stack([p @ side / 2, v0 + (v1 - v0) * (0.5 + 0.92 * np.clip(p @ up / width, -0.5, 0.5))], -1)
    if token == "wood":
        shift = next(SHIFTS)
        for uv in out.uvs:
            uv[:, 0] += shift
    return out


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


def stood(thing: Faces, x: float, y: float, z: float, yaw: float = 0.0) -> Faces:
    """`thing` moved to a place and turned about its upright by `yaw` degrees."""
    a = math.radians(yaw)
    return thing.moved((x, y, z), np.array([[math.cos(a), 0, math.sin(a)], [0, 1, 0], [-math.sin(a), 0, math.cos(a)]]))


def chain(path, out, pitch: float = 0.040, wide: float = 0.026, thick: float = 0.0085, token: str = "steel") -> Faces:
    """A chain along a line, every second link on edge. `out`: what is up for the flat ones, one for all or one per point."""
    path = np.asarray(path, float)
    up = np.broadcast_to(np.asarray(out, float), path.shape)
    s = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(path, axis=0), axis=1))])
    count = max(2, round(s[-1] / pitch))
    at = np.linspace(0, s[-1], count + 1)
    p = np.stack([np.interp(at, s, path[:, k]) for k in range(3)], -1)
    n = unit(np.stack([np.interp((at[:-1] + at[1:]) / 2, s, up[:, k]) for k in range(3)], -1))
    faces = Faces()
    for k in range(count):
        along = (p[k + 1] - p[k]) * 0.10
        faces.extend(bar(p[k] - along, p[k + 1] + along, n[k] if k % 2 else np.cross(n[k], along), wide, thick, token, 0))
    return faces
