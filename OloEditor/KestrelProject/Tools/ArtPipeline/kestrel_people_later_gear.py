"""Boots, gloves, goggles, skis and poles of KESTREL's guests after 1965 (#2353), and the sheets they share.

Sources and measures: OloEditor/KestrelProject/docs/content/reference/ski-clothes-1975-1990-2015.md. Everything here is of our own design, without any maker's
name or sign. Only what goes on a shared gear sheet is in this file: a digest of it says when a sheet has to be made again
(kestrel_people_sheets), so clothes and recipes are in kestrel_people_later. Runs inside Blender.
"""

from __future__ import annotations

import math

import numpy as np

import kestrel_people_body as people
import kestrel_people_paint as paint
import kestrel_people_wear as wear
from kestrel_people import FINE, SIZE, Figurine, Part, front_back, sides
from kestrel_people_body import JOINTS
from kestrel_people_outfits import crest
from kestrel_people_paint import Coat, srgb, step
from kestrel_people_wear import Bits, Garment, _round, outward, rigid, rings, soft_step

# The ready strips of a later gear sheet, in texels of the finished sheet. The space right of them is the same as on the sheets of the 1950s.
CELLS = {
    "first": (4, 4, 40, 508), "second": (44, 4, 80, 508), "third": (84, 4, 120, 508), "fourth": (124, 4, 160, 508),  # four designs of ski, tip up
    "base": (164, 4, 186, 508), "shaft": (190, 4, 202, 508),
    "metal": (207, 4, 231, 28), "binding": (207, 32, 231, 56), "strap": (207, 60, 231, 116), "plate": (207, 120, 231, 144), "grip": (207, 148, 231, 196),
    "basket": (207, 200, 231, 240), "lens": (207, 244, 231, 268), "frame": (207, 272, 231, 296), "foam": (207, 300, 231, 324), "elastic": (207, 328, 231, 392), "clip": (207, 396, 231, 420),
}

# How a year's skis are built: half widths (metres) over the length, its two ends, how thick they are, and the bindings' colour.
SKIS = {
    1975: dict(ends=(-0.910, 1.010), wide=((-0.90, 0.0380), (-0.50, 0.0355), (0.0, 0.0345), (0.45, 0.0375), (0.84, 0.0430)), thick=(0.0075, 0.0120), brake=False),
    1990: dict(ends=(-0.910, 1.010), wide=((-0.90, 0.0385), (-0.50, 0.0350), (0.0, 0.0330), (0.45, 0.0370), (0.84, 0.0435)), thick=(0.0075, 0.0115), brake=True),
    2015: dict(ends=(-0.760, 0.920), wide=((-0.74, 0.0530), (-0.40, 0.0425), (0.0, 0.0375), (0.38, 0.0450), (0.76, 0.0620)), thick=(0.0065, 0.0095), brake=True),
}

KITS = {
    # What several outfits wear on feet and hands: every kit is one more shared sheet of 1 MiB, however many wear it.
    "Seventies": dict(year=1975, shell=srgb("#b3261f"), front=srgb("#b3261f"), sole=srgb("#1d1d1f"), dot=srgb("#e8e4d8"), glove=srgb("#4a2d1c"), palm=srgb("#3a2316"), patch=srgb("#4a2d1c"), cuff=srgb("#3a2316"),
                      skis=(("#1d2b52", "#e8e4d8", "#c8322a"), ("#1c1c1f", "#d8a62a", "#e8e4d8"), ("#b8321f", "#e8e4d8", "#1c1c1f"), ("#d9b02c", "#1c1c1f", "#b8321f")),
                      shaft=("#b9bcc0", "#1c1c1f"), binding="#a9adb1", frame="#25262a", lens=("#e0a52c", "#c97a1e"), elastic="#25262a"),
    "Teens": dict(year=2015, shell=srgb("#d9dadb"), front=srgb("#2a2c30"), sole=srgb("#1d1e21"), dot=srgb("#6b6f75"), glove=srgb("#1e1f23"), palm=srgb("#2b2c31"), patch=srgb("#8f9399"), cuff=srgb("#1e1f23"),
                  skis=(("#e8e9ea", "#1c1d20", "#1f8fd0"), ("#1c1d20", "#8fd02c", "#e8e9ea"), ("#e8e9ea", "#d0287e", "#1c1d20"), ("#26282d", "#e0641e", "#b8bcc2")),
                  shaft=("#2a2c30", "#d9dadb"), binding="#1c1d20", frame="#e6e7e8", lens=("#d98a2a", "#3f6fb8"), elastic="#1e1f23"),
    "Nineties": dict(year=1990, shell=srgb("#dcdcd6"), front=srgb("#26282d"), sole=srgb("#25262a"), dot=srgb("#d43a6e"), glove=srgb("#c9d22c"), palm=srgb("#24252b"), patch=srgb("#e6e6e0"), cuff=srgb("#5b2f8f"),
                     skis=(("#e9e9e6", "#d9402c", "#2b9aa8"), ("#22242c", "#e24a86", "#d8d23a"), ("#e9e9e6", "#5b2f8f", "#e07a2a"), ("#e2c62e", "#22242c", "#2b9aa8")),
                     shaft=("#c9ccd0", "#d23a2c"), binding="#2a3f9e", frame="#ecece8", lens=("#e0762a", "#7a2f86"), elastic="#e24a86"),
}
KITS["NinetiesRed"] = {**KITS["Nineties"], "shell": srgb("#b8241d"), "front": srgb("#b8241d"), "dot": srgb("#e6e6e0"), "glove": srgb("#22242a"), "palm": srgb("#2d2f36"), "patch": srgb("#b8241d"),
                       "shaft": ("#2a4f9e", "#e6e6e0"), "binding": "#d9dadc", "frame": "#22242a", "elastic": "#22242a"}  # red boots, dark mittens


# --- boots -------------------------------------------------------------------------------------------------------------
def _slice(y: float, back: float, front: float, half: float, m: int, square: float = 2.5, ball: float = 0.10) -> np.ndarray:
    """One level outline of a boot, seen from above: a rounded box from heel to toe, `ball` wider ahead of the middle. Angle 0 is the outer side, a quarter ahead."""
    a = 2 * math.pi * np.arange(m) / m
    c, s = np.cos(a), np.sin(a)
    r = (np.abs(c) ** square + np.abs(s) ** square) ** (-1 / square)
    x, z = c * r * half, s * r
    x = x * (1 + ball * np.clip(z, -1, 0.7)) + 0.0035 * np.clip(z, 0, 1)  # the outer side runs ahead less than the inner
    return np.stack([0.1 + x, np.full(m, y), (back + front) / 2 + z * (front - back) / 2], 1)


