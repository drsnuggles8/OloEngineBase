"""The Blender half of the pairs (#2215): the pictures the game has taken, rendered again with the same model, camera, lens, ground and sun.

    blender -b --factory-startup --offline-mode -t 6 --python pairs_stage.py -- <pairs_<backend>.json> <out dir> [--only=<part>,...]
            [--samples=48] [--size=1280x720]

pairs.py starts it. Beside each <name>_Blender.png it writes <name>_masks.npz: which material each pixel shows, whether the sun
reaches it, how far away the thing is that hides the sun, and which way the surface faces. The game's picture has the same camera,
so the same masks measure both. A picture whose inputs have not changed is left alone.

The light is the stage the owner judged the models on (2026-12-23): Blender's computed clear sky at strength 0.12 and a sun of 6.0 with
the sun 35 degrees high. Lower and higher suns take their strength and colour from the same sky (SUN), and the picture is exposed for the
snow, as a photographer does, so that level snow is equally bright at every hour. That sun is softer than a real one: it gives a surface
that faces it 5 times the light the sky gives level ground, where Blender's own sky says 14 and measurements in the Alps 7 to 10.
"""

import hashlib
import json
import math
import sys
from pathlib import Path

import bpy
import numpy as np
from mathutils import Vector

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from kestrel_process import stay_in_background  # noqa: E402

MODELS = HERE.parent.parent / "Assets" / "Models"
SNOW = (0.86, 0.88, 0.91)
SKY_STRENGTH, SUN_STRENGTH, SUN_COLOR = 0.12, 6.0, (1.0, 0.96, 0.90)
LUMINANCE = (0.2126, 0.7152, 0.0722)
# Sun height in degrees: the light of Blender's own sun disc against the one at 35.3 degrees (r, g, b), and the light of its sky on
# level ground at strength 0.12. Measured on white plates in linear light, altitude 1200 m.
SUN = (
    (10.0, (0.749, 0.623, 0.418), 0.718),
    (15.0, (0.853, 0.772, 0.623), 0.852),
    (23.5, (0.942, 0.909, 0.840), 0.997),
    (35.3, (1.000, 1.000, 1.000), 1.137),
    (45.0, (1.024, 1.040, 1.074), 1.226),
    (60.0, (1.045, 1.073, 1.139), 1.331),
)
CLOUDED_SHARE = 0.33  # of a clear day's light on level ground comes through closed clouds (Kasten and Czeplak 1980: a quarter to a third)


def clear_light(height: float) -> tuple[list[float], float, float]:
    """The sun's strength per channel, the sky's light on level ground and the light of both on it, for a sun `height` degrees high."""
    heights = [row[0] for row in SUN]
    sun = [SUN_STRENGTH * SUN_COLOR[k] * float(np.interp(height, heights, [row[1][k] for row in SUN])) for k in range(3)]
    sky = float(np.interp(height, heights, [row[2] for row in SUN]))
    return sun, sky, sky + math.sin(math.radians(height)) * sum(w * s for w, s in zip(LUMINANCE, sun))


REFERENCE = clear_light(35.3)[2]


def to_blender(p) -> Vector:
    return Vector((p[0], -p[2], p[1]))


def ground_mesh(grids: list[dict]) -> bpy.types.Object:
    """The game's ground round the subject: the fine grid, and the coarse one with a hole where the fine one lies."""
    vertices, faces = [], []
    for level, grid in enumerate(grids):
        rows, half, step, first = grid["Rows"], grid["Half"], grid["Step"], len(vertices)
        hole = grids[level - 1]["Half"] if level else 0.0
        n = len(rows)
        vertices += [to_blender((-half + i * step, rows[j][i], -half + j * step)) for j in range(n) for i in range(n)]
        for j in range(n - 1):
            for i in range(n - 1):
                x, z = -half + (i + 0.5) * step, -half + (j + 0.5) * step
                if max(abs(x), abs(z)) > hole:
                    a = first + j * n + i
                    faces.append((a, a + n, a + n + 1, a + 1))
    mesh = bpy.data.meshes.new("ground")
    mesh.from_pydata(vertices, [], faces)
    mesh.shade_smooth()
    mesh.validate()
    ground = bpy.data.objects.new("ground", mesh)
    bpy.context.scene.collection.objects.link(ground)
    return ground


