"""Parts for vehicles: wheels, bumpers, lamps, lids, seats, racks, and the snow on them (#2147 part 2).

The body is a `kestrel_shell.Shell`; this module gives it panel gaps, window rubbers and a lining, and has the parts that are
bolted to it. Everything draws from three materials: one paint (kestrel_vehicle_sheets.PAINTS), TrimVehicle and CarGlass.
Coordinates are the engine's: metres, +Y up, the vehicle drives to +Z, so its left side is +X.

Parts name their surface by a short token ("paint", "chrome", "tyre"); `named` turns it into the library's name when the
faces go into the builder, so the same faces can be exported in any paint. `run` writes each part once and its other paints
as descriptors that share its buffer.
"""

from __future__ import annotations

import json
import math
import os
import sys
import tempfile
import time
from dataclasses import replace
from pathlib import Path

import bpy
import numpy as np

import kestrel_art as art
import kestrel_vehicle_sheets as sheets
from kestrel_materials import LIBRARY
from kestrel_publish import publish
from kestrel_scans import SHEET, TRIMS
from kestrel_shell import Faces, Field, Leg, Shell, Spline, rounded, unit

ALPHA = {"CarGlass": 0.38, "CarLens": 0.30}
PLAIN: dict[str, str] = {}  # tokens of materials without maps, for whoever adds some: token -> name in the library (kestrel_modern_car_kit)
SUNK = 0.028  # how deep a tyre stands in trodden snow

# --- strips along the curves of a body ----------------------------------------------------------

# Two sheets of steel meet: each edge is rolled over 7 mm, and it is dark between them.
GAP = [
    Leg((-0.0088, 0), (-0.0044, -0.0014), "paint", (0, 1), (0.58, 0.81)), Leg((-0.0044, -0.0014), (-0.0019, -0.0072), "gap", (0.58, 0.81), (1, 0.05)),
    Leg((-0.0019, -0.0072), (0.0019, -0.0072), "gap", (0, 1), (0, 1)),
    Leg((0.0019, -0.0072), (0.0044, -0.0014), "gap", (-1, 0.05), (-0.58, 0.81)), Leg((0.0044, -0.0014), (0.0088, 0), "paint", (-0.58, 0.81), (0, 1)),
]
GAP_AT = (-0.0088, 0.0088)
# A window: a lip of rubber on the paint, a bright half-round frame, rubber down to the glass, which sits 9 mm in.
SEAL = [
    Leg((-0.0170, 0), (-0.0140, 0.0030), "rubber", (-1, 0.3), (-0.3, 1)),
    Leg((-0.0140, 0.0030), (-0.0092, 0.0078), "chrome", (-0.9, 0.5), (-0.1, 1)), Leg((-0.0092, 0.0078), (-0.0035, 0.0045), "chrome", (-0.1, 1), (0.8, 0.6)),
    Leg((-0.0035, 0.0045), (0.0120, -0.0090), "rubber", (0.1, 1), (0.8, 0.6)),
]
SEAL_AT = (-0.0170, 0.0120)
SILLS = [SEAL]  # the window sections on whose lower edge snow stays; whoever draws another adds it (kestrel_modern_car_kit)
GLASS_IN = -0.009
# A door or flap that opens. JAMB: the edge of its opening, turned in. LEAF: the edge of the panel itself, from its inner face, 3 cm in, out to the skin.
JAMB = [Leg((-0.0088, 0), (-0.0044, -0.0014), "paint", (0, 1), (0.58, 0.81)), Leg((-0.0044, -0.0014), (-0.0019, -0.0072), "paint", (0.58, 0.81), (1, 0.05)), Leg((-0.0019, -0.0072), (0.0010, -0.0600), "black", (1, 0), (1, 0))]
LEAF = [Leg((0.0019, -0.0300), (0.0019, -0.0072), "paint", (-1, 0), (-1, 0.05)), Leg((0.0019, -0.0072), (0.0044, -0.0014), "paint", (-1, 0.05), (-0.58, 0.81)), Leg((0.0044, -0.0014), (0.0088, 0), "paint", (-0.58, 0.81), (0, 1))]
# A body's lower edge and its wheel arches: the panel turns outwards to a pressed rim, then in.
LIP = [Leg((-0.018, 0), (0, 0.006), "paint", (-0.05, 1), (0.75, 0.75)), Leg((0, 0.006), (0.003, -0.05), "black")]
LIP_AT = -0.018
# The same where the rim is part of the body's own shape: only the sheet's edge, turned in 15 mm and folded back behind the panel, so
# the arch reads as thin steel with the dark well beyond it.
EDGE = [Leg((-0.0075, 0), (-0.0020, -0.0020), "paint", (0, 1), (0.7, 0.7)), Leg((-0.0020, -0.0020), (0, -0.0075), "paint", (0.7, 0.7), (1, 0)), Leg((0, -0.0075), (0.0004, -0.0150), "paint", (1, 0), (1, 0)), Leg((0.0004, -0.0150), (-0.0150, -0.0170), "black", (0, -1), (0, -1))]
EDGE_AT = -0.0075


def moulding(width: float, height: float, token: str = "chrome") -> list[Leg]:
    """A half-round strip clipped onto the body."""
    w = width / 2
    at = [(-w, 0, (-1, 0.30)), (-w * 0.80, height * 0.68, (-0.80, 0.60)), (-w * 0.30, height, (-0.20, 1)), (w * 0.30, height, (0.20, 1)), (w * 0.80, height * 0.68, (0.80, 0.60)), (w, 0, (1, 0.30))]
    return [Leg(a[:2], b[:2], token, a[2], b[2]) for a, b in zip(at, at[1:])]


# --- what a press leaves in a panel: features for a Field -----------------------------------------


def crest(line: Spline, height: float, width: float, ends: tuple[float, float], fade: float = 0.25):
    """A pressed line along the flank, `line` its height over z: `height` metres proud, `width` to either side, fading out at `ends`."""
    def push(p):
        away = np.abs(p[:, 1] - line.near(p[:, 2])) / width
        z = np.clip(np.minimum(p[:, 2] - ends[0], ends[1] - p[:, 2]) / fade, 0, 1)
        return height * np.clip(1 - away, 0, None) ** 2 * z * z * (3 - 2 * z) * (np.abs(p[:, 0]) > 0.30)

    return push


def arch_band(z: float, y: float, radius: float, height: float, step: float = 0.010):
    """A flat band pressed outwards round a wheel arch up to `radius`; its edge is a step of `step` metres with two sharp lines."""
    return lambda p: height * np.clip((radius + step - np.hypot(p[:, 2] - z, p[:, 1] - y)) / step, 0, 1) * (np.abs(p[:, 0]) > 0.45)


# --- surfaces -----------------------------------------------------------------------------------


def named(token: str, paint: str) -> str:
    if token in PLAIN:
        return PLAIN[token]
    if token == "glass":
        return "CarGlass"
    if token == "lens":
        return "CarLens:headlamp"
    if token == "snow":
        return "SnowSettled"
    if token == "paint":
        return f"CarPaint{paint}:body"
    if token == "night":  # wings and bumpers of a working vehicle: the darkest of the cars' paints, whatever the body wears
        return "CarPaintNight:body"
    if token in sheets.PAINT_TRIM:
        return f"CarPaint{paint}:{token}"
    return f"TrimVehicle:{token}"


def rect(token: str) -> tuple[float, float, float, float]:
    """A strip's or cell's (u0, v0, u1, v1), a pixel inside its edges."""
    if token in PLAIN:
        return 0.0, 0.0, 1.0, 1.0
    token = "headlamp" if token == "lens" else token
    b = sheets.PAINT_TRIM["body" if token in ("paint", "night") else token] if token in sheets.PAINT_TRIM or token in ("paint", "night") else sheets.TRIMS["TrimVehicle"][token]
    x0, x1 = b.cell or (0, SHEET)
    e = 1.5 / SHEET
    return x0 / SHEET + (e if b.cell else 0), 1 - b.y1 / SHEET + e, x1 / SHEET - (e if b.cell else 0), 1 - b.y0 / SHEET - e


def body_uv(token: str, p: np.ndarray, n: np.ndarray, chart: np.ndarray, spray=0.0) -> np.ndarray:
    """A piece of the body. The paint's strip is dirty at its foot, so V follows the height above the road; on roof and
    bonnet, where the height hardly changes, it follows the way across, so that every triangle keeps texture area."""
    if token == "snow":
        return np.stack([p[:, 0] / 2, -p[:, 2] / 2], -1)
    u = chart[:, 0] / 2.0
    if token == "glass" or token in PLAIN:
        return chart / 2.0
    u0, v0, u1, v1 = rect(token)
    t = np.maximum(p[:, 1] - spray, sheets.SILL - 0.02 + 0.02 * p[:, 1]) + 0.35 * np.maximum(0, chart[:, 1] - 0.2)
    t = np.where(t > 2.6, 5.2 - t, t)  # a coach is taller than the strip: back down over its clean part
    if token in ("paint", "second", "night"):
        rows = sheets.PAINT_TRIM["body"].y1
        clean = 1 - sheets.CLEAN_ROW / rows  # where the clean part begins, as a share from the foot
        k = np.interp(t, [sheets.SILL - 0.05, sheets.DIRT_TOP, 2.6], [0.0, clean, 1.0])
        return np.stack([u, v0 + (v1 - v0) * k], -1)
    return np.stack([u, v0 + (v1 - v0) * np.interp(t, [0, 2.6], [0.05, 0.95])], -1)


def strip_uv(token: str, p: np.ndarray, n: np.ndarray, along: np.ndarray, across: np.ndarray, spray=0.0) -> np.ndarray:
    if token in ("paint", "second", "night"):
        u0, v0, u1, v1 = rect(token)
        t = np.maximum(p[:, 1] - spray, sheets.SILL - 0.02 + 0.02 * p[:, 1]) + across * 0.5
        k = np.interp(np.where(t > 2.6, 5.2 - t, t), [sheets.SILL - 0.05, sheets.DIRT_TOP, 2.6], [0.0, 1 - sheets.CLEAN_ROW / 600, 1.0])
        return np.stack([along / 2, v0 + (v1 - v0) * k], -1)
    if token == "snow" or token in PLAIN:
        return np.stack([along / 2, across / 2], -1)
    u0, v0, u1, v1 = rect(token)
    return np.stack([along / 2, v0 + np.minimum(across / 2, (v1 - v0)) + 0.1 * (v1 - v0) * 0], -1)


