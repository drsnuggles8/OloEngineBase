// OLO_TEST_LAYER: unit
#include "OloEnginePCH.h"
#include "OloEngine/UI/UIChart.h"

#include <gtest/gtest.h>
#include <limits>

namespace OloEngine
{
    TEST(UIChartTest, LinePreservesSampleOrderAndUsesYDownCoordinates)
    {
        constexpr f64 values[] = { -3.0, 1.0, -2.0 };
        TArray<UIChartQuad> quads;
        BuildUIChart(values, false, quads);
        ASSERT_EQ(quads.Num(), 2);
        EXPECT_FLOAT_EQ(quads[0].From.x, 0.0f);
        EXPECT_FLOAT_EQ(quads[0].From.y, 1.0f);
        EXPECT_FLOAT_EQ(quads[0].To.x, 0.5f);
        EXPECT_FLOAT_EQ(quads[0].To.y, 0.0f);
        EXPECT_FLOAT_EQ(quads[1].From.x, quads[0].To.x);
        EXPECT_FLOAT_EQ(quads[1].From.y, quads[0].To.y);
        EXPECT_FLOAT_EQ(quads[1].To.x, 1.0f);
        EXPECT_FLOAT_EQ(quads[1].To.y, 0.75f);
    }

    TEST(UIChartTest, BarsShareTheZeroBaselineAndPreserveSign)
    {
        constexpr f64 values[] = { -2.0, 6.0 };
        TArray<UIChartQuad> quads;
        BuildUIChart(values, true, quads);
        ASSERT_EQ(quads.Num(), 2);
        EXPECT_FLOAT_EQ(quads[0].From.y, 0.75f);
        EXPECT_FLOAT_EQ(quads[0].To.y, 1.0f);
        EXPECT_FLOAT_EQ(quads[1].From.y, 0.0f);
        EXPECT_FLOAT_EQ(quads[1].To.y, 0.75f);
        EXPECT_GE(quads[0].From.x, 0.0f);
        EXPECT_LT(quads[0].From.x, quads[0].To.x);
        EXPECT_LT(quads[0].To.x, quads[1].From.x);
        EXPECT_LT(quads[1].From.x, quads[1].To.x);
        EXPECT_LE(quads[1].To.x, 1.0f);

        constexpr f64 negative[] = { -2.0, -4.0 };
        BuildUIChart(negative, true, quads);
        ASSERT_EQ(quads.Num(), 2);
        EXPECT_FLOAT_EQ(quads[0].From.y, 0.0f);
        EXPECT_FLOAT_EQ(quads[0].To.y, 0.5f);
    }

    TEST(UIChartTest, ConstantAndSingleSamplesHaveDefinedGeometry)
    {
        constexpr f64 same[] = { 7.0, 7.0 };
        TArray<UIChartQuad> quads;
        BuildUIChart(same, false, quads);
        ASSERT_EQ(quads.Num(), 1);
        EXPECT_FLOAT_EQ(quads[0].From.y, 0.5f);
        EXPECT_FLOAT_EQ(quads[0].To.y, 0.5f);
        BuildUIChart(same, true, quads);
        ASSERT_EQ(quads.Num(), 2);
        EXPECT_FLOAT_EQ(quads[0].From.y, 0.0f);
        EXPECT_FLOAT_EQ(quads[0].To.y, 1.0f);

        constexpr f64 zero[] = { 0.0 };
        BuildUIChart(zero, false, quads);
        ASSERT_EQ(quads.Num(), 1);
        EXPECT_FLOAT_EQ(quads[0].From.x, 0.5f);
        EXPECT_FLOAT_EQ(quads[0].To.x, 0.5f);
        EXPECT_FLOAT_EQ(quads[0].From.y, 0.5f);
        EXPECT_FLOAT_EQ(quads[0].To.y, 0.5f);
        BuildUIChart(zero, true, quads);
        ASSERT_EQ(quads.Num(), 1);
        EXPECT_FLOAT_EQ(quads[0].From.y, quads[0].To.y);
    }

    TEST(UIChartTest, InvalidSamplesLeaveGapsAndEmptyRefreshClearsOldGeometry)
    {
        constexpr f64 nan = std::numeric_limits<f64>::quiet_NaN();
        constexpr f64 inf = std::numeric_limits<f64>::infinity();
        constexpr f64 values[] = { 1.0, 2.0, nan, 3.0, -inf };
        TArray<UIChartQuad> quads;
        BuildUIChart(values, false, quads);
        ASSERT_EQ(quads.Num(), 2);
        EXPECT_FLOAT_EQ(quads[0].To.x, 0.25f);
        EXPECT_FLOAT_EQ(quads[1].From.x, 0.75f);
        EXPECT_FLOAT_EQ(quads[1].To.x, 0.75f);
        EXPECT_FLOAT_EQ(quads[1].To.y, 0.0f);
        BuildUIChart(values, true, quads);
        ASSERT_EQ(quads.Num(), 3);
        EXPECT_GE(quads[2].From.x, 0.6f);
        EXPECT_LE(quads[2].To.x, 0.8f);
        const auto capacity = quads.Max();
        BuildUIChart({}, true, quads);
        EXPECT_TRUE(quads.IsEmpty());
        EXPECT_EQ(quads.Max(), capacity);
        constexpr f64 invalid[] = { nan, inf, -inf };
        BuildUIChart(invalid, false, quads);
        EXPECT_TRUE(quads.IsEmpty());
        BuildUIChart(invalid, true, quads);
        EXPECT_TRUE(quads.IsEmpty());
    }

    TEST(UIChartTest, FiniteExtremesDoNotOverflowTheRange)
    {
        constexpr f64 maxValue = std::numeric_limits<f64>::max();
        constexpr f64 values[] = { -maxValue, 0.0, maxValue };
        TArray<UIChartQuad> quads;
        BuildUIChart(values, false, quads);
        ASSERT_EQ(quads.Num(), 2);
        EXPECT_FLOAT_EQ(quads[0].From.y, 1.0f);
        EXPECT_FLOAT_EQ(quads[0].To.y, 0.5f);
        EXPECT_FLOAT_EQ(quads[1].To.y, 0.0f);
    }
} // namespace OloEngine
