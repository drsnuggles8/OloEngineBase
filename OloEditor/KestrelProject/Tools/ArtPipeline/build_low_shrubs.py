"""Builds the low bushes of the heath: alpenrose (green, in flower, autumn), bilberry (green, autumn),
tussock grass and green alder (green, autumn, bare) (issue #2166).

    python build_low_shrubs.py            # writes Assets/Models/GroundCover/Alpenrose*, Bilberry*, Tussock* and GreenAlder*

The colours are made for the light of the start scene, so a layer needs no tint; Blender shows them too dark.
All of it is our own work: leaves are painted here one by one, no photograph is used. Needs numpy, Pillow and scipy.
A bush is one unit tall with its foot at the origin, as a foliage layer expects. Most of it is upright cards, each a twig
with five shoots seen from the side, rooted in a dark body inside; cups of four triangles with shoots seen from above close
the top, and the flowers are the same cups turned over.
The three seasons share their shape and differ in the picture.
"""

import math
from pathlib import Path

import numpy as np
from PIL import Image

import kestrel_needles as needles
from kestrel_conifer import Mesh, write_gltf

OUT = Path(__file__).resolve().parents[2] / "Assets" / "Models" / "GroundCover"
CELL, FINE = 128, 6  # one picture of the atlas, and how much finer it is painted
IMPORT_MESH = "MeshImportSettings:\n  Version: 1\n  AutoLOD:\n    PruneIslands: false\n"  # every shoot is an island
IMPORT_COLOUR = "TextureImportSettings:\n  Version: 2\n  Format: BC7\n  ColorSpace: sRGB\n  GenerateMips: true\n  AlphaMipChain: Coverage\n"  # far away the leaves keep their area
TOP, SIDE, SHADE, BUD, HEAD, MASS = (0, 1, 2), (4, 5, 6, 7), (3, 8, 9), 12, (10, 11), 14
RUST = (122, 74, 42)
WIDE = 0.34  # a near card


class Picture:
    """One square of the atlas, painted from the back to the front in units of -1 to 1."""

    def __init__(self, rng, cell=CELL):
        self.cell, n = cell, cell * FINE
        self.rng, self.color, self.alpha = rng, np.zeros((n, n, 3)), np.zeros((n, n))
        grid = (np.arange(n) + 0.5) / n * 2 - 1
        self.x, self.y = np.meshgrid(grid, -grid)

    def leaf(self, at, angle, length, width, color, *, light=1.0, bend=0.0, blunt=1.0):
        """A lance-shaped leaf with a pale rib, one half lighter than the other."""
        c, s = math.cos(angle), math.sin(angle)
        n, far = len(self.x), length + width  # only the patch the leaf can reach
        cut = [int(np.clip(math.floor(v), 0, n)) for v in ((at[0] - far + 1) / 2 * n, (at[0] + far + 1) / 2 * n + 1, (1 - at[1] - far) / 2 * n, (1 - at[1] + far) / 2 * n + 1)]
        patch = np.s_[cut[2] : cut[3], cut[0] : cut[1]]
        dx, dy = self.x[patch] - at[0], self.y[patch] - at[1]
        u, v = (dx * c + dy * s) / length, (dy * c - dx * s) / length
        v = v - bend * u * (1 - u)
        inside = (u > 0) & (u < 1)
        w = np.clip(u, 0, 1)
        half = np.where(inside, w ** (0.75 * blunt) * (1 - w) ** 0.62 / 0.42, 0) * width / length / 2
        mask = inside & (np.abs(v) < half)
        across = np.where(mask, v / np.maximum(half, 1e-6), 0)
        shade = light * (0.62 + 0.50 * np.clip(u, 0, 1)) * (1 + 0.11 * np.sign(across)) * (1 - 0.22 * np.abs(across) ** 4)
        shade = shade + 0.20 * light * np.exp(-((across / 0.10) ** 2))
        self.color[patch][mask] = np.clip(np.asarray(color, float) * shade[..., None], 0, 255)[mask]
        self.alpha[patch][mask] = 1

    def stem(self, a, b, thick, color):
        a, b = np.asarray(a, float), np.asarray(b, float)
        u = np.clip(((self.x - a[0]) * (b - a)[0] + (self.y - a[1]) * (b - a)[1]) / ((b - a) @ (b - a)), 0, 1)
        far = np.hypot(self.x - a[0] - u * (b - a)[0], self.y - a[1] - u * (b - a)[1])
        half = thick / 2 * (1 - 0.4 * u)
        mask = far < half
        self.color[mask], self.alpha[mask] = (np.asarray(color, float) * (1.15 - 0.6 * (far / half) ** 2)[..., None])[mask], 1

    def spot(self, at, radius, color):
        mask = (self.x - at[0]) ** 2 + (self.y - at[1]) ** 2 < radius**2
        self.color[mask], self.alpha[mask] = color, 1

    def small(self):
        """The picture at the atlas's size: linear colour under its coverage, bled out under the clear part."""
        weight = self.alpha.reshape(self.cell, FINE, self.cell, FINE).mean((1, 3))
        linear = needles.to_linear(self.color / 255) * self.alpha[..., None]
        color = linear.reshape(self.cell, FINE, self.cell, FINE, 3).mean((1, 3)) / np.maximum(weight, 1e-6)[..., None]
        return needles.to_srgb(needles.bleed(color, weight)), weight


