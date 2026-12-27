"""Three of the engine's checks on the exported models, without the engine: python test_exported_models.py -v

They read the committed files of every asset spec: the pivot, triangles without texture area, and pictures with a surface close
behind them. KestrelArtPipelineTest.cpp and AssetValidation.cpp decide; this finds the same faults where nothing is built. The
limits are read from ArtPipeline.yaml and the list of pictures from the engine's test, so neither is kept twice.
"""

from __future__ import annotations

import functools
import json
import re
import unittest
from pathlib import Path

import numpy as np
import yaml

HERE = Path(__file__).resolve().parent
ASSETS = HERE.parents[1] / "Assets"
ENGINE_TEST = HERE.parents[3] / "OloEngine" / "tests" / "Asset" / "KestrelArtPipelineTest.cpp"
FORMAT = {5126: "<f4", 5125: "<u4", 5123: "<u2", 5121: "u1"}
WIDTH = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4}
CLOSE = 0.01  # a surface nearer than this behind a picture hides it far from the world's origin (#2147)
SAME = 1.0e-5  # rounding of a surface that touches the picture's plane
MIN_AREA = 1.0e-6  # 1 mm2: neighbours that share an edge overlap by rounding only


def parts() -> list[tuple[Path, str]]:
    """Every (mesh file, kind) the asset specs name, but no people: those are posed by a skeleton, and test_people.py and
    test_skier.py read them."""
    out = []
    for spec in sorted(ASSETS.rglob("*.oloassetspec")):
        for part in yaml.safe_load(spec.read_text(encoding="utf-8"))["AssetSpec"]["Parts"]:
            if part["Kind"] != "Character":
                out.append((spec.parent / part["Mesh"], part["Kind"]))
    return out


def pictures() -> list[tuple[str, str, np.ndarray, np.ndarray]]:
    """The engine test's kPictures: material, name and cell in the sheet's 1024 layout units, counted from the top."""
    table = re.search(r"kPictures\[\] = \{(.*?)\n    \};", ENGINE_TEST.read_text(encoding="utf-8"), re.S)
    rows = re.findall(r'\{ "(\w+)", "(\w+)", \{ (\d+), (\d+) \}, \{ (\d+), (\d+) \} \}', table[1])
    return [(material, name, np.array([int(x0), int(y0)]), np.array([int(x1), int(y1)])) for material, name, x0, y0, x1, y1 in rows]


def _local(node: dict) -> np.ndarray:
    if "matrix" in node:
        return np.array(node["matrix"], float).reshape(4, 4).T
    x, y, z, w = node.get("rotation", (0, 0, 0, 1))
    turn = np.array([[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)], [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)], [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]])
    out = np.eye(4)
    out[:3, :3] = turn * np.array(node.get("scale", (1, 1, 1)))
    out[:3, 3] = node.get("translation", (0, 0, 0))
    return out


def _obj(path: Path) -> tuple[np.ndarray, np.ndarray, list[str]]:
    """The ground cover's format. Its V counts from the bottom, a glTF's from the top."""
    points, coords, faces, names, name = [], [], [], [], ""
    for line in path.read_text(encoding="utf-8").splitlines():
        word, *rest = line.split() or [""]
        if word == "v":
            points.append([float(v) for v in rest[:3]])
        elif word == "vt":
            coords.append([float(rest[0]), 1.0 - float(rest[1])])
        elif word == "usemtl":
            name = rest[0]
        elif word == "f":
            ring = [[int(i) - 1 for i in corner.split("/")[:2]] for corner in rest]
            for b, c in zip(ring[1:], ring[2:]):
                faces.append([ring[0], b, c])
                names.append(name)
    order = np.array(faces)
    return np.array(points)[order[..., 0]], np.array(coords, np.float32)[order[..., 1]], names


