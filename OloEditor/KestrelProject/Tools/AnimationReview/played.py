"""Measures people in the running game (#1748): the people.csv that KestrelRunFilm.* writes beside its pictures.

    python played.py <people.csv> [--jobs=6] [--place=bend] [--guest=17]
    python played.py --controls          a crowd that is right and the same one broken on purpose

Each row is somebody in one frame: their transform, clip and phase, and how far their skis' ends were from the ground. This puts the
body there, as measure.py does for a movement out of game.py, and holds it against limits.py. The clips have to be the
ones the film was made with: run it in the worktree of the film.
"""

import csv
import sys
from collections import Counter, defaultdict
from concurrent.futures import ProcessPoolExecutor

import numpy as np

import measure
from limits import LIMITS
from measure import J, TAIL, TIP, turned
from movements import Movement

NAMES = list(measure.BODY.clips)
LOOPS = measure.BODY.loops
FALLEN = ("Fall", "Lie", "GetUp", "RestOnBack", "StepBackIn")
LEAST = 1.0   # seconds somebody has to be in the film
AXES = ("side", "up", "ahead")
SEEN = ("Head", "Chest", "Hips", "LeftHand", "RightHand", "LeftForeArm", "RightForeArm", "LeftLeg", "RightLeg", "LeftFoot", "RightFoot")
ALIKE = .10   # metres: nothing of two people is further apart than three pixels at the game's usual distance of 45 m


class Person:
    """One guest at one filmed place, from first to last frame."""

    def __init__(self, rows):
        self.guest, self.skill = int(rows[0]["guest"]), int(rows[0]["skill"])
        self.times = np.array([float(r["second"]) for r in rows])
        self.at = np.array([[float(r[k]) for k in "xyz"] for r in rows])
        up, ahead = (np.array([[float(r[f"{a}_{k}"]) for k in "xyz"] for r in rows]) for a in AXES[1:])
        # A film older than the side's own column: right for everybody who does not stand across a slope.
        side = np.array([[float(r[f"side_{k}"]) for k in "xyz"] for r in rows]) if "side_x" in rows[0] else np.cross(up, ahead)
        self.axes = np.stack([side, up, ahead], 2)
        self.clips = [NAMES[int(r["clip"])] for r in rows]
        self.phases = np.array([float(r["phase"]) for r in rows])
        self.over = 100 * np.array([[float(r[k + "_over_ground"]) for k in ("tip", "boot", "tail")] for r in rows])
        self.speed = np.gradient(self.at, self.times, axis=0)

    def frame(self, k):
        m = np.eye(4)
        m[:3, :3], m[:3, 3] = self.axes[k], self.at[k]
        return m

    def moment(self, t):
        return Shown(self, t)

    def movement(self, name):
        down = [t for t, c in zip(self.times, self.clips) if c.startswith(FALLEN)]
        return Movement(name, "", self.times[-1] - self.times[0], self.moment, begins=self.times[0], down=((down[0], down[-1]),) if down else ())


class Shown:
    """Between two filmed frames: the place on a curve through them, the rest straight from one to the other."""

    def __init__(self, person, t):
        times = person.times
        k = int(np.clip(np.searchsorted(times, t, "right") - 1, 0, len(times) - 2))
        gap = times[k + 1] - times[k]
        w = float(np.clip((t - times[k]) / gap, 0, 1))
        a, b, va, vb = person.at[k], person.at[k + 1], person.speed[k] * gap, person.speed[k + 1] * gap
        self.place = a * (1 + 2 * w) * (1 - w) ** 2 + va * w * (1 - w) ** 2 + b * w * w * (3 - 2 * w) + vb * w * w * (w - 1)
        self.axes = person.axes[k] * (1 - w) + person.axes[k + 1] * w
        self.clip, self.phase = person.clips[k if w < .5 else k + 1], person.phases[k if w < .5 else k + 1]
        if person.clips[k] == person.clips[k + 1]:
            step = person.phases[k + 1] - person.phases[k]
            if LOOPS[self.clip] and abs(step) > .5:  # over its end, or backwards over its beginning
                step -= np.sign(step)
            self.phase = (person.phases[k] + w * step) % 1 if LOOPS[self.clip] else person.phases[k] + w * step

    def frame(self):
        m = np.eye(4)
        m[:3, :3], m[:3, 3] = self.axes, self.place
        return m


