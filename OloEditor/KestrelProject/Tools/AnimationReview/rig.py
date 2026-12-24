"""KESTREL's people as the game shows them: the exported clips of a body, sampled as the crowd renderer does (#1748).

Reads the shipped .gltf and .bin files, not the generators, so that what is measured is what is packaged.
Metres, seconds, +Y up, +Z forward, +X to the person's own left. Quaternions are (x, y, z, w).
A pose is a pair of arrays over the 22 joints: places (22, 3) and turns (22, 4); many poses have the moment in front.
"""

import json
from functools import lru_cache
from math import ceil
from pathlib import Path

import numpy as np

PROJECT = Path(__file__).resolve().parents[2]
SKIER = PROJECT / "Assets" / "Models" / "Skier"
BAKED = 60  # poses a second in the crowd renderer's near level (kSamplesPerSecond in CrowdClip.cpp)

KIND = {5121: "u1", 5123: "<u2", 5125: "<u4", 5126: "<f4"}
WIDE = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}


def give_way():
    """For a worker process: below normal priority, but on every core. Windows keeps such a process on the economical
    cores, where compilers starve it, and lifting that for a program does not lift it for the processes it starts."""
    import ctypes
    import sys
    if sys.platform != "win32":
        return

    class State(ctypes.Structure):
        _fields_ = [("Version", ctypes.c_ulong), ("ControlMask", ctypes.c_ulong), ("StateMask", ctypes.c_ulong)]
    kernel = ctypes.WinDLL("kernel32")
    kernel.GetCurrentProcess.restype = ctypes.c_void_p
    me = ctypes.c_void_p(kernel.GetCurrentProcess())
    kernel.SetPriorityClass(me, 0x4000)
    kernel.SetProcessInformation(me, 4, ctypes.byref(State(1, 1, 0)), ctypes.sizeof(State))


# ── Turns ────────────────────────────────────────────────────────────────────

def qmul(a, b):
    a, b = np.broadcast_arrays(np.asarray(a, float), np.asarray(b, float))
    x, y, z, w = np.moveaxis(a, -1, 0)
    i, j, k, r = np.moveaxis(b, -1, 0)
    return np.stack([w * i + x * r + y * k - z * j, w * j - x * k + y * r + z * i, w * k + x * j - y * i + z * r, w * r - x * i - y * j - z * k], -1)


def qinv(q):
    return np.asarray(q, float) * (-1, -1, -1, 1)


def turned(q, v):
    """v turned by q."""
    q, v = np.asarray(q, float), np.asarray(v, float)
    twice = 2 * np.cross(q[..., :3], v)
    return v + q[..., 3:] * twice + np.cross(q[..., :3], twice)


def about(axis, angle):
    axis = np.asarray(axis, float)
    angle = np.asarray(angle, float)[..., None]
    return np.concatenate([axis * np.sin(angle / 2), np.cos(angle / 2)], -1)


def between(a, b, w):
    """Slerp, the short way round."""
    along = np.sum(a * b, -1, keepdims=True)
    b = np.where(along < 0, -b, b)
    along = np.clip(np.abs(along), 0, 1)
    angle = np.arccos(along)
    side = np.sin(angle)
    near = side < 1e-5
    side = np.where(near, 1, side)
    out = np.where(near, a + (b - a) * w, (a * np.sin((1 - w) * angle) + b * np.sin(w * angle)) / side)
    return out / np.linalg.norm(out, axis=-1, keepdims=True)


def angle_between(a, b):
    """Degrees between two turns."""
    return np.degrees(2 * np.arccos(np.clip(np.abs(np.sum(a * b, -1)), 0, 1)))


# ── A body with its clips ────────────────────────────────────────────────────

