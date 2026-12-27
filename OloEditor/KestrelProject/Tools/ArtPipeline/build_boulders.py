"""Build KESTREL's boulders and scree from CC0 scans of mossy stones (#2166).

    python build_boulders.py [--stage DIR] [--pin] [--check] [--all]

Needs numpy, scipy, Pillow and meshoptimizer. Eight stones of two scans share one sheet, four tiles by two. `--all` writes every stone of the scans into --stage,
to choose from. See Assets/Models/Rock/Boulders/README.md.
"""

from __future__ import annotations

import json
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path

import numpy as np
from PIL import Image

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import build_rocks as rocks  # noqa: E402
import kestrel_conifer as mesh_writer  # noqa: E402
from kestrel_publish import publish, same_content  # noqa: E402

OUT = HERE.parent.parent / "Assets" / "Models" / "Rock" / "Boulders"
TILE, ACROSS, DOWN = 1024, 4, 2
MOSS = np.array([70.0, 78.0, 40.0], np.float32)  # sRGB, in the shade of the start valley's grass
SETS = ("rock_moss_set_01", "rock_moss_set_02")
IMAGES = ["Boulders_Color.jpg", "Boulders_Normal.jpg"]


@dataclass(frozen=True)
class Stone:
    scan: int  # which of SETS
    rock: str  # its name in the scan ends so
    triangles: int = 1500
    buried: float = 0.24  # share of its height below the ground
    size: float = 1.0  # times the scan's


STONES = {
    "BoulderPeak": Stone(0, "rock04"),  # a leaning point with a ridge behind it
    "BoulderLong": Stone(0, "rock05", buried=0.20),  # a long slab, moss on its upper side
    "BoulderStep": Stone(0, "rock06", buried=0.20),  # broad, stepped
    "BoulderBlock": Stone(1, "rock13", buried=0.30),  # a sharp block that broke off not long ago
    "BoulderLichen": Stone(1, "rock11", buried=0.36),  # white with lichen
    "StoneFlat": Stone(1, "rock07", 600),
    "StoneWedge": Stone(1, "rock08", 600),
    "StoneRound": Stone(1, "rock12", 600),
}


@dataclass(frozen=True)
class Scree:
    wide: float  # metres along the slope, from edge to edge
    long: float  # down the slope
    stones: int
    seed: int


LEAN = np.radians(34.0)  # the angle at which rubble comes to rest
SCREES = {"ScreeFan": Scree(6.5, 5.0, 210, 3), "ScreeTongue": Scree(3.4, 7.5, 180, 8)}


def scan_stones(which: int, pin: bool):
    """Every stone of a scan: name -> (position, normal, uv, face), standing at its own place, and the scan's files."""
    asset = SETS[which]
    files = rocks.scan_files(asset, pin)
    document = json.loads(files[f"{asset}.gltf"])
    out = {}
    for node in document["nodes"]:
        if "mesh" not in node:
            continue
        alone = dict(document, meshes=[document["meshes"][node["mesh"]]])
        position, normal, uv, face = rocks.surface(asset, files | {f"{asset}.gltf": json.dumps(alone).encode()})
        out[node["name"].removeprefix(asset + "_")] = (position * np.array(node.get("scale", [1, 1, 1])), normal, uv, face)
    return out, files


def grade(tile: Image.Image) -> Image.Image:
    """The scan's stone to the valley's grey, its moss to the valley's green, its pale lichen kept."""
    c = np.asarray(tile, np.float32)
    total = c.sum(-1) + 1
    moss = rocks.smoothstep(0.085, 0.17, (c[..., 1] - c[..., 2]) / total) * rocks.smoothstep(0.93, 1.03, c[..., 1] / (c[..., 0] + 1))
    stone = moss < 0.2
    grey = (c @ rocks.GREY)[..., None]
    middle = np.median(c[stone], 0)
    balanced = c * (middle @ rocks.GREY) / np.maximum(middle, 1)
    rock = (grey + (balanced - grey) * 0.45) * rocks.MEAN / np.median(grey[stone])
    green = grey / max(float(np.median(grey[moss > 0.5])) if (moss > 0.5).sum() > 500 else float(np.median(grey)), 1.0) * MOSS
    m = moss[..., None]
    return Image.fromarray(np.clip(rock * (1 - m) + green * m, 0, 245).astype(np.uint8))


def tile_of(uv: np.ndarray) -> tuple[int, int]:
    column, row = np.floor(np.clip(np.median(uv, 0), 0, 0.999) * 3).astype(int)
    return int(column), int(row)


def set_down(position: np.ndarray, buried: float) -> np.ndarray:
    low, high = position.min(0), position.max(0)
    return position - [(low[0] + high[0]) / 2, low[1] + buried * (high[1] - low[1]), (low[2] + high[2]) / 2]


def turned(rng) -> np.ndarray:
    """Any rotation, evenly."""
    q = rng.normal(size=4)
    w, x, y, z = q / np.linalg.norm(q)
    return np.array([[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)], [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)], [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]])


