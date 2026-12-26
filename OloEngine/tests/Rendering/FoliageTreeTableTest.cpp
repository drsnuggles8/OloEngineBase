// OLO_TEST_LAYER: L3
// The tree table (issue #2092): 16 bytes hold a plant to within a millimetre or two, every
// plant is in exactly one place, and what a cut or a sculpt changes stays where it happened.
#include "OloEnginePCH.h"
#include "FoliageTreeTableTestSupport.h"

#include "OloEngine/Math/Math.h"
#include "OloEngine/Terrain/Foliage/FoliageWind.h"

#include <glm/gtc/constants.hpp>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <set>
#include <tuple>

namespace OloEngine::Tests
{
    namespace
    {
        TreeTableForest Forest()
        {
            TreeTableForest forest;
            forest.Layers.Add(TreeTableLayer("Spruce", 0.02f));
            forest.Layers.Add(TreeTableLayer("Off", 0.02f));
            forest.Layers[1].Enabled = false;
            forest.Layers.Add(TreeTableLayer("Larch", 0.007f));
            forest.Masks.Forest = ForestMask{};
            forest.Masks.Forest->Seed = 7;
            forest.Masks.Forest->PatchMetres = 60.0f;
            return forest;
        }

        // The refs of every plant, layer by layer.
        TArray<u32> AllRefs(const FFoliageTreeTable& table)
        {
            TArray<u32> refs;
            for (u32 layer = 0; layer < table.GetHeader().LayerCount; ++layer)
                table.AppendRefs(layer, refs);
            return refs;
        }

        const FoliageInstanceRecord& RecordOf(const FoliageInstanceRegistry& registry, const FFoliageTreeTable& table, u32 ref)
        {
            const u32 layer = table.GetChunks()[static_cast<i32>(ref >> 6u)].Layer();
            const auto* record = registry.Find(registry.GetIdForBufferRow(layer, table.GetLayerRow(ref)));
            EXPECT_NE(record, nullptr);
            return *record;
        }

        f32 TurnBetween(f32 a, f32 b)
        {
            const f32 turns = std::abs(a - b) / glm::two_pi<f32>();
            return std::min(turns - std::floor(turns), std::ceil(turns) - turns) * glm::two_pi<f32>();
        }
    } // namespace

    TEST(FoliageTreeTable, SixteenBytesHoldEveryPlantWithinItsStep)
    {
        const auto built = Forest().Build();
        ASSERT_TRUE(built && built->Table);
        const auto& table = *built->Table;
        const auto& registry = built->Canonical->Registry;
        const auto refs = AllRefs(table);
        ASSERT_EQ(refs.Num(), registry.GetRecords().Num());
        ASSERT_GT(refs.Num(), 3000);
        EXPECT_EQ(table.GetLayers()[1].PlantCount, 0u) << "a disabled layer keeps its record and holds no plant";

        std::set<FoliageInstanceId> seen;
        std::set<u32> seeds;
        for (const u32 ref : refs)
        {
            const auto& record = RecordOf(registry, table, ref);
            EXPECT_TRUE(seen.insert(record.m_Id).second) << "two refs name one plant";
            const auto tree = table.Decode(ref);
            const auto& layer = table.GetLayers()[static_cast<i32>(record.m_LayerIndex)];
            const auto& chunk = table.GetChunks()[static_cast<i32>(ref >> 6u)];
            // Half a 16-bit step, and a float's own rounding at these coordinates.
            const f32 plan = 0.5f * layer.ChunkSize / 65535.0f + 1.0e-4f;
            EXPECT_LT(plan, 0.0011f) << "the step has to stay under what a pixel shows";
            EXPECT_NEAR(tree.Position.x, record.m_Position.x, plan);
            EXPECT_NEAR(tree.Position.z, record.m_Position.z, plan);
            EXPECT_NEAR(tree.Position.y, record.m_Position.y, 0.5f * chunk.YRange / 65535.0f + 1.0e-4f);
            EXPECT_NEAR(tree.Scale, record.m_Scale, layer.ScaleRange / 65535.0f + 1.0e-6f);
            EXPECT_NEAR(tree.Height, record.m_Height, layer.HeightRange / 65535.0f + 1.0e-5f);
            EXPECT_LT(TurnBetween(tree.Rotation, record.m_Rotation), glm::two_pi<f32>() / 65536.0f + 1.0e-5f);
            EXPECT_LT(TurnBetween(tree.WindPhase, FoliageWindPhase(record.m_Id)), glm::two_pi<f32>() / 256.0f);
            EXPECT_FLOAT_EQ(tree.Seed, FoliageTreeTable::SeedOf(record, layer.ChunkSize / 8.0f, layer.Salt));
            EXPECT_GE(tree.Seed, 0.0f);
            EXPECT_LT(tree.Seed, 1.0f);
            seeds.insert(static_cast<u32>(tree.Seed * 16777216.0f));
        }
        // The plants' own draws are what thinning and hand-overs decorrelate by.
        EXPECT_GT(seeds.size(), static_cast<sizet>(refs.Num()) * 99 / 100);
        f64 mean = 0.0;
        for (const u32 seed : seeds)
            mean += static_cast<f64>(seed) / 16777216.0;
        EXPECT_NEAR(mean / static_cast<f64>(seeds.size()), 0.5, 0.02);
    }

