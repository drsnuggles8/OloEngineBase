#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/Crowd/CrowdAnimationComponent.h"
#include "OloEngine/Renderer/Crowd/CrowdLod.h"
#include "OloEngine/Renderer/Instancing/InstanceData.h"

#include <span>

#include <glm/glm.hpp>

namespace OloEngine
{
    // Which rigid proxy stands in for each member when a ray hits it: a clip, a
    // tier with hysteresis, and one of the coarse poses. Nothing else reads it
    // since the shadow maps cull on the GPU (#2085), so a frame nobody traces
    // skips the walk (#2167). The tiers go with it: they are "last frame's",
    // and a later consumer starts from the thresholds like a new view.
    class CrowdRayTiers
    {
      public:
        struct Input
        {
            std::span<const InstanceData> Members;
            // The clip of each member clip index plus one (CrowdBodyCull::Input).
            // Empty when all members play one clip.
            std::span<const u32> ClipOfIndex;
            glm::vec4 Sphere{ 0.0f }; // the rest pose
            f32 Clock = 0.0f;         // cycles
            bool Loop = true;
            bool Reset = false;
        };
        void Update(const Input& input, const CrowdAnimationComponent& settings);
        void Clear();

        // Per member: clip * CrowdProxyCount + tier * (CrowdCoarseIntervals + 1) + pose.
        [[nodiscard]] std::span<const u32> ProxyIndices() const
        {
            return { m_ProxyIndices.GetData(), static_cast<sizet>(m_ProxyIndices.Num()) };
        }

      private:
        struct Caster
        {
            u64 ID = 0;
            CrowdLod Tier = CrowdLod::Unseen;
        };
        TArray<Caster> m_Casters;
        TArray<u32> m_ProxyIndices;
    };
} // namespace OloEngine
