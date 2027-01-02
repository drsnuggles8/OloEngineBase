#include "OloEnginePCH.h"

#include "Kestrel/Guests/KestrelGuests.h"

#include "Kestrel/Arrival/KestrelArrival.h"
#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Lifts/KestrelLiftWind.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Patrol/KestrelPatrol.h"
#include "Kestrel/Simulation/FirstDescent.h"
#include "Kestrel/SkiSchool/KestrelSkiSchool.h"
#include "Kestrel/Snow/KestrelRunSnow.h"
#include "Kestrel/Time/KestrelCalendar.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelGeoReference.h"

#include "OloEngine/Atmosphere/Ephemeris.h"
#include "OloEngine/Scene/Scene.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <functional>
#include <optional>
#include <queue>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

// The guests' shared routing tables (#1745): one build serves every guest's
// choices until the network, the construction lifecycle, the content or the set
// of running lifts changes. Every table is a function of authoritative state at
// the instant it is built, so a load rebuilds the same tables.

namespace Kestrel::Guests
{
    using namespace OloEngine;

    namespace
    {
        constexpr u32 kTiers = 3;

        // Mixes one value into a 64-bit key (FNV-1a over its bytes).
        void Mix(u64& key, u64 value)
        {
            for (u32 i = 0; i < 8; ++i)
            {
                key ^= (value >> (8 * i)) & 0xFF;
                key *= 1099511628211ull;
            }
        }

        // The published rank of a rating ID (G-08: what the guest reads on the
        // map and the board), or the unrated rank.
        u8 RankOf(const ContentDatabase* content, const FString& rating)
        {
            if (!content || rating.IsEmpty())
                return 0;
            const ContentDefinition* rule = content->Find(rating.ToView());
            if (!rule || rule->Type.ToView() != Content::kPisteRule)
                return 0;
            const auto rank = rule->GetInteger("Rank");
            return rank && *rank >= 1 && *rank <= 3 ? static_cast<u8>(*rank) : 0;
        }

        // Where guests come to the network and leave it: an access node, or in the start
        // valley a station they reach on foot.
        bool IsHome(const Arrival::Valley* valley, const PisteNetwork::Network& network, const PisteNetwork::Node& node)
        {
            return valley ? Arrival::OnFoot(*valley, network, node) : node.Kind == PisteNetwork::NodeKind::Access;
        }

        constexpr f64 kSquaredWalk = Tuning::kWalkMetres * Tuning::kWalkMetres;

        f64 SquaredMetres(const PisteNetwork::Node& node, f64 x, f64 z)
        {
            const f64 dx = node.Position.X / 100.0 - x;
            const f64 dz = node.Position.Z / 100.0 - z;
            return dx * dx + dz * dz;
        }

        // The nodes within walking distance that `open` admits, the nearest first. Ties use the first node ID.
        template<typename IsOpen>
        std::vector<std::pair<u64, f64>> StopsAround(const PisteNetwork::Network& network, f64 x, f64 z, IsOpen&& open)
        {
            std::vector<std::pair<u64, f64>> stops;
            for (const auto& [id, node] : network.GetNodes())
            {
                if (const f64 distance = SquaredMetres(node, x, z); distance <= kSquaredWalk && open(PisteNetwork::ElementKind::Node, id))
                    stops.emplace_back(id, distance);
            }
            std::ranges::sort(stops, [](const auto& a, const auto& b)
                              { return a.second != b.second ? a.second < b.second : a.first < b.first; });
            return stops;
        }

        // Whether guests come past an open node and get home from it, over the open runs
        // and the lifts that would run in opening hours. At the highest ability tier,
        // which skis every rank: a stop only experts pass still sells lunch.
        template<typename IsOpen>
        FoodStopState WaysAt(const Scene& scene, const PisteNetwork::Network& network, u64 stop, IsOpen&& open)
        {
            const auto& nodes = network.GetNodes();
            const auto& graph = network.GetGraph();
            const auto* valley = Arrival::Of(scene);
            if (IsHome(valley, network, nodes.at(stop)))
                return FoodStopState::Open;
            const auto* lifts = Lifts::Find(scene);
            const u64 now = Clock::Now(scene);
            const auto usable = [&](u64 id, const PisteNetwork::Segment& segment)
            {
                if (!open(PisteNetwork::ElementKind::Segment, id) || !open(PisteNetwork::ElementKind::Node, segment.From) ||
                    !open(PisteNetwork::ElementKind::Node, segment.To))
                    return false;
                if (segment.Kind != PisteNetwork::SegmentKind::Lift)
                    return true;
                const Lifts::Lift* lift = lifts ? Lifts::FindLift(*lifts, id) : nullptr;
                if (!lift || !Lifts::RideSecondsOf(scene, *lift))
                    return false;
                const Lifts::StopCause cause = Lifts::StatusAt(scene, *lift, now).Cause;
                return cause == Lifts::StopCause::None || cause == Lifts::StopCause::AfterHours || cause == Lifts::StopCause::OutOfSeason ||
                       cause == Lifts::StopCause::Wind;
            };
            TArray<FootLink> own;
            const auto& onFoot = WaysOnFoot(scene, network, own);
            const auto backOnFoot = ByTo(onFoot);
            // Every node a guest can come to the stop from, or go to from it.
            const auto reach = [&](bool onward)
            {
                std::vector<u64> pending{ stop };
                std::unordered_set<u64> seen{ stop };
                while (!pending.empty())
                {
                    const u64 here = pending.back();
                    const auto& links = graph.Nodes.at(here);
                    pending.pop_back();
                    for (const FootLink& link : onward ? LinksFrom(onFoot, here) : LinksTo(backOnFoot, here))
                    {
                        const u64 next = onward ? link.To : link.From;
                        if (!seen.contains(next) && open(PisteNetwork::ElementKind::Node, next) && !IsTooDeep(scene, link))
                        {
                            seen.insert(next);
                            pending.push_back(next);
                        }
                    }
                    for (const u64 id : onward ? links.Outgoing : links.Incoming)
                    {
                        const auto& segment = graph.Segments.at(id);
                        const u64 next = onward ? segment.To : segment.From;
                        if (seen.contains(next) || !usable(id, segment))
                            continue;
                        seen.insert(next);
                        pending.push_back(next);
                    }
                }
                return seen;
            };
            // A guest goes home to the access node they came in by, not to any other. In the
            // start valley they walk home from any station they could have come to.
            const auto from = reach(false);
            const auto to = reach(true);
            const auto home = [&](u64 id)
            { return IsHome(valley, network, nodes.at(id)); };
            const bool anyHome = valley && std::ranges::any_of(to, home);
            FoodStopState state = FoodStopState::NoWayThere;
            for (const u64 id : from)
            {
                if (!home(id))
                    continue;
                if (anyHome || to.contains(id))
                    return FoodStopState::Open;
                state = FoodStopState::NoWayHome;
            }
            return state;
        }

