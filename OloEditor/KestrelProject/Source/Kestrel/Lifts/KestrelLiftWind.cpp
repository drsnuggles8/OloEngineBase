#include "OloEnginePCH.h"

#include "Kestrel/Lifts/KestrelLiftWind.h"

#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Simulation/KestrelRng.h"
#include "Kestrel/Time/KestrelCalendar.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelGeoReference.h"
#include "Kestrel/Weather/KestrelMicroclimate.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"
#include "Kestrel/Weather/KestrelWeatherSource.h"

#include "OloEngine/Scene/Scene.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <utility>

namespace Kestrel::LiftWind
{
    using namespace OloEngine;

    namespace
    {
        constexpr u32 kStepsADay = static_cast<u32>(kSecondsPerDay) / kStepSeconds;
        constexpr f32 kPlaceSpacingMetres = 100.0f;
        constexpr i32 kMostPlaces = 200;

        // The day's gusts, in thousandths of the strongest: never below kLull, and up to kUnsteady lower
        // from one ten minutes to the next. The peak lasts kLeastSpread to kMostSpread steps on either side.
        constexpr i64 kLull = 450;
        constexpr u64 kUnsteady = 100;
        constexpr u64 kLeastSpread = 18;
        constexpr u64 kMostSpread = 48;

        // Winters the placing tool's estimate looks at.
        constexpr u32 kEstimateWinters = 40;

        // SplitMix64's finaliser.
        u64 Mixed(u64 value)
        {
            value += 0x9E3779B97F4A7C15ull;
            value = (value ^ (value >> 30)) * 0xBF58476D1CE4E5B9ull;
            value = (value ^ (value >> 27)) * 0x94D049BB133111EBull;
            return value ^ (value >> 31);
        }

        u64 KeyOf(const Climate::Day& day, u64 dayStart)
        {
            const u64 gusts = (static_cast<u64>(std::bit_cast<u32>(day.Station.GustMetresPerSecond)) << 32) |
                              std::bit_cast<u32>(day.Summit.GustMetresPerSecond);
            return Mixed(Mixed(dayStart) ^ gusts);
        }

        std::array<glm::vec2, 8> WindsOf(const GeoReference::Frame& geo)
        {
            std::array<glm::vec2, 8> winds{};
            for (u8 direction = 0; direction < 8; ++direction)
                winds[direction] = geo.CompassToWorld(Climate::WindDirection(direction));
            return winds;
        }

        // The stations of a lift's line in the piste network, in absolute metres.
        std::optional<std::pair<glm::vec2, glm::vec2>> EndsOf(const Scene& scene, u64 segment)
        {
            const auto* network = PisteNetwork::Find(scene);
            if (!network)
                return std::nullopt;
            const auto& segments = network->GetGraph().Segments;
            const auto found = segments.find(segment);
            if (found == segments.end())
                return std::nullopt;
            const auto metres = [&](PisteNetwork::Id node)
            {
                const PisteNetwork::Point point = network->GetNodes().at(node).Position;
                return glm::vec2(static_cast<f32>(point.X), static_cast<f32>(point.Z)) / 100.0f;
            };
            return std::pair{ metres(found->second.From), metres(found->second.To) };
        }

        // What the line's most exposed place does to the day's gusts at the two stations.
        f32 GustOver(const Line& line, const Climate::Day& day, const Climate::RegionalNormals& normals, glm::vec2 wind)
        {
            f32 strongest = 0.0f;
            for (const Place& place : line.Places)
                strongest = std::max(strongest, Climate::SampleLocal(day, normals, place.AltitudeMetres, place.Local, wind).GustMetresPerSecond);
            return strongest * ShareAcross(line.Along, wind);
        }
    } // namespace

    f32 ShareAcross(glm::vec2 along, glm::vec2 wind)
    {
        const f32 with = glm::dot(along, wind);
        const f32 side = along.x * wind.y - along.y * wind.x;
        return std::sqrt(side * side + kAlongShare * kAlongShare * with * with);
    }