class BodyShell(Shell):
    """A Shell that knows the vehicles' materials."""

    wheels: tuple = ()  # the axles' z: the road's dirt is thrown up behind each
    splash: float = 0.0  # how many metres higher it reaches than on a car: larger wheels, a higher sill

    def spray(self, p: np.ndarray) -> np.ndarray:
        """How many metres higher than the plain rule the road's film reaches at each point: up behind the wheels and on the tail,
        less in the middle of the doors, little on the nose, which only meets clean air."""
        z = p[:, 2]
        reach = np.full(len(p), self.splash)
        for w in self.wheels:
            behind = w - 0.34 - z
            reach += 0.26 * np.exp(-((np.maximum(behind, 0) / 0.42) ** 1.5)) * np.clip((behind + 0.10) / 0.10, 0, 1)
        if self.wheels:
            reach += 0.09 * np.clip((self.wheels[-1] - 0.25 - z) / 0.30, 0, 1) - 0.26 * np.clip((z - self.wheels[0] - 0.10) / 0.35, 0, 1)
        return reach

    def uv(self, token, p, n, chart):
        return body_uv(token, p, n, chart, self.spray(p))

    def strip_uv(self, token, p, n, along, across):
        if token in ("paint", "second", "night", "cloth"):
            # A panel's own rolled edge: laid out like the panel, so that both are one patch of the sheet and a coarser level of detail may
            # let them melt together (MeshOptimization charges a level for every patch that grows or shrinks). Only its depth is added.
            depth = self.field(p)
            return self.uv(token, p, n, self.chart(p)) + np.stack([np.zeros(len(p)), np.where(np.abs(depth) > 3e-4, depth * 0.02, 0.0)], -1)
        return strip_uv(token, p, n, along, across, self.spray(p))

    def __init__(self, *args, **kw):
        super().__init__(*args, **kw)
        self.bumpers: list = []

    def side(self, points, **kw) -> np.ndarray:
        return self.lift("side", rounded(points, **kw))

    def path(self, *stops, closed: bool = False) -> np.ndarray:
        """A line over the body through places given in any view, (view, a, b) or ("near", x, y, z), each with one more number
        for a rounded corner's radius."""
        size = [3 if q[0] == "near" else 2 for q in stops]
        at = self.chart(np.concatenate([self.lift(q[0], [q[1 : 1 + n]]) for q, n in zip(stops, size)]))
        corners = [(*c, q[1 + n]) if len(q) > 1 + n else tuple(c) for c, q, n in zip(at, stops, size)]
        return self.from_chart(rounded(corners, closed=closed))

    def beside(self, screen, backlight, off: float, roof: float, corner: float = 0.08) -> np.ndarray:
        """A line that runs `off` metres outside the lower edges of two windows on the middle plane and joins them along the
        roof's sides, `roof` up on the chart: a drip rail, or the edge of a lining. Both windows start at their lower middle."""
        def lower(curve):
            c = self.chart(self.edge(curve, -off))
            low = int(np.argmin(c[:, 1]))
            stop = next((k for k in range(low, len(c)) if c[k, 1] > roof - corner * 0.3), len(c))
            return [tuple(q) for q in c[:stop]]

        def turn(line):  # where the line, carried on, meets the roof's side
            a, b = np.array(line[-2]), np.array(line[-1])
            return tuple(b + (b - a) * (roof - b[1]) / (b[1] - a[1])) if b[1] - a[1] > 0.2 * abs(b[0] - a[0]) else (b[0], roof)

        front, rear = lower(screen), lower(backlight)
        return self.from_chart(rounded([*front, (*turn(front), corner), (*turn(rear), corner), *rear[::-1]], closed=False))

    def tub(self, screen, backlight, off: float, *between) -> np.ndarray:
        """The lower edge of a lining: `off` metres below both windows, and between them through the given (z, y) places, seen
        from the side. It keeps above the crease between cabin and body: across a hollow, flat triangles come out through the skin."""
        def lower(curve):
            c = self.chart(self.edge(curve, -off))
            return [tuple(q) for q in c[: int(np.argmin(c[:, 1])) + 1]]

        middle = [tuple(q) for q in self.chart(self.lift("side", between))]
        return self.from_chart(rounded([*lower(screen), *middle, *lower(backlight)[::-1]], closed=False))

    def pane(self, view: str, low: float, high: float, half_low: float, half_high: float, radius: float, crown=(0.0, 0.0), top_radius: float | None = None) -> np.ndarray:
        """Half the outline of a window, lid or opening across the middle plane, drawn from the front or the rear.

        `crown` bulges its lower and upper edge upwards in the middle, so both cross the middle plane level."""
        p = rounded([(0, low), (half_low, low, radius), (half_high, high, top_radius or radius), (0, high)], closed=False)
        t = np.clip((p[:, 1] - low) / (high - low), 0, 1)
        half = half_low + (half_high - half_low) * t
        p[:, 1] += (crown[0] * (1 - t) + crown[1] * t) * (1 - (p[:, 0] / half) ** 2)
        return self.lift(view, p)


# --- small faces --------------------------------------------------------------------------------


def frame(axis, up=(0, 1, 0)) -> np.ndarray:
    """Rows: right, up, axis; a part drawn in (x, y, z) with z along `axis` is placed by `p @ frame`."""
    z = unit(axis)
    u = np.asarray(up, float)
    if abs(z @ unit(u)) > 0.98:
        u = np.array([1.0, 0, 0])
    x = unit(np.cross(u, z))
    return np.stack([x, np.cross(z, x), z])


def turned(centre, axis, profile, segments: int = 24, stretch=(1.0, 1.0), up=(0, 1, 0), start: float = 0.0) -> Faces:
    """A turned part. `profile`: runs of (token, [(radius, height along the axis), ...]); shading is smooth inside a run and
    breaks between runs. The outside is on the right of a profile that climbs. A token may be a cell: it is then laid on flat."""
    out = Faces()
    m = frame(axis, up)
    a = np.linspace(0, math.tau, segments + 1) + start
    ring = np.stack([np.cos(a) * stretch[0], np.sin(a) * stretch[1]], -1)
    walked = 0.0
    biggest = max(r for _, run in profile for r, _ in run)
    for token, run in profile:
        q = np.array(run, float)
        steps = np.diff(q, axis=0)
        lean = unit(np.stack([steps[:, 1], -steps[:, 0]], -1))
        at = unit(np.concatenate([lean[:1], lean[:-1] + lean[1:], lean[-1:]])) if len(q) > 2 else np.concatenate([lean, lean])
        if q[0, 0] < 1e-6:
            at[0] = (0, np.sign(at[0][1]) or 1)
        if q[-1, 0] < 1e-6:
            at[-1] = (0, np.sign(at[-1][1]) or 1)
        s = np.concatenate([[0], np.cumsum(np.linalg.norm(steps, axis=1))])
        points = np.concatenate([q[:, None, :1] * ring[None], np.broadcast_to(q[:, None, 1:], (len(q), segments + 1, 1))], -1)
        normals = np.concatenate([at[:, None, :1] * ring[None], np.broadcast_to(at[:, None, 1:], (len(q), segments + 1, 1))], -1)
        u0, v0, u1, v1 = rect(token)
        cell = sheets.TRIMS["TrimVehicle"].get("headlamp" if token == "lens" else token)
        if cell is not None and cell.cell:
            uv = np.stack([u0 + (u1 - u0) * (0.5 + 0.5 * points[..., 0] / biggest / stretch[0]), v0 + (v1 - v0) * (0.5 + 0.5 * points[..., 1] / biggest / stretch[1])], -1)
        else:
            turns = max(1, round(math.tau * q[:, 0].max() / 2.0 * 2)) / 2
            across = (v0 + (v1 - v0) * s / s[-1]) if token in ("tyre", "tread") else v1 - 0.01 - s * 0.5 if token in ("paint", "night") else v0 + s * min(0.5, (v1 - v0) * 0.98 / s[-1])
            uv = np.stack([np.broadcast_to(np.linspace(0, turns, segments + 1)[None], (len(q), segments + 1)), np.broadcast_to(across[:, None], (len(q), segments + 1))], -1)
        out.grid(points @ m + np.asarray(centre, float), normals @ m, uv, token)
        walked += s[-1]
    return out


def swept(path, side, up, profile, token: str, smooth: bool = True, caps: bool = True) -> Faces:
    """A section carried along a path. `profile` is (along `side`, along `up`) pairs, the outside on the right of its run."""
    path, side, up = np.asarray(path, float), np.asarray(side, float), np.asarray(up, float)  # both of length 1; longer or shorter scales the section
    side, up = np.broadcast_to(side, path.shape), np.broadcast_to(up, path.shape)
    q = np.array(profile, float)
    steps = np.diff(q, axis=0)
    lean = unit(np.stack([steps[:, 1], -steps[:, 0]], -1))
    s = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(path, axis=0), axis=1))])
    w = np.concatenate([[0], np.cumsum(np.linalg.norm(steps, axis=1))])
    u0, v0, u1, v1 = rect(token) if token != "snow" else (0.0, 0.0, 1.0, 1.0)
    points = path[None] + q[:, None, :1] * side[None] + q[:, None, 1:] * up[None]
    uv = np.stack([np.broadcast_to(s[None] / 2, (len(q), len(s))), np.broadcast_to((v0 + (v1 - v0) * np.minimum(w / 2 / (v1 - v0), 0.98) if w[-1] / 2 < (v1 - v0) else v0 + (v1 - v0) * 0.98 * w / w[-1])[:, None], (len(q), len(s)))], -1)
    if token in ("paint", "second", "night"):
        uv = np.stack([np.broadcast_to(s[None] / 2, (len(q), len(s))), strip_uv(token, points.reshape(-1, 3), None, np.zeros(points[..., 0].size), np.broadcast_to(w[:, None], points.shape[:2]).ravel())[:, 1].reshape(points.shape[:2])], -1)
    out = Faces()
    if smooth:
        at = unit(np.concatenate([lean[:1], lean[:-1] + lean[1:], lean[-1:]]))
        if np.linalg.norm(q[0] - q[-1]) < 1e-9:
            at[0] = at[-1] = unit(lean[0] + lean[-1])
        out.grid(points, at[:, None, :1] * side[None] + at[:, None, 1:] * up[None], uv, token)
    else:
        for k in range(len(q) - 1):
            n = lean[k, 0] * side + lean[k, 1] * up
            out.grid(points[k : k + 2], np.stack([n, n]), uv[k : k + 2], token)
    if caps:
        for end, sign in ((0, -1), (-1, 1)):
            along = unit(path[1] - path[0]) if end == 0 else unit(path[-1] - path[-2])
            ring = points[:, end]
            if np.linalg.norm(ring[0] - ring[-1]) < 1e-9:
                ring = ring[:-1]
            n = np.broadcast_to(along * sign, ring.shape)
            area = sum(np.cross(ring[k] - ring[0], ring[k + 1] - ring[0]) for k in range(1, len(ring) - 1))
            t = np.stack([(ring - ring[0]) @ side[end] / 2, v0 + np.clip((ring - ring.min(0)) @ np.abs(up[end]) / 2, 0, v1 - v0)], -1)
            if area @ n[0] < 0:
                ring, t = ring[::-1], t[::-1]
            out.add(ring, n, t, token)
    return out


def rod(points, radius: float, token: str, sides: int = 6, caps: bool = True) -> Faces:
    """A thin bent tube."""
    p = np.asarray(points, float)
    t = unit(np.concatenate([[p[1] - p[0]], p[2:] - p[:-2], [p[-1] - p[-2]]])) if len(p) > 2 else unit(np.array([p[1] - p[0]] * 2))
    helper = np.array([0, 1.0, 0]) if abs(t[0][1]) < 0.9 else np.array([1.0, 0, 0])
    side = [unit(np.cross(t[0], helper))]
    for k in range(1, len(p)):
        side.append(unit(side[-1] - t[k] * (side[-1] @ t[k])))
    side = np.array(side)
    a = np.linspace(0, math.tau, sides + 1)
    return swept(p, side, np.cross(t, side), np.stack([np.cos(a), np.sin(a)], -1) * radius, token, caps=caps)


def plate(corners, token: str, normal, crop=(0.0, 0.0, 1.0, 1.0)) -> Faces:
    """A flat picture from a cell on four corners (lower left, lower right, upper right, upper left as one looks at it)."""
    u0, v0, u1, v1 = rect(token)
    x0, y0, x1, y1 = crop
    at = lambda x, y: (u0 + (u1 - u0) * x, v0 + (v1 - v0) * y)  # noqa: E731
    out = Faces()
    out.add(corners, [unit(normal)] * 4, [at(x0, y0), at(x1, y0), at(x1, y1), at(x0, y1)], token)
    return out


def sheet(corners, token: str, normal) -> Faces:
    """A flat piece of a strip, its first edge along the strip."""
    c = np.asarray(corners, float)
    u0, v0, u1, v1 = rect(token)
    x = unit(c[1] - c[0])
    y = unit(np.cross(unit(normal), x))
    a, b = (c - c[0]) @ x, (c - c[0]) @ y
    b = b - b.min()
    scale = min(0.5, (v1 - v0) * 0.98 / max(b.max(), 1e-6))
    out = Faces()
    n = np.broadcast_to(unit(normal), c.shape)
    t = np.stack([a / 2, v0 + b * scale], -1)
    area = sum(np.cross(c[k] - c[0], c[k + 1] - c[0]) for k in range(1, len(c) - 1))
    if area @ n[0] < 0:
        c, t = c[::-1], t[::-1]
    out.add(c, n, t, token)
    return out


