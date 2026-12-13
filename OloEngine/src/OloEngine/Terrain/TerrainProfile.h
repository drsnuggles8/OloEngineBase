#pragma once

// The ground's profile along a line on the map: heights sampled at a fixed
// spacing, with the distance along the line, for anything laid across terrain
// (a ski lift's rope, a power line, a road's grade, a pipeline). The caller
// supplies the height query, so the sampler reads whatever is authoritative for
// it (a CPU height field, a graded overlay, a synthetic function in a test) and
// never a render LOD or a streamed tile.
//
// All positions and distances are f64 in the caller's horizontal X/Z plane; the
// sample positions are computed from the segment ends, not accumulated, so the
// same inputs give the same samples on every platform.

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"

#include <glm/glm.hpp>

#include <functional>
#include <optional>
#include <span>

namespace OloEngine::TerrainProfile
{
    struct Sample
    {
        // Horizontal distance along the line from its first point.
        f64 Distance = 0.0;
        glm::dvec2 Position{ 0.0 };
        f64 Height = 0.0;
    };

    // The ground's height at a horizontal point, or empty where there is no
    // ground to read (off the map, an unreadable cell).
    using HeightQuery = std::function<std::optional<f64>(glm::dvec2)>;

    struct Profile
    {
        TArray<Sample> Samples;
        // Set when the query had no height for a sample: the distance of the first
        // such sample. Samples then holds the ones before it.
        std::optional<f64> MissingAt;

        [[nodiscard]] bool IsComplete() const
        {
            return !MissingAt.has_value();
        }
    };

    // Samples the ground along a polyline of two or more points. Every point is a
    // sample, however close to the one before (a repeated point adds none), and
    // each segment between two is split into equal pieces no longer than `step`
    // (> 0). `extra` adds samples at those distances along the line (a height
    // field's cell crossings, say); ones outside the line or within a micrometre
    // of a point or piece are ignored, and of the rest one is kept in each
    // micrometre-wide band of distance (its smallest), whatever their order.
    // Empty when the input is invalid (fewer than two points, a non-finite
    // coordinate, a step that is not positive), when a point's distance along the
    // line cannot be told from the one before, or when the line would need more
    // than `maxSamples` samples (at most what a TArray holds).
    [[nodiscard]] std::optional<Profile> SampleLine(std::span<const glm::dvec2> points, f64 step, const HeightQuery& height,
                                                    u32 maxSamples = 1u << 20, std::span<const f64> extra = {});

    // The ground's height at a distance along a sampled profile, linear between
    // samples and clamped to its ends. Zero for an empty profile, NaN for a NaN
    // distance.
    [[nodiscard]] f64 HeightAt(std::span<const Sample> samples, f64 distance);

    // The steepest gradient (rise over run, absolute) between any two samples at
    // least `baseline` apart (> 0): over a baseline, so one noisy cell is not a
    // cliff. A pair at least 2 × baseline plus the widest gap between samples
    // apart has a sample splitting it into two qualifying halves, and is never
    // steeper than both, so only nearer pairs are measured. A profile shorter
    // than the baseline is measured end to end.
    struct Steepest
    {
        f64 Gradient = 0.0;
        // Where along the line: the distance of the stretch's first sample.
        f64 Distance = 0.0;
    };
    [[nodiscard]] Steepest SteepestGradient(std::span<const Sample> samples, f64 baseline);
} // namespace OloEngine::TerrainProfile
