#pragma once

// Where the start valley's wind is strongest, for the tests of lifts in it (#1864).

#include "Kestrel/Weather/KestrelGeoReference.h"
#include "Kestrel/Weather/KestrelMicroclimate.h"

#include "OloEngine/Atmosphere/Climate.h"

#include <glm/vec2.hpp>

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

namespace Kestrel::Tests
{
    // The way up to the most open ridge a lift can reach, from the lowest ground 700 m away: foot and ridge,
    // absolute world X/Z.
    inline std::pair<glm::vec2, glm::vec2> OpenRidge(const Weather::MicroclimateGrid& terrain, const GeoReference::Frame& geo)
    {
        glm::vec2 ridge{ 0.0f };
        f32 best = -1.0f;
        for (f32 x = -20'000.0f; x <= 20'000.0f; x += 200.0f)
        {
            for (f32 z = -20'000.0f; z <= 20'000.0f; z += 200.0f)
            {
                const auto there = Weather::SampleMicroclimate(terrain, { x, z });
                if (!there)
                    continue;
                const f32 altitude = geo.AbsoluteYToAltitude(there->GroundAbsoluteY);
                const f32 open = there->Local.RidgeExposure + std::min(altitude, 1'900.0f) / 1'900.0f;
                if (altitude < 2'100.0f && open > best)
                {
                    best = open;
                    ridge = { x, z };
                }
            }
        }
        if (best <= 1.0f)
            throw std::runtime_error("the valley has no open ridge");
        glm::vec2 foot = ridge;
        f32 lowest = std::numeric_limits<f32>::max();
        for (u8 direction = 0; direction < 8; ++direction)
        {
            const glm::vec2 at = ridge + 700.0f * OloEngine::Climate::WindDirection(direction);
            if (const auto there = Weather::SampleMicroclimate(terrain, at); there && there->GroundAbsoluteY < lowest)
            {
                lowest = there->GroundAbsoluteY;
                foot = at;
            }
        }
        return { foot, ridge };
    }
} // namespace Kestrel::Tests
