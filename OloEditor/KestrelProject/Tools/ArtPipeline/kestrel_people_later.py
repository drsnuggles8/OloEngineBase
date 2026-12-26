"""KESTREL's guests of 1975, 1990 and 2015 (#2353), one recipe each: a person, clothes and colours. Runs inside Blender.

Sources, photographs and what must not appear yet: OloEditor/KestrelProject/docs/content/reference/ski-clothes-1975-1990-2015.md. The bodies, the rig and the way
clothes are cut and draped are those of the people of the 1950s (kestrel_people_wear); what those years did not have is here and in
kestrel_people_later_gear."""

from __future__ import annotations

import math
from functools import partial

import numpy as np

import kestrel_people_body as people
import kestrel_people_cloth as cloth
import kestrel_people_hair as strands
import kestrel_people_later_gear as kit
import kestrel_people_paint as paint
import kestrel_people_wear as wear
from kestrel_people import Figurine, Part, front_back, jacket_panels, legs, quarters
from kestrel_people_body import INDEX, JOINT_NAMES
from kestrel_people_outfits import (
    EASE, GRACE, GRIN, JAW, WARMTH, above, armpits, around_head, both, collar_sides, crotch, draped, dress_head, dressed, knitted, neck_axis, short,
)
from kestrel_people_paint import Coat, ridge, seam, srgb, step
from kestrel_people_wear import Garment, _rims, _round, outward, rings, soft_step


def shins(b):
    """More of the triangles below the knee, where padded trousers bunch, and where the legs part."""
    return np.maximum(crotch(b), 0.42 * soft_step(0.56, 0.48, b[:, 1]))


def collar_faces(c, n, part):
    """A standing collar's outer side and its lining."""
    return np.where((n * (c * [1, 0, 1] - [0, 0, 0.004])).sum(1) > 0, 0, 1)


# --- cut --------------------------------------------------------------------------------------------------------------
def over_boots(trousers: Garment, year: int, gap: float = 0.005) -> Garment:
    """Trousers that end outside a plastic boot: pushed clear of its shell and cuff in the fitting pose, on both legs."""
    boot = kit.plastic_boot(year)
    cuffs = [(g.points, g.tris) for part in ("shell", "cuff") for g in (boot[part], wear.mirrored(boot[part]))]
    points = trousers.points
    e = wear.edges_of(trousers.tris)
    for _ in range(3):
        points = wear.push_out(points, wear.normals(points, trousers.tris), cuffs, gap)
    low = soft_step(0.36, 0.30, trousers.bind[:, 1])[:, None]
    points = points * (1 - low) + wear.smooth_field(points, e, 2) * low
    points = wear.push_out(points, wear.normals(points, trousers.tris), cuffs, gap * 0.8)
    return Garment(points, trousers.faces, trousers.weights, wear.to_bind(points, trousers.weights), trousers.fields)


def straight(model: wear.Model, widths, top) -> list:
    """The room a jacket needs to be as wide from the front as `widths` says: (height, metres from side to side), below the chest; `top` is the table above it.

    With the same room at every height a jacket copies the body, and a woman's gets the waist and hips of an hourglass. Padded jackets hang from shoulder and
    chest and hardly draw in. The room is the same in front as at the sides, so a wide waist also gets deep: look at it from the side."""
    r = model.rest
    trunk = r.bind[r.group(*wear.ARMS) < 0.3]
    out = []
    for y in np.arange(widths[0][0], widths[-1][0] + 1e-6, 0.02).tolist():  # the hips slope: coarser steps leave bumps
        wide = float(np.interp(y, *zip(*widths)))
        body = np.abs(trunk[np.abs(trunk[:, 1] - y) < 0.012, 0]).max()
        out.append((round(y, 3), round(max(wide / 2 - float(body), 0.010), 4)))
    return out + list(top)


def stuffed(g: Garment, model: wear.Model, trunk, arm=None, rolls: float = 0.0, roll: float = 0.088, hang: tuple = (), most: float = 0.0) -> Garment:
    """The same garment with wadding in it: nowhere closer to the body than `trunk` and `arm` say, tables of (height, metres) in the bind pose.

    The cloth solver knows cloth and body and nothing between them, so padded clothes sink onto the limbs. `rolls` lets the wadding bulge in rings
    round sleeves and shins, `roll` metres apart, by that share of its thickness. `hang` lets it sag over what holds it: (on the arm or not, height,
    how far up it reaches, metres down).
    `most` brings cloth on the legs in that hangs further off than so many times the wadding: a skier's seat drops it straight down behind the calf."""
    f = model.fit
    y = f.bind[:, 1]
    on_arm = f.group(*wear.ARMS)
    room = np.interp(y, *zip(*trunk)) * (1 - on_arm) + (np.interp(y, *zip(*arm)) if arm else 0.0) * on_arm
    room = cloth._between(f, room, 0.014)  # where legs or arm and trunk face each other, half of what lies between them at most
    points, e = g.points, wear.edges_of(g.tris)
    h, sleeve = g.bind[:, 1], g.weights[:, [INDEX[j] for j in wear.ARMS]].sum(1)
    ring = np.maximum(sleeve, soft_step(0.62, 0.50, h))
    bulge = 1 + rolls * ring * np.sin(2 * math.pi * h / roll + 2.6 * wear.ripple(g.bind, 21, 0.10)) * (0.7 + 0.5 * wear.ripple(g.bind, 23, 0.12)) + 0.8 * rolls * wear.ripple(g.bind, 22, 0.080)
    for _ in range(3):
        n = wear.normals(points, g.tris)
        move = np.zeros_like(points)
        for i, q in enumerate(points):
            at, _, face, _ = f.tree.find_nearest(q.tolist())
            m = f.normal[f.tris[face]].mean(0)
            m /= max(np.linalg.norm(m), 1e-9)
            if float(m @ n[i]) > 0.1:
                want, have = float(room[f.tris[face]].mean()) * bulge[i], float((q - np.array(at)) @ m)
                move[i] = m * max(want - have, 0.0)
                if most and sleeve[i] < 0.3 and have > most * want + 0.004:
                    move[i] = m * (most * want + 0.004 - have) * float(soft_step(0.80, 0.62, h[i]))
        points = points + wear.smooth_field(move, e, 5)
    points = wear.smooth_field(points, e, 1)
    bind = wear.to_bind(points, g.weights)
    for on_sleeve, at, reach, down in hang:
        side = sleeve if on_sleeve else 1 - sleeve
        k = side * soft_step(at, at + 0.35 * reach, h) * soft_step(at + reach, at + 0.45 * reach, h)
        bind[:, 1] -= down * k * (1.25 if on_sleeve else 1 + 0.35 * soft_step(0.05, -0.08, g.bind[:, 2]))  # deepest behind
    return Garment(wear.skin(bind, g.weights, wear.FIT), g.faces, g.weights, bind, g.fields)


def hangs_free(g: Garment, low: float, high: float, share: float = 1.0) -> Garment:
    """A jacket whose trunk hangs from chest and shoulder blades to `low` in one straight line and spans what the body has between them.

    Thick cloth shows no bust and no waist. Round the trunk, for every direction, the farthest points between `low` and `high` are joined by the
    shortest line that lies outside all of them, and the cloth goes out to it. Under the arms it stays where it is."""
    x, y, z = g.bind.T
    arm = g.weights[:, [INDEX[j] for j in wear.ARMS]].sum(1)
    on = (arm < 0.35) & (y > low - 0.012) & (y < high + 0.012)
    turn, far = np.arctan2(z - 0.010, x), np.hypot(x, z - 0.010)
    angles, heights = 40, np.linspace(low, high, 25)
    table = np.zeros((25, angles))
    row = np.clip(np.round((y - low) / (high - low) * 24), 0, 24).astype(int)
    column = np.floor((turn / (2 * math.pi) % 1) * angles).astype(int)
    np.maximum.at(table, (row[on], column[on]), far[on])
    for j in range(angles):
        seen = np.nonzero(table[:, j] > 0)[0]
        if len(seen) < 3:
            continue
        hull = []  # the outer side of a convex line through (height, distance)
        for i in seen:
            while len(hull) > 1 and (table[hull[-1], j] - table[hull[-2], j]) * (i - hull[-2]) <= (table[i, j] - table[hull[-2], j]) * (hull[-1] - hull[-2]):
                hull.pop()
            hull.append(i)
        table[:, j] = np.interp(np.arange(25), hull, table[hull, j])
    for _ in range(3):
        table = np.maximum((np.roll(table, 1, 1) + 2 * table + np.roll(table, -1, 1)) / 4, 0)
    u = (turn / (2 * math.pi) % 1) * angles - 0.5
    j0, fj = np.floor(u).astype(int) % angles, u - np.floor(u)
    v = np.clip((y - low) / (high - low) * 24, 0, 23.999)
    i0, fi = v.astype(int), v - v.astype(int)
    j1 = (j0 + 1) % angles
    want = (table[i0, j0] * (1 - fj) + table[i0, j1] * fj) * (1 - fi) + (table[i0 + 1, j0] * (1 - fj) + table[i0 + 1, j1] * fj) * fi
    free = share * on * soft_step(0.35, 0.10, arm) * (1 - 0.85 * np.abs(np.cos(turn)) ** 5)
    grow = np.maximum(want / np.maximum(far, 1e-6) - 1, 0) * free
    move = wear.smooth_field(np.stack([x * grow, 0 * x, (z - 0.010) * grow], 1), wear.edges_of(g.tris), 6)
    bind = g.bind + move
    return Garment(wear.skin(bind, g.weights, wear.FIT), g.faces, g.weights, bind, g.fields)


def soft_joints(g: Garment, rounds: int = 45) -> Garment:
    """Padded clothes bend in a wide bow at elbow and knee. With the body's own weights, thick cloth on the inner side folds through itself.

    Adds the field `sleeve`: 1 on a sleeve, 0 on the trunk, without the stray points under the arm that took the other one's weights."""
    e = wear.edges_of(g.tris)
    arm = g.weights[:, [INDEX[j] for j in wear.ARMS]].sum(1)
    y = g.bind[:, 1]
    k = np.maximum(arm * np.exp(-(((y - 1.121) / 0.080) ** 4)), (1 - arm) * np.exp(-(((y - 0.553) / 0.085) ** 4)))[:, None]
    w = g.weights * (1 - k) + wear.smooth_field(g.weights, e, rounds) * k
    w /= w.sum(1, keepdims=True)
    return Garment(g.points, g.faces, w, wear.to_bind(g.points, w), {**g.fields, "sleeve": wear.smooth_field(arm, e, 14)})


