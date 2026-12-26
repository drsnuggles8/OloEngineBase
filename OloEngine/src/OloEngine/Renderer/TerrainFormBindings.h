#pragma once

#include "OloEngine/Renderer/RHI/RHITypes.h"

namespace OloEngine
{
    // The textures of a terrain's form for one draw (issue #2173, Terrain/TerrainForm.h).
    // Each may be null; TerrainUBO::ReliefParams and OpenGround carry the matching flags,
    // so a shader never samples a slot without its texture.
    struct TerrainFormBindings
    {
        RHI::ResourceHandle Relief{};       // TEX_NORMAL: added slope along x and z
        RHI::ResourceHandle Shares{};       // TEX_SPECULAR: rock, scree, open sky
        RHI::ResourceHandle Cover{};        // TEX_ROUGHNESS: dry turf, heath, stones, tracks
        RHI::ResourceHandle GroundDetail{}; // TEX_METALLIC: the tile of open ground
    };
} // namespace OloEngine
