#include "OloEnginePCH.h"

#include "Kestrel/Presentation/Problems.h"

#include "Kestrel/Arrival/KestrelArrival.h"
#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/Guests/KestrelFootLinks.h"
#include "Kestrel/Guests/KestrelGuestsComponent.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Names/KestrelNames.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Patrol/KestrelPatrol.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/GuestFlow.h"
#include "Kestrel/Presentation/ScriptText.h"
#include "Kestrel/Reputation/KestrelReputation.h"
#include "Kestrel/Simulation/FirstDescent.h"
#include "Kestrel/SkiSchool/KestrelSkiSchoolComponent.h"
#include "Kestrel/Snow/KestrelRunSnow.h"
#include "Kestrel/Snow/KestrelSnowOperations.h"
#include "Kestrel/Snow/KestrelSnowpack.h"
#include "Kestrel/Time/KestrelCalendar.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Content/ContentDatabase.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Scene/Scene.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <format>
#include <map>
#include <set>
#include <string>
#include <utility>

namespace Kestrel::Problems
{
    using namespace OloEngine;

    namespace
    {
        using Construction::Record;

        // What it does or does not do, as it follows one name and several.
        struct Phrase
        {
            std::string_view One;
            std::string_view Many;
        };

        Phrase PhraseOf(Cause cause)
        {
            switch (cause)
            {
                case Cause::NotOpen:
                    return { "is not open", "are not open" };
                case Cause::TestRun:
                    return { "is on its test run", "are on their test run" };
                case Cause::ClosedForNow:
                    return { "is closed for now", "are closed for now" };
                case Cause::NoLine:
                case Cause::UnknownType:
                case Cause::NoOperator:
                case Cause::OutOfHours:
                    return { "does not run", "do not run" };
                case Cause::WindStop:
                    return { "stopped: too much wind", "stopped: too much wind" };
                case Cause::LongQueue:
                    return { "has a long queue", "have a long queue" };
                case Cause::NoAccess:
                    return { "is out of guests' reach", "are out of guests' reach" };
                case Cause::NoReturn:
                    return { "has no way back", "have no way back" };
                case Cause::ReturnClosed:
                    return { "has no open way back", "have no open way back" };
                case Cause::LiftStopped:
                    return { "has no running lift", "have no running lift" };
                case Cause::SweepPending:
                    return { "waits for the patrol", "wait for the patrol" };
                case Cause::Unswept:
                    return { "was not checked", "were not checked" };
                case Cause::SkierHurt:
                    return { "has a hurt skier", "have hurt skiers" };
                case Cause::NoSnow:
                    return { "lacks snow", "lack snow" };
                case Cause::NotGroomed:
                    return { "was not groomed", "were not groomed" };
                case Cause::NoSnowMade:
                    return { "makes no snow", "make no snow" };
                case Cause::NoGuests:
                    return { "gets no guests", "get no guests" };
                case Cause::NoLessons:
                    return { "gives no lessons", "give no lessons" };
                case Cause::SchoolFull:
                    return { "is full", "are full" };
                case Cause::GuestTrouble: // named by its cause (Reputation::Describe)
                    return { "bothers guests", "bother guests" };
                case Cause::Debt:
                    return { "The resort owes money", "The resort owes money" };
                case Cause::MoneyRunsOut:
                    return { "Money runs out", "Money runs out" };
                case Cause::GuestsHungry: // OfGoingHome puts their number before it
                    return { "guests go home hungry", "guests go home hungry" };
                case Cause::GuestsCold:
                    return { "guests go home cold", "guests go home cold" };
                case Cause::WayHeld:
                    return { "cannot be reached before the patrol's sweep", "cannot be reached before the patrol's sweep" };
                case Cause::FullAtNoon:
                    return { "is full at noon", "are full at noon" };
                case Cause::FullToday:
                    return { "was full today", "were full today" };
                case Cause::NoFoodInReach:
                    return { "has no open hut or restaurant", "have no open hut or restaurant" };
                case Cause::CrampedQueue:
                    return { "has little room for its queue", "have little room for their queues" };
                case Cause::Count:
                    break;
            }
            return {};
        }

        // An open lift whose pistes wait for snow while others have a round: more than its cause says.
        constexpr Phrase kCarriesNobody{ "carries nobody: its pistes lack snow", "carry nobody: their pistes lack snow" };

        Problem Make(Cause cause, Level level, std::string_view why, std::string_view helps)
        {
            Problem problem;
            problem.Cause = cause;
            problem.Level = level;
            problem.What = FString(PhraseOf(cause).One);
            problem.Why = FString(why);
            problem.Helps = FString(helps);
            return problem;
        }

        // Where snow is missing: `words` helps once the player can make snow, and until then is only an outlook.
        void Advise(Problem& problem, std::string_view words, bool guns)
        {
            problem.Helps = FString(guns ? words : std::string_view{});
            problem.Outlook = FString(guns ? std::string_view{} : words);
        }

        // Only time ends it.
        Problem MakePassing(Cause cause, Level level, std::string_view why, std::string_view outlook)
        {
            Problem problem = Make(cause, level, why, {});
            problem.Outlook = FString(outlook);
            return problem;
        }

        Problem MakeSnowless(Cause cause, Level level, std::string_view why, bool guns)
        {
            Problem problem = Make(cause, level, why, {});
            Advise(problem, guns ? "Make snow with guns beside it, or wait until it snows." : "Wait until it snows.", guns);
            return problem;
        }

        // The feed's words for guests who go home hungry or cold, without a number: said once a day.
        std::string DailyEventOf(Reputation::Cause cause)
        {
            const std::string_view how = cause == Reputation::Cause::Hunger ? "hungry" : "cold";
            return std::format("Guests go home {}. {}.", how, Reputation::Describe(cause, false).Helps);
        }

        // A state nobody has named: no sentence, which the test of every state refuses.
        std::optional<Problem> Unnamed()
        {
            return Problem{};
        }

        // As the HUD writes numbers: 12,345.
        std::string Grouped(i64 whole)
        {
            std::string digits = std::to_string(whole);
            const sizet first = digits.starts_with('-') ? 1 : 0;
            for (sizet at = digits.size(); at > first + 3;)
            {
                at -= 3;
                digits.insert(at, ",");
            }
            return digits;
        }

        // Whole currency units, as KestrelMoney.FormatMoney shows them.
        std::string Amount(Ledger::Money minor)
        {
            return Grouped(static_cast<i64>(std::llround(static_cast<f64>(minor) / static_cast<f64>(Ledger::kMinorUnitsPerWhole))));
        }

        // ── One reading of the scene ────────────────────────────────────────

        // How much of the network a way may use.
        enum class Through
        {
            Built,  // open or not
            Opened, // what the player has opened, with or without snow
            Waded,  // open, with the snow it needs, and on foot through any snow
            Usable, // and on foot only where the snow is not too deep
            Moving, // and only by lifts that run now
            Swept,  // and off the pistes the patrol still keeps guests from: what a guest can take now
            Count
        };

        // The nodes that guests get to over lifts and pistes, and those they get home from.
        struct Station
        {
            std::set<PisteNetwork::Id> There;
            std::set<PisteNetwork::Id> Home;
        };

        // From which nodes guests get to food over open lifts and pistes.
        struct FoodReach
        {
            bool AnyOpen = false;
            std::set<PisteNetwork::Id> ToOpen;
            std::map<PisteNetwork::Id, const Record*> ToClosed; // the closed one built first
        };

        struct Reading
        {
            const Scene& World;
            u64 Now = 0;
            OperatingPhase Phase = OperatingPhase::Night;
            CalendarDate Today;
            const KestrelConstructionComponent* Site = nullptr;
            const KestrelLiftsComponent* Machines = nullptr;
            const PisteNetwork::Network* Ways = nullptr;
            const KestrelPatrolComponent* Watch = nullptr;
            const Snow::Field* Mountain = nullptr;
            const KestrelSkiSchoolComponent* Office = nullptr;
            Ref<ContentDatabase> Definitions;
            bool Guns = false;                                                                                                   // Snow::HasGunResearch
            mutable std::optional<TArray<Guests::FootLink>> OnFoot;                                                              // WaysOnFoot, where the guests' routing does not have them
            mutable std::array<std::optional<std::map<PisteNetwork::Id, Station>>, static_cast<sizet>(Through::Count)> Stations; // StationsOf, once each

