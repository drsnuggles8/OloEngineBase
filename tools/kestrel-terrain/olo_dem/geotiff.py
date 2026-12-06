"""Read and write single-band geographic GeoTIFFs: the subset Copernicus DEM GLO-30 uses.

Reads classic (not Big) TIFF, either byte order, strips or tiles, no compression or DEFLATE,
predictor 1 (none), 2 (horizontal) or 3 (floating point), and Float32 / Int16 / UInt16 samples.
Writes uncompressed little-endian Float32 strips. The engine's reader
(OloEngine/src/OloEngine/Terrain/Import/GeoTiff.cpp) reads the same subset; a file this module
writes is a file the engine reads.

Only the georeferencing a geographic lat/lon raster needs is kept: the model tiepoint, the pixel
scale, the raster type (PixelIsArea or PixelIsPoint) and GDAL's no-data value.
"""

from __future__ import annotations

import math
import os
import re
import struct
import zlib
from dataclasses import dataclass, field

import numpy as np

TAG_WIDTH = 256
TAG_HEIGHT = 257
TAG_BITS_PER_SAMPLE = 258
TAG_COMPRESSION = 259
TAG_PHOTOMETRIC = 262
TAG_STRIP_OFFSETS = 273
TAG_SAMPLES_PER_PIXEL = 277
TAG_ROWS_PER_STRIP = 278
TAG_STRIP_BYTE_COUNTS = 279
TAG_PLANAR_CONFIG = 284
TAG_PREDICTOR = 317
TAG_TILE_WIDTH = 322
TAG_TILE_LENGTH = 323
TAG_TILE_OFFSETS = 324
TAG_TILE_BYTE_COUNTS = 325
TAG_SAMPLE_FORMAT = 339
TAG_MODEL_PIXEL_SCALE = 33550
TAG_MODEL_TIEPOINT = 33922
TAG_MODEL_TRANSFORMATION = 34264
TAG_GEO_KEY_DIRECTORY = 34735
TAG_GEO_DOUBLE_PARAMS = 34736
TAG_GEO_ASCII_PARAMS = 34737
TAG_GDAL_NODATA = 42113

KEY_MODEL_TYPE = 1024
KEY_RASTER_TYPE = 1025
KEY_GEOGRAPHIC_TYPE = 2048
KEY_GEOG_ANGULAR_UNITS = 2054
KEY_VERTICAL = 4096  # VerticalGeoKey (VerticalCSTypeGeoKey in GeoTIFF 1.0)
KEY_VERTICAL_UNITS = 4099

MODEL_TYPE_GEOGRAPHIC = 2
RASTER_PIXEL_IS_AREA = 1
RASTER_PIXEL_IS_POINT = 2
EPSG_WGS84 = 4326
ANGULAR_UNIT_DEGREE = 9102
LINEAR_UNIT_METRE = 9001
USER_DEFINED = 32767
# Vertical CRSs whose heights are metres, as the engine's IsMetreVerticalCrs: EGM2008, EGM96, mean
# sea level, NAVD88 in metres.
METRE_VERTICAL_CRS = (3855, 5773, 5714, 5703)

_TYPE_SIZES = {1: 1, 2: 1, 3: 2, 4: 4, 5: 8, 6: 1, 7: 1, 8: 2, 9: 4, 10: 8, 11: 4, 12: 8}
_TYPE_FORMATS = {1: "B", 3: "H", 4: "I", 6: "b", 8: "h", 9: "i", 11: "f", 12: "d"}


class GeoTiffError(ValueError):
    pass


@dataclass
class GeoRaster:
    """A north-up lat/lon raster. Row 0 is the northern edge, column 0 the western edge.

    `origin_lon` / `origin_lat` are the coordinates of pixel (0, 0)'s CENTRE, whatever the file's
    raster type: a PixelIsArea file's tiepoint names the pixel's corner and is moved by half a
    pixel on read. `pixel_lon` / `pixel_lat` are positive degrees per pixel.
    """

    heights: np.ndarray  # float32, shape (rows, cols)
    origin_lon: float
    origin_lat: float
    pixel_lon: float
    pixel_lat: float
    nodata: float | None = None
    raster_type: int = RASTER_PIXEL_IS_POINT
    geo_keys: dict[int, int] = field(default_factory=dict)

    @property
    def rows(self) -> int:
        return int(self.heights.shape[0])

    @property
    def cols(self) -> int:
        return int(self.heights.shape[1])

    def lon_of_col(self, col: float) -> float:
        return self.origin_lon + col * self.pixel_lon

    def lat_of_row(self, row: float) -> float:
        return self.origin_lat - row * self.pixel_lat

    def col_of_lon(self, lon: float) -> float:
        return (lon - self.origin_lon) / self.pixel_lon

    def row_of_lat(self, lat: float) -> float:
        return (self.origin_lat - lat) / self.pixel_lat