SHAFT_TOP = {1975: 0.180, 1990: 0.244, 2015: 0.174}  # where the boot's cuff ends: a little inside the trousers. Going on, it would come through them when a knee bends


def plastic_boot(year: int = 1990) -> dict[str, Garment]:
    """The left boot. Round 1990 one smooth shell without buckles in front, and a high cuff that swings back to let the foot in; before and after it shells
    that close in front with buckles, lower in the 1970s. The shapes are close; `shell_paint` and `cuff_paint` tell them apart, and `buckles` stand out.

    The shell goes with the foot and the cuff with the shin. They turn against each other at the ankle, so each overlaps the other there."""
    m = 40
    rows = [(0.0500, -0.094, 0.197, 0.0480), (0.0560, -0.098, 0.203, 0.0520), (0.0660, -0.099, 0.204, 0.0535), (0.0760, -0.098, 0.200, 0.0532), (0.0860, -0.096, 0.190, 0.0520), (0.0950, -0.094, 0.178, 0.0505),
            (0.1040, -0.092, 0.161, 0.0490), (0.1130, -0.090, 0.142, 0.0478), (0.1230, -0.088, 0.123, 0.0468), (0.1350, -0.085, 0.105, 0.0460), (0.1500, -0.081, 0.089, 0.0450), (0.1680, -0.076, 0.076, 0.0430), (0.1860, -0.066, 0.064, 0.0390)]
    grid = np.array([_slice(*r, m, 2.35 + 0.35 * (1 - k / (len(rows) - 1))) for k, r in enumerate(rows)])
    p, f = rings(grid, ends=True)
    shell = rigid(p, outward(p, f), "LeftFoot")
    # The cuff: its lower edge drops behind and rises over the instep, its top stands higher behind (the spoiler).
    a = 2 * math.pi * np.arange(m) / m
    ahead = np.sin(a)
    rows = []
    for k, off in ((0.0, 0.0010), (0.012, 0.0072), (0.12, 0.0078), (0.30, 0.0064), (0.50, 0.0058), (0.72, 0.0074), (0.90, 0.0092), (0.985, 0.0096), (1.0, 0.0072), (0.96, 0.0020)):
        low = 0.118 + 0.034 * soft_step(-0.2, 1.0, ahead) - 0.010 * soft_step(0.2, 1.0, -ahead)
        y = low + (SHAFT_TOP[year] - (0.022 if year == 1990 else 0.016) * ahead - low) * k
        half = np.interp(y, [0.10, 0.15, 0.20, 0.26, 0.31], [0.0480, 0.0500, 0.0550, 0.0590, 0.0610]) + off
        back = np.interp(y, [0.10, 0.15, 0.20, 0.26, 0.31], [-0.0920, -0.0860, -0.0860, -0.0900, -0.0930]) - off
        front = np.interp(y, [0.10, 0.15, 0.17, 0.20, 0.26, 0.31], [0.142, 0.0960, 0.0890, 0.0850, 0.0840, 0.0840]) + off
        c = _slice(0.0, -1.0, 1.0, 1.0, m, 2.3, 0.0)
        rows.append(np.stack([0.1 + (c[:, 0] - 0.1) * half, y, (back + front) / 2 + c[:, 2] * (front - back) / 2], 1))
    p, f = rings(np.array(rows))
    cuff = rigid(p, outward(p, f), "LeftLeg", {"turn": np.tile(a, len(rows))})
    q, g = rings(np.array(rows)[[1, 3, 5, 7, 8], ::2])  # its light mesh by hand: reduced, the edge over the shell turns into teeth
    light = (q, outward(q, g))
    # Two blocks of hard rubber under toe and heel, with the arch free between them: the binding holds these.
    points, faces = [], []
    for back, front, half in ((-0.096, 0.002, 0.0400), (0.070, 0.206, 0.0430)):
        q, g = rings(np.array([_slice(y, back - o, front + o, half + o, 20, 3.4, 0.04) for y, o in ((0.0225, 0.0), (0.0250, 0.0022), (0.0400, 0.0026), (0.0530, 0.0014))]), ends=True)
        faces += [[i + sum(len(k) for k in points) for i in t] for t in outward(q, g)]
        points.append(q)
    sole = rigid(np.concatenate(points), faces, "LeftFoot")
    return {"shell": shell, "cuff": cuff, "sole": sole, "light": light}


def buckles(bits: Bits, year: int, detail: int = 0) -> None:
    """The metal buckles on the outer side of a shell that closes in front: two over the instep. Those on the shin are under the trousers."""
    if year == 1990 or detail > 1:
        return
    for s in (1, -1):
        name = "Left" if s > 0 else "Right"
        for joint, a, b in (("Foot", (0.147, 0.086, 0.110), (0.119, 0.114, 0.124)), ("Foot", (0.148, 0.106, 0.068), (0.120, 0.140, 0.092))):
            a, b = np.array(a) * [s, 1, 1], np.array(b) * [s, 1, 1]
            out = np.array([s * 0.0030, 0.0030, 0.0030])
            bits.rod([a + out, (a + b) / 2 + out * 1.8, b + out], (0.0085, 0.0075, 0.0060), CELLS["metal"], name + joint, sides=4 if detail == 0 else 3, flat=0.5)


def padded_glove(model: wear.Model, pad: float = 0.0034) -> Garment:
    """The left padded glove with fingers: the leather one of the 1960s, stuffed on the back of the hand and at the wrist."""
    g = wear.glove(model)
    n = wear.normals(g.bind, g.tris)
    much = pad * (0.35 + 0.65 * soft_step(0.0, 0.7, n[:, 0])) * (1 + 0.3 * wear.ripple(g.bind, 9, 0.026))
    p = wear.smooth_field(g.bind + n * much[:, None], wear.edges_of(g.tris), 1)
    return Garment(wear.skin(p, g.weights, wear.FIT), g.faces, g.weights, p)


def padded_mitten(model: wear.Model, pad: float = 0.0050) -> Garment:
    """The left padded nylon mitten: the leather one of the 1950s, stuffed. Round the grip it stays as it is, or no pole would fit."""
    g = wear.mitten(model)
    n = wear.normals(g.bind, g.tris)
    pole, shaft = np.array(JOINTS["LeftPole"][1]), people.SHAFT / np.linalg.norm(people.SHAFT)
    q = g.bind - pole
    off = np.linalg.norm(q - (q @ shaft)[:, None] * shaft, axis=1)
    much = pad * soft_step(0.020, 0.036, off) * (1 - 0.55 * soft_step(0.872, 0.900, g.bind[:, 1]))
    much = much * (1 + 0.35 * wear.ripple(g.bind, 9, 0.030))
    e = wear.edges_of(g.tris)
    p = wear.smooth_field(g.bind + n * much[:, None], e, 2)
    return Garment(wear.skin(p, g.weights, wear.FIT), g.faces, g.weights, p, {"out": n[:, 0]})


