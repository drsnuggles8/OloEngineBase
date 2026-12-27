"""Build KESTREL's stone pine: one set of cards and the trees that wear them (#2166).

    python build_stone_pine.py [--stage DIR] [--trees-only] [--check]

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
import kestrel_stone_pine as stone  # noqa: E402
from kestrel_process import stay_in_background  # noqa: E402
from kestrel_publish import publish, same_content  # noqa: E402

SIZE = 2048
X, W, H = 204, 612, 456
BARK = tree.Patch(0, 0, 200, SIZE, 0.0, 0.0)


def patch(column: int, y: int, high: int, length: float) -> tree.Patch:
    x = X + column * (W + 4)
    return tree.Patch(x, y, x + W, y + high, length, length * high / W)


P = {f"clump{'ABC'[k]}": patch(k, 0, H, 0.60) for k in range(3)} | {f"spray{'ABC'[k]}": patch(k, H + 4, H, 0.88) for k in range(3)}
P |= {f"brush{'ABCDEF'[k]}": patch(k % 3, 920 + (k // 3) * 264, 260, 0.42) for k in range(6)}
P |= {f"star{'ABCD'[k]}": tree.Patch(X + k * 460, 1452, X + k * 460 + 456, 1908, 0.150, 0.150) for k in range(4)}
CLUMPS, SPRAYS, BRUSHES, STARS = ([p for n, p in P.items() if n.startswith(kind)] for kind in ("clump", "spray", "brush", "star"))


IMAGES = ["StonePineAtlasColor.png", "StonePineAtlasNormal.png"]


MATERIALS = {
    "Bark": {"pbrMetallicRoughness": {"baseColorTexture": {"index": 0}, "metallicFactor": 0, "roughnessFactor": 0.94}, "normalTexture": {"index": 1}},
    "StonePineFoliage": {
        "pbrMetallicRoughness": {"baseColorTexture": {"index": 0}, "metallicFactor": 0, "roughnessFactor": 0.75},
        "normalTexture": {"index": 1},
        "alphaMode": "MASK",
        "alphaCutoff": 0.5,
        "doubleSided": True,
    },
}


def bark_strip():
    """Grey-brown, scaly bark: the scan of the larch's, cooler."""
    w, side = BARK.x1 - BARK.x0, 1024

    def load(kind, srgb):
        a = np.asarray(Image.open(nature.scan_file("pine_bark", kind)).convert("RGB").resize((side, side), Image.Resampling.LANCZOS), np.float32) / 255
        a = np.concatenate([a, a])[:, 150 : 150 + w]
        return needles.to_linear(a) if srgb else a

    c = load("Diffuse", True)
    light = np.clip((c @ np.array([0.2126, 0.7152, 0.0722], np.float32)) / c.mean(), 0.1, 2.5)[..., None]
    n = load("nor_gl", False) * 2 - 1
    return np.clip(np.array([0.125, 0.098, 0.078], np.float32) * light, 0.004, 0.6), n / np.linalg.norm(n, axis=-1, keepdims=True)


def cell(name: str):
    stay_in_background()
    p, rng = P[name], np.random.default_rng(sum(map(ord, name)) * 7)
    if name.startswith("star"):
        strokes = stone.star(rng, p.length)
    elif name.startswith("spray"):
        strokes = stone.spray(rng, p.length, p.width)
    elif name.startswith("brush"):
        strokes = stone.brush(rng, p.length, p.width)
    else:
        strokes = stone.clump(rng, p.length, p.width, 3 + ord(name[-1]) % 2)
    w, h = p.x1 - p.x0, p.y1 - p.y0
    c = needles.draw(strokes, (w, h), (-p.length / 2 if name.startswith("star") else 0.0, p.width / 2), w / p.length, depth_shade=0.55)
    a = needles.solidify(c.alpha, target=1.0)
    a[:2], a[-2:], a[:, -2:] = 0, 0, 0
    return name, needles.bleed(c.color, c.alpha), a, needles.bleed(c.normal, c.alpha), c.thickness * a, c.snow * a


