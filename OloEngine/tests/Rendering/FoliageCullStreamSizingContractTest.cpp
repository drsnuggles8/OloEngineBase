// OLO_TEST_LAYER: L1
// =============================================================================
// FoliageCullStreamSizingContractTest — issue #1581.
//
// A foliage cull slot's compacted stream is sized from what its view can
// survive, with headroom, and grows when a view overflows it. These pin the
// CPU half of that rule; FoliageGPUCullEvidenceTest
// .ViewSizedSlotGrowsAfterOneCountedOverflow drives the overflow and the grow
// through the real kernels.
//
//   * the headroom rule and its two clamps (StreamCapacityFor);
//   * the demand pair sits past the part of the header the CPU seeds, so a
//     later cull into the same slot cannot erase an earlier overflow, and the
//     GLSL block declares the same members in the same order;
//   * issue #1911: a slot is re-estimated when the view culling into it moves
//     (SizingViewMoved) and grown BEFORE the cull when the new estimate no
//     longer fits (PreemptiveCapacityFor), so a camera cut away from the view
//     that sized the slot at the 1024 floor does not draw the next view short.
//     Pinned on a recorded cut: the sky-facing view a scene opened at, then
//     the field.
// =============================================================================

#include "OloEnginePCH.h"

// Complete types: FoliageGPUCuller.h holds Ref<StorageBuffer> / Ref<VertexBuffer>
// by value and only forward-declares them.
#include "OloEngine/Renderer/StorageBuffer.h"
#include "OloEngine/Renderer/VertexBuffer.h"
#include "OloEngine/Terrain/Foliage/FoliageGPUCuller.h"

#include <glm/gtc/matrix_transform.hpp>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <span>
#include <sstream>
#include <string>

#ifndef OLO_TEST_EDITOR_ROOT
#error "OLO_TEST_EDITOR_ROOT must be defined by the test target's CMake — see OloEngine/tests/CMakeLists.txt"
#endif

namespace OloEngine::Tests
{
    TEST(FoliageCullStreamSizing, ScratchHoldsEveryRankAndBothOffsetsAtTileBoundaries)
    {
        EXPECT_EQ(FoliageGPUCuller::ScratchBytesFor(0u), 0u);
        EXPECT_EQ(FoliageGPUCuller::ScratchBytesFor(255u), (255u + 2u) * 4u);
        EXPECT_EQ(FoliageGPUCuller::ScratchBytesFor(256u), (256u + 2u) * 4u);
        EXPECT_EQ(FoliageGPUCuller::ScratchBytesFor(257u), (257u + 4u) * 4u);
        EXPECT_EQ(FoliageGPUCuller::ScratchBytesFor(65537u), (65537u + 514u) * 4u);
        EXPECT_GT(FoliageGPUCuller::ScratchBytesFor(~0u), ~0u);
    }

