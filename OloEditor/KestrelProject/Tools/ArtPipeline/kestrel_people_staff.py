"""The people who work in the resort (#1748): what only they wear, and one recipe each. Runs inside Blender.

Staff share the skiers' body, rig, boots, gloves and workshop (kestrel_people_outfits.py). What tells them from a guest
at a glance is their own: one ochre wool that no guest wears, over a navy jumper, and the tool of their work. They are
mountain people at work, so nothing on them may look like a uniform of those years: no high peaked cap, no rows of brass.
"""

from __future__ import annotations

import math
from dataclasses import replace
from functools import partial

import numpy as np
from mathutils import geometry
from mathutils.bvhtree import BVHTree

import kestrel_people_body as people
import kestrel_people_outfits as outfits
import kestrel_people_paint as paint
import kestrel_people_wear as wear
from kestrel_people import CELLS, Figurine, Part, front_back, jacket_panels, legs, quarters
from kestrel_people_body import INDEX
from kestrel_people_outfits import armpits, both, collar_sides, crotch, draped, dress_head, dressed, gear, neck_axis
from kestrel_people_paint import Coat, creases, grain, noise, ridge, srgb, step
from kestrel_people_wear import Garment, outward, rigid, ripple, rings

CAP_LOW, CAP_TILT = -0.014, 9.0  # where a cap with a peak sits: its rim above the skull's axis point, and how far it leans back
BAG = (0.170, 0.145, 0.050)  # the ticket bag: wide, high, deep


# --- what they wear -----------------------------------------------------------------------------------------------------
def _cap_ring(s: wear.Skull, m: int, low: float = CAP_LOW) -> np.ndarray:
    full = 72
    ring = np.stack([wear._round(s.outline(h, full), 6) for h in (low, low + 0.014, low + 0.028)]).max(0)
    ring = ring * 0.4 + wear._round(ring, 40) * 0.6 + 0.0085
    return np.interp(2 * math.pi * np.arange(m) / m, 2 * math.pi * np.arange(full) / full, ring, period=2 * math.pi)


def soft_cap(model: wear.Model, seed: int = 3) -> dict[str, Garment]:
    """A working man's soft wool cap: a low band, a full round crown that slouches a little, a short peak covered with the same cloth."""
    s = wear.Skull(model, tilt=CAP_TILT)
    m = 40
    ring = _cap_ring(s, m)
    angle = 2 * math.pi * np.arange(m) / m
    ahead = np.sin(angle)
    high = s.top - CAP_LOW + 0.020
    rows = [(0.0070, -0.0048), (-0.0008, -0.0012), (0.0006, 0.0026), (0.0160, 0.0034), (0.0285, 0.0034), (0.0300, 0.0022), (0.0320, 0.0062), (0.0370, 0.0108), (0.0440, 0.0134),
            (0.0520, 0.0136), (0.0520 + 0.28 * (high - 0.052), 0.0112), (0.0520 + 0.52 * (high - 0.052), 0.0050), (0.0520 + 0.73 * (high - 0.052), -0.0060), (high - 0.0060, -0.0200), (high - 0.0020, -0.0360), (high, -0.0580)]
    grid = []
    for h, off in rows:
        k = wear.soft_step(0.030, high, h)
        grid.append(s.at(angle, CAP_LOW + h - 0.0060 * ahead * k, np.maximum(ring + off, 0.004)))
    grid = np.array(grid)
    p, f = rings(grid)
    p = np.concatenate([p, [grid[-1].mean(0) + s.up * 0.0005]])
    f += [[len(p) - 1, (len(rows) - 1) * m + j, (len(rows) - 1) * m + (j + 1) % m] for j in range(m)]
    soft = np.append(np.repeat([float(wear.soft_step(0.032, 0.050, h)) for h, _ in rows], m), 1.0)
    away = (p - s.centre) / np.linalg.norm(p - s.centre, axis=1, keepdims=True)
    p = p + away * (np.maximum(0.0042 * ripple(p, seed, 0.050) + 0.0018 * ripple(p, seed + 1, 0.026), -0.0035) * soft)[:, None]
    fields = {"to_left": np.append(np.tile(np.cos(angle), len(rows)), 0.0), "to_front": np.append(np.tile(np.sin(angle), len(rows)), 0.0), "rise": np.append(np.repeat([h for h, _ in rows], m), high), "reach": np.append(np.repeat([o for _, o in rows], m), -0.09)}
    cap = rigid(p, outward(p, f, s.centre + s.up * (CAP_LOW + 0.03)), "Head", fields)

    # The peak grows out from under the band, longest in the middle, and dips a little over the brow.
    n = 17
    a = np.linspace(-1.05, 1.05, n)
    rim = np.interp(a + math.pi / 2, angle, ring, period=2 * math.pi)
    long = 0.001 + 0.038 * np.cos(a / 1.05 * math.pi / 2).clip(0, 1) ** 0.60
    course = [(0.0, 0.0), (0.50, 0.0), (0.95, -0.0004), (1.0, -0.0022), (0.95, -0.0042), (0.0, -0.0048)]
    grid = np.array([s.at(a + math.pi / 2, CAP_LOW + 0.0060 + under - (0.30 * k + 0.10 * k * k) * long - 0.0060 * (1 - np.cos(a)), rim + 0.0010 + long * k) for k, under in course])
    p, f = rings(grid, around=False)
    k = np.repeat([c for c, _ in course], n)
    peak = rigid(p, outward(p, f), "Head", {"out": np.repeat(long[None], len(course), 0).ravel() * (1 - k), "along": np.tile(a, len(course))})
    return {"cap": cap, "peak": peak}


def _trunk(under: Garment):
    arm = under.weights[:, [INDEX[j] for j in wear.ARMS]].sum(1)
    t = under.tris[(arm[under.tris] < 0.35).all(1)]  # the sleeves hang beside the waist
    return BVHTree.FromPolygons(under.bind.tolist(), t.tolist()), t


def _worn(p, faces, under: Garment, tree, t, fields=None, rounds: int = 4) -> Garment:
    """A thing that lies on a garment and moves with the cloth below it."""
    near = np.array([t[tree.find_nearest(q)[2]] for q in p.tolist()])
    w = wear.smooth_field(under.weights[near].mean(1), wear.edges_of(Garment(p, faces, None, p).tris), rounds)
    return Garment(wear.skin(p, w, wear.FIT), faces, w, p, fields or {})


def bag_place(under: Garment, at=(0.955, 52.0), size=BAG):
    """Middle of the bag, the way along its width and the way out of the body. `at` is its height and how far it hangs round to
    the front, in degrees."""
    tree, _ = _trunk(under)
    a = math.radians(at[1])
    out = np.array([math.cos(a), 0.0, math.sin(a)])
    side = np.array([-math.sin(a), 0.0, math.cos(a)])
    # It rests on the outermost of the cloth behind it, not on one point of a fold.
    reach = []
    for u in (-0.35, 0.0, 0.35):
        for v in (-0.35, 0.0, 0.35):
            o = np.array([0, at[0], 0]) + side * size[0] * u + np.array([0, size[1] * v, 0])
            _, _, face, dist = tree.ray_cast((o + out * 0.6).tolist(), (-out).tolist(), 0.6)
            if face is not None:
                reach.append(0.6 - dist)
    return np.array([0, at[0], 0]) + out * (max(reach) + size[2] / 2 + 0.002), side, out


def shoulder_strap(under: Garment, wide: float = 0.030, top=(-0.121, 1.475, 0.0), hip=(0.150, 0.995, 0.100), turn: float = 34.0, off: float = 0.0058) -> Garment:
    """A strap across the chest and back, from the right shoulder to the bag before the left hip. Pulled tight, it spans the hollows.

    It lies in one plane through `top` and `hip`; `turn` swings that plane so it comes round the side at the bag's own height.
    Its two ends leave the cloth and go into the top corners of the bag."""
    tree, t = _trunk(under)
    top, hip = np.array(top), np.array(hip)
    along = (top - hip) / np.linalg.norm(top - hip)
    ahead = np.array([-math.sin(math.radians(turn)), 0.0, math.cos(math.radians(turn))])
    ahead -= along * (ahead @ along)
    ahead /= np.linalg.norm(ahead)
    across = np.cross(along, ahead)
    c = (top + hip) / 2
    m = 52  # as many stations as the lightest strap needs: thinned out afterwards, it gets slivers that shade as dark cuts
    a = 2 * math.pi * np.arange(m) / m
    ways = along * np.cos(a)[:, None] + ahead * np.sin(a)[:, None]
    at = lambda k: c + across * wide * k  # noqa: E731
    lies, tight = [], []
    for k in (-0.46, 0.46):
        r = np.full(m, np.nan)
        for i, d in enumerate(ways):
            _, _, face, dist = tree.ray_cast((at(k) + d * 0.7).tolist(), (-d).tolist(), 0.7)
            r[i] = 0.7 - dist if face is not None else np.nan
        x = np.arange(m)
        good = ~np.isnan(r)
        r = np.interp(x, x[good], r[good], period=m)
        flat = np.stack([np.cos(a) * r, np.sin(a) * r], 1)
        hull = flat[geometry.convex_hull_2d(flat.tolist())]
        far = r.copy()
        for i, w in enumerate(a):
            d = np.array([math.cos(w), math.sin(w)])
            for q, g in zip(hull, np.roll(hull, -1, 0)):
                e = g - q
                det = d[0] * -e[1] + d[1] * e[0]
                if abs(det) > 1e-9:
                    s_, u = (q[0] * -e[1] + q[1] * e[0]) / det, (d[0] * q[1] - d[1] * q[0]) / det
                    if s_ > 0 and -1e-6 <= u <= 1 + 1e-6:
                        far[i] = max(far[i], s_)
        lies.append(r)
        tight.append(far)
    slack = np.where(np.sin(a) > 0, 0.70, 0.15)  # the bag hangs forward: taut over the chest, lying on the back
    course = [r * (1 - slack) + far * slack for r, far in zip(lies, tight)]
    middle, twist = wear._round((course[0] + course[1]) / 2, 3), wear._round((course[1] - course[0]) / 2, 7)
    edge = [np.maximum(wear._round(np.maximum(middle + side * twist, r - 0.0010), 2), r - 0.0015) for side, r in zip((-1, 1), lies)]
    rows = [at(k) + ways * (edge[n] + off + 0.0024 * o)[:, None] for k, n, o in ((-0.5, 0, 0.0), (-0.46, 0, 1.0), (0.46, 1, 1.0), (0.5, 1, 0.0))]
    grid = np.array(rows)
    # Cut open below the bag: from its front corner up over the shoulder and down the back to its other one.
    bag, side, _ = bag_place(under)
    corners = [bag + side * s * (BAG[0] / 2 - 0.022) + [0, BAG[1] / 2 - 0.006, 0] for s in (1, -1)]
    line = grid.mean(0)
    ends = [min((i for i in range(m) if (i < m // 2) == first), key=lambda i: np.linalg.norm(line[i] - q)) for first, q in zip((True, False), corners)]
    path = np.array([*range(ends[0], -1, -1), *range(m - 1, ends[1] - 1, -1)])
    grid, line = grid[:, path], line[path]
    length = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(line, axis=0), axis=1))])
    for n, q, far in ((0, corners[0], length), (-1, corners[1], length[-1] - length)):
        grid = grid + (q - line[n]) * np.exp(-((far / 0.075) ** 2))[:, None]
    # The same width everywhere, square to the way it runs: the slanting plane alone would make it twice as wide at the side.
    line, over = grid.mean(0), grid[2] - grid[1]
    run = np.gradient(line, axis=0)
    run /= np.linalg.norm(run, axis=1, keepdims=True)
    over -= run * (over * run).sum(1, keepdims=True)
    over /= np.linalg.norm(over, axis=1, keepdims=True)
    low, face = (grid[0] + grid[3]) / 2, (grid[1] + grid[2]) / 2  # the edges lie a little lower than the face
    across = (-0.5, -0.44, 0.0, 0.44, 0.5)
    grid = np.array([(low if abs(k) == 0.5 else face) + over * wide * k for k in across])
    p, f = rings(grid, around=False)
    inner = wear.normals(p, Garment(p, f, None, p).tris)
    if (inner * (p - np.array([0, 1.2, 0.02]))).sum() < 0:
        f = [q[::-1] for q in f]
    g = _worn(p, f, under, tree, t, {"along": np.tile(length, 5), "side": np.repeat(across, len(path)) * wide}, rounds=3)
    whole = _worn(p, f, under, BVHTree.FromPolygons(under.bind.tolist(), under.tris.tolist()), under.tris, rounds=3)
    k = wear.soft_step(1.30, 1.38, p[:, 1])[:, None]  # on the shoulder it goes with all the cloth, further down never with the sleeve beside it
    w = g.weights * (1 - k) + whole.weights * k
    return Garment(wear.skin(p, w, wear.FIT), f, w, p, g.fields)