            explicit Reading(const Scene& scene)
                : World(scene), Now(Clock::Now(scene)), Site(Construction::Find(scene)), Machines(Lifts::Find(scene)), Ways(PisteNetwork::Find(scene)),
                  Watch(Patrol::Find(scene)), Mountain(Snow::Find(scene)), Office(SkiSchool::Find(scene)), Definitions(Content::ForScene(scene)),
                  Guns(Snow::HasGunResearch(scene))
            {
                const auto* clock = Clock::Find(scene);
                const CalendarConfig calendar = clock ? Clock::ConfigOf(*clock) : CalendarConfig{};
                Phase = Calendar::PhaseAt(Now, calendar);
                Today = Calendar::DateOf(Now, calendar);
            }

            mutable std::optional<PisteNetwork::AvailabilityProvider> Availability;
            mutable std::optional<FoodReach> Food; // FoodReachOf, once

            // Whether a stretch and both its ends are open to guests, but for the patrol.
            [[nodiscard]] bool IsStretchOpen(PisteNetwork::Id id, const PisteNetwork::Link& stretch) const
            {
                if (!Ways)
                    return false;
                if (!Availability)
                    Availability = PisteNetwork::MakeAvailabilitySnapshot(World, *Ways);
                const auto open = [this](PisteNetwork::ElementKind kind, PisteNetwork::Id element)
                { return (*Availability)(kind, element).State == PisteNetwork::Availability::Open; };
                return open(PisteNetwork::ElementKind::Segment, id) && open(PisteNetwork::ElementKind::Node, stretch.From) && open(PisteNetwork::ElementKind::Node, stretch.To);
            }

            // The operated lift of a construction record, or null.
            [[nodiscard]] const Lifts::Lift* LiftOf(u64 record) const
            {
                if (!Machines)
                    return nullptr;
                const auto found = std::ranges::find(Machines->Operated, record, &Lifts::Lift::ConstructionObject);
                return found != Machines->Operated.end() ? &*found : nullptr;
            }
        };

        // As the panels, the feed and the map name it.
        std::string NameOf(const Reading& reading, const Record& record)
        {
            return Names::Of(reading.World, record);
        }

        void Add(TArray<Problem>& out, std::optional<Problem> problem)
        {
            if (problem)
                out.Add(std::move(*problem));
        }

        // The same said at the thing only: something worse is in the list already, or it
        // is not in use yet.
        std::optional<Problem> Quietly(std::optional<Problem> problem)
        {
            if (problem)
                problem->Level = Level::Expected;
            return problem;
        }

        // Whether it is open to guests; what keeps it shut otherwise.
        bool IsOpen(const Reading& reading, const Record& record, TArray<Problem>& out)
        {
            Add(out, Of(record.Status, record.Kind, record.EverOpened, reading.Now >= record.TestReadyAt));
            if (record.Status == Construction::Lifecycle::Green)
                Add(out, OfClosures(record.Closures));
            return record.Status == Construction::Lifecycle::Green && record.Closures == 0;
        }

        // The ways on foot, worked out once at most.
        const TArray<Guests::FootLink>& WaysOnFoot(const Reading& reading)
        {
            if (reading.OnFoot)
                return *reading.OnFoot;
            TArray<Guests::FootLink> own;
            const auto& ways = Guests::WaysOnFoot(reading.World, *reading.Ways, own);
            return &ways == &own ? reading.OnFoot.emplace(std::move(own)) : ways;
        }

        // The stations guests walk to from the coach stop, with the ways from and to them, as one: they come in by
        // any of them and go home from any of them (Arrival, #2209).
        const std::map<PisteNetwork::Id, Station>& StationsOf(const Reading& reading, Through through)
        {
            auto& stations = reading.Stations[static_cast<sizet>(through)];
            if (stations)
                return *stations;
            stations.emplace();
            if (!reading.Ways)
                return *stations;
            const auto& graph = reading.Ways->GetGraph();
            const auto& nodes = reading.Ways->GetNodes();
            const auto* valley = Arrival::Of(reading.World);
            std::map<u64, bool> known;
            const auto usable = [&](u64 owner)
            {
                if (through == Through::Built || owner == 0)
                    return true;
                const auto [entry, added] = known.try_emplace(owner, false);
                if (added)
                {
                    const auto status = Construction::QueryAvailability(reading.World, owner);
                    // Closed for the night as the player set it is no gap.
                    entry->second = status && status->Status == Construction::Lifecycle::Green && (status->Closures & ~static_cast<u32>(Construction::Daily)) == 0 &&
                                    (through == Through::Opened || !Snow::IsRunClosedForSnow(reading.World, owner));
                }
                return entry->second;
            };
            const auto passable = [&](PisteNetwork::Id id, const PisteNetwork::Segment& segment)
            {
                if (through != Through::Moving && through != Through::Swept)
                    return true;
                if (segment.Kind == PisteNetwork::SegmentKind::Ski)
                    return through == Through::Moving || !reading.Watch || !Patrol::HoldsRun(*reading.Watch, id);
                const auto* lift = reading.Machines ? Lifts::FindLift(*reading.Machines, id) : nullptr;
                return lift && Lifts::StatusAt(reading.World, *lift, reading.Now).Cause == Lifts::StopCause::None;
            };
            const auto& onFoot = WaysOnFoot(reading);
            const auto backOnFoot = Guests::ByTo(onFoot);
            TArray<PisteNetwork::Id> arrivals;
            const auto walk = [&](bool onward)
            {
                TArray<PisteNetwork::Id> pending = arrivals;
                std::set<PisteNetwork::Id> seen(arrivals.begin(), arrivals.end());
                for (i32 i = 0; i < pending.Num(); ++i)
                {
                    const auto& edges = graph.Nodes.at(pending[i]);
                    for (const PisteNetwork::Id id : onward ? edges.Outgoing : edges.Incoming)
                    {
                        const auto& segment = graph.Segments.at(id);
                        const PisteNetwork::Id next = onward ? segment.To : segment.From;
                        // A piste to a closed station is closed to guests too.
                        if (passable(id, segment) && usable(segment.ConstructionObject) && usable(nodes.at(next).ConstructionObject) && seen.insert(next).second)
                            pending.Add(next);
                    }
                    for (const auto& link : onward ? Guests::LinksFrom(onFoot, pending[i]) : Guests::LinksTo(backOnFoot, pending[i]))
                    {
                        const PisteNetwork::Id next = onward ? link.To : link.From;
                        if (usable(nodes.at(next).ConstructionObject) &&
                            (through == Through::Built || through == Through::Opened || through == Through::Waded || !Guests::IsTooDeep(reading.World, link)) && seen.insert(next).second)
                            pending.Add(next);
                    }
                }
                return seen;
            };
            for (const auto& [id, node] : nodes)
            {
                if (valley && FirstDescent::IsValleyStation(*reading.Ways, node) && Arrival::OnFoot(*valley, *reading.Ways, node) && usable(node.ConstructionObject))
                    arrivals.Add(id);
            }
            if (!arrivals.IsEmpty())
                stations->emplace(arrivals[0], Station{ walk(true), walk(false) });
            return *stations;
        }

        // Whether guests get to a part of a lift or piste, and with `home` from there back to a station they walk home from.
        bool IsServed(const Reading& reading, u64 record, Through through, bool home)
        {
            const auto& stations = StationsOf(reading, through);
            return !stations.empty() && std::ranges::any_of(reading.Ways->GetGraph().Segments, [&](const auto& entry)
                                                            {
                const auto& segment = entry.second;
                return segment.ConstructionObject == record && std::ranges::any_of(stations, [&](const auto& station)
                                                                                    { return station.second.There.contains(segment.From) && (!home || station.second.Home.contains(segment.To)); }); });
        }

        // Whether a lift runs in its hours: it has its staff and its line. The night and the wind pass.
        bool RunsByDay(const Reading& reading, const Lifts::Lift& lift)
        {
            using Lifts::StopCause;
            const auto cause = Lifts::StatusOf(reading.World, lift).Cause;
            return cause == StopCause::None || cause == StopCause::AfterHours || cause == StopCause::OutOfSeason || cause == StopCause::Wind;
        }

        // Whether guests ride any lift now and get home from it.
        bool HasRound(const Reading& reading)
        {
            const auto& stations = StationsOf(reading, Through::Usable);
            return !stations.empty() && std::ranges::any_of(reading.Ways->GetGraph().Segments, [&](const auto& entry)
                                                            { return entry.second.Kind == PisteNetwork::SegmentKind::Lift && stations.begin()->second.There.contains(entry.second.From) &&
                                                                     stations.begin()->second.Home.contains(entry.second.To) && reading.Machines &&
                                                                     std::ranges::any_of(reading.Machines->Operated, [&](const Lifts::Lift& lift)
                                                                                         { return lift.Id == entry.first && RunsByDay(reading, lift); }); });
        }

