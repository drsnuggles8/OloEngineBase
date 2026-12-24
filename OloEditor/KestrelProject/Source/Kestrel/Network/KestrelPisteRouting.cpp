#include "OloEnginePCH.h"

#include "Kestrel/Network/KestrelPisteNetwork.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Snow/KestrelRunSnow.h"

#include <algorithm>
#include <functional>
#include <limits>
#include <map>
#include <span>
#include <unordered_map>
#include <queue>
#include <utility>
#include <vector>

namespace Kestrel::PisteNetwork
{
    namespace
    {
        OperatingWindow ReadWindow(const AvailabilityProvider& provider, ElementKind kind, Id id)
        {
            return provider ? provider(kind, id) : OperatingWindow{};
        }

        std::optional<u64> Through(const AvailabilityProvider& provider, const std::map<Id, Node>& nodes,
                                   Id edge, const Segment& segment, u64 deadline)
        {
            if (!provider)
            {
                const bool requiresSnapshot = segment.ConstructionObject != 0 ||
                                              nodes.at(segment.From).ConstructionObject != 0 ||
                                              nodes.at(segment.To).ConstructionObject != 0;
                return requiresSnapshot ? std::nullopt : std::optional{ deadline };
            }
            const auto link = ReadWindow(provider, ElementKind::Segment, edge);
            const auto from = ReadWindow(provider, ElementKind::Node, segment.From);
            const auto to = ReadWindow(provider, ElementKind::Node, segment.To);
            if (link.State != Availability::Open || from.State != Availability::Open || to.State != Availability::Open)
                return std::nullopt;
            return std::min({ deadline, link.OpenThrough, from.OpenThrough, to.OpenThrough });
        }
    } // namespace

    AvailabilityProvider MakeAvailabilitySnapshot(const OloEngine::Scene& scene, const Network& network,
                                                  const AvailabilityProvider& operations)
    {
        // The snapshot is queried repeatedly by ID and never iterated by
        // routing. Authored records and deterministic traversal keep their
        // own ordering.
        using Windows = std::unordered_map<Id, OperatingWindow>;
        std::map<u64, Availability> lifecycle;
        Windows nodeWindows;
        Windows segmentWindows;
        const auto capture = [&](Windows& windows, ElementKind kind, Id id, u64 constructionObject)
        {
            if (!operations && constructionObject == 0)
                return;
            auto window = ReadWindow(operations, kind, id);
            if (constructionObject != 0 && window.State != Availability::Closed)
            {
                auto [it, inserted] = lifecycle.try_emplace(constructionObject, Availability::Closed);
                if (inserted)
                {
                    if (const auto status = Construction::QueryAvailability(scene, constructionObject))
                    {
                        if (status->AcceptsOrdinaryGuests())
                            it->second = Snow::IsRunClosedForSnow(scene, constructionObject) ? Availability::Closed : Availability::Open;
                        else if (status->Status == Construction::Lifecycle::Yellow && status->Closures == 0)
                            it->second = Availability::TestRun;
                    }
                }
                if (it->second != Availability::Open)
                    window.State = it->second;
            }
            if (window.State != Availability::Open || window.OpenThrough != std::numeric_limits<u64>::max())
                windows.emplace(id, window);
        };
        for (const auto& [id, node] : network.GetNodes())
            capture(nodeWindows, ElementKind::Node, id, node.ConstructionObject);
        for (const auto& [id, segment] : network.GetGraph().Segments)
            capture(segmentWindows, ElementKind::Segment, id, segment.ConstructionObject);

        return [nodes = std::move(nodeWindows), segments = std::move(segmentWindows)](ElementKind kind, Id id)
        {
            if (kind != ElementKind::Node && kind != ElementKind::Segment)
                return OperatingWindow{};
            const auto& windows = kind == ElementKind::Node ? nodes : segments;
            const auto it = windows.find(id);
            return it == windows.end() ? OperatingWindow{} : it->second;
        };
    }

