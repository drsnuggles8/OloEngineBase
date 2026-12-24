"""Measures a movement of KESTREL's people against limits.py (#1748).

    python measure.py [--jobs=8] [--out=folder] [word ...]     every movement whose name has one of the words, or all
    python measure.py --controls                               each measure on a movement known to be good and on one broken on purpose

A movement (movements.py) says where somebody is in every moment and what the snow under them is. This reads the
shipped clips, puts the body there 60 times a second and measures what a person's body, the snow and the ground's
own stillness allow. It measures; it does not judge whether something looks natural: look at the pictures as well.
"""

import csv
import sys
from dataclasses import dataclass, field
from pathlib import Path

import numpy as np

import rig
from limits import LIMITS, verdict
from rig import qinv, qmul, turned

FPS = 60
SIDES = (("Left", 1), ("Right", -1))
BODY = rig.Body()
J = BODY.at
# A boot's sole and a ski's ends in their joints' own frames (skier_pose.py).
HEEL, BALL, TOE = (0, -.143, -.070), (0, -.143, .100), (0, -.143, .170)
TIP, TAIL = (0, .0, .97), (0, .0, -.91)
SHAFT = np.array([0, .581, .814]) / np.hypot(.581, .814)  # from a pole's point to its top, in the pole's joint
POLE = 1.010
GRAVITY = 9.81
# Shares of the body's weight and where they sit along a limb (the usual table of body segments), with gear for 75 kg.
MASSES = (("Hips", "Spine", .142, .5), ("Spine", "Chest", .139, .5), ("Chest", "Neck", .216, .5), ("Head", None, .081, .10),
          *((s + a, s + b, m, at) for s in ("Left", "Right") for a, b, m, at in (("Arm", "ForeArm", .028, .436), ("ForeArm", "Hand", .016, .43), ("UpLeg", "Leg", .100, .433), ("Leg", "Foot", .0465, .433))),
          *((s + a, None, m, 0) for s in ("Left", "Right") for a, m in (("Hand", .010), ("Foot", .036))))
SKI_MASS = .030


@dataclass
class Series:
    """A movement, 60 times a second. `place` and `turn` are in the world, `frame` is the person's own."""
    times: np.ndarray
    clips: list
    phases: np.ndarray
    frame: np.ndarray
    place: np.ndarray
    turn: np.ndarray
    own_place: np.ndarray
    own_turn: np.ndarray
    snow: object = None      # points (N, 3), moment -> height above the snow; None is the person's own ground
    tags: set = field(default_factory=set)
    down: tuple = ()         # seconds in which somebody falls or lies
    air: tuple = ()          # and in which nothing touches the snow

    def point(self, joint, offset=(0, 0, 0)):
        return self.place[:, J[joint]] + turned(self.turn[:, J[joint]], offset)

    def high(self, points):
        """Above the snow, straight up from it: points (moments, 3)."""
        if self.snow:
            return self.snow(points)
        up = self.frame[:, :3, 1]
        return np.sum((points - self.frame[:, :3, 3]) * up, 1) / np.maximum(up[:, 1], .2)

    def within(self, spans):
        out = np.zeros(len(self.times), bool)
        for a, b in spans:
            out |= (self.times >= a) & (self.times <= b)
        return out


def quaternions(m):
    """From many 3 x 3 turns."""
    out = np.empty((len(m), 4))
    for i, r in enumerate(m):
        w = np.sqrt(max(0, 1 + r[0, 0] + r[1, 1] + r[2, 2])) / 2
        x = np.sqrt(max(0, 1 + r[0, 0] - r[1, 1] - r[2, 2])) / 2
        y = np.sqrt(max(0, 1 - r[0, 0] + r[1, 1] - r[2, 2])) / 2
        z = np.sqrt(max(0, 1 - r[0, 0] - r[1, 1] + r[2, 2])) / 2
        out[i] = np.copysign(x, r[2, 1] - r[1, 2]), np.copysign(y, r[0, 2] - r[2, 0]), np.copysign(z, r[1, 0] - r[0, 1]), w
    return out / np.linalg.norm(out, axis=1, keepdims=True)


