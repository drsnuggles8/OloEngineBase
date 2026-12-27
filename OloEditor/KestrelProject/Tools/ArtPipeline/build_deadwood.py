"""Build KESTREL's stumps and fallen trunks from CC0 scans (#2166).

    python build_deadwood.py [--stage DIR] [--pin] [--check]

Needs numpy, scipy, Pillow and meshoptimizer. Four scans share one sheet, two tiles by two. See Assets/Models/Deadwood/README.md.
"""

from __future__ import annotations

import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path

import numpy as np
from PIL import Image

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import build_rocks as rocks  # noqa: E402
import kestrel_conifer as mesh_writer  # noqa: E402
from kestrel_publish import publish, same_content  # noqa: E402

OUT = HERE.parent.parent / "Assets" / "Models" / "Deadwood"
TILE = 1024
IMAGES = ["Deadwood_Color.jpg", "Deadwood_Normal.jpg"]


@dataclass(frozen=True)
class Wood:
    scan: str
    buried: float  # metres below the ground
    size: float = 1.0
    saturation: float = 0.75
    light: float = 1.0
    triangles: int = 1500
    lies: bool = False  # tip it until both ends touch the ground


WOODS = {
    # The scans of the stumps have forest floor round them; their cut edge goes underground.
    "StumpMossy": Wood("tree_stump_01", 0.17),
    "StumpCut": Wood("tree_stump_02", 0.15),
    "TrunkForked": Wood("dead_tree_trunk_02", 0.22, 1.5, 0.40, 0.72, lies=True),
    "TrunkBare": Wood("dead_tree_trunk", 0.10, 1.8, 0.45, 0.80, lies=True),
}


def laid_down(position: np.ndarray, normal: np.ndarray):
    """Turned about the level axis across it until its two ends are equally low."""
    for _ in range(12):
        x = position[:, 0]
        left, right = x < np.quantile(x, 0.3), x > np.quantile(x, 0.7)
        a, b = (position[side][position[side][:, 1].argmin()] for side in (left, right))
        angle = -np.arctan2(b[1] - a[1], b[0] - a[0])
        c, d = np.cos(angle), np.sin(angle)
        turn = np.array([[c, -d, 0], [d, c, 0], [0, 0, 1]])
        position, normal = position @ turn.T, normal @ turn.T
    return position, normal


def grade(colour: Image.Image, occlusion: Image.Image | None, wood: Wood) -> Image.Image:
    c = np.asarray(colour, np.float32)
    if occlusion:  # planted meshes have no occlusion map
        c = c * (0.45 + 0.55 * np.asarray(occlusion, np.float32)[..., :1] / 255)
    grey = (c @ rocks.GREY)[..., None]
    return Image.fromarray(np.clip((grey + (c - grey) * wood.saturation) * wood.light, 0, 245).astype(np.uint8))


def main() -> int:
    args = sys.argv[1:]
    staged = Path(args[args.index("--stage") + 1]).resolve() if "--stage" in args else None
    with tempfile.TemporaryDirectory(prefix="kestrel-deadwood-") as scratch:
        stage, names = staged or Path(scratch), []
        stage.mkdir(parents=True, exist_ok=True)
        colour, relief = Image.new("RGB", (2 * TILE, 2 * TILE)), Image.new("RGB", (2 * TILE, 2 * TILE), (128, 128, 255))
        for k, (name, wood) in enumerate(WOODS.items()):
            files = rocks.scan_files(wood.scan, "--pin" in args)
            position, normal, uv, face = rocks.surface(wood.scan, files)
            sheets = {kind: next(rocks.sheet(v, TILE) for key, v in files.items() if f"_{kind}_" in key) for kind in ("diff", "nor_gl", "arm")}
            at = np.array([k % 2, k // 2])
            colour.paste(grade(sheets["diff"], sheets["arm"], wood), tuple(int(v) for v in at * TILE))
            relief.paste(sheets["nor_gl"], tuple(int(v) for v in at * TILE))
            uv = ((np.clip(uv, 0.001, 0.999) + at) / 2).astype(np.float32)
            if wood.lies:
                position, normal = laid_down(position, normal)
            position = position * wood.size
            low, high = position.min(0), position.max(0)
            position = position - [(low[0] + high[0]) / 2, low[1] + wood.buried, (low[2] + high[2]) / 2]
            index = rocks.reduce(position, normal, uv, face, wood.triangles)
            mesh = mesh_writer.Mesh(list(position), list(normal), list(uv), {"Deadwood": index})
            material = {"Deadwood": {"pbrMetallicRoughness": {"baseColorTexture": {"index": 0}, "metallicFactor": 0, "roughnessFactor": 0.95}, "normalTexture": {"index": 1}}}
            mesh_writer.write_gltf(mesh, stage / f"{name}.gltf", 1.0, material, IMAGES)
            (stage / f"{name}.gltf.oloimport").write_text(rocks.IMPORT_MESH, encoding="utf-8", newline="\n")
            names += [f"{name}.gltf", f"{name}.bin", f"{name}.gltf.oloimport"]
            print(f"{name}: {len(index) // 3} of {len(face)} triangles, size {np.round(high - low, 2)}")
        for image, sheet, text in zip(IMAGES, (colour, relief), (rocks.IMPORT_COLOUR, rocks.IMPORT_NORMAL)):
            sheet.save(stage / image, quality=90, subsampling=0, optimize=True)
            (stage / f"{image}.oloimport").write_text(text, encoding="utf-8", newline="\n")
            names += [image, f"{image}.oloimport"]
        if staged:
            return 0
        if "--check" in args:
            stale = [n for n in names if not (OUT / n).is_file() or not same_content(stage / n, OUT / n)]
            print("\n".join(f"stale: {n}" for n in stale) or "up to date")
            return 1 if stale else 0
        OUT.mkdir(parents=True, exist_ok=True)
        print(f"published {len(publish(stage, OUT, names))} changed file(s)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