@functools.lru_cache(maxsize=None)
def triangles(path: Path) -> tuple[np.ndarray, np.ndarray, list[str]]:
    """A model's corners (n, 3, 3) in metres and texture coordinates (n, 3, 2), and the material's name of each triangle."""
    if path.suffix == ".obj":
        return _obj(path)
    doc = json.loads(path.read_text(encoding="utf-8"))
    buffers = [(path.parent / b["uri"]).read_bytes() for b in doc["buffers"]]

    def rows(index: int) -> np.ndarray:
        a = doc["accessors"][index]
        view = doc["bufferViews"][a["bufferView"]]
        kind, width = np.dtype(FORMAT[a["componentType"]]), WIDTH[a["type"]]
        start, stride = view.get("byteOffset", 0) + a.get("byteOffset", 0), view.get("byteStride", kind.itemsize * width)
        return np.ndarray((a["count"], width), kind, buffers[view["buffer"]], start, (stride, kind.itemsize))

    corners, coords, names = [], [], []

    def visit(index: int, above: np.ndarray) -> None:
        node = doc["nodes"][index]
        world = above @ _local(node)
        for primitive in doc["meshes"][node["mesh"]]["primitives"] if "mesh" in node else ():
            order = rows(primitive["indices"])[:, 0].reshape(-1, 3)
            corners.append((rows(primitive["attributes"]["POSITION"]) @ world[:3, :3].T + world[:3, 3])[order])
            coords.append(rows(primitive["attributes"]["TEXCOORD_0"])[order])
            names.extend([doc["materials"][primitive["material"]]["name"]] * len(order))
        for child in node.get("children", ()):
            visit(child, world)

    for root in doc["scenes"][doc.get("scene", 0)]["nodes"]:
        visit(root, np.eye(4))
    return np.concatenate(corners), np.concatenate(coords), names


def without_texture_area(corners: np.ndarray, coords: np.ndarray) -> int:
    """Triangles that have an area but none in the texture, as MeshOptimization::AnalyzeDegenerateTriangles counts them."""
    at = np.stack([coords[..., 0], np.float32(1.0) - coords[..., 1]], -1).astype(np.float32)  # the importer turns V round
    p = corners.astype(np.float32)
    a, b = at[:, 1] - at[:, 0], at[:, 2] - at[:, 0]
    solid = np.linalg.norm(np.cross(p[:, 1] - p[:, 0], p[:, 2] - p[:, 0]), axis=1) > 0
    return int(np.count_nonzero(solid & (a[:, 0] * b[:, 1] == b[:, 0] * a[:, 1])))


def distance_behind(front: np.ndarray, surface: np.ndarray) -> float | None:
    """How far `surface` lies behind the triangle `front`, in metres, where it covers any part of it and faces the same way."""
    normal, facing = np.cross(surface[1] - surface[0], surface[2] - surface[0]), np.cross(front[1] - front[0], front[2] - front[0])
    if np.linalg.norm(normal) < 2 * MIN_AREA:
        return None
    normal, facing = normal / np.linalg.norm(normal), facing / np.linalg.norm(facing)
    if normal @ facing < 0.9:
        return None
    plane = normal @ surface[0]
    cuts = [(normal, plane - SAME), (-normal, -(plane + CLOSE))]
    for k in range(3):
        inward = np.cross(normal, surface[(k + 1) % 3] - surface[k])
        cuts.append((inward / np.linalg.norm(inward), inward @ surface[k] / np.linalg.norm(inward)))
    piece = list(front)
    for direction, offset in cuts:  # keep the side where direction . p >= offset
        kept = []
        for a, b in zip(piece, piece[1:] + piece[:1]):
            da, db = direction @ a - offset, direction @ b - offset
            if da >= 0:
                kept.append(a)
            if (da >= 0) != (db >= 0):
                kept.append(a + (b - a) * (da / (da - db)))
        piece = kept
    area = sum((np.cross(p - piece[0], q - piece[0]) * 0.5 for p, q in zip(piece[1:], piece[2:])), np.zeros(3))
    if np.linalg.norm(area) < MIN_AREA:
        return None
    return max(0.0, min(normal @ p - plane for p in piece))


