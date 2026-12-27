"""Build the rock faces that cover KESTREL's steep ground from CC0 scans of real cliffs (#2166).

    python build_rocks.py [--stage DIR] [--pin] [<Piece> ...]

Needs numpy, scipy, Pillow and meshoptimizer. A scan is a bare surface with a cut edge and up to a million
triangles. Every piece made of one

- leans as a 48 degree slope does, faces +Z and has its origin on the ground in the middle of the surface,
- dives into the ground along its cut edge, so no edge shows where pieces overlap or meet the meadow; the side this
  makes is broken rock, folded over from the surface next to it,
- is reduced to a few thousand triangles (the scan's normal map keeps the rest) and graded to one grey.

They are planted densely by the start scene's foliage layers and overlap on purpose.
"""

from __future__ import annotations

import ctypes
import io
import json
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path

import meshoptimizer
import numpy as np
from PIL import Image
from scipy.ndimage import gaussian_filter
from scipy.sparse import coo_matrix
from scipy.sparse.csgraph import connected_components
from scipy.spatial import cKDTree

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import kestrel_conifer as mesh_writer  # noqa: E402
import kestrel_nature as nature  # noqa: E402
from kestrel_publish import publish  # noqa: E402

OUT = HERE.parent.parent / "Assets" / "Models" / "Rock" / "Faces"
GREY = np.array([0.2126, 0.7152, 0.0722], np.float32)
MEAN = np.array([94.0, 90.0, 83.0], np.float32)  # sRGB, a warm grey: the sky alone lights the shaded side blue
SATURATION = 0.18
SLOPE = np.radians(42.0)  # elevation of the normal of a 48 degree slope
IMPORT_MESH = "MeshImportSettings:\n  Version: 1\n  AutoLOD:\n    PruneIslands: false\n"
IMPORT_COLOUR = "TextureImportSettings:\n  Version: 2\n  Format: BC7\n  ColorSpace: sRGB\n  GenerateMips: true\n"
IMPORT_NORMAL = "TextureImportSettings:\n  Version: 2\n  Format: BC5\n  ColorSpace: Linear\n  GenerateMips: true\n"


@dataclass(frozen=True)
class Piece:
    scan: str
    triangles: int
    size: int = 2048
    buried: bool = True  # an open surface; otherwise a loose stone, closed all round
    mirrored: bool = False  # another rock to the eye
    sheets: str = ""  # the piece whose maps this one shares


PIECES = {
    "RockBlocks": Piece("namaqualand_cliff_02", 9000),
    "RockBlocksMirror": Piece("namaqualand_cliff_02", 9000, mirrored=True, sheets="RockBlocks"),
    "RockBoulder": Piece("namaqualand_boulder_04", 1000, 1024, False),
    "RockStone": Piece("namaqualand_boulder_03", 900, 1024, False),
}


def scan_files(asset: str, pin: bool) -> dict[str, bytes]:
    """The scan's glTF files by relative name."""
    root = nature.scan_file(asset, "gltf", "4k", pin=pin).read_bytes()
    document = json.loads(root)
    parts = [entry["uri"] for entry in document["buffers"] + document["images"]]
    return {f"{asset}.gltf": root} | {name: nature.scan_file(asset, f"gltf:{name}", "4k", pin=pin).read_bytes() for name in parts}


def surface(asset: str, files: dict[str, bytes]):
    document = json.loads(files[f"{asset}.gltf"])
    blob = files[document["buffers"][0]["uri"]]
    part = document["meshes"][0]["primitives"][0]

    def read(accessor: int, width: int) -> np.ndarray:
        a = document["accessors"][accessor]
        view = document["bufferViews"][a["bufferView"]]
        if view.get("byteStride", 0) not in (0, 4 * width):
            raise ValueError(f"{asset}: interleaved buffers are not supported")
        kind = {5126: "<f4", 5125: "<u4", 5123: "<u2"}[a["componentType"]]
        start = view.get("byteOffset", 0) + a.get("byteOffset", 0)
        return np.frombuffer(blob, kind, a["count"] * width, start).reshape(-1, width)

    uses = part["attributes"]
    return (read(uses["POSITION"], 3).astype(np.float64), read(uses["NORMAL"], 3).astype(np.float64), read(uses["TEXCOORD_0"], 2),
            read(part["indices"], 1).reshape(-1, 3).astype(np.uint32))  # fmt: skip