def laid_on(g: Garment, part: Part, gap: float = 0.0034, shoulder: float = 0.0060) -> Garment:
    """The same thing lifted clear of the light mesh of what it lies on, whose flat faces stand out of the cloth they were made from."""
    light = part.lights[0]
    points, high = g.points, g.bind[:, 1:2] > 1.37  # there cloth and strap bend differently when the arm is raised
    for _ in range(3):
        n = wear.normals(points, g.tris)
        points = np.where(high, wear.push_out(points, n, [(light["p"], light["t"])], shoulder), wear.push_out(points, n, [(light["p"], light["t"])], gap))
    return Garment(points, g.faces, g.weights, wear.to_bind(points, g.weights), g.fields)


def tucked_in(g: Garment, *parts: Part, deep: float = 0.0020, near: float = 0.010, far: float = 0.020) -> Garment:
    """A strap whose two edges go down into what it lies on, so that nobody sees the snow between them. Where it leaves the cloth, between `near` and `far`, they come out again.

    `parts` is everything it crosses. Over the shoulder it spans hollows but never leaves the cloth, so it is held there from further off."""
    lights = [part.lights[0] for part in parts]
    first = np.cumsum([0, *(len(light["p"]) for light in lights)])
    cloth = BVHTree.FromPolygons(np.concatenate([light["p"] for light in lights]).tolist(), np.concatenate([light["t"] + k for light, k in zip(lights, first)]).tolist())
    high = 0.015 * wear.soft_step(1.38, 1.42, g.bind[:, 1])
    points, side = g.points.copy(), np.abs(g.fields["side"])
    for i in np.flatnonzero(side > side.max() - 1e-6):
        at, normal, _, dist = cloth.find_nearest(points[i].tolist())
        if at is not None and dist < far + high[i]:
            points[i] += (np.array(at) - np.array(normal) * deep - points[i]) * (1 - wear.soft_step(near + high[i], far + high[i], dist))
    return Garment(points, g.faces, g.weights, wear.to_bind(points, g.weights), g.fields)


def closed(collar: Garment, part: Part, columns: int = 64, reach: float = 0.035) -> Garment:
    """A folded collar (wear.fold_collar) whose edge comes down onto the light mesh of the jacket everywhere. Beside the neck it can end above the
    jacket's neck opening, and one looks past it at the skin. At the throat its hidden layers stay behind: the part that stands round the neck
    behind the roll collar, the underside behind the fall. In another colour than what lies below, they show as scraps."""
    bind = collar.bind.reshape(-1, columns, 3).copy()
    for c in range(6):
        for end, back in ((c, 6), (columns - 1 - c, columns - 7)):
            bind[:4, end, [0, 2]] *= 1 - 0.13 * (1 - c / 6)
            bind[-2:, end] = bind[-2:, back] + (bind[-2:, end] - bind[-2:, back]) * 0.35
    bind = bind.reshape(-1, 3)
    collar = Garment(wear.skin(bind, collar.weights, wear.FIT), collar.faces, collar.weights, bind, collar.fields)
    light = part.lights[0]
    cloth = BVHTree.FromPolygons(light["p"].tolist(), light["t"].tolist())
    points = collar.points.reshape(-1, columns, 3).copy()
    move = np.zeros((columns, 3))
    for j, q in enumerate(points[-3]):
        at, normal, _, dist = cloth.find_nearest(q.tolist())
        if at is not None and dist < reach:
            move[j] = np.array(at) + np.array(normal) * 0.0040 - q
    for _ in range(2):
        wide = np.pad(move, ((1, 1), (0, 0)), mode="edge")
        move = (wide[:-2] + 2 * move + wide[2:]) / 4
    for row, much in ((-6, 0.12), (-5, 0.35), (-4, 0.70), (-3, 1.0), (-2, 1.0), (-1, 0.70)):  # the fall, its edge, and the underside that goes into the jacket
        points[row] += move * much
    points = points.reshape(-1, 3)
    return Garment(points, collar.faces, collar.weights, wear.to_bind(points, collar.weights), collar.fields)


def ticket_bag(under: Garment, size=BAG, at=(0.955, 52.0)) -> Garment:
    """A leather bag before the left hip, clear of the arm that hangs beside it."""
    c, side, out = bag_place(under, at, size)
    w, h, d = size
    up = np.array([0, 1.0, 0])
    m = 28
    t = 2 * math.pi * np.arange(m) / m + math.pi / m
    ring = np.stack([np.sign(np.cos(t)) * np.abs(np.cos(t)) ** 0.36 * w / 2, np.sign(np.sin(t)) * np.abs(np.sin(t)) ** np.where(np.sin(t) > 0, 0.30, 0.44) * h / 2], 1)
    course = [(-0.50, 0.93), (-0.40, 1.0), (0.10, 1.0), (0.36, 0.985), (0.50, 0.90)]
    grid = np.array([[c + side * x * k + up * y * k + out * d * z for x, y in ring] for z, k in course])
    p, f = rings(grid, ends=True)
    q = p - c
    return rigid(p, outward(p, f), {"Hips": 0.75, "Spine": 0.25}, {"bag_u": q @ side / w, "bag_v": q @ up / h, "bag_out": q @ out / d})


def moustache(model: wear.Model, marks: dict, wide: float = 0.043, thick: float = 0.0085) -> Garment:
    """A mountain man's moustache: full, over the whole lip, its ends hanging past the corners of the mouth."""
    r = model.rest
    head = r.quads[(r.group("Head") > 0.5)[r.quads].all(1)]
    tree = BVHTree.FromPolygons(r.bind.tolist(), wear.triangles(head).tolist())
    us, vs = np.linspace(-1, 1, 23), np.linspace(0, 1, 7)
    skin_ = np.zeros(len(us))
    grid = np.zeros((len(vs), len(us), 3))
    for j, u in enumerate(us):
        x, far = u * wide, abs(u)
        middle = marks["mouth"] + 0.0125 - 0.0275 * far**2.1
        half = (0.0098 - 0.0030 * far) * (1 - far**5) ** 0.5 + 0.0007
        for i, v in enumerate(vs):
            y = middle + half * (2 * v - 1)
            at, _, face, _ = tree.ray_cast([x, y, 0.4], [0, 0, -1.0], 0.5)
            z = at[2] if face is not None else (skin_[j] if i else marks["nose_z"] - 0.02)
            z = min(z, skin_[j] + 0.0016) if i else z
            skin_[j] = z
            lift = thick * (1 - (2 * v - 1) ** 2) ** 0.55 * (1 - 0.55 * far**2) * (1 - 0.22 * math.exp(-((u / 0.08) ** 2)))
            grid[i, j] = [x, y - 0.0020 * lift / thick, z + lift - 0.0008]
    grid[:, :, 2] = np.maximum(grid[:, :, 2], (np.roll(grid[:, :, 2], 1, 0) + np.roll(grid[:, :, 2], -1, 0)) / 2 - 0.0040)
    p, f = rings(grid, around=False)
    return rigid(p, outward(p, f, p.mean(0) - [0, 0, 0.05]), "Head", {"comb": np.tile(us * wide, len(vs)), "across": np.repeat(vs, len(us))})


def jumper_neck(model: wear.Model, under: Garment) -> Garment:
    """The jumper's roll collar and what of its shoulders shows inside the waistcoat's neck: it runs on below the cloth's edge."""
    roll = wear.roll_neck(model, low=1.446, high=1.518, out=0.006, lean=0.017)
    m = 60
    a = 2 * math.pi * np.arange(m) / m
    rim = under.bind[max((np.array(loop) for loop in wear._rims(under)), key=lambda loop: under.bind[loop, 1].mean())]
    turn = np.arctan2(rim[:, 2] - 0.006, rim[:, 0]) % (2 * math.pi)
    order = np.argsort(turn)
    far = wear._round(np.interp(a, turn[order], np.hypot(rim[:, 0], rim[:, 2] - 0.006)[order], period=2 * math.pi), 2)
    high = wear._round(np.interp(a, turn[order], rim[order, 1], period=2 * math.pi), 2)
    ring = lambda r, y: np.stack([np.cos(a) * r, y, 0.006 + np.sin(a) * r], 1)  # noqa: E731
    tree = BVHTree.FromPolygons(under.bind.tolist(), under.tris.tolist())
    out, below = wear.normals(under.bind, under.tris), []
    for q in ring(far + 0.014, high - 0.004).tolist():
        at, _, face, _ = tree.find_nearest(q)
        below.append(np.array(at) - out[under.tris[face]].mean(0) * 0.0085)
    foot = roll.bind.reshape(-1, m, 3).copy()
    # Where the cloth's edge lies close to the neck, the collar rises straight out of it and does not jut.
    narrow = 1 - wear._round(np.minimum(1, (far + 0.001) / np.hypot(foot[0][:, 0], foot[0][:, 2] - 0.006)), 12)
    for k, t in enumerate((0.0, 0.30, 0.55, 0.80, 0.94, 1.0, 1.0, 1.0)):
        foot[k][:, [0, 2]] = [0, 0.006] + (foot[k][:, [0, 2]] - [0, 0.006]) * (1 - narrow * (1 - t))[:, None]
    near = np.hypot(foot[0][:, 0], foot[0][:, 2] - 0.006)
    # The collar begins above the cloth's edge, never in a trough behind it: what is left of its height is shared out evenly.
    low, top = foot[0][:, 1].copy(), foot[..., 1].max(0)
    start = wear._round(np.maximum(low, high + 0.004), 10)
    foot[..., 1] = start + (foot[..., 1] - low) * (np.maximum(top, start + 0.030) - start) / (top - low)
    slope = [ring(far + (near - far) * t, (high - 0.0035) * (1 - t) + foot[0][:, 1] * t + 0.0030 * math.sin(math.pi * t)) for t in (0.0, 0.5)]
    grid = np.concatenate([[np.array(below), *slope], foot])
    p, f = rings(grid)
    faces = outward(p, f)
    r = model.rest
    n = wear.normals(p, Garment(p, faces, None, p).tris)
    skirt = np.arange(len(p)) < 4 * m
    p = np.where(skirt[:, None], wear.push_out(p, n, [(r.bind, r.tris)], 0.0045), p)
    close = np.array([under.tris[tree.find_nearest(q)[2]] for q in p[: 3 * m].tolist()])
    w = np.concatenate([under.weights[close].mean(1), roll.weights])
    share = np.repeat([0.0, 0.0, 0.5], m)[:, None]
    w[: 3 * m] = w[: 3 * m] * (1 - share) + np.tile(roll.weights[:m], (3, 1)) * share
    return Garment(wear.skin(p, w, wear.FIT), faces, w, p)


