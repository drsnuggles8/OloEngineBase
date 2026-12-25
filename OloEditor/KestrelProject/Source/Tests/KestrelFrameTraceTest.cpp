// OLO_TEST_LAYER: unit

// The frame trace and the speed tour (#2281): what a row calls the clock's state, and that the tour
// shows every state as often as the others.

#include "OloEnginePCH.h"

#include "Kestrel/Playtest/FrameTrace.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include <gtest/gtest.h>

#include <map>
#include <string>
#include <tuple>

namespace Kestrel::Tests
{
    TEST(KestrelFrameTrace, APauseCarriesTheSpeedItCameFrom)
    {
        KestrelClockComponent clock;
        clock.Pacing.Speed = Clock::kWatchSpeed;
        EXPECT_EQ(SpeedState(clock), "watch");
        clock.Pacing.Speed = 0;
        clock.Pacing.LastRunningSpeed = Clock::kWatchSpeed;
        EXPECT_EQ(SpeedState(clock), "paused from watch");
        clock.Pacing.LastRunningSpeed = 1;
        EXPECT_EQ(SpeedState(clock), "paused from " + std::to_string(clock.Speed1Rate) + " a second");
        clock.Pacing.Speed = 3;
        EXPECT_EQ(SpeedState(clock), std::to_string(clock.Speed3Rate) + " a second");
        clock.Pacing.Advancing = true;
        EXPECT_EQ(SpeedState(clock), "advance");
    }

    TEST(KestrelFrameTrace, ASlowSecondIsOneThatIsSlowThroughout)
    {
        const auto second = [](SlowSeconds& watch, f32 ms)
        {
            std::optional<bool> done;
            for (u32 i = 0; i < 2'000 && !done; ++i)
                done = watch.Add(ms);
            return done;
        };
        SlowSeconds watch;
        EXPECT_EQ(second(watch, 18.0f), false);
        EXPECT_EQ(second(watch, 66.0f), true) << "15 frames a second";
        EXPECT_EQ(second(watch, 30.0f), false);
        // One long frame, a load, is none.
        EXPECT_EQ(watch.Add(4'000.0f), false);
        // Nor is a hitch among fast frames.
        std::optional<bool> done = watch.Add(300.0f);
        while (!done)
            done = watch.Add(16.0f);
        EXPECT_EQ(done, false);
        EXPECT_EQ(watch.Add(0.0f), std::nullopt);
        EXPECT_EQ(watch.Add(-1.0f), std::nullopt);
    }

    TEST(KestrelFrameTrace, AStretchSaysWhatWasOpenAndWhereTheTimeWent)
    {
        SlowStretch stretch;
        stretch.Seconds = 2.0;
        stretch.Frames = 30;
        stretch.State = "paused from watch";
        stretch.Doing = "tool=piste overlay=Slope";
        stretch.Steps = 120.0f;
        stretch.StepsMs = 1'440.0f;
        stretch.Scopes = { { "Scene::UpdateScripts", 1'350.0f }, { "Small", 3.0f } };
        const std::string text = stretch.Text();
        for (const char* part : { "15 frames a second", "paused from watch", "4.0 steps a frame of 12.0 ms", "tool=piste overlay=Slope", "Scene::UpdateScripts=45.0" })
            EXPECT_NE(text.find(part), std::string::npos) << part << " in: " << text;
        stretch.Doing.clear();
        EXPECT_NE(stretch.Text().find("open: unknown"), std::string::npos);
    }

    TEST(KestrelFrameTrace, TheTourShowsEveryStateTwiceInEveryPicture)
    {
        // Speed, the running speed before a pause, distance, weather.
        std::map<std::tuple<u32, u32, bool, bool>, u32> shown;
        u32 running = 0;
        bool snowed = false;
        // Whatever the numbers of the speeds stand for: one of 10 and one of 60 a second.
        KestrelClockComponent clock;
        clock.Speed1Rate = 10;
        clock.Speed2Rate = 30;
        clock.Speed3Rate = 60;
        for (const auto& leg : SpeedTour::Plan(clock))
        {
            if (leg.Speed != 0)
                running = leg.Speed;
            ++shown[{ leg.Speed, running, leg.Far, leg.Snowfall }];
            EXPECT_TRUE(leg.Snowfall || !snowed) << "the day is only ever moved on";
            snowed = leg.Snowfall;
        }
        EXPECT_EQ(shown.size(), 24u) << "watch, 10 and 60 a second and a pause of each; near and far; with and without snowfall";
        EXPECT_FALSE(shown.contains({ 2, 2, false, false })) << "30 a second is not in it";
        for (const auto& [state, times] : shown)
            EXPECT_EQ(times, 2u);
    }
} // namespace Kestrel::Tests
