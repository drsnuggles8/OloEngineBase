"""Build the dry-stone walls of KESTREL's alps, stone by stone (#2166).

    python build_stone_walls.py [--stage DIR] [--pin] [<Piece> ...]

Needs numpy, scipy, Pillow and meshoptimizer (for build_rocks). A wall is laid as a man lays it: in rows, long flat stones level, a taller one here and there
through two rows, every stone a little further out or in than the next. Between them is nothing: a dark core lies behind.
Stones whose top or end shows are whole blocks. The surface of the stone comes from one CC0 scan of gneiss.

Engine space: x along the wall, y up, origin on the ground in the middle. The rows and the teeth at the open ends are the same in
all pieces and on both sides, so any piece may follow any other, either way round.
"""

from __future__ import annotations

import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path

import numpy as np
from PIL import Image
from scipy.ndimage import gaussian_filter, zoom

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import build_rocks as rocks  # noqa: E402
import kestrel_conifer as mesh_writer  # noqa: E402
import kestrel_nature as nature  # noqa: E402
from kestrel_publish import publish  # noqa: E402

OUT = rocks.OUT.parent / "Walls"
SCAN = "lichen_rock"
SHEET, TILE = 2048, 1.6  # pixels and metres; the picture repeats along u only
JOINT = 0.19  # the lowest part of the sheet: the side of a stone, from its edge into the dark
JOINT_DEEP = 0.12  # metres until a side is dark
FOOT, TOP = 0.74, 0.50  # thickness at the ground and at 1 m
UNDER = 0.36
# The rows from the ground up, in metres, and how far each one's stones stick out past the end of a piece.
ROWS = np.array([0.18, 0.13, 0.17, 0.09, 0.14, 0.08, 0.13, 0.08, 0.10, 0.09, 0.10])
TEETH = np.array([0.10, -0.07, 0.05, -0.11, 0.08, -0.04, 0.11, -0.08, 0.04, -0.06, 0.06])
BASE = np.concatenate([[0], np.cumsum(ROWS)]) - 0.10  # the lowest row stands in the ground
UP_TO = 8  # rows of a plain wall


@dataclass(frozen=True)
class Wall:
    seed: int
    length: float = 4.0
    rise: float = 0.0  # how much its height wanders
    fallen: tuple[float, float] | None = None  # middle and half the width of the breach
    ends: bool = False  # its right end is finished


WALLS = {
    "StoneWall": Wall(3),
    "StoneWallUneven": Wall(8, rise=0.12),
    "StoneWallFallen": Wall(5, fallen=(0.1, 1.0)),
    "StoneWallEnd": Wall(12, length=2.0, ends=True),
}


class Heap:
    """The triangles of all stones, and in `far` those of the version for the distance."""

    def __init__(self, far=True):
        self.far = Heap(False) if far else None
        self.p, self.n, self.t, self.f, self.count = [], [], [], [], 0

    def add(self, p, n, t, f):
        self.p.append(p)
        self.n.append(n / np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-9))
        self.t.append(t)
        self.f.append(np.asarray(f) + self.count)
        self.count += len(p)


