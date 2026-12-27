"""Build KESTREL's mountain pine: one set of cards with two faces, green and with snow, and the bushes that wear them (#2166).

    python build_mountain_pine.py [--stage DIR] [--bushes-only] [--check]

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
import kestrel_mountain_pine as pine  # noqa: E402
import kestrel_nature as nature  # noqa: E402
import kestrel_needles as needles  # noqa: E402
from kestrel_process import stay_in_background  # noqa: E402
from kestrel_publish import publish, same_content  # noqa: E402

SIZE = 2048
X, M = 204, 1128
BARK = tree.Patch(0, 0, 200, SIZE, 0.0, 0.0)
P = {
    "candleA": tree.Patch(X, 0, M - 4, 440, 0.27, 0.1293),
    "candleB": tree.Patch(M, 0, SIZE, 440, 0.27, 0.1293),
    "candleC": tree.Patch(X, 444, M - 4, 884, 0.27, 0.1293),
    "candleD": tree.Patch(M, 444, SIZE, 884, 0.27, 0.1293),
    "candleE": tree.Patch(X, 888, M - 4, 1328, 0.27, 0.1293),
    "candleF": tree.Patch(M, 888, SIZE, 1328, 0.27, 0.1293),
    "roseA": tree.Patch(X, 1332, X + 460, 1792, 0.125, 0.125),
    "roseB": tree.Patch(X + 464, 1332, X + 924, 1792, 0.125, 0.125),
}
SNOW = tree.Patch(M, 1332, SIZE, SIZE, 0.0, 0.0)
CANDLES, ROSES = [P[f"candle{c}"] for c in "ABCDEF"], [P["roseA"], P["roseB"]]
FACES = ("Green", "Snow")


def images(face: str) -> list[str]:
    return [f"MountainPineAtlas{face}.png", "MountainPineAtlasNormal.png"]


MATERIALS = {
    "Bark": {"pbrMetallicRoughness": {"baseColorTexture": {"index": 0}, "metallicFactor": 0, "roughnessFactor": 0.94}, "normalTexture": {"index": 1}},
    "PineFoliage": {
        "pbrMetallicRoughness": {"baseColorTexture": {"index": 0}, "metallicFactor": 0, "roughnessFactor": 0.75},
        "normalTexture": {"index": 1},
        "alphaMode": "MASK",
        "alphaCutoff": 0.5,
        "doubleSided": True,
    },
}


def bark_strip():
    """Grey, thin, scaly bark: the scan of the larch's, turned to grey."""
    w, side = BARK.x1 - BARK.x0, 1024

    def load(kind, srgb):
        a = np.asarray(Image.open(nature.scan_file("pine_bark", kind)).convert("RGB").resize((side, side), Image.Resampling.LANCZOS), np.float32) / 255
        a = np.concatenate([a, a])[:, 150 : 150 + w]
        return needles.to_linear(a) if srgb else a

    c = load("Diffuse", True)
    light = np.clip((c @ np.array([0.2126, 0.7152, 0.0722], np.float32)) / c.mean(), 0.1, 2.5)[..., None]
    n = load("nor_gl", False) * 2 - 1
    return np.clip(np.array([0.118, 0.098, 0.082], np.float32) * light, 0.004, 0.6), n / np.linalg.norm(n, axis=-1, keepdims=True)


def cell(job: tuple[str, str]):
    face, name = job
    stay_in_background()
    p, rng = P[name], np.random.default_rng(sum(map(ord, name)) * 7)
    snow = face == "Snow"
    rose = name.startswith("rose")
    strokes = pine.rosette(rng, p.length, snow) if rose else pine.candle(rng, p.length, p.width, snow, cone=name[-1] in "BE")
    w, h = p.x1 - p.x0, p.y1 - p.y0
    c = needles.draw(strokes, (w, h), (-p.length / 2 if rose else 0.0, p.width / 2), w / p.length, depth_shade=0.55)
    a = needles.solidify(c.alpha, target=1.0)
    a[:2], a[-2:], a[:, -2:] = 0, 0, 0
    return face, name, needles.bleed(c.color, c.alpha), a, needles.bleed(c.normal, c.alpha), c.thickness * a, c.snow * a


def snow_patch():
    """The cover's own picture: nearly even, with the wind's faint relief."""
    h, w = SNOW.y1 - SNOW.y0, SNOW.x1 - SNOW.x0
    from scipy.ndimage import gaussian_filter

    rng = np.random.default_rng(3)
    relief = sum(gaussian_filter(rng.normal(size=(h, w)), s, mode="wrap") * s for s in (2, 6, 18, 50)).astype(np.float32)
    relief /= np.abs(relief).max()
    gy, gx = np.gradient(relief * 1.4)
    n = np.stack([-gx, gy, np.ones_like(gx)], -1)
    return np.array(pine.SNOW, np.float32) * (1 + 0.035 * relief[..., None]), n / np.linalg.norm(n, axis=-1, keepdims=True)


