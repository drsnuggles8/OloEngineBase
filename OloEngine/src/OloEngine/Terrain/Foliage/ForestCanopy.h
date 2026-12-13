#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Terrain/Foliage/Forest.h"
#include "OloEngine/Terrain/Foliage/FoliageLayer.h"

#include <glm/glm.hpp>
#include <span>
#include <unordered_map>

namespace OloEngine
{
    class TerrainData;
    class TerrainTile;
    struct FoliageInstanceRecord;

    // Premultiplied linear colour and fractional cover, filtered together.
    // The centre comes from the actual surviving trees. Beyond the playable
    // area there are no individual instances or culling slots.
    struct ForestImage
    {
        u32 Size = 0;
        TArray<u8> Pixels;

        [[nodiscard]] static ForestImage FromTrees(u32 size, glm::vec2 extent,
                                                   const TArray<FoliageLayer>& layers,
                                                   const TArray<FoliageInstanceRecord>& trees,
                                                   std::span<const ForestCorridor> clearings);
        [[nodiscard]] static ForestImage FromHabitat(u32 size, const TerrainData& tile,
                                                     glm::vec2 origin, glm::vec3 dimensions,
                                                     const TArray<FoliageLayer>& layers,
                                                     const ForestMask& mask,
                                                     std::span<const ForestCorridor> clearings);
    };

    class ForestCanopy
    {
      public:
        void Update(u64 generation, const TerrainData& terrain, glm::vec3 dimensions,
                    const TArray<FoliageLayer>& layers, const TArray<FoliageInstanceRecord>& trees,
                    const TArray<Ref<TerrainTile>>& tiles);
        [[nodiscard]] Ref<Texture2D> Find(const TerrainData* tile) const;
        [[nodiscard]] glm::vec4 Parameters(bool horizon) const
        {
            return { -1.0f, m_Start, m_End, horizon ? 1.0f : 0.0f };
        }

      private:
        std::unordered_map<const TerrainData*, Ref<Texture2D>> m_Maps;
        TArray<FoliageLayer> m_Layers;
        glm::vec3 m_Dimensions{};
        u64 m_Generation = 0;
        u64 m_HeightRevision = 0;
        u32 m_RetryIn = 0;
        bool m_ClearsHorizon = false;
        f32 m_Start = 0.0f;
        f32 m_End = 0.0f;
    };
} // namespace OloEngine