def shoot(p, at, big, tone, *, leaves, rust, light, heart=(120, 84, 44)):
    """One shoot as the eye meets it: a star when it looks at you, a tuft when it leans away."""
    rng, turn = p.rng, p.rng.uniform(0, 2 * math.pi)
    lean, flat = rng.uniform(0, 2 * math.pi), rng.uniform(0.35, 1.0)  # the way it leans, and how narrow that makes it
    tone = np.asarray(tone, float) * rng.uniform(0.84, 1.14)
    for k in range(leaves):
        ring = k / leaves  # 0 is the outermost leaf; 137.5 degrees from one leaf to the next, as they grow
        angle = turn + math.radians(137.5) * k + rng.normal(0, 0.12)
        length = big * (0.98 - 0.50 * ring) * rng.uniform(0.80, 1.05)
        x, y = length * math.cos(angle) * flat + length * 0.55 * (1 - flat), length * math.sin(angle)
        x, y = x * math.cos(lean) - y * math.sin(lean), x * math.sin(lean) + y * math.cos(lean)
        color = tone * rng.uniform(0.86, 1.12) + rng.normal(0, 4, 3)
        if rng.uniform() < rust * (1.25 - 0.8 * ring):
            color = np.array(RUST) * rng.uniform(0.8, 1.15)
        p.leaf(at, math.atan2(y, x), max(math.hypot(x, y), 0.3 * big), big * rng.uniform(0.19, 0.25), color, light=light * (0.60 + 0.66 * ring), bend=rng.normal(0, 0.2))
    p.spot(at, 0.045 * big, heart)


def shoots(rng, tone, *, leaves=13, rust=0.0, light=1.0):
    """Five shoots of one branch, the farther ones first: 7 cm each on a bush of 45 cm."""
    p, turn = Picture(rng), rng.uniform(0, 2 * math.pi)
    for k in range(5):
        a, far = turn + 2 * math.pi * k / 4 + rng.normal(0, 0.2), rng.uniform(0.46, 0.56) if k < 4 else 0.08
        p_at = (far * math.cos(a), far * math.sin(a))
        shoot(p, p_at, rng.uniform(0.36, 0.46), tone, leaves=leaves, rust=rust, light=light * (0.9 if k < 4 else 1.08))
    return p


def tuft(p, at, big, lean, tone, *, leaves, rust, light):
    """A shoot from the side: leaves fan upwards from its tip like a shuttlecock, the outer ones lower and older."""
    rng, tone = p.rng, np.asarray(tone, float) * p.rng.uniform(0.88, 1.12)
    order = sorted(np.linspace(-1, 1, leaves), key=lambda k: -abs(k))
    for k in order:
        angle = math.pi / 2 + lean - k * math.radians(62) + rng.normal(0, 0.09)
        inner = 1 - abs(k)
        color = tone * rng.uniform(0.88, 1.10) * (0.66 + 0.50 * inner) + rng.normal(0, 3, 3)
        if rng.uniform() < rust * (1.3 - 0.8 * inner):
            color = np.array(RUST) * rng.uniform(0.8, 1.15)
        foot = np.asarray(at) - np.array([math.cos(math.pi / 2 + lean), math.sin(math.pi / 2 + lean)]) * 0.16 * big * (1 - inner)
        p.leaf(foot, angle, big * rng.uniform(0.84, 1.05) * (0.88 + 0.12 * inner), big * rng.uniform(0.17, 0.22), color, light=light, bend=0.30 * k)


