// OLO_TEST_LAYER: L1
// Several kinds of tree in one layer (issue #2092): the kind changes what a tree looks
// like, never where it stands, and follows the distance to the forest's edge.
#include "OloEnginePCH.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Terrain/Foliage/FoliageKinds.h"

#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <utility>

namespace OloEngine::Tests
{
    namespace
    {
        using Trees = TArray<FoliagePlacement::Placement>;
        constexpr f32 kExtent = 1024.0f;
        constexpr f32 kHeightScale = 100.0f;

        TArray<f32> FlatField()
        {
            TArray<f32> heights;
            heights.Init(0.5f, 65 * 65);
            return heights;
        }

        // 200 trees a hectare, so the edge grid has 7 m cells.
        FoliageLayer Forest()
        {
            FoliageLayer layer;
            layer.Name = "Spruce";
            layer.MeshPath = "stand.gltf";
            layer.Density = 0.02f;
            layer.MinHeight = 10.0f;
            layer.MaxHeight = 20.0f;
            layer.ForestEdgeWidth = 40.0f;
            return layer;
        }

        FoliageTreeKind Kind(const char* name, f32 share, f32 edgeShare, f32 heightScale = 1.0f)
        {
            FoliageTreeKind kind;
            kind.Name = name;
            kind.MeshPath = std::string(name) + ".gltf";
            kind.Share = share;
            kind.EdgeShare = edgeShare;
            kind.HeightScale = heightScale;
            return kind;
        }

        FoliagePlacement::MaskSnapshot WithOpening(f32 radius)
        {
            FoliagePlacement::MaskSnapshot masks;
            masks.Forest = ForestMask{};
            if (radius > 0.0f)
                masks.Forest->Openings.Add(glm::vec3(0.5f * kExtent, 0.5f * kExtent, radius));
            return masks;
        }

        TArray<Trees> Place(const TArray<FoliageLayer>& layers, const FoliagePlacement::MaskSnapshot& masks)
        {
            TArray<Trees> out;
            EXPECT_TRUE(FoliageKinds::GenerateLayers(layers, FlatField(), 65, masks, kExtent, kExtent, kHeightScale, out));
            return out;
        }

        f32 FromCentre(const FoliagePlacement::Placement& tree)
        {
            return glm::distance(glm::vec2(tree.m_Row.PositionScale.x, tree.m_Row.PositionScale.z), glm::vec2(0.5f * kExtent));
        }

        using Cell = std::pair<u32, u32>;
    } // namespace

    TEST(FoliageKinds, ALayerWithoutKindsPlacesExactlyWhatItAlwaysDid)
    {
        TArray<FoliageLayer> authored;
        authored.Add(Forest());
        const auto layers = FoliageKinds::Expand(authored);
        ASSERT_EQ(layers.Num(), 1);
        EXPECT_TRUE(layers == authored);
        const auto masks = WithOpening(100.0f);
        const auto placed = Place(layers, masks);
        Trees reference;
        FoliagePlacement::GenerateLayer(authored[0], 0, FlatField(), 65, masks, kExtent, kExtent, kHeightScale, reference);
        ASSERT_EQ(placed[0].Num(), reference.Num());
        ASSERT_GT(reference.Num(), 10000);
        for (i32 i = 0; i < reference.Num(); ++i)
            ASSERT_TRUE(Math::BitwiseEqual(placed[0][i].m_Row, reference[i].m_Row)) << i;
    }

    TEST(FoliageKinds, EveryTreeGetsOneKindAndNoTreeMoves)
    {
        TArray<FoliageLayer> authored;
        authored.Add(Forest());
        authored[0].Kinds.Add(Kind("Edge", 0.05f, 0.7f));
        authored[0].Kinds.Add(Kind("Young", 0.1f, 0.2f, 0.4f));
        const auto layers = FoliageKinds::Expand(authored);
        ASSERT_EQ(layers.Num(), 3);
        EXPECT_EQ(layers[1].KindOf, 0);
        EXPECT_EQ(layers[2].KindOf, 0);
        EXPECT_EQ(layers[2].MeshPath.ToView(), "Young.gltf");
        // The canopy beyond the playable area has no trees to count, so the shares do.
        EXPECT_NEAR(layers[0].PopulationShare + layers[1].PopulationShare + layers[2].PopulationShare, 1.0f, 1e-6f);

        const auto masks = WithOpening(100.0f);
        Trees reference;
        FoliagePlacement::GenerateLayer(authored[0], 0, FlatField(), 65, masks, kExtent, kExtent, kHeightScale, reference);
        std::map<Cell, FoliageInstanceData> expected;
        for (const auto& tree : reference)
            expected.emplace(Cell{ tree.m_CellX, tree.m_CellZ }, tree.m_Row);
        const auto placed = Place(layers, masks);
        const std::array heightScale{ 1.0f, 1.0f, 0.4f };
        for (i32 i = 0; i < placed.Num(); ++i)
        {
            EXPECT_GT(placed[i].Num(), 0) << i;
            for (const auto& tree : placed[i])
            {
                const auto found = expected.find({ tree.m_CellX, tree.m_CellZ });
                ASSERT_NE(found, expected.end()) << "a tree in two kinds, or one the layer does not place";
                EXPECT_TRUE(Math::BitwiseEqual(tree.m_Row.PositionScale, found->second.PositionScale));
                EXPECT_FLOAT_EQ(tree.m_Row.RotationHeight.y, found->second.RotationHeight.y * heightScale[static_cast<sizet>(i)]);
                expected.erase(found);
            }
        }
        EXPECT_TRUE(expected.empty()) << expected.size() << " trees got no kind";
    }

