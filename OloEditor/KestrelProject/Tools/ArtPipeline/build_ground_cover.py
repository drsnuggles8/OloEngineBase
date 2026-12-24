"""Builds the plants that stand on the ground near the camera (issue #2166).

Every plant is our own work: blades, leaves and petals are bent strips of a few
triangles, coloured by one small painted texture. Needs numpy and Pillow.

    python build_ground_cover.py            # writes Assets/Models/GroundCover

A plant is one unit tall with its foot at the origin, which is what a foliage layer
expects; the layer's height gives its size.
"""

from pathlib import Path

import numpy as np
from PIL import Image

OUT = Path(__file__).resolve().parents[2] / "Assets" / "Models" / "GroundCover"
COLUMNS = 8  # strips of colour in a texture; a blade uses one


class Plant:
    def __init__(self, seed):
        self.rng = np.random.default_rng(seed)
        self.v, self.t, self.n, self.f = [], [], [], []

    def strip(self, centre, width, column, v0=0.0, v1=1.0, up=0.75, point=True):
        """A strip along `centre` (N x 3), `width` wide at each point."""
        centre = np.asarray(centre, float)
        along = np.gradient(centre, axis=0)
        along /= np.linalg.norm(along, axis=1)[:, None]
        flat = np.array([along[-1][0], 0.0, along[-1][2]])
        if np.linalg.norm(flat) < 1e-3:
            flat = np.array([1.0, 0.0, 0.0])
        side = np.cross([0.0, 1.0, 0.0], flat)
        side /= np.linalg.norm(side)
        base = len(self.v) + 1
        count = len(centre)
        rows = []
        for i in range(count):
            face = np.cross(along[i], side)
            face *= np.sign(face[1]) or 1.0
            # Leaning towards the sky, so a lawn is lit like the ground it stands on.
            normal = (1 - up) * face + np.array([0.0, up, 0.0])
            normal /= np.linalg.norm(normal)
            v = v0 + (v1 - v0) * i / (count - 1)
            ends = (0.0,) if point and i == count - 1 else (-0.5, 0.5)
            row = []
            for end in ends:
                self.v.append(centre[i] + side * width[i] * end)
                self.t.append(((column + 0.5 + 0.7 * end) / COLUMNS, 0.02 + 0.96 * v))
                self.n.append(normal)
                row.append(base + len(self.v) - base)
            rows.append(row)
        for a, b in zip(rows, rows[1:]):
            if len(b) == 2:
                self.f += [(a[0], a[1], b[1]), (a[0], b[1], b[0])]
            else:
                self.f.append((a[0], a[1], b[0]))

    def blade(self, foot, height, lean, width, column, segments=3, curl=1.8):
        angle = self.rng.uniform(0, 2 * np.pi)
        out = np.array([np.cos(angle), 0.0, np.sin(angle)])
        s = np.linspace(0, 1, segments + 1)
        rise = height * (s - 0.35 * lean * s**2)
        centre = np.asarray(foot) + np.outer(rise, [0, 1, 0]) + np.outer(height * lean * s**curl, out)
        self.strip(centre, width * (1 - 0.55 * s**2), column)
        return centre[-1]

    def write(self, name, texture):
        OUT.mkdir(parents=True, exist_ok=True)
        v = np.array(self.v)
        v[:, 1] -= max(v[:, 1].min(), 0.0)
        v /= v[:, 1].max()
        lines = [f"# {name}: built by Tools/ArtPipeline/build_ground_cover.py", f"mtllib {name}.mtl", f"o {name}"]
        lines += ["v %.4f %.4f %.4f" % tuple(p) for p in v]
        lines += ["vt %.4f %.4f" % tuple(p) for p in self.t]
        lines += ["vn %.3f %.3f %.3f" % tuple(p) for p in self.n]
        lines.append(f"usemtl {name}")
        lines += ["f " + " ".join(f"{i}/{i}/{i}" for i in face) for face in self.f]
        (OUT / f"{name}.obj").write_text("\n".join(lines) + "\n", newline="\n")
        (OUT / f"{name}.mtl").write_text(f"newmtl {name}\nKd 1 1 1\nNs 10\nmap_Kd {name}.png\n", newline="\n")
        Image.fromarray(texture).save(OUT / f"{name}.png", optimize=True)
        print(f"{name}: {len(self.f)} triangles, half width {np.abs(v[:, [0, 2]]).max():.2f}")