def turned_in(g: Garment, near: float, deep: float = 0.016, down: float = 0.006) -> Garment:
    """Trousers whose hems at the height `near` are turned in, so that one never looks up a trouser leg: over the edge, in to the boot, and up inside."""
    bind, faces, weights = [g.bind], list(g.faces), [g.weights]  # the fields end here: no painter of trousers reads one
    count = len(g.bind)
    for loop in _rims(g):
        loop = np.array(loop)
        edge = g.bind[loop]
        if abs(edge[:, 1].mean() - near) > 0.06 or len(loop) < 12:
            continue
        middle = edge.mean(0) * [1, 0, 1]
        way = middle - edge * [1, 0, 1]
        way /= np.maximum(np.linalg.norm(way, axis=1, keepdims=True), 1e-9)
        before = loop
        for into, lower in ((0.30 * deep, down), (0.75 * deep, 0.7 * down), (deep, -1.2 * down)):
            bind.append(edge + way * into - [0, lower, 0])
            weights.append(g.weights[loop])
            now = np.arange(count, count + len(loop))
            count += len(loop)
            follow = np.roll(np.arange(len(loop)), -1)  # `_rims` walks each rim against the faces that lack a neighbour there
            faces += [[int(before[i]), int(now[i]), int(now[j]), int(before[j])] for i, j in enumerate(follow)]
            before = now
    bind, weights = np.concatenate(bind), np.concatenate(weights)
    faces = consistent(faces)
    points = np.concatenate([g.points, wear.skin(bind[len(g.bind) :], weights[len(g.bind) :], wear.FIT)])
    return Garment(points, faces, weights, bind)


def consistent(faces: list) -> list:
    """The same faces with the new ones wound as their neighbours: two faces run along a shared edge in opposite directions."""
    ways = {(a, b) for f in faces[:1] for a, b in zip(f, f[1:] + f[:1])}
    out = [faces[0]]
    for f in faces[1:]:
        if any(e in ways for e in zip(f, f[1:] + f[:1])):
            f = f[::-1]
        ways.update(zip(f, f[1:] + f[:1]))
        out.append(f)
    return out