def smoothstep(a, b, x):
    t = np.clip((x - a) / (b - a), 0, 1)
    return t * t * (3 - 2 * t)


def smooth_over(flat, value, reach):
    """The mean of a value over the surface within about a reach, by a grid."""
    cell = reach / 4
    x, y = flat[:, 0], np.hypot(flat[:, 1], flat[:, 2]) * np.sign(flat[:, 1])
    column, row = (((v - v.min()) / cell).astype(np.int64) for v in (x, y))
    shape = (row.max() + 1, column.max() + 1)
    at = row * shape[1] + column
    total = np.bincount(at, value, shape[0] * shape[1]).reshape(shape)
    count = np.bincount(at, minlength=shape[0] * shape[1]).reshape(shape).astype(np.float64)
    return (gaussian_filter(total, 2.0) / np.maximum(gaussian_filter(count, 2.0), 1e-9)).reshape(-1)[at]


def lie_on_slope(position, normal, uv, face):
    """Lean the scan to the slope, set its mean surface on it and pull its cut edge underground."""
    a, b, c = (position[face[:, k]] for k in range(3))
    area = np.cross(b - a, c - a)
    mean = area.sum(0)
    tilt = SLOPE - np.arctan2(mean[1], mean[2])
    turn = np.array([[1, 0, 0], [0, np.cos(tilt), np.sin(tilt)], [0, -np.sin(tilt), np.cos(tilt)]])
    position, normal = position @ turn.T, normal @ turn.T
    weight = np.linalg.norm(area, axis=1)
    position = position - (((a + b + c) / 3) @ turn.T * weight[:, None]).sum(0) / weight.sum()

    out = np.array([0, np.sin(SLOPE), np.cos(SLOPE)])
    height = position @ out
    ground = np.percentile(height, 22)
    _, welded = np.unique(np.round(position, 5), axis=0, return_inverse=True)
    welded = welded.reshape(-1)
    edge = np.sort(np.concatenate([welded[face[:, [0, 1]]], welded[face[:, [1, 2]]], welded[face[:, [2, 0]]]]), 1)
    unique, count = np.unique(edge, axis=0, return_counts=True)
    # Only the outline: a small hole inside the scan would be torn open.
    border = unique[count == 1]
    size = welded.max() + 1
    _, loop = connected_components(coo_matrix((np.ones(len(border)), border.T), (size, size)), directed=False)
    outline = np.bincount(loop[border[:, 0]]).argmax()
    rim = np.isin(welded, border[loop[border[:, 0]] == outline])
    flat = position - height[:, None] * out
    rims = flat[rim]
    away, nearest = cKDTree(rims).query(flat)
    down = np.array([0, np.cos(SLOPE), -np.sin(SLOPE)])
    span = np.ptp(position @ down)
    band = 0.08 * span
    keep = smoothstep(0.0, band, away)
    under = ground - 0.16 * span
    lowered = np.minimum(height, under + (height - under) * keep)
    pulled = np.clip((height - lowered) / (0.05 * span), 0, 1)
    # Stretched over the drop, a scan is a curtain of streaks. The side repeats the surface beside it instead, mirrored
    # at the fold and at its true size: its sheets by the texture coordinates, its blocks by the relief.
    inward = flat - rims[nearest]
    # Close to the rim the nearest point says little: take the direction from the surface around.
    inward = np.stack([smooth_over(flat, inward[:, k], 0.6 * band) for k in range(3)], 1)
    inward /= np.maximum(np.linalg.norm(inward, axis=1, keepdims=True), 1e-9)
    side = away < band
    fold = flat.copy()
    fold[side] += inward[side] * (2 * (band - away[side]) + (height - lowered)[side])[:, None]
    inner = np.flatnonzero(~side)
    _, source = cKDTree(flat[inner]).query(fold[side])
    source = inner[source]
    # Blocks, not their joints: a deep joint would fold the side into itself.
    relief = smooth_over(flat, height, 0.03 * span) - smooth_over(flat, height, 0.1 * span)
    position = position + (lowered - height - ground)[:, None] * out
    position[side] -= inward[side] * (np.clip(relief[source], -0.015 * span, 0.04 * span) * pulled[side])[:, None]
    # The pulled edge is steep now. With the scan's own normals snow would lie on it like a curtain.
    a, b, c = (position[face[:, k]] for k in range(3))
    area = np.cross(b - a, c - a)
    bent = np.stack([np.bincount(welded[face].reshape(-1), np.repeat(area[:, k], 3), size) for k in range(3)], 1)[welded]
    bent /= np.maximum(np.linalg.norm(bent, axis=1, keepdims=True), 1e-12)
    turned = np.clip(4 * pulled, 0, 1)[:, None]
    normal = normal * (1 - turned) + bent * turned
    normal = normal / np.maximum(np.linalg.norm(normal, axis=1, keepdims=True), 1e-12)
    return folded_sheets(position, normal, uv, face, flat, fold, side)