def series(movement, body=BODY, fps=FPS):
    """The movement as the near level of the crowd renderer shows it."""
    count = max(int(round(movement.seconds * fps)), 2)
    times = movement.begins + np.arange(count + 1) / fps
    moments = [movement.moment(t) for t in times]
    frame = np.array([m.frame() for m in moments])
    names = [m.clip for m in moments]
    phases = np.array([m.phase for m in moments])
    place, turn = np.empty((len(times), len(body.names), 3)), np.empty((len(times), len(body.names), 4))
    for name in set(names):
        rows = np.array([n == name for n in names])
        place[rows], turn[rows] = body.pose(name, phases[rows])
    world = np.einsum("fab,fjb->fja", frame[:, :3, :3], place) + frame[:, None, :3, 3]
    whole = qmul(quaternions(frame[:, :3, :3])[:, None], turn)
    return Series(times, names, phases, frame, world, whole, place, turn, movement.snow, set(movement.tags), movement.down, movement.air)


# ── What a body allows ───────────────────────────────────────────────────────

def split(q):
    """A turn as yaw about +Y, then pitch about +X, then roll about +Z, degrees."""
    x, y, z, w = np.moveaxis(q, -1, 0)
    pitch = np.arcsin(np.clip(2 * (w * x - y * z), -1, 1))
    yaw = np.arctan2(2 * (x * z + w * y), 1 - 2 * (x * x + y * y))
    roll = np.arctan2(2 * (x * y + w * z), 1 - 2 * (x * x + z * z))
    return np.degrees(yaw), np.degrees(pitch), np.degrees(roll)


def flex(a, b, c):
    """Degrees by which a limb of three points is bent."""
    u, v = b - a, c - b
    return np.degrees(np.arccos(np.clip(np.sum(u * v, -1) / np.linalg.norm(u, axis=-1) / np.linalg.norm(v, axis=-1), -1, 1)))


def joints(s):
    """name of a limit -> degrees in every moment (the worse side)."""
    p, q, out = s.own_place, s.own_turn, {}

    def worst(name, *values):
        out[name] = np.maximum.reduce([out[name], *values]) if name in out else np.maximum.reduce(values)

    def local(joint, to):
        return qmul(qinv(q[:, J[to]]), q[:, J[joint]])

    trunk = split(local("Chest", "Hips"))
    worst("trunk twist", abs(trunk[0]))
    worst("trunk bow", trunk[1])
    worst("trunk back", -trunk[1])
    worst("trunk side", abs(trunk[2]))
    head = split(local("Head", "Chest"))
    worst("head turn", abs(head[0]))
    worst("head down", head[1])
    worst("head up", -head[1])
    worst("head side", abs(head[2]))
    for side, sign in SIDES:
        up, knee, foot = (p[:, J[side + n]] for n in ("UpLeg", "Leg", "Foot"))
        # Which way the knee points: +Z of the thigh. A shin that goes ahead of the thigh is bent the wrong way.
        ahead = turned(q[:, J[side + "UpLeg"]], (0, 0, 1))
        bend = flex(up, knee, foot) * np.where(np.sum((foot - knee) * ahead, 1) > 1e-4, -1, 1)
        worst("knee bend", bend)
        worst("knee over-straight", -bend)
        thigh = turned(qinv(q[:, J["Hips"]]), (knee - up) / np.linalg.norm(knee - up, axis=1, keepdims=True))
        trunk_line = turned(qinv(q[:, J["Hips"]]), turned(q[:, J["Chest"]], (0, 1, 0)) + turned(q[:, J["Hips"]], (0, 1, 0)))
        to_pelvis = np.degrees(np.arctan2(thigh[:, 2], -thigh[:, 1]))
        worst("hip bend", np.where(thigh[:, 2] > -.05, to_pelvis + .5 * np.degrees(np.arctan2(trunk_line[:, 2], trunk_line[:, 1])), 0))
        worst("hip back", np.where(np.abs(to_pelvis) < 90, -to_pelvis, 0))
        aside = np.degrees(np.arcsin(np.clip(sign * thigh[:, 0], -1, 1)))
        worst("legs apart", aside)
        worst("legs crossed", -aside)
        # The boot against the shin, in the shin's own frame.
        shin = turned(qinv(q[:, J[side + "Foot"]]), (knee - foot) / np.linalg.norm(knee - foot, axis=1, keepdims=True))
        lean = np.degrees(np.arctan2(shin[:, 2], shin[:, 1]))
        worst("boot forward lean", lean)
        worst("boot back lean", -lean)
        worst("boot sideways", np.degrees(np.arcsin(np.clip(abs(shin[:, 0]), 0, 1))))
        # The knee's own forward, laid flat on the boot's sole, against the toes.
        front = turned(qinv(q[:, J[side + "Foot"]]), turned(q[:, J[side + "Leg"]], (0, 0, 1)))
        front = front - shin * np.sum(front * shin, 1, keepdims=True)
        toes = np.array([0, 0, 1.0]) - shin * shin[:, 2:3]
        cosine = np.sum(front * toes, 1) / np.maximum(np.linalg.norm(front, axis=1) * np.linalg.norm(toes, axis=1), 1e-6)
        worst("shin twist", np.degrees(np.arccos(np.clip(cosine, -1, 1))))
        arm, elbow, hand = (p[:, J[side + n]] for n in ("Arm", "ForeArm", "Hand"))
        front = turned(q[:, J[side + "Arm"]], (0, 0, 1))
        bend = flex(arm, elbow, hand) * np.where(np.sum((hand - elbow) * front, 1) < -1e-4, -1, 1)
        worst("elbow bend", bend)
        worst("elbow over-straight", -bend)
        upper = turned(qinv(q[:, J["Chest"]]), (elbow - arm) / np.linalg.norm(elbow - arm, axis=1, keepdims=True))
        worst("arm back", np.degrees(np.arcsin(np.clip(-upper[:, 2], -1, 1))))
        bone = np.array(BODY.bind[J[side + "Hand"]] - BODY.bind[J[side + "ForeArm"]])
        line = turned(q[:, J[side + "ForeArm"]], bone / np.linalg.norm(bone))
        knuckles = turned(q[:, J[side + "Hand"]], bone / np.linalg.norm(bone))
        worst("wrist bend", np.degrees(np.arccos(np.clip(np.sum(line * knuckles, 1), -1, 1))))
    return out


