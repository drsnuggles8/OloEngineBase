// =============================================================================
// FoliageInstanceIdentityPropertyTests.cpp
//
// Pins the canonical foliage identity contract (issue #1230).
//
// Foliage instances used to BE their row index in a per-layer instance VBO that
// GenerateInstances rebuilt wholesale, so every regeneration renumbered every
// plant. FoliageInstanceRegistry gives each plant a stable id keyed on its
// placement slot instead. The failure mode of getting that wrong is silent —
// a stale or reused id looks identical in a screenshot and only surfaces later
// as wrong culling or wrong residency — so the contract is pinned on the CPU
// here rather than left to visual evidence.
//
// What each test pins, against the FOUR inputs the issue requires deterministic
// invalidation for:
//
//   regeneration        -> IdenticalRegenerationKeepsEveryId
//   terrain (sculpt)    -> SculptKeepsIdentityAndMovesPosition
//                          SteepeningRetiresOnlyTheCellsThatStopQualifying
//   layer editing       -> AttributeOnlyEditKeepsEveryId
//                          DensityChangeRetiresEveryIdInThatLayer
//                          DisablingALayerRetiresOnlyItsInstances
//   removal             -> RemovingALayerRetiresOnlyItsInstances
//                          ClearRetiresEverythingAndNeverReusesAnId
//
// plus the two structural properties the rest hangs off: ids are independent of
// the instance-buffer row order, and a terrain TRANSFORM change updates group
// world bounds without invalidating anything.
//
// Headless by construction: FoliagePlacement::GenerateLayer takes the raw
// height field, so the REAL generator runs with no GL context. The only thing
// this file substitutes for FoliageRenderer::GenerateInstances is the ~12-line
// driver loop below, which creates the GPU buffers production needs and a test
// cannot; keep Regenerate() the same shape as that loop.
//
// OLO_TEST_LAYER: L1
// =============================================================================

#include "OloEnginePCH.h"
#include <span>
#include "OloEngine/Containers/Array.h"

#include "OloEngine/Terrain/Foliage/FoliageInstanceRegistry.h"
#include "OloEngine/Terrain/Foliage/FoliageGeneration.h"
#include "OloEngine/Terrain/Foliage/FoliageWind.h"
#include "OloEngine/Terrain/Foliage/FoliagePlacement.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <glm/gtc/matrix_transform.hpp>
#include <map>
#include <set>
#include <string_view>
#include <utility>
#include <vector>

using namespace OloEngine;

namespace
{
    constexpr u32 kResolution = 64;
    constexpr f32 kWorldSizeX = 64.0f;
    constexpr f32 kWorldSizeZ = 64.0f;
    constexpr f32 kHeightScale = 20.0f;

    /// A perfectly flat field at `height` (normalized [0, 1]). Every cell's
    /// normal is straight up, so the default 0-45 degree slope gate accepts all
    /// of them.
    [[nodiscard]] TArray<f32> FlatField(f32 height)
    {
        return TArray<f32>(static_cast<sizet>(kResolution) * kResolution, height);
    }

    /// Flat on the left, broken ground on the right whose normals tilt past the
    /// 45-degree slope gate, so those cells stop emitting.
    ///
    /// A per-texel zigzag rather than a long ramp: one texel spans
    /// kWorldSizeX / (kResolution - 1) ~= 1 world unit, so clearing 45 degrees
    /// needs more than 1 world unit of rise per texel — i.e. more than
    /// 1 / kHeightScale = 0.05 of NORMALIZED height. A ramp gentle enough to
    /// stay inside [0, 1] across half the field cannot get there (0.5 over 32
    /// units is ~17 degrees), which is exactly the mistake this comment exists
    /// to stop the next person repeating.
    [[nodiscard]] TArray<f32> HalfSteepField()
    {
        TArray<f32> heights(static_cast<sizet>(kResolution) * kResolution, 0.5f);
        for (u32 z = 0; z < kResolution; ++z)
        {
            for (u32 x = kResolution / 2; x < kResolution; ++x)
            {
                heights[static_cast<sizet>(z) * kResolution + x] = (x % 2 == 0) ? 0.2f : 0.8f;
            }
        }
        return heights;
    }

    [[nodiscard]] FoliageLayer MakeLayer(const char* name, f32 density = 0.25f)
    {
        FoliageLayer layer;
        layer.Name = name;
        layer.Density = density;
        layer.AlbedoPath = std::string("assets/textures/") + name + ".png";
        return layer;
    }

    /// The driver loop from FoliageRenderer::GenerateInstances, minus the GPU
    /// upload. Keep in step with it.
    void Regenerate(FoliageInstanceRegistry& registry,
                    const TArray<FoliageLayer>& layers,
                    const TArray<f32>& heights,
                    FoliageRepresentation representation = FoliageRepresentation::MeshCard,
                    bool impostorUnavailable = false,
                    bool reverseBufferOrder = false)
    {
        registry.BeginGeneration(layers);

        TArray<FoliagePlacement::Placement> placements;
        for (u32 layerIdx = 0; layerIdx < static_cast<u32>(layers.Num()); ++layerIdx)
        {
            const auto& layer = layers[layerIdx];
            if (!layer.Enabled || layer.Density <= 0.0f)
            {
                continue;
            }

            FoliagePlacement::GenerateLayer(layer, layerIdx, heights, kResolution, nullptr,
                                            kWorldSizeX, kWorldSizeZ, kHeightScale, placements);

            registry.BeginLayer(layerIdx, layer,
                                FoliagePlacement::SeedForLayer(layerIdx),
                                FoliagePlacement::SpacingForDensity(layer.Density),
                                kWorldSizeX, kWorldSizeZ,
                                representation, impostorUnavailable);

            if (reverseBufferOrder)
            {
                std::ranges::reverse(placements);
            }
            for (u32 row = 0; row < static_cast<u32>(placements.Num()); ++row)
            {
                registry.AddInstance(placements[row].m_CellX, placements[row].m_CellZ,
                                     placements[row].m_Row, row);
            }
            registry.EndLayer();
        }

        registry.EndGeneration();
    }

