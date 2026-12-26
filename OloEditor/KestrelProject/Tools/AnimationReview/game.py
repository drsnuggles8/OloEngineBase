"""How the game moves people: the rules of GuestCrowd.cpp and LiftBoarding.cpp at the watch speed, in Python (#1748).

A review tool, not a second home for the rules: the names are the C++ names, and a change there has to be made here
before this says anything about it. A function of the second gives a Moment: where somebody is, how they are turned,
which clip and which phase of it. World: +Y up; a run falls towards +Z, a lift goes up towards +Z.
"""

from dataclasses import dataclass
from math import atan2, ceil, cos, floor, hypot, inf, pi, remainder, sin, sqrt, tau

import json

import numpy as np

from rig import PROJECT

SET = json.loads((PROJECT / "Assets" / "Models" / "Skier" / "Movement.json").read_text(encoding="utf-8"))
ABILITIES = ("Beginner", "Intermediate", "Good", "Expert")
MASK = (1 << 64) - 1


def clamp(x, a=0.0, b=1.0):
    return max(a, min(x, b))


def ease(x):
    x = clamp(x)
    return x * x * (3 - 2 * x)


def mix(a, b, w):
    return a + (b - a) * w


def mix_angle(a, b, w):
    return a + remainder(b - a, tau) * w


def mixed(value):
    value = (value + 0x9E3779B97F4A7C15) & MASK
    value = (value ^ value >> 30) * 0xBF58476D1CE4E5B9 & MASK
    value = (value ^ value >> 27) * 0x94D049BB133111EB & MASK
    return value ^ value >> 31


def unit(person, salt):
    return (mixed(person ^ (salt * 0xD6E8FEB86659FD93 & MASK)) >> 40) / (1 << 24)


@dataclass
class Moment:
    place: object           # (x, y, z)
    yaw: float
    clip: str
    phase: float
    up: object = (0, 1, 0)  # the snow's normal under the skis
    roll: float = 0.0
    deck: bool = False      # stands on something built or sits in a chair: not on the snow
    built: float = 0.0      # how much of its height is a ramp's

    def frame(self):
        """ToMember: 4 x 4 from the person's own space to the world."""
        up = np.asarray(self.up, float)
        level = np.array([sin(self.yaw), 0, cos(self.yaw)])
        ahead = np.array([level[0], -(level @ up) / up[1], level[2]])
        ahead /= np.linalg.norm(ahead)
        m = np.eye(4)
        m[:3, 0], m[:3, 1], m[:3, 2], m[:3, 3] = np.cross(up, ahead), up, ahead, self.place
        if self.roll:
            c, s = cos(self.roll), sin(self.roll)
            m[:3, :3] = m[:3, :3] @ np.array([[c, -s, 0], [s, c, 0], [0, 0, 1]])
        return m


# ── Skiing: MapSkiing and RunLine ────────────────────────────────────────────

LAST_PHASE = .9995
FASTEST = 14.5
JOIN_SECONDS = .3
STRAIGHT_SECONDS = 1.6
PLANTS_FROM = 2


def ski_speed(skill):
    """Metres a second a guest is simulated at on every run: 6 m/s (KestrelTrailTool) by its skill (KestrelGuests)."""
    return 6.0 / ((1300 - skill * 600 / 1000) / 1000)


def manner_of(skill, grade, room=inf):
    ability = max(sum(skill >= s for s in SET["fromSkill"]), 1) - 1
    row = SET["turns"][ability + (4 if grade >= SET["steepGrade"] else 0)]
    if ability < PLANTS_FROM or row["width"] <= room:
        return ability, row
    narrow = min((r for i, r in enumerate(SET["turns"]) if i % 4 >= PLANTS_FROM), key=lambda r: r["width"])
    return SET["turns"].index(narrow) % 4, narrow