    // Ground cover (FoliageLayer::CoverRadius) has no registry: its refs come from the table itself.
    TEST(FoliageTreeTable, GroundCoverGetsARefAndTheGroundsNormalForEveryTuft)
    {
        // 16 tufts a square metre around a camera 7 km from the terrain's corner, with every third one buried.
        constexpr f32 kSpacing = 0.25f;
        constexpr glm::uvec2 kFirst(28003u, 27998u);
        TArray<FoliagePlacement::Placement> plants;
        for (u32 z = 0; z < 70u; ++z)
        {
            for (u32 x = 0; x < 90u; ++x)
            {
                if ((x + z) % 3u == 0u)
                    continue;
                FoliagePlacement::Placement plant;
                plant.m_CellX = kFirst.x + x;
                plant.m_CellZ = kFirst.y + z;
                const f32 draw = FoliagePlacement::HashCellUnit(x, z, 5u);
                plant.m_Row.PositionScale = glm::vec4((static_cast<f32>(plant.m_CellX) + draw) * kSpacing, 900.0f + 0.3f * static_cast<f32>(x) * kSpacing,
                                                      (static_cast<f32>(plant.m_CellZ) + 1.0f - draw) * kSpacing, 0.5f + 0.2f * draw);
                plant.m_Row.RotationHeight = glm::vec4(draw * 6.0f, 0.4f + 0.3f * draw, 1.0f, draw * 5.0f);
                plant.m_Row.ColorAlpha = glm::vec4(1.4f * draw, 0.6f, 0.2f, 0.0f);
                plants.Add(plant);
            }
        }
        // Ground that turns from one side to the other over the patch.
        const auto groundNormal = [](glm::vec2 at)
        {
            return glm::normalize(glm::vec3(0.6f * std::sin((at.x - 7000.0f) * 0.1f), 1.0f, 0.4f * std::cos((at.y - 7000.0f) * 0.1f)));
        };
        auto table = Ref<FFoliageTreeTable>::Create();
        TArray<u32> refs;
        table->AddCover(plants, kSpacing, 11u, TreeTableForest::Profile(), groundNormal, refs);
        ASSERT_TRUE(table->Finish());
        ASSERT_EQ(refs.Num(), plants.Num());
        EXPECT_EQ(table->GetHeader().MovedCount, 0u);
        std::set<u32> seen;
        for (i32 i = 0; i < plants.Num(); ++i)
        {
            const auto& row = plants[i].m_Row;
            ASSERT_TRUE(seen.insert(refs[i]).second) << "two tufts share a ref";
            const auto tuft = table->Decode(refs[i]);
            ASSERT_LT(glm::distance(tuft.Position, glm::vec3(row.PositionScale)), 0.002f);
            ASSERT_NEAR(tuft.Scale, row.PositionScale.w, 1.0e-4f);
            ASSERT_NEAR(tuft.Height, row.RotationHeight.y, 1.0e-4f);
            ASSERT_LT(TurnBetween(tuft.WindPhase, row.RotationHeight.w), glm::two_pi<f32>() / 256.0f);
            ASSERT_LT(glm::length(tuft.Tint - glm::vec3(row.ColorAlpha)), 0.01f);
            ASSERT_GT(glm::dot(tuft.GroundNormal, groundNormal({ row.PositionScale.x, row.PositionScale.z })), 0.9998f);
        }
        // A tree has no ground normal, and the shaders then leave its own alone.
        const auto built = Forest().Build();
        ASSERT_TRUE(built && built->Table);
        EXPECT_EQ(built->Table->Decode(0u).GroundNormal, glm::vec3(0.0f));
    }

