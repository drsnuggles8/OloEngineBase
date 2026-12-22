"""Grow a conifer as branches on a trunk and dress it with bough cards (#2166). No Blender: numpy.

The tree is grown in metres with a forester's numbers (height, breast-height diameter, crown base,
crown width) and written at unit height, which is what a foliage layer expects: it scales the mesh by the
instance's height. Every branch is a real place on the trunk with its own length, sag and gap; a
card is only how the branch is drawn. The middle level draws the same branches with fewer,
coarser cards, so it cannot differ in outline or colour.

Normals follow the branch, not the card: up on the top of a bough, sideways at its edges, outwards
on hanging twigs. That is also how the winter look (#2165) knows where snow can lie.
"""

from __future__ import annotations

import json
import math
import struct
from dataclasses import dataclass, field
from pathlib import Path

import numpy as np

UP = np.array([0.0, 1.0, 0.0])


@dataclass(frozen=True)
class Patch:
    """A rectangle of the atlas in pixels, and the metres it shows. `axis` is the bough's own line."""

    x0: int
    y0: int
    x1: int
    y1: int
    length: float  # metres along x
    width: float  # metres along y


@dataclass(frozen=True)
class TreeShape:
    height: float = 24.0
    dbh: float = 0.40  # diameter at 1.3 m
    crown_base: float = 0.35  # share of the height where living branches start
    crown_radius: float = 2.3
    whorl_gap: float = 0.46  # metres between whorls at mid crown
    per_whorl: tuple[int, int] = (4, 6)
    between: float = 1.6  # single branches between two whorls, on average
    top_angle: float = 48.0  # degrees above the horizontal at the leader
    mid_angle: float = 2.0
    low_angle: float = -24.0
    sag: float = 0.16  # how much a branch hangs through, as a share of its length
    upturn: float = 0.20  # how much the tip rises again
    fullness: float = 0.62  # exponent of the crown outline: small = column, 1 = cone
    ragged: float = 0.20  # branch length variation
    lost: float = 0.07  # share of living branches missing
    curtain: float = 1.0  # length of hanging twigs
    hang: tuple[float, float] = (28.0, 72.0)  # degrees the side sprays droop, at the top and at the crown's base
    dead: int = 26  # dead branches below the crown
    lean: tuple[float, float] = (0.25, -0.15)  # metres at the top
    thin_side: float = 0.0  # 0..1: one side has short branches (a forest-edge tree)
    seed: int = 1
    dead_only: bool = False


@dataclass
class Mesh:
    position: list = field(default_factory=list)
    normal: list = field(default_factory=list)
    uv: list = field(default_factory=list)
    index: dict = field(default_factory=dict)

    def vertex(self, p, n, uv) -> int:
        self.position.append(np.asarray(p, float))
        n = np.asarray(n, float)
        self.normal.append(n / max(np.linalg.norm(n), 1e-9))
        self.uv.append(uv)
        return len(self.position) - 1

    def quad(self, material, a, b, c, d):
        self.index.setdefault(material, []).extend([a, b, c, a, c, d])

    def triangle(self, material, a, b, c):
        self.index.setdefault(material, []).extend([a, b, c])

    def triangles(self, material=None) -> int:
        return sum(len(v) for k, v in self.index.items() if material in (None, k)) // 3


def _unit(v):
    return v / max(np.linalg.norm(v), 1e-9)


@dataclass
class Branch:
    height: float
    azimuth: float
    length: float
    angle: float  # degrees above the horizontal where it leaves the trunk
    level: float  # 0 at the crown's base .. 1 at the top
    roll: float
    kind: str  # "live", "dead"
    pick: float


def trunk_axis(shape: TreeShape, y: float) -> np.ndarray:
    t = y / shape.height
    sway = math.sin(t * 5.1 + shape.seed) * 0.05 * math.sin(math.pi * min(t, 1))
    return np.array([shape.lean[0] * t**1.6 + sway, y, shape.lean[1] * t**1.6 - sway * 0.6])


def trunk_radius(shape: TreeShape, y: float) -> float:
    # A stem profile: conical in the crown, nearly parallel below it, swelling at the foot.
    t = np.clip(y / shape.height, 0, 1)
    body = shape.dbh / 2 * ((1 - t) / (1 - 1.3 / shape.height)) ** 0.82
    foot = 0.20 * shape.dbh * math.exp(-y / 0.38)
    return max(body + foot, 0.006)