class Run:
    """One guest down a straight run of an even fall, along +Z. `ends`: (aside, along, yaw) of its own places above and below, or None."""

    def __init__(self, guest=1, skill=400, grade=.18, length=300.0, half_width=12.0, lateral=0, ends=((3.0, -2.0, 0.6), (-3.0, 2.0, 2.4)), falls=None, passes=False, through=False, at_node_height=False):
        self.guest, self.skill, self.grade, self.lateral, self.half_width = guest, skill, grade, lateral, half_width
        self.length = length  # along the slope
        self.level = 1 / sqrt(1 + grade * grade)  # metres seen from above in a metre along it
        self.passes, self.through = passes, through
        self.moving = max(1.0, float(ceil(ceil(length / 6.0) * (1300 - skill * 600 // 1000) / 1000)))
        ramp = min(5.0 / self.moving, .15)
        self.ramp = clamp(1 - length / (self.moving * FASTEST), 0, ramp)
        self.up = 0.0 if through else self.ramp
        self.full = 1 / (1 - .5 * (self.up + self.ramp))
        self.cruising = self.full * length / self.moving
        self.ability, self.turns = manner_of(skill, grade, .9 * half_width / 1.1)
        slope = tau * self.turns["width"] / self.turns["length"]
        self.steepest = sqrt(FASTEST ** 2 / max(self.cruising ** 2, 1e-6) - 1) if self.cruising < FASTEST else 0
        self.join = max(min(18.0, .45 * length), 1e-3)
        self.upright = .4 * self.join
        self.lead = min(JOIN_SECONDS * self.cruising, .1 * length)
        first = self.upright + self.lead
        last = length - first
        usual = self.turns["length"] * (1 + .14 * (unit(guest, 7) - .5))
        self.begin = first + min(min(usual, 12.0) * unit(guest, 6), .2 * (last - first))
        room = last - self.begin
        self.cycles = float(round(room / usual))
        if self.cycles > 0 and room < .9 * self.turns["length"] * self.cycles:
            self.cycles -= 1
        size = min(room / (self.turns["length"] * self.cycles), 1.1) if self.cycles > 0 else 1.0
        self.turn_length, self.width = self.turns["length"] * size, self.turns["width"] * size
        self.end = self.begin + self.cycles * self.turn_length
        if self.ability >= PLANTS_FROM and self.steepest < .6 * slope:
            self.cycles, self.end = 0.0, self.begin
        self.width = min(self.width, self.steepest * self.turn_length / tau)
        self.widest_lane = self.steepest * self.join / 1.5
        self.sets, self.stops = not through, not passes
        # By a station a place has the height of the snow there (StationSnow). By a plain junction it has the junction's own.
        self.ends, self.at_node_height = ends, at_node_height
        self.falls = falls  # (clip, seconds, slide) of who is injured
        if falls:
            wanted = length * (.3 + .4 * unit(guest ^ 77, 5))
            k = clamp(round((wanted - self.begin) / self.turn_length), 0, self.cycles)
            self.crash = self.begin + self.turn_length * k

    # Along the run, metres aside, metres down it.
    def middle(self, d):
        return np.array([0, -self.grade * self.level * d, self.level * d])

    def turn_phase(self, d):
        x = .5 + (d - self.begin) / self.turn_length
        return clamp(x - floor(x), 0, LAST_PHASE)

    def swing(self, d):
        if self.cycles <= 0:
            return 0.0
        return ease((d - self.begin + self.lead) / (.5 * self.turn_length)) * ease((self.end + self.lead - d) / (.5 * self.turn_length))

    def aside(self, d):
        wide = min(self.width, .9 * self.half_width)
        room = min(max(.9 * self.half_width - wide, 0), self.widest_lane)
        lane = clamp(self.lateral / 127 * .6 * self.half_width, -room, room)
        return lane + wide * self.swing(d) * sin(tau * self.turn_phase(d))

    def at(self, d):
        d = clamp(d, 0, self.length)
        begun = ease(d / self.join) if self.ends[0] else 1.0
        left = ease((self.length - d) / self.join) if self.ends[1] else 1.0
        most, along, extra = .48 * self.length, d, np.zeros(3)
        for sign, end, own in ((1, self.ends[0], begun), (-1, self.ends[1], left)):
            if not end:
                continue
            node = 0.0 if sign > 0 else self.length
            stand = self.middle(node) + np.array([end[0], 0 if self.at_node_height else -self.grade * end[1], end[1]])
            tangent = np.array([0, -self.grade * self.level, self.level])
            ahead = clamp(float((stand - self.middle(node)) @ tangent), -most, most)
            gone = d if sign > 0 else self.length - d
            along += ahead * max(1 - gone / max(self.join, abs(ahead) / .48), 0)
            extra += (stand - self.middle(node + ahead)) * (1 - own)
        return self.middle(along) + np.array([1, 0, 0]) * self.aside(d) * begun * left + extra

    def heading(self, d):
        slope = 0.0
        if self.begin - self.lead < d < self.end + self.lead:
            slope = (self.aside(d + .25) - self.aside(d - .25)) / .5
        return atan2(slope, self.level)

    def covered(self, share):
        if share < self.up:
            return .5 * self.full * share * share / self.up
        if share > 1 - self.ramp:
            return 1 - .5 * self.full * (1 - share) ** 2 / self.ramp
        return self.full * (share - .5 * self.up)

    def reached(self, way):
        if way < .5 * self.full * self.up:
            return sqrt(2 * way * self.up / self.full)
        if way > 1 - .5 * self.full * self.ramp:
            return 1 - sqrt(2 * max(1 - way, 0) * self.ramp / self.full)
        return way / self.full + .5 * self.up

    def straight_phase(self, d, a, b):
        cycles = float(round((b - a) / max(self.cruising * STRAIGHT_SECONDS, 1e-3)))
        if cycles <= 0 or b <= a:
            return 0.0
        phase = cycles * clamp((d - a) / (b - a))
        return clamp(phase - floor(phase), 0, LAST_PHASE)

    def pose(self, d, standing):
        left, turning, straight = self.length - d, (2 * self.ability + 1) / 8, (2 * self.ability + 2) / 8
        if self.sets and d < self.upright or self.stops and left < self.upright:
            return "SetOff", clamp(standing, 0, LAST_PHASE)
        if self.cycles > 0 and self.begin <= d < self.end:
            return self.turns["clip"], self.turn_phase(d)
        if self.cycles > 0 and self.begin - self.lead <= d < self.end + self.lead:
            share = (self.begin - d if d < self.begin else d - self.end) / self.lead
            return self.joining(), min(mix(turning, straight, share), LAST_PHASE)
        before = self.cycles > 0 and d < self.begin
        a = (self.upright if self.sets else 0.0) if before or self.cycles <= 0 else self.end + self.lead
        b = self.begin - self.lead if before else self.length - (self.upright if self.stops else 0)
        return "Straight", self.straight_phase(d, a, b)

    def joining(self):
        return "JoinSteep" if self.turns["clip"].endswith("Steep") else "JoinGentle"

    def moment(self, seconds):
        x = clamp(seconds / self.moving)
        t = self.covered(x)
        if self.passes:
            last = min(30.0 / self.moving, .5)
            if x > 1 - last:
                a = self.full * (1 - last - .5 * self.up)
                t = a + (1 - a) * (x - (1 - last)) / last
        fallen = bool(self.falls) and t * self.length >= self.crash
        s = self.crash if fallen else t * self.length
        place, yaw = self.at(s), self.heading(s)
        left, reach = self.length - s, max(self.join, 29.0) + .25
        above, below = self.ends[0] and s < reach, self.ends[1] and left < reach
        if above or below:
            way = self.at(s + .25) - self.at(s - .25)
            within = min(s if self.ends[0] else reach, left if self.ends[1] else reach)
            if hypot(way[0], way[2]) > 1e-4:
                yaw = mix_angle(atan2(way[0], way[2]), yaw, ease((within - reach) / 2.5 + 1))
            if above and not self.through:
                yaw = mix_angle(self.ends[0][2], yaw, ease(s / 2.5))
            if below:
                yaw = mix_angle(self.ends[1][2], yaw, ease(left / (6.0 if self.passes else 2.5)))
        slope = np.array([0, 1, self.grade]) / hypot(1, self.grade)
        tilted = ease(min(s / self.upright if self.sets else 1, left / self.upright if self.stops else 1))
        up = mix(np.array([0.0, 1, 0]), slope, tilted)
        up /= np.linalg.norm(up)
        standing = 1.0
        if self.sets and s < self.upright:
            standing = self.reached(s / self.length) / max(self.reached(self.upright / self.length), 1e-6)
        if self.stops and left < self.upright:
            standing = min(standing, (1 - self.reached(s / self.length)) / max(1 - self.reached(1 - self.upright / self.length), 1e-6))
        clip, phase = self.pose(s, standing)
        if not fallen:
            return Moment(place, yaw, clip, phase, up)
        fall, lasts, slide = self.falls
        after = max((x - self.reached(self.crash / self.length)) * self.moving, 0)
        if after < JOIN_SECONDS:
            to = 0.0 if fall == "FallBack" else (2 * self.ability + 2) / 8
            clip, phase = self.joining(), min(mix((2 * self.ability + 1) / 8, to, after / JOIN_SECONDS), LAST_PHASE)
        else:
            clip, phase = fall, clamp((after - JOIN_SECONDS) / lasts, 0, LAST_PHASE)
        slid = clamp((after - JOIN_SECONDS) / slide)
        gone = self.cruising * (min(after, JOIN_SECONDS) + .5 * slide * (1 - (1 - slid) ** 2))
        bearing = atan2(sin(yaw) * self.level, cos(yaw))
        along = gone * cos(bearing)
        return Moment(place + np.array([gone * sin(bearing), -self.grade * self.level * along, self.level * along]), yaw, clip, phase, up)


FALLS = {"FallBack": (1.7, .9), "FallForward": (1.7, 1.6), "FallTumble": (2.4, 1.7), "Fall": (.9, 1.2), "FallSlide": (3.6, 2.9), "FallSpin": (2.6, 1.8), "FallLoseSki": (2.6, 1.9)}


# ── The lifts: PlanValley, PlanSummit ────────────────────────────────────────

class Way:
    """A polyline whose corners are rounded and whose ends are exact. Points are (x, y, z, built).
    A ramp's slope under the skis (Stance::Slope) is not copied: the game bends the legs for it, which a rigid body here cannot.
    LiftBoarding.SkisLieAlongARampAndNotLevelInIt checks it."""

    def __init__(self, points):
        self.p = np.array(points, float)
        self.along = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(self.p[:, :3], axis=0), axis=1))])
        self.length = float(self.along[-1])

    def on(self, d):
        return np.array([np.interp(d, self.along, self.p[:, k]) for k in range(4)])

    def at(self, d):
        d = clamp(d, 0, self.length)
        reach = min(.6, d, self.length - d)
        place = .5 * (self.on(d - reach) + self.on(d + reach))
        step = max(reach, .05)
        way = self.on(d + step) - self.on(d - step)
        return place, atan2(way[0], way[2])


