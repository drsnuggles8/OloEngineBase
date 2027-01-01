#include "OloEnginePCH.h"

#include "Kestrel/Network/KestrelPisteHours.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Network/KestrelPisteNetworkComponent.h"
#include "Kestrel/Presentation/ScriptText.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Snow/KestrelRunSnow.h"
#include "Kestrel/Time/KestrelCalendar.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelGeoReference.h"

#include "OloEngine/Atmosphere/Ephemeris.h"
#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Project/GameModule/GameCommands.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Serialization/Archive.h"

#if OLO_ENABLE_CSHARP_SCRIPTING
#include <mono/metadata/object.h>
#endif

#include <algorithm>
#include <format>
#include <limits>
#include <numbers>
#include <vector>

namespace Kestrel::PisteHours
{
    using namespace OloEngine;

    namespace
    {
        using Component = KestrelPisteNetworkComponent;
        using Verdict = GameCommandVerdict;

        // Of the piste network's whole block, which these rows begin. Format 2 had none of them and was
        // the network's own, which still follows with its number.
        constexpr u32 kSaveBlockVersion = 3;
        constexpr u32 kBlockWithoutHours = 2; // KESTREL saves 27 and 28, see kOldestSaveVersion
        // More pistes than any resort has.
        constexpr u32 kMaxRows = 1u << 16;
        // Civil twilight ends with the sun this far below the horizon: then one needs a lamp.
        constexpr f32 kDarkRadians = -6.0f * std::numbers::pi_v<f32> / 180.0f;

        // The lowest entity ID wins, as for every other world component.
        template<typename Found, typename AnyScene>
        Found* FindIn(AnyScene& scene)
        {
            Found* found = nullptr;
            u64 lowest = 0;
            auto view = scene.template GetAllEntitiesWith<IDComponent, Component>();
            for (const auto entity : view)
            {
                const auto id = static_cast<u64>(view.template get<IDComponent>(entity).ID);
                if (!found || id < lowest)
                {
                    found = &view.template get<Component>(entity);
                    lowest = id;
                }
            }
            return found;
        }

        CalendarConfig CalendarOf(const Scene& scene)
        {
            const auto* clock = Clock::Find(scene);
            return clock ? Clock::ConfigOf(*clock) : CalendarConfig{};
        }

        const Row* FindRow(const TArray<Row>& rows, u64 record)
        {
            const auto it = std::ranges::lower_bound(rows, record, {}, &Row::Record);
            return it != rows.end() && it->Record == record ? &*it : nullptr;
        }

        Day DayWith(const Row* row, const CalendarConfig& config)
        {
            Day day{ config.LiftsOpenSecond, config.LiftsCloseSecond };
            if (row && row->Opens != kFollowsLifts)
            {
                day.Opens = row->Opens * 60;
                day.OwnOpens = true;
            }
            if (row && row->Closes != kFollowsLifts)
            {
                day.Closes = row->Closes * 60;
                day.OwnCloses = true;
            }
            return day;
        }

        // Whether the player's hours let anybody start down at that second of the day. The ends that
        // follow the lifts shut nobody out: who is on the mountain when the lifts close skis home.
        bool LetsIn(const Day& day, u32 second, u32 ahead)
        {
            return !(day.OwnOpens && second + ahead < day.Opens) && !(day.OwnCloses && second >= day.Closes);
        }

        bool IsEnd(u32 minute)
        {
            return minute == kFollowsLifts || (minute <= kMinutesPerDay && minute % kStepMinutes == 0);
        }

        bool IsRow(const Row& row)
        {
            return row.Record != 0 && IsEnd(row.Opens) && IsEnd(row.Closes) && (row.Opens != kFollowsLifts || row.Closes != kFollowsLifts) &&
                   (row.Opens == kFollowsLifts || row.Closes == kFollowsLifts || row.Opens < row.Closes);
        }

        bool IsPiste(const Scene& scene, u64 record)
        {
            const auto* site = Construction::Find(scene);
            if (!site)
                return false;
            const auto it = std::ranges::lower_bound(site->Records, record, {}, &Construction::Record::Id);
            return it != site->Records.end() && it->Id == record && it->Present && it->Trail.Piste != 0;
        }

