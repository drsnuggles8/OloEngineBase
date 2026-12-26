// OLO_TEST_LAYER: L1
// =============================================================================
// SkyKeyframeScheduleTest.cpp
//
// Pins the keyframe schedule a time-of-day sky bakes by (issue #1993,
// OloEngine/Atmosphere/SkyKeyframeSchedule.{h,cpp}). Pure CPU, no GPU.
//
// What gets pinned, per clock rate (KESTREL speeds 1, 4 and 5, 60x to 21600x):
//   - The clock always lies between the two keyframes once they are set, so
//     the blended light is the light of the clock's own time, not a held step.
//   - Bakes come at most once per kMinRealSecondsBetweenBakes of real time once
//     the rate is measured, however fast the clock runs.
//   - A keyframe change is continuous: the blend leaves the old pair near 1 and
//     enters the new pair near 0.
//   - A paused clock bakes nothing; a scrub out of the bracket or a change of
//     another bake input restarts with one bake; a slow frame rate does not
//     turn every frame into a restart.
// =============================================================================

#include "OloEnginePCH.h"

#include <gtest/gtest.h>

#include "OloEngine/Atmosphere/SkyKeyframeSchedule.h"

#include <cmath>
#include <limits>
#include <vector>

using namespace OloEngine;

namespace
{
    using Action = SkyKeyframeSchedule::Action;

    constexpr f64 kSecondsPerHour = 3600.0;
    constexpr f64 kTenGameMinutes = 10.0 / 60.0;

    struct RunResult
    {
        std::vector<f64> BakeRealSeconds;
        u32 Restarts = 0;
        f32 MaxBlendJumpAtExtend = 0.0f;
        bool ClockLeftBracket = false;
    };

    // Runs the clock at `gameSecondsPerRealSecond` for `realSeconds` at
    // `frameSeconds` per frame, from 16:00 on day 80.
    RunResult RunClock(f64 gameSecondsPerRealSecond, f64 realSeconds, f64 frameSeconds, f64 minSpanHours = kTenGameMinutes)
    {
        SkyKeyframeSchedule schedule;
        RunResult result;
        const f64 startHours = 79.0 * 24.0 + 16.0;
        const u32 frames = static_cast<u32>(std::llround(realSeconds / frameSeconds));
        f32 previousBlend = 0.0f;
        bool previousPairWasReal = false;
        for (u32 frame = 0; frame <= frames; ++frame)
        {
            const f64 real = frame * frameSeconds;
            const f64 clock = startHours + real * gameSecondsPerRealSecond / kSecondsPerHour;
            const auto step = schedule.Update(clock, real, minSpanHours, 7);
            const f32 blend = schedule.BlendFactor();
            if (step.What != Action::Keep)
                result.BakeRealSeconds.push_back(real);
            if (step.What == Action::Restart)
                ++result.Restarts;
            // Continuity across the swap: the old pair was at ~1, the new is at
            // ~0. After a restart the old pair is one bake, where 0 and 1 are
            // the same light, so only a swap from a real pair is measured.
            if (step.What == Action::ExtendForward && previousPairWasReal)
                result.MaxBlendJumpAtExtend = std::max(result.MaxBlendJumpAtExtend, (1.0f - previousBlend) + blend);
            previousPairWasReal = schedule.LaterHours() > schedule.EarlierHours();
            if (frame > 0 && (clock < schedule.EarlierHours() - 1e-9 || clock > schedule.LaterHours() + 1e-9))
                result.ClockLeftBracket = true;
            previousBlend = blend;
        }
        return result;
    }

    // The shortest real gap between two bakes after the rate estimate settles.
    f64 MinGapAfter(const std::vector<f64>& bakes, f64 settledAfterSeconds)
    {
        f64 gap = std::numeric_limits<f64>::infinity();
        for (size_t i = 1; i < bakes.size(); ++i)
        {
            if (bakes[i - 1] >= settledAfterSeconds)
                gap = std::min(gap, bakes[i] - bakes[i - 1]);
        }
        return gap;
    }
} // namespace

