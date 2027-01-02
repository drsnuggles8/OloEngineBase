#include "OloEnginePCH.h"

#include "Kestrel/Snow/KestrelSnowpack.h"
#include "Kestrel/Snow/KestrelSnowpackComponent.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Snow/KestrelRunSnow.h"
#include "Kestrel/Snow/KestrelSnowOperations.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelGeoReference.h"
#include "Kestrel/Weather/KestrelMicroclimate.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <span>

namespace Kestrel::Snow
{
    using namespace OloEngine;

    namespace
    {
        constexpr u64 kHour = 3600;

        void OnEvent(Scene& scene, const CalendarConfig& config, ClockState&, const ClockEvent& event)
        {
            // The night crews finish just before the first guests: what froze or fell overnight is packed.
            if (event.Class == ClockEventClass::LiftsOpen && event.Sequence == 0)
            {
                if (auto* field = Find(scene))
                {
                    PlanShift(scene, *field, config, event.Due, true);
                    WorkShift(scene, *field, config, event.Due);
                }
                return;
            }
            if (event.Class != ClockEventClass::Day || event.Sequence != 0 || Find(scene))
                return;
            // Flat climate fixtures deliberately have no mountain. Weather has
            // just opened the day and pinned the terrain on the game thread.
            if (const auto* weather = Weather::Find(scene); weather && weather->Microclimate && weather->Normals)
                Simulation::WorldEntity(scene).AddComponent<KestrelSnowpackComponent>();
        }

        u64 NextTick(const Scene& scene, const CalendarConfig& config, const ClockState&, u64 from)
        {
            const auto* field = Find(scene);
            if (!field)
                return Clock::kNever;
            if (NeedsSurvey(scene, *field))
                return from;
            // The *start* of the elementary tick completing the hour. A tick
            // divides a day but need not divide an hour.
            const u64 remaining = kHour - from % kHour;
            const u64 hourly = from + ((remaining - 1) / config.TickSeconds) * config.TickSeconds;
            // The crews' hour begins on the tick that holds its first second, and then every tick packs.
            const u64 day = from - from % kSecondsPerDay;
            const u64 opening = day + config.LiftsOpenSecond;
            const u64 begin = opening - std::min<u64>(kShiftSeconds, config.LiftsOpenSecond);
            const u64 tick = begin - begin % config.TickSeconds;
            if (!CrewsWork(from, config))
                return hourly;
            if (from <= tick)
                return std::min(hourly, tick);
            return from < opening && HasShift(*field) ? from : hourly;
        }

        void Tick(Scene& scene, const CalendarConfig& config, ClockState& state, u64 start, u32 seconds)
        {
            auto* field = Find(scene);
            const auto* weather = Weather::Find(scene);
            const auto geo = GeoReference::Find(scene);
            if (!field || !weather || !geo || !weather->Normals || !weather->Microclimate || weather->DayStart == kNoWeatherDay)
                return;
            // Ticks precede calendar events. Even the last bin of the day
            // consumes that day's weather, before midnight rolls a new one.
            const auto date = Calendar::DateOf(start, config);
            const auto first = static_cast<u32>(start % kSecondsPerDay);
            const u64 opening = start - first + config.LiftsOpenSecond;
            const u64 begin = opening - std::min<u64>(kShiftSeconds, config.LiftsOpenSecond);
            const bool crews = CrewsWork(start, config);
            if (crews && start <= begin && begin < start + seconds)
                PlanShift(scene, *field, config, begin, false);
            // As far as they get by the end of the next tick: the picture shows them on their way there.
            if (crews && start + seconds > begin && start < opening)
                WorkShift(scene, *field, config, std::min(start + seconds + config.TickSeconds, opening));
            const auto survey = [&](u32 measured, bool beforeOpening)
            {
                const bool skiing = Calendar::PhaseAt(start - first + measured, config) == OperatingPhase::LiftsOpen;
                const bool waiting = skiing && AnyOpenRun(scene) == 0;
                SurveyRuns(scene, *field, *weather, *geo, config, date, beforeOpening);
                if (const auto* site = Construction::Find(scene))
                    TreadTracks(*field, *site, *weather->Microclimate, skiing);
                // Overnight nobody waits for it: an advance looks when the lifts open.
                if (const u64 run = waiting ? AnyOpenRun(scene) : 0)
                    (void)Clock::RaiseAlert(state, kFirstRunOpenAlertCode, run);
            };
            for (u32 bin = first / kHour; bin < (first + seconds) / kHour; ++bin)
            {
                OperateHour(scene, *field, *weather, *geo, date, bin);
                const u32 measured = (bin + 1) * kHour;
                survey(measured, measured <= config.LiftsOpenSecond);
            }
            if (NeedsSurvey(scene, *field))
                survey(first + seconds, false);
        }