def block(heap: Heap, rng, size, place, turn, whole: bool):
    """One stone of about size (width, height, depth), its face to local +Z. A stone that is not whole has no back, and its sides run
    into the dark; a whole one is closed and light all round."""
    w, h, d = size
    # Eight corners at most; a flat stone is a long box with broken corners, no two alike.
    cut = min(w, h) * rng.uniform(0.06, 0.34, 4)
    ring = np.array([
        [-w / 2 + cut[0] * rng.uniform(0.6, 1.8), -h / 2], [w / 2 - cut[1] * rng.uniform(0.3, 1.0), -h / 2],
        [w / 2, -h / 2 + cut[1]], [w / 2 - rng.uniform(0, 0.12) * h, h / 2 - cut[2] * 0.7],
        [w / 2 - cut[2] * rng.uniform(0.6, 1.8), h / 2], [-w / 2 + cut[3], h / 2 - rng.uniform(0, 0.10) * h],
        [-w / 2, rng.uniform(-0.25, 0.25) * h],
    ])  # fmt: skip
    ring += rng.normal(0, 0.05 * min(w, h), ring.shape)
    m = len(ring)
    out = ring / [w, h]
    out /= np.linalg.norm(out, axis=1, keepdims=True)
    tilt = rng.normal(0, 0.10, 2) * [0.7, 1.0]
    bulge = lambda q: q @ tilt  # noqa: E731
    edge = min(0.022, 0.2 * h)
    inner = ring - out * edge * rng.uniform(0.8, 2.0, (m, 1))
    inner = inner * rng.uniform(0.90, 1.0, (m, 1))
    face = np.column_stack([inner, bulge(inner) + rng.normal(0, 0.006, m)])
    rim = np.column_stack([ring, bulge(ring) - edge * rng.uniform(0.7, 1.7, m)])
    middle = np.append(ring.mean(0) + rng.normal(0, 0.08, 2) * [w, h], 0)
    middle[2] = bulge(middle[:2]) + rng.uniform(-0.002, 0.016)
    shift = rng.uniform(0, TILE), rng.uniform(0.3, 1 - 0.31) * TILE * (1 - JOINT)
    front = lambda q: np.column_stack([q[:, 0] + shift[0], np.clip(shift[1] - q[:, 1], 0.01, TILE * (1 - JOINT) - 0.01)])  # noqa: E731
    step = lambda k: (k + 1) % m  # noqa: E731
    p, n, t = [face, rim, middle[None]], [np.column_stack([0.12 * out - tilt, np.ones(m)]), np.column_stack([out, 0.65 * np.ones(m)]), np.append(-tilt, 1.0)[None]], [front(face), front(rim), front(middle[None])]
    f = [q for k in range(m) for q in ((2 * m, k, step(k)), (k, m + k, m + step(k)), (k, m + step(k), step(k)))]
    at = 2 * m + 1
    lengths = np.linalg.norm(np.roll(ring, -1, 0) - ring, axis=1)
    way = np.concatenate([[0], np.cumsum(lengths)])
    ring_out = np.column_stack([out, np.zeros(m)])
    around = np.arange(m + 1) % m
    deep = d if whole else min(d, JOINT_DEEP + 0.03)
    back = np.column_stack([ring * (rng.uniform(0.86, 0.98, (m, 1)) if whole else 0.93), -deep + (rng.normal(0, 0.05 * d, m) if whole else np.zeros(m))])
    if whole:  # light on all sides, at its true size
        side = [np.column_stack([way + shift[0], np.full(m + 1, shift[1] * 0.4)]), np.column_stack([way + shift[0], np.full(m + 1, min(shift[1] * 0.4 + d, TILE * (1 - JOINT) - 0.01))])]
    else:
        side = [np.column_stack([way + shift[0], np.full(m + 1, TILE * (1 - JOINT + 0.006))]), np.column_stack([way + shift[0], np.full(m + 1, TILE * 0.985)])]
    p += [rim[around], back[around]]
    n += [ring_out[around] + [0, 0, 0.25], ring_out[around]]
    t += side
    f += [q for k in range(m) for q in ((at + k, at + m + 1 + k, at + m + 2 + k), (at + k, at + m + 2 + k, at + k + 1))]
    if whole:
        at += 2 * m + 2
        p.append(back)
        n.append(np.column_stack([0.3 * out, -np.ones(m)]))
        t.append(front(back))
        f += [(at, at + k + 1, at + k) for k in range(1, m - 1)]
    P, N = np.concatenate(p), np.concatenate(n).astype(float)
    heap.add(P @ turn.T + place, N @ turn.T, np.concatenate(t), f)
    boxed(heap.far, ring, bulge, tilt, d if whole else 0, front, turn, place)