def cushion(centre, size, token: str, bulge: float = 0.02, turn: np.ndarray | None = None, corner: float = 0.05) -> Faces:
    """A padded block, softly rounded: a seat or a backrest. `size` is (across, thick, deep); its show face is +y."""
    hx, hy, hz = (s / 2 for s in size)
    out = Faces()
    c = min(corner, hx * 0.6, hz * 0.6, hy * 0.9)
    rows = [(-hz, -hy, (0, -0.2, -1)), (-hz, hy - c, (0, 0.2, -1)), (-hz + c, hy, (0, 1, -0.45)), (0, hy + bulge, (0, 1, 0)), (hz - c, hy, (0, 1, 0.45)), (hz, hy - c, (0, 0.2, 1)), (hz, -hy, (0, -0.2, 1))]
    cols = [(-hx, -c * 0.7, (-0.8, 0.6)), (-hx + c, 0, (-0.2, 1)), (hx - c, 0, (0.2, 1)), (hx, -c * 0.7, (0.8, 0.6))]
    points = np.array([[(x, y + (dy if y > 0 else 0), z) for x, dy, _ in cols] for z, y, _ in rows])
    normals = unit(np.array([[(m[0] * (1 if y > 0 else 0.4), n[1] * m[1], n[2]) for _, _, m in cols] for _, y, n in rows]))
    u0, v0, u1, v1 = rect(token)
    s = np.concatenate([[0], np.cumsum([math.dist(a[:2], b[:2]) for a, b in zip(rows, rows[1:])])])
    uv = np.array([[(x / 2 + 0.25, v0 + (v1 - v0) * (0.02 + 0.96 * t / s[-1])) for x, _, _ in cols] for t in s])
    out.grid(points, normals, uv, token)
    for sign in (-1, 1):  # the flanks
        k = 0 if sign < 0 else -1
        ring = points[:, k]
        t = np.stack([ring[:, 2] / 2, v0 + (v1 - v0) * np.clip((ring[:, 1] + hy) / 0.4, 0, 1) * 0.9], -1)
        n = np.broadcast_to((float(sign), 0.0, 0.0), ring.shape)
        area = sum(np.cross(ring[i] - ring[0], ring[i + 1] - ring[0]) for i in range(1, len(ring) - 1))
        out.add(ring if area[0] * sign > 0 else ring[::-1], n, t if area[0] * sign > 0 else t[::-1], token)
    # An upright one's back: one sees a front seat's from behind, through the rear window. Without it the game shows a hole there (#2353). A lying
    # cushion's underside is never seen.
    if turn is not None:
        ring = np.array([points[0, 0], points[-1, 0], points[-1, -1], points[0, -1]])
        out.add(ring[::-1] if np.cross(ring[1] - ring[0], ring[2] - ring[0])[1] > 0 else ring, np.broadcast_to((0.0, -1.0, 0.0), ring.shape), np.stack([ring[:, 0] / 2 + 0.25, v0 + (v1 - v0) * (0.05 + 0.9 * (ring[:, 2] + hz) / size[2])], -1), token)
    return out.moved(centre, None if turn is None else turn)


def pitched(degrees: float) -> np.ndarray:
    """A turn about +X that carries +Y towards +Z: 90 stands a cushion up as a backrest that faces forward."""
    a = math.radians(degrees)
    return np.array([[1, 0, 0], [0, math.cos(a), -math.sin(a)], [0, math.sin(a), math.cos(a)]])


# --- wheels -------------------------------------------------------------------------------------


