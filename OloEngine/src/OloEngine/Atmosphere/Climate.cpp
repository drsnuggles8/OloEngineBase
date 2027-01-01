#include "OloEnginePCH.h"

#include "OloEngine/Atmosphere/Climate.h"

#include "OloEngine/Atmosphere/WeatherSystem.h"
#include "OloEngine/Scene/Components.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace OloEngine::Climate
{
    namespace
    {
        constexpr f32 kWetMemory = 0.25f;
        constexpr f32 kSeasonalPrecipitationAmplitude = 0.48f;
        constexpr f32 kTemperatureAnomalyRange = 1.0f / (1.0f - kTemperatureMemory);
        constexpr f32 kMaxTemperatureAnomaly = kTemperatureAnomalyRange + 0.001f;
        // The normals scale the amount of a wet day by whether it is colder than this.
        constexpr f32 kSnowTemperatureC = -1.0f;

        bool InRange(f32 value, f32 low, f32 high)
        {
            return std::isfinite(value) && value >= low && value <= high;
        }

        f32 Mix(f32 low, f32 high, f32 weight)
        {
            return low + (high - low) * weight;
        }

        // Exact at both ends for a weight clamped to [0, 1]: weight 1 returns
        // `high` even when `low` is far larger, where Mix's subtraction would
        // round a small summit amount away. Only for clamped weights; Mix keeps
        // the unclamped temperature extrapolation.
        f32 MixClampedEndpoints(f32 low, f32 high, f32 weight)
        {
            return low * (1.0f - weight) + high * weight;
        }

        f32 AltitudeWeight(const RegionalNormals& normals, f32 altitudeMetres)
        {
            // Permit bounded temperature extrapolation around the two stations.
            return std::clamp((altitudeMetres - normals.Valley.AltitudeMetres) /
                                  (normals.Summit.AltitudeMetres - normals.Valley.AltitudeMetres),
                              -0.5f, 1.5f);
        }

        f32 WetProbability(const MonthNormals& normals, u32 daysInMonth, const Conditions* previous, bool sameMonth)
        {
            const f32 base = std::min(normals.WetDays / static_cast<f32>(daysInMonth), 1.0f);
            if (!previous || !sameMonth || base <= 0.0f || base >= 1.0f)
                return base;
            // Persisting or redrawing the wet state preserves its monthly frequency.
            const f32 wasWet = previous->PrecipitationMm > 0.0f ? 1.0f : 0.0f;
            return Mix(base, wasWet, kWetMemory);
        }

        f32 SignedUniform(f32 value)
        {
            return 2.0f * value - 1.0f;
        }

        f32 IndependentWeight(const MonthNormals& summit)
        {
            return std::sqrt(1.0f - summit.SharedTemperatureWeight * summit.SharedTemperatureWeight);
        }

        u8 RollDirection(const StationNormals& station, f32 roll, const Day* previous, bool wet)
        {
            const bool wasWet = previous && previous->Summit.PrecipitationMm > 0.0f;
            const f32 persist = previous ? (wasWet == wet ? 0.65f : 0.25f) : 0.0f;
            if (roll < persist)
                return previous->Station.WindDirection;

            // A station reports where wind comes from. The engine needs travel.
            const auto& cdf = wet ? station.WetWind : station.DryWind;
            const f32 percentile = (roll - persist) / (1.0f - persist) * 100.0f;
            const auto sector = std::ranges::upper_bound(cdf, percentile, {}, [](u8 cutoff)
                                                         { return static_cast<f32>(cutoff); }) -
                                cdf.begin();
            return static_cast<u8>((sector + 4) % 8);
        }

        f32 GustRatio(const StationNormals& station, const DailyRolls& rolls)
        {
            return std::max(1.0f, station.GustFactor * (0.75f + 0.5f * rolls.Gust));
        }

        Conditions GenerateStation(const StationNormals& station, u32 month, u32 daysInMonth, f32 dailyTemperature,
                                   const Day& day, bool wet, const DailyRolls& rolls)
        {
            const auto& normals = station.Months[month];
            Conditions conditions;
            conditions.TemperatureC = normals.MeanTemperatureC + normals.DailyTemperatureAmplitudeC * dailyTemperature +
                                      normals.SeasonalTemperatureAmplitudeC * day.SeasonalTemperatureAnomaly;
            conditions.TemperatureC += normals.WetTemperatureContrastC * ((wet ? 1.0f : 0.0f) - WetProbability(normals, daysInMonth, nullptr, false));
            if (wet)
            {
                conditions.TemperatureC += normals.AmountTemperatureContrastC * (rolls.Amount - 0.5f);
                const f32 wetDays = std::min(normals.WetDays, static_cast<f32>(daysInMonth));
                const f32 phaseScale = conditions.TemperatureC <= kSnowTemperatureC ? normals.ColdPrecipitationScale : normals.WarmPrecipitationScale;
                conditions.PrecipitationMm = (normals.PrecipitationMm / wetDays) *
                                             (0.25f + 2.25f * rolls.Amount * rolls.Amount) *
                                             (1.0f + kSeasonalPrecipitationAmplitude * day.SeasonalPrecipitationAnomaly) * phaseScale;
            }
            // E[0.35 + 1.95 U^2] = 1. Both stations share the front's wind.
            conditions.WindMetresPerSecond = normals.WindMetresPerSecond * (0.35f + 1.95f * rolls.Wind * rolls.Wind);
            conditions.GustMetresPerSecond = conditions.WindMetresPerSecond * GustRatio(station, rolls);
            conditions.RelativeHumidity = std::clamp(normals.RelativeHumidity + (wet ? 0.10f : -0.07f) +
                                                         (rolls.Sky - 0.5f) * 0.12f,
                                                     0.0f, 1.0f);
            conditions.CloudFraction = wet ? 0.72f + 0.28f * rolls.Sky : 0.10f + 0.65f * rolls.Sky;
            return conditions;
        }

        // The amount roll that gives this much water on a wet day of the month.
        f32 AmountRoll(const MonthNormals& normals, u32 daysInMonth, f32 precipitationMm, f32 temperatureC)
        {
            const f32 wetDays = std::min(normals.WetDays, static_cast<f32>(daysInMonth));
            const f32 phaseScale = temperatureC <= kSnowTemperatureC ? normals.ColdPrecipitationScale : normals.WarmPrecipitationScale;
            if (wetDays <= 0.0f || normals.PrecipitationMm <= 0.0f || phaseScale <= 0.0f)
                return 0.5f;
            const f32 amount = precipitationMm * wetDays / (normals.PrecipitationMm * phaseScale);
            return std::sqrt(std::clamp((amount - 0.25f) / 2.25f, 0.0f, 1.0f));
        }

        // The daily anomaly that makes the model give the measured temperature, in the range
        // the model itself reaches. Empty where the temperature does not vary from day to day.
        std::optional<f32> TemperatureAnomalyOf(const StationNormals& station, u32 month, u32 daysInMonth, const Day& day,
                                                bool wet, const DailyRolls& rolls, const std::optional<f32>& temperatureC)
        {
            const f32 amplitude = station.Months[month].DailyTemperatureAmplitudeC;
            if (!temperatureC || amplitude <= 0.0f)
                return std::nullopt;
            const f32 expected = GenerateStation(station, month, daysInMonth, 0.0f, day, wet, rolls).TemperatureC;
            return std::clamp((*temperatureC - expected) / amplitude, -kTemperatureAnomalyRange, kTemperatureAnomalyRange);
        }

        void ApplyMeasurements(Conditions& conditions, const StationObservation& measured, const StationNormals& station,
                               const DailyRolls& rolls)
        {
            conditions.TemperatureC = measured.TemperatureC.value_or(conditions.TemperatureC);
            if (measured.PrecipitationMm)
                conditions.PrecipitationMm = std::max(0.0f, *measured.PrecipitationMm);
            if (measured.RelativeHumidity)
                conditions.RelativeHumidity = std::clamp(*measured.RelativeHumidity, 0.0f, 1.0f);
            if (measured.CloudFraction)
                conditions.CloudFraction = std::clamp(*measured.CloudFraction, 0.0f, 1.0f);
            if (measured.WindMetresPerSecond)
            {
                conditions.WindMetresPerSecond = std::max(0.0f, *measured.WindMetresPerSecond);
                conditions.GustMetresPerSecond = conditions.WindMetresPerSecond * GustRatio(station, rolls);
            }
            if (measured.GustMetresPerSecond)
            {
                // A day's strongest gust is never below its mean wind. Correct the value that was not measured.
                conditions.GustMetresPerSecond = std::max(0.0f, *measured.GustMetresPerSecond);
                if (measured.WindMetresPerSecond)
                    conditions.GustMetresPerSecond = std::max(conditions.GustMetresPerSecond, conditions.WindMetresPerSecond);
                else
                    conditions.WindMetresPerSecond = std::min(conditions.WindMetresPerSecond, conditions.GustMetresPerSecond);
            }
        }

        // The central 80% half-width of a sum of two independent symmetric
        // uniforms. The tail is trapezoidal, reducing to uniform at b = 0.
        f32 ForecastWidth(f32 first, f32 second)
        {
            const f32 a = std::max(std::abs(first), std::abs(second));
            const f32 b = std::min(std::abs(first), std::abs(second));
            return b <= 0.2f * a ? 0.8f * a : a + b - std::sqrt(0.8f * a * b);
        }

        bool AreValid(const Conditions& conditions)
        {
            return InRange(conditions.TemperatureC, -470.0f, 440.0f) &&
                   InRange(conditions.PrecipitationMm, 0.0f, 148'000'016.0f) &&
                   InRange(conditions.RelativeHumidity, 0.0f, 1.0f) &&
                   InRange(conditions.CloudFraction, 0.0f, 1.0f) &&
                   InRange(conditions.WindMetresPerSecond, 0.0f, 231.0f) &&
                   InRange(conditions.GustMetresPerSecond, conditions.WindMetresPerSecond, 2900.0f) &&
                   conditions.WindDirection < 8;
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
               InRange(normals.RelativeHumidity, 0.0f, 1.0f) &&
               InRange(normals.DailyTemperatureAmplitudeC, 0.0f, 60.0f) &&
               InRange(normals.SeasonalTemperatureAmplitudeC, 0.0f, 30.0f) &&
               InRange(normals.SharedTemperatureWeight, 0.0f, 1.0f) &&
               InRange(normals.WetTemperatureContrastC, -20.0f, 20.0f) &&
               InRange(normals.AmountTemperatureContrastC, -20.0f, 20.0f) &&
               InRange(normals.ColdPrecipitationScale, 0.01f, 4.0f) && InRange(normals.WarmPrecipitationScale, 0.01f, 4.0f);
    }

    bool AreValid(const RegionalNormals& normals)
    {
        constexpr std::array monthLengths{ 31u, 29u, 31u, 30u, 31u, 30u, 31u, 31u, 30u, 31u, 30u, 31u };
        if (!InRange(normals.Valley.AltitudeMetres, -12000.0f, 12000.0f) ||
            !InRange(normals.Summit.AltitudeMetres, normals.Valley.AltitudeMetres + 1.0f, 12000.0f))
            return false;
        for (const auto* station : { &normals.Valley, &normals.Summit })
        {
            if (!InRange(station->GustFactor, 1.0f, 10.0f) ||
                !std::ranges::is_sorted(station->DryWind) || station->DryWind.back() != 100 ||
                !std::ranges::is_sorted(station->WetWind) || station->WetWind.back() != 100)
                return false;
            for (u32 month = 0; month < monthLengths.size(); ++month)
            {
                if (!AreValid(station->Months[month], monthLengths[month]))
                    return false;
            }
        }
        return true;
    }

    Day GenerateDay(const RegionalNormals& normals, u32 month, u32 daysInMonth, const Day* previous,
                    bool sameMonth, bool newSeason, const DailyRolls& rolls)
    {
        Day day;
        day.TemperatureAnomaly = (previous ? previous->TemperatureAnomaly * kTemperatureMemory : 0.0f) + SignedUniform(rolls.Temperature);
        day.SummitTemperatureAnomaly = (previous ? previous->SummitTemperatureAnomaly * kTemperatureMemory : 0.0f) + SignedUniform(rolls.SummitTemperature);
        day.SeasonalTemperatureAnomaly = previous && !newSeason ? previous->SeasonalTemperatureAnomaly : SignedUniform(rolls.SeasonalTemperature);
        day.SeasonalPrecipitationAnomaly = previous && !newSeason ? previous->SeasonalPrecipitationAnomaly : SignedUniform(rolls.SeasonalPrecipitation);
        day.PrecipitationStartHour = static_cast<u8>(24.0f * rolls.PrecipitationWindow);
        day.PrecipitationHours = static_cast<u8>(3.0f + 15.0f * rolls.Amount);
        const auto& valley = normals.Valley.Months[month];
        const auto& summit = normals.Summit.Months[month];
        const bool valleyWet = rolls.Wet < WetProbability(valley, daysInMonth, previous ? &previous->Station : nullptr, sameMonth);
        const bool summitWet = rolls.Wet < WetProbability(summit, daysInMonth, previous ? &previous->Summit : nullptr, sameMonth);
        const f32 summitAnomaly = summit.SharedTemperatureWeight * day.TemperatureAnomaly + IndependentWeight(summit) * day.SummitTemperatureAnomaly;
        day.Station = GenerateStation(normals.Valley, month, daysInMonth, day.TemperatureAnomaly, day, valleyWet, rolls);
        day.Summit = GenerateStation(normals.Summit, month, daysInMonth, summitAnomaly, day, summitWet, rolls);
        day.Station.WindDirection = day.Summit.WindDirection = RollDirection(normals.Summit, rolls.Direction, previous, summitWet);
        return day;
    }

    Day CompleteDay(const RegionalNormals& normals, u32 month, u32 daysInMonth, const Day* previous,
                    bool sameMonth, const DailyRolls& rolls, const Observation& measured)
    {
        const auto& valley = normals.Valley.Months[month];
        const auto& summit = normals.Summit.Months[month];
        const f32 valleyChance = WetProbability(valley, daysInMonth, previous ? &previous->Station : nullptr, sameMonth);
        const f32 summitChance = WetProbability(summit, daysInMonth, previous ? &previous->Summit : nullptr, sameMonth);
        const auto& valleyWater = measured.Station.PrecipitationMm;
        const auto& summitWater = measured.Summit.PrecipitationMm;

        // Both stations compare the same wet roll. Move it to the side of the measured
        // station's chance that its measurement calls for, then compare the other one.
        DailyRolls drawn = rolls;
        if (valleyWater || summitWater)
        {
            const bool wet = (valleyWater ? *valleyWater : *summitWater) > 0.0f;
            const f32 chance = valleyWater ? valleyChance : summitChance;
            drawn.Wet = wet ? rolls.Wet * chance : chance + rolls.Wet * (1.0f - chance);
        }
        const bool valleyWet = valleyWater ? *valleyWater > 0.0f : drawn.Wet < valleyChance;
        const bool summitWet = summitWater ? *summitWater > 0.0f : drawn.Wet < summitChance;
        // The summit's anomaly is shared * valley + own * independent, where shared² + own² = 1.
        const f32 shared = summit.SharedTemperatureWeight;
        const f32 own = IndependentWeight(summit);
        const f32 valleyDraw = (previous ? previous->TemperatureAnomaly * kTemperatureMemory : 0.0f) + SignedUniform(drawn.Temperature);
        const f32 summitDraw = (previous ? previous->SummitTemperatureAnomaly * kTemperatureMemory : 0.0f) + SignedUniform(drawn.SummitTemperature);

        Day day;
        // The two anomalies follow the measured temperatures. They depend on the storm's amount.
        const auto setAnomalies = [&]
        {
            const auto valleyMeasured = TemperatureAnomalyOf(normals.Valley, month, daysInMonth, day, valleyWet, drawn, measured.Station.TemperatureC);
            const auto summitMeasured = TemperatureAnomalyOf(normals.Summit, month, daysInMonth, day, summitWet, drawn, measured.Summit.TemperatureC);
            f32 valleyAnomaly = valleyMeasured.value_or(valleyDraw);
            f32 independent = summitDraw;
            if (summitMeasured && valleyMeasured)
            {
                if (own > 0.0f)
                    independent = (*summitMeasured - shared * valleyAnomaly) / own;
            }
            else if (summitMeasured)
            {
                // Turn the draw around the measured sum: the sum is exact and the
                // valley keeps its usual correlation with the summit.
                valleyAnomaly = shared * *summitMeasured + own * valleyDraw;
                independent = own * *summitMeasured - shared * valleyDraw;
            }
            day.TemperatureAnomaly = std::clamp(valleyAnomaly, -kTemperatureAnomalyRange, kTemperatureAnomalyRange);
            day.SummitTemperatureAnomaly = std::clamp(independent, -kTemperatureAnomalyRange, kTemperatureAnomalyRange);
        };
        const auto temperatureOf = [&](const StationNormals& station, const StationObservation& observed, f32 anomaly)
        {
            return observed.TemperatureC ? *observed.TemperatureC : GenerateStation(station, month, daysInMonth, anomaly, day, true, drawn).TemperatureC;
        };

        // The amount follows from the measured water and whether it fell as snow. A temperature nobody
        // measured is estimated with the drawn amount, from what the other station measured.
        setAnomalies();
        const f32 valleyAmount = valleyWater && valleyWet
                                     ? AmountRoll(valley, daysInMonth, *valleyWater, temperatureOf(normals.Valley, measured.Station, day.TemperatureAnomaly))
                                     : 0.0f;
        const f32 summitAmount = summitWater && summitWet
                                     ? AmountRoll(summit, daysInMonth, *summitWater,
                                                  temperatureOf(normals.Summit, measured.Summit, shared * day.TemperatureAnomaly + own * day.SummitTemperatureAnomaly))
                                     : 0.0f;
        if ((valleyWater && valleyWet) || (summitWater && summitWet))
        {
            // The larger of the two storms sets how long it lasts.
            drawn.Amount = std::max(valleyAmount, summitAmount);
            setAnomalies();
        }
        day.PrecipitationStartHour = static_cast<u8>(24.0f * drawn.PrecipitationWindow);
        day.PrecipitationHours = static_cast<u8>(3.0f + 15.0f * drawn.Amount);

        day.Station = GenerateStation(normals.Valley, month, daysInMonth, day.TemperatureAnomaly, day, valleyWet, drawn);
        day.Summit = GenerateStation(normals.Summit, month, daysInMonth, shared * day.TemperatureAnomaly + own * day.SummitTemperatureAnomaly,
                                     day, summitWet, drawn);
        ApplyMeasurements(day.Station, measured.Station, normals.Valley, drawn);
        ApplyMeasurements(day.Summit, measured.Summit, normals.Summit, drawn);
        day.Station.WindDirection = day.Summit.WindDirection =
            measured.WindDirection ? static_cast<u8>(*measured.WindDirection % 8)
                                   : RollDirection(normals.Summit, drawn.Direction, previous, summitWet);
        return day;
    }

    Forecast ForecastNextDay(const RegionalNormals& normals, u32 month, u32 daysInMonth, const Day& previous,
                             bool sameMonth, bool newSeason, f32 altitudeMetres)
    {
        const auto& valley = normals.Valley.Months[month];
        const auto& summit = normals.Summit.Months[month];
        const f32 weight = AltitudeWeight(normals, altitudeMetres);
        const f32 common = Mix(valley.DailyTemperatureAmplitudeC, summit.DailyTemperatureAmplitudeC * summit.SharedTemperatureWeight, weight);
        const f32 independent = weight * summit.DailyTemperatureAmplitudeC * IndependentWeight(summit);
        const f32 seasonal = Mix(valley.SeasonalTemperatureAmplitudeC, summit.SeasonalTemperatureAmplitudeC, weight);
        const f32 lowWet = WetProbability(valley, daysInMonth, &previous.Station, sameMonth);
        const f32 highWet = WetProbability(summit, daysInMonth, &previous.Summit, sameMonth);
        const f32 center = Mix(valley.MeanTemperatureC, summit.MeanTemperatureC, weight) +
                           kTemperatureMemory * (common * previous.TemperatureAnomaly + independent * previous.SummitTemperatureAnomaly) +
                           Mix(valley.WetTemperatureContrastC * (lowWet - WetProbability(valley, daysInMonth, nullptr, false)),
                               summit.WetTemperatureContrastC * (highWet - WetProbability(summit, daysInMonth, nullptr, false)), weight) +
                           (newSeason ? 0.0f : seasonal * previous.SeasonalTemperatureAnomaly);
        const f32 width = ForecastWidth(common, independent);
        // Both stations compare the same wet roll and share the amount roll.
        // Account for their covariance when combining those two sources of
        // temperature uncertainty with the regional innovation interval.
        const f32 bothWet = std::min(lowWet, highWet);
        const f32 lowContrast = (1.0f - weight) * valley.WetTemperatureContrastC;
        const f32 highContrast = weight * summit.WetTemperatureContrastC;
        const f32 wetVariance = lowContrast * lowContrast * lowWet * (1.0f - lowWet) +
                                highContrast * highContrast * highWet * (1.0f - highWet) +
                                2.0f * lowContrast * highContrast * (bothWet - lowWet * highWet);
        const f32 lowAmount = (1.0f - weight) * valley.AmountTemperatureContrastC;
        const f32 highAmount = weight * summit.AmountTemperatureContrastC;
        const f32 amountVariance = (lowAmount * lowAmount * lowWet + highAmount * highAmount * highWet +
                                    2.0f * lowAmount * highAmount * bothWet) /
                                   12.0f;
        const f32 seasonWidth = newSeason ? 0.8f * seasonal : 0.0f;
        constexpr f32 central80GaussianQuantileSquared = 1.64237f;
        const f32 halfWidth = std::sqrt(width * width + seasonWidth * seasonWidth +
                                        central80GaussianQuantileSquared * std::max(0.0f, wetVariance + amountVariance));
        // Both stations compare the same roll. Any positive interpolation
        // weight between endpoints gives precipitation if either endpoint does.
        const f32 wet = weight <= 0.0f ? lowWet : (weight >= 1.0f ? highWet : std::max(lowWet, highWet));
        return { wet, center - halfWidth, center + halfWidth };
    }

    f32 WetBulbC(const Conditions& conditions, f32 pressureKPa)
    {
        // Solve FAO-56 equations 11 and 15 for the wet bulb. The left side
        // increases strictly, and saturation puts the root at the dry bulb.
        // https://www.fao.org/4/X0490E/x0490e07.htm
        // The simulation permits extreme cold. Extend the zero-pressure
        // limit below the formula's pole instead of crossing it.
        const auto saturation = [](f64 c)
        { return c <= -237.3 ? 0.0 : 0.6108 * std::exp(17.27 * c / (c + 237.3)); };
        const f64 dry = conditions.TemperatureC;
        const f64 vapour = saturation(dry) * std::clamp(conditions.RelativeHumidity, 0.0f, 1.0f);
        const f64 coefficient = 0.000662 * pressureKPa;
        f64 low = std::min(-110.0, dry - 10.0);
        f64 high = dry;
        for (i32 i = 0; i < 24; ++i)
        {
            const f64 wet = (low + high) * 0.5;
            if (saturation(wet) - coefficient * (dry - wet) < vapour)
                low = wet;
            else
                high = wet;
        }
        return static_cast<f32>(high);
    }

    Precipitation Kind(const Conditions& conditions)
    {
        if (conditions.PrecipitationMm <= 0.0f)
            return Precipitation::None;
        if (conditions.TemperatureC <= kAllSnowC)
            return Precipitation::Snow;
        return conditions.TemperatureC < kAllRainC ? Precipitation::Sleet : Precipitation::Rain;
    }

    bool IsValid(const Day& day)
    {
        return AreValid(day.Station) && AreValid(day.Summit) && day.Station.WindDirection == day.Summit.WindDirection &&
               InRange(day.TemperatureAnomaly, -kMaxTemperatureAnomaly, kMaxTemperatureAnomaly) &&
               InRange(day.SummitTemperatureAnomaly, -kMaxTemperatureAnomaly, kMaxTemperatureAnomaly) &&
               InRange(day.SeasonalTemperatureAnomaly, -1.0f, 1.0f) &&
               InRange(day.SeasonalPrecipitationAnomaly, -1.0f, 1.0f) &&
               day.PrecipitationStartHour < 24 && day.PrecipitationHours > 0 && day.PrecipitationHours <= 24;
    }

    glm::vec2 WindDirection(u8 direction)
    {
        constexpr f32 d = 0.70710678f;
        constexpr std::array<glm::vec2, 8> kDirections = { glm::vec2{ 0.0f, 1.0f }, { d, d }, { 1.0f, 0.0f }, { d, -d }, { 0.0f, -1.0f }, { -d, -d }, { -1.0f, 0.0f }, { -d, d } };
        return kDirections[direction % kDirections.size()];
    }

    Conditions SampleLocal(const Day& day, const RegionalNormals& normals, f32 altitudeMetres,
                           const Microclimate& terrain, glm::vec2 windDirection)
    {
        const f32 altitudeWeight = AltitudeWeight(normals, altitudeMetres);
        const f32 weight = std::clamp(altitudeWeight, 0.0f, 1.0f);
        const auto& low = day.Station;
        const auto& high = day.Summit;
        const f32 cloud = Mix(low.CloudFraction, high.CloudFraction, weight);
        const f32 windward = -glm::dot(windDirection, terrain.Downslope);
        const f32 exposure = 1.0f + 0.45f * terrain.RidgeExposure + 0.20f * windward;
        return {
            Mix(low.TemperatureC, high.TemperatureC, altitudeWeight) - 2.0f * terrain.ColdPool * (1.0f - cloud),
            std::max(0.0f, MixClampedEndpoints(low.PrecipitationMm, high.PrecipitationMm, weight)),
            Mix(low.WindMetresPerSecond, high.WindMetresPerSecond, weight) * exposure,
            Mix(low.RelativeHumidity, high.RelativeHumidity, weight),
            cloud,
            low.WindDirection,
            Mix(low.GustMetresPerSecond, high.GustMetresPerSecond, weight) * exposure,
        };
    }

    Hour AtHour(const Day& day, u32 hour, const RegionalNormals& normals, u32 month, f32 altitudeMetres,
                EphemerisInputs solar, const Microclimate& terrain, glm::vec2 windDirection)
    {
        return SampleHour(day, PrepareHour(hour, solar), normals, month, altitudeMetres, terrain, windDirection);
    }

    HourFrame PrepareHour(u32 hour, const EphemerisInputs& solar)
    {
        hour %= 24;
        // Cooper declination and hour angle as in Ephemeris. Work directly
        // in Cartesian coordinates to avoid the atan2/asin round trip. Round
        // the double precision basis once before any authoritative cell math.
        constexpr f64 pi = std::numbers::pi;
        constexpr f64 rad = pi / 180.0;
        const auto day = ((solar.DayOfYear % 365 + 364) % 365) + 1;
        const f64 delta = -23.44 * rad * std::cos(2.0 * pi * (day + 10) / 365.0);
        const f64 lat = (std::isfinite(solar.LatitudeDegrees) ? std::clamp(solar.LatitudeDegrees, -89.9f, 89.9f) : 48.0f) * rad;
        const f64 yaw = (std::isfinite(solar.NorthOffsetDegrees) ? solar.NorthOffsetDegrees : 0.0f) * rad;
        const f64 angle = (static_cast<f64>(hour) - 11.5) * 15.0 * rad;
        const f64 east = std::sin(angle) * std::cos(delta) * (solar.MirrorAzimuth ? 1.0 : -1.0);
        const f64 north = std::sin(delta) * std::cos(lat) - std::cos(angle) * std::cos(delta) * std::sin(lat);
        const f64 up = std::sin(delta) * std::sin(lat) + std::cos(angle) * std::cos(delta) * std::cos(lat);
        const glm::vec3 sun{ static_cast<f32>(east * std::cos(yaw) + north * std::sin(yaw)), static_cast<f32>(up),
                             static_cast<f32>(north * std::cos(yaw) - east * std::sin(yaw)) };
        // Half-cosines from the 06:00 minimum to the 15:00 maximum, then
        // back. Each arc has a zero mean, even over discrete hourly samples.
        const u32 afterMinimum = (hour + 18) % 24;
        const f64 phase = afterMinimum <= 9 ? afterMinimum / 9.0 : 1.0 + (afterMinimum - 9) / 15.0;
        return { sun, static_cast<f32>(-0.5 * std::cos(pi * phase)), hour };
    }

    Hour SampleHour(const Day& day, const HourFrame& frame, const RegionalNormals& normals, u32 month,
                    f32 altitudeMetres, const Microclimate& terrain, glm::vec2 windDirection)
    {
        return SampleHour(day, frame, PrepareSite(day, normals, month, altitudeMetres, terrain, windDirection));
    }

    SiteDay PrepareSite(const Day& day, const RegionalNormals& normals, u32 month, f32 altitudeMetres,
                        const Microclimate& terrain, glm::vec2 windDirection)
    {
        const auto& valley = normals.Valley.Months[month];
        const auto& summit = normals.Summit.Months[month];
        const f32 weight = std::clamp(AltitudeWeight(normals, altitudeMetres), 0.0f, 1.0f);
        const f32 spread = Mix(valley.MeanMaximumC - valley.MeanMinimumC, summit.MeanMaximumC - summit.MeanMinimumC, weight);
        return { SampleLocal(day, normals, altitudeMetres, terrain, windDirection), spread,
                 glm::normalize(glm::vec3{ terrain.Downslope.x, 1.0f, terrain.Downslope.y }) };
    }

    Hour SampleHour(const Day& day, const HourFrame& frame, const SiteDay& site)
    {
        auto conditions = site.Weather;
        conditions.TemperatureC += site.TemperatureSpread * frame.TemperatureWave;
        const u32 afterPrecipitationStart = (frame.HourOfDay + 24 - day.PrecipitationStartHour) % 24;
        conditions.PrecipitationMm = afterPrecipitationStart < day.PrecipitationHours ? conditions.PrecipitationMm / static_cast<f32>(day.PrecipitationHours) : 0.0f;
        const auto& sun = frame.Sun;
        const f32 radiation = sun.y > 0.0f ? std::max(0.0f, glm::dot(sun, site.Normal)) * (1.0f - 0.75f * conditions.CloudFraction) : 0.0f;
        return { conditions, radiation };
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
        // A closed cover keeps the whole sun and all of the blue sky from the ground.
        // A few clouds keep little: their shadows are drawn one by one.
        target->SunDimming = conditions.CloudFraction * conditions.CloudFraction;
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
