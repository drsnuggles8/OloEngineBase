"""Asset authoring checks that run without a renderer or a shared pilot validator."""

import json
import re
import struct
import unittest
from math import acos, atan, atan2, cos, degrees, hypot, isfinite, sin, sqrt, tau

from build_skier import FORMAT, HERE, PREVIEW_STEM, WIDTH, carriers
from skier_mesh import LOD_SEGMENTS, OUTFITS, build_skier
from skier_motion import (
    BAR_GIVEN, BAR_TAKEN, CLIPS, JOINTS, LETS_GO, LIES, PREVIEW_SECONDS, ROPE_SPEED, RUN_END, RUN_START, SHUFFLE_LENGTH, SIDE_LENGTH, SIDES, add, bar_end, clip_style,
    descent_path, dot, preview_sample, rotate, skier_pose, sub,
)
from skier_moves import ACROSS, AIR, SITS_AT, flight_height
from people_motion import BENCH_BEHIND, HANDLES, HALF, LINGER, SEAT, SHOVEL_GRIP, WALK_LENGTH, lingering
from skier_pose import GRIP, POLE_LENGTH, POLE_SHAFT, STOWED, Leg, Style, axis_angle, ease, inverse, length, mix3, mul, qmul, unit
from skier_turns import ABILITIES, MANNERS, SPEEDS, TURN_JOINT, linked_turns


def signed_turn_report(signed_turn):
    seen = set()
    for frame in range(24, (int(RUN_END) - int(RUN_START)) * 24):
        time = frame / 24
        curvature_rate = descent_path(time)[3]
        if abs(curvature_rate) < .045:
            continue
        lean = signed_turn(RUN_START + time)
        if lean * curvature_rate <= 0:
            raise ValueError(f"skier leans away from the turn at {time:.3f}s")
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


def step(first, second):
    return max(sqrt(dot(sub(first[name][0], second[name][0]), sub(first[name][0], second[name][0]))) for name in first)


def pose(name, phase):
    return skier_pose(clip_style(name, phase))


def pole_point(joints, side):
    position, rotation = joints[side + "Pole"]
    return sub(position, mul(rotate(rotation, unit(POLE_SHAFT)), POLE_LENGTH))


# For bodies without skis and poles; the attendant's stand in the snow beside.
ON_FOOT = ("WalkShoes", "Stand", "Talk", "SitDown", "Sit", "SitTalk", "Eat", "PullRoller", "Shovel", "Attendant", "AttendantHelp", "AttendantBar", "StopSignal", "OnFoot", "StandOnFoot")


# Clips in which somebody is down in the snow.
DOWN = {"Lie", "Fall", "FallBack", "FallForward", "JumpBad", "GetUp", "FallSlide", "FallSpin", "FallTumble", "FallLoseSki", "FallOffLift",
        "RunsInto", "IsRunInto", "RestOnBack", "GetUpFront", "StepBackIn"}


