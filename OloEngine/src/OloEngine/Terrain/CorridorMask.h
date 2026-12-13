#pragma once

#include "OloEngine/Core/Base.h"

#include <glm/vec2.hpp>
#include <span>

namespace OloEngine::CorridorMask
{
    struct Knot
    {
        glm::vec2 Position{};
        f32 HalfWidth = 0.0f;
    };

    // Sample locations, not texel edges. Adjacent tiles share the last/first sample.
    struct Grid
    {
        glm::vec2 Origin{};
        glm::vec2 StepX{ 1, 0 };
        glm::vec2 StepZ{ 0, 1 };
        u32 Width = 0;
        u32 Depth = 0;

        Grid(glm::vec2 origin, glm::vec2 spacing, u32 width, u32 depth)
            : Grid(origin, { spacing.x, 0 }, { 0, spacing.y }, width, depth) {}

        // World-space step vectors preserve rotation, reflection and shear.
        Grid(glm::vec2 origin, glm::vec2 stepX, glm::vec2 stepZ, u32 width, u32 depth)
            : Origin(origin), StepX(stepX), StepZ(stepZ), Width(width), Depth(depth) {}
    };

    // A linear spline by default. With subdivisions > 1, each pair of knots
    // bounds a Catmull-Rom span. Width interpolates linearly in either case.
    // Max-composite onto a row-major [0,1] field. Invalid input leaves it alone.
    [[nodiscard]] bool Rasterize(const Grid& grid, std::span<f32> field, std::span<const Knot> knots,
                                 f32 falloff = 0.0f, u32 subdivisions = 1);
    // Same round caps and width interpolation for continuous queries, including
    // foliage roots between grid points. Inputs must be finite and widths positive.
    [[nodiscard]] f64 DistanceToEdge(glm::dvec2 point, const Knot& from, const Knot& to);
} // namespace OloEngine::CorridorMask