class File:
    def __init__(self, path):
        self.path = Path(path)
        self.json = json.loads(self.path.read_text(encoding="utf-8"))
        self.buffers = [(self.path.parent / b["uri"]).read_bytes() for b in self.json["buffers"]]

    def read(self, index):
        a = self.json["accessors"][index]
        view = self.json["bufferViews"][a["bufferView"]]
        wide = WIDE[a["type"]]
        start = view.get("byteOffset", 0) + a.get("byteOffset", 0)
        dtype = np.dtype(KIND[a["componentType"]])
        stride = view.get("byteStride", 0)
        if stride and stride != dtype.itemsize * wide:
            raw = np.frombuffer(self.buffers[view["buffer"]], "u1", stride * (a["count"] - 1) + dtype.itemsize * wide, start)
            rows = np.lib.stride_tricks.as_strided(raw, (a["count"], dtype.itemsize * wide), (stride, 1))
            return np.frombuffer(rows.tobytes(), dtype).reshape(-1, wide)
        return np.frombuffer(self.buffers[view["buffer"]], dtype, a["count"] * wide, start).reshape(-1, wide)


class Body(File):
    def __init__(self, path=SKIER / "LodenLOD0.gltf"):
        super().__init__(path)
        nodes, skin = self.json["nodes"], self.json["skins"][0]
        parent = {child: i for i, node in enumerate(nodes) for child in node.get("children", [])}
        self.nodes = list(skin["joints"])
        self.names = [nodes[i]["name"] for i in self.nodes]
        self.at = {name: i for i, name in enumerate(self.names)}
        self.parent = [self.nodes.index(parent[i]) if parent.get(i) in self.nodes else -1 for i in self.nodes]
        assert all(p < i for i, p in enumerate(self.parent)), "a joint before its parent"
        self.rest_t = np.array([nodes[i].get("translation", (0, 0, 0)) for i in self.nodes], float)
        self.rest_r = np.array([nodes[i].get("rotation", (0, 0, 0, 1)) for i in self.nodes], float)
        self.inverse = self.read(skin["inverseBindMatrices"]).reshape(-1, 4, 4).transpose(0, 2, 1).astype(float)
        self.bind = -self.inverse[:, :3, 3]  # every joint is unturned in the bind pose
        self.clips = {a["name"]: a for a in self.json["animations"]}
        self.loops = {a["name"]: a["extras"]["loop"] for a in self.json["animations"]}
        self.seconds = {}
        for name, a in self.clips.items():
            self.seconds[name] = float(max(self.read(s["input"])[-1, 0] for s in a["samplers"]))
        rows = {key: [] for key in ("p", "n", "j", "w", "tri", "mat")}
        base = 0
        for part in self.json["meshes"][0]["primitives"]:
            a = part["attributes"]
            points = self.read(a["POSITION"]).astype(float)
            triangles = self.read(part["indices"]).reshape(-1, 3).astype(int)
            for key, value in (("p", points), ("n", self.read(a["NORMAL"]).astype(float)), ("j", self.read(a["JOINTS_0"]).astype(int)), ("w", self.read(a["WEIGHTS_0"]).astype(float)),
                               ("tri", triangles + base), ("mat", np.full(len(triangles), part["material"]))):
                rows[key].append(value)
            base += len(points)
        self.p, self.n, self.j, self.w, self.tri, self.mat = (np.concatenate(rows[key]) for key in ("p", "n", "j", "w", "tri", "mat"))
        self.colours = np.array([m["pbrMetallicRoughness"].get("baseColorFactor", (1, 1, 1, 1))[:3] for m in self.json["materials"]], float)
        self.owner = self.j[np.arange(len(self.p)), self.w.argmax(1)]  # the joint that moves a vertex most

    def local(self, name, seconds):
        """Every joint in its parent's space at these seconds of a clip."""
        seconds = np.atleast_1d(np.asarray(seconds, float))
        t = np.broadcast_to(self.rest_t, (len(seconds), *self.rest_t.shape)).copy()
        r = np.broadcast_to(self.rest_r, (len(seconds), *self.rest_r.shape)).copy()
        for channel in self.clips[name]["channels"]:
            sampler = self.clips[name]["samplers"][channel["sampler"]]
            times, keys = self.read(sampler["input"])[:, 0].astype(float), self.read(sampler["output"]).astype(float)
            joint = self.nodes.index(channel["target"]["node"])
            i = np.clip(np.searchsorted(times, seconds, "right") - 1, 0, len(times) - 2)
            share = np.clip((seconds - times[i]) / (times[i + 1] - times[i]), 0, 1)[:, None]
            if channel["target"]["path"] == "translation":
                t[:, joint] = keys[i] + (keys[i + 1] - keys[i]) * share
            elif channel["target"]["path"] == "rotation":
                r[:, joint] = between(keys[i], keys[i + 1], share)
        return t, r

    def whole(self, t, r):
        """From the parents' spaces to the person's own."""
        place, turn = t.copy(), r.copy()
        for i, parent in enumerate(self.parent):
            if parent >= 0:
                place[:, i] = place[:, parent] + turned(turn[:, parent], t[:, i])
                turn[:, i] = qmul(turn[:, parent], r[:, i])
        return place, turn

    @lru_cache(maxsize=None)
    def baked(self, name):
        frames = ceil(self.seconds[name] * BAKED - 1e-6)
        return self.whole(*self.local(name, np.arange(frames + 1) / frames * self.seconds[name]))

    def pose(self, name, phase):
        """What the near level shows at these phases of a clip, 0 to 1."""
        place, turn = self.baked(name)
        at = np.clip(np.atleast_1d(np.asarray(phase, float)), 0, 1) * (len(place) - 1)
        i = np.minimum(at.astype(int), len(place) - 2)
        share = (at - i)[:, None, None]
        return place[i] + (place[i + 1] - place[i]) * share, between(turn[i], turn[i + 1], share)

    def skin(self, place, turn, only=None):
        """The vertices of one pose (or those of `only`), and their normals."""
        p, n, j, w = (self.p, self.n, self.j, self.w) if only is None else (self.p[only], self.n[only], self.j[only], self.w[only])
        points, normals = np.zeros_like(p), np.zeros_like(n)
        for k in range(4):
            q, weight = turn[j[:, k]], w[:, k:k + 1]
            points += weight * (turned(q, p - self.bind[j[:, k]]) + place[j[:, k]])
            normals += weight * turned(q, n)
        return points, normals


