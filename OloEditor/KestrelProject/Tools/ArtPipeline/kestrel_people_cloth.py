"""Clothes for KESTREL's people (#1748): shells round a base body, draped by Blender's cloth solver.

A garment is cut on a nearly straight body with its arms out (`CUT`), where armpits and crotch close cleanly. While it
falls the body bends into the *fitting pose* (`FIT`), a skier's stance, so the cloth creases at knee and elbow as a
skier's does. `to_bind` then carries the result back to the rig's bind pose with the
exact inverse of the skinning, so in any clip near that pose the cloth looks as it was draped.

Runs inside Blender (bpy). Points are numpy arrays in the engine's space: metres, +Y up, +Z forwards.
"""

from __future__ import annotations

import math
import sys
from pathlib import Path

import bmesh
import bpy
import numpy as np
from mathutils import Vector
from mathutils.bvhtree import BVHTree

sys.path.insert(0, str(Path(__file__).resolve().parent))

import kestrel_people_body as people  # noqa: E402
from kestrel_people_body import INDEX, JOINT_NAMES, JOINTS, _about, skin  # noqa: E402

TO_BLENDER = np.array([[1, 0, 0], [0, 0, -1], [0, 1, 0]], float)


def standing(thigh, knee, foot, arm_out, arm_forward, elbow) -> np.ndarray:
    """Skinning matrices of a symmetric stance; angles in degrees."""
    x, z = (1, 0, 0), (0, 0, 1)
    local = {}
    for side, s in (("Left", 1), ("Right", -1)):
        local[side + "UpLeg"] = _about(z, math.radians(9 * s)) @ _about(x, math.radians(-thigh))
        local[side + "Leg"] = _about(x, math.radians(knee))
        local[side + "Foot"] = _about(x, math.radians(-foot)) @ _about(z, math.radians(-9 * s))
        local[side + "Arm"] = _about(z, math.radians(arm_out * s)) @ _about(x, math.radians(-arm_forward))
        local[side + "ForeArm"] = _about(x, math.radians(-elbow))
    return chain(local)


def chain(local: dict) -> np.ndarray:
    turned, placed = {}, {}
    out = np.zeros((len(JOINT_NAMES), 3, 4))
    for i, name in enumerate(JOINT_NAMES):
        parent, at = JOINTS[name]
        at = np.array(at, float)
        r = local.get(name, np.eye(3))
        if parent is None:
            turned[name], placed[name] = r, at
        else:
            turned[name] = turned[parent] @ r
            placed[name] = placed[parent] + turned[parent] @ (at - np.array(JOINTS[parent][1], float))
        out[i, :, :3] = turned[name]
        out[i, :, 3] = placed[name] - turned[name] @ at
    return out


FIT = standing(26, 46, 20, 27, 24, 56)  # the fitting pose
CUT = standing(7, 10, 3, 34, 8, 14)  # the pose a garment is cut in: nearly straight, so bending creases it
REST = chain({})


def place(pose: np.ndarray, joint: str, bind_point) -> np.ndarray:
    """Where a point fixed to a joint in the bind pose stands in a pose."""
    m = pose[INDEX[joint]]
    return m[:, :3] @ np.asarray(bind_point, float) + m[:, 3]


def turn(pose: np.ndarray, joint: str, direction) -> np.ndarray:
    return pose[INDEX[joint]][:, :3] @ np.asarray(direction, float)


# --- meshes in and out of Blender ----------------------------------------------------------------------------------
def make(name: str, points: np.ndarray, faces) -> bpy.types.Object:
    faces = [list(dict.fromkeys(int(i) for i in f)) for f in faces]
    mesh = bpy.data.meshes.new(name)
    mesh.from_pydata((points @ TO_BLENDER.T).tolist(), [], faces)
    mesh.update()
    obj = bpy.data.objects.new(name, mesh)
    bpy.context.scene.collection.objects.link(obj)
    return obj


def read(obj, evaluated: bool = True):
    """Points and triangles of an object as it stands after its modifiers."""
    source = obj.evaluated_get(bpy.context.evaluated_depsgraph_get()) if evaluated else obj
    mesh = source.to_mesh() if evaluated else obj.data
    points = np.empty(len(mesh.vertices) * 3)
    mesh.vertices.foreach_get("co", points)
    mesh.calc_loop_triangles()
    tris = np.empty(len(mesh.loop_triangles) * 3, np.int64)
    mesh.loop_triangles.foreach_get("vertices", tris)
    if evaluated:
        source.to_mesh_clear()
    return points.reshape(-1, 3) @ TO_BLENDER, tris.reshape(-1, 3)


