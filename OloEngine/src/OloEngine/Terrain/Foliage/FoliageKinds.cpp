#include "OloEnginePCH.h"
#include "FoliageKinds.h"

#include "OloEngine/Task/ParallelFor.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace OloEngine::FoliageKinds
{
    namespace
    {
        // One draw per plant for its kind, independent of the generator's other draws
        // (jitter 0/7, scale 3, height 5, rotation 11, threshold 13, tint 17/19).
        constexpr u32 kKindDraw = 23;

        [[nodiscard]] f32 Fraction(f32 value)
        {
            return std::isfinite(value) ? std::clamp(value, 0.0f, 1.0f) : 0.0f;
        }

        // A kind the renderer can draw. Expand reports what it drops.
        [[nodiscard]] bool IsUsable(const FoliageTreeKind& kind, i32 index)
        {
            return index < kMaxFoliageTreeKinds && !kind.MeshPath.IsEmpty();
        }

        // Shares that sum past 1 are scaled down together, so every kind keeps its
        // proportion and the main kind is left with nothing rather than a negative share.
        struct ShareTotals
        {
            f32 Inside = 0.0f;
            f32 Edge = 0.0f;
        };

        [[nodiscard]] ShareTotals SumShares(const FoliageLayer& layer)
        {
            ShareTotals out;
            for (i32 i = 0; i < layer.Kinds.Num(); ++i)
            {
                if (!IsUsable(layer.Kinds[i], i))
                    continue;
                out.Inside += Fraction(layer.Kinds[i].Share);
                out.Edge += Fraction(layer.Kinds[i].EdgeShare);
            }
            return out;
        }

        [[nodiscard]] f32 HeightScaleOf(const FoliageTreeKind& kind)
        {
            return std::isfinite(kind.HeightScale) ? std::clamp(kind.HeightScale, 0.01f, 10.0f) : 1.0f;
        }

        // Exact squared distance transform of one row or column (lower envelope of
        // parabolas). `f` holds 0 at ground and +inf at forest on the first pass, squared
        // cell distances on the second.
        void DistanceTransform(const f32* f, i32 n, f32* d, i32* v, f32* z)
        {
            i32 k = -1;
            for (i32 q = 0; q < n; ++q)
            {
                if (!std::isfinite(f[q]))
                    continue;
                f32 s = -std::numeric_limits<f32>::infinity();
                while (k >= 0)
                {
                    const i32 p = v[k];
                    s = ((f[q] + static_cast<f32>(q) * static_cast<f32>(q)) - (f[p] + static_cast<f32>(p) * static_cast<f32>(p))) /
                        (2.0f * static_cast<f32>(q - p));
                    if (s > z[k])
                        break;
                    --k;
                }
                ++k;
                v[k] = q;
                z[k] = k == 0 ? -std::numeric_limits<f32>::infinity() : s;
            }
            if (k < 0)
            {
                std::fill(d, d + n, std::numeric_limits<f32>::infinity());
                return;
            }
            const i32 last = k;
            k = 0;
            for (i32 q = 0; q < n; ++q)
            {
                while (k < last && z[k + 1] < static_cast<f32>(q))
                    ++k;
                const f32 offset = static_cast<f32>(q - v[k]);
                d[q] = offset * offset + f[v[k]];
            }
        }
    } // namespace

    bool HasKinds(const TArray<FoliageLayer>& authored)
    {
        return std::ranges::any_of(authored, [](const FoliageLayer& layer)
                                   { return !layer.Kinds.IsEmpty(); });
    }

    TArray<FoliageLayer> Expand(const TArray<FoliageLayer>& authored)
    {
        TArray<FoliageLayer> out = authored;
        for (i32 index = 0; index < authored.Num(); ++index)
        {
            const FoliageLayer& parent = authored[index];
            if (parent.Kinds.IsEmpty())
                continue;
            if (parent.CoverRadius > 0.0f)
            {
                // Its plants are grown around the camera, one layer at a time (FoliageRenderer::UpdateGroundCover).
                OLO_CORE_WARN("Foliage layer '{}' is ground cover, which has no kinds; its {} are not drawn.", parent.Name.ToView(),
                              parent.Kinds.Num());
                continue;
            }
            const f32 inside = SumShares(parent).Inside;
            const f32 fit = inside > 1.0f ? 1.0f / inside : 1.0f;
            out[index].PopulationShare = 1.0f - std::min(inside, 1.0f);
            for (i32 k = 0; k < parent.Kinds.Num(); ++k)
            {
                const FoliageTreeKind& kind = parent.Kinds[k];
                if (!IsUsable(kind, k))
                {
                    OLO_CORE_WARN("Foliage layer '{}': kind {} ('{}') {}; its trees stay the main kind.", parent.Name.ToView(), k,
                                  kind.Name.ToView(), kind.MeshPath.IsEmpty() ? "has no mesh" : "is past the limit of kinds per layer");
                    // Keep one layer per kind, so a kind's layer is found by counting.
                }
                FoliageLayer layer = parent;
                layer.Name = FString(std::string(parent.Name.ToView()) + " / " + std::string(kind.Name.ToView()));
                layer.MeshPath = kind.MeshPath;
                layer.MiddleMeshPath = kind.MiddleMeshPath;
                layer.MinHeight *= HeightScaleOf(kind);
                layer.MaxHeight *= HeightScaleOf(kind);
                layer.Kinds.Empty();
                layer.KindOf = index;
                layer.PopulationShare = IsUsable(kind, k) ? Fraction(kind.Share) * fit : 0.0f;
                layer.Enabled = parent.Enabled && IsUsable(kind, k);
                out.Add(std::move(layer));
            }
        }
        return out;
    }

    u32 PlacementSeed(const TArray<FoliageLayer>& layers, i32 index)
    {
        const i32 parent = layers[index].KindOf;
        return FoliagePlacement::SeedForLayer(static_cast<u32>(parent >= 0 ? parent : index));
    }

    ForestEdge ForestEdge::Measure(const TArray<FoliageLayer>& layers,
                                   const TArray<TArray<FoliagePlacement::Placement>>& trees, glm::vec2 extent)
    {
        ForestEdge out;
        const auto counts = [](const FoliageLayer& layer)
        {
            return layer.KindOf < 0 && layer.Enabled && layer.FollowsForest && !(layer.CoverRadius > 0.0f) && layer.Density > 0.0f &&
                   std::isfinite(layer.ForestEdgeWidth) && layer.ForestEdgeWidth > 0.0f;
        };
        f32 density = 0.0f;
        for (const FoliageLayer& layer : layers)
            density += counts(layer) ? layer.Density : 0.0f;
        if (!(density > 0.0f) || !std::isfinite(density) || !(extent.x > 0.0f) || !(extent.y > 0.0f) ||
            !std::isfinite(extent.x) || !std::isfinite(extent.y) || trees.Num() != layers.Num())
            return out;

        // About one tree per cell, on a grid no larger than 4096 square.
        constexpr f32 kLargestGrid = 4096.0f;
        const f32 cell = std::max(FoliagePlacement::SpacingForDensity(density), std::max(extent.x, extent.y) / kLargestGrid);
        const glm::ivec2 size = glm::max(glm::ivec2(glm::ceil(extent / cell)), glm::ivec2(1));
        const i32 cells = size.x * size.y;
        TArray<u16> count;
        count.SetNumZeroed(cells);
        for (i32 i = 0; i < layers.Num(); ++i)
        {
            if (!counts(layers[i]))
                continue;
            for (const auto& tree : trees[i])
            {
                const glm::ivec2 at = glm::clamp(glm::ivec2(glm::vec2(tree.m_Row.PositionScale.x, tree.m_Row.PositionScale.z) / cell),
                                                 glm::ivec2(0), size - 1);
                auto& value = count[at.y * size.x + at.x];
                value = static_cast<u16>(std::min<u32>(value + 1u, std::numeric_limits<u16>::max()));
            }
        }

        // Forest is where a 3 x 3 window holds a third of the trees full density
        // would put there. Trees sit one per jittered grid cell, so a window inside a
        // full stand is far above that: a single gap is not an edge, a 20 m opening is.
        constexpr f32 kForestFraction = 0.35f;
        const f32 perCell = density * cell * cell;
        TArray<f32> squared;
        squared.SetNumUninitialized(cells);
        ParallelFor("ForestEdgeCells", size.y, 16, [&](i32 z)
                    {
            for (i32 x = 0; x < size.x; ++x)
            {
                u32 sum = 0;
                u32 window = 0;
                for (i32 dz = std::max(z - 1, 0); dz <= std::min(z + 1, size.y - 1); ++dz)
                    for (i32 dx = std::max(x - 1, 0); dx <= std::min(x + 1, size.x - 1); ++dx, ++window)
                        sum += count[dz * size.x + dx];
                const bool forest = static_cast<f32>(sum) >= kForestFraction * perCell * static_cast<f32>(window);
                squared[z * size.x + x] = forest ? std::numeric_limits<f32>::infinity() : 0.0f;
            } });

        // Rows, then columns.
        ParallelFor("ForestEdgeRows", size.y, 16, [&](i32 z)
                    {
            TArray<f32> d, bounds;
            TArray<i32> vertices;
            d.SetNumUninitialized(size.x);
            bounds.SetNumUninitialized(size.x + 1);
            vertices.SetNumUninitialized(size.x);
            DistanceTransform(squared.GetData() + z * size.x, size.x, d.GetData(), vertices.GetData(), bounds.GetData());
            std::copy(d.GetData(), d.GetData() + size.x, squared.GetData() + z * size.x); });
        out.m_Metres.SetNumUninitialized(cells);
        ParallelFor("ForestEdgeColumns", size.x, 16, [&](i32 x)
                    {
            TArray<f32> f, d, bounds;
            TArray<i32> vertices;
            f.SetNumUninitialized(size.y);
            d.SetNumUninitialized(size.y);
            bounds.SetNumUninitialized(size.y + 1);
            vertices.SetNumUninitialized(size.y);
            for (i32 z = 0; z < size.y; ++z)
                f[z] = squared[z * size.x + x];
            DistanceTransform(f.GetData(), size.y, d.GetData(), vertices.GetData(), bounds.GetData());
            for (i32 z = 0; z < size.y; ++z)
            {
                // The edge runs between the two cell centres, half a cell from each.
                const f32 metres = std::isfinite(d[z]) ? std::max(std::sqrt(d[z]) - 0.5f, 0.0f) * cell : kFarInside;
                out.m_Metres[z * size.x + x] = std::min(metres, kFarInside);
            } });
        out.m_Size = size;
        out.m_Cell = cell;
        return out;
    }

    f32 ForestEdge::Depth(glm::vec2 point) const
    {
        if (m_Metres.IsEmpty())
            return kFarInside;
        const glm::vec2 grid = glm::clamp(point / m_Cell - 0.5f, glm::vec2(0.0f), glm::vec2(m_Size - 1));
        const glm::ivec2 low(grid);
        const glm::ivec2 high = glm::min(low + 1, m_Size - 1);
        const glm::vec2 t = grid - glm::vec2(low);
        const auto at = [this](i32 x, i32 z)
        { return m_Metres[z * m_Size.x + x]; };
        return glm::mix(glm::mix(at(low.x, low.y), at(high.x, low.y), t.x),
                        glm::mix(at(low.x, high.y), at(high.x, high.y), t.x), t.y);
    }

    f32 ForestEdge::Weight(glm::vec2 point, f32 width) const
    {
        if (!(width > 0.0f) || m_Metres.IsEmpty())
            return 0.0f;
        return 1.0f - glm::smoothstep(0.0f, width, Depth(point));
    }

    i32 ChooseKind(const FoliageLayer& layer, u32 cellX, u32 cellZ, u32 placementSeed, f32 edge)
    {
        const ShareTotals totals = SumShares(layer);
        const f32 fitInside = totals.Inside > 1.0f ? 1.0f / totals.Inside : 1.0f;
        const f32 fitEdge = totals.Edge > 1.0f ? 1.0f / totals.Edge : 1.0f;
        const f32 draw = FoliagePlacement::HashCellUnit(cellX, cellZ, placementSeed + kKindDraw);
        f32 reached = 0.0f;
        for (i32 k = 0; k < layer.Kinds.Num(); ++k)
        {
            if (!IsUsable(layer.Kinds[k], k))
                continue;
            reached += glm::mix(Fraction(layer.Kinds[k].Share) * fitInside, Fraction(layer.Kinds[k].EdgeShare) * fitEdge, edge);
            if (draw < reached)
                return k;
        }
        return -1;
    }

    i32 FirstKind(const TArray<FoliageLayer>& layers, i32 parent)
    {
        for (i32 i = 0; i < layers.Num(); ++i)
            if (layers[i].KindOf == parent)
                return i;
        return -1;
    }

    i32 DealToKind(const TArray<FoliageLayer>& layers, i32 parent, i32 firstKind, const ForestEdge& edge,
                   FoliagePlacement::Placement& plant)
    {
        if (firstKind < 0)
            return parent;
        const FoliageLayer& layer = layers[parent];
        const auto& position = plant.m_Row.PositionScale;
        const i32 kind = ChooseKind(layer, plant.m_CellX, plant.m_CellZ, PlacementSeed(layers, parent),
                                    edge.Weight({ position.x, position.z }, layer.ForestEdgeWidth));
        if (kind < 0)
            return parent;
        plant.m_Row.RotationHeight.y *= HeightScaleOf(layer.Kinds[kind]);
        return firstKind + kind;
    }

    bool GenerateLayers(const TArray<FoliageLayer>& layers, const TArray<f32>& heights, u32 resolution,
                        const FoliagePlacement::MaskSnapshot& masks, f32 worldSizeX, f32 worldSizeZ, f32 heightScale,
                        TArray<TArray<FoliagePlacement::Placement>>& out, const std::atomic<bool>* cancelled,
                        ForestEdge* edgeOut)
    {
        OLO_PROFILE_FUNCTION();
        const auto stopped = [cancelled]()
        {
            return cancelled && cancelled->load(std::memory_order_relaxed);
        };
        out.Reset();
        out.SetNum(layers.Num());
        // Only a layer whose trees are measured or handed out needs the ones
        // construction removed.
        const bool anyKinds = HasKinds(layers);
        ParallelFor("FoliagePlacement", layers.Num(), 1, [&](i32 i)
                    {
            if (layers[i].KindOf < 0 && !stopped())
                FoliagePlacement::GenerateLayer(layers[i], static_cast<u32>(i), heights, resolution, masks, worldSizeX,
                                                worldSizeZ, heightScale, out[i], anyKinds && layers[i].ForestEdgeWidth > 0.0f); });
        if (stopped())
            return false;
        if (edgeOut)
            *edgeOut = {};
        if (!anyKinds)
            return true;

        const ForestEdge edge = ForestEdge::Measure(layers, out, { worldSizeX, worldSizeZ });
        if (stopped())
            return false;
        // The kinds of a layer follow each other in the expanded list, in order.
        ParallelFor("FoliageKinds", layers.Num(), 1, [&](i32 i)
                    {
            if (layers[i].KindOf >= 0)
                return;
            const i32 firstKind = FirstKind(layers, i);
            auto& trees = out[i];
            i32 kept = 0;
            for (i32 t = 0; t < trees.Num(); ++t)
            {
                if (trees[t].m_Cleared)
                    continue;
                auto tree = trees[t];
                const i32 to = DealToKind(layers, i, firstKind, edge, tree);
                if (to == i)
                    trees[kept++] = tree;
                else
                    out[to].Add(tree);
            }
            trees.SetNum(kept, EAllowShrinking::No); });
        if (edgeOut)
            *edgeOut = edge;
        return !stopped();
    }
} // namespace OloEngine::FoliageKinds