    TEST(FoliageTreeTable, TheTintSurvivesEightBits)
    {
        const auto forest = Forest();
        const auto built = forest.Build();
        ASSERT_TRUE(built && built->Table);
        const auto& table = *built->Table;
        TArray<FoliagePlacement::Placement> plants;
        TArray<f32> heights;
        // The generator's own colours, in its order; the table's are in chunk order.
        std::map<std::tuple<u32, u32>, glm::vec3> tints;
        for (u32 z = 0; z < 129; ++z)
            for (u32 x = 0; x < 129; ++x)
                heights.Add(0.4f + 0.2f * std::sin(static_cast<f32>(x) * 0.09f) * std::cos(static_cast<f32>(z) * 0.07f));
        FoliagePlacement::GenerateLayer(forest.Layers[0], 0, heights, 129, forest.Masks, forest.Extent, forest.Extent, forest.HeightScale, plants);
        for (const auto& plant : plants)
            tints[{ plant.m_CellX, plant.m_CellZ }] = glm::vec3(plant.m_Row.ColorAlpha);
        TArray<u32> refs;
        table.AppendRefs(0, refs);
        ASSERT_EQ(refs.Num(), plants.Num());
        const f32 step = table.GetLayers()[0].TintScale / 255.0f;
        EXPECT_LT(step, 0.006f);
        for (const u32 ref : refs)
        {
            const auto& record = RecordOf(built->Canonical->Registry, table, ref);
            const auto found = tints.find({ record.m_Key.m_CellX, record.m_Key.m_CellZ });
            ASSERT_NE(found, tints.end());
            EXPECT_LT(glm::length(table.Decode(ref).Tint - found->second), step);
        }
    }

    TEST(FoliageTreeTable, AChunkHoldsAtMost64PlantsAndItsBoxHoldsAllTheyDraw)
    {
        const auto built = Forest().Build();
        ASSERT_TRUE(built && built->Table);
        const auto& table = *built->Table;
        const auto& registry = built->Canonical->Registry;
        u32 plants = 0;
        for (u32 c = 0; c < table.GetHeader().ChunkCount; ++c)
        {
            const auto& chunk = table.GetChunks()[static_cast<i32>(c)];
            ASSERT_GE(chunk.Count(), 1u);
            ASSERT_LE(chunk.Count(), FoliageTreeTable::kChunkPlants);
            EXPECT_EQ(chunk.FirstRow, plants) << "rows follow the chunks";
            plants += chunk.Count();
            const auto box = table.GetChunkBounds(c);
            for (u32 slot = 0; slot < chunk.Count(); ++slot)
            {
                // The bound the registry gives the plant, at full precision.
                const auto& plant = RecordOf(registry, table, FoliageTreeTable::MakeRef(c, slot)).m_LocalBounds;
                EXPECT_TRUE(glm::all(glm::lessThanEqual(box.Min, plant.Min + 0.002f))) << c << "/" << slot;
                EXPECT_TRUE(glm::all(glm::greaterThanEqual(box.Max, plant.Max - 0.002f))) << c << "/" << slot;
            }
        }
        EXPECT_EQ(plants, table.GetHeader().RowCount);
        u32 sized = 0;
        for (const u32 layer : { 0u, 1u, 2u })
            for (const auto& tile : table.GetTiles(layer))
                sized += tile.Plants;
        EXPECT_EQ(sized, plants) << "the capacity estimate counts every plant once";
    }

