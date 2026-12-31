#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Terrain/Foliage/FoliageInstanceRegistry.h"
#include "OloEngine/Terrain/Foliage/FoliageKinds.h"
#include "OloEngine/Terrain/Foliage/FoliageLayer.h"
#include "OloEngine/Terrain/Foliage/FoliagePlacement.h"
#include "OloEngine/Terrain/Foliage/FoliageTreeTable.h"

#include <glm/glm.hpp>
#include <optional>
#include <span>

namespace OloEngine
{
    // What a construction edit does to a forest that is already there (issue #2092): a trail cut,
    // or taken back. Only the chunks it touches are generated again; every other plant keeps
    // its record, its row and its place.
    //
    // The result is the forest a whole rebuild would place, plant for plant and row for row.
    // Only the id of a tree that comes back is new, in both. Prepare changes nothing and says no when the
    // edit is not local after all; the caller then rebuilds.
    class FFoliageClearingEdit
    {
      public:
        struct FInput
        {
            // The expanded list the forest was generated from, and its terrain.
            const TArray<FoliageLayer>& Layers;
            const TArray<f32>& Heights;
            u32 Resolution = 0;
            glm::vec2 Extent{};
            f32 HeightScale = 0.0f;
            // The masks before the edit need only what is built (FoliagePlacement::CompareClearings).
            const FoliagePlacement::MaskSnapshot& Before;
            const FoliagePlacement::MaskSnapshot& After;
            const FoliageKinds::ForestEdge& Edge;
            const FFoliageTreeTable& Table;
            const FoliageInstanceRegistry& Registry;
            // Squares of the change map around it whose trees the caller wants in GetTrees, for the
            // canopy; below 0 for none.
            i32 TreesAround = -1;
            // Optional terrain-local XZ rectangle (minX, minZ, maxX, maxZ) in metres for a local
            // height/splatmap edit. Surviving plants in touched chunks are also checked for moved rows.
            std::optional<glm::vec4> ExtraChangedRegion;
            // Previous heightfield (when ExtraChangedRegion is set), used to detect whether grading
            // changed natural tree presence for a layer with ForestEdgeWidth > 0 (requiring a full
            // rebuild to refresh the ForestEdge field).
            const TArray<f32>* OldHeights = nullptr;
            // True when the terrain splatmap revision changed in this update (so Before's absent
            // splatmap planes cannot be assumed identical to After's planes).
            bool SplatmapChanged = false;
        };
        // Past this share of the plants a rebuild is as cheap, and it runs on a worker.
        static constexpr u32 kMostOfPlants = 4; // a quarter

        [[nodiscard]] static std::optional<FFoliageClearingEdit> Prepare(const FInput& input);

        // `profiles` holds each layer's current bounds. Afterwards GetChunks is what the GPU table
        // has to be told.
        void Apply(const TArray<FoliageLayer>& layers, std::span<const FoliageBoundsProfile> profiles, FFoliageTreeTable& table,
                   FoliageInstanceRegistry& registry);

        [[nodiscard]] const FoliagePlacement::ClearingChange& GetChange() const
        {
            return m_Change;
        }
        [[nodiscard]] const TArray<TArray<FoliagePlacement::Placement>>& GetTrees() const
        {
            return m_Trees;
        }
        [[nodiscard]] const TArray<u32>& GetChunks() const
        {
            return m_Chunks;
        }
        // Per layer: plants more or fewer.
        [[nodiscard]] const TArray<i32>& GetGrowth() const
        {
            return m_Growth;
        }
        [[nodiscard]] u32 GetRemoved() const
        {
            return m_Removed;
        }
        [[nodiscard]] u32 GetAdded() const
        {
            return m_Added;
        }
        [[nodiscard]] u32 GetUpdated() const
        {
            return m_Updated;
        }
        [[nodiscard]] bool GetTileBoundsExpanded() const
        {
            return m_TileBoundsExpanded;
        }

      private:
        explicit FFoliageClearingEdit(glm::vec2 extent) : m_Change(extent) {}

        // A chunk with other plants than before. A plant is named by its cell in the chunk.
        struct FChunkEdit
        {
            u32 Chunk = 0;
            u32 Layer = 0;
            u64 Before = 0;
            u64 After = 0;
            u64 Updated = 0;
            u32 FirstAdded = 0;   // in m_AddedPlants, in the order of their cells
            u32 FirstUpdated = 0; // in m_UpdatedPlants, in the order of their cells
        };
        FoliagePlacement::ClearingChange m_Change;
        TArray<TArray<FoliagePlacement::Placement>> m_Trees;
        TArray<u32> m_Chunks;
        TArray<i32> m_Growth;
        TArray<FChunkEdit> m_Edits;
        TArray<FoliagePlacement::Placement> m_AddedPlants;
        TArray<FoliagePlacement::Placement> m_UpdatedPlants;
        u32 m_Removed = 0;
        u32 m_Added = 0;
        u32 m_Updated = 0;
        bool m_TileBoundsExpanded = false;
    };
} // namespace OloEngine
