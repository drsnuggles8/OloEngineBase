"""From draped garments to game meshes (#1748): decimation, unwrapping, packing, and baking fine meshes into maps.

The baker is its own few lines on numpy and Blender's BVH, not Cycles: every texel of the light mesh looks along its
normal for the fine mesh and brings back whatever the fine mesh carries there. That keeps the maps deterministic,
leaves the graphics card alone, and builds the tangent frame the way the engine's importer does.

Points are numpy arrays in the engine's space. Runs inside Blender (bpy).
"""

from __future__ import annotations

import heapq
import math
from dataclasses import dataclass

import bpy
import numpy as np
from mathutils.bvhtree import BVHTree

from kestrel_people_cloth import activate, edges_of, make, normals, read


# --- light meshes --------------------------------------------------------------------------------------------------
def decimate(points: np.ndarray, tris: np.ndarray, count: int, keep: np.ndarray | None = None):
    """Fewer triangles by edge collapse. `keep` (0..1 a point) marks where detail stays longest."""
    if len(tris) <= count:
        return points.copy(), tris.copy()
    obj = make("light", points, tris)
    m = obj.modifiers.new("light", "DECIMATE")
    m.ratio = count / len(tris)
    m.use_collapse_triangulate = True
    if keep is not None:
        group = obj.vertex_groups.new(name="keep")
        for i, v in enumerate(keep):
            group.add([i], float(1 - v), "REPLACE")
        m.vertex_group, m.vertex_group_factor = "keep", 1.0
    p, t = read(obj)
    bpy.data.objects.remove(obj)
    return without_slivers(p, t)


def without_slivers(p: np.ndarray, t: np.ndarray, thin: float = 0.0035, rounds: int = 4):
    """Turns the long edge of needle-thin triangles: they shade as dark slashes across the cloth."""
    tris = [list(q) for q in t.tolist()]

    def measure(q):
        """Height over the longest edge, and the normal."""
        a, b, c = p[q[0]], p[q[1]], p[q[2]]
        n = np.cross(b - a, c - a)
        twice = float(np.linalg.norm(n))
        long = max(float(np.linalg.norm(b - a)), float(np.linalg.norm(c - b)), float(np.linalg.norm(a - c)))
        return twice / max(long, 1e-9), n / max(twice, 1e-15)

    for _ in range(rounds):
        owner = {}
        for i, q in enumerate(tris):
            for k in range(3):
                owner[(q[k], q[(k + 1) % 3])] = i
        heights = [measure(q)[0] for q in tris]
        touched, turned = set(), 0
        for i in sorted((i for i, h in enumerate(heights) if h < thin), key=lambda i: heights[i]):
            q = tris[i]
            k = max(range(3), key=lambda k: float(np.linalg.norm(p[q[k]] - p[q[(k + 1) % 3]])))
            a, b, c = q[k], q[(k + 1) % 3], q[(k + 2) % 3]
            j = owner.get((b, a))
            if j is None or i in touched or j in touched or j == i:
                continue
            d = next(v for v in tris[j] if v not in (a, b))
            if (c, d) in owner or (d, c) in owner:
                continue
            first, second = [a, d, c], [d, b, c]
            (h1, n1), (h2, n2) = measure(first), measure(second)
            facing = measure(tris[j])[1]
            if min(h1, h2) > min(heights[i], heights[j]) and n1 @ facing > 0.2 and n2 @ facing > 0.2:
                tris[i], tris[j] = first, second
                touched |= {i, j}
                turned += 1
        if not turned:
            break
    return p, np.array(tris, int)


def boundary(tris: np.ndarray) -> np.ndarray:
    """Directed boundary edges (a, b), in the winding of their triangle."""
    e = np.concatenate([tris[:, [0, 1]], tris[:, [1, 2]], tris[:, [2, 0]]])
    key = {}
    for a, b in e.tolist():
        key[(a, b)] = key.get((a, b), 0) + 1
    return np.array([(a, b) for (a, b) in key if (b, a) not in key], int).reshape(-1, 2)