def twig(rng, tone, *, leaves=7, rust=0.0, light=1.0, bud=False):
    """A twig with five shoots, from its root at the bottom edge."""
    p, grey, side = Picture(rng), np.array([74, 62, 50]) * light, rng.choice([-1, 1])
    fork = (rng.uniform(-0.08, 0.08), rng.uniform(-0.62, -0.50))
    tips = [(-0.62 * side, rng.uniform(-0.12, 0.05), 0.50 * side), (0.60 * side, rng.uniform(-0.24, -0.05), -0.50 * side), (-0.27 * side, rng.uniform(0.30, 0.42), 0.18 * side), (0.26 * side, rng.uniform(0.40, 0.52), -0.12 * side), (rng.uniform(-0.05, 0.05), rng.uniform(-0.10, 0.02), 0.0)]
    p.stem((0, -1), fork, 0.075, grey * 0.85)
    for x, y, lean in tips:
        p.stem(fork, (x, y), 0.050, grey * 1.1)
    for k, (x, y, lean) in enumerate(tips):
        tuft(p, (x, y - 0.15), rng.uniform(0.30, 0.36), lean * 0.9, np.asarray(tone) * 0.70, leaves=5, rust=rust, light=light * 0.85)  # last year's leaves, lower down
        tuft(p, (x, y), rng.uniform(0.36, 0.43), lean, tone, leaves=leaves, rust=rust, light=light * (0.86 if k == 4 else 1.0))
        if bud and k in (2, 3):
            for a in (-0.42, 0.40, -0.14, 0.16):
                p.leaf((x, y + 0.03), math.pi / 2 + a, 0.32, 0.11, (190, 45, 60), light=1.05)
    return p


def flower_head(rng):
    """Seven bells in a loose head: five petals each, lighter at the edge, with a deep throat."""
    p = Picture(rng)
    for k in range(7):  # the leaves under the head
        p.leaf((0, 0), 2 * math.pi * k / 7 + rng.normal(0, 0.15), rng.uniform(0.80, 0.94), 0.25, (92, 104, 42), light=0.8)
    turn = rng.uniform(0, 1)
    places = [(far * math.cos(a), far * math.sin(a)) for a, far in zip(np.linspace(0, 2 * math.pi, 7)[:-1] + turn, rng.uniform(0.38, 0.62, 6))] + [(0.0, 0.05)]
    for x, y in places:
        turn = rng.uniform(0, 2)
        tone = np.array([214, 72, 130]) * rng.uniform(0.84, 1.12)
        for k in range(5):
            p.leaf((x, y), turn + 2 * math.pi * k / 5, rng.uniform(0.29, 0.35), 0.22, tone, light=1.08, blunt=1.7)
        p.spot((x, y), 0.045, (165, 35, 85))
    return p


def seed_head(rng, tone):
    """The same shoot in autumn: brown capsules over leaves that turn."""
    p = Picture(rng)
    shoot(p, (0, 0), 0.92, tone, leaves=15, rust=0.35, light=1.0)
    for k in range(9):
        p.leaf((0, 0), 2 * math.pi * k / 9 + rng.normal(0, 0.2), rng.uniform(0.28, 0.42), 0.10, (112, 62, 44), light=1.1)
    return p


def mass(rng, leaf):
    """The inside of the bush: leaves in the shade of others, without a hole."""
    p = Picture(rng)
    p.color[:], p.alpha[:] = np.array(leaf) * 0.55, 1
    for k in range(420):
        tone = np.array(leaf) * rng.uniform(0.70, 1.35)
        p.leaf(rng.uniform(-1.15, 1.15, 2), rng.normal(math.pi / 2, 1.0), rng.uniform(0.16, 0.26), 0.075, tone)
    return p


def alpenrose_pictures(season):
    """Shoots in the same places for every season."""
    rng, autumn = np.random.default_rng(21), season == "autumn"
    fresh, deep = ((104, 96, 52), (78, 74, 42)) if autumn else ((102, 125, 48), (48, 66, 26))
    rust = 0.38 if autumn else 0.0
    pictures = {cell: shoots(rng, fresh, rust=rust) for cell in TOP}
    pictures |= {cell: twig(rng, fresh, rust=rust, light=1.04) for cell in SIDE}
    pictures |= {cell: twig(rng, deep, rust=rust or (0.08 if cell == SHADE[0] else 0), light=0.95) for cell in SHADE}
    pictures[BUD] = twig(rng, fresh, rust=rust, bud=season == "flower")
    for cell in HEAD:
        pictures[cell] = flower_head(rng) if season == "flower" else seed_head(rng, fresh) if autumn else shoots(rng, fresh)
    pictures[MASS] = mass(rng, (74, 62, 34) if autumn else (58, 76, 32))
    return pictures


