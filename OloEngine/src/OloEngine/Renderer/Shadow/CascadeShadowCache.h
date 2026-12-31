#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Renderer/BoundingVolume.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <unordered_map>
#include <unordered_set>

// =============================================================================
// The static cache of the directional shadow cascades (#2091).
//
// Every frame used to redraw every caster into every cascade. Most of what a
// far cascade holds is static (terrain, trees, buildings) and the sun moves
// slowly, so most of that work redrew an identical depth map. A CACHED
// cascade keeps the depth of its static casters in a private layer and
// redraws it only when it is invalid; each frame it copies that layer back
// into the live cascade (only where last frame's moving casters drew) and
// draws the moving casters on top. Sampling is unchanged: receivers read the
// live cascade as before.
//
// A cached cascade needs a matrix that does not change while nothing moves.
// The uncached one does: its depth range comes from the rotated frustum
// corners and its centre is re-snapped every texel the camera moves. So a
// cached cascade is built here from inputs that only change on purpose:
//
//   * a LATCHED sun direction, re-latched only when the live sun has moved
//     more than SunAngleThresholdDegrees from it;
//   * the camera position QUANTISED in light space, on all three axes, to a
//     grid of SnapTexels texels, the cell kept until the camera is 0.75 cells
//     from its centre, and the half-extent padded by that much so the
//     camera's cascade sphere fits wherever the camera sits;
//   * a cover radius with HYSTERESIS (grows at once with 1 % headroom,
//     shrinks only below 90 %), so float noise in the frustum corners cannot
//     flip the matrix;
//   * a depth range from that sphere plus the caster padding, with the light
//     eye pushed back past it.
//
// The matrix is then a pure function of those inputs, so ANY bitwise change
// of it is an invalidation: a sun step, a camera move of one cell, a changed
// FOV, near, far, MaxShadowDistance or resolution. ShadowRenderPass holds the
// rest of the policy (which casters are static, which edits invalidate).
// docs/guides/cached-shadow-cascades.md describes the whole scheme.
// =============================================================================

namespace OloEngine
{
    struct CascadeCacheSettings
    {
        // Cache the static casters of cascades [FirstCachedCascade, 4). Off is
        // the pre-#2091 path, matrices included.
        bool Enabled = true;
        // Cascade 0 holds the near, most dynamic content and is redrawn as
        // before; it is cached only when this is 0.
        u32 FirstCachedCascade = 1;
        // How far the live sun may move from the latched direction before the
        // cached cascades re-latch it and are redrawn. 0.1 degrees moves the
        // shadow of a 30 m caster by 5 cm.
        f32 SunAngleThresholdDegrees = 0.1f;
        // The grid, in texels of the cascade, the camera position is quantised
        // to. The cached cascade is redrawn once per cell the camera crosses;
        // its resolution shrinks by 1.5 * SnapTexels / resolution for the
        // padding (0.6 % at 4096, 2.3 % at 1024).
        u32 SnapTexels = 16;
        // A mesh caster submitted unchanged (geometry and transform) this many
        // frames running is drawn into the static cache; until then it is
        // drawn every frame with the moving casters.
        u32 StaticAfterFrames = 100;
        // Redraw one cached cascade every this many frames, in rotation, even
        // without an invalidation (0 = only on invalidation). A safety net for
        // a silhouette change no revision reports.
        u32 RefreshPeriodFrames = 0;
        // Draw the moving casters of the LAST cascade only every this many
        // frames (1 = every frame); between them it keeps its last frame. An
        // invalidated cascade is always drawn.
        u32 FarCascadeUpdatePeriod = 1;
    };

    namespace CascadeShadowCache
    {
        // Whether the cascades are cached at all: the settings, unless the
        // OLO_CSM_STATIC_CACHE lever forces it either way.
        [[nodiscard]] bool IsEnabled(const CascadeCacheSettings& settings);

