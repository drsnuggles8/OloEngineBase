#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Terrain/TerrainShadowLod.h"
#include "OloEngine/Terrain/TerrainVertex.h"

#include <glm/glm.hpp>
#include <array>
#include <span>

namespace OloEngine
{
    class TerrainData;

    // The fixed mesh of one mountain tile around the playable square (issue #2173).
    //
    // A regular grid spends the same triangles on a valley floor as on a crest, and
    // the crests are the only thing a skyline shows. This mesh halves right triangles
    // only where the ground leaves them by more than the tile's distance hides, and
    // counts ground that stands ABOVE a triangle about three times as much as a
    // hollow below it.
    //
    // Two tiles agree along the edge they share without knowing each other: each
    // places a vertex on every fourth of its 64ths at least, and one that goes finer
    // puts the extra vertices on the straight line between those. The edge towards
    // the playable square carries every post of that square's own rim.
    struct TerrainHorizonMesh
    {
        // Edge steps both sides of a shared border always have.
        static constexpr u32 kBorderSegments = 64;
        // What a hollow counts for, against a summit's 1.
        static constexpr f32 kHollowWeight = 0.35f;
        static constexpr f32 kMinimumErrorMetres = 6.0f;
        // Tolerated height error per metre of distance: three pixels at 1080p in a
        // 45 degree view. It is what fits the slice valley's 48 tiles into the
        // triangles of the even grid they replaced.
        static constexpr f32 kErrorPerMetre = 0.0024f;
        // How much coarser each shadow level may be than the one before.
        static constexpr f32 kShadowErrorFactor = 3.0f;

        TArray<TerrainVertex> Vertices;
        TArray<u32> Indices;
        // Shadow levels 1 .. TerrainShadowLod::kLevelCount - 1, over the same vertices.
        TArray<u32> ShadowIndices;
        std::array<u32, TerrainShadowLod::kLevelCount - 1> ShadowIndexCounts{};

        // The error allowed for a tile, by the nearest a camera over the playable
        // square can come to it.
        [[nodiscard]] static f32 AllowedErrorMetres(glm::ivec2 tile, f32 extent);

        // `data` holds 64 * 2^n + 1 posts a side. `rimMetres` are the playable square's
        // heights along the shared edge, west to east or north to south, or empty.
        // Empty when the resolution does not fit.
        [[nodiscard]] static TerrainHorizonMesh Build(const TerrainData& data, glm::vec2 extent, f32 heightScale,
                                                      glm::ivec2 tile, std::span<const f32> rimMetres, f32 allowedErrorMetres);
    };
} // namespace OloEngine