def grow(shape: TreeShape) -> list[Branch]:
    rng = np.random.default_rng(shape.seed)
    out: list[Branch] = []
    base, top = shape.crown_base * shape.height, shape.height * 0.985
    if not shape.dead_only:
        y, turn = top - 0.18, rng.uniform(0, math.tau)
        while y > base:
            level = (y - base) / (top - base)
            down = 1 - level
            outline = min(1.0, (down / 0.80) ** shape.fullness) * (1 - 0.30 * max(0.0, (down - 0.80) / 0.20))
            count = int(rng.integers(shape.per_whorl[0], shape.per_whorl[1] + 1))
            if down < 0.12:
                count = min(count, 4)
            turn += 2.39996
            gap = shape.whorl_gap * (0.62 + 0.55 * down)
            extra = rng.poisson(shape.between) if down > 0.1 else 0
            for i in range(count + extra):
                whorl = i < count
                if rng.random() < shape.lost * (0.3 + down):
                    continue
                azimuth = turn + i * math.tau / count + rng.normal(0, 0.16) if whorl else rng.uniform(0, math.tau)
                length = shape.crown_radius * outline * (1 + rng.normal(0, shape.ragged)) * (1.0 if whorl else rng.uniform(0.45, 0.8))
                if shape.thin_side:
                    length *= 1 - shape.thin_side * max(0.0, math.cos(azimuth)) ** 0.8
                length = max(length, 0.16)
                if down < 0.35:
                    angle = shape.top_angle + (shape.mid_angle - shape.top_angle) * (down / 0.35) ** 0.8
                else:
                    angle = shape.mid_angle + (shape.low_angle - shape.mid_angle) * (down - 0.35) / 0.65
                height = y + (rng.normal(0, 0.05) if whorl else -rng.uniform(0.1, 0.9) * gap)
                if height > base * 0.98:
                    out.append(Branch(height, azimuth, length, angle + rng.normal(0, 6), level, rng.normal(0, 0.22), "live", rng.random()))
            y -= gap * rng.uniform(0.82, 1.18)
    low, high = (1.6, base * 1.12) if not shape.dead_only else (2.0, shape.height * 0.97)
    for _ in range(shape.dead):
        height = low + (high - low) * rng.random() ** 0.7
        length = shape.crown_radius * rng.uniform(0.25, 0.78) * (1.0 if not shape.dead_only else 1.15 - 0.85 * height / shape.height)
        out.append(Branch(height, rng.uniform(0, math.tau), length, rng.uniform(-32, 2), 0.0, rng.normal(0, 0.5), "dead", rng.random()))
    return out


def branch_path(shape: TreeShape, branch: Branch, stations: int) -> np.ndarray:
    """Points along the branch: leaves at its angle, hangs through, and turns up at the tip."""
    out = np.array([math.cos(branch.azimuth), 0, math.sin(branch.azimuth)])
    side = np.array([-out[2], 0, out[0]])
    s = np.linspace(0, 1, stations)
    slope = math.tan(math.radians(np.clip(branch.angle, -60, 70)))
    run = branch.length / math.sqrt(1 + slope * slope)
    weight = (1 - branch.level) ** 0.6 if branch.kind == "live" else 0.6
    y = slope * s * run + branch.length * (-shape.sag * weight * (s**1.5) * 1.6 + shape.upturn * weight * s**3.2)
    start = trunk_axis(shape, branch.height) + out * trunk_radius(shape, branch.height) * 0.6
    drift = (branch.pick - 0.5) * 0.24 * branch.length * s**2
    return start + np.outer(s * run, out) + np.outer(y, UP) + np.outer(drift, side)


def _uv(patch: Patch, size: int, along: float, across: float):
    """`along` 0 (trunk) .. 1 (tip); `across` 0 .. 1 from the top edge of the patch."""
    return ((patch.x0 + (patch.x1 - patch.x0) * along) / size, (patch.y0 + (patch.y1 - patch.y0) * across) / size)


