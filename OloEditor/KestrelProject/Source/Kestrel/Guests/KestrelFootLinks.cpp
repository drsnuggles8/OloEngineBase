#include "OloEnginePCH.h"

#include "Kestrel/Guests/KestrelFootLinks.h"

#include "Kestrel/Arrival/KestrelArrival.h"
#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Guests/KestrelEnergy.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Snow/KestrelSnowpack.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <optional>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace Kestrel::Guests
{
    using namespace OloEngine;

    namespace
    {
        // What a node of the network is to somebody on foot.
        struct Place
        {
            u64 Id = 0;
            f64 X = 0.0; // metres
            f64 Z = 0.0;
            std::optional<f64> Height;
            bool Board = false; // a lift starts here
            bool Station = false;
            bool Starts = false; // a piste starts here
            bool Ends = false;   // a piste ends here
            bool Valley = false; // guests walk here from the coach stop
        };

        // A piste's first or last node: no other segment of the same piste goes on from it on that side. A
        // segment that no construction owns is a piste of its own.
        bool IsPisteEnd(const PisteNetwork::Graph& graph, const PisteNetwork::Segment& segment, bool start)
        {
            if (segment.ConstructionObject == 0)
                return true;
            const auto& node = graph.Nodes.at(start ? segment.From : segment.To);
            return std::ranges::none_of(start ? node.Incoming : node.Outgoing, [&](u64 id)
                                        {
                const auto& other = graph.Segments.at(id);
                return other.Kind == PisteNetwork::SegmentKind::Ski && other.ConstructionObject == segment.ConstructionObject; });
        }

        // Whether the straight way from `a` to `b` leads through the box of a building.
        bool LeadsThrough(const Construction::Record& building, glm::dvec2 a, glm::dvec2 b)
        {
            const f64 c = std::cos(static_cast<f64>(building.TargetHeight)), s = std::sin(static_cast<f64>(building.TargetHeight));
            const auto local = [&](glm::dvec2 point)
            {
                const glm::dvec2 offset = point - glm::dvec2(building.Center.x, building.Center.z);
                return glm::dvec2(offset.x * c - offset.y * s, offset.x * s + offset.y * c);
            };
            const glm::dvec2 half(0.5 * building.Size.x, 0.5 * building.Size.z), from = local(a), way = local(b) - from;
            f64 enters = 0.0, leaves = 1.0;
            for (i32 axis = 0; axis < 2; ++axis)
            {
                if (std::abs(way[axis]) < 1e-9)
                {
                    if (std::abs(from[axis]) >= half[axis])
                        return false;
                    continue;
                }
                const f64 one = (-half[axis] - from[axis]) / way[axis], other = (half[axis] - from[axis]) / way[axis];
                enters = std::max(enters, std::min(one, other));
                leaves = std::min(leaves, std::max(one, other));
            }
            return enters < leaves;
        }

        // A point on the other line counts to one side of it: a way whose corner lies on a track crosses that track once.
        bool Cross(glm::dvec2 a, glm::dvec2 b, glm::dvec2 c, glm::dvec2 d)
        {
            const auto side = [](glm::dvec2 from, glm::dvec2 to, glm::dvec2 point)
            { return (to.x - from.x) * (point.y - from.y) - (to.y - from.y) * (point.x - from.x); };
            return (side(a, b, c) < 0.0) != (side(a, b, d) < 0.0) && (side(c, d, a) < 0.0) != (side(c, d, b) < 0.0);
        }

        // What stands in the way of people on foot: buildings, and the track of a lift that pulls them over
        // the snow. They pass under a chairlift.
        struct Obstacles
        {
            struct Track
            {
                u64 Bottom = 0;
                u64 Top = 0;
                glm::dvec2 From{ 0.0 };
                glm::dvec2 To{ 0.0 };
            };
            std::vector<const Construction::Record*> Buildings;
            std::vector<Track> Tracks;

            // On the piece from `a` to `b` of a way between two places.
            [[nodiscard]] bool BlockByTrack(const Place& from, const Place& to, glm::dvec2 a, glm::dvec2 b) const
            {
                return std::ranges::any_of(Tracks, [&](const Track& track)
                                           { return track.Bottom != from.Id && track.Bottom != to.Id && track.Top != from.Id && track.Top != to.Id && Cross(a, b, track.From, track.To); });
            }

            [[nodiscard]] bool Block(const Place& from, const Place& to) const
            {
                const glm::dvec2 a(from.X, from.Z), b(to.X, to.Z);
                return std::ranges::any_of(Buildings, [&](const auto* building)
                                           { return LeadsThrough(*building, a, b); }) ||
                       BlockByTrack(from, to, a, b);
            }
        };

        // Whether the straight way between them leads through a house of the village or its church.
        bool LeadsThroughVillage(const Place& from, const Place& to)
        {
            const glm::dvec2 a(from.X, from.Z), way(to.X - from.X, to.Z - from.Z);
            const auto within = [&](const Arrival::Places::House& house, f64 reach)
            {
                const glm::dvec2 middle(house.At.X / 100.0, house.At.Z / 100.0);
                const f64 share = std::clamp(glm::dot(middle - a, way) / std::max(glm::dot(way, way), 1e-9), 0.0, 1.0);
                return glm::distance(a + way * share, middle) < reach;
            };
            return std::ranges::any_of(Arrival::Places::kHouses, [&](const auto& house)
                                       { return within(house, Arrival::kHouseReach); }) ||
                   within(Arrival::Places::kChurch, Arrival::kChurchReach);
        }

        u32 PiecesOf(const FootLink& link)
        {
            return std::max(1u, static_cast<u32>(std::ceil(2.0 * std::hypot(static_cast<f64>(link.HalfX), static_cast<f64>(link.HalfZ)) / Tuning::kFootPiece)));
        }

        // Whether the ground rises or falls too steeply somewhere between its ends: a ridge or a ditch.
        bool IsTooSteep(const FootLink& link, const Construction::GroundHeightQuery& height)
        {
            const u32 pieces = PiecesOf(link);
            const f64 metres = 2.0 * std::hypot(static_cast<f64>(link.HalfX), static_cast<f64>(link.HalfZ)) / pieces;
            std::optional<f32> before;
            for (u32 i = 0; i <= pieces; ++i)
            {
                const f32 share = 2.0f * static_cast<f32>(i) / static_cast<f32>(pieces) - 1.0f;
                const auto here = height({ link.X + share * link.HalfX, link.Z + share * link.HalfZ });
                if (here && before && std::abs(static_cast<f64>(*here) - *before) > metres * Tuning::kFootSlope + Tuning::kFootStep)
                    return true;
                before = here;
            }
            return false;
        }
    } // namespace

    TArray<FootLink> FootLinksOf(const Scene& scene, const PisteNetwork::Network& network, bool* onGround)
    {
        using PisteNetwork::SegmentKind;
        const auto& graph = network.GetGraph();
        const auto* site = Construction::Find(scene);
        const auto* valley = Arrival::Of(scene);

        std::unordered_map<u64, const Construction::Record*> records;
        Obstacles obstacles;
        if (site)
        {
            for (const auto& record : site->Records)
            {
                if (!record.Present)
                    continue;
                records.emplace(record.Id, &record);
                if (record.Kind == Construction::Kind::Building)
                    obstacles.Buildings.push_back(&record);
            }
        }

        std::vector<Place> places;
        std::unordered_map<u64, sizet> index;
        for (const auto& [id, node] : network.GetNodes())
        {
            index.emplace(id, places.size());
            Place place;
            place.Id = id;
            place.X = node.Position.X / 100.0;
            place.Z = node.Position.Z / 100.0;
            place.Valley = valley && Arrival::OnFoot(*valley, network, node);
            places.push_back(place);
        }
        for (const auto& [id, segment] : graph.Segments)
        {
            Place& from = places[index.at(segment.From)];
            Place& to = places[index.at(segment.To)];
            if (segment.Kind == SegmentKind::Ski)
            {
                if (const auto& samples = network.GetCorridors().at(id).Samples; !samples.IsEmpty())
                {
                    from.Height = from.Height.value_or(samples[0].Height / 100.0);
                    to.Height = to.Height.value_or(samples.Last().Height / 100.0);
                }
                from.Starts |= IsPisteEnd(graph, segment, true);
                to.Ends |= IsPisteEnd(graph, segment, false);
                continue;
            }
            from.Board = from.Station = to.Station = true;
            const auto record = records.find(segment.ConstructionObject);
            if (record == records.end())
                continue;
            // The pads under the stations are where people stand.
            if (const auto& supports = record->second->Supports; supports.Num() >= 2)
            {
                from.Height = supports[0].Ground;
                to.Height = supports.Last().Ground;
            }
            if (const auto* effort = Energy::EffortOf(record->second->Definition.ToView()); effort && effort->RestHalfSeconds == 0)
                obstacles.Tracks.push_back({ segment.From, segment.To, { from.X, from.Z }, { to.X, to.Z } });
        }

        // Where two places are joined by one run or lift already, nobody walks.
        const auto joined = [&](const Place& from, const Place& to)
        {
            const auto& node = graph.Nodes.at(from.Id);
            return std::ranges::any_of(node.Outgoing, [&](u64 id)
                                       { return graph.Segments.at(id).To == to.Id; }) ||
                   std::ranges::any_of(node.Incoming, [&](u64 id)
                                       { return graph.Segments.at(id).From == to.Id && graph.Segments.at(id).Kind == SegmentKind::Lift; });
        };

        // By X, so that each place looks only at those within its reach.
        std::vector<sizet> byX(places.size());
        for (sizet i = 0; i < byX.size(); ++i)
            byX[i] = i;
        std::ranges::sort(byX, [&](sizet a, sizet b)
                          { return places[a].X != places[b].X ? places[a].X < places[b].X : places[a].Id < places[b].Id; });
        TArray<FootLink> links;
        TArray<PisteNetwork::Point> along;
        for (const Place& from : places)
        {
            const f64 reach = from.Valley && from.Station ? Tuning::kFootMetresInValley : Tuning::kFootMetres;
            auto next = std::ranges::lower_bound(byX, from.X - reach, {}, [&](sizet i)
                                                 { return places[i].X; });
            for (; next != byX.end() && places[*next].X <= from.X + reach; ++next)
            {
                const Place& to = places[*next];
                if (to.Id == from.Id || !(to.Board || (to.Starts && (from.Station || from.Ends || from.Starts))))
                    continue;
                // Along the valley people walk further, as they do from the coach, but to a lift and from one: a piste
                // that ends short of the lift does not lead to it.
                const bool cleared = from.Valley && to.Valley && from.Station && to.Station;
                const f64 dx = to.X - from.X, dz = to.Z - from.Z, away = std::sqrt(dx * dx + dz * dz);
                if (away > (cleared ? Tuning::kFootMetresInValley : Tuning::kFootMetres) || joined(from, to))
                    continue;
                f64 walk = 0.0;
                const bool onSkis = away <= Tuning::kShuffleMetres;
                if (cleared && !onSkis)
                {
                    // Along the ways people take in the valley: round its houses, its road and what the player built
                    // (ValleyVisuals), but not round the track of a lift.
                    const auto &begins = network.GetNodes().at(from.Id).Position, &ends = network.GetNodes().at(to.Id).Position;
                    const auto seconds = Arrival::WalkSeconds(*valley, begins, ends);
                    if (!seconds)
                        continue;
                    along.Reset();
                    Arrival::Way(*valley, begins, ends, along);
                    bool blocked = false;
                    for (i32 i = 1; i < along.Num() && !blocked; ++i)
                        blocked = obstacles.BlockByTrack(from, to, glm::dvec2(along[i - 1].X, along[i - 1].Z) * 0.01, glm::dvec2(along[i].X, along[i].Z) * 0.01);
                    if (blocked)
                        continue;
                    walk = *seconds;
                }
                else
                {
                    const f64 up = from.Height && to.Height ? *to.Height - *from.Height : 0.0;
                    if (std::abs(up) > away * Tuning::kFootSlope + Tuning::kFootStep || obstacles.Block(from, to) || (valley && onSkis && LeadsThroughVillage(from, to)))
                        continue;
                    walk = away * (onSkis ? Tuning::kShuffleSecondsPerMetre : Tuning::kFootSecondsPerMetre) + std::max(up, 0.0) * Tuning::kFootSecondsPerMetreUp;
                }
                links.Add({ from.Id, to.Id, static_cast<u32>(std::ceil(walk + (onSkis ? Tuning::kShuffleSeconds : Tuning::kFootSkisSeconds))), onSkis, cleared, static_cast<f32>(0.5 * (from.X + to.X)),
                            static_cast<f32>(0.5 * (from.Z + to.Z)), static_cast<f32>(0.5 * dx), static_cast<f32>(0.5 * dz) });
            }
        }
        // All of them under one read of the ground. Those along the valley were searched on it already.
        bool read = true;
        if (site && !links.IsEmpty())
            read = Construction::WithGroundHeights(scene, *site, Construction::TerrainRead::Preview,
                                                   [&](const Construction::GroundHeightQuery& height, const Construction::GroundCellCrossings&, const LiftLine::BandCeiling&)
                                                   { links.RemoveAll([&](const FootLink& link)
                                                                     { return (!link.Cleared || link.OnSkis) && IsTooSteep(link, height); }); })
                       .Accepted;
        if (onGround)
            *onGround = read;
        std::ranges::sort(links, {}, [](const FootLink& link)
                          { return std::tuple(link.From, link.To); });
        return links;
    }

    std::span<const FootLink> LinksFrom(const TArray<FootLink>& links, u64 node)
    {
        const std::span all(links.GetData(), static_cast<sizet>(links.Num()));
        const auto range = std::ranges::equal_range(all, node, {}, &FootLink::From);
        return { range.begin(), range.end() };
    }

    TArray<FootLink> ByTo(TArray<FootLink> links)
    {
        std::ranges::sort(links, {}, [](const FootLink& link)
                          { return std::tuple(link.To, link.From); });
        return links;
    }

    std::span<const FootLink> LinksTo(const TArray<FootLink>& byTo, u64 node)
    {
        const std::span all(byTo.GetData(), static_cast<sizet>(byTo.Num()));
        const auto range = std::ranges::equal_range(all, node, {}, &FootLink::To);
        return { range.begin(), range.end() };
    }

    bool IsTooDeep(const Scene& scene, const FootLink& link)
    {
        if (link.Cleared || link.OnSkis)
            return false;
        const u32 pieces = PiecesOf(link);
        for (u32 i = 0; i < pieces; ++i)
        {
            const f32 share = (2.0f * static_cast<f32>(i) + 1.0f) / static_cast<f32>(pieces) - 1.0f; // the middle of each
            if (Snow::LooseAt(scene, { link.X + share * link.HalfX, link.Z + share * link.HalfZ }) > Tuning::kFootLooseSnow)
                return true;
        }
        return false;
    }
} // namespace Kestrel::Guests
