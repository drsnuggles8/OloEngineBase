"""Short films of the faults the review found, on the processor (#1748).

    python films.py <folder> --ffmpeg=<ffmpeg.exe> [--jobs=8] [--fps=30] [film ...]

A still camera, people who really move through it, and the half-metre grid that lies in the snow. What is under the
snow is red. Every film says in its picture what it shows. Without --ffmpeg the frames stay as pictures.
"""

import copy
import shutil
import subprocess
import sys
from math import pi
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont

import draw
import game
import rig
from game import Summit, Valley, idle, walk
from movements import GENTLE, STEEP, a_run

OUTFITS = ("Loden", "Garnet", "Slate")
SIZE = (1280, 720)
LIFTS = rig.PROJECT / "Assets" / "Models" / "Lifts"
LONGER = ((34, 2.8), (34, 3.4), (36, 3.5), (42, 4.0), (36, 3.2), (34, 3.2), (31, 2.7), (19, .85))

_BODIES, _THINGS = {}, {}


def body(k):
    name = OUTFITS[k % 3]
    if name not in _BODIES:
        _BODIES[name] = rig.Body(rig.SKIER / f"{name}LOD0.gltf")
    return _BODIES[name]


def person(moment, k=0, bare=False):
    b = body(k)
    place, turn = b.pose(moment.clip, moment.phase)
    item = draw.person(b, place[0], turn[0], moment.frame())
    if bare:
        gone = np.isin(b.owner, [b.at[s + g] for s in ("Left", "Right") for g in ("Ski", "Pole")])
        keep = ~gone[b.tri].any(1)
        item = (item[0], item[1], b.tri[keep], b.colours[b.mat[keep]])
    return item


def thing(path, at, yaw=0.0):
    if path not in _THINGS:
        _THINGS[path] = rig.Thing(LIFTS / path)
    t = _THINGS[path]
    q = rig.about((0, 1, 0), yaw)
    return rig.turned(q, t.p) + at, rig.turned(q, t.n), t.tri, t.colours


def words(image, lines, at=(12, 8), size=21, colour=(35, 40, 60)):
    try:
        font = ImageFont.truetype("segoeui.ttf", size)
    except OSError:
        font = ImageFont.load_default(size)
    pen = ImageDraw.Draw(image)
    for i, line in enumerate(lines):
        pen.text((at[0], at[1] + i * (size + 5)), line, fill=colour, font=font)
    return image


def shifted(moment, x=0.0, z=0.0, grade=0.0):
    m = copy.copy(moment)
    m.place = np.asarray(m.place, float) + (x, -grade * z, z)
    return m


class Film:
    """seconds, and second -> picture."""

    def __init__(self, seconds, picture):
        self.seconds, self.picture = seconds, picture


def two(left, right, seconds, titles, size=(640, 720)):
    """Two films side by side."""
    def picture(t):
        out = Image.new("RGB", (2 * size[0], size[1]))
        for i, (one, title) in enumerate(zip((left, right), titles)):
            out.paste(words(one(t, size), title), (i * size[0], 0))
        return out
    return Film(seconds, picture)


def down_the_run(runs, grade, begins, size, eye_back=15.0, high=6.0, fov=30, titles=(), spacing=7.0):
    """Skiers side by side, the camera ahead of them and gliding down with the first at an even pace."""
    pace = np.mean([r.cruising for r in runs]) * runs[0].level

    def picture(t, size=size):
        items, labels = [], []
        z0 = runs[0].moment(begins).place[2]
        for k, run in enumerate(runs):
            start = run.moment(begins).place[2]
            m = run.moment(begins + t)
            x = (k - (len(runs) - 1) / 2) * spacing
            m = shifted(m, x, z0 - start, grade)
            items.append(person(m, k))
            labels.append(m.place + (0, 2.15, 0))
        z = z0 + pace * t
        target = np.array([0, -grade * z + .9, z])
        eye = target + (0, high - grade * eye_back, eye_back)
        camera = draw.Camera(eye, target, fov, size)
        image = draw.picture(items, camera, draw.Snow((0, 0, 0), grade, 0.0), grid=1.0)
        for title, at in zip(titles, labels):
            px, py, _ = camera.project(at[None])
            words(image, [title], (px[0] - 5 * len(title), py[0]), 15)
        return image
    return picture


