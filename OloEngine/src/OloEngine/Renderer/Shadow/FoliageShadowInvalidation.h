#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Renderer/BoundingVolume.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <span>

// =============================================================================
// Which virtual-shadow-map clip levels foliage invalidates, and where (#1580).
//
// Foliage moves every frame (wind, interaction), and until #1580 its whole
// footprint was submitted to the VSM as deforming every frame, so every page it
// touched in all sixteen clip levels was redrawn every frame and the page cache
// never applied to it: 19-103 ms of VSM foliage casters at 1080p against 4-10 ms
// with cascades.
//
// THE ERROR BOUND, from declared numbers only. A plant's vertices never move
// further from their rest position than its layer DECLARES: the wind bound
// FoliageWindMaximumDisplacement (the same pad the cull's instance bounds
// carry), plus, inside an interaction influence's cylinder only,
// FoliageInteractionMaximumDisplacement (the shader clamps the summed push to
// it; with no active influence the contribution is exactly zero). So:
//
//   * A clip level whose texel is FINER than the layer's declared displacement
//     can resolve the motion: the footprint is invalidated in it every frame
//     (LevelsFinerThan with the wind bound; around each influence, with wind
//     plus interaction).
//   * A level whose texel is at least that displacement keeps its cached
//     foliage pages. Its depth texels can lag the live plants by at most the
//     peak-to-peak motion, 2 x displacement <= 2 texels of that level, and a
//     coarse level is only sampled by receivers more than ~1024 texels'
//     worth of distance away (VirtualShadowMap::SelectClipLevel puts a
//     receiver at distance d on the level whose texel is d/1024..d/2048), or
//     as the one-frame fallback for a page not yet drawn.
//   * Coarse levels are still refreshed, one level every
//     kCoarseRefreshPeriodFrames frames in rotation (CoarseRefreshLevel), so
//     what the displacement bound does not describe -- a density-LOD fade, a
//     card/mesh hand-over, a card turning toward a moved eye -- cannot stay
//     stale for longer than one rotation.
//   * When the main eye moves, the levels a receiver within the layer's reach
//     selects (and the next coarser one, the marker's fallback) are
//     invalidated too: those camera-dependent changes happen within the
//     layer's view distance, so that is where they can be seen.
//
// Everything that changes the foliage's silhouette WITHOUT motion -- a
// regeneration, an edited layer, a moved terrain, foliage arriving or leaving
// -- still invalidates every level, through ShadowFamilyCache's revision and
// bounds comparison, exactly as before.
// =============================================================================

namespace OloEngine::FoliageShadowInvalidation
{
    // Which policy ShadowRenderPass applies. Policy is what ships; the other
    // two exist for the A/B that proves it (FoliageVsmCacheVisualEvidenceTest):
    // EveryFrame is the pre-#1580 behaviour (the whole footprint, every level,
    // every frame), Never invalidates nothing for motion (the negative control).
    enum class Mode : u8
    {
        Policy,
        EveryFrame,
        Never,
    };

    namespace Detail
    {
        inline std::atomic<Mode>& ModeStorage()
        {
            static std::atomic<Mode> s_Mode{ Mode::Policy };
            return s_Mode;
        }
    } // namespace Detail

    inline void SetMode(Mode mode)
    {
        Detail::ModeStorage().store(mode, std::memory_order_relaxed);
    }

    [[nodiscard]] inline Mode GetMode()
    {
        return Detail::ModeStorage().load(std::memory_order_relaxed);
    }

    // The level lane of a VirtualShadowMap invalidation: 0 is "every level",
    // which is what every pre-#1580 caller means and gets.
    inline constexpr u32 kEveryLevel = 0u;

    // One coarse level every this many frames. Four: with the committed
    // scenes' wind bounds (0.1-0.84 m) the coarse set is levels 7-15 at most,
    // nine levels, so the slowest level is refreshed every 36 frames (0.6 s at
    // 60 Hz) -- the default FoliageInteraction recovery time, the timescale on
    // which the foliage's own state visibly changes -- while the amortised
    // cost is a quarter of one level's redraw per frame. A shorter period
    // spends a whole level's redraw per frame to refresh shadows only distant
    // receivers sample; a longer one lets a moved eye's LOD hand-over sit in
    // the coarse levels for over a second.
    inline constexpr u32 kCoarseRefreshPeriodFrames = 4u;

