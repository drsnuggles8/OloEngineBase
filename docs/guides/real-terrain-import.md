# Real terrain import: elevation data into a terrain

Issue [#1732](https://github.com/drsnuggles8/OloEngineBase/issues/1732). The engine turns a
digital elevation model (DEM) GeoTIFF, such as a Copernicus DEM GLO-30 tile, into a terrain height
field at true scale: metres across, metres up. KESTREL's slice mountain is the first user
([its provenance record](../../OloEditor/KestrelProject/Assets/Terrain/SliceValley/README.md)).

## The pipeline

| step | where | what |
|---|---|---|
| read | `Terrain/Import/GeoTiff.h` | `ReadGeoTiff`: one band of Float32 / Int16 / UInt16, strips or tiles, none or DEFLATE, predictor 1-3, either byte order, georeferenced in EPSG:4326 |
| crop + reproject + resample | `Terrain/Import/ElevationImport.h` | `ImportElevation`: a box (centre + metric extents, or `ElevationImportSettings::FromLatLonBox`) into an N x N grid of heights in metres |
| scale | same | `NormaliseElevation`: heights to [0, 1] over a stated `[base, base + HeightScale]` |
| write | same | `WriteHeightmapPng16`: the 16-bit grey PNG `TerrainData::DecodeHeightmapFile` reads |

A scene can set `HeightmapPath` to the PNG or to a [multi-crop recipe](terrain-at-scale.md).
`WorldSizeX` and
`WorldSizeZ` are the box's extents, `HeightScale` is the range, and the entity's Y is the base
elevation's place in the world (KESTREL puts Y = 0 at the base). See
[procedural-terrain.md](procedural-terrain.md#terrain-from-files) for the rest of a file-built
terrain.

For Slice Valley, `tools/kestrel-terrain/build_terrain.py` also writes the terrain entity's
`KestrelGeoReferenceComponent` from the recipe. A scene loads the same fields from loose YAML
or a cooked scene. Latitude, longitude and the compass frame come from the import settings.
`WorldYToAltitude` adds the recipe's base elevation to the height above the terrain entity's
origin, and `AltitudeToWorldY` reverses the conversion. The clock uses that compass for the
sun and moon. Weather samples take world positions and convert cloud-deck altitudes with the
same reference.

**Projection.** Each terrain node is a point on the local tangent plane touching the WGS 84
ellipsoid at the box centre, east along +X and north along -Z (row 0 of the height map is the
northern edge). The point is mapped back to latitude / longitude exactly (plane to ECEF to
geodetic), so horizontal positions are right to millimetres. Heights are the DEM's own (GLO-30:
metres above the EGM2008 geoid). The ellipsoid's fall below the plane, d^2 / 2R (about 2 m at 5 km,
8 m at 10 km), is omitted for gameplay. Horizon imports set `ApplyCurvature` to include the
ellipsoid's signed offset along the tangent normal. Keep a flat box under a few tens of kilometres,
the importer refuses anything over 200 km.

**Resampling.** Catmull-Rom by default: it passes through every source post and is C1 between
them, so upsampling GLO-30's 30 m posts to a 10 m grid leaves no facets. Bilinear is available.
Neither pads, clamps or fills: a box that leaves the raster (plus the filter's reach of one or two
posts), a no-data or non-finite post under it, or a height outside the stated range is an error
that names the place.

