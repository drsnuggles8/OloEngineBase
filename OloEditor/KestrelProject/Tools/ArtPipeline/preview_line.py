"""A whole surface or chair lift standing on a slope, for judging it beside a photograph (#2147). Blender on the processor; not the game.

    blender -b --factory-startup --offline-mode -t 4 --python preview_line.py -- job.json

job: {"lift": "Platter" | "FastQuad", "hood": false, "snow": false, "out": folder, "samples": 48, "size": [1600, 1000], "sun": [elevation, azimuth], "trees": 60,
      "shots": [{"name": ..., "eye": [x, y, z], "target": [x, y, z], "fov": 30, "from": "valley" | "tower2" | "rider0" | "chair0" | "top", "sun": [e, a]}]}

"line" in a job replaces entries of the lift's own (another "carrier"), "full": true puts guests on every seat, "close": true leaves out stations, trees and all chairs but one ("chair0"), for close pictures with a quarter of the memory. A shot's `from` names the part whose own frame its numbers are in (metres, +Y up, +Z up the line). Which parts a lift has, where its ropes run and how
its carriers hang stands in LINES below; a new lift adds its entry.
"""

import json
import math
import random
import sys
from pathlib import Path

import bpy
import numpy as np
from mathutils import Matrix, Vector

sys.path.insert(0, str(Path(__file__).resolve().parent))
from kestrel_materials import LIBRARY  # noqa: E402
from kestrel_process import stay_in_background  # noqa: E402

stay_in_background()
MODELS = Path(__file__).resolve().parents[2] / "Assets" / "Models"
job = json.loads(Path(sys.argv[sys.argv.index("--") + 1]).read_text(encoding="utf-8"))
SNOW = "Snow" if job.get("snow") else ""

# Towers and stations along the line, the ropes through them in the stations' own frames (up: the riders' side, +X; back: the returning side), and the
# carrier: `cut` is where it lengthens, `reach` the middle of what the rider sits against, both below the grip.
FALL = math.radians(7.0)
LINES = {
    "Platter": {
        "folder": "Lifts/Platter", "towers": [17.0, 44.0, 72.0], "top": 101.0, "gauge": 2.4, "up": 4.75, "back": 5.95,
        "valley": 5.00, "tilt": FALL, "pulleys": {"up": (4.75, 0.46), "back": (1.24, 0.34)}, "summit": 5.20,
        "carrier": "PlatterPole.gltf", "cut": 1.42, "out": 0.105, "disc": (3.80, 0.085), "curve": [(0.10, 0.012), (0.25, 0.078), (0.42, 0.072), (0.60, 0.022), (0.78, 0.0)], "riders": [26.0, 37.5, 52.0, 63.0, 80.0], "empty": [9.0, 22.0, 35.0, 50.0, 65.0, 83.0, 94.0],
    },
    # Chairs that let go of the rope: level wheels, guide wheels at `level`, towers of their own heights, chairs close together on the chain in the stations.
    "FastQuad": {
        "folder": "Lifts/FastQuad", "towers": [25.0, 50.0, 88.0, 122.0], "heights": [5.6, 9.5, 12.0, 8.0], "top": 160.0, "gauge": 4.8, "up": 12.0, "back": 12.0, "level": 17.0,
        "valley": 3.42, "tilt": 0.0, "pulleys": {"up": (17.0, 1.5), "back": (17.0, 1.5)}, "summit": 3.42, "rope": 0.020,
        "carrier": "FastQuadHoodChair.gltf" if job.get("hood") else "FastQuadChair.gltf", "open": "FastQuadHoodChairOpen.gltf" if job.get("hood") else f"FastQuadChair{SNOW or 'Open'}.gltf",
        "seat": (-2.95, 0.20), "places": [-0.735, -0.245, 0.245, 0.735], "riders": [21.0, 44.0, 74.0, 104.0, 134.0], "empty": [30.0, 60.0, 90.0, 120.0], "slow": 5.0, "slowed": 15.0,
    },
}
line = LINES[job["lift"]] | job.get("line", {})
SHOTS = job["shots"]
CLOSE = job.get("close", False)
if CLOSE:
    line |= {"riders": [74.0], "empty": []}


def smooth(t):
    t = np.clip(t, 0.0, 1.0)
    return t * t * (3 - 2 * t)