TEST(SkyKeyframeSchedule, FirstFrameRestartsAtTheClockAndShowsItUnblended)
{
    SkyKeyframeSchedule schedule;
    const auto step = schedule.Update(100.0, 0.0, kTenGameMinutes, 1);
    EXPECT_EQ(step.What, Action::Restart);
    EXPECT_DOUBLE_EQ(step.BakeHours, 100.0);
    EXPECT_DOUBLE_EQ(schedule.EarlierHours(), 100.0);
    EXPECT_DOUBLE_EQ(schedule.LaterHours(), 100.0);
    EXPECT_FLOAT_EQ(schedule.BlendFactor(), 0.0f);
}

TEST(SkyKeyframeSchedule, AtEverySpeedTheClockStaysBetweenItsKeyframesAndBakesAreRateLimited)
{
    struct Case
    {
        const char* Name;
        f64 Rate;
    };
    // KESTREL's clock rates: speed 1, 4 and 5.
    for (const Case c : { Case{ "speed1", 60.0 }, Case{ "speed4", 3600.0 }, Case{ "speed5", 21600.0 } })
    {
        SCOPED_TRACE(c.Name);
        const RunResult r = RunClock(c.Rate, 30.0, 1.0 / 60.0);
        EXPECT_FALSE(r.ClockLeftBracket);
        EXPECT_EQ(r.Restarts, 1u) << "only the first frame restarts";
        // After two seconds the smoothed rate has settled: no two bakes closer
        // than the real-time floor (a frame of slack for the grid).
        EXPECT_GE(MinGapAfter(r.BakeRealSeconds, 2.0), SkyKeyframeSchedule::kMinRealSecondsBetweenBakes - 1.0 / 60.0);
        EXPECT_LT(r.MaxBlendJumpAtExtend, 0.1f) << "a keyframe change must not jump the blend";
    }
}

TEST(SkyKeyframeSchedule, SlowClockKeepsTheAuthoredSpan)
{
    // Speed 1 (60x): ten game minutes is ten real seconds, well above the floor.
    const RunResult r = RunClock(60.0, 60.0, 1.0 / 60.0);
    // One restart, then one forward bake per ten game minutes: 60 game minutes.
    EXPECT_GE(r.BakeRealSeconds.size(), 6u);
    EXPECT_LE(r.BakeRealSeconds.size(), 8u);
}

TEST(SkyKeyframeSchedule, FastClockWidensTheSpanInsteadOfBakingMoreOften)
{
    // Speed 5 (21600x = 6 game hours per real second): 10 real seconds is 60
    // game hours, which the authored ten-minute span would bake 360 times.
    const RunResult r = RunClock(21600.0, 10.0, 1.0 / 60.0);
    EXPECT_LE(static_cast<f64>(r.BakeRealSeconds.size()), 10.0 / SkyKeyframeSchedule::kMinRealSecondsBetweenBakes + 8.0);
}

TEST(SkyKeyframeSchedule, SlowFrameRateExtendsRatherThanRestartingEveryFrame)
{
    // Speed 4 at 4 frames per second: each frame moves the clock 15 game minutes.
    const RunResult r = RunClock(3600.0, 20.0, 0.25);
    EXPECT_EQ(r.Restarts, 1u);
    EXPECT_FALSE(r.ClockLeftBracket);
}

TEST(SkyKeyframeSchedule, PausedClockBakesNothingAfterTheFirstFrame)
{
    SkyKeyframeSchedule schedule;
    (void)schedule.Update(50.0, 0.0, kTenGameMinutes, 3);
    for (u32 frame = 1; frame < 120; ++frame)
    {
        const auto step = schedule.Update(50.0, frame / 60.0, kTenGameMinutes, 3);
        ASSERT_EQ(step.What, Action::Keep) << "frame " << frame;
    }
}

TEST(SkyKeyframeSchedule, AnotherInputChangingRestarts)
{
    SkyKeyframeSchedule schedule;
    (void)schedule.Update(50.0, 0.0, kTenGameMinutes, 3);
    (void)schedule.Update(50.01, 0.1, kTenGameMinutes, 3);
    const auto step = schedule.Update(50.02, 0.2, kTenGameMinutes, 4);
    EXPECT_EQ(step.What, Action::Restart);
    EXPECT_DOUBLE_EQ(step.BakeHours, 50.02);
}

