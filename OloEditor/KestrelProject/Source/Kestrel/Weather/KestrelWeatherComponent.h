#pragma once

#include "OloEngine/Atmosphere/Climate.h"
#include "OloEngine/Scene/ComponentReflection.h"

#include <limits>
#include <optional>

namespace Kestrel
{
    inline constexpr u64 kNoWeatherDay = std::numeric_limits<u64>::max();

    // Its presence opts a scene into the Slice Valley climate.
    struct KestrelWeatherComponent
    {
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 15.0f)
        f32 LapseRateCPerKilometre = 6.5f;

        OLO_SERIALIZE(Skip)
        u64 DayStart = kNoWeatherDay;
        OLO_SERIALIZE(Skip)
        OloEngine::Climate::Day Today;

        // A runtime scene keeps the content snapshot it started with.
        OLO_SERIALIZE(Skip)
        std::optional<OloEngine::Climate::Normals> Normals;
        OLO_SERIALIZE(Skip)
        bool TriedClimateLoad = false;
    };
} // namespace Kestrel