def longer():
    rows = copy.deepcopy(game.SET["turns"])
    for row, (length, width) in zip(rows, LONGER):
        row["length"], row["width"] = length, width
    return rows


def with_turns(rows, **more):
    keep = game.SET["turns"]
    game.SET["turns"] = rows
    try:
        return a_run(**more)
    finally:
        game.SET["turns"] = keep


def middle(run):
    return run.moving * run.reached((run.begin + 2 * run.turn_length) / run.length)


def film_turns(ability, grade=GENTLE):
    now = a_run(ability, grade, length=500.0)
    then = with_turns(longer(), ability=ability, grade=grade, length=500.0)
    return two(down_the_run([now], grade, middle(now), None, fov=34), down_the_run([then], grade, middle(then), None, fov=34), 7.0,
               ([f"{ability}, {'steep' if grade == STEEP else 'gentle'} ground, as the game shows it now", f"two turns in {now.turn_length / now.cruising:.1f} s"], [f"{ability}, with longer turns", f"two turns in {then.turn_length / then.cruising:.1f} s, the same speed"]))


def film_spin():
    run = a_run("Good", GENTLE)
    begins = run.moving - 5.2
    target = run.moment(run.moving).place + (0.3, .85, -2.0)
    camera = draw.Camera(draw.around(target, 118, 14, 12), target, 27, SIZE)

    def picture(t):
        slow = t < 6.2
        s = begins + (t if slow else 2.6 + (t - 6.2) / 2.5)
        m = run.moment(min(s, run.moving))
        still = s >= run.moving
        if still:
            m.clip, m.phase = idle(4, t)
        return words(draw.picture([person(m, 1)], camera, draw.Snow((0, 0, 0), GENTLE)), ["The end of a run: spins round on the spot while still sliding", "real speed" if slow else "the last seconds again, slowed 2.5 times"])
    return Film(12.6, picture)


def film_junction():
    ends = dict(ends=((1.2, 1.4, 0.0), (-1.0, -1.4, .3)), through=True, passes=True, at_node_height=True)
    run = a_run("Good", STEEP, **ends)

    def picture(t):
        up = t < 4.2
        s = run.moving - 4.0 + t if up else t - 4.2
        m = run.moment(clampt(s, run.moving))
        target = np.array([0, -STEEP * m.place[2] + .8, m.place[2]])
        camera = draw.Camera(draw.around(target, 80, 9, 12), target, 25, SIZE)
        return words(draw.picture([person(m, 2)], camera, draw.Snow((0, 0, 0), STEEP)), ["Up to a junction on a slope of 34 %: 47 cm under the snow (red)" if up else "And on from one: half a metre over it"])
    return Film(8.2, picture)


def clampt(s, end):
    return min(max(s, 0), end)


def film_steps():
    valley = Valley("TBar", 14, 16.0)
    kinds = [2, 3]
    begins = valley.leaves[2] - .5
    target = np.array([2.6, .75, -.4])
    camera = draw.Camera(draw.around(target, 62, 10, 11), target, 26, SIZE)

    def picture(t):
        slow = t >= 6.0
        s = begins + (t if not slow else .6 + (t - 6.0) / 2.5)
        items = [person(valley.moment(k, s), k) for k in kinds + [4, 5]]
        return words(draw.picture(items, camera, draw.Snow()), ["From the queue to the T-bar: about four tiny steps a second, the poles dragged upright through the snow", "real speed" if not slow else "slowed 2.5 times"])
    return Film(13.5, picture)


