// OLO_TEST_LAYER: Functional
#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Simulation/KestrelRngDomains.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Snow/KestrelSnowpack.h"
#include "Kestrel/Snow/KestrelSnowpackComponent.h"
#include "Kestrel/Weather/KestrelGeoReference.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Scene/SceneSerializer.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <utility>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    namespace
    {
        // GeoSphere Austria, CC BY 4.0, klima-v2-1d, sh_manu. February
        // means from years with at least 25 observations (1961–1990).
        // Reproduction and station caveats in the snowpack contract.
        struct Station
        {
            i32 Elevation;
            f64 LowCm;
            f64 HighCm;
        };
        constexpr std::array kStations{ Station{ 1480, 22.1, 107.4 }, Station{ 1964, 63.1, 269.1 }, Station{ 2317, 95.9, 510.0 } };

        std::array<f64, 3> Winter(const Climate::RegionalNormals& normals, u64 seed)
        {
            auto rng = Simulation::SeedDomain(seed, RngDomain::Weather);
            Climate::Day previous;
            std::array<Snowpack::Column, 3> columns{};
            std::array<f64, 3> totals{};
            constexpr CalendarConfig start{ 1950, Weather::kClimateYearStartMonth, 1 };
            for (u32 day = 0; day < 304; ++day)
            {
                const auto date = Calendar::DateOf(day * kSecondsPerDay, start);
                previous = Climate::GenerateDay(normals, date.Month - 1, Calendar::DaysInMonth(date.Year, date.Month),
                                                day == 0 ? nullptr : &previous, date.Day > 1, day == 0, Weather::DrawDay(rng));
                for (u32 hour = 0; hour < 24; ++hour)
                {
                    const auto frame = Climate::PrepareHour(hour, { .DayOfYear = static_cast<i32>(date.DayOfYear),
                                                                    .LatitudeDegrees = 47.36f,
                                                                    .NorthOffsetDegrees = 180.0f,
                                                                    .MirrorAzimuth = true });
                    for (sizet i = 0; i < kStations.size(); ++i)
                    {
                        const auto weather = Climate::SampleHour(previous, frame, normals, date.Month - 1,
                                                                 static_cast<f32>(kStations[i].Elevation), {}, {});
                        const auto input = Snow::ForcingOf(weather, static_cast<f32>(kStations[i].Elevation));
                        auto& column = columns[i];
                        const i32 water = column.Mass() + input.Snow + input.Rain;
                        const i32 runoff = Snowpack::AdvanceHour(column, input, Snow::kAlpine);
                        EXPECT_EQ(column.Mass() + runoff, water);
                        if (date.Month == 2 && hour == 6)
                            totals[i] += column.DepthMm() / 280.0;
                    }
                }
            }
            return totals;
        }

        // Six synthetic tracks across the real mountain. Each of the 384
        // operational tiles has a travelled and an untouched control point.
        constexpr i32 kSide = Snowpack::Grid::kSide;
        constexpr i32 kAcross = Snow::kTiles;
        constexpr i32 kExtent = Snow::kResolution;

        template<typename Visit>
        void Tracks(Visit visit)
        {
            for (i32 x = 6; x < kAcross; x += 10)
                for (i32 z = 0; z < kAcross; ++z)
                    visit(x * kSide + 1, z * kSide + 1);
        }

        struct Result
        {
            const char* Name;
            Snow::Field Mountain{};
            std::vector<f64> Micros{};
            i64 DepthError = 0;
            i32 QualityErrors = 0;
            i32 OpenErrors = 0;
            i32 GroomErrors = 0;
        };

        // EXP-06 decision probes, not the resort's opening or grooming policy.
        struct Reading
        {
            i32 Depth;
            Snow::Quality Quality;
            bool Open;
            bool Groom;
        };

        Reading Read(const Snow::Field& field, i32 x, i32 z)
        {
            const auto i = field.Grid.Index(x, z);
            const auto& snow = field.Grid[i].Snow;
            const auto quality = Snow::Classify(snow, field.Wear[i]);
            const auto depth = snow.DepthMm();
            return { depth, quality, depth >= 200 && quality != Snow::Quality::Ice,
                     depth >= 150 && (quality == Snow::Quality::Crud || quality == Snow::Quality::Slush) };
        }

        void Score(Result& result, const Snow::Field& reference)
        {
            for (i32 z = 0; z < kExtent; ++z)
                for (i32 x = 0; x < kExtent; ++x)
                {
                    const auto sample = Read(result.Mountain, x, z);
                    const auto fine = Read(reference, x, z);
                    result.DepthError += std::abs(sample.Depth - fine.Depth);
                    result.QualityErrors += sample.Quality != fine.Quality;
                }

            Tracks([&](i32 x, i32 z)
                   {
                       for (const i32 lane : { x, x + 2 })
                       {
                           const auto sample = Read(result.Mountain, lane, z);
                           const auto fine = Read(reference, lane, z);
                           result.OpenErrors += sample.Open != fine.Open;
                           result.GroomErrors += sample.Groom != fine.Groom;
                       } });
        }

        void PrepareLayouts(std::array<Result, 4>& layouts, const Weather::MicroclimateGrid& terrain)
        {
            // Fixed budget, two choices: most relief first, or operations first.
            std::vector<std::pair<i32, i32>> relief;
            for (i32 tile = 0; tile < kAcross * kAcross; ++tile)
            {
                const glm::vec2 uv = (glm::vec2{ tile % kAcross, tile / kAcross } + 0.5f) / static_cast<f32>(kAcross);
                const auto slope = Weather::SampleTerrainUV(terrain, uv).Local.Downslope;
                relief.emplace_back(-static_cast<i32>(std::lround(10000.0f * glm::dot(slope, slope))), tile);
                layouts[3].Mountain.Refine(tile);
            }
            std::sort(relief.begin(), relief.end());
            for (i32 i = 0; i < Snow::kOperationalTiles; ++i)
                layouts[1].Mountain.Refine(relief[i].second);
            // Hybrid starts coarse and discovers tracks through RecordTraffic.
        }
    } // namespace

    using KestrelSnowEvidence = KestrelSceneTest;

    TEST_F(KestrelSnowEvidence, SeededFebruaryBaseDepthAtThreeElevations)
    {
        const auto content = Content::ForScene(*m_Scene);
        ASSERT_TRUE(content);
        const auto normals = Weather::ReadSliceNormals(*content);
        ASSERT_TRUE(normals);
        const auto cm = Winter(*normals, 42);
        std::array<std::array<f64, 30>, 3> samples{};
        for (u32 seed = 0; seed < 30; ++seed)
        {
            const auto winter = Winter(*normals, 1735 + seed);
            if (seed == 2)
                std::printf("Snow dry winter 1737: %.2f / %.2f / %.2f cm\n", winter[0], winter[1], winter[2]);
            for (sizet i = 0; i < kStations.size(); ++i)
                samples[i][seed] = winter[i];
        }
        for (sizet i = 0; i < kStations.size(); ++i)
        {
            auto& series = samples[i];
            std::sort(series.begin(), series.end());
            const auto& station = kStations[i];
            const f64 median = (series[14] + series[15]) / 2.0;
            std::printf("Snow %d m, Feb mean cm: seed 42 %.2f, 30 seeds %.2f / %.2f / %.2f, observed %.1f..%.1f\n",
                        station.Elevation, cm[i], series.front(), median, series.back(), station.LowCm, station.HighCm);
            EXPECT_GE(cm[i], station.LowCm);
            EXPECT_LE(cm[i], station.HighCm);
            EXPECT_GE(median, station.LowCm);
            EXPECT_LE(median, station.HighCm);
        }
        EXPECT_LT(cm[0], cm[1]);
        EXPECT_LT(cm[1], cm[2]);
    }

    TEST_F(KestrelSnowEvidence, CompareLayoutsOnSliceValley)
    {
        if (!Env::Get("OLO_KESTREL_SNOW_COST"))
            GTEST_SKIP() << "Set OLO_KESTREL_SNOW_COST=1 on a quiet Release host";
        ASSERT_TRUE(SceneSerializer(m_Scene).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
        m_Scene->PinGameContent();
        RunFrames(1, 0.0f);
        const auto geo = GeoReference::Find(*m_Scene);
        const auto* weather = Weather::Find(*m_Scene);
        ASSERT_TRUE(geo && weather && weather->Microclimate && weather->Normals);
        std::array<Result, 4> layouts{ Result{ "Uniform" }, Result{ "Adaptive" }, Result{ "Hybrid" }, Result{ "Fine" } };
        PrepareLayouts(layouts, *weather->Microclimate);
        ASSERT_EQ(layouts[0].Mountain.Grid.Size(), layouts[2].Mountain.Grid.Size());
        ASSERT_EQ(layouts[3].Mountain.Grid.Size(), kExtent * kExtent);
        // Same initial base and weather for every layout. Include both wet
        // and dry hours, wind, split-boundary traffic and nocturnal freezing.
        for (auto& result : layouts)
            for (auto& cell : result.Mountain.Grid.Cells())
                cell.Snow = { .Fresh = 20'000, .Old = 60'000, .OldDensity = 320 };
        constexpr i32 days = 21;
        auto rng = Simulation::SeedDomain(1737, RngDomain::Weather);
        KestrelWeatherComponent forcing = *weather;
        for (i32 d = 0; d < days; ++d)
        {
            const auto date = Calendar::DateOf(d * kSecondsPerDay, CalendarConfig{ 1950, 3, 1 });
            forcing.Today = Climate::GenerateDay(*weather->Normals, 2, 31, d ? &forcing.Today : nullptr, d != 0, d == 0, Weather::DrawDay(rng));
            for (u32 hour = 0; hour < 24; ++hour)
            {
                for (auto& result : layouts)
                {
                    auto& field = result.Mountain;
                    const auto begin = std::chrono::steady_clock::now();
                    Snow::Step(field, forcing, *geo, date, hour);
                    if (hour >= 9 && hour < 16)
                        Tracks([&](i32 x, i32 z)
                               {
                                   const Snow::Traffic passes{ x, z, 15, 25, 1 };
                                   if (&result == &layouts[2])
                                       Snow::RecordTraffic(field, passes);
                                   else
                                       Snow::ApplyTraffic(field, passes); });
                    const auto end = std::chrono::steady_clock::now();
                    result.Micros.push_back(std::chrono::duration<f64, std::micro>(end - begin).count());
                }
            }
            for (auto& result : layouts)
                Score(result, layouts.back().Mountain);
        }
        for (auto& result : layouts)
        {
            auto& times = result.Micros;
            std::sort(times.begin(), times.end());
            constexpr f64 samples = days * kExtent * kExtent;
            std::printf("Snow %s: %d cells, %zu h, median %.1f p95 %.1f max %.1f us, MAE %.2f mm, quality %.2f%%, open %d groom %d of %d\n",
                        result.Name, result.Mountain.Grid.Size(), times.size(), times[times.size() / 2], times[times.size() * 95 / 100],
                        times.back(), result.DepthError / samples, result.QualityErrors * 100.0 / samples, result.OpenErrors, result.GroomErrors,
                        days * 2 * Snow::kOperationalTiles);
        }
        const auto& hybrid = layouts[2];
        EXPECT_EQ(hybrid.Mountain.Grid.Size(), layouts[1].Mountain.Grid.Size());
        EXPECT_LT(hybrid.OpenErrors + hybrid.GroomErrors, layouts[0].OpenErrors + layouts[0].GroomErrors);
        EXPECT_LT(hybrid.Micros[hybrid.Micros.size() * 95 / 100], 2000.0);
    }
} // namespace Kestrel::Tests
