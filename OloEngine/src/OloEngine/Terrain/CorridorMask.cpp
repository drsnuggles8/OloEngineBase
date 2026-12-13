#include "OloEnginePCH.h"

#include "OloEngine/Terrain/CorridorMask.h"

#include <glm/geometric.hpp>
#include <glm/matrix.hpp>
#include <glm/common.hpp>
#include <algorithm>
#include <cmath>
#include <limits>

namespace OloEngine::CorridorMask
{
    f64 DistanceToEdge(glm::dvec2 point, const Knot& from, const Knot& to)
    {
        const auto start = glm::dvec2(from.Position);
        const auto delta = glm::dvec2(to.Position) - start;
        const f64 squared = glm::dot(delta, delta);
        if (squared <= 0.0)
            return glm::length(point - start) - std::max(from.HalfWidth, to.HalfWidth);
        const f64 t = std::clamp(glm::dot(point - start, delta) / squared, 0.0, 1.0);
        return glm::length(point - start - t * delta) - std::lerp(static_cast<f64>(from.HalfWidth), static_cast<f64>(to.HalfWidth), t);
    }

    namespace
    {
        bool Finite(glm::vec2 v)
        {
            return std::isfinite(v.x) && std::isfinite(v.y);
        }

        struct Frame
        {
            glm::dmat2 Steps;
            glm::dmat2 Inverse;
            glm::dvec2 SamplesPerMetre;
        };

        void Paint(const Grid& grid, const Frame& frame, std::span<f32> field, const Knot& from, const Knot& to, f64 falloff)
        {
            const auto origin = glm::dvec2(grid.Origin);
            // Bound the stroke in grid coordinates but measure every distance
            // in the original metric. The inverse rows bound a world circle.
            const auto reach = frame.SamplesPerMetre * (std::max(from.HalfWidth, to.HalfWidth) + falloff);
            const auto a = frame.Inverse * (glm::dvec2(from.Position) - origin);
            const auto b = frame.Inverse * (glm::dvec2(to.Position) - origin);
            const auto low = glm::min(a, b) - reach;
            const auto high = glm::max(a, b) + reach;
            const auto bound = [](f64 v, u32 size)
            { return static_cast<u32>(std::clamp(v, 0.0, static_cast<f64>(size))); };
            const u32 firstX = bound(std::ceil(low.x), grid.Width);
            const u32 endX = bound(std::floor(high.x) + 1.0, grid.Width);
            const u32 endZ = bound(std::floor(high.y) + 1.0, grid.Depth);
            for (u32 z = bound(std::ceil(low.y), grid.Depth); z < endZ; ++z)
            {
                for (u32 x = firstX; x < endX; ++x)
                {
                    const f64 d = DistanceToEdge(origin + frame.Steps * glm::dvec2(x, z), from, to);
                    auto& weight = field[static_cast<sizet>(z) * grid.Width + x];
                    if (d <= 0.0)
                        weight = 1.0f;
                    else if (d < falloff)
                        weight = std::max(weight, static_cast<f32>(1.0 - d / falloff));
                }
            }
        }

        Knot Evaluate(std::span<const Knot> knots, sizet i, f64 t)
        {
            const auto a = glm::dvec2(knots[i > 0 ? i - 1 : i].Position);
            const auto b = glm::dvec2(knots[i].Position);
            const auto c = glm::dvec2(knots[i + 1].Position);
            const auto d = glm::dvec2(knots[std::min(i + 2, knots.size() - 1)].Position);
            const auto position = b + 0.5 * t * ((c - a) + t * ((2.0 * a - 5.0 * b + 4.0 * c - d) + t * (3.0 * (b - c) + d - a)));
            return { glm::vec2(position), static_cast<f32>(std::lerp(static_cast<f64>(knots[i].HalfWidth), static_cast<f64>(knots[i + 1].HalfWidth), t)) };
        }
    } // namespace

    bool Rasterize(const Grid& grid, std::span<f32> field, std::span<const Knot> knots, f32 falloff, u32 subdivisions)
    {
        if (!grid.Width || !grid.Depth || static_cast<u64>(grid.Width) * grid.Depth != field.size() ||
            !Finite(grid.Origin) || !Finite(grid.StepX) || !Finite(grid.StepZ) ||
            knots.size() < 2 || !std::isfinite(falloff) || falloff < 0.0f || !subdivisions || subdivisions > 1024)
            return false;
        for (const auto& knot : knots)
        {
            // Leave headroom for overshoot before narrowing spline samples.
            constexpr f32 limit = std::numeric_limits<f32>::max() / 4.0f;
            if (!Finite(knot.Position) || std::abs(knot.Position.x) > limit || std::abs(knot.Position.y) > limit ||
                !std::isfinite(knot.HalfWidth) || knot.HalfWidth <= 0.0f)
                return false;
        }
        const glm::dmat2 steps{ glm::dvec2(grid.StepX), glm::dvec2(grid.StepZ) };
        if (std::abs(glm::determinant(steps)) <= std::numeric_limits<f64>::min())
            return false;
        const auto inverse = glm::inverse(steps);
        const auto rows = glm::transpose(inverse);
        const Frame frame{ steps, inverse, { glm::length(rows[0]), glm::length(rows[1]) } };
        Knot previous = knots.front();
        for (sizet i = 0, count = knots.size() - 1; i < count; ++i)
        {
            for (u32 j = 1; j <= subdivisions; ++j)
            {
                const Knot next = j == subdivisions ? knots[i + 1] : Evaluate(knots, i, static_cast<f64>(j) / subdivisions);
                Paint(grid, frame, field, previous, next, falloff);
                previous = next;
            }
        }
        return true;
    }
} // namespace OloEngine::CorridorMask