def polygons(obj) -> list:
    return [list(p.vertices) for p in obj.data.polygons]


def positions(obj, points: np.ndarray) -> None:
    obj.data.vertices.foreach_set("co", (points @ TO_BLENDER.T).ravel())
    obj.data.update()


def activate(obj) -> None:
    for o in bpy.context.selected_objects:
        o.select_set(False)
    obj.select_set(True)
    bpy.context.view_layer.objects.active = obj


def apply(obj) -> None:
    activate(obj)
    for m in list(obj.modifiers):
        bpy.ops.object.modifier_apply(modifier=m.name)


def normals(points: np.ndarray, tris: np.ndarray) -> np.ndarray:
    a, b, c = (points[tris[:, k]] for k in range(3))
    n = np.cross(b - a, c - a)
    out = np.zeros_like(points)
    for k in range(3):
        np.add.at(out, tris[:, k], n)
    return out / np.maximum(np.linalg.norm(out, axis=1, keepdims=True), 1e-12)


def triangles(quads: np.ndarray) -> np.ndarray:
    t = np.concatenate([quads[:, [0, 1, 2]], quads[:, [0, 2, 3]]])
    return t[(t[:, 0] != t[:, 1]) & (t[:, 1] != t[:, 2]) & (t[:, 0] != t[:, 2])]


# --- the dressed figure --------------------------------------------------------------------------------------------
class Figure:
    """A base body in one pose, with what clothes need to know about it."""

    def __init__(self, person, pose: np.ndarray, mesh=None):
        self.person, self.pose = person, pose
        mesh = mesh or people.body(person)
        faces = mesh.quads[mesh.parts["body"]]
        used = np.unique(faces)
        remap = -np.ones(len(mesh.points), int)
        remap[used] = np.arange(len(used))
        self.mesh = mesh
        self.quads = remap[faces]
        self.tris = triangles(self.quads)
        self.bind = mesh.points[used]
        self.weights = mesh.weights[used]
        self.points = skin(self.bind, self.weights, pose)
        self.normal = normals(self.points, self.tris)
        self.tree = BVHTree.FromPolygons(self.points.tolist(), self.tris.tolist())

    def group(self, *joints) -> np.ndarray:
        return self.weights[:, [INDEX[j] for j in joints]].sum(1)

    def dress(self, points: np.ndarray, normal: np.ndarray, soften: int = 0, edges=None) -> np.ndarray:
        """Skin weights for cloth points in the fitting pose: those of the body under them.

        Of the body points near a cloth point those facing the same way count first, so the inside of a sleeve never
        takes the trunk's weights."""
        out = np.zeros((len(points), len(JOINT_NAMES)))
        for i, (p, n) in enumerate(zip(points, normal)):
            at, _, face, dist = self.tree.find_nearest(p)
            best = (face, at)
            if float(self.normal[self.tris[face]].mean(0) @ n) <= 0.2:
                score = 1e9
                for at, _, face, d in self.tree.find_nearest_range(p, dist + 0.06):
                    s = d + 0.10 * max(0.0, 0.6 - float(self.normal[self.tris[face]].mean(0) @ n))
                    if s < score:
                        best, score = (face, at), s
            tri = self.tris[best[0]]
            a, b, c = self.points[tri]
            v0, v1, v2 = b - a, c - a, np.array(best[1]) - a
            d00, d01, d11, d20, d21 = v0 @ v0, v0 @ v1, v1 @ v1, v2 @ v0, v2 @ v1
            den = d00 * d11 - d01 * d01 or 1e-12
            v, w = (d11 * d20 - d01 * d21) / den, (d00 * d21 - d01 * d20) / den
            k = np.clip([1 - v - w, v, w], 0, 1)
            out[i] = k / k.sum() @ self.weights[tri]
        if soften and edges is not None:
            out = smooth_field(out, edges, soften)
        return out


def edges_of(tris: np.ndarray) -> np.ndarray:
    e = np.sort(np.concatenate([tris[:, [0, 1]], tris[:, [1, 2]], tris[:, [2, 0]]]), 1)
    return np.unique(e, axis=0)