TEST(SkyKeyframeSchedule, ScrubOutOfTheBracketRestartsAndASmallStepBackExtendsBackward)
{
    SkyKeyframeSchedule schedule;
    (void)schedule.Update(50.0, 0.0, kTenGameMinutes, 3);
    // A paused clock nudged back: within one span, so the pair extends backward.
    const auto back = schedule.Update(50.0 - 0.05, 0.0, kTenGameMinutes, 3);
    EXPECT_EQ(back.What, Action::ExtendBackward);
    EXPECT_LT(schedule.EarlierHours(), 50.0 - 0.05);
    EXPECT_DOUBLE_EQ(schedule.LaterHours(), 50.0);

    const auto jump = schedule.Update(60.0, 0.0, kTenGameMinutes, 3);
    EXPECT_EQ(jump.What, Action::Restart);
    EXPECT_DOUBLE_EQ(jump.BakeHours, 60.0);
}

TEST(SkyKeyframeSchedule, NonFiniteInputsKeepTheBlendFinite)
{
    SkyKeyframeSchedule schedule;
    (void)schedule.Update(50.0, 0.0, kTenGameMinutes, 3);
    (void)schedule.Update(std::numeric_limits<f64>::quiet_NaN(), std::numeric_limits<f64>::infinity(),
                          std::numeric_limits<f64>::quiet_NaN(), 3);
    EXPECT_TRUE(std::isfinite(schedule.BlendFactor()));
    EXPECT_TRUE(std::isfinite(schedule.RateHoursPerSecond()));
    EXPECT_TRUE(std::isfinite(schedule.SpanHours(std::numeric_limits<f64>::quiet_NaN())));
}

TEST(SkyKeyframeSchedule, AScrubIsNotARateAndLeavesTheSpanAtItsMinimum)
{
    SkyKeyframeSchedule schedule;
    (void)schedule.Update(50.0, 0.0, kTenGameMinutes, 3);
    // Twelve game hours in one 60 Hz frame: a scrub, which restarts.
    const auto jump = schedule.Update(62.0, 1.0 / 60.0, kTenGameMinutes, 3);
    EXPECT_EQ(jump.What, Action::Restart);
    EXPECT_DOUBLE_EQ(schedule.RateHoursPerSecond(), 0.0);
    EXPECT_DOUBLE_EQ(schedule.SpanHours(kTenGameMinutes), kTenGameMinutes);
}

TEST(SkyKeyframeSchedule, APreparedKeyframeAheadOfTheClockIsAdoptedAndOneBehindIsNot)
{
    SkyKeyframeSchedule schedule;
    (void)schedule.Update(50.0, 0.0, kTenGameMinutes, 3);
    (void)schedule.Update(50.01, 0.1, kTenGameMinutes, 3); // extends: later = 50.01 + span
    const f64 later = schedule.LaterHours();
    const f64 next = schedule.NextKeyframeHours(kTenGameMinutes);
    EXPECT_GT(next, later);

    // Past the later keyframe, with the prepared one ahead: adopted, no bake.
    const auto adopt = schedule.Update(later + 0.01, 0.2, kTenGameMinutes, 3, next);
    EXPECT_EQ(adopt.What, Action::AdoptPrepared);
    EXPECT_DOUBLE_EQ(schedule.EarlierHours(), later);
    EXPECT_DOUBLE_EQ(schedule.LaterHours(), next);
    EXPECT_LT(schedule.BlendFactor(), 0.2f) << "the swap stays continuous";

    // A prepared keyframe the clock already passed is not adopted.
    const f64 stale = schedule.LaterHours();
    const auto extend = schedule.Update(stale + 0.05, 0.3, kTenGameMinutes, 3, stale + 0.01);
    EXPECT_EQ(extend.What, Action::ExtendForward);
}

