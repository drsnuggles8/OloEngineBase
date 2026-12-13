#pragma once

#include "Kestrel/Weather/KestrelMicroclimate.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Scene/ComponentReflection.h"
#include "OloEngine/Snow/SnowGrid.h"

namespace Kestrel
{
    namespace Snow
    {
        // EXP-06 proposals. The finest address is stable even while a tile
        // still owns one column. Split only where operations need detail.
        inline constexpr i32 kTiles = 64;
        inline constexpr i32 kResolution = kTiles * OloEngine::Snowpack::Grid::kSide;
        inline constexpr i32 kOperationalTiles = 384;
        inline constexpr i32 kMaxWear = 1000;

        struct Field
        {
            OloEngine::Snowpack::Grid Grid{ kTiles };
            OloEngine::TArray<i32> Splits;
            OloEngine::TArray<i32> Wear = OloEngine::TArray<i32>(kTiles * kTiles, 0);

            // Derived from the weather block. Reconstructed on first use
            // after loading. Neither these caches nor UI invalidation is state.
            OloEngine::TArray<Weather::TerrainClimate> Terrain;
            OloEngine::TArray<i32> Lee;
            OloEngine::TArray<i32> Wind;
            u64 Revision = 1;

            bool Refine(i32 tile);
        };
    } // namespace Snow

    struct KestrelSnowpackComponent
    {
        OLO_SERIALIZE(Skip)
        Snow::Field Mountain;
    };
} // namespace Kestrel
