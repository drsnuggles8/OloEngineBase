"""Puts KESTREL's people together (#1748): from a recipe to glTF bodies with three levels of detail and shared maps.

Thousands of them are on the slope at once, and the crowd renderer draws every material once per body and per level of
detail. So a figure has three: Outfit (jacket, trousers, hat, collar), Head, and Gear (boots, gloves, goggles, skis and
poles), whose sheet everybody shares. Folds, weave and faces are in the maps, not in triangles. `Figurine` collects
parts, lays their panels on those sheets, bakes and paints the maps, and writes the bodies on the rig and clips of
Assets/Models/Skier. Runs inside Blender.
"""

from __future__ import annotations

import math
import time
from dataclasses import dataclass, field
from pathlib import Path

import bpy
import numpy as np
from mathutils.bvhtree import BVHTree

import kestrel_people_bake as bake
import kestrel_people_body as people
import kestrel_people_paint as paint
import kestrel_people_wear as wear
from kestrel_people_hair import CUTOFF
from kestrel_people_body import INDEX, JOINT_NAMES
from kestrel_people_cloth import FIT, edges_of, limit_weights, make, normals, normals_to_bind, read, smooth_field, soft_step, to_bind, triangles
from kestrel_materials import write_png

SIZE = 512  # texels of a finished sheet; painted at twice that
FINE = 2 * SIZE
LEVELS = 3

# The gear sheet's cells, in texels of the finished sheet: what is drawn from ready strips, and the space for baked parts.
CELLS = {
    "hickory": (4, 4, 40, 508), "red": (44, 4, 80, 508), "blue": (84, 4, 120, 508), "honey": (124, 4, 160, 508),
    "base": (164, 4, 186, 508), "bamboo": (190, 4, 202, 508),
    "steel": (207, 4, 231, 28), "spring": (207, 32, 231, 56), "strap": (207, 60, 231, 116), "plate": (207, 120, 231, 144), "grip": (207, 148, 231, 196),
    "cane": (207, 200, 231, 240), "glass": (207, 244, 231, 268), "rim": (207, 272, 231, 296), "pad": (207, 300, 231, 324), "elastic": (207, 328, 231, 392), "cord": (207, 396, 219, 460), "horn": (207, 464, 231, 488),
}
GEAR_SPACE = (235, 2, 510, 510)


@dataclass
class Part:
    name: str
    sheet: str
    garment: wear.Garment
    counts: tuple
    labels: object  # function(bind centroids, bind normals, part) -> panel number of each triangle
    paint: object
    cut_side: dict = field(default_factory=dict)  # panel -> direction its tube is cut along
    share: dict = field(default_factory=dict)  # panel -> density against the sheet's
    keep: object = None  # 0..1 for each garment point, or a function of the bind positions
    mirror: bool = False
    along: object = None  # function(bind points) -> height that V follows
    subdivide: int = 1
    fields: object = None  # function(texels, part) -> extra fields
    reach: float = 0.03
    both_sides: tuple | None = None  # the light mesh is mirrored left to right, and these panels share their place on the sheet
    bend: float = 1.0  # how far the folds' relief is raised over the draped one
    crisp: float | None = 80.0  # degrees from which an edge is not smoothed over: smoothed, a thin hem or a lid that folds inwards shades black
    seams: float = 0.0  # metres over which folds run out toward a cut edge, so that both sides meet on one surface
    fold: float = 0.0  # how much darker hollows are than ridges
    drawn: tuple | None = None  # the light mesh laid by hand, (points, faces) in the bind pose: even rings where a reduced one shows corners
    lights: list = field(default_factory=list)


