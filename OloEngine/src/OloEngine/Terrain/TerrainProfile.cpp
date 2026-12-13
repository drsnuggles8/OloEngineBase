#include "OloEnginePCH.h"

#include "OloEngine/Terrain/TerrainProfile.h"

#include <algorithm>
#include <cmath>

namespace OloEngine::TerrainProfile
{
    std::optional<Profile> SampleLine(std::span<const glm::dvec2> points, f64 step, const HeightQuery& height, u32 maxSamples)
    {
        if (points.size() < 2 || !std::isfinite(step) || step <= 0.0 || !height)
            return std::nullopt;
        // Count first, so an over-long line is refused before any height is read.
        u64 total = 1;
        for (sizet i = 1; i < points.size(); ++i)
        {
            if (!std::isfinite(points[i].x) || !std::isfinite(points[i].y) || !std::isfinite(points[i - 1].x) ||
                !std::isfinite(points[i - 1].y))
                return std::nullopt;
            const f64 length = glm::length(points[i] - points[i - 1]);
            const f64 pieces = std::max(1.0, std::ceil(length / step));
            if (pieces > static_cast<f64>(maxSamples))
                return std::nullopt;
            total += static_cast<u64>(pieces);
            if (total > maxSamples)
                return std::nullopt;
        }

        Profile profile;
        profile.Samples.Reserve(static_cast<i32>(total));
        f64 travelled = 0.0;
        const auto add = [&](glm::dvec2 position, f64 distance)
        {
            const auto ground = height(position);
            if (!ground || !std::isfinite(*ground))
            {
                profile.MissingAt = distance;
                return false;
            }
            profile.Samples.Add({ distance, position, *ground });
            return true;
        };
        if (!add(points[0], 0.0))
            return profile;
        for (sizet i = 1; i < points.size(); ++i)
        {
            const glm::dvec2 from = points[i - 1];
            const glm::dvec2 to = points[i];
            const f64 length = glm::length(to - from);
            const auto pieces = static_cast<u32>(std::max(1.0, std::ceil(length / step)));
            for (u32 piece = 1; piece <= pieces; ++piece)
            {
                // Each position from the segment's ends, the last one exactly `to`.
                const f64 t = static_cast<f64>(piece) / static_cast<f64>(pieces);
                const glm::dvec2 position = piece == pieces ? to : from + (to - from) * t;
                if (!add(position, travelled + length * t))
                    return profile;
            }
            travelled += length;
        }
        return profile;
    }

    f64 HeightAt(std::span<const Sample> samples, f64 distance)
    {
        if (samples.empty())
            return 0.0;
        if (distance <= samples.front().Distance)
            return samples.front().Height;
        if (distance >= samples.back().Distance)
            return samples.back().Height;
        const auto after = std::upper_bound(samples.begin(), samples.end(), distance, [](f64 value, const Sample& sample)
                                            { return value < sample.Distance; });
        const Sample& b = *after;
        const Sample& a = *(after - 1);
        const f64 run = b.Distance - a.Distance;
        if (run <= 0.0)
            return b.Height;
        return a.Height + (b.Height - a.Height) * ((distance - a.Distance) / run);
    }

    Steepest SteepestGradient(std::span<const Sample> samples, f64 baseline)
    {
        Steepest result;
        if (samples.size() < 2 || !(baseline > 0.0))
            return result;
        const auto grade = [](const Sample& a, const Sample& b)
        {
            const f64 run = b.Distance - a.Distance;
            return run > 0.0 ? std::abs(b.Height - a.Height) / run : 0.0;
        };
        if (samples.back().Distance - samples.front().Distance < baseline)
        {
            result.Gradient = grade(samples.front(), samples.back());
            result.Distance = samples.front().Distance;
            return result;
        }
        sizet j = 1;
        for (sizet i = 0; i < samples.size(); ++i)
        {
            j = std::max(j, i + 1);
            while (j < samples.size() && samples[j].Distance - samples[i].Distance < baseline)
                ++j;
            if (j >= samples.size())
                break;
            if (const f64 value = grade(samples[i], samples[j]); value > result.Gradient)
            {
                result.Gradient = value;
                result.Distance = samples[i].Distance;
            }
        }
        return result;
    }
} // namespace OloEngine::TerrainProfile