# --- painted parts of the gear sheet ----------------------------------------------------------------------------------------
def _snow(b, up, low=0.066, seed=81, much=1.0):
    """Snow that sticks low on a boot and lies on its instep."""
    return much * step(0.36, 0.66, paint.grain(b, 0.016, seed) + 0.60 * step(low, low - 0.014, b[:, 1]) + 0.34 * np.clip(up, 0, 1) * step(0.130, 0.090, b[:, 1]) - 0.32)


def _plastic(b, seed: int, tone: np.ndarray):
    """Moulded plastic after a few winters: hardly any grain, scuffs where edges and other skis have hit it."""
    scuff = step(0.50, 0.90, paint.grain(b, 0.011, seed)) * step(0.115, 0.060, b[:, 1])
    line = step(0.90, 0.97, paint.noise(np.stack([b[:, 2] * 0.35 + b[:, 1], b[:, 1] * 2.2, b[:, 0]], 1), 0.0028, seed + 1)) * step(0.16, 0.06, b[:, 1])
    worn = np.clip(0.7 * scuff + 0.6 * line, 0, 1)
    return tone * (1 - 0.16 * worn)[:, None], 0.30 + 0.30 * worn + 0.05 * paint.grain(b, 0.03, seed + 2), -0.00015 * worn


def _overlap(color, h, x, y, on):
    """Where a shell that closes in front laps over itself: a step beside the middle of instep and shin."""
    lap = x - 0.1 - 0.010
    h = h + on * (0.0016 * step(-0.0010, 0.0010, lap) - 0.0010 * paint.ridge(lap, 0.0016))
    return color * (1 - 0.42 * on * paint.ridge(lap - 0.0008, 0.0018))[:, None], h


def shell_paint(tx, look):
    b, n = tx.bind, tx.fields["bind_normal"]
    x, y, z = b.T
    if look["year"] != 1990:
        color, rough, h = _plastic(b, 301, np.tile(look["shell"], (len(b), 1)))
        color, h = _overlap(color, h, x, y, step(0.080, 0.090, y) * step(0.02, 0.04, z))
        rib = np.abs(((z - 0.06) / 0.030) % 1 - 0.5) * step(0.070, 0.062, y) * step(0.0, 0.02, z)
        h = h + 0.0010 * rib
        if look["year"] == 2015:  # a second, darker plastic round heel and sole
            dark = step(0.0010, -0.0010, y - np.interp(z, [-0.10, -0.02, 0.06, 0.20], [0.128, 0.092, 0.070, 0.066]))[:, None]
            color = color * (1 - dark) + look["dot"] * dark * (color / np.maximum(look["shell"], 1e-3))
        snow = _snow(b, n[:, 1])[:, None]
        return Coat(color * (1 - 0.88 * snow) + srgb("#e4e9f0") * 0.88 * snow, rough * (1 - snow[:, 0]) + 0.75 * snow[:, 0], h + 0.0014 * snow[:, 0])
    color, rough, h = _plastic(b, 301, np.tile(look["shell"], (len(b), 1)))
    # A raised line parts toe box and heel; a coloured flash on the outer side is all the ornament.
    edge = y - np.interp(z, [-0.10, 0.02, 0.10, 0.20], [0.120, 0.098, 0.080, 0.070])
    h = h + 0.0014 * step(-0.0010, 0.0010, edge)
    color = color * (1 - 0.35 * paint.ridge(edge + 0.0010, 0.0016))[:, None]
    flash = step(0.0, 0.0025, x - 0.128) * step(0.0065, 0.0050, np.abs(edge - 0.013 - 0.10 * (z - 0.02))) * step(-0.055, -0.050, z) * step(0.085, 0.080, z)
    color = color * (1 - flash)[:, None] + look["dot"] * flash[:, None]
    snow = _snow(b, n[:, 1])[:, None]
    return Coat(color * (1 - 0.88 * snow) + srgb("#e4e9f0") * 0.88 * snow, rough * (1 - snow[:, 0]) + 0.75 * snow[:, 0], h + 0.0014 * snow[:, 0])


def cuff_paint(tx, look):
    """The cuff: the shell's colour behind, a dark half that closes over the shin in front, the hinge at the ankle, one lever behind."""
    b = tx.bind
    x, y, z = b.T
    if look["year"] != 1990:
        color, rough, h = _plastic(b, 311, np.tile(look["front"] if look["year"] == 2015 else look["shell"], (len(b), 1)))
        color, h = _overlap(color, h, x, y, step(0.0, 0.02, z))
        bolt = np.hypot(y - 0.146, z - 0.006)
        disc = step(0.0085, 0.0074, bolt) * step(0.0, 0.004, np.abs(x - 0.1) - 0.040)
        color = color * (1 - disc)[:, None] + srgb("#a3a6aa") * disc[:, None]
        return Coat(color, rough, h + 0.0010 * disc, 0.8 * disc)
    ahead = z - np.interp(y, [0.12, 0.18, 0.30], [0.022, 0.006, 0.014])
    front = step(-0.0012, 0.0012, ahead)
    color, rough, h = _plastic(b, 311, look["shell"] * (1 - front)[:, None] + look["front"] * front[:, None])
    h = h + 0.0018 * front - 0.0010 * paint.ridge(ahead, 0.0016)
    color = color * (1 - 0.45 * paint.ridge(ahead, 0.0018))[:, None]
    bolt = np.hypot(y - 0.146, z - 0.006)
    disc = step(0.0105, 0.0092, bolt) * step(0.0, 0.004, np.abs(x - 0.1) - 0.040)
    color = color * (1 - disc)[:, None] + srgb("#8f9296") * disc[:, None]
    h = h + disc * (0.0012 - 0.0014 * paint.ridge(bolt, 0.0034))
    lever = step(0.0125, 0.0112, np.abs(x - 0.1)) * step(-0.030, -0.040, z) * step(0.176, 0.180, y) * step(0.268, 0.262, y)
    color = color * (1 - lever)[:, None] + look["front"] * lever[:, None]
    h = h + 0.0022 * lever
    ribs = front * step(0.022, 0.018, np.abs(x - 0.1)) * step(0.165, 0.175, y)
    h = h + 0.0012 * ribs  # a raised tongue down the shin
    # What makes it a boot and no sock: a pale rim along its edges, a clasp across the shin and a second bolt.
    low = 0.118 + 0.034 * step(-0.2, 1.0, np.clip(z / 0.085, -1, 1))
    rim = front * np.maximum(paint.ridge(ahead - 0.0045, 0.0016), paint.ridge(y - low - 0.0060, 0.0018))
    clasp = front * step(0.0085, 0.0074, np.abs(y - 0.192 - 0.12 * (z - 0.05)))
    plate = clasp * step(0.017, 0.015, np.abs(x - 0.128)) * step(0.02, 0.03, z)
    color = color * (1 - rim)[:, None] + srgb("#b9bbbd") * rim[:, None]
    color = color * (1 - clasp)[:, None] + srgb("#4a4d54") * clasp[:, None]
    color = color * (1 - plate)[:, None] + srgb("#a9acb0") * plate[:, None]
    h = h + 0.0024 * clasp + 0.0012 * plate
    return Coat(color, rough + 0.10 * front, h, 0.8 * disc)