def wheel(radius: float = 0.300, width: float = 0.135, rim: float = 0.195, disc: str = "wheel", cap: str = "chrome", segments: int = 32) -> Faces:
    """A wheel round the origin, its outer side to +X: cross-ply tyre, rolled rim, pressed disc, a stepped hub cap, the valve."""
    w, r = width / 2, radius
    h = r - rim  # the tyre's height
    x = (1, 0, 0)
    out = turned((0, 0, 0), x, [
        ("tyre", [(rim, -w * 0.62), (rim + h * 0.5, -w), (r - 0.012, -w * 0.84), (r - 0.004, -w * 0.74)]),
        ("tread", [(r - 0.004, -w * 0.74), (r, -w * 0.45), (r, w * 0.45), (r - 0.004, w * 0.74)]),
        # Shoulder, a scuff rib that stands 2 mm proud, the wall, a fine ring at the bead.
        ("tyre", [(r - 0.004, w * 0.74), (r - 0.014, w * 0.87), (rim + h * 0.76, w * 0.965), (rim + h * 0.73, w * 1.005), (rim + h * 0.67, w * 1.010), (rim + h * 0.64, w * 0.985), (rim + h * 0.46, w * 0.995), (rim + h * 0.27, w * 0.925), (rim + h * 0.24, w * 0.935), (rim + h * 0.20, w * 0.885), (rim + 0.008, w * 0.72), (rim + 0.004, w * 0.60)]),
    ], segments)
    out.extend(turned((0, 0, 0), x, [
        (disc, [(rim + 0.006, w * 0.60), (rim + 0.009, w * 0.73), (rim + 0.005, w * 0.80), (rim - 0.003, w * 0.79), (rim - 0.008, w * 0.66), (rim - 0.016, w * 0.44), (rim - 0.028, w * 0.40)]),
        (disc, [(rim * 0.70, w * 0.585), (rim * 0.65, w * 0.625), (rim * 0.58, w * 0.62), (rim * 0.50, w * 0.54)]),
    ], segments))
    out.extend(slotted((rim - 0.028, w * 0.40), (rim * 0.70, w * 0.585), segments, disc))
    out.extend(turned((0, 0, 0), x, [
        (cap, [(rim * 0.55, w * 0.56), (rim * 0.565, w * 0.63), (rim * 0.545, w * 0.70), (rim * 0.50, w * 0.72)]),
        (cap, [(rim * 0.50, w * 0.72), (rim * 0.455, w * 0.86), (rim * 0.35, w * 0.98), (rim * 0.19, w * 1.045), (0.0, w * 1.07)]),
    ], max(16, segments * 3 // 4)))
    a = math.radians(30)  # between two slots
    out.extend(rod([(w * 0.42, math.cos(a) * (rim - 0.022), math.sin(a) * (rim - 0.022)), (w * 0.72, math.cos(a) * (rim - 0.030), math.sin(a) * (rim - 0.030))], 0.0038, "rubber", 6))
    return out.extend(turned((0, 0, 0), (-1, 0, 0), [("black", [(rim + 0.004, w * 0.60), (0.0, w * 0.45)])], 12)).extend(turned((0, 0, 0), x, [("black", [(rim - 0.020, -w * 0.02), (0.0, -w * 0.02)])], 12))


def heavy_wheel(radius: float, width: float, rim: float, twin: float = 0.0, disc: str = "wheel", segments: int = 36, nuts: int = 8, tread: str = "tread", drum: bool = False) -> Faces:
    """A lorry's or coach's wheel round the origin, its outer side to +X: a heavy tyre on a three-part rim, a dished disc with round
    holes and its ring of nuts, the hub. `twin`: a second tyre this far further in, and the disc is dished inwards as on a rear axle.
    `drum`: the back is modelled too, rim, disc and brake drum, for a wheel that nothing covers."""
    w, r, x = width / 2, radius, (1, 0, 0)
    h = r - rim

    def tyre(at: float) -> Faces:
        return turned((at, 0, 0), x, [
            ("tyre", [(rim, -w * 0.66), (rim + h * 0.5, -w), (r - 0.022, -w * 0.88), (r - 0.007, -w * 0.78)]),
            (tread, [(r - 0.007, -w * 0.78), (r, -w * 0.45), (r, w * 0.45), (r - 0.007, w * 0.78)]),
            ("tyre", [(r - 0.007, w * 0.78), (r - 0.024, w * 0.90), (rim + h * 0.78, w * 0.965), (rim + h * 0.74, w * 1.005), (rim + h * 0.67, w * 1.010), (rim + h * 0.63, w * 0.985), (rim + h * 0.45, w * 0.995), (rim + h * 0.24, w * 0.915), (rim + h * 0.20, w * 0.925), (rim + h * 0.15, w * 0.86), (rim + 0.006, w * 0.70), (rim + 0.002, w * 0.60)]),
        ], segments)

    out = tyre(0.0)
    dish = -0.030 if twin else 0.75 * w  # how far out the disc's middle stands
    out.extend(turned((0, 0, 0), x, [
        (disc, [(rim + 0.010, w * 0.62), (rim + 0.016, w * 0.74), (rim + 0.010, w * 0.82), (rim - 0.004, w * 0.80), (rim - 0.012, w * 0.66), (rim - 0.020, w * 0.30), (rim - 0.034, w * 0.20)]),
        (disc, [(rim - 0.034, w * 0.20), (rim * 0.80, (w * 0.20 + dish) / 2), (rim * 0.62, dish), (rim * 0.40, dish)]),
    ], segments))
    # Holes in the slope of the disc: dark plates in rolled rings, on the disc's own lean.
    slope = unit(np.array([rim * 0.86 - rim * 0.66, dish - w * 0.20]))
    for k in range(6):
        a = math.tau * (k + 0.5) / 6
        out_dir = np.array([0, math.cos(a), math.sin(a)])
        n = unit(np.array([1.0, 0, 0]) * abs(slope[0]) + out_dir * slope[1])
        c = np.array([(w * 0.20 + dish) / 2, 0, 0]) + out_dir * rim * 0.79
        out.extend(turned(c, n, [(disc, [(0.034, -0.002), (0.031, 0.005), (0.026, 0.004)]), ("gap", [(0.026, 0.004), (0.0, 0.0035)])], 12))
    for k in range(nuts):
        a = math.tau * k / nuts
        c = np.array([dish, math.cos(a) * rim * 0.52, math.sin(a) * rim * 0.52])
        out.extend(turned(c, x, [("steel", [(0.0135, -0.002), (0.0135, 0.014)]), ("steel", [(0.0135, 0.014), (0.0075, 0.0145)]), ("steel", [(0.0075, 0.0145), (0.0072, 0.024), (0.0, 0.0245)])], 6))
    hub = dish + (0.115 if twin else 0.035)
    out.extend(turned((0, 0, 0), x, [("black", [(rim * 0.40, dish - 0.002), (rim * 0.385, dish + 0.010), (rim * 0.30, dish + 0.016), (rim * 0.27, hub * 0.6 + dish * 0.4), (rim * 0.265, hub - 0.012), (rim * 0.24, hub), (0.0, hub + 0.004)])], 20))
    if twin:
        out.extend(tyre(-twin))
        out.extend(turned((-twin, 0, 0), x, [("black", [(rim + 0.004, w * 0.60), (rim - 0.03, -w * 0.2)])], segments // 2))
    if drum:
        back = [(disc, [(rim + 0.006, w * 0.60), (rim + 0.002, w * 0.74), (rim - 0.010, w * 0.76), (rim - 0.016, w * 0.60)]), (disc, [(rim - 0.016, w * 0.60), (rim - 0.026, w * 0.02), (rim - 0.036, -w * 0.16)]),
                (disc, [(rim - 0.036, -w * 0.16), (rim * 0.80, (-w * 0.20 - dish) / 2), (rim * 0.64, 0.012 - dish), (rim * 0.56, 0.012 - dish)]),
                ("black", [(rim * 0.56, -dish), (rim * 0.56, w * 0.18), (rim * 0.53, w * 0.26)]), ("black", [(rim * 0.53, w * 0.26), (rim * 0.24, w * 0.32), (0.0, w * 0.32)])]
        return out.extend(turned((0, 0, 0), (-1, 0, 0), back, segments * 3 // 4))
    return out.extend(turned((-twin, 0, 0), (-1, 0, 0), [("black", [(rim + 0.004, w * 0.60), (0.0, w * 0.45)])], 14))


def slotted(outer, inner, segments: int, token: str, depth: float = 0.020) -> Faces:
    """The ring of a wheel disc between two (radius, height) circles with a slot through every other pair of its cells: cooling air
    for the drum. Each slot has its rolled edge; behind it the drum is dark."""
    out = Faces()
    (ra, ha), (rb, hb) = outer, inner
    a = np.linspace(0, math.tau, segments + 1)
    lean = unit(np.array([ra - rb, hb - ha]))  # the ring's normal: (along the axis, outwards)
    u0, v0, u1, v1 = rect(token)

    def at(t, k):
        r, h = ra + (rb - ra) * t, ha + (hb - ha) * t
        return np.array([h, math.cos(a[k]) * r, math.sin(a[k]) * r])

    normal = lambda k: np.array([lean[0], math.cos(a[k]) * lean[1], math.sin(a[k]) * lean[1]])  # noqa: E731
    tex = lambda t, k: (a[k] * ra / 2, v0 + 0.004 + t * 0.018)  # noqa: E731
    for k in range(segments):
        spans = [(0.0, 0.18), (0.82, 1.0)] if k % 4 < 2 else [(0.0, 0.18), (0.18, 0.82), (0.82, 1.0)]
        for s, t in spans:
            q = [at(s, k), at(s, k + 1), at(t, k + 1), at(t, k)]
            n = [normal(k), normal(k + 1), normal(k + 1), normal(k)]
            c = [tex(s, k), tex(s, k + 1), tex(t, k + 1), tex(t, k)]
            if np.cross(q[2] - q[0], q[3] - q[1]) @ n[0] < 0:
                q, n, c = q[::-1], n[::-1], c[::-1]
            out.add(q, n, c, token)
        if k % 4 < 2:  # the slot's walls
            back = np.array([-depth, 0, 0])
            walls = [(at(0.18, k), at(0.18, k + 1), -1), (at(0.82, k), at(0.82, k + 1), 1)]
            radial = np.array([0, math.cos((a[k] + a[k + 1]) / 2), math.sin((a[k] + a[k + 1]) / 2)])
            for p, q, way in walls:
                out.extend(sheet([p, q, q + back, p + back], "black", radial * way))  # dark: a slot is a hole, not a dent
            for edge, way in ((k, 1), (k + 1, -1)):
                if (edge - (k - k % 4)) in (0, 2):
                    along = np.array([0, -math.sin(a[edge]), math.cos(a[edge])]) * way
                    p, q = at(0.18, edge), at(0.82, edge)
                    out.extend(sheet([p, q, q + back, p + back], "black", along))
    return out


def wheel_well(x_in: float, x_out: float, y: float, z: float, radius: float, segments: int = 8) -> Faces:
    """The dark well over a wheel, coated against stones: half a drum and its inner wall. Give it a larger radius than the arch, so that
    the panel's edge stands in front of it."""
    a = np.radians(np.linspace(-2, 182, segments + 1))
    ring = np.stack([np.zeros_like(a), y + np.sin(a) * radius, z + np.cos(a) * radius], -1)
    inward = np.stack([np.zeros_like(a), -np.sin(a), -np.cos(a)], -1)
    _, v0, _, v1 = rect("black")
    s = a * radius
    out = Faces()
    out.grid([ring + (x_in, 0, 0), ring + (x_out, 0, 0)], [inward, inward], [np.stack([s / 2, np.full_like(s, v0 + 0.004)], -1), np.stack([s / 2, np.full_like(s, v1 - 0.004)], -1)], "black")
    wall = ring + (x_in, 0, 0)
    t = np.stack([wall[:, 2] / 2, v0 + (v1 - v0) * np.clip((wall[:, 1] - wall[:, 1].min()) / (2 * radius), 0, 1)], -1)
    out.add(wall[::-1] if np.cross(wall[1] - wall[0], wall[2] - wall[0])[0] < 0 else wall, np.broadcast_to((1.0, 0, 0), wall.shape), t[::-1] if np.cross(wall[1] - wall[0], wall[2] - wall[0])[0] < 0 else t, "black")
    return out


# --- on the body --------------------------------------------------------------------------------


def lamp_hole(shell: "BodyShell", at, radius: float) -> None:
    """The hole a headlamp sits in, `at` its middle seen from the front. Without it the panel stands before the lamp's bowl, and one
    sees paint behind the glass. Draw it with the other curves; the piece inside gets no seed, so it is left out."""
    ring = [(at[0] + math.cos(a) * radius * 1.03, at[1] + math.sin(a) * radius * 1.03) for a in np.linspace(0, math.tau, 121)[:-1]]
    line = shell.lift("front", ring)
    shell.curve(f"lamp {at[0]:.2f} {at[1]:.2f}", line, [Leg((-0.0040, 0), (0.0, -0.0300), "black", (1, 0), (1, 0))], -0.0040, inside=line.mean(0), chord=0.0012)


def headlamp(centre, axis, radius: float = 0.085, stand: float = 0.017, segments: int = 32, depth: float = 0.0, painted: bool = True) -> Faces:
    """A headlamp let into its pod (`lamp_hole`): a rolled bright rim with its screw on a thin rubber ring and a painted barrel (`painted`: in the body's colour), ribbed glass, and behind the glass
    the silvered bowl, the bulb and the cap that shades it. `centre` is where its axis meets the body."""
    r, c, depth = radius, np.asarray(centre, float), depth or radius * 0.78
    m = frame(axis)
    out = turned(c, axis, [("paint" if painted else "night", [(r * 1.118, -0.028), (r * 1.118, stand * 0.02)]), ("rubber", [(r * 1.130, stand * 0.0), (r * 1.130, stand * 0.20), (r * 1.095, stand * 0.30)]), ("chrome", [(r * 1.098, stand * 0.24), (r * 1.092, stand * 0.66), (r * 1.050, stand), (r * 1.000, stand * 0.98), (r * 0.968, stand * 0.74), (r * 0.960, stand * 0.35)])], segments)
    # The glass: a dome with a flat rim.
    out.extend(turned(c, axis, [("lens", [(r * 0.958, stand * 0.45), (r * 0.90, stand * 0.80), (r * 0.72, stand * 1.30), (r * 0.42, stand * 1.72), (0.0, stand * 1.92)])], segments))
    # The bowl is a parabola. It is seen from its open side, so its profile runs inwards and back.
    bowl = [(r * 0.955 * math.sqrt(1 - t), stand * 0.40 - depth * t) for t in (0.0, 0.14, 0.36, 0.62, 0.86)] + [(0.0, stand * 0.40 - depth)]
    out.extend(turned(c, axis, [("silver", bowl)], segments * 3 // 4))
    out.extend(turned(c, axis, [("bakelite", [(0.012, -depth * 0.90), (0.014, -depth * 0.70), (0.010, -depth * 0.55), (0.0, -depth * 0.50)])], 8))
    out.extend(turned(c, axis, [("silver", [(0.0130, -depth * 0.52), (0.0140, -depth * 0.36), (0.010, -depth * 0.24), (0.0, -depth * 0.20)])], 10))
    return out.extend(dome(c - m[1] * r * 1.050 + m[2] * stand * 0.96, m[2] - m[1] * 0.3, 0.0042))


def free_lamp(at, axis, radius: float, token: str = "paint") -> Faces:
    """A headlamp in a bowl of its own, as it stands on a foot or an arm: `at` the middle of its rim."""
    r = radius
    out = headlamp(at, axis, r, stand=0.018)
    return out.extend(turned(at, axis, [(token, [(0.0, -r * 1.735), (r * 0.30, -r * 1.694), (r * 0.66, -r * 1.449), (r * 0.94, -r), (r * 1.08, -r * 0.531), (r * 1.118, -0.028)])], 24))


def lettering(s: BodyShell, token: str, z: float, y: float, half: float, tall: float) -> Faces:
    """A painted sign on both flanks round (z, y): it follows the panel, and it reads forwards on either side."""
    u0, v0, u1, v1 = rect(token)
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


def dome(at, axis, radius: float, token: str = "chrome", segments: int = 8) -> Faces:
    """A round-headed screw or bolt."""
    r = radius
    return turned(at, axis, [(token, [(r, -r * 0.4), (r * 0.94, r * 0.25), (r * 0.60, r * 0.58), (0.0, r * 0.70)])], segments)


def small_lamp(centre, axis, radius: float, token: str, stretch=(1.0, 1.0), up=(0, 1, 0), stand: float = 0.024, segments: int = 24) -> Faces:
    """A side, turn or tail lamp: a rubber pad on the paint, a cast bright foot, a domed coloured glass in its rim."""
    r = radius
    return turned(centre, axis, [
        ("rubber", [(r * 1.36, -0.022), (r * 1.36, stand * 0.10), (r * 1.29, stand * 0.17)]),
        ("chrome", [(r * 1.29, stand * 0.15), (r * 1.26, stand * 0.34), (r * 1.13, stand * 0.56), (r * 1.02, stand * 0.66), (r * 0.97, stand * 0.58)]),
        (token, [(r * 0.97, stand * 0.56), (r * 0.93, stand * 0.92), (r * 0.72, stand * 1.28), (r * 0.40, stand * 1.50), (0.0, stand * 1.58)]),
    ], segments, stretch, up)


def bumper(shell: Shell, front: bool, y: float, off: float, reach: float, count: int = 17, height: float = 0.088, token: str = "chrome", stiff: int = 7) -> tuple[Faces, np.ndarray]:
    """A pressed blade that follows the body at one height, `off` metres before it, round to where the wing's side begins.

    `reach` is the z where it ends. Returns the whole blade and its line, middle plane first, on the left side."""
    end = shell.ends[1 if front else 0]
    dense = shell.lift("around", [(s, y) for s in np.linspace(end, shell.around(shell.lift("side", [(reach, y)])[0]), 160)])
    n = shell.field.normal(dense)
    n[:, 1] = 0
    line = dense + unit(n) * off
    line[0, 0] = 0
    s = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(line, axis=0), axis=1))])
    # Through few points, and never hollow: the blade is stiffer than the body behind it, and spans the dip between nose and wing.
    keep = [0]
    while keep[-1] < len(line) - 1:
        here = line[keep[-1]]
        rest = line[keep[-1] + 1 :] - here
        keep.append(keep[-1] + 1 + int(np.argmin(np.arctan2(-rest[:, 2] * (1 if front else -1), rest[:, 0]))))
    line = np.stack([np.interp(s, s[keep], line[keep, i]) for i in range(3)], -1)
    s = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(line, axis=0), axis=1))])
    knots = np.linspace(0, s[-1], stiff)
    k = [np.interp(knots, s, line[:, i]) for i in range(3)]
    mirror = lambda v, sign: list(zip(-knots[:0:-1], sign * v[:0:-1])) + list(zip(knots, v))  # noqa: E731
    fx, fz = Spline(*mirror(k[0], -1)), Spline(*mirror(k[2], 1))
    whole = knots[-1]
    half = np.concatenate([np.linspace(0, whole - 0.075, count), whole - 0.075 * (1 - np.sin(np.linspace(0, math.pi / 2, 9)[1:]))])
    t = np.concatenate([-half[:0:-1], half])
    middle = len(half) - 1
    path = np.stack([fx(t), np.full_like(t, y), fz(t)], -1)
    along = unit(np.gradient(path, axis=0))
    out = unit(np.cross(along, (0, 1.0, 0)))
    if out[middle][2] * (1 if front else -1) < 0:
        out = -out
    # The ends are rounded and turned in towards the wing.
    near = np.clip((whole - np.abs(t)) / 0.075, 0, 1)
    round_off = np.sqrt(np.clip(1 - (1 - near) ** 2, 0.0, 1))
    path = path - out * (0.030 * (1 - near) ** 2)[:, None]
    h = height / 2
    side = [(-0.014, 1.0), (0.006, 0.95), (0.0190, 0.70), (0.0236, 0.30)]
    blade = [(a, -h * b) for a, b in side] + [(0.0265, 0.0)] + [(a, h * b) for a, b in side[::-1]]
    lift = np.array([0, 1.0, 0]) * ((1 - 0.16 * (np.abs(t) / whole) ** 3) * (0.10 + 0.90 * round_off))[:, None]
    thick = out * (0.25 + 0.75 * round_off)[:, None]
    faces = swept(path, thick, lift, blade, token, caps=False)
    faces.extend(swept(path, out, lift, [(-0.012, h * 0.96), (-0.012, -h * 0.96)], "steel", caps=False))
    for e in (0, -1):
        q = np.array([path[e] + thick[e] * a + lift[e] * b for a, b in blade])
        faces.extend(sheet(q, token, along[e] * (-1 if e == 0 else 1)))
    path = path[middle:]
    shell.bumpers.append((path, front, height))  # where a night's snow finds them
    return faces, path


def on_bumper(path: np.ndarray, y: float, token: str, size=sheets.PLATE) -> Faces:
    """A number plate screwed before the front blade, wherever over its width that stands out most."""
    x = np.linspace(0, size[0] / 2, 8)
    z = float(np.interp(x, path[:, 0], path[:, 2]).max())
    out = lens_plate((0, y - 0.004, z + 0.030), (0, 0, 1), (0, 1, 0), token, size)
    for side in (-1, 1):  # two bolts, with their irons round the blade
        out.extend(dome((side * size[0] * 0.44, y - 0.004 + size[1] * 0.40, z + 0.036), (0, 0, 1), 0.0055))
        out.extend(rod([(side * size[0] * 0.40, y, z + 0.030), (side * size[0] * 0.40, y, z + 0.005)], 0.009, "steel", 6, caps=False))
    return out


def overrider(at, sign: float = 1.0, segments: int = 12, token: str = "chrome") -> Faces:
    """The upright horn on a bumper with a rubber strip down its front. `at`: a point of the blade's line; `sign`: +1 in front."""
    at = np.asarray(at, float)
    out = turned(at, (0, 1, 0), [(token, [(0.0, -0.080), (0.012, -0.077), (0.021, -0.066), (0.027, -0.040), (0.0290, 0.0), (0.0270, 0.040), (0.0205, 0.068), (0.011, 0.082), (0.0, 0.086)])], segments, (1.0, 1.55), up=(0, 0, 1))
    y = np.linspace(-0.046, 0.050, 9)
    z = np.sqrt(np.clip(1 - (y / 0.088) ** 2, 0, 1)) * 0.0290 * 1.55
    line = at + np.stack([np.zeros_like(y), y, sign * (z - 0.0015)], -1)
    return out.extend(swept(line, (sign, 0, 0), (0, 0, sign), [(0.0065, -0.004), (0.0060, 0.0040), (0.0030, 0.0060), (-0.0030, 0.0060), (-0.0060, 0.0040), (-0.0065, -0.004)], "rubber"))


def spear(line, up, width: float, height: float, foot: float = 0.0015, tail: float = 0.35, token: str = "chrome") -> Faces:
    """A bright strip lying on a panel, rounded at its head and drawn out to a point: `line` on the surface, `up` its normals.
    Its foot is sunk `foot` metres into the paint, so it never hovers."""
    p = np.asarray(line, float)
    s = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(p, axis=0), axis=1))])
    head = np.sqrt(np.clip(1 - (1 - np.clip(s / width, 0, 1)) ** 2, 0, 1))
    size = np.maximum(head * (1 - (1 - tail) * (s / s[-1])) * np.sqrt(np.clip((s[-1] - s) / (3 * width), 0, 1)), 0.03)
    t = unit(np.gradient(p, axis=0))
    u = unit(np.asarray(up, float))
    side = unit(np.cross(u, t))
    w = width / 2
    q = [(w, -0.0), (w * 0.86, height * 0.55), (w * 0.45, height * 0.92), (0, height), (-w * 0.45, height * 0.92), (-w * 0.86, height * 0.55), (-w, -0.0)]
    return swept(p - u * foot, side * size[:, None], u * size[:, None], q, token)


