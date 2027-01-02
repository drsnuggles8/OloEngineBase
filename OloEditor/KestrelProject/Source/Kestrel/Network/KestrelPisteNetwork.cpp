#include "OloEnginePCH.h"

#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Simulation/KestrelSimulation.h"

#include "Kestrel/Construction/KestrelConstruction.h"

#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Network/KestrelPisteNetworkComponent.h"
#include "Kestrel/Patrol/KestrelPatrol.h"

#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace Kestrel::PisteNetwork
{
    using namespace OloEngine;

    namespace
    {
        void AddLink(Graph& graph, const Link& link, SegmentKind kind)
        {
            graph.Segments.insert_or_assign(link.Key, Segment{ link.From, link.To, link.TravelSeconds, link.Capacity, kind, link.ConstructionObject });
            graph.Nodes.at(link.From).Outgoing.insert(link.Key);
            graph.Nodes.at(link.To).Incoming.insert(link.Key);
        }

        template<sizet N>
        std::string_view ReadText(const std::array<char, N>& text)
        {
            const auto stop = std::ranges::find(text, '\0');
            return stop == text.end() ? std::string_view{} : std::string_view(text.data(), static_cast<sizet>(stop - text.begin()));
        }

        bool ValidRatings(const PisteEdit& piste, const ContentDatabase& database)
        {
            std::optional<std::string_view> convention;
            for (const auto* field : { &piste.Assessed, &piste.Advertised, &piste.Current })
            {
                const auto* definition = database.Find(ReadText(*field));
                if (!definition || std::string_view(definition->Type) != Content::kPisteRule)
                    return false;
                const auto ratingConvention = definition->GetString("Convention");
                if (!ratingConvention || ratingConvention->empty() || (convention && convention != ratingConvention))
                    return false;
                convention = ratingConvention;
            }
            return true;
        }

        template<typename Component, typename SceneType>
        Component* FindComponent(SceneType& scene)
        {
            Component* found = nullptr;
            Id foundId = 0;
            auto view = scene.template GetAllEntitiesWith<IDComponent, KestrelPisteNetworkComponent>();
            for (const auto entity : view)
            {
                const auto key = static_cast<Id>(view.template get<IDComponent>(entity).ID);
                if (!found || key < foundId)
                {
                    found = &view.template get<KestrelPisteNetworkComponent>(entity);
                    foundId = key;
                }
            }
            return found;
        }

        KestrelPisteNetworkComponent& Ensure(Scene& scene)
        {
            if (auto* found = FindComponent<KestrelPisteNetworkComponent>(scene))
                return *found;
            // On the world entity: a fixed id, the same in every run of the scene.
            return Simulation::WorldEntity(scene).AddComponent<KestrelPisteNetworkComponent>();
        }
    } // namespace

    const Network* Find(const Scene& scene)
    {
        const auto* component = FindComponent<const KestrelPisteNetworkComponent>(scene);
        return component ? &component->State : nullptr;
    }

    u64 RevisionOf(const Scene& scene)
    {
        const auto* component = FindComponent<const KestrelPisteNetworkComponent>(scene);
        return component ? component->Revision : 0;
    }

    namespace
    {
        TArray<Stretch> StretchesOf(const Network& network, const NamedPiste& piste)
        {
            TArray<Stretch> parts;
            f64 length = 0.0;
            for (const Id id : piste.Segments)
            {
                const auto& corridor = network.GetCorridors().at(id);
                Stretch part{ id, corridor.Edge.To, length, 0.0 };
                for (i32 i = 1; i < corridor.Samples.Num(); ++i)
                {
                    const auto& a = corridor.Samples[i - 1].Position;
                    const auto& b = corridor.Samples[i].Position;
                    length += glm::length(glm::dvec2(b.X, b.Z) - glm::dvec2(a.X, a.Z));
                }
                part.To = length;
                parts.Add(part);
            }
            for (Stretch& part : parts)
            {
                part.From /= std::max(length, 1.0);
                part.To /= std::max(length, 1.0);
            }
            return parts;
        }
    } // namespace

    bool SameStretch(const Stretch& a, const Stretch& b)
    {
        return a.Segment == b.Segment && a.End == b.End && std::abs(a.From - b.From) < kSameShare && std::abs(a.To - b.To) < kSameShare;
    }

    const Stretch& StretchAt(const TArray<Stretch>& parts, f64 share)
    {
        i32 i = 0;
        while (i + 1 < parts.Num() && parts[i].To <= share)
            ++i;
        return parts[i];
    }

    void CommitTrail(Scene& scene, Network&& network)
    {
        auto& component = Ensure(scene);
        // A piste drawn anew has other segments from the first on, and nobody is on it.
        std::vector<std::pair<TArray<Stretch>, TArray<Stretch>>> split;
        for (const auto& [key, piste] : network.GetPistes())
        {
            const auto before = component.State.GetPistes().find(key);
            if (before == component.State.GetPistes().end() || piste.Segments.IsEmpty() || before->second.Segments.IsEmpty() ||
                before->second.Segments[0] != piste.Segments[0])
                continue;
            // A branch that is changed can take its old IDs again and join the piste somewhere else.
            auto was = StretchesOf(component.State, before->second), is = StretchesOf(network, piste);
            if (!std::ranges::equal(was, is, SameStretch))
                split.emplace_back(std::move(was), std::move(is));
        }
        component.State = std::move(network);
        ++component.Revision;
        // The patrol first: only the runs it has checked are open to guests.
        for (const auto& [before, after] : split)
            Patrol::FollowPiste(scene, before, after);
        for (const auto& [before, after] : split)
            Guests::FollowPiste(scene, before, after);
    }

    void CommitFits(Scene& scene, const TArray<PisteFit>& fits)
    {
        if (fits.IsEmpty())
            return;
        auto& component = Ensure(scene);
        for (const PisteFit& fit : fits)
        {
            NamedPiste& piste = component.State.m_Pistes.at(fit.Piste);
            i32 next = 0;
            for (const Id segment : piste.Segments)
            {
                for (Sample& sample : component.State.m_Corridors.at(segment).Samples)
                    sample.Height = fit.Heights[next++];
            }
            if (piste.Current == piste.Assessed)
                piste.Current = fit.Assessed;
            piste.Assessed = fit.Assessed;
        }
        ++component.Revision;
    }

    Graph Network::BuildGraph() const
    {
        Graph result;
        for (const auto& [id, node] : m_Nodes)
            result.Nodes.try_emplace(id);
        for (const auto& [id, corridor] : m_Corridors)
            AddLink(result, corridor.Edge, SegmentKind::Ski);
        for (const auto& [id, lift] : m_Lifts)
            AddLink(result, lift, SegmentKind::Lift);
        return result;
    }

    u32 Network::Occupancy(Id segment) const
    {
        const auto row = m_Occupancy.find(segment);
        return row == m_Occupancy.end() ? 0 : row->second;
    }

    SegmentTotals Network::Totals(std::span<const Id> pistes) const
    {
        SegmentTotals totals;
        std::set<Id> counted;
        for (const Id id : pistes)
        {
            const auto piste = m_Pistes.find(id);
            if (piste == m_Pistes.end())
                continue;
            for (const Id segment : piste->second.Segments)
            {
                if (counted.insert(segment).second)
                {
                    ++totals.Segments;
                    totals.Capacity += m_Graph.Segments.at(segment).Capacity;
                    totals.Occupancy += Occupancy(segment);
                }
            }
        }
        return totals;
    }

    bool Network::UsedByPiste(Id segment) const
    {
        return std::ranges::any_of(m_Pistes, [segment](const auto& row)
                                   { return row.second.Segments.Contains(segment); });
    }

    std::string_view Network::Check(const Node& node) const
    {
        if (node.Key == 0 || node.Kind > NodeKind::Inserted)
            return "A junction, lift station or access node needs a nonzero ID.";
        if (const auto current = m_Nodes.find(node.Key); current != m_Nodes.end() &&
                                                         (current->second.Position != node.Position || current->second.Kind != node.Kind))
        {
            const auto& adjacency = m_Graph.Nodes.at(node.Key);
            if (!adjacency.Incoming.empty() || !adjacency.Outgoing.empty())
                return "Disconnect this node's segments before moving it or changing its kind.";
        }
        return {};
    }

    std::string_view Network::CheckLink(const Link& link, SegmentKind kind) const
    {
        if (link.Key == 0 || link.From == link.To || link.TravelSeconds == 0 || link.Capacity == 0)
            return "A segment needs a nonzero ID, travel time and capacity and two different endpoints.";
        if (!m_Nodes.contains(link.From) || !m_Nodes.contains(link.To))
            return "Register both ends of a segment before connecting them.";
        if (link.Capacity < Occupancy(link.Key))
            return "The segment's new capacity is below its current occupancy.";
        if (const auto current = m_Graph.Segments.find(link.Key); current != m_Graph.Segments.end())
        {
            const auto& edge = current->second;
            if (edge.Kind != kind)
                return "The segment ID already belongs to a different kind of segment.";
            if ((edge.From != link.From || edge.To != link.To) && (Occupancy(link.Key) > 0 || UsedByPiste(link.Key)))
                return "Clear the segment's traffic and named piste references before changing its endpoints.";
        }
        return {};
    }

    std::string_view Network::Check(const CorridorEdit& corridor) const
    {
        if (const auto reason = CheckLink(corridor.Edge, SegmentKind::Ski); !reason.empty())
            return reason;
        if (corridor.SampleCount < 2 || corridor.SampleCount > corridor.Samples.size())
            return "A corridor needs at least two samples within the edit's sample limit.";
        const std::span samples(corridor.Samples.data(), corridor.SampleCount);
        if (samples.front().Position != m_Nodes.at(corridor.Edge.From).Position ||
            samples.back().Position != m_Nodes.at(corridor.Edge.To).Position)
            return "The first and last corridor samples must meet the registered nodes.";
        const sizet count = samples.size();
        for (sizet index = 0; index < count; ++index)
        {
            if (samples[index].Width == 0 || (index > 0 && samples[index].Position == samples[index - 1].Position))
                return "Corridor samples need positive widths and distinct consecutive positions.";
        }
        return {};
    }

    std::string_view Network::CheckLift(const Link& lift) const
    {
        if (const auto reason = CheckLink(lift, SegmentKind::Lift); !reason.empty())
            return reason;
        if (m_Nodes.at(lift.From).Kind != NodeKind::LiftStation || m_Nodes.at(lift.To).Kind != NodeKind::LiftStation)
            return "A lift must connect two registered lift stations.";
        return {};
    }

    std::string_view Network::Check(const PisteEdit& piste) const
    {
        if (piste.Key == 0 || ReadText(piste.Name).empty() || ReadText(piste.Assessed).empty() ||
            ReadText(piste.Advertised).empty() || ReadText(piste.Current).empty() ||
            piste.SegmentCount == 0 || piste.SegmentCount > piste.Segments.size())
            return "A named piste needs an ID, a name, three rating IDs and at least one corridor segment.";
        std::set<Id> seen;
        Id previousEnd = 0;
        for (const Id id : std::span(piste.Segments.data(), piste.SegmentCount))
        {
            const auto corridor = m_Corridors.find(id);
            if (corridor == m_Corridors.end() || !seen.insert(id).second)
                return "A named piste must list existing ski segments without repeating a segment.";
            if (previousEnd != 0 && previousEnd != corridor->second.Edge.From)
                return "The named piste's segments must join in ski direction.";
            previousEnd = corridor->second.Edge.To;
        }
        return {};
    }

    std::string_view Network::Check(const Removal& removal) const
    {
        switch (removal.Kind)
        {
            case ElementKind::Node:
                if (const auto it = m_Graph.Nodes.find(removal.Key); it != m_Graph.Nodes.end())
                    return it->second.Incoming.empty() && it->second.Outgoing.empty()
                               ? ""
                               : "Disconnect this node's segments before removing it.";
                break;
            case ElementKind::Segment:
                if (m_Graph.Segments.contains(removal.Key))
                    return Occupancy(removal.Key) == 0 && !UsedByPiste(removal.Key)
                               ? ""
                               : "Clear the segment's traffic and named piste references before removing it.";
                break;
            case ElementKind::Piste:
                if (m_Pistes.contains(removal.Key))
                    return {};
                break;
        }
        return "There is no network element of that kind with that ID.";
    }

    std::string_view Network::Check(const TrafficEdit& traffic) const
    {
        const auto segment = m_Graph.Segments.find(traffic.Segment);
        if (segment == m_Graph.Segments.end() || traffic.Occupancy > segment->second.Capacity)
            return "Traffic must fit the capacity of an existing segment.";
        return {};
    }

    void Network::Apply(const Node& node)
    {
        m_Nodes.insert_or_assign(node.Key, node);
        m_Graph.Nodes.try_emplace(node.Key);
    }

    void Network::Apply(const CorridorEdit& corridor)
    {
        EraseSegment(corridor.Edge.Key);
        Corridor& stored = m_Corridors[corridor.Edge.Key];
        stored.Edge = corridor.Edge;
        stored.Samples = TArray<Sample>(corridor.Samples.data(), static_cast<i32>(corridor.SampleCount));
        AddLink(m_Graph, corridor.Edge, SegmentKind::Ski);
    }

    void Network::ApplyLift(const Link& lift)
    {
        EraseSegment(lift.Key);
        m_Lifts.insert_or_assign(lift.Key, lift);
        AddLink(m_Graph, lift, SegmentKind::Lift);
    }

    void Network::Apply(const PisteEdit& piste)
    {
        NamedPiste& stored = m_Pistes[piste.Key];
        stored.Key = piste.Key;
        stored.Segments = TArray<Id>(piste.Segments.data(), static_cast<i32>(piste.SegmentCount));
        stored.Name = FString(ReadText(piste.Name));
        stored.Assessed = FString(ReadText(piste.Assessed));
        stored.Advertised = FString(ReadText(piste.Advertised));
        stored.Current = FString(ReadText(piste.Current));
    }

    void Network::Apply(const Removal& removal)
    {
        switch (removal.Kind)
        {
            case ElementKind::Node:
                m_Nodes.erase(removal.Key);
                m_Graph.Nodes.erase(removal.Key);
                break;
            case ElementKind::Segment:
                EraseSegment(removal.Key);
                m_Corridors.erase(removal.Key);
                m_Lifts.erase(removal.Key);
                break;
            case ElementKind::Piste:
                m_Pistes.erase(removal.Key);
                break;
        }
    }

    void Network::Apply(const TrafficEdit& traffic)
    {
        if (traffic.Occupancy == 0)
            m_Occupancy.erase(traffic.Segment);
        else
            m_Occupancy.insert_or_assign(traffic.Segment, traffic.Occupancy);
    }

    void Network::EraseSegment(Id key)
    {
        if (const auto current = m_Graph.Segments.find(key); current != m_Graph.Segments.end())
        {
            m_Graph.Nodes.at(current->second.From).Outgoing.erase(key);
            m_Graph.Nodes.at(current->second.To).Incoming.erase(key);
            m_Graph.Segments.erase(current);
        }
    }

    namespace
    {
        // A network element binds to the construction record whose lifecycle it
        // follows (#1990): a present record (an undone one may be dropped by the
        // next placement), a lift segment to a lift-kind record and a ski
        // corridor to a trail-kind record. A station or junction may follow a
        // record of any kind. Its availability is then read through
        // Construction::QueryAvailability, whatever the kind. A record removed
        // later (demolished, or undone and dropped) closes the element.
        std::string_view CheckBinding(const Scene& scene, u64 object, std::optional<Construction::Kind> needed)
        {
            if (object == 0)
                return {};
            const auto availability = Construction::QueryAvailability(scene, object);
            if (!availability)
                return "The construction record this element follows is not on the site.";
            const auto kind = std::optional(availability->Kind);
            if (needed == Construction::Kind::Lift && *kind != Construction::Kind::Lift)
                return "A lift segment follows a lift-kind construction record.";
            if (needed == Construction::Kind::Trail && *kind != Construction::Kind::Trail)
                return "A ski corridor follows a trail-kind construction record.";
            return {};
        }

        // The general network editor is also used for unbound lab networks.
        // It must not change a tool-owned design behind construction's back.
        bool TrailOwns(const Scene& scene, ElementKind kind, Id id)
        {
            const auto* site = Construction::Find(scene);
            if (!site || !id)
                return false;
            // A junction that came later gives a piste segments and a node outside its first range.
            const auto* network = Find(scene);
            const auto isPartOf = [&](Id key)
            {
                return network && network->GetPistes().contains(key) &&
                       std::ranges::any_of(network->GetPistes().at(key).Segments, [&](Id segment)
                                           {
                    if (kind == ElementKind::Segment)
                        return segment == id;
                    const auto corridor = network->GetCorridors().find(segment);
                    return kind == ElementKind::Node && corridor != network->GetCorridors().end() &&
                           (corridor->second.Edge.From == id || corridor->second.Edge.To == id); });
            };
            for (const auto& record : site->Records)
            {
                const auto& trail = record.Trail;
                if (!record.Present || !trail.Piste)
                    continue;
                if (isPartOf(trail.Piste))
                    return true;
                const auto last = static_cast<Id>(record.Shape.Points.Num() - 1);
                if (kind == ElementKind::Piste && id == trail.Piste)
                    return true;
                if (kind == ElementKind::Segment && id >= trail.FirstSegment && id - trail.FirstSegment < last)
                    return true;
                if (kind == ElementKind::Node && (id == trail.From || id == trail.To))
                    return true; // do not rebind a live trail's shared endpoint
                if (kind == ElementKind::Node && id >= trail.FirstNode && id - trail.FirstNode <= last &&
                    (id != trail.FirstNode || !trail.From) && (id - trail.FirstNode != last || !trail.To))
                    return true;
            }
            return false;
        }

        constexpr std::string_view kTrailOwned = "Use construction undo or demolition to change a built piste.";

        bool IsNamedTrail(const Scene& scene, Id object)
        {
            const auto* site = object ? Construction::Find(scene) : nullptr;
            return site && std::ranges::any_of(site->Records, [object](const auto& record)
                                               { return record.Id == object && record.Present && record.Trail.Piste; });
        }

        // A free corridor may be the only way into a built piste's start
        // or out of its finish. Rerouting an existing edge also removes it
        // from the old endpoints.
        std::string_view DisconnectsTrail(const Scene& scene, Id segment)
        {
            const auto* network = Find(scene);
            if (!network)
                return {};
            const auto& graph = network->GetGraph();
            const auto it = graph.Segments.find(segment);
            if (it == graph.Segments.end())
                return {};
            return CheckTrailJunctions(scene, *network, it->second.From, it->second.To, segment);
        }

        std::string_view BindingReason(const Scene& scene, const Removal& removal)
        {
            if (TrailOwns(scene, removal.Kind, removal.Key))
                return kTrailOwned;
            return removal.Kind == ElementKind::Segment ? DisconnectsTrail(scene, removal.Key) : std::string_view{};
        }

        std::string_view BindingReason(const Scene& scene, const Node& node)
        {
            if (TrailOwns(scene, ElementKind::Node, node.Key) || IsNamedTrail(scene, node.ConstructionObject))
                return kTrailOwned;
            return CheckBinding(scene, node.ConstructionObject, std::nullopt);
        }
        std::string_view BindingReason(const Scene& scene, const CorridorEdit& corridor)
        {
            if (TrailOwns(scene, ElementKind::Segment, corridor.Edge.Key) || IsNamedTrail(scene, corridor.Edge.ConstructionObject) ||
                TrailOwns(scene, ElementKind::Node, corridor.Edge.From) || TrailOwns(scene, ElementKind::Node, corridor.Edge.To))
                return kTrailOwned;
            if (const auto reason = DisconnectsTrail(scene, corridor.Edge.Key); !reason.empty())
                return reason;
            return CheckBinding(scene, corridor.Edge.ConstructionObject, Construction::Kind::Trail);
        }
        std::string_view BindingReason(const Scene& scene, const Link& lift)
        {
            return CheckBinding(scene, lift.ConstructionObject, Construction::Kind::Lift);
        }
        template<typename T>
        std::string_view BindingReason(const Scene&, const T&)
        {
            return {};
        }
    } // namespace

    std::string_view CheckTrailJunctions(const Scene& scene, const Network& network, Id from, Id to, Id removing)
    {
        const auto dangling = [&](Id node, bool incoming)
        {
            const auto it = node ? network.GetNodes().find(node) : network.GetNodes().end();
            if (it == network.GetNodes().end() || (it->second.Kind != NodeKind::Junction && it->second.Kind != NodeKind::Inserted))
                return false;
            const auto& links = network.GetGraph().Nodes.at(node);
            if (std::ranges::any_of(incoming ? links.Incoming : links.Outgoing, [removing](Id id)
                                    { return id != removing; }))
                return false;
            return std::ranges::any_of(incoming ? links.Outgoing : links.Incoming, [&](Id id)
                                       { return id != removing && TrailOwns(scene, ElementKind::Segment, id); });
        };
        if (dangling(to, true) || dangling(from, false))
            return "Another piste starts or ends here and would lose its only way on. Change or remove that piste first.";
        return {};
    }

    Id FreeEndAt(const Scene& scene, Point at)
    {
        const auto* network = Find(scene);
        const auto* site = Construction::Find(scene);
        if (!network || !site)
            return 0;
        for (const Construction::Record& row : site->Records)
        {
            if (!row.Present || !row.Trail.Piste)
                continue;
            for (const Id end : { row.Trail.From, row.Trail.To })
            {
                const auto node = end ? network->GetNodes().find(end) : network->GetNodes().end();
                if (node != network->GetNodes().end() && node->second.ConstructionObject == 0 && node->second.Position == at)
                    return end;
            }
        }
        return 0;
    }

    void AssignLiftLineIds(const Network* network, LiftLineEdit& edit)
    {
        Id node = 1;
        Id segment = 1;
        if (network)
        {
            if (!network->GetNodes().empty())
                node = network->GetNodes().rbegin()->first + 1;
            if (!network->GetGraph().Segments.empty())
                segment = network->GetGraph().Segments.rbegin()->first + 1;
        }
        edit.Bottom.Key = node;
        edit.Top.Key = node + 1;
        edit.Line.Key = segment;
        edit.Line.From = edit.Bottom.Key;
        edit.Line.To = edit.Top.Key;
    }

    std::string_view CheckLiftLine(const Scene& scene, const LiftLineEdit& edit)
    {
        const auto* existing = Find(scene);
        const Network empty;
        const Network& network = existing ? *existing : empty;
        // A node that is there already is an end an earlier lift left behind (FreeEndAt).
        const auto taken = [&](const Node& station)
        { return network.m_Nodes.contains(station.Key) && FreeEndAt(scene, station.Position) != station.Key; };
        if (edit.Bottom.Key == 0 || edit.Top.Key == 0 || edit.Bottom.Key == edit.Top.Key || edit.Bottom.Key + 1 == 0 || taken(edit.Bottom) || taken(edit.Top))
            return "A lift line's stations need two new node IDs.";
        if (edit.Bottom.Kind != NodeKind::LiftStation || edit.Top.Kind != NodeKind::LiftStation || edit.Line.From != edit.Bottom.Key ||
            edit.Line.To != edit.Top.Key)
            return "A lift line runs from its bottom lift station to its top lift station.";
        if (edit.Line.Key == 0 || network.m_Graph.Segments.contains(edit.Line.Key) || edit.Line.TravelSeconds == 0 || edit.Line.Capacity == 0)
            return "A lift line needs a new segment ID, a travel time and a capacity.";
        const auto bound = [&](const Node& station)
        {
            return network.m_Nodes.contains(station.Key) ? CheckBinding(scene, station.ConstructionObject, std::nullopt) : BindingReason(scene, station);
        };
        for (const auto reason : { bound(edit.Bottom), bound(edit.Top), BindingReason(scene, edit.Line) })
        {
            if (!reason.empty())
                return reason;
        }
        return {};
    }

    std::string_view AddLiftLine(Scene& scene, const LiftLineEdit& edit)
    {
        if (const auto reason = CheckLiftLine(scene, edit); !reason.empty())
            return reason;
        auto& network = Ensure(scene);
        network.State.Apply(edit.Bottom);
        network.State.Apply(edit.Top);
        network.State.ApplyLift(edit.Line);
        ++network.Revision;
        return {};
    }

    void RemoveLiftLine(Scene& scene, const LiftLineEdit& edit)
    {
        auto& network = Ensure(scene);
        network.State.EraseSegment(edit.Line.Key);
        network.State.m_Lifts.erase(edit.Line.Key);
        for (const Id node : { edit.Bottom.Key, edit.Top.Key })
        {
            network.State.m_Nodes.erase(node);
            network.State.m_Graph.Nodes.erase(node);
        }
        ++network.Revision;
    }

    void RegisterNetwork(GameModuleRegistry& registry)
    {
        registry.SetSaveGameSerializer<KestrelPisteNetworkComponent>([](FArchive& archive, KestrelPisteNetworkComponent& network)
                                                                     {
                                                                         network.State.Serialize(archive);
                                                                         ++network.Revision; });
        auto add = [&registry]<typename T>(std::string_view name, auto check, auto apply)
        {
            registry.AddCommand<T>(std::string(name), [check](const Scene& scene, const T& edit)
                                   {
                                       const auto* existing = Find(scene);
                                       const Network empty;
                                       auto reason = std::invoke(check, existing ? *existing : empty, edit);
                                       if (reason.empty())
                                           reason = BindingReason(scene, edit);
                                       if constexpr (std::is_same_v<T, CorridorEdit>)
                                       {
                                           if (reason.empty() && existing && Construction::Find(scene))
                                           {
                                               TArray<GeometryIssue> issues;
                                               existing->ValidateGeometry({ edit.Edge, TArray<Sample>(edit.Samples.data(), static_cast<i32>(edit.SampleCount)) },
                                                                          1, issues);
                                               for (const auto& issue : issues)
                                               {
                                                   if (issue.Reason == GeometryReason::UnjoinedIntersection && TrailOwns(scene, ElementKind::Segment, issue.Other))
                                                       return GameCommandVerdict::Refuse("This corridor crosses a built piste without a junction.");
                                               }
                                           }
                                       }
                                       return reason.empty() ? GameCommandVerdict::Accept() : GameCommandVerdict::Refuse(std::string(reason)); }, [apply](Scene& scene, const T& edit)
                                   {
                                       auto& network = Ensure(scene);
                                       std::invoke(apply, network.State, edit);
                                       ++network.Revision; });
        };
        auto check = [](const Network& network, const auto& edit)
        { return network.Check(edit); };
        auto apply = [](Network& network, const auto& edit)
        { network.Apply(edit); };
        add.operator()<Node>(kEditNode, check, apply);
        add.operator()<CorridorEdit>(kEditCorridor, check, apply);
        add.operator()<Link>(kEditLift, &Network::CheckLift, &Network::ApplyLift);
        add.operator()<Removal>(kRemove, check, apply);
        add.operator()<TrafficEdit>(kSetTraffic, check, apply);
        registry.AddCommand<PisteEdit>(std::string(kEditPiste), [](const Scene& scene, const PisteEdit& edit)
                                       {
                                           if (TrailOwns(scene, ElementKind::Piste, edit.Key))
                                               return GameCommandVerdict::Refuse(std::string(kTrailOwned));
                                           const auto* existing = Find(scene);
                                           const Network empty;
                                           if (const auto reason = (existing ? *existing : empty).Check(edit); !reason.empty())
                                               return GameCommandVerdict::Refuse(std::string(reason));
                                           for (const auto id : std::span(edit.Segments.data(), edit.SegmentCount))
                                               if (TrailOwns(scene, ElementKind::Segment, id))
                                                   return GameCommandVerdict::Refuse(std::string(kTrailOwned));
                                           const auto content = Content::ForScene(scene);
                                           return content && ValidRatings(edit, *content)
                                                      ? GameCommandVerdict::Accept()
                                                      : GameCommandVerdict::Refuse("Select three loaded piste rating IDs from the same regional convention."); }, [](Scene& scene, const PisteEdit& edit)
                                       {
                                           auto& network = Ensure(scene);
                                           network.State.Apply(edit);
                                           ++network.Revision; });
    }
} // namespace Kestrel::PisteNetwork