def rubber_sole(tx, look):
    b = tx.bind
    snow = step(0.25, 0.60, paint.grain(b, 0.012, 83) + 0.30 * step(0.043, 0.050, b[:, 1]) - 0.10)[:, None]
    tread = 0.5 + 0.5 * np.sin(2 * np.pi * b[:, 2] / 0.011)
    color = look["sole"] * (0.9 + 0.2 * tread)[:, None] * (1 - 0.8 * snow) + srgb("#e4e9f0") * 0.8 * snow
    return Coat(color, 0.70 + 0.05 * snow[:, 0], 0.0012 * tread * (1 - snow[:, 0]))


def nylon_mitten(tx, look):
    """Stuffed nylon with a dark palm, a pale patch on the back of the hand and a drawn-in wrist."""
    b = tx.bind
    x, y, z = b.T
    palm = step(-0.012, -0.018, (x - 0.262) + 0.12 * (y - 0.80))
    fold = paint.creases(b, 0.013, 321, sharp=3.4)
    up = (y - 0.801) * 0.994 - (x - 0.262) * 0.108
    patch = step(0.0012, -0.0012, np.maximum(np.abs(z - 0.034) - 0.017, np.abs(up - 0.022) - 0.016)) * step(0.018, 0.024, x - 0.262)
    seam = paint.ridge((x - 0.262) + 0.12 * (y - 0.80) + 0.015, 0.0018)
    wrist = paint.ridge(up - 0.074, 0.0050)
    color = look["glove"] * (1 - palm)[:, None] + look["palm"] * palm[:, None]
    color = color * (1 - patch)[:, None] + look["patch"] * patch[:, None]
    tone = (1 + 0.16 * (fold - 0.35)) * (1 - 0.30 * seam) * (1 - 0.35 * wrist) * (1 + 0.05 * paint.grain(b, 0.03, 322))
    return Coat(color * tone[:, None], 0.44 + 0.24 * palm + 0.05 * fold, 0.0013 * fold - 0.0009 * seam - 0.0020 * wrist + 0.0006 * patch)


