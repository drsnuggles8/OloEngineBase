#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"

#include <glm/glm.hpp>
#include <span>

namespace OloEngine
{
    // All coordinates are terrain-local XZ metres, including on the horizon.
    // The mask is authored. The corridor list is a replaceable projection of
    // committed construction state and never goes into a terrain asset or save.
    struct ForestMask
    {
        u32 Seed = 0;
        f32 PatchMetres = 0.0f;
        f32 CasterDistance = 0.0f;
        TArray<glm::vec3> Openings; // centre XZ, radius in metres

        [[nodiscard]] bool IsValid() const;
        [[nodiscard]] f32 Weight(glm::vec2 point) const;
        [[nodiscard]] bool operator==(const ForestMask& other) const;
    };

    struct ForestCorridor
    {
        glm::vec2 From{};
        glm::vec2 To{};
        f32 Width = 0.0f;

        [[nodiscard]] bool IsValid() const;
        [[nodiscard]] bool Contains(glm::vec2 point) const;
    };

    // Whether the corridor's round-ended strip can touch the square of this half
    // size. Conservative: it compares bounding boxes.
    [[nodiscard]] bool MayReach(const ForestCorridor& corridor, glm::vec2 centre, f32 halfSize);
    [[nodiscard]] bool IsForestCleared(std::span<const ForestCorridor> corridors, glm::vec2 point);
} // namespace OloEngine