def _lifts():
    g = .9
    tow = dict(kind="RopeTow", g=g, seats=1, speed=2.5, spacing=15.0, queue=[(g + .42, -1.4), (g + .60, -3.2), (g + 1.90, -6.5), (g + 1.90, -400)],
               path=[(g + .42, 0, -1.4, 0), (g + .42, 0, 1.2, 0), (g + 1.05, 0, 2.6, 0)], mark=(g, 0, 2.2, 0), forward=-.26, take=1.0, helper=(g - .75, 0, 2.5, 0), release=-5.1, straight=1.35,
               out=[(g + .29, 0, -5.1, 0), (g + .29, 0, -3.7, 0), (g + 2.1, 0, -3.0, 0), (g + 3.0, 0, -.8, 0)], hold=.80)
    g = 1.5
    bar = dict(kind="TBar", g=g, seats=2, speed=3.0, spacing=24.0, queue=[(g + .25, -1.2), (g + .60, -2.4), (g + 1.10, -3.6), (g + 2.10, -6.5), (g + 2.10, -400)],
               path=[(g + .25, 0, -1.2, 0), (g + .20, 0, .6, 0), (g + .85, 0, g + .6, 0)], mark=(g, 0, g + .8, 0), forward=.12, take=1.2, helper=(g - .95, 0, g + .4, 0), release=-3.1, straight=2.9,
               out=[(g, 0, -3.1, 0), (g, 0, .2, 0), (g + 1.1, 0, .85, 0), (g + 3.2, 0, 1.1, 0)], hold=.95)
    g = 1.2
    one = dict(kind="SingleChair", g=g, seats=1, speed=2.0, spacing=15.0, queue=[(3.3, 5.0), (3.6, 2.0), (4.4, -3.0), (4.4, -400)],
               path=[(3.3, 0, 5.0, 0), (2.8, 0, 5.07, 0), (1.9, .30, 5.2, 1), (1.75, .60, 4.1, 1), (1.85, .62, 2.7, 1)], mark=(g, .62, 2.5, 1), forward=-.42, take=.8, helper=(.45, .62, 3.3, 1), release=-4.1, straight=1.1,
               out=[(g, .62, -4.1, 1), (g, .62, -3.0, 1), (1.42, .62, -2.5, 1), (1.9, .62, -2.2, 1), (2.7, .62, -2.1, 1), (4.7, 0, -2.1, 0), (5.9, 0, -2.1, 0)], rope=3.2, hold=0)
    g = 2.1
    two = dict(kind="DoubleChair", g=g, seats=2, speed=2.2, spacing=18.0, queue=[(5.3, -1.6), (6.4, -5.0), (6.4, -400)],
               path=[(5.3, 0, -1.6, 0), (5.05, 0, -.55, 0), (4.85, .20, .5, 1), (4.2, .38, .73, 1), (3.4, .59, .73, 1), (2.6, .80, .80, 1), (2.6, .99, 1.50, 1), (2.75, 1.06, 2.10, 1)], mark=(g, 1.06, 2.3, 1), forward=-.42, take=.8,
               helper=(1.25, 1.06, 3.0, 1), release=-3.4, straight=1.0,
               out=[(g, 1.06, -3.4, 1), (g, 1.06, -2.4, 1), (2.32, 1.06, -1.95, 1), (2.8, 1.06, -1.7, 1), (3.5, 1.06, -1.65, 1), (5.95, 0, -1.65, 0), (7.4, 0, -1.65, 0)], rope=3.6, hold=0)
    return {row["kind"]: row for row in (tow, bar, one, two)}