def wiry(rng, tones, share, stem):
    """Bilberry: thin upright stems with small oval leaves, one left, one right."""
    p = Picture(rng)
    for x in rng.permutation(np.linspace(-0.66, 0.66, 5)):
        foot, top = np.array([0.45 * x, -1.0]), np.array([x + rng.normal(0, 0.08), rng.uniform(0.10, 0.80)])
        middle = (foot + top) / 2 + np.array([0.10 * np.sign(x) + rng.normal(0, 0.05), 0.0])
        wood = np.array(stem[int(rng.integers(len(stem)))])
        p.stem(foot, middle, 0.046, wood)
        p.stem(middle, top, 0.036, wood)
        kind = tones[int(rng.choice(len(tones), p=np.array(share) / sum(share)))]  # a whole shoot turns at once
        for k in range(8):
            t = 0.36 + 0.64 * k / 7 + rng.normal(0, 0.02)
            at = (1 - t) ** 2 * foot + 2 * t * (1 - t) * middle + t * t * top
            tone = np.array(kind) * rng.uniform(0.62, 1.22) * (0.66 + 0.40 * t)
            long = rng.uniform(0.21, 0.36) * (1.0 - 0.25 * (k == 7))
            p.leaf(at, math.pi / 2 + (-1) ** k * rng.uniform(0.35, 1.25) * (k < 7), long, 0.52 * long, tone, light=1.0, blunt=0.85, bend=rng.normal(0, 0.2))
    return p


def bilberry_pictures(season):
    rng, autumn = np.random.default_rng(8), season == "autumn"
    tones, share = ([(122, 27, 21), (86, 20, 18), (148, 40, 26), (156, 84, 32), (98, 100, 38), (104, 58, 30)], (4, 4, 1.6, 1.6, 1.8, 1.2)) if autumn else ([(80, 100, 34), (94, 114, 40), (108, 120, 44)], (3, 2, 1))
    pictures = {cell: wiry(rng, tones, share, [(88, 94, 40), (92, 50, 34)]) for cell in range(3)}
    pictures[3] = mass(rng, (66, 27, 18) if autumn else (58, 80, 34))
    return pictures


def blades(rng, tones, count, spread, *, heads=False, low=0.55, thick=0.029):
    """A sheaf from one root: each blade leaves it almost upright and arches over to its own side."""
    p = Picture(rng)
    for k in range(count):
        side = rng.uniform(-1, 1)
        tone = np.array(tones[int(rng.integers(len(tones)))]) * rng.uniform(0.82, 1.12)
        high, reach = rng.uniform(low, 1.86), side * spread * rng.uniform(0.7, 1.0)
        droop = abs(side) * rng.uniform(0.05, 0.45) * high
        last, steps = None, 9
        for i in range(steps + 1):
            t = i / steps
            at = (0.16 * side + reach * t**1.7, -1.0 + high * t - droop * t**3)
            if last:
                p.stem(last, at, thick * (1 - 0.25 * t), tone * (0.70 + 0.34 * t))
            last = at
        if heads:
            for i in range(5):
                p.leaf((last[0] - 0.02 * i * np.sign(side), last[1] - 0.055 * i), math.pi / 2 - 0.4 * side - 0.30 * np.sign(side), 0.085, 0.024, tone * 1.05)
    return p


def tussock_pictures(season):
    rng, dry = np.random.default_rng(31), season == "dry"
    straw = [(136, 114, 70), (124, 102, 62), (146, 126, 82), (112, 90, 54)]
    green = [(126, 106, 62), (112, 94, 54), (136, 116, 72)] if dry else [(84, 110, 48), (96, 116, 54), (128, 124, 70)]
    return {0: blades(rng, green, 38, 0.72), 1: blades(rng, straw, 34, 0.90), 2: blades(rng, straw[:3], 6, 0.72, heads=True, low=1.35, thick=0.024), 3: blades(rng, [(110, 92, 62), (122, 104, 72), (98, 80, 54)], 40, 0.98, low=0.7)}


