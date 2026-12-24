#pragma once

#include "OloEngine/Atmosphere/Climate.h"
#include "OloEngine/Scene/ComponentReflection.h"

#include <limits>
#include <memory>
#include <optional>

namespace Kestrel
{
    inline constexpr u64 kNoWeatherDay = std::numeric_limits<u64>::max();
    namespace Weather
    {
        struct MicroclimateGrid;
    }

    // Its presence opts a scene into the Slice Valley climate.
    struct KestrelWeatherComponent
    {
        OLO_SERIALIZE(Clamp, Min = -12000.0f, Max = 12000.0f)
        f32 CloudBaseAltitudeMetres = 2600.0f;
        OLO_SERIALIZE(Clamp, Min = -12000.0f, Max = 12000.0f)
        f32 CloudTopAltitudeMetres = 3700.0f;
        // A new world simulates its weather and snow from the first of this month
        // (1 to 12) up to its start date before it opens, without time passing for
        // the player (#2169, Snow::SimulateAutumn). 0: it opens on bare ground.
        // Read only while a new world starts, so it is neither saved nor digested:
        // the snow and the weather it leaves behind are both.
        OLO_SERIALIZE(Clamp, Min = 0, Max = 12)
        u32 SnowFromMonth = 0;

        OLO_SERIALIZE(Skip)
        u64 DayStart = kNoWeatherDay;
        OLO_SERIALIZE(Skip)
        OloEngine::Climate::Day Today;

        // A runtime scene keeps the content snapshot it started with.
        OLO_SERIALIZE(Skip)
        std::optional<OloEngine::Climate::RegionalNormals> Normals;
        OLO_SERIALIZE(Skip)
        std::shared_ptr<const Weather::MicroclimateGrid> Microclimate;
        OLO_SERIALIZE(Skip)
        bool TriedClimateLoad = false;
    };
} // namespace Kestrel
