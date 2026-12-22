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
from pathlib import Path

import bpy
import numpy as np

import kestrel_art as art
import kestrel_vehicle_sheets as sheets
from kestrel_materials import LIBRARY
from kestrel_publish import publish
from kestrel_scans import SHEET, TRIMS
from kestrel_shell import Faces, Leg, Shell, Spline, rounded, unit

GLASS_ALPHA = 0.42
SUNK = 0.015  # how deep a tyre stands in trodden snow

# --- strips along the curves of a body ----------------------------------------------------------

GAP = [Leg((-0.0068, 0), (-0.0025, -0.005), "paint", (0, 1), (1, 0)), Leg((-0.0025, -0.005), (0.0025, -0.005), "gap", (0, 1), (0, 1)), Leg((0.0025, -0.005), (0.0068, 0), "paint", (-1, 0), (0, 1))]
GAP_AT = (-0.0068, 0.0068)
# A window: a bright frame clipped onto the paint, then rubber down to the glass, which sits 7 mm in.
SEAL = [Leg((-0.012, 0), (-0.002, 0.007), "chrome", (-1, 0.45), (0.25, 1)), Leg((-0.002, 0.007), (0.012, -0.007), "rubber", (0.15, 1), (0.9, 0.5))]
SEAL_AT = (-0.012, 0.012)
GLASS_IN = -0.007
LIP = [Leg((0, 0), (0.007, -0.009), "paint", (0, 1), (1, 0)), Leg((0.007, -0.009), (0.007, -0.05), "black")]


def moulding(width: float, height: float, token: str = "chrome") -> list[Leg]:
    """A half-round strip clipped onto the body."""
    w = width / 2
    return [Leg((-w, 0), (-w * 0.55, height), token, (-1, 0.35), (-0.45, 1)), Leg((-w * 0.55, height), (w * 0.55, height), token, (-0.45, 1), (0.45, 1)), Leg((w * 0.55, height), (w, 0), token, (0.45, 1), (1, 0.35))]


# --- surfaces -----------------------------------------------------------------------------------


def named(token: str, paint: str) -> str:
    if token == "glass":
        return "CarGlass"
    if token == "snow":
        return "SnowSettled"
    if token == "paint":
        return f"CarPaint{paint}:body"
    if token in sheets.PAINT_TRIM:
        return f"CarPaint{paint}:{token}"
    return f"TrimVehicle:{token}"


def rect(token: str) -> tuple[float, float, float, float]:
    """A strip's or cell's (u0, v0, u1, v1), a pixel inside its edges."""
    b = sheets.PAINT_TRIM["body" if token == "paint" else token] if token in sheets.PAINT_TRIM or token == "paint" else sheets.TRIMS["TrimVehicle"][token]
    x0, x1 = b.cell or (0, SHEET)
    e = 1.5 / SHEET
    return x0 / SHEET + (e if b.cell else 0), 1 - b.y1 / SHEET + e, x1 / SHEET - (e if b.cell else 0), 1 - b.y0 / SHEET - e


def body_uv(token: str, p: np.ndarray, n: np.ndarray, chart: np.ndarray) -> np.ndarray:
    """A piece of the body. The paint's strip is dirty at its foot, so V follows the height above the road; on roof and
    bonnet, where the height hardly changes, it follows the way across, so that every triangle keeps texture area."""
    if token == "snow":
        return np.stack([p[:, 0] / 2, -p[:, 2] / 2], -1)
    u = chart[:, 0] / 2.0
    if token == "glass":
        return chart / 2.0
    u0, v0, u1, v1 = rect(token)
    t = p[:, 1] + 0.35 * np.maximum(0, chart[:, 1] - 0.2)
    if token in ("paint", "second"):
        rows = sheets.PAINT_TRIM["body"].y1
        clean = 1 - sheets.CLEAN_ROW / rows  # where the clean part begins, as a share from the foot
        k = np.interp(t, [sheets.SILL - 0.05, sheets.DIRT_TOP, 2.6], [0.0, clean, 1.0])
        return np.stack([u, v0 + (v1 - v0) * k], -1)
    return np.stack([u, v0 + (v1 - v0) * np.interp(t, [0, 2.6], [0.05, 0.95])], -1)


