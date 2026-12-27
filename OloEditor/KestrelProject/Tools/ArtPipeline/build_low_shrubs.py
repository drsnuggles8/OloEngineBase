"""Builds the low bushes of the heath: alpenrose, green, in flower and in autumn (issue #2166).

    python build_low_shrubs.py            # writes Assets/Models/GroundCover/Alpenrose*

All of it is our own work: leaves are painted here one by one, no photograph is used. Needs numpy, Pillow and scipy.
A bush is one unit tall with its foot at the origin, as a foliage layer expects. It is a dome of shoots; each shoot is a
cup of four triangles with one rosette of leaves on it, so it opens upwards from the side and is a star from above.
The three seasons share their shape and differ in the picture.
"""

import math
from pathlib import Path

import numpy as np
from PIL import Image

import kestrel_needles as needles
from kestrel_conifer import Mesh, write_gltf

OUT = Path(__file__).resolve().parents[2] / "Assets" / "Models" / "GroundCover"
SIZE, CELL, FINE = 512, 128, 6  # the atlas, one picture in it, and how much finer it is painted
MATERIAL = "AlpenroseFoliage"
IMPORT_MESH = "MeshImportSettings:\n  Version: 1\n  AutoLOD:\n    PruneIslands: true\n"
IMPORT_COLOUR = "TextureImportSettings:\n  Version: 2\n  Format: BC7\n  ColorSpace: sRGB\n  GenerateMips: true\n"
FRESH, DEEP, INNER, HEAD = (0, 1, 2, 3), (4, 5, 6, 7), (8, 9), (10, 11, 12)
BARK, MASS = 13, 14


class Picture:
    """One square of the atlas, painted from the back to the front in units of -1 to 1."""

    def __init__(self, rng):
        n = CELL * FINE
        self.rng, self.color, self.alpha = rng, np.zeros((n, n, 3)), np.zeros((n, n))
        grid = (np.arange(n) + 0.5) / n * 2 - 1
        self.x, self.y = np.meshgrid(grid, -grid)

    def leaf(self, at, angle, length, width, color, *, light=1.0, bend=0.0, blunt=0.9):
        """A lance-shaped leaf with a pale rib, one half lighter than the other."""
        c, s = math.cos(angle), math.sin(angle)
        n, far = len(self.x), length + width  # only the patch the leaf can reach
        cut = [int(np.clip(math.floor(v), 0, n)) for v in ((at[0] - far + 1) / 2 * n, (at[0] + far + 1) / 2 * n + 1, (1 - at[1] - far) / 2 * n, (1 - at[1] + far) / 2 * n + 1)]
        patch = np.s_[cut[2] : cut[3], cut[0] : cut[1]]
        dx, dy = self.x[patch] - at[0], self.y[patch] - at[1]
        u, v = (dx * c + dy * s) / length, (dy * c - dx * s) / length
        v = v - bend * u * (1 - u)
        inside = (u > 0) & (u < 1)
        half = np.where(inside, np.sin(math.pi * np.clip(u, 0, 1) ** blunt) ** 0.62, 0) * width / length / 2
        mask = inside & (np.abs(v) < half)
        across = np.where(mask, v / np.maximum(half, 1e-6), 0)
        shade = light * (0.62 + 0.50 * np.clip(u, 0, 1)) * (1 + 0.11 * np.sign(across)) * (1 - 0.22 * np.abs(across) ** 4)
        shade = shade + 0.20 * light * np.exp(-((across / 0.10) ** 2))
        self.color[patch][mask] = np.clip(np.asarray(color, float) * shade[..., None], 0, 255)[mask]
        self.alpha[patch][mask] = 1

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
            color = np.array([134, 74, 30]) * rng.uniform(0.75, 1.1)
        p.leaf(at, math.atan2(y, x), max(math.hypot(x, y), 0.3 * big), big * rng.uniform(0.22, 0.31), color, light=light * (0.66 + 0.60 * ring), bend=rng.normal(0, 0.2))
    p.spot(at, 0.045 * big, heart)