def noise(x, y, seed):
    gx, gy = np.floor(x), np.floor(y)
    fx, fy = x - gx, y - gy
    fx, fy = fx * fx * (3 - 2 * fx), fy * fy * (3 - 2 * fy)

    def h(a, b):
        v = np.sin(a * 127.1 + b * 311.7 + seed * 74.7) * 43758.5453
        return (v - np.floor(v)) * 2 - 1

    return (h(gx, gy) * (1 - fx) + h(gx + 1, gy) * fx) * (1 - fy) + (h(gx, gy + 1) * (1 - fx) + h(gx + 1, gy + 1) * fx) * fy


def profile(z):
    """The run under the line: level round the valley station, up to about 17 degrees, level again at the top."""
    z = np.asarray(z, float)
    top = line["top"]
    a = np.clip(z - 8.0, 0.0, top - 16.0)
    k = 0.30
    return k * (np.sqrt(a * a + 40.0) - math.sqrt(40.0)) + 0.9 * np.sin(a / 11.0) * smooth(a / 25.0) * smooth((top - 22.0 - a) / 20.0) + 0.05 * np.clip(z - top + 8.0, 0, None)


def level(x, z):
    """The ground without its fine relief: the pads under towers and stations are level."""
    x, z = np.asarray(x, float), np.asarray(z, float)
    h = profile(z) + 0.85 * noise(x / 16.0, z / 19.0, 3) * smooth((np.abs(x) - 5.0) / 8.0) + 0.0012 * np.clip(np.abs(x) - 12, 0, None) ** 2
    for at in line["towers"]:
        near = smooth(1.0 - (np.hypot(x, (z - at)) - 1.3) / 3.0)
        h = h * (1 - near) + profile(at) * near
    return h


def relief(x, z):
    h = 0.028 * noise(x / 2.7, z / 2.7, 1) + 0.011 * noise(x / 0.71, z / 0.71, 2) + 0.004 * noise(x / 0.19, z / 0.19, 3)
    rut = np.exp(-(((np.abs(x - line["gauge"] / 2 - 0.05 - 0.05 * np.sin(z * 0.7)) - 0.14) / 0.075) ** 4)) * smooth((z - 4.0) / 2.0) * smooth((line["top"] - 3.0 - z) / 2.0)
    wide = np.exp(-(((x - line["gauge"] / 2) / 0.75) ** 4)) * smooth((z - 3.0) / 3.0) * smooth((line["top"] - 3.0 - z) / 3.0)
    if "seat" in line:  # nobody is pulled along under a chairlift
        return h
    return h * (1 - 0.7 * wide) - 0.045 * wide - 0.03 * rut


def engine(p):
    return Vector((p[0], -p[2], p[1]))


bpy.ops.wm.read_factory_settings(use_empty=True)
scene = bpy.context.scene


def mesh_grid(name, xs, zs, height, material):
    x, z = np.meshgrid(xs, zs)
    h = height(x, z)
    n, m = len(zs), len(xs)
    index = np.arange(n * m).reshape(n, m)
    quads = np.stack([index[:-1, :-1], index[1:, :-1], index[1:, 1:], index[:-1, 1:]], -1).reshape(-1, 4)
    mesh = bpy.data.meshes.new(name)
    mesh.vertices.add(n * m)
    mesh.vertices.foreach_set("co", np.stack([x, -z, h], -1).astype(np.float32).ravel())
    mesh.loops.add(quads.size)
    mesh.loops.foreach_set("vertex_index", quads.astype(np.int32).ravel())
    mesh.polygons.add(len(quads))
    mesh.polygons.foreach_set("loop_start", np.arange(0, quads.size, 4, dtype=np.int32))
    mesh.update(calc_edges=True)
    mesh.shade_smooth()
    mesh.materials.append(material)
    scene.collection.objects.link(bpy.data.objects.new(name, mesh))