LIFTS = _lifts()


def on_mark(lift, seat, share):
    """AcrossOnMark: `share` of getting on, two stand a little further out until their inner arms are by the hip."""
    across = seat_across(lift, seat)
    return across + (.14 * (1 if across > 0 else -1) * (1 - ease(2 * share)) if lift["seats"] > 1 else 0)


STRIDE = 1.8  # kStride


def step_phase(ahead):
    """StepPhase: one step a place in the row, with the left and the right ski in turn."""
    return (-.5 * ahead) % 1


def steadily(x):
    """Steadily: at one pace, but for a fifth of the time at either end."""
    x = clamp(x)
    end = min(x, 1 - x)
    gone = 1.25 * (.5 * end * end / .2 if end < .2 else end - .1)
    return gone if x < .5 else 1 - gone


def seat_across(lift, seat):
    return .29 if lift["kind"] == "RopeTow" else 0.0 if lift["seats"] == 1 else (-.28, .28)[seat]


def on_this_side(lift, seat, clip):
    if lift["kind"] == "RopeTow":
        return {"TBar": "RopeTow", "BoardBar": "BoardRope"}.get(clip, clip)
    if lift["kind"] == "TBar" and seat == 1:
        return {"TBar": "TBarRight", "BoardBar": "BoardBarRight"}.get(clip, clip)
    return clip