def tussock(uprights, skirt, stalks):
    """A heart of upright sheaves, a skirt of dead straw that falls outward, and a few stalks above it."""
    rng, mesh = np.random.default_rng(12), Bush("TussockFoliage", 2)

    def sheaf(cell, a, far, lean, wide, high, turn, fallen=False):
        out = np.array([math.cos(a), 0.0, math.sin(a)])
        lean, high = lean + 0.30 * math.cos(a - 0.6) * (lean < 1.0), high * (1 + 0.16 * math.cos(a - 0.6))  # the whole clump leans one way
        side = np.array([-math.sin(a + turn), 0.0, math.cos(a + turn)])
        rows, n = [], out * 0.35 + np.array([0, 0.9, 0])
        for t, bow in ((0.0, 0.0), (0.55, 0.32), (1.0, 1.0)):
            p = (out * [1.12, 1, 0.92]) * (far + high * math.sin(lean) * (0.35 * t + 0.65 * bow)) + np.array([0, high * (math.cos(lean) * t + 0.30 * math.sin(lean) * (t - bow)), 0])
            if fallen:  # the dead skirt rises a little and lies down again
                p = out * (far + 0.92 * high * t) + np.array([0, (0.03, 0.17, 0.0)[len(rows)], 0])
            p[1] = max(p[1], -0.02) - 0.02 * (t < 0.01)
            rows.append([mesh.vertex(p + x * wide / 2 * side, n + 0.4 * x * side, mesh.at(cell, x, 2 * t - 1)) for x in (-1, 1)])
        for (q, w), (e, f) in zip(rows, rows[1:]):
            mesh.quad(mesh.material, q, w, f, e)

    for k in range(uprights):
        a, far = 2.4 * k, 0.30 * math.sqrt((k + 0.5) / uprights)
        sheaf(0 if rng.uniform() < 0.62 else 1, a, far, 0.15 + 1.9 * far + rng.normal(0, 0.10), rng.uniform(0.50, 0.70), rng.uniform(0.44, 0.66), rng.normal(0, 0.5))
    for k in range(skirt):
        sheaf(3 if k % 3 else 1, 2 * math.pi * (k + rng.uniform(0, 0.7)) / skirt, rng.uniform(0.08, 0.22), 1.3, rng.uniform(0.55, 0.85), rng.uniform(0.50, 0.88), rng.normal(0, 0.3), fallen=True)
    for k in range(stalks):
        sheaf(2, 2.4 * k + 1, rng.uniform(0.05, 0.26), rng.uniform(0.10, 0.60), rng.uniform(0.5, 0.8), rng.uniform(0.80, 1.12), rng.normal(0, 0.8))
    return mesh


def spray(rng, tones, share):
    """The end of an alder's stem: a zigzag twig with side twigs, `share` of its leaves on it, last year's cones between them."""
    p, bark, leaves = Picture(rng, 256), np.array([68, 62, 57]), []

    def grow(at, angle, length, thick, depth):
        at, side = np.asarray(at, float), rng.choice([-1, 1])
        steps = max(int(length / 0.125), 2)
        for k in range(steps):
            end = at + length / steps * np.array([math.cos(angle), math.sin(angle)])
            if abs(end[0]) > 0.84 or end[1] > 0.84:  # nothing may touch the picture's edge: it would be cut off straight
                break
            p.stem(at, end, thick * (1 - 0.6 * k / steps), bark * rng.uniform(0.85, 1.12))
            at, side = end, -side
            leaves.extend((at, angle + e * side * rng.uniform(0.4, 1.2)) for e in (1, -1))
            if depth and k > 0:
                grow(at, angle + side * rng.uniform(0.40, 0.80), length * (0.56 - 0.34 * k / steps), thick * 0.62, depth - 1)
            angle += rng.normal(0, 0.10) + 0.10 * (math.pi / 2 - angle)
        leaves.append((at, angle))

    grow((0.0, -1.0), math.pi / 2 + rng.normal(0, 0.06), 1.74, 0.036, 2)
    for k in rng.permutation(len(leaves))[: int(0.045 * len(leaves))]:
        p.leaf(leaves[k][0], -math.pi / 2 + rng.normal(0, 0.4), 0.070, 0.046, (62, 44, 32), blunt=0.6)
    order = rng.permutation(len(leaves))[: int(share * len(leaves))]
    for k in order:
        tone = np.array(tones[int(rng.integers(len(tones)))]) * rng.uniform(0.72, 1.18) * (0.62 + 0.42 * (leaves[k][0][1] + 1) / 2)
        long = rng.uniform(0.085, 0.155)
        p.leaf(leaves[k][0], leaves[k][1] + rng.normal(0, 0.25), long, 0.66 * long, tone, blunt=0.80)
    return p


def alder_bark(rng):
    p = Picture(rng, 256)
    spots = 1 + 0.10 * np.sin(p.y * 31 + 3 * np.sin(p.x * 4)) + 0.07 * rng.standard_normal(p.x.shape)
    p.color[:], p.alpha[:] = np.array([74, 69, 64]) * spots[..., None], 1
    for _ in range(60):  # the pale cross marks of alder bark
        at = rng.uniform(-1, 1, 2)
        p.leaf(at, rng.normal(0, 0.1), rng.uniform(0.10, 0.22), 0.022, (112, 107, 100))
    return p


