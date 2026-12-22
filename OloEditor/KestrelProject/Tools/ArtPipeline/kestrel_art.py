"""Shared helpers for KESTREL's headless Blender asset generators (#1930).

A generator under Assets/Models/<Kind>/<Name>/build_<name>.py does:

    import sys; from pathlib import Path
    sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))
    import kestrel_art as art

    b = art.Builder()
    b.box((0, 1, 0), (2, 2, 2), "LarchBoards", bevel=0.02)
    art.run(__file__, {"Hut": b})      # stage, export, report, publish

and is run as

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_<name>.py

Coordinates are the engine's: metres, +Y up, +Z towards the viewer, origin at the asset's pivot
(the middle of its base unless the asset README says otherwise). The builder converts to Blender's
Z-up space itself and the glTF exporter converts back (export_yup), so the generator never sees
Blender's axes. Materials are names from kestrel_materials.LIBRARY; UVs are written in metres
divided by the material's Repeat, so every surface keeps its physical texture scale.
"""

from __future__ import annotations

import json
import math
import os
import sys
import tempfile
import time
from pathlib import Path

import bmesh
import bpy
from mathutils import Matrix, Vector

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

from kestrel_materials import LIBRARY  # noqa: E402
from kestrel_publish import publish  # noqa: E402

PROJECT = HERE.parent.parent  # OloEditor/KestrelProject
LIBRARY_DIR = PROJECT / "Assets" / "Materials" / "Library"


def to_blender(p) -> Vector:
    x, y, z = p
    return Vector((x, -z, y))


def from_blender(v) -> Vector:
    return Vector((v.x, v.z, -v.y))


def rot_y(degrees: float) -> Matrix:
    """A rotation about the engine's +Y (up) axis, as a 3x3 engine-space matrix."""
    a = math.radians(degrees)
    c, s = math.cos(a), math.sin(a)
    return Matrix(((c, 0, s), (0, 1, 0), (-s, 0, c)))


