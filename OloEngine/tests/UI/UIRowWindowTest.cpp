// OLO_TEST_LAYER: unit
#include "OloEnginePCH.h"
#include "OloEngine/UI/UIRowWindow.h"

#include <gtest/gtest.h>
#include <limits>

namespace OloEngine
{
    TEST(UIRowWindowTest, TwoHundredRowsNeedOnlyTheVisibleSlots)
    {
        const auto top = ComputeUIRowWindow(200, 20.0f, 100.0f, -40.0f);
        EXPECT_EQ(top.First, 0u);
        EXPECT_EQ(top.Count, 5u);
        EXPECT_FLOAT_EQ(top.Scroll, 0.0f);
        EXPECT_EQ(top.Hit(0.0f), 0u);
        EXPECT_EQ(top.Hit(20.0f), 1u);

        const auto middle = ComputeUIRowWindow(200, 20.0f, 100.0f, 2007.5f);
        EXPECT_EQ(middle.First, 100u);
        EXPECT_EQ(middle.Count, 6u);
        EXPECT_FLOAT_EQ(middle.Scroll, 2007.5f);
        EXPECT_FLOAT_EQ(middle.Offset, 7.5f);
        EXPECT_FALSE(middle.Hit(-0.1f));
        EXPECT_EQ(middle.Hit(0.0f), 100u);
        EXPECT_EQ(middle.Hit(12.5f), 101u);
        EXPECT_EQ(middle.Hit(99.9f), 105u);
        EXPECT_FALSE(middle.Hit(100.0f));

        const auto end = ComputeUIRowWindow(200, 20.0f, 95.0f, 4000.0f);
        EXPECT_EQ(end.First, 195u);
        EXPECT_EQ(end.Count, 5u);
        EXPECT_FLOAT_EQ(end.Scroll, 3905.0f);
        EXPECT_FLOAT_EQ(end.Offset, 5.0f);
        EXPECT_EQ(end.Hit(94.9f), 199u);
        EXPECT_FALSE(end.Hit(95.0f));
    }

    TEST(UIRowWindowTest, ShrinkingDataClampsScrollAndReleasesStaleHits)
    {
        const auto few = ComputeUIRowWindow(2, 20.0f, 100.0f, 3900.0f);
        EXPECT_FLOAT_EQ(few.Scroll, 0.0f);
        EXPECT_EQ(few.First, 0u);
        EXPECT_EQ(few.Count, 2u);
        EXPECT_EQ(few.Hit(39.9f), 1u);
        EXPECT_FALSE(few.Hit(40.0f));
        const auto empty = ComputeUIRowWindow(0, 20.0f, 100.0f, 3900.0f);
        EXPECT_EQ(empty.Count, 0u);
        EXPECT_FLOAT_EQ(empty.Scroll, 0.0f);
        EXPECT_FALSE(empty.Hit(0.0f));
    }

    TEST(UIRowWindowTest, InvalidMetricsDoNotProduceRowsOrHits)
    {
        constexpr f32 nan = std::numeric_limits<f32>::quiet_NaN();
        constexpr f32 inf = std::numeric_limits<f32>::infinity();
        for (const f32 invalid : { -1.0f, 0.0f, nan, inf, -inf })
        {
            EXPECT_EQ(ComputeUIRowWindow(10, invalid, 80.0f, 0.0f).Count, 0u);
            EXPECT_EQ(ComputeUIRowWindow(10, 20.0f, invalid, 0.0f).Count, 0u);
        }
        const auto valid = ComputeUIRowWindow(10, 20.0f, 80.0f, 0.0f);
        for (const f32 invalid : { nan, inf, -inf })
        {
            EXPECT_EQ(ComputeUIRowWindow(10, 20.0f, 80.0f, invalid).Count, 0u);
            EXPECT_FALSE(valid.Hit(invalid));
        }
    }

    TEST(UIRowWindowTest, FiniteExtremesStayInsideTheRowRange)
    {
        constexpr f32 large = std::numeric_limits<f32>::max();
        constexpr f32 small = std::numeric_limits<f32>::min();
        constexpr u32 rows = std::numeric_limits<u32>::max();
        const auto tall = ComputeUIRowWindow(rows, large, large, large);
        EXPECT_EQ(tall.First, 1u);
        EXPECT_EQ(tall.Count, 1u);
        EXPECT_EQ(tall.Hit(0.0f), 1u);
        const auto wide = ComputeUIRowWindow(3, small, large, large);
        EXPECT_EQ(wide.Count, 3u);
        EXPECT_FALSE(wide.Hit(large * 0.5f));
        const auto last = ComputeUIRowWindow(rows, 1.0f, 1.0f, large);
        EXPECT_EQ(last.First, rows - 1);
        EXPECT_EQ(last.Count, 1u);
        EXPECT_EQ(last.Hit(0.5f), rows - 1);
    }
} // namespace OloEngine