def folded_sheets(position, normal, uv, face, flat, fold, side):
    """Give the side's triangles the sheets of the place they are folded to, each from one island of the sheets."""
    edges = np.concatenate([face[:, [0, 1]], face[:, [1, 2]]])
    islands, island = connected_components(coo_matrix((np.ones(len(edges)), edges.T), (len(uv), len(uv))), directed=False)
    turned = side[face].any(1)
    whole = ~side[face].any(1)
    large = np.bincount(island[face[whole, 0]], minlength=islands)[island[face[:, 0]]] > 50
    donors = face[whole & large]
    _, nearest = cKDTree(flat[donors].mean(1)).query(fold[face[turned]].mean(1))
    corner = face[turned].reshape(-1).astype(np.int64)
    patch = np.repeat(island[donors[nearest, 0]], 3)
    pairs, into = np.unique(corner * islands + patch, return_inverse=True)
    vertex, patch = pairs // islands, pairs % islands
    sheet_at = np.empty((len(pairs), 2), uv.dtype)
    donor_vertices = np.unique(donors)
    for one in np.unique(patch):
        here, of = np.flatnonzero(patch == one), donor_vertices[island[donor_vertices] == one]
        distance, near = cKDTree(flat[of]).query(fold[vertex[here]], k=4)
        weight = 1 / np.maximum(distance, 1e-6) ** 2
        sheet_at[here] = (uv[of[near]] * weight[..., None]).sum(1) / weight.sum(1, keepdims=True)
    face = face.copy()
    face[turned] = len(uv) + into.reshape(-1, 3)
    # The simplifier takes an unused vertex in the same place for a seam and keeps it.
    used, face = np.unique(face, return_inverse=True)
    origin = np.concatenate([np.arange(len(uv)), vertex])[used]
    return position[origin], normal[origin], np.concatenate([uv, sheet_at])[used], face.reshape(-1, 3).astype(np.uint32)


def reduce(position, normal, uv, face, triangles, error=0.2):
    attributes = np.ascontiguousarray(np.concatenate([normal, uv], 1).astype(np.float32))
    into = np.zeros(face.size, np.uint32)
    size = ctypes.c_size_t  # the package declares no argument types, and C expects 64 bits and a float
    count = meshoptimizer.simplify_with_attributes(
        into, face.reshape(-1).astype(np.uint32), position.astype(np.float32), attributes,
        np.array([0.3, 0.3, 0.3, 0.5, 0.5], np.float32), index_count=size(face.size), vertex_count=size(len(position)),
        vertex_positions_stride=size(12), vertex_attributes_stride=size(20), attribute_count=size(5),
        target_index_count=size(triangles * 3), target_error=ctypes.c_float(error))  # fmt: skip
    return into[:count]