def smooth_field(values: np.ndarray, edges: np.ndarray, rounds: int, keep: np.ndarray | None = None) -> np.ndarray:
    """Averages a per-point field with its neighbours; `keep` (0..1) holds points back."""
    count = np.bincount(edges.ravel(), minlength=len(values)).astype(float)
    count[count == 0] = 1
    shape = (-1,) + (1,) * (values.ndim - 1)
    for _ in range(rounds):
        total = np.zeros_like(values)
        np.add.at(total, edges[:, 0], values[edges[:, 1]])
        np.add.at(total, edges[:, 1], values[edges[:, 0]])
        mean = total / count.reshape(shape)
        k = 0.5 if keep is None else 0.5 * (1 - keep.reshape(shape))
        values = values * (1 - k) + mean * k
    return values


def limit_weights(w: np.ndarray, most: int = 4) -> np.ndarray:
    drop = np.argsort(-w, axis=1)[:, most:]
    w = w.copy()
    np.put_along_axis(w, drop, 0, 1)
    w[w < 0.004] = 0
    return w / w.sum(1, keepdims=True)


def to_bind(points: np.ndarray, weights: np.ndarray, pose: np.ndarray = FIT) -> np.ndarray:
    return skin(points, weights, pose, inverse=True)


def normals_to_bind(normal: np.ndarray, weights: np.ndarray, pose: np.ndarray = FIT) -> np.ndarray:
    blend = np.einsum("vj,jab->vab", weights, pose[:, :, :3])
    # A point whose triangles have all collapsed has no direction of its own: any unit vector will do, not a zero.
    normal = np.where(np.linalg.norm(normal, axis=1, keepdims=True) > 1e-6, normal, [[0.0, 1.0, 0.0]])
    out = np.linalg.solve(blend, normal[:, :, None])[:, :, 0]
    return out / np.linalg.norm(out, axis=1, keepdims=True)


# --- shells --------------------------------------------------------------------------------------------------------
def _between(figure: Figure, ease: np.ndarray, gap: float) -> np.ndarray:
    """Less room where the body faces itself, between the legs and under the arms, so that `gap` metres stay open.

    Without it both sides melt into one mesh and the cloth hangs like a web between them when they part."""
    tree = BVHTree.FromPolygons(figure.points.tolist(), figure.tris.tolist())
    most = np.full(len(ease), 1.0)
    for i in np.nonzero(ease > 0.002)[0]:
        n = figure.normal[i]
        away = tree.ray_cast((figure.points[i] + n * 0.002).tolist(), n.tolist(), 2 * float(ease[i]) + gap)[3]
        if away is not None:
            most[i] = max((away - gap) / 2, 0.001)
    e = edges_of(figure.tris)
    for _ in range(3):  # and a gentle way back to the full room
        near = most.copy()
        np.minimum.at(near, e[:, 0], most[e[:, 1]] + 0.004)
        np.minimum.at(near, e[:, 1], most[e[:, 0]] + 0.004)
        most = near
    return np.minimum(ease, most)


def shell(figure: Figure, ease: np.ndarray, voxel: float = 0.011, smooth: int = 4, above: float = 0.0):
    """The body swollen by `ease` metres at each point, as one even mesh (quads) without folds or overlaps.

    Limbs stay apart from the height `above` (bind pose) up; below it a skirt may close over both legs."""
    ease = np.where(figure.bind[:, 1] > above, _between(figure, ease, 1.7 * voxel), ease)
    points = figure.points + smooth_field(figure.normal * ease[:, None], edges_of(figure.tris), 6)
    obj = make("shell", points, figure.quads)
    m = obj.modifiers.new("even", "REMESH")
    m.mode, m.voxel_size, m.adaptivity, m.use_smooth_shade = "VOXEL", voxel, 0.0, True
    s = obj.modifiers.new("relax", "SMOOTH")
    s.factor, s.iterations = 0.5, smooth
    apply(obj)
    return obj


def cut(obj, point, normal, inside=None) -> None:
    """Cuts an object by a plane (engine space) and drops the side the normal points to; `inside(centre)` limits it."""
    bm = bmesh.new()
    bm.from_mesh(obj.data)
    here = lambda f: inside is None or inside(np.array(f.calc_center_median()) @ TO_BLENDER)  # noqa: E731
    faces = [f for f in bm.faces if here(f)]
    geometry = list({g for f in faces for g in (f, *f.edges, *f.verts)})
    n = Vector(TO_BLENDER @ np.asarray(normal, float)).normalized()
    p = Vector(TO_BLENDER @ np.asarray(point, float))
    bmesh.ops.bisect_plane(bm, geom=geometry, plane_co=p, plane_no=n, clear_outer=False)
    bmesh.ops.delete(bm, geom=[f for f in bm.faces if (f.calc_center_median() - p).dot(n) > 0 and here(f)], context="FACES")
    bmesh.ops.delete(bm, geom=[v for v in bm.verts if not v.link_faces], context="VERTS")
    bmesh.ops.remove_doubles(bm, verts=[v for v in bm.verts if v.is_boundary], dist=0.0035)
    bm.to_mesh(obj.data)
    bm.free()


