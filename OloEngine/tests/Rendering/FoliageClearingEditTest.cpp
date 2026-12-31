// OLO_TEST_LAYER: L3
// A trail through a forest that is already there (issue #2092): the edit leaves the forest a whole
// rebuild would place, changes nothing it does not touch, and says so when it cannot.
#include "OloEnginePCH.h"

#include "FoliageTreeTableTestSupport.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Terrain/Foliage/FoliageClearingEdit.h"
#include "OloEngine/Terrain/Foliage/FoliageKinds.h"
#include "OloEngine/Terrain/Foliage/ForestCanopy.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <set>
#include <tuple>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        constexpr f32 kExtent = 768.0f;
        constexpr u32 kChannel = 5;
        constexpr u32 kMaskResolution = 256;

        // Two species, one of them with an edge kind and a dead one, on a terrain with an opening.
        [[nodiscard]] TreeTableForest Forest()
        {
            TreeTableForest forest;
            forest.Extent = kExtent;
            TArray<FoliageLayer> authored;
            authored.Add(TreeTableLayer("Spruce", 0.02f));
            authored.Add(TreeTableLayer("Larch", 0.006f));
            for (auto& layer : authored)
            {
                layer.UseAuthoredMesh = true;
                layer.MeshPath = "Assets/Models/Tree.obj";
                layer.ForestEdgeWidth = 30.0f;
                layer.ExclusionSplatmapChannel = static_cast<i32>(kChannel);
            }
            FoliageTreeKind edge;
            edge.Name = "Edge";
            edge.MeshPath = "Assets/Models/EdgeTree.obj";
            edge.Share = 0.05f;
            edge.EdgeShare = 0.8f;
            FoliageTreeKind young;
            young.Name = "Young";
            young.MeshPath = "Assets/Models/YoungTree.obj";
            young.Share = young.EdgeShare = 0.1f;
            young.HeightScale = 0.4f;
            authored[0].Kinds.Add(edge);
            authored[0].Kinds.Add(young);
            forest.Layers = FoliageKinds::Expand(authored);
            ForestMask mask;
            mask.Openings.Add(glm::vec3(550.0f, 520.0f, 60.0f));
            forest.Masks.Forest = mask;
            forest.Masks.Resolution = kMaskResolution;
            for (auto& plane : forest.Masks.Planes)
                plane.Init(0, static_cast<i32>(kMaskResolution * kMaskResolution * 4u));
            return forest;
        }

        [[nodiscard]] ForestCorridor Trail()
        {
            return { { 60.0f, 90.0f }, { 420.0f, 300.0f }, 24.0f };
        }

        [[nodiscard]] std::optional<FFoliageClearingEdit> Prepare(const TreeTableForest& before, const TreeTableForest& after,
                                                                  const FFoliageGenerationPayload& built, i32 treesAround = -1)
        {
            const auto heights = after.Heights();
            return FFoliageClearingEdit::Prepare({
                .Layers = after.Layers,
                .Heights = heights,
                .Resolution = TreeTableForest::kResolution,
                .Extent = { kExtent, kExtent },
                .HeightScale = after.HeightScale,
                .Before = before.Masks,
                .After = after.Masks,
                .Edge = built.Edge,
                .Table = *built.Table,
                .Registry = built.Canonical->Registry,
                .TreesAround = treesAround,
            });
        }

        void Apply(FFoliageClearingEdit& edit, const TreeTableForest& forest, FFoliageGenerationPayload& built)
        {
            const std::vector<FoliageBoundsProfile> profiles(static_cast<sizet>(forest.Layers.Num()), TreeTableForest::Profile());
            edit.Apply(forest.Layers, profiles, *built.Table, built.Canonical->Registry);
        }

        using Cell = std::tuple<u32, u32, u32>; // layer, cell x, cell z

        [[nodiscard]] std::map<Cell, FoliageInstanceRecord> ByCell(const FoliageInstanceRegistry& registry)
        {
            std::map<Cell, FoliageInstanceRecord> plants;
            for (const auto& record : registry.GetRecords())
                EXPECT_TRUE(plants.emplace(Cell{ record.m_LayerIndex, record.m_Key.m_CellX, record.m_Key.m_CellZ }, record).second);
            return plants;
        }

        // The table and the registry name the same plants, both ways, and every index in the registry is right.
        void ExpectConsistent(const FFoliageGenerationPayload& built)
        {
            const auto& table = *built.Table;
            const auto& registry = built.Canonical->Registry;
            u32 plants = 0;
            for (u32 c = 0; c < table.GetHeader().ChunkCount; ++c)
            {
                const auto& chunk = table.GetChunks()[static_cast<i32>(c)];
                const auto box = table.GetChunkBounds(c);
                u32 lastCell = 0;
                for (u32 slot = 0; slot < table.GetChunkCapacity(c); ++slot)
                {
                    const u32 row = table.GetLayerRow(FoliageTreeTable::MakeRef(c, slot));
                    const auto id = registry.GetIdForBufferRow(chunk.Layer(), row);
                    if (slot >= chunk.Count())
                    {
                        ASSERT_EQ(id, kInvalidFoliageInstanceId) << "an empty row names a plant";
                        continue;
                    }
                    ++plants;
                    const auto* record = registry.Find(id);
                    ASSERT_NE(record, nullptr);
                    ASSERT_EQ(record->m_BufferIndex, row);
                    ASSERT_EQ(record->m_LayerIndex, chunk.Layer());
                    ASSERT_EQ(registry.FindByPlacement(record->m_Key), id);
                    const auto tree = table.Decode(FoliageTreeTable::MakeRef(c, slot));
                    ASSERT_LT(glm::distance(tree.Position, record->m_Position), 0.005f);
                    ASSERT_NEAR(tree.Height, record->m_Height, 1.0e-3f);
                    ASSERT_TRUE(glm::all(glm::lessThanEqual(box.Min, record->m_LocalBounds.Min + 0.005f)));
                    ASSERT_TRUE(glm::all(glm::greaterThanEqual(box.Max, record->m_LocalBounds.Max - 0.005f)));
                    const u32 cell = record->m_Key.m_CellZ % 8u * 8u + record->m_Key.m_CellX % 8u;
                    ASSERT_TRUE(slot == 0u || cell > lastCell) << "the slots of a chunk follow the generator's order";
                    lastCell = cell;
                }
            }
            EXPECT_EQ(plants, static_cast<u32>(registry.GetRecords().Num()));
            EXPECT_EQ(plants, table.GetHeader().PlantCount);
            u32 byLayer = 0;
            u32 byTile = 0;
            for (const auto& layer : table.GetLayers())
                byLayer += layer.PlantCount;
            for (const auto& tile : table.GetTiles())
                byTile += tile.Plants;
            EXPECT_EQ(byLayer, plants);
            EXPECT_EQ(byTile, plants);

            u32 grouped = 0;
            for (i32 g = 0; g < registry.GetGroups().Num(); ++g)
            {
                const auto& group = registry.GetGroups()[g];
                ASSERT_FALSE(group.m_Instances.IsEmpty());
                ASSERT_EQ(group.m_Instances.Num(), group.m_RecordIndices.Num());
                ASSERT_TRUE(std::is_sorted(group.m_Instances.begin(), group.m_Instances.end()));
                ASSERT_EQ(group.m_RepresentedCount + group.m_UnsupportedCount, static_cast<u32>(group.m_Instances.Num()));
                BoundingBox bounds = registry.GetRecords()[static_cast<i32>(group.m_RecordIndices[0])].m_LocalBounds;
                for (i32 i = 0; i < group.m_Instances.Num(); ++i, ++grouped)
                {
                    const auto& record = registry.GetRecords()[static_cast<i32>(group.m_RecordIndices[i])];
                    ASSERT_EQ(record.m_Id, group.m_Instances[i]);
                    ASSERT_EQ(record.m_GroupIndex, static_cast<u32>(g));
                    bounds = bounds.Union(record.m_LocalBounds);
                }
                ASSERT_LT(glm::length(bounds.Min - group.m_LocalBounds.Min) + glm::length(bounds.Max - group.m_LocalBounds.Max), 1.0e-3f);
            }
            EXPECT_EQ(grouped, plants);
        }

        // The forest is the one a whole build places: the same plants, bit for bit.
        void ExpectSamePlants(const FFoliageGenerationPayload& edited, const FFoliageGenerationPayload& rebuilt)
        {
            const auto now = ByCell(edited.Canonical->Registry);
            const auto wanted = ByCell(rebuilt.Canonical->Registry);
            ASSERT_EQ(now.size(), wanted.size());
            for (const auto& [cell, record] : wanted)
            {
                const auto found = now.find(cell);
                ASSERT_NE(found, now.end()) << "layer " << std::get<0>(cell) << " cell " << std::get<1>(cell) << ", " << std::get<2>(cell);
                EXPECT_TRUE(Math::BitwiseEqual(found->second.m_Position, record.m_Position));
                EXPECT_TRUE(Math::BitwiseEqual(found->second.m_Scale, record.m_Scale));
                EXPECT_TRUE(Math::BitwiseEqual(found->second.m_Height, record.m_Height));
                EXPECT_TRUE(Math::BitwiseEqual(found->second.m_Rotation, record.m_Rotation));
                EXPECT_EQ(found->second.m_StateHash, record.m_StateHash);
            }
            EXPECT_EQ(edited.Canonical->Registry.GetCensus(), rebuilt.Canonical->Registry.GetCensus());
        }
    } // namespace

    TEST(FoliageClearingEdit, ACutLeavesTheForestARebuildPlaces)
    {
        const auto forest = Forest();
        auto built = forest.Build();
        ASSERT_TRUE(built && built->Table);
        ASSERT_GT(built->Table->GetLayers()[2].PlantCount, 50u) << "no edge trees, so the kinds are not tested";
        const auto before = ByCell(built->Canonical->Registry);
        const auto rowsBefore = built->Table->GetRows();
        const auto chunksBefore = built->Table->GetChunks();
        const u64 generation = built->Canonical->Registry.GetGeneration();

        auto cut = forest;
        cut.Masks.Clearings.Add(Trail());
        auto edit = Prepare(forest, cut, *built);
        ASSERT_TRUE(edit.has_value());
        Apply(*edit, cut, *built);
        EXPECT_GT(edit->GetRemoved(), 100u);
        EXPECT_EQ(edit->GetAdded(), 0u);
        ExpectConsistent(*built);
        ExpectSamePlants(*built, *cut.Build());
        EXPECT_EQ(built->Canonical->Registry.GetLastDelta().m_Retired.Num(), static_cast<i32>(edit->GetRemoved()));
        EXPECT_GT(built->Canonical->Registry.GetGeneration(), generation);

        // Everything else is as it was: the ids, and every byte of the chunks that were not touched.
        for (const auto& record : built->Canonical->Registry.GetRecords())
            EXPECT_EQ(record.m_Id, before.at({ record.m_LayerIndex, record.m_Key.m_CellX, record.m_Key.m_CellZ }).m_Id);
        const std::set<u32> touched(edit->GetChunks().begin(), edit->GetChunks().end());
        const auto& table = *built->Table;
        EXPECT_LT(touched.size(), table.GetHeader().ChunkCount / 2u);
        for (u32 c = 0; c < table.GetHeader().ChunkCount; ++c)
        {
            const auto& chunk = table.GetChunks()[static_cast<i32>(c)];
            if (touched.contains(c))
                continue;
            ASSERT_EQ(std::memcmp(&chunk, &chunksBefore[static_cast<i32>(c)], sizeof(chunk)), 0);
            ASSERT_EQ(std::memcmp(&table.GetRows()[static_cast<i32>(chunk.FirstRow)], &rowsBefore[static_cast<i32>(chunk.FirstRow)],
                                  chunk.Count() * sizeof(FFoliageTreeRow)),
                      0);
        }
    }

    TEST(FoliageClearingEdit, TakingTheTrailBackGivesTheForestBack)
    {
        const auto forest = Forest();
        auto built = forest.Build();
        const auto before = ByCell(built->Canonical->Registry);
        const auto rowsBefore = built->Table->GetRows();
        auto cut = forest;
        cut.Masks.Clearings.Add(Trail());
        auto remove = Prepare(forest, cut, *built);
        ASSERT_TRUE(remove.has_value());
        Apply(*remove, cut, *built);

        auto restore = Prepare(cut, forest, *built);
        ASSERT_TRUE(restore.has_value());
        Apply(*restore, forest, *built);
        EXPECT_EQ(restore->GetAdded(), remove->GetRemoved());
        EXPECT_EQ(restore->GetRemoved(), 0u);
        ExpectConsistent(*built);
        ExpectSamePlants(*built, *forest.Build());
        // A tree that comes back is a new tree, and one that stayed is not.
        u32 returned = 0;
        std::set<FoliageInstanceId> ids;
        for (const auto& [cell, record] : ByCell(built->Canonical->Registry))
        {
            EXPECT_TRUE(ids.insert(record.m_Id).second);
            returned += record.m_Id != before.at(cell).m_Id ? 1u : 0u;
        }
        EXPECT_EQ(returned, remove->GetRemoved());
        // The next whole build recognises every one of them, those that came back too.
        const auto rebuilt = forest.Build(built->Canonical);
        ASSERT_TRUE(rebuilt);
        EXPECT_EQ(rebuilt->Canonical->Registry.GetLastDelta().m_Survived, static_cast<u32>(ids.size()));
        EXPECT_TRUE(rebuilt->Canonical->Registry.GetLastDelta().m_Added.IsEmpty());
        // All but the wind phase, which comes from the id, is what the first build wrote.
        ASSERT_EQ(built->Table->GetRows().Num(), rowsBefore.Num());
        for (i32 i = 0; i < rowsBefore.Num(); ++i)
        {
            const auto& row = built->Table->GetRows()[i];
            ASSERT_EQ(row.PlanXZ, rowsBefore[i].PlanXZ);
            ASSERT_EQ(row.HeightYaw, rowsBefore[i].HeightYaw);
            ASSERT_EQ(row.Shape, rowsBefore[i].Shape);
            ASSERT_EQ(row.TintPhase & 0xffffffu, rowsBefore[i].TintPhase & 0xffffffu);
        }
    }

    TEST(FoliageClearingEdit, ATrailMovedInTheExclusionFieldRemovesAndRestoresAtOnce)
    {
        const auto forest = Forest();
        const auto withStrip = [&forest](u32 firstRow)
        {
            auto out = forest;
            out.Masks.ConstructionChannel = kChannel;
            out.Masks.Construction.Init(0, static_cast<i32>(kMaskResolution * kMaskResolution));
            for (u32 z = firstRow; z < firstRow + 6u; ++z)
                for (u32 x = 30; x < 200; ++x)
                    out.Masks.Construction[static_cast<i32>(z * kMaskResolution + x)] = 255;
            return out;
        };
        auto built = forest.Build();
        const auto first = withStrip(60);
        const auto second = withStrip(64);
        auto edit = Prepare(forest, first, *built);
        ASSERT_TRUE(edit.has_value());
        Apply(*edit, first, *built);
        EXPECT_GT(edit->GetRemoved(), 20u);
        ExpectConsistent(*built);
        ExpectSamePlants(*built, *first.Build());

        edit = Prepare(first, second, *built);
        ASSERT_TRUE(edit.has_value());
        Apply(*edit, second, *built);
        EXPECT_GT(edit->GetRemoved(), 5u);
        EXPECT_GT(edit->GetAdded(), 5u);
        ExpectConsistent(*built);
        ExpectSamePlants(*built, *second.Build());

        // The same field again is no edit at all.
        edit = Prepare(second, second, *built);
        ASSERT_TRUE(edit.has_value());
        EXPECT_TRUE(edit->GetChange().IsEmpty());
        EXPECT_TRUE(edit->GetChunks().IsEmpty());
    }

    TEST(FoliageClearingEdit, ALayerWhoseFirstChunkWasClearedStillFollowsItsMesh)
    {
        const auto forest = Forest();
        auto built = forest.Build();
        ASSERT_TRUE(built && built->Table);
        auto& registry = built->Canonical->Registry;
        // A trail as wide as the square of the layer's first chunk, along the middle of it.
        const u32 cell = built->Table->GetChunks()[0].Cell;
        const f32 size = built->Table->GetLayers()[0].ChunkSize;
        const glm::vec2 corner = glm::vec2(cell & 0xffffu, cell >> 16u) * size;
        auto cut = forest;
        cut.Masks.Clearings.Add(ForestCorridor{ corner + glm::vec2(0.0f, 0.5f * size), corner + glm::vec2(size, 0.5f * size), 1.2f * size });
        auto edit = Prepare(forest, cut, *built);
        ASSERT_TRUE(edit.has_value());
        Apply(*edit, cut, *built);
        ASSERT_EQ(registry.GetIdForBufferRow(0, 0), kInvalidFoliageInstanceId) << "the first chunk still has a plant";
        ASSERT_NE(registry.FindAnyPlant(0), kInvalidFoliageInstanceId);

        // The layer's mesh has streamed in.
        registry.BeginMetadataUpdate();
        EXPECT_TRUE(registry.UpdateLayerMetadata(0, cut.Layers[0], FoliageRepresentation::AuthoredMesh, false, TreeTableForest::Profile()));
        u32 plants = 0;
        for (const auto& record : registry.GetRecords())
        {
            if (record.m_LayerIndex != 0u)
                continue;
            ++plants;
            ASSERT_EQ(record.m_Representation, FoliageRepresentation::AuthoredMesh);
        }
        EXPECT_EQ(registry.GetLastDelta().m_Updated, plants);
        EXPECT_EQ(registry.GetCensus().m_AuthoredMeshInstances, plants);
        registry.BeginMetadataUpdate();
        EXPECT_FALSE(registry.UpdateLayerMetadata(0, cut.Layers[0], FoliageRepresentation::AuthoredMesh, false, TreeTableForest::Profile()));
    }

    TEST(FoliageClearingEdit, WhatIsNotLocalIsRefusedAndNothingChanges)
    {
        const auto forest = Forest();
        // Half the terrain.
        auto huge = forest;
        huge.Masks.Clearings.Add(ForestCorridor{ { 0.0f, 384.0f }, { kExtent, 384.0f }, 400.0f });
        auto built = forest.Build();
        const auto before = ByCell(built->Canonical->Registry);
        EXPECT_FALSE(Prepare(forest, huge, *built).has_value());
        EXPECT_EQ(ByCell(built->Canonical->Registry).size(), before.size());
        ExpectConsistent(*built);

        // A forest that was built around a trail has no rows for the trees that stood there.
        auto cut = forest;
        cut.Masks.Clearings.Add(Trail());
        auto around = cut.Build();
        EXPECT_FALSE(Prepare(cut, forest, *around).has_value());
        ExpectConsistent(*around);
    }

    TEST(FoliageClearingEdit, TheRepaintedCanopyIsTheOneARebuildPaints)
    {
        const auto forest = Forest();
        auto built = forest.Build();
        TArray<TArray<FoliagePlacement::Placement>> trees;
        FoliageKinds::GenerateLayers(forest.Layers, forest.Heights(), TreeTableForest::kResolution, forest.Masks, kExtent, kExtent,
                                     forest.HeightScale, trees);
        constexpr u32 kSize = 1024;
        const glm::vec2 extent(kExtent);
        // The crowns' colour is not under test, so no texture is read.
        auto layers = forest.Layers;
        for (auto& layer : layers)
        {
            layer.MeshPath.Empty();
            layer.UseAuthoredMesh = false;
        }
        auto image = ForestImage::FromTrees(kSize, extent, layers, trees, {});
        ASSERT_EQ(image.Size, kSize);
        const auto untouched = image.Pixels;

        auto cut = forest;
        cut.Masks.Clearings.Add(Trail());
        const std::span<const ForestCorridor> clearings(cut.Masks.Clearings.GetData(), 1);
        const f32 square = FoliagePlacement::ClearingChange(extent).GetSquare().x;
        const auto squares = static_cast<i32>(std::ceil(ForestCanopy::CrownReach(layers) / square));
        ASSERT_GE(squares, 1);
        auto edit = Prepare(forest, cut, *built, 2 * squares);
        ASSERT_TRUE(edit.has_value());
        ASSERT_TRUE(image.Repaint(extent, layers, edit->GetTrees(), clearings, edit->GetChange(), squares));

        TArray<TArray<FoliagePlacement::Placement>> left;
        FoliageKinds::GenerateLayers(cut.Layers, cut.Heights(), TreeTableForest::kResolution, cut.Masks, kExtent, kExtent,
                                     cut.HeightScale, left);
        const auto whole = ForestImage::FromTrees(kSize, extent, layers, left, clearings);
        u32 changed = 0;
        u32 wrong = 0;
        for (i32 i = 0; i < whole.Pixels.Num(); ++i)
        {
            changed += whole.Pixels[i] != untouched[i] ? 1u : 0u;
            wrong += whole.Pixels[i] != image.Pixels[i] ? 1u : 0u;
        }
        EXPECT_GT(changed, 1000u) << "the trail left no mark on the canopy";
        EXPECT_EQ(wrong, 0u);
    }

    TEST(FoliageClearingEdit, ADiagonalTrailMarksItsCourseAndNotTheBoxAroundIt)
    {
        FoliagePlacement::MaskSnapshot before;
        FoliagePlacement::MaskSnapshot after;
        const ForestCorridor trail{ { 1000.0f, 1000.0f }, { 7000.0f, 8000.0f }, 30.0f };
        after.Clearings.Add(trail);
        const auto change = FoliagePlacement::CompareClearings(before, after, glm::vec2(10000.0f));
        for (f32 t = 0.0f; t <= 1.0f; t += 0.001f)
        {
            const glm::vec2 along = glm::mix(trail.From, trail.To, t);
            const glm::vec2 side = 14.9f * glm::normalize(glm::vec2(-7000.0f, 6000.0f));
            EXPECT_TRUE(change.Touches(along - side, along - side) && change.Touches(along + side, along + side)) << t;
        }
        EXPECT_FALSE(change.Touches({ 1000.0f, 5000.0f }, { 3000.0f, 8000.0f }));
        i32 marked = 0;
        for (const glm::ivec4& r : change.Rectangles(0))
            marked += (r.z - r.x) * (r.w - r.y);
        EXPECT_LT(marked, 1500) << "squares of 39 m along 9.2 km";
    }

    TEST(FoliageClearingEdit, TheRectanglesOfAChangeCoverEachMarkedSquareOnce)
    {
        using FoliagePlacement::ClearingChange;
        ClearingChange change({ 2560.0f, 1280.0f }); // squares of 10 m by 5 m
        EXPECT_TRUE(change.IsEmpty());
        EXPECT_TRUE(change.Rectangles(3).IsEmpty());
        change.Mark({ 101.0f, 51.0f }, { 199.0f, 59.0f });
        change.Mark({ 150.0f, 61.0f }, { 151.0f, 300.0f });
        change.Mark({ -500.0f, -500.0f }, { 1.0f, 1.0f });
        EXPECT_TRUE(change.Touches({ 120.0f, 52.0f }, { 121.0f, 53.0f }));
        EXPECT_FALSE(change.Touches({ 215.0f, 52.0f }, { 216.0f, 53.0f }));
        EXPECT_TRUE(change.Touches({ 215.0f, 52.0f }, { 216.0f, 53.0f }, 3));
        for (const i32 grow : { 0, 2 })
        {
            std::map<std::pair<i32, i32>, u32> covered;
            for (const glm::ivec4& r : change.Rectangles(grow))
                for (i32 z = r.y; z < r.w; ++z)
                    for (i32 x = r.x; x < r.z; ++x)
                        ++covered[{ x, z }];
            for (i32 z = 0; z < ClearingChange::kSize; ++z)
                for (i32 x = 0; x < ClearingChange::kSize; ++x)
                {
                    const glm::vec2 middle((static_cast<f32>(x) + 0.5f) * 10.0f, (static_cast<f32>(z) + 0.5f) * 5.0f);
                    const auto found = covered.find({ x, z });
                    EXPECT_EQ(found == covered.end() ? 0u : found->second, change.Touches(middle, middle, grow) ? 1u : 0u) << x << ", " << z;
                }
        }
    }

    TEST(FoliageClearingEdit, LocalHeightEditUpdatesOnlyTouchedPlantsAndPreservesIdentity)
    {
        const auto forest = Forest();
        auto built = forest.Build();
        ASSERT_TRUE(built && built->Table);
        const auto before = ByCell(built->Canonical->Registry);

        const TArray<f32> oldHeights = forest.Heights();
        TArray<f32> editedHeights = oldHeights;
        constexpr u32 kRes = TreeTableForest::kResolution;
        for (u32 z = 40; z < 48; ++z)
            for (u32 x = 40; x < 48; ++x)
                editedHeights[static_cast<i32>(z * kRes + x)] += 0.002f;

        const f32 step = kExtent / static_cast<f32>(kRes - 1u);
        const glm::vec4 region(38.0f * step, 38.0f * step, 49.0f * step, 49.0f * step);
        auto edit = FFoliageClearingEdit::Prepare({
            .Layers = forest.Layers,
            .Heights = editedHeights,
            .Resolution = kRes,
            .Extent = { kExtent, kExtent },
            .HeightScale = forest.HeightScale,
            .Before = forest.Masks,
            .After = forest.Masks,
            .Edge = built->Edge,
            .Table = *built->Table,
            .Registry = built->Canonical->Registry,
            .ExtraChangedRegion = region,
            .OldHeights = &oldHeights,
        });
        ASSERT_TRUE(edit.has_value());
        EXPECT_GT(edit->GetUpdated(), 0u);
        Apply(*edit, forest, *built);
        ExpectConsistent(*built);
        for (const auto& [cell, record] : ByCell(built->Canonical->Registry))
            if (const auto prev = before.find(cell); prev != before.end())
                EXPECT_EQ(record.m_Id, prev->second.m_Id);
    }
} // namespace OloEngine::Tests