def compact(points, tris, *fields):
    """Only the points in use, and no triangle without area."""
    a, b, c = (points[tris[:, k]] for k in range(3))
    tris = tris[np.linalg.norm(np.cross(b - a, c - a), axis=1) > 1e-10]
    used = np.unique(tris)
    remap = -np.ones(len(points), int)
    remap[used] = np.arange(len(used))
    return (points[used], remap[tris], *(f[used] for f in fields))


# --- unwrapping ----------------------------------------------------------------------------------------------------
def _path(points, edges, cost, start, goals):
    near = [[] for _ in points]
    for (a, b), c in zip(edges.tolist(), cost.tolist()):
        near[a].append((b, c))
        near[b].append((a, c))
    best, back, heap = {start: 0.0}, {}, [(0.0, start)]
    while heap:
        d, v = heapq.heappop(heap)
        if v in goals:
            out = [v]
            while out[-1] in back:
                out.append(back[out[-1]])
            return out
        if d > best[v]:
            continue
        for o, c in near[v]:
            if d + c < best.get(o, 1e18):
                best[o], back[o] = d + c, v
                heapq.heappush(heap, (d + c, o))
    return []


def loops(tris) -> list[list[int]]:
    follow = {}
    for a, b in boundary(tris).tolist():
        follow.setdefault(a, []).append(b)
    out = []
    while follow:
        start = next(iter(follow))
        loop, v = [start], follow[start].pop()
        if not follow[start]:
            del follow[start]
        while v != start and v in follow:
            loop.append(v)
            nxt = follow[v].pop()
            if not follow[v]:
                del follow[v]
            v = nxt
        out.append(loop)
    return sorted(out, key=len, reverse=True)


def unwrap(points: np.ndarray, tris: np.ndarray, along: np.ndarray, cut_side=None) -> np.ndarray:
    """Per-corner coordinates in metres, (triangles, 3, 2), for one panel: V runs up `along` (a per-point height).

    A tube is cut open first, along its `cut_side` (a direction, engine space)."""
    obj = make("panel", points, tris)
    mesh = obj.data
    rings = loops(tris)
    if cut_side is not None and len(rings) >= 2:
        n = normals(points, tris)
        e = edges_of(tris)
        side = (n[e[:, 0]] + n[e[:, 1]]) / 2 @ (np.asarray(cut_side, float) / np.linalg.norm(cut_side))
        cost = np.linalg.norm(points[e[:, 0]] - points[e[:, 1]], axis=1) * (1 + 14 * (1 - side))
        start = max(rings[0], key=lambda v: n[v] @ np.asarray(cut_side, float))
        path = _path(points, e, cost, start, set(rings[1]))
        wanted = {tuple(sorted(p)) for p in zip(path, path[1:])}
        for edge in mesh.edges:
            if tuple(sorted(edge.vertices)) in wanted:
                edge.use_seam = True
    layer = mesh.uv_layers.new(name="UV")
    activate(obj)
    bpy.ops.object.mode_set(mode="EDIT")
    bpy.ops.mesh.select_all(action="SELECT")
    bpy.ops.uv.unwrap(method="ANGLE_BASED", fill_holes=True, margin=0.0)
    bpy.ops.object.mode_set(mode="OBJECT")
    layer = mesh.uv_layers["UV"]
    uv = np.empty(len(mesh.loops) * 2)
    layer.data.foreach_get("uv", uv)
    corner = np.empty(len(mesh.loops), int)
    mesh.loops.foreach_get("vertex_index", corner)
    uv, corner = uv.reshape(-1, 3, 2), corner.reshape(-1, 3)
    bpy.data.objects.remove(obj)
    # from_pydata keeps the winding but may start a triangle at another corner.
    roll = np.array([list(c).index(t[0]) for c, t in zip(corner.tolist(), tris.tolist())])
    uv = np.stack([uv[np.arange(len(uv)), (roll + k) % 3] for k in range(3)], 1)
    a3 = np.linalg.norm(np.cross(points[tris[:, 1]] - points[tris[:, 0]], points[tris[:, 2]] - points[tris[:, 0]]), axis=1).sum()
    d1, d2 = uv[:, 1] - uv[:, 0], uv[:, 2] - uv[:, 0]
    signed = d1[:, 0] * d2[:, 1] - d1[:, 1] * d2[:, 0]
    if signed.sum() < 0:
        uv = uv * [-1, 1]
    uv = uv * math.sqrt(a3 / max(np.abs(signed).sum(), 1e-12))
    # Turn the panel so that `along` grows with V: the direction of steepest climb over all its corners.
    x = uv.reshape(-1, 2) - uv.reshape(-1, 2).mean(0)
    h = along[tris].ravel() - along[tris].mean()
    g = np.linalg.lstsq(x, h, rcond=None)[0]
    turn = math.pi / 2 - math.atan2(g[1], g[0])
    c, s = math.cos(turn), math.sin(turn)
    uv = uv @ np.array([[c, s], [-s, c]])
    return uv - uv.reshape(-1, 2).min(0)


