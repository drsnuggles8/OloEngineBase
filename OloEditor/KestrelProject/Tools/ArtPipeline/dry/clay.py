"""A car body as a clay model with its windows, gaps and wheels drawn on, WITHOUT Blender: for the proportions, before anything is cut (#2353).

    python clay.py <build_script.py> "<call that returns a sketch>" <out.png> "ex,ey,ez,tx,ty,tz,fov" ["..." more views]

A sketch is a dict:
    field   the kestrel_shell.Field of the body
    marks   [(view, polygon, colour)]: painted where a point of the surface, seen from "side" (z, y), "front" or "rear" (|x|, y) or "top" (|x|, z), lies in the polygon.
            Later ones cover earlier ones. "front" and "rear" want a normal that looks that way.
    lines   [(view, polyline, colour, width in metres)]
    holes   [polygon (z, y)]: wheel openings
    wheels  [(x, y, z, radius, width)]
    under   everything of the body below this height is left out (the lower edge)

It follows rays to the surface `Shell` will mesh later, so what one sees is the real shape with its normals; what one does not see is glass, lamps and bumpers in the
round. The picture has a horizon to mirror, for a body is judged by its reflections.
"""

from __future__ import annotations

import importlib.util
import math
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.dont_write_bytecode = True
sys.path[:0] = [str(HERE), str(HERE.parent)]

import numpy as np  # noqa: E402
from PIL import Image  # noqa: E402
from scipy.ndimage import map_coordinates, spline_filter  # noqa: E402

WIDE, HIGH = 760, 460


def inside(polygon, u, v):
    p = np.asarray(polygon, float)
    out = np.zeros(len(u), bool)
    for (a, b), (c, d) in zip(p, np.roll(p, -1, 0)):
        cross = (b > v) != (d > v)
        out ^= cross & (u < (c - a) * (v - b) / (d - b + 1e-12) + a)
    return out


def near(line, u, v, width):
    p = np.asarray(line, float)
    best = np.full(len(u), 9.0)
    for a, b in zip(p, p[1:]):
        d = b - a
        t = np.clip(((u - a[0]) * d[0] + (v - a[1]) * d[1]) / max(d @ d, 1e-12), 0, 1)
        best = np.minimum(best, np.hypot(u - a[0] - t * d[0], v - a[1] - t * d[1]))
    return best < width / 2


def flat(view, p, n):
    """(first, second coordinate, which points this view sees)"""
    if view == "side":
        return p[:, 2], p[:, 1], np.abs(n[:, 0]) > 0.35
    if view == "top":
        return np.abs(p[:, 0]), p[:, 2], n[:, 1] > 0.5
    way = 1 if view == "front" else -1
    return np.abs(p[:, 0]), p[:, 1], n[:, 2] * way > 0.30


