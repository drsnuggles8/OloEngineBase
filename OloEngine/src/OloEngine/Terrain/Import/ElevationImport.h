#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Terrain/Import/GeoTiff.h"

#include <glm/glm.hpp>

#include <filesystem>

namespace OloEngine
{
    // ── Real-world elevation into a terrain height field ──
    //
    // A digital elevation model (DEM) is a lat/lon raster of heights in
    // metres. A terrain is a square grid of heights over a flat, metric
    // rectangle. The import between them:
    //
    //   1. crop: the box is a centre and an east/north extent in metres (or a
    //      lat/lon box, ElevationImportSettings::FromLatLonBox);
    //   2. reproject: every terrain node is a point on the LOCAL TANGENT PLANE
    //      touching the WGS 84 ellipsoid at the box centre, east along +X and
    //      north along -Z, mapped back to latitude / longitude exactly (plane
    //      point to ECEF, ECEF to geodetic);
    //   3. resample: the DEM is interpolated at that latitude / longitude,
    //      Catmull-Rom by default, which passes through every source post and
    //      is smooth between them, so upsampling a 30 m DEM to a 10 m grid
    //      does not leave facets on the slopes.
    //
    // Heights stay what the DEM says (for GLO-30: metres above the EGM2008
    // geoid). The game world is flat: the ellipsoid falls away below the
    // tangent plane by d^2 / 2R, about 2 m at the edge of a 10 km box and 4 m
    // at its corners. Only a visual horizon opts into that drop. Gameplay
    // elevations and the georeference stay in the DEM's vertical datum.
    //
    // Grid layout matches TerrainData: row-major, row 0 is the z = 0 edge
    // (NORTH), column 0 the x = 0 edge (WEST), and node (i, j) lies at
    // (i / (N - 1) * ExtentEast, j / (N - 1) * ExtentNorth) from the
    // north-west corner.

    enum class ElevationResampleFilter : u8
    {
        Bilinear,
        CatmullRom,
    };

    struct ElevationImportSettings
    {
        f64 CentreLatDeg = 0.0;
        f64 CentreLonDeg = 0.0;
        f64 ExtentEastMetres = 0.0;  // terrain X: TerrainComponent::m_WorldSizeX
        f64 ExtentNorthMetres = 0.0; // terrain Z: TerrainComponent::m_WorldSizeZ
        u32 Resolution = 0;          // nodes per side, at least 2
        ElevationResampleFilter Filter = ElevationResampleFilter::CatmullRom;
        bool ApplyCurvature = false;

        // The box whose centre lines run between the given parallels and
        // meridians, exactly as ImportElevation samples it: centre on the mid
        // meridian, at the latitude that puts both parallels equally far on
        // its tangent plane (a hair off the mid latitude), extents the plane
        // distances along the centre lines to the requested edges. The box
        // runs EAST from westDeg to eastDeg, so eastDeg < westDeg is a box
        // across the antimeridian (179.9 .. -179.9 is 0.2 degrees wide). A box
        // wider than 180 degrees, or with a latitude past a pole, gets NaN
        // extents, which ImportElevation refuses.
        [[nodiscard]] static ElevationImportSettings FromLatLonBox(f64 southDeg, f64 westDeg, f64 northDeg, f64 eastDeg,
                                                                   u32 resolution);
    };

    struct ImportedElevation
    {
        u32 Resolution = 0;
        TArray<f32> HeightsMetres; // Resolution * Resolution, row 0 north
        f32 MinMetres = 0.0f;
        f32 MaxMetres = 0.0f;
        ElevationImportSettings Settings;
    };

    // Crops, reprojects and resamples `dem` into `out`. Fails, saying why, if
    // the box (plus the filter's support of one post for bilinear, two for
    // Catmull-Rom) leaves the raster, if a sample it reads is no-data or not
    // finite, or if the settings are not usable. Never pads, clamps or fills.
    [[nodiscard]] bool ImportElevation(const GeoRaster& dem, const ElevationImportSettings& settings,
                                       ImportedElevation& out, FString& outError);

    // Heights in [0, 1] for a TerrainComponent whose height range covers the
    // source elevations [baseMetres, baseMetres + heightScaleMetres]: a
    // sample's source elevation is baseMetres + normalised * heightScale, and
    // its world height is entity Y + normalised * heightScale (so an entity at
    // Y = baseMetres puts elevations at their own height). Fails, naming the
    // offending range, if any height falls outside it; a range that clips the
    // summit is a recipe error, not something to clamp quietly.
    [[nodiscard]] bool NormaliseElevation(const ImportedElevation& elevation, f32 baseMetres, f32 heightScaleMetres,
                                          TArray<f32>& outNormalised, FString& outError);

    // A square 16-bit grey PNG that TerrainData::DecodeHeightmapFile reads back
    // to within 1 / 65535 of each normalised height: row 0 written first.
    [[nodiscard]] bool WriteHeightmapPng16(const std::filesystem::path& path, u32 resolution,
                                           const TArray<f32>& normalised, FString& outError);

    // A window of whole DEM posts: rows and columns of a GeoRaster.
    struct PostWindow
    {
        u32 Row = 0;
        u32 Column = 0;
        u32 Rows = 0;
        u32 Columns = 0;
    };

    // The smallest window of whole posts that holds every position
    // ImportElevation can sample for `settings` (at any resolution), widened by
    // `marginPosts` on every side for the filter's reach (bilinear reads one
    // post past a position, Catmull-Rom two). The bound is exact, not an
    // estimate: see the comment in the definition. Fails if the window leaves
    // the raster or the settings are not a usable box.
    [[nodiscard]] bool CropWindowForBox(const GeoRaster& dem, const ElevationImportSettings& settings, u32 marginPosts,
                                        PostWindow& out, FString& outError);

    // The window's posts, copied, not resampled: the origin moves to the
    // window's first post and the no-data marker is kept.
    [[nodiscard]] bool CropRaster(const GeoRaster& dem, const PostWindow& window, GeoRaster& out, FString& outError);

    // Consecutive post grids (e.g. two adjacent GLO-30 tiles). Join before
    // filtering so the interpolation kernel can reach across the meridian.
    [[nodiscard]] bool MosaicEast(const GeoRaster& west, const GeoRaster& east, GeoRaster& out, FString& outError);

    // Extract one square tile, including the last row/column shared with
    // its neighbours. All tiles are sampled on the same tangent plane.
    [[nodiscard]] bool ExtractElevationTile(const ImportedElevation& field, u32 tilesWide, u32 x, u32 z,
                                            ImportedElevation& tile, FString& error);

    // ── WGS 84 local tangent plane, exposed for tests and tools ──
    // East / north metres on the plane touching the ellipsoid at the centre.
    [[nodiscard]] glm::dvec2 GeodeticToTangentPlane(f64 centreLatDeg, f64 centreLonDeg, f64 latDeg, f64 lonDeg);
    // The latitude / longitude (x = lat, y = lon, degrees) under a plane point.
    [[nodiscard]] glm::dvec2 TangentPlaneToGeodetic(f64 centreLatDeg, f64 centreLonDeg, f64 eastMetres, f64 northMetres);
} // namespace OloEngine
