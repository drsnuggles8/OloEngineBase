// OLO_TEST_LAYER: L1

#include "OloEnginePCH.h"

#include "OloEngine/Atmosphere/Climate.h"
#include "OloEngine/Scene/Components.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <limits>

namespace OloEngine
{
    TEST(ClimateTest, SharedHourlySunTracksTheEphemerisInBothCompassFrames)
    {
        for (const bool mirror : { false, true })
            for (const i32 day : { 1, 92, 172, 271, 365 })
                for (u32 hour = 0; hour < 24; ++hour)
                {
                    const EphemerisInputs inputs{ static_cast<f32>(hour) + 0.5f, day, 47.36f, 180.0f, 0.5f, mirror };
                    const auto frame = Climate::PrepareHour(hour, inputs);
                    EXPECT_LT(glm::length(frame.Sun - Ephemeris::ComputeSunMoon(inputs).SunDirection), 0.00001f);
                }
    }

    namespace
    {
        constexpr Climate::MonthNormals kNormals{ 0.0f, -5.0f, 5.0f, 60.0f, 10.0f, 2.0f, 0.8f, 4.0f, 2.0f };
        constexpr Climate::DailyRolls kRolls{ 0.5f, 0.1f, 0.5f, 0.5f, 0.6f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.99f };

        Climate::RegionalNormals TwoStations()
        {
            Climate::RegionalNormals normals;
            normals.Valley = { 800.0f, 4.0f, {} };
            normals.Summit = { 2000.0f, 2.5f, {} };
            normals.Valley.Months.fill(kNormals);
            normals.Summit.Months.fill({ -6.0f, -10.0f, -2.0f, 100.0f, 10.0f, 4.0f, 0.8f, 4.0f, 2.0f, 0.5f });
            normals.Summit.DryWind = { 2, 3, 19, 39, 43, 51, 69, 100 };
            normals.Summit.WetWind = { 2, 3, 9, 18, 19, 24, 46, 100 };
            return normals;
        }
    } // namespace

    TEST(ClimateTest, ValidatesTheMonthlyInputsTogether)
    {
        EXPECT_TRUE(Climate::AreValid(kNormals, 30));
        auto invalid = kNormals;
        invalid.WetDays = 0.0f;
        EXPECT_FALSE(Climate::AreValid(invalid, 30));
        invalid.WetDays = 1.0e-36f;
        EXPECT_FALSE(Climate::AreValid(invalid, 30));
        invalid = kNormals;
        invalid.MeanMinimumC = 1.0f;
        EXPECT_FALSE(Climate::AreValid(invalid, 30));
        invalid = kNormals;
        invalid.RelativeHumidity = std::numeric_limits<f32>::quiet_NaN();
        EXPECT_FALSE(Climate::AreValid(invalid, 30));
    }

    TEST(ClimateTest, ForecastUsesPersistenceAndHasTemperatureUncertainty)
    {
        const auto normals = TwoStations();
        const auto day = Climate::GenerateDay(normals, 0, 30, nullptr, false, true, kRolls);
        ASSERT_GT(day.Station.PrecipitationMm, 0.0f);
        const auto carry = Climate::ForecastNextDay(normals, 0, 30, day, true, false, 800.0f);
        EXPECT_FLOAT_EQ(carry.WetProbability, 0.5f);
        EXPECT_FLOAT_EQ(carry.LowTemperatureC, -3.2f);
        EXPECT_FLOAT_EQ(carry.HighTemperatureC, 3.2f);
        const auto nextMonth = Climate::ForecastNextDay(normals, 0, 30, day, false, true, 800.0f);
        EXPECT_FLOAT_EQ(nextMonth.WetProbability, 1.0f / 3.0f);
    }

