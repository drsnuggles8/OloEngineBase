"""Build KESTREL's snow-free ground layers and the rock sheets from CC0 scans (#2166).

    python build_ground.py [--stage DIR] [--check] [<Set> ...]

Needs numpy, scipy and Pillow. Every set describes the ground WITHOUT snow: snow is laid on top by the
winter look (#2165). A set is <Name>_Color.jpg (sRGB), <Name>_Normal.jpg (OpenGL, +Y up) and <Name>_ARM
(R occlusion, G roughness, B metalness = 0), the three maps a terrain layer takes. A ground set's ARM is a
PNG because its alpha is the height the terrain's layer blend reads: stones stand out of the grass at an edge
instead of fading through it. A JPEG has no alpha, and the blend then does nothing.
"""

from __future__ import annotations

import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path

import numpy as np
from PIL import Image
from scipy.ndimage import gaussian_filter

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import kestrel_nature as nature  # noqa: E402
from kestrel_needles import to_linear, to_srgb  # noqa: E402
from kestrel_publish import publish, same_content  # noqa: E402

ASSETS = HERE.parent.parent / "Assets"
GREY = np.array([0.2126, 0.7152, 0.0722], np.float32)


@dataclass(frozen=True)
class Sheet:
    scan: str
    metres: float  # what one tile shows on the ground
    size: int
    mean: tuple[float, float, float]  # average colour, linear
    saturation: float = 0.7
    contrast: float = 1.0
    flatten: float = 0.0  # metres: brightness changes wider than this are evened out, so the tile does not show
    relief: float = 0.0  # metres: normals wider than this are removed because the mesh has them
    stains: float = 0.0  # darker streaks down the face, where water runs
    folder: str = "Terrain/Ground"
    source: str = "2k"
    second: str = ""  # another scan mixed in by a noise mask
    amount: float = 0.0
    matte: float = 0.55  # the lowest roughness; grass and needles trap light, and a glossy sheet mirrors the sky


SHEETS = {
    # Mown and grazed Alpine grass outside the growing season: straw with green in it.
    "Meadow": Sheet("withered_grass", 2.0, 1024, (0.135, 0.118, 0.055), 0.9, 1.0, 0.5, second="leafy_grass", amount=0.55, matte=0.94),
    # Under spruce: needles, twigs, dark earth.
    "Litter": Sheet("forest_ground_06", 2.11, 1024, (0.060, 0.042, 0.027), 0.8, 1.1, 0.5, matte=0.94),
    # Broken schist and greywacke below a face.
    "Scree": Sheet("gray_rocks", 1.8, 1024, (0.175, 0.170, 0.155), 0.15, 1.0, 0.6, matte=0.85),
    # The mountain's own rock, for slopes too steep to hold soil. The crag below uses the same scan.
    "Cliff": Sheet("marble_cliff_06", 8.1, 1024, (0.134, 0.131, 0.120), 0.16, 1.1, 3.0, matte=0.85),
    "Crag": Sheet("marble_cliff_05", 13.0, 4096, (0.134, 0.131, 0.120), 0.20, 1.35, 6.0, relief=0.35, stains=0.55, folder="Models/Rock/Crag", source="4k"),
}


def blur(a, sigma):
    return gaussian_filter(a, (sigma, sigma) if a.ndim == 2 else (sigma, sigma, 0), mode="wrap")


def load(asset, kind, resolution, size):
    im = Image.open(nature.scan_file(asset, kind, resolution)).convert("RGB")
    return np.asarray(im.resize((size, size), Image.Resampling.LANCZOS) if im.size[0] != size else im, np.float32) / 255


def height(asset: str, resolution: str, size: int) -> np.ndarray:
    """The scan's displacement, spread over 0.05..0.95 whatever its scale."""
    im = Image.open(nature.scan_file(asset, "Displacement", resolution))
    data = np.asarray(im, np.float32)
    data = data[..., 0] if data.ndim == 3 else data
    data = np.asarray(Image.fromarray(data).resize((size, size), Image.Resampling.BOX))
    low, high = np.percentile(data, (2, 98))
    return np.clip(0.05 + 0.9 * (data - low) / max(high - low, 1e-6), 0, 1)