def pack(panels: list[np.ndarray], size: tuple[int, int], gap: int = 4, share: list[float] | None = None, cell: int = 2):
    """Fits panels (metres) into a rectangle of texels by their real outlines, turned by quarters where that helps.

    Returns texel coordinates and texels per metre. Largest first, each at the lowest free place; the scale is the
    largest that fits everything."""
    share = share or [1.0] * len(panels)
    wide, tall = size[0] // cell, size[1] // cell
    order = sorted(range(len(panels)), key=lambda i: -float(np.prod(panels[i].reshape(-1, 2).max(0))) * share[i] ** 2)

    def turned(uv, quarter):
        for _ in range(quarter):
            uv = np.stack([-uv[..., 1], uv[..., 0]], -1)
        return uv - uv.reshape(-1, 2).min(0)

    def mask(uv):
        """Cells a panel covers, with half the gap round it."""
        pad = gap / 2 / cell
        q = uv / cell + pad
        w, h = np.ceil(q.reshape(-1, 2).max(0) + pad).astype(int) + 1
        on = np.zeros((h, w), bool)
        for c in q:
            steps = int(np.ceil(np.abs(np.ptp(c, axis=0)).max() * 1.5)) + 1
            i, j = np.meshgrid(np.arange(steps + 1), np.arange(steps + 1))
            keep = i + j <= steps
            p = c[0] + (c[1] - c[0]) * (i[keep] / steps)[:, None] + (c[2] - c[0]) * (j[keep] / steps)[:, None]
            on[p[:, 1].astype(int), p[:, 0].astype(int)] = True
        r = int(np.ceil(pad))
        grown = on.copy()
        for dy in range(-r, r + 1):
            for dx in range(-r, r + 1):
                grown |= np.roll(on, (dy, dx), (0, 1))
        return grown

    def place(scale):
        taken = np.zeros((tall, wide))
        at = {}
        for i in order:
            best = None
            for quarter in range(4):
                uv = turned(panels[i] * share[i] * scale, quarter)
                m = mask(uv)
                h, w = m.shape
                if h > tall or w > wide:
                    continue
                hits = np.fft.irfft2(np.fft.rfft2(taken) * np.conj(np.fft.rfft2(m, (tall, wide))), (tall, wide))[: tall - h + 1, : wide - w + 1]
                free = hits < 0.5
                if not free.any():
                    continue
                y, x = np.nonzero(free)
                k = np.argmin((y + h) * 1.0 + 0.35 * (x + w))
                cost = float((y[k] + h) + 0.35 * (x[k] + w))
                if best is None or cost < best[0]:
                    best = (cost, quarter, x[k], y[k], m, uv)
            if best is None:
                return None
            _, quarter, x, y, m, uv = best
            taken[y : y + m.shape[0], x : x + m.shape[1]] += m
            at[i] = uv + (np.array([x, y]) + gap / 2 / cell) * cell
        return at

    area = sum(np.abs((p[:, 1, 0] - p[:, 0, 0]) * (p[:, 2, 1] - p[:, 0, 1]) - (p[:, 1, 1] - p[:, 0, 1]) * (p[:, 2, 0] - p[:, 0, 0])).sum() / 2 * s * s for p, s in zip(panels, share))
    high = math.sqrt(size[0] * size[1] / area)
    low, best = high * 0.35, None
    for _ in range(9):
        mid = (low + high) / 2
        found = place(mid)
        if found:
            low, best, scale = mid, found, mid
        else:
            high = mid
    if best is None:
        best, scale = place(low), low
    return [best[i] for i in range(len(panels))], scale