    TEST(ClimateTest, ForecastIncludesWetTemperatureUncertaintyWhenTheFrontIsOtherwiseFixed)
    {
        auto normals = TwoStations();
        auto& month = normals.Valley.Months.front();
        month.DailyTemperatureAmplitudeC = 0.0f;
        month.SeasonalTemperatureAmplitudeC = 0.0f;
        month.WetTemperatureContrastC = 3.0f;
        const auto day = Climate::GenerateDay(normals, 0, 30, nullptr, false, true, kRolls);
        const auto forecast = Climate::ForecastNextDay(normals, 0, 30, day, true, false, 800.0f);
        EXPECT_GT(forecast.HighTemperatureC - forecast.LowTemperatureC, 3.0f);
    }

    TEST(ClimateTest, TwoStationGradientsAllowLocalWindAndColdPools)
    {
        const auto normals = TwoStations();
        const auto day = Climate::GenerateDay(normals, 0, 30, nullptr, false, true, kRolls);
        const auto valley = Climate::SampleLocal(day, normals, 800.0f);
        const auto middle = Climate::SampleLocal(day, normals, 1400.0f);
        const auto summit = Climate::SampleLocal(day, normals, 2000.0f);
        EXPECT_FLOAT_EQ(valley.TemperatureC, 0.0f);
        EXPECT_FLOAT_EQ(middle.TemperatureC, -3.0f);
        EXPECT_FLOAT_EQ(summit.TemperatureC, -6.0f);
        EXPECT_FLOAT_EQ(middle.PrecipitationMm, (valley.PrecipitationMm + summit.PrecipitationMm) * 0.5f);
        EXPECT_GT(summit.WindMetresPerSecond, valley.WindMetresPerSecond);
        EXPECT_EQ(Climate::Kind(summit), Climate::Precipitation::Snow);
        const auto local = Climate::SampleLocal(day, normals, 1400.0f, { {}, 1.0f, 1.0f });
        EXPECT_LT(local.TemperatureC, middle.TemperatureC);
        EXPECT_GT(local.WindMetresPerSecond, middle.WindMetresPerSecond);
        EXPECT_GT(local.GustMetresPerSecond, local.WindMetresPerSecond);
    }

    TEST(ClimateTest, HourlyQueriesPreserveDailyMassAndMeanAcrossMidnight)
    {
        const auto normals = TwoStations();
        const auto day = Climate::GenerateDay(normals, 0, 30, nullptr, false, true, kRolls);
        const auto daily = Climate::SampleLocal(day, normals, 800.0f);
        EXPECT_LT(Climate::AtHour(day, 6, normals, 0, 800.0f, {}).Weather.TemperatureC, daily.TemperatureC);
        EXPECT_GT(Climate::AtHour(day, 15, normals, 0, 800.0f, {}).Weather.TemperatureC, daily.TemperatureC);
        EXPECT_FLOAT_EQ(Climate::AtHour(day, 0, normals, 0, 800.0f, {}).SolarRadiationFraction, 0.0f);
        EXPECT_GT(Climate::AtHour(day, 12, normals, 0, 800.0f, {}).SolarRadiationFraction, 0.0f);
        EXPECT_GT(Climate::AtHour(day, 23, normals, 0, 800.0f, {}).Weather.PrecipitationMm, 0.0f);
        EXPECT_GT(Climate::AtHour(day, 0, normals, 0, 800.0f, {}).Weather.PrecipitationMm, 0.0f);
        f64 temperature = 0.0;
        f64 water = 0.0;
        for (u32 hour = 0; hour < 24; ++hour)
        {
            const auto result = Climate::AtHour(day, hour, normals, 0, 800.0f, {});
            temperature += result.Weather.TemperatureC;
            water += result.Weather.PrecipitationMm;
        }
        EXPECT_NEAR(temperature / 24.0, daily.TemperatureC, 1e-6);
        EXPECT_NEAR(water, daily.PrecipitationMm, 1e-6);
    }