    [[nodiscard]] std::set<FoliageInstanceId> LiveIds(const FoliageInstanceRegistry& registry)
    {
        std::set<FoliageInstanceId> ids;
        for (const auto& record : registry.GetRecords())
        {
            ids.insert(record.m_Id);
        }
        return ids;
    }
} // namespace

namespace OloEngine::Tests
{
    // ── Regeneration ─────────────────────────────────────────────────────

    TEST(FoliageArrayAccounting, GroupMembershipBytesFollowRegenerationAndClear)
    {
        FoliageInstanceRegistry registry;
        const auto check = [&]()
        {
            u64 measured = registry.GetRecords().GetAllocatedSize() + registry.GetGroups().GetAllocatedSize();
            for (const auto& group : registry.GetGroups())
                measured += group.m_Instances.GetAllocatedSize() + group.m_RecordIndices.GetAllocatedSize();
            EXPECT_EQ(registry.GetCanonicalArrayBytes(), measured);
        };
        check();
        TArray<FoliageLayer> layers;
        layers.Add(MakeLayer("Forest"));
        Regenerate(registry, layers, FlatField(0.5f));
        ASSERT_GT(registry.GetGroups().Num(), 1);
        check();
        Regenerate(registry, layers, HalfSteepField());
        check();
        registry.Clear();
        check();
    }

    TEST(FoliageInstanceIdentity, PreparedGenerationMatchesTheRealSynchronousGeneratorAndKeepsIds)
    {
        auto previous = Ref<FFoliageCanonicalState>::Create();
        auto input = Ref<FFoliageGenerationInput>::Create();
        input->Layers = { MakeLayer("Grass"), MakeLayer("Flowers", 0.1f) };
        input->Heights = FlatField(0.5f);
        input->Resolution = kResolution;
        input->WorldSizeX = kWorldSizeX;
        input->WorldSizeZ = kWorldSizeZ;
        input->HeightScale = kHeightScale;
        input->Specs.SetNum(input->Layers.Num());
        Regenerate(previous->Registry, input->Layers, input->Heights);
        input->Previous = previous;
        const auto sourceEpoch = previous->Registry.GetRecordsEpoch();
        const auto output = PrepareFoliageGeneration(input);
        ASSERT_TRUE(output);
        EXPECT_TRUE(input->IdentityCopied.load());
        EXPECT_EQ(previous->Registry.GetRecordsEpoch(), sourceEpoch) << "the published registry must not be mutated";
        EXPECT_EQ(output->Canonical->Registry.GetCensus(), previous->Registry.GetCensus());
        EXPECT_EQ(LiveIds(output->Canonical->Registry), LiveIds(previous->Registry));
        EXPECT_EQ(output->Canonical->Registry.GetGeneration(), previous->Registry.GetGeneration());
        const auto& expected = previous->Registry.GetRecords();
        const auto& actual = output->Canonical->Registry.GetRecords();
        ASSERT_EQ(actual.Num(), expected.Num());
        for (i32 index = 0; index < actual.Num(); ++index)
        {
            EXPECT_EQ(actual[index].m_StateHash, expected[index].m_StateHash);
            const auto& row = output->Layers[actual[index].m_LayerIndex].Instances[actual[index].m_BufferIndex];
            EXPECT_FLOAT_EQ(row.RotationHeight.w, FoliageWindPhase(actual[index].m_Id));
            EXPECT_FLOAT_EQ(row.ColorAlpha.w, static_cast<f32>(actual[index].m_BufferIndex));
            const auto& table = output->Layers[actual[index].m_LayerIndex].CullTable.Words;
            ASSERT_GE(table.Num(), 12);
            const auto offset = 12u + table[2] + table[1] + actual[index].m_BufferIndex * 16u;
            ASSERT_GE(static_cast<u32>(table.Num()), offset + 16u);
            GPUScenePlant plant{};
            std::memcpy(&plant, table.GetData() + offset, sizeof(plant));
            EXPECT_EQ((static_cast<u64>(plant.Identity.y) << 32u) | plant.Identity.x, actual[index].m_Id);
            EXPECT_FLOAT_EQ(plant.PositionScale.y, row.PositionScale.y);
        }
    }

    TEST(FoliageInstanceIdentity, PreparationOwnsItsMaskSnapshotAndCancellationProducesNoPayload)
    {
        auto input = Ref<FFoliageGenerationInput>::Create();
        input->Layers = { MakeLayer("Grass") };
        input->Layers[0].SplatmapChannel = 0;
        input->Heights = FlatField(0.5f);
        input->Resolution = kResolution;
        input->WorldSizeX = kWorldSizeX;
        input->WorldSizeZ = kWorldSizeZ;
        input->HeightScale = kHeightScale;
        input->Specs.SetNum(1);
        FoliagePlacement::MaskSnapshot source;
        source.Resolution = 2;
        source.Planes[0].Init(255, 16);
        input->Masks = source;
        source.Planes[0].Init(0, 16);
        const auto output = PrepareFoliageGeneration(input);
        ASSERT_TRUE(output);
        EXPECT_GT(output->Canonical->Registry.GetRecords().Num(), 100);
        input->IdentityCopied.store(false);
        input->Cancelled.store(true);
        EXPECT_FALSE(PrepareFoliageGeneration(input));
        EXPECT_TRUE(input->IdentityCopied.load());
    }

