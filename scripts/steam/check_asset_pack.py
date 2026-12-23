#!/usr/bin/env python3
"""Check that every texture an imported material names is in the asset pack.

    python scripts/steam/check_asset_pack.py <AssetPack.olopack> [...]

A packed material names a texture twice: by asset ID and by the path it was imported from. The game
may read the path, which exists on the PC that cooked the pack and nowhere else, so a texture
missing from the pack shows only on another PC. Exit 0: every reference has its asset in the pack.

Reads the pack's own table (AssetPackBuilder.cpp) and finds the references by their layout
(ImportedMaterialCodec.cpp, WriteTextureRef): u64 ID, u8 sRGB, u32 length, path.
"""

from __future__ import annotations

import collections
import re
import struct
import sys
from pathlib import Path

INDEX_OFFSET = 24  # magic, version, build version, index offset
TABLE_OFFSET = INDEX_OFFSET + 24  # asset count, scene count, app binary offset and size
ENTRY = struct.Struct("<QQQHH")  # ID, offset, size, type, flags
IMAGE = re.compile(rb"\.(?:png|jpe?g|tga|bmp|hdr|exr|dds|ktx2?)", re.IGNORECASE)
MAX_PATH = 1024


class PackError(Exception):
    pass


def read_table(data: bytes) -> dict[int, int]:
    """Asset ID -> stored size."""
    if data[:4] != b"OOLP":
        raise PackError("not an asset pack")
    (index,) = struct.unpack_from("<Q", data, 16)
    if index != INDEX_OFFSET:
        raise PackError(f"the table starts at {index}, not {INDEX_OFFSET}: update this script for the new pack version")
    (count,) = struct.unpack_from("<I", data, index)
    if TABLE_OFFSET + count * ENTRY.size > len(data):
        raise PackError("the asset table is cut off")
    table: dict[int, int] = {}
    for i in range(count):
        asset, offset, size, _, _ = ENTRY.unpack_from(data, TABLE_OFFSET + i * ENTRY.size)
        if offset + size > len(data):
            raise PackError(f"asset {asset} lies outside the pack: update this script for the new pack version")
        table[asset] = size
    if len(table) != count:
        raise PackError("an asset ID appears twice: update this script for the new pack version")
    return table


def texture_references(data: bytes) -> list[tuple[int, str]]:
    """(asset ID, path) of every texture reference in the pack's materials."""
    found = []
    for match in IMAGE.finditer(data):
        end = match.end()
        for start in range(end - 5, max(13, end - MAX_PATH) - 1, -1):
            if not 0x20 <= data[start] < 0x7F:
                break
            if struct.unpack_from("<I", data, start - 4)[0] == end - start and data[start - 5] in (0, 1):
                found.append((struct.unpack_from("<Q", data, start - 13)[0], data[start:end].decode("ascii")))
                break
    return found


def missing(data: bytes) -> tuple[int, dict[str, str]]:
    """How many references there are, and the paths whose texture the pack does not hold."""
    table = read_table(data)
    references = texture_references(data)
    lost: dict[str, str] = {}
    for asset, path in references:
        if asset == 0:
            lost[path] = "has no asset ID"
        elif not table.get(asset):
            lost[path] = f"asset {asset} is not in the pack"
    return len(references), lost


def main(arguments: list[str]) -> int:
    if not arguments:
        print(__doc__)
        return 2
    failed = False
    for name in arguments:
        data = Path(name).read_bytes()
        try:
            count, lost = missing(data)
        except PackError as error:
            print(f"{name}: {error}")
            failed = True
            continue
        folders = collections.Counter(path.replace("\\", "/").rsplit("/", 1)[0] for _, path in texture_references(data))
        print(f"{name}: {count} texture references, {len(lost)} without their asset")
        for path, reason in sorted(lost.items()):
            print(f"  MISSING {path}: {reason}")
        absolute = [folder for folder in folders if re.match(r"[A-Za-z]:/|/", folder)]
        if absolute:
            print(f"  note: {len(absolute)} absolute folders of the cooking PC are recorded, e.g. {absolute[0]}")
        # A pack without any reference means the search no longer knows the layout.
        if count == 0:
            print("  no texture reference found: update this script for the new material layout")
        failed |= bool(lost) or count == 0
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