# The tags this reader uses, and the most values each may declare: checked from the entry header
# before any value is unpacked, as the engine's reader does (GeoTiff.cpp IsUsedTag / MaxValueCount).
_MAX_VALUES = {
    TAG_STRIP_OFFSETS: 1 << 20, TAG_STRIP_BYTE_COUNTS: 1 << 20,
    TAG_TILE_OFFSETS: 1 << 20, TAG_TILE_BYTE_COUNTS: 1 << 20,
    TAG_GEO_KEY_DIRECTORY: 4 + 4 * 1024, TAG_MODEL_TIEPOINT: 6 * 16, TAG_MODEL_TRANSFORMATION: 16,
    TAG_MODEL_PIXEL_SCALE: 3, TAG_GDAL_NODATA: 128, TAG_BITS_PER_SAMPLE: 16, TAG_SAMPLE_FORMAT: 16,
    TAG_WIDTH: 1, TAG_HEIGHT: 1, TAG_COMPRESSION: 1, TAG_SAMPLES_PER_PIXEL: 1, TAG_ROWS_PER_STRIP: 1,
    TAG_PLANAR_CONFIG: 1, TAG_PREDICTOR: 1, TAG_TILE_WIDTH: 1, TAG_TILE_LENGTH: 1,
}

MAX_SAMPLES = 1 << 28  # the engine's GeoTiffMaxSamples


def _read_ifd(data: bytes, bo: str, offset: int) -> tuple[dict[int, tuple], dict[int, int]]:
    """The used tags' values, and each one's TIFF field type."""
    if offset + 2 > len(data):
        raise GeoTiffError("IFD offset past end of file")
    (count,) = struct.unpack_from(bo + "H", data, offset)
    if offset + 2 + 12 * count > len(data):
        raise GeoTiffError("IFD runs past end of file")
    tags: dict[int, tuple] = {}
    types: dict[int, int] = {}
    for i in range(count):
        entry = offset + 2 + 12 * i
        tag, typ, n = struct.unpack_from(bo + "HHI", data, entry)
        if tag not in _MAX_VALUES:
            continue  # unused: skipped unread
        size = _TYPE_SIZES.get(typ)
        if size is None:
            raise GeoTiffError(f"tag {tag} has an unknown field type {typ}")
        if tag in tags:
            raise GeoTiffError(f"tag {tag} appears twice")
        if n > _MAX_VALUES[tag]:
            raise GeoTiffError(f"tag {tag} declares {n} values, more than the {_MAX_VALUES[tag]} it may hold")
        total = size * n
        value_at = entry + 8 if total <= 4 else struct.unpack_from(bo + "I", data, entry + 8)[0]
        if value_at + total > len(data):
            raise GeoTiffError(f"tag {tag} runs past end of file")
        types[tag] = typ
        if typ == 2:
            tags[tag] = (data[value_at : value_at + total].split(b"\0", 1)[0].decode("ascii", "replace"),)
        elif typ in (5, 10):
            raw = struct.unpack_from(bo + ("I" if typ == 5 else "i") * (2 * n), data, value_at)
            tags[tag] = tuple(raw[2 * k] / raw[2 * k + 1] if raw[2 * k + 1] else math.nan for k in range(n))
        elif typ in _TYPE_FORMATS:
            tags[tag] = struct.unpack_from(bo + _TYPE_FORMATS[typ] * n, data, value_at)
        else:
            tags[tag] = tuple(data[value_at : value_at + total])
    return tags, types