    TEST(FoliageKinds, TheEdgeShareAppliesAtTheEdgeAndTheShareInside)
    {
        TArray<FoliageLayer> authored;
        authored.Add(Forest());
        authored[0].Kinds.Add(Kind("Edge", 0.05f, 0.8f));
        const auto placed = Place(FoliageKinds::Expand(authored), WithOpening(120.0f));
        // Rings around the opening. Its mask fades trees in from 96 m to 120 m.
        const auto share = [&placed](f32 from, f32 to)
        {
            const auto in = [from, to](const auto& tree)
            { return FromCentre(tree) >= from && FromCentre(tree) < to; };
            const auto edge = static_cast<f32>(std::ranges::count_if(placed[1], in));
            const auto main = static_cast<f32>(std::ranges::count_if(placed[0], in));
            EXPECT_GT(edge + main, 80.0f) << "too few trees between " << from << " and " << to << " m to read a share";
            return edge / std::max(edge + main, 1.0f);
        };
        EXPECT_GT(share(112.0f, 125.0f), 0.5f);
        EXPECT_LT(share(200.0f, 480.0f), 0.08f);
        EXPECT_GT(share(200.0f, 480.0f), 0.02f);
        // The border of the terrain is not an edge: the forest goes on behind it.
        const auto atBorder = [](const auto& tree)
        { return tree.m_Row.PositionScale.x < 15.0f; };
        const auto edge = static_cast<f32>(std::ranges::count_if(placed[1], atBorder));
        const auto main = static_cast<f32>(std::ranges::count_if(placed[0], atBorder));
        EXPECT_LT(edge / (edge + main), 0.12f);
    }

    TEST(FoliageKinds, ACutThroughTheForestRemovesTreesAndChangesNoOther)
    {
        TArray<FoliageLayer> authored;
        authored.Add(Forest());
        authored[0].Kinds.Add(Kind("Edge", 0.05f, 0.8f));
        authored[0].ExclusionSplatmapChannel = 1;
        const auto layers = FoliageKinds::Expand(authored);
        auto masks = WithOpening(120.0f);
        masks.Resolution = 128;
        for (auto& plane : masks.Planes)
            plane.Init(0u, 128 * 128 * 4);
        const auto before = Place(layers, masks);

        const auto check = [&](const TArray<Trees>& after, const auto& isCut)
        {
            i32 removed = 0;
            for (i32 i = 0; i < before.Num(); ++i)
            {
                std::map<Cell, FoliageInstanceData> kept;
                for (const auto& tree : after[i])
                {
                    EXPECT_FALSE(isCut(tree));
                    kept.emplace(Cell{ tree.m_CellX, tree.m_CellZ }, tree.m_Row);
                }
                for (const auto& tree : before[i])
                {
                    const auto found = kept.find({ tree.m_CellX, tree.m_CellZ });
                    if (isCut(tree))
                    {
                        ++removed;
                        continue;
                    }
                    ASSERT_NE(found, kept.end()) << "a tree beside the cut disappeared or changed its kind";
                    EXPECT_TRUE(Math::BitwiseEqual(found->second, tree.m_Row));
                    kept.erase(found);
                }
                EXPECT_TRUE(kept.empty()) << "a tree appeared";
            }
            EXPECT_GT(removed, 300);
        };

        auto cut = masks;
        cut.Clearings.Add(ForestCorridor{ { 200.0f, 0.0f }, { 200.0f, kExtent }, 30.0f });
        check(Place(layers, cut), [](const auto& tree)
              { return std::abs(tree.m_Row.PositionScale.x - 200.0f) <= 15.0f; });

        // The same through the runtime exclusion a trail writes: whole texels of 8 m.
        auto built = masks;
        TArray<u8> weights;
        weights.Init(0u, 128 * 128);
        for (i32 z = 0; z < 128; ++z)
            for (i32 x = 24; x < 28; ++x)
                weights[z * 128 + x] = 255u;
        FoliagePlacement::ApplyExclusion(built, 1u, weights);
        check(Place(layers, built), [](const auto& tree)
              { return tree.m_Row.PositionScale.x >= 192.0f && tree.m_Row.PositionScale.x < 224.0f; });
    }

