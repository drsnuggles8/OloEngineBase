"""Checks on the exported people that need neither Blender nor a renderer: python test_people.py -v

They read the committed files, so they catch a broken export, an old buffer beside a new descriptor, and a body that has
left the rig the clips are made for.
"""

import json
import math
import re
import struct
import sys
import unittest
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "Skier"))
sys.path.insert(0, str(HERE.parents[2] / "Tools" / "ArtPipeline"))

import build_on_foot as foot  # noqa: E402
import kestrel_people_sheets as sheets  # noqa: E402
from skier_motion import JOINTS  # noqa: E402

ON_FOOT = re.compile(r"(Groomer|\w+OnFoot)LOD\d")  # without skis, whose thickness is then missing under the boots
SKI = 0.0225
BUDGET = (9000, 4500, 2200)  # triangles a level; the first is the Character budget in ArtPipeline.yaml
CLEARLY = 1.15  # times the error of the level before
MATERIALS = ["Outfit", "Head", "Gear"]
FORMAT = {5126: "f", 5123: "H", 5125: "I"}
WIDTH = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}


class Body:
    def __init__(self, path: Path):
        self.path = path
        self.doc = json.loads(path.read_text(encoding="utf-8"))
        self.buffers = [(HERE / b["uri"]).read_bytes() for b in self.doc["buffers"]]

    def rows(self, accessor: int) -> list:
        a = self.doc["accessors"][accessor]
        v = self.doc["bufferViews"][a["bufferView"]]
        item = struct.Struct("<" + FORMAT[a["componentType"]] * WIDTH[a["type"]])
        data = self.buffers[v["buffer"]][v["byteOffset"] : v["byteOffset"] + a["count"] * item.size]
        return list(item.iter_unpack(data))

    @property
    def primitives(self) -> list:
        return self.doc["meshes"][0]["primitives"]

    def posed(self, primitive: dict, clip: str) -> tuple[list, list]:
        """Positions and normals of a primitive in the first frame of a clip."""
        doc = self.doc
        turn, shift = {}, {}
        animation = next(a for a in doc["animations"] if a["name"].split("_")[0] == clip)
        for channel in animation["channels"]:
            first = self.rows(animation["samplers"][channel["sampler"]]["output"])[0]
            {"rotation": turn, "translation": shift}.get(channel["target"]["path"], {})[channel["target"]["node"]] = first
        above = {c: i for i, node in enumerate(doc["nodes"]) for c in node.get("children", [])}
        world = {}

        def place(i: int) -> list:  # three rows of four
            if i not in world:
                x, y, z, w = turn.get(i, doc["nodes"][i].get("rotation", (0, 0, 0, 1)))
                t = shift.get(i, doc["nodes"][i].get("translation", (0, 0, 0)))
                own = [[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w), t[0]], [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w), t[1]],
                       [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y), t[2]]]
                if i in above:
                    up = place(above[i])
                    own = [[sum(r[k] * own[k][c] for k in range(3)) + (r[3] if c == 3 else 0) for c in range(4)] for r in up]
                world[i] = own
            return world[i]

        skin = doc["skins"][0]
        moves = []
        for joint, inverse in zip(skin["joints"], self.rows(skin["inverseBindMatrices"])):  # the bind poses only shift
            m = place(joint)
            moves.append([[*r[:3], r[3] + sum(r[k] * inverse[12 + k] for k in range(3))] for r in m])
        at = primitive["attributes"]
        points, normals = [], []
        for p, n, js, ws in zip(self.rows(at["POSITION"]), self.rows(at["NORMAL"]), self.rows(at["JOINTS_0"]), self.rows(at["WEIGHTS_0"])):
            m = [[sum(w * moves[j][r][c] for j, w in zip(js, ws)) for c in range(4)] for r in range(3)]
            points.append(tuple(sum(r[k] * p[k] for k in range(3)) + r[3] for r in m))
            normals.append(tuple(sum(r[k] * n[k] for k in range(3)) for r in m))
        return points, normals

    def triangles(self) -> int:
        return sum(self.doc["accessors"][p["indices"]]["count"] // 3 for p in self.primitives)


def distance(at: np.ndarray, a: np.ndarray, b: np.ndarray, c: np.ndarray) -> np.ndarray:
    """From points to triangles, row by row (they broadcast)."""
    n = np.cross(b - a, c - a)
    area = (n * n).sum(-1)
    inside, best = area > 1e-24, np.inf
    for p, q in ((a, b), (b, c), (c, a)):
        edge = q - p
        along = np.clip(((at - p) * edge).sum(-1) / np.maximum((edge * edge).sum(-1), 1e-24), 0, 1)
        best = np.minimum(best, ((p + along[..., None] * edge - at) ** 2).sum(-1))
        inside = inside & ((np.cross(edge, at - p) * n).sum(-1) >= 0)
    return np.sqrt(np.where(inside, ((at - a) * n).sum(-1) ** 2 / np.maximum(area, 1e-24), best))


def furthest(points: np.ndarray, corners: np.ndarray) -> tuple[float, np.ndarray]:
    """The largest distance from any point to a surface of triangles, and that point."""
    middles = corners.mean(1)
    near = np.concatenate([((middles**2).sum(1) - 2 * some @ middles.T).argmin(1) for some in np.array_split(points, len(points) // 256 + 1)])
    at_most = distance(points, *corners[near].swapaxes(0, 1))
    worst, where = 0.0, points[0]
    for i in np.argsort(-at_most):
        if at_most[i] <= worst:
            break
        exact = float(distance(points[i], *corners.swapaxes(0, 1)).min())
        if exact > worst:
            worst, where = exact, points[i]
    return worst, where


def corners_of(body: Body) -> np.ndarray:
    """Every triangle of a body in the bind pose, (triangles, 3, 3)."""
    return np.concatenate([np.array(body.rows(p["attributes"]["POSITION"]))[np.array(body.rows(p["indices"])).reshape(-1, 3)] for p in body.primitives])


BODIES = {p.stem: Body(p) for p in sorted(HERE.glob("*.gltf"))}


class PeopleTest(unittest.TestCase):
    def test_buffers_are_the_ones_the_descriptors_were_written_for(self):
        self.assertTrue(BODIES)
        for name, body in BODIES.items():
            with self.subTest(name):
                self.assertEqual([b["byteLength"] for b in body.doc["buffers"]], [len(b) for b in body.buffers])

    def test_every_body_stands_on_the_rig_of_the_clips(self):
        for name, body in BODIES.items():
            with self.subTest(name):
                doc = body.doc
                self.assertEqual([doc["nodes"][j]["name"] for j in doc["skins"][0]["joints"]], list(JOINTS))
                for (parent, at), m in zip(JOINTS.values(), body.rows(doc["skins"][0]["inverseBindMatrices"])):
                    for got, want in zip(m, (1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, *(-v for v in at), 1)):
                        self.assertAlmostEqual(got, want, places=4)

    def test_vertices_are_finite_and_skinned(self):
        for name, body in BODIES.items():
            if len(body.primitives) and body.doc["buffers"][1]["uri"] != name + ".bin":
                continue  # a colour: the same buffer as the body's first colour
            for primitive in body.primitives:
                at = primitive["attributes"]
                with self.subTest(name, material=primitive["material"]):
                    for key in ("POSITION", "TEXCOORD_0"):
                        self.assertTrue(all(math.isfinite(v) for row in body.rows(at[key]) for v in row), key)
                    for n in body.rows(at["NORMAL"]):
                        self.assertAlmostEqual(math.sqrt(sum(v * v for v in n)), 1, places=3)
                    for w in body.rows(at["WEIGHTS_0"]):
                        self.assertTrue(all(0 <= v <= 1 for v in w))
                        self.assertAlmostEqual(sum(w), 1, places=3)
                    self.assertTrue(all(0 <= u <= 1 and 0 <= v <= 1 for u, v in body.rows(at["TEXCOORD_0"])))

    def test_nothing_shades_as_if_it_looked_the_other_way(self):
        """A smoothed normal behind its own triangle draws a black spot: at the corner of an eye, along a collar's thin edge."""
        for name, body in BODIES.items():
            if not name.endswith("LOD0") or body.doc["buffers"][1]["uri"] != name + ".bin":
                continue
            for primitive in body.primitives:
                material = body.doc["materials"][primitive["material"]]["name"]
                # Clothes were shaded for a skier's stance, so that is where they are measured. Creases at hip, knee and elbow fold any
                # skinned cloth a little: up to 0.36 % of it here. With smoothed hems and collars five of six outfits had 0.58 to 1.34 %;
                # the sixth, with no loose edge but its collar, had 0.35 %, which this limit does not catch.
                points, normals = body.posed(primitive, "Snowplough") if material == "Outfit" else (body.rows(primitive["attributes"][a]) for a in ("POSITION", "NORMAL"))
                index = [i for (i,) in body.rows(primitive["indices"])]
                behind = total = 0.0
                for k in range(0, len(index), 3):
                    a, b, c = (points[i] for i in index[k : k + 3])
                    u, v = [q - p for p, q in zip(a, b)], [q - p for p, q in zip(a, c)]
                    n = (u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0])
                    area = math.sqrt(sum(x * x for x in n)) / 2 * 1e6
                    total += area
                    if min(sum(x * y for x, y in zip(n, normals[i])) for i in index[k : k + 3]) < 0:
                        behind += area
                with self.subTest(name, material=material):
                    self.assertLess(behind, 0.0045 * total if material == "Outfit" else 12, f"{behind:.0f} of {total:.0f} mm2 shade black")

    def test_shared_sheets_are_up_to_date(self):
        """Gear and strands are made once for everybody; made from older code, they would silently undo a change."""
        record = json.loads((HERE / sheets.RECORD).read_text(encoding="utf-8"))
        used = {i["uri"].removesuffix("Color.png") for body in BODIES.values() for i in body.doc["images"] if i["uri"].startswith(("SkierGear", "HairStrands")) and i["uri"].endswith("Color.png")}
        self.assertEqual(set(record), used)
        for sheet, digest in record.items():
            with self.subTest(sheet):
                self.assertEqual(digest, sheets.digest(sheet), "its painter has changed: run build_people.py -- --gear")

    def test_a_crowd_can_afford_them(self):
        for name, body in BODIES.items():
            with self.subTest(name):
                stem, level = re.fullmatch(r"(\w+)LOD(\d)", name).groups()
                self.assertLessEqual(body.triangles(), BUDGET[int(level)])
                self.assertEqual([m["name"] for m in body.doc["materials"]], MATERIALS + ([] if level == "2" else ["Hair"]))
                self.assertEqual([m.get("alphaMode", "OPAQUE") for m in body.doc["materials"]][:3], ["OPAQUE"] * 3, "a cut-out head would lose its shadow in the crowd")
                if int(level):
                    self.assertLess(body.triangles(), 0.6 * BODIES[f"{stem}LOD{int(level) - 1}"].triangles())
                gear = [i["uri"] for i in body.doc["images"] if i["uri"].startswith("SkierGear")]
                self.assertEqual(len(gear), 3, "boots, skis and poles come from the sheet that all bodies share")

    def test_every_level_gives_up_clearly_more_than_the_one_before(self):
        """The engine's SurfaceDeviation (AssetValidation.cpp) in shares of the body's size; it refuses levels whose error does not rise. A
        thing left out one level too early does that: without her whistle the instructor's level 1 was as far off as level 2."""
        for name, body in BODIES.items():
            if not name.endswith("LOD0") or body.doc["buffers"][-1]["uri"] != name + ".bin":
                continue  # a colour: the same shape as the body's first colour
            fine, before = corners_of(body), 0.0
            size = np.ptp(fine.reshape(-1, 3), axis=0).max()
            for level in (1, 2):
                light = corners_of(BODIES[f"{name[:-1]}{level}"])
                off, where = max(furthest(np.unique(light.reshape(-1, 3), axis=0), fine), furthest(fine.mean(1), light), key=lambda f: f[0])
                error = float(off / size)
                with self.subTest(name, level=level):
                    self.assertGreater(error, CLEARLY * before, f"error {error:.4f} after {before:.4f}; furthest off at {np.round(where, 3).tolist()}")
                before = error

    def test_who_is_on_foot_has_no_skis_and_no_poles(self):
        walkers = [name for name in BODIES if ON_FOOT.fullmatch(name)]
        self.assertGreater(len(walkers), len(foot.BODIES))
        for name in walkers:
            body = BODIES[name]
            joints = [body.doc["nodes"][j]["name"] for j in body.doc["skins"][0]["joints"]]
            for primitive in body.primitives:
                held = {joints[row[weights.index(max(weights))]] for row, weights in zip(*(body.rows(primitive["attributes"][a]) for a in ("JOINTS_0", "WEIGHTS_0")))}
                with self.subTest(name, material=primitive["material"]):
                    self.assertFalse([j for j in held if j.endswith(("Ski", "Pole"))])

    def test_bodies_on_foot_and_carried_skis_are_made_from_the_bodies_as_they_are(self):
        for name, content in foot.files(HERE).items():
            with self.subTest(name):
                there = (HERE / name).read_bytes().replace(b"\r\n", b"\n")
                self.assertTrue(there == (content.encode("utf-8") if isinstance(content, str) else content).replace(b"\r\n", b"\n"), "run build_on_foot.py")

    def test_a_carried_pair_stands_on_its_tails(self):
        for name in (*foot.PAIRS, "PolePair"):
            doc = json.loads((HERE / foot.WHERE / f"{name}.gltf").read_text(encoding="utf-8"))
            box = doc["accessors"][doc["meshes"][0]["primitives"][0]["attributes"]["POSITION"]]
            with self.subTest(name):
                self.assertAlmostEqual(box["min"][1], 0, places=4)
                self.assertGreater(box["max"][1], 1.0 if name == "PolePair" else 1.8)
                self.assertLess(max(box["max"][0], box["max"][2], -box["min"][0], -box["min"][2]), 0.20)

    def test_nobody_stands_in_the_snow_or_above_it(self):
        for name, body in BODIES.items():
            low = min(body.doc["accessors"][p["attributes"]["POSITION"]]["min"][1] for p in body.primitives)
            with self.subTest(name):
                self.assertAlmostEqual(low, SKI if ON_FOOT.fullmatch(name) else 0, delta=0.005)


if __name__ == "__main__":
    unittest.main()