def boxed(far: Heap, ring, bulge, tilt, d, front, turn, place):
    """The same stone for the distance: its front as one flat piece at the same place of the picture, a whole one with its other sides."""
    low, high = ring.min(0), ring.max(0)
    x, y = ring[:, 0], ring[:, 1]
    area = 0.5 * abs(np.dot(x, np.roll(y, -1)) - np.dot(y, np.roll(x, -1)))
    middle, half = (low + high) / 2, (high - low) / 2
    half = half * np.sqrt(area / np.prod(high - low))  # as large as the stone it stands for
    q = middle + half * np.array([[-1, -1], [1, -1], [1, 1], [-1, 1]])
    a = np.column_stack([q, bulge(q) - 0.006])
    sides = [(a, [*-tilt, 1.0], front(q))]
    if d:
        b = np.column_stack([q * 0.95, np.full(4, -d)])
        for i, j, normal in ((3, 2, [0, 1, 0]), (1, 2, [1, 0, 0]), (0, 3, [-1, 0, 0])):
            p = np.array([a[i], a[j], b[j], b[i]])
            sides.append((p, normal, front(p[:, [0, 2]] if normal[1] else p[:, [2, 1]])))
        sides.append((b[::-1], [0, 0, -1], front(q[::-1])))
    for p, normal, uv in sides:
        n = np.cross(p[1] - p[0], p[2] - p[0])
        faces = [(0, 1, 2), (0, 2, 3)] if n @ np.asarray(normal, float) > 0 else [(0, 2, 1), (0, 3, 2)]
        far.add(p @ turn.T + place, np.tile(np.asarray(normal, float), (4, 1)) @ turn.T, uv, faces)


def about(yaw=0.0, pitch=0.0, roll=0.0):
    c, s = np.cos, np.sin
    ry = np.array([[c(yaw), 0, s(yaw)], [0, 1, 0], [-s(yaw), 0, c(yaw)]])
    rx = np.array([[1, 0, 0], [0, c(pitch), -s(pitch)], [0, s(pitch), c(pitch)]])
    rz = np.array([[c(roll), -s(roll), 0], [s(roll), c(roll), 0], [0, 0, 1]])
    return ry @ rx @ rz


def tall(wall: Wall, x):
    """How high the wall is meant to be at x."""
    x = np.asarray(x, float)
    high = np.full(x.shape, BASE[UP_TO] + 0.02)
    ease = rocks.smoothstep(0, 0.7, wall.length / 2 - np.abs(x)) if not wall.ends else rocks.smoothstep(0, 0.7, x + wall.length / 2)
    if wall.rise:
        high += ease * wall.rise * (np.sin(2.1 * x + wall.seed) + 0.5 * np.sin(4.7 * x + 2 * wall.seed)) / 1.3
    if wall.fallen:
        off = np.abs(x - wall.fallen[0] + 0.10 * np.sin(5 * x)) / wall.fallen[1]
        high = 0.24 + (high - 0.24) * rocks.smoothstep(0.30, 1.05, off)
    if wall.ends:
        high -= 0.16 * rocks.smoothstep(0.3, 1.0, x)
    return high


def laid(wall: Wall, rng, height):
    """The stones of one side as (x0, x1, lowest row, rows), seen from outside. `height` is the wall's, along this side."""
    half = wall.length / 2
    rows = []
    for r in range(len(ROWS)):
        rows.append([-half + TEETH[r], half + TEETH[r]])
    taken = [[] for _ in ROWS]
    stones = []
    for r, high in enumerate(ROWS):
        left, right = rows[r]
        x = left
        while x < right - 1e-6:
            over = next((b for a, b in taken[r] if a - 1e-6 <= x < b - 1e-6), None)
            if over is not None:
                x = over
                continue
            stop = min([a for a, b in taken[r] if a > x] + [right])
            wide = np.clip(high * rng.uniform(1.3, 4.2), 0.15, 0.56)
            end = stop if stop - x < wide + 0.13 else x + wide
            two = r + 1 < len(ROWS) and end - x < 0.42 and rng.random() < 0.16 and x > left + 0.05 and end < right - 0.05
            if two and rows[r + 1][0] + 0.12 < x and end < rows[r + 1][1] - 0.12:
                taken[r + 1].append((x, end))
            stones.append((x, end, r, 2 if two and (x, end) in taken[r + 1] else 1))
            x = end
    return [s for s in stones if BASE[s[2] + s[3]] <= height((s[0] + s[1]) / 2) + 0.03]