def alder_pictures(season):
    tones = {"green": [(68, 98, 36), (80, 110, 42), (54, 80, 32)], "autumn": [(98, 106, 46), (84, 96, 44), (142, 116, 52), (104, 74, 42), (110, 108, 48)], "bare": [(96, 74, 44)]}[season]
    pictures = {cell: spray(np.random.default_rng(50 + cell), tones, {"green": 0.52, "autumn": 0.34, "bare": 0.004}[season]) for cell in range(3)}
    pictures[3] = alder_bark(np.random.default_rng(60))
    return pictures


def alder(stems, sides, joints, sprays):
    """Stems that leave the root almost level and bend upwards, as snow has pressed them; sprays on their upper half."""
    rng, mesh = np.random.default_rng(77), Bush("GreenAlderFoliage", 2)
    for k in range(stems):
        a, far = 2 * math.pi * (k + rng.uniform(-0.25, 0.25)) / stems, rng.uniform(0.20, 0.78)
        out, high, twist = np.array([math.cos(a), 0, math.sin(a)]), rng.uniform(0.62, 0.86) * (1.08 - 0.25 * far), rng.normal(0, 0.16)
        across = np.array([-math.sin(a), 0, math.cos(a)])

        root = rng.normal(0, 0.055, 3) * [1, 0, 1]

        def on(t):  # all lean one way: downhill, if the layer turns them so
            return root + np.array([0.20 * t**1.3, 0, 0]) + out * (0.03 + far * t**0.72) + np.array([0, high * (0.30 * t + 0.70 * t**1.9), 0]) + across * twist * math.sin(2.6 * t)

        rings = []
        for j in range(joints + 1):
            t = j / joints
            along = on(min(t + 0.02, 1)) - on(max(t - 0.02, 0))
            _, u, v = frame(along, 0.0)
            thick = 0.021 * rng.uniform(0.95, 1.05) * (1 - 0.72 * t)
            ring = []
            for e in range(sides + 1):
                w = 2 * math.pi * e / sides
                way = math.cos(w) * u + math.sin(w) * v
                ring.append(mesh.vertex(on(t) + thick * way, way + np.array([0, 0.25, 0]), mesh.at(3, -0.9 + 1.8 * (e / sides) * 0.35 + 0.25 * (k % 5), (-0.95, 0.95)[j % 2])))
            rings.append(ring)
        for low, up in zip(rings, rings[1:]):
            for e in range(sides):
                mesh.quad(mesh.material, low[e], low[e + 1], up[e + 1], up[e])
        for j in range(sprays):
            t = 0.40 + 0.60 * (j + rng.uniform(0.2, 0.8)) / sprays if j < sprays - 1 else 0.97
            aim = (on(min(t + 0.05, 1.0)) - on(t - 0.05)) + 0.05 * out + rng.normal(0, 0.035, 3)
            aim /= np.linalg.norm(aim)
            aim[1] = max(aim[1], 0.66)  # no level shelves
            size = rng.uniform(0.29, 0.42)
            card(mesh, on(t) - 0.02 * aim, aim, size * 0.95, size, int(rng.integers(3)), rng.uniform(0, 7), out * 0.55 + np.array([0, 0.7, 0]))
    return mesh


def atlas(name, pictures, cells, fill):
    side = pictures[fill].cell
    sheet, cover = np.zeros((cells * side, cells * side, 3)), np.zeros((cells * side, cells * side))
    for cell in range(cells**2):
        y, x = divmod(cell, cells)
        color, alpha = pictures.get(cell, pictures[fill]).small()
        spot = np.s_[y * side : (y + 1) * side, x * side : (x + 1) * side]
        sheet[spot], cover[spot] = color, needles.solidify(alpha)
    Image.fromarray((np.dstack([sheet, cover]).clip(0, 1) * 255).round().astype(np.uint8)).save(OUT / f"{name}.png", optimize=True)
    (OUT / f"{name}.png.oloimport").write_text(IMPORT_COLOUR, encoding="utf-8", newline="\n")


class Bush(Mesh):
    """A mesh with one leaf material whose atlas has `cells` pictures in a row."""

    def __init__(self, material, cells):
        super().__init__()
        self.material, self.cells = material, cells

    def at(self, cell, u, v):
        y, x = divmod(cell, self.cells)
        return (x + 0.5 + 0.485 * u) / self.cells, (y + 0.5 - 0.485 * v) / self.cells