def door_handle(p, n, along, token: str = "chrome", length: float = 0.115) -> Faces:
    """A pull handle standing off its panel."""
    p, n, a = np.asarray(p, float), unit(n), unit(along)
    up = np.cross(n, a)
    line = [p - a * length * 0.42 - n * 0.004, p - a * length * 0.42 + n * 0.020, p - a * length * 0.30 + n * 0.033, p + a * length * 0.40 + n * 0.034, p + a * length * 0.58 + n * 0.026]
    path = np.array(line)
    t = unit(np.gradient(path, axis=0))
    side = np.cross(t, up)
    q = [(0.007, -0.006), (0.007, 0.006), (0, 0.010), (-0.006, 0.0), (0, -0.010), (0.007, -0.006)]
    return swept(path, side, up, q, token)


def lens_plate(centre, normal, up, token: str, size=sheets.PLATE) -> Faces:
    """A number plate with its pressed edge; the figures read from the side `normal` points to."""
    m = frame(normal, up)
    w, h = size[0] / 2, size[1] / 2
    c = np.asarray(centre, float)
    corner = lambda x, y, z: c + np.array([x, y, z]) @ m  # noqa: E731
    out = plate([corner(-w, -h, 0.003), corner(w, -h, 0.003), corner(w, h, 0.003), corner(-w, h, 0.003)], token, m[2])
    for (ax, ay), (bx, by), n in (((-w, -h), (w, -h), (0, -1, 0)), ((w, -h), (w, h), (1, 0, 0)), ((w, h), (-w, h), (0, 1, 0)), ((-w, h), (-w, -h), (-1, 0, 0))):
        out.extend(sheet([corner(ax, ay, -0.004), corner(bx, by, -0.004), corner(bx, by, 0.003), corner(ax, ay, 0.003)], "steel", np.array(n, float) @ m))
    return out.extend(sheet([corner(w, -h, -0.004), corner(-w, -h, -0.004), corner(-w, h, -0.004), corner(w, h, -0.004)], "steel", -m[2]))


def dashboard(half: float, z: float, y: float, height: float, depth: float, half_front: float, dial_x: float, token: str = "paint") -> Faces:
    """A pressed dashboard: its face at `z`, `y` its upper edge, and the shelf that runs forward under the screen, narrower there.
    The instruments sit before the driver at `dial_x`. All of it has to stay inside the lining, or it shows beside the bonnet."""
    out = swept([(-half, 0, z), (half, 0, z)], (0, 0, -1), (0, 1, 0), [(-0.04, y - height), (0.012, y - height * 0.86), (0.026, y - height * 0.26), (0.006, y)], token, caps=False)
    out.extend(sheet([(-half, y, z - 0.006), (half, y, z - 0.006), (half_front, y + 0.022, z + depth), (-half_front, y + 0.022, z + depth)], token, (0, 1, 0)))
    x0, x1, y0, y1 = dial_x - 0.13, dial_x + 0.13, y - height * 0.80, y - height * 0.22
    return out.extend(plate([(x1, y0, z - 0.029), (x0, y0, z - 0.029), (x0, y1, z - 0.030), (x1, y1, z - 0.030)], "instruments", (0, 0, -1), (0, 0.1, 1, 0.9)))


def steering_wheel(centre, axis, radius: float = 0.200, segments: int = 12) -> Faces:
    """`segments`: more for one that stands in the open."""
    m = frame(axis)
    a = np.linspace(0, math.tau, segments + 1)
    path = np.asarray(centre, float) + np.stack([np.cos(a), np.sin(a), np.zeros_like(a)], -1) @ m * radius
    out_dir = np.stack([np.cos(a), np.sin(a), np.zeros_like(a)], -1) @ m
    r = 0.0105
    faces = swept(path, out_dir, m[2], [(r * math.cos(t), r * math.sin(t)) for t in np.linspace(0, math.tau, 5 if segments < 20 else 7)], "bakelite", caps=False)
    for k in (20, 160, 270):
        d = np.array([math.cos(math.radians(k)), math.sin(math.radians(k)), 0]) @ m
        faces.extend(rod([np.asarray(centre) - m[2] * 0.03 + d * 0.02, np.asarray(centre) + d * (radius - 0.004)], 0.006, "chrome", 4, caps=False))
    faces.extend(turned(np.asarray(centre) - m[2] * 0.035, m[2], [("bakelite", [(0.036, 0.0), (0.030, 0.014), (0.0, 0.020)])], 10))
    return faces.extend(rod([np.asarray(centre) - m[2] * 0.03, np.asarray(centre) - m[2] * 0.42], 0.018, "black", 6, caps=False))


# --- snow ---------------------------------------------------------------------------------------


class Snow(Faces):
    """Lying snow. It knows the body it lies on and its own surfaces, so that what it hides can be left out (`uncovered`)."""

    def __init__(self, body: Field):
        super().__init__()
        self.body, self.tops = body, []


def mound(centre, half, height: float, power: float = 3.0, wobble=(), slope: float = 0.20):
    """Lying snow seen from above: round `centre` (x, z) with half sizes `half`, `height` metres thick in the middle.

    It thins out over `slope` metres towards a frayed edge and ends in a rounded lip a finger high, twice that where it has crept
    downhill, so it follows the panel instead of lying on it like a cushion. Returns three functions: the thickness at a point, how far
    a point is from the edge (0 at the edge, 1 a hand and a half further in), and the outline at an angle.
    `wobble`: (waves, amount, phase).
    """
    frayed = (*wobble, (17, 0.0075, 0.7 + centre[1]), (29, 0.0050, 2.1 - centre[1]), (47, 0.0030, 4.0))
    even = min(1.0, 2.6 / max(half))  # the waves are shares of the size: on a roof longer than the post coach's they would become teeth
    downhill = math.copysign(1.0, centre[1]) if abs(centre[1]) > 0.8 else 0.0

    def reach(angle):
        return 1 + even * sum(a * np.sin(k * angle + f) for k, a, f in frayed)

    def inside(p):
        x, z = np.abs(p[:, 0]) - centre[0], p[:, 2] - centre[1]
        e = (np.abs(x / half[0]) ** power + np.abs(z / half[1]) ** power) ** (1 / power)
        return np.maximum(1 - e / reach(np.arctan2(z / half[1], x / half[0])), 0) * min(half)

    def eased(t):
        t = np.clip(t, 0, 1)
        return t * t * (3 - 2 * t)

    def thickness(p):
        deep = inside(p)
        lip = min(0.017, height * 0.45) * (1 + 0.8 * downhill * np.clip((p[:, 2] - centre[1]) / half[1], -1, 1) * (downhill * (p[:, 2] - centre[1]) > 0))
        x, z = np.abs(p[:, 0]), p[:, 2]
        lumps = 1 + 0.10 * np.sin(x * 7.1 + 1.0) * np.sin(z * 5.3) + 0.06 * np.sin(z * 11.7 + x * 4.0) + 0.035 * np.sin(x * 23.0 + z * 9.0) * np.sin(z * 19.0 - x * 6.0)
        return lip * np.sqrt(np.clip(1 - (1 - np.clip(deep / 0.022, 0, 1)) ** 2, 0, 1)) + np.maximum(height - lip, 0) * eased(deep / slope) * lumps + ridge(p) * eased(deep / slope)

    def ridge(p):  # over a bonnet's middle the bright strip still shows as a soft rise
        return (0.011 if downhill > 0 and centre[0] == 0 else 0.0) * np.exp(-((p[:, 0] / 0.045) ** 2))

    def outline(angle, inner: float = 0.997):
        c, s = np.cos(angle), np.sin(angle)
        d = (np.abs(c) ** power + np.abs(s) ** power) ** (-1 / power) * reach(angle) * inner
        return np.stack([centre[0] + c * d * half[0], centre[1] + s * d * half[1]], -1)

    return thickness, lambda p: eased(inside(p) / 0.16), outline