        // Recompute after a same-day edit as well as a midnight transition.
        // Only the pinned terrain, the station inputs and the map frame feed
        // PrepareSite. Hourly sky and storm timing are applied separately.
        u64 SiteKey(const KestrelWeatherComponent& weather, const GeoReference::Frame& geo, u32 month, glm::vec2 wind)
        {
            CanonicalHasher hash;
            hash.WriteU64(Weather::MicroclimateFingerprint(*weather.Microclimate));
            hash.WriteF32(geo.Reference.BaseElevationMetres);
            hash.WriteF32(geo.AbsoluteOrigin.y);
            hash.WriteF32(wind.x);
            hash.WriteF32(wind.y);
            for (const auto* station : { &weather.Normals->Valley, &weather.Normals->Summit })
            {
                hash.WriteF32(station->AltitudeMetres);
                hash.WriteF32(station->Months[month].MeanMinimumC);
                hash.WriteF32(station->Months[month].MeanMaximumC);
            }
            for (const auto* sky : { &weather.Today.Station, &weather.Today.Summit })
            {
                hash.WriteF32(sky->TemperatureC);
                hash.WriteF32(sky->PrecipitationMm);
                hash.WriteF32(sky->WindMetresPerSecond);
                hash.WriteF32(sky->CloudFraction);
            }
            return hash.Finish();
        }

        i32 Sector(const Snowpack::Grid::Cell& cell)
        {
            return (cell.Z / Snowpack::Grid::kSide) * kTiles + cell.X / Snowpack::Grid::kSide;
        }

        void PrepareSites(Field& field, const KestrelWeatherComponent& weather, const GeoReference::Frame& geo,
                          u32 month, glm::vec2 wind)
        {
            // Weather opens once per date. Every split changes the grid size,
            // including the address of the reused first child. A restored
            // field always starts with an empty cache.
            const u64 key = SiteKey(weather, geo, month, wind);
            if (field.CachedForcing == key && field.Sites.Num() == field.Grid.Size())
                return;
            field.CachedForcing = key;
            field.CanDrift = false;
            // The full grid was slowest at startup in the diagnostic runs. Construct each site once
            // and write each scalar buffer once, without a zero-fill pass.
            const i32 count = field.Grid.Size();
            field.Sites.Empty(count);
            field.Altitude.SetNumUninitialized(count);
            field.Wind.SetNumUninitialized(count);
            field.Lee.SetNumUninitialized(count);
            i32 index = 0;
            for (const auto& cell : field.Grid.Cells())
            {
                const f32 half = 0.5f * static_cast<f32>(cell.Width);
                const glm::vec2 uv = (glm::vec2(cell.X, cell.Z) + half) / static_cast<f32>(kResolution);
                const auto sample = Weather::SampleTerrainUV(*weather.Microclimate, uv);
                const auto altitude = geo.AbsoluteYToAltitude(sample.GroundAbsoluteY);
                field.Altitude[index] = altitude;
                const auto& site = field.Sites.Add_GetRef(Weather::PrepareSiteDay(weather.Today, *weather.Normals, month, altitude, sample.Local, wind));
                field.Lee[index] = static_cast<i32>(std::lround(glm::dot(wind, sample.Local.Downslope) * 1000.0f));
                field.Wind[index] = static_cast<i32>(std::lround(site.Weather.WindMetresPerSecond * 10.0f));
                field.CanDrift |= field.Wind[index] > kAlpine.DriftThreshold;
                ++index;
            }
        }

