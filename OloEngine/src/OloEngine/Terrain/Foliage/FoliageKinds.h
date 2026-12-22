#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Terrain/Foliage/FoliageLayer.h"
#include "OloEngine/Terrain/Foliage/FoliagePlacement.h"

#include <glm/glm.hpp>
#include <atomic>

// Several kinds of plant in one layer, chosen per plant (issue #2092).
//
// A layer places its plants once. Each plant then gets a kind from a hash of its
// generator cell and from how far it stands from the forest's edge. The renderer
// works on an EXPANDED list: the authored layers in their order, then one layer per
// kind. So a kind has its own meshes, impostor, streaming state and canopy colour
// without any of those systems knowing about kinds, and an authored layer keeps its
// index. Which kind a plant is changes nothing about where it stands.
namespace OloEngine::FoliageKinds
{
    [[nodiscard]] bool HasKinds(const TArray<FoliageLayer>& authored);

    // The renderer's list. A kind's layer is a copy of its parent with the kind's
    // meshes and height, KindOf = the parent's index and PopulationShare = its share.
    // A kind without a mesh, or past kMaxFoliageTreeKinds, is refused with a warning and its
    // share stays with the main kind.
    [[nodiscard]] TArray<FoliageLayer> Expand(const TArray<FoliageLayer>& authored);

    // The generator seed of a layer in an expanded list. A kind shares its parent's,
    // because its plants came from the parent's grid.
    [[nodiscard]] u32 PlacementSeed(const TArray<FoliageLayer>& layers, i32 index);

    // How far a point is inside the forest: metres to the nearest ground where the
    // trees of the measured layers stop, read from the trees themselves on a grid of
    // about one tree per cell. The border of the terrain is not an edge.
    class ForestEdge
    {
      public:
        // `trees` is parallel to `layers`; layers with ForestEdgeWidth > 0 are counted, cleared
        // trees included. So a construction clearing is not an edge: a new cut
        // shows the bare stems of the forest trees behind it, and cutting it changes no
        // other tree.
        [[nodiscard]] static ForestEdge Measure(const TArray<FoliageLayer>& layers,
                                                const TArray<TArray<FoliagePlacement::Placement>>& trees,
                                                glm::vec2 extent);

        [[nodiscard]] bool IsEmpty() const
        {
            return m_Metres.IsEmpty();
        }
        // Metres; kFarInside where the terrain has no edge at all.
        [[nodiscard]] f32 Depth(glm::vec2 point) const;
        // 1 at the edge, 0 from `width` metres inside it on.
        [[nodiscard]] f32 Weight(glm::vec2 point, f32 width) const;

        static constexpr f32 kFarInside = 1.0e6f;

      private:
        TArray<f32> m_Metres; // row-major, m_Size.x by m_Size.y, at cell centres
        glm::ivec2 m_Size{ 0 };
        f32 m_Cell = 0.0f;
    };

    // The kind a plant is: an index into `layer.Kinds`, or -1 for the main kind.
    // `edge` is ForestEdge::Weight at the plant.
    [[nodiscard]] i32 ChooseKind(const FoliageLayer& layer, u32 cellX, u32 cellZ, u32 placementSeed, f32 edge);

    // The first of an authored layer's kinds in an expanded list, or -1.
    [[nodiscard]] i32 FirstKind(const TArray<FoliageLayer>& layers, i32 parent);
    // The layer of an expanded list that a plant of `parent` belongs to. Gives the plant that
    // kind's height. `firstKind` is FirstKind of the parent.
    [[nodiscard]] i32 DealToKind(const TArray<FoliageLayer>& layers, i32 parent, i32 firstKind, const ForestEdge& edge,
                                 FoliagePlacement::Placement& plant);

    // Places every layer of an expanded list and gives each plant to its kind's layer.
    // `out` is parallel to `layers`. Runs the authored layers in parallel; the result
    // does not depend on the thread count. Returns false when `cancelled` was set.
    // `edgeOut` gets the edge the kinds were chosen by, for a later edit of single cells.
    bool GenerateLayers(const TArray<FoliageLayer>& layers, const TArray<f32>& heights, u32 resolution,
                        const FoliagePlacement::MaskSnapshot& masks, f32 worldSizeX, f32 worldSizeZ, f32 heightScale,
                        TArray<TArray<FoliagePlacement::Placement>>& out, const std::atomic<bool>* cancelled = nullptr,
                        ForestEdge* edgeOut = nullptr);
} // namespace OloEngine::FoliageKinds