class Builder:
    """Accumulates one asset's geometry in engine space, one submesh per library material."""

    def __init__(self):
        self.bm = bmesh.new()
        self.materials: list[str] = []
        self.projections: list[tuple[Vector, Vector] | None] = [None]  # index 0: box projection
        self._mode = self.bm.faces.layers.int.new("uv_projection")
        self._stack: list[tuple[Matrix, Vector]] = [(Matrix.Identity(3), Vector((0, 0, 0)))]

    # --- transforms ----------------------------------------------------------------------
    def push(self, offset=(0, 0, 0), yaw: float = 0.0):
        """Nest a local frame: later parts are rotated by `yaw` degrees about +Y, then moved."""
        rot, origin = self._stack[-1]
        self._stack.append((rot @ rot_y(yaw), origin + rot @ Vector(offset)))
        return self

    def pop(self):
        self._stack.pop()

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.pop()

    def world(self, p) -> Vector:
        rot, origin = self._stack[-1]
        return origin + rot @ Vector(p)

    def direction(self, d) -> Vector:
        return self._stack[-1][0] @ Vector(d)

    # --- faces ---------------------------------------------------------------------------
    def _material(self, name: str) -> int:
        if name not in LIBRARY:
            raise KeyError(f"{name} is not in the KESTREL material library (kestrel_materials.LIBRARY)")
        if name not in self.materials:
            self.materials.append(name)
        return self.materials.index(name)

    def _projection(self, axes) -> int:
        if axes is None:
            return 0
        u, v = (self.direction(a).normalized() for a in axes)
        self.projections.append((u, v))
        return len(self.projections) - 1

    def poly(self, points, material: str, smooth=False, uv_axes=None):
        """One planar polygon (engine space, counter-clockwise seen from its front)."""
        verts = [self.bm.verts.new(to_blender(self.world(p))) for p in points]
        face = self.bm.faces.new(verts)
        face.material_index = self._material(material)
        face.smooth = smooth
        face[self._mode] = self._projection(uv_axes)
        return face

    def _bevel(self, geom, offset: float) -> None:
        """Chamfer edges. The new faces take their neighbours' material (`material=-1`: the default is
        the mesh's first one, whatever it is)."""
        bmesh.ops.bevel(self.bm, geom=geom, offset=offset, segments=1, affect="EDGES", profile=0.5, clamp_overlap=True, material=-1)

    def box(self, center, size, material: str, yaw: float = 0.0, bevel: float = 0.0, uv_axes=None):
        """An axis-aligned (after `yaw`) box; `bevel` chamfers its edges by that many metres."""
        hx, hy, hz = (s / 2 for s in size)
        with self.push(center, yaw):
            corners = [self.world((sx * hx, sy * hy, sz * hz)) for sx in (-1, 1) for sy in (-1, 1) for sz in (-1, 1)]
        verts = [self.bm.verts.new(to_blender(c)) for c in corners]
        quads = [(0, 1, 3, 2), (4, 6, 7, 5), (0, 4, 5, 1), (2, 3, 7, 6), (0, 2, 6, 4), (1, 5, 7, 3)]
        mat, mode = self._material(material), self._projection(uv_axes)
        faces = []
        for q in quads:
            f = self.bm.faces.new([verts[i] for i in q])
            f.material_index, f[self._mode] = mat, mode
            faces.append(f)
        bmesh.ops.recalc_face_normals(self.bm, faces=faces)
        if bevel > 0:
            edges = list(dict.fromkeys(e for f in faces for e in f.edges))  # ordered: a set follows memory addresses
            self._bevel(edges + verts, bevel)
        return faces

    def beam(self, a, b, width: float, depth: float, material: str, up=(0, 1, 0), bevel: float = 0.0):
        """A rectangular member from `a` to `b` (engine space, local frame applied)."""
        a, b = self.world(a), self.world(b)
        axis = b - a
        length = axis.length
        x = axis.normalized()
        upv = self.direction(up)
        if abs(x.dot(upv.normalized())) > 0.99:
            upv = self.direction((1, 0, 0))
        z = x.cross(upv).normalized()
        y = z.cross(x)
        basis = Matrix((x, y, z)).transposed()
        self._stack.append((basis, (a + b) / 2))
        try:
            return self.box((0, 0, 0), (length, width, depth), material, bevel=bevel)
        finally:
            self._stack.pop()

    def tube(self, a, b, radius: float, material: str, sides: int = 12, caps: bool = True, radius_b: float | None = None):
        """A cylinder (or cone frustum with radius_b) from `a` to `b`, smooth-shaded."""
        a, b = self.world(a), self.world(b)
        axis = (b - a).normalized()
        helper = Vector((0, 1, 0)) if abs(axis.y) < 0.9 else Vector((1, 0, 0))
        u = axis.cross(helper).normalized()
        v = axis.cross(u)
        rb = radius if radius_b is None else radius_b
        ring_a, ring_b = [], []
        for i in range(sides):
            t = math.tau * i / sides
            d = u * math.cos(t) + v * math.sin(t)
            ring_a.append(self.bm.verts.new(to_blender(a + d * radius)))
            ring_b.append(self.bm.verts.new(to_blender(b + d * rb)))
        mat = self._material(material)
        faces = []
        for i in range(sides):
            j = (i + 1) % sides
            f = self.bm.faces.new([ring_a[i], ring_a[j], ring_b[j], ring_b[i]])
            f.material_index, f.smooth = mat, True
            faces.append(f)
        if caps:
            for ring in (ring_a, list(reversed(ring_b))):
                f = self.bm.faces.new(list(reversed(ring)) if ring is ring_a else ring)
                f.material_index = mat
                faces.append(f)
        bmesh.ops.recalc_face_normals(self.bm, faces=faces)
        return faces

    def torus(self, center, axis, major: float, minor: float, material: str, segments: int = 32, sides: int = 8):
        """A ring (a sheave's rim or a tyre) around `axis` through `center`."""
        c = self.world(center)
        n = self.direction(axis).normalized()
        helper = Vector((0, 1, 0)) if abs(n.y) < 0.9 else Vector((1, 0, 0))
        u = n.cross(helper).normalized()
        v = n.cross(u)
        rings = []
        for i in range(segments):
            t = math.tau * i / segments
            radial = u * math.cos(t) + v * math.sin(t)
            ring = []
            for k in range(sides):
                s = math.tau * k / sides
                p = c + radial * (major + minor * math.cos(s)) + n * (minor * math.sin(s))
                ring.append(self.bm.verts.new(to_blender(p)))
            rings.append(ring)
        mat = self._material(material)
        faces = []
        for i in range(segments):
            for k in range(sides):
                a, b = rings[i][k], rings[(i + 1) % segments][k]
                c2, d = rings[(i + 1) % segments][(k + 1) % sides], rings[i][(k + 1) % sides]
                f = self.bm.faces.new([a, b, c2, d])
                f.material_index, f.smooth = mat, True
                faces.append(f)
        bmesh.ops.recalc_face_normals(self.bm, faces=faces)
        return faces

    def rock(self, center, radius: float, material: str, seed: int, squash=(1.0, 0.65, 1.0)):
        """A boulder: an icosahedron with seeded per-vertex jitter, flattened by `squash`."""
        import random

        rng = random.Random(seed)
        t = (1 + 5**0.5) / 2
        raw = [(-1, t, 0), (1, t, 0), (-1, -t, 0), (1, -t, 0), (0, -1, t), (0, 1, t), (0, -1, -t), (0, 1, -t),
               (t, 0, -1), (t, 0, 1), (-t, 0, -1), (-t, 0, 1)]
        tris = [(0, 11, 5), (0, 5, 1), (0, 1, 7), (0, 7, 10), (0, 10, 11), (1, 5, 9), (5, 11, 4), (11, 10, 2), (10, 7, 6),
                (7, 1, 8), (3, 9, 4), (3, 4, 2), (3, 2, 6), (3, 6, 8), (3, 8, 9), (4, 9, 5), (2, 4, 11), (6, 2, 10),
                (8, 6, 7), (9, 8, 1)]
        c = Vector(center)
        verts = []
        for p in raw:
            v = Vector(p).normalized() * radius * rng.uniform(0.78, 1.12)
            v = Vector((v.x * squash[0], v.y * squash[1], v.z * squash[2]))
            verts.append(self.bm.verts.new(to_blender(self.world(c + v))))
        mat = self._material(material)
        faces = []
        for a, b, d in tris:
            f = self.bm.faces.new([verts[a], verts[b], verts[d]])
            f.material_index, f.smooth = mat, True
            faces.append(f)
        bmesh.ops.recalc_face_normals(self.bm, faces=faces)
        return faces

    def prism(self, outline, y0: float, y1: float, material: str, bevel: float = 0.0, cap_material: str | None = None):
        """A vertical extrusion of a convex or simple polygon (x, z pairs) from y0 to y1."""
        bottom = [self.bm.verts.new(to_blender(self.world((x, y0, z)))) for x, z in outline]
        top = [self.bm.verts.new(to_blender(self.world((x, y1, z)))) for x, z in outline]
        mat = self._material(material)
        cap = self._material(cap_material or material)
        faces = []
        n = len(outline)
        for i in range(n):
            j = (i + 1) % n
            f = self.bm.faces.new([bottom[i], bottom[j], top[j], top[i]])
            f.material_index = mat
            faces.append(f)
        for ring in (bottom, top):
            f = self.bm.faces.new(ring)
            f.material_index = cap
            faces.append(f)
        bmesh.ops.recalc_face_normals(self.bm, faces=faces)
        if bevel > 0:
            edges = list(dict.fromkeys(e for f in faces for e in f.edges))  # ordered: a set follows memory addresses
            self._bevel(edges + bottom + top, bevel)
        return faces

    def roof_plane(self, eave_a, eave_b, ridge_b, ridge_a, thickness: float, material: str, edge_material: str | None = None):
        """A sloped roof slab: eave edge a-b, ridge edge a-b; shingle rows run along the eave."""
        pts = [self.world(p) for p in (eave_a, eave_b, ridge_b, ridge_a)]
        along = (pts[1] - pts[0]).normalized()
        downslope = (pts[0] - pts[3]).normalized()
        normal = along.cross(-downslope).normalized()
        if normal.y < 0:
            normal = -normal
        top = [self.bm.verts.new(to_blender(p)) for p in pts]
        under = [self.bm.verts.new(to_blender(p - normal * thickness)) for p in pts]
        rot = self._stack[-1][0]
        # UV axes are in the current frame; express them in local space for _projection.
        inv = rot.inverted()
        proj = self._projection((inv @ along, inv @ -downslope))
        mat = self._material(material)
        edge = self._material(edge_material or material)
        faces = []
        f = self.bm.faces.new(top)
        f.material_index, f[self._mode] = mat, proj
        faces.append(f)
        f = self.bm.faces.new(list(reversed(under)))
        f.material_index = edge
        faces.append(f)
        for i in range(4):
            j = (i + 1) % 4
            f = self.bm.faces.new([top[i], under[i], under[j], top[j]])
            f.material_index = edge
            faces.append(f)
        bmesh.ops.recalc_face_normals(self.bm, faces=faces)
        return faces

    # --- output --------------------------------------------------------------------------
    def _write_uvs(self, layer):
        for face in self.bm.faces:
            material = LIBRARY[self.materials[face.material_index]]
            scale = 1.0 / material.repeat if material.repeat > 0 else 1.0
            projection = self.projections[face[self._mode]]
            n = from_blender(face.normal)
            for loop in face.loops:
                p = from_blender(loop.vert.co)
                # An override projects onto its own plane; a face nearly perpendicular to that
                # plane (a log's end grain) would collapse to a line, so it takes the box map.
                if projection is not None and abs(n.dot(projection[0].cross(projection[1]))) > 0.25:
                    u_axis, v_axis = projection
                    uv = (p.dot(u_axis), p.dot(v_axis))
                elif abs(n.y) >= max(abs(n.x), abs(n.z)):
                    uv = (p.x, -p.z)
                elif abs(n.x) >= abs(n.z):
                    uv = (-p.z if n.x > 0 else p.z, p.y)
                else:
                    uv = (p.x if n.z > 0 else -p.x, p.y)
                loop[layer].uv = (uv[0] * scale, uv[1] * scale)

    def triangles(self) -> int:
        return sum(len(f.verts) - 2 for f in self.bm.faces)

    def bounds(self) -> tuple[Vector, Vector]:
        points = [from_blender(v.co) for v in self.bm.verts]
        lo = Vector((min(p.x for p in points), min(p.y for p in points), min(p.z for p in points)))
        hi = Vector((max(p.x for p in points), max(p.y for p in points), max(p.z for p in points)))
        return lo, hi

    def to_object(self, name: str):
        bmesh.ops.remove_doubles(self.bm, verts=self.bm.verts, dist=1e-5)
        layer = self.bm.loops.layers.uv.new("Metres")
        self._write_uvs(layer)
        mesh = bpy.data.meshes.new(name)
        self.bm.to_mesh(mesh)
        for material in self.materials:
            mesh.materials.append(_blender_material(material))
        obj = bpy.data.objects.new(name, mesh)
        bpy.context.collection.objects.link(obj)
        return obj