    TEST(FoliageTreeTable, SixHundredTreesAHectareFitTheMemoryTarget)
    {
        // 600 trees a hectare in three species, over 1 km^2. The issue's target is 80 MB for
        // 3.4 million trees, which is 24 bytes a tree with everything.
        TreeTableForest forest;
        forest.Extent = 1024.0f;
        for (const auto& [name, density] : { std::pair{ "Spruce", 0.036f }, std::pair{ "Larch", 0.012f }, std::pair{ "Pine", 0.012f } })
            forest.Layers.Add(TreeTableLayer(name, density));
        const auto built = forest.Build();
        ASSERT_TRUE(built && built->Table);
        const auto& table = *built->Table;
        const auto trees = static_cast<f64>(table.GetHeader().RowCount);
        ASSERT_GT(trees, 60000.0);
        const f64 bytesPerTree = static_cast<f64>(table.GetGpuBytes()) / trees;
        RecordProperty("bytesPerTree", std::to_string(bytesPerTree));
        EXPECT_LT(bytesPerTree, 18.0) << "16 bytes a tree and 64 a chunk";
    }

    TEST(FoliageTreeTable, ACutEmptiesPlacesInItsChunksAndLeavesTheOthersAlone)
    {
        auto forest = Forest();
        const auto before = forest.Build();
        forest.Masks.Clearings.Add(ForestCorridor{ { 0.0f, 100.0f }, { 512.0f, 100.0f }, 12.0f });
        const auto after = forest.Build(before->Canonical);
        ASSERT_TRUE(before->Table && after->Table);
        ASSERT_LT(after->Table->GetHeader().RowCount, before->Table->GetHeader().RowCount);
        EXPECT_EQ(after->Table->GetHeader().MovedCount, 0u) << "a cut moved a tree";

        // A chunk keeps its square whatever is cut, so chunks pair up by layer and cell.
        std::map<std::pair<u32, u32>, u32> kept;
        for (u32 c = 0; c < after->Table->GetHeader().ChunkCount; ++c)
            kept[{ after->Table->GetChunks()[static_cast<i32>(c)].Layer(), after->Table->GetChunks()[static_cast<i32>(c)].Cell }] = c;
        u32 untouched = 0;
        for (const auto& old : before->Table->GetChunks())
        {
            const auto size = before->Table->GetLayers()[static_cast<i32>(old.Layer())].ChunkSize;
            const f32 z = static_cast<f32>(old.Cell >> 16u) * size;
            if (z <= 106.0f && z + size >= 94.0f)
                continue;
            const auto found = kept.find({ old.Layer(), old.Cell });
            ASSERT_NE(found, kept.end());
            const auto& now = after->Table->GetChunks()[static_cast<i32>(found->second)];
            ASSERT_EQ(now.Count(), old.Count());
            for (u32 slot = 0; slot < old.Count(); ++slot)
                EXPECT_TRUE(Math::BitwiseEqual(after->Table->GetRows()[static_cast<i32>(now.FirstRow + slot)].PlanXZ,
                                               before->Table->GetRows()[static_cast<i32>(old.FirstRow + slot)].PlanXZ));
            EXPECT_EQ(now.Survived[0], old.Count() >= 32u ? ~0u : (1u << old.Count()) - 1u);
            ++untouched;
        }
        EXPECT_GT(untouched, 20u);
    }

    TEST(FoliageTreeTable, OnlyAMovedPlantCarriesWhereItWas)
    {
        auto forest = Forest();
        const auto before = forest.Build();
        const auto same = forest.Build(before->Canonical);
        EXPECT_EQ(same->Table->GetHeader().MovedCount, 0u);
        EXPECT_EQ(same->Table->GetGpuBytes(), before->Table->GetGpuBytes());

        forest.Lift = 3.0f;
        const auto lifted = forest.Build(before->Canonical);
        const auto& table = *lifted->Table;
        ASSERT_EQ(table.GetHeader().MovedCount, table.GetHeader().RowCount) << "the sculpt lifted every plant";
        i32 pose = 0;
        for (const auto& chunk : table.GetChunks())
        {
            EXPECT_EQ(chunk.FirstMoved, static_cast<u32>(pose));
            for (u32 slot = 0; slot < chunk.Count(); ++slot, ++pose)
            {
                ASSERT_NE(chunk.Moved[slot >> 5u] & (1u << (slot & 31u)), 0u);
                const u32 c = static_cast<u32>(&chunk - table.GetChunks().GetData());
                EXPECT_NEAR(table.Decode(FoliageTreeTable::MakeRef(c, slot)).Position.y - table.GetMovedPoses()[pose].PositionScale.y, 3.0f, 0.01f);
            }
        }
    }

