// OLO_TEST_LAYER: unit

// The frame-rate display (#2207): what is shown for a player's choice and without one, the key's
// round, and text that holds still long enough to be read.

#include "OloEnginePCH.h"

#include "Kestrel/Playtest/FrameRateCounter.h"

#include <gtest/gtest.h>

#include <limits>
#include <string>

namespace Kestrel::Tests
{
    using OloEngine::FrameRateDisplay;

    TEST(KestrelFrameRateCounter, WithoutAChoiceOnlyAPlaytestBuildShowsIt)
    {
        EXPECT_EQ(FrameRateCounter::Shown(FrameRateDisplay::GameDefault, /*playtest=*/true), FrameRateDisplay::Fps);
        EXPECT_EQ(FrameRateCounter::Shown(FrameRateDisplay::GameDefault, /*playtest=*/false), FrameRateDisplay::Off);
        for (const bool playtest : { false, true })
        {
            EXPECT_EQ(FrameRateCounter::Shown(FrameRateDisplay::Off, playtest), FrameRateDisplay::Off) << "a player who turned it off keeps it off";
            EXPECT_EQ(FrameRateCounter::Shown(FrameRateDisplay::FpsAndTime, playtest), FrameRateDisplay::FpsAndTime);
        }
    }

    TEST(KestrelFrameRateCounter, TheKeyGoesRoundAllThree)
    {
        EXPECT_EQ(FrameRateCounter::Next(FrameRateDisplay::Off), FrameRateDisplay::Fps);
        EXPECT_EQ(FrameRateCounter::Next(FrameRateDisplay::Fps), FrameRateDisplay::FpsAndTime);
        EXPECT_EQ(FrameRateCounter::Next(FrameRateDisplay::FpsAndTime), FrameRateDisplay::Off);
    }

    // Some two seconds of frames: the text changes a few times, not 250.
    TEST(KestrelFrameRateCounter, TheTextIsAnAverageThatChangesTwiceASecond)
    {
        FrameRateCounter counter;
        EXPECT_TRUE(counter.Text(FrameRateDisplay::Fps).empty()) << "no number before there is one";
        std::string last;
        u32 changes = 0;
        for (u32 i = 0; i < 250; ++i)
        {
            counter.Add(i % 2 == 0 ? 6.0f + 0.01f * static_cast<f32>(i) : 10.0f);
            if (const std::string text(counter.Text(FrameRateDisplay::FpsAndTime)); text != last)
            {
                last = text;
                ++changes;
            }
        }
        EXPECT_GE(changes, 1u);
        EXPECT_LE(changes, 5u);

        FrameRateCounter steady;
        for (u32 i = 0; i < 60; ++i)
            steady.Add(i % 2 == 0 ? 6.0f : 14.0f); // 10 ms on average
        EXPECT_EQ(steady.Text(FrameRateDisplay::Fps), "100 FPS");
        EXPECT_EQ(steady.Text(FrameRateDisplay::FpsAndTime), "100 FPS   10.0 ms");
        EXPECT_TRUE(steady.Text(FrameRateDisplay::Off).empty());
    }

    TEST(KestrelFrameRateCounter, AnIntervalThatIsNoTimeIsLeftOut)
    {
        FrameRateCounter counter;
        for (u32 i = 0; i < 100; ++i)
        {
            counter.Add(0.0f);
            counter.Add(-3.0f);
            counter.Add(std::numeric_limits<f32>::quiet_NaN());
            counter.Add(std::numeric_limits<f32>::infinity());
        }
        EXPECT_TRUE(counter.Text(FrameRateDisplay::Fps).empty());
        for (u32 i = 0; i < 51; ++i)
            counter.Add(10.0f);
        EXPECT_EQ(counter.Text(FrameRateDisplay::Fps), "100 FPS");
    }
} // namespace Kestrel::Tests
