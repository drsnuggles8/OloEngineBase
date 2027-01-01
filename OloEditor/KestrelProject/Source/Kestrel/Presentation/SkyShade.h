#pragma once

// The soft shade of a cloudy day (#2359): what stands on the snow hides part of the sky from it.
// Hands houses, lift stations, towers and people to the scene as OloEngine::AmbientOccluder; the
// renderer takes their shade out of a closed sky's light only, so a sunny day keeps its picture.

#include "Kestrel/Presentation/LiftVisuals.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Renderer/AmbientOccluder.h"
#include "OloEngine/Renderer/BoundingVolume.h"
#include "OloEngine/Renderer/Instancing/InstanceData.h"

#include <span>

namespace OloEngine
{
    class Scene;
} // namespace OloEngine

namespace Kestrel::SkyShade
{
    // A lift tower in its support's frame: the mast without its cross-arm. `half` is half of the tower's depth
    // along the line; a wide one is a lattice and lets more of the sky through than a tube.
    [[nodiscard]] OloEngine::AmbientOccluder Tower(const glm::mat4& frame, f32 half, f32 height);
    // A lift station's house: what `bounds` (in the same frame) has above the ground and a little under it.
    [[nodiscard]] OloEngine::AmbientOccluder Station(const glm::mat4& frame, const OloEngine::BoundingBox& bounds);
    // Somebody as a crowd member has them, feet at its origin.
    [[nodiscard]] OloEngine::AmbientOccluder Person(const glm::mat4& member);

    // Everything there is, in the scene's own space: the present buildings, `lifts`' towers and stations, and
    // the crowd in `members`.
    [[nodiscard]] OloEngine::TArray<OloEngine::AmbientOccluder> Collect(const OloEngine::Scene& scene, const LiftVisuals::World& lifts,
                                                                        std::span<const std::span<const OloEngine::InstanceData>> members);
    // Hands all of it to the scene while the sky is closed; under a clear one the scene has none, and it costs nothing.
    void Present(OloEngine::Scene& scene, const LiftVisuals::World& lifts, std::span<const std::span<const OloEngine::InstanceData>> members);
} // namespace Kestrel::SkyShade
