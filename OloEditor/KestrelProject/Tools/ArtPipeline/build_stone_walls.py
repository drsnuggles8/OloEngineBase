"""Build the dry-stone walls of KESTREL's alps from one CC0 scan of a real wall (#2166).

    python build_stone_walls.py [--stage DIR] [--pin] [<Piece> ...]

Needs numpy, scipy, Pillow and meshoptimizer. The scan is a flat picture of a wall with its depth, and repeats every 2 m.
It is laid up one side, over the top and down the other. Every stone of it is found and set a little further out or
in than its neighbours, which is what makes the edge of a wall without mortar ragged. The picture's normals then light
the stones, the triangles only give the outline.

Engine space: x along the wall, y up, origin on the ground in the middle. All open ends are alike, so any piece may
follow any, either way round. A piece may be tilted to the slope: neighbours overlap by `LAP`.
"""

from __future__ import annotations

import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path

import numpy as np
from PIL import Image
from scipy.ndimage import gaussian_filter, label, map_coordinates, maximum_filter, median_filter, watershed_ift

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import build_rocks as rocks  # noqa: E402
import kestrel_conifer as mesh_writer  # noqa: E402
import kestrel_nature as nature  # noqa: E402
from kestrel_publish import publish  # noqa: E402

OUT = rocks.OUT.parent / "Walls"
SCAN = "stone_wall"
TILE = 2.0  # metres the scan repeats after
DEPTH = 0.20  # from the scan's deepest hole to its foremost stone
HIGH, FOOT, TOP = 1.0, 0.72, 0.46  # height at the open ends, thickness at the ground and at the top
UNDER = 0.42  # the validator allows a prop 0.45 m below ground
LAP = 0.12
CELL = 0.0125
MAPS = 1024  # of the stones' outlines; the pictures ship at 2048


@dataclass(frozen=True)
class Wall:
    seed: int
    length: float = 4.0
    triangles: int = 800
    rise: float = 0.0  # how much its height wanders
    capped: int = 15  # stones laid on top
    fallen: tuple[float, float] | None = None  # middle and half the width of the breach
    ends: bool = False  # its right end is finished


WALLS = {
    "StoneWall": Wall(3),
    "StoneWallUneven": Wall(8, rise=0.16),
    "StoneWallFallen": Wall(5, fallen=(0.1, 1.05), capped=10),
    "StoneWallEnd": Wall(12, length=2.0, triangles=400, ends=True, capped=7),
}


