"""Pictures of KESTREL's people in Blender: any body in any clip (#1748).

    blender -b --factory-startup --offline-mode -t 4 --python preview_people.py -- job.json

job: {"out": folder, "samples": 32, "res": [960, 540], "threads": 4, "gpu": false, "sun": [elevation, azimuth],
      "hdri": a photographed sky (file), "hdri_yaw": degrees, "sunlight": 0 with a sky that has its own sun, "exposure": 0,
      "tracks": [[x, z, yaw], ...] ski tracks ending under a skier, "ground": 24 metres of modelled snow,
      "people": [{"file": gltf, "clip": "Queue", "time": 0.2, "at": [x, y, z], "yaw": degrees,
                  "copies": [[x, y, z, yaw], ...]}],      copies replace the one at "at": a crowd costs one figure's memory
      "shots": [{"name": ..., "eye": [x, y, z], "target": [x, y, z], "fov": 30}]}       engine space, metres, +Y up

The light is a low winter sun over snow. The engine's own captures are the evidence; this is the artist's loop.
"""

import json
import math
import sys
import warnings
from pathlib import Path

import bpy
import numpy as np
from mathutils import Matrix, Vector

warnings.filterwarnings("ignore")
job = json.loads(Path(sys.argv[sys.argv.index("--") + 1]).read_text(encoding="utf-8"))
OUT = Path(job["out"])
OUT.mkdir(parents=True, exist_ok=True)


def to_blender(p):
    return Vector((p[0], -p[2], p[1]))


bpy.ops.wm.read_factory_settings(use_empty=True)
scene = bpy.context.scene
scene.render.fps = 24
posed = {}
for person in job["people"]:
    before = set(bpy.data.objects)
    bpy.ops.import_scene.gltf(filepath=person["file"])
    new = [o for o in bpy.data.objects if o not in before]
    rig = next(o for o in new if o.type == "ARMATURE")
    clip = person.get("clip")
    rig.animation_data_clear()
    if clip:
        action = next(a for a in bpy.data.actions if a.name.split("_")[0].split(".")[0] == clip and a not in posed.values())
        rig.animation_data_create()
        rig.animation_data.action = action
        if hasattr(action, "slots") and action.slots:
            rig.animation_data.action_slot = action.slots[0]
        posed[rig.name] = action
        start = action.frame_range[0]
        scene.frame_set(int(start + person.get("time", 0.0) * 24))
        bpy.context.view_layer.update()
        frozen = {b.name: b.matrix.copy() for b in rig.pose.bones}
        rig.animation_data_clear()
        for b in rig.pose.bones:  # parents first: the list is in hierarchy order
            b.matrix = frozen[b.name]
            bpy.context.view_layer.update()
    for material in {m for o in new if o.type == "MESH" for m in o.data.materials if m and m.name.split(".")[0] == "Hair"}:
        # The crowd casts no shadow for a cut-out material; the picture should not show one either.
        nodes, links = material.node_tree.nodes, material.node_tree.links
        out = next(n for n in nodes if n.type == "OUTPUT_MATERIAL")
        shown = out.inputs["Surface"].links[0].from_socket
        path, clear, mix = nodes.new("ShaderNodeLightPath"), nodes.new("ShaderNodeBsdfTransparent"), nodes.new("ShaderNodeMixShader")
        links.new(path.outputs["Is Shadow Ray"], mix.inputs[0])
        links.new(shown, mix.inputs[1])
        links.new(clear.outputs[0], mix.inputs[2])
        links.new(mix.outputs[0], out.inputs["Surface"])
    root = [o for o in new if o.parent is None]
    for o in root:
        o.rotation_mode = "XYZ"
        o.location = to_blender(person.get("at", (0, 0, 0)))
        o.rotation_euler = (0, 0, math.radians(person.get("yaw", 0)))
    for o in new:  # the importer's bone shapes
        if o.type == "MESH" and o.name.startswith("Icosphere"):
            o.hide_render = True

    if "copies" in person:
        bpy.context.view_layer.update()
        graph = bpy.context.evaluated_depsgraph_get()
        shapes = [(bpy.data.meshes.new_from_object(o.evaluated_get(graph)), o.matrix_world.copy()) for o in new if o.type == "MESH" and not o.hide_render]
        for o in new:
            o.hide_render = True
        for x, y, z, yaw in person["copies"]:
            place = Matrix.Translation(to_blender((x, y, z))) @ Matrix.Rotation(math.radians(yaw), 4, "Z")
            for mesh, own in shapes:
                twin = bpy.data.objects.new("copy", mesh)
                scene.collection.objects.link(twin)
                twin.matrix_world = place @ own