def _undo_predictor(block: np.ndarray, predictor: int, bits: int, bo: str) -> np.ndarray:
    """`block` is the raw uint8 bytes of one strip/tile, shape (rows, cols * bytes_per_sample)."""
    if predictor == 1:
        return block
    nbytes = bits // 8
    if predictor == 2:
        dtype = np.dtype({1: "u1", 2: "u2", 4: "u4"}[nbytes]).newbyteorder(bo)
        # cumsum stores its result in native byte order whatever dtype it is told, so sum in native
        # order and convert back to the file's before handing the bytes on.
        native = block.view(dtype).astype(dtype.newbyteorder("="))
        summed = np.cumsum(native, axis=1, dtype=native.dtype)
        return np.ascontiguousarray(summed.astype(dtype)).view(np.uint8)
    if predictor == 3:
        # Floating-point predictor (Adobe TIFF Technical Note 3): each row holds every sample's
        # most significant byte, then every next byte, ...; the whole byte row is differenced.
        restored = np.cumsum(block, axis=1, dtype=np.uint8)
        rows, row_bytes = restored.shape
        cols = row_bytes // nbytes
        planes = restored.reshape(rows, nbytes, cols)
        big_endian = np.ascontiguousarray(planes.transpose(0, 2, 1)).reshape(rows, row_bytes)
        if bo == "<":
            # The predictor stores bytes big-endian; hand back the file's own byte order.
            return np.ascontiguousarray(big_endian.reshape(rows, cols, nbytes)[:, :, ::-1]).reshape(rows, row_bytes)
        return big_endian
    raise GeoTiffError(f"unsupported predictor {predictor}")


_INTEGER_TYPES = (1, 3, 4)  # BYTE, SHORT, LONG: the only types a structural tag may use


def _scalar(path, tags: dict, types: dict, tag: int, default: int | None, maximum: int) -> int:
    """A structural tag (a size, count, offset or enum) as an unsigned integer, as the engine's
    Structural(): absent gives `default` (None makes it required); present must be a non-empty
    BYTE / SHORT / LONG no larger than `maximum`."""
    if tag not in tags:
        if default is None:
            raise GeoTiffError(f"{path}: required tag {tag} is missing")
        return default
    values = tags[tag]
    if types[tag] not in _INTEGER_TYPES or not values or values[0] > maximum:
        raise GeoTiffError(f"{path}: tag {tag} is not an unsigned integer up to {maximum}")
    return int(values[0])


def _array(path, tags: dict, types: dict, tag: int) -> tuple:
    """A structural array (offsets, byte counts, the GeoKey directory): non-empty, integer-typed."""
    if tag not in tags or types[tag] not in _INTEGER_TYPES or not tags[tag]:
        raise GeoTiffError(f"{path}: tag {tag} is missing or not a list of unsigned integers")
    return tags[tag]