        // How far, in cells, the camera may move from its cell's centre before
        // the cell changes: past a half cell, so a camera resting on a
        // boundary keeps one cell. The cascade is padded to cover it.
        inline constexpr f32 kCellReach = 0.75f;
        // The uncached cascades' light eye distance; a cached one moves its eye
        // further back when the cover sphere would reach past it.
        inline constexpr f32 kLightEyeDistance = 1000.0f;
        // CoverRadiusWithHysteresis: grow with this headroom, shrink below this
        // fraction of the radius last built with.
        inline constexpr f32 kRadiusGrowHeadroom = 1.01f;
        inline constexpr f32 kRadiusShrinkFraction = 0.9f;

        // The up hint of a directional light's view: +Y, or +Z for a light
        // travelling within 2.6 degrees of straight down or up, where +Y is
        // parallel to it and glm::lookAt divides by zero.
        [[nodiscard]] inline glm::vec3 LightUpHint(const glm::vec3& lightDirection)
        {
            return std::abs(lightDirection.y) > 0.999f ? glm::vec3(0.0f, 0.0f, 1.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
        }

        // The light-space grid cell a cached cascade is centred on, kept per
        // cascade across frames (BuildStableCascade's hysteresis).
        struct CellState
        {
            glm::ivec3 Index{ 0 };
            f32 CellSize = 0.0f;
            bool Valid = false;
        };

        // The world-space light view-projection of one cached cascade and its
        // texel size. Equal inputs and cell state give a bitwise-equal matrix.
        struct StableCascade
        {
            glm::mat4 ViewProjection{ 1.0f };
            f32 HalfExtent = 0.0f;
            f32 TexelWorldSize = 0.0f;
        };
        // `lightDirection` is the direction the light travels (normalised by
        // the caller); `coverRadius` the radius of the sphere around the camera
        // the cascade must cover; `zPadding` how far beyond that sphere, toward
        // and away from the sun, casters are still caught. Updates `cell`.
        [[nodiscard]] StableCascade BuildStableCascade(const glm::vec3& lightDirection, const glm::vec3& cameraWorldPosition,
                                                       CellState& cell, f32 coverRadius, u32 resolution, u32 snapTexels,
                                                       f32 zPadding);

        // The cover radius to build with, given the one last built with
        // (0: none) and the one this frame needs.
        [[nodiscard]] f32 CoverRadiusWithHysteresis(f32 previous, f32 needed);

        // Keeps the sun direction the cached cascades were built with until
        // the live one leaves the threshold cone around it.
        class SunDirectionLatch
        {
          public:
            // Returns the direction to build with this frame.
            [[nodiscard]] glm::vec3 Update(const glm::vec3& liveDirection, f32 thresholdDegrees);
            void Reset()
            {
                m_Valid = false;
            }

          private:
            glm::vec3 m_Latched{ 0.0f, -1.0f, 0.0f };
            bool m_Valid = false;
        };

        // Which submitted mesh casters are static: a caster is identified by
        // what it draws and where (geometry, index range, two-sidedness,
        // transform), and it is static once that identity has been submitted
        // `staticAfterFrames` frames running. A caster that moves is a new
        // identity, so it starts over as dynamic; the old one leaves.
        //
        // Every change of the STATIC set is reported with the caster's bounds:
        // an identity entering it (its first static frame) and a static one
        // leaving it (moved or gone). Those are the cached cascades' mesh
        // invalidations.
        //
        // A caster whose level of detail changed (#2196) is a new identity in
        // the same place. In a frame the caller says levels may change in, it
        // takes over the static state of what filled exactly its bounds the
        // frame before, instead of drawing with the moving casters for
        // `staticAfterFrames` frames and redrawing the layers again after them.
        // Another mesh that arrives in those bounds in that frame is static at
        // once too; if it moves on, the layers are redrawn as for any other.
        class StaticCasterTracker
        {
          public:
            // `levelsMayChange`: a cascade the casters' levels follow changed
            // its texel size since the frame before.
            //
            // Returns true when `staticAfterFrames` differs from the frame
            // before's and identities were tracked: the tracker has then
            // forgotten them all (their ages counted towards the old
            // threshold, and a changed threshold makes casters static or
            // not without any entering or leaving), so the caller must
            // redraw every static layer.
            [[nodiscard]] bool BeginFrame(const u32 staticAfterFrames, const bool levelsMayChange = false)
            {
                ++m_Frame;
                const u32 threshold = std::max(staticAfterFrames, 1u);
                const bool changed = m_Threshold != 0u && threshold != m_Threshold && !m_Entries.empty();
                m_Threshold = threshold;
                if (changed)
                    m_Entries.clear();
                m_StaticPlaces.clear();
                if (levelsMayChange)
                {
                    for (const auto& [identity, entry] : m_Entries)
                    {
                        if (entry.Age >= threshold && IsPlace(entry.Bounds))
                            m_StaticPlaces.insert(PlaceKey(entry.Bounds));
                    }
                }
                return changed;
            }
            // Returns whether the caster is static this frame; `entered` is set
            // when this is its first static frame.
            [[nodiscard]] bool Observe(u64 identity, const BoundingBox& bounds, u32 staticAfterFrames, bool& entered);
            // Forgets identities not observed this frame, calling
            // `left(bounds)` for each that was static.
            template<typename Left>
            void EndFrame(u32 staticAfterFrames, Left&& left)
            {
                for (auto it = m_Entries.begin(); it != m_Entries.end();)
                {
                    if (it->second.LastSeenFrame == m_Frame)
                    {
                        ++it;
                        continue;
                    }
                    if (it->second.Age >= staticAfterFrames)
                        left(it->second.Bounds);
                    it = m_Entries.erase(it);
                }
            }
            void Clear()
            {
                m_Entries.clear();
                m_StaticPlaces.clear();
                m_Threshold = 0u;
            }
            [[nodiscard]] bool IsEmpty() const
            {
                return m_Entries.empty();
            }
            [[nodiscard]] sizet Size() const
            {
                return m_Entries.size();
            }

          private:
            struct Entry
            {
                BoundingBox Bounds = NoBounds;
                u64 LastSeenFrame = 0;
                u32 Age = 0;
            };
            // Unknown bounds are no place: every unbounded caster shares them.
            [[nodiscard]] static bool IsPlace(const BoundingBox& bounds)
            {
                return bounds.Min.x < std::numeric_limits<f32>::max();
            }
            [[nodiscard]] static u64 PlaceKey(const BoundingBox& bounds);

            std::unordered_map<u64, Entry> m_Entries;
            // Where a static caster stood the frame before; filled only in a
            // frame levels may change in.
            std::unordered_set<u64> m_StaticPlaces;
            u64 m_Frame = 0;
            u32 m_Threshold = 0; // the last BeginFrame's, clamped; 0 = none yet
        };

        // A mesh caster's identity for StaticCasterTracker. The cascade mask
        // (#2086) is part of it: a caster that leaves or joins a cascade is a
        // static-set change there.
        [[nodiscard]] u64 MeshCasterIdentity(u64 geometry, u32 indexCount, u32 baseIndex, bool twoSided,
                                             const glm::mat4& transform, u8 cascadeMask = 0xFFu);

        // What a cached cascade does this frame.
        enum class Action : u8
        {
            Rebuild, // clear, draw the static casters, copy them into the cache
            Restore, // copy the cache back over what last frame's moving casters drew
            Reuse,   // the live layer still equals the cache: no copy
            Hold,    // rate-limited: keep last frame's layer, draw nothing
        };

        struct DecisionInputs
        {
            bool Invalid = false;       // matrix, resources, a static change, a forced rebuild
            bool LiveDirty = false;     // last frame drew moving casters over the static copy
            bool HoldThisFrame = false; // rate limit: not this cascade's frame
            bool Still = false;         // nothing in this cascade moved since last frame: reuse live layer whole
        };
        [[nodiscard]] Action Decide(const DecisionInputs& inputs);

        // Conditions for reusing a cascade's live depth layer whole (cascade 0
        // included) when nothing drawn into it has changed since the last frame
        // (e.g. paused with a still camera and frozen wind time).
        struct StillCascadeInputs
        {
            bool PreviouslyValid = false;
            bool ConsecutiveFrame = false;
            bool ResourcesUnchanged = false;
            bool MatrixUnchanged = false;
            bool OriginUnchanged = false;
            bool ProgramsUnchanged = false;
            bool NoStaticEdits = false;
            bool MeshesUnchanged = false;
            bool NoMovingFamilies = false;
            bool FoliageUnchanged = false;
            bool NotForced = false;
        };
        [[nodiscard]] inline bool CanReuseStillCascade(const StillCascadeInputs& inputs)
        {
            return inputs.PreviouslyValid && inputs.ConsecutiveFrame && inputs.ResourcesUnchanged &&
                   inputs.MatrixUnchanged && inputs.OriginUnchanged && inputs.ProgramsUnchanged &&
                   inputs.NoStaticEdits && inputs.MeshesUnchanged && inputs.NoMovingFamilies &&
                   inputs.FoliageUnchanged && inputs.NotForced;
        }

        // The cascade RefreshPeriodFrames forces this frame among `cachedMask`
        // (bit c = cascade c cached), or -1. One cascade per period, in turn.
        [[nodiscard]] i32 RefreshCascade(u32 cachedMask, u64 frame, u32 periodFrames);

        // Whether the last cascade is rate-limited away this frame.
        [[nodiscard]] bool HoldsFarCascade(u64 frame, u32 updatePeriod);

        // Paces the retries of the static layers' allocation after it failed.
        // Each failed attempt doubles the calls skipped before the next one,
        // up to kMaxSkip, so a sustained failure (and the texture's own error
        // line per attempt) comes a few times a minute, not every frame. A
        // success, or a request of another size, starts over.
        struct RetryBackoff
        {
            static constexpr u32 kMaxSkip = 1024;
            u32 Skip = 0;    // calls to skip after the last failed attempt
            u32 Skipped = 0; // of them, skipped so far

            [[nodiscard]] bool ShouldAttempt()
            {
                if (Skipped >= Skip)
                    return true;
                ++Skipped;
                return false;
            }
            void Failed()
            {
                Skip = Skip == 0u ? 1u : std::min(Skip * 2u, kMaxSkip);
                Skipped = 0;
            }
            void Succeeded()
            {
                Skip = 0;
                Skipped = 0;
            }
        };

        // Per-frame counts, for tests, the profiler and the MCP pass stats.
        struct Stats
        {
            u32 CachedCascades = 0;
            u32 Rebuilt = 0;
            u32 Restored = 0;
            u32 Reused = 0;
            u32 Held = 0;
            // Texels copied cache -> live this frame (Restore), and live ->
            // cache (Rebuild).
            u64 TexelsRestored = 0;
            u64 TexelsStored = 0;
            u32 StaticMeshCasters = 0;
            u32 DynamicMeshCasters = 0;
            // Bit c: cascade c was rebuilt, and why (the first reason found).
            u32 RebuiltMask = 0;
            std::array<const char*, 4> RebuildReason{};
            // Bit c: cascade c's rebuild could not select its depth layer
            // (Framebuffer::AttachDepthTextureArrayLayer failed). It is not in
            // RebuiltMask: it drew everything uncached this frame, kept
            // nothing, and rebuilds on the next. Still counted in
            // CachedCascades.
            u32 RebuildFailedMask = 0;
            // Bit c: cascade c's moving casters were not all recorded in the
            // main region (its target was not selected, or the backend dropped
            // a draw or an item: RendererAPI::GetRecordingFaultCount). It is
            // invalidated, so the next frame rebuilds it even on a hold frame.
            u32 MovingLostMask = 0;
            // Bit c: cascade c's live depth layer was reused whole (cascade 0
            // included) because nothing drawn into it changed since last frame.
            u32 StillReusedMask = 0;
        };
    } // namespace CascadeShadowCache
} // namespace OloEngine