    TEST(FoliageInstanceIdentity, DensityGrowthDerivesFromGeometryAndLeavesDisplacementPadsUnscaled)
    {
        FoliageBoundsProfile geometry;
        geometry.m_HalfExtentXZHeightScaled = 2.0f;
        geometry.m_MinY = -0.5f;
        geometry.m_MaxY = 3.0f;
        geometry.m_WindDisplacement = 0.75f;
        geometry.m_InteractionDisplacement = 1.25f;
        const auto original = geometry;
        for (const f32 scale : { 2.0f, 2.0f, 1.0f, 3.0f, 1.0f })
        {
            const auto grown = WithFoliageDensityGrowth(geometry, scale);
            const auto bounds = FoliageInstanceBounds(glm::vec3(0.0f), 1.0f, 1.0f, grown);
            EXPECT_FLOAT_EQ(bounds.Min.x, -2.0f * scale - 2.0f);
            EXPECT_FLOAT_EQ(bounds.Min.y, -0.5f * scale - 2.0f);
            EXPECT_FLOAT_EQ(bounds.Max.y, 3.0f * scale + 2.0f);
            EXPECT_TRUE(geometry == original);
        }
    }

    TEST(FoliageInstanceIdentity, ResidencyMetadataRefreshPreservesPlacementsAndMatchesFullGeneration)
    {
        const TArray<FoliageLayer> layers{ MakeLayer("Grass"), MakeLayer("Flowers", 0.1f) };
        const auto heights = FlatField(0.5f);
        FoliageInstanceRegistry registry;
        Regenerate(registry, layers, heights);
        const auto before = registry.GetRecords();
        const auto ids = LiveIds(registry);
        const auto initialGeneration = registry.GetGeneration();
        registry.BeginMetadataUpdate();
        EXPECT_FALSE(registry.UpdateLayerMetadata(0, layers[0], FoliageRepresentation::MeshCard, false, {}));
        EXPECT_EQ(registry.GetGeneration(), initialGeneration);
        EXPECT_TRUE(registry.UpdateLayerMetadata(0, layers[0], FoliageRepresentation::AuthoredMesh, false, {}));
        EXPECT_EQ(LiveIds(registry), ids);
        EXPECT_TRUE(registry.GetLastDelta().m_Added.IsEmpty());
        EXPECT_TRUE(registry.GetLastDelta().m_Retired.IsEmpty());
        EXPECT_EQ(registry.GetCensus().m_CanonicalInstances, before.Num());
        for (i32 index = 0; index < before.Num(); ++index)
        {
            const auto& row = registry.GetRecords()[index];
            EXPECT_EQ(row.m_Key, before[index].m_Key);
            EXPECT_EQ(row.m_BufferIndex, before[index].m_BufferIndex);
            EXPECT_EQ(registry.GetIdForBufferRow(row.m_LayerIndex, row.m_BufferIndex), row.m_Id);
            if (row.m_LayerIndex == 1)
                EXPECT_EQ(row.m_StateHash, before[index].m_StateHash);
        }
        registry.BeginMetadataUpdate();
        EXPECT_TRUE(registry.UpdateLayerMetadata(0, layers[0], FoliageRepresentation::MeshCard, true, {}));
        EXPECT_EQ(registry.GetCensus().m_UnsupportedVariants, 1u);
        EXPECT_EQ(registry.GetCensus().m_MeshCardInstances, registry.GetCensus().m_CanonicalInstances);
        registry.BeginMetadataUpdate();
        EXPECT_TRUE(registry.UpdateLayerMetadata(0, layers[0], FoliageRepresentation::MeshCard, false, {}));
        for (i32 index = 0; index < before.Num(); ++index)
            EXPECT_EQ(registry.GetRecords()[index].m_StateHash, before[index].m_StateHash);
    }

    TEST(FoliageInstanceIdentity, IdenticalRegenerationKeepsEveryId)
    {
        FoliageInstanceRegistry registry;
        const auto heights = FlatField(0.5f);
        const TArray<FoliageLayer> layers{ MakeLayer("Grass") };

        Regenerate(registry, layers, heights);
        ASSERT_GT(registry.GetRecords().Num(), 100u) << "fixture must place enough plants to be meaningful";
        const auto before = LiveIds(registry);

        const u64 generationBefore = registry.GetGeneration();
        Regenerate(registry, layers, heights);

        EXPECT_EQ(LiveIds(registry), before);
        EXPECT_TRUE(registry.GetLastDelta().m_Added.IsEmpty());
        EXPECT_TRUE(registry.GetLastDelta().m_Retired.IsEmpty());
        EXPECT_EQ(registry.GetLastDelta().m_Survived, before.size());
        // Nothing changed, so nothing is allowed to look like a change.
        EXPECT_EQ(registry.GetLastDelta().m_Updated, 0u);
        EXPECT_EQ(registry.GetGeneration(), generationBefore) << "an identical regeneration advanced the generation";
    }

    // ── Terrain ──────────────────────────────────────────────────────────

    TEST(FoliageInstanceIdentity, PreviousPoseFollowsPlacementAcrossReorderAndIsConsumedOnce)
    {
        FoliageInstanceRegistry registry;
        const TArray<FoliageLayer> layers{ MakeLayer("Grass") };
        Regenerate(registry, layers, FlatField(0.25f));
        const auto before = registry.GetRecords();
        ASSERT_GT(before.Num(), 1);
        for (const auto& record : before)
        {
            EXPECT_EQ(record.RasterRecord().Identity.z, 0u);
            EXPECT_FLOAT_EQ(record.RasterRecord().PreviousPositionScale.y, record.m_Position.y);
        }
        Regenerate(registry, layers, FlatField(0.75f), FoliageRepresentation::MeshCard, false, true);
        for (const auto& record : before)
        {
            const auto* after = registry.Find(record.m_Id);
            ASSERT_NE(after, nullptr);
            const auto plant = after->RasterRecord();
            EXPECT_EQ(plant.Identity.z, 1u);
            EXPECT_FLOAT_EQ(plant.PreviousPositionScale.x, record.m_Position.x);
            EXPECT_FLOAT_EQ(plant.PreviousPositionScale.y, record.m_Position.y);
            EXPECT_FLOAT_EQ(plant.PreviousPositionScale.z, record.m_Position.z);
            EXPECT_GT(plant.PositionScale.y, plant.PreviousPositionScale.y);
        }
        Regenerate(registry, layers, FlatField(0.75f));
        for (const auto& record : registry.GetRecords())
            EXPECT_FLOAT_EQ(record.RasterRecord().PreviousPositionScale.y, record.m_Position.y);
    }