class ExportedModels(unittest.TestCase):
    def test_the_pivot_is_the_middle_of_the_footprint(self) -> None:
        pivots = {k["Kind"]: k["Pivot"] for k in yaml.safe_load((HERE / "ArtPipeline.yaml").read_text(encoding="utf-8"))["ArtPipeline"]["Kinds"]}
        checked = 0
        for path, kind in parts():
            corners, _, _ = triangles(path)
            low, high = corners.min((0, 1)), corners.max((0, 1))
            with self.subTest(path.name):
                if pivots[kind] == "BaseCentre":
                    checked += 1
                    size, middle = high - low, (low + high) / 2
                    self.assertLessEqual(max(abs(middle[0]), abs(middle[2])), max(0.05, 0.05 * max(size[0], size[2])), f"the pivot is {middle[0]:.2f}, {middle[2]:.2f} m off the middle")
                else:
                    self.assertTrue(low[0] <= 0 <= high[0] and low[2] <= 0 <= high[2], "the pivot lies outside the footprint")
        self.assertGreaterEqual(checked, 40)

    def test_triangles_keep_their_texture_area(self) -> None:
        for path, _ in parts():
            corners, coords, _ = triangles(path)
            with self.subTest(path.name):
                found = without_texture_area(corners, coords)
                self.assertLessEqual(found * 1000, len(corners), f"{found} of {len(corners)} triangles")

    def test_nothing_lies_close_behind_a_picture(self) -> None:
        cells, checked = pictures(), 0
        self.assertGreaterEqual(len(cells), 60, "the list of pictures in KestrelArtPipelineTest.cpp could not be read")
        for path, _ in parts():
            corners, coords, names = triangles(path)
            low, high = corners.min(1), corners.max(1)
            middle, names = coords.mean(1) * 1024, np.array(names)
            for material, name, first, last in cells:
                for index in np.flatnonzero((np.char.find(names, material) >= 0) & (middle >= first).all(1) & (middle <= last).all(1)):
                    checked += 1
                    near = (high >= low[index] - 0.02).all(1) & (low <= high[index] + 0.02).all(1)
                    near[index] = False
                    gaps = [d for d in (distance_behind(corners[index], corners[i]) for i in np.flatnonzero(near)) if d is not None]
                    with self.subTest(path.name, picture=name):
                        self.assertEqual(gaps, [], "surfaces this many metres behind it")
        self.assertGreaterEqual(checked, 40)


class TheChecksThemselves(unittest.TestCase):
    """A strip of board along the edge of a sign is found; beside the sign, well behind it or before it, it is not."""

    def test_a_thin_strip_along_an_edge(self) -> None:
        def rectangle(x0: float, x1: float, z: float) -> list[np.ndarray]:
            a, b, c, d = (np.array(p) for p in ((x0, 0.0, z), (x1, 0.0, z), (x1, 0.388, z), (x0, 0.388, z)))
            return [np.array([a, b, c]), np.array([a, c, d])]

        def found(x0: float, x1: float, z: float) -> list[float]:
            return [d for front in rectangle(0.0, 1.94, 0.0) for back in rectangle(x0, x1, z) if (d := distance_behind(front, back)) is not None]

        for strip in (0.04, 0.004):
            self.assertAlmostEqual(min(found(0.0, strip, -0.003)), 0.003)
            self.assertAlmostEqual(min(found(1.94 - strip, 1.94, -0.003)), 0.003)
            self.assertAlmostEqual(min(found(0.0, strip, 0.0)), 0.0)
            for x0, x1, z in ((-strip, 0.0, -0.003), (0.0, strip, -0.02), (0.0, strip, 0.001)):
                self.assertEqual(found(x0, x1, z), [])

    def test_a_texture_drawn_out_to_a_line(self) -> None:
        corners = np.array([[(0, 0, 0), (1, 0, 0), (0, 1, 0)]] * 2, float)
        coords = np.array([[(0.1, 0.998), (0.6, 0.998), (0.1, 0.998)], [(0.1, 0.998), (0.6, 0.998), (0.1, 0.6)]], np.float32)
        self.assertEqual(without_texture_area(corners, coords), 1)


if __name__ == "__main__":
    unittest.main()