def strip_uv(token: str, p: np.ndarray, n: np.ndarray, along: np.ndarray, across: np.ndarray) -> np.ndarray:
    if token in ("paint", "second"):
        u0, v0, u1, v1 = rect(token)
        k = np.interp(p[:, 1] + across * 0.5, [sheets.SILL - 0.05, sheets.DIRT_TOP, 2.6], [0.0, 1 - sheets.CLEAN_ROW / 600, 1.0])
        return np.stack([along / 2, v0 + (v1 - v0) * k], -1)
    if token == "snow":
        return np.stack([along / 2, across / 2], -1)
    u0, v0, u1, v1 = rect(token)
    return np.stack([along / 2, v0 + np.minimum(across / 2, (v1 - v0)) + 0.1 * (v1 - v0) * 0], -1)


class BodyShell(Shell):
    """A Shell that knows the vehicles' materials."""

    uv = staticmethod(body_uv)
    strip_uv = staticmethod(strip_uv)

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
        cell = sheets.TRIMS["TrimVehicle"].get(token)
        if cell is not None and cell.cell:
            uv = np.stack([u0 + (u1 - u0) * (0.5 + 0.5 * points[..., 0] / biggest / stretch[0]), v0 + (v1 - v0) * (0.5 + 0.5 * points[..., 1] / biggest / stretch[1])], -1)
        else:
            turns = max(1, round(math.tau * q[:, 0].max() / 2.0 * 2)) / 2
            across = (v0 + (v1 - v0) * s / s[-1]) if token in ("tyre", "tread") else v0 + s * min(0.5, (v1 - v0) * 0.98 / s[-1])
            uv = np.stack([np.broadcast_to(np.linspace(0, turns, segments + 1)[None], (len(q), segments + 1)), np.broadcast_to(across[:, None], (len(q), segments + 1))], -1)
        out.grid(points @ m + np.asarray(centre, float), normals @ m, uv, token)
        walked += s[-1]
    return out


def swept(path, side, up, profile, token: str, smooth: bool = True, caps: bool = True) -> Faces:
    """A section carried along a path. `profile` is (along `side`, along `up`) pairs, the outside on the right of its run."""
    path, side, up = np.asarray(path, float), unit(np.asarray(side, float)), np.asarray(up, float)  # `up` may be longer or shorter: the section with it
    side, up = np.broadcast_to(side, path.shape), np.broadcast_to(up, path.shape)
    q = np.array(profile, float)
    steps = np.diff(q, axis=0)
    lean = unit(np.stack([steps[:, 1], -steps[:, 0]], -1))
    s = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(path, axis=0), axis=1))])
    w = np.concatenate([[0], np.cumsum(np.linalg.norm(steps, axis=1))])
    u0, v0, u1, v1 = rect(token)
    points = path[None] + q[:, None, :1] * side[None] + q[:, None, 1:] * up[None]
    uv = np.stack([np.broadcast_to(s[None] / 2, (len(q), len(s))), np.broadcast_to((v0 + (v1 - v0) * np.minimum(w / 2 / (v1 - v0), 0.98) if w[-1] / 2 < (v1 - v0) else v0 + (v1 - v0) * 0.98 * w / w[-1])[:, None], (len(q), len(s)))], -1)
    if token in ("paint", "second"):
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
    return out.moved(centre, None if turn is None else turn)


def pitched(degrees: float) -> np.ndarray:
    """A turn about +X that carries +Y towards +Z: 90 stands a cushion up as a backrest that faces forward."""
    a = math.radians(degrees)
    return np.array([[1, 0, 0], [0, math.cos(a), -math.sin(a)], [0, math.sin(a), math.cos(a)]])


# --- wheels -------------------------------------------------------------------------------------


