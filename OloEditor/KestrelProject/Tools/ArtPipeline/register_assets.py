"""Puts every asset the pipeline made into KESTREL's AssetRegistry.oar, without the editor.

    python OloEditor/KestrelProject/Tools/ArtPipeline/register_assets.py [--check] [--merge <other.oar>] [--drop-missing]

Registers every model in a folder whose .oloassetspec names a Mesh (a car's other paints and its body without wheels are in no
spec, but lie beside it), every picture such a model names and every map in Materials/Library and Materials/ValleyRoad that has no
entry yet; what is there keeps its handle. The maps of the start valley go in the same way. A new handle is taken from the file's path, so two
branches that add the same file give it the same handle, and --merge can join their registries. A binary file
cannot be merged by git: take one side, then run this with --merge on the other.
--check changes nothing and fails when something is missing or an entry's file does not exist.
An entry without a file stops the script, because something may still name its handle: look with `git grep <handle>`,
then give --drop-missing.

The format is AssetRegistry::Serialize's (OloEngine/src/OloEngine/Asset/AssetRegistry.cpp), version 3:
version, count, then handle, type, path length and path for every asset, in the order of the handles.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import struct
import sys
from pathlib import Path
from urllib.parse import unquote

import yaml

PROJECT = Path(__file__).resolve().parents[2]
REGISTRY = PROJECT / "AssetRegistry.oar"
VERSION = 3
MESH_SOURCE, TEXTURE = 5, 7  # AssetType in OloEngine/src/OloEngine/Asset/AssetTypes.h


def read(path: Path) -> dict[str, tuple[int, int]]:
    """path in the project -> (handle, type)"""
    raw = path.read_bytes()
    version, count = struct.unpack_from("<II", raw)
    if version != VERSION:
        raise SystemExit(f"{path}: version {version}, this script writes {VERSION}")
    out, at = {}, 8
    for _ in range(count):
        handle, kind, length = struct.unpack_from("<QII", raw, at)
        at += 16
        out[raw[at : at + length].decode("utf-8")] = (handle, kind)
        at += length
    if at != len(raw) or len(out) != count:
        raise SystemExit(f"{path}: {count} entries do not fill the file, or two of them name the same path")
    return out


def write(path: Path, entries: dict[str, tuple[int, int]]) -> None:
    raw = bytearray(struct.pack("<II", VERSION, len(entries)))
    for name, (handle, kind) in sorted(entries.items(), key=lambda e: e[1][0]):
        text = name.encode("utf-8")
        raw += struct.pack("<QII", handle, kind, len(text)) + text
    path.write_bytes(raw)


def handle_of(name: str) -> int:
    return int.from_bytes(hashlib.sha256(name.encode("utf-8")).digest()[:8], "little")


def pictures_of(model: Path) -> list[Path]:
    """The picture files a .gltf or an .obj names. Without an entry the packed game finds them only on the PC that packed it."""
    if model.suffix == ".gltf":
        images = json.loads(model.read_text(encoding="utf-8")).get("images", [])
        names = [unquote(image["uri"]) for image in images if not image.get("uri", "data:").startswith("data:")]
        return [model.parent / name for name in names]
    if model.suffix == ".obj":
        out = []
        for line in model.read_text(encoding="utf-8").splitlines():
            if line.startswith("mtllib "):
                library = model.parent / line.split(maxsplit=1)[1].strip()
                for entry in library.read_text(encoding="utf-8").splitlines():
                    words = entry.split()
                    if words and words[0].lower().startswith(("map_", "norm", "bump")):
                        out.append(library.parent / words[-1])
        return out
    raise SystemExit(f"{model}: this script does not know how to read the pictures of a {model.suffix}")


def wanted() -> dict[str, int]:
    """Every Mesh a spec names, the models beside it, the pictures they name, every library map and the valley's own maps: path in the project -> type."""
    out = {}
    models = set()
    for spec in sorted((PROJECT / "Assets").rglob("*.oloassetspec")):
        parts = yaml.safe_load(spec.read_text(encoding="utf-8"))["AssetSpec"]["Parts"]
        named = {(spec.parent / part["Mesh"]).resolve() for part in parts if "Mesh" in part}
        models |= named
        if named:  # rigged people have no Mesh: they are not in the game yet, so they do not go into its pack
            models.update(model.resolve() for model in spec.parent.glob("*.gltf"))
    for model in sorted(models):
        out[model.relative_to(PROJECT).as_posix()] = MESH_SOURCE
        for picture in pictures_of(model):
            out[picture.resolve().relative_to(PROJECT).as_posix()] = TEXTURE
    for folder in ("Assets/Materials/Library", "Assets/Materials/ValleyRoad", "Assets/Terrain/SliceValley", "Assets/Terrain/SliceValley/Horizon"):
        for image in sorted((PROJECT / folder).glob("*.png")):
            out[image.relative_to(PROJECT).as_posix()] = TEXTURE
    return out


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--merge", type=Path)
    parser.add_argument("--drop-missing", action="store_true")
    args = parser.parse_args()
    entries = read(REGISTRY)
    before, problems = dict(entries), []
    if args.merge:
        for name, entry in read(args.merge).items():
            if entries.setdefault(name, entry) != entry:
                problems.append(f"{name}: handle {entries[name][0]} here, {entry[0]} in {args.merge}")
    files = wanted()
    missing = [name for name in files if name not in entries]
    for name in missing:
        entries[name] = (handle_of(name), files[name])
    handles = [handle for handle, _ in entries.values()]
    if len(set(handles)) != len(handles) or 0 in handles:
        problems.append("two assets have the same handle, or one has none")
    for name in [name for name in entries if not (PROJECT / name).is_file()]:
        if args.drop_missing and not args.check:
            print(f"dropped {name}, handle {entries.pop(name)[0]}")
        else:
            problems.append(f"{name}: in the registry with handle {entries[name][0]}, but there is no such file")
    if args.check:
        problems += [f"{name}: not in the registry" for name in missing]
    for problem in problems:
        print(problem, file=sys.stderr)
    if problems:
        return 1
    if not args.check and entries != before:
        write(REGISTRY, entries)
    print(f"{len(before)} entries before, {len(entries)} now, {len(missing)} of them new files of the pipeline")
    return 0


if __name__ == "__main__":
    sys.exit(main())
