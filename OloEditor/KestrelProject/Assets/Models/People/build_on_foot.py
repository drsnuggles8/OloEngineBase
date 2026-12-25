"""Bodies without skis and poles, and those as models of their own (#1748, #2292). Plain Python, no Blender:

    python build_on_foot.py [--check] [--from DIR] [--out DIR]

Run it after build_people.py. It reads the finished bodies and writes

- <Body>OnFootLOD0.gltf, LOD1 and LOD2: the same body with nothing on the boots and in the hands. It shares buffer, maps, joints and
  clips with <Body>LOD0, LOD1 and LOD2; only its gear has a small buffer of its own.
- ../Props/SkiPair: a pair of skis base to base in each lacquer, standing on its tails, and a pair of poles standing on their points.

--from reads bodies from another folder, --out writes there; --check changes nothing and fails when a file is out of date.
"""

import argparse
import hashlib
import json
import sys
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "Skier"))

from build_skier import SHORT, Buffer  # noqa: E402
from skier_pose import JOINTS, POLE_LENGTH, POLE_SHAFT  # noqa: E402

BODIES = ("Loden", "Garnet", "Fjord", "Harrow", "Comet", "Alpine", "Attendant", "Patroller", "Instructor")  # the piste crew has no skis anyway
PAIRS = {"SkiPairHickory": "Loden", "SkiPairRed": "Garnet", "SkiPairHoney": "Harrow", "SkiPairBlue": "Comet"}  # whose skis they are
WHERE = "../Props/SkiPair/"
GAP = 0.0015  # between the two bases, metres
FORMAT = {5123: "<u2", 5125: "<u4", 5126: "<f4"}
WIDE = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}


class Gear:
    """What a body wears on feet and hands: its triangles, and the joint each hangs on."""

    def __init__(self, folder: Path, body: str, level: int = 0):
        self.document = json.loads((folder / f"{body}LOD{level}.gltf").read_text(encoding="utf-8"))
        self.buffers = [(folder / b["uri"]).read_bytes() for b in self.document["buffers"]]
        self.material = next(i for i, m in enumerate(self.document["materials"]) if m["name"] == "Gear")
        self.primitive = next(p for p in self.document["meshes"][0]["primitives"] if p["material"] == self.material)
        self.fields = {name: self.read(index) for name, index in self.primitive["attributes"].items()}
        self.triangles = self.read(self.primitive["indices"]).reshape(-1, 3).astype(int)
        names = [self.document["nodes"][k]["name"] for k in self.document["skins"][0]["joints"]]
        joint = np.take_along_axis(self.fields["JOINTS_0"], self.fields["WEIGHTS_0"].argmax(1)[:, None], 1)[:, 0]
        self.joint = np.array(names)[joint[self.triangles[:, 0]].astype(int)]

    def read(self, index: int) -> np.ndarray:
        a = self.document["accessors"][index]
        view = self.document["bufferViews"][a["bufferView"]]
        wide = WIDE[a["type"]]
        return np.frombuffer(self.buffers[view["buffer"]], FORMAT[a["componentType"]], a["count"] * wide, view.get("byteOffset", 0) + a.get("byteOffset", 0)).reshape(-1, wide)

    def part(self, keep: np.ndarray) -> tuple[dict, np.ndarray]:
        """The vertices and triangles of some of it, and nothing else."""
        used, again = np.unique(self.triangles[keep], return_inverse=True)
        return {name: values[used] for name, values in self.fields.items()}, again.reshape(-1, 3)


def rows(values: np.ndarray, kind=float) -> list:
    return [tuple(kind(v) for v in row) for row in values]


def write(document: dict) -> str:
    return json.dumps(document, separators=(",", ":"), allow_nan=False) + "\n"


def on_foot(gear: Gear, body: str, level: int) -> dict:
    """The files of a body without skis and poles, {name: content}."""
    fields, triangles = gear.part(~np.char.endswith(gear.joint, "Ski") & ~np.char.endswith(gear.joint, "Pole"))
    buffer, name = Buffer(), f"{body}OnFootLOD{level}"
    attributes = {
        "POSITION": buffer.accessor(rows(fields["POSITION"]), "VEC3", bounds=True, target=34962),
        "NORMAL": buffer.accessor(rows(fields["NORMAL"]), "VEC3", target=34962),
        "TEXCOORD_0": buffer.accessor(rows(fields["TEXCOORD_0"]), "VEC2", target=34962),
        "JOINTS_0": buffer.accessor(rows(fields["JOINTS_0"], int), "VEC4", SHORT, target=34962),
        "WEIGHTS_0": buffer.accessor(rows(fields["WEIGHTS_0"]), "VEC4", target=34962),
    }
    indices = buffer.accessor([(int(v),) for v in triangles.ravel()], "SCALAR", SHORT, target=34963)
    document = json.loads(json.dumps(gear.document))
    views, accessors = len(document["bufferViews"]), len(document["accessors"])
    mesh = document["meshes"][0]
    mesh["name"] = name
    for node in document["nodes"]:
        if "mesh" in node:
            node["name"] = name
    primitive = next(p for p in mesh["primitives"] if p["material"] == gear.material)
    primitive["indices"], primitive["attributes"] = indices + accessors, {k: v + accessors for k, v in attributes.items()}
    document["buffers"].append({"uri": name + ".bin", "byteLength": len(buffer.payload)})
    document["bufferViews"] += [dict(v, buffer=2) for v in buffer.views]
    document["accessors"] += [dict(a, bufferView=a["bufferView"] + views) for a in buffer.accessors]
    document["extras"]["gearSha256"] = hashlib.sha256(buffer.payload).hexdigest()
    return {name + ".bin": bytes(buffer.payload), name + ".gltf": write(document)}


