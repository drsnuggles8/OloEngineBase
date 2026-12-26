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

A trim sheet's material name carries a band, "TrimLift:green" (kestrel_scans.TRIMS): the part maps
onto that strip of the sheet, along its length, and every band of one sheet is one material and one
draw call. `Builder(finish=True)` is the quality bar's finish (#2147): chamfers shade as rounded
edges (area-weighted normals), so build with `bevel` where an edge should catch the light.
"""

from __future__ import annotations

import contextlib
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
from kestrel_scans import PIXELS_PER_METRE, SHEET, SHEET_METRES, TRIMS  # noqa: E402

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


BACKS_ALLOWED = 0.01  # share of an asset's visible area; see Builder._refuse_backs


class Builder:
    """Accumulates one asset's geometry in engine space, one submesh per library material."""

    def __init__(self, finish: bool = False):
        self.finish = finish
        self.bm = bmesh.new()
        self.materials: list[str] = []
        self.projections: list[tuple[Vector, Vector] | None] = [None]  # index 0: box projection
        self._mode = self.bm.faces.layers.int.new("uv_projection")
        self._band = self.bm.faces.layers.int.new("trim_band")  # 0: not on a trim sheet, else index + 1 in _bands
        self._explicit = self.bm.faces.layers.int.new("uv_explicit")  # 1: the loops' own UVs below are final
        self._part = self.bm.faces.layers.int.new("part")  # what `part` marked: HOUSE, or a piece of a door that opens
        self._uv = self.bm.loops.layers.uv.new("Explicit")
        self._bands: list[tuple[str, str]] = []
        self._band_of: dict[str, int] = {}
        self._stack: list[tuple[Matrix, Vector]] = [(Matrix.Identity(3), Vector((0, 0, 0)))]
        self._approaches: list[tuple[str, Matrix, Vector, Vector, Vector]] = []  # what `approach` keeps clear
        self.marks: dict[str, Vector] = {}  # named places, the hinge of a door; they settle with the house

    # --- transforms ----------------------------------------------------------------------
    def push(self, offset=(0, 0, 0), yaw: float = 0.0):
        """Nest a local frame: later parts are rotated by `yaw` degrees about +Y, then moved."""
        rot, origin = self._stack[-1]
        self._stack.append((rot @ rot_y(yaw), origin + rot @ Vector(offset)))
        return self

    def push_axes(self, origin, x, y):
        """Nest a local frame from two perpendicular directions: +X along `x`, +Y along `y`."""
        rot, at = self._stack[-1]
        ux, uy = Vector(x).normalized(), Vector(y)
        uy = (uy - ux * uy.dot(ux)).normalized()
        self._stack.append((rot @ Matrix((ux, uy, ux.cross(uy))).transposed(), at + rot @ Vector(origin)))
        return self

    def pop(self):
        self._stack.pop()

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.pop()

    def approach(self, what: str, low, high):
        """Keep the box from `low` to `high` (current frame) clear: the way to a door, a counter, a bench. Export refuses a part
        that has anything in it; the ski school once had its sign in front of the steps (#2147)."""
        rot, origin = self._stack[-1]
        self._approaches.append((what, rot.copy(), origin.copy(), Vector(low), Vector(high)))

    @contextlib.contextmanager
    def part(self, number: int):
        """Mark every face made inside as `number`, for `only`."""
        before = set(self.bm.faces)
        yield self
        for face in self.bm.faces:
            if face not in before:
                face[self._part] = number

    def mark(self, name: str, at) -> None:
        self.marks[name] = self.world(at)

    def only(self, keep, pivot: str | None = None, clear: float | None = None) -> "Builder":
        """A copy with only the faces whose `part` is in `keep`. With `pivot`, a mark's name, it hangs at that place: its textures stay as they
        lie in the whole model, so that nothing jumps when the game shows the pieces instead of it. `clear`: nothing of it reaches lower than this
        (metres above the ground)."""
        new = Builder(self.finish)
        new.bm.free()
        new.bm = self.bm.copy()
        new.projections, new._bands, new._band_of = list(self.projections), list(self._bands), dict(self._band_of)
        new.marks = dict(self.marks)
        faces = new.bm.faces.layers.int
        new._mode, new._band, new._explicit, new._part = (faces[name] for name in ("uv_projection", "trim_band", "uv_explicit", "part"))
        new._uv = new.bm.loops.layers.uv["Explicit"]
        bmesh.ops.delete(new.bm, geom=[f for f in new.bm.faces if f[new._part] not in keep], context="FACES")
        used = sorted({f.material_index for f in new.bm.faces})
        new.materials = [self.materials[k] for k in used]
        for f in new.bm.faces:
            f.material_index = used.index(f.material_index)
        if pivot is None:
            new._approaches = list(self._approaches)
            return new
        new.bm.normal_update()
        for f in new.bm.faces:
            if not f[new._explicit]:
                if not f[new._band]:
                    raise ValueError(f"{pivot}: a moving part is made of trim sheets only; {new.materials[f.material_index]} would slide on it")
                new._trim_uv(f)
        away = to_blender(self.marks[pivot])
        for v in new.bm.verts:
            if clear is not None:
                v.co.z = max(v.co.z, clear)
            v.co = v.co - away
        return new

    def _refuse_backs(self, name: str) -> None:
        """Look at the part from sixteen sides, level and from above, and refuse it if too much of what shows is a face's back.

        The game does not draw backs, Blender's renders do: the left half of every iron roof was missing in the game's eyes and
        looked right in every preview (#2147). A little is unavoidable (a slit between two boards), hence BACKS_ALLOWED. Faces
        with a twin facing the other way, such as canvas, do not count, nor does what lies below the ground.
        """
        from mathutils.bvhtree import BVHTree

        self.bm.normal_update()
        tree = BVHTree.FromBMesh(self.bm)
        points = [v.co for v in self.bm.verts if v.co.z > 0.02] or [v.co for v in self.bm.verts]  # a hanging part lies below its pivot
        floor = 0.02 if any(v.co.z > 0.02 for v in self.bm.verts) else -math.inf
        low, high = (Vector(f(p[k] for p in points) for k in range(3)) for f in (min, max))
        middle, reach = (low + high) / 2, (high - low).length / 2
        seen, backs = 0, []
        for level in (4.0, 32.0):
            for turn in range(8):
                a, e = math.radians(45 * turn + 11), math.radians(level)
                to = Vector((math.sin(a) * math.cos(e), -math.cos(a) * math.cos(e), math.sin(e)))
                right = Vector((math.cos(a), math.sin(a), 0.0))
                up = to.cross(right)
                n = 70
                for i in range(n):
                    for j in range(n):
                        start = middle + to * (reach * 1.5) + right * (reach * (2 * (i + 0.5) / n - 1)) + up * (reach * (2 * (j + 0.5) / n - 1))
                        at, normal, _, _ = tree.ray_cast(start, -to)
                        if at is None or at.z < floor:
                            continue
                        seen += 1
                        if normal.dot(to) < -1e-3 and not any(other.dot(to) > 1e-3 for _, other, _, _ in tree.find_nearest_range(at, 0.004)):
                            backs.append(at)
        share = len(backs) / max(1, seen)
        if share > BACKS_ALLOWED:
            worst = max(backs, key=lambda p: sum((p - q).length < 0.5 for q in backs[:: max(1, len(backs) // 200)]))
            at = from_blender(worst)
            raise ValueError(f"{name}: {share:.1%} of what one sees of it are the backs of faces, which the game leaves out, most of them near ({at.x:.1f}, {at.y:.1f}, {at.z:.1f})")

    def _refuse_blocked_approach(self, name: str) -> None:
        faces = [[from_blender(v.co) for v in f.verts] for f in self.bm.faces]
        for what, rot, origin, low, high in self._approaches:
            inverse = rot.transposed()
            corners = [origin + rot @ Vector((x, y, z)) for x in (low.x, high.x) for y in (low.y, high.y) for z in (low.z, high.z)]
            near = [Vector(min(c[k] for c in corners) for k in range(3)), Vector(max(c[k] for c in corners) for k in range(3))]
            for points in faces:
                if any(max(p[k] for p in points) < near[0][k] or min(p[k] for p in points) > near[1][k] for k in range(3)):
                    continue
                # Cut the face to the box; whatever is left of it stands in the way.
                piece = [inverse @ (p - origin) for p in points]
                for k in range(3):
                    for limit, sign in ((low[k], 1), (high[k], -1)):
                        kept = []
                        for a, c in zip(piece, piece[1:] + piece[:1]):
                            da, dc = sign * (a[k] - limit), sign * (c[k] - limit)
                            if da >= 0:
                                kept.append(a)
                            if (da >= 0) != (dc >= 0):
                                kept.append(a + (c - a) * (da / (da - dc)))
                        piece = kept
                if len(piece) > 2:
                    at = origin + rot @ (sum(piece, Vector((0, 0, 0))) / len(piece))
                    raise ValueError(f"{name}: something stands in the way to the {what}, near ({at.x:.2f}, {at.y:.2f}, {at.z:.2f})")

    def settle(self, amount: float = 0.018, seed: float = 1.0, still=()):
        """Let a finished house settle: every line in it gives by up to about `amount` metres over a few metres, as after two hundred
        winters. One continuous movement, so nothing opens; at the ground it stays where it is.

        `still` are boxes (low, high) that do not move, for roofs: a face as long as the house cannot follow the shingles on it, and
        would come through them."""
        from mathutils import noise

        def settled(p):
            up = min(1.0, max(0.0, p.y) / 1.6)
            for low, high in still:
                away = math.sqrt(sum(max(low[k] - p[k], 0.0, p[k] - high[k]) ** 2 for k in range(3)))
                t = min(1.0, away / 0.8)
                up *= t * t * (3 - 2 * t)
            if up <= 0.0:
                return None
            q = Vector((p.x / 4.3, p.y / 3.1, p.z / 4.3))
            a, c, e = (noise.noise(q + Vector((seed * 5.1 + k * 17.3, k * 3.7, seed))) for k in range(3))
            return p + Vector((a * amount, c * amount * 0.75, e * amount)) * (2.0 * up)

        for v in self.bm.verts:
            p = settled(from_blender(v.co))
            if p is not None:
                v.co = to_blender(p)
        self.marks = {name: settled(p) or p for name, p in self.marks.items()}

    def world(self, p) -> Vector:
        rot, origin = self._stack[-1]
        return origin + rot @ Vector(p)

    def direction(self, d) -> Vector:
        return self._stack[-1][0] @ Vector(d)

    # --- faces ---------------------------------------------------------------------------
    def _material(self, name: str) -> int:
        name, _, band = name.partition(":")
        if name in TRIMS and band not in TRIMS[name]:
            raise KeyError(f"{name} has no band '{band}' (kestrel_scans.TRIMS)")
        if name not in LIBRARY:
            raise KeyError(f"{name} is not in the KESTREL material library (kestrel_materials.LIBRARY)")
        if name not in self.materials:
            self.materials.append(name)
        return self.materials.index(name)

    def _paint(self, faces, material: str, smooth: bool | None = None, mode: int = 0) -> None:
        """Give faces their material and, on a trim sheet, their band."""
        index = self._material(material)
        band = 0
        if ":" in material:
            if material not in self._band_of:
                self._bands.append(tuple(material.split(":")))
                self._band_of[material] = len(self._bands)
            band = self._band_of[material]
        for f in faces:
            f.material_index, f[self._band], f[self._mode] = index, band, mode
            if smooth is not None:
                f.smooth = smooth

    def _band_rect(self, material: str) -> tuple[float, float, float, float]:
        """A band's (u0, v0, u1, v1), v0 its lower edge, one pixel inside so mips do not bleed."""
        sheet, band = material.split(":")
        b = TRIMS[sheet][band]
        x0, x1 = b.cell or (0, SHEET)
        inset = 1.0
        return x0 / SHEET + (inset / SHEET if b.cell else 0), 1 - (b.y1 - inset) / SHEET, x1 / SHEET - (inset / SHEET if b.cell else 0), 1 - (b.y0 + inset) / SHEET

    def _set_uv(self, face, uvs) -> None:
        """Final UVs for a face, by vertex (kept through bmesh's reordering)."""
        face[self._explicit] = 1
        for loop in face.loops:
            loop[self._uv].uv = uvs[loop.vert]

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
        self._paint([face], material, smooth, self._projection(uv_axes))
        return face

    def _bevel(self, geom, offset: float, material: str, mode: int = 0) -> list:
        """Chamfer edges. The new faces take their neighbours' material (`material=-1`: the default is
        the mesh's first one, whatever it is) but not our UV layers, so a trim sheet's part gets those here.

        Returns every face of the chamfered piece. bmesh replaces the faces it was given, so whoever wants to
        treat one of them (sawn ends, a stone's own picture) must look for it here and not keep the old one."""
        made = bmesh.ops.bevel(self.bm, geom=geom, offset=offset, segments=1, affect="EDGES", profile=0.5, clamp_overlap=True, material=-1)
        if self._bands:
            self._paint(made["faces"], material, None, mode)
            for f in made["faces"]:
                f[self._explicit] = 0
        return list(dict.fromkeys(f for c in made["faces"] for v in c.verts for f in v.link_faces))

    def box(self, center, size, material: str, yaw: float = 0.0, bevel: float = 0.0, uv_axes=None):
        """An axis-aligned (after `yaw`) box; `bevel` chamfers its edges by that many metres.

        Returns its faces, the six sides first, in the order -X, +X, -Y, +Y, -Z, +Z.
        """
        hx, hy, hz = (s / 2 for s in size)
        with self.push(center, yaw):
            corners = [self.world((sx * hx, sy * hy, sz * hz)) for sx in (-1, 1) for sy in (-1, 1) for sz in (-1, 1)]
        verts = [self.bm.verts.new(to_blender(c)) for c in corners]
        quads = [(0, 1, 3, 2), (4, 6, 7, 5), (0, 4, 5, 1), (2, 3, 7, 6), (0, 2, 6, 4), (1, 5, 7, 3)]
        faces = [self.bm.faces.new([verts[i] for i in q]) for q in quads]
        self._paint(faces, material, None, self._projection(uv_axes))
        bmesh.ops.recalc_face_normals(self.bm, faces=faces)
        if bevel > 0:
            sides = [f.normal.copy() for f in faces]
            edges = list(dict.fromkeys(e for f in faces for e in f.edges))  # ordered: a set follows memory addresses
            made = self._bevel(edges + verts, bevel, material, self._projection(uv_axes))
            for f in made:
                f.normal_update()
            faces = [max(made, key=lambda f, n=n: f.normal.dot(n)) for n in sides]
            faces += [f for f in made if f not in faces]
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
        faces = []
        for i in range(sides):
            j = (i + 1) % sides
            faces.append(self.bm.faces.new([ring_a[i], ring_a[j], ring_b[j], ring_b[i]]))
        self._paint(faces, material, True)
        if ":" in material:
            self._wrap(faces, [ring_a, ring_b], [0.0, (b - a).length], material, max(radius, rb))
        if caps:
            for ring in (ring_a, list(reversed(ring_b))):
                f = self.bm.faces.new(list(reversed(ring)) if ring is ring_a else ring)
                self._paint([f], material)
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
        faces = []
        for i in range(segments):
            for k in range(sides):
                a, b = rings[i][k], rings[(i + 1) % segments][k]
                c2, d = rings[(i + 1) % segments][(k + 1) % sides], rings[i][(k + 1) % sides]
                faces.append(self.bm.faces.new([a, b, c2, d]))
        self._paint(faces, material, True)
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
        faces = [self.bm.faces.new([verts[a], verts[b], verts[d]]) for a, b, d in tris]
        self._paint(faces, material, True)
        bmesh.ops.recalc_face_normals(self.bm, faces=faces)
        return faces

    def prism(self, outline, y0: float, y1: float, material: str, bevel: float = 0.0, cap_material: str | None = None):
        """A vertical extrusion of a convex or simple polygon (x, z pairs) from y0 to y1."""
        bottom = [self.bm.verts.new(to_blender(self.world((x, y0, z)))) for x, z in outline]
        top = [self.bm.verts.new(to_blender(self.world((x, y1, z)))) for x, z in outline]
        n = len(outline)
        faces = [self.bm.faces.new([bottom[i], bottom[(i + 1) % n], top[(i + 1) % n], top[i]]) for i in range(n)]
        self._paint(faces, material)
        caps = [self.bm.faces.new(ring) for ring in (bottom, top)]
        self._paint(caps, cap_material or material)
        faces += caps
        bmesh.ops.recalc_face_normals(self.bm, faces=faces)
        if bevel > 0:
            edges = list(dict.fromkeys(e for f in faces for e in f.edges))  # ordered: a set follows memory addresses
            self._bevel(edges + bottom + top, bevel, material)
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

    # --- swept and lathed parts ----------------------------------------------------------
    def _wrap(self, faces, rings, distances, material: str, radius: float) -> None:
        """Trim UVs for a swept tube: U is the distance along it, V goes round and back.

        A strip cannot tile round a circumference, so V runs up the band over half the turn and
        down again over the other half: continuous everywhere, mirrored once. The turning point is
        a vertex: with an odd number of sides and the turn halfway along a face, both edges of that
        face would get the same V, and a face without V extent has no normal map.
        """
        sheet, band = material.split(":")
        if TRIMS[sheet][band].cell:
            raise ValueError(f"{material} is a cell, used once; a tube needs a band that repeats along its length")
        u0, v0, _, v1 = self._band_rect(material)
        sides = len(rings[0])
        turn = (sides + 1) // 2
        reach = min(1.0, math.pi * radius * PIXELS_PER_METRE / max(1.0, (v1 - v0) * SHEET))
        first = rings[0][0].co
        start = _hash01(first.x, first.y, first.z)
        v0 += (v1 - v0) * (1 - reach) * _hash01(first.y, first.z, first.x)
        height = (v1 - v0) * reach if reach < 1 else v1 - v0
        u, v = {}, {}
        for ring, distance in zip(rings, distances):
            for k, vert in enumerate(ring):
                u[vert] = start + distance / SHEET_METRES
                v[vert] = v0 + height * (k / turn if k <= turn else (sides - k) / (sides - turn))
        for f in faces:
            self._set_uv(f, {vert: (u[vert], v[vert]) for vert in f.verts})

    def pipe(self, points, radius: float, material: str, sides: int = 8, bend: float = 0.0, steps: int = 4, caps: bool = True):
        """A bent tube through `points`, its corners rounded to radius `bend` in `steps` segments."""
        path = [self.world(p) for p in points]
        if bend > 0:
            rounded = [path[0]]
            for a, b, c in zip(path, path[1:], path[2:]):
                u, v = (a - b).normalized(), (c - b).normalized()
                angle = u.angle(v)
                if angle > math.pi - 0.02:
                    rounded.append(b)
                    continue
                cut = min(bend / math.tan(angle / 2), (a - b).length * 0.49, (c - b).length * 0.49)
                r = cut * math.tan(angle / 2)
                centre = b + (u + v).normalized() * (r / math.sin(angle / 2))
                p, q = b + u * cut - centre, b + v * cut - centre
                sweep = p.angle(q)
                for k in range(steps + 1):
                    t = k / steps
                    rounded.append(centre + (p * math.sin((1 - t) * sweep) + q * math.sin(t * sweep)) / math.sin(sweep))
            path = rounded + [path[-1]]
        tangents = []
        for i in range(len(path)):
            before = (path[i] - path[i - 1]).normalized() if i else (path[1] - path[0]).normalized()
            after = (path[i + 1] - path[i]).normalized() if i + 1 < len(path) else before
            tangents.append((before + after).normalized())
        helper = Vector((0, 1, 0)) if abs(tangents[0].y) < 0.9 else Vector((1, 0, 0))
        u = tangents[0].cross(helper).normalized()
        rings, distances = [], [0.0]
        for i, (p, t) in enumerate(zip(path, tangents)):
            u = (u - t * u.dot(t)).normalized()
            v = t.cross(u)
            rings.append([self.bm.verts.new(to_blender(p + (u * math.cos(math.tau * k / sides) + v * math.sin(math.tau * k / sides)) * radius)) for k in range(sides)])
            if i:
                distances.append(distances[-1] + (p - path[i - 1]).length)
        faces = [self.bm.faces.new([a[k], a[(k + 1) % sides], b[(k + 1) % sides], b[k]]) for a, b in zip(rings, rings[1:]) for k in range(sides)]
        self._paint(faces, material, True)
        if ":" in material:
            self._wrap(faces, rings, distances, material, radius)
        if caps:
            ends = [self.bm.faces.new(list(reversed(rings[0]))), self.bm.faces.new(rings[-1])]
            self._paint(ends, material)
            faces += ends
        bmesh.ops.recalc_face_normals(self.bm, faces=faces)
        return faces

    def lathe(self, center, axis, profile, material: str, segments: int = 24):
        """A turned part: `profile` is (radius, height along `axis`) pairs; radius 0 closes an end.

        `material` may be a list with one name per profile segment.
        """
        c = self.world(center)
        n = self.direction(axis).normalized()
        helper = Vector((0, 1, 0)) if abs(n.y) < 0.9 else Vector((1, 0, 0))
        u = n.cross(helper).normalized()
        v = n.cross(u)
        rings = []
        for r, h in profile:
            if r <= 1e-6:
                rings.append([self.bm.verts.new(to_blender(c + n * h))])
            else:
                rings.append([self.bm.verts.new(to_blender(c + n * h + (u * math.cos(math.tau * k / segments) + v * math.sin(math.tau * k / segments)) * r)) for k in range(segments)])
        faces = []
        for i, (a, b) in enumerate(zip(rings, rings[1:])):
            name = material if isinstance(material, str) else material[i]
            strip = []
            for k in range(segments):
                j = (k + 1) % segments
                corners = [a[k], a[j], b[j], b[k]] if len(a) > 1 and len(b) > 1 else ([a[0], b[j], b[k]] if len(a) == 1 else [a[k], a[j], b[0]])
                strip.append(self.bm.faces.new(corners))
            self._paint(strip, name, True)
            if ":" in name:
                self._lathe_uv(strip, a, b, profile[i], profile[i + 1], name, segments)
            faces += strip
        bmesh.ops.recalc_face_normals(self.bm, faces=faces)
        return faces

    def _lathe_uv(self, strip, a, b, pa, pb, material, segments) -> None:
        """U runs round the part (whole band repeats for a seamless turn), V along the profile segment."""
        u0, v0, u1, v1 = self._band_rect(material)
        cell = TRIMS[material.split(":")[0]][material.split(":")[1]].cell
        length = math.hypot(pa[0] - pb[0], pa[1] - pb[1])
        height = min(v1 - v0, length * PIXELS_PER_METRE / SHEET)
        turn = (u1 - u0) if cell else max(1, round(math.tau * max(pa[0], pb[0]) / SHEET_METRES * 2)) / 2
        start = u0 if cell else 0.0
        for k, f in enumerate(strip):
            uvs = {}
            for ring, v in ((a, v0), (b, v0 + height)):
                if len(ring) == 1:
                    uvs[ring[0]] = (start + turn * (k + 0.5) / segments, v)
                else:
                    uvs[ring[k]] = (start + turn * k / segments, v)
                    uvs[ring[(k + 1) % segments]] = (start + turn * (k + 1) / segments, v)
            self._set_uv(f, uvs)

    def section(self, a, b, profile, material: str, up=(0, 1, 0), caps: bool = True):
        """A rolled section: `profile` ((across, up) pairs, counter-clockwise) swept straight from a to b."""
        a, b = self.world(a), self.world(b)
        t = (b - a).normalized()
        upv = self.direction(up)
        if abs(t.dot(upv.normalized())) > 0.99:
            upv = self.direction((1, 0, 0))
        x = t.cross(upv).normalized()
        y = x.cross(t)
        rings = [[self.bm.verts.new(to_blender(p + x * px + y * py)) for px, py in profile] for p in (a, b)]
        n = len(profile)
        faces = [self.bm.faces.new([rings[0][k], rings[0][(k + 1) % n], rings[1][(k + 1) % n], rings[1][k]]) for k in range(n)]
        if caps:
            faces += [self.bm.faces.new(list(reversed(rings[0]))), self.bm.faces.new(rings[1])]
        self._paint(faces, material)
        bmesh.ops.recalc_face_normals(self.bm, faces=faces)
        return faces

    def plate(self, outline, normal, thickness: float, material: str, bevel: float = 0.0, cap_material: str | None = None):
        """A flat plate: `outline` (engine-space points in one plane) thickened by `thickness` along `normal`."""
        n = self.direction(normal).normalized() * thickness
        near = [self.world(p) for p in outline]
        a = [self.bm.verts.new(to_blender(p)) for p in near]
        b = [self.bm.verts.new(to_blender(p + n)) for p in near]
        k = len(outline)
        rim = [self.bm.faces.new([a[i], a[(i + 1) % k], b[(i + 1) % k], b[i]]) for i in range(k)]
        caps = [self.bm.faces.new(list(reversed(a))), self.bm.faces.new(b)]
        self._paint(rim, material)
        self._paint(caps, cap_material or material)
        faces = rim + caps
        bmesh.ops.recalc_face_normals(self.bm, faces=faces)
        if bevel > 0:
            edges = list(dict.fromkeys(e for f in caps for e in f.edges))
            faces = self._bevel(edges, bevel, material)  # bmesh replaced the old ones
        return faces

    def card(self, corners, material: str, crop=(0.0, 0.0, 1.0, 1.0)):
        """A picture from a trim sheet's cell on four corners (lower left, lower right, upper right, upper left)."""
        u0, v0, u1, v1 = self._band_rect(material)
        x0, y0, x1, y1 = crop
        verts = [self.bm.verts.new(to_blender(self.world(p))) for p in corners]
        face = self.bm.faces.new(verts)
        self._paint([face], material)
        at = lambda x, y: (u0 + (u1 - u0) * x, v0 + (v1 - v0) * y)  # noqa: E731
        self._set_uv(face, dict(zip(verts, (at(x0, y0), at(x1, y0), at(x1, y1), at(x0, y1)))))
        return face

    def picture(self, x: float, y: float, width: float, height: float, front: float, thick: float, picture: str, board: str, margin: float, chamfer: float = 0.006):
        """A sign or notice facing +Z: a board `thick` deep whose front face, at z = `front`, is the picture itself.

        Never lay a picture on a board: a few millimetres are less than the depth buffer can tell apart far from the
        world's origin, and the board then hides the picture (#2147, the piste map on Vulkan).
        """
        def ring(grow: float, z: float):
            return [(x - grow, y - grow, z), (x + width + grow, y - grow, z), (x + width + grow, y + height + grow, z), (x - grow, y + height + grow, z)]

        rings = [ring(margin, front - thick), ring(margin, front - chamfer), ring(margin - chamfer, front), ring(0.0, front)]
        for outer, inner in zip(rings, rings[1:]):
            for i in range(4):
                j = (i + 1) % 4
                self.poly([outer[i], outer[j], inner[j], inner[i]], board)
        self.poly(rings[0][::-1], board)  # its back, for a plate that can be seen from behind
        self.card(rings[-1], picture)

    def sheet(self, point, nu: int, nv: int, material: str, uv=None, smooth: bool = True, facing=None):
        """A curved surface: `point(u, v)` in engine space over a (nu x nv)-cell grid, u and v in 0..1.

        `uv(u, v)` gives final texture coordinates (in tiles); without it the box projection applies.
        `facing` is the side it is seen from: the faces are turned towards it.
        """
        verts = [[self.bm.verts.new(to_blender(self.world(point(i / nu, j / nv)))) for i in range(nu + 1)] for j in range(nv + 1)]
        at = {verts[j][i]: (i / nu, j / nv) for j in range(nv + 1) for i in range(nu + 1)}
        faces = []
        for j in range(nv):
            for i in range(nu):
                ring = [verts[j][i], verts[j][i + 1], verts[j + 1][i + 1], verts[j + 1][i]]
                faces.append(self.bm.faces.new(ring))
        if facing is not None:
            seen = to_blender(self.direction(facing))
            for f in faces:
                f.normal_update()
            if sum(f.normal.dot(seen) * f.calc_area() for f in faces) < 0:
                for f in faces:
                    f.normal_flip()
        self._paint(faces, material, smooth)
        if uv is not None:
            for f in faces:
                self._set_uv(f, {vert: uv(*at[vert]) for vert in f.verts})
        return faces

    # --- output --------------------------------------------------------------------------
    def _trim_uv(self, face) -> None:
        """A flat face on a trim sheet: its longest edge runs along the band, at the sheet's own scale."""
        material = ":".join(self._bands[face[self._band] - 1])
        _, v0, _, v1 = self._band_rect(material)
        n = from_blender(face.normal)
        points = {loop.vert: from_blender(loop.vert.co) for loop in face.loops}
        edge = max(face.edges, key=lambda e: (round(e.calc_length(), 5), -round(sum(e.verts[0].co) + sum(e.verts[1].co), 5)))
        axis = (from_blender(edge.verts[1].co) - from_blender(edge.verts[0].co)).normalized()
        lead = max(axis, key=abs)
        if lead < 0:
            axis = -axis
        across = n.cross(axis)
        along = {k: p.dot(axis) for k, p in points.items()}
        side = {k: p.dot(across) for k, p in points.items()}
        low, high = min(side.values()), max(side.values())
        band = v1 - v0
        width = (high - low) * PIXELS_PER_METRE / SHEET
        centre = sum(points.values(), Vector((0, 0, 0))) / len(points)
        shift = _hash01(centre.x, centre.y, centre.z)
        spec = TRIMS[self._bands[face[self._band] - 1][0]][self._bands[face[self._band] - 1][1]]
        if spec.whole:
            # The lower end of an upright member starts at the band's worn end; a level one starts at either.
            begin, reach = min(along.values()), max(along.values()) - min(along.values())
            if (abs(axis.y) > 0.7 and axis.y < 0) or (abs(axis.y) <= 0.7 and shift > 0.5):
                along = {k: begin + reach - (a - begin) for k, a in along.items()}
            # A member longer than the band is stretched over it: its foot is worn once, not again every two metres.
            fit = min(1.0, 0.96 * SHEET_METRES / max(reach, 1e-6))
            skip = 0.0
            if abs(axis.y) > 0.7 and reach > 0.5:  # boards side by side must not all be worn at the same height: some are stretched, some lack the worn foot
                vary = _hash01(centre.y, centre.x, centre.z)
                fit *= 0.72 + 0.28 * vary
                if shift > 0.62:
                    skip = 0.16 + (0.80 - min(0.80, reach * fit / SHEET_METRES)) * vary
                    fit = min(fit, (0.98 - skip) * SHEET_METRES / reach)
            u = {k: skip + (a - begin) * fit / SHEET_METRES for k, a in along.items()}
            if high - low < 0.013:  # a chamfer: the band's own worn edge
                t = {k: 0.07 * (s - low) / max(high - low, 1e-9) for k, s in side.items()}
            else:
                t = {k: (s - low) / max(high - low, 1e-9) for k, s in side.items()}
            if _hash01(centre.z, centre.y, centre.x) > 0.5:
                t = {k: 1 - c for k, c in t.items()}
            self._set_uv(face, {k: (u[k], v0 + band * t[k]) for k in points})
            return
        if TRIMS[self._bands[face[self._band] - 1][0]][self._bands[face[self._band] - 1][1]].cell:
            u0, _, u1, _ = self._band_rect(material)  # a cell does not tile: stay inside it
            start, length = min(along.values()), max(max(along.values()) - min(along.values()), 1e-6)
            u = {k: u0 + (u1 - u0) * min(1.0, length * PIXELS_PER_METRE / ((u1 - u0) * SHEET)) * (a - start) / length for k, a in along.items()}
        else:
            u = {k: shift + a / SHEET_METRES for k, a in along.items()}
        scale = min(1.0, band / max(width, 1e-9))
        base = v0 + (band - width * scale) * _hash01(centre.z, centre.x, centre.y)
        self._set_uv(face, {k: (u[k], base + (side[k] - low) * PIXELS_PER_METRE / SHEET * scale) for k in points})

    def _write_uvs(self, layer):
        for face in self.bm.faces:
            if face[self._band] and not face[self._explicit]:
                self._trim_uv(face)
            if face[self._explicit]:
                for loop in face.loops:
                    loop[layer].uv = loop[self._uv].uv
                continue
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

    def _refuse_inside_out(self, name: str) -> None:
        """A closed shell whose faces look inwards is an error.

        Blender lights both sides of a face, so a preview hides it. The engine draws the back face with
        its normal pointing away, which turns any material into a mirror.
        """
        # Blender's own triangles, which it picks by face normal: a fan would misjudge a bent face
        # with a notch, and so would stale normals.
        self.bm.normal_update()
        triangles = {}
        for loops in self.bm.calc_loop_triangles():
            triangles.setdefault(loops[0].face, []).append([loop.vert.co for loop in loops])
        seen = set()
        for start in self.bm.faces:
            if start in seen:
                continue
            seen.add(start)
            # An edge with more than two faces is where parts touch: a shell does not grow across it.
            # It is closed when its faces walk each edge as often one way as the other.
            shell, walked = [start], {}
            for face in shell:  # grows while it is walked
                for loop in face.loops:
                    way = 1 if loop.vert is loop.edge.verts[0] else -1
                    walked[loop.edge] = walked.get(loop.edge, 0) + way
                    if len(loop.edge.link_faces) == 2:
                        for other in loop.edge.link_faces:
                            if other not in seen:
                                seen.add(other)
                                shell.append(other)
            if any(walked.values()):
                continue
            middle = shell[0].calc_center_median()
            # Each triangle and the point `middle` span a tetrahedron; their signed volumes add up.
            volume = sum((a - middle).dot((b - middle).cross(c - middle)) for face in shell for a, b, c in triangles[face]) / 6
            if volume < -1e-12:
                at = from_blender(middle)
                raise ValueError(f"{name}: a closed shell of {len(shell)} faces near ({at.x:.2f}, {at.y:.2f}, {at.z:.2f}) is inside out")

    def _settle_order(self) -> None:
        """Order vertices and faces by where they are, not by where bmesh put them in memory.

        The rounded normals below are sums over a vertex's faces, in face order: in another order the last bit
        differs, and now and then a value on a rounding step falls to the other side.
        """
        at = lambda v: tuple(round(c, 5) for c in v.co)  # noqa: E731
        rank = {v: k for k, v in enumerate(sorted(self.bm.verts, key=at))}
        self.bm.verts.sort(key=rank.__getitem__)
        place = {f: k for k, f in enumerate(sorted(self.bm.faces, key=lambda f: (sorted(at(v) for v in f.verts), f.material_index, tuple(round(c, 4) for c in f.normal))))}
        self.bm.faces.sort(key=place.__getitem__)
        self.bm.verts.index_update()
        self.bm.faces.index_update()

    def to_object(self, name: str):
        self._refuse_blocked_approach(name)
        self._refuse_backs(name)
        # Before the weld, which can join two parts along an edge, and after it, which closes the
        # shells that were built from separate faces.
        self._refuse_inside_out(name)
        bmesh.ops.remove_doubles(self.bm, verts=self.bm.verts, dist=1e-5)
        self.bm.normal_update()
        self._refuse_inside_out(name)
        layer = self.bm.loops.layers.uv.new("Metres")
        self._write_uvs(layer)
        self.bm.loops.layers.uv.remove(self.bm.loops.layers.uv["Explicit"])
        if self.finish:
            for f in self.bm.faces:
                f.smooth = True
        self._settle_order()
        mesh = bpy.data.meshes.new(name)
        self.bm.to_mesh(mesh)
        if self.finish:
            mesh.set_sharp_from_angle(angle=math.radians(50))
        for material in self.materials:
            mesh.materials.append(_blender_material(material))
        obj = bpy.data.objects.new(name, mesh)
        bpy.context.collection.objects.link(obj)
        if self.finish:
            weighted = obj.modifiers.new("Finish", "WEIGHTED_NORMAL")
            weighted.keep_sharp = True
            weighted.weight = 50
            obj.data = bpy.data.meshes.new_from_object(obj.evaluated_get(bpy.context.evaluated_depsgraph_get()))
            obj.modifiers.clear()
            obj.data.name = name
        return obj


def _hash01(*values: float) -> float:
    """A repeatable number in 0..1 from coordinates, on a millimetre grid."""
    h = 2166136261
    for value in values:
        h = ((h ^ (round(value * 1000) & 0xFFFFFFFF)) * 16777619) & 0xFFFFFFFF
        h ^= h >> 13
    return (h * 2654435761 & 0xFFFFFFFF) / 0xFFFFFFFF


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


def canonicalize(descriptor: Path, rounded_normals: bool = False) -> None:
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
            if rounded_normals:
                # Area-weighted normals are sums in Blender's face order, so their last bits differ between runs.
                start, normals = attrs["NORMAL"]
                attrs["NORMAL"] = (start, (np.round(normals * 16384) / 16384 + 0.0).astype(normals.dtype))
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


def export(obj, stage: Path, destination: Path, finish: bool = False) -> Path:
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
    canonicalize(path, rounded_normals=finish)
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
            path = export(obj, stage, destination, builder.finish)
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
