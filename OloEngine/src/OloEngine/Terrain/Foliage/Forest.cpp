#include "OloEnginePCH.h"
#include "Forest.h"

#include "OloEngine/Math/Math.h"
#include "OloEngine/Terrain/Foliage/FoliagePlacement.h"

#include <algorithm>
#include <cmath>

namespace OloEngine
{
    bool ForestMask::IsValid() const
    {
        if (!std::isfinite(PatchMetres) || PatchMetres < 0.0f || (PatchMetres > 0.0f && PatchMetres < 1.0f) ||
            !std::isfinite(CasterDistance) || CasterDistance < 0.0f || Openings.Num() > 128)
        {
            return false;
        }
        for (const auto& disk : Openings)
        {
            if (!Math::IsFinite(disk) || !(disk.z > 0.0f))
                return false;
        }
        return true;
    }

    f32 ForestMask::Weight(glm::vec2 point) const
    {
        f32 weight = 1.0f;
        if (PatchMetres > 0.0f)
        {
            const f32 noise = FoliagePlacement::ClumpField(point.x, point.y, PatchMetres, Seed);
            weight = glm::smoothstep(0.26f, 0.54f, noise);
        }
        for (const auto& brush : Openings)
        {
            const f32 distance = glm::distance(point, glm::vec2(brush));
            weight *= glm::smoothstep(brush.z * 0.8f, brush.z, distance);
        }
        return weight;
    }

    bool ForestMask::operator==(const ForestMask& other) const
    {
        if (Seed != other.Seed ||
            !Math::BitwiseEqual(PatchMetres, other.PatchMetres) ||
            !Math::BitwiseEqual(CasterDistance, other.CasterDistance) ||
            Openings.Num() != other.Openings.Num())
        {
            return false;
        }
        for (i32 i = 0, count = Openings.Num(); i < count; ++i)
        {
            if (!Math::BitwiseEqual(Openings[i], other.Openings[i]))
                return false;
        }
        return true;
    }

    bool ForestCorridor::IsValid() const
    {
        return std::isfinite(From.x) && std::isfinite(From.y) && std::isfinite(To.x) && std::isfinite(To.y) &&
               std::isfinite(Width) && Width > 0.0f;
    }

    bool ForestCorridor::Contains(glm::vec2 point) const
    {
        // Double intermediates keep the projection finite for all finite float
        // endpoints. A segment of zero length paints a round end cap.
        const glm::dvec2 axis = glm::dvec2(To) - glm::dvec2(From);
        const glm::dvec2 delta = glm::dvec2(point) - glm::dvec2(From);
        const f64 length2 = glm::dot(axis, axis);
        const f64 t = length2 > 0.0 ? std::clamp(glm::dot(delta, axis) / length2, 0.0, 1.0) : 0.0;
        const auto offset = delta - t * axis;
        return glm::dot(offset, offset) <= 0.25 * Width * Width;
    }

    bool MayReach(const ForestCorridor& corridor, glm::vec2 centre, f32 halfSize)
    {
        const f64 reach = 0.5 * corridor.Width + halfSize;
        const glm::dvec2 lo = glm::dvec2(glm::min(corridor.From, corridor.To)) - reach;
        const glm::dvec2 hi = glm::dvec2(glm::max(corridor.From, corridor.To)) + reach;
        return centre.x >= lo.x && centre.x <= hi.x && centre.y >= lo.y && centre.y <= hi.y;
    }

    bool IsForestCleared(std::span<const ForestCorridor> corridors, glm::vec2 point)
    {
        return std::ranges::any_of(corridors, [point](const auto& segment)
                                   { return segment.Contains(point); });
    }
} // namespace OloEngine
