#pragma once

#include "OloEngine/Core/Base.h"

#include <algorithm>

// Anisotropic filtering of material textures (issue #2168).
//
// WHAT TAKES IT: the 2D maps a mesh material carries (MaterialMap below), read by the forward,
// prepass, G-Buffer and virtual-geometry programs with screen-space derivatives, when the texture
// has a mip chain. RendererSettings::MaterialAnisotropy holds the degree and the quality tier
// writes it.
//
// WHAT DOES NOT, and keeps the sampler it had: a map with a single level (there is no smaller
// level to blur into), lookup tables, depth, UI, fonts, impostor atlases, the environment cubes,
// and the ray and path tracing paths, which fetch at an explicit level and have no footprint to
// stretch. Terrain layer arrays set their own degree (TerrainMaterial::kLayerAnisotropy).
namespace OloEngine
{
    inline constexpr u32 kMaterialAnisotropyMin = 1; // isotropic
    inline constexpr u32 kMaterialAnisotropyMax = 16;
    inline constexpr u32 kMaterialAnisotropyDefault = 8;

    [[nodiscard]] constexpr u32 SanitizeMaterialAnisotropy(u32 degree) noexcept
    {
        return std::clamp(degree, kMaterialAnisotropyMin, kMaterialAnisotropyMax);
    }

    // One bit per material-local 2D map, for PODMaterialData::mippedMaps.
    enum MaterialMap : u32
    {
        MaterialMapAlbedo = 1u << 0,
        MaterialMapMetallicRoughness = 1u << 1,
        MaterialMapNormal = 1u << 2,
        MaterialMapOcclusion = 1u << 3,
        MaterialMapEmissive = 1u << 4,
        MaterialMapThickness = 1u << 5,
    };
} // namespace OloEngine