def paint(stage: Path) -> list[str]:
    (bark, bark_normal), names = bark_strip(), []
    with ProcessPoolExecutor(max_workers=6) as pool:
        done = {r[0]: r[1:] for r in pool.map(cell, P)}

    def save(name, rgb, a=None):
        out = (np.clip(np.dstack([rgb, a]) if a is not None else rgb, 0, 1) * 255 + 0.5).astype(np.uint8)
        Image.fromarray(out).save(stage / name, optimize=False, compress_level=9)
        names.append(name)

    color, alpha, normal = np.zeros((SIZE, SIZE, 3), np.float32), np.zeros((SIZE, SIZE), np.float32), np.zeros((SIZE, SIZE, 3), np.float32)
    thick, snow = np.zeros((SIZE, SIZE), np.float32), np.zeros((SIZE, SIZE), np.float32)
    normal[..., 2] = 1
    color[:, :200], normal[:, :200], alpha[:, :202] = bark, bark_normal, 1
    color[:, 200:202] = bark[:, -1:]
    for name, p in P.items():
        box = (slice(p.y0, p.y1), slice(p.x0, p.x1))
        color[box], alpha[box], normal[box], thick[box], snow[box] = done[name]
    gap = color.sum(-1) == 0
    color[gap] = color[:, X:][alpha[:, X:] > 0.5].mean(0)
    save("StonePineAtlasColor.png", needles.to_srgb(color), alpha)
    save("StonePineAtlasNormal.png", normal / np.maximum(np.linalg.norm(normal, axis=-1, keepdims=True), 1e-6) * 0.5 + 0.5)
    save("StonePineAtlasThickness.png", np.dstack([thick, snow, np.zeros_like(thick)]))
    return names


BARK_METRES = 11.0  # the strip is 200 of 2048 pixels wide and goes round half a stout stem
TREES = {
    # Free-standing on a pasture, in its best years: dense, almost to the ground, a blunt top.
    "StonePine": stone.Crown(tree.TreeShape(height=13, dbh=0.62, lean=(0.25, 0.15), seed=6), wide=3.0, low=1.0, belly=0.26, blunt=0.42, boughs=96, clump=(0.62, 0.92), cards=12),
    # Very old, at the tree line: stout, uneven, its top gone long ago.
    "StonePineOld": stone.Crown(tree.TreeShape(height=11, dbh=0.90, lean=(-0.55, 0.30), seed=15), wide=2.9, low=1.7, belly=0.45, blunt=0.05, boughs=84, clump=(0.76, 1.10), cards=14, open_=0.13),
    # Young: single boughs that all turn up, daylight between them.
    "StonePineYoung": stone.Crown(tree.TreeShape(height=4.5, dbh=0.13, lean=(0.08, 0.05), seed=27), wide=1.15, low=0.25, belly=0.22, blunt=0.75, boughs=52, clump=(0.26, 0.38), cards=9, full=False),
}


def build(crown: stone.Crown, near: bool) -> tree.Mesh:
    mesh, top = tree.Mesh(), crown.shape.height
    foot = -0.035 * top
    rings = [foot, 0.0, 0.14, 0.34, 0.75, 1.4, *(top * t for t in (0.2, 0.35, 0.5, 0.65, 0.8, 0.97))] if near else [foot, 0.0, 0.4, top * 0.3, top * 0.6, top * 0.97]
    larch.add_stem(mesh, crown.shape, BARK, SIZE, "Bark", 12 if near else 6, sorted(rings), BARK_METRES, 0.26)
    stone.grow(mesh, crown, CLUMPS, SPRAYS, BRUSHES, STARS, BARK, SIZE, "StonePineFoliage", "Bark", near)
    return mesh


def main() -> int:
    args = sys.argv[1:]
    staged = Path(args[args.index("--stage") + 1]).resolve() if "--stage" in args else None
    with tempfile.TemporaryDirectory(prefix="kestrel-stone-") as scratch:
        stage = staged or Path(scratch)
        stage.mkdir(parents=True, exist_ok=True)
        names = []
        if "--trees-only" not in args:
            started = time.perf_counter()
            names += paint(stage)
            print(f"atlas: {time.perf_counter() - started:.1f} s")

        def write(mesh, name):
            high = max(p[1] for p in mesh.position)
            for i, p in enumerate(mesh.position):  # a card's corner may not hang deep below the ground
                mesh.position[i] = (p[0], max(p[1], -0.045 * high), p[2])
            tree.write_gltf(mesh, stage / f"{name}.gltf", 1.0 / high, MATERIALS, IMAGES)
            names.extend([f"{name}.gltf", f"{name}.bin"])
            print(f"{name}: {mesh.triangles()} triangles, {len(mesh.position)} vertices")

        for name, crown in TREES.items():
            write(build(crown, True), name)
            write(build(crown, False), f"{name}Mid")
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
