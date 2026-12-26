"""KESTREL's snowboarders of 1990 and 2015 (#2353): boards, bindings, soft boots, and two people who wear them.

Sources: OloEditor/KestrelProject/docs/content/reference/ski-clothes-1975-1990-2015.md. Own designs, without any maker's name or sign.

**The board is a model of its own**, not a part of the rider: the rig has a joint for each ski and none for a board, and a rider stands across it with
both feet apart. Whoever makes the motion puts board and rider together. `FEET` says where the boots stand on it. Board and rider share one gear sheet,
as the skiers and their pairs of skis do. Runs inside Blender.
"""

from __future__ import annotations

import math
from functools import partial

import numpy as np

import kestrel_people_body as people
import kestrel_people_later as later
import kestrel_people_later_gear as kit
import kestrel_people_paint as paint
import kestrel_people_wear as wear
from kestrel_people import FINE, SIZE, Figurine, Part, front_back, sides
from kestrel_people_body import INDEX, JOINT_NAMES, JOINTS
from kestrel_people_outfits import EASE, GRIN, JAW, above, both, dress_head, dressed, knitted, neck_axis, short
from kestrel_people_paint import Coat, ridge, srgb, step
from kestrel_people_wear import Bits, Garment, outward, rings, soft_step

# The board's top and base lie where a skier's sheet has four designs of ski.
CELLS = {**{k: v for k, v in kit.CELLS.items() if k not in ("first", "second", "third", "fourth")}, "deck": (4, 4, 80, 508), "under": (84, 4, 160, 508)}

# A board from tail (z < 0) to nose, metres: half widths over the length, how far nose and tail bend up, and how high the camber stands.
BOARDS = {
    1990: dict(ends=(-0.740, 0.850), wide=((-0.72, 0.120), (-0.55, 0.138), (-0.05, 0.124), (0.52, 0.142), (0.66, 0.139)), tip=(0.62, 0.115), tail=(-0.66, 0.028), square=(3.6, 1.75), camber=0.006),
    2015: dict(ends=(-0.770, 0.770), wide=((-0.60, 0.147), (-0.30, 0.130), (0.0, 0.124), (0.30, 0.130), (0.60, 0.147)), tip=(0.57, 0.052), tail=(-0.57, 0.050), square=(2.1, 2.1), camber=-0.002),
}
# Where the boots stand: (z of the ankle, turned out in degrees). A rider with the left foot ahead looks to +x.
FEET = {1990: ((0.250, 62.0), (-0.190, 78.0)), 2015: ((0.265, 75.0), (-0.265, 98.0))}

KITS = {
    "BoardNineties": {**kit.KITS["Nineties"], "deck": ("#1f2340", "#e24a86", "#2ba6a0"), "under": ("#e2c62e", "#1f2340"), "boot": srgb("#2b2d34"), "trim": srgb("#7a4fb0"), "shaft": ("#c9ccd0", "#d9cf2e"), "lace": srgb("#d9d4c6"),
                      "glove": srgb("#22242a"), "palm": srgb("#2d2f36"), "patch": srgb("#2ba6a0"), "binding": "#7a4fb0", "frame": "#22242a", "elastic": "#22242a", "lens": ("#d98a2a", "#6a3a7a")},
    "BoardTeens": {**kit.KITS["Teens"], "deck": ("#2a2d33", "#d9641e", "#cfd2d6"), "under": ("#1d5f8a", "#e8e9ea"), "boot": srgb("#3a332c"), "trim": srgb("#1e1f23"), "shaft": ("#c9ccd0", "#73787f"), "lace": srgb("#1e1f23"),
                   "binding": "#26282d", "lens": ("#c9772a", "#2f7f9a")},
}


