// OLO_TEST_LAYER: L1
// =============================================================================
// FoliageCullStreamSizingContractTest — issues #1581, #1911, #2092.
//
// A view's stream of plant refs is sized from what the view can need, with headroom, and grows
// when a view overflows it. These pin the CPU half of that rule;
// FoliageGPUCullEvidenceTest.ViewSizedSlotGrowsAfterOneCountedOverflow drives the
// overflow and the grow through the real kernels.
//
//   * the headroom rule and its two clamps (StreamCapacityFor);
//   * the demand sits past the part of the header the CPU seeds, so a
//     later cull into the same slot cannot erase an earlier overflow, and the
//     GLSL block declares the same members in the same order;
//   * a slot is re-estimated when the view culling into it moves
//     (SizingViewMoved) and grown BEFORE the cull when the new estimate no
//     longer fits (PreemptiveCapacityFor), so a camera cut away from the view
//     that sized the slot at its floor does not draw the next view short.
// =============================================================================

#include "OloEnginePCH.h"

// Complete types: FoliageGPUCuller.h holds Ref<StorageBuffer> / Ref<VertexBuffer>
// by value and only forward-declares them.
#include "OloEngine/Renderer/StorageBuffer.h"
#include "OloEngine/Renderer/VertexBuffer.h"
#include "OloEngine/Terrain/Foliage/FoliageGPUCuller.h"
#include "TestPaths.h"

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

