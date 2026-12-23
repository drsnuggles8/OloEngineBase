// OLO_TEST_LAYER: unit
// =============================================================================
// SkyRepaintTest.cpp - when the sky's cube map is painted again (issue #2190,
// OloEngine/Atmosphere/SkyRepaint.{h,cpp}). Pure CPU state.
//
// The contract: a sky that does not change is never painted, a picture is never
// more than a noticeable step old when a new one begins, no picture is shown half
// painted, and a sky that runs is painted whole in every frame.
// =============================================================================

#include "OloEnginePCH.h"

#include <gtest/gtest.h>

#include "OloEngine/Atmosphere/Ephemeris.h"
#include "OloEngine/Atmosphere/SkyRepaint.h"
#include "OloEngine/Renderer/AtmosphereSky.h"

#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <utility>

namespace OloEngine::Tests
{
    namespace
    {
        // KESTREL's start: 47 N, its cube map's 128 texels.
        constexpr u32 kResolution = 128;

        [[nodiscard]] AtmosphereSkyParameters SkyAt(f64 hours, i32 day = 80)
        {
            EphemerisInputs inputs;
            inputs.TimeOfDayHours = static_cast<f32>(hours);
            inputs.DayOfYear = day;
            inputs.LatitudeDegrees = 47.36f;
            const SunMoonState state = Ephemeris::ComputeSunMoon(inputs);
            AtmosphereSkyParameters p;
            p.SunDirection = state.SunDirection;
            p.SunStrength = 4.5f * Ephemeris::EyeAdaptation(state.SunElevationRadians);
            p.Air = { .Haze = 25.0f, .HeightKm = 1.5f, .GroundBrightness = 0.6f };
            p.MoonDirection = state.MoonDirection;
            p.MoonIlluminatedFraction = state.MoonIlluminatedFraction;
            p.NightBlendFactor = Ephemeris::NightBlend(state.SunElevationRadians);
            p.StarRotationRadians = static_cast<f32>(hours / 24.0) * glm::two_pi<f32>();
            return p;
        }

        [[nodiscard]] SkyLook LookAt(f64 hours)
        {
            return AtmosphereSky::LookOf(AtmosphereSky::ComputeUBO(SkyAt(hours), kResolution));
        }

        struct Day
        {
            u32 Faces = 0;
            u32 Pictures = 0;
            f32 MostBehind = 0.0f; // of a shown picture, in noticeable steps
            f32 MostChange = 0.0f; // from one shown picture to the next
        };

        // The clock runs from `from` for `frames` frames at `rate` times real time.
        [[nodiscard]] Day RunClock(f64 from, u32 frames, f64 rate)
        {
            Day day;
            SkyPaintPlan plan;
            SkyLook shown = LookAt(from);
            SkyLook before = shown;
            SkyLook painting;
            for (u32 i = 1; i <= frames; ++i)
            {
                const SkyLook now = LookAt(from + static_cast<f64>(i) / 60.0 * rate / 3600.0);
                const SkyPaintPlan::Step step = plan.Advance(SkyDifference(shown, now), SkyDifference(before, now));
                before = now;
                if (step.Starts)
                    painting = now;
                day.Faces += step.FaceCount;
                if (step.Completes)
                {
                    ++day.Pictures;
                    day.MostChange = std::max(day.MostChange, SkyDifference(shown, painting));
                    shown = painting;
                }
                day.MostBehind = std::max(day.MostBehind, SkyDifference(shown, now));
            }
            return day;
        }
    } // namespace

    TEST(SkyRepaint, APausedClockPaintsNothing)
    {
        for (const f64 hours : { 12.0, 17.8, 23.0 })
        {
            const Day day = RunClock(hours, 600, 0.0);
            EXPECT_EQ(day.Faces, 0u) << hours;
        }
    }

    TEST(SkyRepaint, AtSpeedOneTheSkyIsPaintedInAFractionOfTheFrames)
    {
        // 60 times real time, ten seconds. Painting every face in every frame is 3600.
        // The sun sets at 17.7 hours: its light changes by a step for every 0.02 degrees.
        for (const auto& [hours, most] : { std::pair{ 12.0, 600u }, std::pair{ 15.0, 600u }, std::pair{ 17.7, 1200u }, std::pair{ 23.0, 600u } })
        {
            const Day day = RunClock(hours, 600, 60.0);
            std::cout << "[SkyRepaint] speed 1 at " << hours << " h: " << day.Pictures << " pictures, " << day.Faces / 600.0 << " faces a frame, at most "
                      << day.MostBehind << " steps behind\n";
            EXPECT_GT(day.Pictures, 0u) << hours;
            EXPECT_LT(day.Faces, most) << hours;
            EXPECT_LT(day.MostBehind, 3.0f) << hours;
            EXPECT_LT(day.MostChange, 2.0f) << hours << ": what the eye gets to see at once";
        }
    }