# --- the board ---------------------------------------------------------------------------------------------------------------
def _board(year: int, detail: int):
    """Stations of a board: z, half width, height of its base, and slope."""
    b = BOARDS[year]
    tail, nose = b["ends"]
    n = (34, 20, 12)[detail]
    t = np.linspace(-1, 1, n)
    z = (tail + nose) / 2 + (nose - tail) / 2 * np.sign(t) * (1 - (1 - np.abs(t)) ** 1.55)  # closer together at the round ends
    half = np.interp(z, *zip(*b["wide"]))
    half = np.convolve(np.pad(half, 1, mode="edge"), [0.25, 0.5, 0.25], "valid")
    for end, (start, _), power in ((tail, b["tail"], b["square"][0]), (nose, b["tip"], b["square"][1])):
        k = np.clip((z - start) / (end - start), 0, 1)
        half = half * np.maximum(1 - k**power, 0.0) ** (1 / power)
    half = np.maximum(half, 0.004)
    lift = b["tip"][1] * np.clip((z - b["tip"][0]) / (nose - b["tip"][0]), 0, 1) ** 1.8 + b["tail"][1] * np.clip((z - b["tail"][0]) / (tail - b["tail"][0]), 0, 1) ** 1.8
    flat = np.clip(1 - (z / 0.56) ** 2, 0, 1)
    y = lift + max(b["camber"], 0) * flat + (0.004 * np.clip(np.abs(z) - 0.30, 0, 1) if year == 2015 else 0)
    return z, half, y, np.gradient(y, z)


def board(bits: Bits, year: int, detail: int = 0) -> None:
    """A board lying on the snow, its nose ahead, with bindings: base at height 0 under the camber's two ends."""
    z, half, y, lean = _board(year, detail)
    thick, joint = 0.0095, "Root"

    def ring(profile):
        return np.array([[[u * w, h + v * thick, a - v * thick * l] for u, v in profile] for a, w, h, l in zip(z, half, y, lean)])

    top = ring([(-1.0, 0.25), (-0.965, 1.0), (0.0, 1.0), (0.965, 1.0), (1.0, 0.25)])
    base = ring([(1.0, 0.25), (0.99, 0.0), (0.0, 0.0), (-0.99, 0.0), (-1.0, 0.25)])
    bits.grid(top, CELLS["deck"], joint, around=False, centre=(0, -5, 0), slide=(1, 0))
    bits.grid(base, CELLS["under"], joint, around=False, centre=(0, 5, 0), slide=(1, 0))
    if detail == 2:
        return
    for at, turn in FEET[year]:
        binding(bits, year, at, turn, float(np.interp(at, z, y)) + thick, detail)


MODELS = {"SnowboardNineties": (1990, "BoardNineties"), "SnowboardTeens": (2015, "BoardTeens")}
WHERE = "../Props/Snowboard/"  # from the people's folder


def models() -> dict:
    """The boards as models of their own, three levels each, on their riders' gear sheets: {file name: content}. They lie on the snow, nose along +z."""
    import build_on_foot as foot

    out = {}
    for name, (year, sheet_) in MODELS.items():
        for k in range(3):
            bits = Bits()
            board(bits, year, k)
            light = bits.light(SIZE)
            corners = light["t"].ravel()
            normal, uv = light["n"].reshape(-1, 3), light["uv"].reshape(-1, 2) * [1, -1] + [0, 1]
            points = np.concatenate(bits.points)[corners]  # not posed: a board has no joints
            _, first, again = np.unique(np.round(np.concatenate([points * 1e5, normal * 200, uv * 65536], 1)).astype(np.int64), axis=0, return_index=True, return_inverse=True)
            low = points[:, 1].min()
            made = foot.alone([(points[first] - [0, low, 0], normal[first], uv[first], again.reshape(-1, 3))], f"{name}LOD{k}")
            for file, content in made.items():
                if isinstance(content, str):  # `alone` names the skiers' first sheet
                    content = content.replace("People/SkierGear", "People/SkierGear" + sheet_).replace("People/build_on_foot.py", "People/build_people.py")
                out[file.replace(foot.WHERE, WHERE)] = content
    return out