        // What the place of a lift or piste in the network lacks.
        struct Place
        {
            std::optional<Problem> Lacks;
            bool Shut = false; // it is all built, and part of it is closed
        };

        // It has to be on a round: guests get to it, and from it home to a station they walk home from, as their
        // routing has it, over any lifts and pistes. It need not have a way back of its own.
        Place PlaceOf(const Reading& reading, const Record& record, const std::optional<World::ReturnStatus>& link)
        {
            if (!link || link->State == World::Link::Connected)
                return {};
            const auto reached = [&](Through through)
            { return IsServed(reading, record.Id, through, false); };
            const auto onARound = [&](Through through)
            { return IsServed(reading, record.Id, through, true); };
            if (onARound(Through::Usable))
                return {};
            const bool closed = link->State == World::Link::Closed;
            if (!closed && onARound(Through::Built))
            {
                if (!reached(Through::Usable))
                    return { reached(Through::Waded) ? OfDeepWay(false) : OfWayThere(reached(Through::Opened), reading.Guns), true };
                return { onARound(Through::Waded) ? OfDeepWay(true) : OfWayHome(World::Link::Closed, onARound(Through::Opened), reading.Guns), true };
            }
            if (link->State == World::Link::NoAccess && reached(Through::Built))
                return { OfWayHome(World::Link::Missing, false, reading.Guns) };
            return { link->TooDeep ? OfDeepWay(true) : Of(link->State, record.Kind == Construction::Kind::Lift, link->LacksSnow, reading.Guns), closed };
        }

        // ── Lifts ───────────────────────────────────────────────────────────

        // One search back from the food places for all lifts, not one from every lift.
        const FoodReach& FoodReachOf(const Reading& reading)
        {
            if (reading.Food)
                return *reading.Food;
            FoodReach& food = reading.Food.emplace();
            const auto& graph = reading.Ways->GetGraph();
            const auto& nodes = reading.Ways->GetNodes();
            const auto backOnFoot = Guests::ByTo(WaysOnFoot(reading));
            std::map<u64, bool> ownerUsable;
            const auto usable = [&](u64 owner)
            {
                if (owner == 0)
                    return true;
                const auto [entry, added] = ownerUsable.try_emplace(owner, false);
                if (added)
                {
                    const auto state = Construction::QueryAvailability(reading.World, owner);
                    entry->second = state && state->Status == Construction::Lifecycle::Green &&
                                    (state->Closures & ~static_cast<u32>(Construction::Daily)) == 0 && !Snow::IsRunClosedForSnow(reading.World, owner);
                }
                return entry->second;
            };
            // Every node that leads to `building`, but for those `take` has already.
            const auto spread = [&](const Record& building, auto&& take)
            {
                constexpr f64 kSqWalk = static_cast<f64>(Guests::Tuning::kWalkMetres) * Guests::Tuning::kWalkMetres;
                TArray<PisteNetwork::Id> pending;
                for (const auto& [id, node] : nodes)
                {
                    const f64 dx = node.Position.X / 100.0 - building.Center.x;
                    const f64 dz = node.Position.Z / 100.0 - building.Center.z;
                    if (dx * dx + dz * dz <= kSqWalk && take(id))
                        pending.Add(id);
                }
                for (i32 i = 0; i < pending.Num(); ++i)
                {
                    const auto node = graph.Nodes.find(pending[i]);
                    if (node == graph.Nodes.end() || !usable(nodes.at(pending[i]).ConstructionObject))
                        continue;
                    for (const PisteNetwork::Id into : node->second.Incoming)
                    {
                        const auto& segment = graph.Segments.at(into);
                        if (usable(segment.ConstructionObject) && take(segment.From))
                            pending.Add(segment.From);
                    }
                    for (const auto& link : Guests::LinksTo(backOnFoot, pending[i]))
                    {
                        if (!Guests::IsTooDeep(reading.World, link) && take(link.From))
                            pending.Add(link.From);
                    }
                }
            };
            for (const Record& building : reading.Site->Records)
            {
                if (!building.Present || building.Kind != Construction::Kind::Building || !Guests::ServesFood(building.Definition.ToView()))
                    continue;
                if (building.Status == Construction::Lifecycle::Green && (building.Closures & ~static_cast<u32>(Construction::Daily)) == 0)
                {
                    food.AnyOpen = true;
                    spread(building, [&](PisteNetwork::Id node)
                           { return food.ToOpen.insert(node).second; });
                }
                else
                    spread(building, [&](PisteNetwork::Id node)
                           { return food.ToClosed.try_emplace(node, &building).second; });
            }
            return food;
        }

        void OfLift(const Reading& reading, const Record& record, TArray<Problem>& out)
        {
            const Lifts::Lift* lift = reading.LiftOf(record.Id);
            const auto link = World::ReturnOf(reading.World, record, reading.Now);
            Place place = PlaceOf(reading, record, link);
            if (record.Status != Construction::Lifecycle::Green)
            {
                // What it still needs before it is worth opening.
                if (!place.Shut)
                    Add(out, Quietly(std::move(place.Lacks)));
                (void)IsOpen(reading, record, out);
                return;
            }
            if (!IsOpen(reading, record, out))
                return;
            if (!place.Shut)
                Add(out, std::move(place.Lacks));
            const Lifts::Status status = lift ? Lifts::StatusOf(reading.World, *lift) : Lifts::Status{ Lifts::LiftState::Stopped, Lifts::StopCause::NotInNetwork };
            if (auto stopped = Of(status.Cause))
            {
                stopped->Why = FString(Lifts::Describe(status, record.Closures));
                Add(out, std::move(stopped));
            }
            // An open lift that carries nobody while the others do: the list says so and why. Before the first
            // snow every lift waits, and that is said once.
            if (place.Shut && place.Lacks && place.Lacks->Level == Level::Expected && lift && RunsByDay(reading, *lift) && HasRound(reading))
            {
                place.Lacks->Level = Level::Note;
                place.Lacks->What = FString(kCarriesNobody.One);
            }
            const bool lacks = place.Lacks.has_value();
            if (place.Shut)
                Add(out, std::move(place.Lacks));
            if (!lift)
                return;
            // Whether guests in this lift's area can reach any open food building over open lifts and pistes.
            if (reading.Phase != OperatingPhase::OffSeason && reading.Site && reading.Ways && !lacks)
            {
                const auto& segments = reading.Ways->GetGraph().Segments;
                const FoodReach& food = FoodReachOf(reading);
                const auto segment = segments.find(lift->Id);
                if (segment != segments.end() && !food.ToOpen.contains(segment->second.From) && !food.ToOpen.contains(segment->second.To))
                {
                    const auto* guests = Guests::Find(reading.World);
                    const bool anyHungry = guests && guests->Day.Complaints[static_cast<sizet>(Guests::Reason::Hunger)] > 0;
                    // The closed one built first, whichever end of the lift leads to it.
                    const Record* closed = nullptr;
                    for (const PisteNetwork::Id end : { segment->second.From, segment->second.To })
                    {
                        const auto there = food.ToClosed.find(end);
                        if (there != food.ToClosed.end() && (!closed || there->second->Id < closed->Id))
                            closed = there->second;
                    }
                    if (closed)
                        out.Add(OfNoFoodArea(true, NameOf(reading, *closed)));
                    else if (food.AnyOpen || anyHungry)
                        out.Add(OfNoFoodArea(false));
                }
            }
            // A queue is a problem while something shortens it: the queue's own sentence and remedy. The lift that holds
            // everything up today is one all day and in the evening, when the player plans; with a queue it is the same row.
            const GuestFlow::LiftFlow queue = GuestFlow::ReadQueue(reading.World, *lift);
            if (const std::string remedy = GuestFlow::DescribeRemedy(queue); !remedy.empty())
            {
                const bool now = GuestFlow::QueueStaysLong(queue);
                Problem wait = Make(Cause::LongQueue, now ? Level::Warning : Level::Note, GuestFlow::DescribeQueue(queue), remedy);
                wait.What = FString(now ? GuestFlow::QueueLine(queue.Waiting, queue.WaitSeconds, true) : "holds everything up today");
                if (GuestFlow::HeldEverythingUp(queue))
                {
                    // The title says the rest of the panel's sentence.
                    std::string waited = GuestFlow::AverageWaitLine(queue) + '.';
                    waited[0] = 'G';
                    wait.What = FString("held everything up today");
                    wait.Why = FString(waited);
                }
                wait.Weight = 1'000ull * (now ? queue.WaitSeconds : queue.BottleneckSeconds) / 3'600;
                out.Add(std::move(wait));
            }
            // As its queue is drawn: without a picture there is none.
            const auto* frame = GuestCrowd::LiftFrame(reading.World);
            if (frame && frame->Lines.contains(record.Id) && frame->Lines.at(record.Id).Bottom.Cramped)
            {
                Problem tight = Make(Cause::CrampedQueue, Level::Note,
                                     "A road, a piste or another lift leaves too little room behind the valley station, so the queue folds tightly.",
                                     "Move one of them or leave more open snow behind the station.");
                tight.Weight = 120;
                out.Add(std::move(tight));
            }
        }