def easy(g: Garment, rounds: int = 30) -> Garment:
    """The same jacket, whose cloth follows the limbs little by little where two of them part.

    At the armpit: where one row of it goes with the chest and the next with the arm, it turns inside out behind a raised elbow and
    shows black teeth. At the hem behind: where one half goes with the left thigh and the other with the right, it tears into a step."""
    x, y, z = g.bind.T
    pit = np.exp(-((np.linalg.norm(np.stack([np.abs(x) - 0.165, (y - 1.300) * 0.8, z * 0.55], 1), axis=1) / 0.085) ** 4))
    seat = wear.soft_step(0.02, -0.03, z) * wear.soft_step(1.02, 0.96, y) * np.exp(-((x / 0.095) ** 4))
    e = wear.edges_of(g.tris)
    k = np.maximum(pit, seat)[:, None]
    w = g.weights * (1 - k) + wear.smooth_field(g.weights, e, rounds) * k
    k = seat[:, None]
    w = w * (1 - k) + wear.smooth_field(w, e, 3 * rounds) * k
    w /= w.sum(1, keepdims=True)
    return Garment(g.points, g.faces, w, wear.to_bind(g.points, w), g.fields)


def beside(*things: np.ndarray, near: float = 0.022, much: float = 0.5, over: float = 1.34):
    """Finer triangles under the arms and, above the height `over`, wherever one of these things lies on the cloth."""
    points = np.concatenate(things)

    def of(b):
        far = np.linalg.norm(b[:, None] - points[None], axis=2).min(1)
        return np.maximum(armpits(b), much * np.exp(-((far / near) ** 2)) * (b[:, 1] > over))

    return of


def armhole(g: Garment, at: float = 0.46) -> np.ndarray:
    """How far each point of a jacket lies inside the seam of the sleeve, in metres; less than nothing on the sleeve."""
    arm = g.weights[:, [INDEX[j] for j in wear.ARMS]].sum(1)
    e = wear.edges_of(g.tris)
    e = e[(arm[e[:, 0]] - at) * (arm[e[:, 1]] - at) < 0]
    k = (at - arm[e[:, 0]]) / (arm[e[:, 1]] - arm[e[:, 0]])
    cross = g.bind[e[:, 0]] + (g.bind[e[:, 1]] - g.bind[e[:, 0]]) * k[:, None]
    away = np.full(len(arm), np.inf)
    for side in (-1, 1):
        p = cross[side * cross[:, 0] > 0]
        c = p.mean(0)
        axes = np.linalg.svd(p - c, full_matrices=False)[2]
        q = (p - c) @ axes.T
        turn, n = np.arctan2(q[:, 1], q[:, 0]) % (2 * math.pi), 48
        t = 2 * math.pi * np.arange(n) / n
        order = np.argsort(turn)
        far, off = (wear._round(np.interp(t, turn[order], v[order], period=2 * math.pi), 4) for v in (np.hypot(q[:, 0], q[:, 1]), q[:, 2]))
        fine = 2 * math.pi * np.arange(480) / 480
        far, off = (np.interp(fine, t, v, period=2 * math.pi) for v in (far, off))
        seam = c + np.stack([np.cos(fine) * far, np.sin(fine) * far, off], 1) @ axes
        away = np.minimum(away, np.linalg.norm(g.bind[:, None] - seam[None], axis=2).min(1))
    return np.where(arm < at, away, -away)


# --- the patroller's load -----------------------------------------------------------------------------------------------
PACK = (0.290, 0.340, 0.125)  # a rucksack: wide, high, deep
PACK_MIDDLE = 1.200  # its height on the back
LOAD = {"Chest": 0.75, "Spine": 0.25}  # what a load on the back moves with


def _oval(m: int, square: float = 0.40) -> np.ndarray:
    """A rounded rectangle of width and height 1."""
    t = 2 * math.pi * np.arange(m) / m + math.pi / m
    return np.stack([np.sign(np.cos(t)) * np.abs(np.cos(t)) ** square, np.sign(np.sin(t)) * np.abs(np.sin(t)) ** square], 1) / 2


def pack_place(under: Garment, size=PACK, middle: float = PACK_MIDDLE) -> np.ndarray:
    """Middle of the side of a rucksack that lies on the back: a little inside the cloth, so that no snow shows between them."""
    tree, _ = _trunk(under)
    reach = []
    for u in (-0.3, 0.0, 0.3):
        for v in (-0.4, -0.2, 0.0, 0.2, 0.4):
            _, _, face, dist = tree.ray_cast([size[0] * u, middle + size[1] * v, -0.6], [0, 0, 1.0], 0.6)
            if face is not None:
                reach.append(dist - 0.6)
    return np.array([0.0, middle, min(reach) + 0.014])


def rucksack(under: Garment, size=PACK, seed: int = 4) -> Garment:
    """A canvas rucksack, full: wider below than above, its corners soft."""
    w, h, d = size
    c = pack_place(under, size)
    oval = _oval(40)
    course = [(0.0, 0.90), (0.10, 1.0), (0.45, 1.02), (0.74, 0.99), (0.91, 0.92), (1.0, 0.76), (1.05, 0.45)]
    grid = np.array([[c + [x * k * w * (1 - 0.22 * y), y * k * h, -d * z] for x, y in oval] for z, k in course])
    p, f = rings(grid, ends=True)
    f = outward(p, f)
    q = p - c
    out = wear.normals(p, Garment(p, f, None, p).tris)
    p = p + out * (0.0045 * ripple(p, seed, 0.070) + 0.0018 * ripple(p, seed + 1, 0.030))[:, None] * wear.soft_step(0.1, 0.4, -q[:, 2] / d)[:, None]
    return rigid(p, f, LOAD, {"pack_u": q[:, 0], "pack_v": q[:, 1], "pack_out": -q[:, 2] / d})


def blanket_roll(under: Garment, long: float = 0.350, thick: float = 0.051, seed: int = 6) -> Garment:
    """A wool blanket rolled up and strapped to the top of the rucksack."""
    c = pack_place(under) + [0, PACK[1] / 2 + thick * 0.72, -PACK[2] * 0.50]
    m = 20
    a = 2 * math.pi * np.arange(m) / m
    course = [(-0.500, 0.70), (-0.488, 0.93), (-0.455, 1.0), (-0.285, 1.02), (-0.250, 0.91), (-0.215, 1.02), (0.0, 1.0), (0.215, 1.02), (0.250, 0.91), (0.285, 1.02), (0.455, 1.0), (0.488, 0.93), (0.500, 0.70)]
    grid = np.array([[c + [long * x, thick * k * math.cos(b), thick * k * math.sin(b)] for b in a] for x, k in course])
    p, f = rings(grid, ends=True)
    q = p - c
    p = p + q * [0, 1, 1] * (0.045 * ripple(p, seed, 0.050))[:, None]
    return rigid(p, outward(p, f), LOAD, {"roll_x": q[:, 0], "roll_y": q[:, 1], "roll_z": q[:, 2]})


def rope_coil(under: Garment, wide: float = 0.098, high: float = 0.128, thick: float = 0.0195) -> Garment:
    """A coil of hemp rope on the back of the rucksack, hung from its lid."""
    c = pack_place(under) + [0, -0.016, -PACK[2] * 1.00 - thick * 0.62]
    n, m = 36, 12
    t, s = 2 * math.pi * np.arange(n) / n, 2 * math.pi * np.arange(m) / m
    grid = []
    for a in t:
        out = np.array([math.cos(a), math.sin(a) * (1 + 0.10 * (math.sin(a) < 0)), 0.0])
        size = thick * (1.0 - 0.30 * math.exp(-(((a - math.pi / 2) / 0.30) ** 2)))  # drawn together where it hangs
        # Where the rucksack rounds off, the rope hangs back towards it.
        at = c + out * [wide, high, 0] + [0, 0, 0.012 * abs(math.sin(a)) ** 3]
        grid.append([at + out * size * math.cos(b) + np.array([0, 0, 0.80 * size * math.sin(b)]) for b in s])
    p, f = rings(np.concatenate([np.array(grid), [grid[0]]]))
    k = len(p) - m  # the last ring is the first again: one closed skin
    f = [[i % k for i in q] for q in f]
    p = p[:k]
    fields = {"ring_x": np.repeat(np.cos(t), m), "ring_y": np.repeat(np.sin(t), m), "turn_x": np.tile(np.cos(s), n), "turn_y": np.tile(np.sin(s), n)}
    g = Garment(p, f, None, p)
    middle = np.repeat(np.array(grid).mean(1), m, 0)
    if (wear.normals(p, g.tris) * (p - middle)).sum() < 0:
        f = [q[::-1] for q in f]
    return rigid(p, f, LOAD, fields)


def pack_strap(under: Garment, wide: float = 0.034, off: float = 0.0052) -> Garment:
    """The left shoulder strap of the rucksack: over the shoulder, down the chest and back under the arm. The right one is its mirror image."""
    tree, t = _trunk(under)
    pack = pack_place(under)
    top, low = pack + [0.060, PACK[1] / 2 - 0.020, -0.010], pack + [PACK[0] / 2 - 0.018, -PACK[1] / 2 + 0.030, -0.030]
    way = np.array([top, [0.080, 1.452, -0.095], [0.098, 1.490, -0.045], [0.110, 1.490, 0.010], [0.114, 1.450, 0.070], [0.116, 1.380, 0.115], [0.124, 1.290, 0.140], [0.146, 1.205, 0.125], [0.172, 1.140, 0.070], [0.182, 1.105, 0.010], [0.176, 1.085, -0.040], [0.155, 1.075, -0.085], low])
    m = 44
    far = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(way, axis=0), axis=1))])
    line = np.stack([np.interp(np.linspace(0, far[-1], m), far, way[:, k]) for k in range(3)], 1)
    skin_ = wear.normals(under.bind, under.tris)
    out = np.zeros_like(line)
    for turn in range(6):
        for _ in range(3):
            line[1:-1] = (line[:-2] + 2 * line[1:-1] + line[2:]) / 4
        for i, q in enumerate(line):
            at, _, face, _ = tree.find_nearest(q.tolist())
            n = skin_[t[face]].mean(0)
            out[i] = n / np.linalg.norm(n)
            if 0 < i < m - 1:
                line[i] = np.array(at) + out[i] * off
        out = np.stack([wear._round(np.pad(out[:, k], 8, mode="edge"), 3)[8:-8] for k in range(3)], 1)
    # Both ends leave the cloth and go into the rucksack.
    length = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(line, axis=0), axis=1))])
    for n, q, gone in ((0, top, length), (-1, low, length[-1] - length)):
        line = line + (q - line[n]) * np.exp(-((gone / 0.030) ** 2))[:, None]
    run = np.gradient(line, axis=0)
    run /= np.linalg.norm(run, axis=1, keepdims=True)
    out -= run * (out * run).sum(1, keepdims=True)
    out /= np.linalg.norm(out, axis=1, keepdims=True)
    over = np.cross(run, out)
    across = (-0.5, -0.42, 0.0, 0.42, 0.5)
    grid = np.array([line + over * wide * k - out * (0.0026 if abs(k) == 0.5 else 0.0) for k in across])
    p, f = rings(grid, around=False)
    if (wear.normals(p, Garment(p, f, None, p).tris) * np.tile(out, (5, 1))).sum() < 0:
        f = [q[::-1] for q in f]
    g = _worn(p, f, under, tree, t, {"along": np.tile(length, 5), "side": np.repeat(across, m) * wide}, rounds=3)
    whole = _worn(p, f, under, BVHTree.FromPolygons(under.bind.tolist(), under.tris.tolist()), under.tris, rounds=3)
    k = wear.soft_step(1.30, 1.38, p[:, 1])[:, None]
    w = g.weights * (1 - k) + whole.weights * k
    fixed = np.zeros(w.shape[1])
    for joint, share in LOAD.items():
        fixed[INDEX[joint]] = share
    tied = np.tile(np.exp(-((np.minimum(length, length[-1] - length) / 0.045) ** 2)), 5)[:, None]
    w = w * (1 - tied) + fixed * tied
    return Garment(wear.skin(p, w, wear.FIT), f, w, p, g.fields)