def add_bough(mesh: Mesh, shape: TreeShape, branch: Branch, patch: Patch, size: int, material: str, segments: int, wings: int = 2, scale: float = 1.0):
    """The flat spray of one branch: a strip along the branch, folded down along its middle line."""
    path = branch_path(shape, branch, segments + 1)
    width = patch.width * branch.length / patch.length * scale
    half = width / 2
    center = trunk_axis(shape, branch.height)
    # The side sprays hang from the branch: a little at the top of the crown, steeply lower down.
    hang = math.radians(shape.hang[0] + (shape.hang[1] - shape.hang[0]) * (1 - branch.level) ** 0.8 + 14 * (branch.pick - 0.5)) if branch.kind == "live" else 0.1
    rows = []
    for i, p in enumerate(path):
        along = path[min(i + 1, segments)] - path[max(i - 1, 0)]
        along = _unit(along)
        side = _unit(np.cross(along, UP))
        lift = np.cross(side, along)
        c, s = math.cos(branch.roll), math.sin(branch.roll)
        side, lift = side * c + lift * s, lift * c - side * s
        outward = p - center
        outward[1] = 0
        outward = _unit(outward) if np.linalg.norm(outward) > 1e-6 else along
        t = i / segments
        row = []
        for k in range(wings + 1):
            u = k / wings * 2 - 1
            tilt = hang * (0.45 + 0.55 * math.sin(math.pi * min(t * 1.25, 1.0)))
            position = p + side * (u * half * math.cos(tilt)) - (lift * 0.5 + UP * 0.5) * (abs(u) * half * math.sin(tilt))
            edge = min(1.0, 0.35 + math.sin(tilt))
            normal = lift * (1.0 - 0.72 * edge * abs(u)) + side * (0.85 * edge * u) + outward * (0.18 + 0.40 * t)
            row.append(mesh.vertex(position, normal, _uv(patch, size, t, 0.5 - u / 2)))
        rows.append(row)
    for a, b in zip(rows, rows[1:]):
        for k in range(wings):
            mesh.quad(material, a[k], b[k], b[k + 1], a[k + 1])


def add_sprays(mesh: Mesh, shape: TreeShape, branch: Branch, patches: list[Patch], size: int, material: str, *, spacing: float = 0.40, reach: float = 0.50, longest: float = 1.05, bend_from: float = 0.55, wide: float = 1.0):
    """The branch as it grows: side sprays leaving it left and right, each drooping on its own card."""
    rng = np.random.default_rng([shape.seed, int(branch.pick * 1e9)])
    path = branch_path(shape, branch, 9)
    down = 1 - branch.level
    hang = shape.hang[0] + (shape.hang[1] - shape.hang[0]) * down**0.8

    def at(s):
        i = min(int(s * 8), 7)
        return path[i] + (path[i + 1] - path[i]) * (s * 8 - i), _unit(path[i + 1] - path[i])

    def card(start, direction, length, droop, roll, patch):
        # Two pieces on a long spray: the outer one hangs steeper than the inner one.
        half = patch.width * length / patch.length / 2 * wide
        pieces = 2 if length > bend_from else 1
        side = _unit(np.cross(direction, UP))
        rows, p = [], start
        for k in range(pieces + 1):
            pitch = math.radians(droop * ((0.35, 0.75, 1.15)[k] if pieces == 2 else 0.6))
            d = _unit(direction * math.cos(pitch) - UP * math.sin(pitch))
            lift = np.cross(side, d)
            across = side * math.cos(roll) + lift * math.sin(roll)
            face = np.cross(across, d)
            face = face if face[1] >= 0 else -face
            t = k / pieces
            normal = face * 0.62 + direction * (0.20 + 0.45 * t) + UP * 0.22
            rows.append([mesh.vertex(p + across * (u * half), normal + across * (0.38 * u), _uv(patch, size, t, 0.5 - u / 2)) for u in (-1.0, 1.0)])
            p = p + d * (length / pieces)
        for a, b in zip(rows, rows[1:]):
            mesh.quad(material, a[0], b[0], b[1], a[1])

    count = max(2, round(branch.length / spacing))
    for sign in (-1, 1):
        for k in range(count):
            s = 0.10 + 0.80 * (k + rng.uniform(0.15, 0.85)) / count
            start, along = at(s)
            turn = math.radians(rng.uniform(38, 64) + 16 * (1 - s)) * sign
            flat = _unit(np.array([along[0], along[1] * 0.4, along[2]]))
            side = _unit(np.cross(flat, UP))
            direction = _unit(flat * math.cos(turn) + side * math.sin(turn))
            length = float(np.clip(reach * branch.length * (1 - 0.62 * s) * min(1.0, 0.55 + 2.2 * s), 0.34, longest)) * rng.uniform(0.78, 1.18)
            card(start, direction, length, hang * rng.uniform(0.6, 1.3), rng.normal(0, 0.35), patches[rng.integers(len(patches))])
    start, along = at(0.58)
    card(start, along, max(0.46 * branch.length, 0.34), hang * 0.10, rng.normal(0, 0.3), patches[rng.integers(len(patches))])