def snow_material() -> bpy.types.Material:
    """Settled snow with relief at three sizes, as in the stage the models were judged on."""
    material = bpy.data.materials.new("Ground")
    material.use_nodes = True
    tree = material.node_tree
    surface = tree.nodes["Principled BSDF"]
    surface.inputs["Base Color"].default_value = (*SNOW, 1)
    surface.inputs["Roughness"].default_value = 0.62
    place, below = tree.nodes.new("ShaderNodeTexCoord"), None
    for scale, detail, distance, strength in ((0.22, 4, 0.35, 0.55), (2.2, 5, 0.05, 0.6), (260.0, 3, 0.0016, 0.8)):
        noise, bump = tree.nodes.new("ShaderNodeTexNoise"), tree.nodes.new("ShaderNodeBump")
        noise.inputs["Scale"].default_value, noise.inputs["Detail"].default_value = scale, detail
        bump.inputs["Distance"].default_value, bump.inputs["Strength"].default_value = distance, strength
        tree.links.new(place.outputs["Object"], noise.inputs["Vector"])
        tree.links.new(noise.outputs[0], bump.inputs["Height"])
        if below:
            tree.links.new(below.outputs["Normal"], bump.inputs["Normal"])
        below = bump
    tree.links.new(below.outputs["Normal"], surface.inputs["Normal"])
    return material


def light(scene, towards: Vector, overcast: bool) -> None:
    """The sky, the sun and the exposure of one picture. `towards` points at the sun."""
    height = math.degrees(math.asin(max(min(towards.z, 1.0), -1.0)))
    sun, _, level = clear_light(height)
    world = bpy.data.worlds.new("sky")
    scene.world = world
    world.use_nodes = True
    tree = world.node_tree
    tree.nodes.clear()
    background, output = tree.nodes.new("ShaderNodeBackground"), tree.nodes.new("ShaderNodeOutputWorld")
    tree.links.new(background.outputs[0], output.inputs["Surface"])
    if overcast:
        # The overcast sky of the CIE: three times as bright overhead as at the horizon, without a colour of its own.
        level *= CLOUDED_SHARE
        place, split, ramp = tree.nodes.new("ShaderNodeTexCoord"), tree.nodes.new("ShaderNodeSeparateXYZ"), tree.nodes.new("ShaderNodeMath")
        tree.links.new(place.outputs["Generated"], split.inputs[0])
        ramp.operation, ramp.use_clamp = "MULTIPLY_ADD", False
        tree.links.new(split.outputs["Z"], ramp.inputs[0])
        zenith = level * 9 / (7 * math.pi)
        ramp.inputs[1].default_value, ramp.inputs[2].default_value = 2 * zenith / 3, zenith / 3
        tree.links.new(ramp.outputs[0], background.inputs["Strength"])
        background.inputs["Color"].default_value = (0.98, 1.0, 1.03, 1)
    else:
        sky = tree.nodes.new("ShaderNodeTexSky")
        sky.sky_type = "MULTIPLE_SCATTERING"
        sky.sun_disc, sky.altitude = False, 1200
        sky.sun_elevation, sky.sun_rotation = math.radians(height), math.atan2(towards.x, towards.y)
        background.inputs["Strength"].default_value = SKY_STRENGTH
        tree.links.new(sky.outputs["Color"], background.inputs["Color"])
        lamp = bpy.data.lights.new("sun", "SUN")
        lamp.energy, lamp.color, lamp.angle = max(sun), [s / max(sun) for s in sun], math.radians(0.53)
        thing = bpy.data.objects.new("sun", lamp)
        thing.rotation_euler = towards.to_track_quat("Z", "Y").to_euler()
        scene.collection.objects.link(thing)
    scene.view_settings.exposure = math.log2(REFERENCE / level)


def masks(scene, camera, size: tuple[int, int], towards: Vector | None) -> dict:
    """One ray per pixel of a picture half as large, and one from there to the sun."""
    width, height = size[0] // 2, size[1] // 2
    graph = bpy.context.evaluated_depsgraph_get()
    names: list[str] = []
    slots = {}
    for thing in scene.objects:
        if thing.type != "MESH":
            continue
        found = []
        for slot in thing.material_slots:
            name = slot.material.name.split(".")[0] if slot.material else "none"
            if name not in names:
                names.append(name)
            found.append(names.index(name))
        index = np.zeros(len(thing.data.polygons), np.int32)
        thing.data.polygons.foreach_get("material_index", index)
        slots[thing.name] = np.array(found or [0], np.int16)[np.clip(index, 0, max(len(found) - 1, 0))]
    material = np.full((height, width), -1, np.int16)
    sun = np.zeros((height, width), np.int8)  # 0: turned away or no sun, 1: in the sun, 2: something hides it
    blocker = np.full((height, width), np.inf, np.float32)
    up = np.zeros((height, width), np.float32)
    distance = np.full((height, width), np.inf, np.float32)
    frame = [camera.matrix_world @ corner for corner in camera.data.view_frame(scene=scene)]
    eye = camera.matrix_world.translation
    top_right, bottom_right, bottom_left, top_left = frame
    across, down = (top_right - top_left) / width, (bottom_left - top_left) / height
    for y in range(height):
        for x in range(width):
            ray = (top_left + across * (x + 0.5) + down * (y + 0.5) - eye).normalized()
            hit, point, normal, face, thing, _ = scene.ray_cast(graph, eye, ray)
            if not hit:
                continue
            if normal.dot(ray) > 0:
                normal = -normal
            material[y, x] = slots[thing.name][face]
            up[y, x] = normal.z
            distance[y, x] = (point - eye).length
            if towards is None or normal.dot(towards) < 0.05:
                continue
            blocked, other, *_ = scene.ray_cast(graph, point + normal * 0.003, towards)
            sun[y, x] = 2 if blocked else 1
            if blocked:
                blocker[y, x] = (other - point).length
    return {"material": material, "names": np.array(names), "sun": sun, "blocker": blocker, "up": up, "distance": distance}