def largest_piece(obj) -> None:
    bm = bmesh.new()
    bm.from_mesh(obj.data)
    seen, pieces = set(), []
    for start in bm.verts:
        if start in seen:
            continue
        stack, piece = [start], []
        seen.add(start)
        while stack:
            v = stack.pop()
            piece.append(v)
            for e in v.link_edges:
                o = e.other_vert(v)
                if o not in seen:
                    seen.add(o)
                    stack.append(o)
        pieces.append(piece)
    pieces.sort(key=len)
    bmesh.ops.delete(bm, geom=[v for piece in pieces[:-1] for v in piece], context="VERTS")
    bm.to_mesh(obj.data)
    bm.free()


# --- draping -------------------------------------------------------------------------------------------------------
def moves(obj, points: np.ndarray, frames: int) -> None:
    """The object's own shape goes to `points` over the first frames."""
    obj.shape_key_add(name="from")
    key = obj.shape_key_add(name="to")
    key.data.foreach_set("co", (points @ TO_BLENDER.T).ravel())
    for frame, value in ((1, 0.0), (3, 0.0), (frames, 1.0)):
        key.value = value
        key.keyframe_insert("value", frame=frame)


def collider(name: str, points: np.ndarray, faces, to: np.ndarray | None = None, bend_frames: int = 24, thickness: float = 0.004, friction: float = 12.0):
    obj = make(name, points, faces)
    if to is not None:
        moves(obj, to, bend_frames)
    obj.modifiers.new("collide", "COLLISION")
    c = obj.collision
    c.thickness_outer, c.thickness_inner, c.cloth_friction, c.damping = thickness, 0.02, friction, 0.6
    return obj


def drape(obj, pin: np.ndarray, to: np.ndarray | None = None, bend_frames: int = 24, frames: int = 45, grow: float = 0.08, grow_at: np.ndarray | None = None, stiff: float = 12.0,
          bend: float = 1.0, weight: float = 0.3, quality: int = 7, gravity: float = 1.0, self_collision: bool = False):
    """Lets the cloth fall. `pin` (0..1 a point) holds it, `grow` is the extra length it has over the shell's own."""
    if to is not None:
        moves(obj, to, bend_frames)
    group = obj.vertex_groups.new(name="pin")
    for i, v in enumerate(pin):
        if v > 0.002:
            group.add([i], float(v), "REPLACE")
    m = obj.modifiers.new("cloth", "CLOTH")
    s = m.settings
    s.quality, s.mass, s.time_scale = quality, weight, 1.0
    s.tension_stiffness = s.compression_stiffness = stiff
    s.shear_stiffness, s.bending_stiffness = stiff * 0.45, bend
    s.tension_damping = s.compression_damping = 8.0
    s.shear_damping, s.bending_damping, s.air_damping = 6.0, 0.6, 2.2
    s.vertex_group_mass, s.pin_stiffness = "pin", 4.0
    s.effector_weights.gravity = gravity
    if grow_at is None:
        s.shrink_min = -grow
    else:
        more = obj.vertex_groups.new(name="grow")
        for i, v in enumerate(grow_at):
            more.add([i], float(np.clip(v, 0, 1)), "REPLACE")
        s.vertex_group_shrink, s.shrink_min, s.shrink_max = "grow", 0.0, -grow
    c = m.collision_settings
    c.distance_min, c.collision_quality, c.friction = 0.004, 3, 8.0
    c.use_self_collision = self_collision
    if self_collision:
        c.self_distance_min = 0.004
    m.point_cache.frame_start, m.point_cache.frame_end = 1, frames
    scene = bpy.context.scene
    scene.frame_start, scene.frame_end = 1, frames
    for f in range(1, frames + 1):
        scene.frame_set(f)
    points, _ = read(obj)
    obj.modifiers.remove(m)
    scene.frame_set(1)
    if to is not None:
        obj.shape_key_clear()
    positions(obj, points)
    return points


def soft_step(a: float, b: float, v):
    t = np.clip((np.asarray(v, float) - a) / (b - a), 0, 1)
    return t * t * (3 - 2 * t)
