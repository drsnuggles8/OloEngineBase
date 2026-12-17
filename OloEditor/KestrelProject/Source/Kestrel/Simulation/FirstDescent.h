#pragma once

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"

#include <algorithm>
#include <cstdlib>

// The Slice Valley base area. A valley station here doubles as the access
// node itself. Guests need no fictitious downhill path from a car park and
// their way home is the exact station the player joined, even after a save.
namespace Kestrel::FirstDescent
{
    inline constexpr u64 kMorning = (8 * 60 + 25) * 60;
    inline constexpr u64 kParcel = 173'000'000'000'003;
    inline constexpr PisteNetwork::Point kBase{ 34'200, -181'600 };
    inline constexpr i32 kRadius = 4'500;

    inline bool InBase(PisteNetwork::Point point)
    {
        const i64 dx = static_cast<i64>(point.X) - kBase.X;
        const i64 dz = static_cast<i64>(point.Z) - kBase.Z;
        return std::abs(dx) <= kRadius && std::abs(dz) <= kRadius && dx * dx + dz * dz <= kRadius * kRadius;
    }

    inline bool HasAccess(const PisteNetwork::Network& network, const PisteNetwork::Node& node)
    {
        if (node.Kind != PisteNetwork::NodeKind::LiftStation || !node.ConstructionObject || !InBase(node.Position))
            return false;
        const auto& graph = network.GetGraph();
        return std::ranges::any_of(graph.Nodes.at(node.Key).Outgoing, [&](u64 id)
                                   {
                                       const auto& segment = graph.Segments.at(id);
                                       return segment.Kind == PisteNetwork::SegmentKind::Lift && segment.ConstructionObject == node.ConstructionObject; });
    }
} // namespace Kestrel::FirstDescent
