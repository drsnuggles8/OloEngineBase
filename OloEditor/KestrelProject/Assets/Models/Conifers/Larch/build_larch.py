"""Build KESTREL's European larch: one set of cards with four faces, green, golden, bare and under snow, and the trees that wear them (#2166).

    python build_larch.py [--stage DIR] [--trees-only] [--check] [--season NAME ...]

Needs Python 3.10+ with numpy, scipy and Pillow; no Blender. See README.md for the numbers.
"""

from __future__ import annotations

import sys
import tempfile
import time
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

import numpy as np
from PIL import Image

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[3] / "Tools" / "ArtPipeline"))

import kestrel_conifer as tree  # noqa: E402
import kestrel_larch as larch  # noqa: E402
import kestrel_nature as nature  # noqa: E402
import kestrel_needles as needles  # noqa: E402
from kestrel_process import stay_in_background  # noqa: E402
from kestrel_publish import publish, same_content  # noqa: E402

SIZE = 2048
X = 404  # where the sprays start; the bark strip and a gutter are to the left
BARK = tree.Patch(0, 0, 400, SIZE, 0.0, 0.0)
STEM, LIMB = tree.Patch(0, 0, 316, SIZE, 0.0, 0.0), tree.Patch(320, 0, 400, SIZE, 0.0, 0.0)  # what the stem shows, and the limbs
BARK_METRES = 4.0  # what the strip's height shows
M = X + 822  # the two columns
P = {
    "hangA": tree.Patch(X, 0, M, 424, 1.50, 0.774),
    "hangB": tree.Patch(M + 4, 0, SIZE, 424, 1.50, 0.777),
    "hangC": tree.Patch(X, 428, M, 852, 1.50, 0.774),
    "hangD": tree.Patch(M + 4, 428, SIZE, 852, 1.50, 0.777),
    "flatA": tree.Patch(X, 856, M, 1256, 1.45, 0.706),
    "flatB": tree.Patch(M + 4, 856, SIZE, 1256, 1.45, 0.709),
    "flatC": tree.Patch(X, 1260, M, 1660, 1.45, 0.706),
    "flatD": tree.Patch(M + 4, 1260, SIZE, 1660, 1.45, 0.709),
    "tip": tree.Patch(X, 1664, M, SIZE, 1.20, 0.561),
    "dead": tree.Patch(M + 4, 1664, SIZE, SIZE, 2.0, 0.939),
}
HANGS, FLATS = [P[f"hang{c}"] for c in "ABCD"], [P[f"flat{c}"] for c in "ABCD"]


def images(season: str) -> list[str]:
    return [f"LarchAtlas{season}.png", "LarchAtlasNormal.png"]


MATERIALS = {
    "Bark": {"pbrMetallicRoughness": {"baseColorTexture": {"index": 0}, "metallicFactor": 0, "roughnessFactor": 0.94}, "normalTexture": {"index": 1}},
    "LarchFoliage": {
        "pbrMetallicRoughness": {"baseColorTexture": {"index": 0}, "metallicFactor": 0, "roughnessFactor": 0.8},
        "normalTexture": {"index": 1},
        "alphaMode": "MASK",
        "alphaCutoff": 0.5,
        "doubleSided": True,
    },
}


def bark_strip():
    """Larch bark: thick plates, grey outside and red-brown in the cracks. A conifer bark scan, regraded, made to wrap across the strip."""
    w, h = BARK.x1 - BARK.x0, SIZE
    side = int(round(2.0 * h / BARK_METRES))

    def load(kind, srgb):
        im = Image.open(nature.scan_file("pine_bark", kind)).convert("RGB").resize((side, side), Image.Resampling.LANCZOS)
        a = np.asarray(im, np.float32) / 255
        a = np.concatenate([a, a])[:h]
        return needles.to_linear(a) if srgb else a

    blend = 120
    x0 = 200

    def strip(a):
        part = a[:, x0 : x0 + w + blend].copy()
        t = np.linspace(0, 1, blend, dtype=np.float32)[None, :, None]
        t = t * t * (3 - 2 * t)
        part[:, :blend] = part[:, :blend] * t + part[:, w : w + blend] * (1 - t)
        return part[:, :w]

    color = strip(load("Diffuse", True))
    grey = (color @ np.array([0.2126, 0.7152, 0.0722], np.float32))[..., None]
    light = np.clip(grey / grey.mean(), 0.05, 3.0)
    low = np.clip(1.35 - light, 0, 1)  # the cracks
    plate, crack = np.array([0.098, 0.074, 0.056], np.float32), np.array([0.085, 0.038, 0.022], np.float32)
    color = np.clip((plate * (1 - low) + crack * low) * light**1.25, 0.004, 0.7)
    normal = strip(load("nor_gl", False)) * 2 - 1
    normal[..., :2] *= 1.35
    return color, normal / np.linalg.norm(normal, axis=-1, keepdims=True)


