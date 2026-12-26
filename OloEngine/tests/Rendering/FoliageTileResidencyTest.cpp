// OLO_TEST_LAYER: L3
// Which plants are on the GPU (issue #2092): every one a camera can draw, at rows of their own,
// and few others, wherever the camera goes.
#include "OloEnginePCH.h"

#include "FoliageTreeTableTestSupport.h"
#include "OloEngine/Terrain/Foliage/FoliageResidentTable.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        using Residency = FFoliageTileResidency;

        constexpr f32 kExtent = 2048.0f;
        constexpr std::array kReaches{ 260.0f, 140.0f };

        [[nodiscard]] const Ref<FFoliageTreeTable>& Table()
        {
            static const Ref<FFoliageTreeTable> s_Table = []()
            {
                TreeTableForest forest;
                forest.Extent = kExtent;
                forest.Layers.Add(TreeTableLayer("Spruce", 0.009f));
                forest.Layers.Add(TreeTableLayer("Larch", 0.004f));
                return forest.Build()->Table;
            }();
            return s_Table;
        }

        // Rows the plants within reach of `eye` take, and a failure for each chunk that is
        // within reach and not resident.
        u32 ExpectVisibleResident(const FFoliageTreeTable& table, const Residency& residency, const glm::vec3& eye,
                                  std::span<const f32> reaches)
        {
            u32 rows = 0;
            const auto& tiles = table.GetTiles();
            for (i32 t = 0; t < tiles.Num(); ++t)
            {
                for (u32 c = tiles[t].FirstChunk; c < tiles[t].FirstChunk + tiles[t].ChunkCount; ++c)
                {
                    const auto box = table.GetChunkBounds(c);
                    const f32 distance = glm::length(glm::clamp(eye, box.Min, box.Max) - eye);
                    if (distance > reaches[tiles[t].Layer])
                        continue;
                    rows += table.GetChunks()[static_cast<i32>(c)].Count();
                    EXPECT_NE(residency.GetFirstRow(static_cast<u32>(t)), FoliageTreeTable::kNotResident)
                        << "chunk " << c << " is " << distance << " m away and not on the GPU";
                }
            }
            return rows;
        }

        // No two tiles share a row and none lies past the pool.
        void ExpectRowsDisjoint(const FFoliageTreeTable& table, const Residency& residency)
        {
            std::vector<glm::uvec2> ranges;
            for (i32 t = 0; t < table.GetTiles().Num(); ++t)
                if (const u32 first = residency.GetFirstRow(static_cast<u32>(t)); first != FoliageTreeTable::kNotResident)
                    ranges.emplace_back(first, first + table.GetTiles()[t].RowCount);
            std::ranges::sort(ranges, {}, &glm::uvec2::x);
            u32 rows = 0;
            for (sizet i = 0; i < ranges.size(); ++i)
            {
                rows += ranges[i].y - ranges[i].x;
                EXPECT_LE(ranges[i].y, i + 1 < ranges.size() ? ranges[i + 1].x : residency.GetPoolRows());
            }
            EXPECT_EQ(rows, residency.GetResidentRows());
        }

        [[nodiscard]] glm::vec3 At(f32 x, f32 z)
        {
            return { x, 55.0f, z };
        }
    } // namespace

    TEST(FoliageTileResidency, AWalkAcrossTheMapNeverMissesAPlantAndKeepsAFractionOfThem)
    {
        const auto& table = *Table();
        Residency residency;
        residency.SetKeepWholeRows(0);
        residency.Reset(table);
        ASSERT_GT(table.GetHeader().RowCount, 40000u);

        Residency::FChange change;
        u32 most = 0;
        u32 resizes = 0;
        u32 written = 0;
        u32 steps = 0;
        for (f32 t = 0.0f; t <= 1.0f; t += 0.004f, ++steps)
        {
            const glm::vec3 eye = At(100.0f + 1800.0f * t, 1000.0f + 700.0f * std::sin(t * 9.0f));
            residency.Require(table, { eye, 1.0f }, kReaches, 1u + steps, false, change);
            resizes += change.Resized ? 1u : 0u;
            for (const u32 tile : change.Placed)
                written += table.GetTiles()[static_cast<i32>(tile)].RowCount;
            most = std::max(most, ExpectVisibleResident(table, residency, eye, kReaches));
            ExpectRowsDisjoint(table, residency);
            ASSERT_FALSE(HasFailure()) << "step " << steps;
        }
        EXPECT_LE(resizes, 5u) << "the pool settles at a size";
        EXPECT_LT(residency.GetPoolRows(), table.GetHeader().RowCount / 3u);
        EXPECT_LT(residency.GetPoolRows(), 5u * most) << "a tile that touches the reach comes whole, and there is room to spare";
        EXPECT_LT(written, 4u * table.GetHeader().RowCount) << "tiles are written again and again";
    }

    TEST(FoliageTileResidency, AnEyeThatHasNotMovedFarFindsItsPlantsWithoutACount)
    {
        const auto& table = *Table();
        Residency residency;
        residency.SetKeepWholeRows(0);
        residency.Reset(table);
        Residency::FChange change;
        const glm::vec3 eye = At(900.0f, 900.0f);
        residency.Require(table, { eye, 1.0f }, kReaches, 1, false, change);
        EXPECT_TRUE(change.Resized);
        for (const glm::vec3 step : { glm::vec3(7.9f, 0.0f, 0.0f), glm::vec3(0.0f, 7.9f, 0.0f), glm::vec3(-5.5f, 0.0f, -5.5f) })
        {
            residency.Require(table, { eye + step, 1.0f }, kReaches, 2, false, change);
            EXPECT_TRUE(change.IsEmpty());
            (void)ExpectVisibleResident(table, residency, eye + step, kReaches);
        }
        // A longer reach is counted again whatever the eye does.
        const std::array longer{ 600.0f, 140.0f };
        residency.Require(table, { eye, 1.0f }, longer, 3, false, change);
        EXPECT_FALSE(change.IsEmpty());
        (void)ExpectVisibleResident(table, residency, eye, longer);
    }

    TEST(FoliageTileResidency, ViewsOfOneFrameKeepEachOthersPlants)
    {
        const auto& table = *Table();
        Residency residency;
        residency.SetKeepWholeRows(0);
        residency.Reset(table);
        Residency::FChange change;
        const std::array eyes{ At(200.0f, 200.0f), At(1800.0f, 300.0f), At(1000.0f, 1800.0f) };
        for (u64 frame = 1; frame <= 12; ++frame)
        {
            for (const auto& eye : eyes)
                residency.Require(table, { eye, 1.0f }, kReaches, frame, false, change);
            for (const auto& eye : eyes)
                (void)ExpectVisibleResident(table, residency, eye, kReaches);
        }
        EXPECT_TRUE(change.IsEmpty()) << "standing still writes nothing";
        ExpectRowsDisjoint(table, residency);

        // Two views stop. A view somewhere else takes their rows, and the pool does not grow.
        const u32 pool = residency.GetPoolRows();
        for (u64 frame = 20; frame <= 21; ++frame)
        {
            residency.Require(table, { eyes[0], 1.0f }, kReaches, frame, false, change);
            residency.Require(table, { At(300.0f, 1700.0f), 1.0f }, kReaches, frame, false, change);
        }
        (void)ExpectVisibleResident(table, residency, eyes[0], kReaches);
        (void)ExpectVisibleResident(table, residency, At(300.0f, 1700.0f), kReaches);
        EXPECT_EQ(residency.GetPoolRows(), pool);
        ExpectRowsDisjoint(table, residency);
    }

    TEST(FoliageTileResidency, GoingBackWritesNothingWhileTheRowsAreFree)
    {
        const auto& table = *Table();
        Residency residency;
        residency.SetKeepWholeRows(0);
        residency.Reset(table);
        Residency::FChange change;
        residency.Require(table, { At(700.0f, 700.0f), 1.0f }, kReaches, 1, false, change);
        residency.Require(table, { At(760.0f, 700.0f), 1.0f }, kReaches, 100, false, change);
        residency.Require(table, { At(700.0f, 700.0f), 1.0f }, kReaches, 200, false, change);
        EXPECT_TRUE(change.IsEmpty());
        (void)ExpectVisibleResident(table, residency, At(700.0f, 700.0f), kReaches);
    }

    TEST(FoliageTileResidency, AViewThatComesBackAfterItsPlantsWereReplacedGetsThemAgain)
    {
        const auto& table = *Table();
        Residency residency;
        residency.SetKeepWholeRows(0);
        residency.Reset(table);
        Residency::FChange change;
        const glm::vec3 home = At(400.0f, 400.0f);
        residency.Require(table, { home, 1.0f }, kReaches, 1, false, change);
        // Travel far enough that its rows are used for other plants.
        bool replaced = false;
        for (u32 i = 0; i < 12; ++i)
        {
            residency.Require(table, { At(600.0f + 110.0f * static_cast<f32>(i), 1500.0f), 1.0f }, kReaches, 50u + 10u * i, false, change);
            replaced |= !change.Evicted.IsEmpty();
        }
        ASSERT_TRUE(replaced) << "the walk was too short to take the rows of the first view";
        residency.Require(table, { home, 1.0f }, kReaches, 500, false, change);
        EXPECT_FALSE(change.IsEmpty());
        (void)ExpectVisibleResident(table, residency, home, kReaches);
        ExpectRowsDisjoint(table, residency);
    }

    TEST(FoliageTileResidency, AStretchedTerrainNeedsLessAndAnUnknownStretchNeedsAll)
    {
        const auto& table = *Table();
        Residency residency;
        residency.SetKeepWholeRows(0);
        residency.Reset(table);
        Residency::FChange change;
        // Twice as wide in the world: half the reach in the terrain's own metres.
        residency.Require(table, { At(1000.0f, 1000.0f), 2.0f }, kReaches, 1, false, change);
        const u32 stretched = residency.GetResidentRows();
        residency.Require(table, { At(1000.0f, 1000.0f), 1.0f }, kReaches, 2, false, change);
        EXPECT_LT(stretched, residency.GetResidentRows());
        // A transform that cannot be measured keeps every plant.
        residency.Require(table, { At(1000.0f, 1000.0f), 0.0f }, kReaches, 3, false, change);
        EXPECT_EQ(residency.GetResidentRows(), table.GetHeader().RowCount);
    }

    TEST(FoliageTileResidency, ASmallForestIsKeptWhole)
    {
        TreeTableForest forest;
        forest.Extent = 256.0f;
        forest.Layers.Add(TreeTableLayer("Spruce", 0.02f));
        const auto table = forest.Build()->Table;
        Residency residency;
        residency.Reset(*table);
        Residency::FChange change;
        residency.Require(*table, { At(-5000.0f, 0.0f), 1.0f }, std::array{ 10.0f }, 1, false, change);
        EXPECT_EQ(residency.GetResidentRows(), table->GetHeader().RowCount);
        EXPECT_EQ(residency.GetPoolRows(), table->GetHeader().RowCount);
    }

    TEST(FoliageTileResidency, MovedPosesTakeTwoRowsBehindTheirPlantsAndGiveThemBack)
    {
        TreeTableForest forest;
        forest.Extent = 512.0f;
        forest.Layers.Add(TreeTableLayer("Spruce", 0.02f));
        const auto before = forest.Build();
        forest.Lift = 2.0f;
        const auto table = forest.Build(before->Canonical)->Table;
        const u32 plants = table->GetHeader().RowCount;
        ASSERT_EQ(table->GetHeader().MovedCount, plants);
        Residency residency;
        residency.Reset(*table);
        Residency::FChange change;
        residency.Require(*table, {}, std::array{ 100.0f }, 1, true, change);
        EXPECT_EQ(residency.GetResidentRows(), 3u * plants);
        for (i32 t = 0; t < table->GetTiles().Num(); ++t)
            EXPECT_TRUE(residency.HasMoved(static_cast<u32>(t)));
        residency.ReleaseMoved();
        EXPECT_EQ(residency.GetResidentRows(), plants);
        ExpectRowsDisjoint(*table, residency);
    }
} // namespace OloEngine::Tests
