"""The lifts of film_people.py: people getting on and off, with the real stations, carriers and ropes (#1748).

Where everybody stands, when they get on and how a carrier takes them is the game's own rule, ported from
Source/Kestrel/Presentation/LiftBoarding.cpp, so that a film shows what the game does. The numbers are its
numbers. Change them there first; this file only films them. Engine metres: +Y up, +Z up the line, the wheel's axle at the origin.
"""

import math
from pathlib import Path

import bpy
import numpy as np
from mathutils import Matrix

import film_people as film
from skier_pose import ease, mix, skier_pose

MASK = (1 << 64) - 1


def unit(person, salt):
    v = (person ^ (salt * 0xD6E8FEB86659FD93 & MASK)) + 0x9E3779B97F4A7C15 & MASK
    v = (v ^ v >> 30) * 0xBF58476D1CE4E5B9 & MASK
    v = (v ^ v >> 27) * 0x94D049BB133111EB & MASK
    return ((v ^ v >> 31) >> 40) / (1 << 24)


# ── The lifts ────────────────────────────────────────────────────────────────
# half gauge, seats, rope speed and spacing, rope height at the station and on a tower, where the guide wheels stand, the
# way of the queue and to the mark, the mark, how far a rider is ahead of the grip, how long it is taken, the attendant.

WOOD = (.86, .58, .20)


def lifts():
    g = .9
    tow = dict(folder="RopeTow", names=("RopeTowDrive", "RopeTowPost", None, "RopeTowReturn"), g=g, seats=1, speed=2.5, spacing=15.0, rope=1.0, tower=1.12, level=1.35, first=14.0,
               queue=[(g + .42, -1.4), (g + .60, -3.2), (g + 1.90, -6.5), (g + 1.90, -400)], path=[(g + .42, 0, -1.4, 0), (g + .42, 0, 1.2, 0), (g + 1.05, 0, 2.6, 0)],
               mark=(g, 0, 2.2, 0), forward=-.26, take=1.0, helper=(g - .75, 0, 2.5, 0), release=-3.2, out=[(g + .29, 0, -3.2, 0), (g + .29, 0, -2.2, 0), (g + 1.0, 0, -1.55, 0), (g + 3.0, 0, -1.3, 0)])
    g = 1.5
    bar = dict(folder="TBar", names=("TBarValleyStation", "TBarTower", "TBarCarrier", "TBarTopStation"), g=g, seats=2, speed=3.0, spacing=24.0, rope=5.0, tower=7.41, level=2.05, first=26.0,
               queue=[(g + .25, -1.2), (g + .60, -2.4), (g + 1.10, -3.6), (g + 2.10, -6.5), (g + 2.10, -400)], path=[(g + .25, 0, -1.2, 0), (g + .20, 0, .6, 0), (g + .85, 0, g + .6, 0)],
               mark=(g, 0, g + .8, 0), forward=.12, take=1.2, helper=(g - .95, 0, g + .4, 0), release=-1.2, out=[(g, 0, -1.2, 0), (g, 0, .2, 0), (g + 1.1, 0, .85, 0), (g + 3.2, 0, 1.1, 0)])
    g = 1.2
    one = dict(folder="SingleChair", names=("SingleChairValleyStation", "SingleChairTower", "SingleChairCarrier", "SingleChairTopStation"), g=g, seats=1, speed=2.0, spacing=15.0, rope=3.2, tower=8.91,
               level=1.77, first=30.0, queue=[(3.3, 5.0), (3.6, 2.0), (4.4, -3.0), (4.4, -400)], path=[(3.3, 0, 5.0, 0), (1.9, 0, 5.2, 0), (1.75, .62, 4.1, 1), (1.85, .62, 2.7, 1)],
               mark=(g, .62, 2.5, 1), forward=-.42, take=.8, helper=(.45, .62, 3.3, 1), release=-3.5,
               out=[(g, .62, -3.5, 1), (g + .2, .62, -3.2, 1), (2.55, .62, -3.12, 1), (4.7, 0, -3.12, 0), (6.2, 0, -3.1, 0)])
    g = 2.1
    two = dict(folder="DoubleChair", names=("DoubleChairValleyStation", "DoubleChairTower", "DoubleChairCarrier", "DoubleChairTopStation"), g=g, seats=2, speed=2.2, spacing=18.0, rope=3.6, tower=10.91,
               level=2.70, first=32.0, queue=[(4.9, .4), (5.3, -1.6), (6.4, -5.0), (6.4, -400)],
               path=[(4.9, 0, .4, 0), (4.2, 0, .73, 0), (3.4, .46, .73, 1), (2.6, .46, .80, 1), (2.6, 1.06, 1.50, 1), (2.75, 1.06, 2.10, 1)],
               mark=(g, 1.06, 2.3, 1), forward=-.42, take=.8, helper=(1.25, 1.06, 3.0, 1), release=-2.6,
               out=[(g, 1.06, -2.6, 1), (g + .2, 1.06, -2.2, 1), (3.4, 1.06, -2.08, 1), (5.95, 0, -2.08, 0), (7.4, 0, -2.0, 0)])
    return {"rope-tow": tow, "t-bar": bar, "single-chair": one, "double-chair": two}


