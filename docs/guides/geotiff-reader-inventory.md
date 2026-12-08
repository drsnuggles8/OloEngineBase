# GeoTIFF reader inventory

Every value `ReadGeoTiff` (`OloEngine/src/OloEngine/Terrain/Import/GeoTiff.cpp`) takes from a
file, and the one rule it is checked against. Anything not listed is refused. Each id is one row of
`ElevationImport.ReaderInventory` (`OloEngine/tests/Terrain/GeoTiffInventoryTest.cpp`), which
changes that one value in a valid file and expects the refusal (or, at a boundary, the read). A
new value the reader takes gets a row here and in that test, in the same change.

The engine has one GeoTIFF reader. KESTREL's terrain tool used to carry a second one in Python to
crop the source tile; the two kept disagreeing at the edges (order of checks, messages, number
grammar, limits), so the crop moved into the engine (`CropWindowForBox`, `CropRaster`) and the tool
now only downloads ([real-terrain-import.md](real-terrain-import.md)).

## File structure

| id | value | rule |
|---|---|---|
| F1 | byte-order mark | `II` or `MM`; both byte orders read |
| F2 | magic | 42; 43 (BigTIFF) and anything else refused; the path overload checks it before reading the file into memory |
| F3 | first-IFD offset | the IFD's entry count lies inside the file |
| F4 | IFD entry count | every entry lies inside the file |
| F5 | a read tag's field type | a TIFF 6.0 type; an unknown type is refused, not treated as absent |
| F6 | tag ids | each tag at most once |
| F7 | value count | at most the tag's own limit (1 for a scalar, 2^20 block offsets, 4 + 4 x 1024 GeoKey shorts, 96 tiepoint values, 64 GeoDoubleParams, 128 no-data characters), checked before decoding |
| F8 | value offset | the values lie inside the file |
| F9 | any tag not read and not ignored | refused: a tag the reader does not know might change what a sample means |
| F10 | ignored tags | never parsed: DocumentName, ImageDescription, Make, Model, Min/MaxSampleValue, X/YResolution, PageName, ResolutionUnit, Software, DateTime, Artist, HostComputer, SMin/SMaxSampleValue, Copyright, GeoAsciiParams |
| F11 | next-IFD offset | not read: a cloud-optimised GeoTIFF's overviews follow the first image |

## The image

| id | value | rule |
|---|---|---|
| I1 | ImageWidth, ImageLength | required; non-zero; width x height within the caller's sample budget (2^28, or less) |
| I2 | SamplesPerPixel | 1 (absent: 1) |
| I3 | PlanarConfiguration | 1 (absent: 1) |
| I4 | BitsPerSample, SampleFormat | one value each; Float32, Int16 or UInt16 |
| I5 | Compression | 1 (none), 8 or 32946 (DEFLATE) |
| I6 | Predictor | 1, 2, or 3 (floating point, Float32 only) |
| I7 | PhotometricInterpretation | 1 (BlackIsZero) or absent; 0 (WhiteIsZero) inverts an integer sample |
| I8 | NewSubfileType | 0 or absent: the first image is the full-resolution raster |
| I9 | SubfileType | 1 or absent |
| I10 | FillOrder | 1 or absent |
| I11 | Orientation | 1 or absent: any other flips or rotates the raster against its georeferencing |
| I12 | ExtraSamples | absent |
| I13 | every size, count, offset and enum | BYTE, SHORT or LONG, non-negative, in range; never cast from a signed, float or rational field |
| I14 | GDAL_METADATA (42112) | ASCII; read as GDAL reads it: XML comments skipped, `<Item>` and attribute names in any case, attribute values and text with XML references decoded, roles compared case-insensitively; an Item or reference that does not parse, or an attribute given twice (in any case), is refused. An item with role scale must hold 1, offset 0, unittype metres (or empty); other items are not read |

## Blocks

| id | value | rule |
|---|---|---|
| B1 | RowsPerStrip | non-zero (absent: the whole image) |
| B2 | TileWidth, TileLength | non-zero, at most the image side rounded up to 16, or 512 for a smaller image |
| B3 | tile area | at most the image area rounded up to 16 (or 512 x 512) and within the caller's sample budget |
| B4 | Strip / TileOffsets, Strip / TileByteCounts | unsigned integer lists with an entry per block |
| B5 | each block's offset and byte count | the block lies inside the file |
| B6 | each block's byte count | enough for its decoded rows (DEFLATE: at most 1100:1), and all blocks together enough for the image |
| B7 | decode work across all blocks | at most twice the image, or one 512 x 512 tile for a tiny image |
| B8 | each DEFLATE stream | inflates to exactly its block's size |
| B9 | storage layout | strips or tiles, not both: any tile tag beside any strip tag is refused |

## Georeferencing

| id | value | rule |
|---|---|---|
| G1 | ModelTransformation | absent: rotated or sheared rasters are refused |
| G2 | ModelPixelScale | DOUBLE, exactly 3 values; x and y finite and positive; ScaleZ 0 or 1 |
| G3 | ModelTiepoint | DOUBLE, exactly one (6 values), finite; raster K and model Z 0; the origin derived from it and the scale finite, and every row's post centre within [-90, 90] |
| G4 | GeoKeyDirectory header | SHORT; version 1.1.0 or 1.1.1; as long as its key count says |
| G5 | GeoKey ids | each key at most once |
| G6 | the keys below read as numbers | inline, one value each |
| G7 | GTModelTypeGeoKey (1024) | 2, geographic |
| G8 | GeographicTypeGeoKey (2048) | 4326, WGS 84 |
| G9 | GeogAngularUnitsGeoKey (2054) | 9102 (degree), or absent |
| G10 | GTRasterTypeGeoKey (1025) | 1 (PixelIsArea: the tiepoint moves half a pixel) or 2 (PixelIsPoint); absent: 1 |
| G11 | VerticalUnitsGeoKey (4099) | 9001 (metre), or absent |
| G12 | VerticalGeoKey (4096) | a vertical CRS in metres (3855 EGM2008, 5773 EGM96, 5714 MSL, 5703 NAVD88 m), or 32767 with a VerticalUnitsGeoKey; absent: metres |
| G13 | VerticalDatumGeoKey (4098) | only with a VerticalGeoKey, which decides |
| G14 | citations (1026, 2049, 4097) | not read |
| G15 | WGS 84 restated (2050, 2051, 2052, 2056 inline; 2057, 2058, 2059, 2061 in GeoDoubleParams) | WGS 84's values; a double key names one value inside GeoDoubleParams |
| G16 | any other GeoKey | refused |
| G17 | GeoDoubleParams | DOUBLE, whenever present |

## No-data

| id | value | rule |
|---|---|---|
| N1 | GDAL_NODATA (42113) | ASCII |
| N2 | its text | spaces and tabs removed; empty means no marker |
| N3 | the number | `std::from_chars` grammar: optional `-`, a decimal number, or inf / infinity / nan in any case |
| N4 | its float value | below float32's rounding midpoint (2^128 - 2^103; values past FLT_MAX clamp to it) and not rounding a non-zero value to zero |