def frame(direction, roll):
    d = np.asarray(direction, float) / np.linalg.norm(direction)
    side = np.cross(d, [0.31, 0.12, 0.94])
    side /= np.linalg.norm(side)
    other = np.cross(d, side)
    return d, side * math.cos(roll) + other * math.sin(roll), other * math.cos(roll) - side * math.sin(roll)


def cup(mesh, at, direction, wide, deep, cell, roll, out):
    """Four triangles round the shoot's heart; `deep` lifts the leaf tips above it, below 0 it is a ball's upper half."""
    d, a, b = frame(direction, roll)
    heart = mesh.vertex(at, out, mesh.at(cell, 0, 0))
    ring = [mesh.vertex(at + wide / 2 * (x * a + y * b) + deep * d, 0.75 * out + 0.45 * (x * a + y * b), mesh.at(cell, x, y)) for x, y in ((-1, -1), (1, -1), (1, 1), (-1, 1))]
    for k in range(4):
        mesh.triangle(mesh.material, heart, ring[k], ring[(k + 1) % 4])


def card(mesh, foot, direction, wide, high, cell, roll, out):
    """An upright picture on two triangles, its foot in the bush."""
    d, side, _ = frame(direction, roll)
    corners = [mesh.vertex(foot + x * wide / 2 * side + y * high * d, out + 0.35 * x * side, mesh.at(cell, x, 2 * y - 1)) for x, y in ((-1, 0), (1, 0), (1, 1), (-1, 1))]
    mesh.quad(mesh.material, *corners)


