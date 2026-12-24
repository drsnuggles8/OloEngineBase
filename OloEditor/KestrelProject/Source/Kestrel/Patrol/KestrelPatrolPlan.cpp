#include "OloEnginePCH.h"

#include "Kestrel/Patrol/KestrelPatrol.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Snow/KestrelRunSnow.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Scene/Scene.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <queue>
#include <unordered_map>
#include <utility>
#include <vector>

// Where a patroller can go and how fast, and where the crew stands by (#1857).
// Every value is a function of authoritative state at the instant it is built,
// so a load rebuilds the same plan.

namespace Kestrel::Patrol
{
    using namespace OloEngine;

    namespace
    {
        // Without a lift the crew stands by at run tops: the first of them by ID.
        constexpr i32 kMaxRunTopPosts = 64;

        void Mix(u64& key, u64 value)
        {
            for (u32 i = 0; i < 8; ++i)
            {
                key ^= (value >> (8 * i)) & 0xFF;
                key *= 1099511628211ull;
            }
        }

        // The ride of a lift whose only shut gate, if any, is the hour: staff ride
        // it before it opens and after it closes. 0 for any other lift.
        u32 StaffRide(const Scene& scene, const Lifts::Lift& lift, u64 at)
        {
            const Lifts::StopCause cause = Lifts::StatusAt(scene, lift, at).Cause;
            if (cause != Lifts::StopCause::None && cause != Lifts::StopCause::AfterHours)
                return 0;
            const auto ride = Lifts::RideSecondsOf(scene, lift);
            return ride ? std::max(1u, *ride) : 0;
        }

        // Shortest times from `source` along the edges, or to it with `reverse`.
        void Search(const Plan& plan, u32 source, bool reverse, TArray<u32>& seconds)
        {
            seconds.Init(kNoWay, plan.Nodes.Num());
            if (source == kNoWay)
                return;
            const TArray<u32>& start = reverse ? plan.InStart : plan.OutStart;
            const TArray<u32>& edges = reverse ? plan.InEdges : plan.OutEdges;
            using Entry = std::pair<u64, u32>;
            std::priority_queue<Entry, std::vector<Entry>, std::greater<>> open;
            seconds[static_cast<i32>(source)] = 0;
            open.emplace(0, source);
            while (!open.empty())
            {
                const auto [cost, node] = open.top();
                open.pop();
                if (cost != seconds[static_cast<i32>(node)])
                    continue;
                for (u32 i = start[static_cast<i32>(node)]; i < start[static_cast<i32>(node) + 1]; ++i)
                {
                    const PlanEdge& edge = plan.Edges[static_cast<i32>(edges[static_cast<i32>(i)])];
                    const u32 next = reverse ? edge.From : edge.To;
                    const u64 total = cost + edge.Seconds;
                    if (total < seconds[static_cast<i32>(next)])
                    {
                        seconds[static_cast<i32>(next)] = static_cast<u32>(total);
                        open.emplace(total, next);
                    }
                }
            }
        }

        void Link(const Plan& plan, bool incoming, TArray<u32>& start, TArray<u32>& edges)
        {
            const i32 nodes = plan.Nodes.Num();
            start.Reset();
            start.SetNumZeroed(nodes + 1);
            for (const PlanEdge& edge : plan.Edges)
                ++start[static_cast<i32>(incoming ? edge.To : edge.From) + 1];
            for (i32 i = 0; i < nodes; ++i)
                start[i + 1] += start[i];
            TArray<u32> fill = start;
            edges.Reset();
            edges.SetNumZeroed(plan.Edges.Num());
            for (i32 i = 0; i < plan.Edges.Num(); ++i)
            {
                const PlanEdge& edge = plan.Edges[i];
                edges[static_cast<i32>(fill[static_cast<i32>(incoming ? edge.To : edge.From)]++)] = static_cast<u32>(i);
            }
        }