        bool IsOpenKitchen(const Scene& scene, const Construction::Record& record)
        {
            if (!record.Present || record.Kind != Construction::Kind::Building || !ServesFood(record.Definition.ToView()))
                return false;
            const auto gate = Construction::QueryAvailability(scene, record.Id);
            return gate && gate->AllowsPassengerRevenue();
        }

        // A green facility serves every open network node within walking distance: two lifts side by
        // side share the hut between them. Several can share a node, too: guests take a seat in the
        // first that has one (#2318).
        template<typename IsOpen>
        void LocateServices(const Scene& scene, const PisteNetwork::Network& network, RoutingCache& cache, IsOpen&& open)
        {
            const auto* site = Construction::Find(scene);
            if (!site)
                return;
            const auto content = Content::ForScene(scene);
            const i32 nodes = cache.NodeIds.Num();
            for (const auto& record : site->Records)
            {
                if (!IsOpenKitchen(scene, record))
                    continue;
                const auto* definition = content ? content->Find(record.Definition.ToView()) : nullptr;
                const auto seats = [&](std::string_view field)
                { return static_cast<u32>(definition ? definition->GetInteger(field).value_or(0) : 0); };
                for (const auto& [id, distance] : StopsAround(network, record.Center.x, record.Center.z, open))
                {
                    const u32 stop = NodeIndex(cache, id);
                    if (stop == kUnreachable)
                        continue;
                    cache.SeatStops.Add({ record.Id, stop, seats(record.Extended ? "ExtendedSeatsInside" : "SeatsInside"), seats("SeatsTerrace") });
                    if (cache.Service.IsEmpty())
                    {
                        cache.Service.SetNum(nodes * static_cast<i32>(kTiers));
                        cache.ServiceAny.SetNum(nodes * static_cast<i32>(kTiers));
                    }
                    for (i32 i = static_cast<i32>(stop); i < nodes * static_cast<i32>(kTiers); i += nodes)
                    {
                        if (cache.Service[i].Building == 0)
                            cache.Service[i] = { record.Id, stop, 0, kUnreachable };
                        if (cache.ServiceAny[i].Building == 0)
                            cache.ServiceAny[i] = { record.Id, stop, 0, kUnreachable };
                    }
                }
            }
        }

        // The ski schools that can teach and the nodes their pupils walk from, as for
        // LocateServices: every open one within walking distance (#1859). One that
        // cannot says so on the board (G-08): it is left out, so that nobody sets off for
        // it and it hides no school farther away.
        template<typename IsOpen>
        void LocateLessons(const Scene& scene, const PisteNetwork::Network& network, RoutingCache& cache, IsOpen&& open)
        {
            const i32 nodes = cache.NodeIds.Num();
            for (const SkiSchool::School& school : SkiSchool::SchoolsOf(scene))
            {
                if (!SkiSchool::CanTeach(scene, school))
                    continue;
                for (const auto& [id, distance] : StopsAround(network, school.Center.x, school.Center.z, open))
                {
                    const u32 stop = NodeIndex(cache, id);
                    if (stop == kUnreachable)
                        continue;
                    cache.LessonStops.Add({ school.Id, stop });
                    if (cache.Lesson.IsEmpty())
                        cache.Lesson.SetNum(nodes * static_cast<i32>(kTiers));
                    for (i32 i = static_cast<i32>(stop); i < nodes * static_cast<i32>(kTiers); i += nodes)
                    {
                        if (cache.Lesson[i].Building == 0)
                            cache.Lesson[i] = { school.Id, stop, 0, kUnreachable };
                    }
                }
            }
        }

        // Shortest times to the nearest of `targets` over the reversed edges `allowed` admits.
        // `distance` is one row of N entries.
        template<typename Allowed>
        void ReverseDijkstra(const RoutingCache& cache, const TArray<u32>& inStart, const TArray<u32>& inSegments, std::span<const u32> targets,
                             u32* distance, Allowed&& allowed, ServiceRoute* services = nullptr, FootShare* onFoot = nullptr)
        {
            const u32 nodes = static_cast<u32>(cache.NodeIds.Num());
            std::fill(distance, distance + nodes, kUnreachable);
            using Entry = std::pair<u64, u32>;
            std::priority_queue<Entry, std::vector<Entry>, std::greater<>> open;
            // By the cost, and with `onFoot` of two that cost the same the one on which the skis are carried less often.
            const auto keyOf = [](u64 cost, u32 carried)
            { return cost << 16 | std::min(carried, 0xFFFFu); };
            const auto known = [&](u32 node)
            { return distance[node] == kUnreachable ? ~0ull : keyOf(distance[node], onFoot ? onFoot[node].Carried : 0); };
            if (onFoot)
                std::fill(onFoot, onFoot + nodes, FootShare{});
            if (services)
            {
                // All open stops seed one search per tier, regardless of guest count.
                for (u32 node = 0; node < nodes; ++node)
                {
                    if (services[node].Building != 0)
                    {
                        distance[node] = 0;
                        open.emplace(0, node);
                    }
                }
            }
            else
            {
                for (const u32 target : targets)
                {
                    distance[target] = 0;
                    open.emplace(0, target);
                }
            }
            while (!open.empty())
            {
                const auto [key, node] = open.top();
                open.pop();
                if (key != known(node))
                    continue;
                for (u32 i = inStart[static_cast<i32>(node)]; i < inStart[static_cast<i32>(node) + 1]; ++i)
                {
                    const RoutingSegment& segment = cache.Segments[static_cast<i32>(inSegments[static_cast<i32>(i)])];
                    if (!allowed(segment))
                        continue;
                    const u64 cost = static_cast<u64>(distance[node]) + segment.Travel + segment.Reluctance;
                    if (cost >= kUnreachable)
                        continue;
                    const FootShare share = onFoot ? FootShare{ onFoot[node].Seconds + (segment.Walk ? segment.Travel : 0), onFoot[node].Carried + (segment.Walk && !segment.OnSkis ? 1u : 0u) } : FootShare{};
                    const u64 next = keyOf(cost, share.Carried);
                    if (next < known(segment.From))
                    {
                        distance[segment.From] = static_cast<u32>(cost);
                        if (onFoot)
                            onFoot[segment.From] = share;
                        if (services)
                        {
                            const u32 reluctance = services[node].Reluctance + segment.Reluctance;
                            services[segment.From] = { services[node].Building, services[node].Stop, static_cast<u32>(cost) - reluctance, inSegments[static_cast<i32>(i)], reluctance };
                        }
                        open.emplace(next, segment.From);
                    }
                }
            }
        }