def _georeference(path, tags: dict, types: dict):
    """(origin_lon, origin_lat, pixel_lon, pixel_lat, raster_type, geo_keys), with the engine's
    refusals in the engine's order (GeoTiff.cpp ReadGeoreference / ReadGeoKeys): a file reads
    the same in both or in neither, and is refused with the same message."""
    if TAG_MODEL_TRANSFORMATION in tags:
        raise GeoTiffError(f"{path}: a ModelTransformation (rotated or sheared raster) is not supported")
    scale = tags.get(TAG_MODEL_PIXEL_SCALE, ())
    tie = tags.get(TAG_MODEL_TIEPOINT, ())
    if len(scale) < 2 or len(tie) < 6:
        raise GeoTiffError(f"{path}: no ModelPixelScale / ModelTiepoint: the raster is not georeferenced")
    if len(tie) != 6:
        raise GeoTiffError(f"{path}: only a single ModelTiepoint is supported")

    if TAG_GEO_KEY_DIRECTORY not in tags or types[TAG_GEO_KEY_DIRECTORY] != 3 or not tags[TAG_GEO_KEY_DIRECTORY]:
        raise GeoTiffError(f"{path}: no SHORT GeoKeyDirectory: the raster's coordinate system is unknown")
    directory = tags[TAG_GEO_KEY_DIRECTORY]
    if len(directory) < 4:
        raise GeoTiffError(f"{path}: malformed GeoKeyDirectory")
    if (len(directory) - 4) // 4 < directory[3]:
        raise GeoTiffError(f"{path}: GeoKeyDirectory is shorter than its key count")
    consumed = (KEY_MODEL_TYPE, KEY_RASTER_TYPE, KEY_GEOGRAPHIC_TYPE, KEY_GEOG_ANGULAR_UNITS, KEY_VERTICAL,
                KEY_VERTICAL_UNITS)
    geo_keys: dict[int, int] = {}
    for k in range(directory[3]):
        key, location, count, value = directory[4 + 4 * k : 8 + 4 * k]
        if key in geo_keys:
            raise GeoTiffError(f"{path}: GeoKey {key} appears twice")
        if key in consumed and (location != 0 or count != 1):
            # SHORT keys a conforming file stores inline, one value each; a default for a
            # misplaced raster type would shift the grid by half a post.
            raise GeoTiffError(f"{path}: GeoKey {key} must be one inline value")
        if location == 0:
            geo_keys[key] = value
    if geo_keys.get(KEY_MODEL_TYPE) != MODEL_TYPE_GEOGRAPHIC:
        raise GeoTiffError(f"{path}: only geographic (latitude / longitude) rasters are supported; reproject a "
                           "projected DEM to EPSG:4326 first")
    if geo_keys.get(KEY_GEOGRAPHIC_TYPE) != EPSG_WGS84:
        raise GeoTiffError(f"{path}: only WGS 84 (EPSG:4326) geographic rasters are supported")
    if geo_keys.get(KEY_GEOG_ANGULAR_UNITS, ANGULAR_UNIT_DEGREE) != ANGULAR_UNIT_DEGREE:
        raise GeoTiffError(f"{path}: only angular units of degrees are supported")
    raster_type = geo_keys.get(KEY_RASTER_TYPE, RASTER_PIXEL_IS_AREA)
    if raster_type not in (RASTER_PIXEL_IS_AREA, RASTER_PIXEL_IS_POINT):
        raise GeoTiffError(f"{path}: unknown raster type {raster_type}")
    # Heights are read as metres: a declared vertical unit or CRS must say so. The crop writer drops
    # vertical keys, so this check must happen here, before a crop hides them from the engine.
    vertical_units = geo_keys.get(KEY_VERTICAL_UNITS)
    if vertical_units is not None and vertical_units != LINEAR_UNIT_METRE:
        raise GeoTiffError(f"{path}: vertical unit {vertical_units} is not metres (EPSG 9001)")
    vertical = geo_keys.get(KEY_VERTICAL)
    if vertical is not None and vertical not in METRE_VERTICAL_CRS and not (
        vertical == USER_DEFINED and vertical_units is not None
    ):
        raise GeoTiffError(f"{path}: vertical CRS {vertical} is not one whose heights are known to be metres")

    if not (math.isfinite(scale[0]) and math.isfinite(scale[1]) and scale[0] > 0 and scale[1] > 0):
        raise GeoTiffError(f"{path}: ModelPixelScale must be positive (a north-up raster)")
    if not all(math.isfinite(v) for v in tie):
        raise GeoTiffError(f"{path}: ModelTiepoint is not finite")
    # Only the no-mapping vertical convention (ScaleZ 0, or 1 as identity, tiepoint K = Z = 0): a
    # vertical mapping would make stored values into elevations the importer never applies, and
    # the crop writer would drop it.
    scale_z = scale[2] if len(scale) > 2 else 0.0
    if scale_z not in (0.0, 1.0) or tie[2] != 0.0 or tie[5] != 0.0:
        raise GeoTiffError(f"{path}: a vertical (ScaleZ / tiepoint Z) mapping is not supported")
    origin_lon = tie[3] - tie[0] * scale[0]
    origin_lat = tie[4] + tie[1] * scale[1]
    if raster_type == RASTER_PIXEL_IS_AREA:
        origin_lon += 0.5 * scale[0]
        origin_lat -= 0.5 * scale[1]
    return origin_lon, origin_lat, scale[0], scale[1], raster_type, geo_keys


_FLOAT32_MAX = float(np.finfo(np.float32).max)
_FLOAT32_MIDPOINT = 2.0**128 - 2.0**103  # at or past it, a value rounds beyond float32
# std::from_chars' grammar, as the engine parses the marker: an optional '-' (no '+'), then a
# decimal number, or inf / infinity / nan / nan(...) in any case.
_NODATA_GRAMMAR = re.compile(
    r"-?(?:(?P<num>(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?)|(?P<inf>inf|infinity)|(?P<nan>nan(?:\(\w*\))?))",
    re.IGNORECASE,
)