def snow_material():
    """The library's own settled snow, as on the models: with another white under it every drift would show an outline that is not there."""
    made = bpy.data.materials.new("ground snow")
    made.use_nodes = True
    nodes, links = made.node_tree.nodes, made.node_tree.links
    s = nodes["Principled BSDF"]
    at, size = nodes.new("ShaderNodeTexCoord"), nodes.new("ShaderNodeVectorMath")
    size.operation = "SCALE"
    size.inputs[3].default_value = 1.0 / LIBRARY["SnowSettled"].repeat
    links.new(at.outputs["Object"], size.inputs[0])
    maps = MODELS.parent / "Materials" / "Library"
    for name, socket in (("Color", "Base Color"), ("ORM", None), ("Normal", None)):
        picture = nodes.new("ShaderNodeTexImage")
        picture.image = bpy.data.images.load(str(maps / f"SnowSettled{name}.png"), check_existing=True)
        links.new(size.outputs[0], picture.inputs["Vector"])
        if name == "Color":
            tint = nodes.new("ShaderNodeMix")
            tint.data_type, tint.blend_type = "RGBA", "MULTIPLY"
            tint.inputs[0].default_value, tint.inputs[7].default_value = 1.0, (*LIBRARY["SnowSettled"].color, 1)
            links.new(picture.outputs["Color"], tint.inputs[6])
            links.new(tint.outputs[2], s.inputs[socket])
            continue
        picture.image.colorspace_settings.name = "Non-Color"
        if name == "ORM":
            split = nodes.new("ShaderNodeSeparateColor")
            links.new(picture.outputs["Color"], split.inputs[0])
            links.new(split.outputs[1], s.inputs["Roughness"])
        else:
            bend = nodes.new("ShaderNodeNormalMap")
            links.new(picture.outputs["Color"], bend.inputs["Color"])
            links.new(bend.outputs["Normal"], s.inputs["Normal"])
    return made


white = snow_material()
xs = np.concatenate([np.arange(-70, -9, 0.6), np.arange(-9, 9, 0.35 if CLOSE else 0.07), np.arange(9, 70.1, 0.6)])
mesh_grid("near", xs, np.concatenate([np.arange(-60, -12, 0.6), np.arange(-12, line["top"] + 14, 0.35 if CLOSE else 0.09), np.arange(line["top"] + 14, line["top"] + 90, 0.8)]), lambda x, z: level(x, z) + relief(x, z), white)


def mountains(x, z):
    r = np.hypot(x, z - 40)
    ridge = sum(a * (1 - np.abs(noise(x / s + 11, z / s - 7, k))) for k, (s, a) in enumerate(((620, 1.0), (260, 0.45), (110, 0.20), (45, 0.09), (19, 0.04))))
    return -9.0 + profile(np.clip(z, -60, 180)) * np.exp(-((x / 260) ** 2)) + 330 * np.clip(ridge - 0.62, 0, None) * smooth((r - 170) / 900)


rock = snow_material()
nodes, links = rock.node_tree.nodes, rock.node_tree.links
steep, ramp, geo = nodes.new("ShaderNodeSeparateXYZ"), nodes.new("ShaderNodeValToRGB"), nodes.new("ShaderNodeNewGeometry")
ramp.color_ramp.elements[0].position, ramp.color_ramp.elements[1].position = 0.70, 0.80
ramp.color_ramp.elements[0].color, ramp.color_ramp.elements[1].color = (0.30, 0.34, 0.41, 1), (0.80, 0.84, 0.90, 1)
links.new(geo.outputs["Normal"], steep.inputs[0])
links.new(steep.outputs["Z"], ramp.inputs[0])
links.new(ramp.outputs[0], nodes["Principled BSDF"].inputs["Base Color"])  # far away the tile would show: plain colours
mesh_grid("far", np.arange(-1700, 1701, 9.0), np.arange(-1700, 1701, 9.0), lambda x, z: np.where((np.abs(x) < 60) & (z > -50) & (z < line["top"] + 80), -30.0, mountains(x, z)), rock)


loaded = {}


def model(path):
    """A model's meshes, joined into (mesh, matrix) pairs in Blender's space; loaded once."""
    if path not in loaded:
        before = set(bpy.data.objects)
        bpy.ops.import_scene.gltf(filepath=str(path))
        new = [o for o in bpy.data.objects if o not in before]
        loaded[path] = [(o.data, o.matrix_world.copy()) for o in new if o.type == "MESH"]
        for o in new:
            bpy.data.objects.remove(o)
    return loaded[path]


def put(path, place, meshes=None):
    for mesh, own in meshes or model(path):
        thing = bpy.data.objects.new(mesh.name, mesh)
        scene.collection.objects.link(thing)
        thing.matrix_world = place @ own


def stretched(path, more):
    """A tower's meshes made `more` metres taller, as the lift tool does it: only what lies between its foot and its head gets longer."""
    out, foot, head = [], 0.9, line["up"] - 1.7
    for mesh, own in model(path):
        twin = mesh.copy()
        points = np.empty(len(twin.vertices) * 3, np.float32)
        twin.vertices.foreach_get("co", points)
        points = points.reshape(-1, 3)
        turn = np.array(own.to_3x3())
        up = points @ turn.T[:, 2]
        points += (np.clip((up - foot) / (head - foot), 0, 1) * more)[:, None] * np.linalg.inv(turn)[:, 2]
        twin.vertices.foreach_set("co", points.ravel())
        twin.update()
        out.append((twin, own))
    return out