# --- the ready strips -------------------------------------------------------------------------------------------------------
def later_cells(look):
    """A painter for the strips of one kit's sheet: skis, poles, plastic, foam and lens."""

    def draw(colors, normal, orm, covered) -> None:
        k = FINE // SIZE
        metre = 520.0 * k  # texels a metre, near enough for grain and wear

        def cell(name, coat):
            x0, y0, x1, y1 = (v * k for v in CELLS[name])
            gy, gx = np.mgrid[y0:y1, x0:x1]
            u, v = (gx.ravel() - x0 + 0.5) / (x1 - x0), (gy.ravel() - y0 + 0.5) / (y1 - y0)
            color, rough, metal, height = coat(u, v, np.stack([(gx.ravel() - x0) / metre, (gy.ravel() - y0) / metre], 1))
            shape = (y1 - y0, x1 - x0)
            h = np.broadcast_to(height, len(u)).reshape(shape)
            n = np.stack([-np.gradient(h, axis=1) * metre, np.gradient(h, axis=0) * metre, np.ones(shape)], -1)
            pad = 3 * k
            ys, xs = slice(max(y0 - pad, 0), y1 + pad), slice(max(x0 - pad, 0), x1 + pad)
            grow = lambda a: np.pad(a, ((y0 - ys.start, pad), (x0 - xs.start, pad)) + ((0, 0),) * (a.ndim - 2), mode="edge")  # noqa: E731
            for picture in colors.values():
                picture[ys, xs] = grow(np.clip(np.broadcast_to(color, (len(u), 3)), 0.0015, 0.92).reshape(*shape, 3))
            normal[ys, xs] = grow(n / np.linalg.norm(n, axis=-1, keepdims=True))
            packed = np.stack([np.ones(len(u)), np.broadcast_to(rough, len(u)), np.broadcast_to(metal, len(u))], 1)
            orm[ys, xs] = grow(packed.reshape(*shape, 3))
            covered[ys, xs] = True

        def ski(design: int, ground, one, two):
            """Top sheet of a ski: V runs from the tip (0) to the tail (1). Four designs of our own, bold enough for a distance."""
            ground, one, two = srgb(ground), srgb(one), srgb(two)

            def coat(u, v, c):
                z, across = v * 1.92, (u - 0.5) * 0.085
                if design == 0:  # slanting bars at tip and tail, a line along one edge
                    bar = lambda a, b: step(a, a + 0.004, z + across * 1.6) * step(b, b - 0.004, z + across * 1.6)  # noqa: E731
                    first = np.maximum.reduce([bar(0.17, 0.26), bar(0.29, 0.32), bar(1.52, 1.61)])
                    second = np.maximum.reduce([bar(0.34, 0.42), bar(1.46, 1.49), step(0.030, 0.0285, np.abs(across + 0.058)) * step(0.46, 0.47, z) * step(1.42, 1.41, z)])
                elif design == 1:  # wedges running to the binding
                    first = step(0.001, -0.001, np.abs(across) - 0.040 * step(0.10, 0.80, z) * step(0.86, 0.85, z) + 0.004)
                    second = step(0.001, -0.001, np.abs(across) - 0.036 * step(1.80, 1.20, z) * step(1.14, 1.15, z) + 0.004)
                elif design == 2:  # triangles in a row
                    row = (z / 0.115) % 1
                    first = step(0.001, -0.001, np.abs(across) - 0.030 * row) * step(0.16, 0.17, z) * step(0.74, 0.73, z)
                    second = step(0.001, -0.001, np.abs(across) - 0.030 * (1 - row)) * step(1.20, 1.21, z) * step(1.78, 1.77, z)
                elif design == 3:  # one colour ends in a zigzag
                    saw = 0.030 * np.abs(((across / 0.028) % 1) - 0.5) * 2
                    first = step(0.40, 0.404, z + saw) * step(1.40, 1.396, z - saw)
                    second = (step(0.33, 0.334, z + saw) - step(0.36, 0.364, z + saw)) + (step(1.44, 1.444, z - saw) - step(1.47, 1.474, z - saw))
                elif design < 8:  # the seventies: stripes lengthwise, a plain field where the boot stands
                    kind, out = design - 4, step(0.10, 0.12, z) * step(1.86, 1.84, z)
                    away = step(0.62, 0.60, z) + step(1.22, 1.24, z)
                    at, wide = ((0.013, 0.0045), (0.0, 0.0090), (0.024, 0.0050), (0.008, 0.0030))[kind]
                    first = step(wide + 0.0008, wide - 0.0008, np.abs(np.abs(across) - at)) * out * (away if kind != 1 else 1)
                    second = step(0.0024, 0.0012, np.abs(np.abs(across) - at - wide - 0.0050)) * out * away
                else:  # after 2010: one large field with a soft wave for an edge, over tip or tail
                    kind = design - 8
                    wave = 0.13 * np.sin(across * (38, -46, 30, -34)[kind] + 0.8 * kind)
                    first = step(0.004, -0.004, z - (0.52, 0.66, 0.40, 0.72)[kind] - wave) + step(-0.004, 0.004, z - (1.46, 1.30, 1.58, 1.24)[kind] - wave)
                    second = step(0.012, 0.009, np.abs(z - (0.58, 0.72, 0.46, 0.78)[kind] - wave)) + step(0.012, 0.009, np.abs(z - (1.40, 1.24, 1.52, 1.18)[kind] - wave))
                first, second = np.clip(first, 0, 1)[:, None], np.clip(second, 0, 1)[:, None]
                color = ground * (1 - first) + one * first
                color = color * (1 - second) + two * second
                edge = np.maximum(paint.ridge(u, 0.030), paint.ridge(1 - u, 0.030))
                worn = step(0.55, 0.85, edge * (0.6 + 0.6 * paint.grain(np.stack([across, z * 0.22], 1), 0.0060, 331 + design)))
                scratch = step(0.84, 0.95, paint.noise(np.stack([across + z * 0.012, z * 0.045], 1), 0.0016, 341 + design)) * 0.4
                color = color * (1 - 0.30 * np.clip(worn + scratch, 0, 1))[:, None]
                snow = step(0.55, 0.85, paint.grain(np.stack([across, z], 1), 0.030, 351 + design) + 0.22 * paint.ridge(v - 0.47, 0.10))[:, None]
                color = color * (1 - 0.60 * snow) + srgb("#e6ebf2") * 0.60 * snow
                return color, 0.24 + 0.25 * worn + 0.45 * snow[:, 0], 0.0, -0.0001 * worn

            return coat

        for i, (name, tones) in enumerate(zip(("first", "second", "third", "fourth"), look["skis"])):
            cell(name, ski(i + {1990: 0, 1975: 4, 2015: 8}[look["year"]], *tones))

        def base(u, v, c):
            """Plastic base between steel edges."""
            edge = np.maximum(step(0.10, 0.07, u), step(0.90, 0.93, u))
            grey = 1 + 0.12 * paint.grain(np.stack([u * 0.085, v * 0.2], 1), 0.006, 361)
            return srgb("#23252a") * (grey * (1 - edge))[:, None] + srgb("#93979b") * (edge * grey)[:, None], 0.34 - 0.04 * edge, 0.9 * edge, -0.0006 * paint.ridge(u - 0.5, 0.05)

        cell("base", base)

        def shaft(u, v, c):
            """An aluminium tube, lacquered: the point at V 0, bands of a second colour in its upper half."""
            z = v * 0.90
            band = np.maximum(step(0.44, 0.445, z) * step(0.52, 0.515, z), step(0.665, 0.67, z) * step(0.69, 0.685, z)) + step(0.760, 0.765, z)
            band = np.clip(band, 0, 1)[:, None]
            color = srgb(look["shaft"][0]) * (1 - band) + srgb(look["shaft"][1]) * band
            chip = step(0.66, 0.86, paint.grain(np.stack([u * 0.05, z * 0.3], 1), 0.006, 371)) * step(0.35, 0.05, z)
            return color * (1 - 0.35 * chip)[:, None], 0.28 + 0.2 * chip, 0.35 + 0.4 * chip, 0.0

        cell("shaft", shaft)
        plain = lambda tone, rough, metal=0.0, seed=381, size=0.006: (lambda u, v, c: (srgb(tone) * (1 + 0.10 * paint.grain(c, size, seed))[:, None], rough, metal, 0.00004 * paint.grain(c, size, seed + 1)))  # noqa: E731
        cell("metal", plain("#a4a8ac", 0.30, 0.95))
        cell("plate", plain("#26282c", 0.45, 0.0, 383))
        cell("clip", plain("#1c1d20", 0.40, 0.0, 385))
        cell("frame", plain(look["frame"], 0.35, 0.0, 387))
        cell("foam", plain("#34363b", 0.95, 0.0, 389, 0.003))

        def binding(u, v, c):
            """Glossy plastic with a pale wedge on it."""
            wedge = step(0.02, -0.02, np.abs(u - 0.5) - 0.30 * v)[:, None]
            return srgb(look["binding"]) * (1 - wedge) + srgb("#d9dadc") * wedge, 0.26, 0.0, 0.0

        cell("binding", binding)

        def woven(tone, line):
            def coat(u, v, c):
                weave = np.abs(np.sin(u * 2 * np.pi * 9)) * np.abs(np.sin(v * 2 * np.pi * 30))
                stripe = np.maximum(paint.ridge(v - 0.22, 0.035), paint.ridge(v - 0.78, 0.035))[:, None]
                return (srgb(tone) * (1 - stripe) + srgb(line) * stripe) * (0.82 + 0.28 * weave)[:, None], 0.85, 0.0, 0.0003 * weave

            return coat

        cell("elastic", woven(look["elastic"], "#ecece8"))
        cell("strap", woven("#25262a", "#25262a"))
        cell("grip", lambda u, v, c: (srgb("#1f2024") * (0.9 + 0.25 * np.sin(2 * np.pi * v * 7) ** 2)[:, None], 0.62, 0.0, 0.0011 * np.sin(2 * np.pi * v * 7) ** 2))
        cell("basket", lambda u, v, c: (srgb(look["shaft"][1]) * (0.92 + 0.12 * np.cos(2 * np.pi * u))[:, None], 0.40, 0.0, 0.0 * u))

        def lens(u, v, c):
            """A tinted pane that mirrors sky above and snow below; the skyline is the dark band between them."""
            one, two = (srgb(t) for t in look["lens"])
            y = (v - 0.5) * 2.4  # the pane is wider than high and fills only the middle of its cell
            color = one * step(-0.55, 0.45, y)[:, None] + two * step(0.45, -0.55, y)[:, None]
            color = color * (1 - 0.55 * paint.ridge(y - 0.12 - 0.10 * np.sin(u * 9), 0.13))[:, None]
            glint = paint.ridge((u - 0.32) + 0.25 * y, 0.045) + 0.5 * paint.ridge((u - 0.42) + 0.25 * y, 0.020)
            return color + 0.35 * np.clip(glint, 0, 1)[:, None] * step(-0.7, -0.2, -np.abs(y))[:, None], 0.06, 0.0, 0.0 * u

        cell("lens", lens)

    return draw