def main() -> None:
    stay_in_background()
    args = sys.argv[sys.argv.index("--") + 1 :]
    options = dict(a[2:].split("=", 1) for a in args[2:])
    record = json.loads(Path(args[0]).read_text(encoding="utf-8"))
    out = Path(args[1]).resolve()
    out.mkdir(parents=True, exist_ok=True)
    only = [part for part in options.get("only", "").split(",") if part]
    samples, size = int(options.get("samples", 48)), tuple(int(v) for v in options.get("size", "1280x720").split("x"))
    stage = Path(__file__).read_bytes() + json.dumps([record["Ground"], samples, size]).encode()
    done = 0
    for name, picture in record["Pictures"].items():
        if only and not any(part in name for part in only):
            continue
        model = MODELS / (picture["Model"] + ".gltf")
        if not model.is_file():
            print(f"[Pairs] NOT IN THIS TREE: {model}", flush=True)
            continue
        binary = model.with_suffix(".bin")
        # The library's maps are named by the file, not contained in it; their dates stand for them.
        maps = sorted((p.name, p.stat().st_mtime_ns) for p in (MODELS.parent / "Materials" / "Library").glob("*.png"))
        inputs = [picture[k] for k in ("Model", "Eye", "Target", "Fov", "Light")] + [picture["Sun"]["Towards"], maps]
        key = hashlib.sha256(stage + model.read_bytes() + (binary.read_bytes() if binary.is_file() else b"") + json.dumps(inputs).encode()).hexdigest()
        image, mask = out / f"{name}_Blender.png", out / f"{name}_masks.npz"
        if image.is_file() and mask.is_file() and str(np.load(mask)["key"]) == key:
            print(f"[Pairs] {name}: up to date", flush=True)
            continue

        bpy.ops.wm.read_factory_settings(use_empty=True)
        scene = bpy.context.scene
        bpy.ops.import_scene.gltf(filepath=str(model))
        ground = ground_mesh(record["Ground"])
        ground.data.materials.append(snow_material())
        overcast = picture["Light"].endswith("overcast")
        towards = to_blender(picture["Sun"]["Towards"]).normalized()
        light(scene, towards, overcast)
        lens = bpy.data.cameras.new("camera")
        camera = bpy.data.objects.new("camera", lens)
        scene.collection.objects.link(camera)
        scene.camera = camera
        eye, target = to_blender(picture["Eye"]), to_blender(picture["Target"])
        camera.location, camera.rotation_euler = eye, (target - eye).to_track_quat("-Z", "Y").to_euler()
        lens.sensor_fit, lens.clip_start, lens.clip_end = "VERTICAL", 0.02, 2000
        lens.angle_y = math.radians(picture["Fov"])
        scene.render.engine = "CYCLES"
        scene.cycles.device, scene.cycles.samples = "CPU", samples
        scene.cycles.use_denoising, scene.cycles.denoiser = True, "OPENIMAGEDENOISE"
        scene.cycles.max_bounces, scene.cycles.sample_clamp_indirect = 6, 6
        scene.render.resolution_x, scene.render.resolution_y = size
        scene.view_settings.view_transform, scene.view_settings.look = "AgX", "AgX - Medium High Contrast"
        scene.render.filepath = str(image)
        bpy.ops.render.render(write_still=True)
        bpy.context.view_layer.update()
        np.savez_compressed(mask, key=np.array(key), **masks(scene, camera, size, None if overcast else towards))
        done += 1
        print(f"[Pairs] {name}: rendered", flush=True)
    print(f"[Pairs] Blender: {done} rendered", flush=True)


main()