def film_walk():
    a, b = (np.array([-6.0, 0, 5.0]), .4), (np.array([2.4, 0, -9.0]), 0.0)
    took = game.walk_seconds(16.3)

    def picture(t):
        m = walk(a, b, took, 9, t)
        target = m.place + (0, .75, 0)
        camera = draw.Camera(draw.around(target, 60, 12, 10), target, 24, SIZE)
        return draw.picture([person(m, 0)], camera, draw.Snow())
    return Film(took + .8, lambda t: words(picture(t), ["Over to the queue at 2.2 m a second: more than three steps a second, both poles never leave the snow"]))


def film_statue():
    kinds = [[Summit("TBar", s, 5 + s) for s in (0, 1)], [Summit("SingleChair", 0, 5)]]
    shots = ((kinds[0], np.array([3.2, .75, .6]), 42), (kinds[1], np.array([4.6, .8, -3.1]), 24))
    cameras = [draw.Camera(draw.around(target, azimuth, 11, 10), target, 28, SIZE) for _, target, azimuth in shots]

    def picture(t):
        k = int(t >= 5.0)
        s = t - 1.0 if not k else t - 5.0
        items = [person(top.moment(s), 1 + i) for i, top in enumerate(shots[k][0])]
        sliding = 1.2 <= s < shots[k][0][0].stop
        return words(draw.picture(items, cameras[k], draw.Snow()), [f"Away from the {'single chair (ramp not drawn)' if k else 'T-bar'}: from 1.2 s after letting go no limb moves any more,", "the planted poles are drawn through the snow" + (", now" if sliding else "")])
    return Film(11.0, picture)


def film_chair():
    tops = [Summit("DoubleChair", s, 5 + s) for s in (0, 1)]
    target = np.array([3.6, 1.6, -2.3])
    camera = draw.Camera(draw.around(target, 128, 12, 10), target, 28, SIZE)

    def scene(s):
        items = [person(top.moment(s), i) for i, top in enumerate(tops)]
        deck = lambda x0, x1, z0, z1, y0, y1: (np.array([(x0, y0, z0), (x1, y1, z0), (x1, y1, z1), (x0, y0, z1)], float), np.tile((0, 1.0, 0), (4, 1)), np.array([(0, 2, 1), (0, 3, 2)]), np.tile((.30, .20, .12), (2, 1)))
        lift = tops[0].lift
        z = lift["release"] + lift["speed"] * s - lift["forward"]
        things = [deck(.6, 3.4, -4.4, -.4, 1.045, 1.045), deck(3.4, 5.95, -2.9, -1.3, 1.045, 0.0)]
        if z < 0:
            things.append(thing("DoubleChair/DoubleChairCarrier.gltf", (lift["g"], lift["rope"], z), pi))
        return draw.picture(items + things, camera, draw.Snow())

    def picture(t):
        slow = t >= 4.0
        s = -1.2 + (t if not slow else .9 + (t - 4.0) / 4)
        return words(scene(s), ["Off the double chair: whirled round by 90 degrees in a quarter of a second,", "through the seat they still sit in; " + ("real speed" if not slow else "slowed 4 times")])
    return Film(11.0, picture)


def film_fall():
    runs = [a_run("Beginner", GENTLE, falls=("FallBack", 1.7, .9)), a_run("Intermediate", GENTLE, falls=("Fall", .9, 1.2)), a_run("Good", GENTLE, falls=("FallForward", 1.7, 1.6))]
    starts = [r.moving * r.reached(r.crash / r.length) for r in runs]
    ends = [r.moment(s + 3) for r, s in zip(runs, starts)]
    target = np.array([0, .4, -2.0])
    camera = draw.Camera(draw.around(target, 28, 20, 18), target, 27, SIZE)

    def picture(t):
        s = t - 1.6 if t < 9 else 60
        items = []
        for k, (run, start, end) in enumerate(zip(runs, starts, ends)):
            m = run.moment(min(start + s, start + 40))
            z = end.place[2]
            items.append(person(shifted(m, 3.6 * (k - 1) - end.place[0], -z, GENTLE), k))
        gone = t > 11
        image = draw.picture([] if gone else items, camera, draw.Snow((0, 0, 0), GENTLE))
        return words(image, ["The three falls the game plays: half the speed is gone in one picture, and then nobody moves again" if t < 9 else "a minute later: still the same" if not gone else "then the run's time is over, and they are gone from one picture to the next"])
    return Film(12.5, picture)


