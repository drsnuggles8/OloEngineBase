"""Builds a generator's part WITHOUT Blender and draws it: seconds instead of a Blender window, on any machine with numpy and Pillow (#2353).

    python dry_run.py <build_script.py> "<call>" <out.png> "ex,ey,ez,tx,ty,tz,fov" ["..." more views]

    python OloEditor/KestrelProject/Tools/ArtPipeline/dry/dry_run.py OloEditor/KestrelProject/Assets/Models/Lifts/FastQuad/build_fast_quad_stations.py \\
        "valley(0.42)" station.png "13,2.2,-6,1.0,2.6,5,46" "7.5,1.7,-1,1.4,2.4,4.5,58"

<call> is an expression in the build script's own names that returns a Builder. A view is the form of a spec's CloseUps: eye, target, field of view.

It prints triangles, materials and bounds. **A face seen from behind is magenta**: the game leaves it out, so magenta on a wall is a hole. A little of it on the
flat ends of rolled sections and notched plates means nothing: this cuts such a face into a fan, Blender does it properly.

What it cannot show: chamfers (so it counts fewer triangles than Blender does), rounded shading, the textures (a part has its strip's mean colour), shadows. It exports
nothing. The modules `bpy`, `bmesh` and `mathutils` beside it stand in for Blender's and know only what KESTREL's kits use; something new in a kit may need a line there.
"""

from __future__ import annotations

import importlib.util
import math
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.dont_write_bytecode = True
sys.path[:0] = [str(HERE), str(HERE.parent)]  # the stand-ins first

import numpy as np  # noqa: E402
from PIL import Image  # noqa: E402

WIDE, HIGH = 960, 680
MAGENTA = (1.0, 0.0, 1.0)
LIBRARY_DIR = HERE.parents[2] / "Assets" / "Materials" / "Library"


def build(script: str, call: str):
    spec = importlib.util.spec_from_file_location("generator", script)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return eval(call, vars(module))  # noqa: S307  (the caller's own command line)


def mean_colours(b):
    """A function: face -> the mean linear colour of its material or of its strip on a trim sheet."""
    from kestrel_materials import LIBRARY

    known = {}

    def colour(face):
        name, band = b.materials[face.material_index], face[b._band]
        if (name, band) not in known:
            material = LIBRARY[name]
            picture = LIBRARY_DIR / f"{material.maps}Color.png"
            tint = np.array(material.color, float)
            if picture.is_file():
                image = np.asarray(Image.open(picture).convert("RGB"), float) / 255
                if band:
                    u0, v0, u1, v1 = b._band_rect(":".join(b._bands[band - 1]))
                    h, w = image.shape[:2]
                    top, left = int((1 - v1) * h), int(u0 * w)
                    image = image[top : max(int((1 - v0) * h), top + 1), left : max(int(min(u1, 1) * w), left + 1)]
                tint = image.mean((0, 1)) ** 2.2 * tint
            known[name, band] = tint
        return known[name, band]

    return colour


def triangles(b):
    colour = mean_colours(b)
    points, colours, glass = [], [], []
    for face in b.bm.faces:
        ring = [(v.co.x, v.co.z, -v.co.y) for v in face.verts]  # Blender's axes to the engine's
        tone, clear = colour(face), "lass" in b.materials[face.material_index]
        for i in range(1, len(ring) - 1):
            points.append((ring[0], ring[i], ring[i + 1]))
            colours.append(tone)
            glass.append(clear)
    return np.array(points), np.array(colours), np.array(glass)


