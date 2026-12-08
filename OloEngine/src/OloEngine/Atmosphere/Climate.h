#pragma once

#include "OloEngine/Core/Base.h"

#include <array>
#include <glm/vec2.hpp>

namespace OloEngine
{
    struct WeatherStateComponent;

    namespace Climate
    {
        struct MonthNormals
        {
            f32 MeanTemperatureC = 0.0f;
            f32 MeanMinimumC = 0.0f;
            f32 MeanMaximumC = 0.0f;
            f32 PrecipitationMm = 0.0f; // monthly liquid-water equivalent
            f32 WetDays = 0.0f;
            f32 WindMetresPerSecond = 0.0f;
            f32 RelativeHumidity = 0.0f; // fraction, 0..1
        };
        using Normals = std::array<MonthNormals, 12>;

        enum class Precipitation : u8
        {
            None,
            Rain,
            Sleet,
            Snow
        };

        struct Conditions
        {
            f32 TemperatureC = 0.0f;
            f32 PrecipitationMm = 0.0f;
            f32 WindMetresPerSecond = 0.0f;
            f32 RelativeHumidity = 0.0f;
            f32 CloudFraction = 0.0f;
            u8 WindDirection = 0; // eight compass points, clockwise from +Z
        };

        struct Day
        {
            Conditions Station;
            f32 TemperatureAnomaly = 0.0f;
            u32 SpatialSeed = 0;
        };

        // Fresh, independent uniforms supplied by the caller, on [0,1).
        struct DailyRolls
        {
            f32 Temperature;
            f32 Wet;
            f32 Amount;
            f32 Wind;
            f32 Direction;
            f32 Sky;
            u32 SpatialSeed;
        };

        struct Forecast
        {
            f32 WetProbability = 0.0f;
            f32 LowTemperatureC = 0.0f;  // 10th percentile of the daily mean
            f32 HighTemperatureC = 0.0f; // 90th percentile of the daily mean
        };

        [[nodiscard]] bool AreValid(const MonthNormals& normals, u32 maxDaysInMonth);
        // One call per calendar day. Pass no previous day for the first draw.
        // sameMonth means the same calendar month and year as the previous day.
        [[nodiscard]] Day GenerateDay(const MonthNormals& normals, u32 daysInMonth, const Day* previous, bool sameMonth, const DailyRolls& rolls);
        [[nodiscard]] Forecast ForecastNextDay(const MonthNormals& normals, u32 daysInMonth, const Day& previous, bool sameMonth);
        [[nodiscard]] Precipitation Kind(const Conditions& conditions);
        [[nodiscard]] bool IsValid(const Day& day);

        [[nodiscard]] f32 TemperatureAtElevation(f32 temperatureC, f32 aboveStationMetres, f32 lapseCPerKilometre);
        [[nodiscard]] glm::vec2 WindDirection(u8 direction);
        // The position is in metres relative to the field's fixed origin.
        // Every point shares the day's front. Smooth kilometre-scale variation
        // in temperature, humidity and wind is derived from its spatial seed.
        [[nodiscard]] Conditions SampleLocal(const Day& day, glm::vec2 positionMetres, f32 aboveStationMetres, f32 lapseCPerKilometre);

        // Update the director's presentation target for a valid local sample.
        // The director still owns blending and applies the target on its tick.
        void SetPresentationTarget(WeatherStateComponent& director, const Conditions& conditions);
    } // namespace Climate
} // namespace OloEngine