        bool ValidTraffic(const Traffic& input)
        {
            return input.X >= 0 && input.X < kResolution && input.Z >= 0 && input.Z < kResolution &&
                   input.Passes > 0 && input.WidthMetres > 0 && (input.Side == -1 || input.Side == 1);
        }

        // EXP-06. Move the worn surface to the bank, leaving any amount
        // smaller than a common unit on the source side of a resolution jump.
        void Scrape(Field& field, i32 index, i32 side, i32 pressure)
        {
            auto& cell = field.Grid[index];
            const i32 bank = field.Grid.Index(cell.X + (side < 0 ? -1 : cell.Width), cell.Z + cell.Width / 2);
            if (bank < 0)
                return;
            auto& target = field.Grid[bank];
            auto& snow = cell.Snow;
            const i32 area = cell.Width * cell.Width;
            const i32 bankArea = target.Width * target.Width;
            const i32 quantum = std::max(area, bankArea);
            const i32 solid = snow.Fresh + snow.Old;
            const i32 available = std::min(solid - kPackedBase, pressure * 5);
            if (available <= 0)
                return;
            const i32 capacity = Snowpack::kMaxMass - target.Snow.Mass();
            // Wet grains carry their share of pore water. Across a fine to
            // coarse boundary a remainder must stay with some of the snow.
            const i32 water = static_cast<i32>(static_cast<i64>(snow.Liquid) * available / solid);
            const i32 liquidMass = std::min(water * area, capacity * bankArea) / quantum * quantum;
            const i32 removable = std::min(available, solid - (liquidMass < snow.Liquid * area ? 1 : 0));
            const i32 mass = std::min(removable * area, capacity * bankArea - liquidMass) / quantum * quantum;
            if (mass == 0)
                return;
            snow.Liquid -= liquidMass / area;
            target.Snow.Liquid += liquidMass / bankArea;
            const i32 loose = std::min(mass / area, snow.Fresh);
            snow.Fresh -= loose;
            snow.Old -= mass / area - loose;
            snow.Crust = std::min(snow.Crust, snow.Old);
            Snowpack::Deposit(target.Snow, 0, mass / bankArea, 400);
        }
    } // namespace

    WindWindow Field::RecentWind(i32 sector, u32 hours) const
    {
        WindWindow total;
        if (sector < 0 || sector >= kSectors)
            return total;
        const u64 count = std::min<u64>({ Hours, hours, kHistoryHours });
        for (u64 ago = 1; ago <= count; ++ago)
        {
            const auto bin = static_cast<i32>((Hours - ago) % kHistoryHours);
            const auto& flux = WindHistory[bin * kSectors + sector];
            total.Incoming += flux.Incoming;
            total.Outgoing += flux.Outgoing;
        }
        return total;
    }

    u64 Field::Drained(i32 sector) const
    {
        return sector >= 0 && sector < kSectors ? Drainage[sector] : 0;
    }

    bool Field::Refine(i32 tile)
    {
        if (!Grid.Refine(tile))
            return false;
        Splits.Add(tile);
        const i32 inherited = Wear[tile];
        const i32 start = Wear.Num();
        Wear.SetNum(Grid.Size());
        std::fill_n(Wear.GetData() + start, Grid.Size() - start, inherited);
        ++Revision;
        return true;
    }

    Field* Find(Scene& scene)
    {
        return const_cast<Field*>(Find(static_cast<const Scene&>(scene)));
    }

    const Field* Find(const Scene& scene)
    {
        const Field* selected = nullptr;
        u64 lowest = 0;
        auto view = scene.GetAllEntitiesWith<IDComponent, KestrelSnowpackComponent>();
        for (const auto entity : view)
        {
            const auto id = static_cast<u64>(view.get<IDComponent>(entity).ID);
            if (!selected || id < lowest)
            {
                selected = &view.get<KestrelSnowpackComponent>(entity).Mountain;
                lowest = id;
            }
        }
        return selected;
    }