def binding(bits: Bits, year: int, at: float, turn: float, up: float, detail: int) -> None:
    """One strap binding: a base plate, a high back behind the shin, and straps over instep and toe (in 1990 a third round the shin)."""
    c, s = math.cos(math.radians(turn)), math.sin(math.radians(turn))
    place = lambda p: np.stack([np.asarray(p, float)[..., 2] * s + np.asarray(p, float)[..., 0] * c, np.asarray(p, float)[..., 1] + up, at + np.asarray(p, float)[..., 2] * c - np.asarray(p, float)[..., 0] * s], -1)  # noqa: E731
    middle = place(np.array([0.0, 0.10, 0.02]))
    plastic, dark = CELLS["binding"], CELLS["plate"]
    # In the binding's own frame the toe looks along +z and the ankle stands over the origin. Back and straps lie on the boot itself.
    boot = soft_boot(year)["upper"]
    skin = wear.BVHTree.FromPolygons((boot.bind - [0.1, 0.0225, 0.0]).tolist(), boot.tris.tolist())

    def on(centre, way, off):
        """The boot's surface seen from a point inside it, `off` further out."""
        centre, way = np.asarray(centre, float), np.asarray(way, float) / np.linalg.norm(way)
        dist = skin.ray_cast((centre + way * 0.4).tolist(), (-way).tolist(), 0.4)[3]
        return centre + way * ((0.4 - dist if dist is not None else 0.06) + off)

    m = 14 if detail == 0 else 9
    outline = lambda grow: np.array([[x * (0.061 + grow), z] for x, z in ((-1, -0.060), (-1.0, 0.100), (-0.8, 0.135), (0.8, 0.135), (1.0, 0.100), (1, -0.060), (0.70, -0.112), (-0.70, -0.112))])  # noqa: E731
    plate = np.array([[[x, h, z] for x, z in outline(g)] for h, g in ((0.0, 0.004), (0.0, 0.004), (0.006, 0.002))])
    bits.grid(place(plate), dark, "Root", ends=True, centre=place(np.array([0.0, -0.010, 0.01])))
    for e in (-1, 1):  # the side walls the straps are screwed to
        wall = np.array([[[e * 0.0660, 0.0, z], [e * 0.0675, h, z]] for z, h in ((-0.085, 0.082), (-0.040, 0.086), (0.020, 0.056), (0.075, 0.038), (0.105, 0.030))])
        bits.grid(place(wall), plastic, "Root", around=False, centre=middle)
        bits.grid(place(wall * [0.955, 1, 1]), plastic, "Root", around=False, centre=place(np.array([e * 0.20, 0.04, 0.02])))
    high = 0.262 if year == 1990 else 0.212
    a = np.linspace(-1.12, 1.12, m)
    rows = []
    for k in np.linspace(0, 1, 6 if detail == 0 else 4):
        wide = 1 - 0.22 * k**2
        rows.append(np.array([on((0.0, 0.040 + (high - 0.040) * k - 0.030 * k * abs(q / 1.12) ** 2.4, 0.0), (math.sin(q * wide), 0, -math.cos(q * wide)), 0.0045) for q in a]))
    back = np.array(rows)
    out = np.stack([np.sin(a), 0 * a, -np.cos(a)], 1) * 0.0042
    bits.grid(place(back + out), plastic, "Root", around=False, centre=place(np.array([0.0, 0.15, 0.0])))
    bits.grid(place(back), dark, "Root", around=False, centre=place(np.array([0.0, 0.15, -0.40])))
    straps = [((0.0, 0.070, 0.004), (0.0, 0.60, 0.80), 0.0215, 104), ((0.0, 0.034, 0.112), (0.0, 1.0, 0.22), 0.0155, 92)] + ([((0.0, 0.196, 0.0), (0.0, 0.05, 1.0), 0.0180, 96)] if year == 1990 else [])
    for centre, up_, wide, reach in straps:
        ahead = np.array(up_) / np.linalg.norm(up_)
        along = np.cross([1.0, 0, 0], ahead)  # across the strap
        way = [np.array([math.sin(t), 0, 0]) + ahead * math.cos(t) for t in np.radians(np.linspace(-reach, reach, m))]
        lines = [np.array([on(np.array(centre) + along * wide * k, d, off) for d in way]) for k, off in ((-1.0, 0.0020), (0.0, 0.0050), (1.0, 0.0020))]
        bits.grid(place(np.array(lines)), CELLS["basket"], "Root", around=False, centre=place(np.array(centre) - ahead * 0.05))  # the second colour of `shaft`: a rider has no poles
        if detail == 0:  # the ratchet on the outer side
            q, r = lines[1][2] + (lines[1][2] - centre) * 0.05, lines[1][4] + (lines[1][4] - centre) * 0.05
            bits.rod(place(np.array([q, (q + r) / 2 + (q - centre) * 0.04, r])), (0.0085, 0.0100, 0.0070), CELLS["metal"], "Root", sides=4, flat=0.5)


