#include "OloEnginePCH.h"

#include "Kestrel/Presentation/ShownView.h"

#include "OloEngine/Math/Math.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Scene/ScenePresentationOverride.h"

namespace Kestrel::ShownView
{
    using namespace OloEngine;

    std::optional<glm::vec3> Eye(const Scene& scene)
    {
        if (const auto* picture = scene.GetPresentationOverride(); picture && picture->OwnView)
            return picture->Position; // the scene takes finite ones only
        const Entity camera = scene.GetPrimaryCameraEntity();
        if (!camera)
            return std::nullopt;
        const glm::vec3 at(scene.GetWorldTransform(static_cast<entt::entity>(camera))[3]);
        if (!Math::IsFinite(at))
            return std::nullopt;
        return scene.RebasedToAbsolute(at);
    }
} // namespace Kestrel::ShownView
