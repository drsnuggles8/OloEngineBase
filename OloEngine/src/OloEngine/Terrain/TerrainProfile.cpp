#include "OloEnginePCH.h"

#include "OloEngine/Terrain/TerrainProfile.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace OloEngine::TerrainProfile
{
    namespace
    {
        // Two distances closer than this are one sample.
        constexpr f64 kSameSample = 1.0e-6;
    } // namespace

    std::optional<Profile> SampleLine(std::span<const glm::dvec2> points, f64 step, const HeightQuery& height, u32 maxSamples,
                                      std::span<const f64> extra)
    {
        if (points.size() < 2 || !std::isfinite(step) || step <= 0.0 || !height)
            return std::nullopt;
        maxSamples = std::min<u32>(maxSamples, static_cast<u32>(std::numeric_limits<i32>::max()));
        // The positions first, so an over-long line is refused before any height
        // is read: each segment's equal pieces, from its ends, then the extra ones.
        struct Place
        {
            f64 Distance;
            glm::dvec2 Position;
        };
        TArray<f64> starts;
        f64 total = 0.0;
        u64 count = 1;
        for (sizet i = 1; i < points.size(); ++i)
        {
            if (!std::isfinite(points[i].x) || !std::isfinite(points[i].y) || !std::isfinite(points[i - 1].x) ||
                !std::isfinite(points[i - 1].y))
                return std::nullopt;
            const f64 length = glm::length(points[i] - points[i - 1]);
            starts.Add(total);
            total += length;
            // A repeated vertex adds no sample.
            if (!(length > 0.0))
                continue;
            const f64 pieces = std::max(1.0, std::ceil(length / step));
            count += static_cast<u64>(std::min(pieces, static_cast<f64>(maxSamples) + 1.0));
            if (count > maxSamples)
                return std::nullopt;
        }
        TArray<Place> places;
        places.Reserve(static_cast<i32>(count));
        places.Add({ 0.0, points[0] });
        for (sizet i = 1; i < points.size(); ++i)
        {
            const glm::dvec2 from = points[i - 1];
            const glm::dvec2 to = points[i];
            const f64 length = glm::length(to - from);
            if (!(length > 0.0))
                continue;
            const auto pieces = static_cast<u32>(std::max(1.0, std::ceil(length / step)));
            for (u32 piece = 1; piece <= pieces; ++piece)
            {
                const f64 t = static_cast<f64>(piece) / static_cast<f64>(pieces);
                const f64 distance = starts[static_cast<i32>(i - 1)] + length * t;
                // Every vertex and regular sample is kept, however close to the last.
                // A piece too short to move the distance adds nothing; a vertex that
                // cannot move it cannot be told from the one before, so the line is
                // refused rather than its vertex dropped.
                if (distance <= places.Last().Distance)
                {
                    if (piece == pieces)
                        return std::nullopt;
                    continue;
                }
                places.Add({ distance, piece == pieces ? to : from + (to - from) * t });
            }
        }
        // The extra distances that fall on the line and are not already a sample
        // (the regular samples and the vertices are never given up for them),
        // counted against the limit only once kept.
        const auto isNew = [&](f64 distance)
        {
            const auto next = std::lower_bound(places.begin(), places.end(), distance, [](const Place& place, f64 value)
                                               { return place.Distance < value; });
            const bool nearNext = next != places.end() && next->Distance - distance < kSameSample;
            const bool nearPrevious = next != places.begin() && distance - (next - 1)->Distance < kSameSample;
            return !nearNext && !nearPrevious;
        };
        // Sorted, without the extras on a sample, and one for each kSameSample-wide
        // bucket of distance (its smallest): the result depends only on the set of
        // extras, never on their order or on when it runs. False when more are
        // left than the limit allows. Run whenever the gathered extras reach twice
        // the limit, so they never take more memory than that.
        TArray<f64> kept;
        const auto bucket = [](f64 distance)
        { return std::floor(distance / kSameSample); };
        const auto compact = [&]
        {
            std::sort(kept.begin(), kept.end());
            TArray<f64> distinct;
            for (const f64 distance : kept)
            {
                if (isNew(distance) && (distinct.IsEmpty() || bucket(distance) > bucket(distinct.Last())))
                    distinct.Add(distance);
            }
            kept = std::move(distinct);
            return static_cast<u64>(places.Num()) + static_cast<u64>(kept.Num()) <= maxSamples;
        };
        const u64 gather = 2 * static_cast<u64>(maxSamples) + 2;
        for (const f64 distance : extra)
        {
            if (!std::isfinite(distance) || distance <= 0.0 || distance >= total)
                continue;
            kept.Add(distance);
            if (static_cast<u64>(kept.Num()) >= gather && !compact())
                return std::nullopt;
        }
        if (!compact())
            return std::nullopt;
        TArray<Place> extras;
        extras.Reserve(kept.Num());
        for (const f64 distance : kept)
        {
            sizet segment = 1;
            while (segment + 1 < points.size() && distance > starts[static_cast<i32>(segment)])
                ++segment;
            const glm::dvec2 from = points[segment - 1];
            const glm::dvec2 to = points[segment];
            const f64 length = glm::length(to - from);
            const f64 t = length > 0.0 ? (distance - starts[static_cast<i32>(segment - 1)]) / length : 0.0;
            extras.Add({ distance, from + (to - from) * t });
        }
        if (!extras.IsEmpty())
        {
            places.Append(extras);
            std::sort(places.begin(), places.end(), [](const Place& a, const Place& b)
                      { return a.Distance < b.Distance; });
        }

        Profile profile;
        profile.Samples.Reserve(places.Num());
        for (const Place& place : places)
        {
            const auto ground = height(place.Position);
            if (!ground || !std::isfinite(*ground))
            {
                profile.MissingAt = place.Distance;
                return profile;
            }
            profile.Samples.Add({ place.Distance, place.Position, *ground });
        }
        return profile;
    }

    f64 HeightAt(std::span<const Sample> samples, f64 distance)
    {
        if (samples.empty())
            return 0.0;
        if (std::isnan(distance))
            return std::numeric_limits<f64>::quiet_NaN();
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
        // Weighted, not a difference: finite for any two finite heights.
        const f64 t = (distance - a.Distance) / run;
        return a.Height * (1.0 - t) + b.Height * t;
    }

    Steepest SteepestGradient(std::span<const Sample> samples, f64 baseline)
    {
        Steepest result;
        if (samples.size() < 2 || !(baseline > 0.0))
            return result;
        const auto grade = [](const Sample& a, const Sample& b)
        {
            const f64 run = b.Distance - a.Distance;
            if (!(run > 0.0))
                return 0.0;
            // Two finite heights far apart can differ by more than f64 holds:
            // then each is divided by the run first.
            const f64 rise = b.Height - a.Height;
            return std::isfinite(rise) ? std::abs(rise) / run : std::abs(b.Height / run - a.Height / run);
        };
        if (samples.back().Distance - samples.front().Distance < baseline)
        {
            result.Gradient = grade(samples.front(), samples.back());
            result.Distance = samples.front().Distance;
            return result;
        }
        f64 widestGap = 0.0;
        for (sizet i = 1; i < samples.size(); ++i)
            widestGap = std::max(widestGap, samples[i].Distance - samples[i - 1].Distance);
        const f64 window = 2.0 * baseline + widestGap;
        sizet first = 1;
        for (sizet i = 0; i < samples.size(); ++i)
        {
            first = std::max(first, i + 1);
            while (first < samples.size() && samples[first].Distance - samples[i].Distance < baseline)
                ++first;
            if (first >= samples.size())
                break;
            for (sizet j = first; j < samples.size() && samples[j].Distance - samples[i].Distance <= window; ++j)
            {
                if (const f64 value = grade(samples[i], samples[j]); value > result.Gradient)
                {
                    result.Gradient = value;
                    result.Distance = samples[i].Distance;
                }
            }
        }
        return result;
    }
} // namespace OloEngine::TerrainProfile
