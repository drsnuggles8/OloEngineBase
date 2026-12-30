#!/usr/bin/env python3
"""Rebuild the original KESTREL skier asset and the scripted preview without external inputs."""

import argparse
import hashlib
import json
import struct
import tempfile
import zlib
from math import atan, ceil, sqrt
from pathlib import Path

from skier_mesh import LOD_SEGMENTS, OUTFITS, Surface, build_skier, materials, rigid
from skier_motion import (
    CLIPS, IDENTITY, JOINTS, GETS_UP_AFTER, PREVIEW_SECONDS, RUN_END, RUN_START, SLOPE, add, clamp, clip_style,
    ABILITIES, MANNERS, POLE_LENGTH, POLE_SHAFT, descent_path, dot, ease, inverse, linked_turns, mul, preview_sample, qmul, rotate, skier_pose, snow_height, sub, unit,
)

HERE = Path(__file__).resolve().parent
PEOPLE = HERE.parent / "People"  # the production bodies (#1748): made in Blender, but they carry these clips
GUESTS = "Loden", "Garnet", "Fjord", "Harrow", "Comet", "Alpine"  # the bodies the game draws its guests with
STAFF = ("Attendant", "Patroller", "Instructor", "Groomer")  # who works in the resort: no guest wears these
FLOAT, SHORT, UINT = 5126, 5123, 5125
FORMAT = {FLOAT: "f", SHORT: "H", UINT: "I"}
WIDTH = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}
FPS = 24
PREVIEWS = (("ChairPreview", "Loden", 0, .68, False),
            ("TBarPreview", "Garnet", 0, .25, False),
            ("CarvePreview", "Slate", 0, .98, True))
CARRIERS = (("Chair", 0, PREVIEWS[0]), ("TBar", -4.4, PREVIEWS[1]), ("CarveChair", 4.4, PREVIEWS[2]))


class Buffer:
    def __init__(self):
        self.payload = bytearray()
        self.views = []
        self.accessors = []

    def accessor(self, rows, kind, component=FLOAT, bounds=False, target=None):
        self.payload.extend(b"\0" * (-len(self.payload) % 4))
        offset = len(self.payload)
        row_struct = struct.Struct("<" + FORMAT[component] * WIDTH[kind])
        for row in rows:
            if component == FLOAT:
                # Exclude platform-libm roundoff before encoding binary32.
                row = tuple(round(value, 6) or 0.0 for value in row)
            self.payload.extend(row_struct.pack(*row))
        view = {"buffer": 0, "byteOffset": offset, "byteLength": len(self.payload) - offset}
        if target:
            view["target"] = target
        accessor = {"bufferView": len(self.views), "componentType": component, "count": len(rows), "type": kind}
        if bounds:
            columns = list(zip(*row_struct.iter_unpack(self.payload[offset:])))
            accessor.update(min=[min(values) for values in columns], max=[max(values) for values in columns])
        self.views.append(view)
        self.accessors.append(accessor)
        return len(self.accessors) - 1


def local_pose(rig, world, joint):
    p, q = world[joint]
    parent, _ = rig[joint]
    if parent is None:
        return p, q
    parent_p, parent_q = world[parent]
    return rotate(inverse(parent_q), sub(p, parent_p)), qmul(inverse(parent_q), q)


def bind_translation(rig, name):
    parent, world = rig[name]
    return world if parent is None else sub(world, rig[parent][1])


