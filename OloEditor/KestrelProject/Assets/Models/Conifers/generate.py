"""Build original unit-height conifer meshes for the near draw and its atlas.

Each whorl has folded sprays. Longer central tips and shorter paired side
shoots break up the silhouette even when seen from straight above.
"""
import math
from pathlib import Path
import random


def grow(name, seed, base, spread, taper, droop, whorls):
    rng = random.Random(seed)
    vertices = []
    faces = []

    def point(angle, radius, y):
        vertices.append((math.cos(angle) * radius, y, math.sin(angle) * radius))
        return len(vertices)

    foot = [point(i * math.tau / 8, 0.012, 0) for i in range(8)]
    tip = point(0, 0, 1)
    for i, current in enumerate(foot):
        faces.append((current, tip, foot[(i + 1) % len(foot)]))
    for j in range(whorls):
        u = j / whorls
        y = base + (1 - base) * u
        radius = spread * (1 - u) ** taper
        branches = 9 - int(4 * u)
        for i in range(branches):
            angle = j * 2.4 + (i + rng.uniform(-0.15, 0.15)) * math.tau / branches
            r = radius * rng.uniform(0.78, 1.12)
            h = y + rng.uniform(-0.09, 0.09) * r
            root = point(angle, 0, min(h + 0.44 * r, 1))
            spine = point(angle, r * 0.56, h + 0.09 * r)
            end = point(angle, r, h - droop * r)
            for sign in (-1, 1):
                wing = point(angle + sign * 0.49, r * 0.63, h - 0.18 * r)
                shoot = point(angle + sign * 0.24, r * 0.91, h - (droop + 0.07) * r)
                for a, b, c in ((root, spine, wing), (wing, spine, shoot), (shoot, spine, end)):
                    faces.append((a, b, c) if sign < 0 else (a, c, b))
    lines = [f"o {name}", "vt 0 0", "vt 0.5 1", "vt 1 0"]
    lines += [f"v {x:.6f} {y:.6f} {z:.6f}" for x, y, z in vertices]
    lines += [f"f {a}/1 {b}/2 {c}/3" for a, b, c in faces]
    Path(__file__).with_name(name + ".obj").write_text("\n".join(lines) + "\n", newline="\n")


if __name__ == "__main__":
    grow("Spruce", 31, 0.16, 0.21, 0.78, 0.32, 16)
    grow("Larch", 59, 0.25, 0.23, 0.93, 0.14, 13)
    grow("Pine", 71, 0.40, 0.25, 0.56, 0.05, 11)