        // An end at the lifts' own hour is no wish of the player's: it moves with the lifts.
        Row RowOf(const SetCommand& command, const CalendarConfig& config)
        {
            Row row{ command.Record, command.Opens, command.Closes };
            if (row.Opens != kFollowsLifts && row.Opens * 60 == config.LiftsOpenSecond)
                row.Opens = kFollowsLifts;
            if (row.Closes != kFollowsLifts && row.Closes * 60 == config.LiftsCloseSecond)
                row.Closes = kFollowsLifts;
            return row;
        }

        Verdict Validate(const Scene& scene, const SetCommand& command)
        {
            if (!IsPiste(scene, command.Record))
                return Verdict::Refuse("This piste is gone. Select something else.");
            if (!IsEnd(command.Opens) || !IsEnd(command.Closes))
                return Verdict::Refuse("Choose a time in steps of 15 minutes.");
            const CalendarConfig config = CalendarOf(scene);
            const Row row = RowOf(command, config);
            const Day day = DayWith(&row, config);
            if (day.Opens >= day.Closes)
                return Verdict::Refuse("A piste has to open before it closes.");
            return Verdict::Accept();
        }

        void Apply(Scene& scene, const SetCommand& command)
        {
            auto* network = FindIn<Component>(scene);
            const auto* site = Construction::Find(scene);
            if (!network || !site)
                return; // validated just before
            auto& rows = network->Hours;
            // The hours of pistes that were demolished, or undone for good.
            rows.RemoveAll([&](const Row& row)
                           {
                const auto it = std::ranges::lower_bound(site->Records, row.Record, {}, &Construction::Record::Id);
                return it == site->Records.end() || it->Id != row.Record; });
            const Row row = RowOf(command, CalendarOf(scene));
            const auto it = std::ranges::lower_bound(rows, command.Record, {}, &Row::Record);
            const auto index = static_cast<i32>(it - rows.begin());
            const bool has = it != rows.end() && it->Record == command.Record;
            if (row.Opens == kFollowsLifts && row.Closes == kFollowsLifts)
            {
                if (has)
                    rows.RemoveAt(index);
            }
            else if (has)
                rows[index] = row;
            else
                rows.Insert(row, index);
            ++network->Revision;
        }

        // Minutes of the day at which the sun crosses kDarkRadians between `dark` and `light`.
        u32 Twilight(EphemerisInputs solar, u32 dark, u32 light)
        {
            while (std::max(dark, light) - std::min(dark, light) > 1)
            {
                const u32 middle = (dark + light) / 2;
                solar.TimeOfDayHours = static_cast<f32>(middle) / 60.0f;
                (Ephemeris::ComputeSunMoon(solar).SunElevationRadians > kDarkRadians ? light : dark) = middle;
            }
            return light;
        }

#if OLO_ENABLE_CSHARP_SCRIPTING
        // Mirrored by PisteHours in Assets/Scripts/Source/UI/PisteHoursBar.cs: opens and closes, whether
        // each follows the lifts, the lifts' hours and the daylight, in minutes; 0 and 0 without daylight.
        constexpr uintptr_t kNumbers = 8;

        // What is odd about the hours, or an empty text; null for no piste.
        MonoString* ScriptGet(u64 record, MonoArray* numbers)
        {
            const Scene* scene = ScriptEngine::GetSceneContext();
            if (!scene || !numbers || mono_array_length(numbers) != kNumbers || !IsPiste(*scene, record))
                return nullptr;
            const u64 now = Clock::Now(*scene);
            const CalendarConfig config = CalendarOf(*scene);
            const Day day = DayOf(*scene, record);
            const auto light = DaylightOf(*scene, now);
            const u32 values[kNumbers]{ day.Opens / 60, day.Closes / 60, day.OwnOpens ? 0u : 1u, day.OwnCloses ? 0u : 1u,
                                        config.LiftsOpenSecond / 60, config.LiftsCloseSecond / 60, light ? light->From : 0u, light ? light->Until : 0u };
            for (uintptr_t i = 0; i < kNumbers; ++i)
                mono_array_set(numbers, u32, i, values[i]);
            return ScriptText::ToMono(Hint(*scene, record, now));
        }
#endif
    } // namespace