        // The slowest skiing (per mille of a run's TravelSeconds) of any guest of
        // `tier`: the one with the least skill the tier allows.
        i64 SlowestFactor(u32 tier)
        {
            return static_cast<i64>(Tuning::kSlowest) - static_cast<i64>(LeastSkillOf(tier)) * Tuning::kSpeedSlope / 1'000;
        }

        // The latest moment to leave each node and still get home, as seconds
        // before the lifts' closing (HomeSlack): a minimum over every way home,
        // where a run adds its time at the tier's slowest guest's speed and a lift adds
        // its ride and must be boarded at least a second before closing. A way
        // with no lift has no deadline (kNoDeadline plus its runs, below 0). Each
        // step only raises the slack, so a Dijkstra over it is exact.
        void SlackDijkstra(const RoutingCache& cache, const TArray<u32>& inStart, const TArray<u32>& inSegments, std::span<const u32> targets, u32 tier,
                           i64* slack)
        {
            const u32 nodes = static_cast<u32>(cache.NodeIds.Num());
            std::fill(slack, slack + nodes, kNoWayHome);
            using Entry = std::pair<i64, u32>;
            std::priority_queue<Entry, std::vector<Entry>, std::greater<>> open;
            for (const u32 target : targets)
            {
                slack[target] = kNoDeadline;
                open.emplace(kNoDeadline, target);
            }
            while (!open.empty())
            {
                const auto [value, node] = open.top();
                open.pop();
                if (value != slack[node])
                    continue;
                for (u32 i = inStart[static_cast<i32>(node)]; i < inStart[static_cast<i32>(node) + 1]; ++i)
                {
                    const RoutingSegment& segment = cache.Segments[static_cast<i32>(inSegments[static_cast<i32>(i)])];
                    if (segment.Ski && segment.Rank > tier)
                        continue;
                    // A run as SpeedTravel charges it (at least a second), at the tier's
                    // slowest factor: never less than any guest of the tier takes.
                    // On foot all are equally fast.
                    const i64 next = segment.Walk  ? value + segment.Travel
                                     : segment.Ski ? value + std::max<i64>(1, static_cast<i64>(segment.Travel) * SlowestFactor(tier) / 1'000)
                                                   : std::max<i64>(value + segment.Travel, 1);
                    if (next < slack[segment.From])
                    {
                        slack[segment.From] = next;
                        open.emplace(next, segment.From);
                    }
                }
            }
        }

        // The ski patrol whose held runs the tables leave out (#1857), or null. Before
        // the day's opening nobody skis: the holds count from then on, so the morning's
        // sweeps do not rebuild the tables one by one.
        const KestrelPatrolComponent* HoldingPatrol(const Scene& scene, u64 at)
        {
            const auto* clock = Clock::Find(scene);
            const u32 open = (clock ? Clock::ConfigOf(*clock) : CalendarConfig{}).LiftsOpenSecond;
            return at % kSecondsPerDay >= open ? Patrol::Find(scene) : nullptr;
        }

        // A ski segment's length on the map in tenths of a millimetre, at least 1. Its samples lie on
        // whole centimetres and a square root is rounded exactly, so every machine gets the same.
        u64 LengthOf(const PisteNetwork::Corridor& corridor)
        {
            u64 length = 0;
            for (i32 i = 1; i < corridor.Samples.Num(); ++i)
            {
                const auto& a = corridor.Samples[i - 1].Position;
                const auto& b = corridor.Samples[i].Position;
                const f64 x = static_cast<f64>(b.X) - a.X;
                const f64 z = static_cast<f64>(b.Z) - a.Z;
                length += static_cast<u64>(std::sqrt(x * x + z * z) * 100.0);
            }
            return std::max<u64>(1, length);
        }

        void Build(const Scene& scene, RoutingCache& cache, u64 at, const KestrelPatrolComponent* patrol)
        {
            cache.NodeIds.Reset();
            cache.OutStart.Reset();
            cache.OutSegments.Reset();
            cache.Segments.Reset();
            cache.Lifts.Reset();
            cache.Homes.Reset();
            cache.SeatStops.Reset();
            cache.Service.Reset();
            cache.ServiceAny.Reset();
            cache.LessonStops.Reset();
            cache.Lesson.Reset();
            cache.SkiToLift.Reset();
            cache.FootToLift.Reset();
            cache.ReachStart.Reset();
            cache.ReachLifts.Reset();
            cache.HomeSki.Reset();
            cache.HomeAny.Reset();
            cache.HomeSlack.Reset();
            cache.Valid = true;

            const auto* network = PisteNetwork::Find(scene);
            if (!network)
                return;
            const auto content = Content::ForScene(scene);
            const auto availability = PisteNetwork::MakeAvailabilitySnapshot(scene, *network);
            const auto open = [&](PisteNetwork::ElementKind kind, u64 id)
            {
                return availability(kind, id).State == PisteNetwork::Availability::Open;
            };

            const auto* valley = Arrival::Of(scene);
            cache.SharedHome = valley != nullptr;
            for (const auto& [id, node] : network->GetNodes())
            {
                cache.NodeIds.Add(id);
                if (IsHome(valley, *network, node))
                    cache.Homes.Add(static_cast<u32>(cache.NodeIds.Num() - 1));
            }
            const u32 nodes = static_cast<u32>(cache.NodeIds.Num());

            LocateServices(scene, *network, cache, open);
            LocateLessons(scene, *network, cache, open);

            // The ranks guests read: the highest published rank of the pistes a
            // segment belongs to (current conditions where posted, else advertised).
            std::unordered_map<u64, u8> ranks;
            std::unordered_map<u64, u8> assessed;
            for (const auto& [id, piste] : network->GetPistes())
            {
                const u8 rank = RankOf(content.Raw(), piste.Current.IsEmpty() ? piste.Advertised : piste.Current);
                const u8 physical = RankOf(content.Raw(), piste.Assessed);
                for (const u64 segment : piste.Segments)
                {
                    u8& difficulty = assessed[segment];
                    difficulty = std::max(difficulty, physical);
                    u8& known = ranks[segment];
                    known = std::max(known, rank == 0 ? Tuning::kUnratedRank : rank);
                }
            }

            // The running lifts: the only lift segments a guest may take.
            std::unordered_map<u64, u32> rides;
            if (const auto* lifts = Lifts::Find(scene))
            {
                for (const Lifts::Lift& lift : lifts->Operated)
                {
                    if (Lifts::StatusAt(scene, lift, at).State != Lifts::LiftState::Running)
                        continue;
                    if (const auto ride = Lifts::RideSecondsOf(scene, lift))
                        rides.emplace(lift.Id, std::max(1u, *ride));
                }
            }

            // The length of each piste, and the part of it each of its segments takes, side by side in
            // the order of their IDs. That is from the top down unless a junction split the piste later;
            // the parts only have to cover it without a gap. Not by travel time: that is whole seconds for
            // each segment, so many short ones would take more than their share.
            std::unordered_map<u64, u64> lengths;
            std::unordered_map<u64, std::pair<u64, u64>> parts;
            constexpr u64 kInAMetre = 10'000; // of LengthOf
            const auto isPart = [](const PisteNetwork::Segment& segment)
            { return segment.Kind == PisteNetwork::SegmentKind::Ski && segment.ConstructionObject != 0; };
            for (const auto& [id, segment] : network->GetGraph().Segments)
            {
                if (!isPart(segment))
                    continue;
                u64& length = lengths[segment.ConstructionObject];
                const u64 from = length;
                length += LengthOf(network->GetCorridors().at(id));
                parts[id] = { from, length };
            }

            // The ways on foot first: they have no ID, and the segments are in the order of theirs.
            for (i32 i = 0; i < cache.FootLinks.Num(); ++i)
            {
                const FootLink& link = cache.FootLinks[i];
                if (cache.TooDeep[i] || !open(PisteNetwork::ElementKind::Node, link.From) || !open(PisteNetwork::ElementKind::Node, link.To))
                    continue;
                RoutingSegment walk;
                walk.From = NodeIndex(cache, link.From);
                walk.To = NodeIndex(cache, link.To);
                walk.OnSkis = link.OnSkis;
                walk.Travel = link.Seconds;
                walk.Reluctance = link.OnSkis ? 0 : Tuning::kFootReluctance;
                walk.Walk = true;
                cache.Segments.Add(walk);
            }

            for (const auto& [id, segment] : network->GetGraph().Segments)
            {
                // A run waits for its opening sweep (#1857).
                if (patrol && segment.Kind == PisteNetwork::SegmentKind::Ski && Patrol::HoldsRun(*patrol, id))
                    continue;
                if (!open(PisteNetwork::ElementKind::Segment, id) || !open(PisteNetwork::ElementKind::Node, segment.From) ||
                    !open(PisteNetwork::ElementKind::Node, segment.To))
                    continue;
                RoutingSegment routed;
                routed.Id = id;
                routed.From = NodeIndex(cache, segment.From);
                routed.To = NodeIndex(cache, segment.To);
                routed.Capacity = segment.Capacity;
                if (segment.Kind == PisteNetwork::SegmentKind::Lift)
                {
                    const auto ride = rides.find(id);
                    if (ride == rides.end())
                        continue;
                    routed.Ski = false;
                    routed.Travel = ride->second;
                    routed.Lift = cache.Lifts.Num();
                    const auto& bottom = network->GetNodes().at(segment.From).Position;
                    cache.Lifts.Add(RoutingLift{ .Id = id, .Bottom = routed.From, .Top = routed.To, .Ride = ride->second, .BottomX = bottom.X, .BottomZ = bottom.Z });
                }
                else
                {
                    routed.Travel = std::max(1u, segment.TravelSeconds);
                    if (isPart(segment))
                    {
                        const u64 length = lengths.at(segment.ConstructionObject);
                        const auto [from, to] = parts.at(id);
                        routed.Piste = segment.ConstructionObject;
                        routed.PartFrom = static_cast<u32>(from * kWholePiste / length);
                        routed.PartTo = static_cast<u32>(to * kWholePiste / length);
                        routed.WholeMetres = static_cast<u32>(length / kInAMetre);
                    }
                    else
                        routed.WholeMetres = static_cast<u32>(LengthOf(network->GetCorridors().at(id)) / kInAMetre);
                    const auto rank = ranks.find(id);
                    routed.Rank = rank != ranks.end() ? rank->second : Tuning::kUnratedRank;
                    routed.AssessedRank = std::max(routed.Rank, assessed[id]);
                    // Only the sample position is cached. An hour of weather or
                    // a refined tile may change the surface without a graph edit.
                    const auto& samples = network->GetCorridors().at(id).Samples;
                    const auto& a = samples[(samples.Num() - 1) / 2].Position;
                    const auto& b = samples[samples.Num() / 2].Position;
                    // Preserve half centimetres across snow-cell boundaries,
                    // independent of which direction the skier travels.
                    routed.SnowWidthMetres = std::max(1, static_cast<i32>(samples[samples.Num() / 2].Width / 100));
                    routed.SnowX = static_cast<f32>(static_cast<i64>(a.X) + b.X) / 200.0f;
                    routed.SnowZ = static_cast<f32>(static_cast<i64>(a.Z) + b.Z) / 200.0f;
                }
                cache.Segments.Add(routed);
            }

            // Outgoing and incoming CSR, in segment-ID order within a node.
            TArray<u32> inStart;
            TArray<u32> inSegments;
            cache.OutStart.SetNumZeroed(static_cast<i32>(nodes) + 1);
            inStart.SetNumZeroed(static_cast<i32>(nodes) + 1);
            for (const RoutingSegment& segment : cache.Segments)
            {
                ++cache.OutStart[static_cast<i32>(segment.From) + 1];
                ++inStart[static_cast<i32>(segment.To) + 1];
            }
            for (u32 i = 0; i < nodes; ++i)
            {
                cache.OutStart[static_cast<i32>(i) + 1] += cache.OutStart[static_cast<i32>(i)];
                inStart[static_cast<i32>(i) + 1] += inStart[static_cast<i32>(i)];
            }
            cache.OutSegments.SetNumZeroed(cache.Segments.Num());
            inSegments.SetNumZeroed(cache.Segments.Num());
            {
                TArray<u32> outFill = cache.OutStart;
                TArray<u32> inFill = inStart;
                for (i32 i = 0; i < cache.Segments.Num(); ++i)
                {
                    const RoutingSegment& segment = cache.Segments[i];
                    cache.OutSegments[static_cast<i32>(outFill[static_cast<i32>(segment.From)]++)] = static_cast<u32>(i);
                    inSegments[static_cast<i32>(inFill[static_cast<i32>(segment.To)]++)] = static_cast<u32>(i);
                }
            }

            const u32 liftCount = static_cast<u32>(cache.Lifts.Num());
            const u32 homeCount = HomeRows(cache);
            cache.SkiToLift.SetNumUninitialized(static_cast<i32>(kTiers * liftCount * nodes));
            if (std::ranges::any_of(cache.Segments, &RoutingSegment::Walk))
                cache.FootToLift.SetNumZeroed(static_cast<i32>(kTiers * liftCount * nodes));
            cache.HomeSki.SetNumUninitialized(static_cast<i32>(kTiers * homeCount * nodes));
            cache.HomeAny.SetNumUninitialized(static_cast<i32>(kTiers * homeCount * nodes));
            cache.HomeSlack.SetNumUninitialized(static_cast<i32>(kTiers * homeCount * nodes));
            for (u32 tier = 1; tier <= kTiers; ++tier)
            {
                const auto ski = [tier](const RoutingSegment& segment)
                { return segment.Ski && segment.Rank <= tier; };
                for (TArray<ServiceRoute>* routes : { &cache.Service, &cache.Lesson })
                {
                    if (routes->IsEmpty())
                        continue;
                    TArray<u32> distances;
                    distances.SetNumUninitialized(static_cast<i32>(nodes));
                    ReverseDijkstra(cache, inStart, inSegments, {}, distances.GetData(), ski,
                                    &(*routes)[static_cast<i32>((tier - 1) * nodes)]);
                }
                const auto any = [tier](const RoutingSegment& segment)
                { return !segment.Ski || segment.Rank <= tier; };
                if (!cache.ServiceAny.IsEmpty())
                {
                    TArray<u32> distances;
                    distances.SetNumUninitialized(static_cast<i32>(nodes));
                    ReverseDijkstra(cache, inStart, inSegments, {}, distances.GetData(), any,
                                    &cache.ServiceAny[static_cast<i32>((tier - 1) * nodes)]);
                }
                for (u32 lift = 0; lift < liftCount; ++lift)
                {
                    const auto row = static_cast<i32>(((tier - 1) * liftCount + lift) * nodes);
                    ReverseDijkstra(cache, inStart, inSegments, std::span(&cache.Lifts[static_cast<i32>(lift)].Bottom, 1), &cache.SkiToLift[row], ski, nullptr,
                                    cache.FootToLift.IsEmpty() ? nullptr : &cache.FootToLift[row]);
                }
                for (u32 home = 0; home < homeCount; ++home)
                {
                    const auto targets = cache.SharedHome ? std::span<const u32>(cache.Homes.GetData(), static_cast<sizet>(cache.Homes.Num()))
                                                          : std::span<const u32>(&cache.Homes[static_cast<i32>(home)], 1);
                    ReverseDijkstra(cache, inStart, inSegments, targets, &cache.HomeSki[static_cast<i32>(((tier - 1) * homeCount + home) * nodes)], ski);
                    const i32 row = static_cast<i32>(((tier - 1) * homeCount + home) * nodes);
                    ReverseDijkstra(cache, inStart, inSegments, targets, &cache.HomeAny[row], any);
                    SlackDijkstra(cache, inStart, inSegments, targets, tier, &cache.HomeSlack[row]);
                }
            }

            // Per tier and node, the lifts reachable by skiing (the candidates of a choice).
            cache.ReachStart.SetNumZeroed(static_cast<i32>(kTiers * nodes) + 1);
            for (u32 tier = 1; tier <= kTiers; ++tier)
            {
                for (u32 node = 0; node < nodes; ++node)
                {
                    for (u32 lift = 0; lift < liftCount; ++lift)
                    {
                        if (SkiToLift(cache, tier, lift, node) != kUnreachable)
                            cache.ReachLifts.Add(lift);
                    }
                    cache.ReachStart[static_cast<i32>((tier - 1) * nodes + node) + 1] = static_cast<u32>(cache.ReachLifts.Num());
                }
            }

            // The terrain each lift's top serves a tier: the ranks of the runs it may
            // ski from the top down to the next lift's bottom station or a base area.
            // Beyond those the terrain belongs to another lift, and is worth what it
            // takes to get there (Beyond).
            TArray<u8> stop;
            stop.SetNumZeroed(static_cast<i32>(nodes));
            for (const RoutingLift& lift : cache.Lifts)
                stop[static_cast<i32>(lift.Bottom)] = 1;
            for (const u32 home : cache.Homes)
                stop[static_cast<i32>(home)] = 1;
            TArray<u8> seen;
            TArray<u32> stack;
            for (RoutingLift& lift : cache.Lifts)
            {
                for (u32 tier = 1; tier <= kTiers; ++tier)
                {
                    seen.Reset();
                    seen.SetNumZeroed(static_cast<i32>(nodes));
                    stack.Reset();
                    stack.Add(lift.Top);
                    seen[static_cast<i32>(lift.Top)] = 1;
                    u8 mask = 0;
                    while (!stack.IsEmpty())
                    {
                        const u32 node = stack.Last();
                        stack.Pop(EAllowShrinking::No);
                        for (u32 i = cache.OutStart[static_cast<i32>(node)]; i < cache.OutStart[static_cast<i32>(node) + 1]; ++i)
                        {
                            const RoutingSegment& segment = cache.Segments[static_cast<i32>(cache.OutSegments[static_cast<i32>(i)])];
                            if (!segment.Ski || segment.Rank > tier)
                                continue;
                            if (!segment.Walk)
                                mask = static_cast<u8>(mask | (1u << segment.Rank));
                            if (!seen[static_cast<i32>(segment.To)] && !stop[static_cast<i32>(segment.To)])
                            {
                                seen[static_cast<i32>(segment.To)] = 1;
                                stack.Add(segment.To);
                            }
                        }
                    }
                    lift.TopRanks[tier - 1] = mask;
                }
            }
            // What a lift leads to: the way from its top to another lift, the ride, and what that one leads to.
            // Only lifts with a way home from their top count (G-14). One search for each tier and rank, from the
            // lifts that serve it back to those that lead there, the nearest first.
            for (u32 tier = 1; tier <= kTiers; ++tier)
            {
                for (RoutingLift& lift : cache.Lifts)
                {
                    for (u32 rank = 0; rank < lift.Beyond[tier - 1].size(); ++rank)
                        lift.Beyond[tier - 1][rank] = (lift.TopRanks[tier - 1] >> rank & 1u) != 0 ? 0 : kUnreachable;
                }
                const auto returns = [&](const RoutingLift& lift)
                {
                    for (u32 home = 0; home < homeCount; ++home)
                    {
                        if (HomeSlackOf(cache, tier, home, lift.Top) != kNoWayHome)
                            return true;
                    }
                    return false;
                };
                TArray<u32> onward; // the lifts worth going on to
                for (u32 i = 0; i < liftCount; ++i)
                {
                    if (returns(cache.Lifts[static_cast<i32>(i)]))
                        onward.Add(i);
                }
                for (u32 rank = 1; rank < std::tuple_size_v<std::remove_cvref_t<decltype(cache.Lifts[0].Beyond[0])>>; ++rank)
                {
                    TArray<u32> pending = onward;
                    while (!pending.IsEmpty())
                    {
                        const auto nearest = std::ranges::min_element(pending, {}, [&](u32 i)
                                                                      { return cache.Lifts[static_cast<i32>(i)].Beyond[tier - 1][rank]; });
                        const u32 i = *nearest;
                        const RoutingLift& next = cache.Lifts[static_cast<i32>(i)];
                        const u64 there = next.Beyond[tier - 1][rank];
                        if (there == kUnreachable)
                            break;
                        pending.RemoveAtSwap(static_cast<i32>(nearest - pending.begin()));
                        for (RoutingLift& lift : cache.Lifts)
                        {
                            const u64 way = &next == &lift ? kUnreachable : SkiToLift(cache, tier, i, lift.Top);
                            u32& known = lift.Beyond[tier - 1][rank];
                            if (way != kUnreachable && way + next.Ride + there < known)
                                known = static_cast<u32>(way + next.Ride + there);
                        }
                    }
                }
                // A top that is only a transfer to other lifts serves what they serve.
                for (RoutingLift& lift : cache.Lifts)
                {
                    u8& mask = lift.TopRanks[tier - 1];
                    if (mask != 0)
                        continue;
                    for (u32 rank = 1; rank < lift.Beyond[tier - 1].size(); ++rank)
                        mask = static_cast<u8>(mask | (lift.Beyond[tier - 1][rank] != kUnreachable ? 1u << rank : 0u));
                }
            }
        }
    } // namespace

