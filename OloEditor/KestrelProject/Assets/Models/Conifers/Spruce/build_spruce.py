"""Build KESTREL's Norway spruce: one atlas and the trees that use it (#2166).

    python build_spruce.py [--stage DIR] [--trees-only] [--check]

Needs Python 3.10+ with numpy, scipy and Pillow; no Blender. See README.md for the numbers.
"""

from __future__ import annotations

import sys
import tempfile
import time
from dataclasses import replace
from pathlib import Path

import numpy as np
from PIL import Image

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[3] / "Tools" / "ArtPipeline"))

import kestrel_conifer as tree  # noqa: E402
import kestrel_nature as nature  # noqa: E402
import kestrel_needles as needles  # noqa: E402
from kestrel_publish import publish, same_content  # noqa: E402

SIZE = 2048
X = 404  # where the boughs start; the bark strip and a gutter are to the left
BARK = tree.Patch(0, 0, 400, SIZE, 0.0, 0.0)
BARK_METRES = 3.4  # what the strip's height shows
M = X + 822  # the two columns
P = {
    "sprayA": tree.Patch(X, 0, M, 400, 0.92, 0.448),
    "sprayB": tree.Patch(M + 4, 0, SIZE, 400, 0.92, 0.449),
    "sprayC": tree.Patch(X, 404, M, 804, 0.92, 0.448),
    "sprayD": tree.Patch(M + 4, 404, SIZE, 804, 0.92, 0.449),
    "shadeA": tree.Patch(X, 808, M, 1208, 0.92, 0.448),  # older, thinner sprays of the lower crown
    "shadeB": tree.Patch(M + 4, 808, SIZE, 1208, 0.92, 0.449),
    "tip": tree.Patch(X, 1212, M, 1594, 1.0, 0.465),
    "dead": tree.Patch(M + 4, 1212, SIZE, 1594, 2.0, 0.934),
    "combA": tree.Patch(X, 1598, M, SIZE, 1.3, 0.712),  # twigs hanging under a branch
    "combB": tree.Patch(M + 4, 1598, SIZE, SIZE, 1.3, 0.715),
}
SPRAYS = [P["sprayA"], P["sprayB"], P["sprayC"], P["sprayD"]]
SHADE = [P["shadeA"], P["shadeB"], P["sprayC"], P["sprayD"]]
STYLE = needles.NeedleStyle()

IMAGES = ["SpruceAtlasColor.png", "SpruceAtlasNormal.png"]
MATERIALS = {
    "Bark": {"pbrMetallicRoughness": {"baseColorTexture": {"index": 0}, "metallicFactor": 0, "roughnessFactor": 0.92}, "normalTexture": {"index": 1}},
    "SpruceFoliage": {
        "pbrMetallicRoughness": {"baseColorTexture": {"index": 0}, "metallicFactor": 0, "roughnessFactor": 0.8},
        "normalTexture": {"index": 1},
        "alphaMode": "MASK",
        "alphaCutoff": 0.5,
        "doubleSided": True,
    },
}


def bark_strip():
    """Spruce bark: a grey, finely scaled conifer bark scan, regraded and made to wrap across the strip."""
    w, h = BARK.x1 - BARK.x0, SIZE
    scale = h / BARK_METRES  # pixels per metre; the scan shows 1.7 m, so it repeats twice
    side = int(round(1.7 * scale))

    def load(kind, srgb):
        im = Image.open(nature.scan_file("knotted_pine_bark", kind)).convert("RGB").resize((side, side), Image.Resampling.LANCZOS)
        a = np.asarray(im, np.float32) / 255
        a = np.concatenate([a, a])[:h]
        return needles.to_linear(a) if srgb else a

    blend = 120
    x0 = int(side * 0.34)  # clear of the scan's resin scar and knot hole

    def strip(a):
        part = a[:, x0 : x0 + w + blend].copy()
        t = np.linspace(0, 1, blend, dtype=np.float32)[None, :, None]
        t = t * t * (3 - 2 * t)
        part[:, :blend] = part[:, :blend] * t + part[:, w : w + blend] * (1 - t)
        return part[:, :w]

    color = strip(load("Diffuse", True))
    grey = (color @ np.array([0.2126, 0.7152, 0.0722], np.float32))[..., None]
    detail = (grey + (color - grey) * 0.45) / color.mean((0, 1))
    # Redder than bark is: the start scene's tint for the needles, [0.64, 0.84, 0.70], falls on the stem too and made it blue-grey.
    color = np.clip(np.array([0.151, 0.080, 0.052], np.float32) * detail**0.9, 0.004, 0.7)
    normal = strip(load("nor_gl", False)) * 2 - 1
    return color, normal / np.linalg.norm(normal, axis=-1, keepdims=True)


