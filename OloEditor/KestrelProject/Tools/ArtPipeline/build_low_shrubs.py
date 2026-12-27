"""Builds the low bushes of the heath: alpenrose (green, in flower, autumn) and bilberry (green, autumn) (issue #2166).

    python build_low_shrubs.py            # writes Assets/Models/GroundCover/Alpenrose* and Bilberry*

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

    def __init__(self, rng):
        n = CELL * FINE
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
        weight = self.alpha.reshape(CELL, FINE, CELL, FINE).mean((1, 3))
        linear = needles.to_linear(self.color / 255) * self.alpha[..., None]
        color = linear.reshape(CELL, FINE, CELL, FINE, 3).mean((1, 3)) / np.maximum(weight, 1e-6)[..., None]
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
    p, grey, side = Picture(rng), np.array([128, 116, 104]) * light, rng.choice([-1, 1])
    fork = (rng.uniform(-0.08, 0.08), rng.uniform(-0.62, -0.50))
    tips = [(-0.62 * side, rng.uniform(-0.12, 0.05), 0.50 * side), (0.60 * side, rng.uniform(-0.24, -0.05), -0.50 * side), (-0.27 * side, rng.uniform(0.30, 0.42), 0.18 * side), (0.26 * side, rng.uniform(0.40, 0.52), -0.12 * side), (rng.uniform(-0.05, 0.05), rng.uniform(-0.10, 0.02), 0.0)]
    p.stem((0, -1), fork, 0.075, grey * 0.85)
    for x, y, lean in tips:
        p.stem(fork, (x, y), 0.050, grey * 1.1)
    for k, (x, y, lean) in enumerate(tips):
        tuft(p, (x, y - 0.15), rng.uniform(0.24, 0.29), lean * 0.9, np.asarray(tone) * 0.70, leaves=3, rust=rust, light=light * 0.85)  # last year's leaves, lower down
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
    p.color[:], p.alpha[:] = (26, 31, 14), 1
    for k in range(420):
        tone = np.array(leaf) * rng.uniform(0.45, 1.15)
        p.leaf(rng.uniform(-1.15, 1.15, 2), rng.normal(math.pi / 2, 1.0), rng.uniform(0.16, 0.26), 0.075, tone)
    return p


def alpenrose_pictures(season):
    """Shoots in the same places for every season."""
    rng, autumn = np.random.default_rng(21), season == "autumn"
    fresh, deep = ((104, 96, 52), (78, 74, 42)) if autumn else ((116, 136, 62), (60, 80, 40))
    rust = 0.38 if autumn else 0.0
    pictures = {cell: shoots(rng, fresh, rust=rust) for cell in TOP}
    pictures |= {cell: twig(rng, fresh, rust=rust, light=1.04) for cell in SIDE}
    pictures |= {cell: twig(rng, deep, rust=rust or (0.08 if cell == SHADE[0] else 0), light=0.95) for cell in SHADE}
    pictures[BUD] = twig(rng, fresh, rust=rust, bud=season == "flower")
    for cell in HEAD:
        pictures[cell] = flower_head(rng) if season == "flower" else seed_head(rng, fresh) if autumn else shoots(rng, fresh)
    pictures[MASS] = mass(rng, (74, 62, 34) if autumn else (62, 76, 32))
    return pictures


def wiry(rng, tones, stem):
    """Bilberry: thin upright stems with small oval leaves, one left, one right."""
    p = Picture(rng)
    for x in rng.permutation(np.linspace(-0.62, 0.62, 5)):
        foot, top = np.array([0.35 * x, -1.0]), np.array([x + rng.normal(0, 0.05), rng.uniform(0.35, 0.82)])
        middle = (foot + top) / 2 + np.array([0.10 * np.sign(x), 0.0])
        p.stem(foot, middle, 0.050, stem)
        p.stem(middle, top, 0.036, stem)
        for k in range(11):
            t = 0.30 + 0.70 * k / 10
            at = (1 - t) ** 2 * foot + 2 * t * (1 - t) * middle + t * t * top
            tone = np.array(tones[int(rng.integers(len(tones)))]) * rng.uniform(0.80, 1.15) * (0.70 + 0.35 * t)
            long = rng.uniform(0.19, 0.26) * (1.0 - 0.25 * (k == 10))
            p.leaf(at, math.pi / 2 + (-1) ** k * rng.uniform(0.5, 1.05) * (k < 10), long, 0.56 * long, tone, light=1.0, blunt=0.75)
    return p


def bilberry_pictures(season):
    rng, autumn = np.random.default_rng(8), season == "autumn"
    tones = [(172, 40, 34), (186, 58, 36), (128, 30, 30), (196, 104, 44), (150, 44, 38)] if autumn else [(92, 126, 52), (104, 138, 58), (80, 112, 48)]
    pictures = {cell: wiry(rng, tones, (110, 92, 48) if autumn else (92, 112, 52)) for cell in range(3)}
    pictures[3] = mass(rng, (112, 40, 30) if autumn else (58, 78, 34))
    return pictures


def atlas(name, pictures, cells, fill):
    sheet, cover = np.zeros((cells * CELL, cells * CELL, 3)), np.zeros((cells * CELL, cells * CELL))
    for cell in range(cells**2):
        y, x = divmod(cell, cells)
        color, alpha = pictures.get(cell, pictures[fill]).small()
        spot = np.s_[y * CELL : (y + 1) * CELL, x * CELL : (x + 1) * CELL]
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


def dome(mesh, seed, stretch, uprights, sides, wide, side, shade_cells, body, *, tops=0, heads=0, bud=None):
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
        high = wide * rng.uniform(0.92, 1.18) * (0.88 if shade else 1.0)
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
    for y, share in ((0.0, 0.74), (0.42, 0.74), (0.80, 0.72)):
        rings.append([])
        for k in range(sides + 1):
            a = 2 * math.pi * (k % sides) / sides
            n = np.array([math.sqrt(1 - y * y) * math.cos(a), y, math.sqrt(1 - y * y) * math.sin(a)])
            rings[-1].append(mesh.vertex(skin(n) * share * (1 + 0.06 * math.sin(5 * a + 9 * y)), outward(n), mesh.at(body, (-0.95, 0.95)[k % 2], (-0.5, 0.5)[len(rings) % 2])))
    for low, high in zip(rings, rings[1:]):
        for k in range(sides):
            mesh.quad(mesh.material, low[k], low[k + 1], high[k + 1], high[k])
    crown = mesh.vertex(skin(np.array([0, 1.0, 0])) * 0.72, (0, 1, 0), mesh.at(body, 0, -0.75))
    for k in range(sides):
        mesh.triangle(mesh.material, rings[-1][k], rings[-1][k + 1], crown)
    groups = spread(heads * 2 // 3, 0.24) if heads else []
    for k in range(heads):  # some stand in pairs
        n = groups[k % len(groups)] + rng.normal(0, 0.05, 3) * (k >= len(groups))
        n /= np.linalg.norm(n)
        size = 0.150 * rng.uniform(0.85, 1.15) * wide / WIDE
        cup(mesh, skin(n) + 0.07 * outward(n), outward(n), size, -0.42 * size, int(rng.choice(HEAD)), rng.uniform(0, 7), outward(n))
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
    return dome(Bush("BilberryFoliage", 2), 5, (1.50, 0.86, 1.30), uprights, sides, wide, (0, 1, 2), (0, 1, 2), 3)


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
