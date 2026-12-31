// OLO_TEST_LAYER: L3
//
// Incremental forest canopy, foliage clearing/height edits, and terrain quadtree
// region updates (issue #2233): verifies that interior edits do not repaint
// surrounding horizon maps even when an old clearing crosses the terrain edge,
// and that incremental edits match a full rebuild over several edits and undos.
#include "OloEnginePCH.h"

#include "OloEngine/Math/Math.h"
#include "OloEngine/Terrain/Foliage/FoliageClearingEdit.h"
#include "OloEngine/Terrain/Foliage/FoliageGeneration.h"
#include "OloEngine/Terrain/Foliage/FoliageInstanceRegistry.h"
#include "OloEngine/Terrain/Foliage/FoliageKinds.h"
#include "OloEngine/Terrain/Foliage/FoliagePlacement.h"
#include "OloEngine/Terrain/Foliage/FoliageRenderer.h"
#include "OloEngine/Terrain/Foliage/FoliageTreeTable.h"
#include "OloEngine/Terrain/Foliage/ForestCanopy.h"
#include "OloEngine/Terrain/TerrainData.h"
#include "OloEngine/Terrain/TerrainGenerator.h"
#include "OloEngine/Terrain/TerrainMaterial.h"
#include "OloEngine/Terrain/TerrainQuadtree.h"
#include "OloEngine/Terrain/TerrainTile.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <random>
#include <set>
#include <tuple>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    namespace
    {
        constexpr f32 kExtent = 512.0f;
        constexpr f32 kHeightScale = 120.0f;
        constexpr u32 kResolution = 129;

        [[nodiscard]] TArray<f32> MakeSlopedHeights(u32 resolution)
        {
            TArray<f32> heights;
            heights.SetNumUninitialized(static_cast<i32>(resolution * resolution));
            const f32 inv = 1.0f / static_cast<f32>(resolution - 1u);
            for (u32 z = 0; z < resolution; ++z)
            {
                for (u32 x = 0; x < resolution; ++x)
                {
                    const f32 u = static_cast<f32>(x) * inv;
                    const f32 v = static_cast<f32>(z) * inv;
                    heights[static_cast<i32>(z * resolution + x)] =
                        0.25f + 0.35f * v + 0.05f * std::sin(u * 6.283185f) * std::cos(v * 6.283185f);
                }
            }
            return heights;
        }

        [[nodiscard]] TArray<FoliageLayer> MakeForestLayers()
        {
            TArray<FoliageLayer> authored;
            FoliageLayer spruce;
            spruce.Name = "Spruce";
            spruce.Enabled = true;
            spruce.FollowsForest = true;
            spruce.Density = 0.015f;
            spruce.MinScale = 0.8f;
            spruce.MaxScale = 1.2f;
            spruce.MinHeight = 10.0f;
            spruce.MaxHeight = 16.0f;
            spruce.BaseColor = { 0.22f, 0.38f, 0.20f };
            spruce.MaxSlopeAngle = 60.0f;
            spruce.MinAltitude = 0.0f;
            spruce.MaxAltitude = 1000.0f;
            authored.Add(spruce);
            return FoliageKinds::Expand(authored);
        }

        [[nodiscard]] FoliageBoundsProfile DefaultProfile()
        {
            FoliageBoundsProfile profile;
            profile.m_HalfExtentXZ = 0.5f;
            profile.m_MinY = 0.0f;
            profile.m_MaxY = 1.0f;
            return profile;
        }

        [[nodiscard]] Ref<FFoliageGenerationPayload> BuildFullForest(const TArray<FoliageLayer>& layers, const TArray<f32>& heights,
                                                                     u32 resolution, const FoliagePlacement::MaskSnapshot& masks)
        {
            auto input = Ref<FFoliageGenerationInput>::Create();
            input->Layers = layers;
            input->Heights = heights;
            input->Masks = masks;
            input->Resolution = resolution;
            input->WorldSizeX = kExtent;
            input->WorldSizeZ = kExtent;
            input->HeightScale = kHeightScale;
            const FoliageBoundsProfile profile = DefaultProfile();
            for (i32 i = 0; i < layers.Num(); ++i)
            {
                FFoliageGenerationLayerSpec spec;
                spec.BoundsProfile = profile;
                spec.Representation = FoliageRepresentation::MeshCard;
                input->Specs.Add(spec);
            }
            auto payload = PrepareFoliageGeneration(input);
            EXPECT_TRUE(payload && payload->Canonical && payload->Table);
            return payload;
        }

        using CellKey = std::tuple<u32, u32, u32>;

        [[nodiscard]] std::map<CellKey, FoliageInstanceRecord> RecordsByCell(const FoliageInstanceRegistry& registry)
        {
            std::map<CellKey, FoliageInstanceRecord> map;
            for (const auto& record : registry.GetRecords())
                EXPECT_TRUE(map.emplace(CellKey{ record.m_LayerIndex, record.m_Key.m_CellX, record.m_Key.m_CellZ }, record).second);
            return map;
        }

        void ExpectSameForest(const FFoliageGenerationPayload& incremental, const FFoliageGenerationPayload& full)
        {
            const auto incMap = RecordsByCell(incremental.Canonical->Registry);
            const auto fullMap = RecordsByCell(full.Canonical->Registry);
            ASSERT_EQ(incMap.size(), fullMap.size());
            for (const auto& [cell, expected] : fullMap)
            {
                const auto it = incMap.find(cell);
                ASSERT_NE(it, incMap.end());
                EXPECT_TRUE(Math::BitwiseEqual(it->second.m_Position, expected.m_Position));
                EXPECT_TRUE(Math::BitwiseEqual(it->second.m_Scale, expected.m_Scale));
                EXPECT_TRUE(Math::BitwiseEqual(it->second.m_Height, expected.m_Height));
                EXPECT_TRUE(Math::BitwiseEqual(it->second.m_Rotation, expected.m_Rotation));
                EXPECT_EQ(it->second.m_StateHash, expected.m_StateHash);
            }
            EXPECT_EQ(incremental.Canonical->Registry.GetCensus(), full.Canonical->Registry.GetCensus());
            EXPECT_EQ(incremental.Table->GetHeader().PlantCount, full.Table->GetHeader().PlantCount);
        }
    } // namespace

    TEST(KestrelForestEdit, InteriorClearingWithOldExteriorRoadReachesNoSurroundingTile)
    {
        const glm::vec3 dims(10000.0f, 10000.0f, 1200.0f);
        const f32 crownReach = 25.0f;
        const ForestCorridor valleyRoad{ { -400.0f, 5000.0f }, { 1500.0f, 5000.0f }, 30.0f };
        const ForestCorridor interiorPiste{ { 3000.0f, 3000.0f }, { 4800.0f, 4200.0f }, 40.0f };
        const ForestCorridor eastEdgeRun{ { 9800.0f, 4000.0f }, { 10300.0f, 4200.0f }, 30.0f };

        const TArray<ForestCorridor> base{ valleyRoad };
        const TArray<ForestCorridor> withPiste{ valleyRoad, interiorPiste };
        const TArray<ForestCorridor> withEastRun{ valleyRoad, interiorPiste, eastEdgeRun };

        // Baseline: the old road already crosses the terrain edge.
        EXPECT_TRUE(ForestCanopy::ClearingReachesHorizon({ base.GetData(), static_cast<sizet>(base.Num()) }, dims));

        // Adding an interior piste changes only interior clearings: no horizon crossing, 0 of 48 tiles reached.
        const TArray<ForestCorridor> addedPiste =
            ForestCanopy::ChangedClearings({ base.GetData(), static_cast<sizet>(base.Num()) },
                                           { withPiste.GetData(), static_cast<sizet>(withPiste.Num()) });
        ASSERT_EQ(addedPiste.Num(), 1);
        EXPECT_FALSE(ForestCanopy::ClearingReachesHorizon({ addedPiste.GetData(), static_cast<sizet>(addedPiste.Num()) }, dims));

        u32 reachedOnInterior = 0;
        for (i32 sz = -3; sz <= 3; ++sz)
            for (i32 sx = -3; sx <= 3; ++sx)
                if ((sx != 0 || sz != 0) &&
                    ForestCanopy::ClearingReachesTile({ addedPiste.GetData(), static_cast<sizet>(addedPiste.Num()) }, { sx, sz }, dims, crownReach))
                    ++reachedOnInterior;
        EXPECT_EQ(reachedOnInterior, 0u);

        // Undoing the interior piste also reaches 0 of 48 surrounding tiles.
        const TArray<ForestCorridor> undonePiste =
            ForestCanopy::ChangedClearings({ withPiste.GetData(), static_cast<sizet>(withPiste.Num()) },
                                           { base.GetData(), static_cast<sizet>(base.Num()) });
        EXPECT_FALSE(ForestCanopy::ClearingReachesHorizon({ undonePiste.GetData(), static_cast<sizet>(undonePiste.Num()) }, dims));

        // Adding a clearing that crosses the east edge reaches ONLY tile (1, 0), not the other 47 tiles.
        const TArray<ForestCorridor> addedEast =
            ForestCanopy::ChangedClearings({ withPiste.GetData(), static_cast<sizet>(withPiste.Num()) },
                                           { withEastRun.GetData(), static_cast<sizet>(withEastRun.Num()) });
        EXPECT_TRUE(ForestCanopy::ClearingReachesHorizon({ addedEast.GetData(), static_cast<sizet>(addedEast.Num()) }, dims));
        u32 reachedOnEast = 0;
        for (i32 sz = -3; sz <= 3; ++sz)
            for (i32 sx = -3; sx <= 3; ++sx)
                if ((sx != 0 || sz != 0) &&
                    ForestCanopy::ClearingReachesTile({ addedEast.GetData(), static_cast<sizet>(addedEast.Num()) }, { sx, sz }, dims, crownReach))
                {
                    ++reachedOnEast;
                    EXPECT_EQ(glm::ivec2(sx, sz), glm::ivec2(1, 0));
                }
        EXPECT_EQ(reachedOnEast, 1u);
    }

    TEST(KestrelForestEdit, CentralCanopyRepaintEqualsFullOverEditsAndUndosWithExteriorRoad)
    {
        const TArray<f32> heights = MakeSlopedHeights(kResolution);
        const TArray<FoliageLayer> layers = MakeForestLayers();
        const glm::vec2 extent(kExtent, kExtent);
        constexpr u32 kMapSize = 512;

        const ForestCorridor oldRoad{ { -40.0f, 250.0f }, { 80.0f, 250.0f }, 16.0f };
        const ForestCorridor trailA{ { 140.0f, 120.0f }, { 340.0f, 260.0f }, 22.0f };
        const ForestCorridor trailB{ { 200.0f, 320.0f }, { 420.0f, 380.0f }, 18.0f };

        FoliagePlacement::MaskSnapshot masks;
        masks.Forest = ForestMask{};
        masks.Clearings.Add(oldRoad);

        TArray<TArray<FoliagePlacement::Placement>> placements;
        FoliageKinds::GenerateLayers(layers, heights, kResolution, masks, kExtent, kExtent, kHeightScale, placements);
        ForestImage incremental = ForestImage::FromTrees(kMapSize, extent, layers, placements,
                                                         { masks.Clearings.GetData(), static_cast<sizet>(masks.Clearings.Num()) });
        ASSERT_FALSE(incremental.Pixels.IsEmpty());

        const glm::vec2 sq = FoliagePlacement::ClearingChange(extent).GetSquare();
        const i32 crownSquares = static_cast<i32>(std::ceil(ForestCanopy::CrownReach(layers) / std::min(sq.x, sq.y)));

        const std::vector<TArray<ForestCorridor>> sequence = {
            { oldRoad, trailA },
            { oldRoad, trailA, trailB },
            { oldRoad, trailB },
            { oldRoad },
        };

        for (const auto& nextClearings : sequence)
        {
            FoliagePlacement::MaskSnapshot nextMasks = masks;
            nextMasks.Clearings = nextClearings;
            const auto change = FoliagePlacement::CompareClearings(masks, nextMasks, extent);
            FoliageKinds::GenerateLayers(layers, heights, kResolution, nextMasks, kExtent, kExtent, kHeightScale, placements);
            ASSERT_TRUE(incremental.Repaint(extent, layers, placements,
                                            { nextClearings.GetData(), static_cast<sizet>(nextClearings.Num()) },
                                            change, crownSquares));
            const ForestImage full = ForestImage::FromTrees(kMapSize, extent, layers, placements,
                                                            { nextClearings.GetData(), static_cast<sizet>(nextClearings.Num()) });
            EXPECT_EQ(incremental.Pixels, full.Pixels);
            masks = std::move(nextMasks);
        }
    }

    TEST(KestrelForestEdit, IncrementalClearingAndHeightEditsEqualFullRebuild)
    {
        const TArray<f32> baseHeights = MakeSlopedHeights(kResolution);
        const TArray<FoliageLayer> layers = MakeForestLayers();
        const glm::vec2 extent(kExtent, kExtent);
        const std::vector<FoliageBoundsProfile> profiles(static_cast<sizet>(layers.Num()), DefaultProfile());

        const ForestCorridor oldRoad{ { -40.0f, 250.0f }, { 80.0f, 250.0f }, 16.0f };
        const ForestCorridor trail{ { 150.0f, 150.0f }, { 320.0f, 260.0f }, 22.0f };

        FoliagePlacement::MaskSnapshot beforeMasks;
        beforeMasks.Forest = ForestMask{};
        beforeMasks.Clearings.Add(oldRoad);

        auto incremental = BuildFullForest(layers, baseHeights, kResolution, beforeMasks);
        ASSERT_TRUE(incremental && incremental->Canonical && incremental->Table);
        ASSERT_GT(incremental->Canonical->Registry.GetRecords().Num(), 200);

        // 1. Add an interior trail clearing while the old exterior road remains.
        FoliagePlacement::MaskSnapshot afterTrail = beforeMasks;
        afterTrail.Clearings.Add(trail);
        auto trailEdit = FFoliageClearingEdit::Prepare({
            .Layers = layers,
            .Heights = baseHeights,
            .Resolution = kResolution,
            .Extent = extent,
            .HeightScale = kHeightScale,
            .Before = beforeMasks,
            .After = afterTrail,
            .Edge = incremental->Edge,
            .Table = *incremental->Table,
            .Registry = incremental->Canonical->Registry,
        });
        ASSERT_TRUE(trailEdit.has_value());
        EXPECT_GT(trailEdit->GetRemoved(), 0u);
        trailEdit->Apply(layers, profiles, *incremental->Table, incremental->Canonical->Registry);
        ExpectSameForest(*incremental, *BuildFullForest(layers, baseHeights, kResolution, afterTrail));

        // 2. Apply a small local height edit (like levelling a building pad).
        TArray<f32> editedHeights = baseHeights;
        for (u32 z = 80; z < 88; ++z)
            for (u32 x = 80; x < 88; ++x)
                editedHeights[static_cast<i32>(z * kResolution + x)] += 0.002f;

        const f32 step = kExtent / static_cast<f32>(kResolution - 1u);
        const glm::vec4 heightRegion(78.0f * step, 78.0f * step, 89.0f * step, 89.0f * step);
        const auto idsBeforeHeight = RecordsByCell(incremental->Canonical->Registry);

        auto heightEdit = FFoliageClearingEdit::Prepare({
            .Layers = layers,
            .Heights = editedHeights,
            .Resolution = kResolution,
            .Extent = extent,
            .HeightScale = kHeightScale,
            .Before = afterTrail,
            .After = afterTrail,
            .Edge = incremental->Edge,
            .Table = *incremental->Table,
            .Registry = incremental->Canonical->Registry,
            .ExtraChangedRegion = heightRegion,
        });
        ASSERT_TRUE(heightEdit.has_value());
        EXPECT_GT(heightEdit->GetUpdated(), 0u);
        heightEdit->Apply(layers, profiles, *incremental->Table, incremental->Canonical->Registry);
        ExpectSameForest(*incremental, *BuildFullForest(layers, editedHeights, kResolution, afterTrail));

        // Surviving plants updated by the height edit keep their identity.
        for (const auto& [cell, record] : RecordsByCell(incremental->Canonical->Registry))
            if (const auto prev = idsBeforeHeight.find(cell); prev != idsBeforeHeight.end())
                EXPECT_EQ(record.m_Id, prev->second.m_Id);

        // 3. Undo both the height edit and the trail clearing.
        auto undoEdit = FFoliageClearingEdit::Prepare({
            .Layers = layers,
            .Heights = baseHeights,
            .Resolution = kResolution,
            .Extent = extent,
            .HeightScale = kHeightScale,
            .Before = afterTrail,
            .After = beforeMasks,
            .Edge = incremental->Edge,
            .Table = *incremental->Table,
            .Registry = incremental->Canonical->Registry,
            .ExtraChangedRegion = heightRegion,
        });
        ASSERT_TRUE(undoEdit.has_value());
        EXPECT_EQ(undoEdit->GetAdded(), trailEdit->GetRemoved());
        undoEdit->Apply(layers, profiles, *incremental->Table, incremental->Canonical->Registry);
        ExpectSameForest(*incremental, *BuildFullForest(layers, baseHeights, kResolution, beforeMasks));
    }

    TEST(KestrelForestEdit, TerrainQuadtreeUpdateRegionEqualsFullBuildOverEditsAndUndos)
    {
        constexpr u32 kRes = 257;
        constexpr u32 kDepth = 4;
        const TArray<f32> baseHeights = MakeSlopedHeights(kRes);
        auto terrain = TerrainData::FromCPUHeights(kRes, baseHeights);
        ASSERT_TRUE(terrain);

        TerrainQuadtree incremental;
        incremental.Build(*terrain, kExtent, kExtent, kHeightScale, kDepth);
        TArray<glm::vec2> deepPyramid = TerrainQuadtree::BuildHeightPyramid(*terrain, kHeightScale, 6);

        const std::vector<glm::uvec4> regions = {
            { 60, 60, 72, 72 },     // interior pad
            { 126, 126, 132, 132 }, // straddling root quadrant seam
            { 0, 0, 8, 8 },         // corner
            { 248, 248, 257, 257 }, // opposite corner
        };

        auto applyAndVerify = [&](glm::uvec4 r, f32 delta)
        {
            const u32 w = r.z - r.x;
            const u32 d = r.w - r.y;
            TArray<f32> patch;
            patch.SetNumUninitialized(static_cast<i32>(w * d));
            const auto& cur = terrain->GetHeightData();
            for (u32 z = 0; z < d; ++z)
                for (u32 x = 0; x < w; ++x)
                    patch[static_cast<i32>(z * w + x)] =
                        std::clamp(cur[static_cast<i32>((r.y + z) * kRes + (r.x + x))] + delta, 0.0f, 1.0f);
            ASSERT_TRUE(terrain->ReplaceRegion(r.x, r.y, w, d, { patch.GetData(), static_cast<sizet>(patch.Num()) }));

            incremental.UpdateRegion(*terrain, kHeightScale, r);
            TerrainQuadtree full;
            full.Build(*terrain, kExtent, kExtent, kHeightScale, kDepth);

            ASSERT_EQ(incremental.GetNodeHeightPyramid().Num(), full.GetNodeHeightPyramid().Num());
            for (i32 i = 0; i < full.GetNodeHeightPyramid().Num(); ++i)
                EXPECT_TRUE(Math::BitwiseEqual(incremental.GetNodeHeightPyramid()[i], full.GetNodeHeightPyramid()[i])) << "pyramid index " << i;

            const auto& updatedHeights = terrain->GetHeightData();
            ASSERT_TRUE(TerrainQuadtree::UpdateHeightPyramidRegion(
                deepPyramid, { updatedHeights.GetData(), static_cast<sizet>(updatedHeights.Num()) }, kRes, kHeightScale, 6, r));
            const TArray<glm::vec2> fullDeep = TerrainQuadtree::BuildHeightPyramid(*terrain, kHeightScale, 6);
            ASSERT_EQ(deepPyramid.Num(), fullDeep.Num());
            for (i32 i = 0; i < fullDeep.Num(); ++i)
                EXPECT_TRUE(Math::BitwiseEqual(deepPyramid[i], fullDeep[i])) << "deep pyramid index " << i;
        };

        // Apply edits, then undo each one back to baseline.
        for (const auto& r : regions)
            applyAndVerify(r, 0.15f);
        for (const auto& r : regions)
            applyAndVerify(r, -0.15f);
    }

    TEST(KestrelForestEdit, RewriteChunkExpandsYRangeAndReencodesSurvivorsWithinRowRounding)
    {
        const TArray<f32> baseHeights = MakeSlopedHeights(kResolution);
        const TArray<FoliageLayer> layers = MakeForestLayers();
        const glm::vec2 extent(kExtent, kExtent);
        const std::vector<FoliageBoundsProfile> profiles(static_cast<sizet>(layers.Num()), DefaultProfile());

        FoliagePlacement::MaskSnapshot masks;
        masks.Forest = ForestMask{};
        auto incremental = BuildFullForest(layers, baseHeights, kResolution, masks);
        ASSERT_TRUE(incremental && incremental->Canonical && incremental->Table);

        // Snapshot chunk Y ranges before the height edit.
        const TArray<FFoliageChunkRecord> chunksBefore = incremental->Table->GetChunks();

        // Raise a small pad by +0.08 (~9.6 m) so updated plants leave their chunk's old Y range
        // while untouched survivor plants in the same chunk must be re-encoded into the new Y range.
        TArray<f32> editedHeights = baseHeights;
        for (u32 z = 64; z < 70; ++z)
            for (u32 x = 64; x < 70; ++x)
                editedHeights[static_cast<i32>(z * kResolution + x)] =
                    std::min(1.0f, editedHeights[static_cast<i32>(z * kResolution + x)] + 0.08f);

        const f32 step = kExtent / static_cast<f32>(kResolution - 1u);
        const glm::vec4 heightRegion(62.0f * step, 62.0f * step, 71.0f * step, 71.0f * step);

        auto edit = FFoliageClearingEdit::Prepare({
            .Layers = layers,
            .Heights = editedHeights,
            .Resolution = kResolution,
            .Extent = extent,
            .HeightScale = kHeightScale,
            .Before = masks,
            .After = masks,
            .Edge = incremental->Edge,
            .Table = *incremental->Table,
            .Registry = incremental->Canonical->Registry,
            .ExtraChangedRegion = heightRegion,
        });
        ASSERT_TRUE(edit.has_value());
        EXPECT_GT(edit->GetUpdated(), 0u);
        edit->Apply(layers, profiles, *incremental->Table, incremental->Canonical->Registry);

        auto full = BuildFullForest(layers, editedHeights, kResolution, masks);
        ASSERT_TRUE(full && full->Canonical && full->Table);
        ExpectSameForest(*incremental, *full);

        // Verify at least one touched chunk actually expanded its Y range AND had untouched survivors,
        // and that every decoded row in every touched chunk matches the full build within 16-bit row rounding.
        u32 expandedChunks = 0;
        u32 reencodedSurvivors = 0;
        const auto& incTable = *incremental->Table;
        const auto& fullTable = *full->Table;
        const auto& incRegistry = incremental->Canonical->Registry;
        const auto& fullRegistry = full->Canonical->Registry;

        for (const u32 chunkIdx : edit->GetChunks())
        {
            const FFoliageChunkRecord& before = chunksBefore[static_cast<i32>(chunkIdx)];
            const FFoliageChunkRecord& after = incTable.GetChunks()[static_cast<i32>(chunkIdx)];
            const bool expanded = after.YMin < before.YMin || (after.YMin + after.YRange) > (before.YMin + before.YRange);
            if (expanded)
                ++expandedChunks;

            // Maximum quantization error for 16-bit unorm Y across the old + new range (two quantizations for survivors).
            const f32 yTol = (before.YRange + after.YRange) / 65535.0f + 1.0e-3f;
            const f32 xzTol = incTable.GetLayers()[static_cast<i32>(after.Layer())].ChunkSize / 65535.0f + 1.0e-3f;

            for (u32 slot = 0; slot < after.Count(); ++slot)
            {
                const u32 ref = FoliageTreeTable::MakeRef(chunkIdx, slot);
                const FFoliageDecodedTree incTree = incTable.Decode(ref);
                const auto incId = incRegistry.GetIdForBufferRow(after.Layer(), incTable.GetLayerRow(ref));
                const FoliageInstanceRecord* incRec = incRegistry.Find(incId);
                ASSERT_NE(incRec, nullptr);

                const auto fullId = fullRegistry.FindByPlacement(incRec->m_Key);
                const FoliageInstanceRecord* fullRec = fullRegistry.Find(fullId);
                ASSERT_NE(fullRec, nullptr);

                // Find the matching slot in fullTable by buffer index.
                const FFoliageLayerRecord& fullLayer = fullTable.GetLayers()[static_cast<i32>(after.Layer())];
                const u32 fullGlobalRow = fullLayer.FirstRow + fullRec->m_BufferIndex;
                u32 fullRef = 0;
                bool foundFull = false;
                for (u32 fc = fullLayer.FirstChunk; fc < fullLayer.FirstChunk + fullLayer.ChunkCount; ++fc)
                {
                    const auto& fchunk = fullTable.GetChunks()[static_cast<i32>(fc)];
                    if (fullGlobalRow >= fchunk.FirstRow && fullGlobalRow < fchunk.FirstRow + fchunk.Count())
                    {
                        fullRef = FoliageTreeTable::MakeRef(fc, fullGlobalRow - fchunk.FirstRow);
                        foundFull = true;
                        break;
                    }
                }
                ASSERT_TRUE(foundFull);
                const FFoliageDecodedTree fullTree = fullTable.Decode(fullRef);

                EXPECT_NEAR(incTree.Position.x, fullTree.Position.x, xzTol);
                EXPECT_NEAR(incTree.Position.z, fullTree.Position.z, xzTol);
                EXPECT_NEAR(incTree.Position.y, fullTree.Position.y, yTol);
                EXPECT_NEAR(incTree.Scale, fullTree.Scale, 1.0e-3f);
                EXPECT_NEAR(incTree.Height, fullTree.Height, 1.0e-2f);
                EXPECT_NEAR(incTree.Rotation, fullTree.Rotation, 1.0e-3f);

                const bool survived = (after.Survived[slot >> 5u] & (1u << (slot & 31u))) != 0u;
                if (expanded && survived)
                    ++reencodedSurvivors;
            }
        }
        EXPECT_GT(expandedChunks, 0u) << "height edit should expand at least one chunk's Y range";
        EXPECT_GT(reencodedSurvivors, 0u) << "expanded chunk should contain untouched survivors that were re-encoded";
        EXPECT_TRUE(edit->GetTileBoundsExpanded()) << "expanding chunk Y range past tile bounds must signal residency recount";
    }

    TEST(KestrelForestEdit, RimClearingAndGradeInvalidateOnlySharedAdjacentTileStamp)
    {
        const glm::vec3 dims(1000.0f, 1000.0f, 120.0f);
        const f32 crownReach = 25.0f;

        // Clearing within CrownReach of the east border (x = 985..995) reaches the border,
        // while a distant interior clearing (x = 400..500) does not.
        const TArray<ForestCorridor> rimClearing{ { { 985.0f, 500.0f }, { 990.0f, 540.0f }, 8.0f } };
        const TArray<ForestCorridor> interiorClearing{ { { 400.0f, 400.0f }, { 500.0f, 500.0f }, 20.0f } };
        EXPECT_TRUE(ForestCanopy::ClearingReachesBorder({ rimClearing.GetData(), 1 }, dims, crownReach));
        EXPECT_FALSE(ForestCanopy::ClearingReachesBorder({ interiorClearing.GetData(), 1 }, dims, crownReach));

        // Verify ForestLand::StampOf changes ONLY for the east adjacent tile (1, 0) when an east-rim tree is removed.
        const TArray<f32> heights = MakeSlopedHeights(kResolution);
        auto centre = TerrainData::FromCPUHeights(kResolution, heights);
        auto eastData = TerrainData::FromCPUHeights(kResolution, heights);
        auto westData = TerrainData::FromCPUHeights(kResolution, heights);
        ASSERT_TRUE(centre && eastData && westData);

        auto eastTile = Ref<TerrainTile>::Create();
        eastTile->WorldOrigin = glm::vec3(dims.x, 0.0f, 0.0f);
        eastTile->SetTerrainData(eastData);
        auto westTile = Ref<TerrainTile>::Create();
        westTile->WorldOrigin = glm::vec3(-dims.x, 0.0f, 0.0f);
        westTile->SetTerrainData(westData);
        const TArray<Ref<TerrainTile>> tiles{ eastTile, westTile };

        const TArray<FoliageLayer> layers = MakeForestLayers();
        ForestPlacements treesBefore;
        treesBefore.SetNum(layers.Num());
        FoliagePlacement::Placement eastRimTree;
        eastRimTree.m_CellX = 99;
        eastRimTree.m_CellZ = 50;
        eastRimTree.m_Row.PositionScale = glm::vec4(dims.x - 3.0f, 40.0f, 500.0f, 1.0f);
        eastRimTree.m_Row.RotationHeight = glm::vec4(0.0f, 14.0f, 0.0f, 0.0f);
        treesBefore[0].Add(eastRimTree);

        ForestPlacements treesAfter;
        treesAfter.SetNum(layers.Num()); // east-rim tree removed

        const ForestLand landBefore(*centre, dims, layers, treesBefore, tiles);
        const ForestLand landAfter(*centre, dims, layers, treesAfter, tiles);
        EXPECT_NE(landBefore.StampOf(*eastTile), landAfter.StampOf(*eastTile));
        EXPECT_EQ(landBefore.StampOf(*westTile), landAfter.StampOf(*westTile));
    }

    TEST(KestrelForestEdit, GradingThatChangesNaturalPresenceForEdgeKindLayerFallsBackToRebuild)
    {
        const TArray<f32> baseHeights = MakeSlopedHeights(kResolution);
        TArray<FoliageLayer> authored;
        FoliageLayer spruce;
        spruce.Name = "Spruce";
        spruce.Enabled = true;
        spruce.FollowsForest = true;
        spruce.Density = 0.015f;
        spruce.MinScale = 0.8f;
        spruce.MaxScale = 1.2f;
        spruce.MinHeight = 10.0f;
        spruce.MaxHeight = 16.0f;
        spruce.BaseColor = { 0.22f, 0.38f, 0.20f };
        spruce.MaxSlopeAngle = 35.0f;
        spruce.MinAltitude = 0.0f;
        spruce.MaxAltitude = 1000.0f;
        spruce.ForestEdgeWidth = 30.0f;
        FoliageTreeKind edgeKind;
        edgeKind.Name = "Edge";
        edgeKind.Share = 0.05f;
        edgeKind.EdgeShare = 0.8f;
        spruce.Kinds.Add(edgeKind);
        authored.Add(spruce);
        const TArray<FoliageLayer> layers = FoliageKinds::Expand(authored);

        FoliagePlacement::MaskSnapshot masks;
        masks.Forest = ForestMask{};
        auto built = BuildFullForest(layers, baseHeights, kResolution, masks);
        ASSERT_TRUE(built && built->Canonical && built->Table);

        // Steep cliff grade inside [60..68] that rejects natural trees by slope -> must return nullopt so ForestEdge rebuilds.
        TArray<f32> cliffHeights = baseHeights;
        for (u32 z = 60; z < 68; ++z)
            for (u32 x = 60; x < 68; ++x)
                cliffHeights[static_cast<i32>(z * kResolution + x)] = (x % 2 == 0) ? 0.0f : 1.0f;

        const f32 step = kExtent / static_cast<f32>(kResolution - 1u);
        const glm::vec4 region(58.0f * step, 58.0f * step, 69.0f * step, 69.0f * step);
        auto edit = FFoliageClearingEdit::Prepare({
            .Layers = layers,
            .Heights = cliffHeights,
            .Resolution = kResolution,
            .Extent = { kExtent, kExtent },
            .HeightScale = kHeightScale,
            .Before = masks,
            .After = masks,
            .Edge = built->Edge,
            .Table = *built->Table,
            .Registry = built->Canonical->Registry,
            .ExtraChangedRegion = region,
            .OldHeights = &baseHeights,
        });
        EXPECT_FALSE(edit.has_value()) << "grade that changes natural tree presence for edge-kind layer must fall back to full rebuild";
    }

    TEST(KestrelForestEdit, BorrowMasksMatchesSnapshotMasksOverEditsAndUndos)
    {
        const TArray<f32> heights = MakeSlopedHeights(kResolution);
        auto terrain = TerrainData::FromCPUHeights(kResolution, heights);
        ASSERT_TRUE(terrain);
        TerrainMaterial material;
        constexpr u32 kSplatRes = 64;
        material.InitializeCPUSplatmaps(kSplatRes);
        auto& splat0 = material.GetSplatmapData(0);
        for (i32 i = 0; i < splat0.Num(); i += 4)
            splat0[i] = 255u;

        TArray<FoliageLayer> layers = MakeForestLayers();
        layers[0].SplatmapChannel = 0;
        layers[0].ExclusionSplatmapChannel = 4;
        const glm::vec2 extent(kExtent, kExtent);

        TArray<u8> exclA;
        exclA.Init(0u, static_cast<i32>(kSplatRes * kSplatRes));
        TArray<u8> exclB = exclA;
        for (u32 z = 20; z < 28; ++z)
            for (u32 x = 20; x < 36; ++x)
                exclB[static_cast<i32>(z * kSplatRes + x)] = 255u;

        const ForestCorridor trail{ { 120.0f, 140.0f }, { 300.0f, 220.0f }, 20.0f };
        const std::vector<std::pair<TArray<ForestCorridor>, const TArray<u8>*>> steps = {
            { {}, &exclA },
            { { trail }, &exclB },
            { { trail }, &exclA },
            { {}, &exclA },
        };

        auto prevBorrowed = FoliagePlacement::BorrowMasks(&material, terrain.get());
        auto prevSnapshot = FoliagePlacement::SnapshotMasks(&material, terrain.get());
        for (const auto& [corridors, excl] : steps)
        {
            ASSERT_TRUE(terrain->SetForestClearings({ corridors.GetData(), static_cast<sizet>(corridors.Num()) }));
            auto borrowed = FoliagePlacement::BorrowMasks(&material, terrain.get());
            FoliagePlacement::ApplyExclusionView(borrowed, 4u, *excl);
            auto snapshot = FoliagePlacement::SnapshotMasks(&material, terrain.get());
            FoliagePlacement::ApplyExclusion(snapshot, 4u, *excl);

            // Borrowed snapshot holds zero-copy views and allocates no splatmap planes.
            EXPECT_TRUE(borrowed.Planes[0].IsEmpty());
            EXPECT_TRUE(borrowed.Planes[1].IsEmpty());
            EXPECT_TRUE(borrowed.Construction.IsEmpty());
            EXPECT_EQ(borrowed.PlaneSpan(0).size(), snapshot.PlaneSpan(0).size());

            const auto changeBorrowed = FoliagePlacement::CompareClearings(prevBorrowed, borrowed, extent);
            const auto changeSnapshot = FoliagePlacement::CompareClearings(prevSnapshot, snapshot, extent);
            EXPECT_EQ(changeBorrowed.Rectangles(0), changeSnapshot.Rectangles(0));

            TArray<FoliagePlacement::Placement> outBorrowed;
            TArray<FoliagePlacement::Placement> outSnapshot;
            FoliagePlacement::GenerateLayer(layers[0], 0u, heights, kResolution, borrowed, kExtent, kExtent, kHeightScale, outBorrowed);
            FoliagePlacement::GenerateLayer(layers[0], 0u, heights, kResolution, snapshot, kExtent, kExtent, kHeightScale, outSnapshot);
            ASSERT_EQ(outBorrowed.Num(), outSnapshot.Num());
            for (i32 i = 0; i < outBorrowed.Num(); ++i)
            {
                EXPECT_EQ(outBorrowed[i].m_CellX, outSnapshot[i].m_CellX);
                EXPECT_EQ(outBorrowed[i].m_CellZ, outSnapshot[i].m_CellZ);
                EXPECT_TRUE(Math::BitwiseEqual(outBorrowed[i].m_Row.PositionScale, outSnapshot[i].m_Row.PositionScale));
            }
            prevBorrowed = std::move(borrowed);
            prevSnapshot = std::move(snapshot);
        }
    }

    TEST(KestrelForestEdit, RegistrySmallEditFastPathMatchesFullRebuild)
    {
        const TArray<f32> baseHeights = MakeSlopedHeights(kResolution);
        const TArray<FoliageLayer> layers = MakeForestLayers();
        const glm::vec2 extent(kExtent, kExtent);
        const std::vector<FoliageBoundsProfile> profiles(static_cast<sizet>(layers.Num()), DefaultProfile());

        FoliagePlacement::MaskSnapshot beforeMasks;
        beforeMasks.Forest = ForestMask{};
        auto incremental = BuildFullForest(layers, baseHeights, kResolution, beforeMasks);
        ASSERT_TRUE(incremental && incremental->Canonical && incremental->Table);

        // Small clearing removing <= 32 plants to exercise the O((R+A) log N) EndEdit fast path.
        FoliagePlacement::MaskSnapshot afterSmallCut = beforeMasks;
        afterSmallCut.Clearings.Add({ { 220.0f, 220.0f }, { 242.0f, 220.0f }, 16.0f });
        auto cutEdit = FFoliageClearingEdit::Prepare({
            .Layers = layers,
            .Heights = baseHeights,
            .Resolution = kResolution,
            .Extent = extent,
            .HeightScale = kHeightScale,
            .Before = beforeMasks,
            .After = afterSmallCut,
            .Edge = incremental->Edge,
            .Table = *incremental->Table,
            .Registry = incremental->Canonical->Registry,
        });
        ASSERT_TRUE(cutEdit.has_value());
        EXPECT_GT(cutEdit->GetRemoved(), 0u);
        EXPECT_LE(cutEdit->GetRemoved(), 32u);
        cutEdit->Apply(layers, profiles, *incremental->Table, incremental->Canonical->Registry);
        ExpectSameForest(*incremental, *BuildFullForest(layers, baseHeights, kResolution, afterSmallCut));

        // Verify every surviving record is reachable by both Find(id) and FindByPlacement(key).
        const auto& reg = incremental->Canonical->Registry;
        for (const auto& rec : reg.GetRecords())
        {
            ASSERT_NE(reg.Find(rec.m_Id), nullptr);
            EXPECT_EQ(reg.FindByPlacement(rec.m_Key), rec.m_Id);
        }

        // Restore the small cut (<= 32 plants added back via fast path).
        auto restoreEdit = FFoliageClearingEdit::Prepare({
            .Layers = layers,
            .Heights = baseHeights,
            .Resolution = kResolution,
            .Extent = extent,
            .HeightScale = kHeightScale,
            .Before = afterSmallCut,
            .After = beforeMasks,
            .Edge = incremental->Edge,
            .Table = *incremental->Table,
            .Registry = incremental->Canonical->Registry,
        });
        ASSERT_TRUE(restoreEdit.has_value());
        EXPECT_EQ(restoreEdit->GetAdded(), cutEdit->GetRemoved());
        restoreEdit->Apply(layers, profiles, *incremental->Table, incremental->Canonical->Registry);
        ExpectSameForest(*incremental, *BuildFullForest(layers, baseHeights, kResolution, beforeMasks));
        for (const auto& rec : reg.GetRecords())
        {
            ASSERT_NE(reg.Find(rec.m_Id), nullptr);
            EXPECT_EQ(reg.FindByPlacement(rec.m_Key), rec.m_Id);
        }
    }

    TEST(KestrelForestEdit, RegistryFastPathMatchesSlowPathOverRandomizedEditsAndUndos)
    {
        const TArray<f32> baseHeights = MakeSlopedHeights(kResolution);
        const TArray<FoliageLayer> layers = MakeForestLayers();
        const FoliageBoundsProfile profile = DefaultProfile();

        FoliagePlacement::MaskSnapshot masks;
        masks.Forest = ForestMask{};
        auto fastForest = BuildFullForest(layers, baseHeights, kResolution, masks);
        auto slowForest = BuildFullForest(layers, baseHeights, kResolution, masks);
        ASSERT_TRUE(fastForest && slowForest && fastForest->Canonical && slowForest->Canonical);

        auto& fastReg = fastForest->Canonical->Registry;
        auto& slowReg = slowForest->Canonical->Registry;
        ASSERT_GT(fastReg.GetRecords().Num(), 50);

        struct ScopedSlowMode
        {
            bool Previous = FoliageInstanceRegistry::IsForceSlowEndEditForTesting();
            ~ScopedSlowMode()
            {
                FoliageInstanceRegistry::SetForceSlowEndEditForTesting(Previous);
            }
        } guard;

        auto makeRow = [](u32 cellX, u32 cellZ, f32 yOffset) -> FoliageInstanceData
        {
            FoliageInstanceData row{};
            row.PositionScale = glm::vec4(static_cast<f32>(cellX) * 6.0f + 1.0f, 10.0f + yOffset,
                                          static_cast<f32>(cellZ) * 6.0f + 1.0f, 1.0f);
            row.RotationHeight = glm::vec4(0.5f, 12.0f, 0.0f, 0.0f);
            row.ColorAlpha = glm::vec4(0.3f, 0.5f, 0.25f, 1.0f);
            return row;
        };

        std::mt19937 rng(0x2233C0DEu);
        u32 nextCellX = 50000u;
        std::vector<std::pair<u32, u32>> retiredCells;

        for (i32 round = 0; round < 300; ++round)
        {
            const i32 count = fastReg.GetRecords().Num();
            ASSERT_EQ(count, slowReg.GetRecords().Num());
            ASSERT_GT(count, 5);

            const i32 maxRemove = std::min(12, count - 2);
            const i32 numRemove = static_cast<i32>(rng() % static_cast<u32>(maxRemove + 1));
            const i32 numAdd = static_cast<i32>(rng() % 13u);
            const i32 numUpdate = static_cast<i32>(rng() % 9u);

            std::vector<FoliageInstanceId> toRemove;
            std::set<FoliageInstanceId> chosen;
            for (i32 r = 0; r < numRemove; ++r)
            {
                // Include tail records frequently to exercise swap-remove edge cases.
                const i32 idx = (r == 0 && (rng() & 1u) != 0u) ? (count - 1) : static_cast<i32>(rng() % static_cast<u32>(count));
                const FoliageInstanceId id = fastReg.GetRecords()[idx].m_Id;
                if (chosen.insert(id).second)
                    toRemove.push_back(id);
            }

            std::vector<std::pair<u32, u32>> toAdd;
            for (i32 a = 0; a < numAdd; ++a)
            {
                if (!retiredCells.empty() && (rng() & 1u) != 0u)
                {
                    // Undo: re-add a previously retired cell.
                    const sizet pick = rng() % retiredCells.size();
                    const auto cell = retiredCells[pick];
                    retiredCells.erase(retiredCells.begin() + static_cast<std::ptrdiff_t>(pick));
                    if (fastReg.FindByPlacement({ fastReg.GetRecords()[0].m_Key.m_LayerKey, cell.first, cell.second }) == kInvalidFoliageInstanceId)
                        toAdd.push_back(cell);
                }
                else
                {
                    toAdd.emplace_back(nextCellX++, static_cast<u32>(round & 31));
                }
            }

            std::vector<std::pair<FoliageInstanceId, f32>> toUpdate;
            for (i32 u = 0; u < numUpdate; ++u)
            {
                const i32 idx = static_cast<i32>(rng() % static_cast<u32>(count));
                const FoliageInstanceId id = fastReg.GetRecords()[idx].m_Id;
                if (!chosen.contains(id))
                    toUpdate.emplace_back(id, static_cast<f32>((round % 17) + 1) * 0.25f);
            }

            const FoliageInstanceId siblingId = fastReg.GetRecords()[0].m_Id;
            // Ensure sibling is not removed before AddPlant.
            auto runEdit = [&](FoliageInstanceRegistry& reg, bool forceSlow)
            {
                FoliageInstanceRegistry::SetForceSlowEndEditForTesting(forceSlow);
                reg.BeginEdit();
                std::vector<FoliageInstanceId> newlyAdded;
                for (const auto& [cx, cz] : toAdd)
                {
                    const FoliageInstanceId addedId = reg.AddPlant(siblingId, layers[0], profile, cx, cz, makeRow(cx, cz, 0.0f));
                    if (addedId != kInvalidFoliageInstanceId)
                        newlyAdded.push_back(addedId);
                }
                for (const FoliageInstanceId id : toRemove)
                    reg.RemovePlant(id);
                // Occasionally remove a newly added plant within the same edit.
                if (!newlyAdded.empty() && (round % 7 == 0))
                    reg.RemovePlant(newlyAdded.back());
                for (const auto& [id, dy] : toUpdate)
                {
                    if (const auto* rec = reg.Find(id))
                        reg.UpdatePlant(id, layers[0], profile, makeRow(rec->m_Key.m_CellX, rec->m_Key.m_CellZ, dy));
                }
                reg.EndEdit();
            };

            for (const FoliageInstanceId id : toRemove)
                if (const auto* rec = fastReg.Find(id))
                    retiredCells.emplace_back(rec->m_Key.m_CellX, rec->m_Key.m_CellZ);

            runEdit(fastReg, /*forceSlow=*/false);
            runEdit(slowReg, /*forceSlow=*/true);

            ASSERT_EQ(fastReg.GetGeneration(), slowReg.GetGeneration()) << "round " << round;
            ASSERT_EQ(fastReg.GetRecordsEpoch(), slowReg.GetRecordsEpoch()) << "round " << round;
            ASSERT_EQ(fastReg.GetRecords().Num(), slowReg.GetRecords().Num()) << "round " << round;
            ASSERT_EQ(fastReg.GetGroups().Num(), slowReg.GetGroups().Num()) << "round " << round;
            ASSERT_EQ(fastReg.GetLastDelta().m_Added.Num(), slowReg.GetLastDelta().m_Added.Num()) << "round " << round;
            ASSERT_EQ(fastReg.GetLastDelta().m_Retired.Num(), slowReg.GetLastDelta().m_Retired.Num()) << "round " << round;
            ASSERT_EQ(fastReg.GetLastDelta().m_Survived, slowReg.GetLastDelta().m_Survived) << "round " << round;
            ASSERT_EQ(fastReg.GetLastDelta().m_Updated, slowReg.GetLastDelta().m_Updated) << "round " << round;

            for (i32 i = 0; i < fastReg.GetRecords().Num(); ++i)
            {
                const auto& a = fastReg.GetRecords()[i];
                const auto& b = slowReg.GetRecords()[i];
                ASSERT_EQ(a.m_Id, b.m_Id) << "round " << round << " record " << i;
                ASSERT_EQ(a.m_Key, b.m_Key) << "round " << round << " record " << i;
                ASSERT_EQ(a.m_GroupIndex, b.m_GroupIndex) << "round " << round << " record " << i;
                ASSERT_EQ(a.m_StateHash, b.m_StateHash) << "round " << round << " record " << i;
                ASSERT_EQ(fastReg.Find(a.m_Id), &a);
                ASSERT_EQ(fastReg.FindByPlacement(a.m_Key), a.m_Id);
            }
            // Verify incremental m_GroupMemberBytes via GetCanonicalArrayBytes() against the full sum.
            u64 expectedGroupBytes = 0;
            for (const auto& g : fastReg.GetGroups())
                expectedGroupBytes += g.m_Instances.GetAllocatedSize() + g.m_RecordIndices.GetAllocatedSize();
            const u64 expectedFastCanonical = expectedGroupBytes + fastReg.GetRecords().GetAllocatedSize() +
                                              fastReg.GetGroups().GetAllocatedSize();
            EXPECT_EQ(fastReg.GetCanonicalArrayBytes(), expectedFastCanonical) << "round " << round;
            EXPECT_EQ(fastReg.GetCanonicalArrayBytes(), slowReg.GetCanonicalArrayBytes()) << "round " << round;
        }
    }

    TEST(KestrelForestEdit, BorrowMasksDoesNotAliasSubsequentMutationsOverManyEditsAndUndos)
    {
        const TArray<f32> heights = MakeSlopedHeights(kResolution);
        auto terrain = TerrainData::FromCPUHeights(kResolution, heights);
        ASSERT_TRUE(terrain);
        TerrainMaterial material;
        constexpr u32 kSplatRes = 64;
        material.InitializeCPUSplatmaps(kSplatRes);
        auto& splat0 = material.GetSplatmapData(0);
        for (i32 i = 0; i < splat0.Num(); i += 4)
            splat0[i] = 255u;

        const glm::vec2 extent(kExtent, kExtent);
        TArray<u8> liveExclusion;
        liveExclusion.Init(0u, static_cast<i32>(kSplatRes * kSplatRes));

        // Kept published snapshot (mirrors FoliageRenderer::m_PublishedMasks): owns Construction,
        // clears all non-owning views so subsequent mutations to live buffers never alias it.
        FoliagePlacement::MaskSnapshot kept = FoliagePlacement::SnapshotMasks(&material, terrain.get());
        for (auto& p : kept.Planes)
            p.Empty();
        FoliagePlacement::MaskSnapshot fullRef = FoliagePlacement::SnapshotMasks(&material, terrain.get());

        auto paintRect = [&](TArray<u8>& buf, u32 x0, u32 z0, u32 x1, u32 z1, u8 val)
        {
            for (u32 z = z0; z < z1; ++z)
                for (u32 x = x0; x < x1; ++x)
                    buf[static_cast<i32>(z * kSplatRes + x)] = val;
        };

        std::mt19937 rng(0x5A11A5u);
        std::vector<std::tuple<u32, u32, u32, u32>> undoStack;
        for (i32 step = 0; step < 30; ++step)
        {
            const bool doUndo = !undoStack.empty() && (step % 3 == 2);
            if (doUndo)
            {
                const auto [x0, z0, x1, z1] = undoStack.back();
                undoStack.pop_back();
                paintRect(liveExclusion, x0, z0, x1, z1, 0u);
            }
            else
            {
                const u32 x0 = static_cast<u32>(rng() % (kSplatRes - 8));
                const u32 z0 = static_cast<u32>(rng() % (kSplatRes - 8));
                const u32 x1 = x0 + 2u + static_cast<u32>(rng() % 6u);
                const u32 z1 = z0 + 2u + static_cast<u32>(rng() % 6u);
                paintRect(liveExclusion, x0, z0, x1, z1, 255u);
                undoStack.emplace_back(x0, z0, x1, z1);
            }

            auto borrowed = FoliagePlacement::BorrowMasks(&material, terrain.get());
            FoliagePlacement::ApplyExclusionView(borrowed, 4u, liveExclusion);
            auto snapshot = FoliagePlacement::SnapshotMasks(&material, terrain.get());
            FoliagePlacement::ApplyExclusion(snapshot, 4u, liveExclusion);

            const auto changeBorrowed = FoliagePlacement::CompareClearings(kept, borrowed, extent);
            const auto changeFull = FoliagePlacement::CompareClearings(fullRef, snapshot, extent);
            EXPECT_EQ(changeBorrowed.Rectangles(0), changeFull.Rectangles(0)) << "step " << step;

            // Publish into kept (owning Construction copy, views cleared).
            kept.Clearings = std::move(borrowed.Clearings);
            kept.Resolution = borrowed.Resolution;
            kept.ConstructionChannel = borrowed.ConstructionChannel;
            kept.PlaneViews = {};
            kept.ConstructionView = {};
            kept.GroundView = {};
            kept.Construction.Reset();
            const auto src = borrowed.ConstructionSpan();
            if (!src.empty())
                kept.Construction.Append(src.data(), static_cast<i32>(src.size()));
            fullRef = std::move(snapshot);

            // Mutate liveExclusion in place right after publishing: kept must remain byte-identical
            // to fullRef and must NOT alias liveExclusion.
            const TArray<u8> savedLive = liveExclusion;
            for (u8& b : liveExclusion)
                b ^= 0xFFu;
            ASSERT_EQ(kept.Construction.Num(), fullRef.Construction.Num()) << "step " << step;
            EXPECT_EQ(std::memcmp(kept.Construction.GetData(), fullRef.Construction.GetData(),
                                  static_cast<sizet>(kept.Construction.Num())),
                      0)
                << "kept published Construction aliased liveExclusion at step " << step;
            liveExclusion = savedLive;

            // When exclusion did not change, borrowing kept.Construction skips the full scan and matches.
            auto sameBorrowed = FoliagePlacement::BorrowMasks(&material, terrain.get());
            FoliagePlacement::ApplyExclusionView(sameBorrowed, kept.ConstructionChannel, kept.Construction);
            const auto emptyChange = FoliagePlacement::CompareClearings(kept, sameBorrowed, extent);
            EXPECT_TRUE(emptyChange.IsEmpty()) << "step " << step;
        }
    }

    TEST(KestrelForestEdit, TerrainRimTileBorderAndForestEdgeEditsMatchFullRebuild)
    {
        const TArray<f32> baseHeights = MakeSlopedHeights(kResolution);
        const TArray<FoliageLayer> layers = MakeForestLayers();
        const glm::vec2 extent(kExtent, kExtent);
        const std::vector<FoliageBoundsProfile> profiles(static_cast<sizet>(layers.Num()), DefaultProfile());

        // Add a forest opening so there is a genuine forest-edge boundary inside the terrain.
        ForestMask forest;
        forest.Openings.Add(glm::vec3(260.0f, 260.0f, 80.0f));
        FoliagePlacement::MaskSnapshot masks;
        masks.Forest = forest;

        auto incremental = BuildFullForest(layers, baseHeights, kResolution, masks);
        ASSERT_TRUE(incremental && incremental->Canonical && incremental->Table);

        // 1. Terrain-rim clearing along x = 0 and z = 0 edges.
        // 2. Tile-border clearing crossing the middle of the terrain (x = 256 m).
        // 3. Forest-edge clearing crossing the opening boundary (around 260 + 80 = 340 m).
        const std::vector<ForestCorridor> edits = {
            { { 0.0f, 40.0f }, { 30.0f, 80.0f }, 22.0f },
            { { 240.0f, 120.0f }, { 275.0f, 140.0f }, 20.0f },
            { { 320.0f, 240.0f }, { 365.0f, 280.0f }, 24.0f },
            { { kExtent - 25.0f, kExtent - 40.0f }, { kExtent, kExtent - 10.0f }, 20.0f },
        };

        FoliagePlacement::MaskSnapshot current = masks;
        for (sizet i = 0; i < edits.size(); ++i)
        {
            FoliagePlacement::MaskSnapshot next = current;
            next.Clearings.Add(edits[i]);
            auto prepared = FFoliageClearingEdit::Prepare({
                .Layers = layers,
                .Heights = baseHeights,
                .Resolution = kResolution,
                .Extent = extent,
                .HeightScale = kHeightScale,
                .Before = current,
                .After = next,
                .Edge = incremental->Edge,
                .Table = *incremental->Table,
                .Registry = incremental->Canonical->Registry,
            });
            ASSERT_TRUE(prepared.has_value()) << "edit " << i;
            prepared->Apply(layers, profiles, *incremental->Table, incremental->Canonical->Registry);
            ExpectSameForest(*incremental, *BuildFullForest(layers, baseHeights, kResolution, next));
            current = std::move(next);
        }

        // Undo all four edits in reverse order and confirm full-rebuild parity at every step.
        for (i32 i = static_cast<i32>(edits.size()) - 1; i >= 0; --i)
        {
            FoliagePlacement::MaskSnapshot next = current;
            next.Clearings.Pop();
            auto prepared = FFoliageClearingEdit::Prepare({
                .Layers = layers,
                .Heights = baseHeights,
                .Resolution = kResolution,
                .Extent = extent,
                .HeightScale = kHeightScale,
                .Before = current,
                .After = next,
                .Edge = incremental->Edge,
                .Table = *incremental->Table,
                .Registry = incremental->Canonical->Registry,
            });
            ASSERT_TRUE(prepared.has_value()) << "undo " << i;
            prepared->Apply(layers, profiles, *incremental->Table, incremental->Canonical->Registry);
            ExpectSameForest(*incremental, *BuildFullForest(layers, baseHeights, kResolution, next));
            current = std::move(next);
        }
    }

    TEST(KestrelForestEdit, CanopySkipsNoOpRepaintWhenEditTouchesNoForestTrees)
    {
        const TArray<FoliageLayer> layers = MakeForestLayers();
        const glm::vec2 extent(kExtent, kExtent);
        ForestPlacements emptyTrees;
        emptyTrees.SetNum(layers.Num());

        FoliagePlacement::ClearingChange interiorChange(extent);
        interiorChange.Mark({ 220.0f, 220.0f }, { 260.0f, 260.0f });

        // Height/exclusion edit with zero changed chunks and unchanged clearings -> skip repaint.
        EXPECT_FALSE(ForestCanopy::NeedsRepaintForEdit(layers, emptyTrees, interiorChange, extent,
                                                       /*chunksChanged=*/false, /*clearingsChanged=*/false));
        // Interior clearing with zero changed chunks and zero nearby forest trees -> skip repaint.
        EXPECT_FALSE(ForestCanopy::NeedsRepaintForEdit(layers, emptyTrees, interiorChange, extent,
                                                       /*chunksChanged=*/false, /*clearingsChanged=*/true));
        // Any changed chunk -> must repaint.
        EXPECT_TRUE(ForestCanopy::NeedsRepaintForEdit(layers, emptyTrees, interiorChange, extent,
                                                      /*chunksChanged=*/true, /*clearingsChanged=*/false));

        // Interior clearing with a nearby surviving forest tree (crown may overhang) -> must repaint.
        ForestPlacements oneNearbyTree = emptyTrees;
        oneNearbyTree[0].Add(FoliagePlacement::Placement{});
        EXPECT_TRUE(ForestCanopy::NeedsRepaintForEdit(layers, oneNearbyTree, interiorChange, extent,
                                                      /*chunksChanged=*/false, /*clearingsChanged=*/true));

        // Border-reaching clearing with zero interior trees (may clip beyond-border crowns) -> must repaint.
        FoliagePlacement::ClearingChange borderChange(extent);
        borderChange.Mark({ 0.0f, 200.0f }, { 10.0f, 240.0f });
        EXPECT_TRUE(ForestCanopy::NeedsRepaintForEdit(layers, emptyTrees, borderChange, extent,
                                                      /*chunksChanged=*/false, /*clearingsChanged=*/true));
    }

    TEST(KestrelForestEdit, RandomizedClearingEditsUndoDemolishAndFallbackCasesMatchFullRebuild)
    {
        const TArray<f32> baseHeights = MakeSlopedHeights(kResolution);
        const TArray<FoliageLayer> layers = MakeForestLayers();
        const glm::vec2 extent(kExtent, kExtent);
        const std::vector<FoliageBoundsProfile> profiles(static_cast<sizet>(layers.Num()), DefaultProfile());

        ForestMask forest;
        forest.Openings.Add(glm::vec3(260.0f, 260.0f, 70.0f));
        FoliagePlacement::MaskSnapshot masks;
        masks.Forest = forest;

        auto incremental = BuildFullForest(layers, baseHeights, kResolution, masks);
        ASSERT_TRUE(incremental && incremental->Canonical && incremental->Table);

        // 1. Over-25% edit must fall back to full rebuild (Prepare returns nullopt).
        {
            FoliagePlacement::MaskSnapshot hugeEdit = masks;
            hugeEdit.Clearings.Add({ { 0.0f, 0.5f * kExtent }, { kExtent, 0.5f * kExtent }, 0.7f * kExtent });
            auto prepared = FFoliageClearingEdit::Prepare({
                .Layers = layers,
                .Heights = baseHeights,
                .Resolution = kResolution,
                .Extent = extent,
                .HeightScale = kHeightScale,
                .Before = masks,
                .After = hugeEdit,
                .Edge = incremental->Edge,
                .Table = *incremental->Table,
                .Registry = incremental->Canonical->Registry,
            });
            EXPECT_FALSE(prepared.has_value()) << "clearing touching > 25% of plants must fall back to full rebuild";
        }

        // 2. Randomized sequence of 40 local placements, undos (pop last), and demolishes (remove arbitrary index),
        // including terrain-edge corridors, asserting bit-for-bit parity with full rebuild at every step.
        std::mt19937 rng(0x2233F00Du);
        FoliagePlacement::MaskSnapshot current = masks;
        for (i32 step = 0; step < 40; ++step)
        {
            FoliagePlacement::MaskSnapshot next = current;
            const u32 action = rng() % 3u;
            if (current.Clearings.IsEmpty() || (action == 0u && current.Clearings.Num() < 8))
            {
                const f32 x0 = static_cast<f32>(rng() % static_cast<u32>(kExtent));
                const f32 z0 = static_cast<f32>(rng() % static_cast<u32>(kExtent));
                const f32 dx = static_cast<f32>(static_cast<i32>(rng() % 50u) - 25);
                const f32 dz = static_cast<f32>(static_cast<i32>(rng() % 50u) - 25);
                const f32 width = 12.0f + static_cast<f32>(rng() % 18u);
                next.Clearings.Add({ { x0, z0 }, { std::clamp(x0 + dx, 0.0f, kExtent), std::clamp(z0 + dz, 0.0f, kExtent) }, width });
            }
            else if (action == 1u)
            {
                // Undo most recent placement.
                next.Clearings.Pop();
            }
            else
            {
                // Demolish an arbitrary existing placement.
                const i32 victim = static_cast<i32>(rng() % static_cast<u32>(next.Clearings.Num()));
                next.Clearings.RemoveAt(victim);
            }

            auto prepared = FFoliageClearingEdit::Prepare({
                .Layers = layers,
                .Heights = baseHeights,
                .Resolution = kResolution,
                .Extent = extent,
                .HeightScale = kHeightScale,
                .Before = current,
                .After = next,
                .Edge = incremental->Edge,
                .Table = *incremental->Table,
                .Registry = incremental->Canonical->Registry,
            });
            if (prepared)
            {
                prepared->Apply(layers, profiles, *incremental->Table, incremental->Canonical->Registry);
                ExpectSameForest(*incremental, *BuildFullForest(layers, baseHeights, kResolution, next));
            }
            else
            {
                // If an edit ever exceeds local budget or capacity, full rebuild takes over cleanly.
                incremental = BuildFullForest(layers, baseHeights, kResolution, next);
                ASSERT_TRUE(incremental && incremental->Canonical && incremental->Table);
            }
            current = std::move(next);
        }
    }

    TEST(KestrelForestEdit, ContributorWithoutKindsChangingNaturalPresenceFallsBackToRebuild)
    {
        const TArray<f32> baseHeights = MakeSlopedHeights(kResolution);
        TArray<FoliageLayer> authored;
        // Layer 0: FollowsForest contributor WITHOUT kinds (max slope 25 deg — steep grade kills its trees).
        FoliageLayer plainContributor;
        plainContributor.Name = "PlainPine";
        plainContributor.Enabled = true;
        plainContributor.FollowsForest = true;
        plainContributor.Density = 0.015f;
        plainContributor.MinScale = 0.8f;
        plainContributor.MaxScale = 1.2f;
        plainContributor.MinHeight = 10.0f;
        plainContributor.MaxHeight = 16.0f;
        plainContributor.BaseColor = { 0.22f, 0.38f, 0.20f };
        plainContributor.MaxSlopeAngle = 25.0f;
        plainContributor.MinAltitude = 0.0f;
        plainContributor.MaxAltitude = 1000.0f;
        authored.Add(plainContributor);

        // Layer 1: FollowsForest consumer WITH edge kinds (max slope 89 deg — retains all its trees).
        FoliageLayer edgeConsumer = plainContributor;
        edgeConsumer.Name = "EdgeSpruce";
        edgeConsumer.MaxSlopeAngle = 89.0f;
        edgeConsumer.ForestEdgeWidth = 30.0f;
        FoliageTreeKind edgeKind;
        edgeKind.Name = "Edge";
        edgeKind.Share = 0.05f;
        edgeKind.EdgeShare = 0.8f;
        edgeConsumer.Kinds.Add(edgeKind);
        authored.Add(edgeConsumer);

        const TArray<FoliageLayer> layers = FoliageKinds::Expand(authored);
        FoliagePlacement::MaskSnapshot masks;
        masks.Forest = ForestMask{};
        auto built = BuildFullForest(layers, baseHeights, kResolution, masks);
        ASSERT_TRUE(built && built->Canonical && built->Table);

        // Grade a steep patch that removes PlainPine (no kinds) while EdgeSpruce survives.
        TArray<f32> cliffHeights = baseHeights;
        for (u32 z = 60; z < 68; ++z)
            for (u32 x = 60; x < 68; ++x)
                cliffHeights[static_cast<i32>(z * kResolution + x)] = (x % 2 == 0) ? 0.0f : 1.0f;

        const f32 step = kExtent / static_cast<f32>(kResolution - 1u);
        const glm::vec4 region(58.0f * step, 58.0f * step, 69.0f * step, 69.0f * step);
        auto edit = FFoliageClearingEdit::Prepare({
            .Layers = layers,
            .Heights = cliffHeights,
            .Resolution = kResolution,
            .Extent = { kExtent, kExtent },
            .HeightScale = kHeightScale,
            .Before = masks,
            .After = masks,
            .Edge = built->Edge,
            .Table = *built->Table,
            .Registry = built->Canonical->Registry,
            .ExtraChangedRegion = region,
            .OldHeights = &baseHeights,
        });
        EXPECT_FALSE(edit.has_value()) << "loss of natural trees in a kindless FollowsForest contributor must fall back to full rebuild";
    }

    TEST(KestrelForestEdit, UnchangedSplatmapMaskedPatchUsesComparablePlanesAndAvoidsFalseRebuild)
    {
        const TArray<f32> baseHeights = MakeSlopedHeights(kResolution);
        TerrainMaterial material;
        constexpr u32 kSplatRes = 64;
        material.InitializeCPUSplatmaps(kSplatRes);
        auto& splat0 = material.GetSplatmapData(0);
        for (i32 i = 0; i < splat0.Num(); i += 4)
            splat0[i] = 255u;
        // Mask out a patch [20..36, 20..36] on channel 0.
        for (u32 z = 20; z < 36; ++z)
            for (u32 x = 20; x < 36; ++x)
                splat0[static_cast<i32>((z * kSplatRes + x) * 4u)] = 0u;

        TArray<FoliageLayer> authored;
        FoliageLayer spruce;
        spruce.Name = "Spruce";
        spruce.Enabled = true;
        spruce.FollowsForest = true;
        spruce.SplatmapChannel = 0;
        spruce.Density = 0.015f;
        spruce.MinScale = 0.8f;
        spruce.MaxScale = 1.2f;
        spruce.MinHeight = 10.0f;
        spruce.MaxHeight = 16.0f;
        spruce.BaseColor = { 0.22f, 0.38f, 0.20f };
        spruce.MaxSlopeAngle = 45.0f;
        spruce.MinAltitude = 0.0f;
        spruce.MaxAltitude = 1000.0f;
        spruce.ForestEdgeWidth = 30.0f;
        FoliageTreeKind edgeKind;
        edgeKind.Name = "Edge";
        edgeKind.Share = 0.05f;
        edgeKind.EdgeShare = 0.8f;
        spruce.Kinds.Add(edgeKind);
        authored.Add(spruce);
        const TArray<FoliageLayer> layers = FoliageKinds::Expand(authored);

        auto terrain = TerrainData::FromCPUHeights(kResolution, baseHeights);
        ASSERT_TRUE(terrain);
        auto fullMasks = FoliagePlacement::SnapshotMasks(&material, terrain.get());
        fullMasks.Forest = ForestMask{};
        auto built = BuildFullForest(layers, baseHeights, kResolution, fullMasks);
        ASSERT_TRUE(built && built->Canonical && built->Table);

        // Mirror KeepPublishedMasks: Before has emptied Planes while After borrows live planes.
        FoliagePlacement::MaskSnapshot publishedBefore = fullMasks;
        for (auto& plane : publishedBefore.Planes)
            plane.Empty();
        auto borrowedAfter = FoliagePlacement::BorrowMasks(&material, terrain.get());
        borrowedAfter.Forest = ForestMask{};

        // Small grade strictly inside the masked-out patch (splat [24..30] => height [48..60]).
        TArray<f32> gradedHeights = baseHeights;
        for (u32 z = 48; z < 56; ++z)
            for (u32 x = 48; x < 56; ++x)
                gradedHeights[static_cast<i32>(z * kResolution + x)] += 0.002f;
        const f32 step = kExtent / static_cast<f32>(kResolution - 1u);
        const glm::vec4 region(46.0f * step, 46.0f * step, 57.0f * step, 57.0f * step);

        // With unchanged splatmap, Prepare borrows After's planes for Before -> succeeds (no false full rebuild).
        auto localOk = FFoliageClearingEdit::Prepare({
            .Layers = layers,
            .Heights = gradedHeights,
            .Resolution = kResolution,
            .Extent = { kExtent, kExtent },
            .HeightScale = kHeightScale,
            .Before = publishedBefore,
            .After = borrowedAfter,
            .Edge = built->Edge,
            .Table = *built->Table,
            .Registry = built->Canonical->Registry,
            .ExtraChangedRegion = region,
            .OldHeights = &baseHeights,
            .SplatmapChanged = false,
        });
        EXPECT_TRUE(localOk.has_value()) << "unchanged splatmap in a masked-out patch must not trigger a false full rebuild";

        // With SplatmapChanged = true and Before missing planes, strict rule falls back to full rebuild.
        auto strictFallback = FFoliageClearingEdit::Prepare({
            .Layers = layers,
            .Heights = gradedHeights,
            .Resolution = kResolution,
            .Extent = { kExtent, kExtent },
            .HeightScale = kHeightScale,
            .Before = publishedBefore,
            .After = borrowedAfter,
            .Edge = built->Edge,
            .Table = *built->Table,
            .Registry = built->Canonical->Registry,
            .ExtraChangedRegion = region,
            .OldHeights = &baseHeights,
            .SplatmapChanged = true,
        });
        EXPECT_FALSE(strictFallback.has_value()) << "changed splatmap without previous planes must fall back to full rebuild";
    }

    TEST(KestrelForestEdit, Repeated200SmallHeightWideningsMatchFullRebuildWithoutDrift)
    {
        const TArray<f32> baseHeights = MakeSlopedHeights(kResolution);
        const TArray<FoliageLayer> layers = MakeForestLayers();
        const glm::vec2 extent(kExtent, kExtent);
        const std::vector<FoliageBoundsProfile> profiles(static_cast<sizet>(layers.Num()), DefaultProfile());

        FoliagePlacement::MaskSnapshot masks;
        masks.Forest = ForestMask{};
        auto incremental = BuildFullForest(layers, baseHeights, kResolution, masks);
        ASSERT_TRUE(incremental && incremental->Canonical && incremental->Table);

        // Find a chunk with >= 2 plants where the tallest plant and another surviving plant sit on
        // different height posts, then widen that chunk's YRange 200 times by < 0.5 quantization step
        // per edit while keeping the other plant untouched.
        const auto& initTable = *incremental->Table;
        const auto& initReg = incremental->Canonical->Registry;
        const f32 step = kExtent / static_cast<f32>(kResolution - 1u);
        i32 targetChunk = -1;
        u32 raiseX = 0;
        u32 raiseZ = 0;
        for (i32 c = 0; c < initTable.GetChunks().Num() && targetChunk < 0; ++c)
        {
            const auto& chunk = initTable.GetChunks()[c];
            if (chunk.Count() < 2u || !(chunk.YRange > 0.25f))
                continue;
            const FoliageInstanceRecord* tallest = nullptr;
            for (u32 s = 0; s < chunk.Count(); ++s)
            {
                const auto id = initReg.GetIdForBufferRow(chunk.Layer(), initTable.GetLayerRow(FoliageTreeTable::MakeRef(static_cast<u32>(c), s)));
                const auto* rec = initReg.Find(id);
                if (rec && (!tallest || rec->m_Position.y > tallest->m_Position.y))
                    tallest = rec;
            }
            if (!tallest)
                continue;
            const u32 tx = static_cast<u32>(std::clamp<i32>(static_cast<i32>(std::lround(tallest->m_Position.x / step)), 2, static_cast<i32>(kResolution) - 3));
            const u32 tz = static_cast<u32>(std::clamp<i32>(static_cast<i32>(std::lround(tallest->m_Position.z / step)), 2, static_cast<i32>(kResolution) - 3));
            bool hasUntouchedSurvivor = false;
            for (u32 s = 0; s < chunk.Count(); ++s)
            {
                const auto id = initReg.GetIdForBufferRow(chunk.Layer(), initTable.GetLayerRow(FoliageTreeTable::MakeRef(static_cast<u32>(c), s)));
                const auto* rec = initReg.Find(id);
                if (!rec || rec == tallest)
                    continue;
                const f32 gx = rec->m_Position.x / step;
                const f32 gz = rec->m_Position.z / step;
                // Untouched if outside the bilinear support [tx-1, tx+1] x [tz-1, tz+1] and in the middle of YRange.
                const f32 frac = (rec->m_Position.y - chunk.YMin) / chunk.YRange;
                if ((std::abs(gx - static_cast<f32>(tx)) > 1.25f || std::abs(gz - static_cast<f32>(tz)) > 1.25f) &&
                    frac > 0.15f && frac < 0.85f)
                {
                    hasUntouchedSurvivor = true;
                    break;
                }
            }
            if (hasUntouchedSurvivor)
            {
                targetChunk = c;
                raiseX = tx;
                raiseZ = tz;
            }
        }
        ASSERT_GE(targetChunk, 0) << "could not find a multi-plant chunk with an isolated tallest plant and mid-range survivor";

        TArray<f32> curHeights = baseHeights;
        const glm::vec4 region(static_cast<f32>(raiseX - 2u) * step, static_cast<f32>(raiseZ - 2u) * step,
                               static_cast<f32>(raiseX + 2u) * step, static_cast<f32>(raiseZ + 2u) * step);
        const f32 initialYRange = incremental->Table->GetChunks()[targetChunk].YRange;
        for (i32 iter = 0; iter < 200; ++iter)
        {
            const f32 rangeBefore = incremental->Table->GetChunks()[targetChunk].YRange;
            // Choose a tiny normalized bump (~0.35 of a 16-bit Y quantization step) so the old
            // quantized-code re-encoding rounds back to the same code and drifts every edit.
            const f32 targetWorldDelta = 0.35f * (rangeBefore / 65535.0f);
            const f32 deltaNorm = std::max(targetWorldDelta / kHeightScale * 2.0f, 1e-6f);
            TArray<f32> nextHeights = curHeights;
            nextHeights[static_cast<i32>(raiseZ * kResolution + raiseX)] += deltaNorm;
            auto edit = FFoliageClearingEdit::Prepare({
                .Layers = layers,
                .Heights = nextHeights,
                .Resolution = kResolution,
                .Extent = extent,
                .HeightScale = kHeightScale,
                .Before = masks,
                .After = masks,
                .Edge = incremental->Edge,
                .Table = *incremental->Table,
                .Registry = incremental->Canonical->Registry,
                .ExtraChangedRegion = region,
                .OldHeights = &curHeights,
            });
            ASSERT_TRUE(edit.has_value()) << "iter " << iter;
            edit->Apply(layers, profiles, *incremental->Table, incremental->Canonical->Registry);
            const f32 rangeAfter = incremental->Table->GetChunks()[targetChunk].YRange;
            ASSERT_GT(rangeAfter, rangeBefore) << "chunk YRange must actually widen on iter " << iter;
            curHeights = std::move(nextHeights);
        }
        EXPECT_GT(incremental->Table->GetChunks()[targetChunk].YRange, initialYRange);

        // Compare every row's decoded Y against a fresh full rebuild: canonical-Y re-encoding stays within 1 step.
        auto full = BuildFullForest(layers, curHeights, kResolution, masks);
        ASSERT_TRUE(full && full->Table);
        ExpectSameForest(*incremental, *full);

        const auto& incTable = *incremental->Table;
        const auto& fullTable = *full->Table;
        ASSERT_EQ(incTable.GetChunks().Num(), fullTable.GetChunks().Num());
        const auto& ic = incTable.GetChunks()[targetChunk];
        const auto& fc = fullTable.GetChunks()[targetChunk];
        ASSERT_EQ(ic.Count(), fc.Count());
        f32 maxYDrift = 0.0f;
        for (u32 s = 0; s < ic.Count(); ++s)
        {
            const auto& ir = incTable.GetRows()[static_cast<i32>(ic.FirstRow + s)];
            const auto& fr = fullTable.GetRows()[static_cast<i32>(fc.FirstRow + s)];
            const f32 iy = ic.YMin + static_cast<f32>(ir.HeightYaw & 0xffffu) / 65535.0f * ic.YRange;
            const f32 fy = fc.YMin + static_cast<f32>(fr.HeightYaw & 0xffffu) / 65535.0f * fc.YRange;
            maxYDrift = std::max(maxYDrift, std::abs(iy - fy));
        }
        const f32 twoSteps = 2.0f * (fc.YRange / 65535.0f);
        EXPECT_LE(maxYDrift, twoSteps) << "200 small Y widenings must not accumulate quantization drift (drift="
                                       << maxYDrift << ", 2 steps=" << twoSteps << ")";
    }

    TEST(KestrelForestEdit, TemporalHistoryInvalidationPolicyTriggersWhenVisibleFoliageChanges)
    {
        EXPECT_FALSE(FoliageRenderer::ShouldInvalidateTemporalHistoriesForLocalEdit(/*chunksChanged=*/false, /*canopyRepainted=*/false));
        EXPECT_TRUE(FoliageRenderer::ShouldInvalidateTemporalHistoriesForLocalEdit(/*chunksChanged=*/true, /*canopyRepainted=*/false));
        EXPECT_TRUE(FoliageRenderer::ShouldInvalidateTemporalHistoriesForLocalEdit(/*chunksChanged=*/false, /*canopyRepainted=*/true));
        EXPECT_TRUE(FoliageRenderer::ShouldInvalidateTemporalHistoriesForLocalEdit(/*chunksChanged=*/true, /*canopyRepainted=*/true));
    }

    TEST(KestrelForestEdit, RefreshSplatmapRegionDoesNotChangeOrBumpWhenNoTexelChanges)
    {
        const TArray<f32> baseHeights = MakeSlopedHeights(kResolution);
        auto terrain = TerrainData::FromCPUHeights(kResolution, baseHeights);
        ASSERT_TRUE(terrain);

        TArray<TerrainLayerRule> rules;
        TerrainLayerRule meadow;
        meadow.LayerIndex = 0;
        meadow.MinHeight = 0.0f;
        meadow.MaxHeight = 1.0f;
        meadow.MinSlopeDeg = 0.0f;
        meadow.MaxSlopeDeg = 30.0f;
        rules.Add(meadow);
        TerrainLayerRule cliff;
        cliff.LayerIndex = 1;
        cliff.MinHeight = 0.0f;
        cliff.MaxHeight = 1.0f;
        cliff.MinSlopeDeg = 30.0f;
        cliff.MaxSlopeDeg = 90.0f;
        rules.Add(cliff);

        TerrainMaterial material;
        TerrainGenerator::GenerateSplatmap(material, *terrain, rules, kExtent, kExtent, kHeightScale, 64u);
        const u64 revBefore = material.GetSplatmapRevision();

        // Refreshing an unchanged region must report false and leave revision unchanged.
        const bool unchanged = TerrainGenerator::RefreshSplatmapRegion(
            material, *terrain, rules, { kExtent, kExtent, kHeightScale }, { 40u, 40u, 48u, 48u });
        EXPECT_FALSE(unchanged);
        EXPECT_EQ(material.GetSplatmapRevision(), revBefore);

        // Creating a steep cliff (> 30 deg) inside [40..48] must change splatmap texels and return true.
        TArray<f32> cliffPatch;
        cliffPatch.SetNumUninitialized(8 * 8);
        for (u32 z = 0; z < 8; ++z)
            for (u32 x = 0; x < 8; ++x)
                cliffPatch[static_cast<i32>(z * 8 + x)] = (x % 2 == 0) ? 0.0f : 1.0f;
        ASSERT_TRUE(terrain->ReplaceRegion(40u, 40u, 8u, 8u, { cliffPatch.GetData(), static_cast<sizet>(cliffPatch.Num()) }));
        const bool changed = TerrainGenerator::RefreshSplatmapRegion(
            material, *terrain, rules, { kExtent, kExtent, kHeightScale }, { 40u, 40u, 48u, 48u });
        EXPECT_TRUE(changed);
    }
} // namespace Kestrel::Tests