def paint_atlas(stage: Path) -> None:
    color = np.zeros((SIZE, SIZE, 3), np.float32)
    alpha = np.zeros((SIZE, SIZE), np.float32)
    normal = np.zeros((SIZE, SIZE, 3), np.float32)
    normal[..., 2] = 1
    thick, snow = np.zeros((SIZE, SIZE), np.float32), np.zeros((SIZE, SIZE), np.float32)

    color[:, BARK.x0 : BARK.x1], normal[:, BARK.x0 : BARK.x1] = bark_strip()
    # The gutter repeats the strip's first columns, so mips see bark on both sides of the seam.
    color[:, BARK.x1 : X - 2], normal[:, BARK.x1 : X - 2] = color[:, : X - 2 - BARK.x1], normal[:, : X - 2 - BARK.x1]
    alpha[:, : X - 2] = 1

    def cell(name, grow, seed, share, **kw):
        p, rng, strokes = P[name], np.random.default_rng(seed), needles.Strokes()
        grow(strokes, rng, p)
        w, h = p.x1 - p.x0, p.y1 - p.y0
        top = 0.004 if name.startswith("comb") else p.width / 2
        c = needles.draw(strokes, (w, h), (0.0, top), w / p.length, **kw)
        a = needles.solidify(c.alpha, target=share)
        a[:2], a[-2:], a[:, -2:] = 0, 0, 0
        if not name.startswith("comb"):
            a[:, :1] = 0
        box = (slice(p.y0, p.y1), slice(p.x0, p.x1))
        color[box], alpha[box] = needles.bleed(c.color, c.alpha), a
        normal[box] = needles.bleed(c.normal, c.alpha)
        thick[box], snow[box] = c.thickness * a, c.snow * a

    def spray(strokes, rng, p):
        needles.grow_bough(strokes, STYLE, rng, p.length * 0.98, p.width * 0.93, spacing=0.062, bare=0.02, full=0.30, gaps=0.16)

    def shade(strokes, rng, p):
        old = replace(STYLE, young=tuple(0.75 * v for v in STYLE.young), per_metre=850)
        needles.grow_bough(strokes, old, rng, p.length * 0.98, p.width * 0.93, spacing=0.078, bare=0.06, full=0.42, gaps=0.30)

    for name, seed in (("sprayA", 11), ("sprayB", 23), ("sprayC", 31), ("sprayD", 47)):
        cell(name, spray, seed, 1.0)
    for name, seed in (("shadeA", 53), ("shadeB", 61)):
        cell(name, shade, seed, 1.0)
    for name, seed in (("combA", 5), ("combB", 6)):
        cell(name, lambda s, rng, p: needles.grow_curtain(s, STYLE, rng, p.length, p.width * 0.95, spacing=0.05), seed, 1.0, hang=True)
    cell("tip", lambda s, rng, p: needles.grow_bough(s, STYLE, rng, p.length * 0.985, p.width * 0.92, spacing=0.045, bare=0.02, full=0.16, gaps=0.03), 7, 1.08)
    cell("dead", lambda s, rng, p: needles.grow_dead(s, STYLE, rng, p.length * 0.985, p.width * 0.95), 9, 1.5)

    drawn = np.zeros((SIZE, SIZE), bool)
    drawn[:, : X - 2] = True
    for p in P.values():
        drawn[p.y0 : p.y1, p.x0 : p.x1] = True
    color[~drawn] = color[:, X:][alpha[:, X:] > 0.5].mean(0)  # no black lines for the mips to pick up

    def save(name, rgb, a=None):
        out = (np.clip(np.dstack([rgb, a]) if a is not None else rgb, 0, 1) * 255 + 0.5).astype(np.uint8)
        Image.fromarray(out).save(stage / name, optimize=False, compress_level=9)

    save("SpruceAtlasColor.png", needles.to_srgb(color), alpha)
    normal /= np.maximum(np.linalg.norm(normal, axis=-1, keepdims=True), 1e-6)
    save("SpruceAtlasNormal.png", normal * 0.5 + 0.5)
    # R = how much light passes (needles), G = where snow rests, B unused.
    save("SpruceAtlasThickness.png", np.dstack([thick, snow, np.zeros_like(thick)]))


# --- the trees ----------------------------------------------------------------------------------

