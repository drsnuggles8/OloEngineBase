#pragma once

#include "OloEngine/Core/Base.h"

#include <algorithm>
#include <cmath>
#include <span>

namespace OloEngine
{
    // Bilinear sampling on the CPU. Input coordinates are clamped to the field.
    [[nodiscard]] inline f32 SampleTerrainHeight(std::span<const f32> heights, u32 resolution, f32 normalizedX, f32 normalizedZ)
    {
        if (resolution == 0 || heights.size() != static_cast<sizet>(resolution) * resolution ||
            !std::isfinite(normalizedX) || !std::isfinite(normalizedZ))
            return 0.0f;

        const f32 fx = std::clamp(normalizedX, 0.0f, 1.0f) * static_cast<f32>(resolution - 1);
        const f32 fz = std::clamp(normalizedZ, 0.0f, 1.0f) * static_cast<f32>(resolution - 1);
        const auto x0 = static_cast<u32>(fx);
        const auto z0 = static_cast<u32>(fz);
        const u32 x1 = std::min(x0 + 1, resolution - 1);
        const u32 z1 = std::min(z0 + 1, resolution - 1);
        const f32 fracX = fx - static_cast<f32>(x0);
        const f32 fracZ = fz - static_cast<f32>(z0);

        const f32 h00 = heights[static_cast<sizet>(z0) * resolution + x0];
        const f32 h10 = heights[static_cast<sizet>(z0) * resolution + x1];
        const f32 h01 = heights[static_cast<sizet>(z1) * resolution + x0];
        const f32 h11 = heights[static_cast<sizet>(z1) * resolution + x1];
        const f32 h0 = h00 + fracX * (h10 - h00);
        const f32 h1 = h01 + fracX * (h11 - h01);
        return h0 + fracZ * (h1 - h0);
    }

    // The height the renderer draws inside a cell at its finest level, from the cell's four
    // corners: two flat triangles that meet on the diagonal from (x, z + 1) to (x + 1, z), the
    // corner order of TerrainGPUQuadtree::PatchIndices. SampleTerrainHeight bends through the
    // same corners, and in the middle the two are (h10 + h01 - h00 - h11) / 4 apart. Whatever
    // has to stand on the ground in the picture takes this one.
    // It holds where a drawn quad is one cell: a field of 64 * 2^n cells a side.
    [[nodiscard]] inline f32 DrawnTerrainCellHeight(f32 h00, f32 h10, f32 h01, f32 h11, f32 fracX, f32 fracZ)
    {
        if (fracX + fracZ <= 1.0f)
            return h00 + fracX * (h10 - h00) + fracZ * (h01 - h00);
        return h11 + (1.0f - fracX) * (h01 - h11) + (1.0f - fracZ) * (h10 - h11);
    }
} // namespace OloEngine