        void Build(const Scene& scene, Plan& plan, const ContentDatabase* content, u64 at)
        {
            plan = {};
            plan.Valid = true;
            if (content)
            {
                const auto models = content->GetDefinitions(Content::kEconomyModel);
                if (!models.IsEmpty())
                    plan.HourlyWage = models[0]->GetInteger("OperatorHourlyWage").value_or(0) * Tuning::kWagePercent / 100;
            }
            const auto* network = PisteNetwork::Find(scene);
            if (!network)
                return;
            const auto availability = PisteNetwork::MakeAvailabilitySnapshot(scene, *network);
            const auto open = [&](PisteNetwork::ElementKind kind, u64 id)
            { return availability(kind, id).State == PisteNetwork::Availability::Open; };

            for (const auto& [id, node] : network->GetNodes())
            {
                plan.Nodes.Add(id);
                if (plan.Base == 0 && node.Kind == PisteNetwork::NodeKind::Access)
                    plan.Base = id;
            }
            std::unordered_map<u64, u32> rides;
            if (const auto* lifts = Lifts::Find(scene))
            {
                for (const Lifts::Lift& lift : lifts->Operated)
                {
                    if (const u32 ride = StaffRide(scene, lift, at))
                        rides.emplace(lift.Id, ride);
                }
            }
            u64 firstBottom = 0;
            u64 usual = 0;
            for (const auto& [id, segment] : network->GetGraph().Segments)
            {
                const u32 from = PlanNode(plan, segment.From);
                const u32 to = PlanNode(plan, segment.To);
                if (from == kNoWay || to == kNoWay)
                    continue;
                if (segment.Kind == PisteNetwork::SegmentKind::Lift)
                {
                    const auto ride = rides.find(id);
                    if (ride == rides.end())
                        continue;
                    plan.Edges.Add({ from, to, ride->second });
                    plan.LiftTops.Add(to);
                    if (firstBottom == 0)
                        firstBottom = segment.From;
                    continue;
                }
                if (!open(PisteNetwork::ElementKind::Segment, id) || !open(PisteNetwork::ElementKind::Node, segment.From) ||
                    !open(PisteNetwork::ElementKind::Node, segment.To))
                    continue;
                PlanRun run;
                run.Segment = id;
                run.From = from;
                run.To = to;
                run.UsualSeconds = std::max(1u, segment.TravelSeconds);
                const auto& samples = network->GetCorridors().at(id).Samples;
                const auto& a = samples[(samples.Num() - 1) / 2].Position;
                const auto& b = samples[samples.Num() / 2].Position;
                run.SnowX = static_cast<f32>(static_cast<i64>(a.X) + b.X) / 200.0f;
                run.SnowZ = static_cast<f32>(static_cast<i64>(a.Z) + b.Z) / 200.0f;
                usual += run.UsualSeconds;
                plan.Edges.Add({ from, to, static_cast<u32>(std::max<u64>(1, static_cast<u64>(run.UsualSeconds) * Tuning::kSkiPercent / 100)) });
                plan.Runs.Add(run);
            }
            // A shift starts at the first access node; in the valley, where a lift
            // station is the way in, at the first lift; without either on the runs.
            if (plan.Base == 0)
                plan.Base = firstBottom != 0 ? firstBottom : plan.Runs.IsEmpty() ? 0
                                                                                 : plan.Nodes[static_cast<i32>(plan.Runs[0].To)];
            std::sort(plan.LiftTops.begin(), plan.LiftTops.end());
            plan.LiftTops.SetNum(static_cast<i32>(std::unique(plan.LiftTops.begin(), plan.LiftTops.end()) - plan.LiftTops.begin()));
            plan.AutomaticCrew = static_cast<u32>(std::min<u64>((usual + Tuning::kRunSecondsPerPatroller - 1) / Tuning::kRunSecondsPerPatroller, kMaxPatrollers));
            Link(plan, false, plan.OutStart, plan.OutEdges);
            Link(plan, true, plan.InStart, plan.InEdges);
        }
    } // namespace

    u32 PlanNode(const Plan& plan, u64 node)
    {
        const auto it = std::lower_bound(plan.Nodes.begin(), plan.Nodes.end(), node);
        return it != plan.Nodes.end() && *it == node ? static_cast<u32>(it - plan.Nodes.begin()) : kNoWay;
    }

    void WaysTo(const Plan& plan, u64 node, TArray<u32>& seconds)
    {
        Search(plan, PlanNode(plan, node), true, seconds);
    }

    void WaysFrom(const Plan& plan, u64 node, TArray<u32>& seconds)
    {
        Search(plan, PlanNode(plan, node), false, seconds);
    }

    u32 OnFoot(PisteNetwork::Point from, PisteNetwork::Point to)
    {
        // Whole metres before the root: the sum is an exact f64, whose root is
        // correctly rounded, so every compiler gets the same seconds.
        const i64 x = (static_cast<i64>(to.X) - from.X) / 100;
        const i64 z = (static_cast<i64>(to.Z) - from.Z) / 100;
        const f64 metres = std::ceil(std::sqrt(static_cast<f64>(x * x + z * z)));
        return static_cast<u32>(metres) * Tuning::kFootSecondsPerMetre;
    }

    PisteNetwork::Point PlaceOf(const Scene& scene, const Plan& plan, u64 node)
    {
        const auto* network = PisteNetwork::Find(scene);
        if (!network)
            return {};
        const auto& nodes = network->GetNodes();
        auto found = nodes.find(node);
        if (found == nodes.end())
            found = nodes.find(plan.Base);
        return found != nodes.end() ? found->second.Position : PisteNetwork::Point{};
    }