    TEST(SkyRepaint, AtTheFastestSpeedsEveryFrameShowsItsOwnSky)
    {
        for (const f64 rate : { 3600.0, 21600.0 })
        {
            const Day day = RunClock(16.0, 120, rate);
            EXPECT_EQ(day.Pictures, 120u) << rate;
            EXPECT_EQ(day.Faces, 720u) << rate;
            EXPECT_FLOAT_EQ(day.MostBehind, 0.0f) << rate << ": nothing lags behind the clock";
        }
    }

    TEST(SkyRepaint, APictureIsPaintedOverSeveralFramesAndShownWhole)
    {
        SkyPaintPlan plan;
        EXPECT_EQ(plan.Advance(0.99f, 0.1f).FaceCount, 0u);
        // A step every ten frames: one face a frame.
        for (u32 face = 0; face < 6; ++face)
        {
            const SkyPaintPlan::Step step = plan.Advance(1.0f + 0.1f * static_cast<f32>(face), 0.1f);
            EXPECT_EQ(step.Starts, face == 0);
            EXPECT_EQ(step.FirstFace, face);
            EXPECT_EQ(step.FaceCount, 1u);
            EXPECT_EQ(step.Completes, face == 5);
        }
        EXPECT_FALSE(plan.IsPainting());

        // A step every two frames: three faces a frame.
        EXPECT_EQ(plan.Advance(1.2f, 0.5f).FaceCount, 3u);
        const SkyPaintPlan::Step second = plan.Advance(1.7f, 0.5f);
        EXPECT_EQ(second.FirstFace, 3u);
        EXPECT_TRUE(second.Completes);

        // Two steps behind, the rest at once.
        EXPECT_EQ(plan.Advance(1.0f, 0.1f).FaceCount, 1u);
        const SkyPaintPlan::Step late = plan.Advance(2.5f, 0.1f);
        EXPECT_EQ(late.FirstFace, 1u);
        EXPECT_EQ(late.FaceCount, 5u);
        EXPECT_TRUE(late.Completes);

        // A picture given up starts over.
        EXPECT_TRUE(plan.Advance(1.0f, 0.1f).Starts);
        plan.Abandon();
        EXPECT_FALSE(plan.IsPainting());
        const SkyPaintPlan::Step again = plan.Advance(1.0f, 0.1f);
        EXPECT_TRUE(again.Starts);
        EXPECT_EQ(again.FirstFace, 0u);

        plan.Abandon();
        EXPECT_EQ(plan.Advance(std::numeric_limits<f32>::quiet_NaN(), 0.1f).FaceCount, 0u);
    }

    // A sun nobody sees may move as it likes.
    TEST(SkyRepaint, WhatIsNotInThePictureIsNotFollowed)
    {
        const auto apart = [](const AtmosphereSkyParameters& a, const AtmosphereSkyParameters& b)
        {
            return SkyDifference(AtmosphereSky::LookOf(AtmosphereSky::ComputeUBO(a, kResolution)),
                                 AtmosphereSky::LookOf(AtmosphereSky::ComputeUBO(b, kResolution)));
        };
        // An hour of a day without a sun: the sky is black throughout.
        AtmosphereSkyParameters now = SkyAt(11.0);
        AtmosphereSkyParameters later = SkyAt(12.0);
        now.SunStrength = later.SunStrength = 0.0f;
        EXPECT_FLOAT_EQ(apart(now, later), 0.0f);

        // Behind a closed cover only the light changes, not the place it comes from.
        now = SkyAt(12.0);
        later = now;
        now.CloudCover = later.CloudCover = 1.0f;
        later.SunDirection = glm::vec3(-now.SunDirection.x, now.SunDirection.y, -now.SunDirection.z);
        EXPECT_LT(apart(now, later), 0.1f);
        now.CloudCover = later.CloudCover = 0.0f;
        EXPECT_GT(apart(now, later), 10.0f) << "in a clear sky it is somewhere else";

        // A moon below the horizon is not seen, its halo above it is.
        now = SkyAt(0.0);
        now.StarIntensity = 0.0f;
        now.MoonDirection = glm::normalize(glm::vec3(1.0f, -0.2f, 0.0f));
        later = now;
        later.MoonDirection = glm::normalize(glm::vec3(1.0f, -0.2f, 0.2f));
        EXPECT_GT(apart(now, later), 5.0f);
        now.MoonIntensity = later.MoonIntensity = 0.0f;
        EXPECT_LT(apart(now, later), 0.1f);
    }