    // EXP-06 proposed thresholds. Wetness and refrozen water at the surface
    // take priority over traffic. Enough fresh cover hides the buried crust.
    Quality Classify(const Snowpack::Column& snow, i32 wear)
    {
        if (snow.DepthMm() == 0)
            return Quality::Bare;
        if (snow.Liquid * 100LL >= 3LL * snow.Mass())
            return Quality::Slush;
        if (snow.Liquid > 0)
            return Quality::Wet;
        if (snow.Fresh >= 3000 && snow.FreshDensity < 200 && wear < 50)
            return Quality::Powder;
        if (snow.Fresh < 3000 && (snow.Crust >= kIceCrust || wear >= 800))
            return Quality::Ice;
        return wear >= 250 ? Quality::Crud : Quality::Packed;
    }

    namespace
    {
        // The snowpack's cell at a place; none without a snowpack or off its terrain.
        std::optional<i32> CellAt(const Scene& scene, const Field* field, glm::vec2 absoluteXZ)
        {
            const auto* weather = Weather::Find(scene);
            if (!field || !weather || !weather->Microclimate)
                return std::nullopt;
            const auto uv = Weather::TerrainUV(*weather->Microclimate, absoluteXZ);
            if (!uv)
                return std::nullopt;
            const auto cell = [](f32 fraction)
            { return std::min(static_cast<i32>(fraction * kResolution), kResolution - 1); };
            return field->Grid.Index(cell(uv->x), cell(uv->y));
        }
    } // namespace

    Quality QualityAt(const Scene& scene, glm::vec2 absoluteXZ)
    {
        const auto* field = Find(scene);
        const auto index = CellAt(scene, field, absoluteXZ);
        return index ? Classify(field->Grid[*index].Snow, field->Wear[*index]) : Quality::Packed;
    }

    std::optional<Surface> SurfaceAt(const Scene& scene, glm::vec2 absoluteXZ)
    {
        const auto* field = Find(scene);
        const auto index = CellAt(scene, field, absoluteXZ);
        if (!index)
            return std::nullopt;
        return Surface{ field->Grid[*index].Snow, field->Wear[*index] };
    }

    f32 DepthAt(const Scene& scene, glm::vec2 absoluteXZ)
    {
        const auto* field = Find(scene);
        const auto index = CellAt(scene, field, absoluteXZ);
        return index ? static_cast<f32>(field->Grid[*index].Snow.DepthMm()) * 0.001f : 0.0f;
    }