def read(path, place=None, guest=None):
    """place -> [Person]; somebody who was out of the film for a while counts as two."""
    rows, cut = defaultdict(list), 0
    with open(path, newline="") as file:
        for r in csv.DictReader(file):
            if not r["tail_over_ground"]:
                cut += 1
                continue
            if place in (None, r["place"]) and guest in (None, r["guest"]):
                rows[r["place"], r["guest"]].append(r)
    if cut:
        print(f"{path}: {cut} line without its end left out: the film was stopped", file=sys.stderr)
    out = defaultdict(list)
    for (where, _), film in rows.items():
        cuts = [0] + [i for i in range(1, len(film)) if int(film[i]["frame"]) != int(film[i - 1]["frame"]) + 1] + [len(film)]
        for a, b in zip(cuts, cuts[1:]):
            if b - a > 2 and float(film[b - 1]["second"]) - float(film[a]["second"]) >= LEAST:
                out[where].append(Person(film[a:b]))
    return out


# ── What only the game can get wrong ─────────────────────────────────────────

def on_the_ground(people):
    """clip -> (worst metres of a ski's end or a boot off the ground in cm, share of the frames over the limit)."""
    rows = defaultdict(list)
    for p in people:
        for clip, over in zip(p.clips, abs(p.over).max(1)):
            if not clip.startswith(FALLEN):
                rows[clip].append(over)
    bad = LIMITS["above the snow cm"][1]
    return {clip: (max(v), 100 * np.mean(np.array(v) > bad), len(v)) for clip, v in rows.items()}


def spinning(p):
    """The fastest turn on the snow in degrees a second, and the seconds somebody slides backwards."""
    yaw = np.unwrap(np.arctan2(p.axes[:, 0, 2], p.axes[:, 2, 2]))
    turn = np.degrees(abs(np.gradient(yaw, p.times)))
    pace = np.hypot(p.speed[:, 0], p.speed[:, 2])
    way = np.arctan2(p.speed[:, 0], p.speed[:, 2])
    off = np.degrees(abs((way - yaw + np.pi) % (2 * np.pi) - np.pi))
    up = np.array([not c.startswith(FALLEN) for c in p.clips])
    k = int(np.where(up, turn, 0).argmax())
    return turn[k] if up[k] else 0.0, k, np.mean((off > 100) & (pace > 1) & up) * (p.times[-1] - p.times[0])


def jumping(p):
    """The furthest anybody was from where an even way would have had them, cm between two filmed frames."""
    off = np.linalg.norm(p.at[2:] - 2 * p.at[1:-1] + p.at[:-2], axis=1)
    return (100 * off.max(), int(off.argmax()) + 1) if len(off) else (0.0, 0)


def rushing(p):
    """The fastest anybody goes, metres a second, and since when; and how long it is faster than anybody skis."""
    v = np.linalg.norm(np.diff(p.at, axis=0), axis=1) / np.diff(p.times)
    fast = v > LIMITS["fastest m/s"][1]
    return v.max(), int(v.argmax()), np.sum(np.diff(p.times)[fast])


def one_place(people):
    """(seconds, nearest metres, one, the other) of pairs who stand or go inside each other."""
    pairs = defaultdict(list)
    for t in np.arange(min(p.times[0] for p in people), max(p.times[-1] for p in people), .1):
        rows = [(p, int(np.searchsorted(p.times, t - 1e-6))) for p in people if p.times[0] <= t <= p.times[-1]]
        at = np.array([p.at[k] for p, k in rows])
        if len(at) < 2:
            continue
        gap = np.linalg.norm(at[:, None] - at[None], axis=2)
        for i, j in zip(*np.where(np.triu(gap < .3, 1))):
            pairs[rows[i][0].guest, rows[j][0].guest].append(gap[i, j])
    return sorted(((.1 * len(v), min(v), *who) for who, v in pairs.items()), reverse=True)


def together(people, every=1.7):
    """Of those who stand within 1.7 m of each other: how many look the same at the same moment, whatever clip it is; how
    many skis lie across others'."""
    same = pairs = crossed = standing = 0
    nearest, doing = 9.0, Counter()

    def cut(a, b, c, d):
        turn = lambda p, q, r: (q[0] - p[0]) * (r[1] - p[1]) - (q[1] - p[1]) * (r[0] - p[0])
        return turn(a, b, c) * turn(a, b, d) < 0 and turn(c, d, a) * turn(c, d, b) < 0

    for t in np.arange(min(p.times[0] for p in people), max(p.times[-1] for p in people), every):
        rows = []
        for p in people:
            if not p.times[0] <= t <= p.times[-1]:
                continue
            k = int(np.searchsorted(p.times, t))
            if np.linalg.norm(p.speed[k]) > .3:
                continue
            place, turn = measure.BODY.pose(p.clips[k], p.phases[k])
            f = p.frame(k)
            skis = [[(f[:3, :3] @ (place[0, J[s + "Ski"]] + turned(turn[0, J[s + "Ski"]], end)) + f[:3, 3])[[0, 2]] for end in (TAIL, TIP)] for s in ("Left", "Right")]
            rows.append((p.at[k][[0, 2]], p.clips[k], place[0, [J[part] for part in SEEN]], skis))
        doing.update(r[1] for r in rows)
        standing += len(rows)
        for i, (a, _, body, skis) in enumerate(rows):
            near = [r for j, r in enumerate(rows) if j != i and np.hypot(*(a - r[0])) < 2.6]
            crossed += any(cut(*mine, *theirs) for r in near for mine in skis for theirs in r[3])
            for b, _, other, _ in rows[i + 1:]:
                if (gap := np.hypot(*(a - b))) < 1.7:
                    pairs += 1
                    nearest = min(nearest, gap)
                    same += np.linalg.norm(body - other, axis=1).max() < ALIKE
    return 100 * same / max(pairs, 1), 100 * crossed / max(standing, 1), nearest, pairs, doing


