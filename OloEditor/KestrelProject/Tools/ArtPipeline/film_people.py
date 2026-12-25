"""Film KESTREL's people in Blender: how a clip moves, not how one pose looks (#1748).

    blender -b --factory-startup --offline-mode -t 4 --python film_people.py -- <film>[,<film>...] <folder>
        [--body=file.gltf] [--res=960x540] [--samples=12] [--fps=24] [--still=seconds] [--gpu=1]
        [--bodies=folder] [--lifts=folder]

Writes <folder>/<film>.mp4, and keeps the frames beside it until the film is whole, so a stopped film goes on
where it was. Films are at the bottom of this file. The motion comes straight from the clip generators in
Assets/Models/Skier, so nothing has to be exported first. It renders on the processor; with
--gpu=1 on the graphics card, which has to be claimed first (fleet.py gpu claim).
The engine's own captures are the evidence; this is for judging movement.
"""

import json
import math
import sys
import warnings
from dataclasses import dataclass
from pathlib import Path

import bpy
import numpy as np
from mathutils import Matrix, Vector

warnings.filterwarnings("ignore")
PROJECT = Path(__file__).resolve().parents[2]
SKIER = PROJECT / "Assets" / "Models" / "Skier"
LIBRARY = PROJECT / "Assets" / "Materials" / "Library"
sys.path.insert(0, str(SKIER))
sys.dont_write_bytecode = True

import skier_motion as motion  # noqa: E402
from people_motion import BENCH_BEHIND, HANDLES, LINGER, ROLLER_LENGTH, SEAT, SHOVEL_GRIP, SKIS_LENGTH, TABLE, WALK_LENGTH, lingering  # noqa: E402
from skier_moves import ACROSS, AIR, POLING_LENGTH, SITS_AT, flight_height  # noqa: E402
from skier_pose import JOINTS, POLE_SHAFT, axis_angle, ease, qmul, skier_pose, unit  # noqa: E402
from skier_turns import ABILITIES, MANNERS, TURN_JOINT  # noqa: E402

NAMES = list(JOINTS)
BIND = np.array([JOINTS[name][1] for name in NAMES], float)
EQUIPMENT = [i for i, name in enumerate(NAMES) if name.endswith(("Ski", "Pole"))]
CLIPS = {clip.name: clip for clip in motion.CLIPS}
TO_BLENDER = np.array([[1, 0, 0], [0, 0, -1], [0, 1, 0]], float)  # engine: +Y up, +Z forward


# ── Bodies ───────────────────────────────────────────────────────────────────

class Body:
    """A skinned glTF of the 22-joint rig, posed on the processor."""

    def __init__(self, path, bare=False):
        self.path = Path(path)
        document = json.loads(self.path.read_text(encoding="utf-8"))
        buffers = [(self.path.parent / b["uri"]).read_bytes() for b in document["buffers"]]

        def read(index):
            a = document["accessors"][index]
            view = document["bufferViews"][a["bufferView"]]
            kind = {5121: "u1", 5123: "<u2", 5125: "<u4", 5126: "<f4"}[a["componentType"]]
            wide = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}[a["type"]]
            return np.frombuffer(buffers[view["buffer"]], kind, a["count"] * wide, view.get("byteOffset", 0) + a.get("byteOffset", 0)).reshape(-1, wide)

        order = np.array([NAMES.index(document["nodes"][k]["name"]) for k in document["skins"][0]["joints"]])
        rows = {key: [] for key in ("p", "n", "uv", "j", "w", "tri", "mat")}
        base = 0
        for primitive in document["meshes"][0]["primitives"]:
            attributes = primitive["attributes"]
            points = read(attributes["POSITION"]).astype(float)
            joints = order[read(attributes["JOINTS_0"]).astype(int)]
            triangles = read(primitive["indices"]).reshape(-1, 3).astype(int)
            if bare:
                triangles = triangles[~np.isin(joints[triangles[:, 0], 0], EQUIPMENT)]
            for key, value in (("p", points), ("n", read(attributes["NORMAL"]).astype(float)), ("uv", read(attributes["TEXCOORD_0"]).astype(float)),
                               ("j", joints), ("w", read(attributes["WEIGHTS_0"]).astype(float)), ("tri", triangles + base),
                               ("mat", np.full(len(triangles), primitive["material"]))):
                rows[key].append(value)
            base += len(points)
        self.p, self.n, self.uv, self.j, self.w, self.tri, self.mat = (np.concatenate(rows[key]) for key in ("p", "n", "uv", "j", "w", "tri", "mat"))
        self.materials = [self.material(document, row) for row in document["materials"]]

    def material(self, document, row):
        made = bpy.data.materials.new(row["name"])
        made.use_nodes = True
        nodes, links = made.node_tree.nodes, made.node_tree.links
        shader = nodes["Principled BSDF"]
        pbr = row["pbrMetallicRoughness"]
        factor = pbr.get("baseColorFactor", (1, 1, 1, 1))
        shader.inputs["Base Color"].default_value = factor
        shader.inputs["Roughness"].default_value = pbr.get("roughnessFactor", 1)
        shader.inputs["Metallic"].default_value = pbr.get("metallicFactor", 1)

        def image(slot, data=False):
            texture = nodes.new("ShaderNodeTexImage")
            uri = document["images"][document["textures"][slot["index"]]["source"]]["uri"]
            texture.image = bpy.data.images.load(str(self.path.parent / uri), check_existing=True)
            if data:
                texture.image.colorspace_settings.name = "Non-Color"
            return texture

        if "baseColorTexture" in pbr:
            tint = nodes.new("ShaderNodeMix")
            tint.data_type, tint.blend_type = "RGBA", "MULTIPLY"
            tint.inputs[0].default_value = 1
            links.new(image(pbr["baseColorTexture"]).outputs["Color"], tint.inputs[6])
            tint.inputs[7].default_value = factor
            links.new(tint.outputs[2], shader.inputs["Base Color"])
        if "metallicRoughnessTexture" in pbr:
            split = nodes.new("ShaderNodeSeparateColor")
            links.new(image(pbr["metallicRoughnessTexture"], True).outputs["Color"], split.inputs[0])
            links.new(split.outputs[1], shader.inputs["Roughness"])
            links.new(split.outputs[2], shader.inputs["Metallic"])
        if "normalTexture" in row:
            bend = nodes.new("ShaderNodeNormalMap")
            links.new(image(row["normalTexture"], True).outputs["Color"], bend.inputs["Color"])
            links.new(bend.outputs["Normal"], shader.inputs["Normal"])
        return made

    def person(self, tint=None):
        mesh = bpy.data.meshes.new("person")
        mesh.from_pydata([tuple(p) for p in self.p @ TO_BLENDER.T], [], self.tri.tolist())
        for made in self.materials:
            mesh.materials.append(made)
        mesh.polygons.foreach_set("material_index", self.mat)
        layer = mesh.uv_layers.new(name="UV")
        uv = self.uv[self.tri.ravel()].copy()
        uv[:, 1] = 1 - uv[:, 1]
        layer.data.foreach_set("uv", uv.ravel())
        mesh.polygons.foreach_set("use_smooth", np.ones(len(self.tri), bool))
        thing = bpy.data.objects.new("person", mesh)
        bpy.context.scene.collection.objects.link(thing)
        return thing

    def pose(self, thing, joints, place):
        """`place` takes the skier's frame to the engine's world, as a 4 x 4 matrix."""
        turn = np.array([matrix(joints[name][1]) for name in NAMES])
        shift = np.array([joints[name][0] for name in NAMES]) - np.einsum("jab,jb->ja", turn, BIND)
        blend = np.einsum("vk,vkab->vab", self.w, turn[self.j])
        points = np.einsum("vab,vb->va", blend, self.p) + np.einsum("vk,vka->va", self.w, shift[self.j])
        normals = np.einsum("vab,vb->va", blend, self.n)
        whole = TO_BLENDER @ place[:3, :3]
        mesh = thing.data
        mesh.vertices.foreach_set("co", ((points @ place[:3, :3].T + place[:3, 3]) @ TO_BLENDER.T).ravel())
        normals = normals @ whole.T
        normals /= np.maximum(np.linalg.norm(normals, axis=1, keepdims=True), 1e-9)
        mesh.normals_split_custom_set_from_vertices(normals.tolist())
        mesh.update()


