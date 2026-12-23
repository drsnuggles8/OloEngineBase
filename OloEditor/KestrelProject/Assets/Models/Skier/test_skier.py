"""Asset authoring checks that run without a renderer or a shared pilot validator."""

import json
import re
import struct
import unittest
from math import cos, isfinite, sin, sqrt

from build_skier import FORMAT, HERE, WIDTH, carriers
from skier_mesh import LOD_SEGMENTS, OUTFITS, build_skier
from skier_motion import (
    CLIPS, JOINTS, PREVIEW_SECONDS, RUN_END, RUN_START, SIDES, add, clip_style,
    descent_path, dot, preview_sample, rotate, skier_pose, sub,
)


def signed_turn_report(signed_turn):
    seen = set()
    for frame in range(24, (int(RUN_END) - int(RUN_START)) * 24):
        time = frame / 24
        _, _, _, curvature_rate = descent_path(time)
        if abs(curvature_rate) < .045:
            continue
        lean = signed_turn(RUN_START + time)
        if lean * curvature_rate <= 0:
            raise ValueError(f"skier banks away from the turn at {time:.3f}s")
        seen.add(curvature_rate > 0)
    if len(seen) != 2:
        raise ValueError("the path must exercise both directions")
    return seen


def decode(document, buffers, index):
    accessor = document["accessors"][index]
    view = document["bufferViews"][accessor["bufferView"]]
    offset = view.get("byteOffset", 0) + accessor.get("byteOffset", 0)
    element = struct.Struct("<" + FORMAT[accessor["componentType"]] * WIDTH[accessor["type"]])
    return list(element.iter_unpack(buffers[view["buffer"]][offset:offset + accessor["count"] * element.size]))


def snow_face(scene, name):
    # Read the three inline vectors in the authored transform. Their syntax is
    # also JSON, which keeps the asset checks dependency-free.
    block = re.search(rf"Tag: {re.escape(name)}\s+TransformComponent:\s+"
                      r"Translation: (\[[^\n]+\])\s+Rotation: (\[[^\n]+\])\s+Scale: (\[[^\n]+\])",
                      scene)
    if not block:
        raise ValueError(f"missing snow transform for {name}")
    (_, y, z), (pitch, yaw, roll), (_, height, length) = map(json.loads, block.groups())
    if yaw or roll:
        raise ValueError(f"{name} no longer slopes along the route")
    center_z = z + .5 * height * sin(pitch)
    half_length = .5 * length * cos(pitch)
    return center_z - half_length, center_z + half_length, y + .5 * height / cos(pitch), z, sin(pitch) / cos(pitch)


def snow_clearance(point, faces):
    _, y, z = point
    for start, end, base, center, grade in faces:
        if start - 1e-5 <= z <= end + 1e-5:
            return y - base + grade * (z - center)
    raise ValueError(f"ski is beyond the preview snow at {z:.4f} m")


def ski_sole_mesh(surfaces, joint):
    vertices, edges = [], []
    for name in ("Varnished ash", "Ski tip paint", "Steel"):
        surface = surfaces[name]
        indices = {}
        for i, point in enumerate(surface.positions):
            if surface.influences[i] == ((joint, 1.0),):
                indices[i] = len(vertices)
                vertices.append(sub(point, JOINTS[joint][1]))
        for triangle in surface.triangles:
            if all(i in indices for i in triangle):
                edges.extend((indices[a], indices[b]) for a, b in zip(triangle, triangle[1:] + triangle[:1]))
    return vertices, edges


def crest_clearances(vertices, edges, faces):
    crest = faces[0][1]
    for a, b in edges:
        _, y, z = vertices[a]
        _, next_y, next_z = vertices[b]
        if (z - crest) * (next_z - crest) < 0:
            factor = (crest - z) / (next_z - z)
            yield snow_clearance((0, y + (next_y - y) * factor, crest), faces)


