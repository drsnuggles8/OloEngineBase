#include "OloEnginePCH.h"

#include "OloEngine/Atmosphere/Climate.h"

#include "OloEngine/Atmosphere/WeatherSystem.h"
#include "OloEngine/Scene/Components.h"

#include <algorithm>
#include <cmath>

namespace OloEngine::Climate
{
    namespace
    {
        constexpr f32 kTemperatureMemory = 0.55f;
        constexpr f32 kWetMemory = 0.25f;

        bool InRange(f32 value, f32 low, f32 high)
        {
            return std::isfinite(value) && value >= low && value <= high;
        }

        f32 WetProbability(const MonthNormals& normals, u32 daysInMonth, const Day* previous, bool sameMonth)
        {
            const f32 base = std::min(normals.WetDays / static_cast<f32>(daysInMonth), 1.0f);
            if (!previous || !sameMonth)
                return base;
            // A mixture of persisting and re-drawing the wet/dry state has
            // exactly the input marginal probability within this month.
            const f32 wasWet = previous->Station.PrecipitationMm > 0.0f ? 1.0f : 0.0f;
            return (1.0f - kWetMemory) * base + kWetMemory * wasWet;
        }

        f32 TemperatureSpread(const MonthNormals& normals)
        {
            return std::max(1.0f, (normals.MeanMaximumC - normals.MeanMinimumC) * 0.4f);
        }

        f32 GridValue(u32 seed, i32 x, i32 z)
        {
            u32 bits = seed ^ (static_cast<u32>(x) * 0x9E3779B9u) ^ (static_cast<u32>(z) * 0x85EBCA6Bu);
            bits ^= bits >> 16;
            bits *= 0x7FEB352Du;
            bits ^= bits >> 15;
            bits *= 0x846CA68Bu;
            bits ^= bits >> 16;
            return static_cast<f32>(bits >> 8) * 0x1p-23f - 1.0f;
        }

        f32 Field(u32 seed, glm::vec2 position)
        {
            // Bound before float-to-integer conversion, including map-tool
            // queries outside any actual game world.
            position.x = std::isfinite(position.x) ? std::clamp(position.x * 0.001f, -100000.0f, 100000.0f) : 0.0f;
            position.y = std::isfinite(position.y) ? std::clamp(position.y * 0.001f, -100000.0f, 100000.0f) : 0.0f;
            const auto x = static_cast<i32>(std::floor(position.x));
            const auto z = static_cast<i32>(std::floor(position.y));
            const auto smooth = [](f32 t)
            {
                return t * t * (3.0f - 2.0f * t);
            };
            const f32 a = smooth(position.x - static_cast<f32>(x));
            const f32 b = smooth(position.y - static_cast<f32>(z));
            const f32 nearRow = (1.0f - a) * GridValue(seed, x, z) + a * GridValue(seed, x + 1, z);
            const f32 farRow = (1.0f - a) * GridValue(seed, x, z + 1) + a * GridValue(seed, x + 1, z + 1);
            return (1.0f - b) * nearRow + b * farRow;
        }
    } // namespace

    bool AreValid(const MonthNormals& normals, u32 maxDaysInMonth)
    {
        return InRange(normals.MeanTemperatureC, -100.0f, 70.0f) &&
               InRange(normals.MeanMinimumC, -100.0f, normals.MeanTemperatureC) &&
               InRange(normals.MeanMaximumC, normals.MeanTemperatureC, 70.0f) &&
               InRange(normals.PrecipitationMm, 0.0f, 10000.0f) &&
               InRange(normals.WetDays, 0.0f, static_cast<f32>(maxDaysInMonth)) &&
               ((normals.PrecipitationMm <= 0.0f && normals.WetDays <= 0.0f) ||
                (normals.PrecipitationMm >= 0.001f && normals.WetDays >= 0.001f)) &&
               InRange(normals.WindMetresPerSecond, 0.0f, 100.0f) &&
               InRange(normals.RelativeHumidity, 0.0f, 1.0f);
    }

    Day GenerateDay(const MonthNormals& normals, u32 daysInMonth, const Day* previous, bool sameMonth, const DailyRolls& rolls)
    {
        Day day;
        day.TemperatureAnomaly = (previous ? previous->TemperatureAnomaly * kTemperatureMemory : 0.0f) + (2.0f * rolls.Temperature - 1.0f);
        day.SpatialSeed = rolls.SpatialSeed;

        Conditions& station = day.Station;
        station.TemperatureC = normals.MeanTemperatureC + TemperatureSpread(normals) * day.TemperatureAnomaly;
        const bool wet = rolls.Wet < WetProbability(normals, daysInMonth, previous, sameMonth);
        if (wet)
        {
            const f32 expectedWetDays = std::min(normals.WetDays, static_cast<f32>(daysInMonth));
            // A right-skewed amount with expected multiplier 1. The positive
            // floor makes a generated wet day always observably wet.
            station.PrecipitationMm = (normals.PrecipitationMm / expectedWetDays) *
                                      (0.25f + 2.25f * rolls.Amount * rolls.Amount);
        }
        // The long tail represents occasional windy fronts. E[U^11] = 1/12,
        // so the multiplier preserves the mean wind from the table.
        const f32 wind2 = rolls.Wind * rolls.Wind;
        const f32 wind4 = wind2 * wind2;
        const f32 wind8 = wind4 * wind4;
        station.WindMetresPerSecond = normals.WindMetresPerSecond * (0.45f + 6.6f * (wind8 * wind2 * rolls.Wind));
        station.WindDirection = static_cast<u8>(8.0f * rolls.Direction);
        station.RelativeHumidity = std::clamp(normals.RelativeHumidity + (wet ? 0.10f : -0.07f) +
                                                  (rolls.Sky - 0.5f) * 0.12f,
                                              0.0f, 1.0f);
        station.CloudFraction = wet ? 0.72f + 0.28f * rolls.Sky : 0.10f + 0.65f * rolls.Sky;
        return day;
    }