def motion_buffer(rig, clips):
    buffer = Buffer()
    matrices = [(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -x, -y, -z, 1) for _, (x, y, z) in rig.values()]
    buffer.accessor(matrices, "MAT4")
    animations = []
    for name, duration, cycle, evaluate, *rate in clips:
        count = ceil(duration * (rate[0] if rate else FPS))
        times = [duration * i / count for i in range(count + 1)]
        poses = [evaluate(t) for t in times]
        if cycle:
            poses[-1] = poses[0]
        animation = {"name": name, "samplers": [], "channels": [], "extras": {"loop": cycle}}
        time_input = buffer.accessor([(t,) for t in times], "SCALAR", bounds=True)
        for index, joint in enumerate(rig):
            translations, rotations = zip(*(local_pose(rig, pose, joint) for pose in poses))
            bind = bind_translation(rig, joint)
            # Keep quaternion hemispheres consistent across the linear glTF keys.
            continuous = [rotations[0]]
            for q in rotations[1:]:
                continuous.append(q if dot(q, continuous[-1]) >= 0 else tuple(-value for value in q))
            for path, keys, rest, kind in (("translation", translations, bind, "VEC3"),
                                            ("rotation", continuous, IDENTITY, "VEC4")):
                if all(max(abs(a - b) for a, b in zip(key, rest)) < 1e-6 for key in keys):
                    continue
                quantized = [tuple(round(x, 6) for x in key) for key in keys]
                if path == "rotation":
                    quantized = [tuple(x / sqrt(dot(q, q)) for x in q) for q in quantized]
                output = buffer.accessor(quantized, kind)
                animation["channels"].append({"sampler": len(animation["samplers"]),
                                               "target": {"node": index, "path": path}})
                animation["samplers"].append({"input": time_input, "output": output, "interpolation": "LINEAR"})
        animations.append(animation)
    return buffer, animations


def geometry_buffer(rig, model):
    buffer = Buffer()
    primitives = []
    joint_indices = {name: index for index, name in enumerate(rig)}
    for index, surface in enumerate(model.values()):
        joints, weights = [], []
        for influences in surface.influences:
            padding = 4 - len(influences)
            joints.append(tuple(joint_indices[joint] for joint, _ in influences) + (0,) * padding)
            weights.append(tuple(weight for _, weight in influences) + (0.0,) * padding)
        attributes = {
            "POSITION": buffer.accessor(surface.positions, "VEC3", bounds=True, target=34962),
            "NORMAL": buffer.accessor(surface.normals, "VEC3", target=34962),
            "TEXCOORD_0": buffer.accessor(surface.texcoords, "VEC2", target=34962),
            "JOINTS_0": buffer.accessor(joints, "VEC4", SHORT, target=34962),
            "WEIGHTS_0": buffer.accessor(weights, "VEC4", target=34962),
        }
        indices = [(i,) for triangle in surface.triangles for i in triangle]
        accessor = buffer.accessor(indices, "SCALAR", SHORT if len(joints) <= 65536 else UINT, target=34963)
        primitives.append({"attributes": attributes, "indices": accessor, "material": index})
    return buffer, primitives


def gltf(rig, palette, geometry, motion, geometry_name, motion_name):
    mesh, primitives = geometry
    clips, animations = motion
    nodes = [{"name": name, "translation": bind_translation(rig, name)} for name in rig]
    joint_indices = {name: index for index, name in enumerate(rig)}
    for index, (parent, _) in enumerate(rig.values()):
        if parent is not None:
            nodes[joint_indices[parent]].setdefault("children", []).append(index)
    material_list = []
    for name, (rgb, roughness, metallic, woven) in palette.items():
        pbr = {"baseColorFactor": (*rgb, 1), "metallicFactor": metallic, "roughnessFactor": roughness}
        if woven:
            pbr["baseColorTexture"] = {"index": 0}
        material_list.append({"name": name, "pbrMetallicRoughness": pbr})
    offset = len(clips.accessors)
    mesh_accessors = [dict(accessor, bufferView=accessor["bufferView"] + len(clips.views)) for accessor in mesh.accessors]
    mesh_primitives = [dict(primitive, indices=primitive["indices"] + offset,
                            attributes={key: value + offset for key, value in primitive["attributes"].items()})
                       for primitive in primitives]
    skinned_mesh = len(nodes)
    nodes.append({"name": geometry_name, "mesh": 0, "skin": 0})
    result = {
        "asset": {"version": "2.0", "generator": "KESTREL original skier authoring"},
        "scene": 0,
        "scenes": [{"nodes": [0, skinned_mesh]}],
        "nodes": nodes,
        "skins": [{"joints": list(range(len(rig))), "skeleton": 0, "inverseBindMatrices": 0}],
        "meshes": [{"name": geometry_name, "primitives": mesh_primitives}],
        "materials": material_list,
        "buffers": [{"uri": motion_name + ".bin", "byteLength": len(clips.payload)},
                    {"uri": geometry_name + ".bin", "byteLength": len(mesh.payload)}],
        "bufferViews": clips.views + [dict(view, buffer=1) for view in mesh.views],
        "accessors": clips.accessors + mesh_accessors,
        "animations": animations,
        # A companion-buffer edit also changes the descriptor that keys Olo's
        # imported model cache, even when counts and accessor layouts match.
        "extras": {"geometrySha256": hashlib.sha256(mesh.payload).hexdigest(),
                   "motionSha256": hashlib.sha256(clips.payload).hexdigest()},
    }
    if any(woven for _, _, _, woven in palette.values()):
        result.update(images=[{"uri": "SkierTwill.png"}], textures=[{"source": 0}])
    return json.dumps(result, indent=None, separators=(",", ":"), allow_nan=False) + "\n"