def add_stem(mesh: Mesh, shape: TreeShape, branch: Branch, strip: Patch, size: int, material: str, segments: int = 2):
    """The woody part of a branch: a ribbon turned halfway between upright and flat, seen from all sides."""
    path = branch_path(shape, branch, 9)[: 7 : 6 // segments]  # the last quarter is hidden in the end spray
    radius = 0.008 + 0.0095 * branch.length
    rows = []
    for i, p in enumerate(path):
        along = _unit(path[min(i + 1, segments)] - path[max(i - 1, 0)])
        side = _unit(np.cross(along, UP))
        lift = np.cross(side, along)
        d = _unit(lift + side * (0.8 if branch.pick > 0.5 else -0.8))
        r = radius * (1 - 0.75 * i / segments)
        rows.append([mesh.vertex(p + d * r * k, lift * 0.8 + side * 0.3 * k, ((strip.x0 + 60 + 30 * k) / size, 0.15 * i + branch.pick)) for k in (-1, 1)])
    for a, b in zip(rows, rows[1:]):
        mesh.quad(material, a[0], b[0], b[1], a[1])


def add_curtain(mesh: Mesh, shape: TreeShape, branch: Branch, patch: Patch, size: int, material: str, segments: int, drop: float, offset: float = 0.0):
    """Twigs hanging from the branch, drawn on one sheet that follows it."""
    path = branch_path(shape, branch, segments + 1)
    center = trunk_axis(shape, branch.height)
    rows = []
    for i, p in enumerate(path):
        t = i / segments
        along = _unit(path[min(i + 1, segments)] - path[max(i - 1, 0)])
        side = _unit(np.cross(along, UP))
        outward = p - center
        outward[1] = 0
        outward = _unit(outward) if np.linalg.norm(outward) > 1e-6 else along
        foot = p + side * offset
        swing = side * (drop * 0.16 * math.sin(i * 2.1 + branch.pick * 9)) + outward * drop * 0.06
        # Hanging twigs hold little snow: their normal points sideways and out, hardly up.
        normal = outward * 0.75 + side * 0.45 * (1 if branch.pick > 0.5 else -1) + UP * 0.12
        rows.append((mesh.vertex(foot, normal, _uv(patch, size, t, 0.0)), mesh.vertex(foot - UP * drop + swing, normal, _uv(patch, size, t, 1.0))))
    for a, b in zip(rows, rows[1:]):
        mesh.quad(material, a[0], a[1], b[1], b[0])


def add_trunk(mesh: Mesh, shape: TreeShape, strip: Patch, size: int, material: str, sides: int, rings: list[float], bark_metres: float, lobes: float = 0.22):
    """The stem. `strip` spans the whole atlas height, so bark repeats along V every `bark_metres`."""
    rng = np.random.default_rng(shape.seed + 77)
    phase = rng.uniform(0, math.tau, 2)
    rows = []
    for y in rings:
        c, r = trunk_axis(shape, max(y, 0)) + UP * min(y, 0), trunk_radius(shape, max(y, 0))
        flare = lobes * math.exp(-max(y, 0) / 0.30)
        row = []
        for s in range(sides + 1):
            a = (s % sides) * math.tau / sides
            root = 1 + flare * (math.cos(5 * a + phase[0]) + 0.6 * math.cos(3 * a + phase[1]))
            d = np.array([math.cos(a), 0, math.sin(a)])
            u = (strip.x0 + 2 + (strip.x1 - strip.x0 - 4) * s / sides) / size
            row.append(mesh.vertex(c + d * r * root, d + UP * (0.05 + 0.5 * flare), (u, -y / bark_metres)))
        rows.append(row)
    for a, b in zip(rows, rows[1:]):
        for s in range(sides):
            mesh.quad(material, a[s], b[s], b[s + 1], a[s + 1])


def add_leader(mesh: Mesh, shape: TreeShape, patch: Patch, size: int, material: str, length: float, sheets: int):
    """The top shoot: crossed upright sheets, base in the last whorl."""
    base = shape.height - length
    for k in range(sheets):
        a = k * math.pi / sheets + 0.4
        d = np.array([math.cos(a), 0, math.sin(a)])
        half = patch.width * length / patch.length / 2 * 0.40
        row = []
        for t in (0.0, 0.5, 1.0):
            c = trunk_axis(shape, base + length * t)
            row.append([mesh.vertex(c + d * (u * half), d * (u * 0.6) + UP * 0.7 + np.array([-d[2], 0, d[0]]) * 0.25, _uv(patch, size, t, 0.5 - u / 2)) for u in (-1.0, 1.0)])
        for p, q in zip(row, row[1:]):
            mesh.quad(material, p[0], p[1], q[1], q[0])


# --- output -------------------------------------------------------------------------------------


def write_gltf(mesh: Mesh, path: Path, scale: float, materials: dict[str, dict], images: list[str]) -> None:
    """A .gltf + .bin with one primitive per material; positions times `scale`; byte-stable."""
    position = np.asarray(mesh.position, np.float64) * scale
    normal, uv = np.asarray(mesh.normal), np.asarray(mesh.uv)
    blob, views, accessors, primitives, names = bytearray(), [], [], [], list(materials)

    def accessor(data: np.ndarray, kind: str, component: int, target: int, bounds=False) -> int:
        while len(blob) % 4:
            blob.append(0)
        raw = data.tobytes()
        views.append({"buffer": 0, "byteOffset": len(blob), "byteLength": len(raw), "target": target})
        blob.extend(raw)
        entry = {"bufferView": len(views) - 1, "componentType": component, "count": len(data), "type": kind}
        if bounds:
            entry["min"], entry["max"] = [float(v) for v in data.min(0)], [float(v) for v in data.max(0)]
        accessors.append(entry)
        return len(accessors) - 1

    for name in names:
        index = np.asarray(mesh.index.get(name, []), np.int64)
        if not len(index):
            continue
        used, local = np.unique(index, return_inverse=True)
        primitives.append({
            "attributes": {
                "POSITION": accessor(np.round(position[used], 6).astype("<f4"), "VEC3", 5126, 34962, True),
                "NORMAL": accessor(np.round(normal[used] / np.linalg.norm(normal[used], axis=1, keepdims=True), 5).astype("<f4"), "VEC3", 5126, 34962),
                "TEXCOORD_0": accessor(np.round(uv[used], 6).astype("<f4"), "VEC2", 5126, 34962),
            },
            "indices": accessor(local.astype("<u2" if len(used) < 65536 else "<u4"), "SCALAR", 5123 if len(used) < 65536 else 5125, 34963),
            "material": names.index(name),
        })
    buffer = path.with_suffix(".bin")
    document = {
        "asset": {"version": "2.0", "generator": "KESTREL kestrel_conifer.py"},
        "scene": 0,
        "scenes": [{"nodes": [0]}],
        "nodes": [{"mesh": 0, "name": path.stem}],
        "meshes": [{"name": path.stem, "primitives": primitives}],
        "materials": [{"name": n, **materials[n]} for n in names],
        "textures": [{"source": i, "sampler": 0} for i in range(len(images))],
        "images": [{"uri": u} for u in images],
        "samplers": [{"magFilter": 9729, "minFilter": 9987, "wrapS": 10497, "wrapT": 10497}],
        "buffers": [{"uri": buffer.name, "byteLength": len(blob)}],
        "bufferViews": views,
        "accessors": accessors,
    }
    buffer.write_bytes(bytes(blob))
    path.write_text(json.dumps(document, indent=1) + "\n", encoding="utf-8", newline="\n")