def alone(parts: list, name: str) -> dict:
    """The files of a static model on the shared gear sheet. `parts`: (positions, normals, uv, triangles)."""
    points, normals, uv = (np.concatenate([p[i] for p in parts]) for i in range(3))
    starts = np.cumsum([0, *(len(p[0]) for p in parts)])
    triangles = np.concatenate([p[3] + k for p, k in zip(parts, starts)])
    buffer = Buffer()
    attributes = {"POSITION": buffer.accessor(rows(np.round(points, 6)), "VEC3", bounds=True, target=34962), "NORMAL": buffer.accessor(rows(np.round(normals, 6)), "VEC3", target=34962),
                  "TEXCOORD_0": buffer.accessor(rows(uv), "VEC2", target=34962)}
    indices = buffer.accessor([(int(v),) for v in triangles.ravel()], "SCALAR", SHORT, target=34963)
    sheet = "../../People/SkierGear"
    document = {
        "asset": {"version": "2.0", "generator": "KESTREL people (Assets/Models/People/build_on_foot.py)"}, "scene": 0, "scenes": [{"nodes": [0]}],
        "nodes": [{"name": name, "mesh": 0}], "meshes": [{"name": name, "primitives": [{"attributes": attributes, "indices": indices, "material": 0}]}],
        "materials": [{"name": "Gear", "pbrMetallicRoughness": {"baseColorTexture": {"index": 1}, "metallicFactor": 1.0, "roughnessFactor": 1.0, "metallicRoughnessTexture": {"index": 0}},
                       "normalTexture": {"index": 2}, "occlusionTexture": {"index": 0}}],
        "samplers": [{"magFilter": 9729, "minFilter": 9987, "wrapS": 33071, "wrapT": 33071}], "textures": [{"source": i, "sampler": 0} for i in range(3)],
        "images": [{"uri": f"{sheet}{kind}.png"} for kind in ("ORM", "Color", "Normal")],
        "buffers": [{"uri": name + ".bin", "byteLength": len(buffer.payload)}], "bufferViews": buffer.views, "accessors": buffer.accessors,
        "extras": {"geometrySha256": hashlib.sha256(buffer.payload).hexdigest()},
    }
    return {WHERE + name + ".bin": bytes(buffer.payload), WHERE + name + ".gltf": write(document)}


def held(gear: Gear, joint: str) -> tuple:
    """What hangs on a joint, seen from it: positions, normals, uv, triangles."""
    fields, triangles = gear.part(gear.joint == joint)
    return fields["POSITION"].astype(float) - np.array(JOINTS[joint][1]), fields["NORMAL"].astype(float), fields["TEXCOORD_0"], triangles


def skis(gear: Gear, name: str) -> dict:
    parts = []
    lowest = min(held(gear, side + "Ski")[0][:, 2].min() for side in ("Left", "Right"))
    base = min(p[np.abs(p[:, 2]) < 0.3][:, 1].min() for p in (held(gear, side + "Ski")[0] for side in ("Left", "Right")))
    for side, way in (("Left", 1.0), ("Right", -1.0)):
        p, n, uv, t = held(gear, side + "Ski")
        stand = lambda v: np.stack([-way * v[:, 0], v[:, 2], way * v[:, 1]], 1)  # noqa: B023,E731  tips up, the top looking to +Z or -Z
        parts.append((stand(p - [0, base, lowest]) + [0, 0, way * GAP], stand(n), uv, t))
    return alone(parts, name)


def poles(gear: Gear, name: str) -> dict:
    up = np.array(POLE_SHAFT) / np.linalg.norm(POLE_SHAFT)
    side = np.cross(up, [1.0, 0, 0])
    turn = np.stack([[1.0, 0, 0], up, -side])  # the shaft becomes +Y
    if np.linalg.det(turn) < 0:
        turn[2] *= -1
    parts = []
    for joint, at in (("LeftPole", (-0.020, 0.0, 0.0)), ("RightPole", (0.020, 0.034, 0.006))):  # one basket above the other
        p, n, uv, t = held(gear, joint)
        p, n = p @ turn.T, n @ turn.T
        parts.append((p - [0, p[:, 1].min(), 0] + np.array(at), n, uv, t))
    if not 0.9 * POLE_LENGTH < np.ptp(parts[0][0][:, 1]) < 1.25 * POLE_LENGTH:
        raise RuntimeError("the poles do not stand upright: has POLE_SHAFT changed?")
    return alone(parts, name)


def files(source: Path) -> dict:
    made = {}
    for body in BODIES:
        for level in range(3):
            made |= on_foot(Gear(source, body, level), body, level)
    for name, body in PAIRS.items():
        made |= skis(Gear(source, body), name)
    made |= poles(Gear(source, "Loden"), "PolePair")
    settings = (HERE.parent / "Props" / "SkiRack" / "SkiRack.gltf.oloimport").read_text(encoding="utf-8")
    made |= {path + ".oloimport": settings for path in list(made) if path.startswith(WHERE) and path.endswith(".gltf")}
    return made


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--from", dest="source", type=Path, default=HERE)
    parser.add_argument("--out", type=Path, default=HERE)
    args = parser.parse_args()
    stale = []
    for name, content in files(args.source).items():
        path = args.out / name
        new = content.encode("utf-8") if isinstance(content, str) else content
        if path.is_file() and path.read_bytes().replace(b"\r\n", b"\n") == new.replace(b"\r\n", b"\n"):
            continue
        stale.append(name)
        if not args.check:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(new)
    print(f"{len(stale)} file(s) {'out of date: ' + ', '.join(stale) if args.check and stale else 'changed'}")
    return 1 if args.check and stale else 0


if __name__ == "__main__":
    sys.exit(main())