class Thing(File):
    """A model that does not move: a carrier, a station."""

    def __init__(self, path):
        super().__init__(path)
        points, normals, triangles, colours, base = [], [], [], [], 0
        nodes = self.json["nodes"]
        paint = [m.get("pbrMetallicRoughness", {}).get("baseColorFactor", (1, 1, 1, 1))[:3] for m in self.json.get("materials", [{}])]

        def walk(index, frame):
            nonlocal base
            node = nodes[index]
            own = np.eye(4)
            if "matrix" in node:
                own = np.array(node["matrix"], float).reshape(4, 4).T
            else:
                own[:3, :3] = turned(np.array(node.get("rotation", (0, 0, 0, 1)), float)[None], np.eye(3)).T * np.array(node.get("scale", (1, 1, 1)))
                own[:3, 3] = node.get("translation", (0, 0, 0))
            frame = frame @ own
            if "mesh" in node:
                for part in self.json["meshes"][node["mesh"]]["primitives"]:
                    p = self.read(part["attributes"]["POSITION"]).astype(float)
                    n = self.read(part["attributes"]["NORMAL"]).astype(float)
                    t = self.read(part["indices"]).reshape(-1, 3).astype(int)
                    points.append(p @ frame[:3, :3].T + frame[:3, 3])
                    normals.append(n @ frame[:3, :3].T)
                    triangles.append(t + base)
                    colours.append(np.tile(paint[part.get("material", 0)], (len(t), 1)))
                    base += len(p)
            for child in node.get("children", []):
                walk(child, frame)

        for root in self.json["scenes"][self.json.get("scene", 0)]["nodes"]:
            walk(root, np.eye(4))
        self.p, self.n, self.tri, self.colours = (np.concatenate(x) for x in (points, normals, triangles, colours))