# --- the shared sheet of a kit --------------------------------------------------------------------------------------------------
_SETS: dict[str, Figurine] = {}


def gear_set(kit: str) -> Figurine:
    """Boots and gloves of a kit laid out on its gear sheet, once: everyone in the same kit shares its maps."""
    if kit not in _SETS:
        f = Figurine("Gear" + kit, people.Person("Gear", 1.0, muscle=0.55), KITS[kit])
        year = KITS[kit]["year"]
        boot = plastic_boot(year)
        level = lambda c, n, p: np.where(n[:, 1] < -0.6, 0, np.where(n[:, 1] > 0.75, 1, 2 + (c[:, 0] < 0.1)))  # noqa: E731
        f.add(Part("shell", "Gear", boot["shell"], (250, 124, 60), sides, shell_paint, mirror=True, reach=0.008, subdivide=1))
        f.add(Part("cuff", "Gear", boot["cuff"], (160, 80, 36), sides, cuff_paint, mirror=True, reach=0.008, subdivide=1, drawn=boot["light"]))
        f.add(Part("sole", "Gear", boot["sole"], (76, 42, 24), level, rubber_sole, mirror=True, share={0: 0.35, 1: 0.25}, reach=0.006, subdivide=0))
        if year == 1975:  # leather, as before
            f.add(Part("glove", "Gear", wear.mitten(f.model), (380, 140, 62), front_back, paint.leather_glove, mirror=True, reach=0.010, fields=crest))
        elif year == 1990:
            f.add(Part("glove", "Gear", padded_mitten(f.model), (250, 118, 54), front_back, nylon_mitten, mirror=True, reach=0.010))
        else:
            f.add(Part("glove", "Gear", padded_glove(f.model), (430, 150, 64), front_back, nylon_mitten, mirror=True, reach=0.008))
        f.lay("Gear")
        _SETS[kit] = f
    return _SETS[kit]


def sheet(kit: str) -> dict:
    """The pictures of a kit's gear sheet."""
    return gear_set(kit).bake_sheet("Gear", cells=later_cells(KITS[kit]))


# --- skis, poles, goggles: drawn from the strips -----------------------------------------------------------------------------------
def skis(bits: Bits, year: int, design: str, detail: int = 0) -> None:
    """A pair of the year's skis on the rig's ski joints, with bindings. They keep the height the clips' outline has on the snow; short ones end earlier but bend up as far."""
    from skier_motion import SKI_PROFILE  # the clips keep this outline on the snow

    made = SKIS[year]
    zs, _, mid = (np.array(c) for c in zip(*SKI_PROFILE))
    tail, tip = made["ends"]
    share = [np.array([0.0, 0.03, 0.22, 0.475, 0.72, 0.855, 0.905, 0.945, 0.975, 0.992, 1.0]), np.array([0.0, 0.03, 0.22, 0.475, 0.72, 0.87, 0.94, 0.985, 1.0]), np.array([0.0, 0.22, 0.72, 0.90, 1.0])][detail]
    z = tail + (tip - tail) * share
    along = np.where(z > 0.5, 0.5 + (z - 0.5) * (zs[-1] - 0.5) / (tip - 0.5), np.where(z < -0.5, -0.5 + (z + 0.5) * (zs[0] + 0.5) / (tail + 0.5), z))
    y = np.interp(along, zs, mid) - 0.0095
    if year == 2015:  # a tip that only just lifts
        y = np.where(z > 0.5, y * 0.72 + 0.0002, y)
    half = np.interp(z, *zip(*made["wide"]))
    point = np.clip((tip - z) / 0.105, 0, 1)
    half = half * np.where(point < 1, np.sqrt(np.maximum(1 - (1 - point) ** 2, 0)) * 0.97 + 0.03, 1.0)
    half = np.where(share == 0, half * 0.90, half)
    thin, full = made["thick"]
    thick = thin + full * np.exp(-((z / 0.44) ** 2))
    lean = np.gradient(y, z)
    for side in ("Left", "Right"):
        x, joint = JOINTS[side + "Ski"][1][0], side + "Ski"

        def ring(profile):  # noqa: B023
            return np.array([[[x + u * w, h + v * t, a - v * t * l] for u, v in profile] for a, w, h, t, l in zip(z, half, y, thick, lean)])

        slope = 0.90 if year == 1975 else 0.80  # the later ones are bevelled along their upper edge
        top = ring([(-1.0, 0.45), (-slope, 1.0), (slope, 1.0), (1.0, 0.45)])
        base = ring([(1.0, 0.45), (1.0, 0.0), (-1.0, 0.0), (-1.0, 0.45)])
        bits.grid(top, CELLS[design], joint, around=False, centre=(x, -5, 0), slide=(1, 0))
        bits.grid(base, CELLS["base"], joint, around=False, centre=(x, 5, 0), slide=(1, 0))
        ends = np.concatenate([top[:, ::-1], base[:, ::-1][:, 1:-1]], 1)
        for i in (0, -1):
            bits.disc(ends[None, i], ends[i].mean(0), np.array([1.0, 0, 0]), np.array([0, 1.0, 0]), 0.05, CELLS["base"], joint, np.array([0, 0, -1.0 if i == 0 else 1.0]))
        if detail == 2:
            continue
        up = float(np.interp(0.05, z, y + thick))
        bind, plate, metal = CELLS["binding"], CELLS["plate"], CELLS["metal"]
        bits.box((x, up + 0.0010, 0.055), (0.052, 0.0026, 0.30), plate, joint)
        # Toe piece: a housing that narrows upwards, two wings that hold the boot's toe.
        body = lambda rows: np.array([[[x + a * w, h, c + b * d] for a, b in ((-1, -1), (1, -1), (1, 1), (-1, 1))] for h, w, c, d in rows])  # noqa: B023,E731
        bits.grid(body([(up, 0.029, 0.252, 0.040), (up + 0.024, 0.026, 0.248, 0.034), (up + 0.034, 0.014, 0.240, 0.020)]), bind, joint, ends=True)
        for e in (-1, 1):
            bits.rod([(x + e * 0.010, up + 0.022, 0.216), (x + e * 0.033, up + 0.022, 0.201), (x + e * 0.040, up + 0.021, 0.184)], (0.0060, 0.0055, 0.0040), metal, joint, sides=3)
        # Heel piece: a housing behind the boot, its lever rising to the back.
        bits.grid(body([(up, 0.026, -0.142, 0.040), (up + 0.026, 0.024, -0.136, 0.034), (up + 0.044, 0.017, -0.128, 0.022)]), bind, joint, ends=True)
        bits.rod([(x, up + 0.040, -0.132), (x, up + 0.047, -0.170), (x, up + 0.050, -0.200)], (0.0110, 0.0100, 0.0075), plate, joint, sides=4 if detail == 0 else 3, flat=0.4)
        if made["brake"]:  # two arms beside the ski, folded up while the boot stands in the binding
            for e in (-1, 1):
                w = float(np.interp(-0.10, z, half)) + 0.0045
                bits.rod([(x + e * 0.026, up + 0.003, -0.070), (x + e * w, up + 0.004, -0.090), (x + e * w, up + 0.007, -0.165)], 0.0024, metal, joint, sides=3)
                if detail == 0:
                    bits.box((x + e * w, up + 0.004, -0.180), (0.0060, 0.0095, 0.034), plate, joint)


