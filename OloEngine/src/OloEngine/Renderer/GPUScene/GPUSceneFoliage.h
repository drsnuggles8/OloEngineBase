#pragma once

#include "OloEngine/Core/Base.h"

#include <glm/glm.hpp>

namespace OloEngine
{
    // GPU Scene's dense foliage records (#2118). A publication owns the
    // immutable local poses. The parent is one ordinary GPU Scene instance
    // per terrain, so moving a forest costs one transform update. A link is
    // a source slot within the publication bound alongside the draw. Retiring
    // that publication retires its VAOs, links and records together.
    struct GPUScenePlantPose
    {
        glm::vec4 PositionScale{};
        glm::vec2 RotationHeight{};
    };

    struct alignas(16) GPUScenePlant
    {
        glm::vec4 PositionScale{};
        glm::vec4 PreviousPositionScale{};
        glm::vec4 RotationHeight{}; // current xy, previous zw
        glm::uvec4 Identity{};      // stable id low/high, survived, reserved
    };
    static_assert(sizeof(GPUScenePlant) == 64);

    struct alignas(16) GPUScenePlantParent
    {
        glm::mat4 Current{ 1.0f };
        glm::mat4 Previous{ 1.0f };
        glm::mat4 Normal{ 1.0f };
        glm::uvec4 Link{}; // owner slot, generation, use prior local pose, reserved
    };
    static_assert(sizeof(GPUScenePlantParent) == 208);
} // namespace OloEngine