def stones(height: np.ndarray):
    """Which stone each point of the scan belongs to (0 is earth between them), without a break where the scan repeats."""
    n = len(height)
    wide = np.tile(height, (3, 3))
    broad = gaussian_filter(wide, 0.022 * n / TILE)
    local = wide - gaussian_filter(wide, 0.11 * n / TILE)
    solid = local > -0.018
    peaks = (broad == maximum_filter(broad, int(0.085 * n / TILE) | 1)) & solid
    marks, _ = label(maximum_filter(peaks, 5))
    slope = np.hypot(*np.gradient(gaussian_filter(wide, 1.2)))
    flood = np.clip(slope / np.percentile(slope, 99.5) * 60000, 0, 60000).astype(np.uint16)
    all_ = watershed_ift(flood, marks.astype(np.int32))
    # One name for a stone and its copies: that of its middle, folded into one tile.
    names = np.arange(all_.max() + 1)
    count = np.bincount(all_.ravel())
    y, x = np.indices(all_.shape)
    middle = np.stack([np.bincount(all_.ravel(), a.ravel()) / np.maximum(count, 1) for a in (x, y)], 1)
    folded = np.round(middle % n).astype(int) % n
    names = folded[:, 1] * n + folded[:, 0]
    tile = names[all_][n:2 * n, n:2 * n]
    known, tile = np.unique(tile, return_inverse=True)
    return tile.reshape(n, n), np.stack([known % n, known // n], 1) * TILE / n


def at(picture, u, v, order=1):
    """The picture's value at metres (u, v), v upwards."""
    n = len(picture)
    return map_coordinates(picture, [(-v / TILE * n - 0.5) % n, (u / TILE * n - 0.5) % n], order=order, mode="grid-wrap")


def lay(wall: Wall, height, named, middles):
    """The wall's fine surface: positions, normals of the wall without its stones, texture places in metres, triangles."""
    rng = np.random.default_rng(wall.seed)
    common = np.random.default_rng(1)
    half = wall.length / 2
    side = HIGH + UNDER
    right = half + LAP if not wall.ends else half - FOOT / 2
    around = np.arange(-half - LAP, right + CELL / 2, CELL)
    along = around
    if wall.ends:  # round the end in a square with broken corners
        along = np.concatenate([around, right + np.arange(CELL, FOOT, CELL)])
    # Three strips that meet in their edge rows: the front, the top and the back. The top has its own place in the picture.
    s = np.concatenate([np.linspace(0, side, round(side / CELL) + 1), side + np.linspace(0, TOP, round(TOP / CELL) + 1), side + TOP + np.linspace(0, side, round(side / CELL) + 1)])
    strip = np.repeat([0, 1, 2], [round(side / CELL) + 1, round(TOP / CELL) + 1, round(side / CELL) + 1])
    S_strip = np.repeat(strip[:, None], len(along), 1)
    X, S = np.meshgrid(along, s)

    def section(S, front, back):
        """(out from the middle, up, normal out, normal up) round the wall, whose two edges are that high there."""
        up1, up2 = S_strip == 0, S_strip == 2
        lean = (FOOT - TOP) / 2 / HIGH
        over = np.clip((S - side) / TOP, 0, 1)
        middle = (front + back) / 2
        if wall.ends:  # the columns round the end all meet in one point
            middle = np.where(X > right, middle[:, len(around) - 1:len(around)], middle)
        y = np.where(up1, S - UNDER, np.where(up2, 2 * side + TOP - S - UNDER, 0))
        across = np.where(up1, FOOT / 2 - lean * y, np.where(up2, -(FOOT / 2 - lean * y), TOP / 2 - over * TOP))
        y = np.where(y > 0, y * np.where(up1, front, back) / HIGH, y)
        y = np.where(S_strip == 1, np.where(over < 0.5, front + (middle - front) * 2 * over, middle + (back - middle) * (2 * over - 1)), y)
        n = np.where(up1, 0.0, np.where(up2, np.pi, over * np.pi))
        soft = gaussian_filter(np.repeat(n[:, :1], 3, 1), (0.05 / CELL, 0), mode="nearest")[:, :1]
        soft = np.broadcast_to(soft, S.shape)
        return across, y, np.cos(soft), np.sin(soft)

    def edge(tall, sign, base):
        """How high the wall ends: with whole stones, all those whose middle lies below the line. The picture's v is base + sign * height."""
        h = np.arange(-0.2, 1.7, CELL)
        U, H = np.meshgrid(along + half - 0.35, h)
        V = base + sign * H
        which = at(named, U, V, 0).astype(int)
        middle = V - ((V + middles[which][..., 1] + TILE / 2) % TILE - TILE / 2)
        there = sign * (middle - base) < tall[None, :] - 0.07
        top = np.where(there, h[:, None], -1).max(0)
        return median_filter(np.clip(top, 0.12, tall + 0.10), 5)[None, :] * np.ones_like(X)

    level = np.zeros_like(X)
    ease = np.clip((half - np.abs(X)) / 0.9, 0, 1) if not wall.ends else np.clip((X + half) / 0.9, 0, 1)
    ease = ease * ease * (3 - 2 * ease)
    if wall.rise:
        level += ease * wall.rise * (np.sin(2.1 * X + wall.seed) + 0.5 * np.sin(4.7 * X + 2 * wall.seed)) / 1.5
    tall = HIGH + level
    if wall.fallen:
        off = np.abs(X - wall.fallen[0]) / wall.fallen[1]
        tall = tall * (1 - 0.72 * (1 - rocks.smoothstep(0.35, 1.15, off + 0.10 * np.sin(9 * X) + 0.06 * np.sin(23 * X))))
    if wall.ends:
        tall = tall * (1 - 0.22 * rocks.smoothstep(right - 0.5, right + 0.5, X))
    front, back = edge(tall[0], 1, 0.0), edge(tall[0], -1, 2 * HIGH + TOP)
    z, y, nz, ny = section(S, front, back)
    x, nx = X.copy(), np.zeros_like(X)
    if wall.ends:
        turn = np.clip((X - right) / FOOT, 0, 1)  # 0 at the front corner, 1 at the back one; only the front half of the section goes round
        end = X > right
        reach = np.abs(z)
        a = turn * np.pi
        blunt = 1 / np.maximum(np.abs(np.cos(a)), np.abs(np.sin(a))) ** 0.6
        x = np.where(end, right + reach * np.sin(a) * blunt, x)
        z = np.where(end, z * np.cos(a) * blunt, z)
        nx, nz = np.where(end, np.abs(nz) * np.sin(a), nx), np.where(end, nz * np.cos(a), nz)
    start = half - 0.35  # so that the picture runs on from piece to piece
    way = np.concatenate([[0], np.cumsum(np.hypot(np.diff(along), np.diff((front + back)[0] / 2)))]) + along[0]
    # On the sides a stone keeps its height, so what fell is missing and the rest has not shrunk.
    u = np.where(S_strip == 1, way[None, :], X) + start
    v = np.where(S_strip == 1, S - UNDER, np.where(S_strip == 0, y, 2 * HIGH + TOP - y))
    which = at(named, u, v, 0).astype(int)
    lift = at(height, u, v) - 0.86
    # Every stone further out or in, and turned a little. Near an open end all pieces agree.
    count = len(middles)
    mine = np.stack([rng.normal(0, 1, count) for _ in range(3)], 1)
    shared = np.stack([common.normal(0, 1, count) for _ in range(3)], 1)
    centre = np.stack([u - (u - middles[which][..., 0] + TILE / 2) % TILE + TILE / 2, v - (v + middles[which][..., 1] + TILE / 2) % TILE + TILE / 2], -1)
    inner = (np.abs(centre[..., 0] - start) < half - 0.55) if not wall.ends else (centre[..., 0] - start > -half + 0.55)
    turnd = np.clip(np.where(inner[..., None], mine[which], shared[which]), -1.8, 1.8)
    crest = rocks.smoothstep(0.75, 1.0, np.maximum(ny, 0))
    solid = rocks.smoothstep(-0.16, -0.05, lift)
    out = DEPTH * np.maximum(lift, -0.35) + solid * (turnd[..., 0] * (0.024 + 0.022 * crest) + turnd[..., 1] * 0.16 * (u - centre[..., 0]) + turnd[..., 2] * 0.16 * (v - centre[..., 1]))
    if wall.fallen:
        out = out + solid * 0.035 * turnd[..., 1] * rocks.smoothstep(1.3, 0.9, off) * rocks.smoothstep(0.1, 0.4, y)
    out = out - 0.3 * np.maximum(np.abs(X) - half if not wall.ends else -X - half, 0)  # an open end dives under its neighbour
    P = np.stack([x + nx * out, y + ny * out, z + nz * out], -1)
    N = np.stack([nx, ny, nz], -1)
    # The top bends to the edges of the sides, or they would gape.
    first, last = np.flatnonzero(strip == 1)[[0, -1]]
    gap = np.arange(last - first + 1) * CELL
    P[first:last + 1] += (P[first - 1] - P[first]) * np.clip(1 - gap / 0.10, 0, 1)[:, None, None] + (P[last + 1] - P[last]) * np.clip(1 - gap[::-1] / 0.10, 0, 1)[:, None, None]
    rows, columns = X.shape
    k = np.arange(rows * columns).reshape(rows, columns)
    a, b, c, d = k[:-1, :-1], k[:-1, 1:], k[1:, 1:], k[1:, :-1]
    keep = np.repeat((strip[1:] == strip[:-1])[:, None], columns - 1, 1)
    if wall.ends:  # the back half of the section stops at the corner
        keep &= ~((X[:-1, 1:] > right + 1e-6) & (S[1:, :-1] > side + TOP / 2 + 1e-6))
    face = np.concatenate([np.stack([a, b, c], -1)[keep], np.stack([a, c, d], -1)[keep]])
    return P.reshape(-1, 3), N.reshape(-1, 3), np.stack([u, v], -1).reshape(-1, 2), face


def loose(rng, which: int, named, middles):
    """One stone of the scan by itself, a broken block of 22 triangles: six corners, a face and a rough back."""
    around = np.arange(6) * np.pi / 3 + rng.uniform(-0.25, 0.25, 6)
    far = np.arange(0.02, 0.26, 0.004)
    corner = np.empty((6, 2))
    for k, w in enumerate(around):
        ray = far[:, None] * [np.cos(w), np.sin(w)]
        mine = at(named, ray[:, 0] + middles[which, 0], ray[:, 1] - middles[which, 1], 0).astype(int) == which
        corner[k] = ray[max(np.argmin(mine) - 1, 4) if not mine.all() else -1]
    size = np.linalg.norm(corner, axis=1).mean()
    face = corner * rng.uniform(0.55, 0.82, (6, 1))
    high = size * (0.55 + face @ rng.normal(0, 0.18, 2) / size + rng.uniform(-0.06, 0.06, 6))
    P = np.concatenate([np.column_stack([corner, size * rng.uniform(-0.15, 0.15, 6)]), np.column_stack([face, high]), [[0, 0, -0.55 * size]]])
    out = corner / np.linalg.norm(corner, axis=1, keepdims=True)
    N = np.concatenate([np.column_stack([out, np.full(6, 0.15)]), np.column_stack([0.45 * out, np.ones(6)]), [[0, 0, -1]]])
    F = [q for k in range(6) for q in ((k, (k + 1) % 6, 6 + (k + 1) % 6), (k, 6 + (k + 1) % 6, 6 + k), ((k + 1) % 6, k, 12))]
    F += [(6, 6 + k, 7 + k) for k in range(1, 5)]
    flat = np.concatenate([corner * 0.96, face * 0.68, [[0, 0]]])
    return P, N / np.linalg.norm(N, axis=1, keepdims=True), flat + middles[which] * [1, -1], np.array(F)


def unsmeared(P, N, T, F):
    """Give triangles on which the picture would be stretched to streaks a piece of it at its true size."""
    F = F.reshape(-1, 3).copy()
    a, b, c = (P[F[:, k]] for k in range(3))
    real = np.linalg.norm(np.cross(b - a, c - a), axis=1)
    p, q = T[F[:, 1]] - T[F[:, 0]], T[F[:, 2]] - T[F[:, 0]]
    bad = np.flatnonzero(np.abs(p[:, 0] * q[:, 1] - p[:, 1] * q[:, 0]) < 0.12 * real)
    x = (b - a)[bad]
    length = np.maximum(np.linalg.norm(x, axis=1, keepdims=True), 1e-9)
    x = x / length
    along = ((c - a)[bad] * x).sum(1)
    up = np.linalg.norm((c - a)[bad] - along[:, None] * x, axis=1)
    here = T[F[bad, 0]]
    fresh = np.stack([here, here + np.column_stack([length[:, 0], 0 * up]), here + np.column_stack([along, np.maximum(up, 0.002)])], 1)
    old = F[bad].reshape(-1)
    F[bad] = len(P) + np.arange(len(old)).reshape(-1, 3)
    return np.concatenate([P, P[old]]), np.concatenate([N, N[old]]), np.concatenate([T, fresh.reshape(-1, 2)]), F.reshape(-1).astype(np.uint32)


def turned(rng, flat: float):
    """A turn that leaves a stone lying: its broad side up, a little askew."""
    yaw, tip, roll = rng.uniform(0, 2 * np.pi), rng.normal(0, flat), rng.normal(0, flat)
    c, s = np.cos, np.sin
    lie = np.array([[1, 0, 0], [0, 0, 1], [0, -1, 0]])  # its face upwards
    ry = np.array([[c(yaw), 0, s(yaw)], [0, 1, 0], [-s(yaw), 0, c(yaw)]])
    rx = np.array([[1, 0, 0], [0, c(tip), -s(tip)], [0, s(tip), c(tip)]])
    rz = np.array([[c(roll), -s(roll), 0], [s(roll), c(roll), 0], [0, 0, 1]])
    return ry @ rx @ rz @ lie


def build(name: str, wall: Wall, stage: Path, scan) -> list[str]:
    height, named, middles, area = scan
    rng = np.random.default_rng(100 + wall.seed)
    P, N, T, F = lay(wall, height, named, middles)
    good = [k for k in np.argsort(-area) if 0.030 < area[k] < 0.075]
    places = []
    half = wall.length / 2

    def lies(x, z):
        """How high the wall is there."""
        near = (np.abs(P[:, 0] - x) < 0.10) & (np.abs(P[:, 2] - z) < 0.10) & (N[:, 1] > 0.3)
        return np.median(P[near, 1])

    for k in range(wall.capped):
        x = -half + (k + 0.5 + rng.uniform(-0.25, 0.25)) * wall.length / wall.capped
        if wall.ends:
            x = min(x, half - FOOT)
        z = (-1) ** k * rng.uniform(0.02, 0.11)
        places.append((x, lies(x, z) + rng.uniform(0.0, 0.03), z, 0.16, rng.uniform(0.95, 1.25)))
    if wall.fallen:
        for k in range(10):  # more fell down the slope, on the front
            front = k % 3 != 2
            away = FOOT / 2 + abs(rng.normal(0.05, 0.28))
            places.append((wall.fallen[0] + rng.normal(0, 0.5), -0.02 if away > 0.42 else 0.10, away if front else -away, 0.35, rng.uniform(0.75, 1.15)))
    each = 22
    index = rocks.reduce(P, N, T * 0.25, F, wall.triangles - each * len(places))
    used, face = np.unique(index, return_inverse=True)
    parts = [(P[used], N[used], T[used], face)]
    for x, y, z, flat, scale in places:
        p, n, t, f = loose(rng, int(rng.choice(good)), named, middles)
        turn = turned(rng, flat)
        parts.append((p @ turn.T * scale + [x, y, z], n @ turn.T, t, f.reshape(-1)))
    start = np.cumsum([0] + [len(p[0]) for p in parts])
    P, N, T = (np.concatenate([p[k] for p in parts]) for k in range(3))
    F = np.concatenate([p[3] + s for p, s in zip(parts, start)]).astype(np.uint32)
    P, N, T, F = unsmeared(P, N, T, F)
    mesh = mesh_writer.Mesh(list(P), list(N), list(np.column_stack([T[:, 0], -T[:, 1]]) / TILE), {name: F})
    material = {
        "pbrMetallicRoughness": {"baseColorTexture": {"index": 0}, "metallicFactor": 0, "roughnessFactor": 0.95},
        "normalTexture": {"index": 1},
    }
    mesh_writer.write_gltf(mesh, stage / f"{name}.gltf", 1.0, {name: material}, ["StoneWall_Color.jpg", "StoneWall_Normal.jpg"])
    (stage / f"{name}.gltf.oloimport").write_text(rocks.IMPORT_MESH, encoding="utf-8", newline="\n")
    low, high = P.min(0), P.max(0)
    print(f"{name}: {len(F) // 3} triangles, x[{low[0]:.2f}, {high[0]:.2f}] y[{low[1]:.2f}, {high[1]:.2f}] z[{low[2]:.2f}, {high[2]:.2f}]", flush=True)
    return [f"{name}.gltf", f"{name}.bin", f"{name}.gltf.oloimport"]


def toned(picture: Image.Image, arm: Image.Image, named, count: int) -> Image.Image:
    """The picture in the cliffs' grey, but no two stones alike: gathered from the ground, not cut from one face."""
    colour = np.asarray(rocks.grade(picture, arm), np.float32)
    rng = np.random.default_rng(6)
    bright, warm = np.exp(rng.normal(0, 0.12, count)), rng.normal(0, 0.016, count)
    tone = np.stack([bright * (1 + warm), bright, bright * (1 - 1.3 * warm)], 1).astype(np.float32)
    tone = np.kron(tone[named], np.ones((2048 // MAPS, 2048 // MAPS, 1), np.float32))
    tone = np.stack([gaussian_filter(tone[..., k], 3, mode="wrap") for k in range(3)], -1)
    grey = (colour @ rocks.GREY)[..., None]
    local = gaussian_filter(grey, (40, 40, 0), mode="wrap")
    joint = rocks.smoothstep(0.35, 0.85, np.asarray(arm, np.float32)[..., :1] / 255)  # nothing lies between the stones but shadow
    colour = colour * (grey / local) ** 0.45 * tone * (0.35 + 0.65 * joint)
    return Image.fromarray(np.clip(colour * rocks.MEAN / colour.mean((0, 1)), 0, 255).astype(np.uint8))


def pictures(stage: Path, pin: bool):
    """Write the wall's two pictures, graded to the cliffs' grey, and read the scan's stones."""
    def get(kind, form):
        return Image.open(nature.scan_file(SCAN, kind, "2k", form, pin=pin))

    arm = get("arm", "jpg").convert("RGB")
    get("nor_gl", "png").convert("RGB").save(stage / "StoneWall_Normal.jpg", quality=90, subsampling=0, optimize=True)
    (stage / "StoneWall_Color.jpg.oloimport").write_text(rocks.IMPORT_COLOUR, encoding="utf-8", newline="\n")
    (stage / "StoneWall_Normal.jpg.oloimport").write_text(rocks.IMPORT_NORMAL, encoding="utf-8", newline="\n")
    height = np.asarray(get("Displacement", "png"), np.float32) / 65535
    height = height.reshape(MAPS, 2048 // MAPS, MAPS, 2048 // MAPS).mean((1, 3))
    named, middles = stones(height)
    toned(get("Diffuse", "jpg").convert("RGB"), arm, named, len(middles)).save(stage / "StoneWall_Color.jpg", quality=90, subsampling=0, optimize=True)
    return height, named, middles, np.bincount(named.ravel()) * (TILE / MAPS) ** 2


def main() -> int:
    args = sys.argv[1:]
    staged = Path(args.pop(args.index("--stage") + 1)).resolve() if "--stage" in args else None
    wanted = [a for a in args if not a.startswith("--")] or list(WALLS)
    with tempfile.TemporaryDirectory(prefix="kestrel-walls-") as scratch:
        stage = staged or Path(scratch)
        stage.mkdir(parents=True, exist_ok=True)
        scan = pictures(stage, "--pin" in args)
        names = [n for piece in wanted for n in build(piece, WALLS[piece], stage, scan)]
        names += [f"StoneWall_{kind}.jpg{more}" for kind in ("Color", "Normal") for more in ("", ".oloimport")]
        if not staged:
            OUT.mkdir(parents=True, exist_ok=True)
            print(f"published {len(publish(stage, OUT, names))} changed file(s)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