def at(x, y, z, yaw=0.0):
    return Matrix.Translation(engine((x, y, z))) @ Matrix.Rotation(yaw, 4, "Z")


folder, name = MODELS / line["folder"], job["lift"]
base = {"valley": (0.0, float(profile(0)), 0.0), "top": (0.0, float(profile(line["top"])), line["top"])}
if not CLOSE:
    put(folder / f"{name}ValleyStation{SNOW}.gltf", at(*base["valley"]))
    put(folder / f"{name}TopStation{SNOW}.gltf", at(*base["top"]))
for k, z in enumerate(line["towers"]):
    base[f"tower{k}"] = (0.0, float(profile(z)), z)
    made = folder / f"{name}Tower{SNOW}.gltf"
    put(made, at(*base[f"tower{k}"]), stretched(made, line["heights"][k] - line["up"]) if "heights" in line else None)

# --- the ropes ---------------------------------------------------------------------------------
R, half = line["gauge"] / 2, line["gauge"] / 2


def on_fall(z, up=0.0):
    a = line["tilt"]
    return base["valley"][1] + line["valley"] + up * math.cos(a) - z * math.sin(a), up * math.sin(a) + z * math.cos(a)


def side_path(kind):
    """(z, y) from the valley wheel to the top wheel on one side: round the station's pulley, over the towers, with a little slack in each span."""
    where, r = line["pulleys"][kind]
    points = [on_fall(0.0)[::-1], on_fall(where)[::-1]]
    cy, cz = on_fall(where, r)
    tall = line.get("heights", [line[kind]] * len(line["towers"]))
    tops = [(z, base[f"tower{k}"][1] + tall[k]) for k, z in enumerate(line["towers"])] + [(line["top"] - before, base["top"][1] + line["summit"]) for before in (line.get("level", 0.0), 0.0)[0 if "level" in line else 1:]]
    a = -line["tilt"]  # the rope's direction while it lies round the pulley's lower side
    while a < math.atan2(tops[0][1] - points[-1][1], tops[0][0] - points[-1][0]):
        a += 0.05
        points.append((cz + r * math.sin(a), cy - r * math.cos(a)))
    for z, y in tops:
        z0, y0 = points[-1]
        n = max(6, int((z - z0) / 1.0))
        slack = 0.0045 * (z - z0) ** 2 / 8
        points += [(z0 + (z - z0) * t, y0 + (y - y0) * t - slack * 4 * t * (1 - t)) for t in (np.arange(1, n + 1) / n)]
    return np.array(points)


paths = {kind: side_path(kind) for kind in ("up", "back")}


def rope_at(kind, z):
    p = paths[kind]
    return float(np.interp(z, p[:, 0], p[:, 1]))


a = line["tilt"]
wheel = [(R * math.cos(t), *(lambda q: q)(on_fall(-R * math.sin(t)))) for t in np.linspace(0, math.pi, 40)]
top_wheel = [(R * math.cos(t), base["top"][1] + line["summit"], line["top"] + R * math.sin(t)) for t in np.linspace(math.pi, 0, 40)]
loop = [(half, y, z) for z, y in paths["up"][::-1]] + wheel + [(-half, y, z) for z, y in paths["back"]] + top_wheel
curve = bpy.data.curves.new("rope", "CURVE")
curve.dimensions, curve.bevel_depth, curve.bevel_resolution = "3D", line.get("rope", 0.0105), 3
spline = curve.splines.new("POLY")
spline.points.add(len(loop) - 1)
for point, p in zip(spline.points, loop):
    point.co = (*engine(p), 1)
steel = bpy.data.materials.new("rope steel")
steel.use_nodes = True
steel.node_tree.nodes["Principled BSDF"].inputs["Base Color"].default_value = (0.055, 0.055, 0.06, 1)
steel.node_tree.nodes["Principled BSDF"].inputs["Metallic"].default_value = 0.6
steel.node_tree.nodes["Principled BSDF"].inputs["Roughness"].default_value = 0.45
curve.materials.append(steel)
scene.collection.objects.link(bpy.data.objects.new("rope", curve))


# --- carriers and riders -----------------------------------------------------------------------
def longer(metres):
    out = []
    for mesh, own in model(folder / line["carrier"]):
        twin = mesh.copy()
        points = np.empty(len(twin.vertices) * 3, np.float32)
        twin.vertices.foreach_get("co", points)
        points = points.reshape(-1, 3)
        up = np.array(own.to_3x3())[2, 2]
        height = points[:, 2] * up
        points[height < -line["cut"], 2] -= metres / up
        twin.vertices.foreach_set("co", points.ravel())
        twin.update()
        out.append((twin, own))
    return out