    // Bit L set when level L's texel is strictly finer than `displacement`.
    // A non-finite or non-positive displacement resolves in no level.
    [[nodiscard]] inline u32 LevelsFinerThan(std::span<const f32> texelWorldSizes, f32 displacement)
    {
        u32 mask = 0u;
        if (!(displacement > 0.0f) || !std::isfinite(displacement))
            return 0u;
        const auto count = std::min<sizet>(texelWorldSizes.size(), 32u);
        for (sizet level = 0; level < count; ++level)
        {
            if (texelWorldSizes[level] < displacement)
                mask |= 1u << level;
        }
        return mask;
    }

    // How far `transform`'s linear part can stretch a vector (its spectral
    // norm, padded by 1e-4 for rounding), for turning a terrain-local
    // displacement into a world one. 1 for a rigid transform, however it is
    // rotated. The longest column is no bound: a parent scaled (2, 1, 1) over
    // a 45-degree yaw has columns of sqrt(2.5) but stretches a vector by 2.
    // The largest eigenvalue of A^T A, in closed form (symmetric 3x3).
    [[nodiscard]] inline f32 StretchBound(const glm::mat4& transform)
    {
        const glm::mat3 linear(transform);
        const glm::mat3 m = glm::transpose(linear) * linear;
        const f32 offDiagonal = m[0][1] * m[0][1] + m[0][2] * m[0][2] + m[1][2] * m[1][2];
        const f32 mean = (m[0][0] + m[1][1] + m[2][2]) / 3.0f;
        f32 largest = std::max({ m[0][0], m[1][1], m[2][2] });
        if (offDiagonal > 0.0f)
        {
            const f32 spread = (m[0][0] - mean) * (m[0][0] - mean) + (m[1][1] - mean) * (m[1][1] - mean) +
                               (m[2][2] - mean) * (m[2][2] - mean) + 2.0f * offDiagonal;
            const f32 p = std::sqrt(spread / 6.0f);
            const glm::mat3 shifted = (m - mean * glm::mat3(1.0f)) / p;
            const f32 r = std::clamp(glm::determinant(shifted) * 0.5f, -1.0f, 1.0f);
            largest = std::max(largest, mean + 2.0f * p * std::cos(std::acos(r) / 3.0f));
        }
        return std::sqrt(std::max(largest, 0.0f)) * 1.0001f;
    }

    // Bits 0..level (inclusive), clamped to `levelCount` levels.
    [[nodiscard]] inline u32 LevelsUpTo(i32 level, u32 levelCount)
    {
        if (level < 0 || levelCount == 0u)
            return 0u;
        const u32 last = std::min<u32>(static_cast<u32>(level), std::min<u32>(levelCount, 32u) - 1u);
        return last >= 31u ? ~0u : ((1u << (last + 1u)) - 1u);
    }

    // The ONE coarse level the rotation refreshes on `frame`, as a bit, or 0
    // on the frames between refreshes and when there is no coarse level.
    [[nodiscard]] inline u32 CoarseRefreshLevel(u32 coarseMask, u64 frame,
                                                u32 periodFrames = kCoarseRefreshPeriodFrames)
    {
        if (coarseMask == 0u || periodFrames == 0u || frame % periodFrames != 0u)
            return 0u;
        u32 pick = static_cast<u32>((frame / periodFrames) % static_cast<u64>(std::popcount(coarseMask)));
        for (u32 bits = coarseMask; bits != 0u; bits &= bits - 1u)
        {
            if (pick-- == 0u)
                return bits & (~bits + 1u);
        }
        return 0u;
    }

