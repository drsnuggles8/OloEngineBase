#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Containers/Array.h"

#include <string_view>

namespace OloEngine::UIIconAtlas
{
    constexpr u32 Tile = 64;
    // Tiles each way; Renderer2D_UI.glsl divides by the same number (ATLAS_COLUMNS).
    constexpr u32 Columns = 8;
    constexpr u32 Width = Columns * Tile;
    [[nodiscard]] int Find(std::string_view name);
    [[nodiscard]] TArray<u32> Rasterize();
} // namespace OloEngine::UIIconAtlas
