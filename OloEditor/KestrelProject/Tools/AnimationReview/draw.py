"""Pictures of KESTREL's people on the processor: triangles with a depth buffer, a snow plane with a grid, a sun shadow (#1748).

No Blender, no graphics card, no window. The grid is half a metre and lies still in the snow, so that a foot that
slides is seen to slide. What is under the snow is painted red. For judging movement, not looks.
"""

from math import cos, radians, sin, tan

import numpy as np
from PIL import Image, ImageDraw

SUN = np.array([.42, .78, .30])
SUN = SUN / np.linalg.norm(SUN)
SKY = np.array([.70, .79, .90])


class Camera:
    def __init__(self, eye, target, fov, size, up=(0, 1, 0)):
        self.eye, target = np.asarray(eye, float), np.asarray(target, float)
        f = target - self.eye
        f /= np.linalg.norm(f)
        r = np.cross(f, up)
        r /= np.linalg.norm(r)
        self.axes = np.stack([r, np.cross(r, f), f])
        self.w, self.h = size
        self.scale = self.h / 2 / tan(radians(fov) / 2)

    def project(self, p):
        q = (p - self.eye) @ self.axes.T
        z = np.maximum(q[:, 2], 1e-3)
        return self.w / 2 + self.scale * q[:, 0] / z, self.h / 2 - self.scale * q[:, 1] / z, q[:, 2]

    def rays(self):
        x, y = np.meshgrid(np.arange(self.w) + .5, np.arange(self.h) + .5)
        return np.stack([(x - self.w / 2) / self.scale, (self.h / 2 - y) / self.scale, np.ones_like(x)], -1) @ self.axes


def around(target, azimuth, elevation, distance):
    """An eye that sees the person from azimuth degrees: 0 from ahead, 90 from its left side, 180 from behind."""
    a, e = radians(azimuth), radians(elevation)
    return np.asarray(target, float) + distance * np.array([sin(a) * cos(e), sin(e), cos(a) * cos(e)])


def candidates(x, y, camera):
    """Every pixel in the box of every triangle, with its place in the triangle."""
    x0, x1 = np.clip(np.floor(x.min(1) - .5), 0, camera.w).astype(int), np.clip(np.ceil(x.max(1) + .5), 0, camera.w).astype(int)
    y0, y1 = np.clip(np.floor(y.min(1) - .5), 0, camera.h).astype(int), np.clip(np.ceil(y.max(1) + .5), 0, camera.h).astype(int)
    wide, high = np.maximum(x1 - x0, 0), np.maximum(y1 - y0, 0)
    area = wide * high
    which = np.repeat(np.arange(len(x)), area)
    inside = np.arange(len(which)) - np.repeat(np.cumsum(area) - area, area)
    px, py = x0[which] + inside % np.maximum(wide[which], 1), y0[which] + inside // np.maximum(wide[which], 1)
    ax, ay = x[which, 0], y[which, 0]
    ux, uy, vx, vy = x[which, 1] - ax, y[which, 1] - ay, x[which, 2] - ax, y[which, 2] - ay
    det = ux * vy - uy * vx
    det = np.where(np.abs(det) < 1e-9, np.nan, det)
    qx, qy = px + .5 - ax, py + .5 - ay
    b = (qx * vy - qy * vx) / det
    c = (ux * qy - uy * qx) / det
    with np.errstate(invalid="ignore"):
        ok = (b >= -1e-4) & (c >= -1e-4) & (b + c <= 1 + 1e-4)
    return which[ok], px[ok], py[ok], b[ok], c[ok]


class Snow:
    """A plane through `at`, falling `grade` metres a metre towards `down` (a heading, radians from +Z towards +X)."""

    def __init__(self, at=(0, 0, 0), grade=0.0, down=0.0):
        self.at, self.normal = np.asarray(at, float), np.array([grade * sin(down), 1, grade * cos(down)])
        self.normal /= np.linalg.norm(self.normal)

    def under(self, p):
        """How far above the snow a point is, straight down."""
        return ((p - self.at) @ self.normal) / self.normal[1]


