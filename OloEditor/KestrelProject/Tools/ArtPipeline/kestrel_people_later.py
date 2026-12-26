"""KESTREL's guests of 1975, 1990 and 2015 (#2353), one recipe each: a person, clothes and colours. Runs inside Blender.

Sources, photographs and what must not appear yet: OloEditor/KestrelProject/docs/content/reference/ski-clothes-1975-1990-2015.md. The bodies, the rig and the way
clothes are cut and draped are those of the people of the 1950s (kestrel_people_wear); what those years did not have is here and in
kestrel_people_later_gear."""

from __future__ import annotations

import math

import numpy as np

import kestrel_people_body as people
import kestrel_people_hair as strands
import kestrel_people_later_gear as kit
import kestrel_people_paint as paint
import kestrel_people_wear as wear
from kestrel_people import Figurine, Part, front_back, jacket_panels, legs, quarters
from kestrel_people_body import INDEX, JOINT_NAMES
from kestrel_people_outfits import GRACE, WARMTH, above, armpits, around_head, both, crotch, draped, dress_head, dressed, neck_axis
from kestrel_people_paint import Coat, ridge, seam, srgb, step
from kestrel_people_wear import Garment, _rims, _round, outward, rings, soft_step


# --- cut --------------------------------------------------------------------------------------------------------------
def over_boots(trousers: Garment, boot: Garment, gap: float = 0.005) -> Garment:
    """Trousers that end outside a plastic boot: pushed clear of its cuff in the fitting pose, on both legs."""
    cuffs = [(g.points, g.tris) for g in (boot, wear.mirrored(boot))]
    points = trousers.points
    e = wear.edges_of(trousers.tris)
    for _ in range(3):
        points = wear.push_out(points, wear.normals(points, trousers.tris), cuffs, gap)
    low = soft_step(0.36, 0.30, trousers.bind[:, 1])[:, None]
    points = points * (1 - low) + wear.smooth_field(points, e, 2) * low
    points = wear.push_out(points, wear.normals(points, trousers.tris), cuffs, gap * 0.8)
    return Garment(points, trousers.faces, trousers.weights, wear.to_bind(points, trousers.weights), trousers.fields)


def turned_in(g: Garment, near: float, deep: float = 0.016, down: float = 0.006) -> Garment:
    """Trousers whose hems at the height `near` are turned in, so that one never looks up a trouser leg: over the edge, in to the boot, and up inside."""
    bind, faces, weights = [g.bind], list(g.faces), [g.weights]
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


def open_collar(under: Garment, high: float = 0.058, gap: float = 0.24, spread: float = 0.016, thick: float = 0.0085) -> Garment:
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
    for k, off, lining in ((-0.22, 0.45, 0), (0.0, 0.52, 0), (0.30, 0.62, 0), (0.62, 0.58, 0), (0.88, 0.48, 0), (1.0, 0.18, 0), (1.02, -0.10, 1), (0.92, -0.42, 1), (0.60, -0.52, 1), (0.25, -0.48, 1), (-0.18, -0.42, 1)):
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


# --- cloth ---------------------------------------------------------------------------------------------------------------
def nylon(c: np.ndarray, b: np.ndarray, seed: int = 0):
    """Thin proofed nylon over wadding: a weave too fine to see, crackled by many small sharp wrinkles, with a soft shine."""
    even = np.stack([np.abs(b[:, 0]), b[:, 1], b[:, 2]], 1)
    crackle = paint.creases(even, 0.017, seed + 1, (0.8, 1.25, 0.8), 3.6)
    broad = paint.creases(even, 0.046, seed + 3, (0.7, 1.35, 0.7), 2.2)
    rib = np.maximum(np.sin(2 * np.pi * c[:, 0] / 0.0060), np.sin(2 * np.pi * c[:, 1] / 0.0060))
    height = 0.0010 * crackle + 0.0024 * broad + 0.00003 * rib
    tone = 1 + 0.10 * (crackle - 0.3) + 0.09 * (broad - 0.3) + 0.03 * paint.grain(even, 0.12, seed + 5)
    return height, tone, 0.42 - 0.06 * broad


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