    // The world box an interaction influence can bend plants inside: every
    // root the shader's cylinder test admits (FoliageInteraction.glsl: within
    // `radius` in XZ, from 1.25 radius below the centre to height + 0.25
    // radius above it, at the current OR previous centre, because the
    // velocity pass evaluates both), grown by `plantReach`, the farthest any
    // point of a plant's padded bound gets from its root.
    [[nodiscard]] inline BoundingBox InfluenceBounds(const glm::vec3& center, const glm::vec3& previousCenter,
                                                     f32 radius, f32 height, f32 plantReach)
    {
        const glm::vec3 lo = glm::min(center, previousCenter);
        const glm::vec3 hi = glm::max(center, previousCenter);
        const f32 r = std::max(radius, 0.0f);
        const f32 reach = std::max(plantReach, 0.0f);
        return BoundingBox(glm::vec3(lo.x - r - reach, lo.y - 1.25f * r - reach, lo.z - r - reach),
                           glm::vec3(hi.x + r + reach, hi.y + std::max(height, 0.0f) + 0.25f * r + reach,
                                     hi.z + r + reach));
    }

    // THE CARD CUT-OVER (#1580, the second half of the decision). The levels a
    // moving plant must redraw every frame are the fine ones -- every level
    // whose texel is finer than its wind bound -- and in them foliage casts its
    // authored mesh (a meadow tuft is ~1,250 triangles) into every dirty page.
    // Past a level it casts through its card instead: one quad per plant, the
    // quad the beauty pass draws past the mesh distance, facing the main view,
    // a third of a mesh's cost per level on the traversal scene.
    //
    // WHICH LEVEL. A receiver at distance d samples the level
    // VirtualShadowMap::SelectClipLevel(d) gives, and that only grows with d.
    // Within the mesh reach R (FoliageRenderer::GetLayerShadowMeshReach) the beauty
    // pass draws meshes; past it, cards. So every level past
    // SelectClipLevel(R) is sampled only by receivers beyond the mesh band,
    // where the plant in the frame already IS its card, and casting the card
    // there keeps the shadow the shape of the plant beside it (the #1233
    // rule). A level at or below it can be sampled by a receiver next to a
    // mesh plant, so it keeps the meshes. What this does not cover: a long
    // shadow, at a low sun, from a mesh plant inside R falling on a receiver
    // beyond it, is cast by the card; and a receiver whose page is not resident
    // walks up to two levels coarser (vsmShadowFactor), which can be a card
    // level -- on Forward and Forward+ the densest foreground grass does, 44
    // pixels by at most 31/255 at the traversal's woodland pose, accepted for
    // the 11-30 % this saves over keeping that margin. Measured and shown in
    // FoliageCostBaselineTest.VsmCardCutoverKeepsTheShadowOfTheMeshBand.
    //
    // PER LAYER: R is each layer's own reach, so a meadow whose tufts hand over
    // at 12 m takes cards from a finer level than a pine stand meshed to 87 m
    // (one shared R let the farthest layer hold every other one back).
    //
    // `levelAtMeshReach` is SelectClipLevel(R); negative means the layer has no
    // mesh (every level may take cards). Returns the first card level,
    // `levelCount` when no level does.
    [[nodiscard]] inline u32 FirstCardLevel(i32 levelAtMeshReach, u32 levelCount)
    {
        if (levelAtMeshReach < 0)
            return 0u;
        return std::min<u32>(static_cast<u32>(levelAtMeshReach) + 1u, levelCount);
    }

    // What one shadow view hands the foliage cull and draw to decide the
    // detail level per layer:
    // - VSM clip levels set `Level >= 0` (the #1580 card cut-over).
    // - CSM cascades set `CascadeTexelWorldSize > 0` so a coarse cascade uses
    //   a layer's coarser middle mesh (or impostor card) only when its
    //   silhouette error is strictly below one shadow-map texel.
    struct CardCutover
    {
        i32 Level = -1;
        f32 Clip0HalfExtent = 2.0f;
        f32 ClipSelectionBias = 1.0f;
        i32 OverrideLevel = -1;
        f32 CascadeTexelWorldSize = 0.0f;
    };

    // Which foliage representation a CSM cascade draws for a layer whose
    // authored mesh is within reach.
    enum class CascadeShadowDetail : u8
    {
        Full,       // full near mesh, middle mesh (if authored), and picture card
        MiddleOnly, // coarser middle mesh across the mesh band (error < 1 shadow texel)
        CardsOnly,  // impostor card across the whole band (error < 1 shadow texel)
    };

