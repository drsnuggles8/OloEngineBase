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
#include "Kestrel/Weather/KestrelGeoReference.h"
#include "Kestrel/Weather/KestrelMicroclimate.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Atmosphere/TimeOfDaySystem.h"
#include "OloEngine/Atmosphere/WeatherSystem.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Renderer/AtmosphereSky.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/ScenePresentationOverride.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Serialization/Archive.h"
#include "OloEngine/Terrain/Import/ElevationImport.h"
#include "OloEngine/Terrain/TerrainData.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <type_traits>
#include <cstring>
#include <format>
#include <iostream>
#include <iterator>
#include <string_view>
#include <utility>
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
            world.AddComponent<KestrelGeoReferenceComponent>(KestrelGeoReferenceComponent{ 47.36f, 12.68f, 800.0f, 180.0f, true });
            if (presentation)
            {
                world.AddComponent<WeatherStateComponent>().m_TransitionDuration = 0.0f;
                world.AddComponent<TimeOfDayComponent>();
                world.AddComponent<CloudscapeComponent>();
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

        // After a jump in time the shown sun catches up with the calendar's hour
        // at its cap (#1993); with the clock paused, run frames until it has.
        void SettleSun(Scene& scene)
        {
            const auto* clock = Clock::Find(scene);
            ASSERT_NE(clock, nullptr);
            for (u32 frame = 0; frame < 64 && clock->Rate.SolarHandoff; ++frame)
                scene.OnUpdateRuntime(Timestep{ 0.25f });
            ASSERT_FALSE(clock->Rate.SolarHandoff) << "the sun never reached the calendar's hour";
        }

        auto View(Scene& scene, std::string_view column)
        {
            return scene.GetGameState().Views.GetColumn<f32>(Weather::kView, column);
        }
    } // namespace

    using KestrelClimateNormals = KestrelSceneTest;

    TEST_F(KestrelClimateNormals, StationTemperaturePrecipitationAndSnowVariabilityMatchObservations)
    {
        const auto content = Content::ForScene(*m_Scene);
        ASSERT_TRUE(content);
        const auto normals = Weather::ReadSliceNormals(*content);
        ASSERT_TRUE(normals);

        struct Moments
        {
            f64 Sum = 0.0;
            f64 SumSquares = 0.0;
            u32 Count = 0;

            void Add(f64 value)
            {
                Sum += value;
                SumSquares += value * value;
                ++Count;
            }
            f64 Mean() const
            {
                return Sum / Count;
            }
            f64 Sd() const
            {
                return std::sqrt((SumSquares - Sum * Mean()) / (Count - 1));
            }
        };
        struct StationResults
        {
            std::array<Moments, 12> Daily;
            std::array<Moments, 12> Monthly;
            std::array<Moments, 12> Precipitation;
            std::array<Moments, 12> Wind;
            Moments WinterSnow;
        };
        struct Observations
        {
            std::array<f64, 12> DailySd;
            std::array<f64, 12> MonthlySd;
            f64 SnowMean;
            f64 SnowSd;
            f64 FreshSnowMean;
            f64 FreshSnowSd;
        };
        // tools/kestrel-climate/build_normals.py prints the observed references
        // to climate-observations.json. Snow is measured cold-day water, mm.
        constexpr std::array observed = {
            Observations{ { 5.021, 4.535, 4.066, 3.621, 3.497, 3.683, 3.333, 3.082, 3.041, 3.452, 3.948, 4.466 },
                          { 2.305, 2.635, 1.965, 1.671, 1.398, 1.150, 1.177, 1.007, 1.301, 1.462, 1.380, 1.894 },
                          99.1,
                          54.5,
                          195.6,
                          77.8 },
            Observations{ { 5.217, 5.093, 4.945, 4.543, 4.285, 4.324, 4.111, 4.030, 4.479, 5.068, 5.302, 5.257 },
                          { 2.646, 2.855, 2.395, 1.919, 1.781, 1.296, 1.170, 1.220, 1.845, 2.336, 1.879, 2.147 },
                          544.5,
                          181.4,
                          727.3,
                          215.5 },
        };
        std::array<StationResults, 2> results{};
        constexpr std::array elevations{ 836.0f, 1500.0f, 2244.0f };
        std::array<Moments, elevations.size()> gradientTemperature{};
        std::array<Moments, elevations.size()> gradientWater{};
        std::array<Moments, elevations.size()> gradientWind{};
        u32 inversions = 0;
        u32 coreWinterDays = 0;
        constexpr u32 seasons = 360;
        for (u32 yearIndex = 0; yearIndex < seasons; ++yearIndex)
        {
            KestrelRng rng = Simulation::SeedDomain(1735 + yearIndex, RngDomain::Weather);
            Climate::Day previous;
            std::array<f64, 2> winterSnow{};
            for (u32 offset = 0; offset < 12; ++offset)
            {
                const u32 month = (offset + Weather::kClimateYearStartMonth - 1) % 12;
                const auto year = static_cast<i32>(1950 + yearIndex + (month + 1 < Weather::kClimateYearStartMonth ? 1 : 0));
                const u32 length = Calendar::DaysInMonth(year, month + 1);
                std::array<f64, 2> monthlyTemperature{};
                std::array<f64, 2> monthlyPrecipitation{};
                for (u32 day = 0; day < length; ++day)
                {
                    const bool first = offset == 0 && day == 0;
                    previous = Climate::GenerateDay(*normals, month, length, first ? nullptr : &previous, day != 0, first, Weather::DrawDay(rng));
                    const std::array stations{ previous.Station, previous.Summit };
                    if (month == 11 || month < 2)
                    {
                        ++coreWinterDays;
                        inversions += previous.Summit.TemperatureC > previous.Station.TemperatureC ? 1 : 0;
                    }
                    if (month == 0)
                    {
                        for (u32 location = 0; location < elevations.size(); ++location)
                        {
                            const auto sample = Climate::SampleLocal(previous, *normals, elevations[location]);
                            gradientTemperature[location].Add(sample.TemperatureC);
                            gradientWater[location].Add(sample.PrecipitationMm);
                            gradientWind[location].Add(sample.WindMetresPerSecond);
                        }
                    }
                    for (u32 station = 0; station < results.size(); ++station)
                    {
                        const auto& conditions = stations[station];
                        results[station].Daily[month].Add(conditions.TemperatureC);
                        results[station].Wind[month].Add(conditions.WindMetresPerSecond);
                        monthlyTemperature[station] += conditions.TemperatureC;
                        monthlyPrecipitation[station] += conditions.PrecipitationMm;
                        // As the observations were summed: the water of days at or below -1 C.
                        if ((month >= 9 || month <= 3) && conditions.TemperatureC <= -1.0f)
                            winterSnow[station] += conditions.PrecipitationMm;
                    }
                }
                for (u32 station = 0; station < results.size(); ++station)
                {
                    results[station].Monthly[month].Add(monthlyTemperature[station] / length);
                    results[station].Precipitation[month].Add(monthlyPrecipitation[station]);
                }
            }
            for (u32 station = 0; station < results.size(); ++station)
                results[station].WinterSnow.Add(winterSnow[station]);
        }
        const std::array sources{ &normals->Valley, &normals->Summit };
        for (u32 station = 0; station < results.size(); ++station)
        {
            const auto& result = results[station];
            const auto& reference = observed[station];
            std::cout << std::format("Station {:.0f} m. Model / observed: mean C; daily SD C; monthly SD C; precipitation mm; mean wind m/s\n",
                                     sources[station]->AltitudeMetres);
            for (u32 month = 0; month < 12; ++month)
            {
                SCOPED_TRACE(std::format("Station {}, month {}", station, month + 1));
                const auto& normal = sources[station]->Months[month];
                const auto mean = result.Monthly[month].Mean();
                const auto dailySd = result.Daily[month].Sd();
                const auto monthlySd = result.Monthly[month].Sd();
                const auto precipitation = result.Precipitation[month].Mean();
                const auto wind = result.Wind[month].Mean();
                std::cout << std::format("{:2}: {:5.2f}/{:5.2f}  {:.2f}/{:.2f}  {:.2f}/{:.2f}  {:6.2f}/{:6.2f}  {:.2f}/{:.2f}\n",
                                         month + 1, mean, normal.MeanTemperatureC, dailySd, reference.DailySd[month],
                                         monthlySd, reference.MonthlySd[month], precipitation, normal.PrecipitationMm, wind, normal.WindMetresPerSecond);
                EXPECT_NEAR(mean, normal.MeanTemperatureC, 0.5);
                EXPECT_NEAR(dailySd, reference.DailySd[month], reference.DailySd[month] * 0.15);
                EXPECT_NEAR(monthlySd, reference.MonthlySd[month], reference.MonthlySd[month] * 0.25);
                EXPECT_NEAR(precipitation, normal.PrecipitationMm, normal.PrecipitationMm * 0.12);
                EXPECT_NEAR(wind, normal.WindMetresPerSecond, normal.WindMetresPerSecond * 0.05);
            }
            std::cout << std::format("October-April snowfall mm SWE, mean {:.1f}/{:.1f}, SD {:.1f}/{:.1f}\n",
                                     result.WinterSnow.Mean(), reference.SnowMean, result.WinterSnow.Sd(), reference.SnowSd);
            EXPECT_NEAR(result.WinterSnow.Mean(), reference.SnowMean, reference.SnowMean * 0.30);
            EXPECT_NEAR(result.WinterSnow.Sd(), reference.SnowSd, reference.SnowSd * 0.30);
            const f64 modelCv = result.WinterSnow.Sd() / result.WinterSnow.Mean();
            const f64 observedDepthCv = reference.FreshSnowSd / reference.FreshSnowMean;
            std::cout << std::format("Relative seasonal spread (CV), modeled water {:.2f}, observed fresh snow depth {:.2f}\n", modelCv, observedDepthCv);
            EXPECT_NEAR(modelCv, observedDepthCv, 0.20);
        }
        std::cout << "January gradient, model / station interpolation: C, mm/month, m/s\n";
        const auto& low = normals->Valley.Months.front();
        const auto& high = normals->Summit.Months.front();
        for (u32 location = 0; location < elevations.size(); ++location)
        {
            const f64 weight = (elevations[location] - normals->Valley.AltitudeMetres) /
                               (normals->Summit.AltitudeMetres - normals->Valley.AltitudeMetres);
            const f64 temperature = std::lerp(low.MeanTemperatureC, high.MeanTemperatureC, weight);
            const f64 rain = std::lerp(low.PrecipitationMm, high.PrecipitationMm, std::min(weight, 1.0));
            const f64 wind = std::lerp(low.WindMetresPerSecond, high.WindMetresPerSecond, std::min(weight, 1.0));
            std::cout << std::format("{:.0f} m: {:.2f}/{:.2f} C  {:.2f}/{:.2f} mm  {:.2f}/{:.2f} m/s\n",
                                     elevations[location], gradientTemperature[location].Mean(), temperature,
                                     31.0 * gradientWater[location].Mean(), rain, gradientWind[location].Mean(), wind);
            EXPECT_NEAR(gradientTemperature[location].Mean(), temperature, 0.5);
            EXPECT_NEAR(31.0 * gradientWater[location].Mean(), rain, rain * 0.12);
            EXPECT_NEAR(gradientWind[location].Mean(), wind, wind * 0.05);
        }
        const f64 inversionRate = static_cast<f64>(inversions) / coreWinterDays;
        std::cout << std::format("December-February daily inversions {:.1f}% (observed about 37%)\n", 100.0 * inversionRate);
        EXPECT_NEAR(inversionRate, 0.37, 0.08);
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
        EXPECT_EQ(digest, "kestrel-state-v36@85833bf3ec37fc28:4a2ac7b999b6ecea");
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
        const auto floor = Weather::Sample(*m_Scene, { 0.0f, 36.0f, 0.0f });
        const auto summit = Weather::Sample(*m_Scene, { 0.0f, 1444.0f, 0.0f });
        ASSERT_TRUE(floor && summit);
        const auto& weather = *Weather::Find(*m_Scene);
        const auto& region = *weather.Normals;
        const f32 elevationDifference = (weather.Today.Station.TemperatureC - weather.Today.Summit.TemperatureC) *
                                        (2244.0f - 836.0f) / (region.Summit.AltitudeMetres - region.Valley.AltitudeMetres);
        EXPECT_NEAR(floor->TemperatureC - summit->TemperatureC, elevationDifference, 0.001f);
        const auto forecast = View(*m_Scene, "TomorrowWetProbability");
        ASSERT_EQ(forecast.size(), 1u);
        EXPECT_GT(forecast[0], 0.0f);
        EXPECT_LT(forecast[0], 1.0f);
        KestrelRng expected = Simulation::SeedDomain(1735, RngDomain::Weather);
        for (u32 day = 0; day <= 365; ++day)
        {
            for (u32 draw = 0; draw < 11; ++draw)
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
        weather->Normals->Valley.Months.at(1).MeanTemperatureC += 1.0f;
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
        EXPECT_FALSE(Weather::Sample(*restored, { 0.0f, 36.0f, 0.0f }));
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
        const auto weather = Weather::Sample(*m_Scene, { 0.0f, 36.0f, 0.0f });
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

        entity->RemoveComponent<KestrelWeatherComponent>();
        RunFrames(1, 0.0f);
        EXPECT_TRUE(replacement.m_DriveWorldWind);
    }

    TEST_F(KestrelSceneTest, HourlyWorldQueriesPreserveWeatherAndRng)
    {
        SetUpWeather(*m_Scene, 1735);
        const auto digest = StateDigest::Compute(*m_Scene);
        const glm::vec3 world{ 0.0f, 250.0f, 0.0f };
        const auto daily = Weather::Sample(*m_Scene, world);
        ASSERT_TRUE(daily);
        f64 temperature = 0.0;
        f64 water = 0.0;
        for (u32 hour = 0; hour < 24; ++hour)
        {
            const auto first = Weather::AtHour(*m_Scene, world, hour);
            const auto second = Weather::AtHour(*m_Scene, world, hour);
            ASSERT_TRUE(first && second);
            EXPECT_FLOAT_EQ(first->Weather.TemperatureC, second->Weather.TemperatureC);
            EXPECT_FLOAT_EQ(first->Weather.PrecipitationMm, second->Weather.PrecipitationMm);
            EXPECT_FLOAT_EQ(first->SolarRadiationFraction, second->SolarRadiationFraction);
            water += first->Weather.PrecipitationMm;
            temperature += first->Weather.TemperatureC;
        }
        EXPECT_NEAR(water, daily->PrecipitationMm, 1e-5);
        EXPECT_NEAR(temperature / 24.0, daily->TemperatureC, 1e-5);
        EXPECT_FALSE(Weather::AtHour(*m_Scene, world, 24));
        EXPECT_EQ(StateDigest::Compute(*m_Scene), digest);
    }

    TEST_F(KestrelSceneTest, BakedColdPoolAndRidgeSurviveTerrainEditsAndSaveLoad)
    {
        auto terrain = m_Scene->CreateEntityWithUUID(UUID(100), "Heightfield");
        terrain.AddComponent<KestrelGeoReferenceComponent>().BaseElevationMetres = 800.0f;
        terrain.GetComponent<TransformComponent>().Translation.y = 0.1f;
        auto& surface = terrain.AddComponent<TerrainComponent>();
        surface.m_WorldSizeX = 1800.0f;
        surface.m_WorldSizeZ = 1800.0f;
        surface.m_HeightScale = 400.0f;
        TArray<f32> heights = { 0.6f, 0.9f, 0.6f, 0.9f, 0.1f, 0.9f, 0.6f, 0.9f, 0.6f };
        const auto path = FreshTempDir("WeatherAuthoredMicroclimate") / "bowl.png";
        FString error;
        ASSERT_TRUE(WriteHeightmapPng16(path, 3, heights, error)) << error.ToView();
        surface.m_HeightmapPath = path.generic_string();
        // The editor can already hold a different live field. The model
        // must always bake the authored source visible to the server.
        TArray<f32> liveHeights = { 0.0f, 0.0f, 0.0f, 0.0f };
        surface.m_TerrainData = TerrainData::FromCPUHeights(2, std::move(liveHeights));
        SetUpWeather(*m_Scene, 45, true);
        auto& weather = *Weather::Find(*m_Scene);
        ASSERT_TRUE(weather.Microclimate);
        const auto pool = Weather::SampleMicroclimate(*weather.Microclimate, { 900.0f, 900.0f });
        const auto ridge = Weather::SampleMicroclimate(*weather.Microclimate, { 900.0f, 0.0f });
        ASSERT_TRUE(pool && ridge);
        EXPECT_GT(pool->Local.ColdPool, 0.5f);
        EXPECT_NEAR(ridge->Local.RidgeExposure, 0.4375f, 0.001f);
        EXPECT_FALSE(Weather::SampleMicroclimate(*weather.Microclimate, { -1.0f, 0.0f }));
        const auto focus = Weather::ViewGround(*weather.Microclimate, { 900.0f, 900.0f, 900.0f }, { 0.0f, -1.0f, 0.0f });
        ASSERT_TRUE(focus);
        EXPECT_FLOAT_EQ(focus->y, pool->GroundAbsoluteY);
        weather.Today.Station = { 5.0f, 12.0f, 1.0f, 0.8f, 0.8f, 0, 3.0f };
        weather.Today.Summit = { -20.0f, 12.0f, 8.0f, 0.8f, 0.8f, 0, 16.0f };
        auto camera = m_Scene->CreateEntity("Weather camera");
        camera.AddComponent<CameraComponent>();
        auto& transform = camera.GetComponent<TransformComponent>();
        transform.SetRotationEuler({ glm::radians(-90.0f), 0.0f, 0.0f });
        transform.Translation = { 900.0f, 900.0f, 900.0f };
        RunFrames(1, 0.0f);
        const auto directorEntity = m_Scene->TryGetEntityWithUUID(UUID(1735));
        ASSERT_TRUE(directorEntity);
        const auto& director = directorEntity->GetComponent<WeatherStateComponent>();
        EXPECT_EQ(director.m_TargetState, WeatherStateId::Rain);
        const f32 worldWind = m_Scene->GetWindSettings().Speed;
        const f32 worldGust = m_Scene->GetWindSettings().GustStrength;
        const f32 worldTurbulence = m_Scene->GetWindSettings().TurbulenceIntensity;
        // The drawn wind is the simulated one (#2094): what a lift reads on the
        // valley floor is what the trees there bend to, gusts included.
        const auto frame = GeoReference::Find(*m_Scene);
        ASSERT_TRUE(frame);
        glm::vec3 valleyFloor = m_Scene->AbsoluteToRebased(glm::vec3(0.0f));
        valleyFloor.y = frame->AltitudeToWorldY(Weather::kValleyFloorMetres);
        const auto valleyWind = Weather::WindAt(*m_Scene, valleyFloor);
        ASSERT_TRUE(valleyWind);
        const auto drawn = m_Scene->GetWindField();
        EXPECT_NEAR(drawn.Speed, valleyWind->Speed, 1e-4f);
        EXPECT_NEAR(drawn.PeakSpeed(), valleyWind->Gust, 1e-3f);
        EXPECT_GT(drawn.PeakSpeed(), 2.0f * drawn.Speed);
        EXPECT_NEAR(glm::dot(glm::vec2(drawn.Direction.x, drawn.Direction.z), valleyWind->Direction), 1.0f, 1e-4f);
        const auto ridgeWind = Weather::WindAt(*m_Scene, { valleyFloor.x, valleyFloor.y + 1000.0f, valleyFloor.z });
        ASSERT_TRUE(ridgeWind);
        EXPECT_GT(ridgeWind->Gust, valleyWind->Gust) << "a lift high up asks for its own wind";
        EXPECT_FLOAT_EQ(worldTurbulence, director.m_PresetRain.WindTurbulence);
        const auto beforeCameraMove = StateDigest::Compute(*m_Scene);
        {
            // Picture mode's camera looks where the game's camera looks next (#2183). What the
            // director shows is in a save, so a picture must not change it.
            RunFrames(1, 0.0f);
            const auto saved = SaveGameSerializer::CaptureSceneState(*m_Scene);
            ScenePresentationOverride picture;
            picture.Position = { 900.0f, 900.0f, 1.0f };
            picture.Orientation = glm::angleAxis(glm::radians(-90.0f), glm::vec3(1.0f, 0.0f, 0.0f));
            ASSERT_TRUE(m_Scene->SetPresentationOverride(picture));
            RunFrames(2, 0.0f);
            EXPECT_EQ(director.m_TargetState, WeatherStateId::Rain);
            ASSERT_TRUE(m_Scene->SetPresentationOverride(std::nullopt));
            EXPECT_EQ(SaveGameSerializer::CaptureSceneState(*m_Scene), saved);
        }
        transform.Translation = { 900.0f, 900.0f, 1.0f };
        RunFrames(2, 0.0f);
        EXPECT_EQ(director.m_TargetState, WeatherStateId::Snow);
        EXPECT_FLOAT_EQ(m_Scene->GetWindSettings().Speed, worldWind);
        EXPECT_FLOAT_EQ(m_Scene->GetWindSettings().GustStrength, worldGust);
        EXPECT_FLOAT_EQ(m_Scene->GetWindSettings().TurbulenceIntensity, worldTurbulence);
        EXPECT_EQ(StateDigest::Compute(*m_Scene), beforeCameraMove);
        const glm::vec3 authoredPosition{ 900.0f, 50.0f, 900.0f };
        const auto beforeRebase = Weather::Sample(*m_Scene, authoredPosition);
        ASSERT_TRUE(beforeRebase);
        const auto& clouds = directorEntity->GetComponent<CloudscapeComponent>();
        const f32 previousCloudBase = clouds.m_LayerBottom;
        m_Scene->RebaseOrigin({ -1000.0f, -10000.0f, 1000.0f });
        EXPECT_NEAR(clouds.m_LayerBottom, previousCloudBase - 10000.0f, 0.001f);
        const auto afterRebase = Weather::Sample(*m_Scene, m_Scene->AbsoluteToRebased(authoredPosition));
        ASSERT_TRUE(afterRebase);
        EXPECT_NEAR(afterRebase->TemperatureC, beforeRebase->TemperatureC, 0.001f);
        EXPECT_NEAR(afterRebase->WindMetresPerSecond, beforeRebase->WindMetresPerSecond, 0.001f);
        EXPECT_NEAR(afterRebase->PrecipitationMm, beforeRebase->PrecipitationMm, 0.001f);
        EXPECT_EQ(StateDigest::Compute(*m_Scene), beforeCameraMove);
        const auto grid = Weather::MicroclimateFingerprint(*weather.Microclimate);
        surface.m_TerrainData.Reset();
        Advance(*m_Scene, 3 * kSecondsPerDay);
        EXPECT_EQ(Weather::MicroclimateFingerprint(*weather.Microclimate), grid);
        const auto save = SaveGameSerializer::CaptureSceneState(*m_Scene);
        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, save));
        ASSERT_TRUE(Weather::Find(*restored)->Microclimate);
        EXPECT_EQ(Weather::MicroclimateFingerprint(*Weather::Find(*restored)->Microclimate), grid);
        EXPECT_EQ(StateDigest::Compute(*restored), StateDigest::Compute(*m_Scene));
    }

    TEST_F(KestrelSceneTest, ViewGroundFindsTheHitBeforeTheGridExit)
    {
        auto entity = m_Scene->CreateEntity("Flat terrain");
        entity.AddComponent<KestrelGeoReferenceComponent>();
        auto& terrain = entity.AddComponent<TerrainComponent>();
        terrain.m_WorldSizeX = 1000.0f;
        terrain.m_WorldSizeZ = 1000.0f;
        GeoReference::PinAuthoredOrigin(*m_Scene);
        const auto geo = GeoReference::Find(*m_Scene);
        ASSERT_TRUE(geo);
        const auto grid = Weather::BakeMicroclimate(*m_Scene, *geo);
        ASSERT_TRUE(grid);
        const auto hit = Weather::ViewGround(*grid, { 500.0f, 54.0f, 80.0f }, { 0.0f, -0.6f, -0.8f });
        ASSERT_TRUE(hit);
        EXPECT_FLOAT_EQ(hit->y, 0.0f);
        EXPECT_NEAR(hit->z, 8.0f, 0.4f);
    }

    TEST_F(KestrelSceneTest, MicroclimateGroundIncludesTheHorizontalAxesOfAParentedTerrain)
    {
        auto parent = m_Scene->CreateEntity("Scaled parent");
        auto& parentTransform = parent.GetComponent<TransformComponent>();
        parentTransform.SetRotationEuler({ 0.0f, 0.0f, glm::radians(45.0f) });
        parentTransform.Scale = { 2.0f, 1.0f, 1.0f };
        auto entity = m_Scene->CreateEntity("Sheared terrain");
        entity.SetParent(parent);
        entity.GetComponent<TransformComponent>().SetRotationEuler({ 0.0f, 0.0f, -std::atan(0.5f) });
        entity.AddComponent<KestrelGeoReferenceComponent>();
        auto& terrain = entity.AddComponent<TerrainComponent>();
        terrain.m_WorldSizeX = 1000.0f;
        terrain.m_WorldSizeZ = 1000.0f;
        GeoReference::PinAuthoredOrigin(*m_Scene);
        const auto geo = GeoReference::Find(*m_Scene);
        ASSERT_TRUE(geo);
        const auto grid = Weather::BakeMicroclimate(*m_Scene, *geo);
        ASSERT_TRUE(grid);
        const glm::vec4 expected = m_Scene->ComputeWorldTransform(entity) * glm::vec4(500.0f, 0.0f, 500.0f, 1.0f);
        const auto sample = Weather::SampleMicroclimate(*grid, { expected.x, expected.z });
        ASSERT_TRUE(sample);
        EXPECT_GT(expected.y, 100.0f);
        EXPECT_NEAR(sample->GroundAbsoluteY, expected.y, 0.001f);
    }

    TEST_F(KestrelSceneTest, SliceValleySunUsesTheSameCompassFrameAsLocalWind)
    {
        SetUpWeather(*m_Scene, 1735, true);
        Advance(*m_Scene, 9 * 3600);
        TimeOfDaySystem::Apply(*m_Scene);
        auto entity = m_Scene->TryGetEntityWithUUID(OloEngine::UUID(1735));
        ASSERT_TRUE(entity);
        const auto& sun = entity->GetComponent<TimeOfDayComponent>();
        const auto geo = GeoReference::Find(*m_Scene);
        ASSERT_TRUE(geo);
        EXPECT_GT(sun.m_SunDirection.x, 0.0f);
        EXPECT_GT(geo->CompassToWorld(Climate::WindDirection(2)).x, 0.0f);
        EXPECT_LT(geo->CompassToWorld(Climate::WindDirection(0)).y, 0.0f);
        EXPECT_FLOAT_EQ(sun.m_LatitudeDegrees, 47.36f);
        EXPECT_FLOAT_EQ(geo->WorldYToAltitude(36.0f), 836.0f);
        EXPECT_FLOAT_EQ(geo->AltitudeToWorldY(2244.0f), 1444.0f);
        const auto& cloud = entity->GetComponent<CloudscapeComponent>();
        EXPECT_FLOAT_EQ(geo->WorldYToAltitude(cloud.m_LayerBottom), 2600.0f);
        EXPECT_FLOAT_EQ(geo->WorldYToAltitude(cloud.m_LayerTop), 3700.0f);
        // The sky is seen through the air above the resort (#2190).
        auto& sky = entity->HasComponent<ProceduralSkyComponent>() ? entity->GetComponent<ProceduralSkyComponent>() : entity->AddComponent<ProceduralSkyComponent>();
        RunFrames(1, 0.0f);
        EXPECT_FLOAT_EQ(sky.m_AltitudeMetres, 800.0f);
        entity->GetComponent<KestrelGeoReferenceComponent>().BaseElevationMetres = 900.0f;
        RunFrames(1, 0.0f);
        EXPECT_FLOAT_EQ(sky.m_AltitudeMetres, 900.0f);
        EXPECT_FLOAT_EQ(cloud.m_LayerBottom, 1700.0f);
        EXPECT_FLOAT_EQ(cloud.m_LayerTop, 2800.0f);
        entity->GetComponent<KestrelWeatherComponent>().CloudTopAltitudeMetres = 2650.0f;
        RunFrames(1, 0.0f);
        EXPECT_FLOAT_EQ(cloud.m_LayerTop - cloud.m_LayerBottom, kMinimumCloudLayerThicknessMetres);
        Advance(*m_Scene, 15 * 3600);
        ASSERT_NO_FATAL_FAILURE(SettleSun(*m_Scene));
        TimeOfDaySystem::Apply(*m_Scene);
        EXPECT_LT(sun.m_SunDirection.x, 0.0f);
    }

    TEST_F(KestrelSceneTest, PausedCheckpointRestoresTheSliceValleySunBeforeAnySimulationStep)
    {
        SetUpWeather(*m_Scene, 1735, true);
        Advance(*m_Scene, 9 * 3600);
        ASSERT_NO_FATAL_FAILURE(SettleSun(*m_Scene));
        const auto before = StateDigest::Compute(*m_Scene);
        const auto save = SaveGameSerializer::CaptureSceneState(*m_Scene);
        ASSERT_FALSE(save.empty());
        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        restored->SetPaused(true);
        const f32 savedWind = m_Scene->GetWindSettings().Speed;
        Renderer3D::GetWindSettings().Speed = -1.0f;
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, save));
        EXPECT_FLOAT_EQ(Renderer3D::GetWindSettings().Speed, savedWind);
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

    // Pausing drops the owed part of a tick from the calendar's hour, a step
    // back of up to one tick. The shown sun must take that as caught up, not
    // run a whole day forward to meet it.
    TEST_F(KestrelSceneTest, PausingAfterSpeedFiveLeavesTheSunWhereItIs)
    {
        SetUpWeather(*m_Scene, 1735, true);
        auto* clock = Clock::Find(*m_Scene);
        ASSERT_NE(clock, nullptr);
        clock->Speed5Rate = 21600;
        auto world = m_Scene->TryGetEntityWithUUID(OloEngine::UUID(1735));
        ASSERT_TRUE(world);
        const auto& sun = world->GetComponent<TimeOfDayComponent>();
        ASSERT_TRUE(m_Scene->GetGameState().Commands.Submit(*m_Scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 5 }).Accepted);
        RunFrames(7, 0.0137f); // leaves part of a tick owed
        ASSERT_GT(clock->Pacing.OwedMicroseconds, 0u);
        ASSERT_TRUE(m_Scene->GetGameState().Commands.Submit(*m_Scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 0 }).Accepted);
        RunFrames(1, 0.0137f);
        const f32 paused = sun.m_TimeOfDayHours;
        RunFrames(30, 0.0137f);
        EXPECT_FALSE(clock->Rate.SolarHandoff);
        EXPECT_NEAR(sun.m_TimeOfDayHours, paused, 1.0f / 60.0f) << "the sun ran on after a pause";
        EXPECT_NEAR(sun.m_TimeOfDayHours, static_cast<f32>(Clock::Now(*m_Scene) % kSecondsPerDay) / 3600.0f, 1.0f / 60.0f + 1e-4f);
    }

    // An advance that ends inside one step (the live editor's step budget does
    // that for weeks) must not cut the sun to the new hour: it runs forward at
    // speed 5's tempo until it reaches the calendar's hour.
    TEST_F(KestrelSceneTest, AnAdvanceThatEndsInOneStepIsCaughtUpForwardNotCut)
    {
        SetUpWeather(*m_Scene, 1735, true);
        auto* clock = Clock::Find(*m_Scene);
        ASSERT_NE(clock, nullptr);
        clock->Speed1Rate = 60;
        clock->Speed5Rate = 21600;
        clock->MaxInstantsPerStep = 1'000'000;
        auto world = m_Scene->TryGetEntityWithUUID(OloEngine::UUID(1735));
        ASSERT_TRUE(world);
        const auto& sun = world->GetComponent<TimeOfDayComponent>();
        RunFrames(2, 0.25f);
        const f32 start = sun.m_TimeOfDayHours;

        const u64 target = Clock::Now(*m_Scene) + 20 * kSecondsPerDay + 12 * 3600;
        ASSERT_TRUE(m_Scene->GetGameState().Commands.Submit(*m_Scene, Clock::kAdvanceToCommand, AdvanceToCommand{ target, 0, 0 }).Accepted);
        RunFrames(1, 0.25f);
        ASSERT_FALSE(clock->Pacing.Advancing) << "the advance should end inside one step here";
        ASSERT_EQ(Clock::Now(*m_Scene), target);
        EXPECT_NEAR(std::fmod(sun.m_TimeOfDayHours - start + 24.0f, 24.0f), 1.5f, 1e-3f) << "one capped step, not the 12-hour cut";

        const f32 calendarHour = static_cast<f32>(target % kSecondsPerDay) / 3600.0f;
        // The day and hour the engine sees are one continuous time while the
        // sun catches up: the day turns only at the shown midnight.
        const auto shownTime = [&sun]
        { return static_cast<f64>(sun.m_DayOfYear - 1) * 24.0 + static_cast<f64>(sun.m_TimeOfDayHours); };
        u32 frames = 0;
        for (; frames < 40 && clock->Rate.SolarHandoff; ++frames)
        {
            const f32 before = sun.m_TimeOfDayHours;
            const f64 beforeTime = shownTime();
            RunFrames(1, 0.25f);
            const f32 moved = std::fmod(sun.m_TimeOfDayHours - before + 24.0f, 24.0f);
            EXPECT_GT(moved, 0.0f);
            EXPECT_LE(moved, 1.5f + 1e-3f);
            if (clock->Rate.SolarHandoff)
                EXPECT_NEAR(shownTime() - beforeTime, moved, 1e-3) << "frame " << frames << ": the shown day jumped";
        }
        EXPECT_FALSE(clock->Rate.SolarHandoff);
        EXPECT_LE(frames, 8u) << "twelve game hours at six per real second: two seconds";
        EXPECT_NEAR(sun.m_TimeOfDayHours, calendarHour, 1e-3f);
    }

    // G-17, principle 5 (#1993): the sun the clock drives is presentation. The
    // same world with and without it, through speeds 1, 4 and 5 and an
    // as-fast-as-possible advance (where the shown sun leaves the calendar's
    // hour), reaches the same digest at every stage.
    TEST_F(KestrelSceneTest, TheDrivenSunNeverChangesTheDigestAtAnySpeed)
    {
        SetUpWeather(*m_Scene, 1993, true);
        auto bare = Scene::Create();
        bare->SetRenderingEnabled(false);
        SetUpWeather(*bare, 1993, false);
        Clock::Find(*bare)->DriveTimeOfDay = false;
        for (Scene* scene : { m_Scene.Raw(), bare.Raw() })
        {
            auto* clock = Clock::Find(*scene);
            ASSERT_NE(clock, nullptr);
            clock->Speed1Rate = 60;
            clock->Speed4Rate = 3600;
            clock->Speed5Rate = 21600;
        }
        const auto both = [&](const auto& command)
        {
            for (Scene* scene : { m_Scene.Raw(), bare.Raw() })
            {
                const auto name = std::is_same_v<std::decay_t<decltype(command)>, AdvanceToCommand> ? Clock::kAdvanceToCommand : Clock::kSetSpeedCommand;
                ASSERT_TRUE(scene->GetGameState().Commands.Submit(*scene, name, command).Accepted);
            }
        };
        const auto run = [&](u32 frames, f32 dt)
        {
            for (u32 frame = 0; frame < frames; ++frame)
            {
                m_Scene->OnUpdateRuntime(Timestep{ dt });
                bare->OnUpdateRuntime(Timestep{ dt });
            }
        };
        for (const u32 speed : { 1u, 4u, 5u })
        {
            SCOPED_TRACE(speed);
            both(SetSimulationSpeedCommand{ speed });
            run(40, 0.25f);
            ASSERT_EQ(Clock::Now(*m_Scene), Clock::Now(*bare));
            EXPECT_EQ(StateDigest::Compute(*m_Scene), StateDigest::Compute(*bare));
        }
        both(SetSimulationSpeedCommand{ 0 });
        run(1, 0.25f);
        both(AdvanceToCommand{ Clock::Now(*m_Scene) + 20 * kSecondsPerDay, 0, 0 });
        for (u32 frame = 0; frame < 100 && Clock::Find(*m_Scene)->Pacing.Advancing; ++frame)
            run(1, 0.25f);
        ASSERT_FALSE(Clock::Find(*m_Scene)->Pacing.Advancing);
        ASSERT_EQ(Clock::Now(*m_Scene), Clock::Now(*bare));
        EXPECT_EQ(StateDigest::Compute(*m_Scene), StateDigest::Compute(*bare));
    }

    // D-13 (#1993): speed 5 shows the calendar's own hour, night included; only
    // an as-fast-as-possible advance, which runs days per frame, shows the sun at
    // speed 5's tempo instead, then catches up with the calendar forward.
    TEST_F(KestrelSceneTest, SpeedFiveShowsTheCalendarHourAndAFastAdvanceRunsAtSpeedFiveTempoThenRejoins)
    {
        SetUpWeather(*m_Scene, 1735, true);
        auto* clock = Clock::Find(*m_Scene);
        ASSERT_NE(clock, nullptr);
        clock->Speed1Rate = 60;
        clock->Speed5Rate = 21600; // six game hours per real second
        auto world = m_Scene->TryGetEntityWithUUID(OloEngine::UUID(1735));
        ASSERT_TRUE(world);
        const auto& sun = world->GetComponent<TimeOfDayComponent>();
        const auto calendarHour = [this]
        {
            return static_cast<f32>(Clock::Now(*m_Scene) % kSecondsPerDay) / 3600.0f;
        };

        // Speed 5 in quarter-second frames: 1.5 game hours each, through the
        // night. The shown hour is the calendar's (ticks are a minute, so the
        // owed part of a tick is under 1/60 h).
        ASSERT_TRUE(m_Scene->GetGameState().Commands.Submit(*m_Scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 5 }).Accepted);
        bool sawNight = false;
        for (u32 frame = 0; frame < 16; ++frame)
        {
            RunFrames(1, 0.25f);
            EXPECT_NEAR(sun.m_TimeOfDayHours, calendarHour(), 1.0f / 60.0f + 1e-4f) << "frame " << frame;
            sawNight = sawNight || sun.m_TimeOfDayHours < 4.0f || sun.m_TimeOfDayHours > 21.0f;
        }
        EXPECT_TRUE(sawNight) << "speed 5 must show real night, not a noon preview";
        ASSERT_NE(Weather::Find(*m_Scene), nullptr);

        // As fast as possible: the calendar runs days per frame, the shown sun
        // runs at speed 5's tempo, 1.5 game hours per quarter second.
        ASSERT_TRUE(m_Scene->GetGameState().Commands.Submit(*m_Scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 0 }).Accepted);
        RunFrames(1, 0.25f);
        const u64 target = Clock::Now(*m_Scene) + 40 * kSecondsPerDay;
        ASSERT_TRUE(m_Scene->GetGameState().Commands.Submit(*m_Scene, Clock::kAdvanceToCommand, AdvanceToCommand{ target, 0, 0 }).Accepted);
        RunFrames(1, 0.25f);
        for (u32 frame = 0; frame < 4 && clock->Pacing.Advancing; ++frame)
        {
            const f32 before = sun.m_TimeOfDayHours;
            const u64 nowBefore = Clock::Now(*m_Scene);
            RunFrames(1, 0.25f);
            const f32 moved = std::fmod(sun.m_TimeOfDayHours - before + 24.0f, 24.0f);
            EXPECT_GT(moved, 0.0f) << "frame " << frame;
            EXPECT_LE(moved, 1.5f + 1e-3f) << "frame " << frame << ": faster than speed 5's tempo";
            if (clock->Pacing.Advancing)
                EXPECT_GT(Clock::Now(*m_Scene) - nowBefore, 6u * 3600u) << "the calendar outruns the shown sun";
        }
        for (u32 frame = 0; frame < 200 && clock->Pacing.Advancing; ++frame)
            RunFrames(1, 0.25f);
        ASSERT_FALSE(clock->Pacing.Advancing);
        EXPECT_EQ(Clock::Now(*m_Scene), target);

        // Back at speed 1, the shown sun catches up with the calendar, forward,
        // and a save taken mid-catch-up continues identically.
        ASSERT_TRUE(m_Scene->GetGameState().Commands.Submit(*m_Scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 1 }).Accepted);
        RunFrames(1, 0.0f);
        const auto save = SaveGameSerializer::CaptureSceneState(*m_Scene);
        ASSERT_FALSE(save.empty());
        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, save));
        const auto restoredWorld = restored->TryGetEntityWithUUID(OloEngine::UUID(1735));
        ASSERT_TRUE(restoredWorld);
        const auto& restoredSun = restoredWorld->GetComponent<TimeOfDayComponent>();
        EXPECT_FLOAT_EQ(restoredSun.m_TimeOfDayHours, sun.m_TimeOfDayHours);
        for (u32 frame = 0; frame < 20; ++frame)
        {
            const f32 before = sun.m_TimeOfDayHours;
            RunFrames(1, 0.25f);
            restored->OnUpdateRuntime(Timestep{ 0.25f });
            EXPECT_FLOAT_EQ(restoredSun.m_TimeOfDayHours, sun.m_TimeOfDayHours);
            EXPECT_LE(std::fmod(sun.m_TimeOfDayHours - before + 24.0f, 24.0f), 1.5f + 1e-3f) << "never a cut";
        }
        EXPECT_FALSE(clock->Rate.SolarHandoff);
        EXPECT_NEAR(sun.m_TimeOfDayHours, calendarHour(), 1.0f / 60.0f + 1e-4f);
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
        // Start from a complete, valid block and change only its version word, so
        // the refusal can only come from the version check, never from truncation.
        auto withWeather = Scene::Create();
        withWeather->SetRenderingEnabled(false);
        SetUpWeather(*withWeather, 1735);
        auto* source = Weather::Find(*withWeather);
        ASSERT_NE(source, nullptr);
        std::vector<u8> valid;
        {
            FMemoryWriter writer(valid);
            info->SerializeSaveGame(writer, source);
            ASSERT_FALSE(writer.IsError());
        }
        ASSERT_GT(valid.size(), sizeof(u32));
        {
            FMemoryReader reader(valid);
            KestrelWeatherComponent loaded;
            info->SerializeSaveGame(reader, &loaded);
            EXPECT_FALSE(reader.IsError());
            EXPECT_EQ(loaded.DayStart, source->DayStart);
        }
        u32 writtenVersion = 0;
        std::memcpy(&writtenVersion, valid.data(), sizeof(writtenVersion));
        ASSERT_EQ(writtenVersion, 2u) << "the block must start with its version word";
        for (u32 wrongVersion : { 1u, 3u })
        {
            SCOPED_TRACE(wrongVersion);
            auto bytes = valid;
            std::memcpy(bytes.data(), &wrongVersion, sizeof(wrongVersion));
            FMemoryReader reader(bytes);
            KestrelWeatherComponent weather;
            info->SerializeSaveGame(reader, &weather);
            EXPECT_TRUE(reader.IsError());
        }
    }

    TEST_F(KestrelSceneTest, SceneYamlAuthorsCloudAltitudeAndStartsWithFreshWeather)
    {
        SetUpWeather(*m_Scene, 1735);
        const auto yaml = SceneSerializer(m_Scene).SerializeToYAML();
        ASSERT_NE(yaml.find("KestrelWeatherComponent:"), std::string::npos);
        auto loaded = Scene::Create();
        loaded->SetRenderingEnabled(false);
        ASSERT_TRUE(SceneSerializer(loaded).DeserializeFromYAML(yaml));
        ASSERT_NE(Weather::Find(*loaded), nullptr);
        EXPECT_EQ(Weather::Find(*loaded)->DayStart, kNoWeatherDay);
        EXPECT_FLOAT_EQ(Weather::Find(*loaded)->CloudBaseAltitudeMetres, 2600.0f);
        EXPECT_FLOAT_EQ(Weather::Find(*loaded)->CloudTopAltitudeMetres, 3700.0f);
        loaded->OnUpdateRuntime(Timestep{ 0.0f });
        EXPECT_EQ(StateDigest::Compute(*loaded), StateDigest::Compute(*m_Scene));
    }

    TEST_F(KestrelSceneTest, LoadedSceneTakesTheGeoReferenceSolarFrameBeforeAnyUpdate)
    {
        // m_MirrorAzimuth is not serialized. Edit mode never runs the clock, so
        // the load itself must apply the map frame or the Edit sun is mirrored.
        SetUpWeather(*m_Scene, 1735, true);
        const auto yaml = SceneSerializer(m_Scene).SerializeToYAML();
        auto loaded = Scene::Create();
        loaded->SetRenderingEnabled(false);
        ASSERT_TRUE(SceneSerializer(loaded).DeserializeFromYAML(yaml));
        const auto* geo = GeoReference::FindReference(*loaded);
        ASSERT_NE(geo, nullptr);
        ASSERT_TRUE(geo->MirrorAzimuth);
        auto view = loaded->GetAllEntitiesWith<TimeOfDayComponent>();
        ASSERT_EQ(std::ranges::distance(view.begin(), view.end()), 1);
        const auto& sun = view.get<TimeOfDayComponent>(*view.begin());
        EXPECT_TRUE(sun.m_MirrorAzimuth);
        EXPECT_FLOAT_EQ(sun.m_LatitudeDegrees, geo->LatitudeDegrees);
        EXPECT_FLOAT_EQ(sun.m_NorthOffsetDegrees, geo->NorthOffsetDegrees);

        // A scene without a geo-reference keeps the engine default.
        auto plain = Scene::Create();
        plain->SetRenderingEnabled(false);
        plain->CreateEntity("Sun").AddComponent<TimeOfDayComponent>();
        const auto plainYaml = SceneSerializer(plain).SerializeToYAML();
        auto plainLoaded = Scene::Create();
        plainLoaded->SetRenderingEnabled(false);
        ASSERT_TRUE(SceneSerializer(plainLoaded).DeserializeFromYAML(plainYaml));
        auto plainView = plainLoaded->GetAllEntitiesWith<TimeOfDayComponent>();
        ASSERT_NE(plainView.begin(), plainView.end());
        EXPECT_FALSE(plainView.get<TimeOfDayComponent>(*plainView.begin()).m_MirrorAzimuth);
    }

    // The thin haze of a clear day (owner, 2026-12-24): it is the scene's, a save of the scene keeps it, it
    // leaves a valley readable from high above, and it changes into a cloudy day's and back without a step
    // anybody sees.
    TEST(KestrelWeather, AClearDaysHazeIsKeptAndComesAndGoesSmoothly)
    {
        const auto weatherOf = [](const Ref<Scene>& scene) -> const WeatherStateComponent&
        {
            auto found = scene->GetAllEntitiesWith<WeatherStateComponent>();
            EXPECT_NE(found.begin(), found.end());
            return found.get<WeatherStateComponent>(*found.begin());
        };
        auto scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
        auto loaded = Scene::Create();
        loaded->SetRenderingEnabled(false);
        ASSERT_TRUE(SceneSerializer(loaded).DeserializeFromYAML(SceneSerializer(scene).SerializeToYAML()));
        for (const auto& each : { scene, loaded })
        {
            const auto& clear = weatherOf(each).m_PresetClear;
            EXPECT_TRUE(clear.FogEnabled);
            EXPECT_NEAR(clear.FogDensity, 0.0000175f, 1e-9f);
            const auto& fog = each->GetFogSettings();
            EXPECT_EQ(fog.Mode, FogMode::Linear);
            EXPECT_GT(fog.Start, 60'000.0f) << "haze by distance alone hides the valley from high above";
            EXPECT_NEAR(fog.AirShare, 0.35f, 1e-6f);
            EXPECT_NEAR(fog.HeightOffset, 700.0f, 1e-3f);
            // Half of what they first had (owner, 2026-12-25).
            EXPECT_NEAR(weatherOf(each).m_PresetOvercast.FogDensity, 0.000035f, 1e-9f);
            EXPECT_NEAR(weatherOf(each).m_PresetRain.FogDensity, 0.000075f, 1e-9f);
            EXPECT_NEAR(weatherOf(each).m_PresetSnow.FogDensity, 0.00011f, 1e-9f);
            // Clean air's blue is a clear day's; what bad weather adds is grey (2026-12-25).
            for (const auto* preset : { &weatherOf(each).m_PresetOvercast, &weatherOf(each).m_PresetRain, &weatherOf(each).m_PresetSnow })
            {
                EXPECT_LT(fog.AirShare * WeatherSystem::CleanAirLeft(clear, preset->FogDensity), 0.3f);
            }
        }

        // The share of a place the haze covers, as computeHeightFog in FogCommon.glsl has it.
        const auto& weather = weatherOf(loaded);
        const f32 offset = loaded->GetFogSettings().HeightOffset;
        const auto share = [offset](const WeatherPreset& preset, f32 eye, f32 place, f32 distance)
        {
            if (!preset.FogEnabled)
                return 0.0f;
            const f32 atEye = std::exp(-preset.FogHeightFalloff * (eye - offset));
            const f32 atPlace = std::exp(-preset.FogHeightFalloff * (place - offset));
            const f32 along = (atPlace - atEye) / (preset.FogHeightFalloff * (eye - place));
            return std::min(1.0f - std::exp(-preset.FogDensity * along * distance), preset.FogMaxOpacity);
        };
        // From 5 km up onto the valley floor: the owner chose at most 8 %.
        EXPECT_LT(share(weather.m_PresetClear, 5'000.0f, 100.0f, 8'000.0f), 0.08f) << "the haze hides the valley from high above";
        // Along the valley and out of it, one ridge stands paler behind another.
        const f32 at3km = share(weather.m_PresetClear, 1'000.0f, 700.0f, 3'000.0f);
        const f32 at10km = share(weather.m_PresetClear, 1'000.0f, 700.0f, 10'000.0f);
        EXPECT_GT(at10km, 2.0f * at3km);
        EXPECT_GT(share(weather.m_PresetClear, 150.0f, 600.0f, 5'000.0f), 0.10f);

        // The other side of the valley, 6 km away: under cloud nearly as on a clear day, and seen in rain and snowfall.
        const f32 underCloud = share(weather.m_PresetOvercast, 1'000.0f, 700.0f, 6'000.0f);
        EXPECT_GT(underCloud, share(weather.m_PresetClear, 1'000.0f, 700.0f, 6'000.0f));
        EXPECT_LT(underCloud, 0.20f);
        const f32 inRain = share(weather.m_PresetRain, 1'000.0f, 700.0f, 6'000.0f);
        EXPECT_GT(inRain, underCloud);
        EXPECT_GT(share(weather.m_PresetSnow, 1'000.0f, 700.0f, 6'000.0f), inRain) << "snowfall hides more than rain";
        EXPECT_LT(share(weather.m_PresetSnow, 1'000.0f, 700.0f, 6'000.0f), 0.50f) << "snowfall hides the other side of the valley";

        // What it adds to a black mountain 6 km away. Its colour is the computed sky's behind the mountain, not
        // the preset's (#2190): here for a winter noon at 1,600 m, with the scene's own sun and air, by the angle
        // to the sun. Each colour is covered by its own share, as fogColourTransmittance has it.
        auto suns = loaded->GetAllEntitiesWith<TimeOfDayComponent, ProceduralSkyComponent>();
        ASSERT_NE(suns.begin(), suns.end());
        const auto& day = suns.get<TimeOfDayComponent>(*suns.begin());
        const auto& sky = suns.get<ProceduralSkyComponent>(*suns.begin());
        using Haze = std::array<glm::vec3, AtmosphereSky::kFogLightSteps>;
        const auto added = [&](const WeatherPreset& preset)
        {
            const f32 sunHeight = glm::radians(31.0f);
            AtmosphereSkyParameters now;
            now.SunDirection = { std::cos(sunHeight), std::sin(sunHeight), 0.0f };
            now.Air = { ClearAir::HazeFromTurbidity(sky.m_Turbidity) * preset.Haze, 1.6f, sky.m_GroundBrightness };
            now.SunStrength = TimeOfDaySystem::SunStrength(day.m_SunIntensityMax, sunHeight);
            now.CloudCover = preset.SunDimming;
            now.CloudWetness = preset.CloudWetness;
            Haze haze = AtmosphereSky::FogLight(AtmosphereSky::ComputeUBO(now, 64u));
            const glm::vec3 air(loaded->GetFogSettings().PackAirParams(WeatherSystem::CleanAirLeft(weather.m_PresetClear, preset.FogDensity)));
            const f32 kept = 1.0f - share(preset, 1'000.0f, 700.0f, 6'000.0f);
            for (glm::vec3& light : haze)
                light *= glm::vec3(1.0f) - glm::max(glm::pow(glm::vec3(kept), air), glm::vec3(1.0f - preset.FogMaxOpacity));
            return haze;
        };
        const auto furthest = [](const Haze& a, const Haze& b)
        {
            f32 most = 0.0f;
            for (sizet i = 0; i < a.size(); ++i)
                most = std::max(most, glm::distance(a[i], b[i]));
            return most;
        };
        for (const glm::vec3& light : added(weather.m_PresetClear))
            EXPECT_GT(light.b, 0.03f) << "a clear day's mountains are not black";
        // Blue haze is a clear day's (owner, 2026-12-25). What comes through cloud is close to white, and most of
        // what bad weather adds is water, so its haze has far less blue over red: by the angle where a clear day is
        // bluest, away from the sun.
        const auto blueness = [&added](const WeatherPreset& preset)
        {
            const glm::vec3 aside = added(preset)[AtmosphereSky::kFogLightSteps - 4];
            return aside.b / aside.r;
        };
        const f32 clearBlue = blueness(weather.m_PresetClear);
        const f32 cloudBlue = blueness(weather.m_PresetOvercast);
        const f32 rainBlue = blueness(weather.m_PresetRain);
        const f32 snowBlue = blueness(weather.m_PresetSnow);
        std::cout << std::format("[KestrelWeather] haze, blue over red: clear {:.2f}, cloud {:.2f}, rain {:.2f}, snowfall {:.2f}\n", clearBlue, cloudBlue, rainBlue, snowBlue);
        EXPECT_LT(cloudBlue, 0.5f * clearBlue);
        EXPECT_LT(rainBlue, cloudBlue);
        EXPECT_LT(snowBlue, 1.5f);
        const int frames = static_cast<int>(std::lround(weather.m_TransitionDuration * 60.0f));
        ASSERT_GT(frames, 60);
        for (const auto& [from, to] : { std::pair{ &weather.m_PresetClear, &weather.m_PresetOvercast }, std::pair{ &weather.m_PresetOvercast, &weather.m_PresetClear } })
        {
            Haze shown = added(*from);
            for (int frame = 1; frame <= frames; ++frame)
            {
                const f32 t = WeatherSystem::EaseSmoothstep(static_cast<f32>(frame) / static_cast<f32>(frames));
                const Haze next = added(WeatherSystem::BlendPresets(*from, *to, t));
                EXPECT_LT(furthest(shown, next), 0.01f) << "frame " << frame;
                shown = next;
            }
            EXPECT_LT(furthest(shown, added(*to)), 1e-4f);
        }
    }
} // namespace Kestrel::Tests
