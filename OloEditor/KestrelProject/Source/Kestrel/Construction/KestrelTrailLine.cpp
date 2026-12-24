#include "OloEnginePCH.h"

#include "Kestrel/Construction/KestrelTrailLine.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace Kestrel::Construction
{
    using namespace OloEngine;

    namespace
    {
        // The pieces of the curve lie at most this far from it, in metres, up to the limit of pieces.
        constexpr f64 kTolerance = 0.15;
        constexpr f64 kMaxPieces = 16.0;
        // No piece is shorter than about this, or the steepness measured along it is centimetre noise.
        constexpr f64 kLeastPiece = 2.0;

        std::span<const glm::vec2> PointsOf(const Record& record)
        {
            return { record.Shape.Points.GetData(), static_cast<sizet>(record.Shape.Points.Num()) };
        }
    } // namespace

    bool IsSmoothTrail(const Record& record)
    {
        return record.Kind == Kind::Trail && record.TargetHeight > 0.5f;
    }

    TrailLine TraceTrail(std::span<const glm::vec2> points, std::span<const u32> widthsCm, bool smooth)
    {
        TrailLine line;
        const sizet count = std::min({ points.size(), widthsCm.size(), static_cast<sizet>(kMaxShapePoints) });
        if (count == 0)
            return line;
        const auto half = [&](sizet i)
        { return static_cast<f32>(widthsCm[i]) / 200.0f; };
        line.Knots.Add({ points[0], half(0) });
        line.Points.Add(0);
        // One point is what two drawn on top of each other leave.
        if (!smooth || count <= 2)
        {
            for (sizet i = 1; i < count; ++i)
            {
                line.Knots.Add({ points[i], half(i) });
                line.Points.Add(static_cast<i32>(i));
            }
            return line;
        }

        // Each section's parameter length is the square root of its chord. Its velocity at a point
        // between two sections then has the direction that halves the corner.
        std::array<glm::dvec2, kMaxShapePoints> chord{}, slope{};
        std::array<f64, kMaxShapePoints> step{};
        const sizet sections = count - 1;
        for (sizet i = 0; i < sections; ++i)
        {
            chord[i] = glm::dvec2(points[i + 1]) - glm::dvec2(points[i]);
            step[i] = std::sqrt(std::max(glm::length(chord[i]), 1.0e-6));
        }
        for (sizet i = 1; i < sections; ++i)
            slope[i] = (chord[i - 1] / step[i - 1] * step[i] + chord[i] / step[i] * step[i - 1]) / (step[i - 1] + step[i]);
        slope[0] = 1.5 * (chord[0] / step[0]) - 0.5 * slope[1];
        slope[sections] = 1.5 * (chord[sections - 1] / step[sections - 1]) - 0.5 * slope[sections - 1];

        for (sizet i = 0; i < sections; ++i)
        {
            const glm::dvec2 from(points[i]), to(points[i + 1]);
            const glm::dvec2 leave = slope[i] * step[i], arrive = slope[i + 1] * step[i];
            // The curve's largest second derivative bounds how far a piece can lie from it.
            const f64 bend = std::max(glm::length(6.0 * chord[i] - 4.0 * leave - 2.0 * arrive), glm::length(2.0 * leave + 4.0 * arrive - 6.0 * chord[i]));
            const f64 most = std::clamp(std::floor(glm::length(chord[i]) / kLeastPiece), 1.0, kMaxPieces);
            const auto pieces = static_cast<i32>(std::clamp(std::ceil(std::sqrt(bend / (8.0 * kTolerance))), 1.0, most));
            for (i32 k = 1; k < pieces; ++k)
            {
                const f64 u = static_cast<f64>(k) / static_cast<f64>(pieces), u2 = u * u, u3 = u2 * u;
                const glm::dvec2 at = from * (2.0 * u3 - 3.0 * u2 + 1.0) + leave * (u3 - 2.0 * u2 + u) + to * (3.0 * u2 - 2.0 * u3) + arrive * (u3 - u2);
                line.Knots.Add({ glm::vec2(at), static_cast<f32>(static_cast<f64>(half(i)) + (static_cast<f64>(half(i + 1)) - half(i)) * u) });
            }
            line.Knots.Add({ points[i + 1], half(i + 1) });
            line.Points.Add(line.Knots.Num() - 1);
        }
        return line;
    }

    TrailLine TraceTrail(const Record& trail)
    {
        const auto& widths = trail.Trail.WidthsCm;
        return TraceTrail(PointsOf(trail), { widths.GetData(), static_cast<sizet>(widths.Num()) }, IsSmoothTrail(trail));
    }

    Footprint TracedShape(const Footprint& drawn, bool smooth)
    {
        if (!smooth || drawn.Points.Num() < 3)
            return drawn;
        // The footprint has one width all along: only the curve matters here.
        std::array<u32, kMaxShapePoints> widths;
        widths.fill(1u);
        Footprint shape;
        shape.HalfWidth = drawn.HalfWidth;
        for (const auto& knot : TraceTrail({ drawn.Points.GetData(), static_cast<sizet>(drawn.Points.Num()) }, widths, true).Knots)
            shape.Points.Add(knot.Position);
        return shape;
    }

    Footprint TracedShape(const Record& record)
    {
        return TracedShape(record.Shape, IsSmoothTrail(record));
    }
} // namespace Kestrel::Construction
