#pragma once

#include "OloEngine/Atmosphere/Ephemeris.h"

#include <array>
#include <glm/vec2.hpp>
#include <optional>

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
            // Amplitudes of unit-uniform innovations and the seasonal offset.
            f32 DailyTemperatureAmplitudeC = 0.0f;
            f32 SeasonalTemperatureAmplitudeC = 0.0f;
            f32 SharedTemperatureWeight = 1.0f;
            f32 WetTemperatureContrastC = 0.0f;
            f32 AmountTemperatureContrastC = 0.0f;
            f32 ColdPrecipitationScale = 1.0f;
            f32 WarmPrecipitationScale = 1.0f;
        };
        using Normals = std::array<MonthNormals, 12>;
        using WindRose = std::array<u8, 8>; // cumulative percent, in source compass sectors

        struct StationNormals
        {
            f32 AltitudeMetres = 0.0f;
            f32 GustFactor = 1.0f;
            Normals Months;
            WindRose DryWind{ 13, 25, 38, 50, 63, 75, 88, 100 };
            WindRose WetWind{ 13, 25, 38, 50, 63, 75, 88, 100 };
        };

        struct RegionalNormals
        {
            StationNormals Valley;
            StationNormals Summit;
        };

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
            u8 WindDirection = 0; // eight compass points, direction of travel
            f32 GustMetresPerSecond = 0.0f;
        };

        struct Day
        {
            Conditions Station;
            Conditions Summit;
            f32 TemperatureAnomaly = 0.0f;
            f32 SummitTemperatureAnomaly = 0.0f;
            f32 SeasonalTemperatureAnomaly = 0.0f;
            f32 SeasonalPrecipitationAnomaly = 0.0f;
            u8 PrecipitationStartHour = 0;
            u8 PrecipitationHours = 1;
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
            f32 SummitTemperature;
            f32 SeasonalTemperature;
            f32 SeasonalPrecipitation;
            f32 Gust;
            f32 PrecipitationWindow;
        };

        // One station's measurements of a day. An empty value was not measured.
        struct StationObservation
        {
            std::optional<f32> TemperatureC;
            std::optional<f32> PrecipitationMm;
            std::optional<f32> WindMetresPerSecond;
            std::optional<f32> GustMetresPerSecond;
            std::optional<f32> RelativeHumidity;
            std::optional<f32> CloudFraction;
        };

        struct Observation
        {
            StationObservation Station;
            StationObservation Summit;
            std::optional<u8> WindDirection; // eight compass points, direction of travel
        };

        struct Forecast
        {
            f32 WetProbability = 0.0f;
            f32 LowTemperatureC = 0.0f;
            f32 HighTemperatureC = 0.0f;
        };

        struct Microclimate
        {
            glm::vec2 Downslope{ 0.0f }; // scaled by grade, in world X/Z
            f32 ColdPool = 0.0f;         // 0..1
            f32 RidgeExposure = 0.0f;    // 0..1
        };

        struct Hour
        {
            Conditions Weather;
            f32 SolarRadiationFraction = 0.0f; // relative to clear overhead sun
        };

        // Compute the sky and daily cycle once for an entire terrain.
        struct HourFrame
        {
            glm::vec3 Sun;
            f32 TemperatureWave;
            u32 HourOfDay;
        };
        [[nodiscard]] HourFrame PrepareHour(u32 hour, const EphemerisInputs& solar);
        // The daily terms of a local hourly query can be reused for all
        // 24 bins at the same site, including the cloud and terrain response.
        struct SiteDay
        {
            Conditions Weather;
            f32 TemperatureSpread;
            glm::vec3 Normal;
        };
        [[nodiscard]] SiteDay PrepareSite(const Day& day, const RegionalNormals& normals, u32 month, f32 altitudeMetres,
                                          const Microclimate& terrain, glm::vec2 windDirection);
        [[nodiscard]] Hour SampleHour(const Day& day, const HourFrame& frame, const SiteDay& site);
        [[nodiscard]] Hour SampleHour(const Day& day, const HourFrame& frame, const RegionalNormals& normals, u32 month,
                                      f32 altitudeMetres, const Microclimate& terrain, glm::vec2 windDirection);

        inline constexpr f32 kTemperatureMemory = 0.56f;
        // Precipitation falls as snow up to the first and as rain from the second, with sleet between. Half of
        // it is snow at 1.5 C: observers in the Austrian Alps recorded snow on most wet days of 0 to 2 C.
        inline constexpr f32 kAllSnowC = 0.0f;
        inline constexpr f32 kAllRainC = 3.0f;

        [[nodiscard]] bool AreValid(const MonthNormals& normals, u32 maxDaysInMonth);
        [[nodiscard]] bool AreValid(const RegionalNormals& normals);
        // One call per midnight; zero-based month. Pass no previous day for the
        // first call and start a fresh anomaly at the start of each season.
        [[nodiscard]] Day GenerateDay(const RegionalNormals& normals, u32 month, u32 daysInMonth, const Day* previous,
                                      bool sameMonth, bool newSeason, const DailyRolls& rolls);
        // A day with its measured values in place. The model draws the missing ones around
        // them: precipitation at one station makes it likelier at the other, and a measured
        // temperature carries into the other station and into the following days. The seasonal
        // anomalies are zero, so a forecast from this day knows the climate and today, and
        // nothing of how the measured season goes on. Measurements must be finite.
        [[nodiscard]] Day CompleteDay(const RegionalNormals& normals, u32 month, u32 daysInMonth, const Day* previous,
                                      bool sameMonth, const DailyRolls& rolls, const Observation& measured);
        [[nodiscard]] Forecast ForecastNextDay(const RegionalNormals& normals, u32 month, u32 daysInMonth, const Day& previous,
                                               bool sameMonth, bool newSeason, f32 altitudeMetres);
        // Ventilated wet bulb over liquid water, in Celsius. Supply local pressure in kPa.
        [[nodiscard]] f32 WetBulbC(const Conditions& conditions, f32 pressureKPa);
        [[nodiscard]] Precipitation Kind(const Conditions& conditions);
        [[nodiscard]] bool IsValid(const Day& day);

        [[nodiscard]] glm::vec2 WindDirection(u8 direction);
        [[nodiscard]] Conditions SampleLocal(const Day& day, const RegionalNormals& normals, f32 altitudeMetres,
                                             const Microclimate& terrain = {}, glm::vec2 windDirection = {});
        // Hour is the start of a one-hour bin in local solar time. The 24
        // precipitation bins sum to the daily total. No draws or state changes.
        [[nodiscard]] Hour AtHour(const Day& day, u32 hour, const RegionalNormals& normals, u32 month, f32 altitudeMetres,
                                  EphemerisInputs solar, const Microclimate& terrain = {}, glm::vec2 windDirection = {});

        // Update the director's target for a local sample. Return whether the
        // target changed. The director still owns blending.
        bool SetPresentationTarget(WeatherStateComponent& director, const Conditions& conditions);
    } // namespace Climate
} // namespace OloEngine
