#pragma once

#include "OloEngine/Core/Base.h"

#include <glm/glm.hpp>

namespace OloEngine
{
    // GPU Scene's foliage records (#2118). A publication owns the
    // immutable local poses, in the tree table (FoliageTreeTable.h). The parent is one ordinary
    // GPU Scene instance per terrain, so moving a forest costs one transform update. A link is
    // a plant ref into the table bound alongside the draw. Retiring
    // that publication retires its VAOs, links and table together.
    struct GPUScenePlantPose
    {
        glm::vec4 PositionScale{};
        glm::vec2 RotationHeight{};
    };

    struct alignas(16) GPUScenePlantParent
    {
        glm::mat4 Current{ 1.0f };
        glm::mat4 Previous{ 1.0f };
        glm::mat4 Normal{ 1.0f };
        glm::uvec4 Link{}; // owner slot, generation, use prior local pose, reserved
    };
    static_assert(sizeof(GPUScenePlantParent) == 208);
} // namespace OloEngine