def side(heap: Heap, wall: Wall, rng, turned: bool, finish=None):
    """Lay one side. The other one is laid the same way in a frame that is turned round, so its teeth fit too."""
    flip = -1.0 if turned else 1.0
    stones = laid(wall, rng, lambda x: tall(wall, flip * x))
    if finish is not None:  # the wall's end: stones are cut off there, and what is left is whole
        kept = []
        for x0, x1, r, k in stones:
            a, b = (x0, min(x1, finish)) if not turned else (max(x0, -finish), x1)
            if b - a > 0.10:
                kept.append((a, b, r, k))
        stones = kept
    frame = about(np.pi if turned else 0.0)
    for x0, x1, r, k in stones:
        y0, y1 = BASE[r], BASE[r + k]
        beside = lambda x: any(a <= x <= b and q <= r + 0.5 * (k - 1) < q + c for a, b, q, c in stones)  # noqa: E731
        above = np.mean([any(a <= x <= b and q <= r + k < q + c for a, b, q, c in stones) for x in np.linspace(x0 + 0.02, x1 - 0.02, 5)])
        open_end = (x1 + 0.03 < wall.length / 2 - 0.13 and not beside(x1 + 0.03)) or (x0 - 0.03 > -wall.length / 2 + 0.13 and not beside(x0 - 0.03))
        if finish is not None:
            open_end = open_end or abs((x1 if not turned else x0) - flip * finish) < 0.02
        whole = above < 0.99 or open_end
        gap = rng.uniform(0.006, 0.020)
        y = (y0 + y1) / 2 + 0.012 * np.sin(3 * (x0 + x1) / 2 * np.pi / 2)  # rows are not drawn with a ruler
        out = FOOT / 2 - (FOOT - TOP) / 2 * max(y, 0) + np.clip(rng.normal(0, 0.022), -0.040, 0.045)
        deep = out - 0.02 if whole else 0.2
        turn = frame @ about(rng.normal(0, 0.05), rng.normal(0.03, 0.05), rng.normal(0, 0.030))
        block(heap, rng, (x1 - x0 - gap, y1 - y0 - gap * 0.8, deep), frame @ np.array([(x0 + x1) / 2, y, out]), turn, whole)
    return stones


def core(heap: Heap, wall: Wall, finish, crest, step=0.125, reach=0.12):
    """What one sees between the stones: nothing. A dark body inside, well below the edge."""
    half = wall.length / 2
    # It goes a little way into the next piece: two that are tilted against each other open like a hinge.
    x = np.arange(-half, (finish - 0.25 if finish is not None else half) + 1e-6, step)
    x[0] -= 0.09
    x[-1] += 0.09 if finish is None else 0
    # Just below the lower side's stones, so that no gap lets the light through.
    high = np.array([min(crest(np.clip(q + d, 0.02 - half, half - 0.02), s) for d in np.linspace(-reach, reach, 5) for s in (1, -1)) for q in x]) - 0.05
    p, n, f = [], [], []
    for s in (1, -1):
        at = len(p) * len(x)
        p += [np.column_stack([x, np.full(len(x), -UNDER), np.full(len(x), s * (FOOT / 2 - 0.10))]), np.column_stack([x, high, s * (FOOT / 2 - 0.10 - 0.12 * high)])]
        n += [np.tile([0, 0, s], (len(x), 1))] * 2
        for k in range(len(x) - 1):
            a, b, c, d = at + k, at + k + 1, at + len(x) + k + 1, at + len(x) + k
            f += [(a, b, c), (a, c, d)] if s > 0 else [(a, c, b), (a, d, c)]
    m = len(x)
    for k in range(m - 1):
        f += [(m + k, m + k + 1, 3 * m + k + 1), (m + k, 3 * m + k + 1, 3 * m + k)]
    P = np.concatenate(p).astype(float)
    t = np.column_stack([P[:, 0], TILE * (0.94 + 0.03 * P[:, 1] + 0.05 * P[:, 2])])
    heap.add(P, np.concatenate(n).astype(float), t, f)