def whole(job):
    where, p = job
    movement = p.movement(f"{where} {p.guest}")
    found = measure.measure(movement)
    turning = np.array([c.startswith("Turns") for c in p.clips])
    lean = None
    if turning.mean() > .5 and p.times[-1] - p.times[0] > 3:
        needed, shown, speed = measure.leaning(measure.series(movement))
        k = 12 + abs(needed[12:-12]).argmax()
        lean = abs(needed[k]), np.sign(needed[k]) * shown[k], speed[k]
    return where, p.guest, p.skill, found, lean


def report(film, jobs):
    for where, people in film.items():
        print(f"\n== {where}: {len(people)} people")
        for clip, (worst, share, frames) in sorted(on_the_ground(people).items(), key=lambda r: -r[1][0]):
            print(f"   skis off the ground, {clip:22} at most {worst:5.1f} cm, over {LIMITS['above the snow cm'][1]:.0f} cm in {share:3.0f} % of {frames} pictures")
        turns = sorted(((*spinning(p), p) for p in people), key=lambda r: -r[0])[:3]
        print("   turns fastest:", "; ".join(f"{t:.0f} degrees a second ({p.guest}, {p.clips[k]}, at {p.times[k]:.1f} s)" for t, k, _, p in turns))
        back = [(b, p.guest) for _, _, b, p in ((*spinning(p), p) for p in people) if b > .1]
        print("   slides backwards:", "; ".join(f"{g} for {b:.1f} s" for b, g in back) or "nobody")
        jumps = sorted(((*jumping(p), p) for p in people), key=lambda r: -r[0])[:3]
        print("   out of an even way, two pictures:", "; ".join(f"{d:.0f} cm ({p.guest}, {p.clips[k]}, at {p.times[k]:.1f} s)" for d, k, p in jumps))
        rush = sorted(((*rushing(p), p) for p in people), key=lambda r: -r[0])[:3]
        print("   fastest:", "; ".join(f"{v:.1f} m/s ({p.guest}, {p.clips[k]}, at {p.times[k]:.1f} s" + (f", {s:.2f} s faster than anybody skis)" if s else ")") for v, k, s, p in rush))
        inside = [r for r in one_place(people) if r[0] > LIMITS["in one place s"][0]]
        print("   inside each other:", "; ".join(f"{a} and {b} for {s:.1f} s, {100 * near:.0f} cm" for s, near, a, b in inside[:6]) or "nobody")
        same, crossed, nearest, pairs, doing = together(people)
        if pairs:
            print(f"   standing: {same:.0f} % of {pairs} neighbours look the same, {crossed:.0f} % with a ski across somebody's, the closest two {nearest:.2f} m; {dict(doing.most_common(5))}")
    with ProcessPoolExecutor(jobs, initializer=measure.rig.give_way) as pool:
        rows = list(pool.map(whole, [(where, p) for where, people in film.items() for p in people]))
    print("\n== every limit, over everybody: how many are beyond it, and the worst")
    for name, (good, bad, _) in LIMITS.items():
        found = [(r[3][name][0], r) for r in rows if name in r[3]]
        wrong = [f for f in found if f[0] > bad]
        if wrong:
            value, (where, guest, skill, all_, _) = max(wrong, key=lambda f: f[0])
            print(f"   {name:22} {len(wrong):3} of {len(found)}: {value:.1f} ({good} / {bad}) {where}, guest {guest} skill {skill}, {all_[name][1]:.1f} s, {all_[name][2]}")
    for where, guest, skill, _, lean in rows:
        if lean:
            print(f"   lean: {where}, guest {guest} skill {skill}: {lean[2]:.1f} m/s, needs {lean[0]:.0f} degrees, shows {lean[1]:.0f}")