def relink(document, motion, motion_file):
    """A body's descriptor with other clips. Its mesh, skin and materials stay as they are."""
    clips, animations = motion
    # A body's first buffer holds the clips, with their views and accessors ahead of the mesh's.
    old_views = sum(view["buffer"] == 0 for view in document["bufferViews"])
    old_accessors = sum(accessor["bufferView"] < old_views for accessor in document["accessors"])
    shift = len(clips.accessors) - old_accessors
    mesh_accessors = [dict(accessor, bufferView=accessor["bufferView"] - old_views + len(clips.views))
                      for accessor in document["accessors"][old_accessors:]]
    meshes = [dict(mesh, primitives=[dict(p, indices=p["indices"] + shift,
                                          attributes={key: value + shift for key, value in p["attributes"].items()})
                                     for p in mesh["primitives"]])
              for mesh in document["meshes"]]
    return dict(document, meshes=meshes, animations=animations,
                buffers=[{"uri": motion_file, "byteLength": len(clips.payload)}, *document["buffers"][1:]],
                bufferViews=clips.views + document["bufferViews"][old_views:],
                accessors=clips.accessors + mesh_accessors,
                extras=dict(document["extras"], motionSha256=hashlib.sha256(clips.payload).hexdigest()))


def people(motion):
    """The production bodies with the current clips, as {path from this folder: content}."""
    files = {}
    for path in sorted(PEOPLE.glob("*.gltf")):
        document = json.loads(path.read_text(encoding="utf-8"))
        files["../People/" + path.name] = json.dumps(relink(document, motion, "SkierMotion.bin"), separators=(",", ":"), allow_nan=False) + "\n"
    if files:
        files["../People/SkierMotion.bin"] = motion[0].payload
    return files


def twill():
    # One repeatable, tileable swatch; colour comes from the outfit material.
    size = 128
    scanlines = bytearray()
    for y in range(size):
        scanlines.append(0)
        for x in range(size):
            twist = (x + 2 * y) % 8
            weave = (4, 13, 30, 43, 35, 18, 8, 0)[twist]
            lint = ((x * 37 + y * 89 + x * y * 11) ^ (x * 317 + y * 17)) % 14
            shade = min(255, 201 + weave + lint)
            scanlines.extend((shade, shade, shade))

    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">2I5B", size, size, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(scanlines, 9)) + chunk(b"IEND", b""))


def carriers(seconds):
    world = {"Root": ((0, 0, 0), IDENTITY)}
    for joint, lane, spec in CARRIERS:
        is_chair = joint != "TBar"
        # The carrier enters behind the waiting skier and travels with them
        # between mount and release. It continues along its cable after release.
        pose_time = max(3.2, min(seconds, 9))
        position, heading, style = preview_sample(pose_time, spec[3], spec[4])
        pelvis, _ = skier_pose(style, position, heading)["Hips"]
        lead = -.42 * (1 - ease((seconds - 2.25) / .95))
        lead += 2.2 * ease((seconds - 8.15) / 2.2)
        if seconds > 9:
            lead += .85 * (seconds - 9)
        track_z = position[2] - .110 if is_chair else pelvis[2] + .025
        z = track_z + lead
        height = pelvis[1] - (.070 if is_chair else .105)
        height += .34 * ease((seconds - 8.15) / 2.2)
        # Turn the cable away from the lane as the skier unloads. The skier
        # overtakes the empty carrier once the descent reaches its slope speed.
        cable_offset = -1.6 * ease((seconds - 7.95) / 1.45)
        world[joint] = ((lane + cable_offset, height + snow_height(z) - snow_height(track_z), z), IDENTITY)
    return world


PREVIEW_STEM = (.280, .250, -.205)