def shoots(rng, tone, *, leaves=13, rust=0.0, light=1.0):
    """Five shoots of one branch, the farther ones first: 7 cm each on a bush of 45 cm."""
    p, turn = Picture(rng), rng.uniform(0, 2 * math.pi)
    for k in range(5):
        a, far = turn + 2 * math.pi * k / 4 + rng.normal(0, 0.2), rng.uniform(0.46, 0.56) if k < 4 else 0.08
        p_at = (far * math.cos(a), far * math.sin(a))
        shoot(p, p_at, rng.uniform(0.36, 0.46), tone, leaves=leaves, rust=rust, light=light * (0.9 if k < 4 else 1.08))
    return p


def flower_head(rng, bud=False):
    """Ten bells in a round head: five petals each, with a deep throat."""
    p = Picture(rng)
    for k in range(7):  # the leaves under the head
        p.leaf((0, 0), 2 * math.pi * k / 7 + rng.normal(0, 0.15), rng.uniform(0.80, 0.94), 0.25, (92, 104, 42), light=0.8)
    places = [(0.52 * math.cos(a), 0.52 * math.sin(a)) for a in np.linspace(0, 2 * math.pi, 8)[:-1] + rng.uniform(0, 1)]
    places += [(0.22 * math.cos(a), 0.22 * math.sin(a)) for a in np.linspace(0, 2 * math.pi, 4)[:-1] + rng.uniform(0, 1)]
    for x, y in places:
        x, y, turn = x + rng.normal(0, 0.03), y + rng.normal(0, 0.03), rng.uniform(0, 2)
        tone = np.array([214, 52, 112]) * rng.uniform(0.86, 1.10)
        if bud:
            p.leaf((x * 0.5, y * 0.5), math.atan2(y, x), 0.34, 0.13, (196, 34, 58), light=1.0)
            continue
        for k in range(5):
            p.leaf((x, y), turn + 2 * math.pi * k / 5, 0.25, 0.17, tone, light=1.08, blunt=1.25)
        p.spot((x, y), 0.040, (150, 20, 62))
    return p


def seed_head(rng, tone):
    """The same shoot in autumn: brown capsules over leaves that turn."""
    p = Picture(rng)
    shoot(p, (0, 0), 0.92, tone, leaves=15, rust=0.35, light=1.0)
    for k in range(9):
        p.leaf((0, 0), 2 * math.pi * k / 9 + rng.normal(0, 0.2), rng.uniform(0.28, 0.42), 0.10, (112, 62, 44), light=1.1)
    return p


def mass(rng):
    """The inside of the bush: leaves in the shade of others, without a hole."""
    p = Picture(rng)
    p.color[:], p.alpha[:] = (16, 17, 9), 1
    for k in range(420):
        tone = np.array([62, 70, 34]) * rng.uniform(0.45, 1.15)
        p.leaf(rng.uniform(-1.15, 1.15, 2), rng.normal(math.pi / 2, 1.0), rng.uniform(0.16, 0.26), 0.075, tone)
    return p


def bark(rng):
    p = Picture(rng)
    rings = 1 + 0.16 * np.sin(p.y * 23 + 2 * np.sin(p.x * 5)) + 0.10 * rng.standard_normal(p.x.shape)
    p.color[:], p.alpha[:] = np.array([112, 102, 90]) * (rings * (1 - 0.35 * p.x**2))[..., None], 1
    return p


