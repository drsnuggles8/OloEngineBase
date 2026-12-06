#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"
#include "OloEngine/Core/Base.h"

#include <filesystem>
#include <optional>
#include <span>

namespace OloEngine
{
    // A single-band, north-up geographic (lat/lon) raster: what a digital
    // elevation model such as Copernicus DEM GLO-30 ships as.
    //
    // Row 0 is the NORTHERN edge and column 0 the WESTERN edge. The origin
    // names the CENTRE of pixel (0, 0) whatever the file's raster type: a
    // PixelIsArea file's tiepoint is the pixel's corner and the reader moves
    // it by half a pixel, so a sample's position is always
    // (OriginLonDeg + col * PixelLonDeg, OriginLatDeg - row * PixelLatDeg).
    struct GeoRaster
    {
        u32 Width = 0;
        u32 Height = 0;
        TArray<f32> Samples; // Row-major, Width * Height
        f64 OriginLonDeg = 0.0;
        f64 OriginLatDeg = 0.0;
        f64 PixelLonDeg = 0.0; // Positive: degrees of longitude per column
        f64 PixelLatDeg = 0.0; // Positive: degrees of latitude per row
        std::optional<f32> NoData;

        [[nodiscard]] f32 At(u32 col, u32 row) const
        {
            return Samples[static_cast<sizet>(row) * Width + col];
        }
        // Fractional pixel coordinates of a geographic position.
        [[nodiscard]] f64 ColumnOf(f64 lonDeg) const
        {
            return (lonDeg - OriginLonDeg) / PixelLonDeg;
        }
        [[nodiscard]] f64 RowOf(f64 latDeg) const
        {
            return (OriginLatDeg - latDeg) / PixelLatDeg;
        }
    };

    // Reads the GeoTIFF subset elevation tiles use: classic (not Big) TIFF in
    // either byte order, strips or tiles, no compression or DEFLATE, predictor
    // none / horizontal / floating point, one band of Float32, Int16 or
    // UInt16 samples, georeferenced by a model tiepoint and pixel scale in a
    // geographic (lat/lon degrees) model. Anything else is refused with the
    // reason in `outError`; nothing is guessed. The overviews a cloud-optimised
    // GeoTIFF carries after the first image are ignored. Every value taken
    // from the file, and its rule, is listed in
    // docs/guides/geotiff-reader-inventory.md.
    //
    // Both overloads leave `outRaster` empty (a default GeoRaster) when they
    // return false, and set `outError`.
    [[nodiscard]] bool ReadGeoTiff(const std::filesystem::path& path, GeoRaster& outRaster, FString& outError);
    // The most samples a raster may hold (16 k x 16 k). `maxSamples` lowers it
    // for a caller with a tighter budget (the fuzzer); it is checked from the
    // header, before anything is allocated.
    inline constexpr u64 GeoTiffMaxSamples = u64{ 1 } << 28;
    [[nodiscard]] bool ReadGeoTiff(std::span<const u8> bytes, GeoRaster& outRaster, FString& outError,
                                   u64 maxSamples = GeoTiffMaxSamples);

    // Writes an uncompressed little-endian Float32 PixelIsPoint GeoTIFF in
    // WGS 84 (EPSG:4326) that ReadGeoTiff reads back sample for sample.
    [[nodiscard]] bool WriteGeoTiff(const std::filesystem::path& path, const GeoRaster& raster, FString& outError);
} // namespace OloEngine
