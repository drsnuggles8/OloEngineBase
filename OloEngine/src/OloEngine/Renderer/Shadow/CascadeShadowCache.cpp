#include "OloEnginePCH.h"
#include "OloEngine/Renderer/Shadow/CascadeShadowCache.h"

#include "OloEngine/Core/DebugLevers.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

namespace OloEngine::CascadeShadowCache
{
    bool IsEnabled(const CascadeCacheSettings& settings)
    {
        switch (Levers::CsmStaticCache())
        {
            case Levers::Tristate::On:
                return true;
            case Levers::Tristate::Off:
                return false;
            case Levers::Tristate::Unset:
                break;
        }
        return settings.Enabled;
    }

    StableCascade BuildStableCascade(const glm::vec3& lightDirection, const glm::vec3& cameraWorldPosition,
                                     CellState& cell, const f32 coverRadius, const u32 resolution, const u32 snapTexels,
                                     const f32 zPadding)
    {
        const u32 res = std::max(resolution, 16u);
        const u32 snap = std::clamp(snapTexels, 1u, res / 4u);
        const f32 radius = std::isfinite(coverRadius) ? std::max(coverRadius, 1.0e-3f) : 1.0e-3f;
        // The camera may sit up to kCellReach cells from the cell centre (the
        // hysteresis below), so the half-extent is radius + kCellReach * cell
        // and the texel follows from res texels spanning twice that.
        const f32 texel = 2.0f * radius / (static_cast<f32>(res) - 2.0f * kCellReach * static_cast<f32>(snap));
        const f32 cellSize = static_cast<f32>(snap) * texel;
        const f32 halfExtent = 0.5f * static_cast<f32>(res) * texel;

        // The rotation glm::lookAt builds for a light travelling along
        // lightDirection, with the up vector the uncached cascades use (and a
        // stand-in for a sun straight overhead, where that one degenerates).
        const glm::mat4 rotation = glm::lookAt(glm::vec3(0.0f), lightDirection, LightUpHint(lightDirection));
        const glm::vec3 lightSpaceCamera = glm::vec3(rotation * glm::vec4(cameraWorldPosition, 1.0f));

        // The camera's cell, kept while the camera stays within kCellReach of
        // its centre: a camera resting on a boundary does not flip between two.
        const glm::vec3 scaled = lightSpaceCamera / cellSize;
        const bool keep = cell.Valid && Math::BitwiseEqual(cell.CellSize, cellSize) &&
                          std::abs(scaled.x - static_cast<f32>(cell.Index.x)) <= kCellReach &&
                          std::abs(scaled.y - static_cast<f32>(cell.Index.y)) <= kCellReach &&
                          std::abs(scaled.z - static_cast<f32>(cell.Index.z)) <= kCellReach;
        if (!keep)
        {
            cell.Index = glm::ivec3(glm::round(scaled));
            cell.CellSize = cellSize;
            cell.Valid = true;
        }
        const glm::vec3 centre = glm::vec3(cell.Index) * cellSize;

        // The light eye sits behind the centre along the light, far enough that
        // the near plane stays in front of it whatever the radius.
        const f32 depthReach = radius + cellSize + std::max(zPadding, 0.0f);
        const f32 eyeDistance = std::max(kLightEyeDistance, depthReach + 1.0f);
        // lookAt(centre - dir * eye, centre, up) in light space: R p - (centre + (0, 0, eye)).
        const glm::mat4 view = glm::translate(glm::mat4(1.0f), -(centre + glm::vec3(0.0f, 0.0f, eyeDistance))) * rotation;
        const glm::mat4 projection = glm::ortho(-halfExtent, halfExtent, -halfExtent, halfExtent,
                                                eyeDistance - depthReach, eyeDistance + depthReach);

        StableCascade result;
        result.ViewProjection = projection * view;
        result.HalfExtent = halfExtent;
        result.TexelWorldSize = texel;
        return result;
    }

    f32 CoverRadiusWithHysteresis(const f32 previous, const f32 needed)
    {
        if (!std::isfinite(needed) || !(needed > 0.0f))
            return previous;
        if (!(previous > 0.0f) || needed > previous || needed < kRadiusShrinkFraction * previous)
            return needed * kRadiusGrowHeadroom;
        return previous;
    }

    glm::vec3 SunDirectionLatch::Update(const glm::vec3& liveDirection, const f32 thresholdDegrees)
    {
        const f32 cosine = std::cos(glm::radians(std::max(thresholdDegrees, 0.0f)));
        if (!m_Valid || !(glm::dot(liveDirection, m_Latched) >= cosine))
        {
            m_Latched = liveDirection;
            m_Valid = true;
        }
        return m_Latched;
    }

