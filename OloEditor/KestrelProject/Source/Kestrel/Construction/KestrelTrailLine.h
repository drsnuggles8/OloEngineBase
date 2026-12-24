#pragma once

// The line a named trail follows on the ground (#2206).
//
// The player draws points. A smooth trail runs through all of them on one curve; a trail built
// before #2206 runs straight from point to point and stays that way, in old saves too. Which of the
// two is Record::TargetHeight of a trail-kind record, a field every record always had, so the save format
// did not change (D-6 refuses saves of another format until release).
//
// The curve is a centripetal Catmull-Rom spline with natural ends, cut into short straight pieces. It
// passes through every point, never loops between two of them and uses only additions,
// multiplications, divisions and square roots on f64, in a fixed order, so it is the same line on every
// platform. Everything that asks where a trail lies asks here: its land, its price, the trees it clears, the
// lifts and buildings beside it, its snow and its network profile.

#include "Kestrel/Construction/KestrelConstructionComponent.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Terrain/CorridorMask.h"

#include <glm/glm.hpp>

#include <span>

namespace Kestrel::Construction
{
    // Record::TargetHeight of a trail-kind record.
    inline constexpr f32 kStraightSections = 0.0f;
    inline constexpr f32 kSmoothSections = 1.0f;

    struct TrailLine
    {
        // Absolute metres on X/Z with the half width there.
        OloEngine::TArray<OloEngine::CorridorMask::Knot> Knots;
        // The knot of each drawn point. Section i runs from Points[i] to Points[i + 1].
        OloEngine::TArray<i32> Points;
    };

    [[nodiscard]] bool IsSmoothTrail(const Record& record);

    // `points` and `widthsCm` are the drawn points and the full width at each: two or more, distinct.
    [[nodiscard]] TrailLine TraceTrail(std::span<const glm::vec2> points, std::span<const u32> widthsCm, bool smooth);
    [[nodiscard]] TrailLine TraceTrail(const Record& trail);

    // A trail's footprint as the ground and the records beside it meet it: a corridor of the shape's
    // half width along the curve, or the shape itself when its sections are straight.
    [[nodiscard]] Footprint TracedShape(const Footprint& drawn, bool smooth);
    // The same for any record: Record::Shape unless it is a smooth trail.
    [[nodiscard]] Footprint TracedShape(const Record& record);
} // namespace Kestrel::Construction