    std::optional<Line> ReadLine(const Scene& scene, glm::vec2 from, glm::vec2 to)
    {
        const auto* weather = Weather::Find(scene);
        const auto geo = GeoReference::Find(scene);
        const glm::vec2 way = to - from;
        const f32 length = glm::length(way);
        if (!weather || !geo || !weather->Normals || !std::isfinite(length))
            return std::nullopt;
        Line line;
        if (length > 0.01f)
            line.Along = way / length;
        const i32 last = std::clamp(static_cast<i32>(std::ceil(length / kPlaceSpacingMetres)), 1, kMostPlaces);
        line.Places.Reserve(last + 1);
        for (i32 i = 0; i <= last; ++i)
        {
            Place place{ Weather::kValleyFloorMetres, {} };
            if (weather->Microclimate)
            {
                if (const auto ground = Weather::SampleMicroclimate(*weather->Microclimate, from + way * (static_cast<f32>(i) / static_cast<f32>(last))))
                    place = { geo->AbsoluteYToAltitude(ground->GroundAbsoluteY), ground->Local };
            }
            line.Places.Add(place);
        }
        return line;
    }

    u32 StrongestGust(const Line& line, const Climate::Day& day, const Climate::RegionalNormals& normals, glm::vec2 wind)
    {
        return static_cast<u32>(std::llround(std::clamp(GustOver(line, day, normals, wind), 0.0f, 10'000.0f) * 1'000.0f));
    }

    u32 GustShare(const Climate::Day& day, u64 dayStart, u32 second)
    {
        const u64 key = KeyOf(day, dayStart);
        const i64 step = std::min(second / kStepSeconds, kStepsADay - 1);
        const i64 peak = static_cast<i64>(key % kStepsADay);
        const i64 spread = static_cast<i64>(kLeastSpread + (key >> 16) % (kMostSpread - kLeastSpread + 1));
        const i64 off = std::min(std::abs(step - peak), spread);
        // (1 - (off/spread)²)², in thousandths: a round top and a soft foot.
        const i64 rest = 1'000 - 1'000 * off * off / (spread * spread);
        const i64 swell = rest * rest / 1'000;
        const i64 lower = static_cast<i64>(Mixed(key ^ static_cast<u64>(step + 1)) % (kUnsteady + 1));
        return static_cast<u32>(kLull + (1'000 - kLull) * swell / 1'000 - lower);
    }

    u32 RecentGustShare(const Climate::Day& day, u64 dayStart, u32 second)
    {
        const u32 step = std::min(second / kStepSeconds, kStepsADay - 1);
        u32 strongest = 0;
        for (u32 at = step - std::min(step, kCalmSteps); at <= step; ++at)
            strongest = std::max(strongest, GustShare(day, dayStart, at * kStepSeconds));
        return strongest;
    }

    u32 GustAt(const Scene& scene, const Lifts::Lift& lift, u64 at)
    {
        const auto* weather = Weather::Find(scene);
        if (!weather || !weather->Normals || weather->DayStart != at - at % kSecondsPerDay)
            return 0;
        const Climate::Day& day = weather->Today;
        const u64 network = PisteNetwork::RevisionOf(scene);
        const Lifts::WindToday now{
            .DayStart = weather->DayStart,
            .Network = network,
            .Terrain = weather->Microclimate ? Weather::MicroclimateFingerprint(*weather->Microclimate) : 0,
            .ValleyGust = std::bit_cast<u32>(day.Station.GustMetresPerSecond),
            .SummitGust = std::bit_cast<u32>(day.Summit.GustMetresPerSecond),
            .Direction = day.Station.WindDirection,
        };
        if (!lift.Wind || !lift.Wind->SameDay(now))
        {
            lift.Wind = now;
            if (const auto ends = EndsOf(scene, lift.Id))
            {
                const auto geo = GeoReference::Find(scene);
                if (const auto line = ReadLine(scene, ends->first, ends->second); line && geo)
                    lift.Wind->Strongest = StrongestGust(*line, day, *weather->Normals, geo->CompassToWorld(Climate::WindDirection(day.Station.WindDirection)));
            }
        }
        if (lift.Wind->Strongest == 0)
            return 0;
        return static_cast<u32>(static_cast<u64>(lift.Wind->Strongest) * RecentGustShare(day, weather->DayStart, static_cast<u32>(at % kSecondsPerDay)) / 1'000);
    }

    Winters DrawWinters(const Climate::RegionalNormals& normals, const CalendarConfig& config, u32 count)
    {
        Winters winters;
        winters.Count = count;
        const u32 last = config.LiftsCloseSecond > 0 ? config.LiftsCloseSecond - 1 : 0;
        const Weather::ClimateSource source;
        for (u32 winter = 0; winter < count; ++winter)
        {
            // Its own stream: no draw of the game's.
            auto rng = KestrelRng::FromSeed(1864, winter);
            CalendarConfig years = config;
            years.StartMonth = Weather::kClimateYearStartMonth;
            years.StartDay = 1;
            std::optional<Climate::Day> previous;
            for (u64 dayStart = 0; dayStart < 365 * kSecondsPerDay; dayStart += kSecondsPerDay)
            {
                const CalendarDate date = Calendar::DateOf(dayStart, years);
                const Climate::Day day = source.OpenDay({ normals, date, previous ? &*previous : nullptr, Weather::DrawDay(rng) }).Weather;
                previous = day;
                if (!Calendar::IsSkiSeasonDay(date.Month, date.Day, config))
                    continue;
                u32 share = RecentGustShare(day, dayStart, config.LiftsOpenSecond);
                for (u32 step = config.LiftsOpenSecond / kStepSeconds; step <= last / kStepSeconds; ++step)
                    share = std::max(share, GustShare(day, dayStart, step * kStepSeconds));
                const f32 part = static_cast<f32>(share) / 1'000.0f;
                winters.Days.Add({ day.Station.GustMetresPerSecond * part, day.Summit.GustMetresPerSecond * part, day.Station.WindDirection, winter });
            }
        }
        return winters;
    }

    Stops StopDays(const Winters& winters, const Line& line, const Climate::RegionalNormals& normals, const std::array<glm::vec2, 8>& winds, u32 stop)
    {
        if (winters.Count == 0)
            return {};
        // Each place's share of the two stations' gusts, for each direction: the day only scales them.
        std::array<TArray<glm::vec2>, 8> shares;
        for (u32 direction = 0; direction < 8; ++direction)
        {
            Climate::Day valley;
            valley.Station.GustMetresPerSecond = 1.0f;
            Climate::Day summit;
            summit.Summit.GustMetresPerSecond = 1.0f;
            const f32 across = ShareAcross(line.Along, winds[direction]);
            for (const Place& place : line.Places)
            {
                const auto gust = [&](const Climate::Day& unit)
                { return across * Climate::SampleLocal(unit, normals, place.AltitudeMetres, place.Local, winds[direction]).GustMetresPerSecond; };
                shares[direction].Add({ gust(valley), gust(summit) });
            }
        }
        const f32 limit = static_cast<f32>(stop) / 1'000.0f;
        TArray<u32> stopped;
        stopped.SetNumZeroed(static_cast<i32>(winters.Count));
        for (const Winters::Day& day : winters.Days)
        {
            stopped[static_cast<i32>(day.Winter)] += std::ranges::any_of(shares[day.Direction % 8], [&](const glm::vec2& share)
                                                                         { return share.x * day.ValleyGust + share.y * day.SummitGust >= limit; })
                                                         ? 1
                                                         : 0;
        }
        Stops stops;
        u32 sum = 0;
        for (const u32 days : stopped)
        {
            sum += days;
            stops.Most = std::max(stops.Most, days);
        }
        stops.Average = static_cast<f32>(sum) / static_cast<f32>(winters.Count);
        return stops;
    }

    std::optional<Stops> EstimateStopDays(const Scene& scene, glm::vec2 from, glm::vec2 to, u32 stop)
    {
        const auto line = ReadLine(scene, from, to);
        if (!line)
            return std::nullopt;
        const auto& normals = *Weather::Find(scene)->Normals;
        const auto* clock = Clock::Find(scene);
        const CalendarConfig config = clock ? Clock::ConfigOf(*clock) : CalendarConfig{};
        // One per process, as there is one build tool; drawn again for another climate or calendar.
        struct Drawn
        {
            CalendarConfig Config;
            u64 Content = 0;
            Winters Days;
        };
        static std::optional<Drawn> s_Drawn;
        const auto content = Content::ForScene(scene);
        const u64 fingerprint = content ? content->GetFingerprint().Value : 0;
        if (!s_Drawn || s_Drawn->Config != config || s_Drawn->Content != fingerprint)
            s_Drawn = Drawn{ config, fingerprint, DrawWinters(normals, config, kEstimateWinters) };
        return StopDays(s_Drawn->Days, *line, normals, WindsOf(*GeoReference::Find(scene)), stop);
    }
} // namespace Kestrel::LiftWind