# The scenes of the waiting clips: clip, begins, how often, lingers from, to (kPastimes).
PASTIMES = (("Wait", 0.0, .34, .24, .31), ("Wait", .5, .30, .60, .69), ("WaitCold", 0.0, .19, 0, 0), ("WaitCold", .5, .17, 0, 0))
TELLS, LISTENS = ("WaitTalk", 0.0, 0, 0, 0), ("WaitTalk", .5, 0, 0, 0)


def episode(person, time):
    """EpisodeAt: (start, scene, turns) of what a person is at, or was last at."""
    every = 7 + 9 * unit(person, 23)
    cycle = floor(time / every + unit(person, 24))
    turn = person ^ (cycle & MASK)
    pick, what = unit(person, 27) if unit(turn, 26) < .6 else unit(turn, 25), PASTIMES[-1]
    for scene in PASTIMES:
        if pick < scene[2]:
            what = scene
            break
        pick -= scene[2]
    once = 2 * (what[4] - what[3]) * 6
    return (cycle - unit(person, 24)) * every, what, int((every - 1.5 - 3) * (.5 + .5 * unit(turn, 28)) / once) if once > 0 else 0


def lasts(scene):
    return 3 + scene[2] * 2 * (scene[1][4] - scene[1][3]) * 6


def played(scene, time):
    start, what, turns = scene
    wide, at = what[4] - what[3], (time - start) / 6
    inside = at - (what[3] - what[1])
    if turns == 0 or inside <= 0:
        return what[0], what[1] + at
    if inside >= (2 * turns + 1) * wide:
        return what[0], what[1] + at - 2 * turns * wide
    u = inside % (2 * wide)
    return what[0], what[3] + (u if u <= wide else 2 * wide - u)


def idle(person, time):
    """Standing: Queue, running freely by each person's own clock (Pose in GuestCrowd.cpp)."""
    return "Queue", ((time + 10 * unit(person, 3)) / 3.2) % 1


def stands_about(person, time):
    """PassTheTime: somebody alone by a station."""
    scene = episode(person, time)
    return played(scene, time) if scene[0] <= time < scene[0] + lasts(scene) else idle(person, time)


