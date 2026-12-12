#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Project/GameModule/GameCommands.h"

#include <glm/glm.hpp>

#include <string>

namespace Kestrel
{
    struct KestrelConstructionComponent;
}

namespace Kestrel::Construction
{
    // The steepest ground a building stands on, also the slope overlay's note. The
    // validator compares the cell normal against its cosine (kMinimumUp in the .cpp).
    inline constexpr f64 kMaximumBuildableSlopeDegrees = 18.0;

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

    // The parcel terrain's gradient in percent (100 x rise over run) for each cell of
    // its height field, row-major, row 0 along the terrain's local z = 0 edge: the
    // same authored field placement validates against. `cells` is the side of the
    // square grid (the height field's resolution minus one). False, with `reason`,
    // when the parcel has no readable terrain.
    // The fingerprint of the parcel terrain's height field: its source re-checked
    // through the same throttled preview read placement uses (at most every 250 ms),
    // so a replaced height map shows without a placement first; 0 without one.
    [[nodiscard]] u64 ReadHeightFingerprint(const OloEngine::Scene& scene, const KestrelConstructionComponent& site);

    [[nodiscard]] bool ReadParcelGradients(const OloEngine::Scene& scene, const KestrelConstructionComponent& site,
                                           OloEngine::TArray<f32>& percent, u32& cells, std::string& reason);
} // namespace Kestrel::Construction
