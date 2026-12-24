#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Snow/SnowSurfaceMap.h"

namespace OloEngine
{
    class Scene;
}

namespace OloEngine::Snowpack
{
    struct Column;
}

namespace Kestrel::WinterLook
{
    // The mountain's snow as the player sees it (#2165). Presentation only (G-17):
    // it reads the snowpack and the runs and fills the engine's snow map. Nothing
    // here is saved, digested or read back by the simulation.

    // What one column of the snowpack looks like. `windLoad` is the snow the wind
    // carried away here over the last three days, in g/m². The thresholds are EXP-06
    // presentation bands like the overlays', not opening rules.
    [[nodiscard]] OloEngine::SnowSurfaceMap::State Look(const OloEngine::Snowpack::Column& snow, i32 wear, i64 windLoad);

    // Brings the scene's snow map up to date and moves the picture toward it by
    // `seconds` of real time. Publishes no map in a world without a snowpack.
    void Present(OloEngine::Scene& scene, f32 seconds);
} // namespace Kestrel::WinterLook