namespace OloEngine::Tests
{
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
        // Ceiling: no cull can write more refs than one a plant and level.
        EXPECT_EQ(FoliageGPUCuller::MostRefs(179'000u), 537'000u);
        EXPECT_EQ(FoliageGPUCuller::MostRefs(~0u), ~0u);
        EXPECT_EQ(FoliageGPUCuller::StreamCapacityFor(300'000u, 358'000u), 358'000u);
        EXPECT_EQ(FoliageGPUCuller::StreamCapacityFor(~0u, 358'000u), 358'000u);
        // Floor: a view of the sky still gets a usable stream...
        EXPECT_EQ(FoliageGPUCuller::StreamCapacityFor(0u, 358'000u), FoliageGPUCuller::kMinStreamCapacity);
        EXPECT_EQ(FoliageGPUCuller::StreamCapacityFor(10u, 358'000u), FoliageGPUCuller::kMinStreamCapacity);
        // ...unless the layer itself is smaller, and an empty layer gets none.
        EXPECT_EQ(FoliageGPUCuller::StreamCapacityFor(0u, 300u), 300u);
        EXPECT_EQ(FoliageGPUCuller::StreamCapacityFor(5u, 0u), 0u);
    }

    TEST(FoliageCullStreamSizing, TheDemandIsPastTheSeededHeaderAndTheBlockIsMirroredInGlsl)
    {
        // The CPU writes [0, kFoliageCullSeededHeaderBytes) every cull; the
        // demand must lie past it or a later cull into the same
        // slot zeroes an overflow before it is read back.
        EXPECT_EQ(offsetof(FoliageCullStateHeader, StreamDemand), static_cast<sizet>(kFoliageCullSeededHeaderBytes));
        EXPECT_LT(offsetof(FoliageCullStateHeader, StreamWanted), static_cast<sizet>(kFoliageCullSeededHeaderBytes));

        // The GLSL twin declares the same header, in the same order,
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
        const std::string order[] = { "vec4 s_Planes[6];", "vec4 s_Eye;", "vec4 s_ToWorld[3];", "uint s_ChunkCount;",
                                      "uint s_LayerCount;", "uint s_ArgCount;", "uint s_StreamCapacity;", "uint s_EmitStats;",
                                      "uint s_LayerViewOffset;", "uint s_FlagOffset;", "uint s_ListOffset;", "uint s_MarkOffset;",
                                      "uint s_VisibleChunks;", "uint s_VisiblePlants;", "uint s_StreamWanted;",
                                      "uvec4 s_PlantDispatch;", "uint s_StreamDemand;", "mat4 s_VsmLocalToClip;",
                                      "ivec4 s_VsmLevel;", "uint s_Tail[];" };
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
        EXPECT_EQ(FoliageGPUCuller::PreemptiveCapacityFor(0u, 4'096u, 358'000u), 0u);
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
        FoliageGPUCuller::ViewInputs MakeView(const glm::vec3& eye, const glm::vec3& forward, f32 fovDegrees)
        {
            const glm::mat4 projection = glm::perspective(glm::radians(fovDegrees), 16.0f / 9.0f, 0.05f, 600.0f);
            const glm::mat4 view = glm::lookAt(eye, eye + forward, glm::vec3(0.0f, 1.0f, 0.0f));
            FoliageGPUCuller::ViewInputs inputs;
            inputs.ViewFrustum = Frustum(projection * view);
            inputs.DistanceOrigin = eye;
            return inputs;
        }

        std::array<FoliageGPUCuller::LayerView, 1> DrawnTo(f32 maxDistance, f32 meshTo = -1.0f)
        {
            FoliageGPUCuller::LayerView layer;
            layer.MaxDistance = maxDistance;
            layer.NearTo = meshTo;
            return { layer };
        }

        // A 192 m square meadow, one plant every metre: 36 864 plants in 576 chunks.
        constexpr u32 kSide = 192;
        constexpr f32 kSpacing = 1.0f;

        Ref<FFoliageTreeTable> FillMeadow(FoliageInstanceRegistry& registry)
        {
            FoliageLayer layer;
            layer.Name = "Meadow";
            TArray<FoliagePlacement::Placement> plants;
            for (u32 z = 0; z < kSide; ++z)
            {
                for (u32 x = 0; x < kSide; ++x)
                {
                    FoliagePlacement::Placement plant;
                    plant.m_CellX = x;
                    plant.m_CellZ = z;
                    plant.m_Row.PositionScale = glm::vec4(static_cast<f32>(x) * kSpacing + 0.5f, 0.0f,
                                                          static_cast<f32>(z) * kSpacing + 0.5f, 1.0f);
                    plant.m_Row.RotationHeight = glm::vec4(0.0f, 0.6f, 1.0f, 0.0f);
                    plant.m_Row.ColorAlpha = glm::vec4(1.0f);
                    plants.Add(plant);
                }
            }
            TArray<u32> rowOf;
            TArray<FoliageTreeTable::FChunkSpan> chunks;
            FoliageTreeTable::OrderIntoChunks(plants, rowOf, chunks);
            registry.BeginGeneration({ layer });
            registry.BeginLayer(0, layer, /*placementSeed=*/1911, kSpacing, kSide * kSpacing, kSide * kSpacing,
                                FoliageRepresentation::MeshCard, /*variantUnavailable=*/false);
            for (i32 i = 0; i < plants.Num(); ++i)
                registry.AddInstance(plants[i].m_CellX, plants[i].m_CellZ, plants[i].m_Row, rowOf[i]);
            registry.EndLayer();
            registry.EndGeneration();
            auto table = Ref<FFoliageTreeTable>::Create();
            table->AddLayer({ registry.GetRecords().GetData(), static_cast<sizet>(registry.GetRecords().Num()) }, plants, chunks,
                            kSpacing, 1911u, FoliageBoundsProfile{});
            EXPECT_TRUE(table->Finish());
            return table;
        }

        // The most the per-plant test can keep: every plant whose own bounds
        // pass the frustum and whose pivot is within the draw distance.
        u32 CountPlantsAViewCanKeep(const FoliageInstanceRegistry& registry, const FoliageGPUCuller::ViewInputs& inputs, f32 maxDistance)
        {
            u32 count = 0;
            for (const auto& record : registry.GetRecords())
            {
                if (inputs.ViewFrustum.IsBoundingBoxVisible(record.m_LocalBounds) &&
                    glm::length(record.m_Position - inputs.DistanceOrigin) <= maxDistance)
                    ++count;
            }
            return count;
        }
    } // namespace

    // A frozen cull (#726) measures from one eye and the vertex stages from another. Every level the
    // second eye gives a plant has to be in the list the first one made.
    TEST(FoliageCullStreamSizing, WidenedBandsHoldEveryLevelTheOtherEyeGives)
    {
        FoliageGPUCuller::LayerView bands;
        bands.NearTo = 12.0f;
        bands.MiddleFrom = 9.0f;
        bands.MiddleTo = 40.0f;
        bands.PictureFrom = 30.0f;
        const auto levels = [](const FoliageGPUCuller::LayerView& view, f32 distance) // FoliagePlantMark.comp
        {
            return (distance <= view.NearTo ? 1u : 0u) | (distance >= view.MiddleFrom && distance <= view.MiddleTo ? 2u : 0u) |
                   (distance >= view.PictureFrom ? 4u : 0u);
        };
        constexpr f32 kApart = 25.0f;
        auto widened = bands;
        widened.WidenBands(kApart);
        u32 lostWithout = 0;
        for (u32 cull = 0; cull <= 90; ++cull)
        {
            for (u32 drawn = cull > 25 ? cull - 25 : 0; drawn <= cull + 25; ++drawn)
            {
                const u32 wanted = levels(bands, static_cast<f32>(drawn));
                EXPECT_EQ(wanted & ~levels(widened, static_cast<f32>(cull)), 0u) << cull << " m and " << drawn << " m";
                lostWithout += (wanted & ~levels(bands, static_cast<f32>(cull))) != 0u;
            }
        }
        EXPECT_GT(lostWithout, 0u) << "the bands as they are have to lose plants, or this shows nothing";

        // Levels a view does not draw stay out.
        FoliageGPUCuller::LayerView cardsOnly;
        cardsOnly.WidenBands(kApart);
        EXPECT_EQ(levels(cardsOnly, 0.0f), 4u);
        EXPECT_EQ(levels(cardsOnly, 60.0f), 4u);
    }

    TEST(FoliageCullStreamSizing, ACameraCutFromTheOpeningViewGrowsTheSlotBeforeTheCull)
    {
        FoliageInstanceRegistry registry;
        const auto table = FillMeadow(registry);
        constexpr u32 kPlants = kSide * kSide;
        constexpr u32 kMost = FoliageGPUCuller::MostRefs(kPlants);
        ASSERT_EQ(table->GetHeader().RowCount, kPlants);

        // The view the scene opened at: the editor camera, looking up.
        const auto opening = MakeView({ 96.0f, 2.0f, 96.0f }, glm::normalize(glm::vec3(0.0f, 1.0f, 0.05f)), 45.0f);
        // The first capture camera, cut to: across the meadow.
        const auto cut = MakeView({ 5.0f, 1.5f, 96.0f }, { 1.0f, -0.05f, 0.0f }, 60.0f);
        const auto layers = DrawnTo(120.0f);

        const u32 openingCapacity =
            FoliageGPUCuller::StreamCapacityFor(FoliageGPUCuller::EstimateRefs(*table, opening, layers), kMost);
        ASSERT_EQ(openingCapacity, FoliageGPUCuller::kMinStreamCapacity)
            << "the recording needs the opening view to size the slot at the floor, as the editor's did";

        // The cut is a moved view, so the slot is re-estimated...
        ASSERT_TRUE(FoliageGPUCuller::SizingViewMoved(FoliageGPUCuller::MakeSizingView(opening, layers),
                                                      FoliageGPUCuller::MakeSizingView(cut, layers)));

        // ...the estimate bounds what the GPU can keep from the new view...
        const u32 estimate = FoliageGPUCuller::EstimateRefs(*table, cut, layers);
        const u32 kept = CountPlantsAViewCanKeep(registry, cut, 120.0f);
        ASSERT_GT(kept, 2u * FoliageGPUCuller::kMinStreamCapacity) << "the cut must see far past the floor";
        EXPECT_GE(estimate, kept) << "the cell estimate must bound the per-plant survivors";
        EXPECT_LE(estimate, kPlants) << "with no mesh level a plant is one ref";
        // ...counts a plant twice where a mesh level can share it with the next one...
        EXPECT_GT(FoliageGPUCuller::EstimateRefs(*table, cut, DrawnTo(120.0f, 40.0f)), estimate);
        // ...and nothing of a layer this view does not draw.
        EXPECT_EQ(FoliageGPUCuller::EstimateRefs(*table, cut, DrawnTo(-1.0f)), 0u);

        // ...and the slot grows to hold it before the cull, not after an overflow.
        const u32 grown = FoliageGPUCuller::PreemptiveCapacityFor(estimate, openingCapacity, kMost);
        EXPECT_GE(grown, estimate);
        EXPECT_GE(grown, kept);
    }

    TEST(FoliageCullStreamSizing, ASizedViewIsRetakenOnlyWhenItMovedPastTheTolerances)
    {
        const glm::vec3 eye{ 10.0f, 1.5f, 128.0f };
        const glm::vec3 forward{ 1.0f, -0.05f, 0.0f };
        const auto key = [](const FoliageGPUCuller::ViewInputs& inputs, f32 maxDistance = 120.0f, f32 meshTo = -1.0f)
        {
            return FoliageGPUCuller::MakeSizingView(inputs, DrawnTo(maxDistance, meshTo));
        };
        const auto base = key(MakeView(eye, forward, 60.0f));

        // Never taken: always re-estimated.
        EXPECT_TRUE(FoliageGPUCuller::SizingViewMoved({}, base));
        // The same view, and a step well inside the tolerance: kept.
        EXPECT_FALSE(FoliageGPUCuller::SizingViewMoved(base, base));
        EXPECT_FALSE(FoliageGPUCuller::SizingViewMoved(base, key(MakeView(eye + glm::vec3(1.0f, 0.0f, 0.0f), forward, 60.0f))));
        // A step past it, a turn past ~3 degrees, a new draw distance or mesh
        // reach: retaken.
        EXPECT_TRUE(FoliageGPUCuller::SizingViewMoved(base, key(MakeView(eye + glm::vec3(0.0f, 0.0f, 5.0f), forward, 60.0f))));
        const f32 turn = glm::radians(4.0f);
        const glm::vec3 turned{ std::cos(turn), -0.05f, std::sin(turn) };
        EXPECT_TRUE(FoliageGPUCuller::SizingViewMoved(base, key(MakeView(eye, turned, 60.0f))));
        EXPECT_TRUE(FoliageGPUCuller::SizingViewMoved(base, key(MakeView(eye, forward, 60.0f), 150.0f)));
        EXPECT_TRUE(FoliageGPUCuller::SizingViewMoved(base, key(MakeView(eye, forward, 60.0f), 120.0f, 30.0f)));
        // A degenerate (non-finite) view is never trusted, whichever part of it
        // went bad.
        const f32 nan = std::numeric_limits<f32>::quiet_NaN();
        auto brokenPlane = base;
        brokenPlane.Planes[0].x = nan;
        EXPECT_TRUE(FoliageGPUCuller::SizingViewMoved(base, brokenPlane));
        auto brokenOrigin = base;
        brokenOrigin.DistanceOrigin.x = nan;
        EXPECT_TRUE(FoliageGPUCuller::SizingViewMoved(base, brokenOrigin));
    }

    // Every new or raised overflow is one raise (#2091): FoliageRenderer counts
    // a shadow slot's raises, and the cached cascades' static foliage redraws
    // on each. A second slot overflowing while the first still waits for its
    // grow is a raise of its own; the same demand read back again (it is
    // a running maximum) and a capture from before a grow are not.
    TEST(FoliageCullStreamSizing, EachNewOverflowRaisesItsSlotsPendingGrowOnce)
    {
        struct Slot
        {
            u32 Grow = 0;
            u32 Capacity = 1024;
        };
        std::array<Slot, 2> slots{};
        u32 raises = 0;
        const auto poll = [&](const u32 slot, const u32 demand)
        {
            if (RaisePendingGrow(slots[slot].Grow, demand, slots[slot].Capacity))
                ++raises;
        };

        poll(0, 1500);
        EXPECT_EQ(raises, 1u);
        EXPECT_EQ(slots[0].Grow, 1500u);
        poll(0, 1500); // read back again while pending
        EXPECT_EQ(raises, 1u);
        poll(1, 1300); // another slot, the first still pending
        EXPECT_EQ(raises, 2u);
        EXPECT_EQ(slots[1].Grow, 1300u);
        poll(0, 1800); // the first slot overflowed further
        EXPECT_EQ(raises, 3u);
        EXPECT_EQ(slots[0].Grow, 1800u);
        poll(0, 900); // within capacity: no overflow
        EXPECT_EQ(raises, 3u);

        // The first slot grows (FoliageRenderer clears its pending demand); a
        // capture taken before the grow carries the old demand, which the grown
        // slot holds.
        slots[0] = { .Grow = 0, .Capacity = 2700 };
        poll(0, 1800);
        EXPECT_EQ(raises, 3u);
        EXPECT_EQ(slots[0].Grow, 0u);
    }
} // namespace OloEngine::Tests