    u32 NodeIndex(const RoutingCache& cache, u64 node)
    {
        const auto it = std::lower_bound(cache.NodeIds.begin(), cache.NodeIds.end(), node);
        return it != cache.NodeIds.end() && *it == node ? static_cast<u32>(it - cache.NodeIds.begin()) : kUnreachable;
    }

    u32 SkiToLift(const RoutingCache& cache, u32 tier, u32 lift, u32 node)
    {
        const u32 nodes = static_cast<u32>(cache.NodeIds.Num());
        return cache.SkiToLift[static_cast<i32>(((tier - 1) * static_cast<u32>(cache.Lifts.Num()) + lift) * nodes + node)];
    }

    FootShare FootToLift(const RoutingCache& cache, u32 tier, u32 lift, u32 node)
    {
        const u32 nodes = static_cast<u32>(cache.NodeIds.Num());
        return cache.FootToLift.IsEmpty() ? FootShare{} : cache.FootToLift[static_cast<i32>(((tier - 1) * static_cast<u32>(cache.Lifts.Num()) + lift) * nodes + node)];
    }

    u32 HomeBySkiing(const RoutingCache& cache, u32 tier, u32 home, u32 node)
    {
        const u32 nodes = static_cast<u32>(cache.NodeIds.Num());
        return cache.HomeSki[static_cast<i32>(((tier - 1) * HomeRows(cache) + home) * nodes + node)];
    }