# --- soft boots -----------------------------------------------------------------------------------------------------------------
def soft_boot(year: int) -> dict[str, Garment]:
    """The left soft boot: bulky and round-toed like a snow boot in 1990, slimmer in 2015. It bends at the ankle as one piece."""
    m, fat = 40, 0.004 if year == 1990 else 0.0
    rows = [(0.0520, -0.098, 0.196, 0.0500), (0.0620, -0.103, 0.203, 0.0545), (0.0760, -0.104, 0.204, 0.0560), (0.0900, -0.103, 0.196, 0.0550), (0.1040, -0.101, 0.176, 0.0530), (0.1180, -0.098, 0.150, 0.0515), (0.1320, -0.094, 0.126, 0.0505),
            (0.1480, -0.090, 0.108, 0.0500), (0.1700, -0.086, 0.096, 0.0505), (0.2000, -0.086, 0.091, 0.0520), (0.2350, -0.090, 0.090, 0.0545), (0.2700, -0.094, 0.090, 0.0570), (0.3000, -0.097, 0.089, 0.0590), (0.3080, -0.092, 0.084, 0.0550), (0.3000, -0.082, 0.074, 0.0460)]
    grid = np.array([kit._slice(y, a - fat, b + fat, w + fat, m, 2.5 - 0.3 * k / len(rows), 0.10 * float(soft_step(0.16, 0.10, y))) for k, (y, a, b, w) in enumerate(rows)])
    p, f = rings(grid)
    # Bunched where it bends, and stuffed all over.
    ankle = np.exp(-(((p[:, 1] - 0.150) / 0.035) ** 2))
    away = (p - [0.1, 0, 0.02]) * [1, 0, 1]
    away /= np.maximum(np.linalg.norm(away, axis=1, keepdims=True), 1e-9)
    p = p + away * (0.0030 * ankle * np.sin(p[:, 1] / 0.0055 + 1.3 * p[:, 2] / 0.05) + 0.0018 * wear.ripple(p, 12, 0.032))[:, None]
    up = soft_step(0.105, 0.215, p[:, 1])
    w = np.zeros((len(p), len(JOINT_NAMES)))
    w[:, INDEX["LeftFoot"]], w[:, INDEX["LeftLeg"]] = 1 - up, up
    upper = Garment(wear.skin(p, w, wear.FIT), outward(p, f), w, p)
    q, g = rings(np.array([kit._slice(y, -0.100 - fat - o, 0.200 + fat + o, 0.0500 + fat + o, 32, 2.6) for y, o in ((0.0225, -0.002), (0.0250, 0.002), (0.0420, 0.0055), (0.0580, 0.0065), (0.0600, 0.002))]), ends=True)
    return {"upper": upper, "sole": wear.rigid(q, outward(q, g), "LeftFoot")}