    TEST(FoliageInstanceIdentity, SculptKeepsIdentityAndMovesPosition)
    {
        FoliageInstanceRegistry registry;
        const TArray<FoliageLayer> layers{ MakeLayer("Grass") };

        Regenerate(registry, layers, FlatField(0.5f));
        const auto before = LiveIds(registry);
        const FoliageInstanceId sample = *before.begin();
        const f32 yBefore = registry.Find(sample)->m_Position.y;

        // A uniform lift: every cell still qualifies (the field stays flat), so
        // the same plants exist at a new height.
        const u64 generationBefore = registry.GetGeneration();
        Regenerate(registry, layers, FlatField(0.75f));

        EXPECT_EQ(LiveIds(registry), before) << "a sculpt that keeps a placement must keep its id";
        EXPECT_TRUE(registry.GetLastDelta().m_Retired.IsEmpty());
        // ...but every one of them MOVED, and a consumer caching bounds has to
        // be told: same ids, new generation.
        EXPECT_EQ(registry.GetLastDelta().m_Updated, before.size());
        EXPECT_GT(registry.GetGeneration(), generationBefore) << "a sculpt that moved every plant did not advance the generation";

        const auto* after = registry.Find(sample);
        ASSERT_NE(after, nullptr);
        EXPECT_FLOAT_EQ(after->m_Position.y, 0.75f * kHeightScale);
        EXPECT_GT(after->m_Position.y, yBefore);
        // The record's bounds followed the plant rather than going stale.
        EXPECT_FLOAT_EQ(after->m_LocalBounds.Min.y, after->m_Position.y);
    }

    TEST(FoliageInstanceIdentity, SteepeningRetiresOnlyTheCellsThatStopQualifying)
    {
        FoliageInstanceRegistry registry;
        const TArray<FoliageLayer> layers{ MakeLayer("Grass") };

        Regenerate(registry, layers, FlatField(0.5f));
        const auto before = LiveIds(registry);

        Regenerate(registry, layers, HalfSteepField());
        const auto after = LiveIds(registry);

        ASSERT_LT(after.size(), before.size()) << "the ramp must reject some cells";
        ASSERT_FALSE(after.empty()) << "the flat half must keep placing";

        // Survivors are a strict subset of the old set: nothing new was issued,
        // because no cell that was rejected before started qualifying.
        for (const auto id : after)
        {
            EXPECT_TRUE(before.contains(id)) << "id " << id << " should have survived, not been re-issued";
        }
        for (const auto id : registry.GetLastDelta().m_Retired)
        {
            EXPECT_TRUE(registry.IsRetired(id));
            EXPECT_FALSE(registry.IsLive(id));
        }
        EXPECT_EQ(before.size() - after.size(), registry.GetLastDelta().m_Retired.Num());
    }

    TEST(FoliageInstanceIdentity, TerrainTransformUpdatesWorldBoundsWithoutInvalidating)
    {
        FoliageInstanceRegistry registry;
        const TArray<FoliageLayer> layers{ MakeLayer("Grass") };
        Regenerate(registry, layers, FlatField(0.5f));

        const auto before = LiveIds(registry);
        const u64 generationBefore = registry.GetGeneration();
        ASSERT_FALSE(registry.GetGroups().IsEmpty());
        const BoundingBox worldBefore = registry.GetGroups()[0].m_WorldBounds;
        const BoundingBox localBefore = registry.GetGroups()[0].m_LocalBounds;

        const glm::mat4 moved = glm::translate(glm::mat4(1.0f), glm::vec3(1000.0f, 5.0f, -250.0f));
        registry.SetTerrainTransform(moved);

        EXPECT_EQ(LiveIds(registry), before) << "a terrain that moves takes its plants with it";
        EXPECT_EQ(registry.GetGeneration(), generationBefore) << "moving the terrain is not a reconcile";

        const auto& group = registry.GetGroups()[0];
        // Terrain-local truth is untouched; only the cached world bounds moved.
        EXPECT_FLOAT_EQ(group.m_LocalBounds.Min.x, localBefore.Min.x);
        EXPECT_FLOAT_EQ(group.m_WorldBounds.Min.x, worldBefore.Min.x + 1000.0f);
        EXPECT_FLOAT_EQ(group.m_WorldBounds.Min.z, worldBefore.Min.z - 250.0f);
    }

    // ── Layer editing ────────────────────────────────────────────────────

