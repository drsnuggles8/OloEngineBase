"""Render a quick look at one or more generated glTFs in Blender (the artist's loop, #1930).

    blender -b --factory-startup --offline-mode --python preview.py -- <out.png> <a.gltf> [<b.gltf> ...]

The parts are laid out side by side along X. The camera frames them from a three-quarter view
under a low winter sun, or stands where `--shot=ex,ey,ez,tx,ty,tz,fov` says (engine space, metres,
the form of a spec's CloseUps; repeat it for more pictures, written as <out>_1.png and on). `--slope=18` tilts the
ground by that many degrees, falling towards +X, to check a foundation: the game levels nothing. It renders with Cycles on the
processor (`--samples=48`, denoised), so it needs no claim on the graphics card and opens no window; add Blender's own
`-t 12` to leave cores to others, and `--size=1600x900` sets the picture. This is for iterating on a generator; the engine's own
captures are the evidence (KestrelArtCaptureEvidenceTest).
"""

import math
import sys
from pathlib import Path

import bpy
from mathutils import Vector

sys.path.insert(0, str(Path(__file__).resolve().parent))
from kestrel_process import stay_in_background  # noqa: E402

stay_in_background()
argv = sys.argv[sys.argv.index("--") + 1 :]
out, files = Path(argv[0]).resolve(), [Path(p).resolve() for p in argv[1:]]
elevation, azimuth, slope, shots = 28.0, 35.0, 0.0, []
samples, size, sun_height, sun_side = 48, (1600, 900), 35.0, -40.0
for flag in [a for a in argv[1:] if a.startswith("--")]:
    files.remove(Path(flag).resolve())
    key, value = flag[2:].split("=", 1)
    if key == "elevation":
        elevation = float(value)
    elif key == "azimuth":
        azimuth = float(value)
    elif key == "slope":
        slope = float(value)
    elif key == "samples":
        samples = int(value)
    elif key == "size":
        size = tuple(int(v) for v in value.split("x"))
    elif key == "sun":  # height above the horizon and compass turn, in degrees
        sun_height, sun_side = (float(v) for v in value.split(","))
    elif key == "shot":
        shots.append([float(v) for v in value.split(",")])

CLEARANCE = 1.2  # metres between a hanging part and the snow below it

bpy.ops.wm.read_factory_settings(use_empty=True)
scene = bpy.context.scene
cursor = 0.0
lo, hi = Vector((1e9, 1e9, 1e9)), Vector((-1e9, -1e9, -1e9))
for path in files:
    before = set(bpy.data.objects)
    bpy.ops.import_scene.gltf(filepath=str(path))
    new = [o for o in bpy.data.objects if o not in before and o.type == "MESH"]
    xs = [(o.matrix_world @ Vector(c)).x for o in new for c in o.bound_box]
    zs = [(o.matrix_world @ Vector(c)).z for o in new for c in o.bound_box]
    width = max(xs) - min(xs)
    hangs = max(zs) < 0.15  # its top is at its pivot (to 0.1 m); what stands is at least 0.2 m tall (ArtPipeline.yaml)
    # Up from the pivot to where the part is clear of the ground, also where the slope rises under it.
    lift = CLEARANCE - min(zs) + max(-math.tan(math.radians(slope)) * x for x in (min(xs), max(xs)))
    for o in new:
        if len(files) > 1:
            o.location.x += cursor - min(xs)
            o.location.z -= math.tan(math.radians(slope)) * (cursor - min(xs))  # the model's pivot on the sloping ground, as the game does
            if hangs:
                o.location.z += lift  # on its rope, clear of the ground the others stand on
    bpy.context.view_layer.update()
    for o in new:
        for c in o.bound_box:
            p = o.matrix_world @ Vector(c)
            lo = Vector(map(min, lo, p))
            hi = Vector(map(max, hi, p))
    cursor += width + 1.5

# Snow ground, sky and a low sun.
# A hanging part on its own keeps its pivot, so a --shot fits it, and the ground goes below it.
bpy.ops.mesh.primitive_plane_add(size=400, location=(0, 0, -lift if len(files) == 1 and hangs else 0))
ground = bpy.context.object
ground.rotation_euler = (0.0, math.radians(slope), 0.0)  # falls towards +X
mat = bpy.data.materials.new("ground")
mat.use_nodes = True
mat.node_tree.nodes["Principled BSDF"].inputs["Base Color"].default_value = (0.82, 0.85, 0.9, 1)
mat.node_tree.nodes["Principled BSDF"].inputs["Roughness"].default_value = 0.7
ground.data.materials.append(mat)
world = bpy.data.worlds.new("sky")
scene.world = world
world.use_nodes = True
sky = world.node_tree.nodes.new("ShaderNodeTexSky")
sky.sun_disc = False
sky.sun_elevation = math.radians(33)
sky.altitude = 1200
world.node_tree.links.new(sky.outputs["Color"], world.node_tree.nodes["Background"].inputs["Color"])
world.node_tree.nodes["Background"].inputs["Strength"].default_value = 0.09
bpy.ops.object.light_add(type="SUN", rotation=(math.radians(90 - sun_height), 0, math.radians(sun_side)))
bpy.context.object.data.energy = 4.0
bpy.context.object.data.angle = math.radians(1.5)

centre = (lo + hi) / 2
cam_data = bpy.data.cameras.new("cam")
cam_data.lens = 50
cam = bpy.data.objects.new("cam", cam_data)
scene.collection.objects.link(cam)
el, az = math.radians(elevation), math.radians(azimuth)
back = Vector((math.sin(az) * math.cos(el), -math.cos(az) * math.cos(el), math.sin(el)))
turn = back.to_track_quat("Z", "Y")
# Far enough back that every corner is inside the picture, in width and in height.
wide = math.tan(cam_data.angle_x / 2)
high = wide * size[1] / size[0]
corners = [turn.inverted() @ (Vector((x, y, z)) - centre) for x in (lo.x, hi.x) for y in (lo.y, hi.y) for z in (lo.z, hi.z)]
dist = max(c.z + max(abs(c.x) / wide, abs(c.y) / high) for c in corners) * 1.05
cam.location = centre + back * dist
cam.rotation_euler = (centre - cam.location).to_track_quat("-Z", "Y").to_euler()
scene.camera = cam
scene.render.engine = "CYCLES"
scene.cycles.device = "CPU"
scene.cycles.samples = samples
scene.cycles.use_denoising = True
scene.cycles.denoiser = "OPENIMAGEDENOISE"
scene.cycles.max_bounces = 5
scene.render.use_persistent_data = True  # several shots of one scene
scene.render.resolution_x, scene.render.resolution_y = size
scene.view_settings.view_transform = "AgX"
scene.view_settings.look = "AgX - Medium High Contrast"
if not shots:
    scene.render.filepath = str(out)
    bpy.ops.render.render(write_still=True)
for k, (ex, ey, ez, tx, ty, tz, fov) in enumerate(shots):
    eye, target = Vector((ex, -ez, ey)), Vector((tx, -tz, ty))
    cam.location = eye
    cam.rotation_euler = (target - eye).to_track_quat("-Z", "Y").to_euler()
    cam_data.sensor_fit = "VERTICAL"
    cam_data.angle_y = math.radians(fov)
    cam_data.clip_start = 0.02
    scene.render.filepath = str(out if k == 0 else out.with_name(f"{out.stem}_{k}{out.suffix}"))
    bpy.ops.render.render(write_still=True)