class Valley:
    """The people at a valley station: Waiting and Taking for a queue whose seats are all taken in turn."""

    def __init__(self, kind, people=14, first_pass=16.0, seed=0, hill=.16):
        self.lift = LIFTS[kind]
        self.kind, self.chair, self.hill = kind, kind.endswith("Chair"), hill
        lift, self.seats = self.lift, self.lift["seats"]
        self.people = [1000 * seed + k + 1 for k in range(people)]
        self.queue, self.path = Way([(x, 0, z, 0) for x, z in lift["queue"]]), Way(lift["path"])
        self.interval = lift["spacing"] / lift["speed"]
        self.reach = .5 * lift["speed"] * lift["take"]
        lead = 4.6 + (self.path.length + 1) / 1.1
        self.passes = [first_pass + self.interval * (k // self.seats) for k in range(people)]
        self.leaves = [p - lead + (.7 if k % self.seats else 0) for k, p in enumerate(self.passes)]

    @staticmethod
    def wave(behind):
        return min(2.6, .2 * behind)

    def ahead(self, k, t):
        left = float(k)
        for n in range(k):
            since = t - self.leaves[n] - self.wave(k - n)
            if since > 0:
                left -= 1 if since >= 1.2 else ease(since / 1.2)
        return max(left, 0.0)

    def stands_until(self, k, start):
        until = self.leaves[k]
        for n in range(k):
            begins = self.leaves[n] + self.wave(k - n)
            if begins + 1.2 > start:
                until = min(until, max(begins, start))
        return until

    def place(self, k, ahead):
        """QueuePlace: (x, y, z, built), yaw."""
        person, spread = self.people[k], .35 if self.seats > 1 else 0.0
        widened = ease((ahead - 2) / 8)
        look = unit(person, 21), unit(person, 22)
        untidy = clamp(.5 * ahead)
        across = mix(-spread if k % 2 == 0 else spread, .95 * (-1.5, .5, -.5, 1.5)[k % 4] + (-.24 if k // 4 % 2 == 0 else .24), widened) + untidy * .14 * (look[0] - .5)
        head, tail, x = 1.6 / min(self.seats, 2), .4, clamp((ahead - 2) / 8)
        distance = head * ahead + (tail - head) * (8 * (x ** 3 - .5 * x ** 4) + max(ahead - 10, 0)) + untidy * .24 * (look[1] - .5)
        at, yaw = self.queue.at(distance)
        yaw += pi
        at = at + (across * cos(yaw), 0, -across * sin(yaw), 0)
        return at, remainder(yaw + untidy * .22 * (.5 * (look[0] + look[1]) - .5), tau)

    def talk(self, k, time):
        """TalkIn for a row of four whose two inner ones have stood long enough: (start, scene, 0) near this second."""
        if k % 4 not in (1, 2):
            return []
        pair = k // 4
        return [((floor(time / 26) + c + unit(pair + 7, 29)) * 26, TELLS if k % 4 == 2 else LISTENS, 0) for c in (-1, 0, 1)]

    def moment(self, k, t):
        """Where the k-th person is, from the queue to riding up the hill."""
        out = self.unlifted(k, t)
        if not out.deck and out.clip not in ("TBar", "TBarRight", "RopeTow"):
            out.place = out.place + (0, (1 - out.built) * self.snow(out.place[2]), 0)
        return out

    def unlifted(self, k, t):
        person, lift = self.people[k], self.lift
        seat = k % self.seats
        if t < self.leaves[k]:
            ahead = self.ahead(k, t)
            at, yaw = self.place(k, ahead)
            step = ahead - floor(ahead)
            if 1e-4 < step < 1 - 1e-4:
                return Moment(at[:3], yaw, "Shuffle", step_phase(ahead))
            scene, free = (*episode(person, t)[:2], 0), True
            for talk in self.talk(k, t):
                if not talk[0] <= t < talk[0] + 3:
                    free = free and (talk[0] + 3 <= scene[0] or talk[0] >= scene[0] + 3)
                    continue
                first = k - 1 if k % 4 == 2 else k
                abreast = ease((self.ahead(first, talk[0]) - 2) / 8) >= .5
                if abreast and first + 1 < len(self.people) and min(self.stands_until(first, talk[0]), self.stands_until(first + 1, talk[0])) >= talk[0] + 3:
                    return Moment(at[:3], yaw, *played(talk, t))
                return Moment(at[:3], yaw, *idle(person, t))
            if free and t < scene[0] + 3 and self.stands_until(k, scene[0]) >= scene[0] + 3:
                return Moment(at[:3], yaw, *played(scene, t))
            return Moment(at[:3], yaw, *idle(person, t))
        side = 0 if self.seats == 1 else -1 if k % 2 == 0 else 1
        left = self.ahead(k, self.leaves[k])
        arrive, step_in = self.passes[k] - 4.6 + (.7 if seat else 0), self.passes[k] - 3.8
        nose = np.array([0, 0, -side * .45, 0])

        def abreast(at, yaw, w):
            return at + (side * .42 * w * cos(yaw), 0, -side * .42 * w * sin(yaw), 0)

        if t < arrive:
            start, facing = self.place(k, left)
            way = Way([start, *lift["path"]])
            share = steadily((t - self.leaves[k]) / (arrive - self.leaves[k]))
            gone = share * way.length
            at, yaw = way.at(gone)
            at = abreast(at, yaw, ease(gone)) + nose * ease((gone - way.length + 1.2) / 1.2)
            yaw = mix_angle(mix_angle(facing, yaw, ease(gone / .6)), 0, ease((gone - way.length + .7) / .7))
            begun = step_phase(left)
            strides = max(round(2 * (begun + way.length / STRIDE)), floor(2 * begun) + 1) * .5
            return Moment(at[:3], yaw, "Shuffle", mix(begun, strides, share) % 1, deck=at[3] > .5, built=at[3])
        end, facing = self.path.at(self.path.length)
        beside = abreast(end, facing, 1) + nose
        mark = np.array(lift["mark"], float) + (on_mark(lift, seat, 0), 0, 0, 0)
        step = (t - step_in) / 2.4
        if step < 1:
            share = steadily(step)
            at, aside = mix(beside, mark, share), mark[0] - beside[0]
            at[2] = mix(beside[2], mark[2], ease((share - .7) / .3))
            steps = share * max(round(abs(aside) / .55), 1)
            return Moment(at[:3], 0.0, *(("SideStep", (steps if aside > 0 else -steps) % 1) if step > 0 else idle(person, t)), deck=at[3] > .5)
        return self.taking(k, t)

    def taking(self, k, t):
        """Taking, with the carrier's own place blended in (MapRider)."""
        lift, seat = self.lift, k % self.seats
        since = t - self.passes[k]
        carried = lift["speed"] * since + lift["forward"]
        s = clamp((carried - (lift["mark"][2] - self.reach)) / (2 * self.reach))
        share = .5 + .5 * s if s > 0 else .5 * clamp((since + 1.4) / 1.2)
        mark = np.array(lift["mark"], float) + (on_mark(lift, seat, share), 0, 0, 0)
        clip = on_this_side(lift, seat, "BoardChair" if self.chair else "BoardBar")
        own = mark + (0, 0, self.reach * s * s, 0)
        if s >= 1:
            return self.riding(k, t)
        height = lift["rope"] - 2.40 if self.chair else 0.0  # the rope is level at the station
        return Moment(np.array([own[0], mix(own[1], height, s), own[2]]), 0.0, clip, share, deck=self.chair)

    def taken_at(self, k):
        return self.passes[k] + (self.lift["mark"][2] + self.reach - self.lift["forward"]) / self.lift["speed"]

    def riding(self, k, t, cycles=None):
        """On the carrier: level at the station, then up a hill of an even slope."""
        lift, seat = self.lift, k % self.seats
        along = lift["speed"] * (t - self.passes[k]) + lift["forward"]
        clip, seconds = ("Chair", 2.4) if self.chair else ("TBar", 2.0)
        phase = ((t - self.taken_at(k)) / seconds) % 1
        x = lift["g"] + seat_across(lift, seat)
        if self.chair:
            return Moment(np.array([x, lift["rope"] - 2.40 + .22 * max(along - 4, 0), along]), 0.0, clip, phase, deck=True)
        up = self.normal(along)
        ahead = -up[2] * lift["hold"]
        return Moment(np.array([x, self.snow(along + ahead), along + ahead]), 0.0, on_this_side(lift, seat, clip), phase, up)

    def snow(self, z):
        """Level to 7 m past the wheel, then rounded into the slope."""
        return self.hill * 2 * np.log1p(np.exp(np.clip((z - 9) / 2, -50, 50)))

    def normal(self, z):
        slope = (self.snow(z + .9) - self.snow(z - .9)) / 1.8
        tilted = slope * ease((z - self.lift["mark"][2] - self.reach) / 4)
        up = np.array([0, 1, -tilted])
        return up / np.linalg.norm(up)

    def duty(self, t):
        """AttendantDuty while carriers with riders come: clip, phase."""
        bar = self.kind == "TBar"
        begins = -.6867 if bar else (self.lift["mark"][2] - self.lift["forward"]) / self.lift["speed"] - 1.4
        since, until = min((t - p for p in self.passes if p <= t), default=inf), min((p - t for p in self.passes if p > t), default=inf)
        for passed in (since, -until):
            share = (passed - begins) / 3
            if 0 < share < 1:
                return "AttendantBar" if bar else "AttendantHelp", share
        rested, left = since - begins - 3, until + begins
        nobody, joins = rested + left >= 24, 4 * ceil((t - rested + 20) / 4) - (t - rested) if rested < inf else 0
        clock = nobody and rested >= joins
        if nobody and not clock and rested >= 16:
            return "Attendant", ((4 + sum(p <= t for p in set(self.passes))) % 4 + (rested - 16) / (joins - 16)) / 4
        cell = floor((t if clock else rested) / 4)
        begun, which = (t if clock else rested) - 4 * cell, max(cell, 0) + (0 if clock else sum(p <= t for p in set(self.passes)))
        if begun + left < 4 and cell > 0 and (not clock or rested - begun - 4 >= joins - .001):
            begun, which = begun + 4, which - 1
        whole = begun + left if begun + left < 8 else 4
        return "Attendant", (which % 4 + begun / whole) / 4 if 0 <= begun < whole and whole >= 2.5 else 0.0

    def attendant(self, t):
        x, y, z, floor_ = self.lift["helper"]
        clip, phase = self.duty(t)
        return Moment(np.array([x, y, z]), pi / 2, clip, min(phase, LAST_PHASE), deck=True)


class Summit:
    """Getting off: MapRider past Release, then six seconds to the guest's own place."""

    def __init__(self, kind, seat=0, person=5, stand=(9.0, 6.0, 2.5), hill=.16):
        self.lift, self.seat, self.person, self.stand, self.hill = LIFTS[kind], seat, person, stand, hill
        self.kind, self.chair = kind, kind.endswith("Chair")
        self.out = Way(self.lift["out"])
        # Summit::ExitSeconds: at the rope's speed for `straight` metres, then slower and slower.
        self.stop = (self.lift["straight"] + 2 * (self.out.length - self.lift["straight"])) / self.lift["speed"]

    def leaving(self, since):
        lift, u = self.lift, clamp(since, 0, self.stop)
        straight = lift["straight"] / lift["speed"]
        slowing = max(u - straight, 0.0)
        gone = lift["speed"] * (u - .5 * slowing * slowing / max(self.stop - straight, .01))
        at, way = self.out.at(gone)
        apart = 0.0 if self.kind == "RopeTow" else seat_across(lift, self.seat)
        gives = clamp(since / (.7 if self.chair else .55))  # kChairApartSeconds / kApartSeconds: off at once, gently into the end
        apart += (.46 * np.sign(apart) - apart) * gives * gives * (6 - 8 * gives + 3 * gives * gives)  # they slide apart as their arms open
        way *= ease(gone / .6)
        return np.array([at[0] + apart * cos(way), at[1], at[2] - apart * sin(way)]), way, at[3] > .5

    def moment(self, t, settle=None):
        """`t` 0 is letting go. `settle`: the second in which the lift hands the guest over; None is never."""
        lift = self.lift
        clip = on_this_side(lift, self.seat, "BoardChair" if self.chair else "BoardBar")
        carried = np.array([lift["g"] + seat_across(lift, self.seat), lift["rope"] - 2.40 if self.chair else 0.0, lift["release"] + lift["speed"] * t])
        if t < 0:
            ride = on_this_side(lift, self.seat, "Chair" if self.chair else "TBar")
            slope = 0 if self.chair else self.hill * ease(-lift["speed"] * t / 4)
            up = np.array([0, 1, -slope]) / hypot(1, slope)
            carried[1] += slope * (carried[2] - lift["release"]) if not self.chair else .22 * min(carried[2] + 6, 0)
            return Moment(carried, 0.0, ride, (t / (2.4 if self.chair else 2.0)) % 1, up, deck=self.chair)
        own, way, deck = self.leaving(t)
        w = ease(t / .4) if carried[2] < 0 else 1.0
        clip, phase = (clip, 1 - t / 1.2) if t < 1.2 else idle(self.person, t)
        out = Moment(mix(carried, own, w), way * w, clip, clamp(phase, 0, LAST_PHASE), deck=deck)
        if settle is not None and t > settle:
            glided = glide((out.place, out.yaw), (np.array([self.stand[0], 0, self.stand[1]]), self.stand[2]), (t - settle) / 6.0, self.person, t)
            if t < 1.2:
                glided.clip, glided.phase = out.clip, out.phase
            return glided
        return out


def glide(a, b, share, person, t):
    """Glide: standing upright on its skis from one place to another."""
    w, way = ease(share), b[0] - a[0]
    out = Moment(mix(a[0], b[0], w), b[1], *idle(person, t))
    out.yaw = mix_angle(mix_angle(a[1], atan2(way[0], way[2]), ease(w / .2)), b[1], ease((w - .8) / .2))
    return out


def walk(a, b, seconds, person, t):
    """Walk: over the snow to a place in the queue, in Shuffle steps of 1.3 m."""
    way, share = b[0] - a[0], clamp(t / seconds)
    if share >= 1:
        return Moment(b[0], b[1], *idle(person, t))
    length, w = float(hypot(way[0], way[2])), ease(share)
    yaw = mix_angle(mix_angle(a[1], atan2(way[0], way[2]), ease(w * length)), b[1], ease(1 - (1 - w) * length))
    steps = w * max(round(length / 1.3), 1)
    return Moment(mix(a[0], b[0], w), yaw, "Shuffle", min(steps - floor(steps), LAST_PHASE))


def walk_seconds(length):
    return clamp(length / 2.2, 2.0, 60.0)