class SkierAuthoringTest(unittest.TestCase):
    def test_signed_turn_detects_reversed_steering(self):
        # A good skier's hips are inside the turn.
        def lean(time):
            return preview_sample(time, .68)[2].x

        self.assertEqual(signed_turn_report(lean), {False, True})
        with self.assertRaisesRegex(ValueError, "leans away"):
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
                    # represent the same orientation. An arm thrown up in the fall
                    # turns about 1,300 degrees a second.
                    self.assertGreater(abs(dot(current[name][1], previous[name][1])), .994, name)
                previous = current
            return maximum

        for ability, later in ((.25, False), (.68, False), (.98, True)):
            def preview_pose(time):
                root, heading, style = preview_sample(time, ability, later)
                return skier_pose(style, root, heading)

            with self.subTest(ability=ability):
                self.assertLess(max_joint_step(preview_pose), .080)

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
                    moves |= any(key != keys[0] for key in keys[1:-1])
                self.assertTrue(moves)

    def test_clips_end_in_the_pose_the_next_one_begins_with(self):
        # The crowd renderer blends nothing where the game changes clips.
        straight = pose("Straight", 0)
        for name in ("Fall", "JumpBad", "FallForward", "RunsInto"):
            self.assertLess(step(pose(name, 1), pose("GetUp", 0)), 1e-6, name)
        for name in ("FallBack", "FallSpin", "FallOffLift", "RestOnBack"):
            self.assertLess(step(pose(name, 1), pose("GetUp", SITS_AT)), 1e-6, name)
        for name, after in (("FallSlide", "RestOnBack"), ("FallTumble", "RestOnBack"), ("FallLoseSki", "StepBackIn"), ("IsRunInto", "GetUpFront")):
            self.assertLess(step(pose(name, 1), pose(after, 0)), 1e-6, name)
        for name in ("StepBackIn", "GetUpFront", "ShakeOff"):
            self.assertLess(step(pose(name, 1), pose("Queue", 0)), 1e-6, name)
        for name in ("FallOffLift", "ShakeOff"):
            self.assertLess(step(pose(name, 0), pose("Queue", 0)), 1e-6, name)
        self.assertLess(step(pose("FallBack", 0), pose("Snowplough", 0)), 1e-6)
        self.assertLess(step(pose("GetUp", 1), pose("Queue", 0)), 1e-6)
        for name in ("Jump", "JumpFar", "Hop", "JumpBad", "FallForward", "Fall", "Stop", "FallSlide", "FallSpin", "FallTumble", "FallLoseSki", "RunsInto", "IsRunInto"):
            self.assertLess(step(pose(name, 0), straight), 1e-6, name)
        for name in ("Jump", "JumpFar", "Hop", "SetOff"):
            self.assertLess(step(pose(name, 1), straight), 1e-6, name)
        self.assertLess(step(pose("SetOff", 0), pose("Queue", 0)), 1e-6)
        # Wherever a skier begins to turn, stops turning or falls the game plays an eighth of these.
        for ground in ("", "Steep"):
            name = "Join" + (ground or "Gentle")
            for i, ability in enumerate(ABILITIES):
                self.assertLess(step(pose(name, (2 * i + 1) / 8), pose("Turns" + ability + ground, TURN_JOINT)), 1e-6, (name, ability))
                self.assertLess(step(pose(name, (2 * i + 2) / 8), straight), 1e-6, (name, ability))
            self.assertLess(step(pose(name, 0), pose("Snowplough", 0)), 1e-6, name)
            # Control: without them the change would be a jump.
            self.assertGreater(min(step(pose("Turns" + ability + ground, TURN_JOINT), straight) for ability in ABILITIES), .12)
        # Two scenes in one clip: the game can play either half.
        for name, rest in (("Wait", "Queue"), ("Stand", "Stand"), ("WaitCold", "Queue"), ("WaitTalk", "Queue"), ("Instruct", "Queue"), ("Talk", "Stand"), ("SitTalk", "Sit"), ("Eat", "Eat")):
            for phase in (0, HALF, 1):
                self.assertLess(step(pose(name, phase), pose(rest, 0)), 1e-6, (name, phase))
        self.assertLess(step(pose("SitDown", 0), pose("Stand", 0)), 1e-6)
        self.assertLess(step(pose("SitDown", 1), pose("Sit", 0)), 1e-6)
        # Between two carriers four scenes, and all the attendant does begins and ends the same.
        for name, phases in (("Attendant", (0, .25, .5, .75, 1)), ("AttendantHelp", (0, 1)), ("AttendantBar", (0, 1)), ("StopSignal", (0, 1))):
            for phase in phases:
                self.assertLess(step(pose(name, phase), pose("Attendant", 0)), 1e-6, (name, phase))
        # After a stop the game turns the skier's heading by as much and plays Queue.
        turned = skier_pose(clip_style("Queue", 0), (0, 0, 0), axis_angle((0, 1, 0), -ACROSS))
        self.assertLess(step(pose("Stop", 1), turned), 1e-6)

    def test_jumps_are_low_and_as_long_as_they_are_high(self):
        seconds = {clip.name: clip.seconds for clip in CLIPS}
        height = {name: flight_height((on - off) * seconds[name]) for name, (off, on) in AIR.items()}
        self.assertTrue(.20 < height["Jump"] < .40, height)
        self.assertTrue(.40 < height["JumpFar"] < .80, height)
        self.assertLess(height["JumpBad"], .50)
        for name, (off, on) in AIR.items():
            # Longest in the legs as it leaves the edge, and it gives way after the landing.
            hips = [pose(name, phase)["Hips"][0][1] for phase in (.56 * off, off, on, on + .27 * (1 - on))]
            self.assertGreater(hips[1], hips[0] + .10, name)
            self.assertGreater(hips[2], hips[3] + .10, name)

    def test_a_scene_can_linger_and_still_ends_in_its_rest(self):
        for (name, half), (begins, ends) in LINGER.items():
            seconds = next(clip.seconds for clip in CLIPS if clip.name == name)
            for stays in (0, 1, 4):
                lasts = seconds * (.5 + 2 * stays * (ends - begins))
                phases = [lingering(name, half, lasts * k / 2000, stays, seconds) for k in range(2001)]
                self.assertAlmostEqual(phases[0], .5 * half)
                self.assertAlmostEqual(phases[-1], .5 * half + .5)
                self.assertLess(max(abs(b - a) for a, b in zip(phases, phases[1:])), 1.01 * lasts / 2000 / seconds)
        lasts = {name: {round(LINGER[name, half][1] - LINGER[name, half][0], 9) for half in (0, 1)} for name in ("Talk", "WaitTalk")}
        self.assertTrue(all(len(widths) == 1 for widths in lasts.values()), "two who talk end together")

    def test_people_who_talk_look_at_each_other_and_empty_arms_hang(self):
        for name in ("Talk", "WaitTalk"):
            for half, side in ((0, 1), (1, -1)):
                joints = pose(name, sum(LINGER[name, half]) / 2)
                for joint, least in (("Head", .85), ("Chest", .5)):
                    self.assertGreater(side * rotate(joints[joint][1], (0, 0, 1))[0], least, (name, half, joint))
        for name, phase in (("Stand", 0), ("Talk", 0), ("WalkShoes", .25), ("WalkShoes", .5)):
            joints = pose(name, phase)
            for side in ("Left", "Right"):
                upper = sub(joints[side + "ForeArm"][0], joints[side + "Arm"][0])
                lower = sub(joints[side + "Hand"][0], joints[side + "ForeArm"][0])
                cosine = dot(upper, lower) / (dot(upper, upper) * dot(lower, lower)) ** .5
                self.assertGreater(cosine, .80, (name, phase, side, "the elbow"))

    def test_every_clip_closes_and_nothing_jumps(self):
        # Metres a second of any joint against the skier. Turns pass a planted pole
        # at the skier's own speed; the rest is an arm thrown up or a leg going over.
        for clip in CLIPS:
            frames = int(clip.seconds * 60)
            previous = first = pose(clip.name, 0)
            for frame in range(1, frames + 1):
                current = first if clip.cycle and frame == frames else pose(clip.name, frame / frames)
                if clip.name == "Lie" and frame % (frames // 4) == 0:
                    previous = current  # four ways to lie, of which the game plays one
                    continue
                self.assertLess(step(previous, current) * frames / clip.seconds, 10, (clip.name, frame))
                for joint in current:
                    self.assertGreater(abs(dot(current[joint][1], previous[joint][1])), .975, (clip.name, frame, joint))
                previous = current

    def test_skis_boots_and_poles_stay_on_top_of_the_snow(self):
        body = build_skier(OUTFITS[0], 2)
        vertices = [(position, weights) for mesh in body.values() for position, weights in zip(mesh.positions[::2], mesh.influences[::2])]
        gear = [vertex for vertex in vertices if vertex[1][0][0].endswith(("Ski", "Pole"))]
        figure = [vertex for vertex in vertices if not vertex[1][0][0].endswith(("Ski", "Pole"))]

        def lowest(joints, points):
            return min(sum(weight * add(joints[joint][0], rotate(joints[joint][1], sub(position, JOINTS[joint][1])))[1]
                           for joint, weight in weights) for position, weights in points)

        for clip in CLIPS:
            down = clip.name in DOWN
            for eighth in range(8 + (not clip.cycle)):
                joints = pose(clip.name, eighth / 8)
                with self.subTest(clip=clip.name, eighth=eighth):
                    # Somebody lying in soft snow makes a dent. Powder closes over the skis.
                    self.assertGreater(lowest(joints, figure), -.05 if down else -.12 if clip.name == "TurnsPowder" else -.008)
                    if clip.name not in ON_FOOT:
                        # Poles stuck in the snow stand on their baskets.
                        self.assertGreater(lowest(joints, gear), {"TurnsPowder": -.15, "PutOnSkis": -.115, "FallTumble": -.15}.get(clip.name, -.012))

    def test_the_pole_never_turns_in_the_fist(self):
        for clip in CLIPS:
            if clip.name in ("Attendant", "AttendantHelp", "AttendantBar", "StopSignal", "Walk", "WalkUnderArm", "WalkInHand", "StandWithSkis", "PutOnSkis", "TakeSkis", "OnFoot", "StandOnFoot", "OnSled", "Sled"):
                continue  # stuck in the snow, both in one hand, and on the sled
            for eighth in range(9):
                joints = pose(clip.name, eighth / 8)
                for side, _ in SIDES:
                    self.assertGreater(abs(dot(joints[side + "Pole"][1], joints[side + "Hand"][1])), 1 - 1e-9, (clip.name, eighth))

    def test_a_turn_is_one_line_from_the_skis_to_the_head(self):
        # Seen along the path. The hips, the chest and the head are all inside the turn, each no further out
        # than the one below it: the head beyond the hips to the outside is what an eye reads as a wrong lean.
        def inside(name, phase):
            joints = pose(name, phase)
            line = .5 * (joints["LeftSki"][0][0] + joints["RightSki"][0][0])
            return [(line - joints[joint][0][0]) * (1 if phase % 1 < .5 else -1) for joint in ("Hips", "Neck", "Head")]

        for ability in ABILITIES[1:]:  # a plough stays upright between its skis
            for ground in ("", "Steep"):
                for middle in (.25, .29, .33, .75, .79, .83):
                    hips, chest, head = inside("Turns" + ability + ground, middle)
                    self.assertGreater(hips, .10 if ability == "Intermediate" else .25, (ability, ground, middle))
                    self.assertGreater(chest, hips - .015, (ability, ground, middle))
                    self.assertGreater(head, chest - .015, (ability, ground, middle))
        # A racer leans further than a good skier, and nobody lies in the snow.
        good, expert = (inside("Turns" + ability, .29)[2] for ability in ("Good", "Expert"))
        self.assertGreater(expert, good + .03)
        self.assertLess(expert, .75)

    def test_poles_keep_clear_of_the_body_and_the_snow(self):
        def apart(a, b, c, d):
            # Between two shafts, sampled along the first.
            line = sub(d, c)
            least = 9
            for k in range(41):
                point = add(a, mul(sub(b, a), k / 40))
                along = max(0, min(1, dot(sub(point, c), line) / dot(line, line)))
                away = sub(point, add(c, mul(line, along)))
                least = min(least, dot(away, away) ** .5)
            return least

        for clip in CLIPS:
            if clip.name in ON_FOOT:
                continue
            down = clip.name in DOWN
            turns = clip.name.startswith(("Turns", "Join", "Straight", "Snowplough", "Parallel"))
            clear = .10 if turns else -.015 if down else 0
            for k in range(int(clip.seconds * 12) + 1):
                phase = k / int(clip.seconds * 12)
                joints = pose(clip.name, phase)
                for side, sign in SIDES:
                    grip, tip = joints[side + "Pole"][0], pole_point(joints, side)
                    for leg, _ in SIDES:
                        ski, turned = joints[leg + "Ski"]
                        boot = [add(ski, rotate(turned, (0, .06, z))) for z in (-.07, .17)]
                        for a, b, radius in ((joints[leg + "UpLeg"][0], joints[leg + "Leg"][0], .075), (joints[leg + "Leg"][0], joints[leg + "Foot"][0], .050), (*boot, .045)):
                            self.assertGreater(apart(grip, tip, a, b), radius + clear, (clip.name, phase, side, leg))
                    if turns:
                        # Below the hand the shaft keeps away from the trunk as well.
                        below = add(grip, mul(sub(tip, grip), .12))
                        self.assertGreater(apart(below, tip, joints["Hips"][0], joints["Neck"][0]), .15 + clear, (clip.name, phase, side))
                    if clip.name.startswith("Turns"):
                        plants = clip.name == "TurnsPowder"
                        since = abs((phase - (.5 if sign > 0 else 0) + .5) % 1 - .5)
                        if not plants or since > .075:
                            self.assertGreater(tip[1], .045, (clip.name, phase, side, "drags"))

    def test_a_skier_leans_as_far_as_the_bend_pulls(self):
        # At the speed the game sends each of them down. The line the game puts them on is a sine: the weight goes
        # to and fro on a narrower one than the skis, by as much as it is inside of them.
        for name in ABILITIES:
            for steep in (0, 1):
                manner = MANNERS[name, steep]
                self.assertLess(abs(manner.seconds * SPEEDS[name] / manner.length - 1), .12, (name, steep))  # the clip in its own time
                shown = []
                for phase in (.22, .25, .28, .72, .75, .78):
                    joints = pose("Turns" + name + ("Steep" if steep else ""), phase)
                    skis = mul(add(joints["LeftSki"][0], joints["RightSki"][0]), .5)
                    weight = add(mul(joints["Hips"][0], .55), mul(joints["Neck"][0], .45))
                    side, _, _ = sub(skis, weight)
                    shown.append((side * (1 if phase < .5 else -1), weight[1] - skis[1]))
                inside, height = (sum(v[k] for v in shown) / len(shown) for k in (0, 1))
                swing = tau * SPEEDS[name] / manner.length
                pull = swing * swing * (manner.width - inside) / 9.81
                needed, leans = degrees(atan(pull)), degrees(atan2(inside, height))
                self.assertLess(pull, .8, (name, steep))
                # Feet wide apart carry a beginner upright through a gentle bend, but never out of it.
                self.assertGreater(leans, 0 if name == "Beginner" else needed - 10, (name, steep, needed))
                self.assertLess(leans, needed + 6, (name, steep, needed))

    def test_walking_is_a_human_step(self):
        # A film of 1953 beside it, and the angles any book on walking gives. The old walk crept on knees bent by
        # 35 to 50 degrees, never got a leg behind the body and swung no arm forward: "like robots".
        def bend(joints, side, a, b, c):
            upper, lower = (unit(sub(joints[side + y][0], joints[side + x][0])) for x, y in ((a, b), (b, c)))
            return degrees(acos(max(-1, min(1, dot(upper, lower)))))

        def ahead(joints, side, a, b):
            x, y, z = sub(joints[side + b][0], joints[side + a][0])
            return degrees(atan2(z, -y))

        for name in ("WalkShoes", "Walk", "WalkUnderArm", "WalkInHand"):
            steps = [pose(name, k / 40) for k in range(40)]
            for side, half in (("Left", 0), ("Right", 20)):
                def at(phase):
                    return steps[int(40 * phase + half) % 40]
                for phase in (.25, .30, .35, .40):
                    self.assertLess(bend(at(phase), side, "UpLeg", "Leg", "Foot"), 28, (name, side, phase, "stands on a straight leg"))
                self.assertGreater(max(bend(j, side, "UpLeg", "Leg", "Foot") for j in steps), 50, (name, side, "swings from a bent knee"))
                self.assertLess(ahead(at(.5), side, "UpLeg", "Leg"), -8 if name == "WalkShoes" else -4, (name, side, "pushes off behind"))
                self.assertGreater(rotate(at(0)[side + "Foot"][1], (0, 0, 1))[1], .2, (name, side, "lands on the heel"))
            head = [j["Head"][0] for j in steps]
            self.assertLess(max(x for x, _, _ in head) - min(x for x, _, _ in head), .07, (name, "the head stays over the way"))
        for side in ("Left", "Right"):
            swing = [ahead(pose("WalkShoes", k / 40), side, "Arm", "ForeArm") for k in range(40)]
            self.assertGreater(max(swing), 10, side)
            self.assertLess(min(swing), -18, side)
            bends = [bend(pose("WalkShoes", k / 40), side, "Arm", "ForeArm", "Hand") for k in range(40)]
            self.assertGreater(max(bends) - min(bends), 12, (side, "the elbow gives"))

    def test_skis_are_let_down_onto_the_snow_and_not_through_it(self):
        for k in range(9 * 24 + 1):
            joints = pose("PutOnSkis", k / (9 * 24))
            for side, _ in SIDES:
                at, turned = joints[side + "Ski"]
                self.assertGreater(min(add(at, rotate(turned, (0, 0, z)))[1] for z in (-.91, 1.01)), -.012, (k, side))

    def test_skis_are_put_on_and_lie_still_meanwhile(self):
        self.assertLess(step(pose("PutOnSkis", 1), pose("Queue", 0)), 1e-6)
        self.assertLess(step(pose("StandWithSkis", 0), pose("PutOnSkis", 0)), 1e-6)  # who waits with them can put them on
        for side, sign in SIDES:
            # Laid down once, and on the boot when it steps in.
            places = [pose("PutOnSkis", phase)[side + "Ski"] for phase in (.36, .45, .60, .72, .83)]
            self.assertLess(max(max(abs(a - b) for a, b in zip(place, places[0][0])) for place, _ in places), 1e-6, side)
            x, _, z = pose("PutOnSkis", .80)[side + "Foot"][0]
            self.assertLess(max(abs(x - places[0][0][0]), abs(z - places[0][0][2])), .02, side)
        # Carried, they are off the snow and out of the face.
        for name in ("Walk", "WalkUnderArm", "WalkInHand"):
            for k in range(8):
                joints = pose(name, k / 8)
                for side, _ in SIDES:
                    ski, turned = joints[side + "Ski"]
                    for z in (-.9, -.45, 0, .45, 1.0):
                        x, y, ahead = add(ski, rotate(turned, (0, 0, z)))
                        self.assertGreater(y, .03, (name, k))
                        away = sub((x, y, ahead), add(joints["Head"][0], (0, .10, .03)))
                        self.assertGreater(sqrt(dot(away, away)), .13, (name, k, side, z))

    def test_carried_skis_pass_beside_the_neck_and_lie_in_the_hand(self):
        def far(joints, joint, *offset):
            """From a place on a joint to the board of the nearer ski: 8.4 cm wide, 2.4 cm thick with what curves."""
            at = add(joints[joint][0], rotate(joints[joint][1], offset))
            out = []
            for side, _ in SIDES:
                ski, turned = joints[side + "Ski"]
                x, y, z = rotate(inverse(turned), sub(at, ski))
                off = max(abs(x) - .042, 0), max(abs(y - .010) - .012, 0), max(-.91 - z, z - 1.01, 0)
                out.append(sqrt(dot(off, off)))
            return min(out)

        # A roll collar with the edge of a hood round it is 14 cm wide on either side, a face with an ear 9.
        for name in ("Walk", "WalkUnderArm", "WalkInHand", "StandWithSkis", "PutOnSkis"):
            for k in range(1 if name == "PutOnSkis" else 16):
                joints = pose(name, k / 16)
                self.assertGreater(min(far(joints, "Neck", 0, y, 0) for y in (0, .04, .08)), .17, (name, k, "through the collar"))
                self.assertGreater(min(far(joints, "Head", *at) for at in ((0, .03, .15), (-.08, .05, 0), (0, .05, -.09))), .115, (name, k, "in the face"))
                self.assertLess(far(joints, "RightHand", *sub(JOINTS["RightPole"][1], JOINTS["RightHand"][1])), .045, (name, k, "out of the hand"))

    def test_skis_come_down_from_the_coach_in_both_hands(self):
        self.assertLess(step(pose("TakeSkis", 1), pose("StandWithSkis", 0)), 1e-6)
        begins, stands = pose("TakeSkis", 0), pose("Stand", 0)
        body = [name for name in begins if not name.endswith(("Ski", "Pole"))]
        self.assertLess(step({n: begins[n] for n in body}, {n: stands[n] for n in body}), 1e-6)
        for k in range(97):
            joints = pose("TakeSkis", k / 96)
            for side, _ in SIDES:
                ski, turned = joints[side + "Ski"]
                x, y, z = rotate(inverse(turned), sub(add(joints["Head"][0], rotate(joints["Head"][1], (0, .05, .03))), ski))
                off = max(abs(x) - .042, 0), max(abs(y - .010) - .012, 0), max(-.91 - z, z - 1.01, 0)
                self.assertGreater(sqrt(dot(off, off)), .15, (k, side, "past the head"))
                self.assertGreater(min(add(ski, rotate(turned, (0, 0, z)))[1] for z in (-.91, 1.01)), .02, (k, side))
                self.assertLess(ski[2], .56, (k, side, "into the coach"))
            if .27 < k / 96 < .64:
                for side, _ in SIDES:
                    hand = add(joints[side + "Hand"][0], rotate(joints[side + "Hand"][1], sub(JOINTS[side + "Pole"][1], JOINTS[side + "Hand"][1])))
                    ski, turned = joints["LeftSki"]
                    x, y, z = rotate(inverse(turned), sub(hand, ski))
                    self.assertLess(sqrt(max(abs(x) - .042, 0) ** 2 + max(abs(y) - .03, 0) ** 2), .11, (k, side, "lost"))

    def test_who_lies_in_the_snow_leaves_room_for_the_rescuer(self):
        # GuestCrowd's kBesideMetres, 2.6 m to the left, less half a skier with poles.
        for k in range(97):
            joints = pose("Lie", k / 96)
            for side, _ in SIDES:
                self.assertLess(max(pole_point(joints, side)[0], joints[side + "Hand"][0][0]), 2.0, (k, side))

    def test_nobody_sees_skis_with_who_has_none(self):
        for name, whole in (("OnFoot", "WalkShoes"), ("StandOnFoot", "Stand")):
            for k in range(9):
                joints, there = pose(name, k / 8), pose(whole, k / 8)
                for joint, (position, _) in joints.items():
                    if joint.endswith(("Ski", "Pole")):
                        self.assertLess(position[1], -4.0, (name, joint))
                    else:
                        self.assertLess(max(abs(a - b) for a, b in zip(position, there[joint][0])), 1e-9, (name, joint))

    def test_feet_seats_and_tools_stay_where_they_are(self):
        # A walking foot keeps its place on the ground until it leaves it.
        placed = [pose("WalkShoes", phase)["LeftFoot"][0][2] + WALK_LENGTH * phase for phase in (.12, .2, .28, .34)]
        self.assertLess(max(placed) - min(placed), .002)
        for name in ("Sit", "SitTalk", "Eat"):
            for eighth in range(9):
                x, y, z = pose(name, eighth / 8)["Hips"][0]
                self.assertLess(max(abs(x), abs(y - SEAT - .105), abs(z + BENCH_BEHIND)), .004, (name, eighth))
        # Whoever is on the sled lies on its floor, between sides 0.5 m apart; the skis hang outside on them.
        for eighth in range(8):
            joints = pose("OnSled", eighth / 8)
            for joint in ("Hips", "Chest"):
                self.assertLess(abs(joints[joint][0][1] - .165), .035, (joint, eighth))
            for joint, (position, _) in joints.items():
                if not joint.endswith(("Ski", "Pole")):
                    self.assertLess(abs(position[0]), .24, (joint, eighth))
                self.assertLess(abs(position[2]), 1.0, (joint, eighth))
            for side, sign in SIDES:
                for joint in ("Ski", "Pole"):
                    x, y, _ = joints[side + joint][0]
                    self.assertAlmostEqual(sign * x, STOWED, delta=.015)
                    self.assertTrue(.10 < y < .22, (joint, y))
        for sixteenth in range(16):
            joints = pose("Sled", sixteenth / 16)
            for side, sign in SIDES:
                hand, turned = joints[side + "Hand"]
                at = add(hand, rotate(turned, (sign * GRIP[0], GRIP[1], GRIP[2])))
                self.assertLess(sqrt(sum((a - b) ** 2 for a, b in zip(at, (sign * HANDLES[0], *HANDLES[1:])))), .035, sixteenth)
                self.assertLess(joints[side + "Pole"][0][2], -2.3, "its poles are on the sled")
            # Both hands stay on one shaft, as far apart as it was gripped.
            joints = pose("Shovel", sixteenth / 16)
            low, up = joints["LeftPole"][0], joints["RightPole"][0]
            shaft = rotate(joints["LeftPole"][1], unit(POLE_SHAFT))
            self.assertLess(sqrt(sum((a - b) ** 2 for a, b in zip(up, add(low, mul(shaft, SHOVEL_GRIP))))), .03, sixteenth)

    def test_ability_and_steepness_show(self):
        def over_a_turn(ability, steep, measure):
            return [measure(skier_pose(linked_turns(i / 24, ability / 3, steep)), i / 24) for i in range(24)]

        def feet(joints, _):
            return sqrt(sum((a - b) ** 2 for a, b in zip(joints["LeftFoot"][0], joints["RightFoot"][0])))

        for steep in (0, 1):
            apart = [sum(over_a_turn(ability, steep, feet)) / 24 for ability in range(4)]
            self.assertGreater(apart[0], 1.5 * apart[1], steep)  # a plough, a stem, skis together
            self.assertGreater(apart[1], 1.3 * apart[2], steep)
            self.assertGreater(apart[2], apart[3], steep)
            # A beginner is bent at the waist: the neck far ahead of the hips.
            bent = [sum(over_a_turn(ability, steep, lambda joints, _: joints["Neck"][0][2] - joints["Hips"][0][2])) / 24 for ability in range(4)]
            self.assertGreater(bent[0], 1.25 * bent[2], steep)
            # Only a parallel turn goes down and up, and a good skier shows it most.
            bob = [max(h) - min(h) for h in (over_a_turn(ability, steep, lambda joints, _: joints["Hips"][0][1]) for ability in range(4))]
            self.assertGreater(bob[2], 2 * bob[0], steep)
        # The legs lean out from under the body, an expert's furthest.
        def lean(joints, _):
            return abs(joints["Hips"][0][0] - .5 * (joints["LeftFoot"][0][0] + joints["RightFoot"][0][0]))

        leans = [max(over_a_turn(ability, 0, lean)) for ability in range(4)]
        self.assertGreater(leans[3], leans[2] + .01)
        self.assertGreater(leans[3], 1.4 * leans[1])
        # A beginner on steep ground sits lower and further back than on the nursery slope.
        for axis in (1, 2):
            gentle, hill = (sum(over_a_turn(0, steep, lambda joints, _, axis=axis: joints["Hips"][0][axis])) for steep in (0, 1))
            self.assertLess(hill / 24, gentle / 24 - .04)

        # An expert on steep ground faces straight down it while the skis go from side to side.
        manner = MANNERS["Expert", 1]

        def facing(joint):
            def turn(joints, phase):
                x, _, z = rotate(qmul(axis_angle((0, 1, 0), manner.heading(phase)), joints[joint][1]), (0, 0, 1))
                return degrees(x / sqrt(x * x + z * z))
            return max(abs(a) for a in over_a_turn(3, 1, turn))

        self.assertLess(facing("Chest"), 20)
        self.assertGreater(facing("LeftSki"), 25)

    def test_a_sideways_stance_needs_no_other_rig(self):
        # A snowboard comes with the 1980s: both boots across one board, the hips and shoulders with them.
        across = 1.15
        style = Style(height=.80, hip_yaw=across, yaw=across * .8, look=.1, pitch=.1,
                      left=Leg(x=0, z=-.24, yaw=across), right=Leg(x=0, z=.24, yaw=across + .25))
        joints = skier_pose(style)
        for side, z in (("Left", -.24), ("Right", .24)):
            x, y, ahead = joints[side + "Ski"][0]
            self.assertLess(max(abs(x), abs(y), abs(ahead - z)), 1e-6, side)
            knee, hip, foot = (joints[side + name][0] for name in ("Leg", "UpLeg", "Foot"))
            # The knees bend the way the toes point.
            bend = sub(knee, mul(add(hip, foot), .5))
            self.assertGreater(dot(unit(bend), (sin(across), 0, cos(across))), .5, side)

    def test_lift_clips_join_the_poses_they_come_between(self):
        # The game holds a phase of these clips, so nothing blends their ends.
        queue = pose("Queue", 0)
        for name, phase in (("Shuffle", 0), ("Shuffle", .5), ("Shuffle", 1), ("Wait", 0), ("Wait", .5), ("Wait", 1),
                            ("BoardBar", 0), ("BoardChair", 0)):
            self.assertLess(step(queue, pose(name, phase)), 1e-6, (name, phase))
        self.assertLess(step(pose("BoardBar", 1), pose("TBar", 0)), 1e-6)
        for board, ride in (("BoardBarRight", "TBarRight"), ("BoardRope", "RopeTow")):
            self.assertLess(step(pose(board, 1), pose(ride, 0)), 1e-6, board)
            self.assertLess(step(pose(board, 0), queue), 1e-6, board)
        # Each has a hand on what draws it up, on the side where that is.
        # Getting on, the hand is on it before it takes the rider along: it comes up from behind (LiftBoarding::Taking).
        for clip, side, beside, ahead, reach, takes in (("BoardBar", "Left", -.28, .16, 1.8, .87), ("BoardBarRight", "Right", .28, .16, 1.8, .87), ("BoardRope", "Right", .29, -.26, 1.25, .74)):
            for k in range(int(240 * takes), 241):
                x, _, z = pose(clip, k / 240)[side + "Pole"][0]
                still = 1 - (k / 120 - 1)
                self.assertLess(hypot(x + beside, z + ahead + reach * still * still), .06, (clip, k / 240))
        # Where the game puts the rider: that far beside and ahead of the carrier (PlaceRider in LiftVisuals.cpp), and
        # on a slope tilted with it, the skis ahead by the height they are held at (the same).
        for clip, side, beside, ahead, held, low, high in (("TBar", "Left", -.28, .16, .95, .95, 1.38), ("TBarRight", "Right", .28, .16, .95, .82, 1.35), ("RopeTow", "Right", .29, -.26, .80, .66, .96)):
            for slope in (0, .15, .30):
                tilt = atan(slope)
                for eighth in range(8):
                    x, y, z = pose(clip, eighth / 8)[side + "Pole"][0]
                    along, up = z * cos(tilt) - y * sin(tilt) + ahead + held * sin(tilt), y * cos(tilt) + z * sin(tilt) + held * sin(tilt) * slope
                    self.assertLess(hypot(x + beside, along), .06, (clip, slope, eighth))  # the stem hangs straight down
                    self.assertTrue(low < up < high, (clip, slope, eighth, up))
        self.assertLess(step(pose("BoardChair", 1), pose("Chair", 0)), 1e-6)
        # Each says something: its middle is not the pose it starts from.
        for name, phase in (("Shuffle", .25), ("Wait", .15), ("Wait", .65), ("BoardBar", .5), ("BoardChair", .5)):
            self.assertGreater(step(queue, pose(name, phase)), .05, (name, phase))
        self.assertGreater(step(pose("Attendant", 0), pose("AttendantHelp", .25)), .4)
        for clip in (clip for clip in CLIPS if clip.name in ("Shuffle", "Wait", "BoardBar", "BoardChair", "BoardBarRight", "BoardRope", "Attendant", "AttendantHelp")):
            frames = int(clip.seconds * 60)
            for frame in range(frames):
                self.assertLess(step(pose(clip.name, frame / frames), pose(clip.name, (frame + 1) / frames)), .045 if clip.name == "Shuffle" else .032,  # a pole swung ahead
                                (clip.name, frame))

    def test_whoever_hands_out_a_t_bar_has_its_end_in_the_hand(self):
        # At 3 m/s, from where it is taken out of the air to where it is let go behind the riders.
        for k in range(181):
            seconds = k / 60
            joints = pose("AttendantBar", seconds / 3)
            position, rotation = joints["LeftHand"]
            fist = add(position, rotate(rotation, GRIP))
            if BAR_TAKEN <= seconds <= BAR_GIVEN:
                self.assertLess(length(sub(fist, bar_end(seconds))), .005, seconds)
                # Round the wood, which lies along +Z here, and not along it.
                self.assertGreater(abs(rotate(rotation, unit(POLE_SHAFT))[2]), .80, seconds)
                forearm = unit(sub(position, joints["LeftForeArm"][0]))
                self.assertGreater(dot(forearm, unit(rotate(rotation, GRIP))), .5, (seconds, "the wrist"))
        self.assertGreater(ROPE_SPEED * (BAR_GIVEN - BAR_TAKEN), 1.0)  # metres

    def test_somebody_at_ease_stands_on_one_leg_and_is_never_still(self):
        rest = pose("Attendant", 0)
        hips, feet = rest["Hips"][0][0], [rest[side + "Foot"][0][0] for side in ("Left", "Right")]
        self.assertLess(abs(hips - feet[0]), .06)
        self.assertGreater(abs(hips - feet[1]), .18)
        others = set()
        for scene in range(4):
            sways = [pose("Attendant", (scene + k / 40) / 4) for k in range(41)]
            others.add(min(joints["Hips"][0][0] for joints in sways) < -.02)  # over onto the other leg
            for k in range(2, 38):
                self.assertGreater(step(sways[k], sways[k + 1]), .0004, (scene, k))
        self.assertIn(True, others)

    def test_two_side_by_side_keep_their_arms_to_themselves(self):
        # Of two who stand and ride .56 m apart nobody reaches past the middle but with the hand on the stem, one above
        # the other: getting on and riding the T-bar, and on the double chair.
        def arm(joints, side, beside):
            chain = [add(joints[side + joint][0], (beside, 0, 0)) for joint in ("Arm", "ForeArm", "Hand", "Pole")]
            return list(zip(chain, chain[1:], (.060, .050, .045)))

        def between(a, b, c, d):
            points = lambda p, q: [mix3(p, q, i / 12) for i in range(13)]
            return min(length(sub(p, q)) for p in points(a, b) for q in points(c, d))

        def room(one, other, phase, wider=0.0):
            near = arm(pose(one, phase), "Left", -.28 - wider), arm(pose(other, phase), "Right", .28 + wider)
            return min(between(a, b, c, d) - r - q for a, b, r in near[0] for c, d, q in near[1])

        for one, other in (("BoardBar", "BoardBarRight"), ("TBar", "TBarRight"), ("BoardChair", "BoardChair"), ("Chair", "Chair")):
            for k in range(49):
                # Until the arms are by the hips they stand further apart (AcrossOnMark in LiftBoarding.cpp).
                wider = .14 * (1 - ease(k / 24)) if one.startswith("Board") else 0
                self.assertGreater(room(one, other, k / 48, wider), -.005, (one, k))
        self.assertLess(room("Queue", "Queue", 0), 0)  # control: why they do

    def test_a_step_is_long_and_the_poles_stand(self):
        # It was half a metre a cycle, five steps a second, with both points dragged through the snow.
        self.assertGreaterEqual(SHUFFLE_LENGTH, 1.5)
        lifted = {"Left": 0, "Right": 0}
        stands = {"Left": 0, "Right": 0}
        for k in range(120):
            now, later = (pose("Shuffle", (k + i) / 120) for i in (0, 1))
            for side, _ in SIDES:
                a, b = pole_point(now, side), pole_point(later, side)
                lifted[side] = max(lifted[side], a[1])
                if max(a[1], b[1]) < .0045:
                    self.assertLess(abs(b[2] - a[2] + SHUFFLE_LENGTH / 120), .004, (side, k))  # where it is, in the snow
                    stands[side] += 1
        for side, _ in SIDES:
            self.assertGreater(lifted[side], .08)
            self.assertGreater(stands[side], 40)

    def test_a_side_step_leaves_no_ski_dragging(self):
        # Onto the mark of a lift: people slid a metre sideways with both skis on the snow.
        rests = {"Left": 0, "Right": 0}
        for k in range(120):
            now, later = (pose("SideStep", (k + i) / 120) for i in (0, 1))
            for side, _ in SIDES:
                a, b = now[side + "Ski"][0], later[side + "Ski"][0]
                if max(a[1], b[1]) < .006:
                    self.assertLess(abs(b[0] - a[0] + SIDE_LENGTH / 120), .007, (side, k))
                    rests[side] += 1
            self.assertLess(min(now[side + "Ski"][0][1] for side, _ in SIDES), .010, k)
        self.assertGreater(min(rests.values()), 55)

    def test_the_clips_held_by_phase_begin_and_end_in_their_neighbours(self):
        queue, straight = pose("Queue", 0), pose("Straight", 0)
        for phase in (0, 1):
            self.assertLess(step(pose("SideStep", phase), queue), 1e-6)
            self.assertLess(step(pose("GlideOut", phase), straight), 1e-6)
        for k, ride in enumerate(LETS_GO):
            self.assertLess(step(pose("GetOff", k / 4), pose(ride, 0)), 1e-6, ride)
            self.assertLess(step(pose("GetOff", (k + .5) / 4), straight), 1e-6, ride)
        for k, fall in enumerate(LIES):
            for u in (0, .98):
                self.assertLess(step(pose("Lie", (k + u) / 4), pose(fall, 1)), .01, (fall, u))
            self.assertGreater(max(step(pose("Lie", (k + u / 20) / 4), pose(fall, 1)) for u in range(20)), .05, fall)
        for fall, k in (("FallForward", 0), ("FallTumble", 1), ("FallSpin", 2)):  # LiesAs in GuestCrowd.cpp
            self.assertLess(step(pose(fall, 1), pose(LIES[k], 1)), .01, fall)
        # Stances, each clearly another one.
        stances = [queue, *(pose("AtEase", (way + .42) / 6) for way in range(6))]
        for i, one in enumerate(stances):
            if i:
                self.assertLess(step(pose("AtEase", (i - 1) / 6), queue), 1e-6, i)
            for k, other in enumerate(stances[:i]):
                self.assertGreater(max(sqrt(sum((a - b) ** 2 for a, b in zip(one[joint][0], other[joint][0]))) for joint in one if not joint.endswith(("Ski", "Pole"))), .14 if k == 0 else .20, (i, k))

    def test_two_on_a_t_bar_have_room_for_their_arms(self):
        # Side by side, 0.28 m to either side of the stem: one hand over the other, elbows down beside the ribs.
        for eighth in range(8):
            left, right = pose("TBar", eighth / 8), pose("TBarRight", eighth / 8)
            one, other = add(left["LeftPole"][0], (-.28, 0, 0)), add(right["RightPole"][0], (.28, 0, 0))
            self.assertGreater(abs(one[1] - other[1]), .12)
            for a, b in (("LeftArm", "LeftForeArm"), ("LeftForeArm", "LeftHand")):
                for c, d in (("RightArm", "RightForeArm"), ("RightForeArm", "RightHand")):
                    p, q = (tuple(add(left[n][0], (-.28, 0, 0)) for n in (a, b))), (tuple(add(right[n][0], (.28, 0, 0)) for n in (c, d)))
                    near = min(sqrt(sum((x - y) ** 2 for x, y in zip(add(mul(p[0], 1 - s / 10), mul(p[1], s / 10)), add(mul(q[0], 1 - t / 10), mul(q[1], t / 10))))) for s in range(11) for t in range(11))
                    self.assertGreater(near, .09, (a, c))  # two sleeves
            self.assertLess(left["LeftForeArm"][0][1], left["LeftArm"][0][1] + .02)
            self.assertLess(right["RightForeArm"][0][1], right["RightArm"][0][1] - .08)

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
                if name == "TBar":
                    glove = skier_pose(style, root, heading)["LeftPole"][0]
                    gap = [g + aside - c - s for g, aside, c, s in zip(glove, (lane, 0, 0), carrier, PREVIEW_STEM)]
                    self.assertLess(hypot(*gap), .05, t)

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
                joints = skier_pose(style, root, heading)
                lowest = []
                for joint, (vertices, edges) in soles.items():
                    position, orientation = joints[joint]
                    posed = [add(position, rotate(orientation, point)) for point in vertices]
                    clearances = [snow_clearance(point, faces) for point in posed]
                    closest = min(min(clearances), min(crest_clearances(posed, edges, faces), default=float("inf")))
                    # One ski may be light in a turn, never both.
                    self.assertTrue(-.005 <= closest <= .045, (ability, frame, joint, closest))
                    lowest.append(closest)
                    if frame == 0:
                        # A straight ski bridges the convex crest. The sole stays
                        # within tolerance and the tail stays near the approach.
                        tail = min(height for point, height in zip(vertices, clearances) if point[2] < -.82)
                        self.assertLess(tail, .18, (ability, joint))
                self.assertLess(min(lowest), .025, (ability, frame))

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
                    position, orientation = skier_pose(style, root, heading)[joint]
                    posed = [add(position, rotate(orientation, point)) for point in vertices]
                    crossings = list(crest_clearances(posed, edges, faces))
                    self.assertTrue(crossings, (ability, seconds, joint))
                    self.assertGreaterEqual(min(crossings), .0015, (ability, seconds, joint))

    def test_snowplough_shovels_stay_apart(self):
        for clip in ("Snowplough", "SnowploughLeft", "SnowploughRight", "TurnsBeginner", "TurnsBeginnerSteep", "TurnsIntermediate"):
            for frame in range(25):
                joints = pose(clip, frame / 24)
                for z, halfwidth in ((.77, .048), (.88, .046), (.97, .033), (1.01, .008)):
                    edges = []
                    for side, sign in SIDES:
                        position, orientation = joints[side + "Ski"]
                        edges.append(add(position, rotate(orientation, (-sign * halfwidth, .04, z)))[0])
                    self.assertGreater(edges[0] - edges[1], .025, (clip, frame, z))


if __name__ == "__main__":
    unittest.main()