class Way:
    """A polyline whose corners are rounded and whose ends are exact: LiftBoarding::Way."""

    def __init__(self, points):
        self.p = np.array(points, float)
        self.along = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(self.p[:, :3], axis=0), axis=1))])
        self.length = self.along[-1]

    def on(self, d):
        return np.array([np.interp(d, self.along, self.p[:, k]) for k in range(4)])

    def at(self, d):
        d = min(max(d, 0), self.length)
        reach = min(.6, d, self.length - d)
        place = .5 * (self.on(d - reach) + self.on(d + reach))
        step = max(reach, .05)
        way = self.on(d + step) - self.on(d - step)
        return place, math.atan2(way[0], way[2])


def seat_across(lift, seat):
    return .29 if lift["folder"] == "RopeTow" else 0 if lift["seats"] == 1 else (-.28, .28)[seat]


def on_this_side(lift, k, clip):
    """GuestCrowd's OnThisSide: the hand that has the stem or the handle."""
    if lift["folder"] == "RopeTow":
        return {"TBar": "RopeTow", "BoardBar": "BoardRope"}.get(clip, clip)
    if lift["folder"] == "TBar" and k % 2:
        return {"TBar": "TBarRight", "BoardBar": "BoardBarRight"}.get(clip, clip)
    return clip


def turn(a, b, w):
    return a + math.remainder(b - a, math.tau) * w