SEEDS = {"hangA": (11, 0.0), "hangB": (23, 0.10), "hangC": (31, 0.22), "hangD": (47, 0.06), "flatA": (53, 0.04), "flatB": (61, 0.10), "flatC": (71, 0.20), "flatD": (83, 0.10), "tip": (7, 0.05)}


def spray(name: str) -> larch.Spray:
    p, (seed, thin) = P[name], SEEDS[name]
    rng = np.random.default_rng(seed)
    if name == "tip":
        return larch.flat(rng, p.length * 0.97, p.width * 0.66, spacing=0.056, full=0.20, cones=0.02)
    return larch.hanging(rng, p.length * 0.965, p.width * 0.86, thin=thin) if name.startswith("hang") else larch.flat(rng, p.length * 0.965, p.width * 0.86, thin=thin)


def on_top(strip):
    """Snow on the upper side of the limbs: along both edges of their strip, broader and narrower, gone where it slid off."""
    h, w = strip.shape[:2]
    rng = np.random.default_rng(15)
    turns = np.linspace(0, 2 * np.pi, h, endpoint=False)
    ragged = sum(rng.uniform(0.4, 1.0) / k**0.6 * np.sin(k * turns + rng.uniform(0, 6.28)) for k in (3, 7, 13, 24, 41, 77))
    reach = np.clip(0.24 + 0.075 * ragged, 0, 0.40)[:, None] * w
    x = np.arange(w)[None, :]
    lies = np.clip((reach - np.minimum(x, w - 1 - x)) / 2.5, 0, 1)[..., None]
    return strip * (1 - lies) + np.array(larch.SNOW, np.float32) * lies


def cell(job: tuple[str, str]):
    """One picture of one season's atlas."""
    season, name = job
    stay_in_background()
    p, leafless = P[name], season not in larch.NEEDLES
    if name == "dead":
        strokes, share = needles.Strokes(), 1.5
        needles.grow_dead(strokes, needles.NeedleStyle(), np.random.default_rng(9), p.length * 0.985, p.width * 0.95)
    else:
        strokes, share = spray(name).strokes(season), 1.35 if leafless else 1.0
    w, h = p.x1 - p.x0, p.y1 - p.y0
    c = needles.draw(strokes, (w, h), (0.0, 0.004 if name.startswith("hang") else p.width / 2), w / p.length, depth_shade=0.40 if leafless else 0.60)
    a = needles.solidify(c.alpha, target=share)
    a[:2], a[-2:], a[:, -2:] = 0, 0, 0
    return season, name, needles.bleed(c.color, c.alpha), a, needles.bleed(c.normal, c.alpha), c.thickness * a, c.snow * a


def paint(stage: Path, seasons) -> list[str]:
    bark, bark_normal = bark_strip()
    names = []
    with ProcessPoolExecutor(max_workers=6) as pool:
        done = {(r[0], r[1]): r[2:] for r in pool.map(cell, [(s, n) for s in seasons for n in P])}

    def save(name, rgb, a=None):
        out = (np.clip(np.dstack([rgb, a]) if a is not None else rgb, 0, 1) * 255 + 0.5).astype(np.uint8)
        Image.fromarray(out).save(stage / name, optimize=False, compress_level=9)
        names.append(name)

    for season in seasons:
        color, alpha = np.zeros((SIZE, SIZE, 3), np.float32), np.zeros((SIZE, SIZE), np.float32)
        normal = np.zeros((SIZE, SIZE, 3), np.float32)
        normal[..., 2] = 1
        thick, snow = np.zeros((SIZE, SIZE), np.float32), np.zeros((SIZE, SIZE), np.float32)
        color[:, BARK.x0 : BARK.x1], normal[:, BARK.x0 : BARK.x1] = bark, bark_normal
        color[:, BARK.x1 : X - 2], normal[:, BARK.x1 : X - 2] = bark[:, BARK.x1 - 2 : BARK.x1], bark_normal[:, BARK.x1 - 2 : BARK.x1]
        if season == "Snow":
            color[:, LIMB.x0 - 2 : LIMB.x1 + 2] = on_top(color[:, LIMB.x0 - 2 : LIMB.x1 + 2])
        alpha[:, : X - 2] = 1
        drawn = np.zeros((SIZE, SIZE), bool)
        drawn[:, : X - 2] = True
        for name, p in P.items():
            box = (slice(p.y0, p.y1), slice(p.x0, p.x1))
            color[box], alpha[box], normal[box], thick[box], snow[box] = done[season, name]
            drawn[box] = True
        color[~drawn] = color[:, X:][alpha[:, X:] > 0.5].mean(0)  # no black lines for the mips to pick up
        save(f"LarchAtlas{season}.png", needles.to_srgb(color), alpha)
        if season == "Green":  # relief and light through needles are the same all year; where there are none, their texels are cut away
            normal /= np.maximum(np.linalg.norm(normal, axis=-1, keepdims=True), 1e-6)
            save("LarchAtlasNormal.png", normal * 0.5 + 0.5)
            save("LarchAtlasThickness.png", np.dstack([thick, snow, np.zeros_like(thick)]))
    return names


# --- the trees ----------------------------------------------------------------------------------

