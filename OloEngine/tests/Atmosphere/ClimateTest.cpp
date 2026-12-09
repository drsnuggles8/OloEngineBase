// OLO_TEST_LAYER: L1

#include "OloEnginePCH.h"

#include "OloEngine/Atmosphere/Climate.h"
#include "OloEngine/Scene/Components.h"

#include <gtest/gtest.h>

#include <cmath>
#include <limits>

namespace OloEngine
{
    namespace
    {
        constexpr Climate::MonthNormals kNormals{ 0.0f, -5.0f, 5.0f, 60.0f, 10.0f, 2.0f, 0.8f };
        constexpr Climate::DailyRolls kRolls{ 0.5f, 0.1f, 0.5f, 0.5f, 0.6f, 0.5f, 123 };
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
        const auto day = Climate::GenerateDay(kNormals, 30, nullptr, false, kRolls);
        ASSERT_GT(day.Station.PrecipitationMm, 0.0f);
        const auto carry = Climate::ForecastNextDay(kNormals, 30, day, true);
        EXPECT_FLOAT_EQ(carry.WetProbability, 0.5f);
        EXPECT_FLOAT_EQ(carry.LowTemperatureC, -3.2f);
        EXPECT_FLOAT_EQ(carry.HighTemperatureC, 3.2f);
        const auto nextMonth = Climate::ForecastNextDay(kNormals, 30, day, false);
        EXPECT_FLOAT_EQ(nextMonth.WetProbability, 1.0f / 3.0f);
    }

    TEST(ClimateTest, LocalFieldsAreContinuousAndCoolingChangesPrecipitationKind)
    {
        const auto day = Climate::GenerateDay(kNormals, 30, nullptr, false, kRolls);
        const auto left = Climate::SampleLocal(day, { 999.0f, -250.0f }, 0.0f, 6.5f);
        const auto right = Climate::SampleLocal(day, { 1001.0f, -250.0f }, 0.0f, 6.5f);
        const auto distant = Climate::SampleLocal(day, { 3000.0f, 3000.0f }, 0.0f, 6.5f);
        EXPECT_NEAR(left.TemperatureC, right.TemperatureC, 0.001f);
        EXPECT_NEAR(left.RelativeHumidity, right.RelativeHumidity, 0.001f);
        EXPECT_NEAR(left.WindMetresPerSecond, right.WindMetresPerSecond, 0.001f);
        EXPECT_GT(std::abs(left.TemperatureC - distant.TemperatureC), 0.01f);
        EXPECT_GT(std::abs(left.RelativeHumidity - distant.RelativeHumidity), 0.001f);
        EXPECT_GT(std::abs(left.WindMetresPerSecond - distant.WindMetresPerSecond), 0.01f);
        const auto summit = Climate::SampleLocal(day, { 999.0f, -250.0f }, 1400.0f, 6.5f);
        EXPECT_NEAR(left.TemperatureC - summit.TemperatureC, 9.1f, 0.001f);
        EXPECT_EQ(Climate::Kind(summit), Climate::Precipitation::Snow);
    }

    TEST(ClimateTest, WindHasCalmDaysAndInfrequentStrongDays)
    {
        const auto calm = Climate::GenerateDay(kNormals, 30, nullptr, false, kRolls);
        auto strongRolls = kRolls;
        strongRolls.Wind = 0.99f;
        const auto windy = Climate::GenerateDay(kNormals, 30, nullptr, false, strongRolls);
        EXPECT_LT(calm.Station.WindMetresPerSecond, kNormals.WindMetresPerSecond);
        EXPECT_GT(windy.Station.WindMetresPerSecond, 5.0f * kNormals.WindMetresPerSecond);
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
