"""Build the reference rock faces: jointed blocks fused into a crag, dressed with one cliff scan (#2166).

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_crag.py

A crag is what is left when blocks fall out along joints. So the form is courses of blocks lying on
the bedding, each with its own size, tilt and setback, fused by a voxel remesh. The measured relief of
the scan (Poly Haven marble_cliff_05, CC0, a 20 m sheet of real cliff) is added along the surface, and
the mesh is reduced. UVs are projected along the nearest axis, so the scan keeps its true scale on
fronts, sides and ledges. The sheets are made by Tools/ArtPipeline/build_ground.py (Crag).

A crag stands in a slope: its back and its foot are open, inside the hill.
"""

from __future__ import annotations

import math
import sys
import tempfile
from pathlib import Path

import bmesh
import bpy
import numpy as np
from mathutils import Euler, Vector, kdtree

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[3] / "Tools" / "ArtPipeline"))

import kestrel_conifer as mesh_writer  # noqa: E402
import kestrel_nature as nature  # noqa: E402
from kestrel_publish import publish  # noqa: E402

TILE = 13.0  # metres one repeat of the sheet covers
FOOT = -2.4  # how far the crag reaches below its pivot, so that it stands on a slope
MATERIAL = {
    "Crag": {
        "pbrMetallicRoughness": {"baseColorTexture": {"index": 0}, "metallicRoughnessTexture": {"index": 2}, "metallicFactor": 1, "roughnessFactor": 1},
        "normalTexture": {"index": 1},
        "occlusionTexture": {"index": 2},
    }
}
IMAGES = ["Crag_Color.jpg", "Crag_Normal.jpg", "Crag_ARM.jpg"]
# name: half width, height, course height, voxel, triangles, seed, dip of the bedding (degrees), relief (metres)
SHAPES = {
    "CragWall": (12.0, 9.5, 1.75, 0.10, 14000, 3, -13, 0.62),
    "CragButtress": (6.0, 6.5, 1.35, 0.075, 7000, 8, -11, 0.50),
    "CragOutcrop": (3.2, 2.4, 0.75, 0.045, 3000, 21, -16, 0.30),
    "CragBlocks": (3.6, 1.2, 0.0, 0.035, 2600, 5, 0, 0.16),  # course 0: fallen blocks lying about
}


def fallen(shape):
    """Blocks that came off the face: a few large ones, more small ones, bedded in the ground."""
    half, tall, *_ , seed, _, _ = shape
    rng, out = np.random.default_rng(seed), bmesh.new()
    placed = []
    for i in range(60):
        size = tall * (1.0 if i < 2 else 0.62 if i < 6 else 0.30) * rng.uniform(0.7, 1.15)
        x, z = rng.normal(0, half * 0.42), rng.normal(0, half * 0.24)
        if any(math.hypot(x - a, z - b) < (size + c) * 0.62 for a, b, c in placed):
            continue
        placed.append((x, z, size))
        block(out, rng, (x, size * rng.uniform(0.05, 0.20), z), (size * rng.uniform(1.0, 1.7), size * rng.uniform(0.6, 0.95), size * rng.uniform(0.8, 1.2)), tuple(rng.normal(0, 0.32, 3)))
        if len(placed) == 17:
            break
    return out


def block(target, rng, centre, size, turn):
    """A box with every corner moved: flat faces that are never parallel, edges that are never level."""
    rotation = Euler(turn, "XYZ").to_matrix()
    corners = []
    for i in range(8):
        c = [(1 if i >> k & 1 else -1) * size[k] / 2 * rng.uniform(0.80, 1.06) for k in range(3)]
        corners.append(target.verts.new(rotation @ Vector(c) + Vector(centre)))
    bmesh.ops.convex_hull(target, input=corners)


