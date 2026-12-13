"""Render a quick look at one or more generated glTFs in Blender (the artist's loop, #1930).

    blender -b --factory-startup --offline-mode --python preview.py -- <out.png> <a.gltf> [<b.gltf> ...]

The parts are laid out side by side along X. The camera frames them from a three-quarter view
under a low winter sun. This is for iterating on a generator; the engine's own captures are the
evidence (KestrelArtCaptureEvidenceTest).
"""

import math
import sys
from pathlib import Path

import bpy
from mathutils import Vector

argv = sys.argv[sys.argv.index("--") + 1 :]
out, files = Path(argv[0]).resolve(), [Path(p).resolve() for p in argv[1:]]
elevation = 28.0
azimuth = 35.0
for flag in list(argv):
    if flag.startswith("--elevation="):
        elevation = float(flag.split("=", 1)[1])
        files.remove(Path(flag).resolve())
    if flag.startswith("--azimuth="):
        azimuth = float(flag.split("=", 1)[1])
        files.remove(Path(flag).resolve())

bpy.ops.wm.read_factory_settings(use_empty=True)
scene = bpy.context.scene
cursor = 0.0
lo, hi = Vector((1e9, 1e9, 1e9)), Vector((-1e9, -1e9, -1e9))
for path in files:
    before = set(bpy.data.objects)
    bpy.ops.import_scene.gltf(filepath=str(path))
    new = [o for o in bpy.data.objects if o not in before and o.type == "MESH"]
    xs = [(o.matrix_world @ Vector(c)).x for o in new for c in o.bound_box]
    width = max(xs) - min(xs)
    for o in new:
        o.location.x += cursor - min(xs)
    bpy.context.view_layer.update()
    for o in new:
        for c in o.bound_box:
            p = o.matrix_world @ Vector(c)
            lo = Vector(map(min, lo, p))
            hi = Vector(map(max, hi, p))
    cursor += width + 1.5

# Snow ground, sky and a low sun.
bpy.ops.mesh.primitive_plane_add(size=400, location=(0, 0, 0))
ground = bpy.context.object
mat = bpy.data.materials.new("ground")
mat.use_nodes = True
mat.node_tree.nodes["Principled BSDF"].inputs["Base Color"].default_value = (0.82, 0.85, 0.9, 1)
mat.node_tree.nodes["Principled BSDF"].inputs["Roughness"].default_value = 0.7
ground.data.materials.append(mat)
world = bpy.data.worlds.new("sky")
scene.world = world
world.use_nodes = True
world.node_tree.nodes["Background"].inputs["Color"].default_value = (0.45, 0.6, 0.85, 1)
world.node_tree.nodes["Background"].inputs["Strength"].default_value = 0.6
bpy.ops.object.light_add(type="SUN", rotation=(math.radians(55), 0, math.radians(-40)))
bpy.context.object.data.energy = 4.0
bpy.context.object.data.angle = math.radians(1.5)

centre = (lo + hi) / 2
radius = (hi - lo).length / 2
cam_data = bpy.data.cameras.new("cam")
cam_data.lens = 50
cam = bpy.data.objects.new("cam", cam_data)
scene.collection.objects.link(cam)
dist = radius / math.tan(math.radians(20)) * 1.05
el, az = math.radians(elevation), math.radians(azimuth)
cam.location = centre + Vector((math.sin(az) * math.cos(el), -math.cos(az) * math.cos(el), math.sin(el))) * dist
cam.rotation_euler = (centre - cam.location).to_track_quat("-Z", "Y").to_euler()
scene.camera = cam
scene.render.engine = "BLENDER_EEVEE"
scene.render.resolution_x, scene.render.resolution_y = 1280, 720
scene.render.filepath = str(out)
scene.view_settings.view_transform = "AgX"
bpy.ops.render.render(write_still=True)