def build_lift_fixture():
    rig = {"Root": (None, (0, 0, 0))}
    rig.update({name: ("Root", (0, 0, 0)) for name, _, _ in CARRIERS})
    palette = {
        "Painted steel": ((.109, .207, .227), .73, .50, False),
        "Seat slats": ((.199, .106, .045), .75, 0, False),
        "Haul rope": ((.055, .061, .070), .68, .68, False),
    }
    paint, wood = Surface(), Surface()
    for name in ("Chair", "CarveChair"):
        chair = rigid(name)
        for z in (-.295, -.200, -.105, -.010):
            wood.block((-.315, -.047, z), (.315, 0, z + .076), chair)
        for y in (.16, .27, .38):
            wood.block((-.301, y, -.343), (.301, y + .073, -.302), chair)
        for x in (-.33, .33):
            paint.rod((x, -.043, .074), (x, -.043, -.320), .016, chair)
            paint.rod((x, -.043, -.320), (x, .47, -.340), .016, chair)
            paint.rod((x, .088, .078), (x, .088, -.320), .015, chair)
            paint.rod((x, .088, .078), (x, 0, .033), .014, chair)
        paint.rod((-.331, .46, -.341), (.331, .46, -.341), .018, chair)
        paint.rod((0, .46, -.341), (0, 2.07, -.340), .020, chair)
        paint.rod((0, 2.07, -.340), (0, 2.60, .050), .022, chair)
        paint.rod((0, 2.60, .050), (0, 3.17, .050), .024, chair)
    tbar = rigid("TBar")
    # Through the rider's hand (test_carrier_contact_during_the_ride), then up to the rope.
    paint.rod((.28, -.018, -.095), PREVIEW_STEM, .018, tbar)
    paint.rod(PREVIEW_STEM, (.27, 2.87, .83), .014, tbar)
    paint.rod((-.56, 0, -.095), (.56, 0, -.095), .017, tbar)
    wood.block((-.56, -.020, -.131), (.56, .023, -.056), tbar)
    cable = Surface()
    for joint, _, _ in CARRIERS:
        overhead = (.27, 2.87, .83) if joint == "TBar" else (0, 3.17, .05)
        path = [add(carriers(t / 4)[joint][0], overhead) for t in range(9, int(PREVIEW_SECONDS * 4) + 1)]
        for start, end in zip(path, path[1:]):
            length = sub(end, start)
            if dot(length, length) > 1e-8:
                cable.rod(start, end, .009, rigid("Root"), 6)
    model = {"Painted steel": paint, "Seat slats": wood, "Haul rope": cable}
    motion = motion_buffer(rig, [("LiftFixture", PREVIEW_SECONDS, False, carriers)])
    geometry = geometry_buffer(rig, model)
    name = "LiftFixture"
    return {
        name + ".bin": geometry[0].payload, name + "Motion.bin": motion[0].payload,
        name + ".gltf": gltf(rig, palette, geometry, motion, name, name + "Motion"),
    }


def presentation_samples():
    # Named observation points on the centre lane. Engine tests drive the
    # imported graph with the stated cues; module tests check that authoritative
    # samples at these same points yield those cues.
    markers = (
        (0.0, "Queue", 0), (3.2, "Chair", 1), (RUN_START, "Parallel", 4), (10.1, "Parallel", 4),
        (13.0, "Parallel", 4), (RUN_END, "Fall", 6), (RUN_END + GETS_UP_AFTER, "GetUp", 7),
        (23.5, "Queue", 0),
    )
    def descent_input(time):
        pitch = atan(SLOPE)
        speed, rate = descent_path(time - RUN_START)[2:4]
        steering = clamp(rate / .19 * min(speed / 5, 1) * (.85 + .15 * min(pitch / .4, 1)), -1, 1)
        return pitch, speed, rate, steering

    samples = []
    for time, state, motion in markers:
        pitch, speed, rate, steering = descent_input(time) if state == "Parallel" else (0, 0, 0, 0)
        samples.append({"time": time, "state": state, "motion": motion, "speed": round(speed, 7),
                        "slope": round(pitch, 7), "turnRate": round(rate, 7), "ability": .68, "grip": .87,
                        "steering": round(steering, 7)})
    keys = [(frame / 4, round(descent_input(frame / 4)[3], 7))
            for frame in range(int(RUN_START * 4), 17 * 4 + 1)]
    return json.dumps({"markers": samples, "steeringKeys": keys}, indent=2, allow_nan=False) + "\n"