def soft_boot_paint(tx, look):
    """Synthetic hide in two tones, laced from the toe to the shin; what the sole throws up of the snow sticks to it."""
    b, n = tx.bind, tx.fields["bind_normal"]
    x, y, z = b.T
    h, tone, rough = paint.leather(b, 601, 0.0032)
    fold = paint.creases(b, 0.022, 603, sharp=2.4)
    h, tone = h + 0.0012 * fold, tone * (1 + 0.12 * (fold - 0.35))
    side = np.abs(x - 0.1)
    trim = np.maximum(step(0.0012, -0.0012, y - np.interp(z, [-0.10, -0.02, 0.06, 0.13, 0.20], [0.140, 0.098, 0.082, 0.088, 0.100])), step(0.262, 0.265, y))  # rand and collar
    color = look["boot"] * (1 - trim)[:, None] + look["trim"] * trim[:, None]
    line = ridge(y - np.interp(z, [-0.10, -0.02, 0.06, 0.13, 0.20], [0.140, 0.098, 0.082, 0.088, 0.100]) - 0.004, 0.0013)
    ahead = step(0.02, 0.05, z) * step(0.095, 0.108, y) * step(0.292, 0.286, y)
    tongue = ahead * step(0.0200, 0.0175, side)
    path = y + 0.8 * np.maximum(0.13 - z, 0) * step(0.17, 0.13, y)
    lace = np.zeros(len(x))
    for sign in (-1, 1):
        t = (path / 0.022) % 1
        lace = np.maximum(lace, tongue * ridge((x - 0.1) - sign * (t * 2 - 1) * 0.0165, 0.0028))
    eyes = ahead * ridge(side - 0.0215, 0.0028) * step(0.2, 0.7, np.sin(2 * np.pi * path / 0.022))
    color = color * (tone * (1 - 0.35 * tongue) * (1 - 0.30 * line))[:, None]
    color = color * (1 - lace)[:, None] + look["lace"] * lace[:, None]
    color = color * (1 - eyes)[:, None] + srgb("#8d9094") * eyes[:, None]
    snow = kit._snow(b, n[:, 1])[:, None]
    return Coat(color * (1 - 0.88 * snow) + srgb("#e4e9f0") * 0.88 * snow, rough * (1 - snow[:, 0]) + 0.75 * snow[:, 0], h - 0.0008 * tongue + 0.0016 * lace + 0.0014 * snow[:, 0], 0.7 * eyes * (1 - snow[:, 0]))


# --- the shared sheet ---------------------------------------------------------------------------------------------------------------
_SETS: dict[str, Figurine] = {}


def gear_set(name: str) -> Figurine:
    """Soft boots and gloves of a kit laid out on its gear sheet, once."""
    if name not in _SETS:
        look = KITS[name]
        f = Figurine("Gear" + name, people.Person("Gear", 1.0, muscle=0.55), look)
        boot = soft_boot(look["year"])
        f.add(Part("boot", "Gear", boot["upper"], (460, 200, 92), sides, soft_boot_paint, mirror=True, reach=0.010, subdivide=1))
        f.add(Part("sole", "Gear", boot["sole"], (120, 60, 30), lambda c, n, p: np.where(n[:, 1] < -0.6, 0, np.where(n[:, 1] > 0.75, 1, 2 + (c[:, 0] < 0.1))), kit.rubber_sole, mirror=True, share={0: 0.35, 1: 0.25}, reach=0.006, subdivide=0))
        glove = kit.padded_mitten if look["year"] == 1990 else kit.padded_glove
        f.add(Part("glove", "Gear", glove(f.model), (430, 150, 64), front_back, kit.nylon_mitten, mirror=True, reach=0.010))
        f.lay("Gear")
        _SETS[name] = f
    return _SETS[name]