    u32 HomeByAny(const RoutingCache& cache, u32 tier, u32 home, u32 node)
    {
        const u32 nodes = static_cast<u32>(cache.NodeIds.Num());
        return cache.HomeAny[static_cast<i32>(((tier - 1) * HomeRows(cache) + home) * nodes + node)];
    }

    i64 HomeSlackOf(const RoutingCache& cache, u32 tier, u32 home, u32 node)
    {
        const u32 nodes = static_cast<u32>(cache.NodeIds.Num());
        return cache.HomeSlack[static_cast<i32>(((tier - 1) * HomeRows(cache) + home) * nodes + node)];
    }

    bool GetsHome(const RoutingCache& cache, u32 tier, u32 home, u32 node, u64 at, u64 close, u64 margin)
    {
        const i64 slack = HomeSlackOf(cache, tier, home, node);
        if (slack == kNoWayHome)
            return false;
        return slack <= 0 || at + static_cast<u64>(slack) + margin <= close;
    }

    bool IsHomeNode(const RoutingCache& cache, u32 node)
    {
        return std::binary_search(cache.Homes.begin(), cache.Homes.end(), node);
    }

    u32 HomeSlot(const RoutingCache& cache, u32 homeNode)
    {
        if (cache.SharedHome)
            return cache.Homes.IsEmpty() ? kUnreachable : 0;
        const auto it = std::lower_bound(cache.Homes.begin(), cache.Homes.end(), homeNode);
        return it != cache.Homes.end() && *it == homeNode ? static_cast<u32>(it - cache.Homes.begin()) : kUnreachable;
    }