SHAPES = {
    # A tree from inside a closed stand: long clear stem with dead branches, narrow crown.
    "SpruceStand": tree.TreeShape(height=25, dbh=0.42, crown_base=0.32, crown_radius=3.0, per_whorl=(5, 7), whorl_gap=0.42, between=2.0, fullness=0.72, seed=3, dead=34),
    # The forest edge or a clearing: branches nearly to the ground, wider, one side longer.
    "SpruceEdge": tree.TreeShape(height=20, dbh=0.44, crown_base=0.045, crown_radius=4.4, hang=(30, 80), whorl_gap=0.46, per_whorl=(5, 7), between=2.0, fullness=0.80, seed=8, dead=5, thin_side=0.35, low_angle=-18, lean=(0.35, 0.1), lost=0.09),
    # Regrowth: a dense small cone.
    "SpruceYoung": tree.TreeShape(height=8, dbh=0.13, crown_base=0.02, crown_radius=1.7, whorl_gap=0.36, per_whorl=(5, 7), between=3.0, hang=(16, 34), fullness=0.85, seed=5, dead=0, curtain=0.35, sag=0.08, low_angle=-8, lean=(0.06, 0.05), ragged=0.14),
    # Standing dead wood.
    "SpruceSnag": tree.TreeShape(height=16, dbh=0.34, crown_radius=1.7, seed=12, dead=64, dead_only=True, lean=(0.5, 0.3)),
}


def build(shape: tree.TreeShape, level: int) -> tree.Mesh:
    """Level 0 is drawn up close, level 1 is the middle level: the same branches, fewer cards."""
    mesh, near = tree.Mesh(), level == 0
    H = shape.height
    foot = -min(0.5, 0.03 * H)
    rings = [foot, 0.0, 0.14, 0.34, 0.75, 1.6] + [H * t for t in (0.13, 0.25, 0.40, 0.56, 0.72, 0.87, 0.975)]
    if not near:
        rings = [foot, 0.0, 0.4] + [H * t for t in (0.25, 0.56, 0.95)]
    tree.add_trunk(mesh, shape, BARK, SIZE, "Bark", 12 if near else 5, sorted(rings), BARK_METRES)
    green, branches = "SpruceFoliage", tree.grow(shape)
    for i, b in enumerate(branches):
        if b.kind == "dead":
            if near:
                tree.add_bough(mesh, shape, b, P["dead"], SIZE, green, 2, wings=1)
            elif i % 2 == 0:
                tree.add_bough(mesh, shape, b, P["dead"], SIZE, green, 1, wings=1)
            continue
        small = b.length < 0.62
        if near:
            if small:
                tree.add_bough(mesh, shape, b, P["tip"], SIZE, green, 2)
                continue
            leaves = SPRAYS if b.level > 0.4 else SHADE
            tree.add_sprays(mesh, shape, b, leaves, SIZE, green, spacing=0.40 + 0.09 * max(b.length - 1.4, 0))
            drop = shape.curtain * min(0.75, 0.30 * b.length) * (1 - 0.6 * b.level)
            if b.length > 1.3:
                tree.add_curtain(mesh, shape, b, P["combA" if b.pick < 0.5 else "combB"], SIZE, green, 2, drop)
            if b.length > 0.9:
                tree.add_stem(mesh, shape, b, BARK, SIZE, "Bark")
        elif small:
            if i % 2 == 0:
                tree.add_bough(mesh, shape, b, P["tip"], SIZE, green, 1, scale=1.6)
        else:
            # The same branches with a third of the sprays, each larger.
            tree.add_sprays(mesh, shape, b, SPRAYS if b.level > 0.4 else SHADE, SIZE, green, spacing=1.05, reach=0.60, longest=1.5, bend_from=9.0, wide=1.35)
    if not shape.dead_only:
        tree.add_leader(mesh, shape, P["tip"], SIZE, green, min(0.75, H * 0.08), 3 if near else 2)
    return mesh


def main() -> int:
    args = sys.argv[1:]
    staged = Path(args[args.index("--stage") + 1]).resolve() if "--stage" in args else None
    with tempfile.TemporaryDirectory(prefix="kestrel-spruce-") as scratch:
        stage = staged or Path(scratch)
        stage.mkdir(parents=True, exist_ok=True)
        names = []
        if "--trees-only" not in args:
            started = time.perf_counter()
            paint_atlas(stage)
            names += ["SpruceAtlasColor.png", "SpruceAtlasNormal.png", "SpruceAtlasThickness.png"]
            print(f"atlas: {time.perf_counter() - started:.1f} s")
        for name, shape in SHAPES.items():
            for level, suffix in ((0, ""), (1, "Mid")):
                mesh = build(shape, level)
                tree.write_gltf(mesh, stage / f"{name}{suffix}.gltf", 1.0 / shape.height, MATERIALS, IMAGES)
                names += [f"{name}{suffix}.gltf", f"{name}{suffix}.bin"]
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