    TEST(FoliageInstanceIdentity, AttributeOnlyEditKeepsEveryId)
    {
        FoliageInstanceRegistry registry;
        const auto heights = FlatField(0.5f);
        TArray<FoliageLayer> layers{ MakeLayer("Grass") };

        Regenerate(registry, layers, heights);
        const auto before = LiveIds(registry);

        // None of these touch the cell -> XZ mapping.
        layers[0].BaseColor = glm::vec3(0.9f, 0.1f, 0.2f);
        layers[0].WindStrength = 2.5f;
        layers[0].ViewDistance = 250.0f;
        const u64 generationBefore = registry.GetGeneration();
        Regenerate(registry, layers, heights);

        EXPECT_EQ(LiveIds(registry), before);
        EXPECT_TRUE(registry.GetLastDelta().m_Retired.IsEmpty());
        // The tint is part of the material, so every plant's state changed
        // while its identity did not: an update, and a new generation.
        EXPECT_EQ(registry.GetLastDelta().m_Updated, before.size());
        EXPECT_GT(registry.GetGeneration(), generationBefore);

        // The material association followed the edit rather than going stale.
        const auto* record = registry.Find(*before.begin());
        ASSERT_NE(record, nullptr);
        const auto* material = registry.GetMaterial(record->m_MaterialKey);
        ASSERT_NE(material, nullptr);
        EXPECT_FLOAT_EQ(material->m_BaseColor.r, 0.9f);
    }

    TEST(FoliageInstanceIdentity, DensityChangeRetiresEveryIdInThatLayer)
    {
        FoliageInstanceRegistry registry;
        const auto heights = FlatField(0.5f);
        TArray<FoliageLayer> layers{ MakeLayer("Grass", 0.25f) };

        Regenerate(registry, layers, heights);
        const auto before = LiveIds(registry);

        // Density changes the grid spacing, so cell (ix, iz) is a different
        // place. These are different plants and must not inherit ids.
        layers[0].Density = 1.0f;
        Regenerate(registry, layers, heights);
        const auto after = LiveIds(registry);

        for (const auto id : after)
        {
            EXPECT_FALSE(before.contains(id)) << "id " << id << " was reused for a plant in a new place";
        }
        for (const auto id : before)
        {
            EXPECT_TRUE(registry.IsRetired(id));
        }
        EXPECT_EQ(registry.GetLastDelta().m_Survived, 0u);
        EXPECT_EQ(registry.GetLastDelta().m_Retired.Num(), before.size());
    }

    TEST(FoliageInstanceIdentity, DisablingALayerRetiresOnlyItsInstances)
    {
        FoliageInstanceRegistry registry;
        const auto heights = FlatField(0.5f);
        TArray<FoliageLayer> layers{ MakeLayer("Grass"), MakeLayer("Flowers") };

        Regenerate(registry, layers, heights);
        std::set<FoliageInstanceId> grassBefore;
        std::set<FoliageInstanceId> flowersBefore;
        for (const auto& record : registry.GetRecords())
        {
            (record.m_LayerIndex == 0 ? grassBefore : flowersBefore).insert(record.m_Id);
        }
        ASSERT_FALSE(grassBefore.empty());
        ASSERT_FALSE(flowersBefore.empty());

        layers[1].Enabled = false;
        Regenerate(registry, layers, heights);

        EXPECT_EQ(LiveIds(registry), grassBefore) << "the untouched layer must be unaffected";
        for (const auto id : flowersBefore)
        {
            EXPECT_TRUE(registry.IsRetired(id));
        }
    }

    TEST(FoliageInstanceIdentity, DisablingALayerDoesNotDisturbASameNamedSibling)
    {
        // A layer's stable key is (name, ordinal-among-same-name). Counting the
        // ordinal over only the layers that EMIT made the second "Grass" slide
        // onto the first one's key the moment the first was disabled, silently
        // retiring and reissuing every id it owned.
        FoliageInstanceRegistry registry;
        const auto heights = FlatField(0.5f);
        TArray<FoliageLayer> layers{ MakeLayer("Grass"), MakeLayer("Grass", 0.16f) };

        Regenerate(registry, layers, heights);
        std::set<FoliageInstanceId> secondBefore;
        for (const auto& record : registry.GetRecords())
        {
            if (record.m_LayerIndex == 1)
            {
                secondBefore.insert(record.m_Id);
            }
        }
        ASSERT_FALSE(secondBefore.empty());

        layers[0].Enabled = false;
        Regenerate(registry, layers, heights);

        EXPECT_EQ(LiveIds(registry), secondBefore)
            << "disabling one layer must not renumber its same-named sibling";
        EXPECT_EQ(registry.GetLastDelta().m_Survived, secondBefore.size());
    }

    TEST(FoliageInstanceIdentity, ReEnablingALayerPlacesItAgain)
    {
        FoliageInstanceRegistry registry;
        const auto heights = FlatField(0.5f);
        TArray<FoliageLayer> layers{ MakeLayer("Grass") };

        Regenerate(registry, layers, heights);
        const auto before = LiveIds(registry);

        layers[0].Enabled = false;
        Regenerate(registry, layers, heights);
        ASSERT_TRUE(registry.GetRecords().IsEmpty());

        layers[0].Enabled = true;
        Regenerate(registry, layers, heights);

        EXPECT_EQ(registry.GetRecords().Num(), before.size()) << "the plants must come back";
        for (const auto id : LiveIds(registry))
        {
            EXPECT_FALSE(before.contains(id)) << "a re-enabled layer must not revive retired ids";
        }
    }

    // ── Removal ──────────────────────────────────────────────────────────

    TEST(FoliageInstanceIdentity, RemovingALayerRetiresOnlyItsInstances)
    {
        FoliageInstanceRegistry registry;
        const auto heights = FlatField(0.5f);
        TArray<FoliageLayer> layers{ MakeLayer("Grass"), MakeLayer("Flowers") };

        Regenerate(registry, layers, heights);
        std::set<FoliageInstanceId> grassBefore;
        for (const auto& record : registry.GetRecords())
        {
            if (record.m_LayerIndex == 0)
            {
                grassBefore.insert(record.m_Id);
            }
        }
        const auto allBefore = LiveIds(registry);

        layers.Pop();
        Regenerate(registry, layers, heights);

        EXPECT_EQ(LiveIds(registry), grassBefore);
        EXPECT_EQ(registry.GetLastDelta().m_Retired.Num(), allBefore.size() - grassBefore.size());
    }

