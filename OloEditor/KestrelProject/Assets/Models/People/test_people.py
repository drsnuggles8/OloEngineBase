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

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "Skier"))

from skier_motion import JOINTS  # noqa: E402

BUDGET = (9000, 4500, 2200)  # triangles a level; the first is the Character budget in ArtPipeline.yaml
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

    def triangles(self) -> int:
        return sum(self.doc["accessors"][p["indices"]]["count"] // 3 for p in self.primitives)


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
                points, normals = body.rows(primitive["attributes"]["POSITION"]), body.rows(primitive["attributes"]["NORMAL"])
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
                # Clothes are shaded for the stance they were draped in; under the arms the bind pose differs from it a little.
                most = 0.003 * total if material == "Outfit" else 12
                with self.subTest(name, material=material):
                    self.assertLess(behind, most, f"{behind:.0f} of {total:.0f} mm2 shade black")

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

    def test_nobody_stands_in_the_snow_or_above_it(self):
        for name, body in BODIES.items():
            low = min(body.doc["accessors"][p["attributes"]["POSITION"]]["min"][1] for p in body.primitives)
            with self.subTest(name):
                self.assertTrue(-0.005 <= low <= 0.005, low)


if __name__ == "__main__":
    unittest.main()