    // The ambient light fades between two keyframes; so much of a fade as can be seen
    // has to be drawn, whatever moved.
    TEST(SkyRepaint, AFadeCountsWhatMovedInItToo)
    {
        const auto lookAt = [](const AtmosphereSkyParameters& p)
        { return AtmosphereSky::LookOf(AtmosphereSky::ComputeUBO(p, kResolution)); };
        // An hour and a half of night: KESTREL's span at its fastest speed. The probes
        // see an even dark sky, a reflection sees the moon and its halo go.
        const AtmosphereSkyParameters night = SkyAt(23.0);
        AtmosphereSkyParameters later = SkyAt(24.5);
        ASSERT_FLOAT_EQ(night.NightBlendFactor, 1.0f);
        later.MoonIlluminatedFraction = night.MoonIlluminatedFraction;
        EXPECT_LT(SkyLightDifference(lookAt(night), lookAt(later)), 1.0f);
        EXPECT_GT(SkyFadeSteps(lookAt(night), lookAt(later)), 30.0f);
        // However far something moved, a fade has only so many steps.
        EXPECT_LE(SkyFadeSteps(lookAt(night), lookAt(later)), 1.01f / kNoticeableLight);
        EXPECT_FLOAT_EQ(SkyFadeSteps(lookAt(night), lookAt(night)), 0.0f);
    }

    TEST(SkyRepaint, TheDifferenceCountsWhatCanBeSeen)
    {
        const AtmosphereSkyParameters noon = SkyAt(12.0);
        const auto differs = [&noon](auto&& change)
        {
            AtmosphereSkyParameters p = noon;
            change(p);
            return SkyDifference(AtmosphereSky::LookOf(AtmosphereSky::ComputeUBO(noon, kResolution)),
                                 AtmosphereSky::LookOf(AtmosphereSky::ComputeUBO(p, kResolution)));
        };
        EXPECT_FLOAT_EQ(differs([](auto&) {}), 0.0f);
        // One and a half per cent more light is one step, five times that are five.
        EXPECT_NEAR(differs([](auto& p)
                            { p.SunStrength *= 1.0f + kNoticeableLight; }),
                    1.0f, 0.1f);
        EXPECT_NEAR(differs([](auto& p)
                            { p.SunStrength *= 1.0f + 5.0f * kNoticeableLight; }),
                    5.0f, 0.4f);
        // Weather and height count too.
        EXPECT_GT(differs([](auto& p)
                          { p.Air.Haze *= 1.2f; }),
                  2.0f);
        EXPECT_GT(differs([](auto& p)
                          { p.CloudCover = 0.1f; }),
                  5.0f);
        EXPECT_GT(differs([](auto& p)
                          { p.Air.HeightKm += 0.3f; }),
                  1.0f);
        EXPECT_LT(differs([](auto& p)
                          { p.Air.HeightKm += 0.002f; }),
                  0.5f)
            << "a camera that bobs two metres";
        // The stars are not looked at by day, nor the sun by night.
        EXPECT_FLOAT_EQ(differs([](auto& p)
                                { p.StarRotationRadians += 0.1f; }),
                        0.0f);

        AtmosphereSkyParameters night = SkyAt(0.5);
        AtmosphereSkyParameters turned = night;
        turned.StarRotationRadians += glm::radians(0.1f);
        EXPECT_GT(SkyDifference(AtmosphereSky::LookOf(AtmosphereSky::ComputeUBO(night, kResolution)),
                                AtmosphereSky::LookOf(AtmosphereSky::ComputeUBO(turned, kResolution))),
                  1.0f);
        // The probes of the light do not see that turn; only the step of a star does.
        EXPECT_LT(SkyLightDifference(AtmosphereSky::LookOf(AtmosphereSky::ComputeUBO(night, kResolution)),
                                     AtmosphereSky::LookOf(AtmosphereSky::ComputeUBO(turned, kResolution))),
                  0.1f);
        // Round midnight the dome's angle starts again at nought.
        turned = night;
        night.StarRotationRadians = glm::two_pi<f32>() - 1.0e-5f;
        turned.StarRotationRadians = 1.0e-5f;
        EXPECT_LT(SkyDifference(AtmosphereSky::LookOf(AtmosphereSky::ComputeUBO(night, kResolution)),
                                AtmosphereSky::LookOf(AtmosphereSky::ComputeUBO(turned, kResolution))),
                  1.0f);
    }
} // namespace OloEngine::Tests