    TEST(FoliageInstanceIdentity, ClearRetiresEverythingAndNeverReusesAnId)
    {
        FoliageInstanceRegistry registry;
        const auto heights = FlatField(0.5f);
        const TArray<FoliageLayer> layers{ MakeLayer("Grass") };

        Regenerate(registry, layers, heights);
        const auto before = LiveIds(registry);
        ASSERT_FALSE(before.empty());

        registry.Clear();
        EXPECT_TRUE(registry.GetRecords().IsEmpty());
        EXPECT_TRUE(registry.GetGroups().IsEmpty());
        EXPECT_EQ(registry.GetCensus(), FoliageCensus{})
            << "a cleared system must stop reporting a census it no longer has";
        for (const auto id : before)
        {
            EXPECT_TRUE(registry.IsRetired(id));
        }

        // Rebuilding the identical scene issues FRESH ids: the registry has no
        // way to know these are "the same" plants across a teardown, and
        // guessing would be the silent reuse the id scheme exists to prevent.
        Regenerate(registry, layers, heights);
        for (const auto id : LiveIds(registry))
        {
            EXPECT_FALSE(before.contains(id)) << "id " << id << " survived a Clear()";
        }
    }

    // ── Identity is not the buffer row ───────────────────────────────────

    TEST(FoliageInstanceIdentity, IdsAreIndependentOfInstanceBufferOrder)
    {
        FoliageInstanceRegistry registry;
        const auto heights = FlatField(0.5f);
        const TArray<FoliageLayer> layers{ MakeLayer("Grass") };

        Regenerate(registry, layers, heights);
        const auto before = LiveIds(registry);
        const FoliageInstanceId firstRowBefore = registry.GetIdForBufferRow(0, 0);
        ASSERT_NE(firstRowBefore, kInvalidFoliageInstanceId);

        // Same plants, emitted into the buffer back to front.
        Regenerate(registry, layers, heights, FoliageRepresentation::MeshCard, false, /*reverseBufferOrder=*/true);

        EXPECT_EQ(LiveIds(registry), before) << "row order must not touch identity";
        EXPECT_TRUE(registry.GetLastDelta().m_Retired.IsEmpty());
        EXPECT_NE(registry.GetIdForBufferRow(0, 0), firstRowBefore)
            << "the fixture must actually have reordered the buffer";

        // The row -> id map still agrees with the records after the shuffle.
        for (const auto& record : registry.GetRecords())
        {
            EXPECT_EQ(registry.GetIdForBufferRow(record.m_LayerIndex, record.m_BufferIndex), record.m_Id);
        }
    }

    TEST(FoliageInstanceIdentity, PlacementKeyRoundTripsToItsId)
    {
        FoliageInstanceRegistry registry;
        Regenerate(registry, { MakeLayer("Grass") }, FlatField(0.5f));

        for (const auto& record : registry.GetRecords())
        {
            EXPECT_EQ(registry.FindByPlacement(record.m_Key), record.m_Id);
        }
        EXPECT_EQ(registry.FindByPlacement(FoliagePlacementKey{}), kInvalidFoliageInstanceId);
    }

    // A clearing takes out long runs of cells and undo brings them back. Every
    // generation is compared with a map of what the one before it held.
    TEST(FoliageInstanceIdentity, RunsOfCellsRetireAndReturnWithoutDisturbingTheirNeighbours)
    {
        using Cell = std::pair<u32, u32>; // layer * 100 + z, x
        const TArray<FoliageLayer> layers{ MakeLayer("Pine"), MakeLayer("Larch") };
        FoliageInstanceRegistry registry;
        std::map<Cell, FoliageInstanceId> previous;
        FoliageInstanceId newest = kInvalidFoliageInstanceId;

        const auto check = [&](std::string_view what, const auto& keeps, bool backwards)
        {
            SCOPED_TRACE(what);
            registry.BeginGeneration(layers);
            for (u32 layer = 0; layer < 2u; ++layer)
            {
                std::vector<Cell> cells;
                for (u32 z = 0; z < 20u; ++z)
                    for (u32 x = 0; x < 30u; ++x)
                        if (keeps(layer, x, z))
                            cells.emplace_back(z, x);
                if (backwards)
                    std::ranges::reverse(cells);
                registry.BeginLayer(layer, layers[static_cast<i32>(layer)], FoliagePlacement::SeedForLayer(layer), 2.0f, 60.0f, 40.0f,
                                    FoliageRepresentation::MeshCard, false);
                for (u32 row = 0; row < static_cast<u32>(cells.size()); ++row)
                {
                    FoliageInstanceData data{};
                    data.PositionScale = glm::vec4(2.0f * static_cast<f32>(cells[row].second), 0.0f, 2.0f * static_cast<f32>(cells[row].first), 1.0f);
                    registry.AddInstance(cells[row].second, cells[row].first, data, row);
                }
                registry.EndLayer();
            }
            registry.EndGeneration();

            std::map<Cell, FoliageInstanceId> now;
            u32 survived = 0;
            for (const auto& record : registry.GetRecords())
            {
                const Cell cell{ record.m_LayerIndex * 100u + record.m_Key.m_CellZ, record.m_Key.m_CellX };
                EXPECT_TRUE(now.emplace(cell, record.m_Id).second);
                if (const auto it = previous.find(cell); it != previous.end())
                {
                    EXPECT_EQ(record.m_Id, it->second);
                    EXPECT_TRUE(record.m_Survived);
                    previous.erase(it);
                    ++survived;
                }
                else
                {
                    EXPECT_GT(record.m_Id, newest) << "a retired id came back";
                }
                EXPECT_EQ(registry.FindByPlacement(record.m_Key), record.m_Id);
                const auto* found = registry.Find(record.m_Id);
                EXPECT_EQ(found, &record);
            }
            std::vector<FoliageInstanceId> retired;
            for (const auto& [cell, id] : previous)
            {
                retired.push_back(id);
                EXPECT_FALSE(registry.IsLive(id));
            }
            std::ranges::sort(retired);
            const auto& delta = registry.GetLastDelta();
            EXPECT_EQ(std::vector<FoliageInstanceId>(delta.m_Retired.begin(), delta.m_Retired.end()), retired);
            EXPECT_EQ(delta.m_Survived, survived);
            for (const auto& [cell, id] : now)
                newest = std::max(newest, id);
            previous = std::move(now);
        };

        const auto all = [](u32, u32, u32)
        { return true; };
        const auto lane = [](u32 layer, u32 x, u32 z)
        { return z < 5u || z > 9u || (layer == 1u && x < 3u); };
        const auto scattered = [](u32 layer, u32 x, u32 z)
        { return (x + z + layer) % 7u != 0u && x != 0u; };
        check("the whole forest", all, false);
        check("a lane", lane, false);
        check("the lane is taken back", all, false);
        check("scattered cells", scattered, false);
        check("the lane, in the opposite order", lane, true);
        check("everything, in the opposite order", all, true);
        check("nothing", [](u32, u32, u32)
              { return false; }, false);
        check("everything again", all, false);
    }