def poles(bits: Bits, year: int, detail: int = 0) -> None:
    """Aluminium poles with moulded grips, held in the gloves: their joint sits inside the fist."""
    basket = {1975: 0.050, 1990: 0.034, 2015: 0.028}[year]
    sides_ = (6, 4, 3)[detail]
    for side in ("Left", "Right"):
        o, joint = np.array(JOINTS[side + "Pole"][1]), side + "Pole"
        d = people.SHAFT / np.linalg.norm(people.SHAFT)
        at = lambda k: o + d * k  # noqa: B023,E731
        bits.rod([at(-1.010), at(-0.975), at(-0.960)], (0.0014, 0.0040, 0.0056), CELLS["metal"], joint, sides=5 if detail == 0 else 3)
        bits.rod([at(-0.965), at(-0.300), at(-0.055)], (0.0056, 0.0078, 0.0085), CELLS["shaft"], joint, sides=sides_)
        grip = [(-0.078, 0.0110), (-0.066, 0.0150), (-0.030, 0.0135), (0.030, 0.0140), (0.052, 0.0185), (0.066, 0.0195), (0.074, 0.0120)]
        grip = grip if detail == 0 else grip[1::2]
        bits.rod([at(k) for k, _ in grip], [r for _, r in grip], CELLS["grip"], joint, sides=sides_)
        x = np.cross(d, [1.0, 0, 0])
        x /= np.linalg.norm(x)
        q = np.cross(d, x)
        m = (10, 7, 5)[detail]
        a = 2 * math.pi * np.arange(m) / m
        disc = lambda k, r: at(k) + r * (np.cos(a)[:, None] * x + np.sin(a)[:, None] * q)  # noqa: B023,E731
        rows = [disc(-0.918, 0.0070), disc(-0.926, basket * 0.75), disc(-0.930, basket), disc(-0.934, basket * 0.93), disc(-0.932, 0.0070)]
        bits.grid(np.array(rows if detail == 0 else [rows[0], rows[2], rows[4]]), CELLS["basket"], joint, centre=at(-0.928))
        if detail < 2:  # the strap: a loop of webbing from the top of the grip round the wrist
            wrist, arm = np.array(JOINTS[side + "Hand"][1]), np.array(JOINTS[side + "ForeArm"][1])
            up = (arm - wrist) / np.linalg.norm(arm - wrist)
            c = wrist + up * 0.006
            e = np.cross(up, [0, 0, 1.0])
            e /= np.linalg.norm(e)
            g = np.cross(up, e)
            v = 2 * math.pi * np.arange(8) / 8
            loop = c + e * (np.cos(v) * 0.0385)[:, None] + g * (np.sin(v) * 0.0372)[:, None] + up * (0.006 * np.cos(v - 0.6))[:, None]
            bits.grid(np.array([loop - up * 0.0085, loop + (loop - c) * 0.03, loop + up * 0.0085]), CELLS["strap"], {side + "Hand": 0.35, side + "ForeArm": 0.65}, centre=c)
            nearest = loop[np.argmin(np.linalg.norm(loop - at(0.066), axis=1))]
            bits.rod([at(0.066), (at(0.066) + nearest) / 2 + d * 0.009, nearest], 0.0056, CELLS["strap"], joint, sides=3, flat=0.4)


