#pragma once

// Footprint geometry for construction records (#1990): validation, exact
// overlap and containment for convex polygons and polyline corridors, in the
// horizontal X/Z plane. Every test is strict: shapes that only touch do not
// overlap, and a point on a polygon's edge or exactly a half width from a
// corridor's centre line is outside it. All arithmetic is f64 on f32 inputs, in
// a fixed order, so the answers are the same on every platform.

#include "Kestrel/Construction/KestrelConstructionComponent.h"

#include <glm/glm.hpp>

#include <string_view>

namespace Kestrel::Construction::Shape
{
    // The widest corridor half width a record may have, in metres.
    inline constexpr f32 kMaxHalfWidth = 100.0f;

    // Test the stored metre coordinates, including their f32 rounding.
    [[nodiscard]] bool TooClose(glm::vec2 a, glm::vec2 b);

    // Validates a footprint and puts a polygon into counter-clockwise order.
    // Empty when valid, otherwise the refusal reason.
    [[nodiscard]] std::string_view Normalize(Footprint& footprint);

    // The axis-aligned rectangle of `size` around `center`, counter-clockwise.
    [[nodiscard]] Footprint Rectangle(glm::vec2 center, glm::vec2 size);

    // Whether the interiors of two valid footprints intersect.
    [[nodiscard]] bool Overlaps(const Footprint& a, const Footprint& b);

    // Whether `point` lies strictly inside a valid footprint.
    [[nodiscard]] bool Contains(const Footprint& footprint, glm::vec2 point);

    // A corridor's centre-line length in metres; zero for a polygon.
    [[nodiscard]] f64 Length(const Footprint& footprint);

    // The footprint's axis-aligned bounds, corridors widened by their half width.
    void Bounds(const Footprint& footprint, glm::vec2& low, glm::vec2& high);
} // namespace Kestrel::Construction::Shape