    const TArray<Row>& RowsOf(const Scene& scene)
    {
        static const TArray<Row> s_None;
        const auto* network = FindIn<const Component>(scene);
        return network ? network->Hours : s_None;
    }

    Day DayOf(const Scene& scene, u64 record)
    {
        return DayWith(FindRow(RowsOf(scene), record), CalendarOf(scene));
    }

    State StateAt(const Day& day, u64 at)
    {
        const u64 second = at % kSecondsPerDay;
        return second < day.Opens ? State::OpensLater : second < day.Closes ? State::Open
                                                                            : State::ClosedForToday;
    }

    std::map<PisteNetwork::Id, Window> WindowsAt(const Scene& scene, const PisteNetwork::Network& network, u64 at, const PisteNetwork::AvailabilityProvider& isOpen,
                                                 u32 ahead)
    {
        std::map<PisteNetwork::Id, Window> windows;
        const auto& rows = RowsOf(scene);
        if (rows.IsEmpty())
            return windows;
        const CalendarConfig config = CalendarOf(scene);
        const auto second = static_cast<u32>(at % kSecondsPerDay);
        const auto& graph = network.GetGraph();
        // The stretches guests come down on, from which a piste they join stays open.
        std::vector<PisteNetwork::Id> leads;
        for (const auto& [id, segment] : graph.Segments)
        {
            if (segment.Kind != PisteNetwork::SegmentKind::Ski)
                continue;
            const Row* row = segment.ConstructionObject != 0 ? FindRow(rows, segment.ConstructionObject) : nullptr;
            if (row)
            {
                const Day day = DayWith(row, config);
                Window window;
                window.Open = LetsIn(day, second, ahead);
                if (!window.Open)
                    window.Opens = second < day.Opens ? day.Opens : kNever;
                else if (day.OwnCloses && day.Closes < config.LiftsCloseSecond)
                    window.Closes = day.Closes;
                windows.emplace(id, window);
                if (!window.Open)
                    continue;
            }
            if (!isOpen || isOpen(PisteNetwork::ElementKind::Segment, id).State == PisteNetwork::Availability::Open)
                leads.push_back(id);
        }
        // Each step opens a stretch or lets it close later, so this ends.
        while (!leads.empty())
        {
            const PisteNetwork::Id id = leads.back();
            leads.pop_back();
            const auto& from = graph.Segments.at(id);
            const auto own = windows.find(id);
            const u32 closes = own != windows.end() ? own->second.Closes : kNever;
            const auto& junction = graph.Nodes.at(from.To);
            for (const PisteNetwork::Id next : junction.Outgoing)
            {
                const auto below = windows.find(next);
                if (below == windows.end() || (below->second.Open && below->second.Closes >= closes))
                    continue;
                // Only the rest of a piste: one that begins here is closed for those who come from above, too.
                const u64 piste = graph.Segments.at(next).ConstructionObject;
                const bool goesOn = std::ranges::any_of(junction.Incoming, [&](PisteNetwork::Id above)
                                                        {
                    const auto& segment = graph.Segments.at(above);
                    return segment.Kind == PisteNetwork::SegmentKind::Ski && segment.ConstructionObject == piste; });
                if (!goesOn || (isOpen && isOpen(PisteNetwork::ElementKind::Segment, next).State != PisteNetwork::Availability::Open))
                    continue;
                below->second = { true, closes, kNever };
                leads.push_back(next);
            }
        }
        return windows;
    }

    std::map<PisteNetwork::Id, Window> ShutNow(const Scene& scene, const PisteNetwork::Network& network, const PisteNetwork::AvailabilityProvider& isOpen)
    {
        auto windows = WindowsAt(scene, network, Clock::Now(scene), isOpen);
        std::erase_if(windows, [](const auto& window)
                      { return window.second.Open; });
        return windows;
    }