def wide_goggles(model: wear.Model, bits: Bits, over: list, detail: int = 0, tilt: float = 18.0, height: float = 0.016, wide: float = 47.0, high: float = 0.0310, near: float = 1.0) -> None:
    """Goggles with one wide pane in a soft frame, pushed up over the brow: they lie on what is worn there (`over`), and an elastic band runs round the head.

    `height` is where their middle sits above the skull's axis point, `wide` half their width in degrees, `high` half their height in metres,
    `near` how far they stand off against the usual depth."""
    s = wear.Skull(model, tilt=tilt)
    first = np.cumsum([0, *(len(g.bind) for g in over)])
    s.tree = wear.BVHTree.FromPolygons(np.concatenate([g.bind for g in over]).tolist(), np.concatenate([g.tris + k for g, k in zip(over, first)]).tolist())
    full = 72
    turn = 2 * math.pi * np.arange(full) / full
    levels = height + np.array([-high - 0.004, 0.0, high + 0.004])
    table = np.array([_round(s.outline(h, full), 4) for h in levels])
    table[0] = np.maximum(table[0], table[1] - 0.010)  # where the band ends, the brow falls back: foam spans that
    table[2] = np.maximum(table[2], table[1] - 0.022)

    def ring(angle, h):
        """The radius of what they lie on."""
        angle, h = np.broadcast_arrays(np.asarray(angle, float), np.asarray(h, float))
        by = np.stack([np.interp(angle, turn, row, period=2 * math.pi) for row in table])
        k = np.clip((h - levels[0]) / (levels[2] - levels[0]) * 2, 0, 2)
        i = np.minimum(k.astype(int), 1)
        f = k - i
        return np.take_along_axis(by, i[None], 0)[0] * (1 - f) + np.take_along_axis(by, (i + 1)[None], 0)[0] * f

    m = (24, 15, 9)[detail]
    t = 2 * math.pi * np.arange(720) / 720
    c, d = np.cos(t), np.sin(t)
    u, v = np.sign(c) * np.abs(c) ** 0.62, np.sign(d) * np.abs(d) ** 0.62  # a rounded box
    v = v * (1 - 0.28 * np.abs(u) ** 3)
    v = np.where(v < 0, v * (1 - 0.46 * np.exp(-((u / 0.20) ** 2))), v)  # room for the nose
    way = np.concatenate([[0], np.cumsum(np.hypot(np.diff(u) * 2.2, np.diff(v)))])  # even steps along the edge, one of them at the notch's middle
    way = (way - way[540]) % (way[-1] + way[1])
    pick = [int(np.argmin(np.abs(way - (way.max() * k / m)))) for k in range(m)]
    u, v = u[pick], v[pick]
    reach = math.radians(wide)
    radius = float(ring(math.pi / 2, height)) + 0.02

    def line(grow, stand, size=1.0):
        """A closed line round the pane: `grow` metres outside its edge, `stand` above what they lie on."""
        away = np.stack([u * reach * radius, v * high], 1)
        away = away / np.maximum(np.linalg.norm(away / [reach * radius, high], axis=1, keepdims=True), 1e-9) / [reach * radius, high]
        away /= np.linalg.norm(away, axis=1, keepdims=True)
        angle = math.pi / 2 - (u * reach * size + away[:, 0] * grow / radius)
        h = height + v * high * size + away[:, 1] * grow
        return s.at(angle, h, ring(angle, h) + stand * near)

    front = s.at(math.pi / 2, height, ring(math.pi / 2, height) + 0.0250 * near)
    pane = [line(0.0, 0.0210)] + ([line(0.0, 0.0232, 0.62)] if detail < 2 else [])
    bits.disc(np.array(pane), front, np.array([1.0, 0, 0]), s.up, 0.092, CELLS["lens"], "Head", s.ahead)
    rows = [line(0.0, 0.0200), line(0.0030, 0.0225), line(0.0085, 0.0205), line(0.0100, 0.0120), line(0.0095, 0.0060)]
    bits.grid(np.array(rows if detail == 0 else [rows[0], rows[2], rows[4]]), CELLS["frame"], "Head", centre=front - s.ahead * 0.05)
    if detail < 2:
        bits.grid(np.array([line(0.0090, 0.0065), line(0.0060, -0.0020)]), CELLS["foam"], "Head", centre=front - s.ahead * 0.05)
    # The band round the head, from one end of the frame to the other.
    n = (17, 11, 7)[detail]
    angle = np.linspace(math.pi / 2 + reach * 0.96, math.pi / 2 + 2 * math.pi - reach * 0.96, n)
    close = np.interp(np.minimum(angle - angle[0], angle[-1] - angle), [0.0, 0.30], [0.0085 * near, 0.0036])  # it leaves the frame's end and comes down to the head
    sag = -0.012 * np.sin(np.pi * (angle - angle[0]) / (angle[-1] - angle[0]))
    grid = [s.at(angle, height + sag + k * 0.0170, ring(angle, height + sag + k * 0.0170) + close + o) for k, o in ((-1.0, -0.0030), (-0.90, 0.0014), (0.0, 0.0026), (0.90, 0.0014), (1.0, -0.0030))]
    bits.grid(np.array(grid if detail == 0 else [grid[0], grid[2], grid[4]]), CELLS["elastic"], "Head", around=False, centre=s.centre)


def chin_strap(model: wear.Model, bits: Bits, detail: int = 0) -> None:
    """The strap of a helmet: from both ears round the jaw, with a buckle beside the chin."""
    if detail > 1:
        return
    r = model.rest
    skin = wear.BVHTree.FromPolygons(r.bind.tolist(), wear.triangles(r.quads[(r.group("Head", "Neck") > 0.5)[r.quads].all(1)]).tolist())
    middle = np.array([0, 1.585, 0.020 + wear._ahead(model)])
    way = []
    for t in np.radians(np.linspace(-98, 98, 15 if detail == 0 else 9)):
        d = np.array([math.sin(t), -math.cos(t), 0.30 * math.cos(t)])
        d /= np.linalg.norm(d)
        dist = skin.ray_cast((middle + d * 0.3).tolist(), (-d).tolist(), 0.3)[3]
        way.append((d, 0.3 - dist if dist is not None else 0.08))
    far = np.array([k for _, k in way])
    far = np.max([np.pad(far, 1, mode="edge")[i : i + len(far)] for i in range(3)], 0)  # webbing spans hollows
    far = np.convolve(np.pad(far, 1, mode="edge"), [0.25, 0.5, 0.25], "valid") + 0.0022
    mid = middle + np.array([d for d, _ in way]) * far[:, None]
    over = np.array([0, 0.25, 1.0]) / np.linalg.norm([0, 0.25, 1.0]) * 0.0085
    bits.grid(np.array([mid - over, mid + over]), CELLS["strap"], "Head", around=False, centre=middle)
    if detail == 0:
        along = (mid[5] - mid[3]) / np.linalg.norm(mid[5] - mid[3])
        out = (mid[4] - middle) / np.linalg.norm(mid[4] - middle) * 0.0022
        bits.rod([mid[4] + out - along * 0.013, mid[4] + out, mid[4] + out + along * 0.013], (0.0095, 0.0110, 0.0095), CELLS["clip"], "Head", sides=6, flat=0.45)


def dress(f: Figurine, kit: str, design: str = "first", goggles: list | None = None, **worn) -> None:
    """Dresses a guest's feet and hands from a shared kit and adds the year's skis and poles; `goggles` names what they lie on."""
    f.shared, f.kit = gear_set(kit).parts, kit
    year = KITS[kit]["year"]
    hand = f.model.person.build["hand"] / people.Person("Gear", 1.0).build["hand"]
    if hand < 0.99:  # a smaller size: gloves shrink towards the pole, boots towards the plate they stand on
        pole, plate = np.array(JOINTS["LeftPole"][1]), np.array([0.1, 0.0225, 0.0])
        f.fitted = {"glove": (pole, hand), **{n: (plate, np.array([0.92, 1.0, 0.94])) for n in ("shell", "cuff", "sole")}}
    for k in range(3):
        skis(f.bits[k], year, design, k)
        poles(f.bits[k], year, k)
        buckles(f.bits[k], year, k)
        if goggles:
            wide_goggles(f.model, f.bits[k], goggles, k, **worn)