def snow_height(x: np.ndarray, y: np.ndarray) -> np.ndarray:
    """Wind-laid snow with the tracks the skiers have made: engine x and z in metres."""

    def smooth(cell, seed):
        gx, gy = np.floor(x / cell), np.floor(y / cell)
        fx, fy = x / cell - gx, y / cell - gy
        fx, fy = fx * fx * (3 - 2 * fx), fy * fy * (3 - 2 * fy)

        def h(a, b):
            v = np.sin(a * 127.1 + b * 311.7 + seed * 74.7) * 43758.5453
            return (v - np.floor(v)) * 2 - 1

        return (h(gx, gy) * (1 - fx) + h(gx + 1, gy) * fx) * (1 - fy) + (h(gx, gy + 1) * (1 - fx) + h(gx + 1, gy + 1) * fx) * fy

    z = 0.030 * smooth(2.7, 1) + 0.011 * smooth(0.71, 2) + 0.0035 * smooth(0.19, 3) + 0.0014 * smooth(0.055, 4)
    for tx, tz, yaw in job.get("tracks", []):
        c, s = math.cos(math.radians(yaw)), math.sin(math.radians(yaw))
        across, along = (x - tx) * c - (y - tz) * s, (x - tx) * s + (y - tz) * c
        for ski in (-0.135, 0.135):
            d = np.abs(across - ski - 0.012 * np.sin(along * 0.9))
            behind = np.clip((0.95 - along) / 0.25, 0, 1)
            groove = np.clip(1 - (d / 0.044) ** 6, 0, 1)
            lip = np.exp(-(((d - 0.062) / 0.018) ** 2))
            z = z * (1 - behind * groove * 0.8) + behind * (0.011 * lip * (1 + 0.5 * smooth(0.06, 7)) - 0.020 * groove)
    return z


def ground(size: float, step: float, name: str):
    n = int(size / step) + 1
    a = np.linspace(-size / 2, size / 2, n)
    x, z = np.meshgrid(a, a)
    hole = size > 100
    h = snow_height(x, z) * (0.6 if hole else 1.0) - (0.05 if hole else 0.0) - np.where(hole & (np.abs(x) < 9) & (np.abs(z) < 9), 0.6, 0.0)
    if not hole:  # settles into the far ground at its edge
        rim = np.clip((np.maximum(np.abs(x), np.abs(z)) - size / 2 + 1.5) / 1.5, 0, 1)
        h = h - 0.10 * rim
    index = np.arange(n * n).reshape(n, n)
    quads = np.stack([index[:-1, :-1], index[1:, :-1], index[1:, 1:], index[:-1, 1:]], -1).reshape(-1, 4)
    mesh = bpy.data.meshes.new(name)
    mesh.vertices.add(n * n)
    mesh.vertices.foreach_set("co", np.stack([x, -z, h], -1).astype(np.float32).ravel())
    mesh.loops.add(quads.size)
    mesh.loops.foreach_set("vertex_index", quads.astype(np.int32).ravel())
    mesh.polygons.add(len(quads))
    mesh.polygons.foreach_set("loop_start", np.arange(0, quads.size, 4, dtype=np.int32))
    mesh.update(calc_edges=True)
    mesh.shade_smooth()
    mesh.materials.append(snow)
    scene.collection.objects.link(bpy.data.objects.new(name, mesh))


snow = bpy.data.materials.new("snow")
snow.use_nodes = True
nodes, links = snow.node_tree.nodes, snow.node_tree.links
bsdf = nodes["Principled BSDF"]
bsdf.inputs["Base Color"].default_value = (0.86, 0.885, 0.915, 1)
bsdf.inputs["Roughness"].default_value = 0.55
bsdf.inputs["Subsurface Weight"].default_value = 0.35
bsdf.inputs["Subsurface Radius"].default_value = (0.06, 0.08, 0.11)
bsdf.inputs["Subsurface Scale"].default_value = 0.25
where = nodes.new("ShaderNodeTexCoord")
grain, coarse, bump = nodes.new("ShaderNodeTexNoise"), nodes.new("ShaderNodeTexNoise"), nodes.new("ShaderNodeBump")
grain.inputs["Scale"].default_value, grain.inputs["Detail"].default_value = 420, 2
coarse.inputs["Scale"].default_value, coarse.inputs["Detail"].default_value = 60, 4
both = nodes.new("ShaderNodeMath")
both.operation = "ADD"
bump.inputs["Strength"].default_value, bump.inputs["Distance"].default_value = 0.55, 0.0022
for noise in (grain, coarse):
    links.new(where.outputs["Object"], noise.inputs["Vector"])