def whistle(bits: wear.Bits, under: Garment, detail: int) -> None:
    """A steel whistle on a cord round the neck. Too small to see further away than the finest level."""
    if detail:
        return
    tree, _ = _trunk(under)

    def lies(x, y, off):
        at = tree.ray_cast([x, y, 0.5], [0, 0, -1.0], 0.6)[0]
        return np.array([x, y, at[2] + off])

    cord = [lies(x, y, 0.0050) for x, y in ((0.074, 1.452), (0.066, 1.428), (0.056, 1.400), (0.044, 1.365), (0.024, 1.310), (0.004, 1.262), (-0.004, 1.262), (-0.024, 1.310), (-0.044, 1.365), (-0.056, 1.400), (-0.066, 1.428), (-0.074, 1.452))]
    bits.rod(cord, 0.0024, CELLS["cord"], "Chest", sides=3)
    hang = lies(0.0, 1.240, 0.0095)
    bits.rod([hang + [0, 0.022, 0], hang + [0, 0.010, 0], hang + [0, -0.018, 0]], (0.0040, 0.0078, 0.0078), CELLS["steel"], "Chest", sides=6)


def ear_flap(model: wear.Model) -> Garment:
    """The left ear flap of a winter cap, sheepskin outside: from under the cap's rim down to the jaw."""
    tree = wear.Dome(model, tuck=True).tree
    ahead = wear._ahead(model)
    us, vs = np.linspace(-1, 1, 15), np.linspace(0, 1, 15)
    skin_ = np.zeros((len(vs), len(us)))
    y = np.repeat((1.670 - 0.122 * vs)[:, None], len(us), 1) + 0.010 * vs[:, None] * us[None] ** 2
    z = ahead + 0.002 + 0.010 * vs[:, None] + us[None] * (0.041 * (1 - 0.42 * vs**2.4))[:, None]
    for i in range(len(vs)):
        for j in range(len(us)):
            at = tree.ray_cast([0.3, y[i, j], z[i, j]], [-1.0, 0, 0], 0.3)[0]
            skin_[i, j] = at[0] if at is not None else 0.0
        if i:  # below the jaw the cloth hangs on: it does not follow the neck inwards
            skin_[i] = np.maximum(skin_[i], skin_[i - 1] - 0.0035)
    for _ in range(3):
        wide = np.pad(skin_, 1, mode="edge")
        skin_ = np.maximum(skin_, (wide[1:-1, :-2] + wide[1:-1, 2:] + wide[:-2, 1:-1] + wide[2:, 1:-1]) / 4)
    round_ = (1 - np.abs(us) ** 4)[None] * (1 - np.clip((vs - 0.55) / 0.45, 0, 1) ** 4)[:, None]
    off = 0.0100 * round_**0.5 * (0.45 + 0.55 * wear.soft_step(0.05, 0.22, vs))[:, None] - 0.0015
    p, f = rings(np.stack([skin_ + off, y, z], -1), around=False)
    p[:, 0] += 0.0011 * ripple(p, 14, 0.012) * (round_.ravel() > 0.2)
    if (wear.normals(p, Garment(p, f, None, p).tris)[:, 0]).sum() < 0:
        f = [q[::-1] for q in f]
    return rigid(p, f, "Head")


POUCH, POUCH_AT = (0.120, 0.125, 0.046), (0.985, 130.0)


def tools(bits: wear.Bits, under: Garment, detail: int) -> None:
    """What looks out of the pouch: a hammer's handle and a spanner."""
    if detail > 1:
        return
    c, side, out = bag_place(under, POUCH_AT, POUCH)
    joint, top = {"Hips": 0.75, "Spine": 0.25}, POUCH[1] / 2
    up = np.array([0, 1.0, 0])
    foot = c - side * 0.030 + up * (top - 0.020)
    bits.rod([foot, foot + up * 0.045 - side * 0.004, foot + up * 0.092 - side * 0.009], (0.0085, 0.0095, 0.0110), CELLS["honey"], joint, sides=6 - 2 * detail, slide=(0.30, 0.36))
    foot = c + side * 0.028 + up * (top - 0.020)
    bits.rod([foot, foot + up * 0.050 + side * 0.004], 0.0058, CELLS["steel"], joint, sides=4, flat=0.5)
    head = foot + up * 0.066 + side * 0.006
    jaw = np.radians(np.linspace(-222, 42, 8 - 2 * detail))  # an open spanner's head: three quarters of a ring
    bits.rod([head + side * 0.0135 * math.cos(a) + up * 0.0135 * math.sin(a) for a in jaw], 0.0052, CELLS["steel"], joint, sides=4)


# --- how it is painted ----------------------------------------------------------------------------------------------------
BRASS = srgb("#a9874a")


def waistcoat(tx, look, hem=0.880, cuff=0.885):
    """A waistcoat of thick milled wool over a ribbed jumper: dark braid round every edge, horn buttons, welted pockets."""
    c, b, f = tx.cloth, tx.bind, tx.fields
    x, y, z = b.T
    arm = f["arm"]
    front = (1 - step(0.3, 0.6, arm)) * step(-0.01, 0.015, f["bind_normal"][:, 2])
    even, apart = np.stack([np.abs(x), y, z], 1), step(0.085, 0.125, np.abs(x))  # one sheet for both sleeves, so the same creases where they meet
    # The jumper: rib knit on the sleeves and in the neck opening, a deeper cuff.
    u, _ = paint._round_the_body(tx)
    kh, kt, kr = paint.rib_knit(u, y, 0.0092, 0.0062, 5)
    turned = step(cuff + 0.066, cuff + 0.062, y) * step(0.5, 0.6, arm)
    ring = creases(even, 0.044, 31, (0.55, 1.5, 0.55), 2.2) * arm * (0.30 + 0.9 * ridge(y - 1.12, 0.09) + 0.6 * ridge(y - 1.34, 0.06) + 0.5 * ridge(y - 0.96, 0.05))
    kh = kh + 0.0021 * ring + 0.0022 * turned
    kt = kt * (1 + 0.10 * (ring - 0.2)) * (1 - 0.45 * ridge(y - cuff - 0.0655, 0.0022) * step(0.5, 0.6, arm)) * (1 + 0.05 * grain(even, 0.10, 6))
    knit = look["jumper"] * kt[:, None]
    # The waistcoat, and how far each texel lies inside its edges.
    h, tone, rough = paint.loden(c, 47)
    slant = creases(np.stack([x + 0.45 * y * np.sign(x), y, z], 1), 0.060, 35, (1.25, 0.60, 1.0), 2.3) * (1 - apart)
    slant += creases(np.stack([np.abs(x) + 0.45 * y, y, z], 1), 0.060, 35, (1.25, 0.60, 1.0), 2.3) * apart
    fold = slant * (0.18 + 0.5 * ridge(y - 1.09, 0.06) + 0.5 * ridge(y - 1.28, 0.09) * step(0.08, 0.15, np.abs(x)))
    h += 0.0020 * fold
    tone *= (1 + 0.09 * (fold - 0.2)) * (1 + 0.06 * grain(even, 0.13, 15))
    neck = np.where(front > 0.5, np.abs(x) - 0.066 * np.clip((y - 1.325) / 0.115, 0, 1) ** 0.85 - 0.004 * step(1.32, 1.33, y), 1.0)
    inside = np.minimum(f["armhole"], np.where(y > 1.322, neck, 1.0))
    on = step(-0.0008, 0.0008, inside)
    sh, st = paint.seam(np.where(front > 0.5, 1.0, x), y)
    h, tone = h + sh, tone * st
    lap = x + 0.011  # the left front laps over the right
    h += front * (0.0024 * step(-0.0012, 0.0012, lap) * step(0.055, 0.015, lap) - 0.0010 * ridge(lap, 0.0020)) * step(1.33, 1.32, y)
    shade = front * 0.60 * ridge(lap + 0.0014, 0.0024) * step(1.33, 1.32, y)
    # Braid: round the armholes, the neck opening, the hem, the lap and the pockets.
    pockets = []
    for s, cx, cy, wide in ((-1, 0.098, 1.030, 0.098), (1, 0.098, 1.030, 0.098), (1, 0.092, 1.232, 0.074)):
        pockets.append(np.maximum(np.abs(s * x - cx) - wide / 2, np.abs(y - cy + 0.10 * (s * x - cx)) - 0.0068))
    welt = np.minimum.reduce(pockets)
    braid = np.maximum.reduce([step(0.0105, 0.0092, inside), step(hem + 0.0145, hem + 0.0130, y), front * step(-0.0004, 0.0008, lap) * step(0.0100, 0.0088, lap) * step(1.33, 1.32, y), front * step(0.0008, -0.0008, welt)]) * on
    weave = 0.5 + 0.5 * np.sin(2 * np.pi * (x + y + z) / 0.0052)
    h += braid * (0.0011 + 0.0004 * weave)
    tone *= (1 - braid) + braid * (0.82 + 0.26 * weave)
    shade = shade + front * 0.55 * ridge(np.minimum.reduce([np.hypot(np.maximum(np.abs(sx * x - cx) - w / 2, 0), y - cy + 0.10 * (sx * x - cx) - 0.0085) for sx, cx, cy, w in ((-1, 0.098, 1.030, 0.098), (1, 0.098, 1.030, 0.098), (1, 0.092, 1.232, 0.074))]), 0.0022)
    # A pad of tickets looks out of the breast pocket.
    pad = np.maximum(np.abs(x - 0.100) - 0.0165, np.abs(y - 1.2490) - 0.0098)
    paper = front * step(0.0006, -0.0006, pad)
    vest = look["jacket"] * (1 - braid)[:, None] + look["braid"] * braid[:, None]
    vest = vest * tone[:, None] * (1 + 0.22 * ridge(y - hem, 0.012) - 0.10 * step(hem + 0.04, hem, y))[:, None]
    vest = vest * (1 - np.clip(shade, 0, 0.7))[:, None]
    vest = vest * (1 - paper)[:, None] + srgb("#d8cba8") * ((0.92 + 0.10 * noise(b, 0.004, 3) - 0.30 * ridge((y * 400) % 1 - 0.5, 0.18)) * paper)[:, None]
    h = h * (1 - paper) + 0.0012 * paper
    # The strap at the small of the back.
    back = (1 - front) * step(0.46, 0.40, arm)
    strap = np.maximum(np.abs(x) - 0.085, np.abs(y - 1.088) - 0.0105)
    h += back * 0.0016 * step(0.0008, -0.0008, strap)
    vest = vest * (1 - back * 0.45 * ridge(strap - 0.0014, 0.0020))[:, None]
    # Five horn buttons.
    for cy in (1.302, 1.219, 1.136, 1.053, 0.970):
        bh, bon, bt = paint.button(x, y, -0.0005, cy, 0.0112)
        bon = bon * front
        vest = vest * (1 - front * 0.55 * ridge(np.hypot(x + 0.0005, y - cy + 0.0018) - 0.0122, 0.0036) * (1 - bon))[:, None]
        horn = srgb("#4a3524") * (1 + 0.55 * noise(np.stack([x * 0.4, y], 1), 0.0035, 7))[:, None] * bt[:, None]
        vest = vest * (1 - bon)[:, None] + horn * bon[:, None]
        h, rough = h * (1 - bon) + bh * front + 0.0024 * bon, rough * (1 - bon) + 0.38 * bon
    # The waistcoat's edge stands on the knit and throws a line of shade.
    knit = knit * (1 - 0.62 * ridge(inside, 0.0042) * (1 - on))[:, None]
    return Coat(knit * (1 - on)[:, None] + vest * on[:, None], kr * (1 - on) + rough * on, kh * (1 - on) + (h + 0.0034) * on)