def board_cells(look):
    """The strips of a rider's sheet: those of the skiers, with the board's two faces where they have skis."""
    small = kit.later_cells(look)

    def draw(colors, normal, orm, covered) -> None:
        small(colors, normal, orm, covered)
        k = FINE // SIZE
        for name in ("deck", "under"):
            x0, y0, x1, y1 = (v * k for v in CELLS[name])
            gy, gx = np.mgrid[y0:y1, x0:x1]
            u, v = (gx.ravel() - x0 + 0.5) / (x1 - x0), (gy.ravel() - y0 + 0.5) / (y1 - y0)
            across, z = (u - 0.5) * 0.29, v * 1.57  # from the nose
            tones = [srgb(t) for t in look[name]]
            color = np.tile(tones[0], (len(u), 1))
            old = look["year"] == 1990
            if name == "deck" and old:  # a jagged flash from nose to tail, dots beside it
                saw = 0.045 * (2 * np.abs((z / 0.34) % 1 - 0.5) - 0.5)
                flash = step(0.0015, -0.0015, np.abs(across - saw * 1.5) - 0.030 - 0.020 * np.sin(z * 2.0))
                color = color * (1 - flash)[:, None] + tones[1] * flash[:, None]
                dot = step(0.0015, -0.0015, np.hypot(((across + 0.029) / 0.058 % 1 - 0.5) * 0.058, ((z + 0.058 * 0.5 * (np.floor((across + 0.029) / 0.058) % 2)) / 0.058 % 1 - 0.5) * 0.058) - 0.0090) * (1 - flash)
                color = color * (1 - dot)[:, None] + tones[2] * dot[:, None]
            elif name == "deck":  # broad slanting fields, the middle left plain for the feet
                for a, b, tone in ((0.10, 0.34, 1), (0.36, 0.40, 2), (1.16, 1.20, 2), (1.22, 1.46, 1)):
                    q = z + across * 0.9
                    bar = step(a, a + 0.003, q) * step(b, b - 0.003, q)
                    color = color * (1 - bar)[:, None] + tones[tone] * bar[:, None]
            else:  # the base: one large sign, seen when the rider jumps or carries the board
                q = np.abs(across) - 0.055 * (1 + 0.6 * np.sin(z * 4.0))
                sign = step(0.0015, -0.0015, np.abs(q) - 0.012) if old else step(0.0015, -0.0015, np.abs(across - 0.05 * np.sin(z * 4.2)) - 0.030)
                sign = sign * step(0.14, 0.15, z) * step(1.43, 1.42, z)
                color = color * (1 - sign)[:, None] + tones[1] * sign[:, None]
            edge = np.maximum(ridge(u, 0.012), ridge(1 - u, 0.012))
            metal = edge if name == "under" else 0 * edge
            color = color * (1 - metal)[:, None] + srgb("#9a9ea2") * metal[:, None]
            worn = step(0.84, 0.95, paint.noise(np.stack([across + 0.02 * z, z * 0.05], 1), 0.0022, 611)) * 0.35 + (1 - metal) * step(0.55, 0.85, edge * (0.6 + 0.6 * paint.grain(np.stack([across, z * 0.3], 1), 0.007, 613)))
            color = color * (1 - 0.30 * worn)[:, None]
            snow = np.zeros(len(u))
            if name == "deck":  # where the boots stand, and blown over nose and tail
                snow = step(0.55, 0.85, paint.grain(np.stack([across, z], 1), 0.034, 617) + 0.20 * ridge(z - 0.55, 0.12) + 0.20 * ridge(z - 1.05, 0.12))
                color = color * (1 - 0.65 * snow)[:, None] + srgb("#e6ebf2") * (0.65 * snow)[:, None]
            pad = 3 * k
            grow = lambda a: np.pad(a, ((min(y0, pad), pad), (min(x0, pad), pad)) + ((0, 0),) * (a.ndim - 2), mode="edge")  # noqa: B023,E731
            at = (slice(y0 - min(y0, pad), y1 + pad), slice(x0 - min(x0, pad), x1 + pad))
            shape = (y1 - y0, x1 - x0)
            for picture in colors.values():
                picture[at] = grow(np.clip(color, 0.0015, 0.92).reshape(*shape, 3))
            normal[at] = [0.0, 0.0, 1.0]
            orm[at] = grow(np.stack([np.ones(len(u)), 0.24 + 0.25 * worn + 0.45 * snow, 0.9 * metal], 1).reshape(*shape, 3))
            covered[at] = True

    return draw


def sheet(name: str) -> dict:
    """The pictures of a kit's gear sheet."""
    return gear_set(name).bake_sheet("Gear", cells=board_cells(KITS[name]))


def dress(f: Figurine, name: str, goggles: list | None = None, **worn) -> None:
    """Boots and gloves of a rider, and goggles on what they lie on. No skis, no poles, and the board stays a model of its own."""
    f.shared, f.kit = gear_set(name).parts, name
    hand = f.model.person.build["hand"] / people.Person("Gear", 1.0).build["hand"]
    if hand < 0.99:
        f.fitted = {"glove": (np.array(JOINTS["LeftPole"][1]), hand), **{n: (np.array([0.1, 0.0225, 0.0]), np.array([0.92, 1.0, 0.94])) for n in ("boot", "sole")}}
    for k in range(3):
        if goggles:
            kit.wide_goggles(f.model, f.bits[k], goggles, k, **worn)


