#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"

#include <glm/vec2.hpp>
#include <span>

namespace OloEngine
{
    // Chart-local [0, 1] coordinates with Y increasing downwards. Lines use
    // endpoints (a coincident pair marks an isolated point). Bars use the
    // top-left and bottom-right corners of a rectangle anchored at zero.
    struct UIChartQuad
    {
        glm::vec2 From;
        glm::vec2 To;
    };

    // Non-finite samples leave gaps at their original positions in time.
    // Rebuild on publication. A resize only changes the draw transform.
    void BuildUIChart(std::span<const f64> values, bool bars, TArray<UIChartQuad>& output);
} // namespace OloEngine