# Every clip costs each body graphics memory until the clip store of #1928 is in: these play the common falls.
STAND_INS = {"FallSlide": "Fall", "FallSpin": "Fall", "FallLoseSki": "Fall", "FallTumble": "FallForward"}


def movement():
    # What the game needs to know of this set of movements (GuestMotion.h reads it): the bodies, from which
    # skill each ability turns, and the line each linked-turns clip was made for.
    turns = [{"clip": "Turns" + ability + ("Steep" if steep else ""), "length": MANNERS[ability, steep].length, "width": MANNERS[ability, steep].width}
             for steep in (0, 1) for ability in ABILITIES]
    return json.dumps({"name": "Skis", "share": 1, "fromYear": 0,
                       "bodies": [{"name": name, "model": f"Models/People/{name}LOD0.gltf"} for name in GUESTS],
                       "staff": [{"name": name, "model": f"Models/People/{name}LOD0.gltf"} for name in STAFF],
                       "liftAttendant": "Attendant", "patroller": "Patroller", "skiInstructor": "Instructor", "clips": STAND_INS, "fromSkill": [0, 250, 520, 820], "steepGrade": .26, "turns": turns},
                      indent=2, allow_nan=False) + "\n"


def build():
    files = {"SkierTwill.png": twill(), "PreviewSamples.json": presentation_samples(), "Movement.json": movement()}
    clips = [(clip.name, clip.seconds, clip.cycle,
              lambda t, clip=clip: skier_pose(clip_style(clip.name, t / clip.seconds)), clip.rate) for clip in CLIPS]
    motion = motion_buffer(JOINTS, clips)
    files["SkierMotion.bin"] = motion[0].payload
    files.update(people(motion))
    for outfit in OUTFITS:
        for detail, _ in enumerate(LOD_SEGMENTS):
            name = outfit.name + "LOD" + str(detail)
            model = build_skier(outfit, detail)
            geometry = geometry_buffer(JOINTS, model)
            palette = materials(outfit)
            files[name + ".bin"] = geometry[0].payload
            files[name + ".gltf"] = gltf(JOINTS, palette, geometry, motion, name, "SkierMotion")
            print(f"{name}: {sum(len(s.triangles) for s in model.values()):,} triangles, "
                  f"{sum(len(s.positions) for s in model.values()):,} vertices")

            for preview, variant, lod, ability, carve in PREVIEWS:
                if (variant, lod) != (outfit.name, detail):
                    continue

                origin = preview_sample(0, ability, carve)[0]

                def evaluate(seconds):
                    position, heading, style = preview_sample(seconds, ability, carve)
                    return skier_pose(style, sub(position, origin), heading)

                preview_motion = motion_buffer(JOINTS, [(preview, PREVIEW_SECONDS, False, evaluate)])
                files[preview + "Motion.bin"] = preview_motion[0].payload
                files[preview + ".gltf"] = gltf(JOINTS, palette, geometry, preview_motion, name, preview + "Motion")
    files.update(build_lift_fixture())
    return files


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, default=HERE)
    parser.add_argument("--check", action="store_true", help="compare regenerated files without changing them")
    args = parser.parse_args()
    files = build()
    if args.check:
        different = []
        for name, data in files.items():
            path = args.out / name
            if not path.is_file():
                different.append(name)
                continue
            actual = path.read_text(encoding="utf-8") if isinstance(data, str) else path.read_bytes()
            if actual != data:
                different.append(name)
        if different:
            parser.exit(1, "Missing or out-of-date skier assets: " + ", ".join(different) + "\n")
        return
    args.out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".skier-build-", dir=args.out.parent) as temp:
        # All files are staged before replacement, with descriptors last.
        staged = []
        for index, (name, data) in enumerate(files.items()):
            source = Path(temp) / f"{index}{Path(name).suffix}"
            source.write_bytes(data.encode() if isinstance(data, str) else data)
            staged.append((source, args.out / name))
        for source, target in sorted(staged, key=lambda pair: pair[1].suffix == ".gltf"):
            target.parent.mkdir(parents=True, exist_ok=True)
            source.replace(target)


if __name__ == "__main__":
    main()
