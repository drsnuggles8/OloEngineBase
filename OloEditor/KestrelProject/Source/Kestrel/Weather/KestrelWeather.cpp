#include "OloEnginePCH.h"

#include "Kestrel/Weather/KestrelWeather.h"

#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Time/KestrelCalendar.h"
#include "Kestrel/Time/KestrelClock.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Atmosphere/WeatherSystem.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/GameplayChannels.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Serialization/Archive.h"

#include <array>
#include <cmath>
#include <format>
#include <limits>
#include <string>

namespace Kestrel::Weather
{
    using namespace OloEngine;

    namespace
    {
        constexpr std::string_view kDay = "DayStart";
        constexpr std::string_view kKind = "Kind";
        constexpr std::string_view kTemperature = "TemperatureC";
        constexpr std::string_view kPrecipitation = "PrecipitationMm";
        constexpr std::string_view kHumidity = "RelativeHumidity";
        constexpr std::string_view kWind = "WindMetresPerSecond";
        constexpr std::string_view kWindDirection = "WindDirection";
        constexpr std::string_view kCloud = "CloudFraction";
        constexpr std::string_view kHasForecast = "HasForecast";
        constexpr std::string_view kForecastWet = "TomorrowWetProbability";
        constexpr std::string_view kForecastLow = "TomorrowLowTemperatureC";
        constexpr std::string_view kForecastHigh = "TomorrowHighTemperatureC";

        template<typename SceneT>
        auto* FindIn(SceneT& scene)
        {
            auto view = scene.template GetAllEntitiesWith<IDComponent, KestrelWeatherComponent>();
            using Pointer = decltype(&view.template get<KestrelWeatherComponent>(entt::null));
            Pointer found = nullptr;
            u64 lowest = 0;
            for (const auto entity : view)
            {
                const u64 id = static_cast<u64>(view.template get<IDComponent>(entity).ID);
                if (!found || id < lowest)
                {
                    lowest = id;
                    found = &view.template get<KestrelWeatherComponent>(entity);
                }
            }
            return found;
        }

        bool LoadClimate(const Scene& scene, KestrelWeatherComponent& weather)
        {
            if (!weather.TriedClimateLoad)
            {
                std::string reason;
                if (const auto database = Content::ForScene(scene, &reason))
                    weather.Normals = ReadSliceNormals(*database);
                if (!weather.Normals)
                    OLO_CORE_ERROR("[Kestrel] Slice Valley weather needs twelve valid monthly normals. {}", reason);
                weather.TriedClimateLoad = true;
            }
            return weather.Normals.has_value();
        }

        Climate::Conditions SampleWeather(const KestrelWeatherComponent& weather, glm::vec2 worldXZ, f32 elevationMetres)
        {
            return Climate::SampleLocal(weather.Today, worldXZ, elevationMetres - kStationElevationMetres, weather.LapseRateCPerKilometre);
        }

        std::optional<Climate::Forecast> ForecastTomorrow(const KestrelWeatherComponent& weather, const CalendarConfig& config)
        {
            const u64 tomorrow = weather.DayStart + kSecondsPerDay;
            if (!weather.Normals || !IsCalendarConfigUsable(config) || tomorrow > Clock::LastInstant(config))
                return std::nullopt;
            const CalendarDate date = Calendar::DateOf(tomorrow, config);
            auto forecast = Climate::ForecastNextDay((*weather.Normals)[date.Month - 1], Calendar::DaysInMonth(date.Year, date.Month),
                                                     weather.Today, date.Day != 1);
            // Report at the valley floor. Tomorrow's local anomaly has zero
            // expected value and is not included in the station interval.
            const f32 elevation = kValleyFloorMetres - kStationElevationMetres;
            forecast.LowTemperatureC = Climate::TemperatureAtElevation(forecast.LowTemperatureC, elevation, weather.LapseRateCPerKilometre);
            forecast.HighTemperatureC = Climate::TemperatureAtElevation(forecast.HighTemperatureC, elevation, weather.LapseRateCPerKilometre);
            return forecast;
        }