    TEST(FoliageInstanceIdentity, APlantWithoutAPlaceGetsItsOwnGroup)
    {
        constexpr f32 kNaN = std::numeric_limits<f32>::quiet_NaN();
        constexpr f32 kHuge = std::numeric_limits<f32>::max();
        const TArray<FoliageLayer> layers{ MakeLayer("Pine") };
        const std::array positions{ glm::vec2(0.0f), glm::vec2(kNaN, 0.0f), glm::vec2(2.0f, 0.0f), glm::vec2(0.0f, -kHuge), glm::vec2(500.0f, 0.0f) };
        FoliageInstanceRegistry registry;
        registry.BeginGeneration(layers);
        registry.BeginLayer(0u, layers[0], FoliagePlacement::SeedForLayer(0u), 2.0f, 60.0f, 40.0f, FoliageRepresentation::MeshCard, false);
        for (u32 row = 0; row < static_cast<u32>(positions.size()); ++row)
        {
            FoliageInstanceData data{};
            data.PositionScale = glm::vec4(positions[row].x, 0.0f, positions[row].y, 1.0f);
            registry.AddInstance(row, 0u, data, row);
        }
        registry.EndLayer();
        registry.EndGeneration();

        ASSERT_EQ(registry.GetGroups().Num(), 3);
        const auto& records = registry.GetRecords();
        EXPECT_EQ(records[0].m_GroupIndex, records[2].m_GroupIndex);
        EXPECT_EQ(records[1].m_GroupIndex, records[3].m_GroupIndex);
        EXPECT_NE(records[0].m_GroupIndex, records[1].m_GroupIndex);
        EXPECT_NE(records[4].m_GroupIndex, records[1].m_GroupIndex);
        const auto& bounds = registry.GetGroups()[static_cast<i32>(records[0].m_GroupIndex)].m_LocalBounds;
        EXPECT_TRUE(std::isfinite(bounds.Min.x) && std::isfinite(bounds.Max.z));
    }

    // The rows are placed in parallel and the clearings are tested last. Neither
    // may show: the plants come in cell order, and a clearing only takes plants away.
    TEST(FoliageInstanceIdentity, ClearingsOnlyRemovePlantsAndKeepTheCellOrder)
    {
        auto layer = MakeLayer("Pine", 1.0f);
        layer.ClumpStrength = 0.6f;
        FoliagePlacement::MaskSnapshot masks;
        TArray<FoliagePlacement::Placement> whole;
        FoliagePlacement::GenerateLayer(layer, 3, HalfSteepField(), kResolution, masks, kWorldSizeX, kWorldSizeZ, kHeightScale, whole);
        masks.Clearings.Add({ .From = { 5.0f, 5.0f }, .To = { 40.0f, 50.0f }, .Width = 9.0f });
        TArray<FoliagePlacement::Placement> cut;
        FoliagePlacement::GenerateLayer(layer, 3, HalfSteepField(), kResolution, masks, kWorldSizeX, kWorldSizeZ, kHeightScale, cut);
        ASSERT_GT(whole.Num(), 100);
        ASSERT_LT(cut.Num(), whole.Num());

        i32 next = 0;
        for (i32 i = 0; i < whole.Num(); ++i)
        {
            const auto& plant = whole[i];
            if (i > 0)
                EXPECT_LT(std::pair(whole[i - 1].m_CellZ, whole[i - 1].m_CellX), std::pair(plant.m_CellZ, plant.m_CellX));
            if (masks.Clearings[0].Contains({ plant.m_Row.PositionScale.x, plant.m_Row.PositionScale.z }))
                continue;
            ASSERT_LT(next, cut.Num());
            EXPECT_EQ(cut[next].m_CellX, plant.m_CellX);
            EXPECT_EQ(cut[next].m_CellZ, plant.m_CellZ);
            EXPECT_EQ(std::memcmp(&cut[next].m_Row, &plant.m_Row, sizeof(plant.m_Row)), 0);
            ++next;
        }
        EXPECT_EQ(next, cut.Num());
    }

    // ── Spatial groups ───────────────────────────────────────────────────

