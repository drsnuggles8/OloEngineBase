#pragma once

// The ground a lift's two stations need: what is built there, the boarding and getting-off
// places and the head of the queue (issue #2175, for the clearing and levelling of #2157).
//
// A rule of the simulation, so it is fixed numbers here and not read from the presentation,
// whose look may be tuned. LiftBoarding.TheStationsGroundCoversWhatStandsOnIt fails when a
// station or a way there outgrows it. The rest of a long queue stands wherever there is room.

#include "Kestrel/Lifts/KestrelLifts.h"

#include <glm/glm.hpp>

#include <array>

namespace Kestrel::Lifts
{
    // Centimetres in the station's own frame: its wheel's axle is the origin, +Z is up the
    // line, +X the side of the rope that goes up. x0, z0, x1, z1.
    using StationGround = glm::ivec4;

    // Valley, top.
    [[nodiscard]] constexpr std::array<StationGround, 2> StationGroundOf(const Machine& machine)
    {
        if (!machine.Aerial)
        {
            return machine.CarrierCapacity > 1 ? std::array<StationGround, 2>{ StationGround{ -370, -700, 560, 450 }, StationGround{ -370, -390, 610, 500 } }
                                               : std::array<StationGround, 2>{ StationGround{ -290, -700, 480, 390 }, StationGround{ -230, -390, 530, 460 } };
        }
        return machine.CarrierCapacity > 1 ? std::array<StationGround, 2>{ StationGround{ -430, -700, 840, 440 }, StationGround{ -430, -410, 880, 550 } }
                                           : std::array<StationGround, 2>{ StationGround{ -690, -700, 640, 580 }, StationGround{ -180, -490, 760, 440 } };
    }

    // Its corners in the world (x, z, metres), in order round it. `end` 0 is the valley's.
    [[nodiscard]] inline std::array<glm::dvec2, 4> StationCorners(const Machine& machine, const glm::dvec2& bottom, const glm::dvec2& top, u32 end)
    {
        const StationGround ground = StationGroundOf(machine)[end == 0 ? 0 : 1];
        const glm::dvec2 origin = end == 0 ? bottom : top;
        const glm::dvec2 way = top - bottom;
        const f64 length = glm::length(way);
        const glm::dvec2 forward = length > 0.0 ? way / length : glm::dvec2(0.0, 1.0);
        const glm::dvec2 across(forward.y, -forward.x);
        const auto at = [&](i32 x, i32 z)
        { return origin + across * (x * 0.01) + forward * (z * 0.01); };
        return { at(ground.x, ground.y), at(ground.z, ground.y), at(ground.z, ground.w), at(ground.x, ground.w) };
    }
} // namespace Kestrel::Lifts