    Forecast ForecastNextDay(const MonthNormals& normals, u32 daysInMonth, const Day& previous, bool sameMonth)
    {
        const f32 spread = TemperatureSpread(normals);
        const f32 center = normals.MeanTemperatureC + spread * (kTemperatureMemory * previous.TemperatureAnomaly);
        return { WetProbability(normals, daysInMonth, &previous, sameMonth), center - 0.8f * spread, center + 0.8f * spread };
    }

    Precipitation Kind(const Conditions& conditions)
    {
        if (conditions.PrecipitationMm <= 0.0f)
            return Precipitation::None;
        if (conditions.TemperatureC <= -1.0f)
            return Precipitation::Snow;
        return conditions.TemperatureC < 2.0f ? Precipitation::Sleet : Precipitation::Rain;
    }

    bool IsValid(const Day& day)
    {
        const Conditions& station = day.Station;
        return InRange(day.TemperatureAnomaly, -2.223f, 2.223f) &&
               InRange(station.TemperatureC, -260.0f, 230.0f) &&
               std::isfinite(station.PrecipitationMm) && station.PrecipitationMm >= 0.0f &&
               InRange(station.RelativeHumidity, 0.0f, 1.0f) &&
               InRange(station.CloudFraction, 0.0f, 1.0f) &&
               InRange(station.WindMetresPerSecond, 0.0f, 705.0f) && station.WindDirection < 8;
    }

    f32 TemperatureAtElevation(f32 temperatureC, f32 aboveStationMetres, f32 lapseCPerKilometre)
    {
        return temperatureC - (aboveStationMetres * 0.001f) * lapseCPerKilometre;
    }

    glm::vec2 WindDirection(u8 direction)
    {
        constexpr f32 d = 0.70710678f;
        constexpr std::array<glm::vec2, 8> kDirections = { glm::vec2{ 0.0f, 1.0f }, { d, d }, { 1.0f, 0.0f }, { d, -d }, { 0.0f, -1.0f }, { -d, -d }, { -1.0f, 0.0f }, { -d, d } };
        return kDirections[direction % kDirections.size()];
    }

    Conditions SampleLocal(const Day& day, glm::vec2 positionMetres, f32 aboveStationMetres, f32 lapseCPerKilometre)
    {
        const f32 pattern = Field(day.SpatialSeed, positionMetres);
        const f32 exposure = Field(day.SpatialSeed ^ 0xA511E9B3u, positionMetres);
        Conditions local = day.Station;
        local.TemperatureC = TemperatureAtElevation(local.TemperatureC + 1.25f * pattern, aboveStationMetres, lapseCPerKilometre);
        local.RelativeHumidity = std::clamp(local.RelativeHumidity - 0.07f * pattern, 0.0f, 1.0f);
        local.WindMetresPerSecond *= 1.0f + 0.3f * exposure + std::clamp(aboveStationMetres * 0.0004f, -0.2f, 0.8f);
        return local;
    }

    bool SetPresentationTarget(WeatherStateComponent& director, const Conditions& conditions)
    {
        const WeatherStateId previousState = director.m_TargetState;
        const Precipitation kind = Kind(conditions);
        WeatherPreset* target = nullptr;
        switch (kind)
        {
            case Precipitation::None:
                director.m_TargetState = conditions.CloudFraction >= 0.5f ? WeatherStateId::Overcast : WeatherStateId::Clear;
                target = director.m_TargetState == WeatherStateId::Overcast ? &director.m_PresetOvercast : &director.m_PresetClear;
                break;
            case Precipitation::Rain:
            case Precipitation::Sleet:
                director.m_TargetState = WeatherStateId::Rain;
                target = &director.m_PresetRain;
                break;
            case Precipitation::Snow:
                director.m_TargetState = WeatherStateId::Snow;
                target = &director.m_PresetSnow;
                break;
        }
        if (!target)
            return false;
        const WeatherPreset previousPreset = *target;
        if (kind == Precipitation::Snow)
            target->PrecipitationKind = WeatherPrecipitationType::Snow;
        else if (kind == Precipitation::Sleet)
            target->PrecipitationKind = WeatherPrecipitationType::Sleet;
        else if (kind == Precipitation::Rain)
            target->PrecipitationKind = WeatherPrecipitationType::Rain;
        target->CloudCoverage = conditions.CloudFraction;
        target->CloudWetness = conditions.RelativeHumidity * conditions.CloudFraction;
        target->SunDimming = 0.6f * conditions.CloudFraction;
        target->WindSpeed = conditions.WindMetresPerSecond;
        target->PrecipitationEnabled = conditions.PrecipitationMm > 0.0f;
        target->PrecipitationIntensity = target->PrecipitationEnabled ? std::clamp(conditions.PrecipitationMm * 0.045f, 0.08f, 1.0f) : 0.0f;
        // This daily rate is a presentation target. The director's seconds
        // are wall time and cannot integrate a simulated day's snow mass.
        target->SnowAccumulationEnabled = false;
        target->SnowAccumulationRate = 0.0f;
        const bool changed = director.m_TargetState != previousState || *target != previousPreset;
        if (changed)
            WeatherSystem::RestartTransition(director);
        return changed;
    }
} // namespace OloEngine::Climate
