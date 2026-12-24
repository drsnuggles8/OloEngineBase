"""Make the UI themes' materials and enter them in the asset registry (#2095).

    python build_ui_textures.py

The pictures come from the approved designs (docs/experience/mockups/2026-12-ui-shapes/img/, drawn
by make_textures.py there). A UI plate repeats its material in squares, so each is brought to
1024 x 1024 here. A material keeps its handle when it is made again: the start scene names it by that.
Needs Pillow.
"""

import hashlib
import struct
from pathlib import Path

from PIL import Image

PROJECT = Path(__file__).resolve().parents[2]
SOURCES = PROJECT / "docs/experience/mockups/2026-12-ui-shapes/img"
FOLDER = "Assets/Materials/UI"
REGISTRY = PROJECT / "AssetRegistry.oar"
TEXTURE_2D = 7  # AssetType::Texture2D
SIDE = 1024
IMPORT = "TextureImportSettings:\n  Version: 2\n  Format: BC7\n  ColorSpace: sRGB\n  GenerateMips: true\n"


def square(image):
    if image.width == 2 * image.height:  # the picture tiles, so two of it one above the other do too
        tall = Image.new("RGB", (image.width, image.width))
        tall.paste(image, (0, 0))
        tall.paste(image, (0, image.height))
        image = tall
    return image.resize((SIDE, SIDE), Image.LANCZOS)


def materials():
    dark = square(Image.open(SOURCES / "wood-dark.jpg").convert("RGB"))
    yield "WoodDarkColor", dark
    yield "WoodUprightColor", dark.transpose(Image.ROTATE_90)
    yield "WoodLightColor", square(Image.open(SOURCES / "wood-mid.jpg").convert("RGB"))
    yield "ParchmentColor", square(Image.open(SOURCES / "parchment.jpg").convert("RGB"))
    yield "PaperColor", square(Image.open(SOURCES / "paper.jpg").convert("RGB"))
    yield "ContourMapColor", square(Image.open(SOURCES / "map.jpg").convert("RGB"))


def read_registry():
    data = REGISTRY.read_bytes()
    version, count = struct.unpack_from("<II", data, 0)
    if version != 3:
        raise SystemExit(f"registry version {version}, expected 3")
    offset, entries = 8, []
    for _ in range(count):
        handle, kind, length = struct.unpack_from("<QII", data, offset)
        offset += 16
        entries.append((handle, kind, data[offset : offset + length].decode("utf-8")))
        offset += length
    if offset != len(data):
        raise SystemExit("the registry has trailing bytes")
    return entries


def handle_of(path, used):
    """A new file's handle comes from its path."""
    handle = int.from_bytes(hashlib.sha256(path.encode()).digest()[:8], "little") | 1
    if handle in used:
        raise SystemExit(f"{path}: its handle is taken")
    return handle


def main():
    entries = read_registry()
    known = {path: handle for handle, _, path in entries}
    used = {handle for handle, _, _ in entries}
    out = PROJECT / FOLDER
    out.mkdir(parents=True, exist_ok=True)
    for name, image in materials():
        path = f"{FOLDER}/{name}.jpg"
        image.save(PROJECT / path, quality=88)
        (PROJECT / f"{path}.oloimport").write_text(IMPORT, encoding="utf-8", newline="\n")
        if path not in known:
            handle = handle_of(path, used)
            entries.append((handle, TEXTURE_2D, path))
            known[path] = handle
            used.add(handle)
        print(path, known[path], (PROJECT / path).stat().st_size)
    entries.sort()
    data = struct.pack("<II", 3, len(entries))
    for handle, kind, path in entries:
        raw = path.encode("utf-8")
        data += struct.pack("<QII", handle, kind, len(raw)) + raw
    REGISTRY.write_bytes(data)


if __name__ == "__main__":
    main()