def picture(items, camera, snow=None, sharp=2, grid=.5):
    """`items`: (points, normals, triangles, colour of each triangle). Returns an image."""
    fine = Camera.__new__(Camera)
    fine.eye, fine.axes, fine.w, fine.h, fine.scale = camera.eye, camera.axes, camera.w * sharp, camera.h * sharp, camera.scale * sharp
    image = np.tile(SKY, (fine.h, fine.w, 1)).reshape(-1, 3)
    depth = np.full(fine.w * fine.h, np.inf)
    if snow:
        rays = fine.rays().reshape(-1, 3)
        down = rays @ snow.normal
        with np.errstate(divide="ignore"):
            t = np.where(down < -1e-6, ((snow.at - fine.eye) @ snow.normal) / down, np.inf)
        seen = np.isfinite(t) & (t < 400)
        at = fine.eye + rays[seen] * t[seen, None]
        # Lines as wide as a pixel or two, fading with the distance.
        width = np.maximum(.008, t[seen] / fine.scale * .9)
        lines = (np.abs((at[:, 0] / grid + .5) % 1 - .5) * grid < width) | (np.abs((at[:, 2] / grid + .5) % 1 - .5) * grid < width)
        fade = np.clip(1.6 - t[seen] / 18, .0, 1)[:, None]
        image[seen] = np.array([.93, .945, .97]) - lines[:, None] * fade * np.array([.17, .14, .09])
        depth[seen] = np.inf  # people stand in it: what is under it stays visible, in red
        shade = np.zeros(fine.w * fine.h, bool)
        for points, _, triangles, _ in items:
            high = snow.under(points)
            fallen = points - SUN * (np.maximum(high, 0) * snow.normal[1] / (SUN @ snow.normal))[:, None]
            x, y, z = fine.project(fallen)
            keep = (z[triangles] > .1).all(1) & (high[triangles] > -.02).any(1)
            _, px, py, _, _ = candidates(x[triangles[keep]], y[triangles[keep]], fine)
            shade[py * fine.w + px] = True
        shade &= seen_mask(seen)
        image[shade] *= (.70, .76, .86)
    for points, normals, triangles, colours in items:
        x, y, z = fine.project(points)
        keep = (z[triangles] > .1).all(1)
        triangles, paint = triangles[keep], colours[keep]
        which, px, py, b, c = candidates(x[triangles], y[triangles], fine)
        if not len(which):
            continue
        corners = triangles[which]
        zs = 1 / ((1 - b - c) / z[corners[:, 0]] + b / z[corners[:, 1]] + c / z[corners[:, 2]])
        index = py * fine.w + px
        order = np.lexsort((zs, index))
        first = order[np.concatenate([[True], np.diff(index[order]) != 0])]
        first = first[zs[first] < depth[index[first]]]
        corners, bb, cc = corners[first], b[first, None], c[first, None]
        n = normals[corners[:, 0]] * (1 - bb - cc) + normals[corners[:, 1]] * bb + normals[corners[:, 2]] * cc
        p = points[corners[:, 0]] * (1 - bb - cc) + points[corners[:, 1]] * bb + points[corners[:, 2]] * cc
        n /= np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-6)
        back = np.sum(n * (fine.eye - p), 1) < 0
        n[back] *= -1
        light = .50 + .22 * n[:, 1:2] + .62 * np.maximum(n @ SUN, 0)[:, None]
        colour = np.clip(np.clip(paint[which[first]], 0, 1) ** (1 / 2.2) * light, 0, 1)
        if snow:
            colour[snow.under(p) < -.012] = (.95, .10, .10)
        image[index[first]] = colour
        depth[index[first]] = zs[first]
    image = image.reshape(camera.h, sharp, camera.w, sharp, 3).mean((1, 3))
    return Image.fromarray((np.clip(image, 0, 1) * 255).astype(np.uint8))


def seen_mask(seen):
    return seen


def person(body, place, turn, frame=None):
    """A posed body as an item of a picture. `frame` takes it into the world, 4 x 4."""
    points, normals = body.skin(place, turn)
    if frame is not None:
        points, normals = points @ frame[:3, :3].T + frame[:3, 3], normals @ frame[:3, :3].T
    return points, normals, body.tri, body.colours[body.mat]


def tile(pictures, columns, labels=None, gap=3):
    """Pictures of one size side by side, a word in each."""
    w, h = pictures[0].size
    rows = -(-len(pictures) // columns)
    out = Image.new("RGB", (columns * (w + gap) - gap, rows * (h + gap) - gap), (40, 40, 44))
    for i, one in enumerate(pictures):
        if labels:
            ImageDraw.Draw(one).text((5, 3), labels[i], fill=(170, 0, 0))
        out.paste(one, (i % columns * (w + gap), i // columns * (h + gap)))
    return out