def wheel(radius: float = 0.300, width: float = 0.135, rim: float = 0.195, disc: str = "wheel", cap: str = "chrome", segments: int = 24) -> Faces:
    """A wheel round the origin, its outer side to +X: cross-ply tyre, pressed disc, rolled rim, domed hub cap."""
    w, r = width / 2, radius
    h = r - rim  # the tyre's height
    tyre = [("tyre", [(rim, -w * 0.62), (rim + h * 0.5, -w), (r - 0.008, -w * 0.80)]), ("tread", [(r - 0.008, -w * 0.80), (r, 0.0), (r - 0.008, w * 0.80)]), ("tyre", [(r - 0.008, w * 0.80), (rim + h * 0.52, w), (rim + 0.004, w * 0.62)])]
    out = turned((0, 0, 0), (1, 0, 0), tyre, segments)
    # Rim lip, well, and the disc bulging out to the hub cap.
    out.extend(turned((0, 0, 0), (1, 0, 0), [(disc, [(rim + 0.006, w * 0.60), (rim - 0.002, w * 0.78), (rim - 0.019, w * 0.42)]), (disc, [(rim - 0.019, w * 0.42), (rim * 0.68, w * 0.58), (rim * 0.45, w * 0.52)])], segments))
    out.extend(turned((0, 0, 0), (1, 0, 0), [(cap, [(rim * 0.50, w * 0.50), (rim * 0.47, w * 0.72), (rim * 0.30, w * 0.92), (0.0, w * 0.97)])], max(12, segments * 2 // 3)))
    # The drum behind closes it from the inside.
    return out.extend(turned((0, 0, 0), (-1, 0, 0), [("black", [(rim + 0.004, w * 0.60), (0.0, w * 0.45)])], 10))


def wheel_well(x_in: float, x_out: float, y: float, z: float, radius: float, segments: int = 8) -> Faces:
    """The dark arch over a wheel, seen from outside: half a drum and its inner wall."""
    a = np.radians(np.linspace(-2, 182, segments + 1))
    ring = np.stack([np.zeros_like(a), y + np.sin(a) * radius, z + np.cos(a) * radius], -1)
    inward = np.stack([np.zeros_like(a), -np.sin(a), -np.cos(a)], -1)
    u0, v0, u1, v1 = rect("black")
    s = a * radius
    out = Faces()
    out.grid([ring + (x_in, 0, 0), ring + (x_out, 0, 0)], [inward, inward], [np.stack([s / 2, np.full_like(s, v0 + 0.004)], -1), np.stack([s / 2, np.full_like(s, v1 - 0.004)], -1)], "black")
    wall = ring + (x_in, 0, 0)
    t = np.stack([wall[:, 2] / 2, v0 + (v1 - v0) * np.clip((wall[:, 1] - wall[:, 1].min()) / (2 * radius), 0, 1)], -1)
    out.add(wall[::-1] if np.cross(wall[1] - wall[0], wall[2] - wall[0])[0] < 0 else wall, np.broadcast_to((1.0, 0, 0), wall.shape), t[::-1] if np.cross(wall[1] - wall[0], wall[2] - wall[0])[0] < 0 else t, "black")
    return out


# --- on the body --------------------------------------------------------------------------------


def headlamp(centre, axis, radius: float = 0.085, stand: float = 0.017, segments: int = 24) -> Faces:
    """A lamp let into a wing: chrome rim, domed fluted glass. `centre` is where its axis meets the body."""
    r = radius
    return turned(centre, axis, [("chrome", [(r * 1.16, -0.022), (r * 1.13, stand * 0.35), (r * 1.02, stand), (r * 0.955, stand * 0.62)]), ("headlamp", [(r * 0.955, stand * 0.62), (r * 0.60, stand * 1.25), (0.0, stand * 1.60)])], segments)


def small_lamp(centre, axis, radius: float, token: str, stretch=(1.0, 1.0), up=(0, 1, 0), stand: float = 0.022, segments: int = 12, base: str = "chrome") -> Faces:
    r = radius
    return turned(centre, axis, [(base, [(r * 1.22, -0.020), (r * 1.16, stand * 0.38), (r * 0.98, stand * 0.45)]), (token, [(r * 0.98, stand * 0.45), (r * 0.76, stand * 1.05), (0.0, stand * 1.35)])], segments, stretch, up)


def bumper(shell: Shell, front: bool, y: float, off: float, reach: float, count: int = 10, height: float = 0.088, token: str = "chrome", stiff: int = 7) -> tuple[Faces, np.ndarray]:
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
    t = np.linspace(-knots[-1], knots[-1], 2 * count - 1)
    path = np.stack([fx(t), np.full_like(t, y), fz(t)], -1)
    along = unit(np.gradient(path, axis=0))
    out = unit(np.cross(along, (0, 1.0, 0)))
    if out[count - 1][2] * (1 if front else -1) < 0:
        out = -out
    h = height / 2
    blade = [(-0.008, -h), (0.016, -h * 0.72), (0.0245, 0), (0.016, h * 0.72), (-0.008, h)]
    lift = np.array([0, 1.0, 0]) * (1 - 0.24 * (np.abs(t) / knots[-1])[:, None] ** 3)
    faces = swept(path, out, lift, blade, token, caps=False)
    faces.extend(swept(path, out, lift, [(-0.004, h * 0.97), (-0.004, -h * 0.97)], "steel", caps=False))
    for e in (0, -1):  # the ends: folded in
        q = np.array([path[e] + out[e] * a + lift[e] * b for a, b in blade])
        faces.extend(sheet(q, token, along[e] * (-1 if e == 0 else 1)))
    return faces, path[count - 1 :]


def on_bumper(path: np.ndarray, y: float, token: str, size=sheets.PLATE) -> Faces:
    """A number plate screwed before the front blade, wherever over its width that stands out most."""
    x = np.linspace(0, size[0] / 2, 8)
    z = float(np.interp(x, path[:, 0], path[:, 2]).max())
    return lens_plate((0, y - 0.004, z + 0.033), (0, 0, 1), (0, 1, 0), token, size)


def overrider(at, segments: int = 9, token: str = "chrome") -> Faces:
    """The upright horn on a bumper, `at` a point of the blade's line."""
    return turned(np.asarray(at, float) + (0, 0, 0), (0, 1, 0), [(token, [(0.0, -0.078), (0.017, -0.070), (0.027, -0.030), (0.028, 0.025), (0.019, 0.070), (0.0, 0.082)])], segments, (1.0, 1.45), up=(0, 0, 1))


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
        out.extend(sheet([corner(ax, ay, -0.004), corner(bx, by, -0.004), corner(bx, by, 0.003), corner(ax, ay, 0.003)], "black", np.array(n, float) @ m))
    return out.extend(sheet([corner(w, -h, -0.004), corner(-w, -h, -0.004), corner(-w, h, -0.004), corner(w, h, -0.004)], "black", -m[2]))


def dashboard(half: float, z: float, y: float, height: float, depth: float, half_front: float, dial_x: float, token: str = "paint") -> Faces:
    """A pressed dashboard: its face at `z`, `y` its upper edge, and the shelf that runs forward under the screen, narrower there.
    The instruments sit before the driver at `dial_x`. All of it has to stay inside the lining, or it shows beside the bonnet."""
    out = swept([(-half, 0, z), (half, 0, z)], (0, 0, -1), (0, 1, 0), [(-0.04, y - height), (0.012, y - height * 0.86), (0.026, y - height * 0.26), (0.006, y)], token, caps=False)
    out.extend(sheet([(-half, y, z - 0.006), (half, y, z - 0.006), (half_front, y + 0.022, z + depth), (-half_front, y + 0.022, z + depth)], token, (0, 1, 0)))
    x0, x1, y0, y1 = dial_x - 0.13, dial_x + 0.13, y - height * 0.80, y - height * 0.22
    return out.extend(plate([(x1, y0, z - 0.029), (x0, y0, z - 0.029), (x0, y1, z - 0.030), (x1, y1, z - 0.030)], "instruments", (0, 0, -1), (0, 0.1, 1, 0.9)))


def steering_wheel(centre, axis, radius: float = 0.200) -> Faces:
    m = frame(axis)
    a = np.linspace(0, math.tau, 13)
    path = np.asarray(centre, float) + np.stack([np.cos(a), np.sin(a), np.zeros_like(a)], -1) @ m * radius
    out_dir = np.stack([np.cos(a), np.sin(a), np.zeros_like(a)], -1) @ m
    r = 0.0105
    faces = swept(path, out_dir, m[2], [(r, 0), (0, r), (-r, 0), (0, -r), (r, 0)], "bakelite", caps=False)
    for k in (20, 160, 270):
        d = np.array([math.cos(math.radians(k)), math.sin(math.radians(k)), 0]) @ m
        faces.extend(rod([np.asarray(centre) - m[2] * 0.03 + d * 0.02, np.asarray(centre) + d * (radius - 0.004)], 0.006, "chrome", 4, caps=False))
    faces.extend(turned(np.asarray(centre) - m[2] * 0.035, m[2], [("bakelite", [(0.036, 0.0), (0.030, 0.014), (0.0, 0.020)])], 10))
    return faces.extend(rod([np.asarray(centre) - m[2] * 0.03, np.asarray(centre) - m[2] * 0.42], 0.018, "black", 6, caps=False))


# --- snow ---------------------------------------------------------------------------------------


def mound(centre, half, height: float, power: float = 3.0, wobble=(), steep: float = 1.0):
    """A lying snow cap seen from above: a rounded block round `centre` (x, z) with half sizes `half`, `height` metres thick.

    Returns the thickness as a field feature, and a function of an angle that gives its outline. `wobble`: (waves, amount, phase).
    """
    def reach(angle):
        return 1 + sum(a * np.sin(k * angle + f) for k, a, f in wobble)

    def share(p):
        x, z = np.abs(p[:, 0]) - centre[0], p[:, 2] - centre[1]
        a = np.arctan2(z / half[1], x / half[0])
        e = (np.abs(x / half[0]) ** power + np.abs(z / half[1]) ** power) ** (1 / power)
        return e / reach(a)

    def thickness(p):
        inside = np.clip((1 - share(p)) * min(half) * steep / height, 0, 1)
        lumps = 1 + 0.10 * np.sin(p[:, 0] * 7.1 + 1.0) * np.sin(p[:, 2] * 5.3) + 0.07 * np.sin(p[:, 2] * 11.7 + p[:, 0] * 4.0)
        return height * np.clip(1 - (1 - inside) ** 2.4, 0, 1) ** 0.62 * lumps

    def outline(angle, inner: float = 0.997):
        c, s = np.cos(angle), np.sin(angle)
        d = (np.abs(c) ** power + np.abs(s) ** power) ** (-1 / power) * reach(angle) * inner
        return np.stack([centre[0] + c * d * half[0], centre[1] + s * d * half[1]], -1)

    return thickness, outline


def snow_caps(body, chart: dict, *caps) -> Faces:
    """Snow lying on a body, both sides. A cap: (centre (x, z), half sizes, thickness, power, wobble); it must cross the middle plane."""
    out = Faces()
    for centre, half, height, power, wobble in caps:
        thickness, outline = mound(centre, half, height, power, wobble)
        s = BodyShell(body.grown(thickness), chord=0.0060, sizes=(0.050, 0.24), **chart)
        ring = outline(np.linspace(math.pi / 2, -math.pi / 2, 240))
        ring[[0, -1], 0] = 0.0
        s.curve("rim", s.lift("top", ring), [], 0.0, closed=False, inside=(0, 1.6, centre[1]), chord=0.0028)
        s.seed("top", (0.02, centre[1]), "snow")
        out.extend(s.build())
    return out.extend(out.mirrored())


# --- more that is bolted on ---------------------------------------------------------------------


def wipers(shell: Shell, pivot, elbow, tip) -> Faces:
    """One wiper, given by three places as seen from the front: where its arm comes out, where it meets the blade, the blade's end."""
    a, b, c = (shell.lift("front", [q])[0] for q in (pivot, elbow, tip))
    na, nb, nc = (shell.field.normal(q)[0] for q in (a, b, c))
    out = rod([a + na * 0.004, a + na * 0.022, b + nb * 0.016], 0.0045, "steel", 5)
    return out.extend(rod([a * 0.35 + b * 0.65 + na * 0.012, b + nb * 0.011, c + nc * 0.011], 0.0050, "rubber", 4))


def mirror(shell: Shell, z: float, y: float) -> Faces:
    """The driver's round mirror on a bent stalk, on the left door."""
    p, n = shell.place("side", z, y)
    head = p + (0.095, 0.075, 0.015)
    out = rod([p, p + (0.045, 0.030, 0.012), head + (-0.02, -0.012, 0.004)], 0.005, "chrome", 5, caps=False)
    return out.extend(turned(head, unit((-0.12, 0.02, -1)), [("chrome", [(0.0, -0.030), (0.036, -0.016), (0.050, 0.0), (0.050, 0.004)]), ("chrome", [(0.050, 0.004), (0.0, 0.005)])], 12))


def plate_lamp(p, n) -> Faces:
    return swept([p + np.array([-0.045, 0, 0]), p + np.array([0.045, 0, 0])], n, np.cross(n, (1, 0, 0)) * -1, [(-0.004, -0.014), (0.026, -0.010), (0.034, 0.002), (0.022, 0.014), (-0.004, 0.018)], "chrome")


def flank_line(shell: Shell, line: np.ndarray, breaks, width: float = 0.017, height: float = 0.006) -> Faces:
    """A bright strip along the flank, `line` its (z, y) places from front to back, broken 13 mm either side of each z in `breaks`."""
    out = Faces()
    edges = [line[0, 0] + 1, *breaks, line[-1, 0] - 1]
    for ahead, behind in zip(edges, edges[1:]):
        piece = line[(line[:, 0] <= ahead - 0.013) & (line[:, 0] >= behind + 0.013)]
        out.extend(shell.strip(shell.curve("line", shell.lift("side", piece), moulding(width, height), 0, closed=False, cuts=False, inside=(0.7, 0.2, 0))))
    return out


def hinges(shell: Shell, z: float, heights) -> Faces:
    out = Faces()
    for y in heights:
        p, n = shell.place("side", z, y)
        out.extend(rod([p + n * 0.003 - (0, 0.024, 0), p + n * 0.003 + (0, 0.024, 0)], 0.008, "paint", 4))
    return out


def set_of_wheels(axles, track, axle_height: float, one: Faces) -> Faces:
    """The same wheel at every (z) of `axles`, both sides; the treads do not stand alike. `track`: half the track of each axle."""
    out = Faces()
    for k, (z, x) in enumerate(zip(axles, track)):
        a = 0.7 + 1.3 * k
        turn = np.array([[1, 0, 0], [0, math.cos(a), -math.sin(a)], [0, math.sin(a), math.cos(a)]])
        out.extend(one.moved((x, axle_height, z), turn))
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

    def put(self, faces: Faces, paint: str) -> None:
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
                loop[self._uv].uv = t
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
        if mat["name"] == "CarGlass":
            mat["alphaMode"] = "BLEND"
            mat["pbrMetallicRoughness"]["baseColorFactor"][3] = GLASS_ALPHA
    for image in doc.get("images", []):
        for paint in sheets.PAINTS:
            for kind in ("Normal", "ORM"):
                image["uri"] = image["uri"].replace(f"CarPaint{paint}{kind}", f"CarPaint{kind}")
    descriptor.write_text(json.dumps(doc, indent=1) + "\n", encoding="utf-8", newline="\n")


def repaint(descriptor: Path, paint: str, name: str) -> Path:
    """The same model in another paint: a descriptor of a few kilobytes on the same buffer."""
    text = descriptor.read_text(encoding="utf-8")
    first = next(p for p in sheets.PAINTS if f'"CarPaint{p}"' in text)
    text = text.replace(f"CarPaint{first}", f"CarPaint{paint}")
    out = descriptor.with_name(f"{name}.gltf")
    out.write_text(text, encoding="utf-8", newline="\n")
    return out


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
            files = [path] + [repaint(path, paint, other) for other, paint in paints.get(name, {}).items()]
            for f in files:
                (stage / (f.name + ".oloimport")).write_text(art.MESH_IMPORT_SETTINGS, encoding="utf-8", newline="\n")
                names += [f.name, f.name + ".oloimport"]
            names.append(path.with_suffix(".bin").name)
            report.append(f"  {name}: {tris} triangles, {len(builder.materials)} materials, bounds x[{lo.x:.3f}, {hi.x:.3f}] y[{lo.y:.3f}, {hi.y:.3f}] z[{lo.z:.3f}, {hi.z:.3f}] m, {len(files)} paints")
        print("KESTREL art budget report (" + Path(generator).name + ")")
        print("\n".join(report))
        if stage_only is None:
            changed = publish(stage, destination, names)
            print(f"published {len(changed)} changed file(s) to {destination}")
    print(f"generator time {time.perf_counter() - started:.1f} s")


def states(generator: str, stem: str, body: Faces, rolling: Faces, wheel_alone: Faces, snow: Faces, rack, first=("Dove", "Wine", "Reed")) -> None:
    """Every file of one car: bare, under snow and with skis on the roof, each in all paints; and the body and a wheel by themselves.

    `rack(builder, paint)` adds the ski rack. `first`: the paint each state is built in; the others are descriptors."""
    def car(paint: str, *faces: Faces) -> VehicleBuilder:
        b = VehicleBuilder()
        for f in faces:
            b.put(f, paint)
        return b

    print("triangles: body", body.triangles(), "wheels", rolling.triangles())
    bare, snowed, skied = first
    parts = {f"{stem}{bare}": car(bare, body, rolling), f"{stem}Snow{snowed}": car(snowed, body, rolling, snow), f"{stem}Skis{skied}": car(skied, body, rolling), f"{stem}Body{bare}": car(bare, body), f"{stem}Wheel": car(bare, wheel_alone)}
    rack(parts[f"{stem}Skis{skied}"], skied)
    others = lambda s, one: {f"{s}{p}": p for p in sheets.PAINTS if p != one}  # noqa: E731
    run(generator, parts, {f"{stem}{bare}": others(stem, bare), f"{stem}Snow{snowed}": others(f"{stem}Snow", snowed), f"{stem}Skis{skied}": others(f"{stem}Skis", skied), f"{stem}Body{bare}": others(f"{stem}Body", bare)})