    bool ServesFood(std::string_view definition)
    {
        return definition == "kestrel.building.restaurant" || definition == "kestrel.building.hut";
    }

    FoodStop FindFoodStop(const Scene& scene, f32 x, f32 z)
    {
        const auto* network = PisteNetwork::Find(scene);
        if (!network)
            return {};
        const auto availability = PisteNetwork::MakeAvailabilitySnapshot(scene, *network);
        const auto isOpen = [&](PisteNetwork::ElementKind kind, u64 id)
        { return availability(kind, id).State == PisteNetwork::Availability::Open; };
        const auto answer = [](u64 node, FoodStopState state, f64 squared)
        { return FoodStop{ node, state, static_cast<f32>(std::sqrt(squared)) }; };
        // A building serves every open stop around it (LocateServices): one that works is enough.
        std::optional<FoodStop> nearest;
        for (const auto& [node, squared] : StopsAround(*network, x, z, isOpen))
        {
            const FoodStop stop = answer(node, WaysAt(scene, *network, node, isOpen), squared);
            if (stop.State == FoodStopState::Open)
                return stop;
            if (!nearest)
                nearest = stop;
        }
        if (nearest)
            return *nearest;
        const auto closed = StopsAround(*network, x, z, [](PisteNetwork::ElementKind, u64)
                                        { return true; });
        return closed.empty() ? FoodStop{} : answer(closed[0].first, FoodStopState::Closed, closed[0].second);
    }

