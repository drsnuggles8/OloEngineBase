#pragma once

#include "OloEngine/Project/GameModule/GameCommands.h"

#include <glm/glm.hpp>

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

    enum class TerrainRead : u8
    {
        VerifySource,
        Preview,
    };

    [[nodiscard]] OloEngine::GameCommandVerdict SampleParcel(const OloEngine::Scene& scene, const KestrelConstructionComponent& site,
                                                             glm::vec2 point, glm::vec3 size, GroundSample& result,
                                                             TerrainRead read = TerrainRead::VerifySource);
    void InitializeParcel(const OloEngine::Scene& scene, KestrelConstructionComponent& site);
} // namespace Kestrel::Construction