def controls():
    """Two queues and two skiers: as they should be, and broken."""
    from game import Run, Valley

    def rows(who, moment, seconds, change=lambda t, m: None, ground=lambda x, z: 0.0):
        out = []
        for i in range(int(seconds * 20)):
            t = i / 20
            m = moment(t)
            f = m.frame()
            change(t, f)
            ends = [f[:3, 3] + z * f[:3, 2] for z in (.97, 0, -.9)]
            row = {"guest": who, "skill": 670, "second": t, "clip": NAMES.index(m.clip), "phase": m.phase, "frame": i}
            row.update({k: f[j, 3] for j, k in enumerate("xyz")})
            row.update({f"{a}_{k}": f[j, i2] for i2, a in enumerate(AXES) for j, k in enumerate("xyz")})
            row.update({n + "_over_ground": e[1] - ground(e[0], e[2]) for n, e in zip(("tip", "boot", "tail"), ends)})
            out.append(row)
        return Person(out)

    run = Run(guest=4, skill=670, grade=.34)
    begins = run.moving * .4
    slope = lambda x, z: -.34 * z

    def lift(t, f):
        f[1, 3] += .1

    def spin(t, f):
        a = max(t - 4, 0) * 6
        c, s = np.cos(a), np.sin(a)
        f[:3, :3] = np.array([[c, 0, s], [0, 1, 0], [-s, 0, c]]) @ f[:3, :3]

    def hop(t, f):
        f[0, 3] += .9 * (t > 4)

    good, high, spun, hopped = (rows(1, lambda t: run.moment(begins + t), 8, c, slope) for c in (lambda t, m: None, lift, spin, hop))
    valley = Valley("DoubleChair", 24, first_pass=60)
    queue = [rows(k, lambda t, k=k: valley.moment(k, 20 + t), 8) for k in range(24)]
    copies = [rows(k, lambda t, k=k: valley.moment(k, 20), 8) for k in range(24)]
    for p in copies:
        p.clips = ["Queue"] * len(p.clips)
    apart = [rows(k, lambda t, k=k: valley.moment(k, 20), 8) for k in range(24)]
    for k, p in enumerate(apart):
        # Seven people who do something else each, whether it belongs in a queue or not.
        clip, phase = (("Queue", 0), ("AtEase", .6), ("StopSignal", .5), ("Shovel", .3), ("Tuck", 0), ("Shuffle", .33), ("GetUp", .78))[(k + 2 * (k // 4)) % 7]
        p.clips, p.phases = [clip] * len(p.clips), p.phases * 0 + phase
    checks = (("skis on the ground", max(v[0] for v in on_the_ground([good]).values()), max(v[0] for v in on_the_ground([high]).values()), LIMITS["above the snow cm"][1]),
              ("turns fastest, degrees a second", spinning(good)[0], spinning(spun)[0], LIMITS["whole person turns deg/s"][1]),
              ("slides backwards, seconds", spinning(good)[2], spinning(spun)[2], LIMITS["slides backwards s"][1]),
              ("out of an even way, cm", jumping(good)[0], jumping(hopped)[0], LIMITS["off an even way cm"][1]),
              ("fastest, m/s", rushing(good)[0], rushing(hopped)[0], LIMITS["fastest m/s"][1]),
              ("inside each other, seconds", sum(r[0] for r in one_place(apart)), sum(r[0] for r in one_place([good, hopped])), LIMITS["in one place s"][1]),
              ("neighbours who look the same, %", together(apart)[0], together(copies)[0], LIMITS["same pose beside % "][1]))
    failed = 0
    for name, right, broken, limit in checks:
        ok = right <= limit < broken
        failed += not ok
        print(f"{'ok  ' if ok else 'FAIL'} {name}: right {right:.1f}, broken {broken:.1f}, limit {limit}")
    # The same body, clip for clip, as measure.py sees it without the way through a file.
    direct = measure.measure(Movement("", "", 7.9, run.moment, begins=begins))
    filmed = measure.measure(good.movement("control"))
    for name in ("knee bend", "off balance cm", "hand m/s", "trunk side"):
        near = abs(direct[name][0] - filmed[name][0]) < .12 * max(direct[name][0], 1)
        failed += not near
        print(f"{'ok  ' if near else 'FAIL'} {name}: straight from the rules {direct[name][0]:.1f}, out of a film {filmed[name][0]:.1f}")
    print(f"queue now, for the record: {together(queue)[:4]}")
    sys.exit(failed)


if __name__ == "__main__":
    flags = dict((a[2:].split("=", 1) + ["1"])[:2] for a in sys.argv[1:] if a.startswith("--"))
    files = [a for a in sys.argv[1:] if not a.startswith("--")]
    if "controls" in flags:
        controls()
    if not files or "help" in flags:
        sys.exit(__doc__)
    report(read(files[0], flags.get("place"), flags.get("guest")), int(flags.get("jobs", 6)))