    std::string Describe(FoodStopState state, f32 metres)
    {
        const auto away = static_cast<i32>(std::lround(metres));
        switch (state)
        {
            case FoodStopState::None:
                return std::format("No station or piste end is within {} m.", Tuning::kWalkMetres);
            case FoodStopState::Open:
                return std::format("Guests walk {} m from an open stop.", away);
            case FoodStopState::Closed:
                return std::format("The stop {} m away is closed.", away);
            case FoodStopState::NoWayThere:
                return std::format("No open way leads to the stop {} m away.", away);
            case FoodStopState::NoWayHome:
                return std::format("No open way leads home from the stop {} m away.", away);
            case FoodStopState::Count:
                break;
        }
        return {};
    }

    std::optional<FoodSpot> LookAtSpot(const Scene& scene, f32 x, f32 z, f32 heading, std::optional<f32> floor)
    {
        // Metres: where somebody sitting there has their eyes, how far a tree still hides the sun or the view
        // from them, and how close one would stand in the building.
        constexpr f32 kEyes = 1.5f, kTrees = 100.0f, kOwnGround = 9.0f;
        constexpr f32 kViewTrees = 60.0f;
        constexpr std::array<f32, 12> kAway{ 30, 60, 100, 160, 250, 400, 600, 850, 1'200, 1'700, 2'400, 3'400 };
        // Where on the terrace its sun is looked for, before the building is turned.
        constexpr std::array<glm::vec2, 5> kSeats{ { { 0, 0 }, { 4, 0 }, { -4, 0 }, { 0, 4 }, { 0, -4 } } };
        constexpr u32 kLooks = 16;      // directions of the view
        constexpr f32 kFullView = 0.7f; // the part of them that is all a slope can give

        const auto* site = Construction::Find(scene);
        if (!site || !std::isfinite(x) || !std::isfinite(z) || !std::isfinite(heading))
            return std::nullopt;
        const glm::vec2 here(x, z);
        // Turned as the building is (Record::TargetHeight).
        const f32 c = std::cos(heading), s = std::sin(heading);
        const auto turned = [c, s](glm::vec2 seat)
        { return glm::vec2(seat.x * c + seat.y * s, seat.y * c - seat.x * s); };
        TArray<Construction::StandingTree> trees;
        if (!Construction::ReadStandingTrees(scene, *site, here, kTrees, trees))
            return std::nullopt;

        const auto geo = GeoReference::Find(scene);
        const auto* clock = Clock::Find(scene);
        EphemerisInputs solar;
        if (clock)
            solar.DayOfYear = static_cast<i32>(std::min(Calendar::DateOf(clock->State.Now, Clock::ConfigOf(*clock)).DayOfYear, 365u));
        if (geo)
        {
            solar.LatitudeDegrees = geo->Reference.LatitudeDegrees;
            solar.NorthOffsetDegrees = geo->Reference.NorthOffsetDegrees;
            solar.MirrorAzimuth = geo->Reference.MirrorAzimuth;
        }

        FoodSpot spot;
        bool known = false;
        (void)Construction::WithGroundHeights(
            scene, *site, Construction::TerrainRead::Preview,
            [&](const Construction::GroundHeightQuery& height, const Construction::GroundCellCrossings&, const LiftLine::BandCeiling&)
            {
                const auto ground = height(here);
                if (!ground)
                    return;
                known = true;
                const f32 eyes = floor.value_or(*ground) + kEyes;
                // The steepest the ground rises towards `way`, metres a metre.
                const auto horizon = [&](glm::vec2 way)
                {
                    f32 steepest = -1.0f;
                    for (const f32 away : kAway)
                    {
                        if (const auto there = height(here + way * away))
                            steepest = std::max(steepest, (*there - eyes) / away);
                    }
                    return steepest;
                };
                // Whether a line from `from`, rising `slope` metres a metre towards `way`, meets a tree within `reach`.
                const auto meetsTree = [&](glm::vec2 from, glm::vec2 way, f32 slope, f32 reach)
                {
                    return std::ranges::any_of(trees, [&](const Construction::StandingTree& tree)
                                               {
                        const glm::vec2 foot(tree.Foot.x, tree.Foot.z);
                        const glm::vec2 to = foot - from;
                        const f32 along = glm::dot(to, way);
                        if (!(along > 0.0f) || along > reach || glm::distance(foot, here) < kOwnGround)
                            return false;
                        // A crown narrows from its foot to its top.
                        const f32 up = (eyes + along * slope - tree.Foot.y) / tree.Height;
                        return up < 1.0f && std::abs(to.x * way.y - to.y * way.x) < tree.Crown * (1.0f - std::max(up, 0.0f)); });
                };
                for (u32 hour = kSpotFrom; hour < kSpotUntil; ++hour)
                {
                    solar.TimeOfDayHours = static_cast<f32>(hour) + 0.5f;
                    const glm::vec3 sun = Ephemeris::ComputeSunMoon(solar).SunDirection;
                    const f32 flat = glm::length(glm::vec2(sun.x, sun.z));
                    bool shaded = !(sun.y > 0.0f);
                    if (!shaded && flat > 1.0e-3f)
                    {
                        const glm::vec2 way = glm::vec2(sun.x, sun.z) / flat;
                        const f32 slope = sun.y / flat;
                        shaded = horizon(way) > slope ||
                                 std::ranges::count_if(kSeats, [&](glm::vec2 seat)
                                                       { return meetsTree(here + turned(seat), way, slope, kTrees); }) > static_cast<std::ptrdiff_t>(kSeats.size() / 2);
                    }
                    if (shaded)
                        spot.ShadedHours |= 1u << hour;
                }
                // Nothing of a direction in which the ground rises more than a third, all of it where it falls away.
                f32 seen = 0.0f;
                for (u32 look = 0; look < kLooks; ++look)
                {
                    const f32 angle = static_cast<f32>(look) * (glm::two_pi<f32>() / static_cast<f32>(kLooks));
                    const glm::vec2 way(std::cos(angle), std::sin(angle));
                    if (!meetsTree(here, way, 0.0f, kViewTrees))
                        seen += std::clamp((0.35f - horizon(way)) / 0.5f, 0.0f, 1.0f);
                }
                spot.View = static_cast<u32>(std::lround(100.0f * std::min(1.0f, seen / (kFullView * static_cast<f32>(kLooks)))));
            });
        return known ? std::optional(spot) : std::nullopt;
    }

