// OLO_TEST_LAYER: L1

#include "OloEnginePCH.h"

#include "OloEngine/Atmosphere/Climate.h"
#include "OloEngine/Scene/Components.h"

#include <gtest/gtest.h>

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