# --- cloth and people -------------------------------------------------------------------------------------------------------------------
def banded_shell(tx, look, hem=0.780):
    """The wide jacket of 2015 in broad bands of three colours."""
    coat = later.shell_jacket(tx, {**look, "split": 0.0}, hem=hem)
    b, arm = tx.bind, tx.fields["arm"]
    ring = np.floor((b[:, 1] - hem) / 0.088).astype(int) % 3
    tone = coat.color / np.maximum(look["jacket"], 1e-3)
    plain = step(0.02, 0.06, np.abs(coat.color - look["zip"]).max(1))[:, None]  # the zips keep their colour
    color = np.where((ring == 0)[:, None], look["jacket"], np.where((ring == 1)[:, None], look["lower"], look["third"]))
    return Coat((color * np.clip(tone, 0.5, 1.5)) * plain + coat.color * (1 - plain), coat.rough, coat.height)


def rider_cut(f: Figurine, year: int):
    """Wide trousers over soft boots and a roomy jacket, longer in 2015."""
    m, foot, hem = f.model, 0.135, 0.850 if year == 1990 else 0.780
    tr = later.draped(wear.trousers, m, [(0.10, 0.052), (0.16, 0.054), (0.24, 0.056), (0.34, 0.054), (0.55, 0.050), (0.75, 0.046), (0.92, 0.036), (1.02, 0.016), (1.10, 0.010)],
                      [(0.14, 0.6), (0.30, 1.0), (0.45, 0.9), (0.55, 1.0), (0.70, 0.6), (0.85, 0.4), (1.0, 0.1)], foot=foot, bend=1.6)
    upper = soft_boot(year)["upper"]
    boots = [(g.points, g.tris) for g in (upper, wear.mirrored(upper))]
    tr = later.stuffed(tr, m, [(0.135, 0.046), (0.24, 0.050), (0.45, 0.046), (0.75, 0.038), (0.90, 0.026), (1.00, 0.008)], rolls=0.15)
    points = tr.points
    for _ in range(3):
        points = wear.push_out(points, wear.normals(points, tr.tris), boots, 0.009)
    tr = later.turned_in(later.soft_joints(Garment(points, tr.faces, tr.weights, wear.to_bind(points, tr.weights), tr.fields)), foot)
    f.say("trousers draped")
    ja = later.draped(wear.jacket, m, [(0.76, 0.044), (0.90, 0.044), (1.03, 0.044), (1.18, 0.048), (1.32, 0.044), (1.42, 0.026), (1.48, 0.014)], [(0.87, 0.012), (0.90, 0.018), (0.93, 0.036), (1.12, 0.042), (1.35, 0.042), (1.42, 0.032)],
                      [(0.80, 0.05), (1.0, 0.10), (1.2, 0.10), (1.4, 0.04)], 0.17, hem=hem, waist=None, bend=1.6, under=[(tr.points, tr.tris)])
    ja = later.stuffed(ja, m, [(0.78, 0.030), (0.95, 0.032), (1.18, 0.036), (1.32, 0.032), (1.42, 0.022)], [(0.885, 0.010), (0.93, 0.028), (1.12, 0.035), (1.35, 0.035), (1.42, 0.027)], rolls=0.14)
    ja = later.hangs_free(ja, hem + 0.030, 1.350)
    ja = later.soft_joints(wear.easy(ja))
    f.say("jacket draped")
    return tr, ja


DRIFT = {
    # name: jacket, its yoke and sleeves, piping, trousers, their stripe, roll-neck, cap, its band
    "": ("#1c1d22", "#b32722", "#cfd2d6", "#b32722", "#b32722", "#e4dfd0", "#1f3f8a", "#d9a92c"),
}
KICKER = {
    # name: the jacket's three bands, zips, trousers, cap, its band
    "": ("#d9641e", "#1d6f96", "#1b2036", "#e8e9ea", "#a9c21e", "#2a2b30", "#2a2b30"),
}