def colour_block_jacket(tx, look, hem=0.885, waist=1.030, cuff=0.885):
    """The padded jacket of 1990: yoke and sleeves in a second colour, a piping of a third between them, gathered at waist and cuffs, slanting zipped pockets."""
    c, b, f = tx.cloth, tx.bind, tx.fields
    x, y, z = b.T
    arm = f["arm"]
    front = (1 - step(0.3, 0.6, arm)) * step(-0.01, 0.015, f["bind_normal"][:, 2])
    trunk = 1 - step(0.35, 0.6, arm)
    h, tone, rough = nylon(c, b, 401)
    side = np.abs(x)
    # The yoke comes down from the throat to the armhole in front and lies level behind; the sleeve is of its colour to the forearm.
    yoke = np.where(front > 0.5, 1.392 - 0.42 * np.clip(side - 0.045, 0, 1), 1.352 - 0.10 * side)
    line = (y - yoke) * trunk + (1 - trunk) * np.minimum(0.05, y - 0.945)
    second = step(-0.0008, 0.0008, line)
    piped = ridge(y - yoke, 0.0034) * trunk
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
        h, tone = h + 0.0017 * gather, tone * (1 + 0.10 * gather)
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
    snap = front * sum(step(0.0068, 0.0056, np.hypot(x - 0.004, y - at)) for at in (0.905, 1.400))
    color = color * (1 - snap)[:, None] + srgb("#d9d9d4") * snap[:, None]
    h = h + 0.0009 * snap
    tone = tone * (1 - 0.10 * trunk * step(hem + 0.05, hem, y))
    return Coat(color * tone[:, None], rough - 0.10 * snap, h)


def collar_nylon(tx, look):
    """Outside in the jacket's main colour, the lining in the second one, both quilted by a row of stitches along the edge."""
    f, b = tx.fields, tx.bind
    h, tone, rough = nylon(tx.cloth, b, 421)
    inside = step(0.4, 0.6, f["inside"])[:, None]
    row = ridge(f["level"] - 0.80, 0.022)
    color = look["jacket"] * (1 - inside) + look["second"] * inside
    return Coat(color * (tone * (1 - 0.22 * row))[:, None], rough + 0.12 * inside[:, 0], h - 0.0009 * row)


def padded_trousers(tx, look, foot=0.262, waist=1.055):
    """Padded trousers of 1990: a darker stripe down the outer side, knees in the second colour, bunched at the hem."""
    c, b, f = tx.cloth, tx.bind, tx.fields
    x, y, z = b.T
    h, tone, rough = nylon(c, b, 431)
    n = f["bind_normal"]
    outer = n[:, 0] * np.sign(x)
    stripe = step(0.70, 0.78, outer) * step(foot + 0.10, foot + 0.12, y)
    front = step(-0.01, 0.02, n[:, 2])
    leg = np.abs(x) - 0.1
    knee = front * step(0.0012, -0.0012, np.maximum(np.abs(leg + 0.006) - 0.050 - 0.10 * (y - 0.56), np.abs(y - 0.555) - 0.075))
    knee = knee * (1 - stripe)
    color = look["trousers"] * (1 - stripe)[:, None] + look["stripe"] * stripe[:, None]
    color = color * (1 - knee)[:, None] + look["second"] * knee[:, None]
    border = ridge(outer - 0.74, 0.030) * step(foot + 0.10, foot + 0.12, y)
    rim = front * ridge(np.maximum(np.abs(leg + 0.006) - 0.050 - 0.10 * (y - 0.56), np.abs(y - 0.555) - 0.075), 0.0020)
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
    color = color * tone[:, None] * (1 - 0.45 * snow)[:, None] + srgb("#e4e9f0") * (0.45 * snow)[:, None]
    return Coat(color, rough + 0.25 * snow, h)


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
    arm = f["arm"]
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
    arm = f["arm"]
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
    "": ("#6a35a0", "#b9d233", "#23a7a8", "#2a2a7c", "#6a35a0", "#45237a", "#1d1c24"),
}

BAND = (17.0, 0.024, 0.078)  # a broad fleece band over hairline and ears: tilt, height, width