def sheet(data: bytes, size: int) -> Image.Image:
    Image.MAX_IMAGE_PIXELS = None
    return Image.open(io.BytesIO(data)).convert("RGB").resize((size, size), Image.Resampling.LANCZOS)


def grade(image: Image.Image, occlusion: Image.Image | None) -> Image.Image:
    colour = np.asarray(image, np.float32)
    if occlusion:  # planted meshes have no occlusion map, and dark joints are what makes blocks read as blocks
        colour = colour * (0.35 + 0.65 * np.asarray(occlusion, np.float32)[..., :1] / 255)
    grey = (colour @ GREY)[..., None]
    colour = grey + (colour - grey) * SATURATION
    painted = colour.max(-1) > 8  # not the empty space between the sheet's islands
    return Image.fromarray(np.clip(colour * MEAN / colour[painted].mean(0), 0, 255).astype(np.uint8))


def build(name: str, piece: Piece, stage: Path, pin: bool) -> list[str]:
    files = scan_files(piece.scan, pin)
    position, normal, uv, face = surface(piece.scan, files)
    if piece.mirrored:
        position, normal, face = position * [-1, 1, 1], normal * [-1, 1, 1], face[:, ::-1]
    if piece.buried:
        position, normal, uv, face = lie_on_slope(position, normal, uv, face)
    else:
        low, high = position.min(0), position.max(0)
        position = position - [(low[0] + high[0]) / 2, low[1] + 0.22 * (high[1] - low[1]), (low[2] + high[2]) / 2]
    index = reduce(position, normal, uv, face, piece.triangles)
    mesh = mesh_writer.Mesh(list(position), list(normal), list(uv), {name: index})
    images = [f"{piece.sheets or name}_Color.jpg", f"{piece.sheets or name}_Normal.jpg"]
    material = {
        "pbrMetallicRoughness": {"baseColorTexture": {"index": 0}, "metallicFactor": 0, "roughnessFactor": 0.95},
        "normalTexture": {"index": 1},
    }
    mesh_writer.write_gltf(mesh, stage / f"{name}.gltf", 1.0, {name: material}, images)
    if not piece.sheets:
        maps = {kind: next((sheet(v, piece.size) for k, v in files.items() if f"_{kind}_" in k), None) for kind in ("diff", "nor_gl", "arm")}
        colour, relief = grade(maps["diff"], maps["arm"]), maps["nor_gl"]
        colour.save(stage / images[0], quality=90, subsampling=0, optimize=True)
        relief.save(stage / images[1], quality=90, subsampling=0, optimize=True)
        (stage / f"{images[0]}.oloimport").write_text(IMPORT_COLOUR, encoding="utf-8", newline="\n")
        (stage / f"{images[1]}.oloimport").write_text(IMPORT_NORMAL, encoding="utf-8", newline="\n")
    (stage / f"{name}.gltf.oloimport").write_text(IMPORT_MESH, encoding="utf-8", newline="\n")
    used = position[np.unique(index)]
    low, high = used.min(0), used.max(0)
    print(f"{name}: {len(index) // 3} of {len(face)} triangles, x[{low[0]:.2f}, {high[0]:.2f}] y[{low[1]:.2f}, {high[1]:.2f}] z[{low[2]:.2f}, {high[2]:.2f}]", flush=True)
    return [f"{name}.gltf", f"{name}.bin", f"{name}.gltf.oloimport"] + ([] if piece.sheets else [*images, *(f"{image}.oloimport" for image in images)])


def main() -> int:
    args = sys.argv[1:]
    staged = Path(args.pop(args.index("--stage") + 1)).resolve() if "--stage" in args else None
    wanted = [a for a in args if not a.startswith("--")] or list(PIECES)
    with tempfile.TemporaryDirectory(prefix="kestrel-rocks-") as scratch:
        stage = staged or Path(scratch)
        stage.mkdir(parents=True, exist_ok=True)
        names = [n for piece in wanted for n in build(piece, PIECES[piece], stage, "--pin" in args)]
        if not staged:
            OUT.mkdir(parents=True, exist_ok=True)
            print(f"published {len(publish(stage, OUT, names))} changed file(s)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