def drift() -> Figurine:
    """A snowboarder of 1990: a black and red padded jacket, wide red trousers over soft boots, a knitted cap with goggles."""
    man = people.Person("Drift", 1.0, muscle=0.50, weight=0.42, stature=1.735,
                        head_scale=1.0, face=(("head/head-oval", 0.35), ("nose/nose-scale-vert-incr", 0.10), ("mouth/mouth-scale-horiz-incr", 0.45), *both("cheek/#-cheek-volume-decr", 0.15), *JAW, *GRIN), skin=later.MAN, eye="blue")
    base = dict(eyes=srgb("#5d7684"), hair=srgb("#6b4a2a"), stubble=0.14, skin_tint=np.array([0.76, 0.61, 0.49]), cold=0.95, freckles=0.30, tan_line=0.35, brow_lift=-0.0010, brow_arch=0.0036, brow_width=0.0052)
    f = dressed("Drift", man, base, DRIFT, ("jacket", "second", "third", "trousers", "stripe", "sweater", "cap", "band"))
    m = f.model
    tr, ja = rider_cut(f, 1990)
    later.put_on(f, tr, ja, partial(later.colour_block_jacket, hem=0.850, waist=0.700), later.flared_trousers, cut=0.915, hidden=(0.835, 0.880))
    f.add(Part("collar", "Outfit", later.open_collar(ja), (300, 110, 44), later.collar_faces, later.collar_nylon, reach=0.010))
    f.add(Part("roll", "Outfit", wear.roll_neck(m), (112, 56, 30), front_back, paint.roll_collar, fields=neck_axis))
    cap = knitted(f, seed=5, pompom=0.0, cuff=0.044, air=0.060, slouch=0.034)
    dress_head(f, cap=cap, collar=above(1.506))
    f.strips = short(m)[1]
    dress(f, "BoardNineties", goggles=[cap.parts["band"], cap.parts["crown"]], tilt=13.0, height=cap.low + 0.048)
    return f


def kicker() -> Figurine:
    """A snowboarder of 2015: a long wide jacket in bands of orange, blue and navy with a hood, lime trousers over soft boots, a slouching cap with goggles."""
    man = people.Person("Kicker", 1.0, muscle=0.50, weight=0.44, stature=1.730,
                        head_scale=1.0, face=(("head/head-oval", 0.45), ("nose/nose-point-up", 0.20), ("mouth/mouth-scale-horiz-incr", 0.30), ("mouth/mouth-lowerlip-volume-incr", 0.30), *both("eyes/#-eye-scale-incr", 0.15), *JAW, *EASE), skin=later.MAN, eye="brown")
    base = dict(eyes=srgb("#54452f"), hair=srgb("#33231a"), stubble=0.50, skin_tint=np.array([0.72, 0.57, 0.45]), cold=0.90, tan_line=0.45, brow_lift=-0.0012, brow_arch=0.0030, brow_width=0.0056)
    f = dressed("Kicker", man, base, KICKER, ("jacket", "lower", "third", "zip", "trousers", "cap", "band"))
    m = f.model
    tr, ja = rider_cut(f, 2015)
    later.put_on(f, tr, ja, banded_shell, later.shell_trousers, cut=0.850, hidden=(0.765, 0.810))
    matt = partial(later.folded_nylon, key="third", matt=0.30)
    f.add(Part("hood", "Outfit", wear.hood_down(m, ja), (300, 124, 48), lambda c, n, p: (n[:, 1] < -0.15).astype(int), matt, share={1: 0.5}, **later.FOLDS))
    f.add(Part("collar", "Outfit", wear.neck_band(m, ja, high=0.046, wide=0.0060, lean=0.014), (240, 84, 32), front_back, matt, reach=0.010))
    cap = knitted(f, seed=7, pompom=0.0, cuff=0.030, air=0.066, slouch=0.046)
    dress_head(f, cap=cap)
    f.strips = short(m)[1]
    dress(f, "BoardTeens", goggles=[cap.parts["band"], cap.parts["crown"]], tilt=13.0, height=cap.low + 0.046)
    return f


OUTFITS = {"Drift": drift, "Kicker": kicker}
