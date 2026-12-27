"""Look at trees, rock and ground beside a photograph, before the engine sees them (#2166).

    blender -b --factory-startup --offline-mode --python preview_nature.py -- <out.png> [options] <model.gltf>:<x>,<z>,<yaw>,<scale> ...

Options: --eye=x,y,z --look=x,y,z (engine space, metres) --lens=35 --size=960x1280 --samples=16
--sun=elevation,azimuth --exposure=0 --view=AgX --contrast=1 --sunpower=4.2 --sky=0.42,0.56,0.80 --ground=snow|litter|none --threads=8 --hanging=0.25 (light through needles).
CPU rendering only, so it can run beside a build. `scale` turns a unit-height tree into metres.
"""

import atexit
import json
import math
import shutil
import sys
import tempfile
from pathlib import Path

import bpy
import numpy as np
from mathutils import Vector

argv = sys.argv[sys.argv.index("--") + 1 :]
options = dict(a[2:].split("=", 1) for a in argv if a.startswith("--"))
plain = [a for a in argv if not a.startswith("--")]
out, items = Path(plain[0]).resolve(), plain[1:]


def triple(name, default):
    return [float(v) for v in options.get(name, default).split(",")]


def fronts_with_normals(path):
    """A copy whose two-sided triangles have their front where their normals point.

    The engine turns a leaf's normal to the viewer and does not ask which side of the triangle he sees (`FoliageSurface.glsl`). Blender turns it round on every back
    side: with the triangles as they are, such leaves came out dark here and not in the game.
    """
    path = Path(path).resolve()
    doc, sizes = json.loads(path.read_text(encoding="utf-8")), {5126: np.float32, 5125: np.uint32, 5123: np.uint16}
    data = bytearray((path.parent / doc["buffers"][0]["uri"]).read_bytes())

    def values(index, wide):
        a = doc["accessors"][index]
        start = doc["bufferViews"][a["bufferView"]].get("byteOffset", 0) + a.get("byteOffset", 0)
        return np.frombuffer(data, sizes[a["componentType"]], a["count"] * wide, start).reshape(-1, wide if wide > 1 else 3)

    for part in (p for m in doc["meshes"] for p in m["primitives"]):
        if doc["materials"][part["material"]].get("doubleSided"):
            at, normal, corner = values(part["attributes"]["POSITION"], 3), values(part["attributes"]["NORMAL"], 3), values(part["indices"], 1)
            front = np.cross(at[corner[:, 1]] - at[corner[:, 0]], at[corner[:, 2]] - at[corner[:, 0]])
            back = np.einsum("ij,ij->i", front, normal[corner].mean(1)) < 0
            corner[back] = corner[back][:, ::-1]
    folder = Path(tempfile.mkdtemp(prefix="kestrel-preview-"))
    atexit.register(shutil.rmtree, folder, True)
    for image in doc.get("images", []):
        shutil.copy(path.parent / image["uri"], folder)
    (folder / doc["buffers"][0]["uri"]).write_bytes(data)
    (folder / path.name).write_text(json.dumps(doc), encoding="utf-8")
    return str(folder / path.name)


def to_blender(p):
    return Vector((p[0], -p[2], p[1]))


bpy.ops.wm.read_factory_settings(use_empty=True)
scene = bpy.context.scene
library = {}
for item in items:
    path, _, place = item.rpartition(":")
    x, z, yaw, scale = (float(v) for v in place.split(","))
    key = str(Path(path).resolve())
    if key not in library:
        before = set(bpy.data.objects)
        bpy.ops.import_scene.gltf(filepath=fronts_with_normals(key))
        library[key] = [o for o in bpy.data.objects if o not in before and o.type == "MESH"]
        for o in library[key]:
            o.hide_render = True
    for source in library[key]:
        o = source.copy()
        o.hide_render = False
        o.parent = None
        o.rotation_mode = "XYZ"
        o.location = to_blender((x, 0, z))
        o.rotation_euler = (0, 0, math.radians(yaw))
        o.scale = (scale,) * 3
        scene.collection.objects.link(o)