def reduce(level: dict, count: int) -> dict:
    """A lighter mesh made from a light one, keeping its place on the sheet."""
    p, t = level["p"], level["t"]
    if len(t) <= count:
        return dict(level)
    obj = make("level", p, t)
    mesh = obj.data
    corner = np.empty(len(mesh.loops), int)
    mesh.loops.foreach_get("vertex_index", corner)
    roll = np.array([list(c).index(k[0]) for c, k in zip(corner.reshape(-1, 3).tolist(), t.tolist())])
    layer = mesh.uv_layers.new(name="UV")
    uv = np.stack([level["uv"][np.arange(len(t)), (k - roll) % 3] for k in range(3)], 1)
    layer.data.foreach_set("uv", uv.astype(np.float32).ravel())
    group = {}
    for j in range(level["w"].shape[1]):
        if level["w"][:, j].max() > 0:
            group[j] = obj.vertex_groups.new(name=str(j))
            for i in np.nonzero(level["w"][:, j])[0].tolist():
                group[j].add([i], float(level["w"][i, j]), "REPLACE")
    m = obj.modifiers.new("light", "DECIMATE")
    m.ratio, m.use_collapse_triangulate = count / len(t), True
    e = obj.evaluated_get(bpy.context.evaluated_depsgraph_get()).to_mesh()
    q = np.empty(len(e.vertices) * 3)
    e.vertices.foreach_get("co", q)
    from kestrel_people_cloth import TO_BLENDER

    q = q.reshape(-1, 3) @ TO_BLENDER
    c = np.empty(len(e.loops), int)
    e.loops.foreach_get("vertex_index", c)
    u = np.empty(len(e.loops) * 2)
    e.uv_layers["UV"].data.foreach_get("uv", u)
    w = np.zeros((len(q), level["w"].shape[1]))
    index = {g.index: j for j, g in group.items()}
    for i, v in enumerate(e.vertices):
        for g in v.groups:
            w[i, index[g.group]] = g.weight
    w /= np.maximum(w.sum(1, keepdims=True), 1e-9)
    t, u = c.reshape(-1, 3), u.reshape(-1, 3, 2)
    bpy.data.objects.remove(obj)
    area = np.linalg.norm(np.cross(q[t[:, 1]] - q[t[:, 0]], q[t[:, 2]] - q[t[:, 0]]), axis=1) > 1e-10
    t, u = t[area], u[area]
    return {**level, "p": q, "t": t, "uv": u, "w": w, "n": normals(q, t)}


# --- a light mesh with maps ----------------------------------------------------------------------------------------
def split_corners(p, t, uv, w, n):
    """Vertices with one coordinate each: positions, uv, weights, normals and triangles. `n` is one a point or one a corner."""
    corners = n.ndim == 3
    key = [t.reshape(-1, 1), np.round(uv.reshape(-1, 2) * 65536).astype(int)]
    key = np.concatenate(key + ([np.round(n.reshape(-1, 3) * 400).astype(int)] if corners else []), 1)
    _, first, inverse = np.unique(key, axis=0, return_index=True, return_inverse=True)
    v = t.ravel()[first]
    return p[v], uv.reshape(-1, 2)[first], w[v], n.reshape(-1, 3)[first] if corners else n[v], inverse.reshape(-1, 3), v


