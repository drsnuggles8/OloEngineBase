#pragma once

#include "OloEngine/Project/GameModule/GameCommands.h"

#include <glm/glm.hpp>

namespace OloEngine
{
    class CanonicalHasher;
}

namespace Kestrel
{
    struct KestrelConstructionComponent;
}

namespace Kestrel::Construction
{
    struct GroundSample
    {
        f32 Height = 0.0f;
        u64 Signature = 0;
    };

    [[nodiscard]] OloEngine::GameCommandVerdict SampleParcel(const OloEngine::Scene& scene, const KestrelConstructionComponent& site,
                                                             glm::vec2 point, glm::vec3 size, GroundSample& result);
    void DigestParcel(const OloEngine::Scene& scene, const KestrelConstructionComponent& site, OloEngine::CanonicalHasher& hasher);
} // namespace Kestrel::Construction
