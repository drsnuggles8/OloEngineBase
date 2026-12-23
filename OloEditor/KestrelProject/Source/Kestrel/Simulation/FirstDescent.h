#pragma once

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <numbers>

// The Slice Valley base area. A valley station here doubles as the access
// node itself. Guests need no fictitious downhill path from a car park and
// their way home is the exact station the player joined, even after a save.
namespace Kestrel::FirstDescent
{
    inline constexpr u64 kMorning = (8 * 60 + 25) * 60;
    // A new sandbox opens on its first morning, not in the dark of its first midnight (#2169).
    inline constexpr u64 kNewGameMorning = 8 * 3600;
    inline constexpr u64 kParcel = 173'000'000'000'003;
    // A level shelf at 1,543 m, with 300 m of mountain above it (D-28).
    inline constexpr PisteNetwork::Point kBase{ 354'500, -280'500 };
    inline constexpr f32 kBaseAltitudeMetres = 1'543.0f;
    inline constexpr i32 kRadius = 4'500;
    // The sketch of the lab: the tow's top, then the piste beside the tow back to the base.
    inline constexpr PisteNetwork::Point kTowTop{ 354'500, -305'900 };
    inline constexpr std::array<PisteNetwork::Point, 4> kRun{ kTowTop, { 349'500, -306'000 }, { 348'300, -280'400 }, kBase };
    // Where the camera stands when a game begins (StrategyBuildMode.cs and KestrelStart.olo): above
    // the first slope, looking out over the base and down the valley.
    inline constexpr glm::vec3 kOverlook{ 3'545.0f, 1'002.8f, -3'303.3f };
    inline constexpr f32 kOverlookYaw = std::numbers::pi_v<f32>;
    inline constexpr f32 kOverlookPitch = 0.45f;

    inline glm::vec2 Metres(PisteNetwork::Point point)
    {
        return glm::vec2(static_cast<f32>(point.X), static_cast<f32>(point.Z)) / 100.0f;
    }

    inline glm::vec3 OverlookTarget()
    {
        return kOverlook + 100.0f * glm::vec3(0.0f, -std::sin(kOverlookPitch), std::cos(kOverlookPitch));
    }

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