# --- panels ----------------------------------------------------------------------------------------------------------
def tidy(labels: np.ndarray, tris: np.ndarray, least: int = 10) -> np.ndarray:
    """Straightens panel borders and gives stray scraps to the panel round them."""
    owner = {}
    pairs = []
    for i, t in enumerate(tris.tolist()):
        for a, b in ((t[0], t[1]), (t[1], t[2]), (t[2], t[0])):
            k = (min(a, b), max(a, b))
            if k in owner:
                pairs.append((owner[k], i))
            else:
                owner[k] = i
    near = [[] for _ in tris]
    for a, b in pairs:
        near[a].append(b)
        near[b].append(a)
    labels = labels.copy()
    for _ in range(4):
        new = labels.copy()
        for i, n in enumerate(near):
            votes = [labels[j] for j in n]
            for v in set(votes):
                if votes.count(v) >= 2 and v != labels[i]:
                    new[i] = v
        labels = new
    for _ in range(4):
        piece = -np.ones(len(tris), int)
        groups = []
        for s in range(len(tris)):
            if piece[s] >= 0:
                continue
            stack, piece[s] = [s], len(groups)
            group = [s]
            while stack:
                i = stack.pop()
                for j in near[i]:
                    if piece[j] < 0 and labels[j] == labels[i]:
                        piece[j] = piece[s]
                        stack.append(j)
                        group.append(j)
            groups.append(group)
        largest = {}
        for g in groups:
            l = labels[g[0]]
            if len(g) > len(largest.get(l, [])):
                largest[l] = g
        changed = False
        for g in sorted(groups, key=len):
            if largest[labels[g[0]]] is g and len(g) >= least:
                continue
            around = [labels[j] for i in g for j in near[i] if piece[j] != piece[i]]
            if around:
                labels[g] = max(set(around), key=around.count)
                changed = True
        if not changed:
            break
    return labels


def front_back(c, n, part):
    return (n[:, 2] < 0).astype(int)


def legs(c, n, part):
    middle = np.interp(c[:, 1], [0.24, 0.55, 0.80, 1.05], [-0.012, 0.0, 0.002, 0.012])
    return (c[:, 2] < middle).astype(int)


def jacket_panels(c, n, part):
    w = part.lights[0]["w"][part.lights[0]["t"]].mean(1)
    left = w[:, [INDEX["LeftArm"], INDEX["LeftForeArm"], INDEX["LeftHand"]]].sum(1) > 0.5
    right = w[:, [INDEX["RightArm"], INDEX["RightForeArm"], INDEX["RightHand"]]].sum(1) > 0.5
    middle = np.interp(c[:, 1], [0.86, 1.05, 1.30, 1.44], [0.004, 0.008, 0.006, -0.012])
    out = (c[:, 2] < middle).astype(int)
    return np.where(left | right, 2, out)


def quarters(centre, up=(0, 1, 0), count=4, phase=0.25):
    up = np.array(up, float) / np.linalg.norm(up)

    def of(c, n, part):
        q = c - np.asarray(centre)
        ahead = np.cross([1.0, 0, 0], up)
        a = np.arctan2(q @ ahead, q[:, 0]) / (2 * math.pi)
        return (np.floor((a + phase / count * 2) * count) % count).astype(int)

    return of


def head_panels(c, n, part):
    x, y, z = c.T
    z = z - 0.013
    face = (z > 0.026 + 0.25 * np.maximum(np.abs(x) - 0.060, 0)) & (y > 1.525 - 0.10 * np.maximum(z - 0.05, 0)) & (n[:, 1] > -0.93)
    return np.where(face, 0, np.where(x > 0, 1, 2))


def sides(c, n, part):
    return (n[:, 0] < 0).astype(int)


def left_half(g: wear.Garment):
    """The part of a garment at x >= 0, cut clean along the middle."""
    import bmesh

    obj = make("half", g.points, g.faces)
    bm = bmesh.new()
    bm.from_mesh(obj.data)
    bmesh.ops.bisect_plane(bm, geom=[*bm.verts, *bm.edges, *bm.faces], dist=1e-5, plane_co=(0, 0, 0), plane_no=(1, 0, 0), clear_inner=True)
    bm.to_mesh(obj.data)
    bm.free()
    p, t = read(obj)
    bpy.data.objects.remove(obj)
    return p, t