        // ── Pistes ──────────────────────────────────────────────────────────

        // Who lies hurt on a piste with nobody there yet, whatever has closed it since.
        void OfCasualties(const Reading& reading, const Record& run, TArray<Problem>& out)
        {
            if (!reading.Watch || !reading.Ways)
                return;
            const KestrelPatrolComponent& patrol = *reading.Watch;
            bool hurt = false;
            Patrol::Help next{ ~0ull, false };
            for (const auto& [id, corridor] : reading.Ways->GetCorridors())
            {
                if (corridor.Edge.ConstructionObject != run.Id)
                    continue;
                for (const Patrol::Task& task : patrol.Tasks)
                {
                    if (task.Segment != id || task.Kind == Patrol::TaskKind::AvalancheControl || task.ReportedAt > reading.Now)
                        continue;
                    if (const auto help = Patrol::HelpOf(task); reading.Now < help.At)
                    {
                        hurt = true;
                        if (help.At < next.At)
                            next = help;
                    }
                }
            }
            if (!hurt)
                return;
            const u64 minutes = (next.At - reading.Now + 59) / 60;
            const bool crewless = !patrol.AutomaticCrew && patrol.Patrollers == 0;
            Problem problem = Make(Cause::SkierHurt, Level::Serious,
                                   std::format("{} there in {} min.", next.Outside ? "The valley rescue is" : "The patrol is", minutes),
                                   crewless ? "Hire a ski patrol in the panel of a piste." : "Hire more patrollers, they get there sooner.");
            problem.Weight = 1'000;
            out.Add(std::move(problem));
        }

        // A piste's opening sweep, over all its stretches: the least advanced one speaks for it.
        void OfSweep(const Reading& reading, const Record& run, TArray<Problem>& out)
        {
            if (!reading.Watch || !reading.Ways)
                return;
            const KestrelPatrolComponent& patrol = *reading.Watch;
            if (!patrol.Started)
                return;
            std::optional<Patrol::RunSweep> least;
            bool held = false;
            for (const auto& [id, corridor] : reading.Ways->GetCorridors())
            {
                if (corridor.Edge.ConstructionObject != run.Id)
                    continue;
                const auto* known = Patrol::FindRun(patrol, id);
                Patrol::RunSweep sweep = known ? *known : Patrol::RunSweep{ id };
                // The patrol notes it at its next look only, and that can be after a pause or in the morning.
                if (sweep.State == Patrol::SweepState::Closed && reading.IsStretchOpen(id, corridor.Edge))
                    sweep.State = Patrol::SweepState::Pending;
                // A stretch that is closed for another reason does not speak for the others.
                if (sweep.State == Patrol::SweepState::Closed)
                    continue;
                if (!least || sweep.State < least->State)
                    least = sweep;
                held = held || Patrol::HoldsRun(patrol, id);
            }
            if (!least)
                return;
            const bool liftsOpen = reading.Phase == OperatingPhase::LiftsOpen;
            if (auto sweep = Of(least->State, held, !patrol.AutomaticCrew && patrol.Patrollers == 0, liftsOpen))
            {
                // An order not to wait, or no sweeps at all, is the player's word.
                if (sweep->Cause == Cause::Unswept && (least->Order == Patrol::SweepOrder::Waived || patrol.Sweeps == static_cast<u32>(Patrol::SweepPolicy::Off)))
                    sweep = Quietly(std::move(sweep));
                Add(out, std::move(sweep));
            }
        }

        void OfPiste(const Reading& reading, const Record& run, TArray<Problem>& out)
        {
            const auto link = World::ReturnOf(reading.World, run, reading.Now);
            auto lacks = PlaceOf(reading, run, link).Lacks;
            const bool noReturn = lacks && lacks->Cause == Cause::NoReturn, noAccess = lacks && lacks->Cause == Cause::NoAccess;
            if (run.Status != Construction::Lifecycle::Green)
            {
                if (noReturn)
                    Add(out, Quietly(std::move(lacks)));
                (void)IsOpen(reading, run, out);
                OfCasualties(reading, run, out);
                return;
            }
            if (!IsOpen(reading, run, out))
            {
                OfCasualties(reading, run, out);
                return;
            }
            const auto shift = reading.Mountain ? Snow::OperationOf(*reading.Mountain, run) : std::nullopt;
            if (shift && shift->Cover != Snow::RunCover::Open)
            {
                // The snow keeps it shut (#2169), so its lift, its sweep and its shift can wait. Before
                // the season that is as it should be.
                const i32 openMm = Snow::NeedOf(reading.Definitions.Raw(), run.Trail.Advertised.ToView()).OpenMm;
                auto thin = OfCover(shift->Cover, shift->SnowMm, openMm, shift->OpensInDays, reading.Guns, reading.Today);
                Add(out, reading.Phase == OperatingPhase::OffSeason ? Quietly(std::move(thin)) : std::move(thin));
                if (noReturn)
                    Add(out, std::move(lacks));
                else if (noAccess) // snow alone brings nobody there (NobodyComes)
                    Add(out, Quietly(std::move(lacks)));
                OfCasualties(reading, run, out);
                return;
            }
            // Built and open is not enough: some way there and home has to work now. The lift that stands still
            // and the piste that is not swept are in the list themselves.
            const bool connected = link && !lacks;
            const bool stopped = connected && !IsServed(reading, run.Id, Through::Moving, true);
            if (lacks)
                Add(out, std::move(lacks));
            else if (stopped)
                out.Add(Make(Cause::LiftStopped, Level::Expected, link->State == World::Link::Connected ? "Its lift does not run." : "A lift on the way does not run.", {}));
            OfCasualties(reading, run, out);
            OfSweep(reading, run, out);
            if (connected && !stopped && std::ranges::find(out, Cause::SweepPending, &Problem::Cause) == out.end() && !IsServed(reading, run.Id, Through::Swept, true))
                out.Add(Make(Cause::WayHeld, Level::Expected, "A piste on the way waits for the patrol's sweep.", {}));
            if (shift && reading.Phase != OperatingPhase::OffSeason)
                Add(out, Of(shift->Result, true));
        }

        // ── Buildings ───────────────────────────────────────────────────────

        void OfSchool(const Reading& reading, const Record& building, TArray<Problem>& out)
        {
            if (!reading.Office)
                return;
            const SkiSchool::Desk& desk = SkiSchool::DeskOf(reading.World, *reading.Office);
            const auto school = std::ranges::find(desk.Schools, building.Id, &SkiSchool::School::Id);
            if (school == desk.Schools.end() || !desk.Rules)
                return;
            Add(out, Of(SkiSchool::StatusAt(reading.World, *school, reading.Now), reading.Guns));
            if (school->Today.NoPlace == 0)
                return;
            Problem full = Make(Cause::SchoolFull, Level::Note, std::format("{} {} no place today.", school->Today.NoPlace, school->Today.NoPlace == 1 ? "guest found" : "guests found"),
                                school->Instructors < desk.Rules->MaxInstructors ? "Hire an instructor." : "Build another school.");
            full.Weight = 10ull * school->Today.NoPlace;
            out.Add(std::move(full));
        }

        void OfBuilding(const Reading& reading, const Record& building, TArray<Problem>& out)
        {
            if (!IsOpen(reading, building, out))
                return;
            const auto definition = building.Definition.ToView();
            const bool school = definition == SkiSchool::kBuilding;
            if (school || Guests::ServesFood(definition))
            {
                const auto stop = Guests::FindFoodStop(reading.World, building.Center.x, building.Center.z);
                // Out of season nobody comes to any building.
                auto idle = Of(stop.State, stop.Metres);
                Add(out, reading.Phase == OperatingPhase::OffSeason ? Quietly(std::move(idle)) : std::move(idle));
                if (const auto seating = Guests::SeatingOf(reading.World, building.Id))
                    Add(out, OfSeats(seating->Missed, seating->AtNoon));
            }
            if (school)
                OfSchool(reading, building, out);
            if (reading.Mountain)
            {
                if (const auto plant = Snow::OperationOf(*reading.Mountain, building))
                    Add(out, Of(plant->Result, false));
            }
        }

