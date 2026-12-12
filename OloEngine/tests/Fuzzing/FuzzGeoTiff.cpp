// =============================================================================
// FuzzGeoTiff.cpp
//
// libFuzzer harness for the engine's GeoTIFF reader (Terrain/Import/GeoTiff.h,
// issue #1732). Elevation tiles come from outside the project (a download, a
// modder's file), so every IFD offset, count, tile size and GeoKey is
// attacker-controlled: the reader must refuse, never read out of bounds. A
// raster it accepts is then cropped and resampled, so the importer's bounds
// checks see the fuzzed georeferencing too.
//
// The reader caps a raster at 2^28 samples (1 GiB of floats) before it
// allocates; the harness lowers that ceiling to 4 M samples so each
// iteration stays fast.
// =============================================================================

#include "OloEnginePCH.h"
#include "OloEngine/Terrain/Import/ElevationImport.h"
#include "OloEngine/Terrain/Import/GeoTiff.h"
#include "OloEngine/Terrain/TerrainData.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <sstream>
#include <string>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    if (size == 0 || size > static_cast<size_t>(1 << 26))
        return 0;

    // The recipe travels with the elevation data. Exercise its bounded
    // grid and local filenames without opening any referenced asset.
    if (data[0] == '{' && size <= 65536)
    {
        std::istringstream input(std::string(reinterpret_cast<const char*>(data), size));
        if (const auto recipe = OloEngine::TerrainRecipe::Parse(input, {}))
        {
            if (recipe->Radius < 0 || recipe->Radius > 4 || (recipe->Radius == 0) != recipe->HorizonDirectory.empty() ||
                recipe->Heightmap.has_parent_path() ||
                recipe->HorizonDirectory.has_parent_path())
                __builtin_trap();
        }
        return 0;
    }

    OloEngine::GeoRaster raster;
    OloEngine::FString error;
    // A 4 M-sample budget, checked from the header before the reader
    // allocates, keeps each iteration small.
    if (!OloEngine::ReadGeoTiff(std::span<const u8>(data, size), raster, error, u64{ 1 } << 22))
        return 0;
    if (static_cast<sizet>(raster.Samples.Num()) != static_cast<sizet>(raster.Width) * raster.Height)
        __builtin_trap(); // accepted, but the sample count disagrees with the header

    // A small box at the raster's centre: in range for any sane file, and an
    // exercise of the refusal paths for an insane one.
    OloEngine::ElevationImportSettings settings;
    settings.CentreLatDeg = raster.OriginLatDeg - 0.5 * (raster.Height - 1) * raster.PixelLatDeg;
    settings.CentreLonDeg = raster.OriginLonDeg + 0.5 * (raster.Width - 1) * raster.PixelLonDeg;
    settings.ExtentEastMetres = 50.0;
    settings.ExtentNorthMetres = 50.0;
    settings.Resolution = 8;
    OloEngine::ImportedElevation imported;
    (void)OloEngine::ImportElevation(raster, settings, imported, error);
    return 0;
}