def paint(stage: Path) -> list[str]:
    (bark, bark_normal), (white, white_normal), names = bark_strip(), snow_patch(), []
    with ProcessPoolExecutor(max_workers=6) as pool:
        done = {(r[0], r[1]): r[2:] for r in pool.map(cell, [(f, n) for f in FACES for n in P])}

    def save(name, rgb, a=None):
        out = (np.clip(np.dstack([rgb, a]) if a is not None else rgb, 0, 1) * 255 + 0.5).astype(np.uint8)
        Image.fromarray(out).save(stage / name, optimize=False, compress_level=9)
        names.append(name)

    for face in FACES:
        color, alpha, normal = np.zeros((SIZE, SIZE, 3), np.float32), np.zeros((SIZE, SIZE), np.float32), np.zeros((SIZE, SIZE, 3), np.float32)
        thick, snow = np.zeros((SIZE, SIZE), np.float32), np.zeros((SIZE, SIZE), np.float32)
        normal[..., 2] = 1
        color[:, :200], normal[:, :200], alpha[:, :202] = bark, bark_normal, 1
        color[:, 200:202] = bark[:, -1:]
        for name, p in P.items():
            box = (slice(p.y0, p.y1), slice(p.x0, p.x1))
            color[box], alpha[box], normal[box], thick[box], snow[box] = done[face, name]
        box = (slice(SNOW.y0, SNOW.y1), slice(SNOW.x0, SNOW.x1))
        color[box], normal[box], alpha[box], snow[box] = white, white_normal, 1, 1
        gap = color.sum(-1) == 0
        color[gap] = color[:1328, X:][alpha[:1328, X:] > 0.5].mean(0)
        save(f"MountainPineAtlas{face}.png", needles.to_srgb(color), alpha)
        if face == "Green":
            save("MountainPineAtlasNormal.png", normal / np.maximum(np.linalg.norm(normal, axis=-1, keepdims=True), 1e-6) * 0.5 + 0.5)
            save("MountainPineAtlasThickness.png", np.dstack([thick, snow, np.zeros_like(thick)]))
    return names


BUSHES = {
    # Free-standing, higher than a guest: several domes grown together.
    "MountainPine": pine.Bush(height=2.3, reach=1.55, domes=11, dome=(0.62, 0.92), flat=0.80, candles=740, length=(0.27, 0.38), seed=4),
    # What covers whole slopes: low, broad, combed by snow.
    "MountainPineLow": pine.Bush(height=1.15, reach=1.75, domes=13, dome=(0.62, 0.90), flat=0.72, candles=740, length=(0.25, 0.35), seed=11),
}


def main() -> int:
    args = sys.argv[1:]
    staged = Path(args[args.index("--stage") + 1]).resolve() if "--stage" in args else None
    with tempfile.TemporaryDirectory(prefix="kestrel-pine-") as scratch:
        stage = staged or Path(scratch)
        stage.mkdir(parents=True, exist_ok=True)
        names = []
        if "--bushes-only" not in args:
            started = time.perf_counter()
            names += paint(stage)
            print(f"atlas: {time.perf_counter() - started:.1f} s")

        def write(mesh, base, files):
            high = max(p[1] for p in mesh.position)
            for i, p in enumerate(mesh.position):  # a card's corner may not hang deep below the ground
                mesh.position[i] = (p[0], max(p[1], -0.045 * high), p[2])
            shared = stage / f"{base}.bin"
            for file, face in files:
                tree.write_gltf(mesh, stage / file, 1.0 / high, MATERIALS, images(face))
                own = (stage / file).with_suffix(".bin")
                if own != shared:
                    own.replace(shared)
                    (stage / file).write_text((stage / file).read_text(encoding="utf-8").replace(f'"{own.name}"', f'"{shared.name}"'), encoding="utf-8", newline="\n")
                names.append(file)
            names.append(shared.name)
            print(f"{base}: {mesh.triangles()} triangles, {len(mesh.position)} vertices")

        for name, bush in BUSHES.items():
            for near, suffix in ((True, ""), (False, "Mid")):
                mesh = tree.Mesh()
                pine.grow(mesh, bush, CANDLES, ROSES, BARK, SIZE, "PineFoliage", "Bark", near)
                write(mesh, f"{name}{suffix}", [(f"{name}Green{suffix}.gltf", "Green")])
                pine.pads(mesh, bush, 420 if near else 130, (0.17, 0.32) if near else (0.32, 0.50), ROSES, SIZE, "PineFoliage")
                write(mesh, f"{name}Snow{suffix}", [(f"{name}Snow{suffix}.gltf", "Snow")])
                mesh = tree.Mesh()  # deep in winter: a hump of snow, some ends looking out
                pine.cover(mesh, bush, SNOW, SIZE, "PineFoliage", near)
                pine.grow(mesh, bush, CANDLES, ROSES, BARK, SIZE, "PineFoliage", "Bark", near, share=0.60, buried=-0.22)
                write(mesh, f"{name}Hump{suffix}", [(f"{name}Hump{suffix}.gltf", "Snow")])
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