# ── Through one another ──────────────────────────────────────────────────────

class Part:
    """The skin around one bone: how far out it is, by height along the bone and by direction."""
    UPS, ROUND = 14, 24

    def __init__(self, body, joint, to, owners):
        self.joint = joint
        a, b = body.bind[body.at[joint]], np.asarray(body.bind[body.at[to]] if isinstance(to, str) else body.bind[body.at[joint]] + to, float)
        axis = (b - a) / np.linalg.norm(b - a)
        side = np.cross(axis, (0, 0, 1))
        side /= np.linalg.norm(side)
        self.axes = np.stack([side, axis, np.cross(side, axis)])
        mine = np.isin(body.owner, [body.at[o] for o in owners])
        triangles = body.tri[mine[body.tri].all(1)]
        rng = np.random.default_rng(3)
        c = body.p[triangles]
        area = np.linalg.norm(np.cross(c[:, 1] - c[:, 0], c[:, 2] - c[:, 0]), axis=1)
        pick = rng.choice(len(c), 60000, p=area / area.sum())
        u, v = rng.random(60000), rng.random(60000)
        flip = u + v > 1
        u[flip], v[flip] = 1 - u[flip], 1 - v[flip]
        points = c[pick, 0] + u[:, None] * (c[pick, 1] - c[pick, 0]) + v[:, None] * (c[pick, 2] - c[pick, 0])
        x, y, z = ((points - a) @ self.axes.T).T
        self.low, self.high = np.quantile(y, .01), np.quantile(y, .99)
        i, k = self.cell(x, y, z)
        self.out = np.zeros((self.UPS, self.ROUND))
        np.maximum.at(self.out, (i, k), np.hypot(x, z))
        for row in self.out:  # a direction no sample fell into has its neighbours' radius
            empty = row == 0
            if empty.any() and not empty.all():
                row[empty] = np.interp(np.flatnonzero(empty), np.flatnonzero(~empty), row[~empty], period=self.ROUND)

    def cell(self, x, y, z):
        i = np.clip(((y - self.low) / (self.high - self.low) * self.UPS).astype(int), 0, self.UPS - 1)
        return i, ((np.arctan2(z, x) / (2 * np.pi) + 1) % 1 * self.ROUND).astype(int) % self.ROUND

    def depth(self, points, place, turn):
        """Metres that points (N, 3) are inside, below 0 outside; `place` and `turn` of the joint."""
        x, y, z = (turned(qinv(turn), points - place) @ self.axes.T).T
        i, k = self.cell(x, y, z)
        radial = self.out[i, k] - np.hypot(x, z)
        ends = np.minimum(y - self.low, self.high - y)
        return np.where(ends > 0, np.minimum(radial, ends + .02), -1)


PARTS = {
    "pelvis": Part(BODY, "Hips", "Spine", ("Hips",)), "belly": Part(BODY, "Spine", "Chest", ("Spine",)), "chest": Part(BODY, "Chest", "Neck", ("Chest",)),
    "head": Part(BODY, "Head", (0, .2, 0), ("Head",)),
    **{side.lower() + " thigh": Part(BODY, side + "UpLeg", side + "Leg", (side + "UpLeg",)) for side, _ in SIDES},
    **{side.lower() + " shin": Part(BODY, side + "Leg", side + "Foot", (side + "Leg",)) for side, _ in SIDES},
}
TRUNK = ("pelvis", "belly", "chest", "head")