for z in line["empty"]:
    put(folder / line.get("open", line["carrier"]), at(-half, rope_at("back", z), z, 0.0))
people = [("LodenRust", 0.2), ("GarnetIvory", 0.5), ("LodenSand", 0.8), ("SlateGrey", 0.3), ("LodenGentian", 0.6)]
known = {p.name[: -len("LOD0.gltf")] for p in (MODELS / "People").glob("*LOD0.gltf")}
people = [(n if n in known else sorted(known)[k * 3 % len(known)], t) for k, (n, t) in enumerate(people)]


def swing(rig, bone, joint, towards):
    """Turns a bone about its own head, by the shortest way, until `joint` (a bone further down) lies in the direction of the point `towards`."""
    head = rig.matrix_world @ rig.pose.bones[bone].head
    turn = (rig.matrix_world @ rig.pose.bones[joint].head - head).rotation_difference(towards - head).to_matrix().to_4x4()
    move(rig, bone, Matrix.Translation(head) @ turn @ Matrix.Translation(-head))


def move(rig, bone, change):
    rig.pose.bones[bone].matrix = rig.matrix_world.inverted() @ change @ rig.matrix_world @ rig.pose.bones[bone].matrix
    bpy.context.view_layer.update()


def reach_for(rig, upper, lower, end, target, bend):
    """Two bones, shoulder or hip to hand or foot: the middle joint moves to the side of `bend`."""
    a, m, e = (rig.matrix_world @ rig.pose.bones[n].head for n in (upper, lower, end))
    one, two, far = (m - a).length, (e - m).length, target - a
    d = min(far.length, (one + two) * 0.999)
    along = (one * one - two * two + d * d) / (2 * d)
    side = (bend - far.normalized() * bend.dot(far.normalized())).normalized()
    swing(rig, upper, lower, a + far.normalized() * along + side * math.sqrt(max(0.0, one * one - along * along)))
    swing(rig, lower, end, a + far.normalized() * d)


def shaft_of(rig, body, bone):
    """The ski pole's direction, grip to tip, in the frame of its bone as it stands now."""
    group = body.vertex_groups[bone].index
    points = [v.co.copy() for v in body.data.vertices if any(g.group == group and g.weight > 0.9 for g in v.groups)]
    rest = rig.data.bones[bone].matrix_local.inverted()
    return max((rest @ body.matrix_local @ p for p in points), key=lambda p: p.length).normalized()


def ride_platter(rig, body, foot, seat, tube):
    """The still pose of a guest pulled by a platter (README of the lift: Riding). Skis apart and parallel, knees soft, the body upright; the tube comes
    down in front, passes between the thighs, and the disc lies behind, against the seat. The right hand holds the tube, the left both ski poles.

    `foot` is the ground between the feet, `seat` the disc's middle, `tube` a function: height above the ground -> the point of the tube there."""
    up, on = Vector((0, 0, 1)), Vector((0, -1, 0))
    left = Vector((1, 0, 0))
    skis = {side: rig.matrix_world @ rig.pose.bones[f"{side}Foot"].matrix for side in ("Left", "Right")}
    hips = rig.matrix_world @ rig.pose.bones["Hips"].head
    move(rig, "Hips", Matrix.Translation(foot + up * 0.925 - on * 0.045 - hips))
    here = lambda n: rig.matrix_world @ rig.pose.bones[n].head  # noqa: E731
    swing(rig, "Hips", "Spine", here("Hips") + up - on * 0.10)
    swing(rig, "Spine", "Chest", here("Spine") + up - on * 0.06)
    swing(rig, "Chest", "Neck", here("Chest") + up + on * 0.02)
    swing(rig, "Neck", "Head", here("Neck") + up + on * 0.10)
    for side, sx, ahead in (("Left", 1, 0.04), ("Right", -1, -0.04)):
        ankle = skis[side].copy()
        ankle.translation += left * (foot.x + sx * 0.165 - ankle.translation.x) + (rig.matrix_world.to_3x3() @ on) * (0.02 + ahead + (ankle.translation - foot).dot(-on))
        reach_for(rig, f"{side}UpLeg", f"{side}Leg", f"{side}Foot", ankle.translation, on + left * sx * 0.25)
        rig.pose.bones[f"{side}Foot"].matrix = rig.matrix_world.inverted() @ ankle
        bpy.context.view_layer.update()
    # The right fist closes round the tube: its hollow is where the ski pole was.
    way = (tube(1.17) - tube(1.33)).normalized()
    hold = tube(1.25)
    shaft = {side: shaft_of(rig, body, f"{side}Pole") for side in ("Left", "Right")}
    for _ in range(6):
        reach_for(rig, "RightArm", "RightForeArm", "RightHand", hold - (here("RightPole") - here("RightHand")), -up - left * 0.7 - on * 0.2)
        now = (rig.matrix_world @ rig.pose.bones["RightPole"].matrix).to_3x3() @ shaft["Right"]
        about = here("RightPole")
        move(rig, "RightHand", Matrix.Translation(about) @ now.rotation_difference(way).to_matrix().to_4x4() @ Matrix.Translation(-about))
    hand = foot + up * 0.98 + left * 0.30 + on * 0.22
    for _ in range(4):
        reach_for(rig, "LeftArm", "LeftForeArm", "LeftHand", hand, -up * 0.6 - on + left * 0.5)
        now, about = (rig.matrix_world @ rig.pose.bones["LeftPole"].matrix).to_3x3() @ shaft["Left"], here("LeftPole")
        want = (-up * 0.80 - on * 0.60 + left * 0.10).normalized()
        move(rig, "LeftHand", Matrix.Translation(about) @ now.rotation_difference(want).to_matrix().to_4x4() @ Matrix.Translation(-about))
    twin = rig.matrix_world @ rig.pose.bones["LeftPole"].matrix
    twin = Matrix.Translation(left * 0.022 + up * 0.03) @ twin @ shaft["Right"].rotation_difference(shaft["Left"]).to_matrix().to_4x4()
    rig.pose.bones["RightPole"].matrix = rig.matrix_world.inverted() @ twin
    bpy.context.view_layer.update()