    f32 SunThresholdForCascade(const f32 baseThresholdDegrees, const f32 texelWorldSize)
    {
        if (!std::isfinite(baseThresholdDegrees) || baseThresholdDegrees <= 0.0f)
            return 0.0f;
        if (!std::isfinite(texelWorldSize) || texelWorldSize <= 0.0f)
            return baseThresholdDegrees;
        const f32 texelDegrees =
            glm::degrees((kSunThresholdHalfTexels * texelWorldSize) / kSunThresholdReferenceHeight);
        const f32 upper = std::max(baseThresholdDegrees, kMaxScaledSunThresholdDegrees);
        return std::clamp(texelDegrees, baseThresholdDegrees, upper);
    }

    bool StaticCasterTracker::Observe(const u64 identity, const BoundingBox& bounds, const u32 staticAfterFrames,
                                      bool& entered)
    {
        const u32 threshold = std::max(staticAfterFrames, 1u);
        auto [it, inserted] = m_Entries.try_emplace(identity);
        Entry& entry = it->second;
        entered = false;
        if (inserted || entry.LastSeenFrame != m_Frame)
        {
            if (inserted)
            {
                // One frame short of static where a static caster stood under
                // another level: it enters below, in this frame.
                const bool takesOver = !m_StaticPlaces.empty() && IsPlace(bounds) && m_StaticPlaces.contains(PlaceKey(bounds));
                entry.Age = takesOver ? threshold - 1u : 0u;
                entry.Bounds = bounds;
            }
            entry.LastSeenFrame = m_Frame;
            if (entry.Age < threshold)
            {
                ++entry.Age;
                entered = entry.Age == threshold;
            }
        }
        return entry.Age >= threshold;
    }

    namespace
    {
        // One SplitMix64 step: two inputs differing in one bit give two hashes.
        void Mix(u64& hash, const u64 value)
        {
            hash ^= value + 0x9e3779b97f4a7c15ull + (hash << 6) + (hash >> 2);
            u64 z = hash;
            z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
            z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
            hash = z ^ (z >> 31);
        }
    } // namespace

    u64 StaticCasterTracker::PlaceKey(const BoundingBox& bounds)
    {
        u64 hash = 0x9e3779b97f4a7c15ull;
        for (i32 axis = 0; axis < 3; ++axis)
            Mix(hash, (static_cast<u64>(std::bit_cast<u32>(bounds.Min[axis])) << 32) | std::bit_cast<u32>(bounds.Max[axis]));
        return hash;
    }

    u64 MeshCasterIdentity(const u64 geometry, const u32 indexCount, const u32 baseIndex, const bool twoSided,
                           const glm::mat4& transform, const u8 cascadeMask)
    {
        // Two casters differing in one transform bit are two identities, which
        // is what "moved" means here.
        u64 hash = 0x9e3779b97f4a7c15ull ^ geometry;
        Mix(hash, (static_cast<u64>(indexCount) << 32) | baseIndex);
        Mix(hash, (twoSided ? 1u : 0u) | (static_cast<u64>(cascadeMask) << 8));
        std::array<u32, 16> words{};
        static_assert(sizeof(words) == sizeof(transform));
        std::memcpy(words.data(), &transform, sizeof(transform));
        for (sizet i = 0; i < words.size(); i += 2)
            Mix(hash, (static_cast<u64>(words[i]) << 32) | words[i + 1]);
        return hash;
    }

    Action Decide(const DecisionInputs& inputs)
    {
        if (inputs.Invalid)
            return Action::Rebuild;
        if (inputs.HoldThisFrame)
            return Action::Hold;
        return inputs.LiveDirty ? Action::Restore : Action::Reuse;
    }

    i32 RefreshCascade(const u32 cachedMask, const u64 frame, const u32 periodFrames)
    {
        if (cachedMask == 0u || periodFrames == 0u || frame % periodFrames != 0u)
            return -1;
        u32 pick = static_cast<u32>((frame / periodFrames) % static_cast<u64>(std::popcount(cachedMask)));
        for (u32 bits = cachedMask; bits != 0u; bits &= bits - 1u)
        {
            if (pick-- == 0u)
                return std::countr_zero(bits);
        }
        return -1;
    }

    bool HoldsFarCascade(const u64 frame, const u32 updatePeriod)
    {
        return updatePeriod > 1u && frame % updatePeriod != 0u;
    }
} // namespace OloEngine::CascadeShadowCache
