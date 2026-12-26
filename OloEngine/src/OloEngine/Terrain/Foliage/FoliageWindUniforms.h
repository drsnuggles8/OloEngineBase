#pragma once

#include "OloEngine/Renderer/ShaderBindingLayout.h"

#include <glm/glm.hpp>

namespace OloEngine
{
    // Fill a foliage UBO's wind lanes from the frame's one wind snapshot
    // (WindSystem). Every writer of a FoliageUBO calls it: the colour draw, the
    // shadow draw, the command dispatch and the ray-traced vegetation.
    void ApplyFoliageWind(ShaderBindingLayout::FoliageUBO& ubo, f32 strength, f32 speed, const glm::vec4& weights,
                          f32 time, f32 prevTime);

    // Where this draw's plants stop evaluating the wind
    // (ComputeFoliageWindReach), this frame and last, and last frame's main eye.
    // Measured from MeshViewPos, so a plant and its shadow stop together. Call
    // after ApplyFoliageWind. A writer that leaves MeshViewPos unset (ray-traced
    // vegetation) does not call it, and its wind never stops.
    void ApplyFoliageWindReach(ShaderBindingLayout::FoliageUBO& ubo, const glm::mat4& terrainTransform);
} // namespace OloEngine