        void PresentWeather(Scene& scene, Timestep)
        {
            auto& views = scene.GetGameState().Views;
            const KestrelWeatherComponent* weather = Find(scene);
            const KestrelClockComponent* clock = Clock::Find(scene);
            if (!weather || !clock || weather->DayStart == kNoWeatherDay)
            {
                if (views.GetRowCount(kView) != 0)
                    (void)views.BeginPublish(kView, 0);
                return;
            }
            const auto base = SampleWeather(*weather, { 0.0f, 0.0f }, kValleyFloorMetres);
            const auto forecast = ForecastTomorrow(*weather, Clock::ConfigOf(*clock));
            const auto matches = [&views]<typename T>(std::string_view name, T value)
            {
                const auto column = views.GetColumn<T>(kView, name);
                return column.size() == 1 && Math::BitwiseEqual(column.front(), value);
            };
            const bool rowCurrent = matches(kDay, weather->DayStart) &&
                                    matches(kTemperature, base.TemperatureC) &&
                                    matches(kHasForecast, forecast ? 1u : 0u) &&
                                    (!forecast || (matches(kForecastWet, forecast->WetProbability) &&
                                                   matches(kForecastLow, forecast->LowTemperatureC) &&
                                                   matches(kForecastHigh, forecast->HighTemperatureC)));
            if (!rowCurrent)
            {
                // Live lapse-rate edits can change the sample and forecast
                // between midnights. Restore also clears any published row.
                auto writer = views.BeginPublish(kView, 1);
                const auto put = [&writer]<typename T>(std::string_view name, T value)
                {
                    if (auto column = writer.Column<T>(name); column.size() == 1)
                        column[0] = value;
                };
                put(kDay, weather->DayStart);
                put(kKind, static_cast<u32>(Climate::Kind(base)));
                put(kTemperature, base.TemperatureC);
                put(kPrecipitation, base.PrecipitationMm);
                put(kHumidity, base.RelativeHumidity);
                put(kWind, base.WindMetresPerSecond);
                put(kWindDirection, WorldWindDirection(base.WindDirection));
                put(kCloud, base.CloudFraction);
                put(kHasForecast, forecast ? 1u : 0u);
                if (forecast)
                {
                    put(kForecastWet, forecast->WetProbability);
                    put(kForecastLow, forecast->LowTemperatureC);
                    put(kForecastHigh, forecast->HighTemperatureC);
                }
            }

            // A director can be enabled or replaced at any time, independently
            // of the daily view. Synchronize its target even on the same day.
            auto directors = scene.GetAllEntitiesWith<WeatherStateComponent>();
            for (const auto entity : directors)
            {
                auto& director = directors.get<WeatherStateComponent>(entity);
                if (!director.m_Enabled)
                    continue;
                const glm::vec2 wind = WorldWindDirection(base.WindDirection);
                const glm::vec3 direction{ wind.x, 0.0f, wind.y };
                auto& windSettings = scene.GetWindSettings();
                const bool changed = Climate::SetPresentationTarget(director, base);
                if (changed || !Math::BitwiseEqual(windSettings.Direction, direction))
                {
                    windSettings.Direction = direction;
                    WeatherSystem::ApplyImmediate(scene);
                }
                break;
            }
        }