pictures = {}


def share_pictures():
    """Every import loads its pictures anew: thirty guests took 11 GB. One copy of each file is enough."""
    for image in list(bpy.data.images):
        first = pictures.setdefault(bpy.path.abspath(image.filepath), image) if image.filepath else image
        if first is not image:
            image.user_remap(first)
            bpy.data.images.remove(image)


def sitting(who, place, x):
    """A guest on a chair at `place`, on the seat `x` metres from its middle: the game's own clip, its hips set on the seat."""
    before, actions = set(bpy.data.objects), set(bpy.data.actions)
    bpy.ops.import_scene.gltf(filepath=str(MODELS / "People" / f"{who}LOD0.gltf"))
    new = [o for o in bpy.data.objects if o not in before]
    rig = next(o for o in new if o.type == "ARMATURE")
    body = next(o for o in new if o.type == "MESH" and not o.name.startswith("Icosphere"))
    action = next(q for q in bpy.data.actions if q not in actions and q.name.split("_")[0].split(".")[0] == "Chair")
    rig.animation_data_clear()
    rig.animation_data_create().action = action
    if getattr(action, "slots", None):
        rig.animation_data.action_slot = action.slots[0]
    scene.frame_set(int(action.frame_range[0] + (hash_of(who, x) % 100) / 100 * (action.frame_range[1] - action.frame_range[0])))
    bpy.context.view_layer.update()
    hips = rig.matrix_world @ rig.pose.bones["Hips"].head
    shape = bpy.data.meshes.new_from_object(body.evaluated_get(bpy.context.evaluated_depsgraph_get()))
    own = body.matrix_world.copy()
    for o in new:
        bpy.data.objects.remove(o)
    share_pictures()
    seat, deep = line["seat"]
    # Guests look the way the chair travels, -Z in its frame; their own model looks to +Z.
    put(None, place @ Matrix.Translation(engine((x, seat + 0.13, deep))) @ Matrix.Rotation(math.pi, 4, "Z") @ Matrix.Translation(-hips), [(shape, own)])


def hash_of(who, x):
    return sum(ord(c) * (k + 7) for k, c in enumerate(who)) + round(x * 100)


