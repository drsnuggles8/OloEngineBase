// OLO_TEST_LAYER: unit

// The frame trace and the speed tour (#2281): what a row calls the clock's state, and that the tour
// shows every state as often as the others.

#include "OloEnginePCH.h"

#include "Kestrel/Playtest/FrameTrace.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Core/DebugLevers.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Renderer/Shadow/ShadowMap.h"

#include <glm/gtc/matrix_transform.hpp>

#include <gtest/gtest.h>

#include <limits>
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
        stretch.Frames = 40;
        stretch.Asked = 30; // the fast ones between them have no share in what the slow ones took
        stretch.States = { { "paused from watch", 2.0 } };
        stretch.Doings = { { "tool=piste overlay=Slope", 2.0 } };
        stretch.Steps = 120.0f;
        stretch.StepsMs = 1'440.0f;
        stretch.Scopes = { { "Scene::UpdateScripts", 1'350.0f }, { "Small", 3.0f } };
        const std::string text = stretch.Text();
        for (const char* part : { "20 frames a second", "30 of 40 frames", "paused from watch", "4.0 steps a frame of 12.0 ms", "tool=piste overlay=Slope", "Scene::UpdateScripts=45.0" })
            EXPECT_NE(text.find(part), std::string::npos) << part << " in: " << text;
        stretch.Doings.clear();
        EXPECT_NE(stretch.Text().find("open: unknown"), std::string::npos);
    }

    TEST(KestrelFrameTrace, ALongStretchSaysHowLongEachStateLasted)
    {
        SlowStretch stretch;
        stretch.Seconds = 58.0;
        stretch.Frames = 1'000;
        stretch.States = { { "10 a second", 41.0 }, { "paused from 10 a second", 17.0 } };
        stretch.Doings = { { "a", 1.0 }, { "b", 2.0 }, { "c", 3.0 }, { "d", 4.0 }, { "e", 48.0 } };
        const std::string text = stretch.Text();
        EXPECT_NE(text.find("10 a second 41 s, paused from 10 a second 17 s"), std::string::npos) << text;
        EXPECT_NE(text.find("open: e 48 s, d 4 s, c 3 s, b 2 s, others;"), std::string::npos) << text;
    }

    TEST(KestrelFrameTrace, ASlowSecondIsSharedOutByWhatItsFramesDid)
    {
        SlowFrames slow;
        const auto frame = [&slow](f32 ms, const char* state, const char* open)
        {
            if (ms > SlowSeconds::kSlowMs)
                slow.Saw(ms, state, open);
            return slow.Ended(ms);
        };
        // Two seconds of 50 ms a frame; the last frame of each is another state and tool.
        for (u32 i = 1; i <= 40; ++i)
        {
            const bool last = i % 20 == 0;
            EXPECT_EQ(frame(50.0f, last ? "paused" : "watch", last ? "piste" : "none"), last) << i;
        }
        // One with fast frames in it, which nobody asks what they did.
        for (u32 i = 1; i <= 10; ++i)
        {
            EXPECT_FALSE(frame(20.0f, "", ""));
            EXPECT_EQ(frame(80.0f, "watch", "none"), i == 10) << i;
        }
        slow.Close();
        ASSERT_EQ(slow.Count(), 1u);
        const SlowStretch& stretch = slow.Longest()[0];
        EXPECT_NEAR(stretch.Seconds, 3.0, 1e-3);
        EXPECT_EQ(stretch.Frames, 60u);
        EXPECT_EQ(stretch.Asked, 50u);
        ASSERT_EQ(stretch.States.size(), 2u);
        EXPECT_NEAR(stretch.States.at("watch"), 2.9, 1e-3);
        EXPECT_NEAR(stretch.States.at("paused"), 0.1, 1e-3);
        ASSERT_EQ(stretch.Doings.size(), 2u);
        EXPECT_NEAR(stretch.Doings.at("none"), 2.9, 1e-3);
        EXPECT_NEAR(stretch.Doings.at("piste"), 0.1, 1e-3);
    }

    TEST(KestrelFrameTrace, AMinimizedGameIsNoPlayAndNotSlow)
    {
        constexpr f32 hour = 3'600'000.0f;
        EXPECT_FLOAT_EQ(PlayedMs(16.0f), 16.0f);
        EXPECT_FLOAT_EQ(PlayedMs(hour), kLongestPlayedMs);
        EXPECT_FLOAT_EQ(PlayedMs(-1.0f), 0.0f);
        EXPECT_FLOAT_EQ(PlayedMs(std::numeric_limits<f32>::quiet_NaN()), 0.0f);

        SlowFrames slow;
        // Enough frames before it for a second that counts.
        for (u32 i = 0; i < 10; ++i)
            EXPECT_FALSE(slow.Ended(16.0f));
        EXPECT_FALSE(slow.Ended(hour));
        slow.Close();
        EXPECT_EQ(slow.Count(), 0u);
        for (u32 i = 1; i <= 20; ++i)
            EXPECT_EQ(slow.Ended(50.0f), i == 20) << i;
        slow.Close();
        ASSERT_EQ(slow.Count(), 1u);
        EXPECT_NEAR(slow.Longest()[0].At, 1.16, 1e-3) << "the hour counts as a second";
    }

    TEST(KestrelFrameTrace, TheReportKeepsTheLongestStretchesAndCountsAll)
    {
        SlowFrames slow;
        f64 total = 0.0;
        constexpr u32 count = static_cast<u32>(SlowFrames::kMost) + 10;
        for (u32 i = 0; i < count; ++i)
        {
            SlowStretch stretch;
            // The shortest are neither the first nor the last to come.
            stretch.Seconds = 1.0 + static_cast<f64>((i + 5) % count);
            stretch.At = static_cast<f64>(i);
            total += stretch.Seconds;
            slow.Keep(stretch);
        }
        EXPECT_EQ(slow.Count(), count);
        EXPECT_DOUBLE_EQ(slow.Seconds(), total);
        ASSERT_EQ(slow.Longest().size(), SlowFrames::kMost);
        for (sizet i = 0; i < slow.Longest().size(); ++i)
        {
            EXPECT_GT(slow.Longest()[i].Seconds, 10.0);
            if (i > 0)
            {
                EXPECT_GT(slow.Longest()[i].At, slow.Longest()[i - 1].At) << "in the order they came";
            }
        }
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

    TEST(KestrelFrameTrace, ShadowCacheSummaryShowsRebuildsAndReasonsWithoutCommas)
    {
        OloEngine::CascadeShadowCache::Stats stats;
        EXPECT_EQ(FormatShadowCache(stats), "off");

        stats.CachedCascades = 3;
        stats.Rebuilt = 2;
        stats.Restored = 1;
        stats.Reused = 0;
        stats.Held = 0;
        stats.TexelsRestored = 16'777'216;
        stats.RebuiltMask = (1u << 1) | (1u << 3);
        stats.RebuildReason[1] = "cascade moved (sun, camera cell or settings)";
        stats.RebuildReason[3] = "static foliage changed";

        const std::string line = FormatShadowCache(stats);
        EXPECT_EQ(line.find(','), std::string::npos) << "CSV column must contain no comma: " << line;
        EXPECT_NE(line.find("2/3 rest=1 reuse=0 hold=0 tx_rest=16777216"), std::string::npos) << line;
        EXPECT_NE(line.find("why=c1:cascade moved (sun  camera cell or settings)|c3:static foliage changed"), std::string::npos)
            << line;
    }

    TEST(KestrelFrameTrace, SlowStretchSummarisesShadowCacheRebuildsAndReasons)
    {
        SlowFrames slow;
        OloEngine::CascadeShadowCache::Stats steady;
        steady.CachedCascades = 3;
        steady.Restored = 3;

        OloEngine::CascadeShadowCache::Stats rebuilt;
        rebuilt.CachedCascades = 3;
        rebuilt.Rebuilt = 2;
        rebuilt.Restored = 1;
        rebuilt.RebuiltMask = (1u << 1) | (1u << 2);
        rebuilt.RebuildReason[1] = "cascade moved (sun, camera cell or settings)";
        rebuilt.RebuildReason[2] = "static foliage changed";

        for (u32 i = 1; i <= 20; ++i)
        {
            slow.Saw(50.0f, "10 a second", "none");
            slow.SawShadowCache(i % 2 == 0 ? rebuilt : steady);
            EXPECT_EQ(slow.Ended(50.0f), i == 20);
        }
        slow.Close();
        ASSERT_EQ(slow.Count(), 1u);
        const std::string text = slow.Longest()[0].Text();
        EXPECT_NE(text.find("shadow cache: 1.0/3 rebuilt a frame ("), std::string::npos) << text;
        EXPECT_NE(text.find("cascade moved (sun, camera cell or settings) 10"), std::string::npos) << text;
        EXPECT_NE(text.find("static foliage changed 10"), std::string::npos) << text;
    }

    TEST(KestrelFrameTrace, FarCachedCascadesHoldAcrossSmallSunDriftThatUpdatesNearOnes)
    {
        const OloEngine::Levers::Tristate leverWas = OloEngine::Levers::CsmStaticCache();
        OloEngine::Levers::SetCsmStaticCache(OloEngine::Levers::Tristate::Unset);

        OloEngine::ShadowSettings settings;
        settings.Resolution = 4096;
        settings.MaxShadowDistance = 1800.0f;
        settings.FirstCascadeDistance = 25.0f;
        settings.CascadeCache.Enabled = true;
        settings.CascadeCache.FirstCachedCascade = 1;
        settings.CascadeCache.SunAngleThresholdDegrees = 0.1f;

        OloEngine::ShadowMap shadowMap;
        shadowMap.SetSettings(settings);

        const glm::mat4 view = glm::lookAt(glm::vec3(0.0f, 20.0f, 0.0f), glm::vec3(0.0f, 0.0f, -50.0f), glm::vec3(0.0f, 1.0f, 0.0f));
        const glm::mat4 proj = glm::perspective(glm::radians(45.0f), 16.0f / 9.0f, 0.5f, 50000.0f);
        const glm::vec3 sun0 = glm::normalize(glm::vec3(0.35f, -0.8f, 0.45f));
        const glm::vec3 sunDrift = glm::vec3(glm::rotate(glm::mat4(1.0f), glm::radians(0.25f), glm::vec3(0.0f, 1.0f, 0.0f)) *
                                             glm::vec4(sun0, 0.0f));
        const glm::vec3 sunStep = glm::vec3(glm::rotate(glm::mat4(1.0f), glm::radians(1.0f), glm::vec3(0.0f, 1.0f, 0.0f)) *
                                            glm::vec4(sun0, 0.0f));

        shadowMap.ComputeCSMCascades(sun0, view, proj, 0.5f, 50000.0f, 20.0f);
        const glm::mat4 c1Before = shadowMap.GetCSMMatrix(1);
        const glm::mat4 c3Before = shadowMap.GetCSMMatrix(3);

        // 0.25 degrees is past cascade 1's 0.1 degree threshold, but well under cascade 3's
        // texel-scaled threshold (~0.9 degrees at 1 m/texel).
        shadowMap.ComputeCSMCascades(sunDrift, view, proj, 0.5f, 50000.0f, 20.0f);
        EXPECT_FALSE(OloEngine::Math::BitwiseEqual(c1Before, shadowMap.GetCSMMatrix(1)));
        EXPECT_TRUE(OloEngine::Math::BitwiseEqual(c3Before, shadowMap.GetCSMMatrix(3)));

        // A 1.0 degree step crosses every cascade's threshold.
        shadowMap.ComputeCSMCascades(sunStep, view, proj, 0.5f, 50000.0f, 20.0f);
        EXPECT_FALSE(OloEngine::Math::BitwiseEqual(c3Before, shadowMap.GetCSMMatrix(3)));

        EXPECT_FLOAT_EQ(OloEngine::CascadeShadowCache::SunThresholdForCascade(0.0f, 1.0f), 0.0f);
        EXPECT_FLOAT_EQ(OloEngine::CascadeShadowCache::SunThresholdForCascade(0.1f, 0.02f), 0.1f);
        EXPECT_GT(OloEngine::CascadeShadowCache::SunThresholdForCascade(0.1f, 0.5f), 0.4f);
        EXPECT_FLOAT_EQ(OloEngine::CascadeShadowCache::SunThresholdForCascade(0.1f, 2.0f),
                        OloEngine::CascadeShadowCache::kMaxScaledSunThresholdDegrees);
        EXPECT_FLOAT_EQ(OloEngine::CascadeShadowCache::SunThresholdForCascade(2.0f, 0.1f), 2.0f);

        OloEngine::Levers::SetCsmStaticCache(leverWas);
    }
} // namespace Kestrel::Tests
