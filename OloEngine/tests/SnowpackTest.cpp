// OLO_TEST_LAYER: L1
#include "OloEnginePCH.h"

#include "OloEngine/Snow/Snowpack.h"
#include "OloEngine/Snow/SnowGrid.h"
#include "OloEngine/Snow/SnowAccumulationSystem.h"

#include <gtest/gtest.h>
#include <array>

namespace OloEngine::Snowpack
{
    TEST(SnowClipmap, UndisturbedReferenceIntegratesEnabledGrowthAndMeltOnly)
    {
        SnowAccumulationSettings settings;
        settings.Enabled = true;
        settings.AccumulationRate = 0.0f;
        settings.RestorationRate = 10.0f;
        settings.MeltRate = 0.0f;
        EXPECT_FLOAT_EQ(SnowAccumulationSystem::AdvanceUndisturbedDepth(0.0f, settings, 1.0f), 0.0f);
        settings.SnowDensity = 1.0f;
        settings.AccumulationRate = 1.0f;
        settings.MaxDepth = 0.5f;
        settings.MeltRate = 0.05f;
        const f32 first = SnowAccumulationSystem::AdvanceUndisturbedDepth(0.0f, settings, 1.0f);
        EXPECT_NEAR(first, 0.25f, 1e-6f);
        EXPECT_NEAR(SnowAccumulationSystem::AdvanceUndisturbedDepth(first, settings, 1.0f), 0.45f, 1e-6f);
        settings.Enabled = false;
        EXPECT_FLOAT_EQ(SnowAccumulationSystem::AdvanceUndisturbedDepth(first, settings, 1.0f), first);
    }

    TEST(Snowpack, DumpSettlesIntoDenserBaseWithoutLosingWater)
    {
        Column pack;
        EXPECT_EQ(AdvanceHour(pack, { .Snow = 40'000, .Air = -40 }), 0);
        const i32 depth = pack.DepthMm();
        for (i32 hour = 0; hour < 72; ++hour)
            EXPECT_EQ(AdvanceHour(pack, { .Air = -40 }), 0);
        EXPECT_LT(pack.DepthMm(), depth);
        EXPECT_EQ(pack.Old, 40'000);
        EXPECT_LT(pack.Temperature, 0);
        EXPECT_TRUE(pack.IsValid());
    }

    TEST(Snowpack, SunnyWeekRemovesTheSunFacingSlopeFirst)
    {
        Column south{ .Old = 90'000 };
        Column north = south;
        for (i32 hour = 0; hour < 7 * 24; ++hour)
        {
            const bool day = hour % 24 < 10;
            AdvanceHour(south, { .Air = 30, .Insolation = day ? 800 : 0 });
            AdvanceHour(north, { .Air = 30, .Insolation = day ? 100 : 0 });
        }
        EXPECT_EQ(south, Column{});
        EXPECT_GT(north.DepthMm(), 0);
    }

    TEST(Snowpack, RainDestroysFreshSurfaceAndFreezesToCrust)
    {
        Column pack{ .Fresh = 20'000 };
        const i32 runoff = AdvanceHour(pack, { .Rain = 12'000, .Air = 40 });
        EXPECT_EQ(pack.Mass() + runoff, 32'000);
        EXPECT_GT(runoff, 0);
        EXPECT_EQ(pack.Fresh, 0);
        EXPECT_GT(pack.Liquid, 0);
        EXPECT_EQ(Driftable(pack, 120), 0);
        AdvanceHour(pack, { .Air = -120 });
        EXPECT_GT(pack.Crust, 0);
        EXPECT_EQ(pack.Liquid, 0);
        EXPECT_TRUE(pack.IsValid());
    }

    // A crust that snow has buried is no surface: when that snow grows old in its turn, the ice does not come back up.
    TEST(Snowpack, SnowThatSettlesOnACrustBuriesItForGood)
    {
        Snowpack::Column snow{ .Old = 80'000, .Crust = 900, .OldDensity = 250 };
        for (i32 hour = 0; hour < 10; ++hour)
            (void)Snowpack::AdvanceHour(snow, { .Snow = 1'000, .Air = -60 });
        for (i32 hour = 0; hour < 100; ++hour)
            (void)Snowpack::AdvanceHour(snow, { .Air = -60 });
        EXPECT_EQ(snow.Fresh, 0);
        EXPECT_EQ(snow.Crust, 0);
        // A dusting buries a thick crust only in part.
        Snowpack::Column iced{ .Old = 80'000, .Crust = 5'000, .OldDensity = 250 };
        (void)Snowpack::AdvanceHour(iced, { .Snow = 1'000, .Air = -60 });
        for (i32 hour = 0; hour < 100; ++hour)
            (void)Snowpack::AdvanceHour(iced, { .Air = -60 });
        EXPECT_EQ(iced.Crust, 4'000);
    }

    TEST(Snowpack, WindDepositsOnlyLooseSurfaceOnLeeSlope)
    {
        Grid grid(2);
        grid[0].Snow = { .Fresh = 10'000, .Old = 40'000 };
        const i64 before = grid.IntegratedMass();
        const std::array<i32, 4> lee{ -200, 300, 0, 0 };
        grid.Drift(0, 1, 0, 0, lee);
        grid.FinishDrift();
        EXPECT_EQ(grid[1].Snow.Mass(), 0);
        grid.Drift(0, 1, 0, 120, lee);
        grid.FinishDrift();
        EXPECT_GT(grid[1].Snow.DepthMm(), 0);
        EXPECT_EQ(grid[0].Snow.Old, 40'000);
        EXPECT_EQ(grid.IntegratedMass(), before);
    }

    TEST(Snowpack, SubdivisionPreservesHistoryAndConservesAcrossUnequalAreas)
    {
        Grid grid(2);
        const Column history{ 13'051, 45'612, 0, 701, 178, 344, -21, 17 };
        grid[0].Snow = history;
        grid[1].Snow = { .Fresh = 1000, .Liquid = 23 };
        const i64 before = grid.IntegratedMass();
        ASSERT_TRUE(grid.Refine(0));
        EXPECT_FALSE(grid.Refine(0));
        for (i32 z = 0; z < Grid::kSide; ++z)
            for (i32 x = 0; x < Grid::kSide; ++x)
                EXPECT_EQ(grid[grid.Index(x, z)].Snow, history);
        EXPECT_EQ(grid.IntegratedMass(), before);
        std::array<i32, 19> lee{};
        lee[1] = 100;
        grid.Drift(grid.Index(3, 0), 1, 0, 110, lee);
        grid.FinishDrift();
        EXPECT_GT(grid[1].Snow.Fresh, 1000);
        EXPECT_EQ(grid.IntegratedMass(), before);
        ASSERT_TRUE(grid.Refine(1));
        EXPECT_EQ(grid[grid.Index(6, 2)].Snow.Liquid, 23);
        EXPECT_EQ(grid.IntegratedMass(), before);
    }
} // namespace OloEngine::Snowpack