def evened(body: Field, centre):
    """Metres of snow at `centre` (x, z) -> what the body's distance reads that far up. Above a very square top the distance flattens out, and snow
    drawn by it alone stands twice as thick as asked. Up to a squareness of 6 the two are the same to a few millimetres and nothing is changed."""
    p = body.trace(np.array([[centre[0], 0.3, centre[1]]]), np.array([[0, 1.0, 0]]))
    lies_on = min(body.solids, key=lambda s: abs(float(s.distance(p)[0])))
    if lies_on.up <= 6:
        return lambda t: t
    n, high = 0.4 * lies_on.up, float((lies_on.top.near(p[:, 2]) - lies_on.waist.near(p[:, 2]))[0])
    return lambda t: high * ((1 + t / high) ** n - 1) / (n * (1 + t / high) ** (n - 1))


def snow_caps(body: Field, chart: dict, *caps) -> Snow:
    """Snow lying on a body, both sides. A cap: (centre (x, z), half sizes, thickness, power, wobble), over the middle plane or, with
    x > 0, one on each side. It fills the valleys between the panels: its top is a much softer body than the one below."""
    out, bare = Snow(body), body.smooth()
    filled = Field(*[replace(s, blend=s.blend + 0.14) for s in bare.solids], features=bare.features)
    for centre, half, height, power, wobble in caps:
        thickness, well_in, outline = mound(centre, half, height, power, wobble, min(0.20, 0.75 * min(half)))
        even = evened(bare, centre)

        top = bare.grown(lambda p, t=thickness, w=well_in, even=even: even(t(p)) + w(p) * np.clip(bare(p) - filled(p), 0, 0.09))
        s = BodyShell(top, **{"chord": 0.0021, "sizes": (0.024, 0.090), "turn": 0.30, **chart})  # a long roof may ask for a coarser net in its chart
        middle = centre[0] == 0
        ring = outline(np.linspace(math.pi / 2, -math.pi / 2, 480) if middle else np.linspace(0, math.tau, 481)[:-1])
        if middle:
            ring[[0, -1], 0] = 0.0
        rim = s.curve("rim", s.lift("top", ring), [], 0.0, closed=not middle, inside=(centre[0], 1.6, centre[1]), chord=0.0035)
        s.seed("top", (max(centre[0], 0.02), centre[1]), "snow")
        out.extend(s.build())
        # The snow ends in a lip 8 to 14 mm high. A skirt from its edge down into the body closes it: without one the shadow under the snow shows as a black line.
        n = bare.normal(rim.points)
        foot = bare.onto(rim.points) - n * 0.010
        foot[rim.points[:, 0] == 0.0, 0] = 0.0
        away = unit(n * 0.3 - rim.inward)
        along = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(rim.points, axis=0), axis=1))]) / 2.0
        turn = [*range(len(along)), *([0] if rim.closed else [])]
        along = np.append(along, along[-1] + np.linalg.norm(rim.points[0] - rim.points[-1]) / 2.0)[: len(turn)]
        out.grid(np.stack([foot, rim.points])[:, turn], np.stack([away, away])[:, turn], np.stack([np.stack([along, np.full_like(along, v)], -1) for v in (0.0, 0.010)]), "snow")
        out.tops.append(top)
    return out.extend(out.mirrored())


def uncovered(faces: Faces, snow: Snow) -> Faces:
    """`faces` without what lies wholly under the snow. The inside of the car stays."""
    count = np.array([len(p) for p in faces.points])
    p = np.concatenate(faces.points)
    below = snow.body.smooth()(p)
    outside = below > -0.016
    hidden = np.zeros(len(count), bool)
    first = np.concatenate([[0], np.cumsum(count)[:-1]])
    for top in snow.tops:
        depth = top(p)
        hidden |= np.logical_and.reduceat(outside & (depth < -0.006) & (below - depth > 0.010), first)  # snow must lie there: a pane is 9 mm deep without any
    out = Faces()
    for k in np.flatnonzero(~hidden):
        out.points.append(faces.points[k])
        out.normals.append(faces.normals[k])
        out.uvs.append(faces.uvs[k])
        out.materials.append(faces.materials[k])
    return out


def snow_ledge(path, out, width: float, height: float, both: bool = True) -> Faces:
    """The little that stays on a ledge: a ridge along `path`, `out` pointing off the body, that runs out at its ends.
    With `both` it is mirrored to the other side."""
    path = np.asarray(path, float)
    s = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(path, axis=0), axis=1))])
    t = s / s[-1]
    ends = np.minimum(1, np.minimum(s, s[-1] - s) / min(0.12, s[-1] * 0.4)) if path[0][0] > 1e-6 or not both else np.minimum(1, (s[-1] - s) / 0.12)
    size = (0.12 + 0.88 * np.sqrt(np.clip(ends, 0, 1))) * (1 + 0.18 * np.sin(23 * t + 5 * path[:, 0]) + 0.10 * np.sin(51 * t))
    o = np.broadcast_to(np.asarray(out, float), path.shape)
    # Its foot is sunk into the body, so no light shows under it.
    ridge = swept(path, o * size[:, None], np.array([0, 1.0, 0]) * size[:, None], [(width, -height * 0.25), (width * 0.62, height * 0.80), (-width * 0.25, height * 0.85)], "snow", caps=False)
    return ridge.extend(ridge.mirrored()) if both else ridge


def window_ledge(shell: "BodyShell", curve, width: float = 0.030, height: float = 0.022, part: float = 0.92) -> Faces:
    """Snow along the lower edge of a window. `part` of its width is covered."""
    line = shell.edge(curve, 0.004, 0.004)
    n = curve.normals.copy()
    low = line[:, 1] < line[:, 1].min() + 0.045
    if curve.closed:  # begin the run where the lower edge begins
        k = next(i for i in range(len(line)) if low[i] and not low[i - 1])
        line, n, low = np.roll(line, -k, 0), np.roll(n, -k, 0), np.roll(low, -k)
    line, n = line[low], n[low]
    n[:, 1] = 0
    return snow_ledge(line, unit(n), width, height)


# A sign painter's capitals, 1 high: (width, bare edges left and right that decide the spacing, bars). A bar is a line down its middle, `STROKE` broad, or, as a
# tuple, its two edges. Bars touch and never overlap: two in one plane shade each other.
STROKE = 0.170


def _bow(cx: float, cy: float, rx: float, ry: float, start: float, end: float, steps: int):
    return [(cx + rx * math.cos(math.radians(a)), cy + ry * math.sin(math.radians(a))) for a in np.linspace(start, end, steps)]


def _capitals() -> dict:
    h, top, mid = STROKE / 2, 1 - STROKE / 2, 0.510
    ry = (top - 0.500) / 2
    w, lean = 0.180, 0.330  # an A's leg: its level width, and how far it leans over its height
    apex, inner = (0.430 - w) / lean, lambda y: w + lean * y
    steep = 0.322  # how high an N's slanted bar is where it meets a stem: as broad as the stems, measured across it
    return {
        "A": (0.860, 0.015, 0.015, [([(0.0, 0.0), (lean * apex, apex), (lean, 1.0)], [(w, 0.0), (0.430, apex), (0.430, 1.0)]), ([(0.860 - w, 0.0), (0.430, apex), (0.430, 1.0)], [(0.860, 0.0), (0.860 - lean * apex, apex), (0.860 - lean, 1.0)]),
                                     ([(inner(0.350), 0.350), (0.860 - inner(0.350), 0.350)], [(inner(0.200), 0.200), (0.860 - inner(0.200), 0.200)])]),
        "E": (0.610, 0.095, 0.050, [[(h, 0.0), (h, 1.0)], [(STROKE, top), (0.600, top)], [(STROKE, mid), (0.560, mid)], [(STROKE, h), (0.610, h)]]),
        "F": (0.590, 0.095, 0.025, [[(h, 0.0), (h, 1.0)], [(STROKE, top), (0.590, top)], [(STROKE, mid - 0.02), (0.540, mid - 0.02)]]),
        "H": (0.740, 0.095, 0.095, [[(h, 0.0), (h, 1.0)], [(0.740 - h, 0.0), (0.740 - h, 1.0)], [(STROKE, mid), (0.740 - STROKE, mid)]]),
        "I": (STROKE, 0.095, 0.095, [[(h, 0.0), (h, 1.0)]]),
        "N": (0.760, 0.095, 0.095, [[(h, 0.0), (h, 1.0)], [(0.760 - h, 0.0), (0.760 - h, 1.0)], ([(STROKE, 1.0), (0.760 - STROKE, steep)], [(STROKE, 1.0 - steep), (0.760 - STROKE, 0.0)])]),
        "R": (0.720, 0.095, 0.025, [[(h, 0.0), (h, 1.0)], [(STROKE, top), (0.420, top), *_bow(0.420, (top + 0.460) / 2, 0.205, (top - 0.460) / 2, 78, -78, 7), (0.420, 0.460), (STROKE, 0.460)],
                                    [(0.395, 0.375), (0.620, 0.0)]]),
        "S": (0.680, 0.050, 0.050, [[*_bow(0.340, top - ry, 0.255, ry, 22, 270, 11), *_bow(0.340, h + ry, 0.255, ry, 90, -158, 11)[1:]]]),
        "T": (0.660, 0.020, 0.020, [[(0.0, top), (0.660, top)], [(0.330, 0.0), (0.330, 1 - STROKE)]]),
    }


def sign_writing(shell: "BodyShell", text: str, z: float, y: float, cap: float, token: str, off: float = 0.0025, word: float = 0.42) -> Faces:
    """`text` in capitals `cap` metres high, painted on both flanks with its middle at (z, y), forwards on each. Flat shapes in one colour: every bar is as
    broad as the next, the ground is the body's own paint, and no map is needed. Letters end level: a slanted bar is cut off at the line it stands on."""
    glyphs, at, bars = _capitals(), 0.0, []
    for g in text:
        if g == " ":
            at += word
            continue
        wide, before, after, strokes = glyphs[g]
        at += before
        for line in strokes:
            if isinstance(line, tuple):
                bars.append(tuple(np.array(edge, float) + (at, 0) for edge in line))
                continue
            p = np.array(line, float)
            d = unit(np.diff(p, axis=0))
            t = unit(np.concatenate([d[:1], d[:-1] + d[1:], d[-1:]]))
            m = np.stack([-t[:, 1], t[:, 0]], -1) * STROKE / 2 / np.clip(np.einsum("ij,ij->i", t, np.concatenate([d, d[-1:]])), 0.5, 1)[:, None]
            if len(p) == 2 and abs(d[0, 0]) > 1e-6 and abs(d[0, 1]) > 1e-6:  # slanted: level ends
                m = np.array([[-STROKE / 2 / abs(d[0, 1]) * math.copysign(1, d[0, 1]), 0.0]] * 2)
            bars.append((p + m + (at, 0), p - m + (at, 0)))
        at += wide + after
    u0, v0, u1, v1 = rect(token)
    clean = np.array([(u0 + u1) / 2, v0 + 0.90 * (v1 - v0)])  # above the road's dirt; letters in a large part's own material simplify with it
    out = Faces()
    for way in (1, -1):
        for above, below in bars:
            q = np.concatenate([below, above]) - (at / 2, 0.5)
            p = shell.lift("side", np.stack([z - way * q[:, 0] * cap, y + q[:, 1] * cap], -1))
            n = shell.field.normal(p)
            out.grid(((p + n * off) * (way, 1, 1)).reshape(2, -1, 3), (n * (way, 1, 1)).reshape(2, -1, 3), (clean + q * cap / 4.0).reshape(2, -1, 2), token)
    return out


def bumper_ledge(path: np.ndarray, front: bool, height: float = 0.088) -> Faces:
    """Snow on a bumper's upper edge. `path` as `bumper` returns it."""
    along = unit(np.gradient(path, axis=0))
    out = unit(np.cross(along, (0, 1.0, 0)))
    if out[0][2] * (1 if front else -1) < 0:
        out = -out
    out[0] = (0, 0, 1 if front else -1)
    return snow_ledge(path + np.array([0, height * 0.42, 0]) - out * 0.006, out, 0.026, 0.030)