class Station:
    """The valley station's people: LiftBoarding's Waiting, Taking and AttendantShare for a queue in which nobody misses a seat."""
    LATER, WAVE, WAVE_MOST, SHUFFLE, BESIDE, STEP_FROM, STEP_TO = .7, .12, 2.6, 1.2, 3.6, 2.6, 1.4

    def __init__(self, lift, people, first_pass):
        self.lift, self.people = lift, people
        self.queue = Way([(x, 0, z, 0) for x, z in lift["queue"]])
        self.path = Way(lift["path"])
        self.interval = lift["spacing"] / lift["speed"]
        lead = self.BESIDE + (self.path.length + 1) / 1.1
        self.passes = [first_pass + self.interval * (k // lift["seats"]) for k in range(people)]
        self.leaves = [p - lead + (self.LATER if k % lift["seats"] else 0) for k, p in enumerate(self.passes)]
        self.reach = .5 * lift["speed"] * lift["take"]

    def ahead(self, k, t):
        left = float(k)
        for n in range(k):
            since = t - self.leaves[n] - min(self.WAVE_MOST, self.WAVE * (k - n))
            if since > 0:
                left -= 1 if since >= self.SHUFFLE else ease(since / self.SHUFFLE)
        return max(left, 0)

    def place(self, k, ahead):
        widened = ease((ahead - 2) / 8)
        spread = .35 if self.lift["seats"] > 1 else 0
        across = mix(spread if k % 2 else -spread, .95 * (-1.5, .5, -.5, 1.5)[k % 4], widened)
        untidy = min(max(.5 * ahead, 0), 1)
        a, b = unit(k + 11, 21), unit(k + 11, 22)
        across += untidy * .24 * (a - .5)
        head, tail = 1.6 / min(self.lift["seats"], 2), .4
        x = min(max((ahead - 2) / 8, 0), 1)
        distance = head * ahead + (tail - head) * (8 * (x ** 3 - .5 * x ** 4) + max(ahead - 10, 0)) + untidy * .24 * (b - .5)
        at, yaw = self.queue.at(distance)
        yaw += math.pi
        at = at + [across * math.cos(yaw), 0, -across * math.sin(yaw), 0]
        return at, math.remainder(yaw + untidy * .35 * (.5 * (a + b) - .5), math.tau)

    def stands(self, k, a, b):
        """Whether that person stays where it is from a to b."""
        return self.leaves[k] >= b and all(not (self.leaves[n] + min(self.WAVE_MOST, self.WAVE * (k - n)) < b and
                                                self.leaves[n] + min(self.WAVE_MOST, self.WAVE * (k - n)) + self.SHUFFLE > a) for n in range(k))

    def waits(self, k, t):
        """(place, yaw, clip, phase) of the k-th person, or nothing once the carrier has it."""
        ahead = self.ahead(k, t)
        if t < self.leaves[k]:
            at, yaw = self.place(k, ahead)
            step = ahead - math.floor(ahead)
            if 1e-4 < step < 1 - 1e-4:
                return at, yaw, "Shuffle", 1 - step
            every = 7 + 5 * unit(k, 23)
            begun = (math.floor(t / every + unit(k, 24)) - unit(k, 24)) * every
            if begun <= t < begun + 3 and self.stands(k, begun, begun + 3):
                clip, first = (("Wait", 0), ("Wait", .5), ("WaitCold", 0), ("WaitCold", .5))[int(4 * unit(k + int(begun), 26))]
                return at, yaw, clip, first + (t - begun) / 6
            return at, yaw, "Queue", (t + 10 * unit(k, 3)) / 3.2 % 1
        seats, seat = self.lift["seats"], k % self.lift["seats"]
        side = 0 if seats == 1 else 1 if k % 2 else -1
        left = self.ahead(k, self.leaves[k])
        arrive = self.passes[k] - self.BESIDE + (self.LATER if seat else 0)
        nose = np.array([0, 0, -side * .45, 0])

        def abreast(at, yaw, w):
            return at + [side * .3 * w * math.cos(yaw), 0, -side * .3 * w * math.sin(yaw), 0]

        if t < arrive:
            start, facing = self.place(k, left)
            way = Way([start, *self.lift["path"]])
            share = ease((t - self.leaves[k]) / (arrive - self.leaves[k]))
            gone = share * way.length
            at, yaw = way.at(gone)
            at = abreast(at, yaw, ease(gone)) + nose * ease((gone - way.length + 1.2) / 1.2)
            yaw = turn(turn(facing, yaw, ease(gone / .6)), 0, ease((gone - way.length + .7) / .7))
            begun = 1 - (left - math.floor(left))
            phase = mix(begun, math.ceil(begun + way.length / .55), share)
            return at, yaw, "Shuffle", phase % 1
        end, facing = self.path.at(self.path.length)
        beside = abreast(end, facing, 1) + nose
        mark = np.array(self.lift["mark"], float) + [seat_across(self.lift, seat), 0, 0, 0]
        step = (t - self.passes[k] + self.STEP_FROM) / (self.STEP_FROM - self.STEP_TO)
        if step < 1:
            return mix(beside, mark, ease(step)), 0, "Shuffle" if step > 0 else "Queue", ease(step) if step > 0 else 0
        clip = "BoardChair" if self.lift["folder"].endswith("Chair") else "BoardBar"
        return mark, 0, clip, .5 * min(max((t - self.passes[k] + self.STEP_TO) / (self.STEP_TO - .2), 0), 1)

    def taken(self, k, along):
        """Once its carrier is `along` metres up the line: the place on its own feet, and how much the carrier has of it."""
        mark = np.array(self.lift["mark"], float) + [seat_across(self.lift, k % self.lift["seats"]), 0, 0, 0]
        s = min(max((along - (mark[2] - self.reach)) / (2 * self.reach), 0), 1)
        return mark + [0, 0, self.reach * s * s, 0], s

    def helps(self, t):
        meet = (self.lift["mark"][2] - self.lift["forward"]) / self.lift["speed"]
        for p in self.passes[::self.lift["seats"]]:
            share = (t - p - meet + 1.4) / 3
            if 0 < share < 1:
                return .5 + .5 * share
        return 0


# ── The film ─────────────────────────────────────────────────────────────────

def ground(z):
    """The snow: level at the station, then up the hill; behind it, level."""
    return .16 * 3 * math.log(1 + math.exp((z - 9) / 3)) if z < 60 else .16 * (z - 9)


class Rope:
    """The rope of a line that goes up from the valley (sign 1) or comes up to the top (sign -1), and its wheel."""

    def __init__(self, lift, sign):
        self.lift, self.sign = lift, sign
        self.hill = ground if sign > 0 else lambda z: -ground(-z)

    def height(self, z):
        lift, z = self.lift, z * self.sign
        first = self.sign * self.hill(self.sign * lift["first"]) + lift["tower"] * 1.0
        if self.sign < 0:
            first = self.hill(-lift["first"]) + lift["tower"]
        if z <= lift["level"]:
            return lift["rope"]
        span = lift["first"] - lift["level"]
        u = (z - lift["level"]) / span
        slope = (first - lift["rope"]) / span
        rounded = 1 - math.exp(-(z - lift["level"]) / 1.2)
        return lift["rope"] + slope * (z - lift["level"]) * rounded - (.018 * span * 4 * u * (1 - u) * rounded if u < 1 else 0)

    def grip(self, arc):
        """Where the grip is `arc` metres past the wheel on the way up: round the wheel and down the other side."""
        g = self.lift["g"]
        z = arc * self.sign
        if self.sign > 0:
            if arc >= 0:
                return np.array([g, self.height(arc), arc]), 0
            if arc > -math.pi * g:
                a = arc / g
                return np.array([g * math.cos(a), self.lift["rope"], g * math.sin(a)]), a
            back = -arc - math.pi * g
            return np.array([-g, self.height(back), back]), math.pi
        if arc <= 0:
            return np.array([g, self.height(arc), arc]), 0
        if arc < math.pi * g:
            a = arc / g
            return np.array([g * math.cos(a), self.lift["rope"], g * math.sin(a)]), a
        back = -(arc - math.pi * g)
        return np.array([-g, self.height(back), back]), math.pi


def load(path):
    """A static model as one object, in its own frame."""
    before = set(bpy.data.objects)
    bpy.ops.import_scene.gltf(filepath=str(path))
    new = [o for o in bpy.data.objects if o not in before]
    root = bpy.data.objects.new(path.stem, None)
    bpy.context.scene.collection.objects.link(root)
    for thing in new:
        if thing.parent not in new:
            thing.parent = root
    return root, [o for o in new if o.type == "MESH"]


def copy_of(root, meshes):
    if not meshes:
        twin = root.copy()
        bpy.context.scene.collection.objects.link(twin)
        return twin, []
    twin = bpy.data.objects.new(root.name, None)
    bpy.context.scene.collection.objects.link(twin)
    out = []
    for mesh in meshes:
        thing = mesh.copy()
        thing.data = mesh.data.copy()
        thing.parent = twin
        bpy.context.scene.collection.objects.link(thing)
        out.append(thing)
    return twin, out


def frame_at(place, yaw=0.0):
    c, s = math.cos(yaw), math.sin(yaw)
    m = np.eye(4)
    m[:3, :3], m[:3, 3] = [[c, 0, s], [0, 1, 0], [-s, 0, c]], place[:3]
    return m


def on_snow(place, yaw, hill, share=1.0):
    """Somebody on skis there: pitched along the snow, and lifted so that it goes through the skis nowhere. `share`: how
    much of them the snow carries, not a deck or a chair."""
    ahead = np.array([math.sin(yaw), 0, math.cos(yaw)])
    rises = {q: hill(place[2] + q * ahead[2]) - hill(place[2]) for q in (-.9, -.45, 0, .45, .97)}
    slope = share * (rises[.97] - rises[-.9]) / 1.87
    m = frame_at(place, yaw)
    m[1, 3] += share * max(rise - slope * q for q, rise in rises.items())
    c, s = math.cos(math.atan(slope)), math.sin(math.atan(slope))
    m[:3, :3] = m[:3, :3] @ [[1, 0, 0], [0, c, s], [0, -s, c]]
    return m


class Bar:
    """A T-bar's cable pays out: what hangs below SHANK goes down as one, the cable between stretches (LiftVisuals.h)."""
    DRUM, SHANK = 1.54, 1.62

    def __init__(self, meshes):
        self.meshes = [(m, np.array([v.co for v in m.data.vertices])) for m in meshes]

    def pay(self, metres):
        for mesh, points in self.meshes:
            moved = points.copy()
            moved[:, 2] -= metres * np.clip((-self.DRUM - points[:, 2]) / (self.SHANK - self.DRUM), 0, 1)
            mesh.data.vertices.foreach_set("co", moved.ravel())
            mesh.data.update()


def snow(sign):
    zs = np.linspace(-45, 70, 116) * sign
    hill = ground if sign > 0 else lambda z: -ground(-z)
    points = [tuple(film.TO_BLENDER @ (x, hill(z), z)) for z in zs for x in (-60, 60)]
    faces = [(2 * i, 2 * i + 1, 2 * i + 3, 2 * i + 2) if sign > 0 else (2 * i, 2 * i + 2, 2 * i + 3, 2 * i + 1) for i in range(len(zs) - 1)]
    mesh = bpy.data.meshes.new("snow")
    mesh.from_pydata(points, [], faces)
    mesh.polygons.foreach_set("use_smooth", [True] * len(faces))
    made, _ = film.snow_material()
    mesh.materials.append(made)
    bpy.context.scene.collection.objects.link(bpy.data.objects.new("snow", mesh))


def rope_tube(rope):
    lift = rope.lift
    curve = bpy.data.curves.new("rope", "CURVE")
    curve.dimensions, curve.bevel_depth, curve.bevel_resolution = "3D", .014, 2
    arcs = np.concatenate([np.linspace(-math.pi * lift["g"] - 45, -math.pi * lift["g"], 60), np.linspace(-math.pi * lift["g"], 0, 24), np.linspace(0, 45, 60)]) * rope.sign
    line = curve.splines.new("POLY")
    line.points.add(len(arcs) - 1)
    for p, arc in zip(line.points, arcs):
        p.co = (*(film.TO_BLENDER @ rope.grip(arc)[0]), 1)
    made = bpy.data.materials.new("rope")
    made.use_nodes = True
    made.node_tree.nodes["Principled BSDF"].inputs["Base Color"].default_value = (.05, .05, .055, 1)
    curve.materials.append(made)
    bpy.context.scene.collection.objects.link(bpy.data.objects.new("rope", curve))


def film_lift(scene, camera, bodies, fps, kind, models):
    """Three shots: getting on at eye height, the next ones from the game's distance, getting off at the top."""
    lift = lifts()[kind]
    folder = Path(models) / lift["folder"]
    chair = lift["folder"].endswith("Chair")
    people = 7 if lift["seats"] == 1 else 9
    first = 4.6
    valley = Station(lift, people, first)
    clips = film.CLIPS
    looks = ("", "GarnetSky", "HarrowOat", "LodenGentian", "Garnet", "FjordAmber", "LodenRust", "Harrow", "GarnetMoss")

    def built(sign):
        """One end of the line in a collection of its own."""
        rope = Rope(lift, sign)
        snow(sign)
        rope_tube(rope)
        for name, where in ((lift["names"][0 if sign > 0 else 3], (0, 0, 0)), (lift["names"][1], (0, rope.hill(sign * lift["first"]), sign * lift["first"]))):
            # The snowy one is the whole building again: both together would shade each other black.
            snowy = folder / (name + "Snow.gltf")
            root, _ = load(snowy if snowy.exists() else folder / (name + ".gltf"))
            film.put(root, frame_at(where))
        carriers = []
        handle = folder / ((lift["names"][2] or "RopeTowHandle") + ".gltf")
        if handle.exists():
            root, meshes = load(handle)
        else:  # LiftVisuals.cpp builds this one from three boxes
            root = film.stand_in([((.16, .16, .28), (0, 0, 0), WOOD), ((.06, .30, .06), (0, -.19, 0), WOOD), ((.46, .09, .09), (0, -.35, 0), WOOD)])
            meshes = []
        for _ in range(6):
            twin, own = copy_of(root, meshes)
            carriers.append((twin, Bar(own) if lift["folder"] == "TBar" else None))
        models_only.update((root, *meshes))
        return rope, carriers

    collections, models_only = {}, set()
    for sign in (1, -1):
        before = set(bpy.data.objects)
        ends = built(sign)
        guests = [bodies(looks[k % len(looks)], False) for k in range(people)]
        crowd = [(body, body.person()) for body in guests]
        helper = bodies("HarrowPeat", False)
        collections[sign] = ends, crowd, (helper, helper.person()), [o for o in bpy.data.objects if o not in before]

    def ride(k, along_seconds):
        share = along_seconds / clips["Chair" if chair else "TBar"].seconds
        return "Chair" if chair else "TBar", share % 1

    def carried(rope, k, arc):
        grip, yaw = rope.grip(arc)
        place = grip + [seat_across(lift, k % lift["seats"]), -2.40 if chair else 0, lift["forward"]]
        if not chair:
            # Hand and hips stay at the carrier, so on a slope the skis are ahead (PlaceRider in LiftVisuals.cpp).
            slope = (rope.hill(place[2] + 1) - rope.hill(place[2] - 1)) / 2
            way = place[2] - valley.lift["mark"][2] - valley.reach if rope.sign > 0 else lift["release"] - place[2]
            place[2] += ease(way / 4) * (.80 if lift["folder"] == "RopeTow" else .95) * math.sin(math.atan(slope))
            place[1] = rope.hill(place[2])
        return place, yaw

    def valley_person(rope, k, t):
        since = t - valley.passes[k]
        if since < 0 or lift["speed"] * since + lift["forward"] <= valley.lift["mark"][2] - valley.reach:
            at, yaw, clip, phase = valley.waits(k, t)
            return (at[0], at[1] + (1 - at[3]) * rope.hill(at[2]), at[2]), yaw, clip, phase
        arc = lift["speed"] * since
        place, yaw = carried(rope, k, arc)
        own, s = valley.taken(k, place[2])
        if s < 1:
            return (mix(own[0], place[0], s), mix(own[1] + (1 - own[3]) * rope.hill(own[2]), place[1], s), own[2]), 0, "BoardChair" if chair else "BoardBar", .5 + .5 * s
        taken = (valley.lift["mark"][2] + valley.reach - lift["forward"]) / lift["speed"]
        return (place, yaw, *ride(k, since - taken))

    out = Way(lift["out"])
    stop = 2 * out.length / lift["speed"]

    def top_person(rope, k, t):
        arc = lift["speed"] * (t - 3.4 - valley.interval * (k // lift["seats"]))
        ahead = arc + lift["forward"] - lift["release"]
        place, yaw = carried(rope, k, min(arc, 0))
        if ahead < 0:
            return (place, yaw, *ride(k, ahead / lift["speed"])) if arc > -44 else None
        since = ahead / lift["speed"]
        u = min(since, stop)
        gone = lift["speed"] * u - .5 * lift["speed"] * u * u / stop
        at, way = out.at(gone)
        apart = 0 if lift["folder"] == "RopeTow" else seat_across(lift, k % lift["seats"])
        way *= ease(gone / .6)
        own = np.array([at[0] + apart * math.cos(way), at[1], at[2] - apart * math.sin(way)])
        w = ease(since / .4)
        if since > stop + 1.2:  # over to where others wait, out of the way of the next
            own = own + np.array([.9 * k, 0, -1.2 - .5 * (k % 2)]) * ease((since - stop - 1.2) / 4)
        clip = ("BoardChair" if chair else "BoardBar", 1 - since / 1.2) if since < 1.2 else ("Queue", (since / 3.2) % 1)
        return (tuple(mix(place, own, w)), way * w, *clip)

    def on_the_snow(rope, place, clip):
        """0 on a deck or in a chair, 1 with the skis on the snow."""
        return 0 if clip == "Chair" else 1 - ease((place[1] - rope.hill(place[2]) - .02) / .10)

    shots = [(1, 0.0, 7.6), (1, 7.6, 7.0), (-1, 0.0, 8.4)]  # which end, from which second, how long
    total = int(sum(s[2] for s in shots) * fps)

    def show(frame):
        t = frame / fps
        for sign, begins, seconds in shots:
            if t < seconds or (sign, begins, seconds) == shots[-1]:
                break
            t -= seconds
        number = shots.index((sign, begins, seconds))
        now = begins + t
        for other, (_, _, _, things) in collections.items():
            for thing in things:
                thing.hide_viewport = other != sign
                thing.hide_render = other != sign or thing in models_only
        (rope, carriers), crowd, (helper, helper_thing), _ = collections[sign]
        base = lift["speed"] * (now - (first if sign > 0 else 3.4))
        riders = set()
        for k, (body, thing) in enumerate(crowd):
            row = valley_person(rope, k, now) if sign > 0 else top_person(rope, k, now)
            thing.hide_render = row is None
            if row is None:
                continue
            place, yaw, clip, phase = row
            clip = on_this_side(lift, k, clip)
            body.pose(thing, skier_pose(film.motion.clip_style(clip, min(max(phase, 0), 1))), on_snow(place, yaw, rope.hill, on_the_snow(rope, place, clip)))
        for n, (thing, bar) in enumerate(carriers):
            arc = base + (n - 3) * lift["spacing"] * (-1 if sign > 0 else -1)
            grip, yaw = rope.grip(arc)
            film.put(thing, frame_at(grip, yaw + (math.pi if chair else 0)))  # the game turns the chairs' model round too
            if bar:
                # Down to its riders as it comes past them, wound in where nobody rides or once they let go.
                k = round((base - arc) / lift["spacing"]) * lift["seats"]
                ridden = 0 <= k < people
                down = ease(arc / 1.6) if sign > 0 else 1 - ease((arc + lift["forward"] - lift["release"]) / 1.5)
                full = grip[1] - rope.hill(grip[2]) - .83 - 2.97
                bar.pay(max(full, 0) * down if ridden and (arc > 0 if sign > 0 else arc < 1) else 0)
        x, y, z, floor = lift["helper"]
        helper_thing.hide_render = sign < 0
        if sign > 0:
            helper.pose(helper_thing, skier_pose(film.motion.clip_style("Attendant", valley.helps(now))), frame_at((x, y, z), math.pi / 2))
        eye, target, fov = view(lift, number, rope)
        film.aim(camera, eye, target, fov)

    return show, total


def view(lift, number, rope):
    g = lift["g"]
    chair = lift["folder"].endswith("Chair")
    if number == 0:  # a bystander's eye up the line, beside the way in
        return ((g + 4.6, 2.3, 10.6), (g + .5, 1.75, 1.4), 38) if chair else ((g + 4.0, 1.75, 9.6), (g + .1, 1.15, .6), 34)
    if number == 1:  # the game's camera, near
        return (g + 13, 12, 17), (g + .6, .9, .2), 30
    if chair:  # at the top, on the side people leave to
        return (g + 8.4, 1.9, -9.6), (g + 1.8, 1.5, -2.8), 40
    return (g + 6.4, 1.75, 7.4), (g + 1.3, 1.6 if chair else 1.1, -1.6), 40