    TEST(FoliageTreeTable, NewBoundsAreOneLayerRecord)
    {
        auto built = Forest().Build();
        auto& table = *built->Table;
        const auto rows = table.GetRows();
        const auto chunks = table.GetChunks();
        const auto boxBefore = table.GetChunkBounds(0);
        FoliageBoundsProfile wider;
        wider.m_HalfExtentXZHeightScaled = 0.6f;
        EXPECT_TRUE(table.SetProfile(0, wider));
        EXPECT_FALSE(table.SetProfile(0, wider)) << "an unchanged profile asks for no upload";
        EXPECT_GT(table.GetChunkBounds(0).Max.x, boxBefore.Max.x);
        EXPECT_EQ(std::memcmp(rows.GetData(), table.GetRows().GetData(), static_cast<sizet>(rows.Num()) * sizeof(FFoliageTreeRow)), 0);
        EXPECT_EQ(std::memcmp(chunks.GetData(), table.GetChunks().GetData(), static_cast<sizet>(chunks.Num()) * sizeof(FFoliageChunkRecord)), 0);
    }

    TEST(FoliageTreeTable, OrderingKeepsEveryPlantWhateverTheCallerRepeats)
    {
        TArray<FoliagePlacement::Placement> plants;
        for (u32 i = 0; i < 150; ++i)
        {
            FoliagePlacement::Placement plant;
            plant.m_CellX = i < 100 ? 3u : 20u; // one hundred in one cell
            plant.m_CellZ = 9u;
            plants.Add(plant);
        }
        TArray<u32> rowOf;
        TArray<FoliageTreeTable::FChunkSpan> chunks;
        FoliageTreeTable::OrderIntoChunks(plants, rowOf, chunks);
        std::set<u32> rows;
        for (const u32 row : rowOf)
            rows.insert(row);
        EXPECT_EQ(rows.size(), 150u);
        ASSERT_EQ(chunks.Num(), 3);
        EXPECT_EQ(chunks[0].Count, 64u);
        EXPECT_EQ(chunks[1].Count, 36u);
        EXPECT_EQ(chunks[2].Count, 50u);
        EXPECT_EQ(chunks[2].CellX, 2u);
    }

    // One flat grid over the squares of these terrains would have billions of places, or 2^32, which is none.
    TEST(FoliageTreeTable, AFewPlantsFarApartAreOrderedUpToTheLastCellAndRefusedPastIt)
    {
        for (const u32 lastChunk : { 45056u, 65535u, 65536u, 536870911u })
        {
            SCOPED_TRACE(lastChunk);
            TArray<FoliagePlacement::Placement> plants;
            const auto add = [&plants](u32 chunkX, u32 chunkZ, u32 cell)
            {
                FoliagePlacement::Placement plant;
                plant.m_CellX = chunkX * FoliageTreeTable::kChunkCells + cell;
                plant.m_CellZ = chunkZ * FoliageTreeTable::kChunkCells;
                plant.m_Row.PositionScale = glm::vec4(plant.m_CellX, 0.0f, plant.m_CellZ, 1.0f);
                plant.m_Row.RotationHeight = glm::vec4(0.0f, 1.0f, 1.0f, 0.0f);
                plants.Add(plant);
            };
            add(lastChunk, lastChunk, 0);
            add(0, 0, 0);
            add(lastChunk, lastChunk, 1);
            add(1, 0, 0);
            add(lastChunk, 0, 0);
            TArray<u32> rowOf;
            TArray<FoliageTreeTable::FChunkSpan> chunks;
            FoliageTreeTable::OrderIntoChunks(plants, rowOf, chunks);
            const std::array<u32, 5> rows{ 3u, 0u, 4u, 1u, 2u };
            ASSERT_EQ(rowOf.Num(), 5);
            for (i32 i = 0; i < 5; ++i)
                EXPECT_EQ(rowOf[i], rows[static_cast<sizet>(i)]) << i;
            ASSERT_EQ(chunks.Num(), 4);
            EXPECT_EQ(chunks[1].CellX, 1u);
            EXPECT_EQ(chunks[2].CellX, lastChunk);
            EXPECT_EQ(chunks[2].CellZ, 0u);
            EXPECT_EQ(chunks[3].CellX, lastChunk);
            EXPECT_EQ(chunks[3].CellZ, lastChunk);
            EXPECT_EQ(chunks[3].First, 3u);
            EXPECT_EQ(chunks[3].Count, 2u);

            auto table = Ref<FFoliageTreeTable>::Create();
            TArray<u32> refs;
            table->AddCover(plants, 1.0f, 3u, TreeTableForest::Profile(), [](glm::vec2)
                            { return glm::vec3(0.0f, 1.0f, 0.0f); }, refs);
            EXPECT_EQ(table->Finish(), lastChunk <= 65535u);
        }
    }