def paint(columns, seed, size=(128, 128)):
    """`columns`: per strip the sRGB colour at the foot, the middle and the tip."""
    rng = np.random.default_rng(seed)
    w, h = size
    image = np.zeros((h, w, 3))
    v = 1 - (np.arange(h) + 0.5) / h
    for x in range(w):
        c = columns[x * COLUMNS // w]
        across = (x * COLUMNS / w) % 1.0
        for k in range(3):
            image[:, x, k] = np.interp(v, [0, 0.45, 1], [c[0][k], c[1][k], c[2][k]])
        image[:, x] *= 1 - 0.18 * np.exp(-(((across - 0.5) / 0.10) ** 2))  # the rib
    image *= 1 + 0.05 * rng.standard_normal((h, w, 1))
    rgba = np.dstack([np.clip(image, 0, 255), np.full((h, w), 255.0)])
    return rgba.astype(np.uint8)


def greens(foot, middle, tip, spread, seed):
    rng = np.random.default_rng(seed)
    out = []
    for _ in range(COLUMNS):
        shift = rng.normal(0, spread, 3)
        out.append([np.array(c) + shift for c in (foot, middle, tip)])
    return out


def grass(name, seed, blades, radius, width, lean, colours, segments=3):
    plant = Plant(seed)
    for _ in range(blades):
        r = radius * np.sqrt(plant.rng.uniform())
        a = plant.rng.uniform(0, 2 * np.pi)
        height = plant.rng.uniform(0.45, 1.0) * (1 - 0.25 * r / radius)
        plant.blade((r * np.cos(a), 0, r * np.sin(a)), height, plant.rng.uniform(*lean), width * plant.rng.uniform(0.7, 1.2),
                    int(plant.rng.integers(COLUMNS)), segments)
    plant.write(name, paint(colours, seed))


def dry_grass():
    """Bents: thin straw stalks with a seed head, over a low green foot."""
    plant = Plant(5)
    for _ in range(16):
        r, a = 0.42 * np.sqrt(plant.rng.uniform()), plant.rng.uniform(0, 2 * np.pi)
        foot = (r * np.cos(a), 0, r * np.sin(a))
        plant.blade(foot, plant.rng.uniform(0.25, 0.5), plant.rng.uniform(0.3, 0.9), 0.022, int(plant.rng.integers(4)))
    for _ in range(9):
        r, a = 0.35 * np.sqrt(plant.rng.uniform()), plant.rng.uniform(0, 2 * np.pi)
        foot = (r * np.cos(a), 0, r * np.sin(a))
        column = 4 + int(plant.rng.integers(4))
        top = plant.blade(foot, plant.rng.uniform(0.7, 0.95), plant.rng.uniform(0.08, 0.3), 0.010, column)
        drift = plant.rng.normal(0, 0.02, 3)
        s = np.linspace(0, 1, 4)[:, None]
        plant.strip(top + s * (np.array([0, 0.14, 0]) + drift) - [0, 0.03, 0], [0.008, 0.030, 0.022, 0.0], column, 0.6, 1.0)
    colours = greens((66, 68, 34), (104, 106, 54), (124, 122, 68), 5, 7)[:4] + greens((100, 94, 54), (136, 124, 78), (152, 138, 92), 6, 8)[:4]
    plant.write("DryGrass", paint(colours, 9))


def heath():
    """A low cushion of small leaves on short twigs, like bilberry."""
    plant = Plant(11)
    for _ in range(34):
        r, a = 0.9 * np.sqrt(plant.rng.uniform()), plant.rng.uniform(0, 2 * np.pi)
        top = np.array([r * np.cos(a), (1 - 0.55 * (r / 0.9) ** 2) * plant.rng.uniform(0.65, 1.0), r * np.sin(a)])
        for _ in range(4):
            b = plant.rng.uniform(0, 2 * np.pi)
            out = np.array([np.cos(b), plant.rng.uniform(0.0, 0.7), np.sin(b)])
            foot = top * [1, plant.rng.uniform(0.55, 1.0), 1] + plant.rng.normal(0, 0.05, 3) * [1, 0.3, 1]
            foot[1] = max(foot[1], 0.02)
            length = plant.rng.uniform(0.16, 0.26)
            s = np.linspace(0, 1, 3)[:, None]
            plant.strip(foot + s * out * length, [0.02, 0.13, 0.0], int(plant.rng.integers(COLUMNS)), 0.2, 1.0, up=0.45)
    plant.write("Heath", paint(greens((40, 52, 26), (72, 92, 42), (104, 116, 58), 8, 12), 13))


def flowers():
    """A few ox-eye and hawkbit heads on thin stalks."""
    plant = Plant(17)
    for i in range(5):
        r, a = 0.45 * np.sqrt(plant.rng.uniform()), plant.rng.uniform(0, 2 * np.pi)
        top = plant.blade((r * np.cos(a), 0, r * np.sin(a)), plant.rng.uniform(0.65, 1.0), plant.rng.uniform(0.05, 0.25), 0.014, i % 2)
        white = i % 5 < 3
        petals = 9 if white else 7
        size = 0.075 if white else 0.055
        turn = plant.rng.uniform(0, 1)
        for p in range(petals):
            b = 2 * np.pi * (p + turn) / petals
            out = np.array([np.cos(b), 0.25, np.sin(b)])
            plant.strip(top + np.outer([0.05, 1.0], out * size), [0.018, 0.034], 2 if white else 5, 0.3, 1.0, up=0.9, point=False)
        plant.strip(top + np.array([[-0.016, 0.012, 0], [0.016, 0.012, 0]]), [0.032, 0.032], 4, 0.5, 1.0, up=1.0, point=False)
    stalk = [np.array(c, float) for c in ((60, 78, 34), (96, 120, 52), (116, 138, 66))]
    white = [np.array(c, float) for c in ((205, 205, 180), (232, 232, 222), (240, 240, 234))]
    yellow = [np.array(c, float) for c in ((196, 140, 20), (222, 172, 30), (232, 190, 44))]
    plant.write("Flowers", paint([stalk, stalk, white, white, yellow, yellow, yellow, yellow], 19))


if __name__ == "__main__":
    green = greens((52, 62, 28), (84, 106, 44), (102, 124, 56), 6, 3)
    grass("Grass", 1, 30, 0.70, 0.024, (0.35, 1.25), green)
    grass("GrassFar", 2, 22, 1.0, 0.060, (0.3, 1.1), green, segments=2)
    dry_grass()
    heath()
    flowers()
