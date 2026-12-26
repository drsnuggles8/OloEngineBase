#!/usr/bin/env python3
"""Check that every texture an imported material names is in the asset pack.

    python scripts/steam/check_asset_pack.py <AssetPack.olopack> [...]

A packed material names a texture by asset ID. Where the texture has no ID, the pack records the path it
was imported from, which exists on the PC that cooked the pack and nowhere else, so a texture missing
from the pack shows only on another PC. Exit 0: every texture has an ID and its asset is in the pack.

Reads the pack's own table (AssetPackBuilder.cpp) and every table of imported materials in it
(ImportedMaterialCodec.cpp, Encode).
"""

from __future__ import annotations

import re
import struct
import sys
from pathlib import Path

PACK_VERSION = 10  # AssetPackFile::Version
INDEX_OFFSET = 24  # magic, version, build version, index offset
TABLE_OFFSET = INDEX_OFFSET + 24  # asset count, scene count, app binary offset and size
ENTRY = struct.Struct("<QQQHH")  # ID, offset, size, type, flags
MATERIALS = struct.Struct("<4sII")  # magic, version, count
MATERIALS_VERSION = 4
MAX_STRING = 4096
FACTORS = 61  # flags to EnableIBL: 3 x 4 bytes, two vec4, 4 x 4 bytes, one byte
VOLUME = 28  # transmission, IOR, thickness factor, attenuation colour (vec3) and distance


class PackError(Exception):
    pass


def read_table(data: bytes) -> dict[int, int]:
    """Asset ID -> stored size."""
    if data[:4] != b"OOLP":
        raise PackError("not an asset pack")
    if len(data) < TABLE_OFFSET:
        raise PackError("the header is cut off")
    (version,) = struct.unpack_from("<I", data, 4)
    if version != PACK_VERSION:
        raise PackError(f"pack version {version}, this script reads {PACK_VERSION}")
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


def read_materials(data: bytes, at: int) -> list[tuple[int, str, str]]:
    """(asset ID, path, material) of every texture in the material table that starts at `at`."""
    found = []

    def text() -> str:
        nonlocal at
        (length,) = struct.unpack_from("<I", data, at)
        if length > MAX_STRING or at + 4 + length > len(data):
            raise PackError(f"the material table near byte {at} makes no sense: update this script for the new layout")
        at += 4 + length
        return data[at - length : at].decode("utf-8", "replace")

    def texture(material: str) -> None:
        nonlocal at
        asset, srgb = struct.unpack_from("<QB", data, at)
        if srgb > 1:
            raise PackError(f"the material table near byte {at} makes no sense: update this script for the new layout")
        at += 9
        path = text()
        if asset or path:
            found.append((asset, path, material))

    _, version, count = MATERIALS.unpack_from(data, at)
    if version != MATERIALS_VERSION:
        raise PackError(f"material table version {version}, this script reads {MATERIALS_VERSION}")
    at += MATERIALS.size
    try:
        for _ in range(count):
            present = data[at]
            at += 1
            if not present:
                continue
            name = text()
            at += FACTORS
            for _ in range(5):  # albedo, metallic-roughness, normal, AO, emissive
                texture(name)
            at += VOLUME
            texture(name)  # thickness
    except (struct.error, IndexError):
        raise PackError("a material table is cut off") from None
    return found


def texture_references(data: bytes) -> list[tuple[int, str, str]]:
    """(asset ID, path, material) of every texture an imported material in the pack names."""
    return [texture for match in re.finditer(rb"OMAT", data) if _is_table(data, match.start()) for texture in read_materials(data, match.start())]


def _is_table(data: bytes, at: int) -> bool:
    # Four letters can also stand in a picture's bytes; a small version and a sane count cannot by accident.
    if at + MATERIALS.size > len(data):
        return False
    _, version, count = MATERIALS.unpack_from(data, at)
    return version < 256 and 0 < count <= 10_000


def missing(data: bytes) -> tuple[int, dict[str, str]]:
    """How many references there are, and the textures the pack does not hold."""
    table = read_table(data)
    references = texture_references(data)
    lost: dict[str, str] = {}
    for asset, path, material in references:
        if asset == 0:
            lost[path] = "has no asset ID"
        elif not table.get(asset):
            lost[path or f"texture of material '{material}'"] = f"asset {asset} is not in the pack"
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
        print(f"{name}: {count} texture references, {len(lost)} without their asset")
        for path, reason in sorted(lost.items()):
            print(f"  MISSING {path}: {reason}")
        # A pack without any reference means the search no longer knows the layout.
        if count == 0:
            print("  no texture reference found: update this script for the new material layout")
        failed |= bool(lost) or count == 0
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