TEST(SkyKeyframeSchedule, AnEditToAStillClockRestartsAtTheNewTimeInsteadOfWideningTheSpan)
{
    SkyKeyframeSchedule schedule;
    (void)schedule.Update(64.0, 0.0, kTenGameMinutes, 3);
    (void)schedule.Update(64.0, 1.0 / 60.0, kTenGameMinutes, 3); // still
    // Two game hours in one 60 Hz frame of a still clock: an edit.
    const auto edit = schedule.Update(66.0, 2.0 / 60.0, kTenGameMinutes, 3);
    EXPECT_EQ(edit.What, Action::Restart);
    EXPECT_DOUBLE_EQ(edit.BakeHours, 66.0);
    EXPECT_DOUBLE_EQ(schedule.RateHoursPerSecond(), 0.0);
    EXPECT_FLOAT_EQ(schedule.BlendFactor(), 0.0f) << "the edited time shows its own bake";
}

// The weather has no clock (issue #2190): a Retarget blends to its keyframe over
// real time, whether the clock stands or runs, and hands back to the clock.
TEST(SkyKeyframeSchedule, ARetargetFadesOverRealTimeWithTheClockStanding)
{
    SkyKeyframeSchedule schedule;
    (void)schedule.Update(50.0, 0.0, kTenGameMinutes, 3);
    EXPECT_EQ(schedule.Update(50.0, 1.0, kTenGameMinutes, 3).What, Action::Keep);
    schedule.Retarget(50.0, 1.0);
    EXPECT_TRUE(schedule.IsRetargeting());
    EXPECT_FLOAT_EQ(schedule.BlendFactor(), 0.0f);

    f32 before = 0.0f;
    f64 seconds = 1.0;
    while (seconds < 1.0 + SkyKeyframeSchedule::kDriftSeconds - 0.02)
    {
        seconds += 1.0 / 60.0;
        EXPECT_EQ(schedule.Update(50.0, seconds, kTenGameMinutes, 3).What, Action::Keep);
        EXPECT_GT(schedule.BlendFactor(), before);
        EXPECT_LT(schedule.BlendFactor() - before, 0.08f) << "no jump";
        before = schedule.BlendFactor();
    }
    const auto settle = schedule.Update(50.0, 1.0 + SkyKeyframeSchedule::kDriftSeconds, kTenGameMinutes, 3);
    EXPECT_EQ(settle.What, Action::Settle);
    EXPECT_FALSE(schedule.IsRetargeting());
    EXPECT_EQ(schedule.Update(50.0, 2.0, kTenGameMinutes, 3).What, Action::Keep) << "one keyframe, at the clock";
}

TEST(SkyKeyframeSchedule, ARetargetUnderARunningClockGoesOnFromWhereTheClockIs)
{
    SkyKeyframeSchedule schedule;
    const f64 rate = 60.0 / 3600.0; // game hours per real second at 60 times
    f64 seconds = 0.0;
    const auto step = [&]()
    {
        seconds += 1.0 / 60.0;
        return schedule.Update(50.0 + rate * seconds, seconds, kTenGameMinutes, 3);
    };
    (void)schedule.Update(50.0, 0.0, kTenGameMinutes, 3);
    for (u32 i = 0; i < 30; ++i)
        (void)step();
    // Expected a little further on than the clock gets: the keyframe settles where the
    // clock is, and none is asked for back in time.
    schedule.Retarget(50.0 + rate * (seconds + SkyKeyframeSchedule::kDriftSeconds + 0.05), seconds);
    SkyKeyframeSchedule::Step last;
    do
    {
        last = step();
        ASSERT_TRUE(last.What == Action::Keep || last.What == Action::Settle);
    } while (last.What != Action::Settle);
    EXPECT_DOUBLE_EQ(schedule.LaterHours(), 50.0 + rate * seconds);
    EXPECT_EQ(step().What, Action::ExtendForward);

    // A wall clock that is set back does not leave the blend hanging.
    schedule.Retarget(50.0 + rate * seconds, seconds);
    const f64 clock = 50.0 + rate * seconds;
    (void)schedule.Update(clock, 0.1, kTenGameMinutes, 3);
    EXPECT_EQ(schedule.Update(clock, 0.1 + SkyKeyframeSchedule::kDriftSeconds, kTenGameMinutes, 3).What, Action::Settle);
}