    TEST(ClimateTest, WindPersistsAndWetFrontsSelectADifferentWindRose)
    {
        const auto normals = TwoStations();
        auto rolls = kRolls;
        rolls.Direction = 0.30f;
        const auto wet = Climate::GenerateDay(normals, 0, 30, nullptr, false, true, rolls);
        rolls.Wet = 0.99f;
        const auto dry = Climate::GenerateDay(normals, 0, 30, nullptr, false, true, rolls);
        EXPECT_NE(wet.Station.WindDirection, dry.Station.WindDirection);
        rolls.Wet = 0.0f;
        rolls.Direction = 0.5f;
        rolls.Wind = 0.99f;
        const auto windy = Climate::GenerateDay(normals, 0, 30, &wet, true, false, rolls);
        EXPECT_EQ(windy.Station.WindDirection, wet.Station.WindDirection);
        EXPECT_GT(windy.Station.WindMetresPerSecond, 2.0f * kNormals.WindMetresPerSecond);
        EXPECT_TRUE(Climate::IsValid(windy));
    }

    namespace
    {
        // Uniforms for a run of days, the same on every platform.
        struct RollStream
        {
            u32 State = 2184;

            f32 Next()
            {
                State = State * 1664525u + 1013904223u;
                return static_cast<f32>(State >> 8) / 16777216.0f;
            }
            Climate::DailyRolls Day()
            {
                Climate::DailyRolls rolls{};
                for (auto* roll : { &rolls.Temperature, &rolls.Wet, &rolls.Amount, &rolls.Wind, &rolls.Direction, &rolls.Sky,
                                    &rolls.SummitTemperature, &rolls.SeasonalTemperature, &rolls.SeasonalPrecipitation, &rolls.Gust,
                                    &rolls.PrecipitationWindow })
                    *roll = Next();
                return rolls;
            }
        };

        Climate::RegionalNormals StationsWithContrasts()
        {
            auto normals = TwoStations();
            for (auto& month : normals.Valley.Months)
                month.WetTemperatureContrastC = 2.0f;
            for (auto& month : normals.Summit.Months)
            {
                month.WetTemperatureContrastC = -2.0f;
                month.AmountTemperatureContrastC = 3.0f;
                month.ColdPrecipitationScale = 1.2f;
            }
            return normals;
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
    } // namespace

    TEST(ClimateTest, ADayWithoutMeasurementsIsTheModelsDayInAnAverageYear)
    {
        const auto normals = StationsWithContrasts();
        RollStream stream;
        Climate::Day model;
        Climate::Day completed;
        for (u32 day = 0; day < 300; ++day)
        {
            SCOPED_TRACE(day);
            auto rolls = stream.Day();
            rolls.SeasonalTemperature = rolls.SeasonalPrecipitation = 0.5f;
            const bool sameMonth = day % 30 != 0;
            model = Climate::GenerateDay(normals, 0, 30, day ? &model : nullptr, sameMonth, false, rolls);
            completed = Climate::CompleteDay(normals, 0, 30, day ? &completed : nullptr, sameMonth, rolls, {});
            ExpectSame(completed.Station, model.Station);
            ExpectSame(completed.Summit, model.Summit);
            EXPECT_EQ(completed.PrecipitationStartHour, model.PrecipitationStartHour);
            EXPECT_EQ(completed.PrecipitationHours, model.PrecipitationHours);
        }
    }