    TEST(FoliageCullStreamSizing, CapacityIsTheSurvivorsWithHalfAgainOfHeadroom)
    {
        // The rule: survivors + survivors / 2.
        EXPECT_EQ(FoliageGPUCuller::StreamCapacityFor(40'000u, 358'000u), 60'000u);
        EXPECT_EQ(FoliageGPUCuller::StreamCapacityFor(100'001u, 1'000'000u), 150'001u);
        // Monotonic: a view that survives more never gets a smaller stream.
        u32 previous = 0;
        for (u32 survivors = 0; survivors <= 200'000u; survivors += 997u)
        {
            const u32 capacity = FoliageGPUCuller::StreamCapacityFor(survivors, 150'000u);
            EXPECT_GE(capacity, previous) << survivors;
            previous = capacity;
        }
    }

    TEST(FoliageCullStreamSizing, CapacityNeverExceedsTheLayerNorDropsBelowTheFloor)
    {
        // Ceiling: no cull can append more rows than the layer has.
        EXPECT_EQ(FoliageGPUCuller::StreamCapacityFor(300'000u, 358'000u), 358'000u);
        EXPECT_EQ(FoliageGPUCuller::StreamCapacityFor(~0u, 358'000u), 358'000u);
        // Floor: a view of the sky still gets a usable stream...
        EXPECT_EQ(FoliageGPUCuller::StreamCapacityFor(0u, 358'000u), FoliageGPUCuller::kMinStreamCapacity);
        EXPECT_EQ(FoliageGPUCuller::StreamCapacityFor(10u, 358'000u), FoliageGPUCuller::kMinStreamCapacity);
        // ...unless the layer itself is smaller, and an empty layer gets none.
        EXPECT_EQ(FoliageGPUCuller::StreamCapacityFor(0u, 300u), 300u);
        EXPECT_EQ(FoliageGPUCuller::StreamCapacityFor(5u, 0u), 0u);
    }

    TEST(FoliageCullStreamSizing, DemandPairIsPastTheSeededHeaderAndMirroredInGlsl)
    {
        // The CPU writes [0, kFoliageCullSeededHeaderBytes) every cull; the
        // demand pair must lie wholly past it or a later cull into the same
        // slot zeroes an overflow before it is read back.
        EXPECT_GE(offsetof(FoliageCullStateHeader, ListDemand), static_cast<sizet>(kFoliageCullSeededHeaderBytes));
        EXPECT_EQ(offsetof(FoliageCullStateHeader, MeshDemand), offsetof(FoliageCullStateHeader, ListDemand) + 4u);
        EXPECT_LT(offsetof(FoliageCullStateHeader, MeshCapacity), static_cast<sizet>(kFoliageCullSeededHeaderBytes));
        EXPECT_EQ(sizeof(FoliageCullDemand), 8u);

        // The GLSL twin declares the same tail of the header, in the same order,
        // each member exactly once.
        const std::filesystem::path glsl =
            std::filesystem::path{ OLO_TEST_EDITOR_ROOT } / "assets" / "shaders" / "include" / "FoliageCullCommon.glsl";
        std::ifstream in(glsl);
        ASSERT_TRUE(in) << glsl.string();
        std::stringstream buffer;
        buffer << in.rdbuf();
        const std::string text = buffer.str();
        const auto countOf = [&text](const std::string& needle)
        {
            sizet count = 0;
            for (sizet at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1))
                ++count;
            return count;
        };
        const std::string order[] = { "vec4 s_LodTransition1;", "uint s_MeshCapacity;", "uint s_ListDemand;",
                                      "uint s_MeshDemand;", "uint s_Tail[];" };
        sizet last = 0;
        for (const std::string& member : order)
        {
            EXPECT_EQ(countOf(member), 1u) << member;
            const sizet at = text.find(member);
            ASSERT_NE(at, std::string::npos) << member;
            EXPECT_GT(at, last) << member << " is out of order in FoliageCullCommon.glsl";
            last = at;
        }
    }

    // -- #1911: re-estimate on a moved view, grow before the cull -------------

    TEST(FoliageCullStreamSizing, PreemptiveGrowKeepsAQuarterSpareAndGrowsByHalf)
    {
        // Fits with a quarter to spare: no grow.
        EXPECT_EQ(FoliageGPUCuller::PreemptiveCapacityFor(80'000u, 100'000u, 358'000u), 0u);
        EXPECT_EQ(FoliageGPUCuller::PreemptiveCapacityFor(0u, 1'024u, 358'000u), 0u);
        // Inside the quarter: grows to the half-again capacity, not to the
        // estimate, so the next small step does not grow it again.
        EXPECT_EQ(FoliageGPUCuller::PreemptiveCapacityFor(80'001u, 100'000u, 358'000u), 120'001u);
        // The recorded first capture camera on master (#1911): the main slot
        // was sized at the floor by the view the scene opened at, then
        // 75 907 meadow-grass plants survived the cut.
        EXPECT_EQ(FoliageGPUCuller::PreemptiveCapacityFor(75'907u, FoliageGPUCuller::kMinStreamCapacity, 358'000u),
                  FoliageGPUCuller::StreamCapacityFor(75'907u, 358'000u));
        // A slot already holding the whole layer never grows, and an empty
        // layer has nothing to hold.
        EXPECT_EQ(FoliageGPUCuller::PreemptiveCapacityFor(358'000u, 358'000u, 358'000u), 0u);
        EXPECT_EQ(FoliageGPUCuller::PreemptiveCapacityFor(300'000u, 358'000u, 358'000u), 0u);
        EXPECT_EQ(FoliageGPUCuller::PreemptiveCapacityFor(10u, 0u, 0u), 0u);
        // Whatever it returns, the slot afterwards holds the estimate.
        for (u32 survivors = 0; survivors <= 400'000u; survivors += 4'999u)
        {
            for (const u32 capacity : { 1'024u, 30'000u, 150'000u })
            {
                const u32 grown = FoliageGPUCuller::PreemptiveCapacityFor(survivors, capacity, 358'000u);
                const u32 held = grown != 0u ? grown : capacity;
                EXPECT_GE(held, std::min(survivors, 358'000u)) << survivors << " in " << capacity;
            }
        }
    }

    namespace
    {
        // Terrain-local == world here (identity terrain transform).
        FoliageGPUCuller::ViewInputs MakeView(const glm::vec3& eye, const glm::vec3& forward, f32 fovDegrees,
                                              f32 maxDistance)
        {
            const glm::mat4 projection = glm::perspective(glm::radians(fovDegrees), 16.0f / 9.0f, 0.05f, 600.0f);
            const glm::mat4 view = glm::lookAt(eye, eye + forward, glm::vec3(0.0f, 1.0f, 0.0f));
            FoliageGPUCuller::ViewInputs inputs;
            inputs.ViewFrustum = Frustum(projection * view);
            inputs.DistanceOrigin = eye;
            inputs.MaxDistance = maxDistance;
            return inputs;
        }

        // A 192 m square meadow, one plant every metre: 36 864 plants in 144
        // spatial groups of 16 m.
        constexpr u32 kSide = 192;
        constexpr f32 kSpacing = 1.0f;

        void FillMeadow(FoliageInstanceRegistry& registry)
        {
            FoliageLayer layer;
            layer.Name = "Meadow";
            registry.BeginGeneration({ layer });
            registry.BeginLayer(0, layer, /*placementSeed=*/1911, kSpacing, kSide * kSpacing, kSide * kSpacing,
                                FoliageRepresentation::MeshCard, /*variantUnavailable=*/false);
            u32 row = 0;
            for (u32 z = 0; z < kSide; ++z)
            {
                for (u32 x = 0; x < kSide; ++x)
                {
                    FoliageInstanceData data{};
                    data.PositionScale = glm::vec4(static_cast<f32>(x) * kSpacing + 0.5f, 0.0f,
                                                   static_cast<f32>(z) * kSpacing + 0.5f, 1.0f);
                    data.RotationHeight = glm::vec4(0.0f, 0.6f, 1.0f, 0.0f);
                    data.ColorAlpha = glm::vec4(1.0f);
                    registry.AddInstance(x, z, data, row++);
                }
            }
            registry.EndLayer();
            registry.EndGeneration();
        }

        // The most the per-plant test can keep: every plant whose own bounds
        // pass the frustum and whose pivot is within the draw distance.
        u32 CountPlantsAViewCanKeep(const FoliageInstanceRegistry& registry, const FoliageGPUCuller::ViewInputs& inputs)
        {
            u32 count = 0;
            for (const auto& record : registry.GetRecords())
            {
                if (inputs.ViewFrustum.IsBoundingBoxVisible(record.m_LocalBounds) &&
                    glm::length(record.m_Position - inputs.DistanceOrigin) <= inputs.MaxDistance)
                    ++count;
            }
            return count;
        }
    } // namespace

    TEST(FoliageCullStreamSizing, ACameraCutFromTheOpeningViewGrowsTheSlotBeforeTheCull)
    {
        FoliageInstanceRegistry registry;
        FillMeadow(registry);
        constexpr u32 kLayerCount = kSide * kSide;
        ASSERT_EQ(registry.GetRecords().Num(), static_cast<i32>(kLayerCount));

        // The view the scene opened at: the editor camera, looking up.
        const auto opening = MakeView({ 96.0f, 2.0f, 96.0f }, glm::normalize(glm::vec3(0.0f, 1.0f, 0.05f)), 45.0f,
                                      120.0f);
        // The first capture camera, cut to: across the meadow.
        const auto cut = MakeView({ 5.0f, 1.5f, 96.0f }, { 1.0f, -0.05f, 0.0f }, 60.0f, 120.0f);

        const auto openingEstimate = FoliageGPUCuller::EstimateSurvivors(registry, 0, opening, 0.0f);
        const u32 openingCapacity = FoliageGPUCuller::StreamCapacityFor(openingEstimate.List, kLayerCount);
        ASSERT_EQ(openingCapacity, FoliageGPUCuller::kMinStreamCapacity)
            << "the recording needs the opening view to size the slot at the floor, as the editor's did";

        // The cut is a moved view, so the slot is re-estimated...
        ASSERT_TRUE(FoliageGPUCuller::SizingViewMoved(FoliageGPUCuller::MakeSizingView(opening, 0.0f),
                                                      FoliageGPUCuller::MakeSizingView(cut, 0.0f)));

        // ...the estimate bounds what the GPU can keep from the new view, and
        // the per-layer table the renderer re-estimates from counts the same...
        const auto cutEstimate = FoliageGPUCuller::EstimateSurvivors(registry, 0, cut, 0.0f);
        TArray<FoliageGPUCuller::SizingGroup> table;
        FoliageGPUCuller::CollectSizingGroups(registry, 0, table);
        const auto tableEstimate =
            FoliageGPUCuller::EstimateSurvivors(std::span(table.GetData(), static_cast<sizet>(table.Num())), cut, 0.0f);
        EXPECT_EQ(tableEstimate.List, cutEstimate.List);
        EXPECT_EQ(tableEstimate.Mesh, cutEstimate.Mesh);
        const u32 kept = CountPlantsAViewCanKeep(registry, cut);
        ASSERT_GT(kept, 4u * FoliageGPUCuller::kMinStreamCapacity) << "the cut must see far past the floor";
        EXPECT_GE(cutEstimate.List, kept) << "the group estimate must bound the per-plant survivors";

        // ...and the slot grows to hold it before the cull, not after an overflow.
        const u32 grown = FoliageGPUCuller::PreemptiveCapacityFor(cutEstimate.List, openingCapacity, kLayerCount);
        EXPECT_GE(grown, cutEstimate.List);
        EXPECT_GE(grown, kept);
    }

    TEST(FoliageCullStreamSizing, ASizedViewIsRetakenOnlyWhenItMovedPastTheTolerances)
    {
        const glm::vec3 eye{ 10.0f, 1.5f, 128.0f };
        const glm::vec3 forward{ 1.0f, -0.05f, 0.0f };
        const auto key = [](const FoliageGPUCuller::ViewInputs& inputs, f32 reach)
        {
            return FoliageGPUCuller::MakeSizingView(inputs, reach);
        };
        const auto base = key(MakeView(eye, forward, 60.0f, 120.0f), 0.0f);

        // Never taken: always re-estimated.
        EXPECT_TRUE(FoliageGPUCuller::SizingViewMoved({}, base));
        // The same view, and a step well inside the tolerance: kept.
        EXPECT_FALSE(FoliageGPUCuller::SizingViewMoved(base, base));
        EXPECT_FALSE(FoliageGPUCuller::SizingViewMoved(
            base, key(MakeView(eye + glm::vec3(1.0f, 0.0f, 0.0f), forward, 60.0f, 120.0f), 0.0f)));
        // A step past it, a turn past ~3 degrees, a new draw distance or mesh
        // reach: retaken.
        EXPECT_TRUE(FoliageGPUCuller::SizingViewMoved(
            base, key(MakeView(eye + glm::vec3(0.0f, 0.0f, 5.0f), forward, 60.0f, 120.0f), 0.0f)));
        const f32 turn = glm::radians(4.0f);
        const glm::vec3 turned{ std::cos(turn), -0.05f, std::sin(turn) };
        EXPECT_TRUE(FoliageGPUCuller::SizingViewMoved(base, key(MakeView(eye, turned, 60.0f, 120.0f), 0.0f)));
        EXPECT_TRUE(FoliageGPUCuller::SizingViewMoved(base, key(MakeView(eye, forward, 60.0f, 150.0f), 0.0f)));
        EXPECT_TRUE(FoliageGPUCuller::SizingViewMoved(base, key(MakeView(eye, forward, 60.0f, 120.0f), 30.0f)));
        // A degenerate (non-finite) view is never trusted, whichever part of it
        // went bad.
        const f32 nan = std::numeric_limits<f32>::quiet_NaN();
        auto brokenPlane = base;
        brokenPlane.Planes[0].x = nan;
        EXPECT_TRUE(FoliageGPUCuller::SizingViewMoved(base, brokenPlane));
        auto brokenOrigin = base;
        brokenOrigin.DistanceOrigin.x = nan;
        EXPECT_TRUE(FoliageGPUCuller::SizingViewMoved(base, brokenOrigin));
        auto brokenDistance = base;
        brokenDistance.MaxDistance = nan;
        EXPECT_TRUE(FoliageGPUCuller::SizingViewMoved(base, brokenDistance));
    }

    // Every new or raised overflow is one raise (#2091): FoliageRenderer counts
    // a shadow slot's raises, and the cached cascades' static foliage redraws
    // on each. A second slot overflowing while the first still waits for its
    // grow is a raise of its own; the same demand read back again (the pair is
    // a running maximum) and a capture from before a grow are not.
    TEST(FoliageCullStreamSizing, EachNewOverflowRaisesItsSlotsPendingGrowOnce)
    {
        struct Slot
        {
            u32 GrowList = 0;
            u32 GrowMesh = 0;
            u32 ListCapacity = 1024;
            u32 MeshCapacity = 256;
        };
        std::array<Slot, 2> slots{};
        u32 raises = 0;
        const auto poll = [&](const u32 slot, const FoliageCullDemand demand)
        {
            Slot& s = slots[slot];
            if (RaisePendingGrow(s.GrowList, s.GrowMesh, demand, s.ListCapacity, s.MeshCapacity))
                ++raises;
        };

        poll(0, { .List = 1500, .Mesh = 0 });
        EXPECT_EQ(raises, 1u);
        EXPECT_EQ(slots[0].GrowList, 1500u);
        poll(0, { .List = 1500, .Mesh = 0 }); // read back again while pending
        EXPECT_EQ(raises, 1u);
        poll(1, { .List = 0, .Mesh = 300 }); // another slot, the first still pending
        EXPECT_EQ(raises, 2u);
        EXPECT_EQ(slots[1].GrowMesh, 300u);
        poll(0, { .List = 1800, .Mesh = 0 }); // the first slot overflowed further
        EXPECT_EQ(raises, 3u);
        EXPECT_EQ(slots[0].GrowList, 1800u);
        poll(0, { .List = 900, .Mesh = 100 }); // within capacity: no overflow
        EXPECT_EQ(raises, 3u);

        // The first slot grows (FoliageRenderer clears its pending demand); a
        // capture taken before the grow carries the old demand, which the grown
        // slot holds.
        slots[0] = { .GrowList = 0, .GrowMesh = 0, .ListCapacity = 2700, .MeshCapacity = 256 };
        poll(0, { .List = 1800, .Mesh = 0 });
        EXPECT_EQ(raises, 3u);
        EXPECT_EQ(slots[0].GrowList, 0u);
    }
} // namespace OloEngine::Tests