through = float(options.get("hanging", "0.22"))
for mat in bpy.data.materials:
    if not mat.node_tree or "Foliage" not in mat.name:
        continue
    nodes, links = mat.node_tree.nodes, mat.node_tree.links
    shader = next(n for n in nodes if n.type == "BSDF_PRINCIPLED")
    output = next(n for n in nodes if n.type == "OUTPUT_MATERIAL")
    colour = shader.inputs["Base Color"].links[0].from_socket
    leaf, mix = nodes.new("ShaderNodeBsdfTranslucent"), nodes.new("ShaderNodeMixShader")
    links.new(colour, leaf.inputs["Color"])
    mix.inputs[0].default_value = through
    shader.inputs["Specular IOR Level"].default_value = 0.25
    # Keep the alpha test: mix with transparency last.
    image = next((n for n in nodes if n.type == "TEX_IMAGE" and n.outputs["Alpha"].links or n.type == "TEX_IMAGE" and n.outputs["Color"].links and n.outputs["Color"].links[0].to_node is shader), None)
    for link in list(shader.inputs["Alpha"].links):
        links.remove(link)
    shader.inputs["Alpha"].default_value = 1
    links.new(shader.outputs[0], mix.inputs[1])
    links.new(leaf.outputs[0], mix.inputs[2])
    test, clear, last = nodes.new("ShaderNodeMath"), nodes.new("ShaderNodeBsdfTransparent"), nodes.new("ShaderNodeMixShader")
    test.operation, test.inputs[1].default_value = "GREATER_THAN", 0.5
    links.new(image.outputs["Alpha"], test.inputs[0])
    links.new(test.outputs[0], last.inputs[0])
    links.new(clear.outputs[0], last.inputs[1])
    links.new(mix.outputs[0], last.inputs[2])
    links.new(last.outputs[0], output.inputs["Surface"])

ground = options.get("ground", "snow")
if ground != "none":
    bpy.ops.mesh.primitive_plane_add(size=6000)
    mat = bpy.data.materials.new("ground")
    mat.use_nodes = True
    mat.node_tree.nodes["Principled BSDF"].inputs["Base Color"].default_value = (0.80, 0.83, 0.88, 1) if ground == "snow" else (0.09, 0.07, 0.045, 1)
    mat.node_tree.nodes["Principled BSDF"].inputs["Roughness"].default_value = 0.8
    bpy.context.object.data.materials.append(mat)

elevation, azimuth = triple("sun", "32,40")
world = bpy.data.worlds.new("sky")
scene.world = world
world.use_nodes = True
background = world.node_tree.nodes["Background"]
background.inputs["Color"].default_value = (*triple("sky", "0.42,0.56,0.80"), 1)
background.inputs["Strength"].default_value = 0.9
bpy.ops.object.light_add(type="SUN", rotation=(math.radians(90 - elevation), 0, math.radians(azimuth)))
bpy.context.object.data.energy, bpy.context.object.data.angle = float(options.get("sunpower", "4.2")), math.radians(0.6)
bpy.context.object.data.color = (1.0, 0.94, 0.84)

camera = bpy.data.objects.new("camera", bpy.data.cameras.new("camera"))
scene.collection.objects.link(camera)
camera.data.lens, camera.data.clip_end = float(options.get("lens", "35")), 20000
camera.location = to_blender(triple("eye", "0,1.7,20"))
camera.rotation_euler = (to_blender(triple("look", "0,8,0")) - camera.location).to_track_quat("-Z", "Y").to_euler()
scene.camera = camera

scene.render.engine = "CYCLES"
scene.cycles.device = "CPU"
scene.cycles.samples = int(options.get("samples", "16"))
scene.cycles.use_denoising, scene.cycles.denoiser = True, "OPENIMAGEDENOISE"
scene.cycles.max_bounces, scene.cycles.transparent_max_bounces = 4, 512  # with few, a crown seen through many cards gets solid lumps
scene.render.threads_mode, scene.render.threads = "FIXED", int(options.get("threads", "8"))
scene.render.resolution_x, scene.render.resolution_y = (int(v) for v in options.get("size", "960x1280").split("x"))
scene.render.filepath = str(out)
scene.view_settings.view_transform = options.get("view", "AgX").replace("_", " ")  # "Khronos PBR Neutral" keeps bright colours, AgX bleaches them
scene.view_settings.exposure = float(options.get("exposure", "0"))
if options.get("contrast") == "1":
    scene.view_settings.look = "AgX - Punchy"
bpy.ops.render.render(write_still=True)