        void SerializeWeather(FArchive& ar, KestrelWeatherComponent& weather)
        {
            enum class ClimateMarker : u8
            {
                Pending = 0,
                Loaded = 1,
                Unavailable = 2,
            };
            constexpr u32 kVersion = 1;
            u32 version = kVersion;
            ar << version;
            if (ar.IsLoading() && version != kVersion)
            {
                OLO_CORE_ERROR("[Kestrel] Unsupported weather save block version {} (expected {}).", version, kVersion);
                ar.SetError();
                return;
            }

            ar << weather.LapseRateCPerKilometre << weather.DayStart;
            // The original v1 weather blocks used 0/1 for absent/present.
            // Keep those encodings and use 2 for a failed lookup.
            const auto marker = weather.Normals ? ClimateMarker::Loaded
                                                : (weather.TriedClimateLoad ? ClimateMarker::Unavailable : ClimateMarker::Pending);
            u8 climateMarker = static_cast<u8>(marker);
            ar << climateMarker;
            if (ar.IsLoading())
            {
                const auto loadedMarker = static_cast<ClimateMarker>(climateMarker);
                if (ar.IsError() || climateMarker > static_cast<u8>(ClimateMarker::Unavailable) ||
                    (loadedMarker != ClimateMarker::Loaded && weather.DayStart != kNoWeatherDay))
                {
                    OLO_CORE_ERROR("[Kestrel] The weather save block has an invalid climate marker.");
                    ar.SetError();
                    return;
                }
                weather.Normals.reset();
                if (loadedMarker == ClimateMarker::Loaded)
                    weather.Normals.emplace();
                weather.TriedClimateLoad = loadedMarker != ClimateMarker::Pending;
            }
            if (weather.Normals)
            {
                for (u32 month = 1; month <= 12; ++month)
                {
                    auto& row = (*weather.Normals)[month - 1];
                    ar << row.MeanTemperatureC << row.MeanMinimumC << row.MeanMaximumC << row.PrecipitationMm
                       << row.WetDays << row.WindMetresPerSecond << row.RelativeHumidity;
                    if (ar.IsLoading() && !Climate::AreValid(row, Calendar::DaysInMonth(2000, month)))
                    {
                        OLO_CORE_ERROR("[Kestrel] The weather save block has invalid normals for month {}.", month);
                        ar.SetError();
                        return;
                    }
                }
            }
            if (weather.DayStart != kNoWeatherDay)
            {
                auto& day = weather.Today;
                auto& station = day.Station;
                ar << day.TemperatureAnomaly << day.SpatialSeed << station.TemperatureC << station.PrecipitationMm
                   << station.WindMetresPerSecond << station.RelativeHumidity << station.CloudFraction << station.WindDirection;
            }

            if (ar.IsLoading())
            {
                if (!std::isfinite(weather.LapseRateCPerKilometre) || weather.LapseRateCPerKilometre < 0.0f ||
                    weather.LapseRateCPerKilometre > 15.0f ||
                    (weather.DayStart != kNoWeatherDay &&
                     (weather.DayStart % kSecondsPerDay != 0 || weather.DayStart > Clock::LastInstant({ 1, 1, 1 }) ||
                      !Climate::IsValid(weather.Today))))
                {
                    OLO_CORE_ERROR("[Kestrel] The weather save block contains invalid weather data.");
                    ar.SetError();
                }
            }
        }
    } // namespace

    std::optional<Climate::Normals> ReadSliceNormals(const ContentDatabase& database)
    {
        Climate::Normals normals;
        const auto read = [](const ContentDefinition& def, std::string_view field)
        {
            return static_cast<f32>(def.GetNumber(field).value_or(std::numeric_limits<f64>::quiet_NaN()));
        };
        for (u32 month = 1; month <= 12; ++month)
        {
            const ContentDefinition* def = database.Find(std::format("kestrel.climate.slice_valley.month_{:02}", month));
            if (!def || def->Type.ToView() != Content::kClimateMonth)
                return std::nullopt;
            const Climate::MonthNormals row{
                read(*def, "MeanTemperatureC"), read(*def, "MeanMinimumC"), read(*def, "MeanMaximumC"),
                read(*def, "PrecipitationMm"), read(*def, "WetDays"), read(*def, "WindMetresPerSecond"),
                read(*def, "RelativeHumidity")
            };
            if (!Climate::AreValid(row, Calendar::DaysInMonth(2000, month)))
                return std::nullopt;
            normals[month - 1] = row;
        }
        return normals;
    }

    Climate::DailyRolls DrawDay(KestrelRng& rng)
    {
        return { rng.UniformFloat01(), rng.UniformFloat01(), rng.UniformFloat01(), rng.UniformFloat01(),
                 rng.UniformFloat01(), rng.UniformFloat01(), rng.NextU32() };
    }

