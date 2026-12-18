#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Containers/Array.h"

#include <string_view>

namespace OloEngine::UIIconAtlas
{
    constexpr u32 Tile = 64;
    constexpr u32 Width = 4 * Tile;
    [[nodiscard]] int Find(std::string_view name);
    [[nodiscard]] TArray<u32> Rasterize();
} // namespace OloEngine::UIIconAtlas