    std::optional<u64> Network::Search(const RouteRequest& request, const AvailabilityProvider& availability,
                                       std::map<Id, Id>* predecessors, QueryWork* work) const
    {
        const auto origin = m_Nodes.find(request.From);
        if (request.Departure > request.ArriveBy || origin == m_Nodes.end() || !m_Graph.Nodes.contains(request.To) ||
            (!availability && origin->second.ConstructionObject != 0))
            return std::nullopt;
        const auto start = ReadWindow(availability, ElementKind::Node, request.From);
        if (start.State != Availability::Open || start.OpenThrough < request.Departure)
            return std::nullopt;

        // Pair ordering and segment ID order give reproducible equal-time routes.
        using Candidate = std::pair<u64, Id>;
        std::priority_queue<Candidate, std::vector<Candidate>, std::greater<>> pending;
        std::map<Id, u64> earliest{ { request.From, request.Departure } };
        pending.emplace(request.Departure, request.From);
        while (!pending.empty())
        {
            const auto [arrival, node] = pending.top();
            pending.pop();
            if (earliest.at(node) < arrival)
                continue;
            if (work)
                ++work->SettledNodes;
            if (node == request.To)
                return arrival;

            for (const Id id : m_Graph.Nodes.at(node).Outgoing)
            {
                if (work)
                    ++work->ExaminedEdges;
                const auto& segment = m_Graph.Segments.at(id);
                const auto deadline = Through(availability, m_Nodes, id, segment, request.ArriveBy);
                if (!deadline || arrival > *deadline || segment.TravelSeconds > *deadline - arrival)
                    continue;
                const u64 next = arrival + segment.TravelSeconds;
                const auto known = earliest.find(segment.To);
                if (known != earliest.end() && known->second <= next)
                    continue;
                earliest.insert_or_assign(segment.To, next);
                if (predecessors)
                    predecessors->insert_or_assign(segment.To, id);
                pending.emplace(next, segment.To);
            }
        }
        return std::nullopt;
    }

    std::optional<u64> Network::FindArrival(const RouteRequest& request, const AvailabilityProvider& availability, QueryWork* work) const
    {
        return Search(request, availability, nullptr, work);
    }

    std::optional<Path> Network::FindPath(const RouteRequest& request, const AvailabilityProvider& availability, QueryWork* work) const
    {
        std::map<Id, Id> predecessors;
        const auto arrival = Search(request, availability, &predecessors, work);
        if (!arrival)
            return std::nullopt;
        Path path{ *arrival, {} };
        for (Id node = request.To; node != request.From;)
        {
            const Id segment = predecessors.at(node);
            path.Segments.Add(segment);
            node = m_Graph.Segments.at(segment).From;
        }
        std::ranges::reverse(path.Segments);
        return path;
    }

    OloEngine::TArray<Id> Network::FindStranded(std::span<const Id> occupied, Id safeNode, u64 now, u64 arriveBy,
                                                const AvailabilityProvider& availability) const
    {
        using Candidate = std::pair<u64, Id>;
        std::priority_queue<Candidate> pending;
        std::map<Id, u64> latest;
        if (const auto node = m_Nodes.find(safeNode); node != m_Nodes.end() && (availability || node->second.ConstructionObject == 0))
        {
            const auto safe = ReadWindow(availability, ElementKind::Node, safeNode);
            const u64 lastSafeArrival = std::min(arriveBy, safe.OpenThrough);
            if (safe.State == Availability::Open && now <= lastSafeArrival)
            {
                latest.emplace(safeNode, lastSafeArrival);
                pending.emplace(lastSafeArrival, safeNode);
            }
        }

        // Reverse search visits the incoming edges once per settled node and
        // reuses the result for every occupied node.
        while (!pending.empty())
        {
            const auto [departure, node] = pending.top();
            pending.pop();
            if (latest.at(node) > departure)
                continue;
            for (const Id id : m_Graph.Nodes.at(node).Incoming)
            {
                const auto& segment = m_Graph.Segments.at(id);
                const auto deadline = Through(availability, m_Nodes, id, segment, departure);
                if (!deadline || *deadline < now || segment.TravelSeconds > *deadline - now)
                    continue;
                const u64 previous = *deadline - segment.TravelSeconds;
                const auto known = latest.find(segment.From);
                if (known != latest.end() && known->second >= previous)
                    continue;
                latest.insert_or_assign(segment.From, previous);
                pending.emplace(previous, segment.From);
            }
        }

        OloEngine::TArray<Id> stranded;
        for (const Id node : occupied)
        {
            if (!latest.contains(node))
                stranded.Add(node);
        }
        return stranded;
    }
} // namespace Kestrel::PisteNetwork