    KestrelWeatherComponent* Find(Scene& scene)
    {
        return FindIn(scene);
    }

    const KestrelWeatherComponent* Find(const Scene& scene)
    {
        return FindIn(scene);
    }

    void OpenDay(Scene& scene, KestrelWeatherComponent& weather, const CalendarConfig& config, u64 dayStart)
    {
        if (!LoadClimate(scene, weather) || weather.DayStart == dayStart)
            return;
        const CalendarDate date = Calendar::DateOf(dayStart, config);
        KestrelRng& rng = Simulation::Rng(scene, RngDomain::Weather);
        const Climate::Day* previous = weather.DayStart == kNoWeatherDay ? nullptr : &weather.Today;
        weather.Today = Climate::GenerateDay((*weather.Normals)[date.Month - 1], Calendar::DaysInMonth(date.Year, date.Month),
                                             previous, date.Day != 1, DrawDay(rng));
        weather.DayStart = dayStart;
    }

    std::optional<Climate::Conditions> Sample(const Scene& scene, glm::vec2 worldXZ, f32 elevationMetres)
    {
        if (const auto* weather = Find(scene); weather && weather->DayStart != kNoWeatherDay && std::isfinite(elevationMetres))
            return SampleWeather(*weather, worldXZ, elevationMetres);
        return std::nullopt;
    }

    glm::vec2 WorldWindDirection(u8 direction)
    {
        const auto compass = Climate::WindDirection(direction);
        return { compass.x, -compass.y }; // Slice Valley's +X is east and -Z is north.
    }

    Clock::SceneListener ClockListener()
    {
        static constexpr std::array writes{ kChannel };
        static constexpr std::array domains{ RngDomain::Weather };
        return {
            .Name = "Weather",
            .Writes = writes,
            .RngDomains = domains,
            .Prepare = [](Scene& scene, const CalendarConfig& config, const ClockState& state)
            {
                // Restore the last delivered day. The clock may be paused at
                // a month boundary whose incoming day is still pending.
                if (auto* weather = Find(scene); weather && state.StartDelivered)
                    OpenDay(scene, *weather, config, state.CalendarCursor - state.CalendarCursor % kSecondsPerDay); },
            .Event = [](Scene& scene, const CalendarConfig& config, ClockState&, const ClockEvent& event)
            {
                if (event.Class == ClockEventClass::Day && event.Sequence == 0)
                {
                    if (auto* weather = Find(scene))
                        OpenDay(scene, *weather, config, event.Due);
                } },
        };
    }

    void Register(GameModuleRegistry& registry)
    {
        registry.SetSaveGameSerializer<KestrelWeatherComponent>(&SerializeWeather);
        registry.AddSystem("Kestrel.WeatherPresentation", &PresentWeather)
            .Reads(kChannel)
            .Reads(Clock::kClockChannel)
            .Writes(GameplayChannel::kWeather)
            .Writes("Kestrel.WeatherPresentation");
        registry.AddStateView({ std::string(kView),
                                {
                                    { std::string(kDay), GameViewColumnType::U64 },
                                    { std::string(kKind), GameViewColumnType::U32 },
                                    { std::string(kTemperature), GameViewColumnType::F32 },
                                    { std::string(kPrecipitation), GameViewColumnType::F32 },
                                    { std::string(kHumidity), GameViewColumnType::F32 },
                                    { std::string(kWind), GameViewColumnType::F32 },
                                    { std::string(kWindDirection), GameViewColumnType::Vec2 },
                                    { std::string(kCloud), GameViewColumnType::F32 },
                                    { std::string(kHasForecast), GameViewColumnType::U32 },
                                    { std::string(kForecastWet), GameViewColumnType::F32 },
                                    { std::string(kForecastLow), GameViewColumnType::F32 },
                                    { std::string(kForecastHigh), GameViewColumnType::F32 },
                                } });
    }
} // namespace Kestrel::Weather
