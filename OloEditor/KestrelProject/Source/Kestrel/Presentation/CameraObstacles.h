#pragma once

// What stands in the strategy camera's way (#2205): KESTREL draws its buildings and lift stations
// without physics bodies, so the camera learns about them from the construction records.

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Gameplay/Strategy/StrategyCameraRig.h"

namespace OloEngine
{
    class Scene;
} // namespace OloEngine

namespace Kestrel::CameraObstacles
{
    // The present buildings, and both stations of every present lift, in absolute positions. A lift's
    // towers and rope are left out: too thin to fill the view, and a camera kept off the whole line
    // could not look along it.
    [[nodiscard]] OloEngine::TArray<OloEngine::StrategyCameraObstacle> Collect(const OloEngine::Scene& scene);
    // Hands them to the scene's strategy camera when a record has changed since the last time.
    void Present(OloEngine::Scene& scene);
} // namespace Kestrel::CameraObstacles