def cap_cloth(tx, look):
    """The cap: brushed wool, a stitched band, a leather strap over the peak between two horn buttons, darts in the crown."""
    f = tx.fields
    rise, turn = f["rise"], np.arctan2(f["to_front"], f["to_left"])
    h, tone, rough = paint.wool_felt(tx.bind, 63)
    tone = tone * (1 + 0.10 * grain(tx.bind, 0.025, 9))
    for at in (0.0045, 0.0255):
        row, dash = ridge(rise - at, 0.0009), step(0.2, 0.5, np.abs((turn * 0.098 / 0.0050) % 1 - 0.5) * 2)
        h, tone = h - 0.0003 * row, tone * (1 - 0.22 * row + 0.12 * row * dash)
    tone = tone * (1 - 0.35 * ridge(rise - 0.0305, 0.0016))
    fold = creases(tx.bind, 0.034, 73, (1.0, 1.0, 1.0), 2.2) * step(0.034, 0.050, rise)
    h, tone = h + 0.0016 * fold, tone * (1 + 0.10 * (fold - 0.3))
    ahead = (turn - math.pi / 2 + math.pi) % (2 * math.pi) - math.pi
    darts = sum(ridge(((turn - k * math.pi / 3 + math.pi) % (2 * math.pi) - math.pi) * np.clip(0.10 + np.minimum(f["reach"], 0), 0.01, 0.12), 0.0011) for k in range(6)) * step(0.040, 0.050, rise)
    h, tone = h - 0.0005 * np.clip(darts, 0, 1), tone * (1 - 0.30 * np.clip(darts, 0, 1))
    color = look["cap"] * tone[:, None]
    span = step(1.06, 1.02, np.abs(ahead))
    off = np.abs(rise - 0.0128 + 0.0015 * np.cos(ahead * 1.5))
    line = step(0.0040, 0.0032, off) * span
    color = color * (1 - 0.45 * ridge(off - 0.0044, 0.0014) * span)[:, None]
    leather, worn, _ = paint.leather(tx.bind, 81)
    color = color * (1 - line)[:, None] + look["leather"] * (worn * (1 + 0.25 * ridge(off - 0.0030, 0.0007)) * line)[:, None]
    h, rough = h * (1 - line) + (0.0014 + leather) * line, rough * (1 - line) + 0.55 * line
    for s_ in (-1, 1):
        bh, on, bt = paint.button((ahead - s_ * 1.05) * 0.098, rise, 0, 0.0128, 0.0058)
        color = color * (1 - on)[:, None] + srgb("#4a3524") * (bt * on)[:, None]
        h, rough = h * (1 - on) + bh + 0.0016 * on, rough * (1 - on) + 0.4 * on
    return Coat(color, rough, h)


def peak_cloth(tx, look):
    """The peak: the cap's cloth over board, rows of stitching that follow its edge."""
    out = tx.fields["out"]
    h, tone, rough = paint.wool_felt(tx.bind, 63)
    rows = sum(ridge(out - at, 0.0009) for at in (0.0035, 0.0095, 0.0155, 0.0215, 0.0275))
    tone = tone * (1 - 0.24 * np.clip(rows, 0, 1)) * (1 + 0.10 * grain(tx.bind, 0.02, 9)) * (1 + 0.25 * ridge(out, 0.0016))
    return Coat(look["cap"] * tone[:, None], rough, h - 0.0004 * np.clip(rows, 0, 1))


def strap_leather(tx, look):
    """Bridle leather, a row of stitches along each edge."""
    side, along = tx.fields["side"], tx.fields["along"]
    h, tone, rough = paint.leather(tx.bind, 81)
    row = ridge(np.abs(side) - 0.0112, 0.0010)
    dash = step(0.2, 0.5, np.abs((along / 0.0055) % 1 - 0.5) * 2)
    tone = tone * (1 + 0.18 * ridge(np.abs(side) - 0.0150, 0.0016)) * (1 - 0.25 * row)
    color = look["leather"] * tone[:, None] * (1 - (row * dash)[:, None] * 0.6) + srgb("#b59a6c") * (0.6 * row * dash)[:, None]
    return Coat(color, rough, h - 0.0004 * row + 0.0004 * row * dash)


def bag_leather(tx, look, size=BAG):
    """The bag: a flap over its upper two thirds held by a brass catch, stitched seams, corners rubbed pale."""
    f = tx.fields
    u, v, out = f["bag_u"] * size[0], f["bag_v"] * size[1], f["bag_out"]
    h, tone, rough = paint.leather(tx.bind, 91, 0.0050)
    front = step(0.28, 0.42, out)
    half = size[0] / 2
    low = -0.024 + 0.55 * np.maximum(np.abs(u) - 0.56 * half, 0)
    flap = np.maximum(low - v, np.abs(u) - half + 0.0020)
    h = h + front * 0.0022 * step(0.0010, -0.0010, flap)
    tone = tone * (1 - front * 0.55 * ridge(flap - 0.0016, 0.0024))
    for d in (flap + 0.0050, np.maximum(np.abs(u) - half + 0.0065, np.abs(v) - 0.0660)):
        row = front * ridge(d, 0.0010)
        dash = step(0.2, 0.5, np.abs(((u + v) / 0.0055) % 1 - 0.5) * 2)
        h, tone = h - 0.0004 * row, tone * (1 - 0.22 * row + 0.45 * row * dash)
    seam_ = ridge(np.abs(out) - 0.42, 0.030) * (1 - front)
    corner = np.clip(ridge(np.abs(u) - half + 0.0025, 0.008) * step(0.020, 0.062, np.abs(v)) + 0.7 * front * ridge(flap, 0.0045), 0, 1)
    tone = tone * (1 - 0.25 * seam_) * (1 + 0.40 * corner * (0.6 + 0.5 * grain(tx.bind, 0.010, 4))) * (1 + 0.10 * grain(tx.bind, 0.05, 6))
    color = look["leather"] * tone[:, None]
    plate = paint.box(u, v, 0, -0.026, 0.024, 0.030, 0.004)
    on = front * step(0.0006, -0.0006, plate)
    knob = ridge(np.hypot(u, v + 0.030), 0.0045)
    color = color * (1 - front * 0.45 * ridge(plate - 0.0018, 0.0024) * (1 - on))[:, None] * (1 - on)[:, None] + BRASS * (0.92 + 0.12 * grain(tx.bind, 0.006, 8))[:, None] * on[:, None]
    return Coat(color, rough * (1 - on) + 0.33 * on, h * (1 - on) + on * (0.0024 + 0.0022 * knob), 0.92 * on)


def whiskers(tx, look):
    """Combed out from the middle: strands that run down and outwards, grey ones among them."""
    u, v = tx.fields["comb"], tx.fields["across"]
    lie = np.stack([v * 0.0135 + 0.42 * np.abs(u) + 0.0012 * noise(tx.bind, 0.010, 3), np.abs(u) * 0.10], 1)
    strand = 0.7 * noise(lie, 0.0014, 21) + 0.3 * noise(lie, 0.0032, 22)
    grey = step(0.35, 0.8, noise(lie, 0.0019, 23))[:, None]
    color = look["hair"] * (0.80 + 0.42 * strand)[:, None] * (1 - 0.6 * grey) + srgb("#a39c92") * 0.6 * grey
    return Coat(np.maximum(color * (1 - 0.35 * step(0.25, 0.0, v))[:, None], 0.003), 0.80 + 0.06 * strand, 0.00045 * strand)


def tinted(coat: Coat, was, now, where) -> Coat:
    """The same cloth in another colour where `where` is 1."""
    k = np.clip(where, 0, 1)[:, None]
    return Coat(coat.color * (1 - k) + coat.color / np.maximum(was, 1e-4) * now * k, coat.rough, coat.height, coat.metal)


def patrol_jacket(tx, look, hem=0.850, waist=1.060, cuff=0.885):
    """A belted jacket of milled wool, its yoke and cuffs in the navy that all staff wear."""
    x, y, _ = tx.bind.T
    arm = tx.fields["arm"]
    front = (1 - step(0.3, 0.6, arm)) * step(-0.01, 0.015, tx.fields["bind_normal"][:, 2])
    point = np.minimum(np.where(front > 0.5, 1.330 + 0.55 * np.abs(np.abs(x) - 0.075), 1.300 + 0.42 * np.abs(x)), 1.372)
    navy = step(-0.0010, 0.0006, y - point) * step(-0.0008, 0.0008, tx.fields["armhole"])
    navy = np.maximum(navy, step(cuff + 0.0445, cuff + 0.0425, y) * step(0.5, 0.6, arm))
    return tinted(paint.wool_jacket(tx, look, hem=hem, waist=waist, cuff=cuff), look["jacket"], look["yoke"], navy)


def work_jacket(tx, look, hem=0.840, waist=1.060, cuff=0.885):
    """A long belted jacket of milled wool: thick leather over the shoulders, where the roller's bar and ropes pull, leather patches on the elbows, navy cuffs."""
    x, y, _ = tx.bind.T
    arm, away = tx.fields["arm"], tx.fields["bind_normal"][:, 2]
    front = (1 - step(0.3, 0.6, arm)) * step(-0.01, 0.015, away)
    coat = paint.wool_jacket(tx, look, hem=hem, waist=waist, cuff=cuff)
    coat = tinted(coat, look["jacket"], look["cuff"], step(cuff + 0.0445, cuff + 0.0425, y) * step(0.5, 0.6, arm))
    point = np.minimum(np.where(front > 0.5, 1.330 + 0.55 * np.abs(np.abs(x) - 0.075), 1.300 + 0.42 * np.abs(x)), 1.372)
    inside = np.minimum(y - point, tx.fields["armhole"])  # metres within the yoke's edge
    elbow = np.where(arm > 0.5, 0.050 * (1 - np.hypot((y - 1.118) / 0.058, np.maximum(away + 0.45, 0) / 0.40)), -1.0)
    inside = np.maximum(inside, elbow)
    on = step(-0.0008, 0.0008, inside)
    hide, tone, dull = paint.leather(tx.bind, 95, 0.0060)
    row = ridge(inside - 0.0060, 0.0011)
    fold = creases(tx.bind, 0.040, 97, (1.0, 1.0, 1.0), 2.6)
    tone = tone * (1 - 0.30 * row) * (1 + 0.16 * ridge(inside - 0.0010, 0.0022)) * (1 + 0.14 * (fold - 0.3)) * (1 + 0.12 * grain(tx.bind, 0.05, 6))
    color = coat.color * (1 - 0.50 * ridge(inside + 0.0018, 0.0026) * (1 - on))[:, None]
    return Coat(color * (1 - on)[:, None] + look["leather"] * (tone * on)[:, None], coat.rough * (1 - on) + np.minimum(dull + 0.24, 0.90) * on, coat.height * (1 - on) + (0.0020 + 1.6 * hide + 0.0014 * fold - 0.0005 * row) * on)


def sheepskin(tx, look):
    """Short curled fleece."""
    p = tx.bind
    curl = 0.6 * noise(p, 0.0042, 101) + 0.4 * noise(p, 0.0080, 102)
    tone = 0.80 + 0.30 * step(-0.6, 0.6, curl) + 0.08 * grain(p, 0.02, 103)
    return Coat(look["fleece"] * tone[:, None], np.full(len(p), 0.97), 0.0016 * curl)