def night_of_snow(body: Field, chart: dict, shell: "BodyShell", *caps) -> Snow:
    """What lies on a parked car in the morning: `caps` on its upper panels, a little on every window's lower edge and on the bumpers."""
    out = snow_caps(body, chart, *caps)
    for curve in shell.curves:
        if any(curve.legs is section for section in SILLS):
            out.extend(window_ledge(shell, curve))
    for path, front, height in shell.bumpers:
        out.extend(bumper_ledge(path, front, height))
    return out


# --- more that is bolted on ---------------------------------------------------------------------


def wipers(shell: Shell, pivot, elbow, tip) -> Faces:
    """One wiper, given by three places (x, y) as seen from the front: its spindle, where the arm holds the blade, the blade's end.
    The blade lies on the glass along its whole length, as far past the arm as the arm is from its end."""
    e, t = np.array(elbow, float), np.array(tip, float)
    a = shell.lift("front", [pivot])[0]
    line = shell.lift("front", np.linspace(2 * e - t, t, 9))
    n = shell.field.normal(line)
    na = shell.field.normal(a[None])[0]
    out = turned(a, na, [("chrome", [(0.0115, -0.002), (0.0110, 0.0060), (0.0080, 0.0130), (0.0065, 0.0190), (0.0, 0.0200)])], 12)
    b, nb = line[4], n[4]
    out.extend(rod([a + na * 0.014, a * 0.6 + b * 0.4 + na * 0.024, b + nb * 0.016], 0.0036, "steel", 6))
    out.extend(swept(line + n * GLASS_IN * 0.6, np.cross(unit(np.gradient(line, axis=0)), n), n, [(0.0030, 0.001), (0.0028, 0.0105), (-0.0028, 0.0105), (-0.0030, 0.001)], "rubber"))
    return out.extend(swept((line + n * GLASS_IN * 0.6)[1:-1], np.cross(unit(np.gradient(line, axis=0)), n)[1:-1], n[1:-1], [(0.0042, 0.0100), (0.0036, 0.0150), (-0.0036, 0.0150), (-0.0042, 0.0100)], "steel"))


def mirror(shell: Shell, z: float, y: float) -> Faces:
    """The driver's round mirror on a bent stalk, on the left door."""
    p, n = shell.place("side", z, y)
    head = p + (0.095, 0.075, 0.015)
    out = rod([p, p + (0.045, 0.030, 0.012), head + (-0.02, -0.012, 0.004)], 0.005, "chrome", 5, caps=False)
    return out.extend(turned(head, unit((-0.12, 0.02, -1)), [("chrome", [(0.0, -0.030), (0.036, -0.016), (0.050, 0.0), (0.050, 0.004)]), ("chrome", [(0.050, 0.004), (0.0, 0.005)])], 12))


def lid_hinge(p, n, along, token: str = "chrome") -> Faces:
    """An outside hinge of a boot or a bonnet: two leaves screwed to the panels and a barrel over the gap between them."""
    p, n, a = np.asarray(p, float), unit(n), unit(along)
    across = unit(np.cross(n, a))
    # Slim: a barrel no wider than its leaves, or it looks like a cross from a few metres.
    out = rod([p - across * 0.0135 + n * 0.006, p + across * 0.0135 + n * 0.006], 0.0068, token, 8)
    for way, long in ((1, 0.064), (-1, 0.040)):
        q = p + a * way * long * 0.5
        out.extend(swept([q - a * long * 0.5 + n * 0.0005, q + a * long * 0.5 + n * 0.0005], across, n, [(0.0120, -0.004), (0.0112, 0.0030), (0.0070, 0.0056), (-0.0070, 0.0056), (-0.0112, 0.0030), (-0.0120, -0.004)], token))
        out.extend(dome(p + a * way * (long - 0.013) + n * 0.0056, n, 0.0036))
    return out


def lock(p, n) -> Faces:
    """A keyhole in its bright rosette."""
    out = turned(p, n, [("chrome", [(0.0105, -0.002), (0.0100, 0.0030), (0.0070, 0.0042), (0.0, 0.0042)])], 14)
    m = frame(n)
    c = np.asarray(p, float) + m[2] * 0.0050
    return out.extend(sheet([c + m[0] * a + m[1] * b for a, b in ((-0.0010, -0.0045), (0.0010, -0.0045), (0.0010, 0.0045), (-0.0010, 0.0045))], "gap", m[2]))


def badge(p, n, radius: float = 0.026) -> Faces:
    """A round red enamel badge in a bright ring with two peaks on it: invented, no maker's."""
    r = radius
    return turned(p, n, [("chrome", [(r * 1.12, -0.004), (r * 1.10, 0.0040), (r * 1.00, 0.0062), (r * 0.90, 0.0050)]), ("tail", [(r * 0.90, 0.0050), (r * 0.55, 0.0068), (0.0, 0.0074)])], 28).extend(peak(p, n, r * 0.62))


def peak(p, n, size: float) -> Faces:
    """Two bright peaks on a badge: the resort's own sign, a mountain."""
    m = frame(n)
    c = np.asarray(p, float) + m[2] * 0.0088
    out = Faces()
    for points in (((-1.0, -0.55), (0.35, -0.55), (-0.25, 0.75)), ((0.05, -0.55), (1.0, -0.55), (0.45, 0.30))):
        out.extend(sheet([c + (m[0] * a + m[1] * b) * size for a, b in points], "chrome", m[2]))
    return out


def tail_pipe(a, b, radius: float) -> Faces:
    """An exhaust pipe with its wall and its sooty inside."""
    a, b = np.asarray(a, float), np.asarray(b, float)
    out = rod([a, b], radius, "steel", 18, caps=False)
    r = radius
    return out.extend(turned(b, b - a, [("steel", [(r, 0.0), (r * 0.86, 0.0008)]), ("black", [(r * 0.86, 0.0), (r * 0.84, -0.060)]), ("gap", [(r * 0.84, -0.060), (0.0, -0.062)])], 18))


def inside_mirror(at) -> Faces:
    """The mirror under the roof's front edge, its glass towards the driver."""
    c = np.asarray(at, float)
    out = turned(c, (0.12, -0.10, -1.0), [("bakelite", [(0.0, -0.016), (0.030, -0.010), (0.036, 0.0)]), ("chrome", [(0.036, 0.0), (0.0, 0.001)])], 20, (2.4, 0.85))
    return out.extend(rod([c + (0, 0.004, 0.012), c + (0, 0.050, 0.040)], 0.004, "chrome", 8, caps=False))


def sun_visor(at, width: float) -> Faces:
    """A padded visor folded up under the roof."""
    return cushion(np.asarray(at, float), (width, 0.016, 0.115), "cloth", 0.003, pitched(-14), 0.012)


def filler_cap(p, n) -> Faces:
    """A screwed fuel cap in its rubber ring."""
    return turned(p, n, [("rubber", [(0.044, -0.014), (0.0435, 0.0015), (0.038, 0.0025)]), ("chrome", [(0.0365, 0.001), (0.0360, 0.0065), (0.0320, 0.0100), (0.0160, 0.0120), (0.0, 0.0123)])], 28)


def quarter_light(shell: Shell, low, high) -> Faces:
    """The post of a hinged quarter-light in a door's glass: `low` and `high` as (z, y) seen from the side, and its little catch."""
    line = np.linspace(np.array(low, float), np.array(high, float), 7)
    p = shell.lift("side", line)
    n = shell.field.normal(p)
    t = unit(np.gradient(p, axis=0))
    out = swept(p + n * GLASS_IN, np.cross(t, n), n, [(0.0095, -0.004), (0.0080, 0.0035), (0.0035, 0.0065), (-0.0035, 0.0065), (-0.0080, 0.0035), (-0.0095, -0.004)], "chrome", caps=False)
    return out.extend(swept((p + n * GLASS_IN)[::-1], np.cross(-t, -n)[::-1], -n[::-1], [(0.0095, -0.004), (0.0035, 0.0060), (-0.0035, 0.0060), (-0.0095, -0.004)], "rubber", caps=False))


def rim_of(shell: Shell, line, width: float, height: float, token: str = "night") -> Faces:
    """A rolled rim bolted round a wheel arch, `line` its middle in the side view."""
    p = shell.lift("side", line)
    n = shell.field.normal(p)
    side = unit(np.cross(unit(np.gradient(p, axis=0)), n))
    w = width / 2
    return swept(p, side, n, [(w, -0.004), (w * 0.96, height * 0.45), (w * 0.60, height * 0.90), (0.0, height), (-w * 0.60, height * 0.90), (-w * 0.96, height * 0.45), (-w, -0.004)], token)


def on_glass(shell: Shell, view: str, line, width: float = 0.022, token: str = "chrome", off: float = GLASS_IN) -> Faces:
    """A bar on a pane, along a line of (a, b) places in a view: the rail of a sliding window, the post of a divided screen."""
    p = shell.lift(view, line)
    n = shell.field.normal(p)
    p = p + n * off
    side = unit(np.cross(unit(np.gradient(p, axis=0)), n))
    w = width / 2
    return swept(p, side, n, [(w, -0.003), (w * 0.92, 0.0065), (w * 0.45, 0.0105), (-w * 0.45, 0.0105), (-w * 0.92, 0.0065), (-w, -0.003)], token)


def plate_lamp(p, n) -> Faces:
    return swept([p + np.array([-0.045, 0, 0]), p + np.array([0.045, 0, 0])], n, np.cross(n, (1, 0, 0)) * -1, [(-0.004, -0.014), (0.026, -0.010), (0.034, 0.002), (0.022, 0.014), (-0.004, 0.018)], "chrome")


def flank_line(shell: Shell, line: np.ndarray, breaks, width: float = 0.017, height: float = 0.0065, tips=(0.0, 0.0), clear: float = 0.011) -> Faces:
    """A bright strip along the flank, `line` its (z, y) places from front to back, broken `clear` metres either side of each z in
    `breaks`. `tips`: over how many metres it runs out to a point in front and behind; without, and at each break, a clip closes it."""
    out = Faces()
    edges = [line[0, 0] + 1, *breaks, line[-1, 0] - 1]
    for k, (ahead, behind) in enumerate(zip(edges, edges[1:])):
        piece = line[(line[:, 0] <= ahead - clear) & (line[:, 0] >= behind + clear)]
        c = shell.curve("line", shell.lift("side", piece), moulding(width, height), 0, closed=False, cuts=False, inside=(0.7, 0.1, 0), chord=0.0010, longest=0.09)
        walked = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(c.points, axis=0), axis=1))])
        size = np.ones(len(walked))
        from_front = walked if c.points[0][2] > c.points[-1][2] else walked[-1] - walked
        for wanted, d, tip in ((k == 0, from_front, tips[0]), (k == len(edges) - 2, from_front.max() - from_front, tips[1])):
            if wanted and tip > 0:
                size = np.minimum(size, 0.12 + np.sqrt(np.clip(d / tip, 0, 1)))
        out.extend(shell.strip(c, size))
        for e in (0, -1):
            if size[e] > 0.5:
                rim = [shell.edge(c, leg.a[0], leg.a[1])[e] for leg in c.legs] + [shell.edge(c, c.legs[-1].b[0], c.legs[-1].b[1])[e]]
                out.extend(sheet(rim, "chrome", unit(c.points[e] - c.points[1 if e == 0 else -2])))
    return out


def hinges(shell: Shell, z: float, heights) -> Faces:
    out = Faces()
    for y in heights:
        p, n = shell.place("side", z, y)
        up = unit(np.array([0, 1.0, 0]) - n * n[1])
        out.extend(turned(p + n * 0.0015, up, [("paint", [(0.0, -0.0275), (0.0050, -0.0262), (0.0074, -0.0225), (0.0076, -0.0010)]), ("gap", [(0.0076, -0.0010), (0.0076, 0.0010)]), ("paint", [(0.0076, 0.0010), (0.0074, 0.0225), (0.0050, 0.0262), (0.0, 0.0275)])], 12))
    return out