if "seat" in line:
    crowd = [n for n in sorted(known) if not n.startswith("Attendant")]
    turn = 0
    places = [(half, z, math.pi) for z in line["riders"]]
    # In the stations: chairs on the chain 6 m apart, and one on each row of tyres. Those past the boarding place carry guests.
    for end, sign in () if CLOSE else (("valley", 1), ("top", -1)):
        origin, high = base[end], line["valley"] if end == "valley" else line["summit"]
        yaw = 0.0 if sign > 0 else math.pi
        for x, z, turned, full in ((-half, 9.5, 0.0, False), (-half, 2.6, 0.0, False), (-half * math.sin(0.35), -half * math.cos(0.35), math.pi / 2 - 0.35, False), (half, 1.0, math.pi, sign < 0), (half, 7.0, math.pi, sign > 0), (half, 13.5, math.pi, sign > 0)):
            full = full if sign > 0 else x < 0 and z > 2.0  # at the top the full chairs come in on the other side of the turned station
            place = at(sign * x, origin[1] + high, origin[2] + sign * z, turned + yaw)
            put(folder / (line["carrier"] if full and z > 8 else line["open"]), place)
            for seat in line["places"] if full and job.get("people", True) else []:
                sitting(crowd[turn * 5 % len(crowd)], place, seat)
                turn += 1
    for k, (x, z, yaw) in enumerate(places):
        base[f"chair{k}"] = (x, rope_at("up", z), z)
        place = at(x, rope_at("up", z), z, yaw)
        put(folder / line["carrier"], place)
        for seat in line["places"][: 4 if turn % 3 or job.get("full") else 2] if job.get("people", True) else []:
            sitting(crowd[turn * 5 % len(crowd)], place, seat)
            turn += 1

for k, ((who, _), z) in enumerate(zip(people, line["riders"] if job.get("people", True) and "disc" in line else [])):
    foot = float(level(half, z)) - 0.045
    base[f"rider{k}"] = (half + line["out"], foot, z)
    # The pole hangs from the rope well ahead of the rider; its rod grows until the disc lies behind the seat.
    seat, ahead = (foot + 0.735, z - 0.150), 2.35
    grip = (rope_at("up", z + ahead), z + ahead)
    down, behind = line["disc"]
    far = math.hypot(grip[0] - seat[0], grip[1] - seat[1])
    long = math.sqrt(far * far - behind * behind)
    lean = math.atan2(grip[1] - seat[1], grip[0] - seat[0]) - math.atan2(behind, long)
    put(None, at(half, grip[0], grip[1], math.pi) @ Matrix.Rotation(-lean, 4, "X"), longer(max(0.0, long - down)))

    def tube(high, foot=foot, grip=grip, lean=lean, long=long):
        s, c = (grip[0] - foot - high) / math.cos(lean), 0.0
        for _ in range(4):  # the tube bends forward above the disc: `curve` is how far, at a distance above the disc's middle
            c = float(np.interp(long - s, *zip(*line["curve"])))
            s = (grip[0] - foot - high + c * math.sin(lean)) / math.cos(lean)
        return engine((half + line["out"], foot + high, grip[1] - s * math.sin(lean) + c * math.cos(lean)))

    before, actions = set(bpy.data.objects), set(bpy.data.actions)
    bpy.ops.import_scene.gltf(filepath=str(MODELS / "People" / f"{who}LOD0.gltf"))
    new = [o for o in bpy.data.objects if o not in before]
    rig = next(o for o in new if o.type == "ARMATURE")
    body = next(o for o in new if o.type == "MESH" and not o.name.startswith("Icosphere"))
    action = next(q for q in bpy.data.actions if q not in actions and q.name.split("_")[0].split(".")[0] == "Straight")
    rig.animation_data_clear()
    rig.animation_data_create().action = action
    if getattr(action, "slots", None):
        rig.animation_data.action_slot = action.slots[0]
    scene.frame_set(0)
    held = {bone.name: bone.matrix_basis.copy() for bone in rig.pose.bones}
    rig.animation_data_clear()
    for name_, basis in held.items():
        rig.pose.bones[name_].matrix_basis = basis
    slope = math.atan(float(level(half, z + 0.8) - level(half, z - 0.8)) / 1.6)
    rig.matrix_world = at(half + line["out"], foot, z) @ Matrix.Rotation(slope, 4, "X").inverted()
    bpy.context.view_layer.update()
    ride_platter(rig, body, engine((half + line["out"], foot, z)), engine((half + line["out"], *seat)), tube)
    graph = bpy.context.evaluated_depsgraph_get()
    shapes = [(bpy.data.meshes.new_from_object(body.evaluated_get(graph)), body.matrix_world.copy())]
    for o in new:
        bpy.data.objects.remove(o)
    put(None, Matrix.Identity(4), shapes)