def _blender_material(name: str):
    existing = bpy.data.materials.get(name)
    if existing:
        return existing
    spec = LIBRARY[name]
    mat = bpy.data.materials.new(name)
    mat.use_nodes = True
    shader = mat.node_tree.nodes.get("Principled BSDF")
    shader.inputs["Base Color"].default_value = (*spec.color, 1)
    shader.inputs["Metallic"].default_value = spec.metallic if not spec.textured else 0.0
    shader.inputs["Roughness"].default_value = spec.roughness if not spec.textured else 0.8
    return mat


def bind_library(descriptor: Path, destination: Path) -> None:
    """Point each library material at the shared maps in Assets/Materials/Library/ (relative URIs)."""
    doc = json.loads(descriptor.read_text(encoding="utf-8"))
    relative = Path(os.path.relpath(LIBRARY_DIR, destination)).as_posix()
    doc["images"], doc["textures"], doc["samplers"] = [], [], [{"magFilter": 9729, "minFilter": 9987, "wrapS": 10497, "wrapT": 10497}]
    index: dict[str, int] = {}

    def texture(file: str) -> dict:
        if file not in index:
            doc["images"].append({"uri": f"{relative}/{file}"})
            doc["textures"].append({"source": len(doc["images"]) - 1, "sampler": 0})
            index[file] = len(doc["textures"]) - 1
        return {"index": index[file]}

    for mat in doc.get("materials", []):
        spec = LIBRARY.get(mat["name"])
        if spec is None:
            raise KeyError(f"{descriptor.name}: material {mat['name']} is not in the library")
        pbr = mat.setdefault("pbrMetallicRoughness", {})
        pbr["baseColorFactor"] = [*spec.color, 1.0]
        pbr["metallicFactor"] = spec.metallic
        pbr["roughnessFactor"] = spec.roughness
        for key in ("baseColorTexture", "metallicRoughnessTexture"):
            pbr.pop(key, None)
        mat.pop("normalTexture", None)
        mat.pop("occlusionTexture", None)
        if spec.textured:
            pbr["metallicFactor"], pbr["roughnessFactor"] = 1.0, 1.0
            pbr["baseColorTexture"] = texture(f"{spec.maps}Color.png")
            pbr["metallicRoughnessTexture"] = texture(f"{spec.maps}ORM.png")
            mat["normalTexture"] = texture(f"{spec.maps}Normal.png")
            mat["occlusionTexture"] = texture(f"{spec.maps}ORM.png")
    for key in ("images", "textures", "samplers"):
        if not doc[key]:
            del doc[key]
    descriptor.write_text(json.dumps(doc, indent=1) + "\n", encoding="utf-8", newline="\n")


