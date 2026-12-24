#pragma once

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

// The Slice Valley site: its parcel, and where the guided first lift stands. A lift may
// start anywhere; which valley stations guests come to on foot is Arrival's to say (#2209).
namespace Kestrel::FirstDescent
{
    inline constexpr u64 kMorning = (8 * 60 + 25) * 60;
    // A new sandbox opens on its first morning, not in the dark of its first midnight (#2169).
    inline constexpr u64 kNewGameMorning = 8 * 3600;
    inline constexpr u64 kParcel = 173'000'000'000'003;
    // A level shelf at 1,543 m, with 300 m of mountain above it (D-28).
    inline constexpr PisteNetwork::Point kBase{ 354'500, -280'500 };
    inline constexpr f32 kBaseAltitudeMetres = 1'543.0f;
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