# --- trees ---------------------------------------------------------------------------------------
rng = random.Random(7)
kinds = [MODELS / "Conifers" / "Spruce" / f"{n}.gltf" for n in ("SpruceEdge", "SpruceStand", "SpruceYoung")]
for _ in range(job.get("trees", 60)):
    x, z = rng.choice((-1, 1)) * (13 + 45 * rng.random() ** 0.8), rng.uniform(-25, line["top"] + 40)
    path = rng.choice(kinds)
    size = rng.uniform(9, 19) if "Young" not in path.name else rng.uniform(3, 6)
    put(path, at(x, float(level(x, z)) - 0.2, z, rng.uniform(0, math.tau)) @ Matrix.Scale(size, 4))
if SNOW:  # what lies on the branches: the sides that look up turn white
    for material in {m for p in kinds for mesh, _ in loaded.get(p, ()) for m in mesh.materials}:
        nodes, links = material.node_tree.nodes, material.node_tree.links
        s = next(n for n in nodes if n.type == "BSDF_PRINCIPLED")
        geo, cut, mix, spots = nodes.new("ShaderNodeNewGeometry"), nodes.new("ShaderNodeMapRange"), nodes.new("ShaderNodeMix"), nodes.new("ShaderNodeTexNoise")
        up, both = nodes.new("ShaderNodeSeparateXYZ"), nodes.new("ShaderNodeMath")
        spots.inputs["Scale"].default_value = 0.9
        links.new(geo.outputs["Position"], spots.inputs["Vector"])
        links.new(geo.outputs["Normal"], up.inputs[0])
        both.operation = "MULTIPLY_ADD"
        both.inputs[1].default_value = 0.9
        links.new(up.outputs["Z"], both.inputs[0])
        links.new(spots.outputs["Fac"], both.inputs[2])
        cut.inputs["From Min"].default_value, cut.inputs["From Max"].default_value = 0.62, 0.95
        links.new(both.outputs[0], cut.inputs["Value"])
        mix.data_type = "RGBA"
        mix.inputs[7].default_value = (0.86, 0.89, 0.93, 1)
        if s.inputs["Base Color"].links:
            links.new(s.inputs["Base Color"].links[0].from_socket, mix.inputs[6])
        links.new(cut.outputs[0], mix.inputs[0])
        links.new(mix.outputs[2], s.inputs["Base Color"])

# --- light, camera -------------------------------------------------------------------------------
world = bpy.data.worlds.new("sky")
scene.world = world
world.use_nodes = True
sky = world.node_tree.nodes.new("ShaderNodeTexSky")
sky.sun_disc, sky.altitude = False, 1400
world.node_tree.links.new(sky.outputs["Color"], world.node_tree.nodes["Background"].inputs["Color"])
world.node_tree.nodes["Background"].inputs["Strength"].default_value = 0.10
sun = bpy.data.objects.new("sun", bpy.data.lights.new("sun", "SUN"))
scene.collection.objects.link(sun)
sun.data.energy, sun.data.angle, sun.data.color = 4.2, math.radians(0.8), (1.0, 0.94, 0.86)
camera = bpy.data.objects.new("camera", bpy.data.cameras.new("camera"))
scene.collection.objects.link(camera)
scene.camera = camera
camera.data.sensor_fit, camera.data.clip_start, camera.data.clip_end = "VERTICAL", 0.05, 5000
scene.render.engine = "CYCLES"
c = scene.cycles
c.device, c.samples, c.use_denoising, c.denoiser, c.max_bounces, c.transparent_max_bounces = "CPU", job.get("samples", 48), True, "OPENIMAGEDENOISE", 5, 24
scene.render.use_persistent_data = True
scene.view_settings.view_transform, scene.view_settings.look = "AgX", "AgX - Medium High Contrast"
out = Path(job["out"])
out.mkdir(parents=True, exist_ok=True)
for shot in SHOTS:
    scene.render.resolution_x, scene.render.resolution_y = shot.get("size", job.get("size", [1600, 1000]))
    elevation, azimuth = shot.get("sun", job.get("sun", [32, -40]))
    sky.sun_elevation, sky.sun_rotation = math.radians(elevation), math.radians(azimuth + 180)
    sun.rotation_euler = (math.radians(90 - elevation), 0, math.radians(azimuth))
    origin = base[shot.get("from", "valley")]
    eye, target = (engine([p + o for p, o in zip(shot[k], origin)]) for k in ("eye", "target"))
    camera.location = eye
    camera.rotation_euler = (target - eye).to_track_quat("-Z", "Y").to_euler()
    camera.data.angle_y = math.radians(shot.get("fov", 35))
    scene.render.filepath = str(out / f"{shot['name']}.png")
    bpy.ops.render.render(write_still=True)