def permed(m):
    """Curls to the collar with much air in them, held off the brow by a band."""
    hair = wear.hairdo(m, length=1.0, volume=0.0400, wave=0.0052, seed=6, band=BAND, curl=0.0150)
    s = strands.Strips(wear.Dome(m, [hair], tuck=True), 6, hair)
    strands.waves(s, BAND)
    return hair, wear.head_band(m, hair, wide=BAND[2], tilt=BAND[0], height=BAND[1]), s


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
    boot = kit.plastic_boot(1990)["cuff"]
    foot = 0.262
    tr = draped(wear.trousers, m, [(0.16, 0.020), (0.262, 0.024), (0.30, 0.040), (0.36, 0.050), (0.55, 0.045), (0.75, 0.042), (0.92, 0.036), (1.02, 0.020), (1.10, 0.012)],
                [(0.262, 1), (0.36, 1), (0.45, 0.8), (0.55, 0.9), (0.70, 0.55), (0.85, 0.45), (1.0, 0.1)], foot=foot, bend=1.1)
    tr = turned_in(over_boots(tr, boot), foot)
    f.say("trousers draped")
    ja = draped(wear.jacket, m, [(0.84, 0.036), (0.90, 0.036), (0.96, 0.038), (1.00, 0.028), (1.03, 0.022), (1.065, 0.040), (1.13, 0.056), (1.28, 0.054), (1.38, 0.044), (1.44, 0.028), (1.48, 0.016)],
                [(0.87, 0.011), (0.90, 0.012), (0.925, 0.034), (1.00, 0.046), (1.12, 0.048), (1.32, 0.052), (1.40, 0.046), (1.44, 0.036)],
                [(0.88, 0.05), (0.97, 0.07), (1.03, 0.05), (1.08, 0.22), (1.18, 0.20), (1.30, 0.12), (1.42, 0.06)], 0.22, hem=0.885, waist=1.03, hem_hold=0.5, bend=0.8, under=[(tr.points, tr.tris)])
    ja = wear.easy(ja)
    f.say("jacket draped")
    folds = dict(bend=1.30, fold=0.18, seams=0.022)
    f.add(Part("jacket", "Outfit", ja, (1500, 760, 380), jacket_panels, colour_block_jacket, cut_side={2: (-1, -0.35, -0.1)}, both_sides=(2,), reach=0.045, keep=armpits, **folds))
    f.add(Part("collar", "Outfit", open_collar(ja), (300, 110, 44), lambda c, n, p: np.where((n * (c * [1, 0, 1] - [0, 0, 0.004])).sum(1) > 0, 0, 1), collar_nylon, reach=0.010))
    roll = wear.roll_neck(m, low=1.440, high=1.530)
    f.add(Part("roll", "Outfit", roll, (120, 58, 32), front_back, paint.roll_collar, fields=neck_axis))
    waist = wear.belt(m, ja, height=1.03, wide=0.036)
    f.add(Part("belt", "Outfit", waist["belt"], (140, 68, 34), front_back, webbing, share={"all": 0.8}, reach=0.010))
    f.add(Part("clip", "Outfit", waist["buckle"], (40, 20, 12), lambda c, n, p: np.zeros(len(c), int), black_clip, share={"all": 1.0}, reach=0.006, subdivide=0))
    f.add(Part("trousers", "Outfit", wear.trimmed(tr, lambda c: c[:, 1] < 0.940, lambda p: 0.024 * step(0.860, 0.905, p[:, 1])), (900, 460, 230), legs, padded_trousers, both_sides=(0, 1), keep=crotch, **folds))
    hair, band, f.strips = permed(m)
    f.add(Part("hairband", "Outfit", band, (320, 110, 44), quarters((0, 1.66, 0), (0, 0.95, -0.31)), fleece_band, fields=around_head(BAND[0])))
    f.add(Part("hair", "Head", hair, (900, 390, 160), quarters((0, 1.655, -0.006)), paint.hair_piece, share={"all": 0.66}, reach=0.014, fold=0.35))
    f.lips = 0.80
    dress_head(f, hair=0.0, counts=(1420, 640, 310), tuck=0.15, under=[hair, band], collar=above(1.504))
    kit.dress(f, "Nineties", "first", goggles=[band, hair], tilt=BAND[0], height=BAND[1])
    return f


OUTFITS = {"Calypso": calypso}
WORN = ("Nineties",)  # the kits the people above wear: only their sheets are made