def doubled(p: np.ndarray, t: np.ndarray, openings: np.ndarray):
    """A left half and its mirror image, welded along the middle. The copies of the triangles follow the originals in order.

    Border points away from the garment's own `openings` (hem, waist, neck, cuff) lie on the cut, however far the
    reduction has moved them."""
    rim = np.unique(bake.boundary(t))
    far = np.array([np.linalg.norm(openings - q, axis=1).min() for q in p[rim]])
    middle = np.zeros(len(p), bool)
    middle[rim[((far > 0.010) & (np.abs(p[rim, 0]) < 0.06)) | (np.abs(p[rim, 0]) < 0.008)]] = True
    p = p.copy()
    p[middle, 0] = 0
    twin = np.where(middle, np.arange(len(p)), len(p) + np.cumsum(~middle) - 1)
    q = np.concatenate([p, p[~middle] * [-1, 1, 1]])
    return q, np.concatenate([t, twin[t][:, [0, 2, 1]]])


# --- one figure ------------------------------------------------------------------------------------------------------
class Figurine:
    """A person with clothes: light meshes, maps and files."""

    def __init__(self, name: str, person: people.Person, look: dict):
        self.name, self.look = name, look
        self.model = wear.Model(person)
        self.parts: list[Part] = []
        self.shared: list[Part] = []  # parts laid out and painted with another figure's sheet
        self.kit = ""  # which of the shared gear sheets
        self.strips = None  # kestrel_people_hair.Strips: cut-out strands along the edges of the hair
        self.fitted: dict[str, tuple] = {}  # shared part -> (centre, size): the same boots and gloves in a smaller size
        self.bits = [wear.Bits() for _ in range(LEVELS)]
        self.sheets: dict[str, dict] = {}
        self.started = time.perf_counter()

    def say(self, *what):
        print(f"[{self.name} {time.perf_counter() - self.started:6.1f} s]", *what, flush=True)

    def add(self, part: Part) -> Part:
        self.parts.append(part)
        g = part.garment
        t = g.tris
        own = None
        keep = part.keep(g.bind) if callable(part.keep) else part.keep
        if part.both_sides is not None:
            p, tris = left_half(g)
            near = None if keep is None else bake.carry(p, g.points, t, keep[:, None])[0][0][:, 0]
            p, tris = bake.decimate(p, tris, part.counts[0] // 2, near)
            p, tris = bake.compact(p, tris)
            p, tris = doubled(p, tris, g.points[np.unique(bake.boundary(t))])
            own = np.arange(len(tris)) < len(tris) // 2
        elif part.drawn is not None:
            p, tris = self.by_hand(part)
        else:
            p, tris = bake.decimate(g.points, t, part.counts[0], keep)
            p, tris = bake.compact(p, tris)
        (w,), _ = bake.carry(p, g.points, t, g.weights)
        w = limit_weights(w)
        part.lights = [{"p": p, "t": tris, "w": w, "n": normals(p, tris) if part.crisp is None else wear.facets(p, tris, part.crisp)}]
        b = to_bind(p, w)
        bn = normals(b, tris)
        labels = np.asarray(part.labels(b[tris].mean(1), bn[tris].mean(1), part))
        if own is None:
            labels, own = tidy(labels, tris), np.ones(len(tris), bool)
        else:
            half = len(tris) // 2
            labels = np.concatenate([tidy(labels[:half], tris[:half]), tidy(labels[half:], tris[half:])])
            shared = np.isin(labels[:half], part.both_sides)
            labels[half:][shared] = labels[:half][shared]
            labels[half:][~shared] = tidy(np.where(shared, -1, labels[half:]), tris[half:])[~shared]
            own[half:] = ~shared
        part.own = own
        part.panels = []
        height = part.along(b) if part.along else b[:, 1]
        for k in sorted(set(labels.tolist())):
            on = np.nonzero((labels == k) & own)[0]
            q, qt, h = bake.compact(p, tris[on], height)
            part.panels.append((k, on, bake.unwrap(q, qt, h, part.cut_side.get(k))))
        return part

    def by_hand(self, part: Part):
        """The light mesh of a part that was laid by hand, in the fitting pose."""
        p, faces = part.drawn
        shape = wear.Garment(p, faces, None, p)
        (w,), _ = bake.carry(p, part.garment.bind, part.garment.tris, part.garment.weights)
        return wear.skin(p, limit_weights(w), wear.FIT), shape.tris

    def fine(self, part: Part):
        """The mesh the maps are taken from: the garment, rounded by one or two subdivisions."""
        g = part.garment
        obj = make("fine", g.points, g.faces)
        if part.subdivide:
            m = obj.modifiers.new("fine", "SUBSURF")
            m.levels = m.render_levels = part.subdivide
        p, t = read(obj)
        bpy.data.objects.remove(obj)
        return p, t

    # --- sheets
    def lay(self, sheet: str) -> None:
        """Gives every panel of a sheet its place."""
        parts = [p for p in self.parts if p.sheet == sheet]
        panels, share, where = [], [], []
        for part in parts:
            for k, on, uv in part.panels:
                panels.append(uv)
                share.append(part.share.get(k, part.share.get("all", 1.0)))
                where.append((part, on))
        x0, y0, x1, y1 = GEAR_SPACE if sheet == "Gear" else (1, 1, SIZE - 1, SIZE - 1)
        placed, scale = bake.pack(panels, (x1 - x0, y1 - y0), share=share)
        for part in parts:
            level = part.lights[0]
            level["uv"], level["cloth"] = np.zeros((len(level["t"]), 3, 2)), np.zeros((len(level["t"]), 3, 2))
            level["scale"] = np.zeros(len(level["t"]))
        for (part, on), uv, raw, s in zip(where, placed, panels, share):
            level = part.lights[0]
            level["uv"][on] = (uv + [x0, SIZE - y1]) / SIZE
            level["cloth"][on] = raw
            level["scale"][on] = s * scale / SIZE
        for part in parts:
            level = part.lights[0]
            twin = np.nonzero(~part.own)[0]
            for key in ("uv", "cloth"):
                level[key][twin] = level[key][twin - len(part.own) // 2][:, [0, 2, 1]]
            level["scale"][twin] = level["scale"][twin - len(part.own) // 2]
            for count in part.counts[1:]:
                part.lights.append(bake.reduce(part.lights[-1], count))
                if part.crisp is not None:
                    part.lights[-1]["n"] = wear.facets(part.lights[-1]["p"], part.lights[-1]["t"], part.crisp)
        self.say(f"{sheet}: {scale:.0f} texels a metre, {len(panels)} panels")

    def trees(self):
        if not hasattr(self, "_trees"):
            worn = self.parts + self.shared
            self._trees = [BVHTree.FromPolygons(p.garment.points.tolist(), p.garment.tris.tolist()) for p in worn]
            twins = [wear.mirrored(p.garment) for p in worn if p.mirror]
            self._trees += [BVHTree.FromPolygons(g.points.tolist(), g.tris.tolist()) for g in twins]
        return self._trees

    def texels(self, part: Part) -> bake.Texels:
        g = part.garment
        fine = self.fine(part)
        tx = bake.bake(part.lights[0], fine, part.reach, part.own, FINE, to_bind)
        surface = tx.fields["surface"]
        extra, _ = bake.carry(surface, g.points, g.tris, g.weights, *g.fields.values())
        w = extra[0]
        tx.fields.update(zip(g.fields, extra[1:]))
        tx.fields["bind_normal"] = normals_to_bind(tx.normal, w)
        tx.fields["arm"] = w[:, [INDEX[j] for j in wear.ARMS]].sum(1)
        tx.fields["edge"] = bake.edge_distance(tx)
        e = edges_of(g.tris)
        lift = ((g.points - smooth_field(g.points, e, 8)) * normals(g.points, g.tris)).sum(1)
        (tx.fold,), _ = bake.carry(surface, g.points, g.tris, np.clip(lift / 0.0022, -1, 1))
        tx.calm = soft_step(0.0, part.seams, tx.fields["edge"]) if part.seams else np.ones(len(tx.fold))
        tx.fold = tx.fold * tx.calm
        if part.fields:
            tx.fields.update(part.fields(tx, part, self))
        tx.hollow = self.open_sky(tx)
        return tx

    def open_sky(self, tx, every: int = 3) -> np.ndarray:
        """Shading by what lies round a texel, worked out on every third texel and spread smoothly."""
        chosen = (tx.rows % every == 0) & (tx.cols % every == 0)
        value = bake.openness(tx.fields["surface"][chosen], tx.normal[chosen], self.trees(), rays=22)
        size = tx.grid[0]
        small = (size + every - 1) // every
        grid, on = np.zeros((small, small)), np.zeros((small, small))
        grid[tx.rows[chosen] // every, tx.cols[chosen] // every] = value
        on[tx.rows[chosen] // every, tx.cols[chosen] // every] = 1
        grid = bake.spread(grid[..., None], on > 0, 4)[..., 0]
        for _ in range(1):
            grid = (grid * 2 + np.roll(grid, 1, 0) + np.roll(grid, -1, 0) + np.roll(grid, 1, 1) + np.roll(grid, -1, 1)) / 6
        y, x = tx.rows / every, tx.cols / every
        y0, x0 = np.minimum(y.astype(int), small - 2), np.minimum(x.astype(int), small - 2)
        fy, fx = y - y0, x - x0
        return (grid[y0, x0] * (1 - fx) + grid[y0, x0 + 1] * fx) * (1 - fy) + (grid[y0 + 1, x0] * (1 - fx) + grid[y0 + 1, x0 + 1] * fx) * fy

    def bake_sheet(self, sheet: str, looks: dict[str, dict] | None = None, cells=None) -> dict:
        """Bakes and paints one sheet. `looks` paints further colours of the same clothes. Returns pictures by file suffix."""
        looks = looks or {"": self.look}
        parts = [p for p in self.parts if p.sheet == sheet]
        covered = np.zeros((FINE, FINE), bool)
        colors = {k: np.zeros((FINE, FINE, 3)) for k in looks}
        normal = np.zeros((FINE, FINE, 3))
        normal[..., 2] = 1
        orm = np.zeros((FINE, FINE, 3))
        for part in parts:
            tx = self.texels(part)
            at = (tx.rows, tx.cols)
            covered[at] = True
            for k, look in looks.items():
                coat = part.paint(tx, look)
                shade = 0.42 + 0.58 * np.clip(tx.hollow, 0, 1)
                deep = (0.45 + 0.55 * shade) * (1 + part.fold * tx.fold * np.where(tx.fold > 0, 0.6, 1.0))
                colors[k][at] = np.clip(coat.color, 0.0015, 0.92) * deep[:, None]
                if k == next(iter(looks)):
                    normal[at] = bake.shaded(tx, coat.height, part.bend * tx.calm)
                    orm[at] = np.stack([shade, np.clip(coat.rough, 0.05, 1), coat.metal if coat.metal is not None else np.zeros(len(shade))], 1)
            self.say(f"painted {part.name}: {len(tx.rows)} texels")
        if cells:
            cells({k: v for k, v in colors.items()}, normal, orm, covered)
        out = {}
        for k in looks:
            out[k + "Color"] = paint.encode(bake.halve(bake.spread(colors[k], covered)))
        n = bake.halve(bake.spread(normal, covered))
        out["Normal"] = n / np.linalg.norm(n, axis=-1, keepdims=True) * 0.5 + 0.5
        out["ORM"] = bake.halve(bake.spread(orm, covered))
        return out

    # --- bodies
    def level(self, k: int) -> dict[str, dict]:
        """Everything drawn at one level of detail, by material: bind-pose vertices ready for the file."""
        out: dict[str, list] = {}
        for part in [*self.parts, *self.shared]:
            light = part.lights[min(k, len(part.lights) - 1)]
            w = limit_weights(light["w"])
            n = light["n"]
            p, uv, w, n, t, _ = bake.split_corners(light["p"], light["t"], light["uv"], w, n)
            b = to_bind(p, w)
            bn = normals_to_bind(n, w)
            if part.name in self.fitted:
                centre, size = self.fitted[part.name]
                b = centre + (b - centre) * size
            b = people.finished(b, w, self.model.person)
            out.setdefault(part.sheet, []).append((b, bn, uv, w, t))
            if part.mirror:
                swap = [INDEX[j.replace("Left", "Right") if j.startswith("Left") else j.replace("Right", "Left")] for j in JOINT_NAMES]
                mw = np.zeros_like(w)
                mw[:, swap] = w
                out[part.sheet].append((b * [-1, 1, 1], bn * [-1, 1, 1], uv, mw, t[:, ::-1]))
        bits = self.bits[k]
        if bits.count:
            light = bits.light(SIZE)
            t = light["t"]
            corner = lambda a: a.reshape(-1, a.shape[-1])  # noqa: E731
            p, w = light["p"][t.ravel()], light["w"][t.ravel()]
            n, uv = corner(light["n"]), corner(light["uv"])
            key = np.round(np.concatenate([p * 1e5, n * 200, uv * 65536], 1)).astype(np.int64)
            _, first, inverse = np.unique(key, axis=0, return_index=True, return_inverse=True)
            b = to_bind(p[first], w[first])
            out.setdefault("Gear", []).append((people.finished(b, w[first], self.model.person), normals_to_bind(n[first], w[first]), uv[first], w[first], inverse.reshape(-1, 3)))
        strands = self.strips.light((1.0, 0.5, 0.0)[min(k, 2)]) if self.strips else None
        if strands:
            out["Hair"] = [(people.finished(strands["b"], strands["w"], self.model.person), strands["n"], strands["uv"], strands["w"], strands["t"])]
        merged = {}
        for sheet, rows in out.items():
            base, tris = 0, []
            for r in rows:
                tris.append(r[4] + base)
                base += len(r[0])
            merged[sheet] = dict(zip(("p", "n", "uv", "w"), (np.concatenate([r[i] for r in rows]) for i in range(4))), t=np.concatenate(tris))
        return merged


def save(folder: Path, name: str, pictures: dict, write=write_png) -> list[str]:
    files = []
    for suffix, picture in pictures.items():
        write(folder / f"{name}{suffix}.png", picture)
        # As the material library's: colour is BC7 in sRGB, relief BC5, packed channels BC7 linear.
        kind = "Color" if suffix.endswith("Color") else suffix
        files.append(f"{name}{suffix}.png")
        (folder / f"{name}{suffix}.png.oloimport").write_text(IMPORT[kind], encoding="utf-8", newline="\n")
        files.append(f"{name}{suffix}.png.oloimport")
    return files


_LIBRARY = Path(__file__).resolve().parents[2] / "Assets" / "Materials" / "Library"
IMPORT = {k: (_LIBRARY / f"PaintedSteel{k}.png.oloimport").read_text(encoding="utf-8") for k in ("Color", "Normal", "ORM")}


# --- files -----------------------------------------------------------------------------------------------------------
SHEETS = ("Outfit", "Head", "Gear", "Hair")
MOTION = "SkierMotion.bin"  # the clips, one buffer for every body in the folder


def write_body(folder: Path, body: str, k: int, level: dict, motion, colours: dict[str, dict]) -> list[str]:
    """One level of a body: its buffer, and one descriptor per colour that shares it.

    `colours` maps a colour's name ('' for the first) to {sheet: (colour file stem, relief file stem, factor)}."""
    import hashlib
    import json

    import build_skier as rig

    clips, animations = motion
    buffer = rig.Buffer()
    primitives, used = [], [s for s in SHEETS if s in level]
    for i, sheet in enumerate(used):
        part = level[sheet]
        order = np.argsort(-part["w"], axis=1)[:, :4]
        w = np.take_along_axis(part["w"], order, 1)
        w = np.round(w / w.sum(1, keepdims=True), 5)
        w[:, 0] += 1 - w.sum(1)
        order = np.where(w > 0, order, 0)
        uv = part["uv"] * [1, -1] + [0, 1]
        rows = lambda a: [tuple(float(v) for v in r) for r in a]  # noqa: E731
        attributes = {
            "POSITION": buffer.accessor(rows(part["p"]), "VEC3", bounds=True, target=34962),
            "NORMAL": buffer.accessor(rows(part["n"]), "VEC3", target=34962),
            "TEXCOORD_0": buffer.accessor(rows(uv), "VEC2", target=34962),
            "JOINTS_0": buffer.accessor([tuple(int(v) for v in r) for r in order], "VEC4", rig.SHORT, target=34962),
            "WEIGHTS_0": buffer.accessor(rows(w), "VEC4", target=34962),
        }
        indices = buffer.accessor([(int(v),) for v in part["t"].ravel()], "SCALAR", rig.SHORT, target=34963)
        primitives.append({"attributes": attributes, "indices": indices, "material": i})
    stem = f"{body}LOD{k}"
    (folder / f"{stem}.bin").write_bytes(buffer.payload)
    files = [f"{stem}.bin"]
    offset = len(clips.accessors)
    nodes = [{"name": n, "translation": [round(v, 6) for v in rig.bind_translation(rig.JOINTS, n)]} for n in rig.JOINTS]
    index = {n: i for i, n in enumerate(rig.JOINTS)}
    for i, (parent, _) in enumerate(rig.JOINTS.values()):
        if parent is not None:
            nodes[index[parent]].setdefault("children", []).append(i)
    nodes.append({"name": stem, "mesh": 0, "skin": 0})
    for colour, sheets in colours.items():
        images, textures, materials = [], [], []

        def picture(name):  # noqa: B023
            uri = {"uri": name + ".png"}
            if uri not in images:
                images.append(uri)
                textures.append({"source": len(images) - 1, "sampler": 0})
            return {"index": images.index(uri)}

        for sheet in used:
            color, relief, factor = sheets[sheet]
            packed = picture(relief + "ORM")
            materials.append({"name": sheet, "pbrMetallicRoughness": {"baseColorFactor": [*(round(float(v), 5) for v in factor), 1.0], "metallicFactor": 1.0, "roughnessFactor": 1.0,
                                                                       "baseColorTexture": picture(color + "Color"), "metallicRoughnessTexture": packed},
                              "normalTexture": picture(relief + "Normal"), "occlusionTexture": packed})
            if sheet == "Hair":  # its own material: the crowd casts no shadow for a cut-out one, so head and hair volume stay opaque
                materials[-1].update(alphaMode="MASK", alphaCutoff=CUTOFF)
        out = {
            "asset": {"version": "2.0", "generator": "KESTREL people (Tools/ArtPipeline/kestrel_people.py)"}, "scene": 0, "scenes": [{"nodes": [0, len(nodes) - 1]}],
            "nodes": nodes, "skins": [{"joints": list(range(len(rig.JOINTS))), "skeleton": 0, "inverseBindMatrices": 0}],
            "meshes": [{"name": stem, "primitives": [dict(p, indices=p["indices"] + offset, attributes={a: v + offset for a, v in p["attributes"].items()}) for p in primitives]}],
            "materials": materials, "samplers": [{"magFilter": 9729, "minFilter": 9987, "wrapS": 33071, "wrapT": 33071}], "textures": textures, "images": images,
            "buffers": [{"uri": MOTION, "byteLength": len(clips.payload)}, {"uri": f"{stem}.bin", "byteLength": len(buffer.payload)}],
            "bufferViews": clips.views + [dict(v, buffer=1) for v in buffer.views],
            "accessors": clips.accessors + [dict(a, bufferView=a["bufferView"] + len(clips.views)) for a in buffer.accessors], "animations": animations,
            # A new buffer also changes the descriptor, which keys the engine's cache of imported models.
            "extras": {"geometrySha256": hashlib.sha256(buffer.payload).hexdigest(), "motionSha256": hashlib.sha256(clips.payload).hexdigest()},
        }
        name = f"{body}{colour}LOD{k}.gltf"
        (folder / name).write_text(json.dumps(out, separators=(",", ":"), allow_nan=False) + "\n", encoding="utf-8", newline="\n")
        files.append(name)
    return files


def clips():
    """The skier's clips as a buffer, the same for every body."""
    import build_skier as rig

    # A clip may name its own rate of keys.
    made = [(c.name, c.seconds, c.cycle, lambda t, c=c: rig.skier_pose(rig.clip_style(c.name, t / c.seconds)), *([c.rate] if hasattr(c, "rate") else [])) for c in rig.CLIPS]
    return rig.motion_buffer(rig.JOINTS, made)