    TEST(FoliageTreeTable, ATileIsASquareOfChunksWithItsPlantsInOneRun)
    {
        TreeTableForest forest;
        forest.Extent = 1536.0f;
        forest.Layers.Add(TreeTableLayer("Spruce", 0.04f)); // 5 m a cell, 40 m a chunk: 39 chunks across
        forest.Layers.Add(TreeTableLayer("Larch", 0.004f));
        const auto built = forest.Build();
        ASSERT_TRUE(built && built->Table);
        const auto& table = *built->Table;
        EXPECT_EQ(FoliageTreeTable::TileEdge(32), 1u);
        EXPECT_EQ(FoliageTreeTable::TileEdge(33), 2u);
        EXPECT_EQ(FoliageTreeTable::TileEdge(300), 16u);

        u32 chunk = 0;
        u32 row = 0;
        for (const u32 layer : { 0u, 1u })
        {
            u32 across = 0;
            for (const auto& record : table.GetChunks())
                if (record.Layer() == layer)
                    across = std::max({ across, (record.Cell & 0xffffu) + 1u, (record.Cell >> 16u) + 1u });
            const u32 edge = FoliageTreeTable::TileEdge(across);
            EXPECT_EQ(edge, layer == 0u ? 2u : 1u);
            ASSERT_LE(table.GetTiles(layer).size(), 1024u);
            std::set<std::pair<u32, u32>> squares;
            for (const FFoliageTreeTile& tile : table.GetTiles(layer))
            {
                EXPECT_EQ(tile.Layer, layer);
                ASSERT_EQ(tile.FirstChunk, chunk);
                ASSERT_EQ(tile.FirstRow, row);
                const u32 first = table.GetChunks()[static_cast<i32>(chunk)].Cell;
                EXPECT_TRUE(squares.insert({ (first & 0xffffu) / edge, (first >> 16u) / edge }).second) << "two tiles on one square";
                const auto box = table.GetTileBounds(tile);
                for (u32 i = 0; i < tile.ChunkCount; ++i, ++chunk)
                {
                    const auto& record = table.GetChunks()[static_cast<i32>(chunk)];
                    EXPECT_EQ((record.Cell & 0xffffu) / edge, (first & 0xffffu) / edge);
                    EXPECT_EQ((record.Cell >> 16u) / edge, (first >> 16u) / edge);
                    EXPECT_EQ(record.FirstRow, row);
                    row += record.Count();
                    // The chunk's own box is rounded outwards by up to two 255ths of its square.
                    const f32 slack = table.GetLayers()[static_cast<i32>(layer)].ChunkSize * 2.1f / 255.0f;
                    const auto held = table.GetChunkBounds(chunk);
                    EXPECT_TRUE(glm::all(glm::lessThanEqual(box.Min, held.Min + slack)));
                    EXPECT_TRUE(glm::all(glm::greaterThanEqual(box.Max, held.Max - slack)));
                }
                EXPECT_EQ(row, tile.FirstRow + tile.RowCount);
            }
        }
        EXPECT_EQ(chunk, table.GetHeader().ChunkCount);
        EXPECT_EQ(row, table.GetHeader().RowCount);
    }
} // namespace OloEngine::Tests