def build(name: str, wall: Wall, stage: Path) -> list[str]:
    rng = np.random.default_rng(100 + wall.seed)
    heap = Heap()
    half = wall.length / 2
    finish = half if wall.ends else None
    front, back = side(heap, wall, rng, False, finish), side(heap, wall, rng, True, finish)

    def crest(x, only=0):
        """The height of the stones under x, on both sides or on one."""
        tops = [BASE[r + k] for stones, s in ((front, 1), (back, -1)) if only in (0, s) for a, b, r, k in stones if a <= s * x <= b]
        return max(tops) if tops else 0.0

    core(heap, wall, finish, crest)
    core(heap.far, wall, finish, crest, 0.25, 0.22)

    # Coping: flat stones across the wall, not a closed row; on a breach they are what still lies there.
    x = -half + 0.12
    while x < half - 0.12:
        wide = rng.uniform(0.20, 0.46)
        if rng.random() < 0.74:
            high = rng.uniform(0.07, 0.13)
            at = [crest(x + wide * q) for q in (0.2, 0.5, 0.8)]
            if max(at) - min(at) < 0.10:
                turn = about(rng.normal(0, 0.25), rng.normal(0, 0.05), rng.normal(0, 0.05))
                deep = rng.uniform(0.30, 0.48)
                block(heap, rng, (wide, high, deep), np.array([x + wide / 2, max(at) + high / 2 - 0.008, rng.uniform(-0.05, 0.05)]) + turn @ [0, 0, deep / 2], turn, True)
        x += wide + rng.uniform(0.0, 0.10)
    if wall.fallen:
        for k in range(24):  # what fell lies on both sides, more of it on the front
            front_side = k % 3 != 2
            size = (rng.uniform(0.14, 0.38), rng.uniform(0.07, 0.16), rng.uniform(0.12, 0.24))
            away = FOOT / 2 + 0.06 + abs(rng.normal(0, 0.34))
            y = size[1] * 0.22 + max(0, 0.16 - 0.5 * (away - FOOT / 2 - 0.1)) * rng.random()
            turn = about(rng.uniform(0, 2 * np.pi), rng.normal(0, 0.30), rng.normal(0, 0.22))
            block(heap, rng, size, np.array([wall.fallen[0] + rng.normal(0, 0.62), y, away if front_side else -away]) + turn @ [0, 0, size[2] / 2], turn, True)
    names = []
    for piece, stones in ((name, heap), (name + "Far", heap.far)):
        P, N, T = (np.concatenate(v) for v in (stones.p, stones.n, stones.t))
        F = np.concatenate(stones.f).astype(np.uint32)
        mesh = mesh_writer.Mesh(list(P), list(N), list(T / TILE), {name: F.reshape(-1)})
        material = {
            "pbrMetallicRoughness": {"baseColorTexture": {"index": 0}, "metallicFactor": 0, "roughnessFactor": 0.95},
            "normalTexture": {"index": 1},
        }
        mesh_writer.write_gltf(mesh, stage / f"{piece}.gltf", 1.0, {name: material}, ["StoneWall_Color.jpg", "StoneWall_Normal.jpg"])
        (stage / f"{piece}.gltf.oloimport").write_text(rocks.IMPORT_MESH, encoding="utf-8", newline="\n")
        low, high = P.min(0), P.max(0)
        print(f"{piece}: {len(F)} triangles, x[{low[0]:.2f}, {high[0]:.2f}] y[{low[1]:.2f}, {high[1]:.2f}] z[{low[2]:.2f}, {high[2]:.2f}]", flush=True)
        names += [f"{piece}.gltf", f"{piece}.bin", f"{piece}.gltf.oloimport"]
    return names