def matrix(q):
    x, y, z, w = q
    return np.array([[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
                     [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
                     [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]])


# ── Snow ─────────────────────────────────────────────────────────────────────

def snow_material(name="snow", dark=False):
    made = bpy.data.materials.new(name)
    made.use_nodes = True
    nodes, links = made.node_tree.nodes, made.node_tree.links
    shader = nodes["Principled BSDF"]
    shader.inputs["Roughness"].default_value = .6
    if dark:
        shader.inputs["Base Color"].default_value = (.40, .50, .68, 1)
        return made, None
    where = nodes.new("ShaderNodeTexCoord")
    moved = nodes.new("ShaderNodeMapping")
    links.new(where.outputs["Object"], moved.inputs["Vector"])
    # Patches a stride wide: without them nobody sees the snow go by.
    patches = nodes.new("ShaderNodeTexNoise")
    patches.inputs["Scale"].default_value, patches.inputs["Detail"].default_value = 1.4, 6
    ramp = nodes.new("ShaderNodeValToRGB")
    ramp.color_ramp.elements[0].position, ramp.color_ramp.elements[1].position = .40, .62
    ramp.color_ramp.elements[0].color, ramp.color_ramp.elements[1].color = (.72, .78, .87, 1), (.86, .89, .94, 1)
    links.new(moved.outputs["Vector"], patches.inputs["Vector"])
    links.new(patches.outputs["Fac"], ramp.inputs[0])
    links.new(ramp.outputs[0], shader.inputs["Base Color"])
    relief = nodes.new("ShaderNodeTexImage")
    relief.image = bpy.data.images.load(str(LIBRARY / "SnowSettledNormal.png"), check_existing=True)
    relief.image.colorspace_settings.name = "Non-Color"
    size = nodes.new("ShaderNodeVectorMath")
    size.operation = "SCALE"
    size.inputs[3].default_value = .4
    bend = nodes.new("ShaderNodeNormalMap")
    bend.inputs["Strength"].default_value = .8
    links.new(moved.outputs["Vector"], size.inputs[0])
    links.new(size.outputs[0], relief.inputs["Vector"])
    links.new(relief.outputs["Color"], bend.inputs["Color"])
    # And the grain of the snow itself.
    grain = nodes.new("ShaderNodeTexNoise")
    grain.inputs["Scale"].default_value, grain.inputs["Detail"].default_value = 55, 3
    fine = nodes.new("ShaderNodeBump")
    fine.inputs["Strength"].default_value, fine.inputs["Distance"].default_value = .35, .012
    links.new(moved.outputs["Vector"], grain.inputs["Vector"])
    links.new(grain.outputs["Fac"], fine.inputs["Height"])
    links.new(bend.outputs["Normal"], fine.inputs["Normal"])
    links.new(fine.outputs["Normal"], shader.inputs["Normal"])
    return made, moved


def tilt(slope):
    """The run's frame (falling towards +Z) into the level world."""
    c, s = math.cos(slope), math.sin(slope)
    m = np.eye(4)
    m[:3, :3] = [[1, 0, 0], [0, c, -s], [0, s, c]]
    return m


def strip(x0, x1, z0, z1, slope, height=0.0):
    corners = np.array([(x0, height, z0), (x1, height, z0), (x1, height, z1), (x0, height, z1)], float)
    mesh = bpy.data.meshes.new("strip")
    mesh.from_pydata([tuple(p) for p in corners @ TO_BLENDER.T], [], [(0, 3, 2, 1)])
    thing = bpy.data.objects.new("strip", mesh)
    bpy.context.scene.collection.objects.link(thing)
    thing.matrix_world = Matrix((TO_BLENDER @ tilt(slope)[:3, :3] @ TO_BLENDER.T).tolist()).to_4x4()
    return thing


class Track:
    """What a ski leaves in the snow: a ribbon through where it has been, drawn up to now."""

    def __init__(self, rows, shade):
        # rows: (left edge, right edge, on the snow) in the run's frame, one for each moment
        self.edges = np.array([(a, b) for a, b, _ in rows], float)
        self.touches = np.array([on for _, _, on in rows], bool)
        mesh = bpy.data.meshes.new("track")
        n = len(rows)
        mesh.from_pydata([(0, 0, 0)] * (2 * n), [], [(2 * i, 2 * i + 1, 2 * i + 3, 2 * i + 2) for i in range(n - 1)])
        mesh.materials.append(shade)
        self.thing = bpy.data.objects.new("track", mesh)
        bpy.context.scene.collection.objects.link(self.thing)

    def show(self, now, frame, bounds=None):
        """Up to moment `now`, through `frame` (run to world, 4 x 4); what lies outside `bounds` in x is left out."""
        points = self.edges.copy()
        points[now + 1:] = points[now]
        hidden = ~self.touches
        if bounds:
            hidden |= ((points[:, :, 0] < bounds[0]) | (points[:, :, 0] > bounds[1])).any(1)
        points[:, :, 1] = np.where(hidden[:, None], -.2, .004)
        flat = points.reshape(-1, 3) @ frame[:3, :3].T + frame[:3, 3]
        self.thing.data.vertices.foreach_set("co", (flat @ TO_BLENDER.T).ravel())
        self.thing.data.update()


def ski_edges(joints, place):
    """Both skis' edges under the boots, in the run's frame, and whether they touch."""
    out = []
    for side in ("Left", "Right"):
        position, rotation = joints[side + "Ski"]
        centre, across = np.array(position), matrix(rotation)[:, 0] * .046
        a, b = ((place[:3, :3] @ p + place[:3, 3]) for p in (centre - across, centre + across))
        out.append((a, b, position[1] < .045))
    return out


# ── A film ───────────────────────────────────────────────────────────────────

def label(text, at, camera_turn, size=.34):
    curve = bpy.data.curves.new("label", "FONT")
    curve.body, curve.size, curve.align_x = text, size, "CENTER"
    ink = bpy.data.materials.new("ink")
    ink.use_nodes = True
    ink.node_tree.nodes["Principled BSDF"].inputs["Base Color"].default_value = (.01, .015, .03, 1)
    curve.materials.append(ink)
    thing = bpy.data.objects.new("label", curve)
    thing.location, thing.rotation_euler = to_blender(at), camera_turn
    thing.visible_shadow = False
    bpy.context.scene.collection.objects.link(thing)
    return thing


def to_blender(p):
    return Vector((p[0], -p[2], p[1]))


def stage(options):
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    world = bpy.data.worlds.new("sky")
    scene.world = world
    world.use_nodes = True
    world.node_tree.nodes["Background"].inputs["Color"].default_value = (.42, .60, .90, 1)
    world.node_tree.nodes["Background"].inputs["Strength"].default_value = .95
    bpy.ops.object.light_add(type="SUN", rotation=(math.radians(52), 0, math.radians(38)))
    sun = bpy.context.object.data
    sun.energy, sun.angle, sun.color = 5.2, math.radians(1.2), (1, .93, .82)
    camera = bpy.data.objects.new("camera", bpy.data.cameras.new("camera"))
    scene.collection.objects.link(camera)
    scene.camera = camera
    camera.data.sensor_fit = "VERTICAL"
    scene.render.engine = "CYCLES"
    if options["gpu"]:
        use_graphics_card()  # here, because the empty scene above came with fresh preferences
    c = scene.cycles
    c.device, c.samples, c.use_denoising, c.max_bounces, c.use_adaptive_sampling, c.adaptive_threshold = "GPU" if options["gpu"] else "CPU", options["samples"], True, 3, True, .05
    # The denoiser's own best setting takes three times as long as the picture.
    c.denoiser, c.denoising_quality, c.denoising_prefilter, c.denoising_use_gpu = "OPENIMAGEDENOISE", "FAST", "NONE", options["gpu"]
    c.use_auto_tile = False
    scene.render.use_persistent_data = True
    scene.render.resolution_x, scene.render.resolution_y = options["res"]
    scene.render.image_settings.file_format = "PNG"
    scene.view_settings.view_transform, scene.view_settings.look, scene.view_settings.exposure = "AgX", "AgX - Medium High Contrast", .35
    return scene, camera


def aim(camera, eye, target, fov):
    eye, target = to_blender(eye), to_blender(target)
    camera.location, camera.rotation_euler = eye, (target - eye).to_track_quat("-Z", "Y").to_euler()
    camera.data.angle_y = math.radians(fov)


def around(target, azimuth, elevation, distance):
    a, e = math.radians(azimuth), math.radians(elevation)
    return (target[0] + distance * math.sin(a) * math.cos(e), target[1] + distance * math.sin(e), target[2] + distance * math.cos(a) * math.cos(e))


@dataclass
class Lane:
    """One person in a side-by-side film: held in the middle while the snow runs under them."""
    title: str
    act: object            # seconds -> joints in the person's own frame
    path: object = None    # seconds -> aside, along, heading; None stays
    bare: bool = False
    body: str = ""
    lift: object = None    # seconds -> metres above the snow
    props: tuple = ()      # (parts, seconds and joints -> 4 x 4 in the person's frame)
    bump: object = None    # a Bump in the way; it says how high the skis are and how they are pitched


@dataclass
class Bump:
    """A heap of snow across the way with its top `at` metres along, and what somebody does there at a speed."""
    at: float
    height: float
    clip: str
    speed: float
    before: float = 3.2
    behind: float = 2.4

    def rise(self, s):
        """How high its snow is, s metres past its top."""
        if s < 0:
            return self.height * (1 - math.cos(math.pi / 2 * max(1 + s / self.before, 0)))
        return self.height * (1 + math.cos(math.pi * min(s / self.behind, 1))) / 2

    def ramp(self, s):
        """The same, but going on straight up past the edge: what skis that leave it lie on."""
        return self.rise(s) if s < 0 or self.clip == "Hop" else self.height * (1 + s * math.pi / 2 / self.before)

    def begins(self):
        """The second its clip begins, for somebody who passes the start of the run at 0."""
        first = .30 if self.clip == "Hop" else AIR[self.clip][0]
        return self.at / self.speed - first * CLIPS[self.clip].seconds

    def on(self, s):
        """Height and pitch of skis that lie on it."""
        pitch = (self.ramp(s + .9) - self.ramp(s - .9)) / 1.8
        return max(self.ramp(s + q) - pitch * q for q in (-.9, -.45, 0, .45, .9)), math.atan(pitch)

    def ride(self, along):
        """Height, pitch, and whether the skis are in the air."""
        s = along - self.at
        if self.clip == "Hop":
            return *self.on(s), False
        off, on = AIR[self.clip]
        seconds = (on - off) * CLIPS[self.clip].seconds
        share = s / (self.speed * seconds)
        if share <= 0:
            return *self.on(s), False
        if share >= 1:
            return 0, 0, False
        high, pitch = self.on(0)
        return high * (1 - share) + 4 * flight_height(seconds) * share * (1 - share), pitch * (1 - share) ** 2, True

    def heap(self, x, wide, shade):
        rows, across = 48, 16
        points = []
        for i in range(rows + 1):
            z = -self.before + (self.before + self.behind) * i / rows
            for k in range(across + 1):
                w = 2 * k / across - 1
                points.append((x + w * wide / 2, self.rise(z) * (1 - max(abs(w) - .55, 0) ** 2 / .45 ** 2) - .004, z))
        mesh = bpy.data.meshes.new("heap")
        mesh.from_pydata([tuple(p) for p in np.array(points) @ TO_BLENDER.T], [], [(a, a + across + 1, a + across + 2, a + 1) for i in range(rows) for a in range(i * (across + 1), i * (across + 1) + across)])
        mesh.materials.append(shade)
        for face in mesh.polygons:
            face.use_smooth = True
        thing = bpy.data.objects.new("heap", mesh)
        bpy.context.scene.collection.objects.link(thing)
        return thing


def again(lanes, whole):
    """The same again every `whole` seconds, each time on fresh snow further down."""
    for lane in lanes:
        act, path = lane.act, lane.path
        lane.act = lambda t, act=act: act(t % whole if t >= 0 else t)
        lane.path = lambda t, path=path: (0, path(t % whole)[1] + AGAIN * int(t / whole), 0) if t >= 0 else path(t)
    return lanes


AGAIN = 500  # metres


def still(at=(0, 0, 0), turn=0.0):
    """A prop that stays where it is."""
    place = np.eye(4)
    place[:3, :3], place[:3, 3] = matrix(axis_angle((0, 1, 0), turn)), at
    return lambda t, joints: place


def in_hand(joint):
    """A prop on a pole joint, its +Y along the shaft from the point to the top."""
    shaft = np.array(unit(POLE_SHAFT))
    side = np.array([1.0, 0, 0])
    local = np.stack([side, shaft, np.cross(side, shaft)], 1)

    def where(t, joints):
        place = np.eye(4)
        place[:3, :3], place[:3, 3] = matrix(joints[joint][1]) @ local, joints[joint][0]
        return place
    return where


WOOD, STEEL, DARK, RED, WHITE = (.24, .12, .05), (.35, .37, .40), (.03, .03, .035), (.45, .03, .02), (.75, .75, .72)


def stand_in(parts):
    """Simple props, so that a movement makes sense: boxes (x, y, z) and rods ("x" or "y", radius, length), each at a place."""
    points, faces, slots, shades = [], [], [], []
    for size, at, colour in parts:
        base = len(points)
        if not isinstance(size[0], str):
            points += [tuple(a + s * b / 2 for a, b, s in zip(at, size, corner)) for corner in
                       ((-1, -1, -1), (1, -1, -1), (1, 1, -1), (-1, 1, -1), (-1, -1, 1), (1, -1, 1), (1, 1, 1), (-1, 1, 1))]
            rows = [(0, 3, 2, 1), (4, 5, 6, 7), (0, 1, 5, 4), (2, 3, 7, 6), (1, 2, 6, 5), (0, 4, 7, 3)]
        else:
            axis, radius, long = size
            n = 20
            for end in (-long / 2, long / 2):
                for k in range(n):
                    a = 2 * math.pi * k / n
                    c, d = radius * math.cos(a), radius * math.sin(a)
                    points.append(tuple(x + y for x, y in zip(at, (c, end, d) if axis == "y" else (end, c, d))))
            rows = [(k, (k + 1) % n, n + (k + 1) % n, n + k) for k in range(n)] + [tuple(range(n)), tuple(range(n, 2 * n))]
        faces += [tuple(base + i for i in row) for row in rows]
        if colour not in shades:
            shades.append(colour)
        slots += [shades.index(colour)] * len(rows)
    mesh = bpy.data.meshes.new("prop")
    mesh.from_pydata([tuple(p) for p in np.array(points, float) @ TO_BLENDER.T], [], faces)
    for colour in shades:
        made = bpy.data.materials.new("prop")
        made.use_nodes = True
        made.node_tree.nodes["Principled BSDF"].inputs["Base Color"].default_value = (*colour, 1)
        made.node_tree.nodes["Principled BSDF"].inputs["Roughness"].default_value = .7
        mesh.materials.append(made)
    mesh.polygons.foreach_set("material_index", slots)
    thing = bpy.data.objects.new("prop", mesh)
    bpy.context.scene.collection.objects.link(thing)
    return thing


def put(thing, place):
    m = np.eye(4)
    m[:3, :3], m[:3, 3] = TO_BLENDER @ place[:3, :3] @ TO_BLENDER.T, TO_BLENDER @ place[:3, 3]
    thing.matrix_world = Matrix(m.tolist())


def turning(name, speed, start=0.0):
    """A linked-turns clip on its own path at a speed in metres a second along the run."""
    ability, steep = name.removeprefix("Turns").removesuffix("Steep"), int(name.endswith("Steep"))
    manner = MANNERS[ability, steep] if name != "TurnsPowder" else motion.POWDER

    def path(t):
        aside, heading, _ = manner.path(speed * t, start)
        return aside, speed * t, heading

    def act(t):
        return skier_pose(motion.clip_style(name, (start + speed * t / manner.length) % 1))

    return act, path


def playing(*names, starts=None):
    """Clips one after another, in real time; a cycle runs until the next one's start."""
    def act(t):
        at = 0.0
        for i, name in enumerate(names):
            clip = CLIPS[name]
            end = starts[i + 1] if starts and i + 1 < len(starts) else at + clip.seconds if not clip.cycle and i + 1 < len(names) else math.inf
            if t < end:
                share = (t - at) / clip.seconds
                return skier_pose(motion.clip_style(name, share % 1 if clip.cycle else min(share, 1)))
            at = end
        raise ValueError(t)
    return act


def side_by_side(scene, camera, bodies, lanes, slope, spacing, shots, fps, lane_fill=60):
    """`shots`: (seconds, azimuth, elevation) from far off with a long lens, so that everybody is the same size."""
    slope = math.radians(slope)
    world = tilt(slope)
    shade, _ = snow_material("track", dark=True)
    stages = []
    pre = int(5 * fps)
    total = int(sum(shot[0] for shot in shots) * fps)
    for i, lane in enumerate(lanes):
        x = (i - (len(lanes) - 1) / 2) * spacing
        made, moved = snow_material()
        ground = strip(x - spacing / 2 if i else -80, x + spacing / 2 if i + 1 < len(lanes) else 80, -lane_fill, lane_fill, slope)
        ground.data.materials.append(made)
        body = bodies(lane.body, lane.bare)
        rows = [[], []]
        if lane.path:
            for k in range(-pre, total + 1):
                aside, along, heading = lane.path(k / fps)
                place = np.eye(4)
                place[:3, :3], place[:3, 3] = matrix(axis_angle((0, 1, 0), heading)), (aside, 0, along)
                flying = lane.bump and lane.bump.ride(along % AGAIN)[2]
                for row, edge in zip(rows, ski_edges(lane.act(k / fps), place)):
                    row.append((*edge[:2], edge[2] and not flying))
        stages.append((lane, x, moved, body, body.person(), [Track(row, shade) for row in rows if row and not lane.bare],
                       [(stand_in(parts), where) for parts, where in lane.props], lane.bump and lane.bump.heap(x, spacing - .1, made)))
    rope, _ = snow_material("rope", dark=True)
    for i in range(1, len(lanes)):
        x = (i - len(lanes) / 2) * spacing
        line = strip(x - .012, x + .012, -lane_fill, lane_fill, slope, .012)
        line.data.materials.append(rope)
    labels = []

    def show(frame):
        t = frame / fps
        for lane, x, moved, body, thing, tracks, props, heap in stages:
            aside, along, heading = lane.path(t) if lane.path else (0, 0, 0)
            place = np.eye(4)
            high, pitch = lane.bump.ride(along % AGAIN)[:2] if lane.bump else (lane.lift(t) if lane.lift else 0, 0)
            place[:3, :3], place[:3, 3] = matrix(qmul(axis_angle((0, 1, 0), heading), axis_angle((1, 0, 0), -pitch))), (x, high, 0)
            if heap:
                ahead = np.eye(4)
                ahead[2, 3] = (lane.bump.at - along + AGAIN / 2) % AGAIN - AGAIN / 2
                put(heap, world @ ahead)
            joints = lane.act(t)
            body.pose(thing, joints, world @ place)
            for prop, where in props:
                put(prop, world @ place @ where(t, joints))
            # The object's own frame is Blender's: the run's length is its -Y.
            moved.inputs["Location"].default_value = (aside - x, -along, 0)
            shift = np.eye(4)
            shift[:3, 3] = (x - aside, 0, -along)
            for track in tracks:
                track.show(pre + frame, world @ shift, (aside - spacing / 2, aside + spacing / 2))
        begun = 0.0
        for seconds, azimuth, elevation in shots:
            if t < begun + seconds or (seconds, azimuth) == shots[-1][:2]:
                # Everybody with their labels in the frame: across it, and up and down it.
                a, e = math.radians(azimuth), math.radians(elevation)
                across = len(lanes) * spacing
                depth = abs(across * math.sin(a) * math.sin(e))
                high = max((across * abs(math.cos(a)) + 2.0 * abs(math.sin(a)) + .4) * scene.render.resolution_y / scene.render.resolution_x, 3.1 + depth)
                target = (0, 1.12, 0)
                aim(camera, around(target, azimuth, elevation, 30), target, 2 * math.degrees(math.atan(high / 2 / 30)))
                break
            begun += seconds
        for old in labels:
            bpy.data.objects.remove(old)
        labels.clear()
        for lane, x, *_ in stages:
            labels.append(label(lane.title, (x, 2.12 + (.24 if len(lanes) > 4 and lanes.index(lane) % 2 else 0), 0), camera.rotation_euler, .24 if spacing > 2 else .15))

    return show, total


def on_the_hill(scene, camera, bodies, people, slope, shot, seconds, fps):
    """A still camera and people who really go down the run: (clip, speed, lane, start along, phase) each."""
    slope = math.radians(slope)
    world = tilt(slope)
    made, _ = snow_material()
    strip(-120, 120, -160, 160, slope).data.materials.append(made)
    shade, _ = snow_material("track", dark=True)
    total, pre, rows = int(seconds * fps), int(6 * fps), []
    for name, speed, across, start, phase, body in people:
        act, path = turning(name, speed, phase)
        body = bodies(body, False)
        edges = [[], []]
        places = []
        for k in range(-pre, total + 1):
            aside, along, heading = path(k / fps)
            place = np.eye(4)
            place[:3, :3], place[:3, 3] = matrix(axis_angle((0, 1, 0), heading)), (across + aside, 0, start + along)
            places.append(place)
            for row, edge in zip(edges, ski_edges(act(k / fps), place)):
                row.append(edge)
        rows.append((act, body, body.person(), places, [Track(row, shade) for row in edges]))
    target, azimuth, elevation, distance, fov = shot
    aim(camera, around(target, azimuth, elevation, distance), target, fov)

    def show(frame):
        for act, body, thing, places, tracks in rows:
            body.pose(thing, act(frame / fps), world @ places[pre + frame])
            for track in tracks:
                track.show(pre + frame, world)

    return show, total


def abilities(steep):
    speeds = ((2.9, 1.9), (5.2, 3.9), (7.5, 6.0), (9.8, 6.6))
    return [Lane(ability, *turning("Turns" + ability + ("Steep" if steep else ""), speeds[i][steep])) for i, ability in enumerate(ABILITIES)]


def straight_on(speed, stops=None):
    """Along the run at a speed; `stops` is (from, seconds): it slows down to nothing over that time."""
    def path(t):
        if stops and t > stops[0]:
            gone = min((t - stops[0]) / stops[1], 1)
            return 0, speed * (stops[0] + stops[1] * (gone - .5 * gone * gone)), 0
        return 0, speed * t, 0
    return path


def then_stands(t, turned_at):
    """After Stop the heading turns and Queue goes on, as in the game."""
    return skier_pose(motion.clip_style("Queue", ((t - turned_at) / CLIPS["Queue"].seconds) % 1), (0, 0, 0), axis_angle((0, 1, 0), -ACROSS))


def sequence(*rows):
    """(clip, start second, first phase, last phase or None for a loop) one after another."""
    def act(t):
        for name, begins, first, last in reversed(rows):
            if t >= begins:
                share = first + (t - begins) / CLIPS[name].seconds
                return skier_pose(motion.clip_style(name, share % 1 if last is None else min(share, last)))
        return skier_pose(motion.clip_style(rows[0][0], 0 if rows[0][3] else (t / CLIPS[rows[0][0]].seconds) % 1))
    return act


def scenes(rest, begins, *halves):
    """(clip, half, how often it goes to and fro in it) one after another, resting for .8 s in between."""
    def act(t):
        at = begins
        for name, half, stays in halves:
            a, b = LINGER.get((name, half), (0, 0))
            lasts = CLIPS[name].seconds * (.5 + 2 * stays * (b - a))
            if at <= t < at + lasts:
                phase = lingering(name, half, t - at, stays, CLIPS[name].seconds) if stays else .5 * half + (t - at) / CLIPS[name].seconds
                return skier_pose(motion.clip_style(name, phase))
            at += lasts + .8
        return skier_pose(motion.clip_style(rest, 0))
    return act


def turned(angle):
    """Standing on the spot, turned towards the lane on the left (more than 0) or on the right."""
    return lambda t: (0, 0, angle)


def gets_up(begins, phase=0):
    """The rows of a sequence for getting up and then standing, as long as the clip takes."""
    return ("GetUp", begins, phase, 1), ("Queue", begins + (1 - phase) * CLIPS["GetUp"].seconds, 0, None)


def film_flat(scene, camera, bodies, fps):
    lanes = [Lane("Skating", sequence(("Skate", -9, 0, None)), straight_on(4.0)), Lane("Double poling", sequence(("DoublePole", -9.5, 0, None)), straight_on(POLING_LENGTH / 1.9)),
             Lane("Tuck", sequence(("Tuck", -9, 0, None)), straight_on(15)), Lane("Side slip", sequence(("SideSlip", -9, 0, None)), straight_on(1.3))]
    return side_by_side(scene, camera, bodies, lanes, 6, 2.9, ((4.5, 22, 10), (4.5, 60, 10)), fps)


def over(title, clip, height, speed, *then, slows=None):
    """Down the run and over a bump, 1.9 s from the start."""
    bump = Bump(1.9 * speed, height, clip, speed)
    begins = bump.begins()
    ends = begins + CLIPS[clip].seconds
    rest = [(name, ends + after, first, last) for name, after, first, last in then] or [("Straight", ends, 0, None)]
    landed = 1.9 + (AIR[clip][1] - AIR[clip][0]) * CLIPS[clip].seconds if clip in AIR else 0
    return Lane(title, sequence(("Straight", -8, 0, None), (clip, begins, 0, 1), *rest), straight_on(speed, slows and (landed, slows)), bump=bump)


def film_air(scene, camera, bodies, fps):
    def stopping(t):
        return sequence(("Straight", -9, 0, None), ("Stop", 1.6, 0, 1))(t) if t < 3.1 else then_stands(t, 3.1)
    up = CLIPS["GetUp"].seconds
    lanes = [Lane("Stop", stopping, straight_on(7, (1.9, 1.0))), over("Over a bump", "Hop", .22, 7), over("Jump", "Jump", .26, 8), over("A good skier", "JumpFar", .34, 11),
             over("Landed badly", "JumpBad", .30, 8, ("GetUp", .3, 0, 1), ("Queue", .3 + up, 0, None), slows=1.4)]
    whole = 7.8
    return side_by_side(scene, camera, bodies, again(lanes, whole), 10, 3.0, ((whole, 28, 11), (whole, 60, 10), (whole, 155, 14)), fps)


def film_jump(scene, camera, bodies, fps):
    """The two jumps close up."""
    whole = 3.8
    lanes = [over("Jump", "Jump", .26, 8), over("A good skier", "JumpFar", .34, 11)]
    return side_by_side(scene, camera, bodies, again(lanes, whole), 10, 3.0, ((whole, 64, 7), (whole, 25, 8), (whole, 155, 12)), fps)


JOINS = .3  # kJoinSeconds in GuestCrowd.cpp: seconds from riding straight to the turning pose


def joined(name, share):
    """Between a turning clip at its joint (0) and riding straight, or a beginner's plough before a fall (1)."""
    ability = ABILITIES.index(name.removeprefix("Turns").removesuffix("Steep"))
    return "Join" + ("Steep" if name.endswith("Steep") else "Gentle"), lambda hub: ((2 * ability + 1) + (hub - 2 * ability - 1) * share) / 8


def falling(name, fall, speed, begins, slide):
    """As the game does it: out of a turn where its clip can be left, up from it, down, and straight on until it stops."""
    ability, steep = name.removeprefix("Turns").removesuffix("Steep"), int(name.endswith("Steep"))
    manner = MANNERS[ability, steep]
    start = TURN_JOINT - speed * begins / manner.length
    turns, line = turning(name, speed, start)
    ploughs = fall == "FallBack"
    down = sequence((fall, begins + JOINS, 0, 1), *gets_up(begins + 2.8, SITS_AT if ploughs else 0))

    def act(t):
        if t < begins:
            return turns(t)
        if t < begins + JOINS:
            clip, phase = joined(name, (t - begins) / JOINS)
            return skier_pose(motion.clip_style(clip, phase(0 if ploughs else 2 * ABILITIES.index(ability) + 2)))
        return down(t)

    def path(t):
        if t < begins:
            return line(t)
        aside, along, heading = line(begins)
        gone = min(max(t - begins - JOINS, 0) / slide, 1)
        metres = speed * (min(t - begins, JOINS) + slide * (gone - .5 * gone * gone))
        return aside + metres * math.sin(heading), along + metres * math.cos(heading), heading

    return act, path


def film_falls(scene, camera, bodies, fps):
    lanes = [Lane("Beginner: sits down", *falling("TurnsBeginner", "FallBack", 2.6, 1.6, .9)), Lane("Caught an edge", *falling("TurnsIntermediate", "Fall", 5.5, 1.6, 1.2)),
             Lane("At speed: over the front", *falling("TurnsGood", "FallForward", 8.5, 1.6, 1.6))]
    return side_by_side(scene, camera, bodies, lanes, 14, 3.4, ((9.4, 25, 14),), fps)


def film_more_falls(scene, camera, bodies, fps):
    """The other ways down and up again, each with its own cause. Everybody slides on the way they were going."""
    def down(speed, slide, *rows):
        def path(t):
            u = min(max(t - 1.0, 0) / slide, 1)
            return 0, speed * min(t, 1.0) + speed * slide * (u - .5 * u * u), 0
        at, all_rows = 1.0, [("Straight", -8, 0, None)]
        for name, first in rows:
            all_rows.append((name, at, first, None if name == "Queue" else 1))
            at += CLIPS[name].seconds * (1 - first)
        return sequence(*all_rows), path

    lanes = [Lane("Slides on the back", *down(6.0, 2.9, ("FallSlide", 0), ("RestOnBack", 0), ("GetUp", SITS_AT), ("Queue", 0))),
             Lane("Spun round", *down(5.0, 1.8, ("FallSpin", 0), ("GetUp", SITS_AT), ("ShakeOff", 0), ("Queue", 0))),
             Lane("Tumbles at speed", *down(9.0, 1.7, ("FallTumble", 0), ("RestOnBack", 0), ("GetUp", SITS_AT), ("Queue", 0))),
             Lane("Loses a ski", *down(5.0, 1.9, ("FallLoseSki", 0), ("StepBackIn", 0), ("Queue", 0)))]
    # The same falls three times: from the front, from the side and from behind.
    whole = 12.4
    return side_by_side(scene, camera, bodies, again(lanes, whole), 14, 3.2, ((whole, 24, 16), (whole, 72, 14), (whole, 158, 18)), fps)


def film_collision(scene, camera, bodies, fps):
    """One runs into another; and one who falls getting off the lift."""
    slope = math.radians(12)
    world = tilt(slope)
    made, _ = snow_material()
    strip(-60, 60, -60, 60, slope).data.materials.append(made)
    crash, whole = 1.6, 12.4
    acts = (("GarnetSky", sequence(("Straight", -8, 0, None), ("RunsInto", crash, 0, 1), ("GetUp", crash + 2.6, 0, 1), ("ShakeOff", crash + 6.8, 0, 1)), 6.0, 1.1, .16, -1.0),
            ("", sequence(("Straight", -7.4, 0, None), ("IsRunInto", crash, 0, 1), ("GetUpFront", crash + 3.0, 0, 1), ("ShakeOff", crash + 8.0, 0, 1)), 3.4, 1.5, -.10, .0),
            ("HarrowOat", sequence(("Queue", -8, 0, None), ("FallOffLift", crash + .6, 0, 1), ("GetUp", crash + 3.0, SITS_AT, 1), ("Queue", crash + 3.0 + .76 * 4.2, 0, None)), 1.5, 1.2, 4.2, .4))
    rows = []
    for which, act, speed, slide, aside, gap in acts:
        body = bodies(which, False)
        rows.append((act, body, body.person(), speed, slide, aside, gap))
    struck = 1.6 + .24 * 2.2  # the second in which they touch

    def show(frame):
        t = frame / fps
        shot, t = min(int(t / whole), 2), t % whole
        for act, body, thing, speed, slide, aside, gap in rows:
            # Both are at one place when they touch, and slide on from there.
            stops = struck if aside < 4 else crash + 1.4
            u = min(max(t - stops, 0) / slide, 1)
            pace = speed if aside > 4 else mix_speed(t, struck, speed, 4.2)
            along = pace * min(t - stops, 0) + (4.2 if aside < 4 else speed) * slide * (u - .5 * u * u)
            place = np.eye(4)
            place[:3, 3] = (aside + (.42 * u if gap < 0 else 0), 0, along + (0 if aside > 4 else (-.42 if gap < 0 else .10)))
            body.pose(thing, act(t), world @ place)
        target = (1.9, 1.1 - 1.6 * math.sin(slope), 1.6)
        aim(camera, around(target, (24, 72, 158)[shot], 15, 15), target, 21)

    return show, int(3 * whole * fps)


def mix_speed(t, struck, speed, after):
    return speed if t < struck else after


def film_run(scene, camera, bodies, fps):
    """A whole short run: sets off, turns twice there and back, runs out and stands."""
    def lane(name, speed):
        ability, steep = name.removeprefix("Turns").removesuffix("Steep"), int(name.endswith("Steep"))
        manner, ramp, upright = MANNERS[ability, steep], 5.0, 7.2
        lead = JOINS * speed
        first, last = upright + lead + 1, upright + lead + 1 + 2 * manner.length
        whole = last + lead + upright

        def gone(t):
            t = max(t - .8, 0)
            seconds = whole / speed + ramp
            t = min(t, seconds)
            return speed * t * t / (2 * ramp) if t < ramp else whole - speed * (seconds - t) ** 2 / (2 * ramp) if t > seconds - ramp else speed * (t - ramp / 2)

        def swing(d):
            return ease((d - first + lead) / (manner.length / 2)) * ease((last + lead - d) / (manner.length / 2)) if first - lead < d < last + lead else 0

        def aside(d):
            return manner.width * swing(d) * math.sin(math.tau * (TURN_JOINT + (d - first) / manner.length))

        def act(t):
            d = gone(t)
            left = whole - d
            if d < upright or left < upright:
                return skier_pose(motion.clip_style("SetOff", math.sqrt(max(min(d, left), 0) / upright)))
            if first <= d < last:
                return skier_pose(motion.clip_style(name, (TURN_JOINT + (d - first) / manner.length) % 1))
            if first - lead <= d < last + lead:
                clip, phase = joined(name, ((first - d) if d < first else (d - last)) / lead)
                return skier_pose(motion.clip_style(clip, phase(2 * ABILITIES.index(ability) + 2)))
            return skier_pose(motion.clip_style("Straight", 0))

        def path(t):
            d = gone(t)
            return aside(d), d, math.atan((aside(d + .25) - aside(d - .25)) / .5)

        return Lane(ability, act, path)

    return side_by_side(scene, camera, bodies, [lane("TurnsBeginner", 3.6), lane("TurnsIntermediate", 5.2), lane("TurnsGood", 7.0)], 11, 3.0, ((7.0, 25, 10), (8.6, 60, 12)), fps)


def film_queue(scene, camera, bodies, fps):
    lanes = [Lane("On the other leg", scenes("Queue", .5, ("Wait", 0, 5), ("WaitCold", 1, 0))), Lane("Leans on the poles", scenes("Queue", 1.0, ("Wait", 1, 5), ("Wait", 0, 0))),
             Lane("Tells", scenes("Queue", .3, ("WaitTalk", 0, 2), ("WaitTalk", 0, 1))), Lane("Listens", scenes("Queue", .3, ("WaitTalk", 1, 2), ("WaitTalk", 1, 1)), body="Garnet"),
             Lane("Cold", scenes("Queue", .8, ("WaitCold", 0, 0), ("WaitCold", 1, 0), ("Wait", 1, 0)))]
    return side_by_side(scene, camera, bodies, lanes, 4, 1.35, ((6.2, 14, 7), (5.4, 35, 9)), fps)


def film_lifts(scene, camera, bodies, fps):
    def taken(board, ride):
        return sequence(("Wait", -3.0, 0, .5), ("Queue", 0, 0, None), (board, .8, 0, .5), (board, 2.2, .5, 1), (ride, 3.2, 0, None))
    lanes = [Lane("Moves up", sequence(("Shuffle", -8, 0, None)), straight_on(.55 / .8)), Lane("Takes the bar", taken("BoardBar", "TBar"), lambda t: (0, 2.2 * max(0, t - 2.6), 0)),
             Lane("Sits down", taken("BoardChair", "Chair"), lambda t: (0, 1.8 * max(0, t - 2.6), 0), lift=lambda t: .9 * ease((t - 3.4) / 2.5))]
    return side_by_side(scene, camera, bodies, lanes, -12, 2.6, ((8.0, 48, 8),), fps)


BENCH = [((1.3, .05, .36), (0, SEAT - .025, -BENCH_BEHIND - .02), WOOD), ((.08, SEAT, .30), (-.5, SEAT / 2, -BENCH_BEHIND - .02), WOOD), ((.08, SEAT, .30), (.5, SEAT / 2, -BENCH_BEHIND - .02), WOOD)]
MEAL = [((.95, .04, .55), (0, TABLE - .02, .18), WOOD), ((.06, TABLE, .06), (-.40, TABLE / 2, .38), WOOD), ((.06, TABLE, .06), (.40, TABLE / 2, .38), WOOD), (("y", .085, .055), (.0, TABLE + .028, .10), WHITE)]


def film_foot(scene, camera, bodies, fps):
    seat = (BENCH, still())
    walking = dict(bare=True)
    lanes = [Lane("Walks", sequence(("WalkShoes", -9, 0, None)), straight_on(WALK_LENGTH / CLIPS["WalkShoes"].seconds), **walking), Lane("Hands in the pockets", scenes("Stand", .4, ("Stand", 0, 4), ("Stand", 1, 0)), **walking),
             Lane("Hands behind the back", scenes("Stand", .9, ("Stand", 1, 4), ("Stand", 0, 0)), body="Garnet", **walking),
             Lane("Tells", scenes("Stand", .2, ("Talk", 0, 3), ("Talk", 0, 0)), turned(.45), **walking), Lane("Listens", scenes("Stand", .2, ("Talk", 1, 3), ("Talk", 1, 0)), turned(-.45), body="Garnet", **walking),
             Lane("Sits down, gets up", lambda t: sequence(("Stand", 0, 0, None), ("SitDown", .8, 0, 1), ("Sit", 2.4, 0, None))(t) if t < 8.4 else skier_pose(motion.clip_style("SitDown", max(0, 1 - (t - 8.4) / 1.6))), props=(seat,), **walking),
             Lane("Eats and drinks", sequence(("Eat", 0, 0, None)), body="Garnet", props=(seat, (MEAL, still())), **walking)]
    return side_by_side(scene, camera, bodies, lanes, 0, 1.5, ((10.4, 18, 9),), fps)


def walks(clip, length, pace, begins):
    seconds = CLIPS[clip].seconds / pace
    return (lambda t: skier_pose(motion.clip_style(clip, (begins + t / seconds) % 1))), straight_on(length / seconds)


def film_carrying(scene, camera, bodies, fps):
    """The three ways to carry skis, close: front, side, behind, two double steps each."""
    lanes = [Lane("On the shoulder", *walks("Walk", SKIS_LENGTH, 1.0, .5)), Lane("Under the arm", *walks("WalkUnderArm", SKIS_LENGTH, 1.0, .15)), Lane("In the hand", *walks("WalkInHand", SKIS_LENGTH, 1.0, .7))]
    return side_by_side(scene, camera, bodies, lanes, 0, 2.0, ((2.7, 8, 5), (2.7, -58, 7), (2.7, 172, 8)), fps)


def film_walk(scene, camera, bodies, fps):
    """Walking in boots, each at their own pace, without skis and with them carried three ways: front, side, behind."""
    lanes = [Lane("Easy", *walks("WalkShoes", WALK_LENGTH, 1.0, 0), bare=True), Lane("In a hurry", *walks("WalkShoes", WALK_LENGTH, 1.22, .3), bare=True, body="Garnet"),
             Lane("On the shoulder", *walks("Walk", SKIS_LENGTH, 1.0, .5)), Lane("Under the arm", *walks("WalkUnderArm", SKIS_LENGTH, 1.06, .15)), Lane("In the hand", *walks("WalkInHand", SKIS_LENGTH, .94, .7))]
    return side_by_side(scene, camera, bodies, lanes, 0, 2.0, ((3.6, 8, 5), (4.4, 58, 7), (3.6, 172, 8)), fps)


def film_put_on(scene, camera, bodies, fps):
    """From the shoulder onto the boots, and off again: from the front and from the side at once."""
    def act(t):
        return skier_pose(motion.clip_style("PutOnSkis", min(max(t - .5, 0) / CLIPS["PutOnSkis"].seconds, 1)))
    lanes = [Lane("Puts them on", act, lambda t: (0, 0, .35)), Lane("From the side", act, lambda t: (0, 0, 1.75)), Lane("From behind", act, lambda t: (0, 0, 3.0))]
    return side_by_side(scene, camera, bodies, lanes, 0, 3.0, ((10.2, 12, 9),), fps)


def film_work(scene, camera, bodies, fps):
    x, y, z = HANDLES
    sled = [((.62, .10, 1.90), (0, .22, -1.95), WOOD), ((.05, .05, 2.3), (-.27, .05, -1.95), DARK), ((.05, .05, 2.3), (.27, .05, -1.95), DARK), ((.50, .16, 1.50), (0, .34, -1.95), RED)]
    for side in (-1, 1):
        for k in range(12):  # a handle: from the sled's nose to the hand
            f = k / 11
            sled.append(((.035, .035, .10), (side * (.27 + (x - .27) * f), .25 + (y - .25) * f, -1.05 + (z + 1.05) * f), WOOD))
    roller = [(("x", .46, 1.5), (0, .46, -1.75), WOOD), ((1.8, .06, .06), (0, .97, .40), WOOD), ((.06, .06, 2.2), (-.85, .72, -.68), WOOD), ((.06, .06, 2.2), (.85, .72, -.68), WOOD)]
    shovel = [(("y", .018, 1.15), (0, -.15, 0), WOOD), ((.30, .36, .02), (0, -.86, 0), STEEL), ((.13, .03, .03), (0, SHOVEL_GRIP + .01, 0), WOOD)]
    helper = sequence(("Attendant", 0, 0, 1), ("StopSignal", 6.0, 0, 1), ("Attendant", 9.0, 0, None))
    lanes = [Lane("Lift attendant", helper), Lane("Patroller with the sled", sequence(("Sled", -9.6, 0, None)), straight_on(3), props=((sled, still()),)), Lane("Instructor", sequence(("Instruct", 0, 0, None))),
             Lane("Snow roller", sequence(("PullRoller", -9.8, 0, None)), straight_on(ROLLER_LENGTH / 1.4), bare=True, props=((roller, still()),)), Lane("Shovelling", sequence(("Shovel", 0, 0, None)), bare=True, props=((shovel, in_hand("LeftPole")),))]
    return side_by_side(scene, camera, bodies, lanes, 3, 2.4, ((9.6, 40, 11),), fps)


FRONT, GAME = (5.5, 8, 10), (5.5, 155, 30)


def films(name, scene, camera, bodies, fps, models):
    if name.startswith("lift-"):  # lift-rope-tow, lift-t-bar, lift-single-chair, lift-double-chair
        sys.modules.setdefault("film_people", sys.modules[__name__])
        sys.path.insert(0, str(Path(__file__).resolve().parent))
        from film_lifts import film_lift
        return film_lift(scene, camera, bodies, fps, name.removeprefix("lift-"), models)
    if name in ("abilities-gentle", "abilities-steep"):
        steep = name.endswith("steep")
        return side_by_side(scene, camera, bodies, abilities(steep), 28 if steep else 11, 2.8, (FRONT, GAME), fps)
    if name.startswith("close-"):
        # One skier large, from the front, the side and behind: close-good, close-expert-steep.
        ability, _, steep = name.removeprefix("close-").partition("-")
        row = [lane for lane in abilities(bool(steep)) if lane.title.lower() == ability]
        return side_by_side(scene, camera, bodies, row, 28 if steep else 11, 4.4, ((3.3, 12, 7), (3.3, 84, 6), (3.3, 168, 44 if steep else 16)), fps)  # from behind over the slope, not under it
    groups = {"flat-and-speed": film_flat, "stop-and-jump": film_air, "jumps": film_jump, "falls": film_falls, "whole-run": film_run, "more-falls": film_more_falls, "collision": film_collision, "queue": film_queue, "lifts": film_lifts, "on-foot": film_foot, "walks": film_walk, "carrying": film_carrying, "puts-skis-on": film_put_on, "at-work": film_work}
    if name in groups:
        return groups[name](scene, camera, bodies, fps)
    if name == "hill":
        # From where the game's camera usually is. Good and expert skiers overtake the others.
        steady = [("TurnsBeginner", 3.0, -9, 4, .1, ""), ("TurnsBeginner", 2.7, 7, -2, .6, "Garnet"), ("TurnsBeginner", 3.2, 1, -14, .3, "Slate"),
                  ("TurnsIntermediate", 5.2, -4, -16, .2, "Garnet"), ("TurnsIntermediate", 5.0, 12, -22, .7, ""), ("TurnsIntermediate", 5.5, -13, -30, .5, "Slate"),
                  ("TurnsGood", 7.6, 4, -36, .0, "Slate"), ("TurnsGood", 7.2, -8, -46, .4, "Garnet"), ("TurnsExpert", 9.6, 9, -56, .2, ""), ("TurnsExpert", 9.9, -2, -66, .8, "Garnet")]
        return on_the_hill(scene, camera, bodies, steady, 14, ((0, 1, -4), 150, 32, 46, 26), 8, fps)
    raise SystemExit(f"no film called {name}")


# ── Command line ─────────────────────────────────────────────────────────────

def use_graphics_card():
    """Cycles on the graphics card alone. Stops where there is none: a film must not fall back to the processor unseen."""
    cycles = bpy.context.preferences.addons["cycles"].preferences
    cycles.compute_device_type = "OPTIX"
    cycles.refresh_devices()
    for device in cycles.devices:
        device.use = device.type == "OPTIX"
    names = [device.name for device in cycles.devices if device.use]
    if not names:
        raise SystemExit("--gpu=1, but Cycles finds no OptiX graphics card")
    if not cycles.has_active_device():
        raise SystemExit("--gpu=1, but Cycles would render on the processor")
    print("graphics card:", ", ".join(names), flush=True)


def encode(folder, name, count, fps, res):
    scene = bpy.data.scenes.new("edit")
    bpy.context.window.scene = scene
    scene.render.resolution_x, scene.render.resolution_y, scene.render.fps = *res, fps
    scene.frame_start, scene.frame_end = 1, count
    scene.view_settings.view_transform = "Standard"
    editor = scene.sequence_editor_create()
    frames = folder / (name + "-frames")
    images = editor.strips.new_image("film", str(frames / "0000.png"), 1, 1)
    for k in range(1, count):
        images.elements.append(f"{k:04}.png")
    images.frame_final_duration = count
    if hasattr(scene.render.image_settings, "media_type"):
        scene.render.image_settings.media_type = "VIDEO"
    scene.render.image_settings.file_format = "FFMPEG"
    video = scene.render.ffmpeg
    video.format, video.codec, video.constant_rate_factor, video.gopsize = "MPEG4", "H264", "HIGH", fps
    video.audio_codec = "NONE"
    scene.render.filepath = str(folder / (name + ".mp4"))
    bpy.ops.render.render(animation=True, scene=scene.name)


def main():
    words = [a for a in sys.argv[sys.argv.index("--") + 1:] if not a.startswith("--")]
    flags = dict(a[2:].split("=", 1) for a in sys.argv[sys.argv.index("--") + 1:] if a.startswith("--"))
    names, folder = words[0].split(","), Path(words[1]).resolve()
    options = {"gpu": flags.get("gpu") == "1", "samples": int(flags.get("samples", 12)), "res": tuple(int(v) for v in flags.get("res", "960x540").split("x"))}
    fps = int(flags.get("fps", 24))
    for name in names:
        scene, camera = stage(options)
        cache = {}

        def bodies(which, bare):
            path = Path(flags["body"]) if flags.get("body") and not which else Path(flags.get("bodies", SKIER)) / ((which or "Loden") + "LOD0.gltf")
            if not path.exists():  # an outfit of a later set: one of the three there always are
                path = SKIER / (next((name for name in ("Loden", "Garnet") if which.startswith(name)), "Slate") + "LOD0.gltf")
            if (path, bare) not in cache:
                cache[path, bare] = Body(path, bare)
            return cache[path, bare]

        show, total = films(name, scene, camera, bodies, fps, flags.get("lifts", PROJECT / "Assets" / "Models" / "Lifts"))
        frames = folder / (name + "-frames")
        frames.mkdir(parents=True, exist_ok=True)
        wanted = [min(int(float(s) * fps), total - 1) for s in flags["still"].split(",")] if "still" in flags else range(total)
        for frame in wanted:
            file = frames / f"{frame:04}.png"
            if file.exists() and "still" not in flags:
                continue
            show(frame)
            # Under another name until it is whole: a stopped film would take half a frame for a finished one.
            part = file.with_name("unfinished.png")
            scene.render.filepath = str(folder / f"{name}_{frame:04}.png" if "still" in flags else part)
            bpy.ops.render.render(write_still=True)
            if "still" not in flags:
                part.replace(file)
            print("frame", name, frame, "of", total, flush=True)
        if "still" not in flags:
            encode(folder, name, total, fps, options["res"])
            for file in frames.glob("*.png"):
                file.unlink()
            frames.rmdir()
            print("film", folder / (name + ".mp4"), flush=True)


if __name__ == "__main__":
    main()