    u32 CrewFor(const KestrelPatrolComponent& patrol)
    {
        return patrol.AutomaticCrew ? patrol.Ways.AutomaticCrew : std::min(patrol.Patrollers, kMaxPatrollers);
    }

    bool RefreshPlan(const Scene& scene, Plan& plan, u64 at)
    {
        const auto* site = Construction::Find(scene);
        const u64 construction = site ? site->Revision : 0;
        const u64 network = PisteNetwork::RevisionOf(scene);
        const auto content = Content::ForScene(scene);
        const u64 fingerprint = content ? content->GetFingerprint().Value : 0;
        u64 liftKey = 1469598103934665603ull;
        if (const auto* lifts = Lifts::Find(scene))
        {
            for (const Lifts::Lift& lift : lifts->Operated)
            {
                if (const u32 ride = StaffRide(scene, lift, at))
                {
                    Mix(liftKey, lift.Id);
                    Mix(liftKey, ride);
                }
            }
        }
        // Runs that opened or closed for snow since (#2169): no construction record changes with them.
        Mix(liftKey, 0);
        Mix(liftKey, Snow::RunCoverKey(scene));
        if (plan.Valid && plan.Network == network && plan.Construction == construction && plan.Content == fingerprint && plan.LiftKey == liftKey)
            return false;
        Build(scene, plan, content.Raw(), at);
        plan.Network = network;
        plan.Construction = construction;
        plan.Content = fingerprint;
        plan.LiftKey = liftKey;
        return true;
    }

    void PlacePosts(const Scene& scene, Plan& plan, u32 crew)
    {
        plan.PostedCrew = crew;
        plan.Posts.Reset();
        for (PlanRun& run : plan.Runs)
            run.CoverSeconds = kNoWay;
        const i32 runs = plan.Runs.Num();
        if (crew == 0 || runs == 0)
            return;
        TArray<u32> candidates = plan.LiftTops;
        if (candidates.IsEmpty())
        {
            for (const PlanRun& run : plan.Runs)
                candidates.Add(run.From);
            std::sort(candidates.begin(), candidates.end());
            const auto distinct = static_cast<i32>(std::unique(candidates.begin(), candidates.end()) - candidates.begin());
            candidates.SetNum(std::min(distinct, kMaxRunTopPosts));
        }

        // Seconds from each candidate to each run's top.
        TArray<u32> ways;
        TArray<u32> seconds;
        TArray<PisteNetwork::Point> tops;
        for (const PlanRun& run : plan.Runs)
            tops.Add(PlaceOf(scene, plan, plan.Nodes[static_cast<i32>(run.From)]));
        ways.SetNumUninitialized(candidates.Num() * runs);
        for (i32 c = 0; c < candidates.Num(); ++c)
        {
            const u64 post = plan.Nodes[static_cast<i32>(candidates[c])];
            WaysFrom(plan, post, seconds);
            const auto place = PlaceOf(scene, plan, post);
            for (i32 r = 0; r < runs; ++r)
            {
                const u32 top = plan.Runs[r].From;
                ways[c * runs + r] = std::min(seconds[static_cast<i32>(top)], OnFoot(place, tops[r]));
            }
        }

        // One patroller at a time, each at the post that shortens the ways to all
        // runs together the most. Once nobody shortens them further, the next one
        // starts a second layer: help while the first is busy.
        TArray<u32> best;
        best.Init(kNoWay, runs);
        u64 total = std::numeric_limits<u64>::max();
        for (u32 placed = 0; placed < crew; ++placed)
        {
            i32 pick = -1;
            for (u32 layer = 0; layer < 2 && pick < 0; ++layer)
            {
                if (layer == 1)
                {
                    best.Init(kNoWay, runs);
                    total = std::numeric_limits<u64>::max();
                }
                for (i32 c = 0; c < candidates.Num(); ++c)
                {
                    u64 sum = 0;
                    for (i32 r = 0; r < runs; ++r)
                        sum += std::min(best[r], ways[c * runs + r]);
                    if (sum < total)
                    {
                        total = sum;
                        pick = c;
                    }
                }
            }
            plan.Posts.Add(plan.Nodes[static_cast<i32>(candidates[pick])]);
            for (i32 r = 0; r < runs; ++r)
            {
                const u32 way = ways[pick * runs + r];
                best[r] = std::min(best[r], way);
                PlanRun& run = plan.Runs[r];
                const u32 middle = static_cast<u32>(static_cast<u64>(run.UsualSeconds) * Tuning::kSkiPercent / 200);
                run.CoverSeconds = std::min(run.CoverSeconds, way + middle);
            }
        }
    }
} // namespace Kestrel::Patrol