**What it does not do.** Projected (UTM) DEMs, other datums, BigTIFF, LZW and multi-band files are
refused with the reason. Samples are read as metres: a file that declares a vertical unit other
than metres, a vertical CRS not known to be in metres (EGM2008, EGM96, mean sea level and NAVD88 in
metres are; NAVD88 in US survey feet is not), or a vertical mapping (`ScaleZ`, tiepoint Z) is
refused, not converted. A file with no vertical keys, as GLO-30's, is read as metres.
`MosaicEast` joins adjacent grids with the same post spacing and latitude rows before
interpolation. It rejects gaps, overlaps and misaligned posts. A box across the antimeridian needs a raster that runs
continuously past 180° (a merged raster such as 179.9 to 180.1; no single 1° GLO-30 tile crosses
it, and a global raster's -180 / 180 seam is not wrapped). `FromLatLonBox` reads east < west as
such a box when it is narrower than 180°. It adds no detail finer than the source; erosion, noise
and the sculpt brushes are later authoring steps.

**Cropping.** `CropWindowForBox` gives the whole posts a box samples (exactly: its extremes lie at
the outline's corners and edge midpoints) plus a margin for the filter's reach, and `CropRaster`
copies them; `WriteGeoTiff` writes the result. A game commits that crop as its source data.

**Tools.** `tools/kestrel-terrain/` is KESTREL's reproducible pipeline: it fetches and
SHA-256-checks a tile, then runs the engine through `OloEngine-Tests` to crop it and import the crop
([README](../../tools/kestrel-terrain/README.md)). It reads no GeoTIFF itself: one reader, the
engine's, decides what a file means. What that reader takes from a file, and the rule for each
value, is listed in [geotiff-reader-inventory.md](geotiff-reader-inventory.md).

## The Copernicus DEM GLO-30 licence

Checked on 2026-12-05 against the licence's official text,
**"Licence for Copernicus DEM instance COP-DEM-GLO-30-F Global 30m Full, Free & Open"**
(*Licence for the use of the Copernicus WorldDEM-30*), published by the Copernicus Data Space
Ecosystem at
<https://documentation.dataspace.copernicus.eu/APIs/SentinelHub/Data/DEM/resources/license/License-COPDEM-30.pdf>.
The AWS Open Data mirror (`s3://copernicus-dem-30m`) names the same licence. The PDF is dated
2020-10-29.

**What it permits.** Shipping derived heights in a commercially sold game is allowed. Modification
and redistribution are granted outright, worldwide and free of charge, and no clause restricts
commercial use:

> **Article 4. Right of Use.** The Licensor grants to the User the following non-exclusive rights
> of use regarding the Copernicus WorldDEM-30: (a) reproduction; (b) distribution;
> (c) communication to the General Public; (d) adaptation, modification and combination with other
> data and information.

> **Article 3. Scope.** [...] The rights granted under this Licence are worldwide and without
> limitation in time.

> **Article 5. Financial Conditions.** The use rights granted under this licence are free of charge
> to the User.

"General Public" is defined as "any natural or legal person". The IPR stays with the provider
(Article 9), and a breach of the obligations lets the Licensor terminate the licence (the second
Article 9).

**What it requires** (Article 6), quoted verbatim:

> (a) When communicating to the General Public or distributing the Copernicus WorldDEM-30, the
> User shall inform the General Public of the source by using the following notice:
>
> © DLR e.V. 2010-2014 and © Airbus Defence and Space GmbH 2014-2018 provided under COPERNICUS by the European Union and ESA; all rights reserved.

> (b) Where the Copernicus WorldDEM-30 data have been adapted or modified, the User shall provide
> the following notice:
>
> "produced using Copernicus WorldDEM-30 © DLR e.V. 2010-2014 and © Airbus Defence and Space GmbH 2014-2018 provided under COPERNICUS by the European Union and ESA; all rights reserved".

> (c) Users exercising the right of distribution or communication to the General Public of the
> Copernicus WorldDEM-30, modified or not, must ensure that the Subsequent Users understand that
> neither the Licensor nor any other legal entities in charge of the Copernicus programme or the
> delivery of Copernicus data and information under the Copernicus programme may be held liable
> with regard to any aspect of the Copernicus WorldDEM-30. The following sentence or its
> translation in any language shall be added by such Users in a licence or any legal warning or
> notice covering their distribution or communication to the General Public of the Copernicus
> WorldDEM-30:
>
> "The organisations in charge of the Copernicus programme by law or by delegation do not incur any liability for any use of the Copernicus WorldDEM-30".

> (d) User shall make sure not to convey the impression to the General Public that the user's
> activities are officially endorsed by the Provider, the Licensor or any other legal entities in
> charge of the Copernicus programme or the delivery of Copernicus data and information under the
> Copernicus programme.

> (e) Where the user grants to any Subsequent User the rights to distribute or communicate to the
> General Public the Copernicus WorldDEM-30, modified or not, he shall ensure that its Subsequent
> Users are bound by the above obligations.

**What a game that ships GLO-30 heights owes**, from the above:

1. The **6(b) notice** wherever it distributes the adapted data (an imported terrain is adapted
   data), and the 6(a) notice with any unmodified crop it ships. The licence does not say where
   the notice must appear; how a game shows it (a credits screen, a notice file in the package) is
   the game's choice.
2. The **6(c) disclaimer** in the licence, legal warning or notice that covers the distribution.
   Credits qualify only when they serve as that legal notice; KESTREL keeps it in the packaged
   `NOTICE.txt`, separate from its planned credits screen.
3. **No implied endorsement** (6(d)): no Copernicus, ESA or Airbus logos, and the Copernicus
   trademark only under its own trademark licence (Article 9).
4. If its modding terms or EULA let players redistribute the terrain or communicate it to the
   general public (for example by sharing maps built on it), the game's distributor must make
   sure those players are bound by 6(a)-(d), for example by stating the obligations in those
   terms (6(e)).

KESTREL meets 6(b) and 6(c) with the
[NOTICE.txt](../../OloEditor/KestrelProject/Assets/Terrain/SliceValley/NOTICE.txt) that ships in
the package beside the data. It also plans to show both on its credits screen (#1846 / #1759):
`OloEditor/KestrelProject/Assets/Credits/Credits.yaml` holds that screen's data.
`KestrelSliceTerrain.CreditsCarryTheLicenceNoticeVerbatim` checks `Credits.yaml` and `NOTICE.txt`
against this guide.
