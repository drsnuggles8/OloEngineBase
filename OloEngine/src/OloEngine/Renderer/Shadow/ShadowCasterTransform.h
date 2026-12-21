#pragma once

#include "OloEngine/Renderer/CameraRelative.h"
#include "OloEngine/Renderer/GPUScene/GPUSceneDrawLink.h"

namespace OloEngine
{
    // Depth only consumes the current pose. The record is already relative
    // to this frame's origin. Only unlinked geometry needs the world shift.
    [[nodiscard]] inline glm::mat4 ShadowModelRelative(const glm::mat4& world, const glm::vec3& origin,
                                                       const GPUSceneDrawLink* link)
    {
        return link && link->m_Resolved ? link->m_CurrentTransform : MakeModelRelative(world, origin);
    }
} // namespace OloEngine
