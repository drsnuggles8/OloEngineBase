#include "OloEnginePCH.h"

#include "Kestrel/Weather/KestrelWeather.h"

#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Time/KestrelCalendar.h"
#include "Kestrel/Time/KestrelClock.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelGeoReference.h"
#include "Kestrel/Weather/KestrelMicroclimate.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"
#include "Kestrel/Weather/KestrelWeatherSource.h"

#include "OloEngine/Atmosphere/WeatherSystem.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/GameplayChannels.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Serialization/Archive.h"
#include "OloEngine/Wind/WindField.h"

#include <algorithm>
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
        constexpr std::string_view kGust = "GustMetresPerSecond";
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

        bool LoadClimate(Scene& scene, KestrelWeatherComponent& weather)
        {
            if (!weather.TriedClimateLoad)
            {
                std::string reason;
                if (const auto database = Content::ForScene(scene, &reason))
                    weather.Normals = ReadSliceNormals(*database);
                if (!weather.Normals)
                    OLO_CORE_ERROR("[Kestrel] Slice Valley weather needs two stations with twelve valid monthly normals each. {}", reason);
                if (weather.Normals)
                {
                    GeoReference::PinAuthoredOrigin(scene);
                    if (const auto geo = GeoReference::Find(scene))
                        weather.Microclimate = BakeMicroclimate(scene, *geo);
                }
                weather.TriedClimateLoad = true;
            }
            return weather.Normals.has_value();
        }

        Climate::Microclimate LocalTerrain(const KestrelWeatherComponent& weather, glm::vec2 absoluteXZ)
        {
            if (weather.Microclimate)
            {
                if (const auto terrain = SampleMicroclimate(*weather.Microclimate, absoluteXZ))
                    return terrain->Local;
            }
            return {};
        }

        Climate::Conditions SampleWeather(const Scene& scene, const KestrelWeatherComponent& weather, const GeoReference::Frame& geo, glm::vec3 worldPosition)
        {
            const auto wind = geo.CompassToWorld(Climate::WindDirection(weather.Today.Station.WindDirection));
            const auto absolute = scene.RebasedToAbsolute(worldPosition);
            const f32 altitude = geo.WorldYToAltitude(worldPosition.y);
            auto conditions = Climate::SampleLocal(weather.Today, *weather.Normals, altitude, LocalTerrain(weather, { absolute.x, absolute.z }), wind);
            conditions.PrecipitationMm *= PrecipitationScale(altitude, weather.Normals->Summit.AltitudeMetres);
            return conditions;
        }

        std::optional<Climate::Forecast> ForecastTomorrow(const KestrelWeatherComponent& weather, const CalendarConfig& config)
        {
            const u64 tomorrow = weather.DayStart + kSecondsPerDay;
            if (!weather.Normals || !IsCalendarConfigUsable(config) || tomorrow > Clock::LastInstant(config))
                return std::nullopt;
            const auto date = Calendar::DateOf(tomorrow, config);
            return Climate::ForecastNextDay(*weather.Normals, date.Month - 1, Calendar::DaysInMonth(date.Year, date.Month),
                                            weather.Today, date.Day != 1, StartsClimateYear(date), kValleyFloorMetres);
        }

        void ApplyCloudDeck(Scene& scene, const GeoReference::Frame& geo)
        {
            auto clouds = scene.GetAllEntitiesWith<CloudscapeComponent, KestrelWeatherComponent>();
            for (const auto entity : clouds)
            {
                auto& cloud = clouds.get<CloudscapeComponent>(entity);
                const auto& authored = clouds.get<KestrelWeatherComponent>(entity);
                cloud.m_LayerBottom = geo.AltitudeToWorldY(authored.CloudBaseAltitudeMetres);
                cloud.m_LayerTop = geo.AltitudeToWorldY(
                    std::max(authored.CloudTopAltitudeMetres, authored.CloudBaseAltitudeMetres + kMinimumCloudLayerThicknessMetres));
            }
        }

        // The sky is seen through the air above the resort, not above the sea.
        void ApplySkyAltitude(Scene& scene, const GeoReference::Frame& geo)
        {
            auto skies = scene.GetAllEntitiesWith<ProceduralSkyComponent>();
            for (const auto entity : skies)
                skies.get<ProceduralSkyComponent>(entity).m_AltitudeMetres = geo.AbsoluteYToAltitude(0.0f);
        }

        Climate::Conditions PresentationSample(Scene& scene, const KestrelWeatherComponent& weather, const GeoReference::Frame& geo,
                                               const Climate::Conditions& valley)
        {
            if (!weather.Microclimate || !geo.Reference.AuthoredOrigin)
                return valley;
            const Entity camera = scene.GetPrimaryCameraEntity();
            if (!camera)
                return valley;
            // The game's camera even while picture mode draws from its own: this sets the
            // director's target and presets, which a save holds.
            const glm::mat4 pose = scene.ComputeWorldTransform(camera);
            const auto hit = ViewGround(*weather.Microclimate, scene.RebasedToAbsolute(glm::vec3(pose[3])), -glm::vec3(pose[2]));
            if (!hit)
                return valley;
            const auto wind = geo.CompassToWorld(Climate::WindDirection(weather.Today.Station.WindDirection));
            const f32 altitude = geo.AbsoluteYToAltitude(hit->y);
            auto local = Climate::SampleLocal(weather.Today, *weather.Normals, altitude, LocalTerrain(weather, { hit->x, hit->z }), wind);
            local.PrecipitationMm *= PrecipitationScale(altitude, weather.Normals->Summit.AltitudeMetres);
            // Keep the regional lighting and wind fixed. Quantize visual
            // precipitation so small camera movements leave its blend alone.
            Climate::Conditions display = valley;
            display.TemperatureC = local.TemperatureC;
            display.PrecipitationMm = local.PrecipitationMm > 0.0f ? std::max(0.5f, 0.5f * std::round(2.0f * local.PrecipitationMm)) : 0.0f;
            return display;
        }

        const WeatherPreset& RegionalWindPreset(const WeatherStateComponent& director, const Climate::Conditions& base)
        {
            if (base.PrecipitationMm <= 0.0f)
                return base.CloudFraction >= 0.5f ? director.m_PresetOvercast : director.m_PresetClear;
            return Climate::Kind(base) == Climate::Precipitation::Snow ? director.m_PresetSnow : director.m_PresetRain;
        }

        // The drawn wind is the simulated one: the same direction, sustained
        // speed and strongest gust. Its fronts cross the resort at the gust's
        // own speed, within a pace a player can watch.
        void DriveWind(WindSettings& settings, const LocalWind& wind)
        {
            constexpr f32 kSlowestGustHz = 0.04f;
            constexpr f32 kFastestGustHz = 0.4f;
            settings.Enabled = wind.Speed > 1.0e-2f;
            settings.Speed = wind.Speed;
            settings.Direction = { wind.Direction.x, 0.0f, wind.Direction.y };
            settings.GustStrength = settings.Enabled ? std::max(wind.Gust / wind.Speed - 1.0f, 0.0f) : 0.0f;
            settings.GustFrequency = std::clamp(WindField::FrequencyForFrontSpeed(wind.Gust), kSlowestGustHz, kFastestGustHz);
        }

        void PresentWeather(Scene& scene, Timestep)
        {
            auto& views = scene.GetGameState().Views;
            const KestrelWeatherComponent* weather = Find(scene);
            const KestrelClockComponent* clock = Clock::Find(scene);
            const auto geo = GeoReference::Find(scene);
            if (geo)
            {
                ApplyCloudDeck(scene, *geo);
                ApplySkyAltitude(scene, *geo);
            }
            if (!weather || !clock || !geo || !weather->Normals || weather->DayStart == kNoWeatherDay)
            {
                if (views.GetRowCount(kView) != 0)
                    (void)views.BeginPublish(kView, 0);
                bool releasedWind = false;
                auto directors = scene.GetAllEntitiesWith<WeatherStateComponent>();
                for (const auto entity : directors)
                {
                    auto& director = directors.get<WeatherStateComponent>(entity);
                    releasedWind = releasedWind || (!director.m_DriveWorldWind && director.m_Enabled);
                    director.m_DriveWorldWind = true;
                }
                if (releasedWind)
                    WeatherSystem::ApplyImmediate(scene);
                return;
            }
            const glm::vec2 worldWind = geo->CompassToWorld(Climate::WindDirection(weather->Today.Station.WindDirection));
            const auto base = Climate::SampleLocal(weather->Today, *weather->Normals, kValleyFloorMetres,
                                                   LocalTerrain(*weather, glm::vec2(0.0f)), worldWind);
            const auto forecast = ForecastTomorrow(*weather, Clock::ConfigOf(*clock));
            const auto matches = [&views]<typename T>(std::string_view name, T value)
            {
                const auto column = views.GetColumn<T>(kView, name);
                return column.size() == 1 && Math::BitwiseEqual(column.front(), value);
            };
            const bool rowCurrent = matches(kDay, weather->DayStart) &&
                                    matches(kTemperature, base.TemperatureC) &&
                                    matches(kPrecipitation, base.PrecipitationMm) &&
                                    matches(kHumidity, base.RelativeHumidity) &&
                                    matches(kWind, base.WindMetresPerSecond) && matches(kGust, base.GustMetresPerSecond) &&
                                    matches(kCloud, base.CloudFraction) && matches(kWindDirection, worldWind) &&
                                    matches(kHasForecast, forecast ? 1u : 0u) &&
                                    (!forecast || (matches(kForecastWet, forecast->WetProbability) &&
                                                   matches(kForecastLow, forecast->LowTemperatureC) &&
                                                   matches(kForecastHigh, forecast->HighTemperatureC)));
            if (!rowCurrent)
            {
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
                put(kGust, base.GustMetresPerSecond);
                put(kWindDirection, worldWind);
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
                auto& windSettings = scene.GetWindSettings();
                director.m_DriveWorldWind = false;
                DriveWind(windSettings, { worldWind, base.WindMetresPerSecond, base.GustMetresPerSecond });
                windSettings.TurbulenceIntensity = std::max(RegionalWindPreset(director, base).WindTurbulence, 0.0f);
                const bool changed = Climate::SetPresentationTarget(director, PresentationSample(scene, *weather, *geo, base));
                if (changed)
                    WeatherSystem::ApplyImmediate(scene);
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
            constexpr u32 kVersion = 2;
            u32 version = kVersion;
            ar << version;
            if (ar.IsLoading() && version != kVersion)
            {
                OLO_CORE_ERROR("[Kestrel] Unsupported weather save block version {} (expected {}).", version, kVersion);
                ar.SetError();
                return;
            }

            ar << weather.CloudBaseAltitudeMetres << weather.CloudTopAltitudeMetres << weather.DayStart;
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
                for (auto* station : { &weather.Normals->Valley, &weather.Normals->Summit })
                {
                    ar << station->AltitudeMetres << station->GustFactor;
                    for (auto* rose : { &station->DryWind, &station->WetWind })
                    {
                        for (auto& cutoff : *rose)
                            ar << cutoff;
                    }
                    for (auto& row : station->Months)
                    {
                        ar << row.MeanTemperatureC << row.MeanMinimumC << row.MeanMaximumC << row.PrecipitationMm
                           << row.WetDays << row.WindMetresPerSecond << row.RelativeHumidity << row.DailyTemperatureAmplitudeC
                           << row.SeasonalTemperatureAmplitudeC << row.SharedTemperatureWeight << row.WetTemperatureContrastC
                           << row.AmountTemperatureContrastC << row.ColdPrecipitationScale << row.WarmPrecipitationScale;
                    }
                }
                if (ar.IsLoading() && !Climate::AreValid(*weather.Normals))
                {
                    OLO_CORE_ERROR("[Kestrel] The weather save block has invalid station normals.");
                    ar.SetError();
                    return;
                }
            }
            SerializeMicroclimate(ar, weather.Microclimate);
            if (weather.DayStart != kNoWeatherDay)
            {
                auto& day = weather.Today;
                ar << day.TemperatureAnomaly << day.SummitTemperatureAnomaly << day.SeasonalTemperatureAnomaly
                   << day.SeasonalPrecipitationAnomaly << day.PrecipitationStartHour << day.PrecipitationHours;
                for (auto* conditions : { &day.Station, &day.Summit })
                {
                    ar << conditions->TemperatureC << conditions->PrecipitationMm << conditions->WindMetresPerSecond
                       << conditions->RelativeHumidity << conditions->CloudFraction << conditions->WindDirection << conditions->GustMetresPerSecond;
                }
            }

            if (ar.IsLoading() &&
                (!std::isfinite(weather.CloudBaseAltitudeMetres) || !std::isfinite(weather.CloudTopAltitudeMetres) ||
                 (weather.Microclimate && !weather.Normals) ||
                 (weather.DayStart != kNoWeatherDay &&
                  (weather.DayStart % kSecondsPerDay != 0 || weather.DayStart > Clock::LastInstant({ 1, 1, 1 }) ||
                   !Climate::IsValid(weather.Today)))))
            {
                OLO_CORE_ERROR("[Kestrel] The weather save block contains invalid weather data.");
                ar.SetError();
            }
        }

        f32 Number(const ContentDefinition& def, std::string_view field)
        {
            return static_cast<f32>(def.GetNumber(field).value_or(std::numeric_limits<f64>::quiet_NaN()));
        }

        bool ReadStation(const ContentDatabase& database, std::string_view id, Climate::StationNormals& station)
        {
            const ContentDefinition* definition = database.Find(id);
            if (!definition || definition->Type.ToView() != Content::kClimateStation)
                return false;
            station.AltitudeMetres = Number(*definition, "AltitudeMetres");
            station.GustFactor = Number(*definition, "GustFactor");
            for (u32 sector = 0; sector < station.DryWind.size(); ++sector)
            {
                station.DryWind[sector] = static_cast<u8>(definition->GetInteger(std::format("DryWind{}", sector)).value_or(0));
                station.WetWind[sector] = static_cast<u8>(definition->GetInteger(std::format("WetWind{}", sector)).value_or(0));
            }
            for (u32 month = 1; month <= 12; ++month)
            {
                const ContentDefinition* row = database.Find(std::format("{}.month_{:02}", id, month));
                if (!row || row->Type.ToView() != Content::kClimateMonth)
                    return false;
                station.Months[month - 1] = {
                    Number(*row, "MeanTemperatureC"),
                    Number(*row, "MeanMinimumC"),
                    Number(*row, "MeanMaximumC"),
                    Number(*row, "PrecipitationMm"),
                    Number(*row, "WetDays"),
                    Number(*row, "WindMetresPerSecond"),
                    Number(*row, "RelativeHumidity"),
                    Number(*row, "DailyTemperatureAmplitudeC"),
                    Number(*row, "SeasonalTemperatureAmplitudeC"),
                    Number(*row, "SharedTemperatureWeight"),
                    Number(*row, "WetTemperatureContrastC"),
                    Number(*row, "AmountTemperatureContrastC"),
                    Number(*row, "ColdPrecipitationScale"),
                    Number(*row, "WarmPrecipitationScale"),
                };
            }
            return true;
        }
    } // namespace

    f32 PrecipitationScale(f32 altitudeMetres, f32 summitMetres)
    {
        // EXP-06 from paired GeoSphere Austria 1961–1990 monthly precipitation,
        // stations 85 and 82. Reproduce with tools/kestrel-climate/snow_depth.py.
        constexpr f32 highStationMetres = 2317.0f;
        constexpr f32 ratio = 2148.71f / 1444.16f;
        if (summitMetres >= highStationMetres || altitudeMetres <= summitMetres)
            return 1.0f;
        const f32 t = std::min(1.0f, (altitudeMetres - summitMetres) / (highStationMetres - summitMetres));
        return 1.0f + (ratio - 1.0f) * t;
    }

    Climate::SiteDay PrepareSiteDay(const Climate::Day& day, const Climate::RegionalNormals& normals, u32 month,
                                    f32 altitudeMetres, const Climate::Microclimate& local, glm::vec2 wind)
    {
        auto site = Climate::PrepareSite(day, normals, month, altitudeMetres, local, wind);
        site.Weather.PrecipitationMm *= PrecipitationScale(altitudeMetres, normals.Summit.AltitudeMetres);
        return site;
    }

    std::optional<Climate::RegionalNormals> ReadSliceNormals(const ContentDatabase& database)
    {
        Climate::RegionalNormals normals;
        if (!ReadStation(database, "kestrel.climate.slice_valley", normals.Valley) ||
            !ReadStation(database, "kestrel.climate.slice_summit", normals.Summit) || !Climate::AreValid(normals))
            return std::nullopt;
        return normals;
    }

    Climate::DailyRolls DrawDay(KestrelRng& rng)
    {
        return { rng.UniformFloat01(), rng.UniformFloat01(), rng.UniformFloat01(), rng.UniformFloat01(),
                 rng.UniformFloat01(), rng.UniformFloat01(), rng.UniformFloat01(), rng.UniformFloat01(),
                 rng.UniformFloat01(), rng.UniformFloat01(), rng.UniformFloat01() };
    }

    bool StartsClimateYear(const CalendarDate& date)
    {
        return date.Day == 1 && date.Month == kClimateYearStartMonth;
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
        if (weather.DayStart == dayStart || !LoadClimate(scene, weather))
            return;
        const CalendarDate date = Calendar::DateOf(dayStart, config);
        KestrelRng& rng = Simulation::Rng(scene, RngDomain::Weather);
        const Climate::Day* previous = weather.DayStart == kNoWeatherDay ? nullptr : &weather.Today;
        // The only source a world has until the start of a game offers the choice (#2184).
        static const ClimateSource source{};
        weather.Today = source.OpenDay({ *weather.Normals, date, previous, DrawDay(rng) }).Weather;
        weather.DayStart = dayStart;
    }

    std::optional<Climate::Conditions> Sample(const Scene& scene, glm::vec3 worldPosition)
    {
        const auto* weather = Find(scene);
        const auto geo = GeoReference::Find(scene);
        if (weather && geo && weather->Normals && weather->DayStart != kNoWeatherDay && Math::IsFinite(worldPosition))
            return SampleWeather(scene, *weather, *geo, worldPosition);
        return std::nullopt;
    }

    std::optional<LocalWind> WindAt(const Scene& scene, glm::vec3 worldPosition)
    {
        const KestrelWeatherComponent* weather = Find(scene);
        const auto geo = GeoReference::Find(scene);
        const auto conditions = Sample(scene, worldPosition);
        if (!weather || !geo || !conditions)
            return std::nullopt;
        return LocalWind{ geo->CompassToWorld(Climate::WindDirection(conditions->WindDirection)),
                          conditions->WindMetresPerSecond, conditions->GustMetresPerSecond };
    }

    std::optional<Climate::Hour> AtHour(const Scene& scene, glm::vec3 worldPosition, u32 hour)
    {
        const auto* weather = Find(scene);
        const auto geo = GeoReference::Find(scene);
        const auto* clock = Clock::Find(scene);
        if (!weather || !geo || !clock || !weather->Normals || weather->DayStart == kNoWeatherDay ||
            hour >= 24 || !Math::IsFinite(worldPosition))
            return std::nullopt;
        const auto date = Calendar::DateOf(weather->DayStart, Clock::ConfigOf(*clock));
        const EphemerisInputs solar{
            .DayOfYear = static_cast<i32>(std::min(date.DayOfYear, 365u)),
            .LatitudeDegrees = geo->Reference.LatitudeDegrees,
            .NorthOffsetDegrees = geo->Reference.NorthOffsetDegrees,
            .MirrorAzimuth = geo->Reference.MirrorAzimuth,
        };
        const auto wind = geo->CompassToWorld(Climate::WindDirection(weather->Today.Station.WindDirection));
        const auto absolute = scene.RebasedToAbsolute(worldPosition);
        const f32 altitude = geo->WorldYToAltitude(worldPosition.y);
        const auto site = PrepareSiteDay(weather->Today, *weather->Normals, date.Month - 1, altitude,
                                         LocalTerrain(*weather, { absolute.x, absolute.z }), wind);
        return Climate::SampleHour(weather->Today, Climate::PrepareHour(hour, solar), site);
    }

    void RestorePresentation(Scene& scene)
    {
        PresentWeather(scene, Timestep{ 0.0f });
        WeatherSystem::ApplyImmediate(scene);
    }

    void RefreshCloudDeck(Scene& scene)
    {
        if (const auto geo = GeoReference::Find(scene))
        {
            ApplyCloudDeck(scene, *geo);
            ApplySkyAltitude(scene, *geo);
        }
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
            .Reads(GameplayChannel::kLocalTransforms)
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
                                    { std::string(kGust), GameViewColumnType::F32 },
                                    { std::string(kWindDirection), GameViewColumnType::Vec2 },
                                    { std::string(kCloud), GameViewColumnType::F32 },
                                    { std::string(kHasForecast), GameViewColumnType::U32 },
                                    { std::string(kForecastWet), GameViewColumnType::F32 },
                                    { std::string(kForecastLow), GameViewColumnType::F32 },
                                    { std::string(kForecastHigh), GameViewColumnType::F32 },
                                } });
    }
} // namespace Kestrel::Weather