    // Silhouette error bounds as a fraction of a plant's world height:
    // - Middle mesh vs near mesh: 1.5 % of height (~0.37 m on a 25 m spruce).
    // - Octahedral impostor vs near mesh: 5 % of height (~1.25 m on a 25 m
    //   spruce, ~0.45 m on a 9 m young spruce).
    // A coarser level is selected only when its bound is strictly smaller than
    // one shadow-map texel, so the shadow silhouette stays within a texel.
    inline constexpr f32 kMiddleMeshErrorHeightFraction = 0.015f;
    inline constexpr f32 kImpostorErrorHeightFraction = 0.05f;

    [[nodiscard]] inline CascadeShadowDetail SelectCascadeShadowDetail(
        const f32 cascadeTexelWorldSize, const f32 maxPlantHeight, const bool hasMiddleMesh, const bool /*hasImpostor*/)
    {
        if (!std::isfinite(cascadeTexelWorldSize) || cascadeTexelWorldSize <= 0.0f ||
            !std::isfinite(maxPlantHeight) || maxPlantHeight <= 0.0f)
        {
            return CascadeShadowDetail::Full;
        }
        // Only switch to an authored coarser middle mesh when its silhouette
        // error is below one shadow texel; never swap an authored mesh for an
        // impostor card in CSM cascades (measured diff maxDelta=33..59 with 0 ms gain).
        if (hasMiddleMesh && maxPlantHeight * kMiddleMeshErrorHeightFraction < cascadeTexelWorldSize)
            return CascadeShadowDetail::MiddleOnly;
        return CascadeShadowDetail::Full;
    }

    // Test-only A/B lever for shadow savings (3a still reuse, 3b cascade-texel
    // foliage detail, 3c visible-slice culling). Set OLO_SHADOW_SAVINGS=0 or
    // call SetShadowSavingsOverride(0) to compare against the pre-savings path.
    namespace Detail
    {
        inline std::atomic<i32>& ShadowSavingsOverrideStorage()
        {
            static std::atomic<i32> s_Override{ -1 };
            return s_Override;
        }

        inline std::atomic<bool>& IgnoreEditsForTestingStorage()
        {
            static std::atomic<bool> s_IgnoreEdits{ false };
            return s_IgnoreEdits;
        }
    } // namespace Detail

    inline void SetShadowSavingsOverride(i32 state)
    {
        Detail::ShadowSavingsOverrideStorage().store(state, std::memory_order_relaxed);
    }

    // Test-only negative-control lever: simulates missing edit invalidation in
    // ShadowRenderPass (both still-cascade reuse and static cascade cache) so
    // evidence tests can prove they catch a stale shadow when invalidation is
    // removed.
    inline void SetIgnoreEditsForTesting(bool ignore)
    {
        Detail::IgnoreEditsForTestingStorage().store(ignore, std::memory_order_relaxed);
    }

    [[nodiscard]] inline bool IgnoreEditsForTesting()
    {
        return Detail::IgnoreEditsForTestingStorage().load(std::memory_order_relaxed);
    }

    [[nodiscard]] inline bool ShadowSavingsEnabled()
    {
        const i32 forced = Detail::ShadowSavingsOverrideStorage().load(std::memory_order_relaxed);
        if (forced >= 0)
            return forced != 0;
        static const bool s_Enabled = []()
        {
            const auto env = OloEngine::Env::Get("OLO_SHADOW_SAVINGS");
            return !env || env->empty() || (*env)[0] != '0';
        }();
        return s_Enabled;
    }

    // Two invalidations merged into one box (the queue's saturation path)
    // invalidate the union of their levels; "every level" absorbs anything.
    [[nodiscard]] inline u32 MergeLevelMasks(u32 a, u32 b)
    {
        return (a == kEveryLevel || b == kEveryLevel) ? kEveryLevel : (a | b);
    }
} // namespace OloEngine::FoliageShadowInvalidation