    TEST(FoliageInstanceIdentity, GroupsCoverEveryInstanceAndBoundEachOne)
    {
        FoliageInstanceRegistry registry;
        Regenerate(registry, { MakeLayer("Grass"), MakeLayer("Flowers") }, FlatField(0.5f));

        ASSERT_FALSE(registry.GetGroups().IsEmpty());

        sizet grouped = 0;
        for (const auto& group : registry.GetGroups())
        {
            grouped += group.m_Instances.Num();
            EXPECT_EQ(group.m_RepresentedCount + group.m_UnsupportedCount, group.m_Instances.Num());

            for (const auto id : group.m_Instances)
            {
                const auto* record = registry.Find(id);
                ASSERT_NE(record, nullptr);
                EXPECT_EQ(record->m_LayerIndex, group.m_LayerIndex) << "groups must not span layers";

                // The group's bounds actually contain the plant.
                EXPECT_LE(group.m_LocalBounds.Min.x, record->m_LocalBounds.Min.x);
                EXPECT_LE(group.m_LocalBounds.Min.y, record->m_LocalBounds.Min.y);
                EXPECT_LE(group.m_LocalBounds.Min.z, record->m_LocalBounds.Min.z);
                EXPECT_GE(group.m_LocalBounds.Max.x, record->m_LocalBounds.Max.x);
                EXPECT_GE(group.m_LocalBounds.Max.y, record->m_LocalBounds.Max.y);
                EXPECT_GE(group.m_LocalBounds.Max.z, record->m_LocalBounds.Max.z);
            }
        }
        EXPECT_EQ(grouped, registry.GetRecords().Num()) << "every instance belongs to exactly one group";

        // And the record's own back-pointer agrees.
        for (const auto& record : registry.GetRecords())
        {
            ASSERT_LT(record.m_GroupIndex, registry.GetGroups().Num());
            const auto& group = registry.GetGroups()[record.m_GroupIndex];
            EXPECT_NE(std::ranges::find(group.m_Instances, record.m_Id), group.m_Instances.end());
        }
    }

    TEST(FoliageInstanceIdentity, GroupQueryFindsTheGroupHoldingAKnownInstance)
    {
        FoliageInstanceRegistry registry;
        Regenerate(registry, { MakeLayer("Grass") }, FlatField(0.5f));
        ASSERT_FALSE(registry.GetRecords().IsEmpty());

        const auto& record = registry.GetRecords()[0];
        const auto& owning = registry.GetGroups()[record.m_GroupIndex];

        const auto hits = registry.FindGroupsInWorldBounds(owning.m_WorldBounds);
        EXPECT_NE(std::ranges::find(hits, record.m_GroupIndex), hits.end());

        // A box far outside the terrain matches nothing.
        const BoundingBox elsewhere(glm::vec3(10000.0f), glm::vec3(10100.0f));
        EXPECT_TRUE(registry.FindGroupsInWorldBounds(elsewhere).IsEmpty());
    }

    // ── Representation census ────────────────────────────────────────────

    TEST(FoliageInstanceIdentity, CensusCountsRepresentationAndNamesUnsupportedVariants)
    {
        FoliageInstanceRegistry registry;
        const auto heights = FlatField(0.5f);
        const TArray<FoliageLayer> layers{ MakeLayer("Grass") };

        Regenerate(registry, layers, heights, FoliageRepresentation::MeshCard);
        {
            const auto& census = registry.GetCensus();
            EXPECT_EQ(census.m_CanonicalInstances, registry.GetRecords().Num());
            EXPECT_EQ(census.m_MeshCardInstances, census.m_CanonicalInstances);
            EXPECT_EQ(census.m_ImpostorInstances, 0u);
            EXPECT_EQ(census.m_UnsupportedInstances, 0u);
            EXPECT_EQ(census.m_UnsupportedVariants, 0u);
            EXPECT_EQ(census.m_SpatialGroups, registry.GetGroups().Num());
        }

        Regenerate(registry, layers, heights, FoliageRepresentation::Impostor);
        {
            const auto& census = registry.GetCensus();
            EXPECT_EQ(census.m_ImpostorInstances, census.m_CanonicalInstances);
            EXPECT_EQ(census.m_MeshCardInstances, 0u);
        }

        // A layer that asked for an impostor and did not get one still draws as
        // a card, so its instances stay MeshCard — but the VARIANT is counted,
        // not silently dropped.
        Regenerate(registry, layers, heights, FoliageRepresentation::MeshCard, /*impostorUnavailable=*/true);
        {
            const auto& census = registry.GetCensus();
            EXPECT_EQ(census.m_MeshCardInstances, census.m_CanonicalInstances);
            EXPECT_EQ(census.m_UnsupportedVariants, 1u);
        }

        Regenerate(registry, layers, heights, FoliageRepresentation::Unsupported);
        {
            const auto& census = registry.GetCensus();
            EXPECT_EQ(census.m_UnsupportedInstances, census.m_CanonicalInstances);
            EXPECT_GT(census.m_UnsupportedInstances, 0u);
            for (const auto& group : registry.GetGroups())
            {
                EXPECT_EQ(group.m_RepresentedCount, 0u);
            }
        }
    }

    TEST(FoliageInstanceIdentity, MaterialsAreInternedPerDistinctDescriptor)
    {
        FoliageInstanceRegistry registry;
        const auto heights = FlatField(0.5f);

        // Two layers that differ only by name share nothing about placement but
        // DO have different albedo paths, so two descriptors.
        Regenerate(registry, { MakeLayer("Grass"), MakeLayer("Flowers") }, heights);
        EXPECT_EQ(registry.GetMaterials().Num(), 2u);

        std::set<FoliageMaterialKey> keysByLayer[2];
        for (const auto& record : registry.GetRecords())
        {
            keysByLayer[record.m_LayerIndex].insert(record.m_MaterialKey);
        }
        EXPECT_EQ(keysByLayer[0].size(), 1u) << "one layer, one material";
        EXPECT_EQ(keysByLayer[1].size(), 1u);
        EXPECT_NE(*keysByLayer[0].begin(), *keysByLayer[1].begin());
    }
} // namespace OloEngine::Tests