    u64 KeyAt(const Scene& scene, u64 at, u32 ahead)
    {
        const auto& rows = RowsOf(scene);
        if (rows.IsEmpty())
            return 0;
        const CalendarConfig config = CalendarOf(scene);
        CanonicalHasher hash;
        for (const Row& row : rows)
        {
            hash.WriteU64(row.Record);
            hash.WriteU32(row.Opens);
            hash.WriteU32(row.Closes);
            hash.WriteBool(LetsIn(DayWith(&row, config), static_cast<u32>(at % kSecondsPerDay), ahead));
        }
        return hash.Finish();
    }

    u64 NextChange(const Scene& scene, u64 at)
    {
        u64 next = std::numeric_limits<u64>::max();
        const u64 today = at - at % kSecondsPerDay;
        for (const Row& row : RowsOf(scene))
        {
            for (const u32 minute : { row.Opens, row.Closes })
            {
                if (minute == kFollowsLifts)
                    continue;
                const u64 change = today + minute * 60ull;
                next = std::min(next, change > at ? change : change + kSecondsPerDay);
            }
            // What a closing shut opens again at midnight.
            if (row.Closes != kFollowsLifts)
                next = std::min(next, today + kSecondsPerDay);
        }
        return next;
    }

    std::optional<Daylight> DaylightOf(const Scene& scene, u64 at)
    {
        const auto geo = GeoReference::Find(scene);
        if (!geo)
            return std::nullopt;
        EphemerisInputs solar;
        solar.DayOfYear = static_cast<i32>(std::min(Calendar::DateOf(at, CalendarOf(scene)).DayOfYear, 365u));
        solar.LatitudeDegrees = geo->Reference.LatitudeDegrees;
        const auto isLight = [&](u32 minute)
        {
            solar.TimeOfDayHours = static_cast<f32>(minute) / 60.0f;
            return Ephemeris::ComputeSunMoon(solar).SunElevationRadians > kDarkRadians;
        };
        constexpr u32 kNoon = kMinutesPerDay / 2, kLast = kMinutesPerDay - 1;
        if (!isLight(kNoon))
            return std::nullopt; // a polar night
        return Daylight{ isLight(0) ? 0 : Twilight(solar, 0, kNoon), isLight(kLast) ? kMinutesPerDay : Twilight(solar, kLast, kNoon) };
    }

    std::string TimeText(u32 minute)
    {
        return std::format("{:02}:{:02}", minute / 60, minute % 60);
    }

    std::string Describe(const Scene& scene, u64 record, u64 at)
    {
        if (Calendar::PhaseAt(at, CalendarOf(scene)) == OperatingPhase::OffSeason)
            return {};
        const Day day = DayOf(scene, record);
        switch (StateAt(day, at))
        {
            case State::OpensLater:
                return std::format("Opens at {}.", TimeText(day.Opens / 60));
            case State::ClosedForToday:
                return "Closed for today.";
            case State::Open:
                break;
        }
        return {};
    }

    std::string Describe(const Scene& scene, const PisteNetwork::NamedPiste& piste, u64 at)
    {
        const auto* site = Construction::Find(scene);
        if (!site)
            return {};
        const auto record = std::ranges::find_if(site->Records, [&](const Construction::Record& row)
                                                 { return row.Present && row.Trail.Piste != 0 && row.Trail.Piste == piste.Key; });
        if (record == site->Records.end() || record->Status != Construction::Lifecycle::Green || Snow::IsRunClosedForSnow(scene, record->Id))
            return {};
        return Describe(scene, record->Id, at);
    }

    u64 TextKeyAt(const Scene& scene, u64 at)
    {
        const CalendarConfig config = CalendarOf(scene);
        CanonicalHasher hash;
        hash.WriteBool(Calendar::PhaseAt(at, config) == OperatingPhase::OffSeason);
        hash.WriteU8(static_cast<u8>(StateAt(DayWith(nullptr, config), at)));
        hash.WriteU64(KeyAt(scene, at));
        hash.WriteU64(Snow::RunCoverKey(scene));
        for (const Row& row : RowsOf(scene))
            hash.WriteU8(static_cast<u8>(StateAt(DayWith(&row, config), at)));
        return hash.Finish();
    }