def _nodata(path, tags: dict, types: dict) -> float | None:
    """The GDAL no-data marker as the engine reads it (GeoTiff.cpp ReadNoData): ASCII only, spaces
    and tabs removed, from_chars' grammar, a finite marker held at float32 precision (the samples'
    own) and clamped to float32's maximum below the rounding midpoint, refused at or past it."""
    if TAG_GDAL_NODATA not in tags:
        return None
    if types[TAG_GDAL_NODATA] != 2:
        raise GeoTiffError(f"{path}: the GDAL no-data tag is not ASCII")
    text = tags[TAG_GDAL_NODATA][0].replace(" ", "").replace("\t", "")
    if not text:
        return None
    match = _NODATA_GRAMMAR.fullmatch(text)
    if match is None:
        raise GeoTiffError(f"{path}: unreadable GDAL no-data value '{text}'")
    negative = text.startswith("-")
    if match.group("nan"):
        return math.nan
    if match.group("inf"):
        return -math.inf if negative else math.inf
    value = float(text)
    mantissa = match.group("num").lower().split("e")[0]
    if not math.isfinite(value) or (value == 0.0 and any(c in "123456789" for c in mantissa)):
        # Overflowing or underflowing a double: from_chars reports it out of range, so the engine
        # refuses it as unreadable; Python's float() would have made it inf or 0.
        raise GeoTiffError(f"{path}: unreadable GDAL no-data value '{text}'")
    # Rounding to a zero float does not fit; a float32 subnormal (2^-140) does.
    if abs(value) >= _FLOAT32_MIDPOINT or (value != 0.0 and np.float32(value) == 0.0):
        raise GeoTiffError(f"{path}: GDAL no-data value '{text}' does not fit a float")
    if abs(value) > _FLOAT32_MAX:
        value = math.copysign(_FLOAT32_MAX, value)
    return float(np.float32(value))


_MAX_FILE_BYTES = (1 << 31) - 1  # the engine's ReadGeoTiff(path) refuses a file larger than 2 GiB