def combed_hair(tx, look):
    """Hair combed back, in locks one can tell apart from some metres away: smooth and even, brown hair reads as a knitted cap."""
    coat = paint.hair_piece(tx, look)
    d = tx.bind - np.array([0, 1.655, -0.006])
    high, across = np.arctan2(d[:, 1], np.hypot(d[:, 0], d[:, 2])), np.arctan2(d[:, 2], d[:, 0])
    lie = np.stack([across * 0.085 + 0.0060 * noise(tx.bind, 0.040, 5), high * 0.0050], 1)
    lock = 0.55 * noise(lie, 0.0070, 41) + 0.45 * noise(lie, 0.0042, 42)
    tone = 1 + 0.34 * lock + 0.30 * step(0.35, 0.80, lock) - 0.30 * step(-0.30, -0.75, lock)
    return Coat(np.maximum(coat.color * tone[:, None], 0.003), coat.rough, coat.height + 0.0011 * lock)


def lesson_jacket(tx, look, hem=0.900, waist=1.10, cuff=0.885):
    """A short jacket of milled wool with a broad navy hoop round chest and sleeves, a thin one above it, navy cuffs and pocket flaps:
    a class finds its instructor by it from the other end of the slope."""
    x, y, _ = tx.bind.T
    arm = tx.fields["arm"]
    front = (1 - step(0.3, 0.6, arm)) * step(-0.01, 0.015, tx.fields["bind_normal"][:, 2])
    y_ = y + 0.0012 * noise(tx.bind, 0.012, 77)
    hoop = np.maximum(step(1.226, 1.2275, y_) * step(1.2885, 1.287, y_), step(1.301, 1.3025, y_) * step(1.3135, 1.312, y_))
    navy = np.maximum(hoop, step(cuff + 0.0445, cuff + 0.0425, y) * step(0.5, 0.6, arm))
    flap = np.maximum(np.abs(np.abs(x) - 0.090) - 0.055, np.maximum(y - 1.005, 0.962 - y - 0.10 * np.abs(np.abs(x) - 0.090)))
    navy = np.maximum(navy, front * step(0.0006, -0.0006, flap))
    return tinted(paint.wool_jacket(tx, look, hem=hem, waist=waist, cuff=cuff, belted=False), look["jacket"], look["hoop"], navy)


def belt_leather(tx, look, wide=0.034):
    """A plain leather belt, a stitched line along each edge."""
    h, tone, rough = paint.leather(tx.bind, 83)
    e = tx.fields["edge"]
    tone = tone * (1 - 0.30 * ridge(e - 0.0055, 0.0012)) * (1 + 0.20 * ridge(e, 0.0022))
    return Coat(look["leather"] * tone[:, None], rough, h - 0.0004 * ridge(e - 0.0055, 0.0012))


def _leather_on(color, rough, h, look, off, half, tx, seed=85):
    """A leather strap over what is painted already: `off` is the distance from its middle line."""
    on = step(half + 0.0005, half - 0.0005, np.abs(off))
    lh, lt, lr = paint.leather(tx.bind, seed)
    lt = lt * (1 - 0.30 * ridge(np.abs(off) - half + 0.0028, 0.0009))
    color = color * (1 - 0.50 * ridge(np.abs(off) - half - 0.0014, 0.0022) * (1 - on))[:, None]
    return color * (1 - on)[:, None] + look["leather"] * (lt * on)[:, None], rough * (1 - on) + lr * on, h * (1 - on) + (0.0020 + lh) * on


def pack_canvas(tx, look, size=PACK):
    """Heavy canvas with a leather bottom: a lid bound in leather, held by two straps with steel buckles."""
    f = tx.fields
    u, v, out = f["pack_u"], f["pack_v"], f["pack_out"]
    c = tx.cloth
    weave = np.sin(2 * np.pi * c[:, 0] / 0.0050) * np.sin(2 * np.pi * c[:, 1] / 0.0050)
    slub = noise(np.stack([c[:, 0] / 3.0, c[:, 1] / 0.5], 1), 0.008, 5)
    fold = creases(tx.bind, 0.050, 33, (1.0, 1.0, 1.0), 2.4)
    h = 0.00016 * weave + 0.0017 * fold
    tone = 1 + 0.07 * weave + 0.07 * slub + 0.12 * (fold - 0.3) + 0.14 * grain(tx.bind, 0.06, 7)
    rough = np.full(len(u), 0.90)
    behind = step(0.35, 0.55, out)  # what looks away from the back
    lid = -0.030 + 0.014 * np.cos(np.clip(u / (size[0] / 2), -1, 1) * math.pi / 2) * -1 + 0.030 * (1 - behind)
    over = v - lid
    h += 0.0022 * step(-0.0010, 0.0010, over)
    tone = tone * (1 - 0.55 * ridge(over + 0.0020, 0.0028)) * (1 + 0.05 * step(-0.0010, 0.0010, over))
    color = look["canvas"] * tone[:, None]
    bound = step(-0.0004, 0.0006, over) * step(0.0105, 0.0095, over)
    hide, worn, dull = paint.leather(tx.bind, 87)
    foot = step(-size[1] / 2 + 0.056, -size[1] / 2 + 0.054, v)
    row = ridge(v + size[1] / 2 - 0.050, 0.0010) + ridge(over - 0.0075, 0.0008)
    on = np.maximum(bound, foot)
    color = color * (1 - 0.35 * ridge(v + size[1] / 2 - 0.058, 0.0025) * (1 - foot))[:, None] * (1 - on)[:, None] + look["leather"] * (worn * (1 - 0.30 * row) * on)[:, None]
    rough, h = rough * (1 - on) + dull * on, h * (1 - on) + (0.0018 + hide) * on
    metal = np.zeros(len(u))
    for s_ in (-1, 1):  # down from the lid, through a buckle
        near = behind * step(-0.118, -0.114, v) * step(0.085, 0.080, v)
        c2, r2, h2 = _leather_on(color, rough, h, look, u - s_ * 0.050, 0.0085, tx)
        color, rough, h = color * (1 - near)[:, None] + c2 * near[:, None], rough * (1 - near) + r2 * near, h * (1 - near) + h2 * near
        ring = paint.box(u, v, s_ * 0.050, -0.066, 0.025, 0.021, 0.004)
        steel = behind * ridge(ring + 0.0016, 0.0018)
        color = color * (1 - steel)[:, None] + srgb("#9a9c9c") * steel[:, None]
        rough, h, metal = rough * (1 - steel) + 0.35 * steel, h + 0.0022 * steel, np.maximum(metal, 0.9 * steel)
    return Coat(color, rough, h, metal)


def blanket(tx, look):
    """A grey wool blanket, two woven stripes near each end, held by two leather straps; its ends show how it is rolled."""
    f = tx.fields
    x, y, z = f["roll_x"], f["roll_y"], f["roll_z"]
    h, tone, rough = paint.wool_felt(tx.bind, 71)
    r, a = np.hypot(y, z), np.arctan2(z, y)
    end = step(0.166, 0.170, np.abs(x))
    turns = np.abs(((r / 0.0100 - a / (2 * math.pi)) % 1) - 0.5) * 2
    tone = tone * (1 - 0.55 * end * step(0.70, 0.98, turns)) * (1 - 0.40 * (1 - end) * ridge(a - 2.3, 0.05))  # the loose edge along its length
    h = h - 0.0016 * end * step(0.65, 0.98, turns)
    stripe = (1 - end) * np.clip(step(0.0085, 0.0075, np.abs(np.abs(x) - 0.133)) + step(0.0035, 0.0027, np.abs(np.abs(x) - 0.116)), 0, 1)
    color = (look["blanket"] * (1 - stripe)[:, None] + look["stripe"] * stripe[:, None]) * tone[:, None]
    return Coat(*_leather_on(color, rough, h, look, np.abs(x) - 0.0875, 0.0095, tx))


def hemp(tx, look, turns=11, lay=0.021):
    """Rope lying side by side in a coil: each one three strands, laid round each other. A leather loop holds the coil at its top."""
    f = tx.fields
    ring, turn = np.arctan2(f["ring_y"], f["ring_x"]), np.arctan2(f["turn_y"], f["turn_x"])
    k = turn / (2 * math.pi) * turns + 1.0 * ring / (2 * math.pi) + 0.16 * noise(tx.bind, 0.050, 5)
    side = ((k % 1) - 0.5) * 2
    rope = np.sqrt(np.maximum(1 - (side * 1.02) ** 2, 0))
    along = ring * 0.113
    strand = np.abs(np.sin(np.pi * (along / lay + 0.55 * side + 0.37 * np.floor(k))))
    fibre = noise(np.stack([along * 0.4 + side * 0.004, side * 0.010 + np.floor(k), along * 0], 1), 0.0022, 9)
    tone = (0.45 + 0.55 * rope) * (0.66 + 0.36 * strand) * (1 + 0.10 * fibre) * (1 + 0.10 * grain(tx.bind, 0.05, 4))
    h = 0.0026 * rope + 0.0009 * strand * rope
    top = (ring - math.pi / 2 + math.pi) % (2 * math.pi) - math.pi
    return Coat(*_leather_on(look["rope"] * tone[:, None], np.full(len(k), 0.93), h, look, top * 0.105, 0.0130, tx))


def pack_leather(tx, look):
    """A rucksack's strap: broad leather, a felt edge showing, a buckle where it is shortened."""
    side, along = tx.fields["side"], tx.fields["along"]
    h, tone, rough = paint.leather(tx.bind, 89)
    row = ridge(np.abs(side) - 0.0120, 0.0010)
    dash = step(0.2, 0.5, np.abs((along / 0.0055) % 1 - 0.5) * 2)
    tone = tone * (1 + 0.20 * ridge(np.abs(side) - 0.0165, 0.0016)) * (1 - 0.25 * row)
    color = look["leather"] * tone[:, None] * (1 - (row * dash)[:, None] * 0.6) + srgb("#b59a6c") * (0.6 * row * dash)[:, None]
    ring = np.maximum(np.abs(side) - 0.0150, np.abs(along - 0.430) - 0.0130)
    steel = ridge(ring + 0.0016, 0.0018)
    color = color * (1 - 0.45 * ridge(ring - 0.0016, 0.0020) * (1 - steel))[:, None] * (1 - steel)[:, None] + srgb("#9a9c9c") * steel[:, None]
    holes = sum(ridge(np.hypot(side, along - 0.430 - 0.026 - 0.020 * k), 0.0016) for k in range(3))
    return Coat(color * (1 - 0.7 * np.clip(holes, 0, 1))[:, None], np.minimum(rough + 0.20, 0.90) * (1 - steel) + 0.35 * steel, h - 0.0004 * row + 0.0020 * steel, 0.9 * steel)


# --- who they are -----------------------------------------------------------------------------------------------------------
ATTENDANT = {
    # name: waistcoat, its braid, jumper, cap, leather, trousers
    "": ("#b9832c", "#33261d", "#27344d", "#26314a", "#5e3a20", "#37342f"),
}