def raster(uv: np.ndarray, t: np.ndarray, size: int):
    """Which triangle covers each texel, and where in it: (rows, cols) index and barycentric coordinates.

    V runs up from the bottom of the sheet here and in the tangent frame; picture rows run down."""
    owner = -np.ones((size, size), int)
    bary = np.zeros((size, size, 3))
    corner = (uv[t] * [1, -1] + [0, 1]) * size - 0.5
    for i, c in enumerate(corner):
        x0, y0 = np.floor(c.min(0)).astype(int)
        x1, y1 = np.ceil(c.max(0)).astype(int)
        x0, y0, x1, y1 = max(x0, 0), max(y0, 0), min(x1, size - 1), min(y1, size - 1)
        if x1 < x0 or y1 < y0:
            continue
        gx, gy = np.meshgrid(np.arange(x0, x1 + 1), np.arange(y0, y1 + 1))
        d = (c[1, 0] - c[0, 0]) * (c[2, 1] - c[0, 1]) - (c[2, 0] - c[0, 0]) * (c[1, 1] - c[0, 1])
        if abs(d) < 1e-12:
            continue
        b1 = ((gx - c[0, 0]) * (c[2, 1] - c[0, 1]) - (c[2, 0] - c[0, 0]) * (gy - c[0, 1])) / d
        b2 = ((c[1, 0] - c[0, 0]) * (gy - c[0, 1]) - (gx - c[0, 0]) * (c[1, 1] - c[0, 1])) / d
        b0 = 1 - b1 - b2
        inside = (b0 >= -1e-6) & (b1 >= -1e-6) & (b2 >= -1e-6)
        owner[gy[inside], gx[inside]] = i
        bary[gy[inside], gx[inside]] = np.stack([b0, b1, b2], -1)[inside]
    return owner, bary


@dataclass
class Texels:
    """What the painters see: one row per covered texel of a piece."""

    rows: np.ndarray
    cols: np.ndarray
    fit: np.ndarray  # on the light surface, fitting pose
    bind: np.ndarray  # the place on the fine mesh that was found for it, bind pose
    normal: np.ndarray  # the fine mesh's normal, fitting pose
    face: np.ndarray  # the light mesh's own normal
    tangent: np.ndarray
    bitangent: np.ndarray
    cloth: np.ndarray  # panel coordinates, metres
    fields: dict
    hollow: np.ndarray | None = None  # 1 open to the sky, 0 buried
    fold: np.ndarray | None = None  # 1 on a ridge, -1 in a hollow
    grid: tuple = ()
    scale: np.ndarray | None = None  # sheet widths a metre, per texel


def carry(points: np.ndarray, source: np.ndarray, tris: np.ndarray, *fields):
    """Per-point fields of a mesh, read at the nearest places to other points."""
    tree = BVHTree.FromPolygons(source.tolist(), tris.tolist())
    face, where = np.empty(len(points), int), np.empty((len(points), 3))
    for i, p in enumerate(points.tolist()):
        q, _, f, _ = tree.find_nearest(p)
        face[i], where[i] = f, q
    k = barycentric(where, source, tris[face])
    return [np.einsum("ij,ij...->i...", k, x[tris[face]]) for x in fields], face


def barycentric(where, points, tri):
    a, e1, e2 = points[tri[:, 0]], points[tri[:, 1]] - points[tri[:, 0]], points[tri[:, 2]] - points[tri[:, 0]]
    q = where - a
    d00, d01, d11 = (e1 * e1).sum(1), (e1 * e2).sum(1), (e2 * e2).sum(1)
    d20, d21 = (q * e1).sum(1), (q * e2).sum(1)
    den = np.maximum(d00 * d11 - d01 * d01, 1e-18)
    v, u = (d11 * d20 - d01 * d21) / den, (d00 * d21 - d01 * d20) / den
    k = np.clip(np.stack([1 - v - u, v, u], 1), 0, 1)
    return k / k.sum(1, keepdims=True)