    TEST(FoliageKinds, DepthIsTheDistanceToWhereTheTreesStop)
    {
        TArray<FoliageLayer> layers;
        layers.Add(Forest());
        TArray<Trees> trees;
        trees.SetNum(1);
        FoliagePlacement::GenerateLayer(layers[0], 0, FlatField(), 65, WithOpening(150.0f), kExtent, kExtent, kHeightScale, trees[0]);
        const auto edge = FoliageKinds::ForestEdge::Measure(layers, trees, glm::vec2(kExtent));
        ASSERT_FALSE(edge.IsEmpty());
        EXPECT_LT(edge.Depth(glm::vec2(0.5f * kExtent)), 1.0f);
        // The mask runs from no tree at 120 m to all of them at 150 m, so the edge is
        // between the two; the grid adds a cell and a half (7 m cells) of its own.
        for (const f32 distance : { 200.0f, 260.0f, 340.0f, 420.0f })
        {
            for (const glm::vec2 direction : { glm::vec2(1, 0), glm::vec2(0, -1), glm::vec2(0.7071f, 0.7071f) })
            {
                const f32 depth = edge.Depth(glm::vec2(0.5f * kExtent) + direction * distance);
                EXPECT_GT(depth, distance - 150.0f - 11.0f) << distance;
                EXPECT_LT(depth, distance - 120.0f + 11.0f) << distance;
            }
        }

        // No opening: no edge anywhere, and a layer that has no edge width measures none.
        FoliagePlacement::GenerateLayer(layers[0], 0, FlatField(), 65, WithOpening(0.0f), kExtent, kExtent, kHeightScale, trees[0]);
        const auto closed = FoliageKinds::ForestEdge::Measure(layers, trees, glm::vec2(kExtent));
        EXPECT_GE(closed.Depth(glm::vec2(0.5f * kExtent)), FoliageKinds::ForestEdge::kFarInside * 0.99f);
        EXPECT_LT(closed.Weight(glm::vec2(3.0f), 40.0f), 1e-6f);
        layers[0].ForestEdgeWidth = 0.0f;
        EXPECT_TRUE(FoliageKinds::ForestEdge::Measure(layers, trees, glm::vec2(kExtent)).IsEmpty());
    }

    TEST(FoliageKinds, SharesPastTheWholeAndUnusableKindsStayBounded)
    {
        FoliageLayer layer = Forest();
        layer.Kinds.Add(Kind("A", 0.9f, 0.9f));
        layer.Kinds.Add(Kind("B", 0.9f, 0.9f));
        layer.Kinds.Add(Kind("NoMesh", 1.0f, 1.0f));
        layer.Kinds[2].MeshPath.Empty();
        std::array<u32, 4> count{};
        for (u32 z = 0; z < 100; ++z)
            for (u32 x = 0; x < 100; ++x)
                ++count[static_cast<sizet>(FoliageKinds::ChooseKind(layer, x, z, 31u, 0.5f) + 1)];
        EXPECT_EQ(count[0], 0u) << "the two kinds share the whole layer";
        EXPECT_NEAR(static_cast<f32>(count[1]) / 10000.0f, 0.5f, 0.02f);
        EXPECT_NEAR(static_cast<f32>(count[2]) / 10000.0f, 0.5f, 0.02f);
        EXPECT_EQ(count[3], 0u) << "a kind without a mesh took trees";

        TArray<FoliageLayer> authored;
        authored.Add(layer);
        const auto layers = FoliageKinds::Expand(authored);
        ASSERT_EQ(layers.Num(), 4);
        EXPECT_FALSE(layers[3].Enabled);
        EXPECT_NEAR(layers[0].PopulationShare, 0.0f, 1e-6f);
        EXPECT_NEAR(layers[1].PopulationShare + layers[2].PopulationShare, 1.0f, 1e-6f);
    }

    TEST(FoliageKinds, RockAndGroundCoverAreNoForest)
    {
        // Ground cover is grown around the camera one layer at a time, so its kinds would each grow all of it.
        TArray<FoliageLayer> authored{ Forest() };
        authored[0].Kinds.Add(Kind("Edge", 0.1f, 0.7f));
        authored[0].CoverRadius = 40.0f;
        EXPECT_EQ(FoliageKinds::Expand(authored).Num(), 1);
        authored[0].CoverRadius = 0.0f;
        EXPECT_EQ(FoliageKinds::Expand(authored).Num(), 2);

        // A boulder in a clearing does not make it forest.
        TArray<FoliageLayer> layers{ Forest() };
        const auto trees = Place(layers, WithOpening(120.0f));
        const auto alone = FoliageKinds::ForestEdge::Measure(layers, trees, glm::vec2(kExtent));
        const glm::vec2 centre(0.5f * kExtent);
        ASSERT_LT(alone.Depth(centre), 1.0f);
        layers.Add(Forest());
        layers[1].FollowsForest = false;
        layers[1].Density = 0.08f; // Dense enough to be forest on its own, once it counts.
        const auto withRock = Place(layers, WithOpening(120.0f));
        ASSERT_GT(withRock[1].Num(), withRock[0].Num()) << "the rock stands in the opening too";
        EXPECT_LT(FoliageKinds::ForestEdge::Measure(layers, withRock, glm::vec2(kExtent)).Depth(centre), 1.0f);
        layers[1].FollowsForest = true;
        EXPECT_GT(FoliageKinds::ForestEdge::Measure(layers, withRock, glm::vec2(kExtent)).Depth(centre), 50.0f) << "the control";
    }
} // namespace OloEngine::Tests