def vertices(joint, count=120):
    """Some vertices that move with one joint alone, in its frame."""
    rows = np.flatnonzero((BODY.owner == J[joint]) & (BODY.w.max(1) > .95))
    rows = rows[np.linspace(0, len(rows) - 1, min(count, len(rows))).astype(int)]
    return BODY.p[rows] - BODY.bind[J[joint]]


CLOUDS = {side + name: vertices(side + name, n) for side, _ in SIDES for name, n in (("Hand", 60), ("ForeArm", 60), ("Leg", 80), ("Foot", 80), ("UpLeg", 80), ("Ski", 200))}
SHAFTS = -SHAFT * np.linspace(.02, POLE - .02, 45)[:, None]


def inside(s, step=3):
    """name of a limit -> (centimetres, what in what) in every `step`-th moment."""
    out = {name: [] for name in ("limb in body cm", "leg in leg cm", "pole in body cm", "ski in ski cm")}
    rows = range(0, len(s.times), step)
    for f in rows:
        place, turn = s.own_place[f], s.own_turn[f]

        def cloud(joint, points=None):
            return turned(turn[J[joint]], CLOUDS[joint] if points is None else points) + place[J[joint]]

        def deepest(points, parts):
            rows = [(PARTS[part].depth(points, place[J[PARTS[part].joint]], turn[J[PARTS[part].joint]]).max(), part) for part in parts]
            return max(rows)

        worst = {name: (-1, "") for name in out}

        def note(name, found, what):
            if found[0] > worst[name][0]:
                worst[name] = found[0], f"{what} in {found[1]}"

        for side, _ in SIDES:
            other = "Right" if side == "Left" else "Left"
            near, far = side.lower(), other.lower()
            legs = tuple(f"{w} {part}" for w in (near, far) for part in ("thigh", "shin"))
            note("limb in body cm", deepest(cloud(side + "Hand"), TRUNK + legs), near + " hand")
            note("limb in body cm", deepest(cloud(side + "ForeArm"), TRUNK + legs), near + " forearm")
            # The sides of the knees may touch; what counts is one leg in the other.
            note("leg in leg cm", deepest(np.concatenate([cloud(side + "UpLeg"), cloud(side + "Leg")]), (far + " thigh", far + " shin")), near + " leg")
            note("leg in leg cm", deepest(cloud(side + "Foot"), (far + " shin",)), near + " boot")
            if "bare" not in s.tags:
                note("pole in body cm", deepest(cloud(side + "Pole", SHAFTS), TRUNK + legs), near + " pole")
                # A ski is a flat board: how far the other one's points are within it.
                ski = turned(qinv(turn[J[side + "Ski"]]), np.concatenate([cloud(other + "Ski"), cloud(other + "Foot")]) - place[J[side + "Ski"]])
                deep = np.minimum(np.minimum(.040 - abs(ski[:, 0]), np.minimum(ski[:, 1] + .012, .022 - ski[:, 1]) * 4), np.minimum(ski[:, 2] + .90, .86 - ski[:, 2]))
                note("ski in ski cm", (deep.max(), near + " ski"), far + " ski or boot")
        for name in out:
            out[name].append((100 * worst[name][0], worst[name][1]))
    return {name: (np.array([v for v, _ in rows_]), [w for _, w in rows_]) for name, rows_ in out.items()}


# ── On the snow ──────────────────────────────────────────────────────────────

def phases_of(mask, least=3):
    """The unbroken stretches of a mask: (first, last)."""
    edges = np.flatnonzero(np.diff(np.concatenate([[0], mask.astype(int), [0]])))
    return [(a, b - 1) for a, b in zip(edges[::2], edges[1::2]) if b - a >= least]


