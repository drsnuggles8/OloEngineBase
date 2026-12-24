#include "OloEnginePCH.h"

#include "Kestrel/Construction/KestrelConstructionShape.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace Kestrel::Construction::Shape
{
    using namespace OloEngine;

    namespace
    {
        // Two corridor points closer than this are one point.
        constexpr f64 kMinimumSegment = 0.01;

        glm::dvec2 At(const Footprint& footprint, i32 index)
        {
            return glm::dvec2(footprint.Points[index]);
        }

        f64 Cross(glm::dvec2 a, glm::dvec2 b)
        {
            return a.x * b.y - a.y * b.x;
        }

        // Twice the signed area of the triangle (a, b, c): positive when c lies to
        // the left of a -> b.
        f64 Orient(glm::dvec2 a, glm::dvec2 b, glm::dvec2 c)
        {
            return Cross(b - a, c - a);
        }

        f64 PointSegmentDistance(glm::dvec2 p, glm::dvec2 a, glm::dvec2 b)
        {
            const glm::dvec2 ab = b - a;
            const f64 lengthSquared = glm::dot(ab, ab);
            f64 t = lengthSquared > 0.0 ? glm::dot(p - a, ab) / lengthSquared : 0.0;
            t = std::clamp(t, 0.0, 1.0);
            return glm::length(p - (a + t * ab));
        }

        bool OnSegment(glm::dvec2 p, glm::dvec2 a, glm::dvec2 b)
        {
            return std::min(a.x, b.x) <= p.x && p.x <= std::max(a.x, b.x) && std::min(a.y, b.y) <= p.y && p.y <= std::max(a.y, b.y);
        }

        // -1, 0 or 1: which side of a -> b the point c lies on.
        i32 Side(glm::dvec2 a, glm::dvec2 b, glm::dvec2 c)
        {
            const f64 orientation = Orient(a, b, c);
            return static_cast<i32>(orientation > 0.0) - static_cast<i32>(orientation < 0.0);
        }

        // Closed segments, touching included.
        bool SegmentsMeet(glm::dvec2 a, glm::dvec2 b, glm::dvec2 c, glm::dvec2 d)
        {
            const i32 s1 = Side(a, b, c);
            const i32 s2 = Side(a, b, d);
            const i32 s3 = Side(c, d, a);
            const i32 s4 = Side(c, d, b);
            if (s1 * s2 < 0 && s3 * s4 < 0)
                return true;
            return (s1 == 0 && OnSegment(c, a, b)) || (s2 == 0 && OnSegment(d, a, b)) || (s3 == 0 && OnSegment(a, c, d)) ||
                   (s4 == 0 && OnSegment(b, c, d));
        }

        f64 SegmentDistance(glm::dvec2 a, glm::dvec2 b, glm::dvec2 c, glm::dvec2 d)
        {
            if (SegmentsMeet(a, b, c, d))
                return 0.0;
            return std::min({ PointSegmentDistance(a, c, d), PointSegmentDistance(b, c, d), PointSegmentDistance(c, a, b),
                              PointSegmentDistance(d, a, b) });
        }

        bool PolygonContains(const Footprint& polygon, glm::dvec2 point)
        {
            const i32 count = polygon.Points.Num();
            for (i32 i = 0; i < count; ++i)
            {
                if (Orient(At(polygon, i), At(polygon, (i + 1) % count), point) <= 0.0)
                    return false;
            }
            return true;
        }

        // Whether some edge normal of `a` separates the two polygons (touching
        // counts as separated).
        bool SeparatedByEdgesOf(const Footprint& a, const Footprint& b)
        {
            const i32 count = a.Points.Num();
            for (i32 i = 0; i < count; ++i)
            {
                const glm::dvec2 from = At(a, i);
                const glm::dvec2 to = At(a, (i + 1) % count);
                // `a` lies to the left of each of its edges; `b` is separated when
                // all of it lies on or right of the edge's line.
                bool allOutside = true;
                for (i32 j = 0; j < b.Points.Num() && allOutside; ++j)
                    allOutside = Orient(from, to, At(b, j)) <= 0.0;
                if (allOutside)
                    return true;
            }
            return false;
        }

        // The distance from a corridor segment to a convex polygon: zero when it
        // reaches the polygon's interior or boundary.
        f64 SegmentPolygonDistance(glm::dvec2 a, glm::dvec2 b, const Footprint& polygon)
        {
            if (PolygonContains(polygon, a) || PolygonContains(polygon, b))
                return 0.0;
            f64 nearest = std::numeric_limits<f64>::max();
            const i32 count = polygon.Points.Num();
            for (i32 i = 0; i < count; ++i)
                nearest = std::min(nearest, SegmentDistance(a, b, At(polygon, i), At(polygon, (i + 1) % count)));
            return nearest;
        }

        bool CorridorPolygonOverlap(const Footprint& corridor, const Footprint& polygon)
        {
            // Every cell under a trail is asked about every piece of its curve: the pieces whose
            // rectangle does not reach the polygon's are out without measuring.
            glm::dvec2 low(std::numeric_limits<f64>::max()), high(std::numeric_limits<f64>::lowest());
            for (const glm::vec2 point : polygon.Points)
            {
                low = glm::min(low, glm::dvec2(point));
                high = glm::max(high, glm::dvec2(point));
            }
            low -= static_cast<f64>(corridor.HalfWidth);
            high += static_cast<f64>(corridor.HalfWidth);
            for (i32 i = 0; i + 1 < corridor.Points.Num(); ++i)
            {
                const glm::dvec2 a = At(corridor, i), b = At(corridor, i + 1);
                if (std::max(a.x, b.x) < low.x || std::max(a.y, b.y) < low.y || std::min(a.x, b.x) > high.x || std::min(a.y, b.y) > high.y)
                    continue;
                if (SegmentPolygonDistance(At(corridor, i), At(corridor, i + 1), polygon) < static_cast<f64>(corridor.HalfWidth))
                    return true;
            }
            return false;
        }

        bool CorridorsOverlap(const Footprint& a, const Footprint& b)
        {
            const f64 reach = static_cast<f64>(a.HalfWidth) + static_cast<f64>(b.HalfWidth);
            for (i32 i = 0; i + 1 < a.Points.Num(); ++i)
            {
                for (i32 j = 0; j + 1 < b.Points.Num(); ++j)
                {
                    if (SegmentDistance(At(a, i), At(a, i + 1), At(b, j), At(b, j + 1)) < reach)
                        return true;
                }
            }
            return false;
        }
    } // namespace

    bool TooClose(glm::vec2 a, glm::vec2 b)
    {
        return glm::length(glm::dvec2(a) - glm::dvec2(b)) < kMinimumSegment;
    }

    std::string_view Normalize(Footprint& footprint)
    {
        const i32 count = footprint.Points.Num();
        if (count < 1 || count > static_cast<i32>(kMaxShapePoints) || !std::isfinite(footprint.HalfWidth))
            return "The footprint needs between one and sixteen points.";
        for (const glm::vec2 point : footprint.Points)
        {
            if (!std::isfinite(point.x) || !std::isfinite(point.y))
                return "The footprint's points are invalid.";
        }
        if (footprint.HalfWidth < 0.0f || footprint.HalfWidth > kMaxHalfWidth)
            return "The corridor width is outside its supported range.";
        if (footprint.IsCorridor())
        {
            if (count < 2)
                return "A corridor needs at least two points.";
            for (i32 i = 1; i < count; ++i)
            {
                if (TooClose(footprint.Points[i], footprint.Points[i - 1]))
                    return "A corridor's consecutive points must be distinct.";
            }
            return {};
        }
        if (count < 3)
            return "An area footprint needs at least three points.";
        // Strictly convex: every other point lies strictly to one side of every
        // edge. A clockwise polygon is reversed; a self-crossing one fails.
        const auto allOnSide = [&](f64 sign)
        {
            for (i32 i = 0; i < count; ++i)
            {
                const glm::dvec2 from = At(footprint, i);
                const glm::dvec2 to = At(footprint, (i + 1) % count);
                for (i32 j = 0; j < count; ++j)
                {
                    if (j != i && j != (i + 1) % count && sign * Orient(from, to, At(footprint, j)) <= 0.0)
                        return false;
                }
            }
            return true;
        };
        if (allOnSide(1.0))
            return {};
        if (allOnSide(-1.0))
        {
            std::reverse(footprint.Points.begin(), footprint.Points.end());
            return {};
        }
        return "An area footprint must be a convex polygon.";
    }

    Footprint Rectangle(glm::vec2 center, glm::vec2 size)
    {
        const glm::vec2 half = size * 0.5f;
        Footprint footprint;
        footprint.Points.Add(center + glm::vec2(-half.x, -half.y));
        footprint.Points.Add(center + glm::vec2(half.x, -half.y));
        footprint.Points.Add(center + glm::vec2(half.x, half.y));
        footprint.Points.Add(center + glm::vec2(-half.x, half.y));
        return footprint;
    }

    bool Overlaps(const Footprint& a, const Footprint& b)
    {
        if (a.IsCorridor() && b.IsCorridor())
            return CorridorsOverlap(a, b);
        if (a.IsCorridor())
            return CorridorPolygonOverlap(a, b);
        if (b.IsCorridor())
            return CorridorPolygonOverlap(b, a);
        return !SeparatedByEdgesOf(a, b) && !SeparatedByEdgesOf(b, a);
    }

    bool Contains(const Footprint& footprint, glm::vec2 point)
    {
        const glm::dvec2 p(point);
        if (!footprint.IsCorridor())
            return PolygonContains(footprint, p);
        for (i32 i = 0; i + 1 < footprint.Points.Num(); ++i)
        {
            if (PointSegmentDistance(p, At(footprint, i), At(footprint, i + 1)) < static_cast<f64>(footprint.HalfWidth))
                return true;
        }
        return false;
    }

    f64 Length(const Footprint& footprint)
    {
        if (!footprint.IsCorridor())
            return 0.0;
        f64 length = 0.0;
        for (i32 i = 1; i < footprint.Points.Num(); ++i)
            length += glm::length(At(footprint, i) - At(footprint, i - 1));
        return length;
    }

    void Bounds(const Footprint& footprint, glm::vec2& low, glm::vec2& high)
    {
        low = glm::vec2(std::numeric_limits<f32>::max());
        high = glm::vec2(std::numeric_limits<f32>::lowest());
        for (const glm::vec2 point : footprint.Points)
        {
            low = glm::min(low, point);
            high = glm::max(high, point);
        }
        low -= glm::vec2(footprint.HalfWidth);
        high += glm::vec2(footprint.HalfWidth);
    }
} // namespace Kestrel::Construction::Shape
