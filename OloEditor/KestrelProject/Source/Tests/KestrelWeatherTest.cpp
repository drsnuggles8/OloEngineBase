// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"

#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Simulation/KestrelSimulationComponent.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Time/KestrelCalendar.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Atmosphere/TimeOfDaySystem.h"
#include "OloEngine/Atmosphere/WeatherSystem.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Serialization/Archive.h"

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cmath>
#include <format>
#include <iostream>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    namespace
    {
        void SetUpWeather(Scene& scene, u64 seed, bool presentation = false)
        {
            Entity world = scene.CreateEntityWithUUID(OloEngine::UUID(1735), "Weather Test World");
            world.AddComponent<KestrelSimulationComponent>().WorldSeed = seed;
            world.AddComponent<KestrelWeatherComponent>();
            if (presentation)
            {
                world.AddComponent<WeatherStateComponent>().m_TransitionDuration = 0.0f;
                world.AddComponent<TimeOfDayComponent>().m_NorthOffsetDegrees = 180.0f;
            }
            auto& clock = Clock::Ensure(scene);
            clock.StartSpeed = 0;
            clock.Pacing.Speed = 0;
            clock.Speed1Rate = static_cast<u32>(kSecondsPerDay);
            clock.Speed5Rate = 5 * clock.Speed1Rate;
            clock.StepBudgetMicroseconds = 0;
            scene.OnUpdateRuntime(Timestep{ 0.0f });
        }

        void Advance(Scene& scene, u64 target)
        {
            ASSERT_TRUE(scene.GetGameState().Commands.Submit(scene, Clock::kAdvanceToCommand, AdvanceToCommand{ target, 0, 0 }).Accepted);
            for (u32 steps = 0; steps < 32 && Clock::Now(scene) < target; ++steps)
                scene.OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
            ASSERT_EQ(Clock::Now(scene), target);
        }

        auto View(Scene& scene, std::string_view column)
        {
            return scene.GetGameState().Views.GetColumn<f32>(Weather::kView, column);
        }
    } // namespace

    using KestrelClimateNormals = KestrelSceneTest;

    TEST_F(KestrelClimateNormals, ThirtySeededYearsMatchAllTwelveMonthlyNormals)
    {
        const auto content = Content::ForScene(*m_Scene);
        ASSERT_TRUE(content);
        const auto normals = Weather::ReadSliceNormals(*content);
        ASSERT_TRUE(normals);
        struct MonthTotals
        {
            f64 Temperature = 0.0;
            f64 Precipitation = 0.0;
            u32 Days = 0;
        };
        std::array<MonthTotals, 12> totals{};
        const auto start = std::chrono::steady_clock::now();
        for (u32 yearIndex = 0; yearIndex < 30; ++yearIndex)
        {
            KestrelRng rng = Simulation::SeedDomain(1735 + yearIndex, RngDomain::Weather);
            const auto year = static_cast<i32>(1950 + yearIndex);
            Climate::Day previous;
            for (u32 month = 1; month <= 12; ++month)
            {
                const u32 length = Calendar::DaysInMonth(year, month);
                for (u32 day = 1; day <= length; ++day)
                {
                    previous = Climate::GenerateDay((*normals)[month - 1], length,
                                                    month == 1 && day == 1 ? nullptr : &previous,
                                                    day != 1, Weather::DrawDay(rng));
                    auto& sum = totals[month - 1];
                    sum.Temperature += previous.Station.TemperatureC;
                    sum.Precipitation += previous.Station.PrecipitationMm;
                    ++sum.Days;
                }
            }
        }
        const auto elapsed = std::chrono::steady_clock::now() - start;
        u32 generatedDays = 0;
        std::cout << "Month  Model C  Input C  Model mm  Input mm\n";
        for (u32 month = 0; month < 12; ++month)
        {
            SCOPED_TRACE(month + 1);
            const auto& sum = totals[month];
            const auto& target = (*normals)[month];
            const f64 temperature = sum.Temperature / sum.Days;
            const f64 precipitation = sum.Precipitation / 30.0;
            generatedDays += sum.Days;
            std::cout << std::format("{:5} {:8.2f} {:8.2f} {:9.2f} {:9.2f}\n", month + 1, temperature,
                                     target.MeanTemperatureC, precipitation, target.PrecipitationMm);
            EXPECT_NEAR(temperature, target.MeanTemperatureC, 1.0);
            EXPECT_NEAR(precipitation, target.PrecipitationMm, 0.15 * target.PrecipitationMm);
        }
        std::cout << std::format("Generated {} days at {:.3f} us/day (RNG, model and totals).\n", generatedDays,
                                 std::chrono::duration<f64, std::micro>(elapsed).count() / generatedDays);
    }

    TEST_F(KestrelSceneTest, SeededWeatherMatchesThePortableGoldenDigest)
    {
        SetUpWeather(*m_Scene, 0xC0FFEEull);
        constexpr u64 target = 2 * kSecondsPerDay;
        ASSERT_NO_FATAL_FAILURE(Advance(*m_Scene, target));
        const auto* weather = Weather::Find(*m_Scene);
        ASSERT_NE(weather, nullptr);
        ASSERT_EQ(weather->DayStart, target);
        const auto digest = StateDigest::Compute(*m_Scene).ToString();
        EXPECT_EQ(digest, "kestrel-state-v7@c0ff561761dffbc1:b9c8ca089021dee7");
        RecordProperty("weather_digest", digest);
    }

    TEST_F(KestrelSceneTest, WeatherReplaysEveryDayAtBothSpeedsAndDuringAdvance)
    {
        SetUpWeather(*m_Scene, 1735);
        auto fast = Scene::Create();
        auto jump = Scene::Create();
        auto otherSeed = Scene::Create();
        fast->SetRenderingEnabled(false);
        jump->SetRenderingEnabled(false);
        otherSeed->SetRenderingEnabled(false);
        SetUpWeather(*fast, 1735, true);
        SetUpWeather(*jump, 1735);
        SetUpWeather(*otherSeed, 1736);
        const KestrelRng guests = Simulation::EffectiveRng(*Simulation::Find(*m_Scene), RngDomain::Guests);
        ASSERT_TRUE(m_Scene->GetGameState().Commands.Submit(*m_Scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 1 }).Accepted);
        ASSERT_TRUE(fast->GetGameState().Commands.Submit(*fast, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 5 }).Accepted);
        u32 differentDays = 0;
        // Compare an entire year at daily stops, then jump across the whole year.
        for (u32 day = 1; day <= 365; ++day)
        {
            SCOPED_TRACE(day);
            const u64 instant = day * kSecondsPerDay;
            m_Scene->OnUpdateRuntime(Timestep{ 1.0f });
            fast->OnUpdateRuntime(Timestep{ 0.2f });
            Advance(*jump, instant);
            Advance(*otherSeed, instant);
            ASSERT_NE(Weather::Find(*m_Scene), nullptr);
            const auto& weather = *Weather::Find(*m_Scene);
            EXPECT_EQ(weather.DayStart, instant);
            EXPECT_EQ(StateDigest::Compute(*m_Scene), StateDigest::Compute(*fast));
            EXPECT_EQ(StateDigest::Compute(*m_Scene), StateDigest::Compute(*jump));
            const auto& other = Weather::Find(*otherSeed)->Today.Station;
            if (day < 90 && std::abs(weather.Today.Station.TemperatureC - other.TemperatureC) > 0.001f)
                ++differentDays;
        }
        EXPECT_GT(differentDays, 80u);
        EXPECT_EQ(Simulation::EffectiveRng(*Simulation::Find(*m_Scene), RngDomain::Guests), guests);

        auto yearJump = Scene::Create();
        yearJump->SetRenderingEnabled(false);
        SetUpWeather(*yearJump, 1735);
        Advance(*yearJump, 365 * kSecondsPerDay);
        EXPECT_EQ(StateDigest::Compute(*m_Scene), StateDigest::Compute(*yearJump));
        const auto floor = Weather::Sample(*m_Scene, { 0.0f, 0.0f }, Weather::kValleyFloorMetres);
        const auto summit = Weather::Sample(*m_Scene, { 0.0f, 0.0f }, 2244.0f);
        ASSERT_TRUE(floor && summit);
        EXPECT_NEAR(floor->TemperatureC - summit->TemperatureC, 9.152f, 0.001f);
        const auto forecast = View(*m_Scene, "TomorrowWetProbability");
        ASSERT_EQ(forecast.size(), 1u);
        EXPECT_GT(forecast[0], 0.0f);
        EXPECT_LT(forecast[0], 1.0f);
        KestrelRng expected = Simulation::SeedDomain(1735, RngDomain::Weather);
        for (u32 day = 0; day <= 365; ++day)
        {
            for (u32 draw = 0; draw < 7; ++draw)
                (void)expected.NextU32();
        }
        EXPECT_EQ(Simulation::EffectiveRng(*Simulation::Find(*m_Scene), RngDomain::Weather), expected)
            << "one draw packet per date, including the starting day, with no draws for forecast or position queries";
        std::cout << "Year-end equal-speed and jump digest " << StateDigest::Compute(*yearJump).ToString() << '\n';
    }

    TEST_F(KestrelSceneTest, MidSeasonSaveAndLoadRestoresWeatherAndContinuesIdentically)
    {
        SetUpWeather(*m_Scene, 17);
        auto* weather = Weather::Find(*m_Scene);
        ASSERT_TRUE(weather && weather->Normals);
        // A running world may have pinned climate data that is different from the active project.
        weather->Normals->at(1).MeanTemperatureC += 1.0f;
        constexpr u64 winterNoon = 30 * kSecondsPerDay + 12 * 3600;
        Advance(*m_Scene, winterNoon);
        const auto before = StateDigest::Compute(*m_Scene);
        const auto forecast = View(*m_Scene, "TomorrowHighTemperatureC");
        ASSERT_EQ(forecast.size(), 1u);
        const f32 originalForecast = forecast[0];
        const auto save = SaveGameSerializer::CaptureSceneState(*m_Scene);
        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, save));
        EXPECT_EQ(StateDigest::Compute(*restored), before);
        restored->OnUpdateRuntime(Timestep{ 0.0f });
        ASSERT_EQ(View(*restored, "TomorrowHighTemperatureC").size(), 1u);
        EXPECT_FLOAT_EQ(View(*restored, "TomorrowHighTemperatureC")[0], originalForecast);
        EXPECT_EQ(StateDigest::Compute(*restored), before);
        Advance(*restored, 180 * kSecondsPerDay);
        Advance(*m_Scene, 180 * kSecondsPerDay);
        EXPECT_EQ(StateDigest::Compute(*restored), StateDigest::Compute(*m_Scene));
        std::cout << "Restored " << before.ToString() << "; continued " << StateDigest::Compute(*restored).ToString() << '\n';
    }

    TEST_F(KestrelSceneTest, AFailedClimateLoadStaysUnavailableAcrossAWeatherCheckpoint)
    {
        auto entity = m_Scene->CreateEntity("Unavailable climate");
        entity.AddComponent<KestrelWeatherComponent>().TriedClimateLoad = true;
        RunFrames(1, 0.0f);
        const auto save = SaveGameSerializer::CaptureSceneState(*m_Scene);
        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, save));
        Advance(*m_Scene, kSecondsPerDay);
        Advance(*restored, kSecondsPerDay);
        EXPECT_FALSE(Weather::Sample(*restored, { 0.0f, 0.0f }, Weather::kValleyFloorMetres));
        EXPECT_EQ(StateDigest::Compute(*restored), StateDigest::Compute(*m_Scene));
    }

    TEST_F(KestrelSceneTest, AReenabledOrReplacedDirectorReceivesTodaysWeatherWithoutRerolling)
    {
        SetUpWeather(*m_Scene, 1735, true);
        auto entity = m_Scene->TryGetEntityWithUUID(OloEngine::UUID(1735));
        ASSERT_TRUE(entity);
        auto& director = entity->GetComponent<WeatherStateComponent>();
        director.m_Enabled = false;
        Advance(*m_Scene, kSecondsPerDay);
        const auto weather = Weather::Sample(*m_Scene, { 0.0f, 0.0f }, Weather::kValleyFloorMetres);
        ASSERT_TRUE(weather);
        const auto before = StateDigest::Compute(*m_Scene);
        const u64 viewVersion = m_Scene->GetGameState().Views.GetVersion(Weather::kView);

        director.m_Enabled = true;
        RunFrames(1, 0.0f);
        EXPECT_FLOAT_EQ(WeatherSystem::PresetFor(director, director.m_TargetState).CloudCoverage, weather->CloudFraction);
        entity->RemoveComponent<WeatherStateComponent>();
        const auto& replacement = entity->AddComponent<WeatherStateComponent>();
        RunFrames(1, 0.0f);
        EXPECT_FLOAT_EQ(WeatherSystem::PresetFor(replacement, replacement.m_TargetState).CloudCoverage, weather->CloudFraction);
        EXPECT_EQ(m_Scene->GetGameState().Views.GetVersion(Weather::kView), viewVersion);
        EXPECT_EQ(StateDigest::Compute(*m_Scene), before);
    }

    TEST_F(KestrelSceneTest, ALapseRateEditUpdatesTodaysWeatherViewAndForecastWithoutRerolling)
    {
        SetUpWeather(*m_Scene, 1735);
        auto* weather = Weather::Find(*m_Scene);
        ASSERT_NE(weather, nullptr);
        const auto day = weather->DayStart;
        const auto rng = Simulation::EffectiveRng(*Simulation::Find(*m_Scene), RngDomain::Weather);
        auto& views = m_Scene->GetGameState().Views;
        const u64 version = views.GetVersion(Weather::kView);
        const auto oldLow = View(*m_Scene, "TomorrowLowTemperatureC");
        const auto oldHigh = View(*m_Scene, "TomorrowHighTemperatureC");
        ASSERT_EQ(oldLow.size(), 1u);
        ASSERT_EQ(oldHigh.size(), 1u);
        const f32 valleyWarming = (Weather::kStationElevationMetres - Weather::kValleyFloorMetres) * 0.001f *
                                  weather->LapseRateCPerKilometre;
        const f32 expectedLow = oldLow[0] - valleyWarming;
        const f32 expectedHigh = oldHigh[0] - valleyWarming;
        weather->LapseRateCPerKilometre = 0.0f;
        RunFrames(1, 0.0f);

        const auto sample = Weather::Sample(*m_Scene, { 0.0f, 0.0f }, Weather::kValleyFloorMetres);
        ASSERT_TRUE(sample);
        EXPECT_FLOAT_EQ(View(*m_Scene, "TemperatureC")[0], sample->TemperatureC);
        EXPECT_FLOAT_EQ(View(*m_Scene, "TomorrowLowTemperatureC")[0], expectedLow);
        EXPECT_FLOAT_EQ(View(*m_Scene, "TomorrowHighTemperatureC")[0], expectedHigh);
        EXPECT_EQ(weather->DayStart, day);
        EXPECT_EQ(Simulation::EffectiveRng(*Simulation::Find(*m_Scene), RngDomain::Weather), rng);
        EXPECT_GT(views.GetVersion(Weather::kView), version);
        const u64 updatedVersion = views.GetVersion(Weather::kView);
        RunFrames(1, 0.0f);
        EXPECT_EQ(views.GetVersion(Weather::kView), updatedVersion);
    }

    TEST_F(KestrelSceneTest, SliceValleySunUsesTheSameCompassFrameAsLocalWind)
    {
        SetUpWeather(*m_Scene, 1735, true);
        Advance(*m_Scene, 9 * 3600);
        TimeOfDaySystem::Apply(*m_Scene);
        auto entity = m_Scene->TryGetEntityWithUUID(OloEngine::UUID(1735));
        ASSERT_TRUE(entity);
        const auto& sun = entity->GetComponent<TimeOfDayComponent>();
        EXPECT_GT(sun.m_SunDirection.x, 0.0f);
        EXPECT_GT(Weather::WorldWindDirection(2).x, 0.0f);
        Advance(*m_Scene, 15 * 3600);
        TimeOfDaySystem::Apply(*m_Scene);
        EXPECT_LT(sun.m_SunDirection.x, 0.0f);
    }

    TEST_F(KestrelSceneTest, PausedCheckpointRestoresTheSliceValleySunBeforeAnySimulationStep)
    {
        SetUpWeather(*m_Scene, 1735, true);
        Advance(*m_Scene, 9 * 3600);
        const auto before = StateDigest::Compute(*m_Scene);
        const auto save = SaveGameSerializer::CaptureSceneState(*m_Scene);
        ASSERT_FALSE(save.empty());
        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        restored->SetPaused(true);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, save));
        TimeOfDaySystem::Apply(*restored);

        const auto world = restored->TryGetEntityWithUUID(OloEngine::UUID(1735));
        ASSERT_TRUE(world);
        const auto& sun = world->GetComponent<TimeOfDayComponent>();
        EXPECT_TRUE(sun.m_MirrorAzimuth);
        EXPECT_FLOAT_EQ(sun.m_TimeOfDayHours, 9.0f);
        EXPECT_GT(sun.m_SunDirection.x, 0.0f);
        EXPECT_EQ(Clock::Now(*restored), 9 * 3600);
        EXPECT_EQ(StateDigest::Compute(*restored), before);
    }

    TEST_F(KestrelSceneTest, FastDaylightPreviewPreservesTheCalendarAndEasesBackToItsActualHour)
    {
        SetUpWeather(*m_Scene, 1735, true);
        auto* clock = Clock::Find(*m_Scene);
        ASSERT_NE(clock, nullptr);
        clock->Speed1Rate = 60;
        clock->Speed5Rate = 21600;
        auto world = m_Scene->TryGetEntityWithUUID(OloEngine::UUID(1735));
        ASSERT_TRUE(world);
        const auto& sun = world->GetComponent<TimeOfDayComponent>();

        ASSERT_TRUE(m_Scene->GetGameState().Commands.Submit(*m_Scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 5 }).Accepted);
        RunFrames(8, 1.0f);
        EXPECT_EQ(Clock::Now(*m_Scene), 2 * kSecondsPerDay);
        ASSERT_NE(Weather::Find(*m_Scene), nullptr);
        EXPECT_EQ(Weather::Find(*m_Scene)->DayStart, 2 * kSecondsPerDay);
        EXPECT_EQ(sun.m_DayOfYear, 3);
        EXPECT_FLOAT_EQ(sun.m_TimeOfDayHours, 12.0f);
        const auto seconds = m_Scene->GetGameState().Views.GetColumn<u32>(Clock::kView, Clock::kViewSecondOfDay);
        ASSERT_EQ(seconds.size(), 1u);
        EXPECT_EQ(seconds[0], 0u);

        ASSERT_TRUE(m_Scene->GetGameState().Commands.Submit(*m_Scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 1 }).Accepted);
        RunFrames(1, 0.0f);
        EXPECT_FLOAT_EQ(sun.m_TimeOfDayHours, 12.0f);
        const auto save = SaveGameSerializer::CaptureSceneState(*m_Scene);
        ASSERT_FALSE(save.empty());
        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, save));
        const auto restoredWorld = restored->TryGetEntityWithUUID(OloEngine::UUID(1735));
        ASSERT_TRUE(restoredWorld);
        const auto& restoredSun = restoredWorld->GetComponent<TimeOfDayComponent>();
        EXPECT_FLOAT_EQ(restoredSun.m_TimeOfDayHours, 12.0f);
        for (u32 frame = 0; frame < 8; ++frame)
        {
            RunFrames(1, 1.0f);
            restored->OnUpdateRuntime(Timestep{ 1.0f });
            EXPECT_FLOAT_EQ(restoredSun.m_TimeOfDayHours, sun.m_TimeOfDayHours);
        }
        EXPECT_EQ(Clock::Now(*m_Scene), 2 * kSecondsPerDay + 480);
        EXPECT_NEAR(sun.m_TimeOfDayHours, 480.0f / 3600.0f, 0.01f);
        EXPECT_EQ(StateDigest::Compute(*restored), StateDigest::Compute(*m_Scene));
    }

    TEST_F(KestrelSceneTest, SaveWithoutAWeatherBlockStillLoadsAndUnknownWeatherVersionIsRefused)
    {
        RunFrames(1); // legacy scene and archive without weather
        const auto before = StateDigest::Compute(*m_Scene);
        const auto save = SaveGameSerializer::CaptureSceneState(*m_Scene);
        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        SetUpWeather(*restored, 1735, true);
        ASSERT_TRUE(Weather::Find(*restored));
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, save));
        EXPECT_EQ(Weather::Find(*restored), nullptr);
        EXPECT_EQ(StateDigest::Compute(*restored), before);

        const auto* info = GameModuleHost::FindActiveComponent("KestrelWeatherComponent");
        ASSERT_NE(info, nullptr);
        std::vector<u8> bytes;
        FMemoryWriter writer(bytes);
        u32 unknownVersion = 2;
        writer << unknownVersion;
        FMemoryReader reader(bytes);
        KestrelWeatherComponent weather;
        info->SerializeSaveGame(reader, &weather);
        EXPECT_TRUE(reader.IsError());
    }

    TEST_F(KestrelSceneTest, SceneYamlAuthorsTheLapseRateAndStartsWithFreshWeather)
    {
        SetUpWeather(*m_Scene, 1735);
        const auto yaml = SceneSerializer(m_Scene).SerializeToYAML();
        ASSERT_NE(yaml.find("KestrelWeatherComponent:"), std::string::npos);
        auto loaded = Scene::Create();
        loaded->SetRenderingEnabled(false);
        ASSERT_TRUE(SceneSerializer(loaded).DeserializeFromYAML(yaml));
        ASSERT_NE(Weather::Find(*loaded), nullptr);
        EXPECT_EQ(Weather::Find(*loaded)->DayStart, kNoWeatherDay);
        EXPECT_FLOAT_EQ(Weather::Find(*loaded)->LapseRateCPerKilometre, 6.5f);
        loaded->OnUpdateRuntime(Timestep{ 0.0f });
        EXPECT_EQ(StateDigest::Compute(*loaded), StateDigest::Compute(*m_Scene));
    }
} // namespace Kestrel::Tests