def draw(points, colours, glass, view):
    """One picture: a depth buffer, one sun, no shadows, snow-white ground at y = 0."""
    eye, target, fov = view[:3], view[3:6], view[6]
    back = (eye - target) / np.linalg.norm(eye - target)
    right = np.cross((0, 1, 0), back)
    right /= np.linalg.norm(right)
    up = np.cross(back, right)
    seen = (points - eye) @ np.stack([right, up, back], 1)
    depth = -seen[:, :, 2]
    focal = HIGH / 2 / math.tan(math.radians(fov / 2))
    normal = np.cross(points[:, 1] - points[:, 0], points[:, 2] - points[:, 0])
    normal /= np.maximum(np.linalg.norm(normal, axis=1, keepdims=True), 1e-12)
    behind = ((points[:, 0] - eye) * normal).sum(1) > 0
    sun = np.array([0.45, 0.70, 0.55]) / np.linalg.norm([0.45, 0.70, 0.55])
    lit = colours * (0.30 + 0.18 * normal[:, 1] + 0.75 * np.clip(normal @ sun, 0, 1))[:, None]
    lit[behind] = MAGENTA
    x = WIDE / 2 + seen[:, :, 0] / np.maximum(depth, 1e-6) * focal
    y = HIGH / 2 - seen[:, :, 1] / np.maximum(depth, 1e-6) * focal

    near = np.full((HIGH, WIDE), np.inf)
    image = np.linspace(0.55, 0.85, HIGH)[:, None, None] * np.array([0.90, 0.97, 1.05]) * np.ones((1, WIDE, 1))
    rays_x, rays_y = np.meshgrid((np.arange(WIDE) - WIDE / 2) / focal, -(np.arange(HIGH) - HIGH / 2) / focal)
    fall = (np.stack([rays_x, rays_y, -np.ones_like(rays_x)], -1) @ np.stack([right, up, back]))[..., 1]
    ground = (fall < -1e-4) & (eye[1] > 0)
    near[ground] = -eye[1] / fall[ground]
    image[ground] = 0.80

    whole = (depth > 0.05).all(1)
    for i in [*np.flatnonzero(whole & ~glass), *np.flatnonzero(whole & glass)]:
        px, py = x[i], y[i]
        x0, x1 = max(0, int(px.min())), min(WIDE - 1, int(px.max()) + 1)
        y0, y1 = max(0, int(py.min())), min(HIGH - 1, int(py.max()) + 1)
        area = (px[1] - px[0]) * (py[2] - py[0]) - (px[2] - px[0]) * (py[1] - py[0])
        if x0 > x1 or y0 > y1 or abs(area) < 1e-6 or (glass[i] and behind[i]):
            continue
        cx, cy = np.meshgrid(np.arange(x0, x1 + 1) + 0.5, np.arange(y0, y1 + 1) + 0.5)
        u = ((cx - px[0]) * (py[2] - py[0]) - (px[2] - px[0]) * (cy - py[0])) / area
        v = ((px[1] - px[0]) * (cy - py[0]) - (cx - px[0]) * (py[1] - py[0])) / area
        inside = (u >= 0) & (v >= 0) & (u + v <= 1)
        away = 1 / np.maximum((1 - u - v) / depth[i, 0] + u / depth[i, 1] + v / depth[i, 2], 1e-9)
        cell = np.s_[y0 : y1 + 1, x0 : x1 + 1]
        inside &= away < near[cell]
        if glass[i]:
            image[cell][inside] = image[cell][inside] * 0.6 + lit[i] * 0.4
        else:
            near[cell][inside] = away[inside]
            image[cell][inside] = lit[i]
    return Image.fromarray((np.clip(image, 0, 1) ** (1 / 2.2) * 255).astype(np.uint8))


def main() -> int:
    if len(sys.argv) < 5:
        print(__doc__)
        return 2
    script, call, out, *views = sys.argv[1:]
    b = build(script, call)
    low, high = b.bounds()
    print(f"{b.triangles()} triangles without chamfers, materials {b.materials}")
    print(f"bounds x[{low.x:.2f}, {high.x:.2f}] y[{low.y:.2f}, {high.y:.2f}] z[{low.z:.2f}, {high.z:.2f}] m")
    parts = triangles(b)
    pictures = [draw(*parts, np.array([float(n) for n in view.split(",")])) for view in views]
    across = min(2, len(pictures))
    sheet = Image.new("RGB", (WIDE * across, HIGH * -(-len(pictures) // across)))
    for k, picture in enumerate(pictures):
        sheet.paste(picture, (k % across * WIDE, k // across * HIGH))
    sheet.save(out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
