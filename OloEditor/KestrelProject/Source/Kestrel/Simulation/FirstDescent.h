#pragma once

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"

#include <algorithm>

// The Slice Valley site: its parcel, and where the guided first lift stands. A lift may
// start anywhere; which valley stations guests come to on foot is Arrival's to say (#2209).
namespace Kestrel::FirstDescent
{
    inline constexpr u64 kMorning = (8 * 60 + 25) * 60;
    inline constexpr u64 kParcel = 173'000'000'000'003;
    inline constexpr PisteNetwork::Point kBase{ 34'200, -181'600 };
    inline constexpr i32 kRadius = 4'500;

    // The lower station of a built lift.
    inline bool IsValleyStation(const PisteNetwork::Network& network, const PisteNetwork::Node& node)
    {
        if (node.Kind != PisteNetwork::NodeKind::LiftStation || !node.ConstructionObject)
            return false;
        const auto& graph = network.GetGraph();
        return std::ranges::any_of(graph.Nodes.at(node.Key).Outgoing, [&](u64 id)
                                   {
                                       const auto& segment = graph.Segments.at(id);
                                       return segment.Kind == PisteNetwork::SegmentKind::Lift && segment.ConstructionObject == node.ConstructionObject; });
    }
} // namespace Kestrel::FirstDescent