    std::string HintFor(const Day& day, const CalendarConfig& config, const std::optional<Daylight>& light)
    {
        // The lifts' own hours are no choice of the player's here.
        const bool early = day.OwnOpens && day.Opens < config.LiftsOpenSecond, late = day.OwnCloses && day.Closes > config.LiftsCloseSecond;
        std::string hint;
        if (early && late)
            hint = std::format("The lifts run only from {} to {}.", TimeText(config.LiftsOpenSecond / 60), TimeText(config.LiftsCloseSecond / 60));
        else if (early)
            hint = std::format("The lifts start only at {}.", TimeText(config.LiftsOpenSecond / 60));
        else if (late)
            hint = std::format("The lifts stop at {} already.", TimeText(config.LiftsCloseSecond / 60));
        if (light)
        {
            std::string dark;
            if (day.OwnOpens && day.Opens / 60 < light->From)
                dark = std::format("It is dark until {}.", TimeText(light->From));
            if (day.OwnCloses && day.Closes / 60 > light->Until)
                dark += std::format("{}It gets dark at {}.", dark.empty() ? "" : " ", TimeText(light->Until));
            if (!dark.empty())
                hint += (hint.empty() ? "" : " ") + dark;
        }
        return hint;
    }

    std::string Hint(const Scene& scene, u64 record, u64 at)
    {
        const Day day = DayOf(scene, record);
        return day.OwnOpens || day.OwnCloses ? HintFor(day, CalendarOf(scene), DaylightOf(scene, at)) : std::string{};
    }

    void Serialize(FArchive& ar, TArray<Row>& rows)
    {
        u32 version = kSaveBlockVersion;
        ar << version;
        if (ar.IsLoading() && version == kBlockWithoutHours)
        {
            // The number is the network's own, which reads it again.
            rows.Reset();
            ar.Seek(ar.Tell() - static_cast<i64>(sizeof(version)));
            return;
        }
        if (ar.IsLoading() && version != kSaveBlockVersion)
        {
            OLO_ERROR("[Kestrel.PisteHours] The save's pistes are format {}; this build reads format {}. Load a save made by this build.",
                      version, kSaveBlockVersion);
            ar.SetError();
            return;
        }
        u32 count = static_cast<u32>(rows.Num());
        ar << count;
        if (ar.IsLoading())
        {
            rows.Reset();
            if (ar.IsError() || count > kMaxRows)
            {
                ar.SetError();
                return;
            }
        }
        for (u32 i = 0; i < count && !ar.IsError(); ++i)
        {
            Row row = ar.IsLoading() ? Row{} : rows[static_cast<i32>(i)];
            ar << row.Record << row.Opens << row.Closes;
            if (!ar.IsLoading() || ar.IsError())
                continue;
            if (!IsRow(row) || (!rows.IsEmpty() && rows.Last().Record >= row.Record))
            {
                OLO_ERROR("[Kestrel.PisteHours] The save's opening hours of the pistes are damaged.");
                ar.SetError();
                rows.Reset();
                return;
            }
            rows.Add(row);
        }
    }

    void Digest(const Scene& scene, CanonicalHasher& hasher)
    {
        const auto& rows = RowsOf(scene);
        hasher.WriteU64(static_cast<u64>(rows.Num()));
        for (const Row& row : rows)
        {
            hasher.WriteU64(row.Record);
            hasher.WriteU32(row.Opens);
            hasher.WriteU32(row.Closes);
        }
    }

    void Register(GameModuleRegistry& registry)
    {
        registry.AddCommand<SetCommand>(std::string(kSetCommand), &Validate, &Apply);
#if OLO_ENABLE_CSHARP_SCRIPTING
        registry.AddScriptBinding("Kestrel.InternalCalls::Piste_GetHours", reinterpret_cast<const void*>(&ScriptGet));
#endif
    }
} // namespace Kestrel::PisteHours