    const FoodSpot* SpotOf(const RoutingCache& cache, u64 building)
    {
        const auto found = std::ranges::find(cache.Spots, building, &KnownSpot::Building);
        return found != cache.Spots.end() ? &found->Spot : nullptr;
    }

    u64 PassesNear(const Scene& scene, f32 x, f32 z)
    {
        const auto* guests = Find(scene);
        const auto* network = PisteNetwork::Find(scene);
        if (!guests || !network || guests->Passes.IsEmpty())
            return 0;
        u64 today = 0, yesterday = 0;
        for (const auto& [id, squared] : StopsAround(*network, x, z, [](PisteNetwork::ElementKind, u64)
                                                     { return true; }))
        {
            const auto passes = std::ranges::find(guests->Passes, id, &StopPasses::Node);
            if (passes == guests->Passes.end())
                continue;
            today += passes->Today;
            yesterday += passes->Yesterday;
        }
        return std::max(today, yesterday);
    }

    namespace
    {
        // What the ground gives the open food stops today. Once a day and after every change on the
        // mountain: a clearing lets the sun in. Ground that cannot be read yet is asked again.
        void RefreshSpots(const Scene& scene, RoutingCache& cache, u64 construction, u64 at)
        {
            const u64 day = at / 86'400;
            if (cache.SpotsRevision != construction || cache.SpotsDay != day)
            {
                cache.Spots.Reset();
                cache.SpotsRevision = construction;
                cache.SpotsDay = day;
            }
            const auto* site = Construction::Find(scene);
            for (const SeatStop& stop : cache.SeatStops)
            {
                if (!site || SpotOf(cache, stop.Building))
                    continue;
                const auto record = std::ranges::find(site->Records, stop.Building, &Construction::Record::Id);
                if (record == site->Records.end())
                    continue;
                if (const auto spot = LookAtSpot(scene, record->Center.x, record->Center.z, record->TargetHeight))
                    cache.Spots.Add({ stop.Building, *spot });
            }
        }
    } // namespace

    const TArray<FootLink>& WaysOnFoot(const Scene& scene, const PisteNetwork::Network& network, TArray<FootLink>& own)
    {
        const auto* guests = Find(scene);
        const auto* site = Construction::Find(scene);
        if (guests && &network == PisteNetwork::Find(scene) && guests->Routing.FootNetwork == PisteNetwork::RevisionOf(scene) &&
            guests->Routing.FootConstruction == (site ? site->Revision : 0) && guests->Routing.FootValley == (Arrival::Of(scene) != nullptr))
            return guests->Routing.FootLinks;
        own = FootLinksOf(scene, network);
        return own;
    }

    void RefreshRouting(const Scene& scene, RoutingCache& cache, u64 at, bool sweptByThen)
    {
        const u64 network = PisteNetwork::RevisionOf(scene);
        const auto* site = Construction::Find(scene);
        const u64 construction = site ? site->Revision : 0;
        const auto content = Content::ForScene(scene);
        const u64 fingerprint = content ? content->GetFingerprint().Value : 0;
        // The running lifts and their rides: they change at the opening and the
        // closing, and with a gate.
        u64 liftKey = 1469598103934665603ull;
        if (const auto* lifts = Lifts::Find(scene))
        {
            for (const Lifts::Lift& lift : lifts->Operated)
            {
                if (Lifts::StatusAt(scene, lift, at).State != Lifts::LiftState::Running)
                    continue;
                Mix(liftKey, lift.Id);
                Mix(liftKey, Lifts::RideSecondsOf(scene, lift).value_or(0));
            }
        }
        // The valley's ground is read once, a moment after the world is there.
        Mix(liftKey, Arrival::Of(scene) ? 1 : 0);
        // No lift has the ID 0, so it ends their list; the patrol's own number, 0 without one,
        // always stands before the schools'. No list can be read as part of another.
        Mix(liftKey, 0);
        const auto* patrol = sweptByThen ? nullptr : HoldingPatrol(scene, at);
        Mix(liftKey, patrol ? patrol->SweepRevision + 1 : 0);
        // A ski school's staffing and the snow it teaches on change no construction record.
        for (const SkiSchool::School& school : SkiSchool::SchoolsOf(scene))
        {
            if (SkiSchool::CanTeach(scene, school))
                Mix(liftKey, school.Id);
        }
        // Runs that opened or closed for snow since.
        Mix(liftKey, Snow::RunCoverKey(scene));
        // The ways on foot, and which of them nobody wades through now.
        const bool hasValley = Arrival::Of(scene) != nullptr;
        if (cache.FootNetwork != network || cache.FootConstruction != construction || cache.FootValley != hasValley)
        {
            const auto* ways = PisteNetwork::Find(scene);
            bool onGround = true;
            cache.FootLinks = ways ? FootLinksOf(scene, *ways, &onGround) : TArray<FootLink>();
            cache.FootNetwork = onGround ? network : ~0ull; // asked again until the ground can be read
            cache.FootConstruction = construction;
            cache.FootValley = hasValley;
        }
        Mix(liftKey, cache.FootNetwork == network ? 1 : 0);
        cache.TooDeep.Reset();
        for (i32 i = 0; i < cache.FootLinks.Num(); ++i)
        {
            cache.TooDeep.Add(IsTooDeep(scene, cache.FootLinks[i]) ? 1 : 0);
            if (cache.TooDeep[i])
                Mix(liftKey, static_cast<u64>(i) + 1);
        }
        const auto* clock = Clock::Find(scene);
        cache.WindStep = at / LiftWind::kStepSeconds;
        cache.Phase = static_cast<u8>(Calendar::PhaseAt(at, clock ? Clock::ConfigOf(*clock) : CalendarConfig{}));
        if (cache.Valid && cache.NetworkRevision == network && cache.ConstructionRevision == construction && cache.Content == fingerprint &&
            cache.LiftKey == liftKey)
        {
            RefreshSpots(scene, cache, construction, at);
            return;
        }
        Build(scene, cache, at, patrol);
        cache.NetworkRevision = network;
        cache.ConstructionRevision = construction;
        cache.Content = fingerprint;
        cache.LiftKey = liftKey;
        RefreshSpots(scene, cache, construction, at);
    }
} // namespace Kestrel::Guests
