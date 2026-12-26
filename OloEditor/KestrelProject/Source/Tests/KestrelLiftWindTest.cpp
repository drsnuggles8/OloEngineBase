// OLO_TEST_LAYER: Functional
//
// The wind across a lift's line (#1864): how it is counted, how it comes and goes over a day, and
// how many days a winter it stops lifts in the start valley. That last one prints the table the
// balance is judged by, and holds the placing tool's estimate against winters it never saw. What a
// lift does about it is KestrelLiftsTest.cpp's.

#include "OloEnginePCH.h"

#include "KestrelOpeningResort.h"
#include "KestrelTestSupport.h"

#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Lifts/KestrelLiftWind.h"
#include "Kestrel/Simulation/FirstDescent.h"
#include "Kestrel/Simulation/KestrelRng.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Time/KestrelCalendar.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelGeoReference.h"
#include "Kestrel/Weather/KestrelMicroclimate.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"
#include "Kestrel/Weather/KestrelWeatherSource.h"

#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Scene/SceneSerializer.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    namespace L = Lifts;
    namespace W = LiftWind;

    namespace
    {
        Climate::Day DayOf(f32 valley, f32 summit)
        {
            Climate::Day day;
            day.Station.GustMetresPerSecond = valley;
            day.Summit.GustMetresPerSecond = summit;
            return day;
        }
    } // namespace

    TEST(KestrelLiftWind, WindFromTheSideCountsInFullAndAlongTheLineHalf)
    {
        const glm::vec2 north{ 0.0f, 1.0f };
        EXPECT_NEAR(W::ShareAcross(north, { 1.0f, 0.0f }), 1.0f, 1e-6f);
        EXPECT_NEAR(W::ShareAcross(north, { -1.0f, 0.0f }), 1.0f, 1e-6f);
        EXPECT_NEAR(W::ShareAcross(north, { 0.0f, 1.0f }), 0.5f, 1e-6f);
        EXPECT_NEAR(W::ShareAcross(north, { 0.0f, -1.0f }), 0.5f, 1e-6f);
        EXPECT_NEAR(W::ShareAcross(north, glm::normalize(glm::vec2(1.0f, 1.0f))), std::sqrt(0.625f), 1e-6f);
        for (const u32 kmh : { 1u, 50u, 65u, 95u, 300u })
        {
            EXPECT_EQ(W::KilometresPerHour(W::MillimetresPerSecond(kmh)), kmh);
        }
    }

    // The gusts grow to one peak and drop again, near the day's strongest and never above it. A lift
    // that goes by the last hour's does not flicker: a stop lasts an hour, however the gusts jump.
    TEST(KestrelLiftWind, TheGustsHaveOnePeakADayAndALiftDoesNotFlickerInThem)
    {
        u32 restarts = 0;
        for (u32 i = 0; i < 2'000; ++i)
        {
            const auto day = DayOf(5.0f + 0.01f * static_cast<f32>(i), 12.0f + 0.013f * static_cast<f32>(i));
            const u64 start = i * kSecondsPerDay;
            u32 strongest = 0;
            for (u32 second = 0; second < kSecondsPerDay; second += W::kStepSeconds)
            {
                const u32 share = W::GustShare(day, start, second);
                EXPECT_GE(share, 350u);
                strongest = std::max(strongest, share);
                EXPECT_EQ(share, W::GustShare(day, start, second + W::kStepSeconds - 1)) << "one value for ten minutes";
            }
            EXPECT_GE(strongest, 880u);
            EXPECT_LE(strongest, 1'000u);
            for (const u32 stop : { 500u, 650u, 800u })
            {
                std::optional<u32> since;
                u32 stops = 0;
                for (u32 second = 0; second < kSecondsPerDay; second += W::kStepSeconds)
                {
                    const bool held = W::RecentGustShare(day, start, second) >= stop;
                    if (held && !since)
                    {
                        since = second;
                        ++stops;
                    }
                    else if (!held && since)
                    {
                        EXPECT_GE(second - *since, 3'600u);
                        since.reset();
                    }
                }
                EXPECT_LE(stops, 3u);
                restarts += stops > 1 ? 1 : 0;
            }
        }
        EXPECT_LT(restarts, 2'000u * 3u / 10u) << "more than one stop a day is the exception";
    }

    // The balance (#1864), measured: an ordinary first tow stands still on few days or none, a chairlift up an
    // open ridge clearly more often. The player's estimate comes from other winters than these.
    TEST(KestrelLiftWind, ARidgeLosesDaysAShelteredTowDoesNotAndTheEstimateSaysSo)
    {
        ResetWaterSystems();
        auto scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
        scene->PinGameContent();
        scene->PrepareNewGameWorld({});
        GameModuleHost::GetActive()->StartWorld(*scene);
        const auto* weather = Weather::Find(*scene);
        const auto geo = GeoReference::Find(*scene);
        ASSERT_TRUE(weather && geo && weather->Normals && weather->Microclimate);
        const auto& normals = *weather->Normals;
        const auto& terrain = *weather->Microclimate;
        const CalendarConfig config = Clock::ConfigOf(*Clock::Find(*scene));

        // The most open ridge a lift can reach, and the way up to it from the lowest ground 700 m away.
        const auto ground = [&](glm::vec2 at)
        { return Weather::SampleMicroclimate(terrain, at); };
        glm::vec2 ridge{ 0.0f };
        f32 best = -1.0f;
        for (f32 x = -20'000.0f; x <= 20'000.0f; x += 200.0f)
        {
            for (f32 z = -20'000.0f; z <= 20'000.0f; z += 200.0f)
            {
                const auto there = ground({ x, z });
                if (!there)
                    continue;
                const f32 altitude = geo->AbsoluteYToAltitude(there->GroundAbsoluteY);
                const f32 open = there->Local.RidgeExposure + std::min(altitude, 1'900.0f) / 1'900.0f;
                if (altitude < 2'100.0f && open > best)
                {
                    best = open;
                    ridge = { x, z };
                }
            }
        }
        ASSERT_GT(best, 1.0f);
        glm::vec2 foot = ridge;
        f32 lowest = std::numeric_limits<f32>::max();
        for (u8 direction = 0; direction < 8; ++direction)
        {
            const glm::vec2 at = ridge + 700.0f * Climate::WindDirection(direction);
            if (const auto there = ground(at); there && there->GroundAbsoluteY < lowest)
            {
                lowest = there->GroundAbsoluteY;
                foot = at;
            }
        }

        struct Case
        {
            std::string_view Name;
            std::string_view Type;
            glm::vec2 From;
            glm::vec2 To;
            f32 Days = 0.0f;
            f32 Estimate = 0.0f;
        };
        const glm::vec2 base = FirstDescent::Metres(FirstDescent::kBase);
        const glm::vec2 top = FirstDescent::Metres(FirstDescent::kTowTop);
        std::vector<Case> cases{
            { "first slope, rope tow", "kestrel.lift.rope_tow", base, top },
            { "first slope, T-bar", "kestrel.lift.t_bar", base, top },
            { "first slope, chairlift", "kestrel.lift.single_chair", base, top },
            { "open ridge, rope tow", "kestrel.lift.rope_tow", foot, ridge },
            { "open ridge, T-bar", "kestrel.lift.t_bar", foot, ridge },
            { "open ridge, chairlift", "kestrel.lift.single_chair", foot, ridge },
        };
        const auto content = Content::ForScene(*scene);
        ASSERT_TRUE(content);
        constexpr u32 kWinters = 60;
        const Weather::ClimateSource source;
        std::cout << std::format("[lift wind] ridge at {:.0f} m, {} winters; days a winter with a stop, hours stood still, days slower\n",
                                 geo->AbsoluteYToAltitude(ground(ridge)->GroundAbsoluteY), kWinters);
        for (Case& one : cases)
        {
            SCOPED_TRACE(one.Name);
            const auto* type = content->Find(one.Type);
            const auto machine = type ? L::MachineOf(*type) : std::nullopt;
            const auto line = W::ReadLine(*scene, one.From, one.To);
            ASSERT_TRUE(machine && line);
            std::vector<u32> days;
            u64 steps = 0;
            u32 slower = 0;
            for (u64 seed = 1; seed <= kWinters; ++seed)
            {
                auto rng = KestrelRng::FromSeed(seed * 7'919, 1);
                CalendarConfig years = config;
                years.StartMonth = Weather::kClimateYearStartMonth;
                years.StartDay = 1;
                std::optional<Climate::Day> previous;
                u32 stopped = 0;
                for (u64 start = 0; start < 365 * kSecondsPerDay; start += kSecondsPerDay)
                {
                    const auto date = Calendar::DateOf(start, years);
                    const auto day = source.OpenDay({ normals, date, previous ? &*previous : nullptr, Weather::DrawDay(rng) }).Weather;
                    previous = day;
                    if (!Calendar::IsSkiSeasonDay(date.Month, date.Day, config))
                        continue;
                    const u64 gust = W::StrongestGust(*line, day, normals, geo->CompassToWorld(Climate::WindDirection(day.Station.WindDirection)));
                    u32 stopSteps = 0, slowSteps = 0;
                    for (u32 second = config.LiftsOpenSecond; second < config.LiftsCloseSecond; second += W::kStepSeconds)
                    {
                        const u64 now = gust * W::RecentGustShare(day, start, second) / 1'000;
                        stopSteps += now >= machine->StopWind ? 1 : 0;
                        slowSteps += now >= machine->SlowWind ? 1 : 0;
                    }
                    stopped += stopSteps > 0 ? 1 : 0;
                    slower += slowSteps > 0 ? 1 : 0;
                    steps += stopSteps;
                }
                days.push_back(stopped);
            }
            std::ranges::sort(days);
            u32 sum = 0;
            for (const u32 winter : days)
                sum += winter;
            one.Days = static_cast<f32>(sum) / kWinters;
            const auto estimate = W::EstimateStopDays(*scene, one.From, one.To, machine->StopWind);
            ASSERT_TRUE(estimate);
            one.Estimate = estimate->Average;
            std::cout << std::format("[lift wind] {:24} {:5.1f} days (from {} to {}), {:5.1f} h, {:5.1f} slower; the tool says {:.1f}, up to {}\n", one.Name, one.Days,
                                     days.front(), days.back(), static_cast<f64>(steps) * W::kStepSeconds / 3'600.0 / kWinters,
                                     static_cast<f64>(slower) / kWinters, one.Estimate, estimate->Most);
            EXPECT_NEAR(static_cast<f32>(estimate->Most), static_cast<f32>(days.back()), std::max(3.0f, 0.4f * static_cast<f32>(days.back()))) << "the windiest winter";
            EXPECT_GE(static_cast<f32>(estimate->Most), estimate->Average);
            EXPECT_NEAR(one.Estimate, one.Days, std::max(1.0f, 0.25f * one.Days));
        }
        EXPECT_LE(cases[0].Days, 0.5f) << "a sheltered first tow";
        EXPECT_GE(cases[5].Days, 5.0f) << "a chairlift up an open ridge";
        EXPECT_LE(cases[5].Days, 30.0f) << "and still a lift worth building";
        EXPECT_GT(cases[5].Days, 4.0f * cases[2].Days) << "the same lift";
        EXPECT_GE(cases[5].Days, cases[4].Days);
        EXPECT_GE(cases[4].Days, cases[3].Days);
    }

    // A windy day ends the same however fast the player lets it pass: at speed 1, at speed 5 with one and
    // with two ticks a frame, and skipped by an advance. The clock hands out the same one-minute ticks every time.
    TEST(KestrelLiftWind, AWindyDayEndsTheSameAtEverySpeed)
    {
        struct Pace
        {
            std::string_view Name;
            u32 Speed; // 0: an advance
            f32 Frame;
        };
        // Speed 1 is 10 s a second and speed 5 an hour a second, so these frames hold a sixth of a tick, one and two.
        constexpr std::array paces{ Pace{ "speed 1", 1, 1.0f }, Pace{ "speed 5 at 60 frames a second", 5, 1.0f / 60.0f },
                                    Pace{ "speed 5 at 30 frames a second", 5, 1.0f / 30.0f }, Pace{ "an advance", 0, 0.0f } };
        const u64 winter = OfferedWinters(1).at(0);
        std::optional<GameStateDigest> digest;
        u64 arrived = 0, ran = 0;
        u32 phase = 0;
        for (const Pace& pace : paces)
        {
            SCOPED_TRACE(pace.Name);
            OpeningResort resort(winter);
            resort.AdvanceToFirstOpenDay();
            Scene& scene = *resort.Valley;
            const u64 midnight = resort.Day * kSecondsPerDay;
            const auto& tow = L::Find(scene)->Operated[0];
            const auto machine = L::MachineOf(*Content::ForScene(scene)->Find(tow.Type.ToView()));
            ASSERT_TRUE(machine);

            // A storm that stops the tow while guests still come, and lets it start again that day.
            auto& day = Weather::Find(scene)->Today;
            u64 stops = 0, starts = 0;
            for (u32 tries = 0; tries < 4'000 && starts == 0; ++tries)
            {
                day.Station.WindDirection = day.Summit.WindDirection = static_cast<u8>(tries % 8);
                day.Station.GustMetresPerSecond = day.Summit.GustMetresPerSecond = 30.0f + 0.005f * static_cast<f32>(tries);
                stops = 0;
                for (u64 at = midnight + 8 * 3'600; at <= midnight + 15 * 3'600; at += W::kStepSeconds)
                {
                    const bool held = W::GustAt(scene, tow, at) >= machine->StopWind;
                    if (held && stops == 0)
                        stops = at;
                    else if (!held && stops != 0 && starts == 0)
                        starts = at;
                    else if (held && starts != 0)
                    {
                        stops = starts = 0;
                        break;
                    }
                }
                if (stops < midnight + 9 * 3'600 + 1'800 || stops > midnight + 11 * 3'600)
                    starts = 0;
            }
            ASSERT_GT(starts, stops) << "no such storm";

            const u64 before = tow.CostedSeconds;
            if (pace.Speed != 0)
            {
                resort.Apply(Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ pace.Speed, 0 });
                for (u32 frame = 0; frame < 10'000 && Clock::Now(scene) < midnight + 16 * 3'600; ++frame)
                    scene.OnUpdateRuntime(Timestep{ pace.Frame });
                ASSERT_GE(Clock::Now(scene), midnight + 16 * 3'600);
                ASSERT_LT(Clock::Now(scene), midnight + 17 * 3'600);
                resort.Apply(Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 0, 0 });
            }
            resort.AdvanceTo(midnight + 17 * 3'600);

            const auto now = StateDigest::Compute(scene);
            const u64 guests = resort.Visitors().ArrivedToday;
            const u64 seconds = tow.CostedSeconds - before;
            EXPECT_GT(guests, 0u);
            EXPECT_GT(tow.TurnedAwayToday, 0u) << "it stopped with people in the queue";
            EXPECT_LE(seconds, 9 * 3'600 - (starts - stops)) << "and stood still";
            if (!digest)
            {
                digest = now;
                arrived = guests;
                ran = seconds;
                phase = tow.CarrierPhaseMs;
                continue;
            }
            EXPECT_EQ(guests, arrived);
            EXPECT_EQ(seconds, ran);
            EXPECT_EQ(tow.CarrierPhaseMs, phase) << "the carriers stand at the same place";
            EXPECT_EQ(now, *digest);
        }
    }
} // namespace Kestrel::Tests