def loaded(one: Faces, radius: float, press: float = 0.013) -> Faces:
    """A wheel with the car's weight on it: the tyre's foot is flat over a hand's length and its walls belly out above it."""
    out, floor = Faces(), -(radius - press)
    for p, n, t, m in zip(one.points, one.normals, one.uvs, one.materials):
        q = p.copy()
        if m in ("tyre", "tread"):
            far = np.hypot(q[:, 1], q[:, 2])
            low = np.exp(-((q[:, 2] / (radius * 0.42)) ** 2)) * (q[:, 1] < 0)
            wall = np.clip((far - radius * 0.62) / (radius * 0.30), 0, 1) * np.clip((radius - far) / (radius * 0.10), 0, 1)
            q[:, 0] += np.sign(q[:, 0]) * 0.55 * press * low * wall
            q[:, 1] = np.maximum(q[:, 1], floor)
        out.points.append(q)
        out.normals.append(n)
        out.uvs.append(t)
        out.materials.append(m)
    return out


def twin(one: Faces, apart: float) -> Faces:
    """Two wheels side by side on one hub, as on a lorry's driven axle: the outer one with its disc sunk, the inner one behind it."""
    return Faces().extend(one).extend(one.moved((-apart, 0, 0)))


def set_of_wheels(axles, track, axle_height: float, one: Faces) -> Faces:
    """The same wheel at every (z) of `axles`, both sides; the treads do not stand alike. `track`: half the track of each axle."""
    out = Faces()
    for k, (z, x) in enumerate(zip(axles, track)):
        a = 0.7 + 1.3 * k
        turn = np.array([[1, 0, 0], [0, math.cos(a), -math.sin(a)], [0, math.sin(a), math.cos(a)]])
        out.extend(loaded(one.moved((0, 0, 0), turn), max(float(np.hypot(p[:, 1], p[:, 2]).max()) for p in one.points)).moved((x, axle_height, z)))
    return out.extend(out.mirrored())


def ski_rack(b: "VehicleBuilder", shell: Shell, paint: str, bars, foot: float, tail: float, skis_on) -> None:
    """Two ash bars clamped to the drip rails (at height `foot`) with wooden skis strapped on, tips up behind.

    `bars`: their z; `tail`: the z of the skis' tails; `skis_on`: (x, length, lacquer, turn) each."""
    import kestrel_ski_kit as skis

    left, once = Faces(), Faces()
    for z in bars:
        p, _ = shell.place("side", z, foot)
        top = float(shell.lift("top", [(0.0, z)])[0][1]) + 0.070
        once.extend(swept([(-p[0] - 0.01, top, z), (p[0] + 0.01, top, z)], (0, 0, 1), (0, 1, 0), [(0.020, -0.013), (0.020, 0.010), (0.015, 0.014), (-0.015, 0.014), (-0.020, 0.010), (-0.020, -0.013), (0.020, -0.013)], "wood", smooth=False))
        left.extend(rod([p + (0.012, -0.022, 0), p + (0.016, 0.010, 0), (p[0] - 0.012, top - 0.005, z)], 0.0080, "steel", 5, caps=False))
    for f in (left, left.mirrored(), once):
        b.put(f, paint)
    high = max(float(shell.lift("top", [(0.0, z)])[0][1]) for z in bars) + 0.086
    for k, (x, length, lacquer, turn) in enumerate(skis_on):
        with b.push_axes((x, high + 0.002, tail - 0.05 * k), (1, 0, turn), (turn, 0.0, -1)):
            skis.ski(b, length, lacquer, line=False, binding=False, plain=True)
            toe = 0.505 * length
            _, thick, rise = skis.ski_section(toe, length)
            b.box((0, toe, rise + thick + 0.014), (0.080, 0.050, 0.030), skis.STEEL)  # the cables are off for the drive
    pairs = [skis_on[k : k + 2] for k in range(0, len(skis_on), 2)]
    for x in (sum(q[0] for q in pair) / len(pair) for pair in pairs):
        for z in bars:
            b.beam((x - 0.095, high + 0.036, z), (x + 0.095, high + 0.036, z), 0.004, 0.030, "TrimVehicle:strap")
            for side in (-1, 1):
                b.put(sheet([(x + side * 0.0965, high - 0.022, z - side * 0.015), (x + side * 0.0965, high - 0.022, z + side * 0.015), (x + side * 0.0965, high + 0.036, z + side * 0.015), (x + side * 0.0965, high + 0.036, z - side * 0.015)], "strap", (side, 0, 0)), paint)


# --- into the builder and out to files ----------------------------------------------------------


class VehicleBuilder(art.Builder):
    """The shared builder, which can also take faces that bring their own normals."""

    def __init__(self):
        super().__init__(finish=True)
        self._exact = self.bm.loops.layers.float_vector.new("ExactNormal")
        self._points: dict = {}
        self.paint = ""  # the vehicle's own; parts may wear others, such as a wing in "night"

    def put(self, faces: Faces, paint: str) -> None:
        if self.paint not in ("", paint):
            raise ValueError(f"one vehicle, two paints: {self.paint} and {paint}")
        self.paint = paint
        for points, normals, uvs, token in zip(faces.points, faces.normals, faces.uvs, faces.materials):
            verts = []
            for p in points:
                key = tuple(np.round(p * 1e6).astype(np.int64))
                if key not in self._points:
                    self._points[key] = self.bm.verts.new(art.to_blender(p))
                verts.append(self._points[key])
            if len(set(verts)) < 3:
                continue
            try:
                face = self.bm.faces.new(verts)
            except ValueError:
                continue  # the same face twice: two parts met on the middle plane
            self._paint([face], named(token, paint), True)
            face[self._explicit] = 1
            for loop, n, t in zip(face.loops, normals, uvs):
                loop[self._uv].uv = np.round(t, 6)  # so that two pieces that meet agree to the last bit, and weld
                loop[self._exact] = art.to_blender(n)

    def to_object(self, name: str):
        obj = super().to_object(name)
        mesh = obj.data
        exact = np.zeros(len(mesh.loops) * 3, np.float32)
        mesh.attributes["ExactNormal"].data.foreach_get("vector", exact)
        made = np.zeros_like(exact)
        mesh.corner_normals.foreach_get("vector", made)
        exact, made = exact.reshape(-1, 3), made.reshape(-1, 3)
        length = np.linalg.norm(exact, axis=1)
        final = np.where(length[:, None] > 0.5, exact / np.maximum(length, 1e-9)[:, None], made)
        mesh.normals_split_custom_set([tuple(float(c) for c in n) for n in final])
        mesh.attributes.remove(mesh.attributes["ExactNormal"])
        return obj


def bind(descriptor: Path) -> None:
    """What the shared binder cannot say: window glass is see-through, and all paints share one relief and one ORM map."""
    doc = json.loads(descriptor.read_text(encoding="utf-8"))
    for mat in doc["materials"]:
        if mat["name"] in ALPHA:
            mat["alphaMode"] = "BLEND"
            mat["pbrMetallicRoughness"]["baseColorFactor"][3] = ALPHA[mat["name"]]
    for image in doc.get("images", []):
        for paint in sheets.COLOURS:
            for kind in ("Normal", "ORM"):
                image["uri"] = image["uri"].replace(f"CarPaint{paint}{kind}", f"CarPaint{kind}")
    descriptor.write_text(json.dumps(doc, indent=1) + "\n", encoding="utf-8", newline="\n")


def repaint(descriptor: Path, worn: str, paint: str, name: str) -> Path:
    """The same model in `paint` instead of `worn`: a descriptor of a few kilobytes on the same buffer. Parts in a third paint keep theirs."""
    text = descriptor.read_text(encoding="utf-8")
    if f'"CarPaint{worn}"' not in text:
        raise ValueError(f"{descriptor.name} has no CarPaint{worn} to replace")
    text = text.replace(f"CarPaint{worn}", f"CarPaint{paint}")
    out = descriptor.with_name(f"{name}.gltf")
    out.write_text(text, encoding="utf-8", newline="\n")
    return out


def import_settings(name: str) -> str:
    """How coarser levels of detail are made. A whole vehicle stops before a step moves its surface by a hundredth of its length:
    the lining hangs 3 to 5 cm behind the panels, and shows through them where they are cut any flatter. A wheel, a
    door or a load by itself has nothing behind it and may go on."""
    return art.MESH_IMPORT_SETTINGS + ("" if any(w in name for w in ("Wheel", "Door", "Load")) else "    MaxStepError: 0.01\n")


def run(generator: str, parts: dict[str, VehicleBuilder], paints: dict[str, dict[str, str]]) -> None:
    """kestrel_art.run for vehicles. `paints`: part name -> {further file name: paint} for descriptors that share its buffer."""
    started = time.perf_counter()
    bpy.ops.wm.read_factory_settings(use_empty=True)
    argv = sys.argv[sys.argv.index("--") + 1 :] if "--" in sys.argv else []
    destination = Path(generator).resolve().parent
    stage_only = Path(argv[argv.index("--stage-only") + 1]).resolve() if "--stage-only" in argv else None
    with tempfile.TemporaryDirectory(prefix="kestrel-art-") as scratch:
        stage = stage_only or Path(scratch)
        stage.mkdir(parents=True, exist_ok=True)
        names, report = [], []
        for name, builder in parts.items():
            lo, hi = builder.bounds()
            tris = builder.triangles()
            path = art.export(builder.to_object(name), stage, destination, True)
            bind(path)
            files = [path] + [repaint(path, builder.paint, paint, other) for other, paint in paints.get(name, {}).items()]
            for f in files:
                (stage / (f.name + ".oloimport")).write_text(import_settings(f.stem), encoding="utf-8", newline="\n")
                names += [f.name, f.name + ".oloimport"]
            names.append(path.with_suffix(".bin").name)
            report.append(f"  {name}: {tris} triangles, {len(builder.materials)} materials, bounds x[{lo.x:.3f}, {hi.x:.3f}] y[{lo.y:.3f}, {hi.y:.3f}] z[{lo.z:.3f}, {hi.z:.3f}] m, {len(files)} paints")
        print("KESTREL art budget report (" + Path(generator).name + ")")
        print("\n".join(report))
        if stage_only is None:
            changed = publish(stage, destination, names)
            print(f"published {len(changed)} changed file(s) to {destination}")
    print(f"generator time {time.perf_counter() - started:.1f} s")


def states(generator: str, stem: str, body: Faces, rolling: Faces, wheel_alone: Faces, snow: Snow, rack, first=("Dove", "Wine", "Reed"), paints=tuple(sheets.PAINTS)) -> None:
    """Every file of one car: bare, under snow and with skis on the roof, each in all paints; and the body and a wheel by themselves.

    `rack(builder, paint)` adds the ski rack. `first`: the paint each state is built in; the others are descriptors. `paints`: all it is made in."""
    def car(paint: str, *faces: Faces) -> VehicleBuilder:
        b = VehicleBuilder()
        for f in faces:
            b.put(f, paint)
        return b

    print("triangles: body", body.triangles(), "wheels", rolling.triangles())
    bare, snowed, skied = first
    parts = {f"{stem}{bare}": car(bare, body, rolling), f"{stem}Snow{snowed}": car(snowed, uncovered(body, snow), rolling, snow), f"{stem}Skis{skied}": car(skied, body, rolling), f"{stem}Body{bare}": car(bare, body), f"{stem}Wheel": car(bare, wheel_alone)}
    rack(parts[f"{stem}Skis{skied}"], skied)
    others = lambda s, one: {f"{s}{p}": p for p in paints if p != one}  # noqa: E731
    run(generator, parts, {f"{stem}{bare}": others(stem, bare), f"{stem}Snow{snowed}": others(f"{stem}Snow", snowed), f"{stem}Skis{skied}": others(f"{stem}Skis", skied), f"{stem}Body{bare}": others(f"{stem}Body", bare)})