def rubble(scree: Scree, near: list, far: list) -> mesh_writer.Mesh:
    """Loose stones on a slope that falls towards +Z: close together in the middle, single ones at the edge; the big ones have rolled furthest down."""
    rng, mesh, placed = np.random.default_rng(scree.seed), mesh_writer.Mesh(), []
    out, down = np.array([0, np.cos(LEAN), np.sin(LEAN)]), np.array([0, -np.sin(LEAN), np.cos(LEAN)])
    while len(placed) < scree.stones:
        x, z = rng.normal(0, 0.23, 2)
        low = np.clip(z + 0.5, 0, 1)
        size = 0.15 * np.exp(rng.gamma(1.5, 0.34)) * (0.75 + 0.75 * low)
        at = np.array([x * scree.wide * (0.75 + 0.5 * low), z * scree.long])
        size = min(size, 1.0)
        if np.hypot(x, z) > 0.62 or any(np.hypot(*(at - q)) < 0.34 * (size + r) for q, r in placed):
            continue
        placed.append((at, size))
        position, normal, uv, index = (near if size > 0.50 else far)[rng.integers(len(near))]
        used, face = np.unique(index, return_inverse=True)
        turn = turned(rng)
        p = position[used] @ turn.T * size / np.ptp(position[used], axis=0).max()
        height = p @ out
        p = p - out * (height.min() + rng.uniform(0.22, 0.42) * np.ptp(height)) + np.array([at[0], 0, 0]) + down * at[1]
        start = len(mesh.position)
        mesh.position += list(p)
        mesh.normal += list(normal[used] @ turn.T)
        mesh.uv += list(uv[used])
        mesh.index.setdefault("Stone", []).extend((face.reshape(-1) + start).tolist())
    return mesh


def material(name: str) -> dict:
    return {
        name: {
            "pbrMetallicRoughness": {"baseColorTexture": {"index": 0}, "metallicFactor": 0, "roughnessFactor": 0.95},
            "normalTexture": {"index": 1},
        }
    }


def main() -> int:
    args = sys.argv[1:]
    staged = Path(args[args.index("--stage") + 1]).resolve() if "--stage" in args else None
    scans = [scan_stones(k, "--pin" in args) for k in range(len(SETS))]
    wanted = STONES
    if "--all" in args:
        wanted = {f"{SETS[k][-2:]}_{name}": Stone(k, name) for k in range(len(SETS)) for name in scans[k][0]}
    across, down = (ACROSS, DOWN) if wanted is STONES else (4, 4)
    with tempfile.TemporaryDirectory(prefix="kestrel-boulders-") as scratch:
        stage, names = staged or Path(scratch), []
        stage.mkdir(parents=True, exist_ok=True)
        sheets, near, far = [], [], []
        for _, files in scans:
            sheets.append([rocks.sheet(next(v for k, v in files.items() if f"_{kind}_" in k), 3 * TILE) for kind in ("diff", "nor_gl")])
        colour, relief = Image.new("RGB", (across * TILE, down * TILE)), Image.new("RGB", (across * TILE, down * TILE), (128, 128, 255))
        for k, (name, stone) in enumerate(wanted.items()):
            position, normal, uv, face = scans[stone.scan][0][stone.rock]
            column, row = tile_of(uv)
            box = (column * TILE, row * TILE, (column + 1) * TILE, (row + 1) * TILE)
            at = (k % across, k // across)
            colour.paste(grade(sheets[stone.scan][0].crop(box)), (at[0] * TILE, at[1] * TILE))
            relief.paste(sheets[stone.scan][1].crop(box), (at[0] * TILE, at[1] * TILE))
            uv = (uv * 3 - [column, row] + at) / [across, down]
            if name.startswith("Stone") or name == "BoulderBlock":  # what the rubble is made of
                near.append((position, normal, uv, rocks.reduce(position, normal, uv.astype(np.float32), face, 110, 1.0)))
                far.append((position, normal, uv, rocks.reduce(position, normal, uv.astype(np.float32), face, 36, 1.0)))
            position = set_down(position * stone.size, stone.buried)
            index = rocks.reduce(position, normal, uv.astype(np.float32), face, stone.triangles)
            mesh = mesh_writer.Mesh(list(position), list(normal), list(uv), {"Stone": index})
            mesh_writer.write_gltf(mesh, stage / f"{name}.gltf", 1.0, material("Stone"), IMAGES)
            (stage / f"{name}.gltf.oloimport").write_text(rocks.IMPORT_MESH, encoding="utf-8", newline="\n")
            names += [f"{name}.gltf", f"{name}.bin", f"{name}.gltf.oloimport"]
            used = position[np.unique(index)]
            print(f"{name}: {len(index) // 3} of {len(face)} triangles, size {np.round(np.ptp(used, axis=0), 2)}, {TILE / np.ptp(position, axis=0).max():.0f} pixels per metre or more")
        for name, scree in SCREES.items() if wanted is STONES else ():
            mesh = rubble(scree, near, far)
            mesh_writer.write_gltf(mesh, stage / f"{name}.gltf", 1.0, material("Stone"), IMAGES)
            (stage / f"{name}.gltf.oloimport").write_text(rocks.IMPORT_MESH, encoding="utf-8", newline="\n")
            names += [f"{name}.gltf", f"{name}.bin", f"{name}.gltf.oloimport"]
            print(f"{name}: {mesh.triangles()} triangles, size {np.round(np.ptp(np.array(mesh.position), axis=0), 2)}")
        for image, sheet, text in zip(IMAGES, (colour, relief), (rocks.IMPORT_COLOUR, rocks.IMPORT_NORMAL)):
            sheet.save(stage / image, quality=90, subsampling=0, optimize=True)
            (stage / f"{image}.oloimport").write_text(text, encoding="utf-8", newline="\n")
            names += [image, f"{image}.oloimport"]
        if staged:
            return 0
        if "--check" in args:
            stale = [n for n in names if not (OUT / n).is_file() or not same_content(stage / n, OUT / n)]
            print("\n".join(f"stale: {n}" for n in stale) or "up to date")
            return 1 if stale else 0
        OUT.mkdir(parents=True, exist_ok=True)
        print(f"published {len(publish(stage, OUT, names))} changed file(s)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