def bake(light: dict, fine: tuple, reach: float, own: np.ndarray, size: int, to_bind) -> Texels:
    """Texels of a light mesh with a fine mesh's shape on them. `own` marks triangles that do not share another's place."""
    n = light["n"]
    p, uv, w, n, t, _ = split_corners(light["p"], light["t"], light["uv"], light["w"], n)
    mine = np.nonzero(own)[0]
    owner, bary = raster(uv, t[mine], size)
    owner = np.where(owner >= 0, mine[owner], -1)
    rows, cols = np.nonzero(owner >= 0)
    face, b = t[owner[rows, cols]], bary[rows, cols]
    at = lambda a: np.einsum("ij,ij...->i...", b, a[face])  # noqa: E731
    unit = lambda a: a / np.maximum(np.linalg.norm(a, axis=1, keepdims=True), 1e-12)  # noqa: E731
    pos, nor = at(p), unit(at(n))
    fp, ft = fine
    fn = normals(fp, ft)
    tree = BVHTree.FromPolygons(fp.tolist(), ft.tolist())
    hit = np.empty(len(pos), int)
    where = np.empty((len(pos), 3))
    starts, ends = pos + nor * reach, -nor
    for i, (s, d) in enumerate(zip(starts.tolist(), ends.tolist())):
        q, _, f, _ = tree.ray_cast(s, d, 2.2 * reach)
        if f is None or float(fn[ft[f]].sum(0) @ nor[i]) < 0.35:
            # Nothing there, or a fold seen edge-on: of the cloth close by, take what faces the same way.
            near = [(d + 0.05 * (1 - float(fn[ft[g]].mean(0) @ nor[i])), g, p) for p, _, g, d in tree.find_nearest_range(pos[i], 0.6 * reach)]
            if near:
                _, f, q = min(near, key=lambda k: k[0])
            else:
                q, _, f, _ = tree.find_nearest(pos[i])
        hit[i], where[i] = f, q
    tri = ft[hit]
    k = barycentric(where, fp, tri)
    lift = lambda x: np.einsum("ij,ij...->i...", k, x[tri])  # noqa: E731
    # The renderer takes its tangent from the triangle on screen, so the map is made for that frame.
    e1, e2 = p[t[:, 1]] - p[t[:, 0]], p[t[:, 2]] - p[t[:, 0]]
    d1, d2 = uv[t[:, 1]] - uv[t[:, 0]], uv[t[:, 2]] - uv[t[:, 0]]
    det = d1[:, 0] * d2[:, 1] - d2[:, 0] * d1[:, 1]
    tan = unit((e1 * d2[:, 1:2] - e2 * d1[:, 1:2]) * np.sign(det)[:, None])[owner[rows, cols]]
    tan = unit(tan - nor * (tan * nor).sum(1, keepdims=True))
    bit = np.cross(nor, tan) * np.sign(det)[owner[rows, cols]][:, None]
    texels = Texels(rows, cols, pos, to_bind(where, at(w)), unit(lift(fn)), nor, tan, bit,
                    np.einsum("ij,ijk->ik", b, light["cloth"][owner[rows, cols]]), {})
    texels.fields["surface"] = where
    texels.grid = (size, size)
    texels.scale = light["scale"][owner[rows, cols]]
    return texels


def openness(points: np.ndarray, normal: np.ndarray, trees: list, rays: int = 40, far: float = 0.35, seed: int = 7) -> np.ndarray:
    """How much of the sky over each point is free (cosine-weighted), for shading in folds and under brims."""
    rng = np.random.default_rng(seed)
    u, v = (np.arange(rays) + 0.5) / rays, (np.arange(rays) * 0.61803398875) % 1.0
    r, a = np.sqrt(u), 2 * math.pi * v
    local = np.stack([r * np.cos(a), r * np.sin(a), np.sqrt(1 - u)], 1)
    helper = np.where(np.abs(normal[:, :1]) < 0.9, [[1.0, 0, 0]], [[0, 1.0, 0]])
    tx = np.cross(normal, helper)
    tx /= np.linalg.norm(tx, axis=1, keepdims=True)
    ty = np.cross(normal, tx)
    spin = rng.random(len(points)) * 2 * math.pi
    out = np.zeros(len(points))
    for i in range(len(points)):
        c, s = math.cos(spin[i]), math.sin(spin[i])
        x, y = local[:, 0] * c - local[:, 1] * s, local[:, 0] * s + local[:, 1] * c
        dirs = x[:, None] * tx[i] + y[:, None] * ty[i] + local[:, 2:] * normal[i]
        start = (points[i] + normal[i] * 0.0025).tolist()
        free = 0.0
        for d in dirs.tolist():
            near = far
            for tree in trees:
                hit = tree.ray_cast(start, d, near)
                if hit[3] is not None:
                    near = hit[3]
            free += min(1.0, near / far) ** 0.6
        out[i] = free / rays
    return out


