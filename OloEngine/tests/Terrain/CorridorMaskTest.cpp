// OLO_TEST_LAYER: L1
#include "OloEnginePCH.h"

#include "OloEngine/Terrain/CorridorMask.h"

#include <gtest/gtest.h>
#include <array>
#include <cmath>
#include <limits>

namespace OloEngine::Tests
{
    using namespace CorridorMask;

    TEST(CorridorMask, VariableWidthAndFalloffBoundAGradingRegion)
    {
        std::array<f32, 99> weights{};
        const Knot run[]{ { { -4, 0 }, 1 }, { { 4, 0 }, 3 } };
        ASSERT_TRUE(Rasterize({ { -4, -5 }, { 1, 1 }, 9, 11 }, weights, run, 2));
        // Three metres across the strip at start, middle and end.
        EXPECT_FLOAT_EQ(weights[8 * 9], 0);
        EXPECT_FLOAT_EQ(weights[8 * 9 + 4], 0.5f);
        EXPECT_FLOAT_EQ(weights[8 * 9 + 8], 1);
        // A consumer can enumerate just the affected height samples.
        EXPECT_FLOAT_EQ(std::lerp(12.0f, 10.0f, weights[8 * 9 + 4]), 11.0f);
        EXPECT_FLOAT_EQ(weights.front(), 0);
        EXPECT_FLOAT_EQ(weights.back(), 0);
    }

    TEST(CorridorMask, SplineAndBranchesMatchAcrossSharedTileBoundary)
    {
        const Knot curve[]{ { { 0, 0 }, 0.3f }, { { 4, 4 }, 0.3f }, { { 12, 4 }, 0.3f }, { { 16, 0 }, 0.3f } };
        const Knot branch[]{ { { 4, 4 }, 1 }, { { 12, 8 }, 1 } };
        std::array<f32, 153> whole{};
        ASSERT_TRUE(Rasterize({ {}, { 2, 0.5f }, 9, 17 }, whole, curve, 1, 16));
        // Catmull-Rom passes (8,4.5), half a metre off the straight chord.
        EXPECT_FLOAT_EQ(whole[9 * 9 + 4], 1.0f);
        EXPECT_FLOAT_EQ(whole[12 * 9 + 4], 0.0f);
        ASSERT_TRUE(Rasterize({ {}, { 2, 0.5f }, 9, 17 }, whole, branch));
        EXPECT_FLOAT_EQ(whole[12 * 9 + 4], 1.0f);
        for (u32 offset : { 0u, 4u })
        {
            std::array<f32, 85> tile{};
            const Grid grid{ { 2.0f * offset, 0 }, { 2, 0.5f }, 5, 17 };
            ASSERT_TRUE(Rasterize(grid, tile, branch));
            ASSERT_TRUE(Rasterize(grid, tile, curve, 1, 16));
            for (u32 z = 0; z < 17; ++z)
                for (u32 x = 0; x < 5; ++x)
                    EXPECT_FLOAT_EQ(tile[z * 5 + x], whole[z * 9 + x + offset]);
        }
    }

    TEST(CorridorMask, AGridWithNonOrthogonalAxesPreservesTheWorldMetric)
    {
        const Knot run[]{ { { 1, 1 }, 1.1f }, { { 8, 1 }, 1.1f } };
        std::array<f32, 25> weights{};
        ASSERT_TRUE(Rasterize({ {}, { 2, 0 }, { 1, 1 }, 5, 5 }, weights, run));
        EXPECT_FLOAT_EQ(weights[2 * 5 + 2], 1) << "(6,2) is one metre from the line";
        EXPECT_FLOAT_EQ(weights[3 * 5 + 2], 0);
        EXPECT_FALSE(Rasterize({ {}, { 2, 0 }, { 1, 0 }, 5, 5 }, weights, run)) << "singular grid";
    }

    TEST(CorridorMask, InvalidTailDoesNotPartiallyPaint)
    {
        const Knot path[]{ { { 0, 0 }, 1 }, { { 1, 0 }, 1 }, { { 2, 0 }, std::numeric_limits<f32>::quiet_NaN() } };
        std::array<f32, 2> weights{ 0.25f, 0.0f };
        EXPECT_FALSE(Rasterize({ {}, { 1, 1 }, 2, 1 }, weights, path));
        EXPECT_FLOAT_EQ(weights[0], 0.25f);
        EXPECT_FLOAT_EQ(weights[1], 0.0f);
    }
} // namespace OloEngine::Tests