        // ── The resort as a whole ───────────────────────────────────────────

        void OfMoney(const Reading& reading, TArray<Problem>& out)
        {
            const auto* ledger = Ledger::Find(reading.World);
            const auto* book = ledger ? Ledger::FindBook(*ledger, Construction::kBook) : nullptr;
            if (!book)
                return;
            const Ledger::Money cash = Ledger::Balance(*book, Ledger::Account::Cash);
            const auto* economy = Economy::Find(reading.World);
            if (auto debt = Problems::OfMoney(cash, economy ? economy->Stage : Economy::DistressStage::Healthy))
            {
                out.Add(std::move(*debt));
                return;
            }
            if (!economy)
                return;
            const i32 days = std::min(economy->Days.Num(), Tuning::kLossDays);
            if (days < Tuning::kLeastLossDays)
                return;
            Ledger::Money result = 0;
            for (i32 i = economy->Days.Num() - days; i < economy->Days.Num(); ++i)
                result = Ledger::ClampedAdd(result, economy->Days[i].Flows.Result());
            if (result >= 0)
                return;
            const Ledger::Money loss = std::max<Ledger::Money>(1, -(result / days));
            const i64 lasts = std::max<i64>(1, cash / loss);
            if (lasts >= Tuning::kCashDays)
                return;
            Problem problem = Make(Cause::MoneyRunsOut, Level::Warning,
                                   std::format("It loses {} a day, so the cash lasts about {} {}.", Amount(loss), lasts, lasts == 1 ? "day" : "days"),
                                   "Finance shows what costs most, and the loans on offer.");
            problem.Weight = 1'000;
            out.Add(std::move(problem));
        }

        // What today's guests put up with, the dearest first, from the counts the rating is made of.
        void OfGuests(const Reading& reading, TArray<Problem>& out)
        {
            const auto* guests = Guests::Find(reading.World);
            const auto* reputation = Reputation::Find(reading.World);
            const auto today = Reputation::CountsOf(guests, reputation ? reputation->Today : Reputation::Inputs{},
                                                    reading.Watch ? reading.Watch->Today : Patrol::ResponseDay{});
            if (today.Guests < Tuning::kLeastGuests)
                return;
            const bool served = guests->Day.Meals > 0;
            for (const auto cause : { Reputation::Cause::Hunger, Reputation::Cause::Cold })
            {
                const auto i = static_cast<sizet>(cause);
                Add(out, OfGoingHome(cause, today.Causes[i], today.Guests, served));
            }
            Reputation::Evidence day;
            Reputation::Remember(day, today);
            const auto assessment = Reputation::Assess(day);
            TArray<Problem> rows;
            for (u32 i = 0; i < Reputation::kCauses; ++i)
            {
                const auto& effect = assessment.Causes[i];
                if (effect.RatingHundredths < Tuning::kNoteCost)
                    continue;
                const auto cause = static_cast<Reputation::Cause>(i);
                if (cause == Reputation::Cause::Hunger || cause == Reputation::Cause::Cold)
                    continue; // OfGoingHome decides when they are many
                const auto words = Reputation::Describe(cause, reading.Guns);
                const u32 percent = std::max(1u, (effect.SharePerMillion + 5'000) / 10'000);
                const u32 tenths = (effect.RatingHundredths + Tuning::kStarHundredths / 20) / (Tuning::kStarHundredths / 10);
                const std::string cost = std::format("{}.{} stars", tenths / 10, tenths % 10);
                // An average wait is not a number of guests.
                const std::string why = cause == Reputation::Cause::SlowRescue || cause == Reputation::Cause::LongWaits
                                            ? std::format("It costs {} today.", cost)
                                            : std::format("{} % of today's {}, and it costs {}.", percent, Reputation::kRules[i].Share == Reputation::Base::Runs ? "runs" : "guests", cost);
                Problem row = Make(Cause::GuestTrouble, effect.RatingHundredths >= Tuning::kWarningCost ? Level::Warning : Level::Note, why, std::string(words.Helps) + ".");
                std::string what(words.What);
                what[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(what[0])));
                row.What = FString("Guests: " + what);
                row.Weight = effect.RatingHundredths / 100;
                rows.Add(std::move(row));
            }
            std::ranges::stable_sort(rows, std::ranges::greater{}, &Problem::Weight);
            for (i32 i = 0; i < std::min(rows.Num(), Tuning::kGuestRows); ++i)
                out.Add(std::move(rows[i]));
        }

        // Everything one record does not do, unnamed: What is the phrase alone.
        TArray<Problem> OfRecord(const Reading& reading, const Record& record)
        {
            TArray<Problem> out;
            switch (record.Kind)
            {
                case Construction::Kind::Lift:
                    OfLift(reading, record, out);
                    break;
                case Construction::Kind::Trail:
                    OfPiste(reading, record, out);
                    break;
                case Construction::Kind::Building:
                    OfBuilding(reading, record, out);
                    break;
                case Construction::Kind::Grade: // finished ground: it runs nothing
                case Construction::Kind::Clear:
                    break;
            }
            for (Problem& problem : out)
            {
                problem.Things.Add(record.Id);
                const auto* lift = reading.LiftOf(record.Id);
                problem.Lift = lift ? lift->Id : 0;
            }
            return out;
        }

        // "Lift #1 does not run", "Lift #1 and Lift #4 do not run", "Lift #1, Lift #4 and 3 more do not run".
        std::string Named(const TArray<FString>& names, const Problem& problem)
        {
            const std::string first(names[0].ToView());
            if (problem.Cause == Cause::LongQueue)
                return first + ": " + std::string(problem.What.ToView());
            const Phrase phrase = problem.What == kCarriesNobody.One ? kCarriesNobody : PhraseOf(problem.Cause);
            if (names.Num() == 1)
                return first + ' ' + std::string(phrase.One);
            const std::string second(names[1].ToView());
            if (names.Num() == 2)
                return std::format("{} and {} {}", first, second, phrase.Many);
            return std::format("{}, {} and {} more {}", first, second, names.Num() - 2, phrase.Many);
        }

        bool SameRow(const Problem& a, const Problem& b)
        {
            // Every thin run has its own depth and date: one row for all of them (Join).
            if (a.Cause == Cause::NoSnow && b.Cause == Cause::NoSnow)
                return a.Level == b.Level;
            // The same for lifts in the wind: each line has its own.
            if (a.Cause == Cause::WindStop && b.Cause == Cause::WindStop)
                return a.Level == b.Level;
            return a.Cause == b.Cause && a.Level == b.Level && a.What == b.What && a.Why == b.Why && a.Helps == b.Helps && a.Outlook == b.Outlook && a.Cause != Cause::LongQueue && a.Cause != Cause::SkierHurt;
        }

        void Join(Problem& row, const Problem& other, u64 record, bool guns)
        {
            if (row.Cause == Cause::WindStop)
            {
                if (row.Why != other.Why)
                    row.Why = FString("Too much wind across their lines.");
                row.Outlook = FString("They start again by themselves when the wind drops.");
                row.Things.Add(record);
                row.Weight = std::max(row.Weight, other.Weight);
                return;
            }
            if (row.Why != other.Why)
                row.Why = FString("There is less packed snow than a piste needs.");
            if (row.Helps != other.Helps || row.Outlook != other.Outlook)
            {
                row.Outlook = "They open one after another as it snows.";
                row.Helps = FString(guns ? "Snow guns beside them, once it is cold enough." : "");
            }
            row.Things.Add(record);
            row.Weight = std::max(row.Weight, other.Weight);
        }
    } // namespace

    // ── One state each ──────────────────────────────────────────────────────

    std::optional<Problem> Of(Construction::Lifecycle status, Construction::Kind kind, bool everOpened, bool testDone)
    {
        const bool tested = kind == Construction::Kind::Lift;
        switch (status)
        {
            case Construction::Lifecycle::Red:
                // One the player opened before and closed is as they left it.
                return Make(Cause::NotOpen, everOpened ? Level::Expected : Level::Note, Construction::Describe(status),
                            tested                              ? "Test it: it opens when the test is done."
                            : kind == Construction::Kind::Trail ? "Open it: a piste needs no test."
                                                                : "Open it.");
            case Construction::Lifecycle::Yellow:
                return Make(Cause::TestRun, testDone ? Level::Note : Level::Expected, Construction::Describe(status),
                            testDone ? "The test is done: open it." : "It opens by itself when the test is done.");
            case Construction::Lifecycle::Green:
                return std::nullopt;
        }
        return Unnamed();
    }