def build(name: str, stage: Path) -> list[str]:
    s = SHEETS[name]
    color = to_linear(load(s.scan, "Diffuse", s.source, s.size))
    normal = load(s.scan, "nor_gl", s.source, s.size) * 2 - 1
    slope = normal[..., :2] / np.maximum(normal[..., 2:], 0.15)
    arm = load(s.scan, "arm", s.source, s.size)
    is_ground = s.folder == "Terrain/Ground"
    tall = height(s.scan, s.source, s.size) if is_ground else None
    if s.second:
        rng = np.random.default_rng(7)
        mask = blur(rng.standard_normal((s.size, s.size)).astype(np.float32), s.size * 0.010)
        mask = np.clip(0.5 + mask / mask.std() * 0.45 + (s.amount - 0.5), 0, 1)[..., None]
        other = to_linear(load(s.second, "Diffuse", s.source, s.size))
        other *= color.mean() / other.mean()
        n2 = load(s.second, "nor_gl", s.source, s.size) * 2 - 1
        color = color * (1 - mask) + other * mask
        slope = slope * (1 - mask) + n2[..., :2] / np.maximum(n2[..., 2:], 0.15) * mask
        arm = arm * (1 - mask) + load(s.second, "arm", s.source, s.size) * mask
        if is_ground:
            tall = tall * (1 - mask[..., 0]) + height(s.second, s.source, s.size) * mask[..., 0]
    pixels = s.size / s.metres
    if s.flatten:
        broad = blur(color @ GREY, s.flatten * pixels)
        color = color * (broad.mean() / np.maximum(broad, 1e-3))[..., None] ** 0.8
    grey = (color @ GREY)[..., None]
    detail = (grey + (color - grey) * s.saturation) / np.maximum(color.mean((0, 1)), 1e-4)
    color = np.asarray(s.mean, np.float32) * np.maximum(detail, 1e-3) ** s.contrast
    if s.stains:
        rough = np.random.default_rng(3).standard_normal((512, 512)).astype(np.float32)
        streak = gaussian_filter(rough, (60, 5), mode="wrap") * 1.0
        streak = streak / streak.std() + 0.8 * (lambda a: a / a.std())(gaussian_filter(rough[::-1], (26, 2.2), mode="wrap"))
        wide = np.asarray(Image.fromarray(np.tile(streak, (3, 3))).resize((s.size * 3, s.size * 3), Image.Resampling.BICUBIC))[s.size : 2 * s.size, s.size : 2 * s.size]
        color *= 1 - s.stains * np.clip(wide * 0.42 - 0.10, 0, 1)[..., None] * np.array([1.0, 0.98, 0.92], np.float32)
    color *= np.asarray(s.mean, np.float32) / color.mean((0, 1))
    if s.relief:
        slope = slope - blur(slope, s.relief * pixels)
    normal = np.dstack([slope, np.ones(slope.shape[:2], np.float32)])
    normal /= np.linalg.norm(normal, axis=-1, keepdims=True)
    arm = np.dstack([arm[..., 0], np.clip(arm[..., 1], s.matte, 1), np.zeros(arm.shape[:2], np.float32)])
    out = []
    for kind, data in (("Color", to_srgb(color)), ("Normal", normal * 0.5 + 0.5), ("ARM", arm)):
        im = Image.fromarray((np.clip(data, 0, 1) * 255 + 0.5).astype(np.uint8))
        if kind == "ARM" and s.size > 1024:
            im = im.resize((1024, 1024), Image.Resampling.BOX)
        if kind == "ARM" and is_ground:
            im.putalpha(Image.fromarray((tall * 255 + 0.5).astype(np.uint8)))
            file = f"{name}_{kind}.png"
            im.save(stage / file, optimize=True)
        else:
            file = f"{name}_{kind}.jpg"
            im.save(stage / file, quality=93, subsampling=0)
        out.append(file)
    return out


def main() -> int:
    args = sys.argv[1:]
    staged = Path(args[args.index("--stage") + 1]).resolve() if "--stage" in args else None
    names = [a for a in args if a in SHEETS] or list(SHEETS)
    status = 0
    for name in names:
        with tempfile.TemporaryDirectory(prefix="kestrel-ground-") as scratch:
            stage = staged or Path(scratch)
            stage.mkdir(parents=True, exist_ok=True)
            files, target = build(name, stage), ASSETS / SHEETS[name].folder
            if staged:
                continue
            if "--check" in args:
                stale = [f for f in files if not (target / f).is_file() or not same_content(stage / f, target / f)]
                status |= bool(stale)
                print(f"{name}: {'stale ' + ', '.join(stale) if stale else 'up to date'}")
                continue
            target.mkdir(parents=True, exist_ok=True)
            print(f"{name}: {len(publish(stage, target, files))} changed file(s)")
    return status


if __name__ == "__main__":
    sys.exit(main())