class SkierAuthoringTest(unittest.TestCase):
    def test_signed_turn_detects_reversed_steering(self):
        def lean(time):
            return preview_sample(time, .68)[2].lean

        self.assertEqual(signed_turn_report(lean), {False, True})
        with self.assertRaisesRegex(ValueError, "banks away"):
            signed_turn_report(lambda time: -lean(time))

    def test_sequence_continuity_detects_a_transition_jump(self):
        def max_joint_step(pose_at):
            previous = pose_at(0)
            maximum = 0
            for frame in range(1, int(PREVIEW_SECONDS * 120) + 1):
                current = pose_at(frame / 120)
                for name in current:
                    displacement = sub(current[name][0], previous[name][0])
                    maximum = max(maximum, sqrt(dot(displacement, displacement)))
                    # Check actual rotations as well as positions. q and -q
                    # represent the same orientation.
                    self.assertGreater(abs(dot(current[name][1], previous[name][1])), .996, name)
                previous = current
            return maximum

        for ability, later in ((.25, False), (.68, False), (.98, True)):
            def preview_pose(time):
                root, heading, style = preview_sample(time, ability, later)
                return skier_pose(style, root, heading)

            with self.subTest(ability=ability):
                self.assertLess(max_joint_step(preview_pose), .066)

        def teleport_at_crash(time):
            root, heading, style = preview_sample(time, .68)
            return skier_pose(style, (root[0] + (1 if time >= RUN_END else 0), *root[1:]), heading)

        self.assertGreater(max_joint_step(teleport_at_crash), .9)

    def test_authored_kit_keeps_scale_bindings_and_triangle_budgets_across_lods(self):
        limits = (8500, 5000, 3200)
        for outfit in OUTFITS:
            previous_count = float("inf")
            for detail, _ in enumerate(LOD_SEGMENTS):
                source = build_skier(outfit, detail)
                triangles = sum(len(mesh.triangles) for mesh in source.values())
                positions = [position for mesh in source.values() for position in mesh.positions]
                self.assertLess(triangles, previous_count)
                self.assertLessEqual(triangles, limits[detail])
                previous_count = triangles
                self.assertGreaterEqual(min(point[1] for point in positions), -.005)
                self.assertAlmostEqual(max(point[1] for point in positions), 1.784, places=3)
                self.assertAlmostEqual(min(point[0] for point in positions), -max(point[0] for point in positions), places=4)
                for mesh in source.values():
                    for weights in mesh.influences:
                        self.assertTrue(all(joint in JOINTS and isfinite(weight) and 0 < weight <= 1
                                            for joint, weight in weights))
                        self.assertAlmostEqual(sum(weight for _, weight in weights), 1)

    def test_exported_clips_have_expected_durations_and_loop_seams(self):
        path = HERE / "LodenLOD0.gltf"
        document = json.loads(path.read_text(encoding="utf-8"))
        buffers = [(HERE / source["uri"]).read_bytes() for source in document["buffers"]]
        self.assertEqual([len(data) for data in buffers],
                         [buffer["byteLength"] for buffer in document["buffers"]])
        self.assertEqual([clip["name"] for clip in document["animations"]], [clip.name for clip in CLIPS])
        for expected, exported in zip(CLIPS, document["animations"]):
            with self.subTest(clip=expected.name):
                self.assertEqual(exported["extras"]["loop"], expected.cycle)
                self.assertTrue(exported["channels"])
                moves = False
                for channel in exported["channels"]:
                    sampler = exported["samplers"][channel["sampler"]]
                    times = decode(document, buffers, sampler["input"])
                    self.assertEqual(times[0][0], 0)
                    self.assertAlmostEqual(times[-1][0], expected.seconds, places=5)
                    self.assertTrue(all(a < b for a, b in zip(times, times[1:])))
                    keys = decode(document, buffers, sampler["output"])
                    self.assertEqual(len(keys), len(times))
                    self.assertTrue(all(isfinite(value) for key in keys for value in key))
                    if expected.cycle:
                        self.assertEqual(keys[0], keys[-1])
                    if expected.name == "Walk":
                        joint = document["nodes"][channel["target"]["node"]]["name"]
                        if joint == "LeftUpLeg" and channel["target"]["path"] == "rotation":
                            moves |= any(key != keys[0] for key in keys[1:-1])
                    else:
                        moves |= keys[0] != keys[-1]
                self.assertEqual(moves, expected.name == "Walk" or not expected.cycle)
        self.assertEqual(clip_style("Fall", 1), clip_style("GetUp", 0))

    def test_lift_clips_join_the_poses_they_come_between(self):
        # The game holds a phase of these clips, so nothing blends their ends.
        def step(first, second):
            return max(sqrt(dot(sub(first[name][0], second[name][0]), sub(first[name][0], second[name][0])))
                       for name in first)

        def pose(name, phase):
            return skier_pose(clip_style(name, phase))

        queue = pose("Queue", 0)
        for name, phase in (("Shuffle", 0), ("Shuffle", .5), ("Shuffle", 1), ("Wait", 0), ("Wait", .5), ("Wait", 1),
                            ("BoardBar", 0), ("BoardChair", 0)):
            self.assertLess(step(queue, pose(name, phase)), 1e-6, (name, phase))
        self.assertLess(step(pose("BoardBar", 1), pose("TBar", 0)), 1e-6)
        self.assertLess(step(pose("BoardChair", 1), pose("Chair", 0)), 1e-6)
        self.assertLess(step(pose("Attendant", 0), pose("Attendant", .5)), 1e-6)
        # Each says something: its middle is not the pose it starts from.
        for name, phase in (("Shuffle", .25), ("Wait", .15), ("Wait", .65), ("BoardBar", .5), ("BoardChair", .5)):
            self.assertGreater(step(queue, pose(name, phase)), .05, (name, phase))
        self.assertGreater(step(pose("Attendant", 0), pose("Attendant", .625)), .4)
        for clip in CLIPS[-5:]:
            frames = int(clip.seconds * 60)
            for frame in range(frames):
                self.assertLess(step(pose(clip.name, frame / frames), pose(clip.name, (frame + 1) / frames)), .03,
                                (clip.name, frame))

    def test_carrier_contact_during_the_ride(self):
        self.assertGreater(carriers(7)["TBar"][0][1], carriers(4.5)["TBar"][0][1])
        for t in (4.5, 5, 6, 7):
            for name, lane, ability in (("Chair", 0, .68), ("TBar", -4.4, .25)):
                root, heading, style = preview_sample(t, ability)
                pelvis = skier_pose(style, root, heading)["Hips"][0]
                carrier = carriers(t)[name][0]
                self.assertAlmostEqual(pelvis[0] + lane, carrier[0], places=3)
                self.assertTrue(.04 < pelvis[1] - carrier[1] < .16)
                self.assertTrue(-.24 < pelvis[2] - carrier[2] < .06)

    def test_empty_carriers_clear_the_departing_skiers(self):
        for frame in range(9 * 24, 13 * 24):
            t = frame / 24
            for name, lane, ability, later in (("Chair", 0, .68, False),
                                              ("TBar", -4.4, .25, False),
                                              ("CarveChair", 4.4, .98, True)):
                root, heading, style = preview_sample(t, ability, later)
                pelvis = skier_pose(style, root, heading)["Hips"][0]
                carrier = carriers(t)[name][0]
                self.assertGreater(pelvis[0] + lane - carrier[0], 1.0, (name, t))

    def test_ski_sole_tracks_the_preview_snow(self):
        scene = (HERE / "../../Scenes/SkierPreview.olo").read_text(encoding="utf-8")
        faces = [snow_face(scene, name) for name in ("Lift approach", "Groomed training slope")]
        self.assertAlmostEqual(faces[0][1], faces[1][0], places=5)
        for outfit, (ability, later) in zip(OUTFITS, ((.68, False), (.25, False), (.98, True))):
            surfaces = build_skier(outfit, 0)
            soles = {}
            for side, _ in SIDES:
                joint = side + "Ski"
                soles[joint] = ski_sole_mesh(surfaces, joint)
                self.assertTrue(soles[joint][0] and soles[joint][1])
            for frame in range(184):
                root, heading, style = preview_sample(RUN_START + frame / 24, ability, later)
                pose = skier_pose(style, root, heading)
                for joint, (vertices, edges) in soles.items():
                    position, orientation = pose[joint]
                    posed = [add(position, rotate(orientation, point)) for point in vertices]
                    clearances = [snow_clearance(point, faces) for point in posed]
                    closest = min(min(clearances), min(crest_clearances(posed, edges, faces), default=float("inf")))
                    self.assertTrue(-.005 <= closest <= .025, (ability, frame, joint, closest))
                    if frame == 0:
                        # A straight ski bridges the convex crest. The sole stays
                        # within tolerance and the tail stays near the approach.
                        tail = min(height for point, height in zip(vertices, clearances) if point[2] < -.82)
                        self.assertLess(tail, .18, (ability, joint))

    def test_ski_mesh_edges_clear_the_crest_between_stations(self):
        scene = (HERE / "../../Scenes/SkierPreview.olo").read_text(encoding="utf-8")
        faces = [snow_face(scene, name) for name in ("Lift approach", "Groomed training slope")]
        for outfit, (ability, later) in zip(OUTFITS, ((.68, False), (.25, False), (.98, True))):
            surfaces = build_skier(outfit, 0)
            for side, _ in SIDES:
                joint = side + "Ski"
                vertices, edges = ski_sole_mesh(surfaces, joint)
                for step in range(7):
                    seconds = RUN_START + .42 + step * .01
                    root, heading, style = preview_sample(seconds, ability, later)
                    pose = skier_pose(style, root, heading)
                    position, orientation = pose[joint]
                    posed = [add(position, rotate(orientation, point)) for point in vertices]
                    crossings = list(crest_clearances(posed, edges, faces))
                    self.assertTrue(crossings, (ability, seconds, joint))
                    self.assertGreaterEqual(min(crossings), .0015, (ability, seconds, joint))

    def test_snowplough_shovels_stay_apart(self):
        for clip in ("Snowplough", "SnowploughLeft", "SnowploughRight"):
            for frame in range(25):
                pose = skier_pose(clip_style(clip, frame / 24))
                for z, halfwidth in ((.77, .048), (.88, .046), (.97, .033), (1.01, .008)):
                    edges = []
                    for side, sign in SIDES:
                        position, orientation = pose[side + "Ski"]
                        edges.append(add(position, rotate(orientation, (-sign * halfwidth, .04, z)))[0])
                    self.assertGreater(edges[0] - edges[1], .025, (clip, frame, z))


if __name__ == "__main__":
    unittest.main()
