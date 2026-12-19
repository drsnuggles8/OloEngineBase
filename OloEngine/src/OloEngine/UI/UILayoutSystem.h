#pragma once

#include "OloEngine/Core/Base.h"

#include "OloEngine/Containers/Array.h"

#include <entt/entt.hpp>
#include <glm/glm.hpp>

namespace OloEngine
{
    class Scene;

    class UILayoutSystem
    {
      public:
        // Resolve all UIRectTransformComponents under every UICanvasComponent
        // into UIResolvedRectComponents (pixel-space rects).
        // cameraVP is the camera's view-projection matrix, used for
        // UIWorldAnchorComponent world-to-screen projection.
        static void ResolveLayout(Scene& scene, u32 viewportWidth, u32 viewportHeight,
                                  const glm::mat4& cameraVP = glm::mat4(1.0f));

        // The order UI widgets draw in (#2077): canvases by UICanvasComponent::m_SortOrder
        // (ties by UUID), and inside each canvas a depth-first walk of RelationshipComponent
        // children, so a parent draws before its children and an earlier sibling before a
        // later one. Never depends on entt handles, so it survives YAML saves and .scenebin
        // reloads. Widgets outside every canvas follow, in handle order.
        static void CollectDrawOrder(Scene& scene, TArray<entt::entity>& outOrder);
    };
} // namespace OloEngine