def courses(shape):
    """Blocks in engine space (x right, y up, z out of the hill)."""
    half, tall, course, _, _, seed, dip, _ = shape
    rng = np.random.default_rng(seed)
    out = bmesh.new()
    slope = math.tan(math.radians(dip))
    bumps = rng.uniform(-1, 1, 6)

    def envelope(x):
        side = min(abs(x) / half, 1.0)
        wave = sum(b * math.sin((k + 1) * 1.3 * x / half + k * 1.7) for k, b in enumerate(bumps)) / 3
        return tall * (1 - side**2.6) ** 0.7 * (1 + 0.24 * wave)

    def front(x, y):
        side = abs(x) / half
        return half * 0.16 * math.cos(min(side, 1.2) * math.pi / 2) - half * 0.40 * side**3 - 0.20 * y

    row, y = 0, FOOT - abs(slope) * half
    while y < tall * 1.35 + abs(slope) * half:
        high = course * rng.uniform(0.6, 1.4)
        setback = rng.uniform(-0.25, 0.75) * course * 0.62
        x = -half * 1.08 + rng.uniform(0, course)
        while x < half * 1.08:
            wide = course * rng.uniform(0.9, 2.7)
            cx = x + wide / 2
            cy = y + high / 2 + slope * cx + rng.normal(0, 0.09) * course
            if cy + high * 0.3 < envelope(cx) and rng.random() > 0.07:
                jut = rng.normal(0, 0.13) * course
                deep = course * rng.uniform(2.6, 3.4)
                z = front(cx, max(cy, 0)) - setback + jut - deep / 2
                turn = (math.radians(rng.normal(-4, 5)), math.radians(rng.normal(0, 8) - 26 * cx / half), math.radians(dip + rng.normal(0, 4)))
                block(out, rng, (cx, cy, z), (wide * 1.16, high * 1.18, deep), turn)
            x += wide
        y += high
        row += 1
    # The hill's own body behind the blocks closes the gaps between them.
    for x in np.arange(-half * 0.92, half * 0.93, half * 0.115):
        top = envelope(x) - course * 0.6
        if top > FOOT + 0.5:
            deep = half * 0.55
            block(out, rng, (x, (top + FOOT) / 2 - 0.2, front(x, top / 2) - course * 0.62 - deep / 2), (half * 0.21, top - FOOT, deep), (math.radians(-9), math.radians(-24 * x / half), math.radians(rng.normal(0, 3))))
    return out


def relief_map():
    image = bpy.data.images.load(str(nature.scan_file("marble_cliff_05", "Displacement", "4k")))
    image.colorspace_settings.name = "Non-Color"
    w, h = image.size
    data = np.empty(w * h * 4, np.float32)
    image.pixels.foreach_get(data)
    height = data.reshape(h, w, 4)[::4, ::4, 0]  # row 0 is the bottom
    low, high = np.quantile(height, 0.001), np.quantile(height, 0.999)
    return np.clip((height - low) / (high - low), 0, 1)


def project(p, n):
    """UV (glTF: v down) along the nearest axis; fronts win ties, so a wall stays in one piece."""
    weight = np.abs(n) * np.array([1.0, 0.85, 1.25])
    axis = weight.argmax(-1)
    u = np.where(axis == 0, np.where(n[:, 0] > 0, -p[:, 2], p[:, 2]) + 4.1, p[:, 0])
    v = np.where(axis == 1, -p[:, 2] + 7.3, p[:, 1])
    return np.stack([u, -v], -1) / TILE, axis


def arrays(mesh):
    where, normal = np.empty(len(mesh.vertices) * 3, np.float32), np.empty(len(mesh.vertices) * 3, np.float32)
    mesh.vertices.foreach_get("co", where)
    mesh.vertices.foreach_get("normal", normal)
    return where.reshape(-1, 3).astype(np.float64), normal.reshape(-1, 3).astype(np.float64)


def apply(obj, kind, **settings):
    modifier = obj.modifiers.new(kind.lower(), kind)
    for key, value in settings.items():
        setattr(modifier, key, value)
    bpy.context.view_layer.objects.active = obj
    bpy.ops.object.modifier_apply(modifier=modifier.name)