def open_collar(under: Garment, high: float = 0.066, gap: float = 0.44, spread: float = 0.042, thick: float = 0.0110) -> Garment:
    """The stand-up collar of a padded jacket with its zip open at the throat: it stands off the neck, and its two front corners lean away from each other.

    Fields: `inside` is 1 on the lining, `level` runs from the seam (0) to the edge (1)."""
    loop = max((np.array(q) for q in _rims(under)), key=lambda q: under.bind[q, 1].mean())
    ring = under.bind[loop]
    m = 56
    a = np.linspace(math.pi / 2 + gap, math.pi / 2 + 2 * math.pi - gap, m)
    turn = np.arctan2(ring[:, 2] - 0.004, ring[:, 0]) % (2 * math.pi)
    order = np.argsort(turn)
    look = lambda values, rounds: np.interp(a % (2 * math.pi), turn[order], values[order], period=2 * math.pi) if not rounds else np.interp(  # noqa: E731
        a % (2 * math.pi), 2 * math.pi * np.arange(96) / 96, _round(np.interp(2 * math.pi * np.arange(96) / 96, turn[order], values[order], period=2 * math.pi), rounds), period=2 * math.pi)
    radius, level = look(np.hypot(ring[:, 0], ring[:, 2] - 0.004), 8), look(ring[:, 1], 10)
    corner = np.exp(-(((math.pi - gap - np.abs(a - 1.5 * math.pi)) / 0.42) ** 2))  # 1 at the two front edges
    tall = high * (1 - 0.10 * corner)
    away = np.stack([np.cos(a), np.zeros(m), np.sin(a)], 1)
    rows, inside, up = [], [], []
    for k, off, lining in ((-0.40, 0.10, 0), (0.0, 0.52, 0), (0.30, 0.62, 0), (0.62, 0.58, 0), (0.88, 0.48, 0), (1.0, 0.18, 0), (1.02, -0.10, 1), (0.92, -0.42, 1), (0.60, -0.52, 1), (0.25, -0.48, 1), (-0.18, -0.42, 1)):
        lean = -0.012 * np.clip(k, 0, 1) * (1 - corner) + spread * np.clip(k, 0, 1) ** 1.4 * corner
        way = radius + lean + thick * off
        p = away * way[:, None] + np.stack([np.zeros(m), level + tall * k, np.full(m, 0.004)], 1)
        p[:, 0] += np.sign(p[:, 0]) * 0.010 * corner * np.clip(k, 0, 1)
        rows.append(p)
        inside.append(np.full(m, float(lining)))
        up.append(np.full(m, k))
    grid = np.array(rows)
    p, f = rings(grid, around=False)
    # Both front edges are closed by a strip from the outer to the inner side.
    n = len(rows)
    for j in (0, m - 1):
        f += [[i * m + j, (i + 1) * m + j, (n - 2 - i) * m + j, (n - 1 - i) * m + j] for i in range(n // 2 - 1)] + [[(n // 2 - 1) * m + j, (n // 2) * m + j, (n // 2 + (n % 2)) * m + j]]
    p = p + (0.0016 * wear.ripple(p, 6, 0.024) + 0.0010 * wear.ripple(p, 7, 0.012))[:, None] * np.tile(away, (n, 1))
    w = np.zeros((len(p), len(JOINT_NAMES)))
    w[:, INDEX["Chest"]] = 1
    f = [list(dict.fromkeys(q)) for q in f]
    f = [q for q in f if len(q) > 2]
    # Wound to look away from the middle of the padding, not of the neck: the lining looks at the neck.
    core = grid.mean(0)
    out = []
    for q in f:
        c = p[q].mean(0)
        normal = np.cross(p[q[1]] - p[q[0]], p[q[2]] - p[q[0]])
        near = core[int(np.argmin(np.linalg.norm((core - c) * [1, 0, 1], axis=1)))]
        out.append(q if normal @ (c - near) > 0 else q[::-1])
    return Garment(wear.skin(p, w, wear.FIT), out, w, p, {"inside": np.concatenate(inside), "level": np.concatenate(up)})


def helmet(model: wear.Model, air: float = 0.0290) -> Garment:
    """A ski helmet of the 2010s: a smooth hard shell from the brow to the nape, soft pads over the ears.

    Fields: `up` is the elevation in degrees, `edge_up` that of the edge below, `inside` 1 where it turns in."""
    dome = wear.Dome(model, tuck=True)
    n, m = 22, 64
    turn = 2 * math.pi * np.arange(m) / m
    ahead = np.sin(turn)
    low = np.interp(ahead, [-1.0, -0.60, -0.28, 0.02, 0.26, 0.42, 0.58, 0.78, 1.0], [-35, -40, -50, -52, -44, -22, -4, 5, 7])
    share = np.linspace(0, 1, n)[:, None]
    polar = np.radians(90 + (low - 90)[None] * share**0.95)
    d = np.stack([np.cos(polar) * np.cos(turn), np.sin(polar), np.cos(polar) * np.sin(turn)], -1)
    r = dome.radius(d)
    r[0] = r[0].mean()
    for _ in range(26):  # a hard shell knows nothing of ears and temples
        flow = np.vstack([r[:1], r, r[-1:]])
        r = np.maximum((flow[:-2] + flow[2:] + 2 * r + np.roll(r, 1, 1) + np.roll(r, -1, 1)) / 6, r - 0.0010)
    r = r + air + 0.0050 * soft_step(20, 70, np.degrees(polar)) - 0.0125 * soft_step(-12, -34, np.degrees(polar))  # the pads lie closer than the shell
    # Its edge: rounded, then in to the head.
    rows = np.concatenate([dome.centre + d * r[..., None], [dome.centre + d[-1] * (r[-1] - k)[:, None] - np.array([0, drop, 0]) for k, drop in ((0.0035, 0.0045), (0.0160, 0.0055), (0.0300, 0.0010))]])
    p, f = rings(rows[1:])
    p = np.concatenate([p, [rows[0].mean(0)]])
    f += [[len(p) - 1, j, (j + 1) % m] for j in range(m)]
    count = len(rows) - 1
    up = np.append(np.concatenate([np.degrees(polar)[1:], np.tile(low, (3, 1))]).ravel(), 90.0)
    inside = np.append(np.repeat(np.concatenate([np.zeros(n - 1), [0.2, 1.0, 1.0]]), m), 0.0)
    return wear.rigid(p, outward(p, f, dome.centre), "Head", {"up": up, "inside": inside, "edge_up": np.append(np.tile(low, count), 0.0)})


def long_hair(model: wear.Model, *over: Garment, low: float = 1.375, wide: float = 0.074) -> Garment:
    """Long loose hair that comes out from under a cap or a helmet at the nape and lies on the back, over the collar.

    What the cap covers moves with the head, what lies on the back with the back, as a plait does (kestrel_people_wear.plait)."""
    n, m = 16, 22
    a = 2 * math.pi * np.arange(m) / m
    coats = [wear.BVHTree.FromPolygons(g.bind.tolist(), g.tris.tolist()) for g in over]
    rows = []
    for i, y in enumerate(np.linspace(1.625, low, n)):
        t = i / (n - 1)
        half = wide * (0.80 + 0.30 * math.sin(math.pi * min(t * 1.25, 1.0))) * (1 - 0.55 * float(soft_step(0.72, 1.0, t)))
        thick = 0.0150 * (1 - 0.5 * t)
        x = half * np.cos(a)
        back = np.array([wear._behind(model, float(k), float(y)) for k in x])
        for coat in coats:  # over collar, jacket and hood, not through them
            for j, k in enumerate(x):
                at = coat.ray_cast((float(k), float(y), -0.5), (0, 0, 1.0), 0.5)[0]
                back[j] = min(back[j], at[2]) if at is not None else back[j]
        lift = 0.010 + 0.014 * float(soft_step(1.60, 1.50, y))
        rows.append(np.stack([x + 0.004 * math.sin(3.1 * t), np.full(m, y) + 0.006 * np.cos(3 * a) * t, _round(back, 6) - lift - thick * np.sin(a)], 1))
    grid = np.array(rows)
    for _ in range(3):  # it hangs, and spans what lies below it
        grid[1:-1, :, 2] = np.minimum((grid[:-2, :, 2] + grid[2:, :, 2]) / 2, grid[1:-1, :, 2] + 0.002)
    p, f = rings(grid, ends=True)
    p = p + (0.0022 * np.sin(p[:, 0] / 0.0085 + 9 * p[:, 1]))[:, None] * [0, 0, 1]
    down = soft_step(1.520, 1.430, p[:, 1])
    w = np.zeros((len(p), len(JOINT_NAMES)))
    w[:, INDEX["Head"]] = 1 - down
    trunk = [INDEX[j] for j in ("Hips", "Spine", "Chest", "Neck")]
    skin = model.rest
    for i in np.nonzero(down > 0)[0]:
        near = int(np.argmin(((skin.bind - p[i]) ** 2).sum(1)))
        share = skin.weights[near][trunk]
        w[i, trunk] += down[i] * share / max(share.sum(), 1e-6) if share.sum() > 1e-6 else down[i] * np.array([0, 0, 1.0, 0])
    return Garment(wear.skin(p, w, wear.FIT), outward(p, f), w, p)


# --- cloth ---------------------------------------------------------------------------------------------------------------
def nylon(c: np.ndarray, b: np.ndarray, seed: int = 0):
    """Thin proofed nylon over wadding: a weave too fine to see, crackled by many small sharp wrinkles, with a soft shine."""
    even = np.stack([np.abs(b[:, 0]), b[:, 1], b[:, 2]], 1)
    crackle = paint.creases(even, 0.017, seed + 1, (0.8, 1.25, 0.8), 3.6)
    broad = paint.creases(even, 0.046, seed + 3, (0.7, 1.35, 0.7), 2.2)
    rib = np.maximum(np.sin(2 * np.pi * c[:, 0] / 0.0060), np.sin(2 * np.pi * c[:, 1] / 0.0060))
    height = 0.0008 * crackle + 0.0016 * broad + 0.00003 * rib
    tone = 1 + 0.10 * (crackle - 0.3) + 0.09 * (broad - 0.3) + 0.03 * paint.grain(even, 0.12, seed + 5)
    return height, tone, 0.68 - 0.04 * broad


def _side(f, z, y):
    """Distance from the side seam, large where there is none."""
    middle = np.interp(y, [0.86, 1.05, 1.30, 1.44], [0.004, 0.008, 0.006, -0.012])
    return np.where(np.abs(f["bind_normal"][:, 0]) > 0.6, z - middle, 1.0)


def _zip_line(x, y, front, top, low):
    """A plastic zip under a flap, as wide as it shows from close by: relief, tone, how much of it is zip."""
    on = front * step(low, low + 0.004, y) * step(top + 0.004, top, y)
    flap = on * step(0.0185, 0.0165, np.abs(x - 0.004))
    edge = on * ridge(np.abs(x - 0.004) - 0.0175, 0.0018)
    row = on * ridge(np.abs(x - 0.004) - 0.0130, 0.0011)
    return 0.0016 * flap - 0.0004 * row, 1 - 0.38 * edge - 0.14 * row, flap


def colour_block_jacket(tx, look, hem=0.945, waist=1.020, cuff=0.885):
    """The padded jacket of 1990: yoke and sleeves in a second colour, a piping of a third between them, gathered at waist and cuffs, slanting zipped pockets."""
    c, b, f = tx.cloth, tx.bind, tx.fields
    x, y, z = b.T
    arm = f.get("sleeve", f["arm"])
    front = (1 - step(0.3, 0.6, arm)) * step(-0.01, 0.015, f["bind_normal"][:, 2])
    trunk = 1 - step(0.35, 0.6, arm)
    h, tone, rough = nylon(c, b, 401)
    side = np.abs(x)
    # The yoke comes down from the throat to the armhole in front and lies level behind; the sleeve is of its colour to the forearm.
    yoke = np.where(front > 0.5, 1.392 - 0.42 * np.clip(side - 0.045, 0, 1), 1.352 - 0.10 * side)
    line = np.where(arm < 0.5, y - yoke, np.minimum(0.05, y - 0.945))
    second = step(-0.0008, 0.0008, line)
    piped = step(0.0040, 0.0026, np.abs(y - yoke)) * step(0.36, 0.30, arm)
    color = look["jacket"] * (1 - second)[:, None] + look["second"] * second[:, None]
    color = color * (1 - piped)[:, None] + look["third"] * piped[:, None]
    h = h + 0.0010 * piped
    ring = ridge(y - 0.945, 0.0020) * step(0.5, 0.8, arm)
    tone, h = tone * (1 - 0.40 * ring), h - 0.0010 * ring
    for d, k in ((_side(f, z, y), trunk), ((arm - 0.50) * 0.055, step(1.18, 1.24, y))):
        sh, st = seam(d, y + z, stitch_at=None)
        h, tone = h + k * sh, tone * (1 - k * (1 - st))
        pucker = ridge(d, 0.016) * np.sin(2 * np.pi * (y + z) / 0.019 + 2 * paint.noise(b, 0.03, 409))
        h, tone = h + 0.0009 * k * pucker, tone * (1 + 0.05 * k * pucker)
    # Gathers: into the elastic at the waist, into the hem, into the cuffs.
    turn = np.arctan2(x, z) * 0.17
    for at, wide, k in ((waist, 0.040, trunk), (hem + 0.010, 0.036, trunk), (cuff + 0.020, 0.034, arm)):
        u = np.where(arm > 0.5, c[:, 0], turn)
        gather = np.sin(2 * np.pi * u / 0.017 + 2.6 * paint.noise(b, 0.026, 411)) * ridge(np.abs(y - at), wide) * k
        h, tone = h + 0.0011 * gather, tone * (1 + 0.06 * gather)
    # A knitted band inside the hem's edge would be another part; here the elastic shows as two rows of stitches.
    for at, k in ((cuff + 0.030, step(0.5, 0.8, arm)), (hem + 0.024, trunk), (hem + 0.012, trunk)):
        row = ridge(y - at, 0.0014) * k
        h, tone = h - 0.0006 * row, tone * (1 - 0.20 * row)
    for s in (-1, 1):  # slanting pockets with a zip and a puller in the third colour
        p, q = s * x - 0.098, y - 1.140
        along, off = p * 0.30 + q * 0.954, p * 0.954 - q * 0.30
        slot = front * step(0.066, 0.062, np.abs(along))
        welt = slot * step(0.0072, 0.0060, np.abs(off))
        gap = slot * ridge(off, 0.0018)
        pull = front * step(0.0125, 0.0110, np.abs(along - 0.050)) * step(0.0034, 0.0024, np.abs(off + 0.002))
        h = h + 0.0012 * welt - 0.0012 * gap + 0.0014 * pull
        tone = tone * (1 - 0.12 * welt - 0.55 * gap)
        color = color * (1 - pull)[:, None] + look["third"] * pull[:, None]
    zh, zt, flap = _zip_line(x, y, front, 1.440, hem + 0.004)
    h, tone = h + zh, tone * zt
    snap = front * sum(step(0.0068, 0.0056, np.hypot(x - 0.004, y - at)) for at in (0.960,))
    color = color * (1 - snap)[:, None] + srgb("#d9d9d4") * snap[:, None]
    h = h + 0.0009 * snap
    tone = tone * (1 - 0.10 * trunk * step(hem + 0.05, hem, y))
    return Coat(color * tone[:, None], rough - 0.10 * snap, h)


def collar_nylon(tx, look):
    """Outside in the jacket's main colour, the lining in the second one, both quilted by a row of stitches along the edge."""
    f, b = tx.fields, tx.bind
    h, tone, rough = nylon(tx.cloth, b, 421)
    neck = b * [1, 0, 1] - [0, 0, 0.004]
    away = (f["bind_normal"] * neck).sum(1) / np.maximum(np.linalg.norm(neck, axis=1), 1e-6)
    inside = (step(0.4, 0.6, f["inside"]) * step(0.15, -0.15, away) * step(0.74, 0.84, np.abs(np.arctan2(b[:, 2] - 0.004, b[:, 0]) - math.pi / 2)))[:, None]  # not round the corner of its front edge
    row = ridge(f["level"] - 0.80, 0.022)
    color = look["jacket"] * (1 - inside) + look["second"] * inside
    return Coat(color * (tone * (1 - 0.22 * row))[:, None], rough + 0.12 * inside[:, 0], h - 0.0009 * row)


def padded_trousers(tx, look, foot=0.215, waist=1.055):
    """Padded trousers of 1990: a darker stripe down the outer side, knees in the second colour, bunched at the hem."""
    c, b, f = tx.cloth, tx.bind, tx.fields
    x, y, z = b.T
    h, tone, rough = nylon(c, b, 431)
    n = f["bind_normal"]
    outer = n[:, 0] * np.sign(x)
    beside = np.abs(np.arctan2(z - np.interp(y, [0.24, 0.55, 0.80, 1.05], [-0.010, 0.0, 0.004, 0.012]), np.abs(x) - 0.095))  # by where it is on the leg: by where the cloth looks, every fold behind is streaked
    stripe = step(0.37, 0.32, beside) * step(foot + 0.10, foot + 0.12, y)
    front = step(-0.01, 0.02, n[:, 2])
    leg = np.abs(x) - 0.1
    knee = front * step(0.0012, -0.0012, np.maximum(np.abs(leg + 0.026 + 0.12 * (y - 0.56)) - 0.046 - 0.16 * (y - 0.56), np.abs(y - 0.560 - 0.25 * leg) - 0.072))
    knee = knee * (1 - stripe) * step(0.030, 0.036, np.abs(x))  # not where the other leg begins
    color = look["trousers"] * (1 - stripe)[:, None] + look["stripe"] * stripe[:, None]
    color = color * (1 - knee)[:, None] + look["second"] * knee[:, None]
    border = ridge(beside - 0.345, 0.030) * step(foot + 0.10, foot + 0.12, y)
    rim = front * ridge(np.maximum(np.abs(leg + 0.026 + 0.12 * (y - 0.56)) - 0.046 - 0.16 * (y - 0.56), np.abs(y - 0.560 - 0.25 * leg) - 0.072), 0.0020)
    h = h - 0.0009 * border - 0.0011 * rim
    tone = tone * (1 - 0.22 * border - 0.30 * rim)
    side = np.where(np.abs(n[:, 0]) > 0.6, z - np.interp(y, [0.24, 0.55, 0.80, 1.05], [-0.012, 0.0, 0.002, 0.012]), 1.0)
    inner = ridge(side, 0.0020) * (outer < 0)
    h, tone = h - 0.0009 * inner, tone * (1 - 0.30 * inner)
    # Creases behind the knee and across the lap, bunches above the hem.
    back = step(0.02, -0.03, z)
    fold = paint.creases(b, 0.036, 437, (0.60, 1.45, 0.60), 2.6) * (0.25 + 0.9 * back * ridge(y - 0.55, 0.09) + 0.6 * ridge(y - 0.86, 0.08) + 1.1 * ridge(y - foot - 0.07, 0.07))
    h, tone = h + 0.0028 * fold, tone * (1 + 0.14 * (fold - 0.25))
    gather = np.sin(2 * np.pi * np.arctan2(z + 0.010, leg) * 0.062 / 0.015 + 2.4 * paint.noise(b, 0.024, 441)) * ridge(y - foot, 0.030)
    h, tone = h + 0.0016 * gather, tone * (1 + 0.10 * gather)
    row = ridge(y - foot - 0.018, 0.0016)
    h, tone = h - 0.0006 * row, tone * (1 - 0.18 * row)
    snow = step(0.60, 0.84, paint.grain(b, 0.013, 443) + 0.55 * step(foot + 0.06, foot, y) - 0.10) * step(foot + 0.12, foot + 0.01, y)
    color = color * tone[:, None] * (1 - 0.12 * snow)[:, None] + srgb("#e4e9f0") * (0.12 * snow)[:, None]
    return Coat(color, rough + 0.25 * snow, h)


def folded_nylon(tx, look, key="jacket", matt=0.0):
    """A folded collar or a hood of the jacket's own cloth."""
    h, tone, rough = nylon(tx.cloth, tx.bind, 425)
    row = ridge(tx.fields["edge"] - 0.0070, 0.0013)
    return Coat(look[key] * (tone * (1 - 0.18 * row))[:, None], rough + matt, (1 - matt) * h - 0.0004 * row)


def loose_hair(tx, look):
    """Long straight hair: strands that run down, paler where the sun has bleached the ends."""
    x, y, _ = tx.bind.T
    lie = np.stack([x + 0.003 * paint.noise(np.stack([x, y * 0.4], 1), 0.03, 541), y * 0.05], 1)
    strand, lock = 0.6 * paint.noise(lie, 0.0024, 543) + 0.4 * paint.noise(lie, 0.0050, 544), paint.noise(lie, 0.012, 545)
    tone = (0.84 + 0.30 * strand + 0.22 * lock) * (1 + 0.20 * step(1.50, 1.38, y))
    return Coat(np.maximum(look["hair"] * np.maximum(tone, 0.12)[:, None], 0.003), 0.78 + 0.05 * strand, 0.0006 * strand + 0.0008 * lock)


def permed_hair(tx, look):
    """Small curls all over: ropes of hair that turn over each other, bright on their backs and dark between."""
    b = tx.bind
    warp = np.stack([paint.noise(b, 0.016, 551 + k) for k in range(3)], 1) * 0.0075
    curl = 1 - np.abs(paint.noise(b + warp, 0.0105, 555))
    small = 1 - np.abs(paint.noise(b - warp, 0.0060, 557))
    strand = paint.noise(np.stack([b[:, 0] + warp[:, 1] * 2, b[:, 1] * 0.35 + warp[:, 0] * 2, b[:, 2] + warp[:, 2] * 2], 1), 0.0021, 559)
    rope = 0.65 * curl**2 + 0.35 * small**2
    tone = 0.42 + 0.72 * rope + 0.16 * strand + 0.10 * paint.noise(b, 0.030, 561)
    return Coat(np.maximum(look["hair"] * np.maximum(tone, 0.12)[:, None], 0.003), 0.86 - 0.06 * rope, 0.0020 * rope + 0.0003 * strand)


def fleece_band(tx, look):
    """A headband of smooth fleece: one colour, a narrow line in another near its lower edge."""
    f = tx.fields
    b = tx.bind
    pile = paint.noise(b, 0.0045, 451)
    line = step(0.0032, 0.0022, np.abs(f["rise_m"] + 0.020))[:, None]
    color = look["band"] * (1 - line) + look["third"] * line
    hem = ridge(tx.fields["edge"] - 0.006, 0.0014)
    return Coat(color * (1 + 0.10 * pile - 0.20 * hem + 0.05 * paint.grain(b, 0.03, 453))[:, None], np.full(len(b), 0.93), 0.00025 * pile - 0.0005 * hem)


def webbing(tx, look):
    """A belt of woven nylon."""
    e = tx.fields["edge"]
    weave = np.sin(2 * np.pi * tx.bind[:, 1] / 0.0060)
    return Coat(look["stripe"] * (0.80 + 0.10 * weave - 0.20 * ridge(e - 0.004, 0.0012))[:, None], np.full(len(e), 0.70), 0.0002 * weave)


def black_clip(tx, look):
    return Coat(srgb("#1c1d20") * (1 + 0.10 * paint.grain(tx.bind, 0.005, 461))[:, None], np.full(len(tx.rows), 0.38), np.zeros(len(tx.rows)))


def helmet_paint(tx, look):
    """Lacquered shell with a few slots for air, dark pads over the ears and a dark rubber edge."""
    f, b = tx.fields, tx.bind
    x, y, z = b.T
    up, ahead = f["up"], (z - 0.010) / np.maximum(np.hypot(x, z - 0.010), 1e-6)  # not from `turn`, which jumps by a full circle at the left ear
    pad = step(1.2, -1.2, up + 17 + 16 * step(-0.20, -0.65, ahead) + 26 * step(0.40, 0.65, ahead))
    edge = np.maximum(step(3.4, 2.4, up - f["edge_up"]), step(0.1, 0.4, f["inside"]))
    slot = np.zeros(len(x))
    for at, high, long in ((0.024, 1.722, 0.030), (0.052, 1.708, 0.026)):  # two pairs above the brow, one behind
        slot = np.maximum(slot, step(0.0055, 0.0040, np.hypot(np.maximum(np.abs(np.abs(x) - at) - 0.004, 0), np.maximum(np.abs(y - high) - long / 4, 0))) * step(0.02, 0.04, z))
    slot = np.maximum(slot, step(0.0055, 0.0040, np.hypot(np.maximum(np.abs(np.abs(x) - 0.030) - 0.003, 0), np.maximum(np.abs(y - 1.715) - 0.012, 0))) * step(-0.05, -0.07, z))
    dark = np.maximum(edge, slot)
    color = look["helmet"] * (1 - pad)[:, None] + look["pads"] * pad[:, None]
    line = ridge(up - 38 - 6 * ahead, 1.6) * (1 - pad)
    color = color * (1 - 0.8 * line)[:, None] + look["accent"] * (0.8 * line)[:, None]
    color = color * (1 - dark)[:, None] + srgb("#17181b") * dark[:, None]
    soft = np.maximum(pad, edge)
    return Coat(color * (1 + 0.04 * paint.grain(b, 0.02, 471))[:, None], 0.24 * (1 - soft) + 0.80 * soft, -0.0030 * slot - 0.0014 * ridge(pad - 0.5, 0.25) + 0.0003 * pad * paint.noise(b, 0.004, 473))


def striped_crown(tx, look):
    """A knitted cap in rings of three colours, as of the 1970s."""
    h, tone, rough = paint.rib_knit(tx.fields["turn_m"], tx.fields["rise_m"], 0.0100, 0.0064, 3)
    ring = (tx.fields["rise_m"] / 0.022) % 3
    color = np.where((ring < 1)[:, None], look["cap"], np.where((ring < 2)[:, None], look["band"], look["pompom"]))
    return Coat(color * (tone * (1 + 0.08 * paint.grain(tx.bind, 0.026, 4)))[:, None], rough, h)


def tube_jacket(tx, look, hem=0.905, cuff=0.885, pitch=0.052):
    """The fitted padded jacket of 1975: stitched across in tubes, a plain yoke, a zip, and a striped knitted band at waist and wrist."""
    b, f = tx.bind, tx.fields
    x, y, z = b.T
    arm = f.get("sleeve", f["arm"])
    front = (1 - step(0.3, 0.6, arm)) * step(-0.01, 0.015, f["bind_normal"][:, 2])
    trunk = 1 - step(0.35, 0.6, arm)
    h, tone, rough = nylon(tx.cloth, b, 501)
    yoke = 1.335 + 0.10 * np.abs(x)
    plain = trunk * step(-0.001, 0.001, y - yoke) * look.get("yoked", 1.0)
    k = ((y - hem - 0.058) / pitch) % 1
    away = np.minimum(k, 1 - k) * pitch
    puff = np.sqrt(np.clip(1 - (1 - np.clip(away / (pitch / 2), 0, 1)) ** 2, 0, 1)) * (1 - plain)
    line = ridge(away, 0.0020) * (1 - plain)
    pucker = np.exp(-away / 0.010) * np.sin(2 * np.pi * (np.arctan2(x, z) * 0.17 * trunk + tx.cloth[:, 0] * (1 - trunk)) / 0.014 + 2 * paint.noise(b, 0.03, 503)) * (1 - plain)
    h = 0.45 * h + 0.0058 * puff + 0.0009 * pucker
    tone = tone * (0.90 + 0.12 * puff - 0.26 * line + 0.05 * pucker) * (1 - 0.30 * trunk * ridge(y - yoke, 0.0018))
    color = look["jacket"] * (1 - plain)[:, None] + look["yoke"] * plain[:, None]
    for d, on in ((_side(f, z, y), trunk), ((arm - 0.50) * 0.055, step(1.18, 1.24, y))):
        sh, st = seam(d, y + z, stitch_at=None)
        h, tone = h + on * sh, tone * (1 - on * (1 - st))
    zh, metal, zt = paint._zip(x, y, front, 1.440, hem + 0.004)
    h, tone = h + zh, tone * zt
    u, _ = paint._round_the_body(tx)
    ribs = np.maximum(step(hem + 0.058, hem + 0.055, y) * (arm < 0.5), step(cuff + 0.046, cuff + 0.043, y) * (arm >= 0.5))
    rh, rt, _ = paint.rib_knit(u, y, 0.0085, 0.0062, 7)
    ring = np.floor(np.where(arm > 0.5, y - cuff, y - hem) / 0.0115).astype(int)
    knit = np.where(((ring == 1) | (ring == 3))[:, None], look["band"], np.where((ring == 2)[:, None], look["pompom"], look["rib"]))
    color = (color * tone[:, None]) * (1 - ribs)[:, None] + knit * (rt * ribs)[:, None]
    color = color * (1 - metal)[:, None] + srgb("#9a9da0") * metal[:, None]
    return Coat(color, rough * (1 - ribs) + 0.94 * ribs - 0.15 * metal, h * (1 - ribs) + rh * ribs, 0.8 * metal)


def flared_trousers(tx, look, foot=0.150):
    """Trousers of 1975: smooth over hip and thigh, a sewn crease in front, wide over the boot; no pocket shows."""
    b, f = tx.bind, tx.fields
    x, y, z = b.T
    h, tone, rough = nylon(tx.cloth, b, 511)
    leg, n = np.abs(x) - 0.1, f["bind_normal"]
    front = step(-0.01, 0.02, n[:, 2])
    crease = front * ridge(leg, 0.0022) * step(0.90, 0.80, y)
    side = np.where(np.abs(n[:, 0]) > 0.6, z - np.interp(y, [0.24, 0.55, 0.80, 1.05], [-0.012, 0.0, 0.002, 0.012]), 1.0)
    sh, st = seam(side, y, stitch_at=None)
    row = ridge(y - foot - 0.022, 0.0014)
    h = 0.6 * h + sh + 0.0011 * crease - 0.0004 * row
    tone = tone * st * (1 - 0.18 * crease) * (1 - 0.15 * row)
    wet = step(foot + 0.09, foot, y + 0.02 * paint.grain(b, 0.03, 5))
    return Coat(look["trousers"] * (tone * (1 - 0.25 * wet))[:, None], rough + 0.10, h)


def shell_jacket(tx, look, hem=0.830, cuff=0.885):
    """The matt waterproof jacket of 2015: hardly a seam, taped zips in a second colour, yoke or lower half in a third if the look has one."""
    b, f = tx.bind, tx.fields
    x, y, z = b.T
    arm = f.get("sleeve", f["arm"])
    front = (1 - step(0.3, 0.6, arm)) * step(-0.01, 0.015, f["bind_normal"][:, 2])
    trunk = 1 - step(0.35, 0.6, arm)
    even = np.stack([np.abs(x), y, z], 1)
    broad = paint.creases(even, 0.075, 521, (0.7, 1.2, 0.7), 2.0)
    fine = paint.noise(np.stack([tx.cloth[:, 0], tx.cloth[:, 1]], 1), 0.0045, 523)
    h = 0.0022 * broad + 0.00004 * fine
    tone = 1 + 0.07 * (broad - 0.3) + 0.03 * fine + 0.03 * paint.grain(even, 0.12, 525)
    split = 1.150 + 0.10 * np.abs(x) * front
    low = trunk * step(0.0008, -0.0008, y - split) * look.get("split", 0.0)
    color = look["jacket"] * (1 - low)[:, None] + look["lower"] * low[:, None]
    line = trunk * ridge(y - split, 0.0016) * look.get("split", 0.0)
    hole = step(1.18, 1.24, y) * ridge((arm - 0.50) * 0.055, 0.0020)
    side = trunk * ridge(_side(f, z, y), 0.0018)
    hems = np.maximum(trunk * ridge(y - hem - 0.026, 0.0012), step(0.5, 0.8, arm) * ridge(y - cuff - 0.040, 0.0012))
    h = h - 0.0006 * (line + hole + side) - 0.0004 * hems
    tone = tone * (1 - 0.30 * np.clip(line + hole + side, 0, 1) - 0.16 * hems)
    zips = front * step(0.0042, 0.0032, np.abs(x)) * step(hem + 0.002, hem + 0.006, y)
    for s in (-1, 1):
        for cx, cy, long, lean in ((0.105, 1.000, 0.072, 0.20),) + (((0.078, 1.270, 0.058, 0.06),) if s > 0 else ()):  # two pockets at the hip, one on the chest
            p, q = s * x - cx, y - cy
            along, off = p * lean + q, p - q * lean
            zips = np.maximum(zips, front * step(long + 0.002, long - 0.001, np.abs(along)) * step(0.0036, 0.0026, np.abs(off)))
    color = color * (1 - zips)[:, None] + look["zip"] * zips[:, None]
    tab = step(0.5, 0.8, arm) * step(0.0012, -0.0012, np.maximum(np.abs(y - cuff - 0.022) - 0.010, np.abs(z - 0.004) - 0.028)) * step(0.0, 0.2, f["bind_normal"][:, 0] * np.sign(x))
    h, tone = h + 0.0010 * tab + 0.0004 * zips, tone * (1 - 0.14 * tab)
    return Coat(color * tone[:, None], 0.72 - 0.20 * zips, h)


def shell_trousers(tx, look, foot=0.120):
    """Straight waterproof trousers of 2015: a zip down the outer thigh for air, a dark scuff patch at the inner ankle."""
    b, f = tx.bind, tx.fields
    x, y, z = b.T
    leg, n = np.abs(x) - 0.1, f["bind_normal"]
    broad = paint.creases(b, 0.070, 531, (0.7, 1.3, 0.7), 2.0)
    knee = 0.6 * step(0.02, -0.03, z) * ridge(y - 0.55, 0.09)
    h, tone = 0.0024 * broad * (0.7 + knee), 1 + 0.08 * (broad - 0.3) + 0.03 * paint.grain(b, 0.12, 533)
    patch = step(0.2, 0.5, -n[:, 0] * np.sign(x)) * step(0.0012, -0.0012, y - foot - 0.150 - 0.4 * z)
    vent = step(0.75, 0.85, n[:, 0] * np.sign(x)) * step(0.0036, 0.0026, np.abs(z - 0.010)) * step(0.60, 0.61, y) * step(0.90, 0.89, y)
    inner = ridge(np.where(np.abs(n[:, 0]) > 0.6, z - 0.002, 1.0), 0.0018) * (n[:, 0] * np.sign(x) < 0)
    row = ridge(y - foot - 0.018, 0.0013)
    color = look["trousers"] * (1 - patch)[:, None] + srgb("#1c1d21") * patch[:, None]
    color = color * (1 - vent)[:, None] + look["zip"] * vent[:, None]
    tone = tone * (1 - 0.25 * inner - 0.14 * row)
    snow = step(0.62, 0.86, paint.grain(b, 0.013, 535) + 0.50 * step(foot + 0.06, foot, y) - 0.10) * step(foot + 0.14, foot + 0.01, y)
    return Coat((color * tone[:, None]) * (1 - 0.5 * snow)[:, None] + srgb("#e4e9f0") * (0.5 * snow)[:, None], 0.74 + 0.06 * patch, h - 0.0005 * inner + 0.0004 * vent)


# --- 1990 ------------------------------------------------------------------------------------------------------------------
CALYPSO = {
    # name: jacket, its yoke and sleeves, piping and pullers, headband, trousers, their stripe, roll-neck
    "": ("#772f92", "#b4cf34", "#23a7a8", "#2a2a7c", "#772f92", "#4d206a", "#1d1c24"),
}

BAND = (15.0, 0.020, 0.074)  # a broad fleece band over hairline and ears: tilt, height, width


class Oval:
    """A clean oval round the head for a band to lie on: the skull's own outline at three heights without its bumps, never inside it.

    A band that follows hair or ears shows every dent of them as a corner."""

    def __init__(self, model: wear.Model, tilt: float, height: float, wide: float, pad: float):
        self.skull = wear.Skull(model, tilt=tilt, tuck=0.12)
        self.height, self.wide = height, wide
        rows = []
        for h in (height - wide / 2, height, height + wide / 2):
            raw = np.max([self.skull.outline(h + k, 96) for k in (-0.008, 0.0, 0.008)], 0)
            wave = np.fft.rfft(raw)
            wave[4:] = 0  # an egg, a little fuller behind, and nothing finer
            flat = np.fft.irfft(wave, 96)
            rows.append(flat + max(float(np.quantile(raw - flat, 0.97)), 0.0) + pad)
        rows[1] = np.maximum(rows[1], (rows[0] + rows[2]) / 2)
        self.table = np.array(rows)

    def radius(self, angle, h):
        """How far it is from the skull's axis at an angle (0 the person's left, a quarter ahead) and a height above the axis point."""
        angle, h = np.broadcast_arrays(np.asarray(angle, float), np.asarray(h, float))
        by = np.stack([np.interp(angle % (2 * math.pi), 2 * math.pi * np.arange(96) / 96, row, period=2 * math.pi) for row in self.table])
        t = np.clip((h - self.height) / (self.wide / 2), -1.6, 1.6)
        return by[1] + (by[2] - by[0]) / 2 * t + ((by[0] + by[2]) / 2 - by[1]) * t * t

    def place(self, p: np.ndarray):
        """Angle, height above the axis point and distance from the axis of points."""
        q = p - self.skull.centre
        x, ahead = q[..., 0], q @ self.skull.ahead
        return np.arctan2(ahead, x), q @ self.skull.up, np.hypot(x, ahead)


def fleece_oval(oval: Oval, thick: float = 0.0042, m: int = 48) -> tuple[Garment, tuple]:
    """The headband on its oval, and its light mesh: the same rings, laid by hand."""
    def made(count):
        a = 2 * math.pi * np.arange(count) / count
        rows = []
        for k, off in ((-1.0, -0.0020), (-0.94, 0.70 * thick), (-0.45, thick), (0.45, thick), (0.94, 0.70 * thick), (1.0, -0.0020)):
            h = oval.height + k * oval.wide / 2 * (1 - 0.10 * np.cos(2 * a)) + 0.0045 * np.cos(2 * a)  # narrower ahead and behind, lower over the ears
            rows.append(oval.skull.at(a, h, oval.radius(a, h) + off))
        p, f = rings(np.array(rows))
        return p, outward(p, f, oval.skull.centre)
    p, f = made(96)
    return wear.rigid(p, f, "Head"), made(m)


def curly_volume(model: wear.Model, oval: Oval, above: float = 0.020, below: float = 0.030) -> tuple[Garment, tuple, np.ndarray]:
    """The body of curly hair that a band holds back: a round crown above it, a full round mass behind and below it, pressed flat where it runs.

    All of it is one smooth surface. Curls made of it would be cut to slabs in a light mesh; they are painted on it and hang from it as strips.
    In front its edge lies under the band, so there is no gap at the temple. Also returns, for each direction, where it ends."""
    dome = wear.Dome(model, tuck=True)
    n, m = 60, 112
    a = 2 * math.pi * np.arange(m) / m
    ahead = np.sin(a)
    low = np.interp(ahead, [-1.0, -0.70, -0.40, -0.18, -0.02, 0.14, 0.32, 0.60, 1.0], [-50, -49, -46, -41, -31, -13, 2, 14, 19])  # behind the ear it climbs to the band
    low = _round(low, 6)
    share = np.linspace(0, 1, n)[:, None]
    polar = np.radians(90 + (low - 90)[None] * share)
    d = np.stack([np.cos(polar) * np.cos(a), np.sin(polar), np.cos(polar) * np.sin(a)], -1)
    skin = dome.radius(d)
    r = skin.copy()
    r[0] = r[0].mean()
    smooth = lambda q, rounds: [q := (np.vstack([np.full((1, m), q[1].mean()), q[:-1]]) + np.vstack([q[1:], q[-1:]]) + 2 * q + np.roll(q, 1, 1) + np.roll(q, -1, 1)) / 6 for _ in range(rounds)][-1]  # noqa: E731
    r = smooth(r, 24)
    r = r + np.maximum((skin - r).max() * 0.6, 0)
    _, h, _ = oval.place(dome.centre + d * r[..., None])
    up = (h - oval.height) / (oval.wide / 2)
    behind = soft_step(0.12, -0.38, ahead)[None]
    end = soft_step(0.0, 0.24, 1 - share)  # rounds off to the neck
    puff = above * soft_step(0.85, 2.1, up) * (0.80 + 0.20 * behind) + below * soft_step(-0.80, -1.70, up) * behind * np.sqrt(np.maximum(end, 0))
    r = smooth(r + 0.004 + puff, 7)
    r = np.maximum(r, skin + 0.0020)
    grid = dome.centre + d * r[..., None]
    # Below the band it stays inside the band.
    angle, h, far = oval.place(grid)
    most = oval.radius(angle, h) - 0.0022
    k = soft_step(1.16, 0.94, np.abs(h - oval.height) / (oval.wide / 2))
    grid = grid + ((np.minimum(far, most) / np.maximum(far, 1e-6) - 1) * k)[..., None] * (grid - oval.skull.centre - ((grid - oval.skull.centre) @ oval.skull.up)[..., None] * oval.skull.up)
    # Its lower edge rolls in to the neck; one never looks up into it.
    inner = [dome.centre + d[-1] * (r[-1] * (1 - t) + (skin[-1] + 0.001) * t)[:, None] + np.array([0, 1.0, 0]) * (lift * (ahead < 0.35))[:, None] for t, lift in ((0.35, -0.0035), (0.75, -0.0010), (1.0, 0.008))]
    grid = np.concatenate([grid, np.array(inner)])

    def closed(rows, columns):
        g = grid[rows][:, ::columns]
        p, f = rings(g)
        w = g.shape[1]
        p = np.concatenate([p, [grid[0].mean(0)]])
        f += [[len(p) - 1, (j + 1) % w, j] for j in range(w)]
        return p, outward(p, f, dome.centre)

    p, f = closed(list(range(1, len(grid))), 1)
    return wear.rigid(p, f, "Head"), closed([3, 9, 15, 21, 26, 31, 36, 41, 46, 51, 55, 58, 60, 62], 4), np.stack([np.degrees(np.arctan2(np.cos(a), np.sin(a))) % 360, low])


def curl(s, turn: float, rise: float, down: float, side: float = 0.0, wide: float = 0.016, amp: float = 0.0065, turns: float = 1.5, steps: int = 6, lift: float = 0.004, hang: float = 0.0) -> None:
    """One loose curl: a strip that swings from side to side and in and out as it goes `down` by so many degrees, a little to one `side`."""
    t = np.linspace(0, 1, 4 * int(math.ceil(turns)) + 1)
    phase = s.rng.uniform(0, 2 * math.pi)
    grow = np.minimum(1.0, 0.35 + 1.1 * t)
    swing = np.degrees(amp / 0.10) * np.sin(2 * math.pi * turns * t + phase) * grow
    way = np.stack([turn + side * t + swing / max(math.cos(math.radians(rise - 0.5 * down)), 0.35), rise - down * t, lift + amp * (1 + np.cos(2 * math.pi * turns * t + phase)) * grow], 1)
    s.lock(way, wide * s.rng.uniform(0.85, 1.15), "lock" if s.rng.uniform() < 0.5 else "wave", steps, 0.70, flip=s.rng.uniform() < 0.5, hang=hang)


def permed(m):
    """Curls to the collar, held off the face by a band."""
    oval = Oval(m, *BAND, pad=0.0058)
    hair, light, edge = curly_volume(m, oval)
    band, band_light = fleece_oval(oval)
    s = strands.Strips(wear.Dome(m, [hair], tuck=True), 6, hair)
    ends = lambda turn: float(np.interp(turn % 360, *(np.append(q, q[0] + k) for q, k in zip(edge[:, np.argsort(edge[0])], (360, 0)))))  # noqa: E731
    rim = lambda turn: s.below((BAND[0], BAND[1], BAND[2]), turn)  # noqa: E731
    for turn in np.linspace(96, 264, 15):  # out from under the band, over the mass behind
        for start, long in ((0.05, 0.55), (0.42, 0.60)):
            top, low = rim(turn), ends(turn)
            curl(s, turn + s.rng.uniform(-5, 5), top - start * (top - low), long * (top - low), s.rng.uniform(-6, 6), turns=1.6, lift=0.003)
    for turn in np.linspace(92, 268, 17):  # the ends, which break the lower edge
        curl(s, turn + s.rng.uniform(-3, 3), ends(turn) + 13, 15, s.rng.uniform(-5, 5), wide=0.015, amp=0.0075, turns=1.2, steps=5, lift=0.004, hang=0.012)
    for turn in np.linspace(0, 340, 18):  # the crown: up out of the band and over
        rise = rim(turn) + np.degrees(BAND[2] / 0.105) + 6
        curl(s, turn, min(rise + 24, 84), 26, s.rng.uniform(-14, 14), amp=0.0060, turns=1.5, lift=0.002)
    for sign in (1, -1):  # before the ear, where a few always get away
        for turn, long in ((60, 20), (68, 26)):
            curl(s, sign * turn, rim(sign * turn) + 2, long, sign * 3, wide=0.012, amp=0.0048, turns=1.7, steps=7, lift=0.0015)
    return hair, light, band, band_light, oval, s


def head_of_1990(f: Figurine) -> None:
    """Band, curls, face and goggles of the woman of 1990."""
    m = f.model
    hair, light, band, band_light, oval, f.strips = permed(m)
    count = lambda mesh: sum(len(q) - 2 for q in mesh[1])  # noqa: E731
    f.add(Part("hairband", "Outfit", band, (count(band_light), 150, 60), quarters((0, 1.66, 0), (0, 0.95, -0.31)), fleece_band, fields=around_head(BAND[0]), drawn=band_light, crisp=None))
    f.add(Part("hair", "Head", hair, (count(light), 340, 150), quarters((0, 1.655, -0.006)), permed_hair, share={"all": 0.66}, reach=0.012, drawn=light, crisp=None))
    f.lips = 0.80
    dress_head(f, hair=0.0, counts=(1390, 630, 306), tuck=0.12, under=[hair, band], collar=above(1.504))
    f.worn = dict(goggles=[band], tilt=BAND[0], height=BAND[1] + 0.004, wide=42.0, high=0.0275, near=0.62)


def nineties_cut(f: Figurine) -> tuple[Garment, Garment]:
    """Padded trousers bunched above the boot, and a jacket wide at shoulder and sleeve, drawn in at the waist so that the cloth hangs over it."""
    m, foot = f.model, 0.215
    tr = draped(wear.trousers, m, [(0.16, 0.019), (0.215, 0.020), (0.26, 0.038), (0.34, 0.046), (0.55, 0.045), (0.75, 0.034), (0.92, 0.018), (1.02, 0.010), (1.10, 0.008)],
                [(0.215, 1), (0.34, 1), (0.45, 0.8), (0.55, 0.9), (0.70, 0.55), (0.85, 0.45), (1.0, 0.1)], foot=foot, bend=1.1)
    tr = stuffed(tr, m, [(0.215, 0.012), (0.240, 0.026), (0.280, 0.042), (0.36, 0.045), (0.46, 0.050), (0.58, 0.054), (0.70, 0.040), (0.82, 0.024), (0.94, 0.007), (1.00, 0.005)], rolls=0.24, roll=0.072, hang=((False, 0.219, 0.10, 0.022),), most=1.25)
    tr = turned_in(soft_joints(over_boots(tr, 1990, 0.007)), foot)
    f.say("trousers draped")
    room = [(0.84, 0.036), (0.90, 0.036), (0.96, 0.038), (1.00, 0.028), (1.03, 0.022), (1.065, 0.040), (1.13, 0.056), (1.28, 0.054), (1.38, 0.044), (1.44, 0.028), (1.48, 0.016)]
    if m.person.sex < 0.5:  # wide and boxy: hardly narrower at the belt than above and below it
        room = straight(m, [(0.90, 0.420), (0.95, 0.420), (0.99, 0.400), (1.02, 0.385), (1.06, 0.450), (1.14, 0.460), (1.22, 0.445), (1.30, 0.435)], [(1.38, 0.046), (1.44, 0.028), (1.48, 0.016)])
    ja = draped(wear.jacket, m, room,
                [(0.87, 0.009), (0.918, 0.010), (0.946, 0.036), (1.00, 0.046), (1.12, 0.048), (1.32, 0.052), (1.40, 0.046), (1.44, 0.036)],
                [(0.88, 0.05), (0.97, 0.07), (1.03, 0.05), (1.08, 0.22), (1.18, 0.20), (1.30, 0.12), (1.42, 0.06)], 0.22, hem=0.945, waist=1.02, hem_hold=1.0, bend=0.8, under=[(tr.points, tr.tris)])
    ja = stuffed(ja, m, [(h, k * float(np.interp(h, [1.03, 1.05, 1.16, 1.22, 1.32, 1.40], [0.70, 0.95, 0.95, 0.70, 0.60, 0.90]))) for h, k in room], [(0.885, 0.004), (0.922, 0.008), (0.948, 0.038), (1.00, 0.046), (1.12, 0.045), (1.30, 0.052), (1.40, 0.046), (1.45, 0.026)], rolls=0.17,
                 hang=((False, 1.022, 0.14, 0.046), (True, 0.935, 0.09, 0.010)))
    ja = hangs_free(ja, 1.045, 1.360)
    ja = soft_joints(wear.easy(ja))
    f.say("jacket draped")
    return tr, ja


def calypso() -> Figurine:
    """A woman of 1990: a padded jacket in violet and lime, gathered at waist and hip, padded trousers bunched above white rear-entry boots, a broad headband with goggles on it."""
    woman = people.Person("Calypso", 0.0, muscle=0.34, weight=0.44, cup=0.45, stature=1.71,
                          head_scale=0.98, face=(("head/head-oval", 0.40), ("head/head-round", 0.20), ("nose/nose-scale-vert-incr", 0.20), ("nose/nose-point-up", 0.20), ("mouth/mouth-scale-horiz-incr", 0.25), ("mouth/mouth-lowerlip-volume-incr", 0.60),
                                                 ("mouth/mouth-upperlip-volume-incr", 0.50), *both("cheek/#-cheek-volume-incr", 0.20), *both("eyes/#-eye-scale-incr", 0.25), *GRACE, *WARMTH),
                          skin="young_caucasian_female/young_lightskinned_female_diffuse.png", eye="brown")
    base = dict(eyes=srgb("#4e3b28"), hair=srgb("#4a2c1a"), stubble=0.0, lines=0.14, freckles=0.20, tan_line=0.40, cold=0.80, skin_tint=np.array([0.70, 0.54, 0.42]),
                lips=np.array([0.86, 0.46, 0.50]), lip_calm=0.16, brow=0.98, brow_width=0.0050, brow_lift=0.0)
    f = dressed("Calypso", woman, base, CALYPSO, ("jacket", "second", "third", "band", "trousers", "stripe", "sweater"))
    m = f.model
    tr, ja = nineties_cut(f)
    folds = dict(bend=1.30, fold=0.18, seams=0.022)
    f.add(Part("jacket", "Outfit", ja, (1410, 720, 365), jacket_panels, colour_block_jacket, cut_side={2: (-1, -0.35, -0.1)}, both_sides=(2,), reach=0.045, keep=armpits, **folds))
    f.add(Part("collar", "Outfit", open_collar(ja), (300, 110, 44), collar_faces, collar_nylon, reach=0.010))
    roll = wear.roll_neck(m, low=1.440, high=1.530)
    f.add(Part("roll", "Outfit", roll, (120, 58, 32), front_back, paint.roll_collar, fields=neck_axis))
    waist = wear.belt(m, ja, height=1.016, wide=0.032)
    f.add(Part("belt", "Outfit", waist["belt"], (140, 68, 34), front_back, webbing, share={"all": 0.8}, reach=0.010))
    f.add(Part("clip", "Outfit", waist["buckle"], (40, 20, 12), all_one, black_clip, share={"all": 1.0}, reach=0.006, subdivide=0))
    f.add(Part("trousers", "Outfit", wear.trimmed(tr, lambda c: c[:, 1] < 0.990, lambda p: 0.010 * step(0.930, 0.958, p[:, 1])), (980, 480, 230), legs, padded_trousers, both_sides=(0, 1), keep=shins, **folds))
    head_of_1990(f)
    kit.dress(f, "Nineties", "first", **f.worn)
    return f


# --- people and their clothes in the other years -------------------------------------------------------------------------------
FOLDS = dict(bend=1.25, fold=0.18, seams=0.022)
WOMAN, MAN = "young_caucasian_female/young_lightskinned_female_diffuse.png", "young_caucasian_male/young_lightskinned_male_diffuse.png"


def all_one(c, n, part):
    return np.zeros(len(c), int)


def put_on(f: Figurine, tr: Garment, ja: Garment, coat, legs_paint, cut: float = 0.930, hidden=(0.850, 0.895), counts=((1500, 760, 380), (820, 430, 220))) -> None:
    """Jacket and trousers as parts; of the trousers only what the jacket leaves to be seen."""
    f.add(Part("jacket", "Outfit", ja, counts[0], jacket_panels, coat, cut_side={2: (-1, -0.35, -0.1)}, both_sides=(2,), reach=0.045, keep=armpits, **FOLDS))
    f.add(Part("trousers", "Outfit", wear.trimmed(tr, lambda c: c[:, 1] < cut, lambda p: 0.024 * step(*hidden, p[:, 1])), counts[1], legs, legs_paint, both_sides=(0, 1), keep=crotch, **FOLDS))


def striped_cap(f: Figurine, **cut) -> wear.Cap:
    """The knitted cap of the 1970s: higher than the ones before, in rings of three colours."""
    cap = knitted(f, **{"pompom": 0.026, "air": 0.056, "cuff": 0.044, "slouch": 0.010, **cut})
    next(p for p in f.parts if p.name == "crown").paint = striped_crown
    return cap


BOLERO = {
    # name: jacket, its yoke and sleeves, piping and pullers, trousers, their stripe, roll-neck, cap, its band, bobble
    "": ("#22315c", "#b52a26", "#2a9aa0", "#22315c", "#161f3c", "#d9d4c6", "#7a1f35", "#d9d4c6", "#7a1f35"),
}


def bolero() -> Figurine:
    """A man of 1990: the padded jacket in navy and red, padded navy trousers, red boots, a bobble cap with goggles on it."""
    man = people.Person("Bolero", 1.0, age=0.22, muscle=0.55, weight=0.56, stature=1.735,
                        head_scale=1.0, face=(("head/head-oval", 0.30), ("head/head-rectangular", 0.20), ("nose/nose-scale-depth-incr", 0.20), ("nose/nose-hump-incr", 0.10), ("mouth/mouth-scale-horiz-incr", 0.35), *both("cheek/#-cheek-bones-incr", 0.25), *JAW, *GRIN), skin=MAN, eye="brown")
    base = dict(eyes=srgb("#54452f"), hair=srgb("#2e2118"), stubble=0.42, skin_tint=np.array([0.70, 0.55, 0.43]), cold=0.80, tan_line=0.55, lines=0.40, brow_lift=-0.0020, brow_arch=0.0030, brow_width=0.0058)
    f = dressed("Bolero", man, base, BOLERO, ("jacket", "second", "third", "trousers", "stripe", "sweater", "cap", "band", "pompom"))
    m = f.model
    tr, ja = nineties_cut(f)
    put_on(f, tr, ja, colour_block_jacket, padded_trousers, cut=0.990, hidden=(0.920, 0.958))
    f.add(Part("collar", "Outfit", open_collar(ja), (300, 110, 44), collar_faces, collar_nylon, reach=0.010))
    f.add(Part("roll", "Outfit", wear.roll_neck(m), (112, 56, 30), front_back, paint.roll_collar, fields=neck_axis))
    cap = knitted(f, seed=3, pompom=0.032, cuff=0.050)
    dress_head(f, cap=cap, collar=above(1.506))
    f.strips = short(m)[1]
    kit.dress(f, "NinetiesRed", "second", goggles=[cap.parts["band"], cap.parts["crown"]], tilt=13.0, height=cap.low + 0.050)
    return f


def seventies_cut(f: Figurine, wide: float = 0.0) -> tuple[Garment, Garment]:
    """Trousers close at hip and thigh that widen from the knee and fall over the boot, and a short fitted padded jacket on a knitted waistband."""
    m, foot = f.model, 0.150
    tr = draped(wear.trousers, m, [(0.10, 0.058), (0.15, 0.060), (0.24, 0.054), (0.32, 0.044), (0.45, 0.024), (0.55, 0.015), (0.75, 0.012), (0.92, 0.012), (1.02, 0.010), (1.10, 0.008)],
                [(0.15, 0.3), (0.30, 0.3), (0.45, 0.4), (0.55, 0.6), (0.70, 0.3), (0.85, 0.25), (1.0, 0.1)], foot=foot, bend=2.0)
    tr = stuffed(tr, m, [(0.15, 0.046), (0.24, 0.044), (0.32, 0.034), (0.45, 0.019), (0.55, 0.013), (0.75, 0.011), (0.92, 0.010), (1.00, 0.006)])
    tr = turned_in(soft_joints(over_boots(tr, 1975, 0.009)), foot)
    f.say("trousers draped")
    room = [(0.88, 0.016), (0.93, 0.018), (0.97, 0.026), (1.03, 0.024 + wide), (1.09, 0.020 + wide), (1.18, 0.026 + wide), (1.32, 0.028), (1.42, 0.022), (1.48, 0.013)]
    if m.person.sex < 0.5:  # slim, but nearly straight from the chest to the waistband on the hip
        room = straight(m, [(0.88, 0.383), (0.94, 0.392), (0.99, 0.380), (1.04, 0.355), (1.10, 0.332), (1.16, 0.325), (1.24, 0.332), (1.30, 0.338)], [(1.42, 0.023), (1.48, 0.013)])
    ja = draped(wear.jacket, m, room, [(0.87, 0.007), (0.90, 0.009), (0.93, 0.024), (1.12, 0.027), (1.35, 0.028), (1.42, 0.023)],
                [(0.91, 0.02), (1.0, 0.07), (1.2, 0.05), (1.4, 0.03)], 0.09, hem=0.905, waist=None, hem_hold=0.8, bend=2.2, under=[(tr.points, tr.tris)])
    ja = stuffed(ja, m, [(h, 0.75 * k) for h, k in room], [(0.885, 0.004), (0.918, 0.007), (0.945, 0.020), (1.12, 0.025), (1.35, 0.026), (1.42, 0.021)], rolls=0.10, roll=0.052, hang=((False, 0.955, 0.09, 0.012),))
    ja = hangs_free(ja, 0.985, 1.350)
    ja = soft_joints(wear.easy(ja))
    f.say("jacket draped")
    return tr, ja


MARIGOLD = {
    # name: jacket, its yoke, waistband, two rings in it, trousers, roll-neck, cap (first of its three rings)
    "": ("#5d50a0", "#5d50a0", "#d9a12c", "#8a2f1c", "#c8641f", "#5d50a0", "#a8321f", "#d9a12c"),
}


def marigold() -> Figurine:
    """A woman of 1975: a violet stitched jacket and flared trousers of one cloth, orange and brown rings at the waist and on the cap, long hair in the wind."""
    woman = people.Person("Marigold", 0.0, muscle=0.32, weight=0.38, cup=0.42, stature=1.705,
                          head_scale=0.98, face=(("head/head-oval", 0.65), ("nose/nose-scale-vert-incr", 0.15), ("nose/nose-curve-concave", 0.25), ("mouth/mouth-scale-horiz-incr", 0.35), ("mouth/mouth-lowerlip-volume-incr", 0.45), ("mouth/mouth-upperlip-volume-incr", 0.40),
                                                 *both("eyes/#-eye-scale-incr", 0.30), *GRACE, *WARMTH), skin=WOMAN)
    base = dict(eyes=srgb("#5a6b52"), hair=srgb("#5b3a20"), stubble=0.0, lines=0.12, freckles=0.45, tan_line=0.35, cold=0.85, skin_tint=np.array([0.74, 0.58, 0.46]),
                lips=np.array([0.86, 0.60, 0.58]), lip_calm=0.30, brow=0.92, brow_width=0.0038, brow_lift=0.0)
    f = dressed("Marigold", woman, base, MARIGOLD, ("jacket", "yoke", "rib", "band", "pompom", "trousers", "sweater", "cap"))
    m = f.model
    tr, ja = seventies_cut(f)
    put_on(f, tr, ja, tube_jacket, flared_trousers, cut=0.950, hidden=(0.875, 0.915))
    roll = wear.roll_neck(m, low=1.440, high=1.522)
    f.add(Part("collar", "Outfit", wear.fold_collar(m, ja, roll=roll, fall=0.058, point=0.034), (400, 124, 48), collar_sides, folded_nylon, share={0: 1.0, 1: 0.6}, reach=0.012))
    f.add(Part("roll", "Outfit", roll, (120, 58, 32), front_back, paint.roll_collar, fields=neck_axis))
    cap = striped_cap(f, seed=4)
    f.add(Part("hair", "Head", long_hair(m, ja), (420, 180, 70), front_back, loose_hair, share={"all": 0.6}, reach=0.010, fold=0.3))
    f.lips = 0.78
    dress_head(f, hair=0.004, counts=(1420, 640, 310), cap=cap, collar=above(1.496))
    kit.dress(f, "Seventies", "third", goggles=[cap.parts["band"], cap.parts["crown"]], tilt=13.0, height=cap.low + 0.048)
    return f


RALLY = {
    # name: jacket, its yoke, waistband, two rings in it, trousers, roll-neck
    "": ("#1f2a4a", "#d9a92c", "#1f2a4a", "#d9a92c", "#e4dfd0", "#2a57a5", "#e4dfd0"),
}


def rally() -> Figurine:
    """A man of 1975: a short navy jacket with a yellow yoke, blue flared trousers, full hair and nothing on it."""
    man = people.Person("Rally", 1.0, muscle=0.52, weight=0.44, stature=1.730,
                        head_scale=1.0, face=(("head/head-oval", 0.40), ("nose/nose-scale-vert-incr", 0.15), ("nose/nose-point-up", 0.20), ("mouth/mouth-scale-horiz-incr", 0.40), ("mouth/mouth-lowerlip-volume-incr", 0.25), *both("cheek/#-cheek-volume-decr", 0.20), *JAW, *GRIN), skin=MAN, eye="brown")
    base = dict(eyes=srgb("#4f4230"), hair=srgb("#35241a"), stubble=0.22, skin_tint=np.array([0.74, 0.58, 0.46]), cold=0.90, tan_line=0.20, lines=0.22, brow_lift=-0.0012, brow_arch=0.0034, brow_width=0.0060)
    f = dressed("Rally", man, base, RALLY, ("jacket", "yoke", "rib", "band", "pompom", "trousers", "sweater"))
    m = f.model
    tr, ja = seventies_cut(f, 0.004)
    put_on(f, tr, ja, tube_jacket, flared_trousers, cut=0.950, hidden=(0.875, 0.915))
    roll = wear.roll_neck(m, high=1.522)
    f.add(Part("collar", "Outfit", wear.fold_collar(m, ja, roll=roll, fall=0.066, point=0.044), (400, 124, 48), collar_sides, partial(folded_nylon, key="yoke"), share={0: 1.0, 1: 0.6}, reach=0.012))
    f.add(Part("roll", "Outfit", roll, (120, 58, 32), front_back, paint.roll_collar, fields=neck_axis))
    hair = wear.hairdo(m, length=0.10, volume=0.0210, wave=0.0030, part_side=0.45, seed=8)  # over the ears and down to the collar
    f.strips = strands.Strips(wear.Dome(m, [hair], tuck=True), 8, hair)
    strands.parted(f.strips)
    f.add(Part("hair", "Head", hair, (760, 330, 140), quarters((0, 1.655, -0.006)), paint.hair_piece, share={"all": 0.66}, reach=0.012, fold=0.35))
    dress_head(f, hair=0.0, tuck=0.30, under=[hair], collar=above(1.496))
    kit.dress(f, "Seventies", "first")
    return f


def teens_cut(f: Figurine) -> tuple[Garment, Garment]:
    """A smooth jacket down over the seat and straight trousers that fall over the boot to the instep."""
    m, foot = f.model, 0.135
    tr = draped(wear.trousers, m, [(0.10, 0.048), (0.16, 0.050), (0.24, 0.048), (0.34, 0.040), (0.55, 0.030), (0.75, 0.030), (0.92, 0.026), (1.02, 0.014), (1.10, 0.010)],
                [(0.14, 0.4), (0.30, 0.6), (0.45, 0.6), (0.55, 0.8), (0.70, 0.45), (0.85, 0.35), (1.0, 0.1)], foot=foot, bend=2.6)
    tr = stuffed(tr, m, [(0.135, 0.040), (0.24, 0.040), (0.34, 0.032), (0.55, 0.024), (0.75, 0.024), (0.92, 0.018), (1.00, 0.008)], rolls=0.12)
    tr = turned_in(soft_joints(over_boots(tr, 2015, 0.009)), foot)
    f.say("trousers draped")
    room = [(0.80, 0.036), (0.90, 0.036), (0.97, 0.034), (1.03, 0.034), (1.09, 0.032), (1.18, 0.036), (1.32, 0.034), (1.42, 0.022), (1.48, 0.013)]
    if m.person.sex < 0.5:  # straight, a hand's breadth narrower at the waist than at the hem
        room = straight(m, [(0.82, 0.420), (0.94, 0.420), (0.99, 0.405), (1.04, 0.385), (1.10, 0.365), (1.16, 0.355), (1.24, 0.358), (1.30, 0.362)], [(1.42, 0.024), (1.48, 0.013)])
    ja = draped(wear.jacket, m, room, [(0.87, 0.012), (0.90, 0.016), (0.93, 0.026), (1.12, 0.032), (1.35, 0.032), (1.42, 0.025)],
                [(0.84, 0.03), (1.0, 0.06), (1.2, 0.06), (1.4, 0.03)], 0.11, hem=0.830, waist=None, bend=3.0, under=[(tr.points, tr.tris)])
    ja = stuffed(ja, m, [(h, 0.75 * k) for h, k in room], [(0.885, 0.010), (0.93, 0.020), (1.12, 0.026), (1.35, 0.027), (1.42, 0.021)], rolls=0.10)
    ja = hangs_free(ja, 0.860, 1.350)
    ja = soft_joints(wear.easy(ja))
    f.say("jacket draped")
    return tr, ja


def teens_head(f: Figurine, ja: Garment, design: str, tresses: bool) -> None:
    """Hood on the back, high zipped collar, helmet with goggles on it, chin strap, and long hair below it."""
    m = f.model
    hood = wear.hood_down(m, ja)
    f.add(Part("hood", "Outfit", hood, (300, 124, 48), lambda c, n, p: (n[:, 1] < -0.15).astype(int), partial(folded_nylon, matt=0.30), share={1: 0.5}, **FOLDS))
    f.add(Part("collar", "Outfit", wear.neck_band(m, ja, high=0.046, wide=0.0060, lean=0.014), (240, 84, 32), front_back, partial(folded_nylon, matt=0.30), reach=0.010))
    shell = helmet(m)
    f.add(Part("helmet", "Outfit", shell, (640, 260, 104), quarters((0, 1.655, 0.0)), helmet_paint, share={"all": 0.9}, reach=0.010, subdivide=1))
    if tresses:
        f.add(Part("hair", "Head", long_hair(m, ja, hood, low=1.360, wide=0.062), (380, 170, 66), front_back, loose_hair, share={"all": 0.6}, reach=0.010, fold=0.3))
    dress_head(f, hair=0.002, counts=(1420, 640, 310), tuck=0.15, under=[shell])
    kit.dress(f, "Teens", design, goggles=[shell], tilt=10.0)
    for k in range(3):
        kit.chin_strap(m, f.bits[k], k)


TEENS = ("jacket", "lower", "zip", "trousers", "helmet", "pads", "accent")
FROST = {
    # name: jacket, its lower half (where there is one), zips, trousers, helmet, its pads, its line
    "": ("#e2e4e6", "#e2e4e6", "#c9287a", "#1f2024", "#e8e9ea", "#2a2b30", "#c9287a"),
}
EMBER = {
    "": ("#d9541e", "#d9541e", "#1c1d21", "#3a3d42", "#1e1f23", "#2a2b30", "#8f9399"),
}


def frost() -> Figurine:
    """A woman of 2015: a white jacket with pink zips, black trousers, a white helmet, fair hair down her back, short wide skis."""
    woman = people.Person("Frost", 0.0, muscle=0.36, weight=0.42, cup=0.45, stature=1.715,
                          head_scale=0.98, face=(("head/head-oval", 0.35), ("head/head-diamond", 0.25), ("nose/nose-point-up", 0.35), ("mouth/mouth-scale-horiz-incr", 0.35), ("mouth/mouth-lowerlip-volume-incr", 0.55), ("mouth/mouth-upperlip-volume-incr", 0.50),
                                                 *both("cheek/#-cheek-bones-incr", 0.15), *both("eyes/#-eye-scale-incr", 0.30), *GRACE, *WARMTH), skin=WOMAN)
    base = dict(eyes=srgb("#4d6f86"), hair=srgb("#a88250"), stubble=0.0, lines=0.10, freckles=0.25, tan_line=0.30, cold=0.90, skin_tint=np.array([0.78, 0.62, 0.51]),
                lips=np.array([0.86, 0.54, 0.54]), lip_calm=0.24, brow=0.92, brow_width=0.0044, brow_lift=0.0)
    f = dressed("Frost", woman, base, FROST, TEENS)
    tr, ja = teens_cut(f)
    put_on(f, tr, ja, shell_jacket, shell_trousers, cut=0.900, hidden=(0.815, 0.860))
    f.lips = 0.80
    teens_head(f, ja, "third", True)
    return f


def ember() -> Figurine:
    """A man of 2015: an orange jacket, dark grey trousers, a black helmet, short wide skis."""
    man = people.Person("Ember", 1.0, age=0.10, muscle=0.58, weight=0.52, stature=1.740,
                        head_scale=1.0, face=(("head/head-rectangular", 0.25), ("head/head-oval", 0.25), ("nose/nose-scale-depth-incr", 0.15), ("mouth/mouth-scale-horiz-incr", 0.35), ("chin/chin-width-incr", 0.15), *both("cheek/#-cheek-bones-incr", 0.20), *JAW, *EASE), skin=MAN)
    base = dict(eyes=srgb("#56707c"), hair=srgb("#4a3420"), stubble=0.55, skin_tint=np.array([0.75, 0.60, 0.48]), cold=0.90, tan_line=0.40, lines=0.28, brow_lift=-0.0020, brow_arch=0.0028, brow_width=0.0056)
    f = dressed("Ember", man, base, EMBER, TEENS)
    tr, ja = teens_cut(f)
    put_on(f, tr, ja, shell_jacket, shell_trousers, cut=0.900, hidden=(0.815, 0.860))
    teens_head(f, ja, "first", False)
    return f


OUTFITS = {"Calypso": calypso, "Bolero": bolero, "Marigold": marigold, "Rally": rally, "Frost": frost, "Ember": ember}
WORN = ("Nineties", "NinetiesRed", "Seventies", "Teens")  # the kits the people above wear: only their sheets are made