_COMPONENTS = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4}
_DTYPES = {5121: "u1", 5123: "u2", 5125: "u4", 5126: "f4"}


def canonicalize(descriptor: Path) -> None:
    """Rewrite every primitive in a canonical order, so a rebuild is byte-identical.

    Blender's ops and exporter emit vertices and triangles in an order that depends on memory
    layout (whether Python had a bytecode cache was enough to change it). Here each primitive's
    unique vertices are sorted by their attribute bytes, each triangle is rotated to start at its
    smallest vertex (winding kept), and the triangles are sorted. The geometry is unchanged; the
    engine's mesh optimiser reorders for the GPU on import anyway.
    """
    import numpy as np

    doc = json.loads(descriptor.read_text(encoding="utf-8"))
    buffer_path = descriptor.parent / doc["buffers"][0]["uri"]
    blob = bytearray(buffer_path.read_bytes())

    def view(accessor_index):
        acc = doc["accessors"][accessor_index]
        bv = doc["bufferViews"][acc["bufferView"]]
        start = bv.get("byteOffset", 0) + acc.get("byteOffset", 0)
        width = _COMPONENTS[acc["type"]]
        dtype = np.dtype("<" + _DTYPES[acc["componentType"]])
        if bv.get("byteStride", width * dtype.itemsize) != width * dtype.itemsize:
            raise ValueError(f"{descriptor.name}: interleaved buffers are not canonicalised")
        count = acc["count"]
        return start, np.frombuffer(bytes(blob[start : start + count * width * dtype.itemsize]), dtype=dtype).reshape(count, width).copy()

    # Permuting in place is only safe when nothing else indexes the same bytes: refuse morph targets
    # (the generators never emit any) and give a primitive its own copy of an accessor it shares. The
    # exporter shares one between primitives whose bytes happen to be equal, two boxes' indices say.
    if any("targets" in prim for mesh in doc["meshes"] for prim in mesh["primitives"]):
        raise ValueError(f"{descriptor.name}: morph targets; canonicalize() would corrupt them")
    seen: set[int] = set()

    def own(index: int) -> int:
        if index not in seen:
            seen.add(index)
            return index
        acc = dict(doc["accessors"][index])
        bv = dict(doc["bufferViews"][acc["bufferView"]])
        start = bv.get("byteOffset", 0)
        blob.extend(b"\0" * (-len(blob) % 4))
        bv["byteOffset"] = len(blob)
        blob.extend(blob[start : start + bv["byteLength"]])
        doc["bufferViews"].append(bv)
        acc["bufferView"] = len(doc["bufferViews"]) - 1
        doc["accessors"].append(acc)
        seen.add(len(doc["accessors"]) - 1)
        return len(doc["accessors"]) - 1

    before = len(blob)
    for mesh in doc["meshes"]:
        for prim in mesh["primitives"]:
            prim["attributes"] = {name: own(index) for name, index in prim["attributes"].items()}
            prim["indices"] = own(prim["indices"])
    for mesh in doc["meshes"]:
        for prim in mesh["primitives"]:
            attrs = {name: view(index) for name, index in sorted(prim["attributes"].items())}
            istart, indices = view(prim["indices"])
            tris = indices.reshape(-1, 3).astype(np.int64)
            count = next(iter(attrs.values()))[1].shape[0]
            keys = np.concatenate([a.view(np.uint8).reshape(count, -1) for _, a in attrs.values()], axis=1)
            order = np.lexsort(keys.T[::-1])  # vertices by their attribute bytes
            remap = np.empty(count, dtype=np.int64)
            remap[order] = np.arange(count)
            tris = remap[tris]
            roll = np.argmin(tris, axis=1)
            tris = np.stack([tris[np.arange(len(tris)), (roll + k) % 3] for k in range(3)], axis=1)
            tris = tris[np.lexsort(tris.T[::-1])]
            for name, (start, values) in attrs.items():
                data = values[order].tobytes()
                blob[start : start + len(data)] = data
            data = tris.astype(indices.dtype).reshape(-1, 1).tobytes()
            blob[istart : istart + len(data)] = data
    if len(blob) != before:
        doc["buffers"][0]["byteLength"] = len(blob)
        descriptor.write_text(json.dumps(doc, indent=1) + "\n", encoding="utf-8", newline="\n")
    buffer_path.write_bytes(bytes(blob))