# --- images --------------------------------------------------------------------------------------------------------
def spread(image: np.ndarray, covered: np.ndarray, rounds: int = 12) -> np.ndarray:
    """Runs each panel's edge colours out into the gaps, so that filtering and mips never see the background."""
    image, covered = image.copy(), covered.copy()
    for _ in range(rounds):
        total, count = np.zeros_like(image), np.zeros(covered.shape)
        for dy, dx in ((0, 1), (0, -1), (1, 0), (-1, 0), (1, 1), (1, -1), (-1, 1), (-1, -1)):
            m = np.roll(covered, (dy, dx), (0, 1))
            total += np.roll(image, (dy, dx), (0, 1)) * m[..., None]
            count += m
        fill = ~covered & (count > 0)
        image[fill] = total[fill] / count[fill][:, None]
        covered |= fill
    image[~covered] = image[covered].mean(0) if covered.any() else 0.5
    return image


def halve(image: np.ndarray) -> np.ndarray:
    return (image[0::2, 0::2] + image[1::2, 0::2] + image[0::2, 1::2] + image[1::2, 1::2]) / 4


def on_grid(tx: Texels, values: np.ndarray) -> np.ndarray:
    out = np.zeros((*tx.grid, *values.shape[1:]))
    out[tx.rows, tx.cols] = values
    return out


def slope(tx: Texels, height: np.ndarray):
    """Slopes along U and V of a height (metres) painted on the texels, for the tangent frame."""
    size = tx.grid[0]
    h = np.full(tx.grid, np.nan)
    h[tx.rows, tx.cols] = height
    pixel = 1.0 / np.maximum(tx.scale * size, 1e-9)  # metres a texel

    def along(axis):
        ahead, behind = np.roll(h, -1, axis), np.roll(h, 1, axis)
        a, b = ahead - h, h - behind
        a, b = np.where(np.isnan(a), b, a), np.where(np.isnan(b), a, b)
        return np.nan_to_num((a + b) / 2)[tx.rows, tx.cols] / pixel

    return along(1), -along(0)


def shaded(tx: Texels, height: np.ndarray | None = None, bend: float | np.ndarray = 1.0) -> np.ndarray:
    """The tangent-space normal of each texel: the fine mesh's shape with a painted relief on top."""
    n = np.stack([(tx.normal * tx.tangent).sum(1), (tx.normal * tx.bitangent).sum(1), (tx.normal * tx.face).sum(1)], 1)
    n[:, 2] = np.maximum(n[:, 2], 0.15)
    x, y = n[:, 0] / n[:, 2] * bend, n[:, 1] / n[:, 2] * bend
    if height is not None:
        du, dv = slope(tx, height)
        x, y = x - du, y - dv
    # Where the fine cloth doubles back under itself its normal says nothing about the surface that is drawn: no relief
    # leans further than about 55 degrees, or it would go black in the light.
    steep = np.hypot(x, y)
    calm = np.minimum(1.0, 1.45 / np.maximum(steep, 1e-9))
    out = np.stack([x * calm, y * calm, np.ones_like(x)], 1)
    return out / np.linalg.norm(out, axis=1, keepdims=True)


def edge_distance(tx: Texels, reach: int = 18) -> np.ndarray:
    """Metres from each texel to the border of its panel, where the seams are; far inside it stays at the reach."""
    on = np.zeros(tx.grid, bool)
    on[tx.rows, tx.cols] = True
    far = np.zeros(tx.grid)
    inside = on.copy()
    for step in range(reach):
        far[inside] = step + 1
        diagonal = step % 2 == 1
        grown = inside.copy()
        for d, axis in ((1, 0), (-1, 0), (1, 1), (-1, 1)):
            grown &= np.roll(inside, d, axis)
        if diagonal:
            for a in (1, -1):
                for b in (1, -1):
                    grown &= np.roll(inside, (a, b), (0, 1))
        inside = grown
    return (far[tx.rows, tx.cols] - 0.5) / np.maximum(tx.scale * tx.grid[0], 1e-9)