def attendant() -> Figurine:
    """The man at the lift: near sixty, broad, a full moustache; ochre waistcoat, navy jumper, soft cap, a ticket bag across his chest."""
    man = people.Person("Attendant", 1.0, age=0.62, muscle=0.58, weight=0.68, stature=1.725,
                        head_scale=1.02, face=(("head/head-round", 0.50), ("nose/nose-volume-incr", 0.55), ("nose/nose-point-width-incr", 0.45), ("nose/nose-scale-depth-incr", 0.12), ("chin/chin-width-incr", 0.30),
                                               *both("cheek/#-cheek-volume-incr", 0.40), *both("eyes/#-eye-bag-incr", 0.10), *outfits.BONES, *outfits.SMILE),
                        skin="middleage_caucasian_male/middleage_lightskinned_male_diffuse.png")
    base = dict(eyes=srgb("#5a6a64"), hair=srgb("#7b6e66"), stubble=0.22, lash=0.40, lines=0.75, tan_line=0.05, cold=1.15, skin_tint=np.array([0.73, 0.57, 0.45]), brow_lift=-0.0022, brow_arch=0.0030, brow_width=0.0066)
    f = dressed("Attendant", man, base, ATTENDANT, ("jacket", "braid", "jumper", "cap", "leather", "trousers"))
    for look in f.looks.values():
        look["sweater"] = look["jumper"]
    m = f.model
    tr = draped(wear.trousers, m, [(0.10, 0.004), (0.24, 0.012), (0.34, 0.028), (0.55, 0.034), (0.75, 0.038), (0.92, 0.028), (1.02, 0.014), (1.10, 0.008)], [(0.24, 1), (0.40, 0.8), (0.55, 0.9), (0.70, 0.6), (0.85, 0.4), (1.0, 0.1)], bend=1.1)
    f.say("trousers draped")
    ja = draped(wear.jacket, m, [(0.86, 0.026), (0.95, 0.027), (1.02, 0.025), (1.09, 0.025), (1.18, 0.029), (1.32, 0.027), (1.42, 0.016), (1.48, 0.011)], [(0.87, 0.009), (0.90, 0.012), (0.93, 0.021), (1.12, 0.024), (1.35, 0.023), (1.42, 0.017)],
                [(0.88, 0.03), (1.0, 0.05), (1.2, 0.06), (1.4, 0.03)], 0.10, hem=0.880, waist=None, hem_hold=0.5, bend=2.0, under=[(tr.points, tr.tris)])
    ja = replace(ja, fields={**ja.fields, "armhole": armhole(ja)})
    f.say("waistcoat and jumper draped")
    folds = dict(bend=1.20, fold=0.18, seams=0.022, crisp=72.0)  # the hem folds by 72 to 80 degrees here: smoothed over, it shades black. From 66 on the elbows break into facets
    strap = shoulder_strap(ja)
    lies = lambda b: np.maximum(armpits(b), 0.55 * np.exp(-((np.linalg.norm(b[:, None] - strap.bind[None], axis=2).min(1) / 0.022) ** 2)) * (b[:, 1] > 1.34))  # noqa: E731  so that the cloth does not cut through the strap on the shoulder
    jacket = f.add(Part("jacket", "Outfit", ja, (1770, 860, 400), jacket_panels, waistcoat, cut_side={2: (-1, -0.35, -0.1)}, both_sides=(2,), reach=0.045, keep=lies, **folds))
    collar = f.add(Part("collar", "Outfit", jumper_neck(m, ja), (350, 110, 44), front_back, paint.roll_collar, fields=neck_axis))
    f.add(Part("trousers", "Outfit", wear.trimmed(tr, lambda c: c[:, 1] < 0.925, lambda p: 0.030 * step(0.846, 0.888, p[:, 1])), (700, 390, 200), legs, partial(paint.ski_trousers, cloth=paint.loden), both_sides=(0, 1), keep=crotch, **folds))
    f.add(Part("strap", "Outfit", tucked_in(laid_on(strap, jacket), jacket, collar), (360, 120, 48), lambda c, n, part: (c[:, 2] < 0.10 * (1.475 - c[:, 1]) / 0.48).astype(int), strap_leather, share={"all": 0.9}, reach=0.010, subdivide=0))
    f.add(Part("bag", "Outfit", ticket_bag(ja), (150, 84, 36), front_back, bag_leather, share={0: 1.4, 1: 0.8}, reach=0.012, subdivide=0))
    cap = soft_cap(m)
    s = wear.Skull(m, tilt=CAP_TILT)
    crown = quarters(s.centre, s.up)
    plate = lambda c, n, part: np.where(((c - s.centre) @ s.up > s.top - 0.012) & (n @ s.up > 0.7), 4, crown(c, n, part))  # noqa: E731
    f.add(Part("cap", "Outfit", cap["cap"], (820, 300, 104), plate, cap_cloth, reach=0.010, subdivide=1, share={"all": 1.15}, keep=0.8 * np.isin(np.arange(len(cap["cap"].bind)) // 40, (1, 2, 5, 6))))
    f.add(Part("peak", "Outfit", cap["peak"], (160, 56, 16), lambda c, n, part: (n @ s.up < 0).astype(int), peak_cloth, reach=0.006, subdivide=1, share={0: 1.2, 1: 0.5}))
    dress_head(f, hair=0.008, counts=(1690, 740, 350), under=[cap["cap"]], collar=lambda c: c[:, 1] > 1.488 - 0.014 * c[:, 2] / np.maximum(np.hypot(c[:, 0], c[:, 2]), 1e-6))
    next(p for p in f.parts if p.name == "face").share.update({1: 0.72, 2: 0.72})  # the crown under the cap is left out: its room goes to the hair one sees
    f.add(Part("moustache", "Head", moustache(m, outfits.face_marks(m)), (130, 52, 16), lambda c, n, part: np.zeros(len(c), int), whiskers, share={"all": 1.3}, reach=0.008, subdivide=1))
    f.strips = outfits.short(m)[1]
    gear(f, "honey", goggles=False)
    return f


PATROLLER = {
    # name: jacket, its yoke and cuffs, cap, its band, leather, canvas, trousers
    "": ("#ae7a29", "#27344d", "#26314a", "#ae7a29", "#5e3a20", "#6f6a52", "#2a2e36"),
}


def patroller() -> Figurine:
    """The one who comes when somebody lies in the snow: in the mid-forties, lean and weathered; an ochre jacket with a navy yoke, goggles
    on the cap, and on the back a rucksack with a blanket and a coil of rope. No cross and no badge: the load says it."""
    man = people.Person("Patroller", 1.0, age=0.47, muscle=0.66, weight=0.52, stature=1.735,
                        head_scale=1.01, face=(("head/head-rectangular", 0.50), ("nose/nose-hump-incr", 0.40), ("nose/nose-scale-depth-incr", 0.24), ("chin/chin-prominent-incr", 0.20),
                                               *both("cheek/#-cheek-volume-decr", 0.35), *both("cheek/#-cheek-bones-incr", 0.30), *outfits.BONES, *outfits.SMILE),
                        skin="middleage_caucasian_male/middleage_lightskinned_male_diffuse.png")
    base = dict(eyes=srgb("#4f6472"), hair=srgb("#4a3524"), stubble=0.85, lash=0.45, lines=0.62, tan_line=0.42, cold=1.0, skin_tint=np.array([0.70, 0.53, 0.40]), brow_lift=-0.0030, brow_arch=0.0024, brow_width=0.0060,
                blanket=srgb("#7d786c"), stripe=srgb("#7e3326"), rope=srgb("#c2aa78"))
    f = dressed("Patroller", man, base, PATROLLER, ("jacket", "yoke", "cap", "band", "leather", "canvas", "trousers"))
    for look in f.looks.values():
        look["sweater"] = look["yoke"]
    m = f.model
    tr = draped(wear.trousers, m, [(0.10, 0.004), (0.24, 0.012), (0.34, 0.028), (0.55, 0.034), (0.75, 0.038), (0.92, 0.028), (1.02, 0.014), (1.10, 0.008)], [(0.24, 1), (0.40, 0.85), (0.55, 0.9), (0.70, 0.7), (0.85, 0.4), (1.0, 0.1)], bend=1.0)
    f.say("trousers draped")
    ja = draped(wear.jacket, m, [(0.84, 0.032), (0.95, 0.032), (1.02, 0.024), (1.06, 0.013), (1.10, 0.024), (1.18, 0.033), (1.32, 0.030), (1.42, 0.017), (1.48, 0.012)], [(0.87, 0.009), (0.90, 0.012), (0.93, 0.021), (1.12, 0.027), (1.35, 0.026), (1.42, 0.020)],
                [(0.86, 0.06), (1.0, 0.06), (1.09, 0.12), (1.2, 0.09), (1.4, 0.04)], 0.13, hem=0.850, waist=1.060, bend=1.6, under=[(tr.points, tr.tris)])
    ja = easy(ja)
    ja = replace(ja, fields={**ja.fields, "armhole": armhole(ja)})
    f.say("jacket draped")
    folds = dict(bend=1.30, fold=0.18, seams=0.022)
    strap = pack_strap(ja)
    roll = wear.roll_neck(m, high=1.522)
    collar = wear.fold_collar(m, ja, roll=roll)
    lies = beside(strap.bind, strap.bind * [-1, 1, 1], collar.bind)  # so that the cloth does not cut through them on the shoulders
    jacket = f.add(Part("jacket", "Outfit", ja, (1204, 640, 332), jacket_panels, patrol_jacket, cut_side={2: (-1, -0.35, -0.1)}, both_sides=(2,), reach=0.045, keep=lies, **folds))
    f.add(Part("collar", "Outfit", closed(collar, jacket), (370, 116, 46), collar_sides, partial(paint.wool_collar, key="yoke"), share={0: 0.9, 1: 0.5}, reach=0.012))
    waist = {k: laid_on(g, jacket, gap=0.0042 if k == "belt" else 0.0075) for k, g in wear.belt(m, ja, height=1.060).items()}
    f.add(Part("belt", "Outfit", waist["belt"], (150, 60, 32), front_back, belt_leather, share={"all": 0.8}, reach=0.010))
    f.add(Part("buckle", "Outfit", waist["buckle"], (36, 18, 10), lambda c, n, p: np.zeros(len(c), int), paint.brass, share={"all": 1.0}, reach=0.006, subdivide=0))
    f.add(Part("roll", "Outfit", roll, (120, 56, 30), front_back, paint.roll_collar, fields=neck_axis))
    f.add(Part("trousers", "Outfit", wear.trimmed(tr, lambda c: c[:, 1] < 0.895, lambda p: 0.030 * step(0.818, 0.860, p[:, 1])), (590, 350, 186), legs, partial(paint.ski_trousers, cloth=paint.loden), both_sides=(0, 1), keep=crotch, **folds))
    f.add(Part("straps", "Outfit", tucked_in(laid_on(strap, jacket), jacket), (180, 72, 28), front_back, pack_leather, share={"all": 0.8}, reach=0.010, subdivide=0, mirror=True))
    pack_panels = lambda c, n, part: np.where(n[:, 2] < -0.55, 0, np.where(n[:, 2] > 0.6, 3, np.where(c[:, 0] > 0, 1, 2)))  # noqa: E731
    f.add(Part("pack", "Outfit", rucksack(ja), (240, 112, 46), pack_panels, pack_canvas, share={0: 0.85, 1: 0.6, 2: 0.6, 3: 0.15}, reach=0.014))
    f.add(Part("blanket", "Outfit", blanket_roll(ja), (140, 68, 30), lambda c, n, part: np.where(np.abs(n[:, 0]) > 0.7, 2 + (n[:, 0] > 0), (n[:, 1] < 0).astype(int)), blanket, share={0: 0.7, 1: 0.4, 2: 0.6, 3: 0.6}, reach=0.012))
    f.add(Part("rope", "Outfit", rope_coil(ja), (204, 100, 46), lambda c, n, part: np.where(n[:, 2] < 0.15, 0, 2) + (c[:, 0] > 0), hemp, share={0: 1.0, 1: 1.0, 2: 0.3, 3: 0.3}, reach=0.010))
    cap = wear.knit_cap(m, low=-0.034, cuff=0.050, tall=0.004, pompom=0.0, air=0.020, peak=1.05)
    s = wear.Skull(m, tilt=13)
    f.add(Part("crown", "Outfit", cap["crown"], (348, 120, 48), quarters(s.centre, s.up), paint.knit_crown, fields=outfits.around_head()))
    f.add(Part("band", "Outfit", cap["band"], (206, 74, 32), quarters(s.centre, s.up), paint.knit_band, fields=outfits.around_head()))
    dress_head(f, counts=(1720, 740, 344))
    f.strips = outfits.short(m)[1]
    gear(f, "hickory")
    return f


INSTRUCTOR = {
    # name: jacket, its hoops, headband, the stripe on it, trousers
    "": ("#ae7a29", "#27344d", "#26314a", "#d9c9a4", "#2a2e36"),
}


def instructor() -> Figurine:
    """The ski instructor: a woman of about thirty, tanned, brown hair combed back under a navy band into a knot; a short ochre jacket hooped in navy, slim
    trousers, a whistle round the neck."""
    woman = people.Person("Instructor", 0.0, age=0.12, muscle=0.42, weight=0.50, cup=0.45, stature=1.715,
                          head_scale=0.98, face=(("head/head-oval", 0.35), ("head/head-diamond", 0.30), ("nose/nose-scale-depth-incr", 0.15), ("nose/nose-curve-concave", 0.30), ("mouth/mouth-scale-horiz-incr", 0.45), ("mouth/mouth-lowerlip-volume-incr", 0.50),
                                ("mouth/mouth-upperlip-volume-incr", 0.50), *both("cheek/#-cheek-volume-decr", 0.20), *both("eyes/#-eye-scale-incr", 0.20), *outfits.GRACE, *outfits.WARMTH),
                          skin="young_caucasian_female/young_lightskinned_female_diffuse.png")
    base = dict(eyes=srgb("#4e6a78"), hair=srgb("#5a3820"), stubble=0.0, lines=0.26, freckles=0.60, tan_line=0.45, cold=0.85, skin_tint=np.array([0.62, 0.44, 0.33]),
                lips=np.array([0.86, 0.56, 0.53]), lip_calm=0.26, brow=0.95, brow_width=0.0043, brow_lift=0.0)
    f = dressed("Instructor", woman, base, INSTRUCTOR, ("jacket", "hoop", "band", "stripe", "trousers"))
    for look in f.looks.values():
        look["sweater"] = look["hoop"]
    m = f.model
    tr = draped(wear.trousers, m, [(0.10, 0.004), (0.24, 0.008), (0.34, 0.013), (0.55, 0.014), (0.75, 0.015), (0.92, 0.013), (1.02, 0.010), (1.10, 0.008)], [(0.24, 0.7), (0.40, 0.45), (0.55, 0.7), (0.70, 0.4), (0.85, 0.3), (1.0, 0.1)], bend=1.3)
    f.say("trousers draped")
    ja = draped(wear.jacket, m, [(0.88, 0.024), (0.95, 0.024), (1.03, 0.019), (1.10, 0.013), (1.14, 0.016), (1.20, 0.021), (1.32, 0.022), (1.42, 0.016), (1.48, 0.012)], [(0.87, 0.008), (0.90, 0.010), (0.93, 0.017), (1.12, 0.021), (1.35, 0.022), (1.42, 0.018)],
                [(0.90, 0.04), (1.05, 0.05), (1.13, 0.08), (1.22, 0.06), (1.4, 0.03)], 0.11, hem=0.900, waist=None, hem_hold=0.5, bend=1.7, under=[(tr.points, tr.tris)])
    ja = easy(ja)
    f.say("jacket draped")
    folds = dict(bend=1.25, fold=0.18, seams=0.022)
    jacket = f.add(Part("jacket", "Outfit", ja, (1480, 760, 380), jacket_panels, lesson_jacket, cut_side={2: (-1, -0.35, -0.1)}, both_sides=(2,), reach=0.045, keep=armpits, **folds))
    roll = wear.roll_neck(m, low=1.440, high=1.522)
    f.add(Part("collar", "Outfit", closed(wear.fold_collar(m, ja, roll=roll), jacket), (400, 124, 48), collar_sides, partial(paint.wool_collar, key="hoop"), share={0: 1.0, 1: 0.6}, reach=0.012))
    f.add(Part("roll", "Outfit", roll, (120, 58, 32), front_back, paint.roll_collar, fields=neck_axis))
    f.add(Part("trousers", "Outfit", wear.trimmed(tr, lambda c: c[:, 1] < 0.945, lambda p: 0.024 * step(0.868, 0.908, p[:, 1])), (740, 400, 210), legs, paint.ski_trousers, both_sides=(0, 1), keep=crotch, **folds))
    ((_, hair), (_, bun), (_, band)), f.strips = outfits.knotted(m)
    f.add(Part("bun", "Head", bun, (200, 92, 38), lambda c, n, p: (n[:, 2] < 0).astype(int), paint.twisted_hair, share={"all": 0.6}, reach=0.010, fold=0.3))
    f.add(Part("hairband", "Outfit", band, (320, 110, 44), quarters((0, 1.66, 0), (0, 0.95, -0.31)), paint.headband, fields=outfits.around_head(outfits.BAND[0])))
    f.add(Part("hair", "Head", hair, (900, 380, 160), quarters((0, 1.655, -0.006)), combed_hair, share={"all": 0.66}, reach=0.012, fold=0.35))
    f.lips = 0.80
    dress_head(f, hair=0.0, counts=(1480, 660, 320), tuck=0.15, under=[hair, band])
    gear(f, "blue", goggles=False)
    for k in range(3):
        whistle(f.bits[k], ja, k)
    return f


GROOMER = {
    # name: jacket, its cuffs, jumper, cap, leather, trousers
    "": ("#ae7a29", "#27344d", "#27344d", "#26314a", "#4d3120", "#33312e"),
}


def groomer() -> Figurine:
    """One of the crew that rolls and drags the pistes at night: a stocky man of fifty in a long ochre work jacket with leather on shoulders and
    elbows, a cap with sheepskin flaps over the ears, tools at the belt. On foot, so without skis and poles; what the crew pulls or
    shovels with belongs to the scene, because it changes from clip to clip."""
    man = people.Person("Groomer", 1.0, age=0.48, muscle=0.66, weight=0.74, stature=1.715,
                        head_scale=1.03, face=(("head/head-square", 0.45), ("head/head-round", 0.20), ("nose/nose-volume-incr", 0.45), ("nose/nose-point-width-incr", 0.40), ("nose/nose-flaring-incr", 0.30), ("chin/chin-width-incr", 0.45),
                                               ("mouth/mouth-scale-horiz-incr", 0.25), *both("cheek/#-cheek-volume-incr", 0.25), *both("eyes/#-eye-bag-incr", 0.12), *outfits.BONES, *outfits.SMILE),
                        skin="middleage_caucasian_male/middleage_lightskinned_male_diffuse.png")
    base = dict(eyes=srgb("#5a4a34"), hair=srgb("#6b4a30"), stubble=0.95, lash=0.40, lines=0.70, tan_line=0.05, cold=1.30, skin_tint=np.array([0.72, 0.55, 0.42]), brow_lift=-0.0026, brow_arch=0.0026, brow_width=0.0068,
                fleece=srgb("#a8967a"))
    f = dressed("Groomer", man, base, GROOMER, ("jacket", "cuff", "sweater", "cap", "leather", "trousers"))
    m = f.model
    tr = draped(wear.trousers, m, [(0.10, 0.004), (0.24, 0.014), (0.34, 0.032), (0.55, 0.038), (0.75, 0.040), (0.92, 0.030), (1.02, 0.014), (1.10, 0.008)], [(0.24, 1), (0.40, 0.9), (0.55, 1.0), (0.70, 0.7), (0.85, 0.4), (1.0, 0.1)], bend=1.2)
    f.say("trousers draped")
    ja = draped(wear.jacket, m, [(0.83, 0.036), (0.95, 0.034), (1.02, 0.026), (1.06, 0.015), (1.10, 0.026), (1.18, 0.035), (1.32, 0.032), (1.42, 0.018), (1.48, 0.012)], [(0.87, 0.010), (0.90, 0.013), (0.93, 0.022), (1.12, 0.029), (1.35, 0.028), (1.42, 0.021)],
                [(0.85, 0.06), (1.0, 0.06), (1.09, 0.12), (1.2, 0.09), (1.4, 0.03)], 0.13, hem=0.840, waist=1.060, bend=2.0, under=[(tr.points, tr.tris)])
    ja = easy(ja)
    ja = replace(ja, fields={**ja.fields, "armhole": armhole(ja)})
    f.say("jacket draped")
    folds = dict(bend=1.30, fold=0.18, seams=0.022)
    roll = wear.roll_neck(m, high=1.522)
    collar = wear.fold_collar(m, ja, roll=roll)
    jacket = f.add(Part("jacket", "Outfit", ja, (2000, 900, 430), jacket_panels, work_jacket, cut_side={2: (-1, -0.35, -0.1)}, both_sides=(2,), reach=0.045, keep=beside(collar.bind), **folds))
    f.add(Part("collar", "Outfit", closed(collar, jacket), (480, 150, 56), collar_sides, paint.wool_collar, share={0: 1.0, 1: 0.6}, reach=0.012))
    waist = {k: laid_on(g, jacket, gap=0.0042 if k == "belt" else 0.0075) for k, g in wear.belt(m, ja, height=1.060).items()}
    f.add(Part("belt", "Outfit", waist["belt"], (190, 80, 40), front_back, belt_leather, share={"all": 0.8}, reach=0.010))
    f.add(Part("buckle", "Outfit", waist["buckle"], (44, 22, 12), lambda c, n, p: np.zeros(len(c), int), paint.brass, share={"all": 1.0}, reach=0.006, subdivide=0))
    f.add(Part("roll", "Outfit", roll, (140, 64, 34), front_back, paint.roll_collar, fields=neck_axis))
    f.add(Part("trousers", "Outfit", wear.trimmed(tr, lambda c: c[:, 1] < 0.885, lambda p: 0.030 * step(0.808, 0.850, p[:, 1])), (900, 460, 230), legs, partial(paint.ski_trousers, cloth=paint.loden), both_sides=(0, 1), keep=crotch, **folds))
    f.add(Part("pouch", "Outfit", ticket_bag(ja, POUCH, POUCH_AT), (170, 90, 40), front_back, partial(bag_leather, size=POUCH), share={0: 1.3, 1: 0.7}, reach=0.012, subdivide=0))
    cap = soft_cap(m, seed=8)
    s = wear.Skull(m, tilt=CAP_TILT)
    crown = quarters(s.centre, s.up)
    plate = lambda c, n, part: np.where(((c - s.centre) @ s.up > s.top - 0.012) & (n @ s.up > 0.7), 4, crown(c, n, part))  # noqa: E731
    f.add(Part("cap", "Outfit", cap["cap"], (820, 310, 108), plate, cap_cloth, reach=0.010, subdivide=1, share={"all": 1.05}, keep=0.8 * np.isin(np.arange(len(cap["cap"].bind)) // 40, (1, 2, 5, 6))))
    f.add(Part("peak", "Outfit", cap["peak"], (160, 60, 18), lambda c, n, part: (n @ s.up < 0).astype(int), peak_cloth, reach=0.006, subdivide=1, share={0: 1.2, 1: 0.5}))
    flap = ear_flap(m)
    f.add(Part("flap", "Outfit", flap, (150, 60, 20), lambda c, n, part: np.zeros(len(c), int), sheepskin, share={"all": 0.9}, reach=0.008, subdivide=1, mirror=True))
    dress_head(f, hair=0.004, counts=(1700, 760, 360), tuck=0.0, under=[cap["cap"], flap, wear.mirrored(flap)])
    f.strips = outfits.short(m)[1]
    f.shared = outfits.gear_set("").parts
    for k in range(3):
        tools(f.bits[k], ja, k)
    return f


OUTFITS = {"Attendant": attendant, "Patroller": patroller, "Instructor": instructor, "Groomer": groomer}
