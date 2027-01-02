// OLO_TEST_LAYER: Functional
#include "OloEnginePCH.h"

// The measured winters of the start valley (#2184): the reader of SliceValleyHistory.bin, the
// weather source that uses it, and the simulated snow depth against the measured one.
// OloEditor/KestrelProject/docs/validation/weather-history.md holds the source, the gaps and the numbers.

#include "KestrelTestSupport.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Simulation/KestrelRngDomains.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Snow/KestrelSnowpack.h"
#include "Kestrel/Time/KestrelCalendar.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherHistory.h"
#include "Kestrel/Weather/KestrelWeatherSource.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Core/Hash.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    namespace
    {
        using Weather::HistoryStation;

        constexpr CalendarConfig kRecordStart{ 1950, 1, 1 };
        constexpr u32 kRecordDays = 27759; // 1950-01-01 to 2025-12-31
        constexpr std::array kStations{ HistoryStation::Valley, HistoryStation::Summit };

        CalendarDate RecordDate(u32 day)
        {
            return Calendar::DateOf(day * kSecondsPerDay, kRecordStart);
        }

        CalendarDate DateFrom(i32 year, u32 month, u32 day)
        {
            return RecordDate(static_cast<u32>(Calendar::SecondsOf(year, month, day, 0, kRecordStart) / kSecondsPerDay));
        }

        std::vector<u8> HistoryBytes()
        {
            std::ifstream file(ProjectDirectory() / "Assets/Content/SliceValleyHistory.bin", std::ios::binary);
            return { std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>() };
        }

        // Writes the checksum that belongs to the edited bytes.
        void Reseal(std::vector<u8>& bytes)
        {
            const u32 checksum = Hash::CRC32(bytes.data(), bytes.size() - 4);
            for (u32 i = 0; i < 4; ++i)
                bytes[bytes.size() - 4 + i] = static_cast<u8>(checksum >> (8 * i));
        }

        // The valley's temperatures follow the 24-byte file header and the 8-byte station header.
        void SetValleyTemperature(std::vector<u8>& bytes, u32 day, i16 tenths)
        {
            const auto raw = static_cast<u16>(tenths);
            bytes[32 + 2 * day] = static_cast<u8>(raw);
            bytes[33 + 2 * day] = static_cast<u8>(raw >> 8);
            Reseal(bytes);
        }

        void ExpectSame(const Climate::Conditions& a, const Climate::Conditions& b)
        {
            EXPECT_FLOAT_EQ(a.TemperatureC, b.TemperatureC);
            EXPECT_FLOAT_EQ(a.PrecipitationMm, b.PrecipitationMm);
            EXPECT_FLOAT_EQ(a.WindMetresPerSecond, b.WindMetresPerSecond);
            EXPECT_FLOAT_EQ(a.GustMetresPerSecond, b.GustMetresPerSecond);
            EXPECT_FLOAT_EQ(a.RelativeHumidity, b.RelativeHumidity);
            EXPECT_FLOAT_EQ(a.CloudFraction, b.CloudFraction);
            EXPECT_EQ(a.WindDirection, b.WindDirection);
        }

        // Opens one day after another from one source, as a world does.
        struct WeatherRun
        {
            const Weather::DaySource& Source;
            const Climate::RegionalNormals& Normals;
            KestrelRng Rng;
            std::optional<Climate::Day> Previous{};

            Weather::OpenedDay Open(const CalendarDate& date)
            {
                const auto rolls = Weather::DrawDay(Rng);
                auto opened = Source.OpenDay({ Normals, date, Previous ? &*Previous : nullptr, rolls });
                Previous = opened.Weather;
                return opened;
            }
        };
    } // namespace

    class KestrelWeatherHistory : public KestrelSceneTest
    {
      protected:
        void SetUp() override
        {
            KestrelSceneTest::SetUp();
            const auto content = Content::ForScene(*m_Scene);
            ASSERT_TRUE(content);
            m_Normals = Weather::ReadSliceNormals(*content);
            ASSERT_TRUE(m_Normals);
            std::string reason;
            m_History = Weather::WeatherHistory::Load(ProjectDirectory() / "Assets/Content/SliceValleyHistory.bin", reason);
            ASSERT_TRUE(m_History) << reason;
        }

        [[nodiscard]] WeatherRun Start(const Weather::DaySource& source, u64 seed) const
        {
            return { source, *m_Normals, Simulation::SeedDomain(seed, RngDomain::Weather) };
        }

        std::optional<Climate::RegionalNormals> m_Normals;
        std::optional<Weather::WeatherHistory> m_History;
    };

    TEST_F(KestrelWeatherHistory, TheReaderReturnsTheStationReadings)
    {
        EXPECT_EQ(m_History->Days(), kRecordDays);
        // The record belongs to the two stations the climate was fitted to.
        EXPECT_FLOAT_EQ(m_History->AltitudeMetres(HistoryStation::Valley), m_Normals->Valley.AltitudeMetres);
        EXPECT_FLOAT_EQ(m_History->AltitudeMetres(HistoryStation::Summit), m_Normals->Summit.AltitudeMetres);

        // The archive's own values, 20 January 1951: the storm of that winter's avalanches.
        const auto storm = DateFrom(1951, 1, 20);
        const auto day = m_History->MeasuredOn(storm);
        EXPECT_FLOAT_EQ(day.Station.TemperatureC.value_or(99.0f), -0.1f);
        EXPECT_FLOAT_EQ(day.Station.PrecipitationMm.value_or(-1.0f), 65.9f);
        EXPECT_FLOAT_EQ(day.Station.WindMetresPerSecond.value_or(-1.0f), 1.0f);
        EXPECT_FLOAT_EQ(day.Station.RelativeHumidity.value_or(-1.0f), 0.97f);
        EXPECT_FLOAT_EQ(day.Station.CloudFraction.value_or(-1.0f), 1.0f);
        EXPECT_FALSE(day.Station.GustMetresPerSecond);
        EXPECT_FLOAT_EQ(day.Summit.TemperatureC.value_or(99.0f), -6.9f);
        EXPECT_FLOAT_EQ(day.Summit.PrecipitationMm.value_or(-1.0f), 43.1f);
        EXPECT_EQ(day.WindDirection.value_or(9), 2); // a west wind travels east
        EXPECT_FLOAT_EQ(m_History->SnowDepthCm(HistoryStation::Valley, storm).value_or(-1.0f), 80.0f);
        EXPECT_FLOAT_EQ(m_History->SnowDepthCm(HistoryStation::Summit, storm).value_or(-1.0f), 260.0f);

        // "No precipitation" is a measurement. A day nobody measured is not.
        EXPECT_FLOAT_EQ(m_History->MeasuredOn(DateFrom(1950, 1, 1)).Station.PrecipitationMm.value_or(-1.0f), 0.0f);
        const auto gap = m_History->MeasuredOn(DateFrom(1984, 2, 29));
        EXPECT_FALSE(gap.Station.TemperatureC || gap.Station.PrecipitationMm || gap.Station.WindMetresPerSecond);
        EXPECT_FLOAT_EQ(gap.Summit.TemperatureC.value_or(99.0f), -3.9f);
        EXPECT_FLOAT_EQ(m_History->MeasuredOn(DateFrom(1999, 2, 22)).Summit.GustMetresPerSecond.value_or(-1.0f), 33.3f);

        // The last day is in the record and the next one is not.
        EXPECT_FLOAT_EQ(m_History->MeasuredOn(DateFrom(2025, 12, 31)).Station.TemperatureC.value_or(99.0f), -6.1f);
        for (const auto& outside : { DateFrom(2026, 1, 1), CalendarDate{ 1949, 12, 31, 365, 0 } })
        {
            const auto nothing = m_History->MeasuredOn(outside);
            EXPECT_FALSE(nothing.Station.TemperatureC || nothing.Summit.TemperatureC || nothing.WindDirection);
            EXPECT_FALSE(m_History->SnowDepthCm(HistoryStation::Valley, outside));
        }
    }

    TEST_F(KestrelWeatherHistory, ADamagedOrForeignFileIsRefusedWithAReason)
    {
        const auto good = HistoryBytes();
        ASSERT_GT(good.size(), 1000u);
        const auto refusal = [](const std::vector<u8>& bytes)
        {
            std::string reason;
            EXPECT_FALSE(Weather::WeatherHistory::Parse(bytes, reason));
            return reason;
        };
        std::string reason;
        ASSERT_TRUE(Weather::WeatherHistory::Parse(good, reason)) << reason;

        EXPECT_NE(refusal({}).find("not a weather history"), std::string::npos);
        auto bytes = good;
        bytes[0] = 'X';
        EXPECT_NE(refusal(bytes).find("not a weather history"), std::string::npos);
        bytes = good;
        bytes[8] = 2;
        Reseal(bytes);
        const auto wrongVersion = refusal(bytes);
        EXPECT_NE(wrongVersion.find("version 2"), std::string::npos);
        EXPECT_NE(wrongVersion.find("Regenerate it with tools/kestrel-climate/build_history.py"), std::string::npos);
        bytes = good;
        bytes.pop_back();
        EXPECT_NE(refusal(bytes).find("size"), std::string::npos);
        bytes = good;
        bytes[good.size() / 2] ^= 1;
        EXPECT_NE(refusal(bytes).find("checksum"), std::string::npos);
        bytes = good;
        SetValleyTemperature(bytes, 100, 999);
        EXPECT_NE(refusal(bytes).find("999"), std::string::npos);

        EXPECT_FALSE(Weather::WeatherHistory::Load(ProjectDirectory() / "Assets/Content/NoSuchHistory.bin", reason));
        EXPECT_NE(reason.find("cannot be read"), std::string::npos);
    }

    TEST_F(KestrelWeatherHistory, EveryMeasuredValueReachesTheDayAndEveryGapIsFilledAndMarked)
    {
        const Weather::HistorySource source(*m_History);
        auto run = Start(source, 1735);
        std::array<u32, 6> valleyGaps{};
        std::array<u32, 6> summitGaps{};
        const auto check = [](const Climate::Conditions& day, const Climate::StationObservation& measured, std::array<u32, 6>& gaps)
        {
            const std::array values{
                std::pair{ day.TemperatureC, measured.TemperatureC },
                std::pair{ day.PrecipitationMm, measured.PrecipitationMm },
                std::pair{ day.WindMetresPerSecond, measured.WindMetresPerSecond },
                std::pair{ day.GustMetresPerSecond, measured.GustMetresPerSecond },
                std::pair{ day.RelativeHumidity, measured.RelativeHumidity },
                std::pair{ day.CloudFraction, measured.CloudFraction },
            };
            for (sizet field = 0; field < values.size(); ++field)
            {
                const auto& [value, reading] = values[field];
                gaps[field] += !reading;
                if (reading)
                {
                    EXPECT_FLOAT_EQ(value, *reading) << "field " << field;
                }
            }
        };
        for (u32 index = 0; index < kRecordDays; ++index)
        {
            const auto date = RecordDate(index);
            SCOPED_TRACE(index);
            const auto opened = run.Open(date);
            ASSERT_TRUE(Climate::IsValid(opened.Weather));
            check(opened.Weather.Station, opened.Measured.Station, valleyGaps);
            check(opened.Weather.Summit, opened.Measured.Summit, summitGaps);
        }
        // The same counts as tools/kestrel-climate/build_history.py finds in the raw responses.
        EXPECT_EQ(valleyGaps, (std::array<u32, 6>{ 204, 195, 453, 12860, 220, 858 }));
        EXPECT_EQ(summitGaps, (std::array<u32, 6>{ 972, 1156, 1269, 13059, 887, 15838 }));
    }

    TEST_F(KestrelWeatherHistory, ASeedChangesOnlyWhatNobodyMeasured)
    {
        const Weather::HistorySource source(*m_History);
        auto first = Start(source, 1735);
        auto again = Start(source, 1735);
        auto other = Start(source, 1736);
        u32 filledDifferently = 0;
        // Over the summit's gap from April 1982 to September 1983.
        const u32 begin = static_cast<u32>(Calendar::SecondsOf(1982, 1, 1, 0, kRecordStart) / kSecondsPerDay);
        for (u32 index = begin; index < begin + 730; ++index)
        {
            SCOPED_TRACE(index);
            const auto date = RecordDate(index);
            const auto a = first.Open(date);
            const auto b = again.Open(date);
            const auto c = other.Open(date);
            ExpectSame(a.Weather.Station, b.Weather.Station);
            ExpectSame(a.Weather.Summit, b.Weather.Summit);
            EXPECT_FLOAT_EQ(a.Weather.Station.TemperatureC, c.Weather.Station.TemperatureC);
            EXPECT_FLOAT_EQ(a.Weather.Station.PrecipitationMm, c.Weather.Station.PrecipitationMm);
            if (a.Measured.Summit.TemperatureC)
            {
                EXPECT_FLOAT_EQ(a.Weather.Summit.TemperatureC, c.Weather.Summit.TemperatureC);
            }
            else
            {
                filledDifferently += std::abs(a.Weather.Summit.TemperatureC - c.Weather.Summit.TemperatureC) > 0.01f;
            }
        }
        EXPECT_GT(filledDifferently, 500u);
    }

    TEST_F(KestrelWeatherHistory, TodayAndTheForecastDoNotKnowTomorrowsMeasurement)
    {
        const u32 tomorrow = static_cast<u32>(Calendar::SecondsOf(1963, 2, 2, 0, kRecordStart) / kSecondsPerDay);
        auto bytes = HistoryBytes();
        SetValleyTemperature(bytes, tomorrow, 150);
        std::string reason;
        auto changed = Weather::WeatherHistory::Parse(bytes, reason);
        ASSERT_TRUE(changed) << reason;
        const Weather::HistorySource recorded(*m_History);
        const Weather::HistorySource altered(std::move(*changed));
        auto a = Start(recorded, 1735);
        auto b = Start(altered, 1735);
        for (u32 index = tomorrow - 30; index < tomorrow; ++index)
        {
            SCOPED_TRACE(index);
            const auto date = RecordDate(index);
            const auto x = a.Open(date).Weather;
            const auto y = b.Open(date).Weather;
            ExpectSame(x.Station, y.Station);
            ExpectSame(x.Summit, y.Summit);
            // Nor does the day carry what kind of season it stands in.
            EXPECT_FLOAT_EQ(x.SeasonalTemperatureAnomaly, 0.0f);
            EXPECT_FLOAT_EQ(x.SeasonalPrecipitationAnomaly, 0.0f);
            const auto next = RecordDate(index + 1);
            const auto forecast = [&](const Climate::Day& day)
            {
                return Climate::ForecastNextDay(*m_Normals, next.Month - 1, Calendar::DaysInMonth(next.Year, next.Month), day,
                                                next.Day != 1, Weather::StartsClimateYear(next), Weather::kValleyFloorMetres);
            };
            EXPECT_FLOAT_EQ(forecast(x).WetProbability, forecast(y).WetProbability);
            EXPECT_FLOAT_EQ(forecast(x).LowTemperatureC, forecast(y).LowTemperatureC);
            EXPECT_FLOAT_EQ(forecast(x).HighTemperatureC, forecast(y).HighTemperatureC);
        }
        const auto date = RecordDate(tomorrow);
        EXPECT_LT(a.Open(date).Weather.Station.TemperatureC, 0.0f);
        EXPECT_FLOAT_EQ(b.Open(date).Weather.Station.TemperatureC, 15.0f);
    }

    TEST_F(KestrelWeatherHistory, OutsideTheRecordTheClimateSuppliesWholeDays)
    {
        const Weather::HistorySource source(*m_History);
        auto run = Start(source, 1735);
        u32 wet = 0;
        for (u32 index = kRecordDays; index < kRecordDays + 365; ++index)
        {
            const auto opened = run.Open(RecordDate(index));
            ASSERT_TRUE(Climate::IsValid(opened.Weather));
            EXPECT_FALSE(opened.Measured.Station.TemperatureC || opened.Measured.Summit.PrecipitationMm || opened.Measured.WindDirection);
            wet += opened.Weather.Station.PrecipitationMm > 0.0f;
        }
        // The valley's normals have 173 wet days a year.
        EXPECT_NEAR(wet, 173.0, 45.0);
    }

    namespace
    {
        // November to April. A winter counts when almost every day has a measured depth and
        // measured temperature and precipitation, so filled weather cannot decide its result.
        constexpr u32 kDepthDays = 165;
        constexpr u32 kWeatherDays = 172;
        constexpr f64 kSkiableCm = 30.0;

        struct Winter
        {
            i32 Year;
            f64 Measured = 0.0; // mean depth, cm
            f64 Simulated = 0.0;
            f64 DailyError = 0.0; // mean absolute difference of a day
            f64 MeasuredPeak = 0.0;
            f64 SimulatedPeak = 0.0;
            u32 MeasuredSkiable = 0;
            u32 SimulatedSkiable = 0;
        };

        struct Score
        {
            u32 Winters = 0;
            f64 Measured = 0.0;
            f64 Simulated = 0.0;
            f64 DailyError = 0.0;
            f64 WinterError = 0.0;
            f64 Correlation = 0.0; // of the winters' mean depths
            f64 MeasuredPeak = 0.0;
            f64 SimulatedPeak = 0.0;
            f64 MeasuredSkiable = 0.0;
            f64 SimulatedSkiable = 0.0;
        };

        using Depths = std::array<std::vector<f64>, 2>; // cm per day of the record, valley and summit

        struct SimulationOptions
        {
            bool CatchCorrection = true;
            f32 ValleyTemperatureShiftC = 0.0f;
        };

        // Level ground at the two station heights, no skiers and no drift: the snow column of
        // the game under the game's hourly weather. Read when the observer reads, after 06:00.
        Depths SimulateDepths(WeatherRun run, const Climate::RegionalNormals& normals, const SimulationOptions& options = {})
        {
            Depths depths;
            std::array<Snowpack::Column, 2> columns{};
            const std::array altitudes{ normals.Valley.AltitudeMetres, normals.Summit.AltitudeMetres };
            for (u32 index = 0; index < kRecordDays; ++index)
            {
                const auto date = RecordDate(index);
                auto day = run.Open(date).Weather;
                day.Station.TemperatureC += options.ValleyTemperatureShiftC;
                std::array<Climate::SiteDay, 2> sites;
                for (sizet station = 0; station < 2; ++station)
                    sites[station] = Weather::PrepareSiteDay(day, normals, date.Month - 1, altitudes[station], {}, {});
                for (u32 hour = 0; hour < 24; ++hour)
                {
                    const auto sky = Climate::PrepareHour(hour, { .DayOfYear = static_cast<i32>(std::min(date.DayOfYear, 365u)),
                                                                  .LatitudeDegrees = 47.36f,
                                                                  .NorthOffsetDegrees = 180.0f,
                                                                  .MirrorAzimuth = true });
                    for (sizet station = 0; station < 2; ++station)
                    {
                        const f32 forcingAltitude = options.CatchCorrection ? altitudes[station] : 0.0f;
                        (void)Snowpack::AdvanceHour(columns[station], Snow::ForcingOf(Climate::SampleHour(day, sky, sites[station]), forcingAltitude), Snow::kAlpine);
                        if (hour == 6)
                            depths[station].push_back(columns[station].DepthMm() / 10.0);
                    }
                }
            }
            return depths;
        }

        std::vector<Winter> Compare(const Weather::WeatherHistory& history, HistoryStation station, const std::vector<f64>& simulated)
        {
            std::vector<Winter> winters;
            for (i32 year = 1950; year < 2025; ++year)
            {
                Winter winter{ year };
                u32 depthDays = 0;
                u32 weatherDays = 0;
                const auto begin = static_cast<u32>(Calendar::SecondsOf(year, 11, 1, 0, kRecordStart) / kSecondsPerDay);
                const auto end = static_cast<u32>(Calendar::SecondsOf(year + 1, 5, 1, 0, kRecordStart) / kSecondsPerDay);
                for (u32 index = begin; index < end; ++index)
                {
                    const auto date = RecordDate(index);
                    const auto measured = history.MeasuredOn(date);
                    const auto& weather = station == HistoryStation::Valley ? measured.Station : measured.Summit;
                    weatherDays += weather.TemperatureC && weather.PrecipitationMm;
                    const auto depth = history.SnowDepthCm(station, date);
                    if (!depth)
                        continue;
                    ++depthDays;
                    winter.Measured += *depth;
                    winter.Simulated += simulated[index];
                    winter.DailyError += std::abs(simulated[index] - *depth);
                    winter.MeasuredPeak = std::max<f64>(winter.MeasuredPeak, *depth);
                    winter.SimulatedPeak = std::max(winter.SimulatedPeak, simulated[index]);
                    winter.MeasuredSkiable += *depth >= kSkiableCm;
                    winter.SimulatedSkiable += simulated[index] >= kSkiableCm;
                }
                if (depthDays < kDepthDays || weatherDays < kWeatherDays)
                    continue;
                winter.Measured /= depthDays;
                winter.Simulated /= depthDays;
                winter.DailyError /= depthDays;
                winters.push_back(winter);
            }
            return winters;
        }

        Score Summarize(const std::vector<Winter>& winters, i32 firstYear, i32 lastYear)
        {
            Score score;
            f64 measuredSquares = 0.0;
            f64 simulatedSquares = 0.0;
            f64 products = 0.0;
            for (const auto& winter : winters)
            {
                if (winter.Year < firstYear || winter.Year > lastYear)
                    continue;
                ++score.Winters;
                score.Measured += winter.Measured;
                score.Simulated += winter.Simulated;
                score.DailyError += winter.DailyError;
                score.WinterError += std::abs(winter.Simulated - winter.Measured);
                score.MeasuredPeak += winter.MeasuredPeak;
                score.SimulatedPeak += winter.SimulatedPeak;
                score.MeasuredSkiable += winter.MeasuredSkiable;
                score.SimulatedSkiable += winter.SimulatedSkiable;
                measuredSquares += winter.Measured * winter.Measured;
                simulatedSquares += winter.Simulated * winter.Simulated;
                products += winter.Measured * winter.Simulated;
            }
            if (score.Winters == 0)
                return score;
            const f64 count = score.Winters;
            for (auto* mean : { &score.Measured, &score.Simulated, &score.DailyError, &score.WinterError, &score.MeasuredPeak,
                                &score.SimulatedPeak, &score.MeasuredSkiable, &score.SimulatedSkiable })
                *mean /= count;
            const f64 spread = (measuredSquares / count - score.Measured * score.Measured) * (simulatedSquares / count - score.Simulated * score.Simulated);
            if (spread > 0.0)
                score.Correlation = (products / count - score.Measured * score.Simulated) / std::sqrt(spread);
            return score;
        }

        void Print(const char* title, const Score& score)
        {
            std::printf("Snow history %-28s %2u winters, cm: measured %.1f simulated %.1f (%+.0f%%), day error %.1f, winter error %.1f, r %.2f, "
                        "peak %.0f / %.0f, days with 30 cm %.0f / %.0f\n",
                        title, score.Winters, score.Measured, score.Simulated, 100.0 * (score.Simulated / score.Measured - 1.0),
                        score.DailyError, score.WinterError, score.Correlation, score.MeasuredPeak, score.SimulatedPeak,
                        score.MeasuredSkiable, score.SimulatedSkiable);
        }

        f64 Percentile(std::vector<f64> values, f64 fraction)
        {
            if (values.empty())
                return 0.0;
            std::ranges::sort(values);
            const f64 position = fraction * static_cast<f64>(values.size() - 1);
            const auto low = static_cast<sizet>(position);
            const auto high = std::min(low + 1, values.size() - 1);
            return values[low] + (values[high] - values[low]) * (position - static_cast<f64>(low));
        }

        void PrintErrorBreakdown(const Weather::WeatherHistory& history, const Depths& baseline, const Depths& noCatch, const Depths& cooledValley)
        {
            const auto summitNoCatch = Summarize(Compare(history, HistoryStation::Summit, noCatch[1]), 1950, 2025);
            std::printf("Snow history diagnostic summit without catch correction: measured %.1f simulated %.1f (%+.0f%%)\n",
                        summitNoCatch.Measured, summitNoCatch.Simulated, 100.0 * (summitNoCatch.Simulated / summitNoCatch.Measured - 1.0));

            const auto valleyBase84 = Summarize(Compare(history, HistoryStation::Valley, baseline[0]), 1984, 1999);
            const auto valleyCool84 = Summarize(Compare(history, HistoryStation::Valley, cooledValley[0]), 1984, 1999);
            std::printf("Snow history diagnostic valley 1984-1999 (-0.5 C): baseline %.2f cm, shifted %.2f cm (%+.0f%%)\n",
                        valleyBase84.Simulated, valleyCool84.Simulated, 100.0 * (valleyCool84.Simulated / valleyBase84.Simulated - 1.0));

            // Valley winter (Nov-Apr) mean temperatures: 1950s vs 1984-2025.
            f64 temp50s = 0.0;
            u32 count50s = 0;
            f64 tempAfter84 = 0.0;
            u32 countAfter84 = 0;
            // Summit cold-day fresh snow per mm in 1950s vs 1970s.
            f64 snow50s = 0.0;
            f64 water50s = 0.0;
            f64 snow70s = 0.0;
            f64 water70s = 0.0;
            // Valley wet days near freezing (0..1 C, >= 5 mm).
            f64 nearFreezeMeasGain = 0.0;
            f64 nearFreezeSimGain = 0.0;
            f64 nearFreezeWater = 0.0;
            u32 nearFreezeDays = 0;
            // Summit cold storm days (<= -3 C, 11..15 mm) and cold dry days after them.
            std::vector<f64> stormMeas;
            std::vector<f64> stormSim;
            std::vector<f64> settleMeas;
            std::vector<f64> settleSim;

            for (u32 index = 0; index + 1 < kRecordDays; ++index)
            {
                const auto date = RecordDate(index);
                const auto next = RecordDate(index + 1);
                const auto today = history.MeasuredOn(date);
                const bool winter = date.Month >= 11 || date.Month <= 4;
                const i32 winterYear = date.Month >= 11 ? date.Year : date.Year - 1;
                if (winter && today.Station.TemperatureC)
                {
                    if (winterYear >= 1950 && winterYear <= 1959)
                    {
                        temp50s += *today.Station.TemperatureC;
                        ++count50s;
                    }
                    else if (winterYear >= 1984 && winterYear <= 2024)
                    {
                        tempAfter84 += *today.Station.TemperatureC;
                        ++countAfter84;
                    }
                }
                if (today.Station.TemperatureC && today.Station.PrecipitationMm &&
                    *today.Station.TemperatureC >= 0.0f && *today.Station.TemperatureC <= 1.0f && *today.Station.PrecipitationMm >= 5.0f)
                {
                    const auto d0 = history.SnowDepthCm(HistoryStation::Valley, date);
                    const auto d1 = history.SnowDepthCm(HistoryStation::Valley, next);
                    if (d0 && d1)
                    {
                        nearFreezeMeasGain += *d1 - *d0;
                        nearFreezeSimGain += baseline[0][index + 1] - baseline[0][index];
                        nearFreezeWater += *today.Station.PrecipitationMm;
                        ++nearFreezeDays;
                    }
                }
                if (today.Summit.TemperatureC && today.Summit.PrecipitationMm && *today.Summit.TemperatureC <= -3.0f)
                {
                    const auto d0 = history.SnowDepthCm(HistoryStation::Summit, date);
                    const auto d1 = history.SnowDepthCm(HistoryStation::Summit, next);
                    if (d0 && d1)
                    {
                        if (*today.Summit.PrecipitationMm >= 5.0f)
                        {
                            if (winterYear >= 1950 && winterYear <= 1959)
                            {
                                snow50s += *d1 - *d0;
                                water50s += *today.Summit.PrecipitationMm;
                            }
                            else if (winterYear >= 1970 && winterYear <= 1979)
                            {
                                snow70s += *d1 - *d0;
                                water70s += *today.Summit.PrecipitationMm;
                            }
                        }
                        if (*today.Summit.PrecipitationMm >= 11.0f && *today.Summit.PrecipitationMm <= 15.0f)
                        {
                            stormMeas.push_back(*d1 - *d0);
                            stormSim.push_back(baseline[1][index + 1] - baseline[1][index]);
                            if (index + 2 < kRecordDays)
                            {
                                const auto after = history.MeasuredOn(next);
                                const auto d2 = history.SnowDepthCm(HistoryStation::Summit, RecordDate(index + 2));
                                if (after.Summit.TemperatureC && after.Summit.PrecipitationMm && d2 &&
                                    *after.Summit.TemperatureC <= -3.0f && *after.Summit.PrecipitationMm <= 0.0f)
                                {
                                    settleMeas.push_back(*d2 - *d1);
                                    settleSim.push_back(baseline[1][index + 2] - baseline[1][index + 1]);
                                }
                            }
                        }
                    }
                }
            }
            std::printf("Snow history diagnostic valley winter mean temp: 1950s %.1f C (%u d), 1984-2025 %.1f C (%u d)\n",
                        count50s ? temp50s / count50s : 0.0, count50s, countAfter84 ? tempAfter84 / countAfter84 : 0.0, countAfter84);
            std::printf("Snow history diagnostic summit cold-day depth gain per mm: 1950s %.2f cm/mm, 1970s %.2f cm/mm\n",
                        water50s > 0.0 ? snow50s / water50s : 0.0, water70s > 0.0 ? snow70s / water70s : 0.0);
            std::printf("Snow history diagnostic valley wet 0..1 C (>=5 mm, %u days): measured %.2f cm/mm, simulated %.2f cm/mm\n",
                        nearFreezeDays, nearFreezeWater > 0.0 ? nearFreezeMeasGain / nearFreezeWater : 0.0,
                        nearFreezeWater > 0.0 ? nearFreezeSimGain / nearFreezeWater : 0.0);
            std::printf("Snow history diagnostic summit cold storm 11..15 mm (%zu days): measured IQR %.1f..%.1f (med %.1f) cm, simulated IQR %.1f..%.1f (med %.1f) cm\n",
                        stormMeas.size(), Percentile(stormMeas, 0.25), Percentile(stormMeas, 0.75), Percentile(stormMeas, 0.5),
                        Percentile(stormSim, 0.25), Percentile(stormSim, 0.75), Percentile(stormSim, 0.5));
            std::printf("Snow history diagnostic summit cold dry day after storm (%zu days): measured IQR %.1f..%.1f (med %.1f) cm, simulated IQR %.1f..%.1f (med %.1f) cm\n",
                        settleMeas.size(), Percentile(settleMeas, 0.25), Percentile(settleMeas, 0.75), Percentile(settleMeas, 0.5),
                        Percentile(settleSim, 0.25), Percentile(settleSim, 0.75), Percentile(settleSim, 0.5));
        }
    } // namespace

    TEST_F(KestrelWeatherHistory, SimulatedSnowDepthFollowsTheMeasuredWinters)
    {
        const Weather::HistorySource history(*m_History);
        const Weather::ClimateSource climate{};
        const auto measuredWeather = SimulateDepths(Start(history, 1735), *m_Normals);
        // The control: the same snow under generated weather knows no real winter.
        const auto generatedWeather = SimulateDepths(Start(climate, 1735), *m_Normals);
        for (const auto station : kStations)
        {
            const auto column = static_cast<sizet>(station);
            const bool valley = station == HistoryStation::Valley;
            SCOPED_TRACE(valley ? "valley" : "summit");
            const auto winters = Compare(*m_History, station, measuredWeather[column]);
            const auto score = Summarize(winters, 1950, 2025);
            const auto control = Summarize(Compare(*m_History, station, generatedWeather[column]), 1950, 2025);
            ASSERT_GE(score.Winters, 10u);
            Print(valley ? "Zell am See 766 m" : "Schmittenhoehe 1964 m", score);
            Print("  generated weather", control);
            for (const auto& [first, last] : { std::pair{ 1950, 1959 }, std::pair{ 1960, 1969 }, std::pair{ 1970, 1983 },
                                               std::pair{ 1984, 1999 }, std::pair{ 2000, 2012 }, std::pair{ 2013, 2025 } })
                if (const auto era = Summarize(winters, first, last); era.Winters > 0)
                    Print(("  " + std::to_string(first) + " to " + std::to_string(last)).c_str(), era);
            if (Env::Get("OLO_KESTREL_SNOW_HISTORY"))
                for (const auto& winter : winters)
                    std::printf("Snow history winter %d/%02d: %.1f / %.1f cm, day error %.1f, peak %.0f / %.0f, days with 30 cm %u / %u\n",
                                winter.Year, (winter.Year + 1) % 100, winter.Measured, winter.Simulated, winter.DailyError, winter.MeasuredPeak,
                                winter.SimulatedPeak, winter.MeasuredSkiable, winter.SimulatedSkiable);

            // Real winters come out in roughly their real order and depth. These limits hold a
            // broken import or source, not the snow model's quality: that is the printed error.
            EXPECT_GT(score.Correlation, 0.5);
            EXPECT_LT(control.Correlation, score.Correlation - 0.2);
            EXPECT_NEAR(score.Simulated / score.Measured, 1.0, 0.35);
        }
        if (Env::Get("OLO_KESTREL_SNOW_HISTORY"))
        {
            const auto noCatch = SimulateDepths(Start(history, 1735), *m_Normals, { .CatchCorrection = false });
            const auto cooledValley = SimulateDepths(Start(history, 1735), *m_Normals, { .ValleyTemperatureShiftC = -0.5f });
            PrintErrorBreakdown(*m_History, measuredWeather, noCatch, cooledValley);
        }
    }

    // Observers in Zell am See and on Schmittenhöhe noted whether a day's water fell as rain or snow (GeoSphere Austria,
    // klima-v2-1d, rra_manu). On days with a mean of 0 to 1 °C 66 and 84 % of it was snow, at 1 to 2 °C 52 and 80 %.
    TEST_F(KestrelWeatherHistory, WaterFallsAsSnowWhereTheObserversSawSnow)
    {
        const auto share = [&](f32 mean)
        {
            f64 snow = 0.0;
            for (u32 hour = 0; hour < 24; ++hour)
            {
                Climate::Hour at{};
                at.Weather.TemperatureC = mean + 6.0f * Climate::PrepareHour(hour, {}).TemperatureWave;
                at.Weather.PrecipitationMm = 1.0f;
                const auto forcing = Snow::ForcingOf(at, 1000.0f);
                snow += static_cast<f64>(forcing.Snow) / (forcing.Snow + forcing.Rain);
            }
            return snow / 24.0;
        };
        EXPECT_GT(share(0.5f), 0.60);
        EXPECT_LT(share(0.5f), 0.84);
        EXPECT_GT(share(1.5f), 0.45);
        EXPECT_LT(share(1.5f), 0.80);
        EXPECT_GT(share(-3.0f), 0.9);
        EXPECT_LT(share(7.0f), 0.2);
    }

    // Three dry days of the real autumns from their measured depth. All that the snow sank is counted as if it had
    // melted, at a dense 220 kg/m³: an upper limit, and the game's snow melted far more than that before 2027.
    TEST_F(KestrelWeatherHistory, MildAutumnDaysMeltNoMoreThanTheStationLost)
    {
        constexpr i32 kDensity = 220;
        const Weather::HistorySource history(*m_History);
        auto run = Start(history, 1735);
        std::vector<Climate::Day> days;
        for (u32 index = 0; index < kRecordDays; ++index)
            days.push_back(run.Open(RecordDate(index)).Weather);
        const f32 altitude = m_Normals->Summit.AltitudeMetres;
        f64 lost = 0.0;
        f64 melted = 0.0;
        u32 cases = 0;
        for (u32 index = 1; index + 3 < kRecordDays; ++index)
        {
            const auto first = RecordDate(index);
            const auto before = m_History->SnowDepthCm(HistoryStation::Summit, first);
            const auto after = m_History->SnowDepthCm(HistoryStation::Summit, RecordDate(index + 3));
            if (first.Month < 10 || !before || !after || *before < 15.0f || *after <= 0.0f)
                continue;
            f32 mean = 0.0f;
            bool dry = true;
            // The depth is read at seven in the morning: the last night is part of it, and has to be dry too.
            for (u32 day = index; day <= index + 3; ++day)
                dry = dry && days[day].Summit.PrecipitationMm <= 0.1f && m_History->MeasuredOn(RecordDate(day)).Summit.TemperatureC;
            for (u32 day = index; day < index + 3; ++day)
                mean += days[day].Summit.TemperatureC / 3.0f;
            if (!dry || mean < 2.0f || mean > 8.0f)
                continue;
            const auto mass = static_cast<i32>(*before * 10.0f) * kDensity;
            Snowpack::Column snow{ .Old = mass, .OldDensity = kDensity };
            for (u32 day = index; day <= index + 3; ++day)
            {
                const auto date = RecordDate(day);
                const auto site = Weather::PrepareSiteDay(days[day], *m_Normals, date.Month - 1, altitude, {}, {});
                for (u32 hour = day == index ? 7 : 0; hour < (day == index + 3 ? 7u : 24u); ++hour)
                {
                    const auto sky = Climate::PrepareHour(hour, { .DayOfYear = static_cast<i32>(std::min(date.DayOfYear, 365u)), .LatitudeDegrees = 47.36f, .NorthOffsetDegrees = 180.0f, .MirrorAzimuth = true });
                    (void)Snowpack::AdvanceHour(snow, Snow::ForcingOf(Climate::SampleHour(days[day], sky, site), altitude), Snow::kAlpine);
                }
            }
            lost += (*before - *after) * 10.0 * kDensity;
            melted += mass - snow.Mass();
            ++cases;
        }
        EXPECT_GT(cases, 100u);
        EXPECT_LT(melted, lost) << cases << " spells";
        EXPECT_GT(melted, 0.2 * lost);
    }
} // namespace Kestrel::Tests
