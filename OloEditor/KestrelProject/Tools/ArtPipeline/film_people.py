"""Film KESTREL's people in Blender: how a clip moves, not how one pose looks (#1748).

    blender -b --factory-startup --offline-mode -t 4 --python film_people.py -- <film>[,<film>...] <folder>
        [--body=file.gltf] [--res=960x540] [--samples=12] [--fps=24] [--only=first:last] [--still=seconds]

Writes <folder>/<film>.mp4, and keeps the frames beside it until the film is whole, so a stopped film goes on
where it was. Films are at the bottom of this file. The motion comes straight from the clip generators in
Assets/Models/Skier, so nothing has to be exported first. Processor only: it never touches the graphics card.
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
from skier_pose import JOINTS, axis_angle, skier_pose  # noqa: E402
from skier_turns import ABILITIES, MANNERS  # noqa: E402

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
        shader.inputs["Base Color"].default_value = (.52, .61, .76, 1)
        return made, None
    where = nodes.new("ShaderNodeTexCoord")
    moved = nodes.new("ShaderNodeMapping")
    links.new(where.outputs["Object"], moved.inputs["Vector"])
    # Patches a stride wide: without them nobody sees the snow go by.
    patches = nodes.new("ShaderNodeTexNoise")
    patches.inputs["Scale"].default_value, patches.inputs["Detail"].default_value = 1.4, 6
    ramp = nodes.new("ShaderNodeValToRGB")
    ramp.color_ramp.elements[0].position, ramp.color_ramp.elements[1].position = .40, .62
    ramp.color_ramp.elements[0].color, ramp.color_ramp.elements[1].color = (.66, .73, .84, 1), (.86, .89, .94, 1)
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
    links.new(bend.outputs["Normal"], shader.inputs["Normal"])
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
    ink.node_tree.nodes["Principled BSDF"].inputs["Base Color"].default_value = (.02, .04, .10, 1)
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
    world.node_tree.nodes["Background"].inputs["Color"].default_value = (.36, .52, .78, 1)
    world.node_tree.nodes["Background"].inputs["Strength"].default_value = .75
    bpy.ops.object.light_add(type="SUN", rotation=(math.radians(52), 0, math.radians(38)))
    sun = bpy.context.object.data
    sun.energy, sun.angle, sun.color = 3.6, math.radians(1.2), (1, .93, .82)
    camera = bpy.data.objects.new("camera", bpy.data.cameras.new("camera"))
    scene.collection.objects.link(camera)
    scene.camera = camera
    camera.data.sensor_fit = "VERTICAL"
    scene.render.engine = "CYCLES"
    c = scene.cycles
    c.device, c.samples, c.use_denoising, c.max_bounces, c.use_adaptive_sampling, c.adaptive_threshold = "CPU", options["samples"], True, 3, True, .05
    c.denoiser = "OPENIMAGEDENOISE"
    c.use_auto_tile = False
    scene.render.use_persistent_data = True
    scene.render.resolution_x, scene.render.resolution_y = options["res"]
    scene.render.image_settings.file_format = "PNG"
    scene.view_settings.view_transform, scene.view_settings.look = "AgX", "AgX - Medium High Contrast"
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
                for row, edge in zip(rows, ski_edges(lane.act(k / fps), place)):
                    row.append(edge)
        stages.append((lane, x, moved, body, body.person(), [Track(row, shade) for row in rows if row]))
    rope, _ = snow_material("rope", dark=True)
    for i in range(1, len(lanes)):
        x = (i - len(lanes) / 2) * spacing
        line = strip(x - .012, x + .012, -lane_fill, lane_fill, slope, .012)
        line.data.materials.append(rope)
    labels = []

    def show(frame):
        t = frame / fps
        for lane, x, moved, body, thing, tracks in stages:
            aside, along, heading = lane.path(t) if lane.path else (0, 0, 0)
            place = np.eye(4)
            place[:3, :3], place[:3, 3] = matrix(axis_angle((0, 1, 0), heading)), (x, 0, 0)
            body.pose(thing, lane.act(t), world @ place)
            # The object's own frame is Blender's: the run's length is its -Y.
            moved.inputs["Location"].default_value = (aside - x, -along, 0)
            shift = np.eye(4)
            shift[:3, 3] = (x - aside, 0, -along)
            for track in tracks:
                track.show(pre + frame, world @ shift, (aside - spacing / 2, aside + spacing / 2))
        begun = 0.0
        for seconds, azimuth, elevation, distance, fov, height in shots:
            if t < begun + seconds or (seconds, azimuth) == shots[-1][:2]:
                target = (0, height, 0)
                aim(camera, around(target, azimuth, elevation, distance), target, fov)
                break
            begun += seconds
        for old in labels:
            bpy.data.objects.remove(old)
        labels.clear()
        for lane, x, *_ in stages:
            labels.append(label(lane.title, (x, 2.32, 0), camera.rotation_euler))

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


FRONT, GAME = (5.5, 8, 9, 15, 24, .95), (5.5, 158, 26, 17, 22, .85)


def films(name, scene, camera, bodies, fps):
    if name in ("abilities-gentle", "abilities-steep"):
        steep = name.endswith("steep")
        return side_by_side(scene, camera, bodies, abilities(steep), 28 if steep else 11, 3.1, (FRONT, GAME), fps)
    if name == "hill":
        # From where the game's camera usually is. Good and expert skiers overtake the others.
        steady = [("TurnsBeginner", 3.0, -9, 4, .1, ""), ("TurnsBeginner", 2.7, 7, -2, .6, "Garnet"), ("TurnsBeginner", 3.2, 1, -14, .3, "Slate"),
                  ("TurnsIntermediate", 5.2, -4, -16, .2, "Garnet"), ("TurnsIntermediate", 5.0, 12, -22, .7, ""), ("TurnsIntermediate", 5.5, -13, -30, .5, "Slate"),
                  ("TurnsGood", 7.6, 4, -36, .0, "Slate"), ("TurnsGood", 7.2, -8, -46, .4, "Garnet"), ("TurnsExpert", 9.6, 9, -56, .2, ""), ("TurnsExpert", 9.9, -2, -66, .8, "Garnet")]
        return on_the_hill(scene, camera, bodies, steady, 14, ((0, 1, -4), 150, 32, 46, 26), 8, fps)
    raise SystemExit(f"no film called {name}")


# ── Command line ─────────────────────────────────────────────────────────────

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
    options = {"samples": int(flags.get("samples", 12)), "res": tuple(int(v) for v in flags.get("res", "960x540").split("x"))}
    fps = int(flags.get("fps", 24))
    for name in names:
        scene, camera = stage(options)
        cache = {}

        def bodies(which, bare):
            path = Path(flags["body"]) if flags.get("body") and not which else SKIER / ((which or "Loden") + "LOD0.gltf")
            if (path, bare) not in cache:
                cache[path, bare] = Body(path, bare)
            return cache[path, bare]

        show, total = films(name, scene, camera, bodies, fps)
        frames = folder / (name + "-frames")
        frames.mkdir(parents=True, exist_ok=True)
        wanted = [int(float(s) * fps) for s in flags["still"].split(",")] if "still" in flags else range(total)
        for frame in wanted:
            file = frames / f"{frame:04}.png"
            if file.exists() and "still" not in flags:
                continue
            show(frame)
            scene.render.filepath = str(folder / f"{name}_{frame:04}.png" if "still" in flags else file)
            bpy.ops.render.render(write_still=True)
            print("frame", name, frame, "of", total, flush=True)
        if "still" not in flags:
            encode(folder, name, total, fps, options["res"])
            for file in frames.glob("*.png"):
                file.unlink()
            frames.rmdir()
            print("film", folder / (name + ".mp4"), flush=True)


if __name__ == "__main__":
    main()
