// OLO_TEST_LAYER: L6
// The five foliage cull kernels against a CPU reference (issues #1235, #2092): the same plants, at
// the same levels, in the same order, whatever number of chunks the scans have to cross.

#include "OloEnginePCH.h"

#include "RendererAttachedTest.h"
#include "RenderPropertyTest.h"
#include "../FoliageTreeTableTestSupport.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/StorageBuffer.h"
#include "OloEngine/Renderer/VertexBuffer.h"
#include "OloEngine/Terrain/Foliage/FoliageGPUCuller.h"
#include "OloEngine/Terrain/Foliage/FoliageLodTransition.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        using Level = FoliageGPUCuller::Level;

        // What FoliagePlantMark.comp decides, with the CPU's own functions. `slack` metres move
        // every limit outwards, or inwards when negative: a plant exactly at one may fall
        // on either side of it on a GPU.
        u32 LevelsOf(const FFoliageTreeTable& table, u32 ref, const FoliageGPUCuller::LayerView& view,
                     const FoliageLod::Params& lod, const FoliageGPUCuller::ViewInputs& inputs, f32 slack)
        {
            if (view.MaxDistance < 0.0f)
                return 0u;
            const auto tree = table.Decode(ref);
            const auto& layer = table.GetLayers()[static_cast<i32>(table.GetChunks()[static_cast<i32>(ref >> 6u)].Layer())];
            auto box = FoliageTreeTable::PlantBounds(tree.Position, tree.Position, tree.Scale, tree.Scale * tree.Height, layer);
            box.Min -= slack;
            box.Max += slack;
            const f32 nearest = glm::length(glm::clamp(inputs.DistanceOrigin, box.Min, box.Max) - inputs.DistanceOrigin) * inputs.MinStretch;
            if (nearest > view.MaxDistance || !inputs.ViewFrustum.IsBoundingBoxVisible(box))
                return 0u;
            const f32 distance = glm::length(inputs.ToWorld * (tree.Position - inputs.DistanceOrigin));
            // Thinning and shrinking only grow with distance, so the slack is a step towards the eye.
            const f32 nearer = std::max(distance - slack, 0.0f);
            if (FoliageLod::EvaluateDensity(lod, tree.Seed, nearer).IsCulled())
                return 0u;
            // The size fade ends flat, so it rounds to 0 before its limit: from 2.6e-5 of it in the order
            // the CPU multiplies, from 5.2e-5 (9 mm of 180 m) in the other order a shader compiler may take (llvmpipe and a Radeon driver drop a tree there).
            const f32 height = tree.Scale * tree.Height;
            const f32 flatEnd = std::copysign(1.0e-4f * view.ScreenReach * height, slack);
            if (FoliageLod::ScreenSizeAlpha(std::max(nearer - flatEnd, 0.0f), height, view.ScreenReach) <= 0.0f)
                return 0u;
            return (distance <= view.NearTo + slack ? 1u : 0u) |
                   (distance >= view.MiddleFrom - slack && distance <= view.MiddleTo + slack ? 2u : 0u) |
                   (distance >= view.PictureFrom - slack ? 4u : 0u);
        }

        FoliageGPUCuller::ViewInputs Looking(const glm::vec3& eye, const glm::vec3& at, f32 farPlane)
        {
            FoliageGPUCuller::ViewInputs inputs;
            inputs.ViewFrustum = Frustum(glm::perspective(glm::radians(60.0f), 16.0f / 9.0f, 0.5f, farPlane) *
                                         glm::lookAt(eye, at, glm::vec3(0.0f, 1.0f, 0.0f)));
            inputs.DistanceOrigin = eye;
            return inputs;
        }
    } // namespace

    class FoliageStableCompactionTest : public RendererAttachedTest
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override
        {
            // The fixture submits its own tree tables.
        }

        FoliageGPUCuller m_Culler;
        // Whether the table holds every plant or only the tiles this view can see.
        bool m_Streamed = false;
        u32 m_ResidentRows = 0;

        [[nodiscard]] bool StreamInto(FFoliageResidentTable& table, const Ref<FFoliageTreeTable>& source,
                                      const FoliageGPUCuller::ViewInputs& inputs, const std::vector<FoliageGPUCuller::LayerView>& layers)
        {
            if (!m_Streamed)
                return table.CreateWhole(source);
            std::vector<f32> reaches;
            for (const auto& layer : layers)
                reaches.push_back(layer.MaxDistance);
            table.SetKeepWholeRowsForTesting(0);
            // With no eye yet there are only chunks; the view then brings its own plants.
            const bool ready = table.Create(source, reaches, {}, 1) && table.Advance(std::numeric_limits<u64>::max()) &&
                               table.GetResidency().GetResidentRows() == 0 && table.Require({ inputs.DistanceOrigin, inputs.MinStretch }, reaches, 2);
            m_ResidentRows = table.GetResidency().GetResidentRows();
            return ready;
        }

        using Layers = std::vector<FoliageGPUCuller::LayerView>;

        void Run(const Ref<FFoliageTreeTable>& source, const FoliageGPUCuller::ViewInputs& inputs, const Layers& layers,
                 u32 capacity, FoliageGPUCuller::Readback& out)
        {
            std::vector<FoliageGPUCuller::Part> parts;
            for (u32 layer = 0; layer < layers.size(); ++layer)
            {
                // Two draws of the near mesh, one of each other level.
                for (const Level level : { Level::Near, Level::Near, Level::Middle, Level::Picture })
                    parts.push_back({ 6u, static_cast<u32>(parts.size()), layer, level });
            }
            FFoliageResidentTable table;
            FoliageGPUCuller::ViewResources view;
            RunInFrame([&]()
                       {
                m_Culler.EnsureInitialised();
                ASSERT_TRUE(m_Culler.IsAvailable());
                ASSERT_TRUE(StreamInto(table, source, inputs, layers));
                m_Culler.EnsureViewCapacity(view, capacity, *source, static_cast<u32>(parts.size()));
                ASSERT_EQ(view.Capacity, capacity);
                ASSERT_TRUE(m_Culler.Cull(table, view, parts, layers, inputs, false)); });
            ASSERT_FALSE(HasFatalFailure());
            ASSERT_TRUE(m_Culler.ReadbackResult(view, out));
        }

        // Every ref the view drew: near, middle, picture, and within each layer after layer.
        [[nodiscard]] static std::vector<u32> Stream(const FoliageGPUCuller::Readback& view, u32 layers)
        {
            std::vector<u32> refs;
            for (const Level level : { Level::Near, Level::Middle, Level::Picture })
                for (u32 layer = 0; layer < layers; ++layer)
                    if (const auto* run = view.Find(layer, level))
                        refs.insert(refs.end(), run->Refs.begin(), run->Refs.end());
            return refs;
        }

        // Culls `source` and compares every run with the reference; `out` gets the stream.
        void Check(const Ref<FFoliageTreeTable>& source, const FoliageGPUCuller::ViewInputs& inputs, const Layers& layers,
                   const FoliageLod::Params& lod, std::vector<u32>& out)
        {
            const FFoliageTreeTable& table = *source;
            const u32 plants = table.GetHeader().RowCount;
            const auto layerCount = static_cast<u32>(layers.size());
            FoliageGPUCuller::Readback result;
            ASSERT_NO_FATAL_FAILURE(Run(source, inputs, layers, FoliageGPUCuller::MostRefs(plants), result));

            constexpr f32 kSlack = 0.001f;
            u32 undecided = 0;
            u32 fewest = 0;
            u32 most = 0;
            u32 drawn = 0;
            TArray<u32> refs;
            for (u32 layer = 0; layer < layerCount; ++layer)
            {
                std::array<sizet, 3> cursor{};
                std::array<const FFoliageCullRun*, 3> runs{};
                for (u32 level = 0; level < 3u; ++level)
                {
                    runs[level] = result.Find(layer, static_cast<Level>(level));
                    ASSERT_NE(runs[level], nullptr) << "no command for layer " << layer;
                    drawn += static_cast<u32>(runs[level]->Refs.Num());
                }
                // Walk the table in its order: every run has to list its plants in that order, so
                // one pass finds a missing, an extra, a repeated and a misplaced ref alike.
                refs.Reset();
                table.AppendRefs(layer, refs);
                for (const u32 ref : refs)
                {
                    const u32 certain = LevelsOf(table, ref, layers[layer], lod, inputs, -kSlack);
                    const u32 possible = LevelsOf(table, ref, layers[layer], lod, inputs, kSlack);
                    fewest += certain != 0u ? 1u : 0u;
                    most += possible != 0u ? 1u : 0u;
                    for (u32 level = 0; level < 3u; ++level)
                    {
                        const auto& run = runs[level]->Refs;
                        const bool isDrawn = cursor[level] < static_cast<sizet>(run.Num()) && run[static_cast<i32>(cursor[level])] == ref;
                        cursor[level] += isDrawn ? 1u : 0u;
                        const bool must = (certain & (1u << level)) != 0u;
                        const bool may = (possible & (1u << level)) != 0u;
                        undecided += must != may ? 1u : 0u;
                        ASSERT_TRUE(isDrawn ? may : !must) << "layer " << layer << " level " << level << " ref " << ref
                                                           << (isDrawn ? " is drawn and should not be" : " is missing or out of order");
                    }
                }
                for (u32 level = 0; level < 3u; ++level)
                    ASSERT_EQ(cursor[level], static_cast<sizet>(runs[level]->Refs.Num())) << "layer " << layer << " level " << level;
            }
            EXPECT_LE(undecided, 4u + most / 200u) << "the slack leaves too much undecided";
            EXPECT_GE(result.PlantsVisible, fewest);
            EXPECT_LE(result.PlantsVisible, most);
            EXPECT_EQ(result.Wanted, drawn);
            EXPECT_EQ(result.Demand, 0u);
            EXPECT_GE(FoliageGPUCuller::EstimateRefs(table, inputs, layers), drawn) << "the CPU estimate has to bound the GPU";
            out = Stream(result, layerCount);
            std::cout << "[foliage-cull] chunks=" << table.GetHeader().ChunkCount << " visibleChunks=" << result.ChunksVisible
                      << " plants=" << plants << " visible=" << result.PlantsVisible << " refs=" << drawn << '\n';
        }
    };

    TEST_F(FoliageStableCompactionTest, EveryLevelHoldsTheReferencePlantsInOrderAcrossScanBoundaries)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        if (!RenderCommand::SupportsIndirectFirstInstance())
            GTEST_SKIP() << "this device does not take a first instance from an indirect command";

        FoliageLod::Params lod;
        lod.Enabled = true;
        lod.Start = 150.0f;
        lod.End = 400.0f;
        lod.MinFraction = 0.4f;
        // One full layer of 8 m chunks, `side` chunks square, and a sparse second one over it. The
        // scans run 256 lanes and the per-plant passes lay their groups out 1024 wide, so
        // the sides cross both: 16 x 16 = 256 and 34 x 34 = 1156 chunks in the first layer alone.
        for (const f32 side : { 1.0f, 15.0f, 16.0f, 17.0f, 34.0f })
        {
            SCOPED_TRACE(side);
            TreeTableForest forest;
            forest.Extent = 8.0f * side;
            forest.HeightScale = 4.0f;
            forest.Layers.Add(TreeTableLayer("Dense", 1.0f));
            forest.Layers.Add(TreeTableLayer("Sparse", 0.09f));
            const auto built = forest.Build();
            ASSERT_TRUE(built && built->Table);

            std::vector<FoliageGPUCuller::LayerView> layers(2);
            layers[0].MaxDistance = 350.0f;
            layers[0].NearTo = 60.0f;
            layers[0].MiddleFrom = 45.0f;
            layers[0].MiddleTo = 130.0f;
            layers[0].PictureFrom = 110.0f;
            layers[1].MaxDistance = 200.0f; // a picture only
            layers[1].ScreenReach = 9.0f;   // 10 m plants stop at 90 m, 20 m ones at 180 m
            for (auto& layer : layers)
            {
                layer.Transition0 = { FoliageLod::PackFlags(lod), lod.Start, lod.End, lod.MinFraction };
                layer.Transition1 = { lod.FadeFraction, lod.MaxScale, 0.0f, 0.0f };
            }
            const glm::vec3 centre(0.5f * forest.Extent, 0.0f, 0.5f * forest.Extent);
            // From above, everything is in view; from inside, a part of it.
            const auto above = Looking(centre + glm::vec3(1.0f, 1.2f * forest.Extent, 1.0f), centre, 2000.0f);
            const auto inside = Looking(glm::vec3(1.0f, 6.0f, 1.0f), centre, 2000.0f);
            std::vector<u32> part;
            ASSERT_NO_FATAL_FAILURE(Check(built->Table, inside, layers, lod, part));
            std::vector<u32> all;
            ASSERT_NO_FATAL_FAILURE(Check(built->Table, above, layers, lod, all));
            ASSERT_GT(all.size(), 30u);
            // A stream too short for the view: what it holds is the front of the full one.
            const auto shortened = static_cast<u32>(all.size() / 3u);
            FoliageGPUCuller::Readback cut;
            ASSERT_NO_FATAL_FAILURE(Run(built->Table, above, layers, shortened, cut));
            EXPECT_EQ(cut.Wanted, all.size());
            EXPECT_EQ(cut.Demand, all.size());
            const auto kept = Stream(cut, static_cast<u32>(layers.size()));
            ASSERT_EQ(kept.size(), shortened);
            EXPECT_TRUE(std::equal(kept.begin(), kept.end(), all.begin())) << "the short stream is not the front of the full one";
        }
    }

    TEST_F(FoliageStableCompactionTest, ALayerAViewLeavesOutAndAStretchedTerrainFollowTheReference)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        if (!RenderCommand::SupportsIndirectFirstInstance())
            GTEST_SKIP() << "this device does not take a first instance from an indirect command";

        TreeTableForest forest;
        forest.Extent = 160.0f;
        forest.HeightScale = 4.0f;
        forest.Layers.Add(TreeTableLayer("Casts", 0.3f));
        forest.Layers.Add(TreeTableLayer("DoesNot", 0.3f));
        forest.Layers.Add(TreeTableLayer("CastsToo", 0.1f));
        const auto built = forest.Build();
        ASSERT_TRUE(built && built->Table);
        std::vector<FoliageGPUCuller::LayerView> layers(3);
        layers[0].MaxDistance = 300.0f;
        layers[0].NearTo = 90.0f;
        layers[0].PictureFrom = 80.0f;
        layers[2].MaxDistance = 120.0f;
        auto inputs = Looking({ 5.0f, 8.0f, 80.0f }, { 100.0f, 0.0f, 80.0f }, 1000.0f);
        // The terrain is 1.5 times as wide in the world as its own coordinates say, and
        // the levels hand over by world distance.
        inputs.ToWorld = glm::mat3(glm::scale(glm::mat4(1.0f), glm::vec3(1.5f, 1.0f, 1.5f)));
        inputs.MinStretch = 0.9999f;
        std::vector<u32> drawn;
        ASSERT_NO_FATAL_FAILURE(Check(built->Table, inputs, layers, FoliageLod::Params{}, drawn));
        EXPECT_GT(drawn.size(), 500u);
    }

    TEST_F(FoliageStableCompactionTest, AStreamedTableDrawsWhatTheWholeOneDoes)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        if (!RenderCommand::SupportsIndirectFirstInstance())
            GTEST_SKIP() << "this device does not take a first instance from an indirect command";

        TreeTableForest forest;
        forest.Extent = 1024.0f;
        forest.HeightScale = 40.0f;
        forest.Layers.Add(TreeTableLayer("Spruce", 0.03f));
        forest.Layers.Add(TreeTableLayer("Larch", 0.01f));
        const auto built = forest.Build();
        ASSERT_TRUE(built && built->Table);
        std::vector<FoliageGPUCuller::LayerView> layers(2);
        layers[0].MaxDistance = 200.0f;
        layers[0].NearTo = 60.0f;
        layers[0].PictureFrom = 50.0f;
        layers[1].MaxDistance = 120.0f;
        const auto inputs = Looking({ 300.0f, 60.0f, 400.0f }, { 400.0f, 20.0f, 500.0f }, 1000.0f);

        std::vector<u32> whole;
        ASSERT_NO_FATAL_FAILURE(Check(built->Table, inputs, layers, FoliageLod::Params{}, whole));
        ASSERT_GT(whole.size(), 200u);
        m_Streamed = true;
        std::vector<u32> streamed;
        ASSERT_NO_FATAL_FAILURE(Check(built->Table, inputs, layers, FoliageLod::Params{}, streamed));
        EXPECT_EQ(streamed, whole);
        EXPECT_LT(m_ResidentRows, built->Table->GetHeader().RowCount / 3u) << "almost everything was streamed in";
        std::cout << "[foliage-cull] streamed rows=" << m_ResidentRows << " of " << built->Table->GetHeader().RowCount << '\n';
    }
} // namespace OloEngine::Tests