SHAPES = {
    # A larch has hardly any whorls: its branches stand almost evenly along the stem, unlike a spruce's.
    # A free-standing old tree on a pasture or at the tree line: a stout stem, long heavy limbs that swing down and lift their ends, a broad ragged cone.
    "LarchOld": (tree.TreeShape(height=15, dbh=0.72, crown_base=0.15, crown_radius=6.2, whorl_gap=0.255, per_whorl=(2, 2), between=0.9, top_angle=44, mid_angle=8, low_angle=-12, sag=0.19, upturn=0.36,
                                fullness=0.60, ragged=0.11, lost=0.05, dead=3, lean=(0.45, -0.25), seed=21), larch.Habit(spacing=0.56, reach=0.36, longest=1.35, shortest=0.60, drop=0.85, limb=0.0098, crook=0.045, flats=0.7)),
    # A young one with room: a slender cone with branches to the ground, its top shoot bare.
    "LarchYoung": (tree.TreeShape(height=9, dbh=0.17, crown_base=0.09, crown_radius=2.45, whorl_gap=0.112, per_whorl=(2, 2), between=1.1, top_angle=52, mid_angle=18, low_angle=-12, sag=0.18, upturn=0.36,
                                  fullness=0.66, ragged=0.085, lost=0.04, dead=0, lean=(0.10, 0.06), seed=5), larch.Habit(spacing=0.31, reach=0.44, longest=1.0, shortest=0.42, drop=0.72, limb=0.0070, crook=0.025, hangs=0.62, flats=0.7)),
}


def build(shape: tree.TreeShape, habit: larch.Habit, level: int) -> tree.Mesh:
    mesh, near, H, green = tree.Mesh(), level == 0, shape.height, "LarchFoliage"
    foot = -min(0.5, 0.03 * H)
    rings = [foot, 0.0, 0.14, 0.34, 0.75, 1.6] + [H * t for t in (0.16, 0.28, 0.40, 0.52, 0.64, 0.76, 0.88, 0.975)]
    if not near:
        rings = [foot, 0.0, 0.4] + [H * t for t in (0.25, 0.56, 0.95)]
    larch.add_stem(mesh, shape, STEM, SIZE, "Bark", 12 if near else 6, sorted(rings), BARK_METRES)
    for i, b in enumerate(tree.grow(shape)):
        if b.kind == "dead":
            if near or i % 2 == 0:
                tree.add_bough(mesh, shape, b, P["dead"], SIZE, green, 2 if near else 1, wings=1)
            continue
        path = larch.limb_path(shape, habit, b, 9)
        if near or b.length > 1.4:
            steps = [0, 1, 2, 4, 6, 8] if near and b.length > 3 else [0, 3, 6, 8] if near and b.length > 1.8 else [0, 4, 8]
            larch.add_limb(mesh, path[steps], 0.006 + habit.limb * b.length, LIMB, SIZE, "Bark", 3)
        larch.dress(mesh, shape, habit, b, path, HANGS, FLATS, P["tip"], SIZE, green, near)
    tree.add_leader(mesh, shape, P["tip"], SIZE, green, min(0.9, H * 0.09), 3 if near else 2)
    return mesh


def main() -> int:
    args = sys.argv[1:]
    staged = Path(args[args.index("--stage") + 1]).resolve() if "--stage" in args else None
    seasons = [s for s in larch.SEASONS if s in args] if "--season" in args else larch.SEASONS
    with tempfile.TemporaryDirectory(prefix="kestrel-larch-") as scratch:
        stage = staged or Path(scratch)
        stage.mkdir(parents=True, exist_ok=True)
        names = []
        if "--trees-only" not in args:
            started = time.perf_counter()
            names += paint(stage, seasons)
            print(f"atlas: {time.perf_counter() - started:.1f} s")
        for name, (shape, habit) in SHAPES.items():
            for level, suffix in ((0, ""), (1, "Mid")):
                mesh = build(shape, habit, level)
                for season in larch.SEASONS:  # one mesh, four .gltf that differ in the picture they name
                    file, shared = stage / f"{name}{season}{suffix}.gltf", stage / f"{name}{suffix}.bin"
                    tree.write_gltf(mesh, file, 1.0 / shape.height, MATERIALS, images(season))
                    file.with_suffix(".bin").replace(shared)
                    file.write_text(file.read_text(encoding="utf-8").replace(f'"{file.stem}.bin"', f'"{shared.name}"'), encoding="utf-8", newline="\n")
                    names.append(file.name)
                names.append(shared.name)
                print(f"{name}{suffix}: {mesh.triangles()} triangles ({mesh.triangles('Bark')} bark), {len(mesh.position)} vertices")
        if staged:
            return 0
        if "--check" in args:
            stale = [n for n in names if not (HERE / n).is_file() or not same_content(stage / n, HERE / n)]
            print("\n".join(f"stale: {n}" for n in stale) or "up to date")
            return 1 if stale else 0
        print(f"published {len(publish(stage, HERE, names))} changed file(s)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