    TEST(ClimateTest, AMeasuredDayKeepsItsValuesAndTellsTheModelAboutThem)
    {
        const auto normals = StationsWithContrasts();
        Climate::Observation measured;
        measured.Station = { -9.0f, 12.0f, 1.5f, 9.0f, 0.93f, 1.0f };
        measured.Summit = { -14.5f, 31.0f, 8.0f, 21.0f, 0.97f, 0.9f };
        measured.WindDirection = u8{ 3 };
        const auto day = Climate::CompleteDay(normals, 0, 30, nullptr, false, kRolls, measured);
        EXPECT_TRUE(Climate::IsValid(day));
        ExpectSame(day.Station, { -9.0f, 12.0f, 1.5f, 0.93f, 1.0f, 3, 9.0f });
        ExpectSame(day.Summit, { -14.5f, 31.0f, 8.0f, 0.97f, 0.9f, 3, 21.0f });

        // A model day with exactly these anomalies has the measured temperatures: they are what
        // tomorrow's draw and the forecast continue from.
        const f32 wetShift = 2.0f * (1.0f - 1.0f / 3.0f);
        EXPECT_NEAR(day.TemperatureAnomaly, std::max(-1.0f / 0.44f, (-9.0f - wetShift) / 4.0f), 1.0e-4f);
        EXPECT_FLOAT_EQ(day.SeasonalTemperatureAnomaly, 0.0f);
        EXPECT_FLOAT_EQ(day.SeasonalPrecipitationAnomaly, 0.0f);
        const auto cold = Climate::ForecastNextDay(normals, 0, 30, day, true, false, 800.0f);
        measured.Station.TemperatureC = 6.0f;
        const auto mildDay = Climate::CompleteDay(normals, 0, 30, nullptr, false, kRolls, measured);
        const auto mild = Climate::ForecastNextDay(normals, 0, 30, mildDay, true, false, 800.0f);
        EXPECT_LT(cold.HighTemperatureC, mild.HighTemperatureC);

        // No wind value may contradict a measured one.
        measured = {};
        measured.Summit.GustMetresPerSecond = 0.5f;
        measured.Station.WindMetresPerSecond = 7.0f;
        const auto windy = Climate::CompleteDay(normals, 0, 30, nullptr, false, kRolls, measured);
        EXPECT_TRUE(Climate::IsValid(windy));
        EXPECT_FLOAT_EQ(windy.Summit.GustMetresPerSecond, 0.5f);
        EXPECT_LE(windy.Summit.WindMetresPerSecond, 0.5f);
        EXPECT_FLOAT_EQ(windy.Station.WindMetresPerSecond, 7.0f);
        EXPECT_GE(windy.Station.GustMetresPerSecond, 7.0f);
    }

    TEST(ClimateTest, OneMeasuredStationInformsTheOther)
    {
        const auto normals = StationsWithContrasts();
        RollStream stream;
        constexpr u32 days = 4000;
        u32 wetSummitOnWetDays = 0;
        u32 wetSummitOnDryDays = 0;
        f64 summitOnColdDays = 0.0;
        f64 summitOnMildDays = 0.0;
        f64 valleyOnColdDays = 0.0;
        f64 valleyOnMildDays = 0.0;
        for (u32 i = 0; i < days; ++i)
        {
            const auto rolls = stream.Day();
            Climate::Observation valley;
            valley.Station.PrecipitationMm = i % 2 ? 8.0f : 0.0f;
            const auto front = Climate::CompleteDay(normals, 0, 30, nullptr, false, rolls, valley);
            (i % 2 ? wetSummitOnWetDays : wetSummitOnDryDays) += front.Summit.PrecipitationMm > 0.0f;

            // The same departure from the average, four degrees either way, at one station.
            valley.Station = {};
            valley.Station.TemperatureC = i % 2 ? 4.0f : -4.0f;
            (i % 2 ? summitOnMildDays : summitOnColdDays) += Climate::CompleteDay(normals, 0, 30, nullptr, false, rolls, valley).Summit.TemperatureC;
            Climate::Observation summit;
            summit.Summit.TemperatureC = -6.0f + (i % 2 ? 4.0f : -4.0f);
            const auto below = Climate::CompleteDay(normals, 0, 30, nullptr, false, rolls, summit);
            EXPECT_FLOAT_EQ(below.Summit.TemperatureC, *summit.Summit.TemperatureC);
            (i % 2 ? valleyOnMildDays : valleyOnColdDays) += below.Station.TemperatureC;
        }
        // Both stations of this table are wet on a third of the days and share one roll.
        EXPECT_EQ(wetSummitOnWetDays, days / 2);
        EXPECT_EQ(wetSummitOnDryDays, 0u);
        // The stations share half of an anomaly, so an eight-degree step carries over as four.
        EXPECT_NEAR((summitOnMildDays - summitOnColdDays) / (days / 2), 4.0, 0.35);
        EXPECT_NEAR((valleyOnMildDays - valleyOnColdDays) / (days / 2), 4.0, 0.35);
    }