    Snowpack::Forcing ForcingOf(const Climate::Hour& hour, f32 altitudeMetres)
    {
        const auto& local = hour.Weather;
        // Content validation permits extreme monthly totals concentrated
        // into one storm. Bound before converting mm to integer micrometres.
        const auto water = static_cast<i32>(std::lround(std::clamp(local.PrecipitationMm, 0.0f, 10'000.0f) * 1000.0f));
        const auto air = static_cast<i32>(std::lround(local.TemperatureC * 10.0f));
        // The share Climate::Kind names: sleet is part snow, part rain.
        constexpr i32 kRain = static_cast<i32>(Climate::kAllRainC * 10.0f);
        constexpr i32 kSleet = kRain - static_cast<i32>(Climate::kAllSnowC * 10.0f);
        const auto snow = static_cast<i32>(static_cast<i64>(water) * std::clamp(kRain - air, 0, kSleet) / kSleet);
        // EXP-06 proposed catch correction for high-altitude snowfall. This
        // is an external input, before the grid's conserved water balance.
        const auto correction = static_cast<i32>(std::clamp((altitudeMetres - 1400.0f) * 0.5f, 0.0f, 500.0f));
        const auto snowfall = snow + static_cast<i32>(static_cast<i64>(snow) * correction / 1000);
        return { snowfall, water - snow, air, static_cast<i32>(std::lround(hour.SolarRadiationFraction * 1000.0f)),
                 static_cast<i32>(std::lround(local.WindMetresPerSecond * 10.0f)) };
    }

    u32 SimulateAutumn(Scene& scene)
    {
        auto* weather = Weather::Find(scene);
        const auto* clock = Clock::Find(scene);
        if (!weather || !clock || weather->SnowFromMonth == 0 || weather->DayStart != kNoWeatherDay || Find(scene) ||
            clock->State.StartDelivered || clock->State.Now != 0)
            return 0;
        const CalendarConfig config = Clock::ConfigOf(*clock);
        if (!IsCalendarConfigUsable(config))
            return 0; // the clock reports it and never starts

        // The last first of that month before the start date, or on it.
        CalendarConfig before = config;
        before.StartMonth = std::min(weather->SnowFromMonth, 12u);
        before.StartDay = 1;
        if (before.StartMonth > config.StartMonth)
            --before.StartYear;
        if (!IsCalendarConfigUsable(before))
        {
            OLO_ERROR("[Kestrel] No weather is simulated before the start date: the calendar has no month {} before {:04}-{:02}-{:02}.",
                      weather->SnowFromMonth, config.StartYear, config.StartMonth, config.StartDay);
            return 0;
        }
        const u64 start = Calendar::SecondsOf(config.StartYear, config.StartMonth, config.StartDay, 0, before);
        if (start == 0)
            return 0;

        const auto begin = std::chrono::steady_clock::now();
        Field* field = nullptr;
        for (u64 day = 0; day < start; day += kSecondsPerDay)
        {
            Weather::OpenDay(scene, *weather, before, day);
            if (weather->DayStart != day)
                return 0; // no climate; loading it said why
            const auto geo = GeoReference::Find(scene);
            if (!weather->Microclimate || !geo)
                continue; // a flat fixture has weather and no mountain
            if (!field)
                field = &Simulation::WorldEntity(scene).AddComponent<KestrelSnowpackComponent>().Mountain;
            const auto date = Calendar::DateOf(day, before);
            for (u32 hour = 0; hour < 24; ++hour)
                Step(*field, *weather, *geo, date, hour);
        }
        // The start date follows its eve like any other day. From here on the days
        // count from the world's own first second.
        Weather::OpenDay(scene, *weather, before, start);
        weather->DayStart = 0;

        const auto days = static_cast<u32>(start / kSecondsPerDay);
        OLO_INFO("[Kestrel] Simulated {} days of weather and snow before {:04}-{:02}-{:02} in {:.1f} ms", days, config.StartYear,
                 config.StartMonth, config.StartDay,
                 std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - begin).count());
        return days;
    }

    void Step(Field& field, const KestrelWeatherComponent& weather, const GeoReference::Frame& geo, const CalendarDate& date, u32 hour)
    {
        const auto& terrain = *weather.Microclimate;
        const auto sky = Climate::PrepareHour(hour, {
                                                        .DayOfYear = static_cast<i32>(std::min(date.DayOfYear, 365u)),
                                                        .LatitudeDegrees = geo.Reference.LatitudeDegrees,
                                                        .NorthOffsetDegrees = geo.Reference.NorthOffsetDegrees,
                                                        .MirrorAzimuth = geo.Reference.MirrorAzimuth,
                                                    });
        const auto wind = geo.CompassToWorld(Climate::WindDirection(weather.Today.Station.WindDirection));
        PrepareSites(field, weather, geo, date.Month - 1, wind);
        const auto uv = Weather::DirectionToUV(terrain, wind);
        const auto direction = [](f32 axis, f32 cross)
        { return std::abs(axis) <= 0.414214f * std::abs(cross) ? 0 : axis > 0.0f ? 1
                                                                                 : -1; };
        const i32 dx = direction(uv.x, uv.y);
        const i32 dz = direction(uv.y, uv.x);

        auto& grid = field.Grid;
        const i32 count = grid.Size();
        const auto row = static_cast<i32>(field.Hours % kHistoryHours) * kSectors;
        if (field.Hours == 0)
            field.WindHistory.Reserve(kSectors * kHistoryHours);
        if (field.Hours < kHistoryHours)
            field.WindHistory.AddDefaulted(kSectors);
        else
            std::fill_n(field.WindHistory.GetData() + row, kSectors, WindLoad{});
        for (i32 i = 0; i < count; ++i)
        {
            const auto local = Climate::SampleHour(weather.Today, sky, field.Sites[i]);
            const auto input = ForcingOf(local, field.Altitude[i]);
            auto& snow = grid[i].Snow;
            const i32 runoff = Snowpack::AdvanceHour(snow, input, kAlpine);
            if (runoff > 0)
                field.Drainage[Sector(grid[i])] += static_cast<u64>(runoff) * grid[i].Width * grid[i].Width;
            field.Wear[i] = snow.Mass() > 0 ? std::max(0, field.Wear[i] - input.Snow / 10) : 0;
        }
        if (field.CanDrift)
        {
            const std::span<const i32> lee{ field.Lee.GetData(), static_cast<sizet>(count) };
            for (i32 i = 0; i < count; ++i)
                grid.Drift(i, dx, dz, field.Wind[i], lee, kAlpine);
            for (const auto& cell : grid.Cells())
            {
                if (cell.Incoming == 0 && cell.Outgoing == 0)
                    continue;
                auto& flux = field.WindHistory[row + Sector(cell)];
                const i32 area = cell.Width * cell.Width;
                flux.Incoming += static_cast<u32>(cell.Incoming * area);
                flux.Outgoing += static_cast<u32>(cell.Outgoing * area);
            }
            grid.FinishDrift();
        }
        ++field.Hours;
        ++field.Revision;
    }

    bool ApplyTraffic(Field& field, const Traffic& input)
    {
        if (!ValidTraffic(input))
            return false;
        const i32 index = field.Grid.Index(input.X, input.Z);
        auto& snow = field.Grid[index].Snow;
        if (snow.DepthMm() == 0)
            return false;
        const auto pressure = static_cast<i32>(std::clamp<i64>(50LL * input.Passes / input.WidthMetres, 1, kMaxWear));
        field.Wear[index] = std::min(kMaxWear, field.Wear[index] + pressure);
        snow.FreshDensity = std::max(snow.FreshDensity, std::min(450, snow.FreshDensity + pressure));
        snow.OldDensity = std::max(snow.OldDensity, std::min(550, snow.OldDensity + pressure / 2));
        Scrape(field, index, input.Side, pressure);
        ++field.Revision;
        return true;
    }

    bool RecordTraffic(Field& field, const Traffic& input)
    {
        if (!ValidTraffic(input) || field.Grid[field.Grid.Index(input.X, input.Z)].Snow.DepthMm() == 0)
            return false;
        // Every skied address owns its history. A busy mountain cannot
        // turn a pass on one lane into traffic over an entire coarse tile.
        field.Refine(input.X / Snowpack::Grid::kSide + input.Z / Snowpack::Grid::kSide * kTiles);
        // A cross-tile scrape deposits into the bank lane only.
        const i32 bank = input.X + input.Side;
        if (bank >= 0 && bank < kResolution)
            field.Refine(bank / Snowpack::Grid::kSide + input.Z / Snowpack::Grid::kSide * kTiles);
        return ApplyTraffic(field, input);
    }

    bool RecordTraffic(Scene& scene, const Traffic& input)
    {
        Field* field = Find(scene);
        return field && RecordTraffic(*field, input);
    }

    Clock::SceneListener ClockListener()
    {
        // The autumn draws the weather and writes its first day. A runtime start has
        // already done it (KestrelModule.cpp); a host that steps a prepared world
        // without one gets it here, before the first instant.
        static constexpr std::array writes{ kChannel, Weather::kChannel };
        static constexpr std::array domains{ RngDomain::Weather };
        return {
            .Name = "Snowpack",
            .Writes = writes,
            .RngDomains = domains,
            .Prepare = [](Scene& scene, const CalendarConfig&, const ClockState& state)
            {
                if (!state.StartDelivered)
                    (void)SimulateAutumn(scene); },
            .NextTick = &NextTick,
            .Tick = &Tick,
            .Event = &OnEvent,
        };
    }
} // namespace Kestrel::Snow