def atlas(name, season):
    """Shoots in the same places for every season."""
    rng, autumn = np.random.default_rng(21), season == "autumn"
    fresh, deep = ((128, 116, 46), (92, 78, 36)) if autumn else ((136, 142, 66), (94, 104, 50))
    rust = 0.30 if autumn else 0.015
    sheet, cover = np.zeros((SIZE, SIZE, 3)), np.zeros((SIZE, SIZE))
    pictures = {}
    for cell in FRESH:
        pictures[cell] = shoots(rng, fresh, rust=rust, light=1.08)
    for cell in DEEP:
        pictures[cell] = shoots(rng, deep, rust=rust + 0.05, leaves=11)
    for cell in INNER:
        pictures[cell] = shoots(rng, (52, 58, 28), rust=rust + 0.10, leaves=10, light=0.75)
    for k, cell in enumerate(HEAD):
        if season == "flower":
            pictures[cell] = flower_head(rng, bud=k == 2)
        else:
            pictures[cell] = seed_head(rng, fresh) if autumn else shoots(rng, fresh, light=1.12)
    pictures[BARK], pictures[MASS] = bark(rng), mass(rng)
    for cell in range((SIZE // CELL) ** 2):
        y, x = divmod(cell, SIZE // CELL)
        color, alpha = pictures.get(cell, pictures[BARK]).small()
        spot = np.s_[y * CELL : (y + 1) * CELL, x * CELL : (x + 1) * CELL]
        sheet[spot], cover[spot] = color, needles.solidify(alpha)
    Image.fromarray((np.dstack([sheet, cover]).clip(0, 1) * 255).round().astype(np.uint8)).save(OUT / f"{name}.png", optimize=True)
    (OUT / f"{name}.png.oloimport").write_text(IMPORT_COLOUR, encoding="utf-8", newline="\n")


def cell_uv(cell, u, v):
    y, x = divmod(cell, SIZE // CELL)
    return (x + 0.5 + 0.485 * u) * CELL / SIZE, (y + 0.5 - 0.485 * v) * CELL / SIZE


def frame(direction, roll):
    d = np.asarray(direction, float) / np.linalg.norm(direction)
    side = np.cross(d, [0.31, 0.12, 0.94])
    side /= np.linalg.norm(side)
    other = np.cross(d, side)
    return d, side * math.cos(roll) + other * math.sin(roll), other * math.cos(roll) - side * math.sin(roll)


def cup(mesh, at, direction, wide, deep, cell, roll, out):
    """Four triangles round the shoot's heart; `deep` lifts the leaf tips above it, below 0 it is a ball's upper half."""
    d, a, b = frame(direction, roll)
    heart = mesh.vertex(at, out, cell_uv(cell, 0, 0))
    ring = [mesh.vertex(at + wide / 2 * (x * a + y * b) + deep * d, 0.75 * out + 0.45 * (x * a + y * b), cell_uv(cell, x, y)) for x, y in ((-1, -1), (1, -1), (1, 1), (-1, 1))]
    for k in range(4):
        mesh.triangle(MATERIAL, heart, ring[k], ring[(k + 1) % 4])


def twig(mesh, points, thick, rng):
    """A flat strip, turned at random: a grey line between the leaves."""
    points = np.asarray(points, float)
    side = np.cross(points[-1] - points[0], rng.normal(0, 1, 3))
    side /= np.linalg.norm(side)
    rows = []
    for k, p in enumerate(points):
        s, half = k / (len(points) - 1), thick * (1 - 0.6 * k / (len(points) - 1)) / 2
        rows.append([mesh.vertex(p + e * half * side, (p[0], 0.6, p[2]), cell_uv(BARK, e * 0.4, 1.8 * s - 0.9)) for e in (-1, 1)])
    for (a, b), (c, d) in zip(rows, rows[1:]):
        mesh.quad(MATERIAL, a, b, d, c)


def alpenrose(seed, outer, sides, heads, twigs, wide):
    """`outer` shoots on an uneven dome, a dark body inside them, flower heads on what stands out."""
    rng, mesh = np.random.default_rng(seed), Mesh()
    lumps = []  # what stands out of the carpet, then the hollows where the twigs show
    for k in range(17):
        a, e = 2.4 * k + rng.uniform(0, 0.8), rng.uniform(0.15, 1.35)
        lumps.append((np.array([math.cos(a) * math.cos(e), math.sin(e), math.sin(a) * math.cos(e)]), rng.uniform(0.10, 0.30) if k < 11 else rng.uniform(-0.26, -0.14)))

    def hollow(n):
        return sum(-h * math.exp(-((1 - n @ c) / 0.030)) for c, h in lumps if h < 0)

    def skin(n):
        far = 0.86 + sum(h * math.exp(-((1 - n @ c) / (0.055 if h > 0 else 0.030))) for c, h in lumps)
        return n * far * np.array([1.62, 0.92, 1.38])

    def outward(n):
        o = n * np.array([0.9, 1.0, 0.9]) + np.array([0, 0.75, 0])
        return o / np.linalg.norm(o)

    # Each shoot goes where the largest hole is, measured on the skin itself: chance, or even steps on a sphere, leave bald places.
    y = rng.uniform(0.0, 1.0, 6000)
    a, flat = rng.uniform(0, 2 * math.pi, len(y)), np.sqrt(1 - y * y)
    ways = np.stack([flat * np.cos(a), y, flat * np.sin(a)], 1)
    skins = np.array([skin(n) for n in ways])
    gap, chosen = np.full(len(y), 9.0), [0]
    for _ in range(outer - 1):
        gap = np.minimum(gap, np.linalg.norm(skins - skins[chosen[-1]], axis=1))
        chosen.append(int(np.argmax(gap)))
    for n in ways[chosen]:
        y = n[1]
        if hollow(n) > 0.11 and rng.uniform() < 0.5:
            continue
        deep = rng.uniform() < 0.62 - 0.45 * y  # further in, and of darker leaves
        p = skin(n) * (rng.uniform(0.84, 0.94) if deep else rng.uniform(0.94, 1.06))
        p[1] = max(p[1], 0.04)
        size = wide * rng.uniform(0.80, 1.22)
        aim = outward(n) + rng.normal(0, 0.30, 3)
        cup(mesh, p, aim, size, size * rng.uniform(0.22, 0.52), int(rng.choice(DEEP if deep else FRESH)), rng.uniform(0, 7), outward(n))
    rings = []
    for y, share in ((0.0, 0.74), (0.42, 0.78), (0.80, 0.80)):
        rings.append([])
        for k in range(sides + 1):
            a = 2 * math.pi * (k % sides) / sides
            n = np.array([math.sqrt(1 - y * y) * math.cos(a), y, math.sqrt(1 - y * y) * math.sin(a)])
            rings[-1].append(mesh.vertex(skin(n) * share, outward(n), cell_uv(MASS, (-0.95, 0.95)[k % 2], (-0.95, 0.95)[len(rings) % 2])))
    for low, high in zip(rings, rings[1:]):
        for k in range(sides):
            mesh.quad(MATERIAL, low[k], low[k + 1], high[k + 1], high[k])
    crown = mesh.vertex(skin(np.array([0, 1.0, 0])) * 0.80, (0, 1, 0), cell_uv(MASS, 0, -0.95))
    for k in range(sides):
        mesh.triangle(MATERIAL, rings[-1][k], rings[-1][k + 1], crown)
    for k in range(heads):
        y = rng.uniform(0.30, 0.97)
        a = rng.uniform(0, 2 * math.pi)
        n = np.array([math.sqrt(1 - y * y) * math.cos(a), y, math.sqrt(1 - y * y) * math.sin(a)])
        cup(mesh, skin(n) * 1.10, outward(n), 0.17 * rng.uniform(0.85, 1.2) * (wide / 0.36), -0.045 * (wide / 0.36), int(rng.choice(HEAD, p=(0.4, 0.4, 0.2))), rng.uniform(0, 7), outward(n))
    dips = [c for c, h in lumps if h < 0]
    for k in range(twigs):  # they come up out of a hollow and fan out under the shoots
        c = dips[k % len(dips)]
        turn, path = rng.uniform(-1.1, 1.1), []
        for step in (-0.30, 0.02, 0.34):
            n = c + step * np.array([c[0] * 0.8 - c[2] * turn, 0.9, c[2] * 0.8 + c[0] * turn]) + rng.normal(0, 0.03, 3)
            n[1] = max(n[1], 0.02)
            path.append(skin(n / np.linalg.norm(n)) * (0.90, 0.97, 1.0)[len(path)])
        twig(mesh, path, 0.040, rng)
    mesh.position = [np.maximum(p, (-9, 0, -9)) for p in mesh.position]
    return mesh


def write(mesh, name, picture):
    material = {MATERIAL: {"pbrMetallicRoughness": {"baseColorTexture": {"index": 0}, "metallicFactor": 0.0, "roughnessFactor": 0.7}, "alphaMode": "MASK", "alphaCutoff": 0.5, "doubleSided": True}}
    write_gltf(mesh, OUT / f"{name}.gltf", 1 / max(p[1] for p in mesh.position), material, [f"{picture}.png"])
    (OUT / f"{name}.gltf.oloimport").write_text(IMPORT_MESH, encoding="utf-8", newline="\n")
    print(f"{name}: {mesh.triangles()} triangles")


if __name__ == "__main__":
    near = alpenrose(3, outer=214, sides=12, heads=26, twigs=18, wide=0.36)
    far = alpenrose(3, outer=62, sides=7, heads=10, twigs=0, wide=0.60)
    for suffix, season in (("", "green"), ("Flower", "flower"), ("Autumn", "autumn")):
        atlas(f"Alpenrose{suffix}", season)
        write(near, f"Alpenrose{suffix}", f"Alpenrose{suffix}")
        write(far, f"Alpenrose{suffix}Far", f"Alpenrose{suffix}")