def build(name, shape, relief):
    half, _, course, voxel, triangles, _, _, amount = shape
    loose = course == 0
    bm = fallen(shape) if loose else courses(shape)
    mesh = bpy.data.meshes.new(name)
    bm.to_mesh(mesh)
    obj = bpy.data.objects.new(name, mesh)
    bpy.context.collection.objects.link(obj)
    apply(obj, "REMESH", mode="VOXEL", voxel_size=voxel)
    apply(obj, "SMOOTH", factor=0.5, iterations=2)

    # The scan's relief, read through the same projection as its colour.
    where, normal = arrays(obj.data)
    rows, columns = relief.shape
    total, weights = np.zeros(len(where)), np.zeros(len(where))
    for axis in range(3):
        n = np.zeros_like(normal)
        n[:, axis] = np.where(normal[:, axis] >= 0, 1, -1)
        uv, _ = project(where, n)
        w = np.abs(normal[:, axis]) ** 6
        total += w * relief[(-uv[:, 1] * rows).astype(int) % rows, (uv[:, 0] * columns).astype(int) % columns]
        weights += w
    where += normal * ((total / weights - 0.6) * amount)[:, None]
    obj.data.vertices.foreach_set("co", where.astype(np.float32).ravel())
    obj.data.update()
    full, full_normal = arrays(obj.data)

    # Open the back and the foot: they are never seen and would cost triangles.
    bm = bmesh.new()
    bm.from_mesh(obj.data)
    back = -half * 0.62
    gone = [f for f in bm.faces if f.calc_center_median().y < -0.28] if loose else [f for f in bm.faces if f.calc_center_median().y < FOOT + 0.3 or (f.normal.z < -0.25 and f.calc_center_median().z < half * 0.1 - 1.5) or f.calc_center_median().z < back]
    bmesh.ops.delete(bm, geom=gone, context="FACES")
    # Keep the one big piece of a crag: the remesh can leave crumbs inside.
    seen, best = set(), []
    for start in () if loose else bm.faces:
        if start.index in seen:
            continue
        stack, piece = [start], []
        seen.add(start.index)
        while stack:
            f = stack.pop()
            piece.append(f)
            for e in f.edges:
                for g in e.link_faces:
                    if g.index not in seen:
                        seen.add(g.index)
                        stack.append(g)
        best = max(best, piece, key=len)
    keep = set(bm.faces) if loose else set(best)
    bmesh.ops.delete(bm, geom=[f for f in bm.faces if f not in keep], context="FACES")
    count = sum(len(f.verts) - 2 for f in bm.faces)
    bm.to_mesh(obj.data)
    apply(obj, "DECIMATE", ratio=triangles / count, use_collapse_triangulate=True)

    obj.data.calc_loop_triangles()
    corner = np.empty(len(obj.data.loop_triangles) * 3, np.int32)
    obj.data.loop_triangles.foreach_get("vertices", corner)
    corner = corner.reshape(-1, 3)
    where, _ = arrays(obj.data)
    tree = kdtree.KDTree(len(full))
    for i, p in enumerate(full):
        tree.insert(p, i)
    tree.balance()
    smooth = np.array([full_normal[[k for _, k, _ in tree.find_n(p, 6)]].mean(0) for p in where])
    a, b, c = (where[corner[:, k]] for k in range(3))
    face = np.cross(b - a, c - a)
    face /= np.maximum(np.linalg.norm(face, axis=1, keepdims=True), 1e-12)
    _, axis = project((a + b + c) / 3, face + 0.6 * smooth[corner].mean(1))
    pick = np.zeros((len(corner), 3))
    sign = np.sign(face[np.arange(len(face)), axis])
    pick[np.arange(len(face)), axis] = np.where(sign == 0, 1, sign)
    key = np.concatenate([corner.reshape(-1, 1), np.repeat(axis * 2 + (sign > 0), 3)[:, None]], 1).astype(np.int64)
    unique, first, local = np.unique(key, axis=0, return_index=True, return_inverse=True)
    uv, _ = project(where[unique[:, 0]], pick[first // 3])
    out = mesh_writer.Mesh()
    for (v, _), t in zip(unique, uv):
        out.vertex(where[v], smooth[v], tuple(t))
    out.index["Crag"] = local.reshape(-1).tolist()
    return out, where


def main():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    relief = relief_map()
    argv = sys.argv[sys.argv.index("--") + 1 :] if "--" in sys.argv else []
    with tempfile.TemporaryDirectory(prefix="kestrel-crag-") as scratch:
        stage = Path(argv[0]).resolve() if argv else Path(scratch)
        stage.mkdir(parents=True, exist_ok=True)
        names = []
        for name, shape in SHAPES.items():
            out, where = build(name, shape, relief)
            path = stage / f"{name}.gltf"
            mesh_writer.write_gltf(out, path, 1.0, MATERIAL, IMAGES)
            (stage / f"{name}.gltf.oloimport").write_text("MeshImportSettings:\n  Version: 1\n  AutoLOD:\n    PruneIslands: false\n", encoding="utf-8", newline="\n")
            names += [path.name, f"{name}.bin", f"{name}.gltf.oloimport"]
            low, high = where.min(0), where.max(0)
            print(f"{name}: {out.triangles()} triangles, {len(out.position)} vertices, x[{low[0]:.2f}, {high[0]:.2f}] y[{low[1]:.2f}, {high[1]:.2f}] z[{low[2]:.2f}, {high[2]:.2f}]")
        if not argv:
            print(f"published {len(publish(stage, HERE, names))} changed file(s)")


if __name__ == "__main__":
    main()
