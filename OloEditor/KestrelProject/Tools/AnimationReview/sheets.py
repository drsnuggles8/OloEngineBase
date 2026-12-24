"""Picture sheets and short films of the movements in movements.py, on the processor (#1748).

    python sheets.py <folder> [--jobs=8] [--pictures=12] [--from=s --to=s] [--views=front,side,game] [word ...]
    python sheets.py <folder> --film [--fps=30] [--slow=1] [--views=...] [--from=s --to=s] <movement>

A sheet has a row for each camera. The film is a .gif, or the frames for something else to encode. The camera goes
along with the person and does not turn with them; the grid in the snow is half a metre and stands still.
"""

import sys
from pathlib import Path

import numpy as np
from PIL import ImageDraw

import draw
import measure

VIEWS = {"front": (24, 9, 3.0), "side": (90, 6, 3.0), "back": (180, 14, 3.0), "right": (-90, 6, 3.0), "game": (152, 32, 4.6), "far": (152, 34, 12.0), "above": (180, 80, 3.6)}


class Shown:
    def __init__(self, movement, a=None, b=None, body=None):
        self.movement, self.s = movement, measure.series(movement, body or measure.BODY)
        self.body = body or measure.BODY
        t = self.s.times
        self.a, self.b = t[0] if a is None else a, t[-1] if b is None else b
        first = self.s.frame[np.abs(t - self.a).argmin(), :3, 2]
        self.yaw = np.degrees(np.arctan2(first[0], first[2]))
        self.others = getattr(movement, "others", None)

    def at(self, t):
        return int(np.clip(np.abs(self.s.times - t).argmin(), 0, len(self.s.times) - 1))

    def ground(self, f):
        """The snow near the person as a plane through what is under them."""
        root = self.s.frame[f, :3, 3]
        if self.movement.snow is None:
            up = self.s.frame[f, :3, 1]
            return draw.Snow(root, *plane(up))
        probe = np.array([root, root + (.5, 0, 0), root + (0, 0, .5)])
        high = probe[:, 1] - self.movement.snow(probe)
        up = np.array([-(high[1] - high[0]) / .5, 1, -(high[2] - high[0]) / .5])
        return draw.Snow((root[0], high[0], root[2]), *plane(up / np.linalg.norm(up)))

    def picture(self, t, view, size, target=None, extra=()):
        f = self.at(t)
        azimuth, elevation, high = VIEWS[view]
        root = self.s.frame[f, :3, 3] if target is None else target
        ground = self.ground(f)
        aim = np.array([root[0], (ground.at[1] if target is None else root[1]) + (.80 if high < 4 else .7), root[2]])
        distance = 9 if high < 4 else 14 if high < 8 else 40
        fov = 2 * np.degrees(np.arctan(high / 2 / distance))
        camera = draw.Camera(draw.around(aim, self.yaw + azimuth, elevation, distance), aim, fov, size)
        items = [draw.person(self.body, self.s.place[f], self.s.turn[f])]
        if "bare" in self.s.tags:
            gone = np.isin(self.body.owner, [measure.J[side + g] for side in ("Left", "Right") for g in ("Ski", "Pole")])
            keep = ~gone[self.body.tri].any(1)
            items = [(items[0][0], items[0][1], self.body.tri[keep], self.body.colours[self.body.mat[keep]])]
        items += [thing(t) for thing in getattr(self.movement, "things", ())]
        return draw.picture(items + list(extra), camera, ground)


def plane(up):
    """The grade and the way down of a plane with this normal."""
    return float(np.hypot(up[0], up[2]) / up[1]), float(np.arctan2(up[0], up[2]))


def sheet(movement, folder, pictures=12, views=("front", "side", "game"), a=None, b=None, size=(230, 270)):
    shown = Shown(movement, a, b)
    times = np.linspace(shown.a, shown.b, pictures)
    rows, labels = [], []
    for view in views:
        for t in times:
            f = shown.at(t)
            rows.append(shown.picture(t, view, size))
            labels.append(f"{t - shown.s.times[0]:.2f}s {shown.s.clips[f]} {shown.s.phases[f]:.2f}")
    out = draw.tile(rows, pictures, labels)
    path = Path(folder) / (movement.name.replace(" ", "-").replace(".", "") + ("" if a is None else f"-{a - shown.s.times[0]:.1f}") + ".png")
    out.save(path)
    return str(path)


def film(movement, folder, fps=30, slow=1.0, views=("front", "side", "game"), a=None, b=None, size=(420, 480), name=None):
    shown = Shown(movement, a, b)
    frames = Path(folder) / ((name or movement.name.replace(" ", "-").replace(".", "")) + "-frames")
    frames.mkdir(parents=True, exist_ok=True)
    count = max(int((shown.b - shown.a) * fps * slow), 1)
    for i in range(count):
        t = shown.a + i / fps / slow
        one = draw.tile([shown.picture(t, view, size) for view in views], len(views))
        f = shown.at(t)
        ImageDraw.Draw(one).text((6, size[1] - 16), f"{t - shown.s.times[0]:.2f} s  {shown.s.clips[f]} {shown.s.phases[f]:.2f}" + (f"  slowed {slow:.0f} times" if slow > 1 else ""), fill=(150, 0, 0))
        one.save(frames / f"{i:04}.png")
    return str(frames)


def main():
    import movements
    words = [a for a in sys.argv[1:] if not a.startswith("--")]
    flags = dict((a[2:].split("=", 1) + ["1"])[:2] for a in sys.argv[1:] if a.startswith("--"))
    if not words or "help" in flags:
        sys.exit(__doc__)
    folder, words = Path(words[0]), words[1:]
    folder.mkdir(parents=True, exist_ok=True)
    rows = [m for m in movements.every() if not words or any(w.lower() in m.name.lower() for w in words)]
    jobs = [(m.name, str(folder), flags) for m in rows]
    from concurrent.futures import ProcessPoolExecutor
    with ProcessPoolExecutor(min(int(flags.get("jobs", 8)), len(jobs)), initializer=measure.rig.give_way) as pool:
        for path in pool.map(made, jobs):
            print(path, flush=True)


def made(job):
    import movements
    name, folder, flags = job
    movement = next(m for m in movements.every() if m.name == name)
    views = tuple(flags.get("views", "front,side,game").split(","))
    a, b = (movement.begins + float(flags[k]) if k in flags else None for k in ("from", "to"))
    if "film" in flags:
        return film(movement, folder, int(flags.get("fps", 30)), float(flags.get("slow", 1)), views, a, b)
    return sheet(movement, folder, int(flags.get("pictures", 12)), views, a, b)


if __name__ == "__main__":
    main()