    std::optional<Problem> OfClosures(u32 closures)
    {
        if (closures == 0)
            return std::nullopt;
        // A daily closing time is as the player set it.
        return MakePassing(Cause::ClosedForNow, (closures & ~static_cast<u32>(Construction::Daily)) != 0 ? Level::Warning : Level::Expected,
                           Construction::DescribeClosures(closures), "It opens again when the closure ends.");
    }

    std::optional<Problem> Of(Lifts::StopCause cause)
    {
        const std::string_view why = Lifts::Describe(cause);
        switch (cause)
        {
            case Lifts::StopCause::None:
                return std::nullopt;
            case Lifts::StopCause::NotInNetwork:
            case Lifts::StopCause::LineRebound:
                return Make(Cause::NoLine, Level::Serious, why, "Demolish the lift and build it again.");
            case Lifts::StopCause::NotBuilt:
                return Make(Cause::NotOpen, Level::Expected, why, "Build it first.");
            // The record's own lifecycle and closures say more: Of(Lifecycle), OfClosures.
            case Lifts::StopCause::UnderConstruction:
                return Make(Cause::NotOpen, Level::Expected, why, "Test it: it opens when the test is done.");
            case Lifts::StopCause::TestRun:
                return Make(Cause::TestRun, Level::Expected, why, "It opens by itself when the test is done.");
            case Lifts::StopCause::TemporaryClosure:
                return MakePassing(Cause::ClosedForNow, Level::Warning, why, "It opens again when the closure ends.");
            case Lifts::StopCause::NoOperators:
                return Make(Cause::NoOperator, Level::Serious, why, "Hire more operators in its details, or as many as needed.");
            case Lifts::StopCause::OutOfSeason:
            case Lifts::StopCause::AfterHours:
                return Make(Cause::OutOfHours, Level::Expected, why, {});
            case Lifts::StopCause::UnknownType:
                return Make(Cause::UnknownType, Level::Serious, why, "Demolish it and build a lift from the menu.");
            case Lifts::StopCause::Wind:
                return MakePassing(Cause::WindStop, Level::Warning, why, "It starts again by itself when the wind drops.");
            case Lifts::StopCause::Count:
                break;
        }
        return Unnamed();
    }

    std::string OnFootFrom(const Scene& scene, u64 record)
    {
        const auto* site = Construction::Find(scene);
        const auto* network = PisteNetwork::Find(scene);
        if (!site || !network)
            return {};
        TArray<Guests::FootLink> own;
        const auto& links = Guests::WaysOnFoot(scene, *network, own);
        const auto& graph = network->GetGraph();
        // Either station of a lift, or where a piste leads to.
        const auto belongs = [&](PisteNetwork::Id node)
        {
            const auto& edges = graph.Nodes.at(node);
            return std::ranges::any_of(edges.Incoming, [&](PisteNetwork::Id id)
                                       { return graph.Segments.at(id).ConstructionObject == record; }) ||
                   std::ranges::any_of(edges.Outgoing, [&](PisteNetwork::Id id)
                                       { return graph.Segments.at(id).Kind == PisteNetwork::SegmentKind::Lift && graph.Segments.at(id).ConstructionObject == record; });
        };
        // As the routing takes them: not through deep snow, and not from or to what is closed.
        const auto available = PisteNetwork::MakeAvailabilitySnapshot(scene, *network);
        const auto open = [&](PisteNetwork::Id node)
        { return available(PisteNetwork::ElementKind::Node, node).State == PisteNetwork::Availability::Open; };
        // What a way ends at: the lift that starts there, else the pistes that do.
        std::vector<u64> there;
        for (const auto& link : links)
        {
            if (!belongs(link.From) || !open(link.From) || !open(link.To) || Guests::IsTooDeep(scene, link))
                continue;
            const auto& begins = graph.Nodes.at(link.To).Outgoing;
            const bool lift = std::ranges::any_of(begins, [&](PisteNetwork::Id id)
                                                  { return graph.Segments.at(id).Kind == PisteNetwork::SegmentKind::Lift; });
            for (const PisteNetwork::Id id : begins)
            {
                const auto& segment = graph.Segments.at(id);
                if ((segment.Kind == PisteNetwork::SegmentKind::Lift) == lift && segment.ConstructionObject != 0 && segment.ConstructionObject != record &&
                    !std::ranges::contains(there, segment.ConstructionObject))
                    there.push_back(segment.ConstructionObject);
            }
        }
        std::string names;
        for (sizet i = 0; i < there.size(); ++i)
        {
            const auto found = std::ranges::find(site->Records, there[i], &Construction::Record::Id);
            if (found == site->Records.end() || !found->Present)
                continue;
            names += names.empty() ? "" : i + 1 == there.size() ? " and "
                                                                : ", ";
            names += Names::Of(scene, *found);
        }
        return names.empty() ? names : std::format("Guests walk from here to {}", names);
    }

    std::optional<Problem> Of(World::Link link, bool lift, bool lacksSnow, bool guns)
    {
        switch (link)
        {
            case World::Link::Connected:
                return std::nullopt;
            case World::Link::Missing:
                return lift ? Make(Cause::NoReturn, Level::Serious, "No piste leads from its top back to its bottom.", "Build a piste from the top station to the bottom one.")
                            : Make(Cause::NoReturn, Level::Warning, "No lift takes guests down this piste and back up.", "Start it at a lift's top station, and end it at the bottom one.");
            case World::Link::NoAccess:
                // It can still be a transfer lift, or a piste of one.
                return Make(Cause::NoAccess, lift ? Level::Note : Level::Expected, lift ? "It is too far to walk from the coach stop." : "Its lift is too far to walk to from the coach stop.",
                            std::format("Start a lift nearer to the stop: guests walk at most {} minutes.", Arrival::Tuning::kWalkLimitSeconds / 60));
            case World::Link::Closed:
                // The piste that lacks it is in the list itself.
                if (lacksSnow)
                    return MakeSnowless(Cause::ReturnClosed, Level::Expected, lift ? "The piste back down has too little snow." : "Another piste on the way back has too little snow.", guns);
                return lift ? Make(Cause::ReturnClosed, Level::Warning, "The piste back down is closed.", "Open the closed piste on the way down.")
                            : Make(Cause::ReturnClosed, Level::Warning, "Another piste on the way back down is closed.", "Open the closed piste on the way down.");
            case World::Link::Count:
                break;
        }
        return Unnamed();
    }

    std::optional<Problem> OfWayThere(bool lacksSnow, bool guns)
    {
        if (lacksSnow)
            return MakeSnowless(Cause::NoAccess, Level::Expected, "The way there lacks snow.", guns);
        return Make(Cause::NoAccess, Level::Note, "The way there is closed.", "Open the closed piste or lift that leads there.");
    }

    std::optional<Problem> OfWayHome(World::Link link, bool lacksSnow, bool guns)
    {
        switch (link)
        {
            case World::Link::Connected:
                return std::nullopt;
            case World::Link::Missing:
            case World::Link::NoAccess:
                return Make(Cause::NoReturn, Level::Serious, "No way leads from it back to where guests arrive.", "Build a piste from there down to where guests arrive.");
            case World::Link::Closed:
                // The piste that lacks it is in the list itself.
                if (lacksSnow)
                    return MakeSnowless(Cause::ReturnClosed, Level::Expected, "The way back to where guests arrive lacks snow.", guns);
                return Make(Cause::ReturnClosed, Level::Warning, "The way back to where guests arrive is closed.", "Open the closed piste or lift on the way.");
            case World::Link::Count:
                break;
        }
        return Unnamed();
    }

    std::optional<Problem> OfDeepWay(bool home)
    {
        return Make(home ? Cause::ReturnClosed : Cause::NoAccess, Level::Note, home ? "The snow where guests walk back is too deep." : "The snow where guests walk there is too deep.",
                    "It settles within days. Joined by a piste, nobody has to walk.");
    }