    TEST(ClimateTest, MeasuredPrecipitationAccountsForColdAndWarmScales)
    {
        auto normals = TwoStations();
        auto& valley = normals.Valley.Months[0];
        auto& summit = normals.Summit.Months[0];
        valley.ColdPrecipitationScale = 0.5f;
        valley.WarmPrecipitationScale = 1.25f;
        valley.AmountTemperatureContrastC = 4.0f;
        summit.ColdPrecipitationScale = 1.0f;

        // Cold valley storm: 5 mm with mean wet-day precipitation 6 mm and cold scale 0.5
        // needs (5 / (6 * 0.5) - 0.25) / 2.25 = 0.6296, roll = 0.7935 -> 14 h storm and
        // summit 10 * (0.25 + 2.25 * roll^2) = 16.67 mm. Without the cold scale, roll would
        // be 0.509 -> 10 h and 8.33 mm.
        Climate::Observation cold;
        cold.Station.TemperatureC = -2.0f;
        cold.Station.PrecipitationMm = 5.0f;
        const auto coldDay = Climate::CompleteDay(normals, 0, 30, nullptr, false, kRolls, cold);
        const f32 expectedColdRoll = std::sqrt(((5.0f * 10.0f / (60.0f * 0.5f)) - 0.25f) / 2.25f);
        EXPECT_EQ(coldDay.PrecipitationHours, static_cast<u8>(3.0f + 15.0f * expectedColdRoll));
        EXPECT_NEAR(coldDay.Summit.PrecipitationMm, 10.0f * (0.25f + 2.25f * expectedColdRoll * expectedColdRoll), 1.0e-3f);

        // Feeding the inferred amount roll and temperature anomaly back into GenerateDay
        // reproduces both the measured temperature and the measured precipitation.
        auto roundTripRolls = kRolls;
        roundTripRolls.Amount = expectedColdRoll;
        roundTripRolls.Temperature = 0.5f * (coldDay.TemperatureAnomaly + 1.0f);
        roundTripRolls.SeasonalTemperature = 0.5f;
        roundTripRolls.SeasonalPrecipitation = 0.5f;
        const auto generated = Climate::GenerateDay(normals, 0, 30, nullptr, false, true, roundTripRolls);
        EXPECT_NEAR(generated.Station.TemperatureC, -2.0f, 1.0e-4f);
        EXPECT_NEAR(generated.Station.PrecipitationMm, 5.0f, 1.0e-3f);

        // Warm valley storm with the same 5 mm uses WarmPrecipitationScale (1.25) instead.
        Climate::Observation warm;
        warm.Station.TemperatureC = 5.0f;
        warm.Station.PrecipitationMm = 5.0f;
        const auto warmDay = Climate::CompleteDay(normals, 0, 30, nullptr, false, kRolls, warm);
        const f32 expectedWarmRoll = std::sqrt(((5.0f * 10.0f / (60.0f * 1.25f)) - 0.25f) / 2.25f);
        EXPECT_EQ(warmDay.PrecipitationHours, static_cast<u8>(3.0f + 15.0f * expectedWarmRoll));
        EXPECT_LT(warmDay.PrecipitationHours, coldDay.PrecipitationHours);
        EXPECT_NEAR(warmDay.Summit.PrecipitationMm, 10.0f * (0.25f + 2.25f * expectedWarmRoll * expectedWarmRoll), 1.0e-3f);
    }

    TEST(ClimateTest, AStormsPhaseFollowsTheOtherStationsMeasuredTemperature)
    {
        auto normals = TwoStations();
        auto& summit = normals.Summit.Months[0];
        summit.SharedTemperatureWeight = 1.0f;
        summit.ColdPrecipitationScale = 0.5f;
        summit.WarmPrecipitationScale = 1.25f;
        // Only the summit's water was measured there. Its temperature follows the valley's, whatever was drawn.
        const auto hours = [&](f32 valleyC, f32 temperatureRoll)
        {
            auto rolls = kRolls;
            rolls.Temperature = temperatureRoll;
            Climate::Observation measured;
            measured.Station.TemperatureC = valleyC;
            measured.Summit.PrecipitationMm = 10.0f;
            const auto day = Climate::CompleteDay(normals, 0, 30, nullptr, false, rolls, measured);
            EXPECT_EQ(day.Summit.TemperatureC <= -1.0f, valleyC < 0.0f);
            return day.PrecipitationHours;
        };
        const auto hoursAt = [](f32 scale)
        { return static_cast<u8>(3.0f + 15.0f * std::sqrt((1.0f / scale - 0.25f) / 2.25f)); };
        for (const f32 roll : { 0.01f, 0.5f, 0.99f })
        {
            SCOPED_TRACE(roll);
            EXPECT_EQ(hours(-8.0f, roll), hoursAt(0.5f));
            EXPECT_EQ(hours(8.0f, roll), hoursAt(1.25f));
        }
    }