def on_the_snow(s):
    """Lists of (value, second, words) for each limit."""
    out = {name: [] for name in LIMITS}
    fps = 1 / (s.times[1] - s.times[0])
    down, air = s.within(s.down), s.within(s.air)
    stands = ~down & ~air
    speed = np.linalg.norm(np.gradient(s.frame[:, :3, 3], axis=0) * fps, axis=1)
    flat = np.array([1, 0, 1])
    if "bare" not in s.tags and "carries" not in s.tags:
        for side, _ in SIDES:
            tip = s.point(side + "Pole", tuple(-SHAFT * POLE))
            hand = s.point(side + "Pole")
            line = (tip - hand) / POLE
            # Steep enough to stand in the snow. One that trails flat behind may be drawn along.
            planted = (s.high(tip) < .02) & (line[:, 1] < -.72) & stands
            for a, b in phases_of(planted):
                # Without the pictures in which it goes in and comes out: it still has the skier's speed there.
                a, b = (a + 1, b - 1) if b - a >= 3 else (a, b)
                slid = np.linalg.norm((tip[a:b + 1] - tip[a]) * flat, axis=1)
                out["pole slides cm"].append((100 * slid.max(), s.times[a + slid.argmax()], f"{side.lower()} pole, in the snow for {(b - a) / fps:.2f} s"))
    if "boots" in s.tags:
        for side, _ in SIDES:
            for name, offset in (("heel", HEEL), ("ball", BALL)):
                point = s.point(side + "Foot", offset)
                carries = (s.high(point) < .012) & stands
                for a, b in phases_of(carries, 4):
                    # The sum of its way, not the distance: a foot that slips to and fro slips.
                    way = np.linalg.norm(np.diff(point[a:b + 1] * flat, axis=0), axis=1).sum()
                    out["boot slides cm"].append((100 * way, s.times[(a + b) // 2], f"{side.lower()} {name}, {(b - a) / fps:.2f} s on the ground"))
    elif "carries" not in s.tags and "seated" not in s.tags:
        axes = []
        for side, _ in SIDES:
            middle = s.point(side + "Ski")
            ahead = turned(s.turn[:, J[side + "Ski"]], (0, 0, 1)) * flat
            ahead /= np.maximum(np.linalg.norm(ahead, axis=1, keepdims=True), 1e-6)
            axes.append(ahead)
            v = np.gradient(middle, axis=0) * fps * flat
            along, across = np.sum(v * ahead, 1), v[:, 0] * ahead[:, 2] - v[:, 2] * ahead[:, 0]
            lies = (s.high(middle) < .035) & stands
            slow = lies & (speed < 1.2)
            if slow.any():
                k = np.flatnonzero(slow)[np.abs(across[slow]).argmax()]
                out["ski sideways m/s"].append((abs(across[k]), s.times[k], f"{side.lower()} ski, its owner moves at {speed[k]:.1f} m/s"))
            for a, b in phases_of(slow & (along < -.02)):
                out["ski back cm"].append((-100 * along[a:b + 1].sum() / fps, s.times[(a + b) // 2], f"{side.lower()} ski"))
        middle = axes[0] + axes[1]
        middle /= np.maximum(np.linalg.norm(middle, axis=1, keepdims=True), 1e-6)
        way = np.gradient(s.frame[:, :3, 3], axis=0) * fps * flat
        fast = (np.linalg.norm(way, axis=1) > 1.0) & stands
        if fast.any():
            way /= np.maximum(np.linalg.norm(way, axis=1, keepdims=True), 1e-6)
            off = np.degrees(np.arccos(np.clip(np.sum(way * middle, 1), -1, 1)))
            k = np.flatnonzero(fast)[off[fast].argmax()]
            out["ski off its way deg"].append((off[k], s.times[k], f"at {speed[k]:.1f} m/s"))
    # How deep and how high: the gear's own vertices.
    if "seated" not in s.tags:
        step = max(int(fps // 20), 1)
        rows = np.arange(0, len(s.times), step)
        gear = ("Foot",) if "boots" in s.tags else ("Foot", "Ski")
        lows = []
        for side, _ in SIDES:
            points = [turned(s.turn[rows, J[side + g]][:, None], CLOUDS[side + g]) + s.place[rows, J[side + g]][:, None] for g in gear]
            points = np.concatenate(points, 1)
            high = heights(s, points, rows)
            lows.append(high.min(1))
        lows = np.array(lows)
        ok = stands[rows]
        if ok.any():
            k = np.flatnonzero(ok)[lows.min(0)[ok].argmin()]
            out["under the snow cm"].append((-100 * lows.min(0)[k], s.times[rows[k]], "ski or boot"))
            k = np.flatnonzero(ok)[lows.min(0)[ok].argmax()]
            out["above the snow cm"].append((100 * lows.min(0)[k], s.times[rows[k]], "both skis or boots"))
    if s.down:
        figure = np.flatnonzero(~np.isin(BODY.owner, [J[side + g] for side, _ in SIDES for g in ("Ski", "Pole")]))[::3]
        for a, b in s.down:
            for t in np.arange(a, b + 1e-6, .1):
                f = int(np.clip(round((t - s.times[0]) * fps), 0, len(s.times) - 1))
                low = heights(s, BODY.skin(s.place[f], s.turn[f], figure)[0][None], np.array([f]))[0]
                out["body in the snow cm"].append((-100 * low.min(), t, "the lowest point of the body"))
                if s.high(s.point("Hips"))[f] < .30:
                    out["body over the snow cm"].append((100 * low.min(), t, "the lowest point of the body"))
    return out


def heights(s, points, rows):
    """Above the snow: points (moments, N, 3) at the moments `rows`."""
    if s.snow:
        return s.snow(points.reshape(-1, 3)).reshape(points.shape[:2])
    up = s.frame[rows][:, :3, 1]
    return np.einsum("fna,fa->fn", points - s.frame[rows][:, None, :3, 3], up) / np.maximum(up[:, 1:2], .2)


# ── Speed, jumps and weight ──────────────────────────────────────────────────

def weight(s):
    """The middle of the weight in every moment, in the world."""
    total, middle = 0, 0
    for a, b, mass, at in MASSES:
        p = s.place[:, J[a]]
        if b:
            p = p + (s.place[:, J[b]] - p) * at
        elif a == "Head":
            p = s.point("Head", (0, at, 0))
        elif a.endswith("Foot"):
            p = s.point(a, (0, -.08, .05))
        middle, total = middle + mass * p, total + mass
    if not {"boots", "bare"} & s.tags:
        for side, _ in SIDES:
            middle, total = middle + SKI_MASS * s.place[:, J[side + "Ski"]], total + SKI_MASS
    return middle / total


def smoothed(x, reach):
    """A mean over `reach` moments either side, weighted to the middle; the ends go on straight."""
    if reach < 1:
        return x
    kernel = np.hanning(2 * reach + 3)[1:-1]
    kernel /= kernel.sum()
    ends = np.concatenate([2 * x[:1] - x[reach:0:-1], x, 2 * x[-1:] - x[-2:-reach - 2:-1]])
    return np.apply_along_axis(lambda c: np.convolve(c, kernel, "valid"), 0, ends)


def balance(s):
    """How far the weight's line meets the snow beside what stands there, metres; and the lean it would take, degrees."""
    fps = 1 / (s.times[1] - s.times[0])
    middle = weight(s)
    push = np.gradient(np.gradient(smoothed(middle, int(.10 * fps)), axis=0) * fps, axis=0) * fps + (0, GRAVITY, 0)
    push[:, 1] = np.maximum(push[:, 1], 2.0)
    up = s.frame[:, :3, 1]
    root = s.frame[:, :3, 3]
    down = np.sum((middle - root) * up, 1) / np.maximum(np.sum(push * up, 1), .5)
    meets = middle - push * down[:, None]
    away = np.zeros(len(s.times))
    aside = np.zeros((len(s.times), 2))
    for f in range(len(s.times)):
        inverse = s.frame[f, :3, :3].T
        points = []
        for side, _ in SIDES:
            foot = s.place[f, J[side + "Foot"]]
            q = s.turn[f, J[side + "Foot"]]
            low = (inverse @ (foot - root[f]))[1] - .143
            if low > .06:
                continue
            # A boot in a binding can press on the ski a little ahead of the toe and behind the heel.
            ends = ((-.10, .17) if {"boots", "bare"} & s.tags else (-.22, .32))
            wide = .045
            points += [inverse @ (foot + turned(q, (x, -.143, z)) - root[f]) for x in (-wide, wide) for z in ends]
        if not points:
            away[f] = np.nan
            continue
        points = np.array(points)[:, [0, 2]]
        at = (inverse @ (meets[f] - root[f]))[[0, 2]]
        away[f], aside[f] = outside(points, at)
    return away, aside, middle, push


def leaning(s):
    """Degrees to the side of the travel: what the turn takes, and what the body shows from between the skis to the weight."""
    fps = 1 / (s.times[1] - s.times[0])
    up = s.frame[:, :3, 1]
    # The way of the weight, not of the skis: in short swings they go out to the side under a body that hardly does.
    middle = smoothed(weight(s), int(.10 * fps))
    v = np.gradient(middle, axis=0) * fps
    a = np.gradient(v, axis=0) * fps
    ahead = v / np.maximum(np.linalg.norm(v, axis=1, keepdims=True), 1e-6)
    side = np.cross(up, ahead)
    needed = np.degrees(np.arctan2(np.sum(a * side, 1), GRAVITY * up[:, 1]))
    feet = .5 * (s.point("LeftSki") + s.point("RightSki"))
    body = weight(s) - feet
    shown = np.degrees(np.arctan2(np.sum(body * side, 1), np.sum(body * up, 1)))
    return needed, shown, np.linalg.norm(v, axis=1)


def outside(points, at):
    """Distance from a point to the hull of others on the plane, 0 inside, and the way there."""
    from scipy.spatial import ConvexHull
    hull = ConvexHull(points)
    corners = points[hull.vertices]
    if (hull.equations[:, :2] @ at + hull.equations[:, 2] <= 1e-9).all():
        return 0.0, np.zeros(2)
    best = (np.inf, None)
    for a, b in zip(corners, np.roll(corners, -1, 0)):
        u = np.clip((at - a) @ (b - a) / max((b - a) @ (b - a), 1e-12), 0, 1)
        gap = at - (a + u * (b - a))
        best = min(best, (float(np.hypot(*gap)), tuple(gap)))
    return best[0], np.array(best[1])


HANDY, HEAVY = ("LeftHand", "RightHand"), ("Hips", "Chest", "Head", "LeftFoot", "RightFoot")


def moving(s):
    out = {name: [] for name in LIMITS}
    fps = 1 / (s.times[1] - s.times[0])
    scale = (60 / fps) ** 2
    down = s.within(s.down)

    def jump(points):
        # Against the person's own even way: what every joint shares is no jump of a limb.
        return np.concatenate([[0], np.linalg.norm(points[2:] - 2 * points[1:-1] + points[:-2], axis=1), [0]]) * scale

    ends = {joint: s.point(joint) for joint in HANDY}
    if not {"bare", "carries"} & s.tags:
        ends.update({side + " pole's point": s.point(side + "Pole", tuple(-SHAFT * POLE)) for side, _ in SIDES})
        if "boots" not in s.tags:
            ends.update({side + " ski's " + n: s.point(side + "Ski", at) for side, _ in SIDES for n, at in (("tip", TIP), ("tail", TAIL))})
    between_clips = np.array([False] + [a != b for a, b in zip(s.clips, s.clips[1:])])
    for limit, rows in (("jump of a hand cm", ends), ("jump of the body cm", {joint: s.point(joint) for joint in HEAVY})):
        for what, points in rows.items():
            size = jump(points)
            k = size.argmax()
            near = [f"{s.clips[i - 1]} to {s.clips[i]}" for i in range(max(k - 1, 1), min(k + 3, len(s.clips))) if between_clips[i]]
            out[limit].append((100 * size[k], s.times[k], what + (", where " + near[0] if near else f" in {s.clips[k]} at {s.phases[k]:.2f}") + (", falling" if down[k] else "")))
    for joint in ("Hips", "Chest", "Head", *(side + n for side, _ in SIDES for n in ("UpLeg", "Leg", "Foot", "Arm", "ForeArm", "Hand"))):
        q = s.turn[:, J[joint]]
        step = qmul(q[1:], qinv(q[:-1]))
        size = np.concatenate([[0], rig.angle_between(step[1:], step[:-1]), [0]]) * scale
        k = size.argmax()
        near = [f"{s.clips[i - 1]} to {s.clips[i]}" for i in range(max(k - 1, 1), min(k + 3, len(s.clips))) if between_clips[i]]
        out["jump of a turn deg"].append((size[k], s.times[k], joint + (", where " + near[0] if near else f" in {s.clips[k]} at {s.phases[k]:.2f}") + (", falling" if down[k] else "")))
    # Speeds against the body, over three pictures so that a jump is not counted twice.
    own = smoothed(s.own_place.reshape(len(s.times), -1), 1).reshape(s.own_place.shape)
    for joint in HANDY:
        v = np.linalg.norm(np.gradient(own[:, J[joint]] - own[:, J["Chest"]], axis=0) * fps, axis=1)
        out["hand m/s"].append((v.max(), s.times[v.argmax()], joint))
    v = abs(np.gradient(own[:, J["Hips"], 1]) * fps)
    v[down] = 0
    out["hips up or down m/s"].append((v.max(), s.times[v.argmax()], ""))
    for joint, limit in (("Head", "head turns deg/s"), ("Chest", "trunk turns deg/s")):
        q = s.turn[:, J[joint]]
        v = np.concatenate([[0], rig.angle_between(q[1:], q[:-1])]) * fps
        v[down] = 0
        v = smoothed(v[:, None], 1)[:, 0]
        out[limit].append((v.max(), s.times[v.argmax()], ""))
    return out


def falling(s):
    """How fast the weight goes down while nothing holds it."""
    fps = 1 / (s.times[1] - s.times[0])
    middle = weight(s)
    v = np.gradient(smoothed(middle, 2)[:, 1]) * fps
    a = -np.gradient(smoothed(v[:, None], 2)[:, 0]) * fps / GRAVITY
    a[~s.within(s.down)] = 0
    k = a.argmax()
    return [(a[k], s.times[k], f"{abs(v).max():.1f} m/s at the fastest")]


# ── A whole movement ─────────────────────────────────────────────────────────

def measure(movement):
    """limit -> (value, second, words), the worst of the movement."""
    s = series(movement)
    found = {}

    def note(name, rows):
        rows = [r for r in rows if np.isfinite(r[0])]
        if rows:
            best = max(rows, key=lambda r: r[0])
            if name not in found or best[0] > found[name][0]:
                found[name] = (float(best[0]), float(best[1]), best[2])

    for rows in (on_the_snow(s), moving(s)):
        for name, values in rows.items():
            note(name, values)
    down = s.within(s.down)
    for name, values in joints(s).items():
        if name.startswith("boot ") and "boots" in s.tags:
            # On foot the ankle is free: it points to 50 and gives to 30 the other way.
            values = values - (20 if name == "boot back lean" else 0)
        k = int(values.argmax())
        note(name, [(values[k], s.times[k], f"{s.clips[k]} at {s.phases[k]:.2f}")])
    for name, (values, words) in inside(s).items():
        k = int(values.argmax())
        if values[k] > 0:
            note(name, [(values[k], s.times[k * 3], f"{words[k]}, {s.clips[k * 3]} at {s.phases[k * 3]:.2f}")])
    if s.down:
        note("falls faster than g", falling(s))
    if not {"seated", "drawn", "carries"} & s.tags:
        away, aside, _, _ = balance(s)
        away[down | s.within(s.air) | s.within([(a - .1, b + .1) for a, b in s.air])] = np.nan
        edge = int(.12 / (s.times[1] - s.times[0]))
        away[:edge] = away[-edge:] = np.nan
        if np.isfinite(away).any():
            k = int(np.nanargmax(away))
            x, z = aside[k]
            note("off balance cm", [(100 * away[k], s.times[k], f"{'left' if x > 0 else 'right'} {abs(100 * x):.0f}, {'ahead' if z > 0 else 'behind'} {abs(100 * z):.0f}; {s.clips[k]} at {s.phases[k]:.2f}; {100 * np.nanmean(away > .06):.0f} % of the time over 6")])
    if movement.steps:
        note("steps a second", [(movement.steps, movement.begins, "two to a cycle")])
    if movement.pace:
        fast = movement.pace
        note("clip faster" if fast >= 1 else "clip slower", [(max(fast, 1 / fast), movement.begins, "")])
    return found


def main():
    import movements
    words = [a for a in sys.argv[1:] if not a.startswith("--")]
    flags = dict((a[2:].split("=", 1) + ["1"])[:2] for a in sys.argv[1:] if a.startswith("--"))
    if "help" in flags:
        sys.exit(__doc__)
    if "controls" in flags:
        import controls
        sys.exit(controls.run())
    rows = [m for m in movements.every() if not words or any(w.lower() in m.name.lower() for w in words)]
    if not rows:
        sys.exit("no movement has one of these words in its name")
    out = Path(flags.get("out", "."))
    out.mkdir(parents=True, exist_ok=True)
    from concurrent.futures import ProcessPoolExecutor
    with ProcessPoolExecutor(int(flags.get("jobs", 8)), initializer=rig.give_way) as pool:
        results = list(pool.map(measured, [m.name for m in rows]))
    with open(out / "measured.csv", "w", newline="", encoding="utf-8") as file:
        table = csv.writer(file)
        table.writerow(("movement", "in the game", "measure", "value", "good to", "wrong from", "verdict", "second", "where"))
        for movement, found in zip(rows, results):
            for name, (value, second, where) in sorted(found.items(), key=lambda r: (-verdict(r[0], r[1][0]), r[0])):
                table.writerow((movement.name, movement.used, name, f"{value:.2f}", *LIMITS[name][:2], ("good", "small", "wrong")[verdict(name, value)], f"{second:.2f}", where))
    for movement, found in zip(rows, results):
        bad = [(n, v) for n, v in found.items() if verdict(n, v[0])]
        print(f"{movement.name} [{movement.used}]" + (": all good" if not bad else ""))
        for name, (value, second, where) in sorted(bad, key=lambda r: -verdict(r[0], r[1][0])):
            print(f"   {'WRONG' if verdict(name, value) == 2 else 'small'}  {name}: {value:.1f} ({LIMITS[name][0]} / {LIMITS[name][1]}) at {second:.2f} s, {where}")


def measured(name):
    import movements
    return measure(next(m for m in movements.every() if m.name == name))


if __name__ == "__main__":
    main()