    std::optional<Problem> OfCover(Snow::RunCover cover, i32 snowMm, i32 openMm, i32 opensInDays, bool guns, const CalendarDate& today)
    {
        const std::string why = Snow::DescribeCover(cover, snowMm, openMm);
        switch (cover)
        {
            case Snow::RunCover::Unmeasured:
                return Make(Cause::NoSnow, Level::Expected, why, {});
            case Snow::RunCover::Open:
                return std::nullopt;
            case Snow::RunCover::Thin:
            {
                Problem thin = Make(Cause::NoSnow, Level::Warning, why, {});
                // When it opens by itself, and what is faster once the player can build it.
                thin.Outlook = FString(Snow::DescribeOpening(opensInDays, today));
                thin.Helps = FString(guns ? "Snow guns beside it, once it is cold enough." : "");
                const u64 need = static_cast<u64>(std::max(1, openMm));
                thin.Weight = 500 - 500 * std::min(need, static_cast<u64>(std::max(0, snowMm))) / need;
                return thin;
            }
            case Snow::RunCover::Count:
                break;
        }
        return Unnamed();
    }

    std::optional<Problem> OfGoingHome(Reputation::Cause cause, u64 count, u64 arrived, bool served)
    {
        const bool hungry = cause == Reputation::Cause::Hunger;
        if ((!hungry && cause != Reputation::Cause::Cold) || count < Tuning::kManyGuests || count * Tuning::kOneInMany < arrived)
            return std::nullopt;
        const std::string_view why = hungry ? (served ? "They found no place to eat in time." : "They had nowhere to eat.")
                                            : (served ? "They found no place to warm up in time." : "They had nowhere to warm up.");
        Problem problem = Make(hungry ? Cause::GuestsHungry : Cause::GuestsCold, Level::Warning, why, std::string(Reputation::Describe(cause, false).Helps) + ".");
        problem.What = FString(std::format("{} {}", Grouped(static_cast<i64>(count)), problem.What.ToView()));
        problem.DailyEvent = FString(DailyEventOf(cause));
        problem.Weight = 250 * std::min(count, arrived) / std::max<u64>(1, arrived);
        return problem;
    }

    std::optional<Problem> Of(Snow::Outcome outcome, bool piste)
    {
        const Cause idle = piste ? Cause::NotGroomed : Cause::NoSnowMade;
        const std::string_view why = Snow::Describe(outcome);
        switch (outcome)
        {
            case Snow::Outcome::Waiting:
            case Snow::Outcome::Packed:
            case Snow::Outcome::Natural:
            case Snow::Outcome::Producing:
            case Snow::Outcome::Stocked:
            case Snow::Outcome::Working:
                return std::nullopt;
            case Snow::Outcome::Steep:
                return Make(Cause::NotGroomed, Level::Note, why, "Better grooming machines climb steeper ground.");
            case Snow::Outcome::NoShift:
                return Make(Cause::NotGroomed, Level::Note, why, "Groom it first, or build a groomer depot.");
            case Snow::Outcome::NoSnow:
                return Make(Cause::NotGroomed, Level::Expected, why, {});
            case Snow::Outcome::NoFunds:
                return Make(idle, Level::Warning, why, "Finance shows what costs most, and the loans on offer.");
            case Snow::Outcome::Warm:
            case Snow::Outcome::Deep:
                return Make(Cause::NoSnowMade, Level::Expected, why, {});
            case Snow::Outcome::NoRun:
                return Make(Cause::NoSnowMade, Level::Warning, why, "Open the piste beside it, or build the gun closer to one.");
            case Snow::Outcome::NoCoverage:
                return Make(Cause::NoSnowMade, Level::Warning, why, "Open or build a reservoir within 500 m.");
            case Snow::Outcome::Dry:
                return Make(Cause::NoSnowMade, Level::Warning, why, "Rain and melt water fill it; a second reservoir holds more.");
            // Closed since: Of(Lifecycle) speaks for the record now.
            case Snow::Outcome::Closed:
                return Make(Cause::NotOpen, Level::Expected, why, {});
            case Snow::Outcome::Locked:
                return Make(idle, Level::Note, why, "Research shows what is missing.");
            case Snow::Outcome::Count:
                break;
        }
        return Unnamed();
    }

    std::optional<Problem> Of(SkiSchool::Status status, bool guns)
    {
        const std::string_view why = SkiSchool::Describe(status);
        switch (status)
        {
            case SkiSchool::Status::Teaching:
                return std::nullopt;
            case SkiSchool::Status::NotOpen:
                return Make(Cause::NotOpen, Level::Expected, why, "Open it.");
            case SkiSchool::Status::NoInstructors:
                return Make(Cause::NoLessons, Level::Warning, why, "Hire an instructor in its panel.");
            case SkiSchool::Status::NoSnow:
            {
                Problem bare = Make(Cause::NoLessons, Level::Warning, why, {});
                Advise(bare, guns ? "Make snow there, or wait until it snows." : "Wait until it snows.", guns);
                return bare;
            }
            case SkiSchool::Status::AfterHours:
                return Make(Cause::OutOfHours, Level::Expected, why, {});
            case SkiSchool::Status::Count:
                break;
        }
        return Unnamed();
    }

    std::optional<Problem> Of(Guests::FoodStopState state, f32 metres)
    {
        const auto problem = [why = Guests::Describe(state, metres)](std::string_view helps)
        { return Make(Cause::NoGuests, Level::Warning, why, helps); };
        switch (state)
        {
            case Guests::FoodStopState::None:
                return problem("Build it beside a station, or where a piste ends.");
            case Guests::FoodStopState::Open:
                return std::nullopt;
            case Guests::FoodStopState::Closed:
                return problem("Open the lift or piste that ends there; a piste needs snow too.");
            case Guests::FoodStopState::NoWayThere:
                return problem("An open lift, or an open piste with snow, has to lead there.");
            case Guests::FoodStopState::NoWayHome:
                return problem("An open lift, or an open piste with snow, has to lead on to the base.");
            case Guests::FoodStopState::Count:
                break;
        }
        return Unnamed();
    }