def pictures(stage: Path, pin: bool) -> None:
    """The stone's surface in the cliffs' grey, lighter and darker by places so that no two stones are alike, and below it the side of a
    stone that runs into the dark."""
    def get(kind, form):
        return Image.open(nature.scan_file(SCAN, kind, "2k", form, pin=pin)).convert("RGB")

    colour = np.asarray(rocks.grade(get("Diffuse", "jpg"), get("arm", "jpg")), np.float32)
    grey = (colour @ rocks.GREY)[..., None]
    broad = gaussian_filter(grey, (90, 90, 0), mode="wrap")
    colour = colour * (broad.mean() / broad) ** 0.8  # the scan's own light and dark places are larger than a stone
    colour = colour.mean((0, 1)) + 0.50 * (colour - colour.mean((0, 1)))  # its lichen is nearly white
    rng = np.random.default_rng(6)
    places = np.exp(rng.normal(0, 0.24, (6, 6)))
    warm = rng.normal(0, 0.03, (6, 6))
    grown = [zoom(np.pad(v, 2, mode="wrap"), SHEET / 6, order=1, grid_mode=True, mode="nearest")[round(SHEET / 3):][:SHEET, round(SHEET / 3):][:, :SHEET] for v in (places, warm)]
    colour = colour * grown[0][..., None] * np.stack([1 + grown[1], np.ones_like(grown[1]), 1 - 1.3 * grown[1]], -1)
    colour *= rocks.MEAN / colour.mean((0, 1))
    normal = np.asarray(get("nor_gl", "png"), np.float32)
    edge = round(SHEET * (1 - JOINT))
    deep = np.linspace(0, TILE * JOINT, SHEET - edge)[:, None, None]
    colour[edge:] *= 0.05 + 0.75 * (1 - rocks.smoothstep(0.0, JOINT_DEEP, deep))
    Image.fromarray(np.clip(colour, 0, 255).astype(np.uint8)).save(stage / "StoneWall_Color.jpg", quality=90, subsampling=0, optimize=True)
    Image.fromarray(normal.astype(np.uint8)).save(stage / "StoneWall_Normal.jpg", quality=90, subsampling=0, optimize=True)
    (stage / "StoneWall_Color.jpg.oloimport").write_text(rocks.IMPORT_COLOUR, encoding="utf-8", newline="\n")
    (stage / "StoneWall_Normal.jpg.oloimport").write_text(rocks.IMPORT_NORMAL, encoding="utf-8", newline="\n")


def main() -> int:
    args = sys.argv[1:]
    staged = Path(args.pop(args.index("--stage") + 1)).resolve() if "--stage" in args else None
    wanted = [a for a in args if not a.startswith("--")] or list(WALLS)
    with tempfile.TemporaryDirectory(prefix="kestrel-walls-") as scratch:
        stage = staged or Path(scratch)
        stage.mkdir(parents=True, exist_ok=True)
        pictures(stage, "--pin" in args)
        names = [n for piece in wanted for n in build(piece, WALLS[piece], stage)]
        names += [f"StoneWall_{kind}.jpg{more}" for kind in ("Color", "Normal") for more in ("", ".oloimport")]
        if not staged:
            OUT.mkdir(parents=True, exist_ok=True)
            print(f"published {len(publish(stage, OUT, names))} changed file(s)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