def dome(mesh, seed, stretch, uprights, sides, wide, side, shade_cells, body, *, ragged=0.13, tops=0, heads=0, bud=None):
    """`uprights` twigs all over an uneven dome, `tops` cups on its upper half, a dark body with `sides` sides, `heads` flowers."""
    rng = np.random.default_rng(seed)
    lumps = []  # what stands out of the carpet, then the hollows
    for k in range(17):
        a, e = 2.4 * k + rng.uniform(0, 0.8), rng.uniform(0.15, 1.35)
        lumps.append((np.array([math.cos(a) * math.cos(e), math.sin(e), math.sin(a) * math.cos(e)]), rng.uniform(0.10, 0.30) if k < 11 else rng.uniform(-0.26, -0.14)))

    def skin(n):
        far = 0.86 + min(sum(h * math.exp(-((1 - n @ c) / (0.055 if h > 0 else 0.030))) for c, h in lumps), 0.24)
        return n * far * np.array(stretch)

    def outward(n):
        o = n * np.array([0.9, 1.0, 0.9]) + np.array([0, 0.75, 0])
        return o / np.linalg.norm(o)

    # Each shoot goes where the largest hole is, measured on the skin itself: chance, or even steps on a sphere, leave bald places.
    y = rng.uniform(0.0, 1.0, 6000)
    a, flat = rng.uniform(0, 2 * math.pi, len(y)), np.sqrt(1 - y * y)
    ways = np.stack([flat * np.cos(a), y, flat * np.sin(a)], 1)
    skins = np.array([skin(n) for n in ways])

    def spread(count, lowest):
        if not count:
            return []
        fit = np.where(ways[:, 1] >= lowest, 1.0, 0.0)
        gap, chosen = fit * 9.0, [int(np.argmax(fit))]
        for _ in range(count - 1):
            gap = np.minimum(gap, np.linalg.norm(skins - skins[chosen[-1]], axis=1) * fit)
            chosen.append(int(np.argmax(gap)))
        return ways[chosen]

    for n in spread(uprights, 0.0):
        shade = rng.uniform() < 0.95 - 0.95 * n[1]
        high = wide * rng.uniform(1.05 - ragged, 1.05 + ragged) * (0.88 if shade else 1.0)
        aim = outward(n) + rng.normal(0, 0.16, 3)
        aim /= np.linalg.norm(aim)
        foot = skin(n) * (0.95 if shade else 1.0) - aim * high * 0.86
        foot[1] = max(foot[1], -0.04)
        cell = bud if bud and rng.uniform() < 0.06 else int(rng.choice(shade_cells if shade else side))
        card(mesh, foot, aim, wide * rng.uniform(0.95, 1.15), high, cell, rng.uniform(0, 7), outward(n))
    for n in spread(tops, 0.22):
        size = wide * rng.uniform(0.80, 1.05)
        cup(mesh, skin(n) - 0.04 * outward(n), outward(n) + rng.normal(0, 0.2, 3), size, size * rng.uniform(0.25, 0.45), int(rng.choice(TOP)), rng.uniform(0, 7), outward(n))
    rings = []
    for y, share in ((0.0, 0.62), (0.42, 0.64), (0.80, 0.64)):
        rings.append([])
        for k in range(sides + 1):
            a = 2 * math.pi * (k % sides) / sides
            n = np.array([math.sqrt(1 - y * y) * math.cos(a), y, math.sqrt(1 - y * y) * math.sin(a)])
            rings[-1].append(mesh.vertex(skin(n) * share * (1 + 0.06 * math.sin(5 * a + 9 * y)), outward(n), mesh.at(body, (-0.95, 0.95)[k % 2], (-0.5, 0.5)[len(rings) % 2])))
    for low, high in zip(rings, rings[1:]):
        for k in range(sides):
            mesh.quad(mesh.material, low[k], low[k + 1], high[k + 1], high[k])
    crown = mesh.vertex(skin(np.array([0, 1.0, 0])) * 0.64, (0, 1, 0), mesh.at(body, 0, -0.75))
    for k in range(sides):
        mesh.triangle(mesh.material, rings[-1][k], rings[-1][k + 1], crown)
    groups = spread(heads * 2 // 3, 0.24) if heads else []
    for k in range(heads):  # some stand in pairs
        n = groups[k % len(groups)] + rng.normal(0, 0.05, 3) * (k >= len(groups))
        n /= np.linalg.norm(n)
        size = 0.150 * rng.uniform(0.85, 1.15) * wide / WIDE
        cup(mesh, skin(n) * 0.95 + np.array([0, 0.075, 0]), outward(n), size, -0.42 * size, int(rng.choice(HEAD)), rng.uniform(0, 7), outward(n))
    mesh.position = [np.maximum(p, (-9, -0.04, -9)) for p in mesh.position]
    return mesh


def write(mesh, name, picture):
    material = {mesh.material: {"pbrMetallicRoughness": {"baseColorTexture": {"index": 0}, "metallicFactor": 0.0, "roughnessFactor": 0.7}, "alphaMode": "MASK", "alphaCutoff": 0.5, "doubleSided": True}}
    write_gltf(mesh, OUT / f"{name}.gltf", 1 / max(p[1] for p in mesh.position), material, [f"{picture}.png"])
    (OUT / f"{name}.gltf.oloimport").write_text(IMPORT_MESH, encoding="utf-8", newline="\n")
    print(f"{name}: {mesh.triangles()} triangles")


def alpenrose(uprights, tops, sides, heads, wide):
    return dome(Bush("AlpenroseFoliage", 4), 3, (1.62, 0.92, 1.38), uprights, sides, wide, SIDE, SHADE, MASS, tops=tops, heads=heads, bud=BUD)


def bilberry(uprights, sides, wide):
    return dome(Bush("BilberryFoliage", 2), 5, (1.50, 0.86, 1.30), uprights, sides, wide, (0, 1, 2), (0, 1, 2), 3, ragged=0.36)


if __name__ == "__main__":
    near, far = alpenrose(262, 86, 11, 32, WIDE), alpenrose(76, 20, 7, 11, 1.7 * WIDE)
    for suffix, season in (("", "green"), ("Flower", "flower"), ("Autumn", "autumn")):
        name = f"Alpenrose{suffix}"
        atlas(name, alpenrose_pictures(season), 4, MASS)
        write(near, name, name)
        write(far, f"{name}Far", name)
    near, far = bilberry(200, 9, 0.46), bilberry(62, 6, 0.80)
    for suffix, season in (("", "green"), ("Autumn", "autumn")):
        name = f"Bilberry{suffix}"
        atlas(name, bilberry_pictures(season), 2, 3)
        write(near, name, name)
        write(far, f"{name}Far", name)
    near, far = tussock(56, 32, 12), tussock(16, 9, 4)
    for suffix, season in (("", "summer"), ("Dry", "dry")):
        name = f"Tussock{suffix}"
        atlas(name, tussock_pictures(season), 2, 3)
        write(near, name, name)
        write(far, f"{name}Far", name)
    near, far = alder(21, 3, 4, 14), alder(11, 3, 2, 7)
    for suffix, season in (("", "green"), ("Autumn", "autumn"), ("Bare", "bare")):
        name = f"GreenAlder{suffix}"
        atlas(name, alder_pictures(season), 2, 3)
        write(near, name, name)
        write(far, f"{name}Far", name)