    std::optional<Problem> OfSeats(u32 missed, u32 atNoon)
    {
        if (missed < Tuning::kManyWithoutSeat)
            return std::nullopt;
        Problem full = Make(2 * atNoon >= missed ? Cause::FullAtNoon : Cause::FullToday, Level::Warning, std::format("{} guests found no free seat today.", Grouped(missed)),
                            "Build another hut where they pass, or a restaurant.");
        full.Weight = std::min<u64>(missed, 1'000);
        return full;
    }

    Problem OfNoFoodArea(bool closedFood, std::string_view closedName)
    {
        if (closedFood)
        {
            const std::string why = closedName.empty()
                                        ? "A built hut stands closed there, and hungry guests cannot reach any open one."
                                        : std::format("{} stands closed there, and hungry guests cannot reach any open one.", closedName);
            const std::string helps = closedName.empty() ? "Open the closed hut there." : std::format("Open {}.", closedName);
            Problem problem = Make(Cause::NoFoodInReach, Level::Warning, why, helps);
            problem.Weight = 220;
            return problem;
        }
        Problem problem = Make(Cause::NoFoodInReach, Level::Warning, "Hungry guests here cannot reach any open hut or restaurant.",
                               "Build a hut or restaurant beside this lift, or connect it to one.");
        problem.Weight = 180;
        return problem;
    }

    std::optional<Problem> Of(Patrol::SweepState state, bool held, bool crewless, bool liftsOpen)
    {
        const std::string_view why = Patrol::Describe(state, held);
        switch (state)
        {
            case Patrol::SweepState::Closed: // its record says why
            case Patrol::SweepState::Swept:
                return std::nullopt;
            case Patrol::SweepState::Pending:
                if (!held)
                    return Make(Cause::Unswept, crewless ? Level::Warning : Level::Expected, why, "Hire patrollers in its details, or set the crew to auto.");
                [[fallthrough]];
            case Patrol::SweepState::Sweeping:
                if (!held)
                    return std::nullopt;
                // Before the lifts open nobody misses it; after that the crew still gets there by itself.
                return Make(Cause::SweepPending, liftsOpen ? Level::Note : Level::Expected, why, "Let it be checked first, or hire another patroller.");
            case Patrol::SweepState::Count:
                break;
        }
        return Unnamed();
    }

    std::optional<Problem> OfMoney(Ledger::Money cash, Economy::DistressStage stage)
    {
        if (cash < 0)
            return Make(Cause::Debt, Level::Serious, std::format("Cash is {}.", Amount(cash)), "Finance shows what costs most, and the loans on offer.");
        switch (stage)
        {
            case Economy::DistressStage::Healthy:
                return std::nullopt;
            case Economy::DistressStage::Illiquid:
                return Make(Cause::Debt, Level::Serious, "A loan is overdue.", "Repay it in Finance.");
            case Economy::DistressStage::Restructuring:
                return Make(Cause::Debt, Level::Serious, "It cannot pay its debts, so new loans are frozen.", "Repay the overdue loans, or draw the emergency credit.");
        }
        return Unnamed();
    }

    // ── The resort ──────────────────────────────────────────────────────────

    TArray<Problem> About(const Scene& scene, u64 record)
    {
        const Reading reading(scene);
        if (!reading.Site || record == 0)
            return {};
        const auto found = std::ranges::find(reading.Site->Records, record, &Record::Id);
        if (found == reading.Site->Records.end() || !found->Present)
            return {};
        auto problems = OfRecord(reading, *found);
        const TArray<FString> name{ FString(NameOf(reading, *found)) };
        for (Problem& problem : problems)
            problem.What = FString(Named(name, problem));
        return problems;
    }

    TArray<Problem> Collect(const Scene& scene)
    {
        const Reading reading(scene);
        TArray<Problem> rows;
        OfMoney(reading, rows);
        OfGuests(reading, rows);
        const i32 ofTheResort = rows.Num();
        TArray<TArray<FString>> names;
        names.SetNum(ofTheResort);
        if (reading.Site)
        {
            for (const Record& record : reading.Site->Records)
            {
                if (!record.Present)
                    continue;
                for (Problem& problem : OfRecord(reading, record))
                {
                    if (problem.Level == Level::Expected)
                        continue;
                    i32 row = ofTheResort;
                    while (row < rows.Num() && !SameRow(rows[row], problem))
                        ++row;
                    if (row == rows.Num())
                    {
                        rows.Add(std::move(problem));
                        names.Add(TArray<FString>{});
                    }
                    else
                    {
                        Join(rows[row], problem, record.Id, reading.Guns);
                    }
                    names[row].Add(FString(NameOf(reading, record)));
                }
            }
        }
        for (i32 row = ofTheResort; row < rows.Num(); ++row)
            rows[row].What = FString(Named(names[row], rows[row]));
        // Stable: equal ones keep the order they were built in.
        std::ranges::stable_sort(rows, [](const Problem& a, const Problem& b)
                                 { return a.Level != b.Level ? a.Level > b.Level : a.Weight > b.Weight; });
        return rows;
    }

    // ── Scripts ─────────────────────────────────────────────────────────────

#if OLO_ENABLE_CSHARP_SCRIPTING
    namespace
    {
        // The causes ProblemList.cs asks for by number.
        static_assert(static_cast<u32>(Cause::NotOpen) == 0 && static_cast<u32>(Cause::TestRun) == 1 && static_cast<u32>(Cause::NoLine) == 3 && static_cast<u32>(Cause::NoOperator) == 5 &&
                      static_cast<u32>(Cause::OutOfHours) == 6 && static_cast<u32>(Cause::NoAccess) == 8 && static_cast<u32>(Cause::NoReturn) == 9 && static_cast<u32>(Cause::ReturnClosed) == 10 && static_cast<u32>(Cause::LiftStopped) == 11 && static_cast<u32>(Cause::LongQueue) == 7 &&
                      static_cast<u32>(Cause::SweepPending) == 12 && static_cast<u32>(Cause::Unswept) == 13 && static_cast<u32>(Cause::SkierHurt) == 14 && static_cast<u32>(Cause::NoSnow) == 15 &&
                      static_cast<u32>(Cause::NotGroomed) == 16 && static_cast<u32>(Cause::NoSnowMade) == 17 && static_cast<u32>(Cause::GuestTrouble) == 21 && static_cast<u32>(Cause::Debt) == 22 &&
                      static_cast<u32>(Cause::MoneyRunsOut) == 23 && static_cast<u32>(Cause::GuestsHungry) == 24 && static_cast<u32>(Cause::GuestsCold) == 25 && static_cast<u32>(Cause::WayHeld) == 26 && static_cast<u32>(Cause::WindStop) == 27 &&
                      static_cast<u32>(Cause::FullAtNoon) == 28);

        // One line a problem: "level\tcause\tlift\tthings\tweight\twhat\twhy\thelps\toutlook\tdaily event", the things
        // separated by spaces. ProblemList.Parse reads it.
        MonoString* Rows(const TArray<Problem>& problems)
        {
            std::string text;
            for (const Problem& problem : problems)
            {
                std::string things;
                for (const u64 id : problem.Things)
                    things += (things.empty() ? "" : " ") + std::to_string(id);
                text += std::format("{}{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}", text.empty() ? "" : "\n", static_cast<u32>(problem.Level), static_cast<u32>(problem.Cause),
                                    problem.Lift, things, problem.Weight, ScriptText::Escape(problem.What.ToView()), ScriptText::Escape(problem.Why.ToView()),
                                    ScriptText::Escape(problem.Helps.ToView()), ScriptText::Escape(problem.Outlook.ToView()), ScriptText::Escape(problem.DailyEvent.ToView()));
            }
            return ScriptText::ToMono(text);
        }

        // Null before there is a world to read.
        MonoString* ScriptGetList()
        {
            const Scene* scene = ScriptEngine::GetSceneContext();
            return scene && Clock::Find(*scene) ? Rows(Collect(*scene)) : nullptr;
        }

        MonoString* ScriptGetAbout(u64 record)
        {
            const Scene* scene = ScriptEngine::GetSceneContext();
            return scene ? Rows(About(*scene, record)) : nullptr;
        }

        MonoString* ScriptGetOnFoot(u64 record)
        {
            const Scene* scene = ScriptEngine::GetSceneContext();
            return scene ? ScriptText::ToMono(OnFootFrom(*scene, record)) : nullptr;
        }

        // Mirrored by ProblemText in Assets/Scripts/Source/UI/ProblemList.cs.
        enum class Text : u32
        {
            Lift, // Lifts::StopCause, with the wind in km/h in place of the metres
            LiftClosing,
            Snow,       // Snow::Outcome
            School,     // SkiSchool::Status
            FoodStop,   // Guests::FoodStopState, with its metres
            Reputation, // Reputation::Cause: what happened, a line break, what helps
            DailyEvent, // Reputation::Cause, Hunger or Cold: Problem::DailyEvent
        };

        // A published state value in the module's words; empty for one without any.
        MonoString* ScriptGetWords(u32 text, u32 value, f32 metres)
        {
            switch (static_cast<Text>(text))
            {
                case Text::Lift:
                {
                    const auto cause = static_cast<Lifts::StopCause>(value);
                    const u32 wind = std::isfinite(metres) && metres > 0.0f ? static_cast<u32>(std::min(metres, 1'000.0f)) : 0;
                    return ScriptText::ToMono(Lifts::Describe({ cause == Lifts::StopCause::None ? Lifts::LiftState::Running : Lifts::LiftState::Stopped, cause, wind }, 0));
                }
                case Text::LiftClosing:
                    return ScriptText::ToMono(Lifts::Describe({ Lifts::LiftState::Closing, static_cast<Lifts::StopCause>(value) }, 0));
                case Text::Snow:
                    return ScriptText::ToMono(Snow::Describe(static_cast<Snow::Outcome>(value)));
                case Text::School:
                    return ScriptText::ToMono(SkiSchool::Describe(static_cast<SkiSchool::Status>(value)));
                case Text::FoodStop:
                    return ScriptText::ToMono(Guests::Describe(static_cast<Guests::FoodStopState>(value), std::isfinite(metres) ? metres : 0.0f));
                case Text::Reputation:
                {
                    const Scene* scene = ScriptEngine::GetSceneContext();
                    const auto words = Reputation::Describe(static_cast<Reputation::Cause>(value), scene && Snow::HasGunResearch(*scene));
                    return ScriptText::ToMono(std::string(words.What) + '\n' + std::string(words.Helps));
                }
                case Text::DailyEvent:
                    return ScriptText::ToMono(DailyEventOf(static_cast<Reputation::Cause>(value)));
            }
            return ScriptText::ToMono({});
        }
    } // namespace
#endif

    void Register([[maybe_unused]] GameModuleRegistry& registry)
    {
#if OLO_ENABLE_CSHARP_SCRIPTING
        registry.AddScriptBinding("Kestrel.InternalCalls::Problems_GetList", reinterpret_cast<const void*>(&ScriptGetList));
        registry.AddScriptBinding("Kestrel.InternalCalls::Problems_GetAbout", reinterpret_cast<const void*>(&ScriptGetAbout));
        registry.AddScriptBinding("Kestrel.InternalCalls::Problems_GetOnFoot", reinterpret_cast<const void*>(&ScriptGetOnFoot));
        registry.AddScriptBinding("Kestrel.InternalCalls::Problems_GetWords", reinterpret_cast<const void*>(&ScriptGetWords));
#endif
    }
} // namespace Kestrel::Problems
