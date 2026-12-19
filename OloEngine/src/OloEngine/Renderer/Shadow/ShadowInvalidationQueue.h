#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Renderer/Shadow/FoliageShadowInvalidation.h"
#include <glm/glm.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <span>

namespace OloEngine
{
    // Bound GPU upload/dispatch work without losing any changed footprint.
    // maxFootprints is positive; entries are stored as consecutive min/max pairs.
    //
    // The min's w lane carries the directional CLIP LEVELS the box invalidates
    // (#1580), bit L for level L, as an exactly representable float; 0 -- what
    // every caller that names no levels passes -- is every level, as before.
    // VSM_InvalidatePages.comp reads it; the local-light half ignores it. A
    // saturated queue merges into its last box and invalidates the union of
    // both boxes' levels (FoliageShadowInvalidation::MergeLevelMasks).
    inline void AppendBoundedShadowInvalidation(TArray64<glm::vec4>& queue,
                                                const glm::vec3& boundsMin, const glm::vec3& boundsMax,
                                                u32 maxFootprints, u32 clipLevelMask = FoliageShadowInvalidation::kEveryLevel)
    {
        clipLevelMask &= 0xFFFFu; // 16 clip levels; keeps the float lane exact
        if (static_cast<sizet>(queue.Num()) >= 2 * static_cast<sizet>(maxFootprints))
        {
            auto& lastMin = queue[queue.Num() - 2];
            auto& lastMax = queue[queue.Num() - 1];
            const u32 merged = FoliageShadowInvalidation::MergeLevelMasks(static_cast<u32>(lastMin.w), clipLevelMask);
            lastMin = glm::vec4(glm::min(glm::vec3(lastMin), boundsMin), static_cast<f32>(merged));
            lastMax = glm::vec4(glm::max(glm::vec3(lastMax), boundsMax), 0.0f);
            return;
        }
        queue.Emplace_GetRef(boundsMin, static_cast<f32>(clipLevelMask));
        queue.Emplace_GetRef(boundsMax, 0.0f);
    }

    // A caster's render-relative box, kept from one frame to the next. Valid is
    // false for a caster without bounds, which invalidates nothing.
    struct SkinnedShadowFootprint
    {
        glm::vec3 Min{ 0.0f };
        glm::vec3 Max{ 0.0f };
        bool Valid = false;
    };

    // Calls append(min, max) for every box a frame's skinned casters must
    // invalidate: each caster's current box, and each LAST-frame box as well.
    // A skinned caster changes its silhouette every frame, but the old one sits
    // in the pages it was drawn into: a caster that stopped casting (deleted,
    // CastShadows off, a crowd's ShadowCascadeMask set to 0) is absent from this
    // frame's list, and one that moved further than its own size left its old
    // silhouette outside its new box. The lists are paired by index, so a caster
    // removed from the middle pairs the later ones with their neighbours' old
    // boxes. Every old box is still covered: a pair that overlaps becomes one
    // union box, and a disjoint pair stays two boxes rather than one that spans
    // the gap between them. An old box bitwise identical to a current one is
    // already covered by it and is skipped, so a removal from the middle of a
    // still crowd does not emit each survivor's box twice and push the queue
    // into its merge-everything cap. sortedScratch is the caller's, reused
    // across frames so the lookup allocates nothing in the steady state.
    template<typename AppendFn>
    void ForEachSkinnedCasterInvalidation(std::span<const SkinnedShadowFootprint> previous,
                                          std::span<const SkinnedShadowFootprint> current,
                                          TArray64<SkinnedShadowFootprint>& sortedScratch, AppendFn&& append)
    {
        const auto overlap = [](const SkinnedShadowFootprint& a, const SkinnedShadowFootprint& b)
        {
            return glm::all(glm::lessThanEqual(a.Min, b.Max)) && glm::all(glm::lessThanEqual(b.Min, a.Max));
        };
        // Exact bit patterns, not float comparison: "identical" must mean the
        // very box the current caster is invalidating.
        const auto bitwiseLess = [](const SkinnedShadowFootprint& a, const SkinnedShadowFootprint& b)
        {
            const auto bits = [](const SkinnedShadowFootprint& f)
            {
                return std::array<u32, 6>{ std::bit_cast<u32>(f.Min.x), std::bit_cast<u32>(f.Min.y),
                                           std::bit_cast<u32>(f.Min.z), std::bit_cast<u32>(f.Max.x),
                                           std::bit_cast<u32>(f.Max.y), std::bit_cast<u32>(f.Max.z) };
            };
            return bits(a) < bits(b);
        };
        // Empty, not Reset: this TArray's Reset frees the allocation.
        sortedScratch.Empty(static_cast<i64>(current.size()));
        for (const SkinnedShadowFootprint& footprint : current)
        {
            if (footprint.Valid)
                sortedScratch.Add(footprint);
        }
        SkinnedShadowFootprint* const sortedBegin = sortedScratch.GetData();
        SkinnedShadowFootprint* const sortedEnd = sortedBegin + sortedScratch.Num();
        std::sort(sortedBegin, sortedEnd, bitwiseLess);
        const auto isCurrentBox = [&](const SkinnedShadowFootprint& footprint)
        { return std::binary_search(sortedBegin, sortedEnd, footprint, bitwiseLess); };

        const sizet count = std::max(previous.size(), current.size());
        for (sizet i = 0; i < count; ++i)
        {
            const bool hasCurrent = i < current.size() && current[i].Valid;
            const bool hasPrevious = i < previous.size() && previous[i].Valid;
            if (hasCurrent && hasPrevious && overlap(current[i], previous[i]))
            {
                append(glm::min(current[i].Min, previous[i].Min), glm::max(current[i].Max, previous[i].Max));
                continue;
            }
            if (hasCurrent)
                append(current[i].Min, current[i].Max);
            if (hasPrevious && !isCurrentBox(previous[i]))
                append(previous[i].Min, previous[i].Max);
        }
    }
} // namespace OloEngine