def export(obj, stage: Path, destination: Path) -> Path:
    bpy.ops.object.select_all(action="DESELECT")
    obj.select_set(True)
    bpy.context.view_layer.objects.active = obj
    path = stage / f"{obj.name}.gltf"
    bpy.ops.export_scene.gltf(
        filepath=str(path),
        export_format="GLTF_SEPARATE",
        use_selection=True,
        export_yup=True,
        export_animations=False,
        export_tangents=False,
        export_extras=False,
        export_materials="EXPORT",
        export_image_format="NONE",
    )
    canonicalize(path)
    bind_library(path, destination)
    return path


# Every generated model is built from closed pieces, so its auto-LOD chain prunes small islands
# first (MeshImportSettings.h). Written beside each .gltf as <name>.gltf.oloimport.
MESH_IMPORT_SETTINGS = "MeshImportSettings:\n  Version: 1\n  AutoLOD:\n    PruneIslands: true\n"


def run(generator: str, parts: dict[str, Builder]) -> None:
    """Stage every part, export, print the budget report, then publish next to the generator.

    `--stage-only <dir>` writes into <dir> and publishes nothing (used by the pipeline tests).
    """
    started = time.perf_counter()
    bpy.ops.wm.read_factory_settings(use_empty=True)
    argv = sys.argv[sys.argv.index("--") + 1 :] if "--" in sys.argv else []
    destination = Path(generator).resolve().parent
    stage_only = Path(argv[argv.index("--stage-only") + 1]).resolve() if "--stage-only" in argv else None
    with tempfile.TemporaryDirectory(prefix="kestrel-art-") as scratch:
        stage = stage_only or Path(scratch)
        stage.mkdir(parents=True, exist_ok=True)
        names = []
        report = []
        for name, builder in parts.items():
            lo, hi = builder.bounds()
            tris = builder.triangles()
            obj = builder.to_object(name)
            path = export(obj, stage, destination)
            # Saved import settings: kit-built models need island pruning to get an LOD chain.
            (stage / (path.name + ".oloimport")).write_text(MESH_IMPORT_SETTINGS, encoding="utf-8", newline="\n")
            names += [path.name, path.with_suffix(".bin").name, path.name + ".oloimport"]
            report.append(
                f"  {name}: {tris} triangles, {len(builder.materials)} materials, "
                f"bounds x[{lo.x:.2f}, {hi.x:.2f}] y[{lo.y:.2f}, {hi.y:.2f}] z[{lo.z:.2f}, {hi.z:.2f}] m"
            )
        print("KESTREL art budget report (" + Path(generator).name + ")")
        print("\n".join(report))
        if stage_only is None:
            changed = publish(stage, destination, names)
            print(f"published {len(changed)} changed file(s) to {destination}")
    print(f"generator time {time.perf_counter() - started:.1f} s")
