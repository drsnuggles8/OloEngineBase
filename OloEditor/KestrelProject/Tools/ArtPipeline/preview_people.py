"""Pictures of KESTREL's people in Blender, on the processor only: any body in any clip (#1748).

    blender -b --factory-startup --offline-mode -t 4 --python preview_people.py -- job.json

job: {"out": folder, "samples": 32, "res": [960, 540], "threads": 4, "sun": [elevation, azimuth],
      "people": [{"file": gltf, "clip": "Queue", "time": 0.2, "at": [x, y, z], "yaw": degrees}],
      "shots": [{"name": ..., "eye": [x, y, z], "target": [x, y, z], "fov": 30}]}       engine space, metres, +Y up

The light is a low winter sun over snow. The engine's own captures are the evidence; this is the artist's loop.
"""

import json
import math
import sys
import warnings
from pathlib import Path

import bpy
from mathutils import Vector

warnings.filterwarnings("ignore")
job = json.loads(Path(sys.argv[sys.argv.index("--") + 1]).read_text(encoding="utf-8"))
OUT = Path(job["out"])
OUT.mkdir(parents=True, exist_ok=True)
LIBRARY = Path(__file__).resolve().parents[2] / "Assets" / "Materials" / "Library"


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
    root = [o for o in new if o.parent is None]
    for o in root:
        o.rotation_mode = "XYZ"
        o.location = to_blender(person.get("at", (0, 0, 0)))
        o.rotation_euler = (0, 0, math.radians(person.get("yaw", 0)))
    for o in new:  # the importer's bone shapes
        if o.type == "MESH" and o.name.startswith("Icosphere"):
            o.hide_render = True

bpy.ops.mesh.primitive_grid_add(size=80, x_subdivisions=200, y_subdivisions=200)
ground = bpy.context.object
snow = bpy.data.materials.new("snow")
snow.use_nodes = True
nodes, links = snow.node_tree.nodes, snow.node_tree.links
bsdf = nodes["Principled BSDF"]
bsdf.inputs["Base Color"].default_value = (0.84, 0.87, 0.92, 1)
bsdf.inputs["Roughness"].default_value = 0.62
where = nodes.new("ShaderNodeTexCoord")
relief = nodes.new("ShaderNodeTexImage")
relief.image = bpy.data.images.load(str(LIBRARY / "SnowSettledNormal.png"))
relief.image.colorspace_settings.name = "Non-Color"
size = nodes.new("ShaderNodeMapping")
size.inputs["Scale"].default_value = (0.4, 0.4, 0.4)
bend = nodes.new("ShaderNodeNormalMap")
bend.inputs["Strength"].default_value = 0.7
links.new(where.outputs["Object"], size.inputs["Vector"])
links.new(size.outputs["Vector"], relief.inputs["Vector"])
links.new(relief.outputs["Color"], bend.inputs["Color"])
links.new(bend.outputs["Normal"], bsdf.inputs["Normal"])
ground.data.materials.append(snow)

elevation, azimuth = job.get("sun", (30, -40))
world = bpy.data.worlds.new("sky")
scene.world = world
world.use_nodes = True
sky = world.node_tree.nodes.new("ShaderNodeTexSky")
sky.sun_disc = False
sky.sun_elevation, sky.sun_rotation, sky.altitude = math.radians(elevation), math.radians(azimuth + 180), 1200
world.node_tree.links.new(sky.outputs["Color"], world.node_tree.nodes["Background"].inputs["Color"])
world.node_tree.nodes["Background"].inputs["Strength"].default_value = job.get("sky", 0.11)
bpy.ops.object.light_add(type="SUN", rotation=(math.radians(90 - elevation), 0, math.radians(azimuth)))
sun = bpy.context.object.data
sun.energy, sun.angle, sun.color = job.get("sunlight", 4.0), math.radians(1.0), (1.0, 0.94, 0.85)

camera = bpy.data.objects.new("camera", bpy.data.cameras.new("camera"))
scene.collection.objects.link(camera)
scene.camera = camera
camera.data.sensor_fit, camera.data.clip_start = "VERTICAL", 0.02
scene.render.engine = "CYCLES"
c = scene.cycles
c.device, c.samples, c.use_denoising, c.max_bounces, c.use_adaptive_sampling = "CPU", job.get("samples", 32), True, 4, True
scene.render.threads_mode, scene.render.threads = "FIXED", job.get("threads", 4)
scene.render.use_persistent_data = True
scene.render.resolution_x, scene.render.resolution_y = job.get("res", (960, 540))
scene.view_settings.view_transform, scene.view_settings.look = "AgX", "AgX - Medium High Contrast"
for shot in job["shots"]:
    eye, target = to_blender(shot["eye"]), to_blender(shot["target"])
    camera.location = eye
    camera.rotation_euler = (target - eye).to_track_quat("-Z", "Y").to_euler()
    camera.data.angle_y = math.radians(shot.get("fov", 30))
    scene.render.filepath = str(OUT / f"{shot['name']}.png")
    bpy.ops.render.render(write_still=True)
    print("shot", scene.render.filepath, flush=True)