links.new(grain.outputs["Fac"], both.inputs[0])
links.new(coarse.outputs["Fac"], both.inputs[1])
links.new(both.outputs["Value"], bump.inputs["Height"])
links.new(bump.outputs["Normal"], bsdf.inputs["Normal"])
field = job.get("ground", 24)
ground(field, (0.02 if job.get("tracks") else 0.08) * field / 24, "near")
ground(900, 3.0, "far")

elevation, azimuth = job.get("sun", (30, -40))
world = bpy.data.worlds.new("sky")
scene.world = world
world.use_nodes = True
tree = world.node_tree
if job.get("hdri"):  # a photographed sky lights the picture, as measured
    picture = tree.nodes.new("ShaderNodeTexEnvironment")
    picture.image = bpy.data.images.load(job["hdri"])
    turn, at = tree.nodes.new("ShaderNodeMapping"), tree.nodes.new("ShaderNodeTexCoord")
    turn.inputs["Rotation"].default_value = (0, 0, math.radians(job.get("hdri_yaw", 0)))
    tree.links.new(at.outputs["Generated"], turn.inputs["Vector"])
    tree.links.new(turn.outputs["Vector"], picture.inputs["Vector"])
    tree.links.new(picture.outputs["Color"], tree.nodes["Background"].inputs["Color"])
    tree.nodes["Background"].inputs["Strength"].default_value = job.get("sky", 1.0)
else:
    sky = tree.nodes.new("ShaderNodeTexSky")
    sky.sun_disc = False
    sky.sun_elevation, sky.sun_rotation, sky.altitude = math.radians(elevation), math.radians(azimuth + 180), 1200
    tree.links.new(sky.outputs["Color"], tree.nodes["Background"].inputs["Color"])
    tree.nodes["Background"].inputs["Strength"].default_value = job.get("sky", 0.11)
if job.get("sunlight", 4.0) > 0:
    bpy.ops.object.light_add(type="SUN", rotation=(math.radians(90 - elevation), 0, math.radians(azimuth)))
    sun = bpy.context.object.data
    sun.energy, sun.angle, sun.color = job.get("sunlight", 4.0), math.radians(1.0), job.get("sun_color", (1.0, 0.94, 0.85))

camera = bpy.data.objects.new("camera", bpy.data.cameras.new("camera"))
scene.collection.objects.link(camera)
scene.camera = camera
camera.data.sensor_fit, camera.data.clip_start = "VERTICAL", 0.02
scene.render.engine = "CYCLES"
c = scene.cycles
c.device, c.samples, c.use_denoising, c.max_bounces, c.use_adaptive_sampling = "CPU", job.get("samples", 32), True, 4, True
c.transparent_max_bounces = 64  # strips of hair lie many deep; past the limit Cycles draws black
if job.get("gpu"):  # claim the card first (docs/process/task-loop.md, 2c)
    settings = bpy.context.preferences.addons["cycles"].preferences
    settings.compute_device_type = "OPTIX"
    settings.get_devices()
    for device in settings.devices:
        device.use = device.type == "OPTIX"
    c.device = "GPU"
scene.render.threads_mode, scene.render.threads = "FIXED", job.get("threads", 4)
scene.render.use_persistent_data = True
scene.render.resolution_x, scene.render.resolution_y = job.get("res", (960, 540))
scene.view_settings.view_transform, scene.view_settings.look = "AgX", "AgX - Medium High Contrast"
scene.view_settings.exposure = job.get("exposure", 0.0)
for shot in job["shots"]:
    camera.data.dof.use_dof = "focus" in shot
    if "focus" in shot:
        camera.data.dof.focus_distance, camera.data.dof.aperture_fstop = shot["focus"], shot.get("fstop", 4.0)
    eye, target = to_blender(shot["eye"]), to_blender(shot["target"])
    camera.location = eye
    camera.rotation_euler = (target - eye).to_track_quat("-Z", "Y").to_euler()
    camera.data.angle_y = math.radians(shot.get("fov", 30))
    scene.render.filepath = str(OUT / f"{shot['name']}.png")
    bpy.ops.render.render(write_still=True)
    print("shot", scene.render.filepath, flush=True)