    TEST(ClimateTest, PresentationTargetsReflectTheLocalSample)
    {
        WeatherStateComponent director;
        Climate::Conditions sample;
        sample.TemperatureC = 0.0f;
        sample.CloudFraction = 0.87f;
        sample.PrecipitationMm = 10.0f;
        sample.WindMetresPerSecond = 3.0f;
        EXPECT_TRUE(Climate::SetPresentationTarget(director, sample));
        EXPECT_FALSE(Climate::SetPresentationTarget(director, sample));
        EXPECT_EQ(director.m_TargetState, WeatherStateId::Rain);
        EXPECT_EQ(director.m_PresetRain.PrecipitationKind, WeatherPrecipitationType::Sleet);
        EXPECT_FLOAT_EQ(director.m_PresetRain.CloudCoverage, 0.87f);
        EXPECT_FLOAT_EQ(director.m_PresetRain.WindSpeed, 3.0f);
        sample.TemperatureC = -3.0f;
        Climate::SetPresentationTarget(director, sample);
        EXPECT_EQ(director.m_TargetState, WeatherStateId::Snow);
        EXPECT_TRUE(director.m_PresetSnow.PrecipitationEnabled);
        EXPECT_FALSE(director.m_PresetSnow.SnowAccumulationEnabled);
        sample.PrecipitationMm = 0.0f;
        Climate::SetPresentationTarget(director, sample);
        EXPECT_EQ(director.m_TargetState, WeatherStateId::Overcast);
        EXPECT_FALSE(director.m_PresetOvercast.PrecipitationEnabled);

        // Under a closed cover there is no sun and no blue sky; a few clouds keep little.
        sample.CloudFraction = 1.0f;
        Climate::SetPresentationTarget(director, sample);
        EXPECT_FLOAT_EQ(director.m_PresetOvercast.SunDimming, 1.0f);
        sample.CloudFraction = 0.1f;
        Climate::SetPresentationTarget(director, sample);
        EXPECT_LT(director.m_PresetClear.SunDimming, 0.05f);
    }

    TEST(ClimateTest, ConsecutiveRainDaysBlendFromTheCurrentAppearance)
    {
        WeatherStateComponent director;
        director.m_CurrentState = WeatherStateId::Rain;
        director.m_TargetState = WeatherStateId::Rain;
        director.m_PrevTargetSeen = WeatherStateId::Rain;
        director.m_BlendedValid = true;
        director.m_Blended = director.m_PresetRain;
        director.m_Blended.CloudCoverage = 0.73f; // actual blend, distinct from the preset

        Climate::Conditions sample;
        sample.TemperatureC = 5.0f;
        sample.PrecipitationMm = 10.0f;
        sample.CloudFraction = 0.95f;
        EXPECT_TRUE(Climate::SetPresentationTarget(director, sample));
        EXPECT_EQ(director.m_TargetState, WeatherStateId::Rain);
        EXPECT_FLOAT_EQ(director.m_TransitionProgress, 0.0f);
        EXPECT_FLOAT_EQ(director.m_TransitionFrom.CloudCoverage, 0.73f);
        EXPECT_FLOAT_EQ(director.m_PresetRain.CloudCoverage, 0.95f);
        director.m_TransitionProgress = 0.5f;
        EXPECT_FALSE(Climate::SetPresentationTarget(director, sample));
        EXPECT_FLOAT_EQ(director.m_TransitionProgress, 0.5f);
    }
} // namespace OloEngine