def read_geotiff(path) -> GeoRaster:
    with open(path, "rb") as f:
        size = os.fstat(f.fileno()).st_size
        if size > _MAX_FILE_BYTES:
            raise GeoTiffError(f"{path}: larger than 2 GiB")
        data = f.read()
    if len(data) < 8:
        raise GeoTiffError(f"{path}: not a TIFF (shorter than its header)")
    if data[:2] == b"II":
        bo = "<"
    elif data[:2] == b"MM":
        bo = ">"
    else:
        raise GeoTiffError(f"{path}: not a TIFF")
    magic, ifd0 = struct.unpack_from(bo + "HI", data, 2)
    if magic == 43:
        raise GeoTiffError(f"{path}: BigTIFF is not supported")
    if magic != 42:
        raise GeoTiffError(f"{path}: bad TIFF magic {magic}")
    tags, types = _read_ifd(data, bo, ifd0)

    u16_max, u32_max = 0xFFFF, 0xFFFFFFFF
    width = _scalar(path, tags, types, TAG_WIDTH, None, u32_max)
    height = _scalar(path, tags, types, TAG_HEIGHT, None, u32_max)
    # Before anything is allocated, as the engine does.
    if width <= 0 or height <= 0 or width * height > MAX_SAMPLES:
        raise GeoTiffError(f"{path}: unsupported image size {width}x{height}")
    bits = _scalar(path, tags, types, TAG_BITS_PER_SAMPLE, 1, u16_max)
    sample_format = _scalar(path, tags, types, TAG_SAMPLE_FORMAT, 1, u16_max)
    if _scalar(path, tags, types, TAG_SAMPLES_PER_PIXEL, 1, u16_max) != 1:
        raise GeoTiffError(f"{path}: only single-band rasters are supported")
    if _scalar(path, tags, types, TAG_PLANAR_CONFIG, 1, u16_max) != 1:
        raise GeoTiffError(f"{path}: only chunky (contiguous) planar configuration is supported")
    compression = _scalar(path, tags, types, TAG_COMPRESSION, 1, u16_max)
    if compression not in (1, 8, 32946):
        raise GeoTiffError(f"{path}: unsupported compression {compression}")
    predictor = _scalar(path, tags, types, TAG_PREDICTOR, 1, u16_max)
    if predictor not in (1, 2, 3):
        raise GeoTiffError(f"{path}: unsupported predictor {predictor}")
    dtype_code = {(3, 32): "f4", (2, 16): "i2", (1, 16): "u2"}.get((sample_format, bits))
    if dtype_code is None:
        raise GeoTiffError(f"{path}: unsupported sample format {sample_format} / {bits} bits")
    if predictor == 3 and dtype_code != "f4":
        raise GeoTiffError(f"{path}: the floating-point predictor on integer samples is malformed")
    dtype = np.dtype(dtype_code).newbyteorder(bo)
    nbytes = bits // 8

    tiled = TAG_TILE_WIDTH in tags
    if tiled:
        # The engine's memory bounds (GeoTiff.cpp ReadBlockLayout): a side within the image rounded
        # up to 16 or 512, whichever is larger; an area within the image's rounded area or 512^2,
        # and within 2^28 samples.
        round_w, round_h = -(-width // 16) * 16, -(-height // 16) * 16
        block_w = _scalar(path, tags, types, TAG_TILE_WIDTH, None, max(round_w, 512))
        block_h = _scalar(path, tags, types, TAG_TILE_LENGTH, None, max(round_h, 512))
        if block_w == 0 or block_h == 0 or block_w * block_h > min(MAX_SAMPLES, max(round_w * round_h, 512 * 512)):
            raise GeoTiffError(f"{path}: malformed tile size {block_w}x{block_h}")
        offsets = _array(path, tags, types, TAG_TILE_OFFSETS)
        counts = _array(path, tags, types, TAG_TILE_BYTE_COUNTS)
    else:
        block_w = width
        block_h = min(_scalar(path, tags, types, TAG_ROWS_PER_STRIP, height, u32_max), height)
        if block_h == 0:
            raise GeoTiffError(f"{path}: RowsPerStrip is zero")
        offsets = _array(path, tags, types, TAG_STRIP_OFFSETS)
        counts = _array(path, tags, types, TAG_STRIP_BYTE_COUNTS)
    across = (width + block_w - 1) // block_w
    down = (height + block_h - 1) // block_h
    if len(offsets) < across * down or len(counts) < across * down:
        raise GeoTiffError(f"{path}: fewer strip / tile offsets than the image needs")

    # Every block inside the file and able to hold its rows, and all of them the image, before
    # the raster is allocated: DEFLATE expands at most ~1032:1.
    max_expansion = 1 if compression == 1 else 1100
    declared = 0
    for index in range(across * down):
        offset, count = offsets[index], counts[index]
        if offset + count > len(data):
            raise GeoTiffError(f"{path}: block {index} lies past the end of the file")
        rows_here = block_h if tiled else min(block_h, height - (index // across) * block_h)
        expected = rows_here * block_w * nbytes
        if count * max_expansion < expected:
            raise GeoTiffError(f"{path}: block {index} holds {count} bytes, too few for {expected} decoded")
        declared += count
    if declared * max_expansion < width * height * nbytes:
        raise GeoTiffError(f"{path}: the image's blocks hold {declared} bytes, too few for {width}x{height} samples")
    # The decode work across all blocks, as the engine bounds it: at most twice the image, or one
    # 512 x 512 tile for a tiny image.
    decoded = sum((block_h if tiled else min(block_h, height - (i // across) * block_h)) * block_w * nbytes
                  for i in range(across * down))
    if decoded > max(2 * width * height, 512 * 512) * nbytes:
        raise GeoTiffError(f"{path}: the blocks decode {decoded} bytes for a {width}x{height} image")

    # The georeferencing and the no-data marker are refused or accepted before any pixel work.
    origin_lon, origin_lat, pixel_lon, pixel_lat, raster_type, geo_keys = _georeference(path, tags, types)
    nodata = _nodata(path, tags, types)

    out = np.empty((height, width), dtype=np.float32)
    for index in range(across * down):
        offset, count = offsets[index], counts[index]
        by, bx = divmod(index, across)
        raw = data[offset : offset + count]
        # A strip's last block may be short; a tile is always full size.
        rows_here = block_h if tiled else min(block_h, height - by * block_h)
        expected = rows_here * block_w * nbytes
        if compression != 1:
            # Inflate at most one byte past the block, so an oversized stream cannot allocate its
            # whole expansion before the length check refuses it.
            inflater = zlib.decompressobj()
            try:
                raw = inflater.decompress(raw, expected + 1)
            except zlib.error as error:
                raise GeoTiffError(f"{path}: block {index} does not inflate ({error})")
            if not inflater.eof and len(raw) <= expected:
                raise GeoTiffError(f"{path}: block {index} is a truncated DEFLATE stream")
        # DEFLATE must inflate to exactly the block (the engine checks the same); a stored block
        # may carry trailing bytes.
        if len(raw) < expected or (compression != 1 and len(raw) != expected):
            raise GeoTiffError(f"{path}: block {index} decodes to {len(raw)} bytes, expected {expected}")
        block = np.frombuffer(raw[:expected], dtype=np.uint8).reshape(rows_here, block_w * nbytes)
        block = _undo_predictor(block.copy(), predictor, bits, bo)
        values = block.view(dtype).reshape(rows_here, block_w).astype(np.float32)
        y0, x0 = by * block_h, bx * block_w
        h = min(rows_here, height - y0)
        w = min(block_w, width - x0)
        out[y0 : y0 + h, x0 : x0 + w] = values[:h, :w]

    return GeoRaster(out, origin_lon, origin_lat, pixel_lon, pixel_lat, nodata, raster_type, geo_keys)


def crop(raster: GeoRaster, row0: int, col0: int, rows: int, cols: int) -> GeoRaster:
    """A sub-window of whole posts: the samples are copied, not resampled."""
    if rows <= 0 or cols <= 0:  # numpy would read 0:-1 as "all but the last row"
        raise GeoTiffError(f"crop window of {rows} x {cols} posts is empty")
    if row0 < 0 or col0 < 0 or row0 + rows > raster.rows or col0 + cols > raster.cols:
        raise GeoTiffError("crop window leaves the raster")
    return GeoRaster(
        np.array(raster.heights[row0 : row0 + rows, col0 : col0 + cols], copy=True, order="C"),
        raster.lon_of_col(col0),
        raster.lat_of_row(row0),
        raster.pixel_lon,
        raster.pixel_lat,
        raster.nodata,
        raster.raster_type,
        dict(raster.geo_keys),
    )


def write_geotiff(path, raster: GeoRaster, rows_per_strip: int = 16) -> None:
    """Uncompressed little-endian Float32 strips, keeping the raster type it was read with."""
    heights = np.ascontiguousarray(raster.heights, dtype="<f4")
    rows, cols = heights.shape
    # What the engine's reader accepts: at most 2^28 samples and 2^20 strips.
    if rows <= 0 or cols <= 0 or rows * cols > MAX_SAMPLES:
        raise GeoTiffError(f"{path}: {cols}x{rows} is outside what the reader accepts")
    if rows_per_strip <= 0 or rows_per_strip > 0xFFFFFFFF:
        raise GeoTiffError(f"{path}: rows_per_strip {rows_per_strip} is not a positive LONG")
    strips = (rows + rows_per_strip - 1) // rows_per_strip
    if strips > 1 << 20:
        raise GeoTiffError(f"{path}: {strips} strips are more than the reader accepts; raise rows_per_strip")

    # What both readers accept back: finite positive pixel sizes, a finite tiepoint, a known type.
    if not all(math.isfinite(v) and v > 0 for v in (raster.pixel_lon, raster.pixel_lat)):
        raise GeoTiffError(f"{path}: pixel size must be finite and positive")
    if raster.raster_type not in (RASTER_PIXEL_IS_AREA, RASTER_PIXEL_IS_POINT):
        raise GeoTiffError(f"{path}: unknown raster type {raster.raster_type}")
    tie_lon, tie_lat = raster.origin_lon, raster.origin_lat
    if raster.raster_type == RASTER_PIXEL_IS_AREA:
        tie_lon -= 0.5 * raster.pixel_lon
        tie_lat += 0.5 * raster.pixel_lat
    if not all(math.isfinite(v) for v in (raster.origin_lon, raster.origin_lat, tie_lon, tie_lat)):
        raise GeoTiffError(f"{path}: origin must be finite")
    keys = [
        (KEY_MODEL_TYPE, MODEL_TYPE_GEOGRAPHIC),
        (KEY_RASTER_TYPE, raster.raster_type),
        (KEY_GEOGRAPHIC_TYPE, EPSG_WGS84),
        (KEY_GEOG_ANGULAR_UNITS, ANGULAR_UNIT_DEGREE),
    ]
    key_directory = [1, 1, 0, len(keys)]
    for key, value in keys:
        key_directory += [key, 0, 1, value]

    entries: list[tuple[int, int, int, bytes]] = []  # tag, type, count, packed value

    def add(tag: int, typ: int, values) -> None:
        if typ == 2:
            payload = values.encode("ascii") + b"\0"
            entries.append((tag, typ, len(payload), payload))
            return
        values = list(values)
        entries.append((tag, typ, len(values), struct.pack("<" + _TYPE_FORMATS[typ] * len(values), *values)))

    strip_bytes = [min(rows_per_strip, rows - s * rows_per_strip) * cols * 4 for s in range(strips)]
    add(TAG_WIDTH, 4, [cols])
    add(TAG_HEIGHT, 4, [rows])
    add(TAG_BITS_PER_SAMPLE, 3, [32])
    add(TAG_COMPRESSION, 3, [1])
    add(TAG_PHOTOMETRIC, 3, [1])
    add(TAG_STRIP_OFFSETS, 4, [0] * strips)  # patched below
    add(TAG_SAMPLES_PER_PIXEL, 3, [1])
    add(TAG_ROWS_PER_STRIP, 4, [rows_per_strip])
    add(TAG_STRIP_BYTE_COUNTS, 4, strip_bytes)
    add(TAG_PLANAR_CONFIG, 3, [1])
    add(TAG_SAMPLE_FORMAT, 3, [3])
    add(TAG_MODEL_PIXEL_SCALE, 12, [raster.pixel_lon, raster.pixel_lat, 0.0])
    add(TAG_MODEL_TIEPOINT, 12, [0.0, 0.0, 0.0, tie_lon, tie_lat, 0.0])
    add(TAG_GEO_KEY_DIRECTORY, 3, key_directory)
    if raster.nodata is not None:
        marker = float(raster.nodata)
        if math.isfinite(marker) and abs(marker) >= _FLOAT32_MIDPOINT:
            raise GeoTiffError(f"{path}: no-data marker {marker!r} does not fit a float32")
        if marker != 0.0 and math.isfinite(marker) and np.float32(marker) == 0.0:
            raise GeoTiffError(f"{path}: no-data marker {marker!r} rounds to zero as a float32")
        add(TAG_GDAL_NODATA, 2, "nan" if math.isnan(marker) else repr(marker))
    entries.sort(key=lambda e: e[0])

    ifd_offset = 8
    ifd_size = 2 + 12 * len(entries) + 4
    cursor = ifd_offset + ifd_size
    extra = bytearray()
    value_fields: list[bytes] = []
    for tag, typ, count, payload in entries:
        if len(payload) <= 4:
            value_fields.append(payload.ljust(4, b"\0"))
        else:
            if (cursor + len(extra)) % 2:
                extra += b"\0"
            value_fields.append(struct.pack("<I", cursor + len(extra)))
            extra += payload
    data_start = cursor + len(extra)
    if data_start % 4:
        extra += b"\0" * (4 - data_start % 4)
        data_start = cursor + len(extra)

    offsets = []
    position = data_start
    for size in strip_bytes:
        offsets.append(position)
        position += size
    # Patch the strip offsets now that the data's position is known.
    for i, (tag, typ, count, payload) in enumerate(entries):
        if tag == TAG_STRIP_OFFSETS:
            packed = struct.pack("<" + "I" * len(offsets), *offsets)
            if len(packed) <= 4:
                value_fields[i] = packed.ljust(4, b"\0")
            else:
                at = struct.unpack("<I", value_fields[i])[0] - cursor
                extra[at : at + len(packed)] = packed

    out = bytearray(b"II" + struct.pack("<HI", 42, ifd_offset))
    out += struct.pack("<H", len(entries))
    for (tag, typ, count, _payload), value in zip(entries, value_fields):
        out += struct.pack("<HHI", tag, typ, count) + value
    out += struct.pack("<I", 0)
    out += extra
    out += heights.tobytes()
    with open(path, "wb") as f:
        f.write(out)
