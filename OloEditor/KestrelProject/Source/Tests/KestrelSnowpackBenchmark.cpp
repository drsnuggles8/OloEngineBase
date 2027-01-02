// OLO_TEST_LAYER: Functional
#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Simulation/KestrelRngDomains.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Snow/KestrelSnowpack.h"
#include "Kestrel/Snow/KestrelSnowpackComponent.h"
#include "Kestrel/Weather/KestrelGeoReference.h"
#include "Kestrel/Weather/KestrelMicroclimate.h"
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

        enum Trial : sizet
        {
            Previous,
            South,
            North,
            Windward,
            Lee,
            NoAirMelt,
            NoSunMelt,
            PrecipitationOnly,
            DensityOnly,
            Combined,
            TrialCount
        };

        // EXP-06 sensitivity controls, not reconstructions of the individual
        // station slopes. Identical storms drive every arm. Hold the solar
        // input level in the wind pair and the wind still in the aspect pair.
        struct StationTrials
        {
            std::array<Snowpack::Column, TrialCount> Columns{};
            std::array<f64, TrialCount> Depths{};

            void Step(const Climate::Day& day, const Climate::HourFrame& frame, const Climate::RegionalNormals& normals,
                      const CalendarDate& date, f32 altitude)
            {
                const auto sample = [&](const Climate::Microclimate& site)
                { return Climate::SampleHour(day, frame, normals, date.Month - 1, altitude, site, {}); };
                const auto flat = sample({});
                const auto high = Climate::SampleHour(day, frame, Weather::PrepareSiteDay(day, normals, date.Month - 1, altitude, {}, {}));
                auto prior = Snow::kAlpine;
                prior.WetDensity = 370;
                const auto normal = Snow::ForcingOf(flat, altitude);
                const auto scaled = Snow::ForcingOf(high, altitude);
                for (sizet trial = 0; trial < TrialCount; ++trial)
                {
                    auto& column = Columns[trial];
                    auto inputs = (trial == Combined || trial == PrecipitationOnly) ? scaled : normal;
                    auto model = (trial == DensityOnly || trial == Combined) ? Snow::kAlpine : prior;
                    if (trial == South || trial == North)
                        inputs = Snow::ForcingOf(sample({ { 0.0f, trial == South ? 0.5f : -0.5f } }), altitude);
                    if (trial == NoAirMelt)
                        inputs.Air = std::min(inputs.Air, 0);
                    if (trial == NoSunMelt)
                        inputs.Insolation = 0;
                    const i32 water = column.Mass() + inputs.Snow + inputs.Rain;
                    const i32 runoff = Snowpack::AdvanceHour(column, inputs, model);
                    if (column.Mass() + runoff != water)
                        ADD_FAILURE() << "Water balance at " << altitude << " m, trial " << trial;
                }
                // Compare a persistent cross-ridge flow using the station's
                // generated speed and the climate model's full ridge exposure.
                const auto wind = Climate::SampleLocal(day, normals, altitude, { .RidgeExposure = 1.0f });
                const auto speed = static_cast<i32>(std::lround(10.0f * wind.WindMetresPerSecond));
                auto& donor = Columns[Windward];
                const i32 moved = Snowpack::Driftable(donor, speed, prior);
                donor.Fresh -= moved;
                Snowpack::Deposit(Columns[Lee], moved, 0, 180);
                if (date.Month == 2 && frame.HourOfDay == 6)
                    for (sizet trial = 0; trial < TrialCount; ++trial)
                        Depths[trial] += Columns[trial].DepthMm() / 280.0;
            }
        };

        std::array<StationTrials, 3> Winter(const Climate::RegionalNormals& normals, u64 seed)
        {
            auto rng = Simulation::SeedDomain(seed, RngDomain::Weather);
            Climate::Day previous;
            std::array<StationTrials, 3> sites{};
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
                        sites[i].Step(previous, frame, normals, date, static_cast<f32>(kStations[i].Elevation));
                }
            }
            return sites;
        }

        // Twelve synthetic tracks across the real mountain. Each of the 384
        // operational tiles has a travelled and an untouched control point.
        constexpr i32 kSide = Snowpack::Grid::kSide;
        constexpr i32 kAcross = Snow::kTiles;
        constexpr i32 kExtent = Snow::kResolution;
        constexpr i32 kTrackTiles = 12 * 32;

        template<typename Visit>
        void Tracks(Visit visit)
        {
            for (i32 x = 2; x < 38; x += 3)
                for (i32 z = 4; z < 36; ++z)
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
            for (i32 i = 0; i < kTrackTiles; ++i)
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
        const auto example = Winter(*normals, 42);
        std::array<std::array<std::array<f64, 30>, TrialCount>, 3> samples{};
        for (u32 seed = 0; seed < 30; ++seed)
        {
            const auto winter = Winter(*normals, 1735 + seed);
            if (seed == 2)
                std::printf("Snow dry winter 1737: %.2f / %.2f / %.2f cm\n",
                            winter[0].Depths[Combined], winter[1].Depths[Combined], winter[2].Depths[Combined]);
            for (sizet i = 0; i < kStations.size(); ++i)
                for (sizet trial = 0; trial < TrialCount; ++trial)
                    samples[i][trial][seed] = winter[i].Depths[trial];
        }
        for (sizet i = 0; i < kStations.size(); ++i)
        {
            const auto& station = kStations[i];
            std::array<f64, TrialCount> medians{};
            for (sizet trial = 0; trial < TrialCount; ++trial)
            {
                auto& series = samples[i][trial];
                std::sort(series.begin(), series.end());
                medians[trial] = (series[14] + series[15]) / 2.0;
            }
            const auto& series = samples[i][Combined];
            const f64 cm = example[i].Depths[Combined];
            std::printf("Snow %d m, Feb mean cm: seed 42 %.2f, 30 seeds %.2f / %.2f / %.2f, observed %.1f..%.1f\n",
                        station.Elevation, cm, series.front(), medians[Combined], series.back(), station.LowCm, station.HighCm);
            std::printf("Snow %d m medians: base %.2f S %.2f N %.2f windward %.2f lee %.2f no warm air %.2f no sun %.2f precip %.2f density %.2f combined %.2f\n",
                        station.Elevation, medians[Previous], medians[South], medians[North], medians[Windward], medians[Lee],
                        medians[NoAirMelt], medians[NoSunMelt], medians[PrecipitationOnly], medians[DensityOnly], medians[Combined]);
            // The climate's winters differ more than the thirty observed ones, so one of them proves nothing.
            const auto within = std::ranges::count_if(series, [&](f64 depth)
                                                      { return depth >= station.LowCm && depth <= station.HighCm; });
            std::printf("Snow %d m: %td of 30 seeds inside the observed range\n", station.Elevation, within);
            EXPECT_GE(within, 18);
            EXPECT_GE(medians[Combined], station.LowCm);
            EXPECT_LE(medians[Combined], station.HighCm);
            EXPECT_GT(medians[Combined], medians[Previous]);
            EXPECT_GT(medians[North], medians[South]);
            EXPECT_GT(medians[Lee], medians[Windward]);
            EXPECT_GT(medians[NoAirMelt], medians[Previous]);
            EXPECT_GT(medians[NoSunMelt], medians[Previous]);
            if (station.Elevation > normals->Summit.AltitudeMetres)
                EXPECT_GT(medians[PrecipitationOnly], medians[Previous]);
            else
                EXPECT_DOUBLE_EQ(medians[PrecipitationOnly], medians[Previous]);
        }
        EXPECT_LT(example[0].Depths[Combined], example[1].Depths[Combined]);
        EXPECT_LT(example[1].Depths[Combined], example[2].Depths[Combined]);
    }

    TEST_F(KestrelSnowEvidence, CompareLayoutsOnSliceValley)
    {
        if (!Env::Get("OLO_KESTREL_SNOW_COST"))
            GTEST_SKIP() << "Set OLO_KESTREL_SNOW_COST=1 on a quiet Release host";
        ASSERT_TRUE(SceneSerializer(m_Scene).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
        m_Scene->PinGameContent();
        m_Scene->PrepareNewGameWorld(BareJanuary());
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
            forcing.DayStart = d * kSecondsPerDay;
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
            const auto peak = std::max_element(times.begin(), times.end());
            const auto slow = std::count_if(times.begin(), times.end(), [](f64 us)
                                            { return us >= 2000.0; });
            std::printf("Snow %s cold %.1f us, peak at hour %td, %td ticks at or above 2 ms\n",
                        result.Name, times.front(), peak - times.begin(), slow);
            std::sort(times.begin(), times.end());
            constexpr f64 samples = days * kExtent * kExtent;
            std::printf("Snow %s: %d cells, %zu h, median %.1f p95 %.1f max %.1f us, MAE %.2f mm, quality %.2f%%, open %d groom %d of %d\n",
                        result.Name, result.Mountain.Grid.Size(), times.size(), times[times.size() / 2], times[times.size() * 95 / 100],
                        times.back(), result.DepthError / samples, result.QualityErrors * 100.0 / samples, result.OpenErrors, result.GroomErrors,
                        days * 2 * kTrackTiles);
        }
        const auto& hybrid = layouts[2];
        EXPECT_EQ(hybrid.Mountain.Grid.Size(), layouts[1].Mountain.Grid.Size());
        EXPECT_LT(hybrid.OpenErrors + hybrid.GroomErrors, layouts[0].OpenErrors + layouts[0].GroomErrors);
        // The entire fine reference is reachable if traffic spreads to
        // every tile. Include daily preparation, allocations and all hours.
        for (const auto* result : { &layouts[2], &layouts[3] })
            EXPECT_LT(result->Micros.back(), 2000.0) << result->Name;
    }
} // namespace Kestrel::Tests