def film_slope():
    """The queue of the filmed station: level at the head, then up the other side of the valley."""
    valley = Valley("DoubleChair", 26, 60.0)
    rise = lambda z: .30 * 3 * np.log1p(np.exp(np.clip((-z - 5) / 3, -40, 40)))
    snow = draw.Snow((0, rise(-17.0), -17.0), .30, 0.0)
    target = np.array([6.4, snow.at[1] + (-17.0 + 7.6) * .30 + .7, -7.6])
    camera = draw.Camera(draw.around(target, 66, 6, 10), target, 28, SIZE)

    def picture(t):
        items = []
        for k in range(7, 26):
            m = valley.unlifted(k, 30 + t)
            m.place = np.asarray(m.place) + (0, snow.at[1] + (snow.at[2] - m.place[2]) * .30, 0)
            items.append(person(m, k))
        return words(draw.picture(items, camera, snow), ["A queue on a hillside of 30 %: everybody's skis stay level, the tips stick in the air", "or in the snow (red). In the game the snow hides what is red here"])
    return Film(6.0, picture)


FILMS = {
    "1-skis-on-a-slope": film_slope, "2-turns-beginner": lambda: film_turns("Beginner"), "2-turns-intermediate": lambda: film_turns("Intermediate"), "2-turns-good": lambda: film_turns("Good"),
    "2-turns-expert-steep": lambda: film_turns("Expert", STEEP), "2-turns-beginner-steep": lambda: film_turns("Beginner", STEEP),
    "8-statues-after-the-lift": film_statue, "5-steps-to-the-lift": film_steps, "5-steps-to-the-queue": film_walk, "6-spin-at-the-end": film_spin, "7-junction": film_junction, "8-off-the-chair": film_chair, "9-falls": film_fall,
}


def frame(job):
    name, second, path = job
    if name not in _MADE:
        _MADE[name] = FILMS[name]()
    _MADE[name].picture(second).save(path)


_MADE = {}


def main():
    names = [a for a in sys.argv[1:] if not a.startswith("--")]
    flags = dict((a[2:].split("=", 1) + ["1"])[:2] for a in sys.argv[1:] if a.startswith("--"))
    if not names or "help" in flags:
        sys.exit(__doc__)
    folder, names = Path(names[0]), names[1:] or list(FILMS)
    fps = int(flags.get("fps", 30))
    folder.mkdir(parents=True, exist_ok=True)
    from concurrent.futures import ProcessPoolExecutor
    with ProcessPoolExecutor(int(flags.get("jobs", 8)), initializer=rig.give_way) as pool:
        for name in names:
            frames = folder / (name + "-frames")
            shutil.rmtree(frames, ignore_errors=True)
            frames.mkdir()
            seconds = [float(s) for s in flags["at"].split(",")] if "at" in flags else np.arange(int(FILMS[name]().seconds * fps)) / fps
            list(pool.map(frame, [(name, float(s), str(frames / f"{i:04}.png")) for i, s in enumerate(seconds)], chunksize=2))
            if "ffmpeg" in flags and "at" not in flags:
                subprocess.run([flags["ffmpeg"], "-loglevel", "error", "-y", "-framerate", str(fps), "-i", str(frames / "%04d.png"), "-pix_fmt", "yuv420p", "-crf", "19", "-movflags", "+faststart", str(folder / (name + ".mp4"))], check=True)
                shutil.rmtree(frames)
            print(name, flush=True)


if __name__ == "__main__":
    main()