class Grid:
    """The field on a grid of 2 cm, exact within 5 cm of the surface and read by cubic splines: the exact field costs 60 microseconds a point, a picture asks for millions."""

    STEP = 0.02

    def __init__(self, field):
        spans = ((0.0, 1.2), (0.0, 1.98), (-2.64, 2.64))
        rough = [np.arange(a, c + 0.06, 0.06) for a, c in spans]
        self.axes = [np.arange(a, c, self.STEP) for a, c in spans]
        self.low = np.array([a for a, _ in spans])
        first = self._ask(field, np.stack(np.meshgrid(*rough, indexing="ij"), -1).reshape(-1, 3)).reshape([len(k) for k in rough])
        points = np.stack(np.meshgrid(*self.axes, indexing="ij"), -1)
        values = map_coordinates(first, np.moveaxis((points - self.low) / 0.06, -1, 0), order=1)
        close = np.abs(values) < 0.05
        values[close] = self._ask(field, points[close])
        self.spline = spline_filter(np.clip(values, -0.15, 0.6), order=3)

    @staticmethod
    def _ask(field, p):
        return np.concatenate([field(part) for part in np.array_split(p, max(1, len(p) // 2000))])

    def __call__(self, p):
        q = (np.stack([np.abs(p[:, 0]), p[:, 1], p[:, 2]]) - self.low[:, None]) / self.STEP
        return map_coordinates(self.spline, q, order=3, prefilter=False, mode="nearest")

    def normal(self, p, e=0.006):
        d = np.stack([self(p + e * np.eye(3)[k]) - self(p - e * np.eye(3)[k]) for k in range(3)], 1)
        return d / np.maximum(np.linalg.norm(d, axis=1, keepdims=True), 1e-9)


def march(body, origins, rays, under):
    low, high = np.array([-1.15, under, -2.6]), np.array([1.15, 1.94, 2.6])
    with np.errstate(divide="ignore", invalid="ignore"):
        a, b = (low - origins) / rays, (high - origins) / rays
    enter, leave = np.maximum(np.nanmax(np.minimum(a, b), 1), 0), np.nanmin(np.maximum(a, b), 1)
    live, hit = leave > enter, np.zeros(len(rays), bool)
    t = np.where(live, enter, 0.0)
    for _ in range(70):
        i = np.flatnonzero(live)
        if not len(i):
            break
        d = body(origins[i] + rays[i] * t[i, None])
        done = d < 0.0008
        hit[i[done]] = True
        t[i] += np.where(done, 0, np.clip(d * 0.85, 0.0008, 0.25))
        live[i[done | (t[i] > leave[i])]] = False
    return t, hit


def draw(sketch, view, body):
    eye, target, fov = np.array(view[:3]), np.array(view[3:6]), view[6]
    back = (eye - target) / np.linalg.norm(eye - target)
    right = np.cross((0, 1, 0), back)
    right /= np.linalg.norm(right)
    up = np.cross(back, right)
    focal = HIGH / 2 / math.tan(math.radians(fov / 2))
    x, y = np.meshgrid((np.arange(WIDE) + 0.5 - WIDE / 2) / focal, -(np.arange(HIGH) + 0.5 - HIGH / 2) / focal)
    rays = (x[..., None] * right + y[..., None] * up - back).reshape(-1, 3)
    rays /= np.linalg.norm(rays, axis=1, keepdims=True)
    eyes = np.broadcast_to(eye, rays.shape)
    sun = np.array([0.5, 0.75, 0.45]) / np.linalg.norm([0.5, 0.75, 0.45])

    def sky(d):
        high = np.clip(d[:, 1:2], -1, 1)
        above = np.array([0.55, 0.68, 0.88]) * (1 - high) + np.array([0.16, 0.30, 0.60]) * high + 0.35 * np.exp(-np.abs(high) * 14)
        return np.where(high > 0, above, np.array([0.62, 0.64, 0.68]) * (1 + high * 0.5))

    colour = sky(rays) * 0.9
    depth = np.full(len(rays), 99.0)
    down = rays[:, 1] < -1e-3
    ground = np.where(down, -eye[1] / np.where(down, rays[:, 1], -1), 99.0)
    colour[down] = 0.80
    depth[down] = ground[down]
    g = eye + rays * depth[:, None]
    shade = down & (np.abs(g[:, 0]) < 0.85) & (np.abs(g[:, 2]) < 2.2)
    colour[shade] = 0.38

    t, hit = march(body, eyes, rays, sketch.get("under", 0.2))
    hit &= t < depth
    i = np.flatnonzero(hit)
    p = eyes[i] + rays[i] * t[i, None]
    n = body.normal(p)
    paint = np.tile(np.array(sketch.get("paint", (0.55, 0.12, 0.05))), (len(p), 1))
    gloss = np.full(len(p), 0.45)
    for name, polygon, tone in sketch.get("marks", ()):
        u, v, seen = flat(name, p, n)
        m = seen & inside(polygon, u, v)
        paint[m], gloss[m] = tone, 0.8 if max(tone) < 0.10 else 0.45
    for name, line, tone, width in sketch.get("lines", ()):
        u, v, seen = flat(name, p, n)
        m = seen & near(line, u, v, width)
        paint[m] = tone
    hollow = np.zeros(len(p), bool)
    for ring in sketch.get("holes", ()):
        hollow |= (np.abs(n[:, 0]) > 0.35) & inside(ring, p[:, 2], p[:, 1])
    mirror = rays[i] - 2 * (rays[i] * n).sum(1, keepdims=True) * n
    fresnel = 0.05 + 0.95 * (1 - np.clip(-(rays[i] * n).sum(1), 0, 1)) ** 5
    light = 0.38 + 0.18 * n[:, 1:2] + 0.62 * np.clip(n @ sun, 0, 1)[:, None]
    colour[i] = paint * light + sky(mirror) * (fresnel * gloss * 1.6 + 0.05)[:, None]
    colour[i[hollow]] = 0.012
    depth[i] = t[i] + np.where(hollow, 0.45, 0.0)

    for cx, cy, cz, r, w in [(s * wx, *rest) for wx, *rest in sketch.get("wheels", ()) for s in (-1, 1)]:
        a = rays[:, 1] ** 2 + rays[:, 2] ** 2  # a cylinder about X
        oy, oz = eye[1] - cy, eye[2] - cz
        b = oy * rays[:, 1] + oz * rays[:, 2]
        q = b * b - a * (oy * oy + oz * oz - r * r)
        at = np.where(q > 0, (-b - np.sqrt(np.maximum(q, 0))) / a, 99.0)
        px = eye[0] + rays[:, 0] * at
        m = (q > 0) & (np.abs(px - cx) < w / 2) & (at > 0) & (at < depth)
        colour[m], depth[m] = 0.055, at[m]
        for side in (-1, 1):
            with np.errstate(divide="ignore", invalid="ignore"):
                at = (cx + side * w / 2 - eye[0]) / rays[:, 0]
            h = eye + rays * at[:, None]
            d = np.hypot(h[:, 1] - cy, h[:, 2] - cz)
            m = (d < r) & (at > 0) & (at < depth)
            colour[m] = np.where((d[m] < r * 0.62)[:, None], 0.52 - 0.25 * (np.abs(d[m] / r - 0.35) < 0.04)[:, None], 0.055)
            depth[m] = at[m]
    return Image.fromarray((np.clip(colour, 0, 1).reshape(HIGH, WIDE, 3) ** (1 / 2.2) * 255).astype(np.uint8))


def main() -> int:
    if len(sys.argv) < 5:
        print(__doc__)
        return 2
    script, call, out, *views = sys.argv[1:]
    spec = importlib.util.spec_from_file_location("generator", script)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    sketch = eval(call, vars(module))  # noqa: S307  (the caller's own command line)
    body = Grid(sketch["field"])
    pictures = [draw(sketch, [float(k) for k in view.split(",")], body) for view in views]
    across = min(2, len(pictures))
    sheet = Image.new("RGB", (WIDE * across, HIGH * -(-len(pictures) // across)))
    for k, picture in enumerate(pictures):
        sheet.paste(picture, (k % across * WIDE, k // across * HIGH))
    sheet.save(out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
