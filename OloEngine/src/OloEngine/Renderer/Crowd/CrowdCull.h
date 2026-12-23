#pragma once

#include "OloEngine/Renderer/Crowd/CrowdAnimationComponent.h"
#include "OloEngine/Renderer/Crowd/CrowdClip.h"
#include "OloEngine/Renderer/ComputeShader.h"
#include "OloEngine/Renderer/StorageBuffer.h"
#include "OloEngine/Renderer/UniformBuffer.h"

#include <array>
#include <span>

namespace OloEngine
{
    struct CrowdVertexFrames;
    inline constexpr u32 CrowdCoarseIntervals = 8;
    // Mid and far ray proxies, with both clip endpoints in each tier.
    inline constexpr u32 CrowdProxyCount = 2 * (CrowdCoarseIntervals + 1);

    // Shared samples for the compacted draw's atlas and the posed shadow
    // meshes. Both endpoints are included, even on a two-frame source clip.
    [[nodiscard]] CrowdClip SampleCoarseCrowdClip(const CrowdClip& full);

    struct CrowdDrawRange
    {
        u32 Count = 0;
        u32 FirstIndex = 0;
    };

    // What the three draws of one submesh read: the list of a tier's surviving
    // members and the command whose instance count the cull wrote. A zero
    // range is the whole buffer.
    struct CrowdTierDraws
    {
        struct Tier
        {
            RHI::ResourceHandle Instances;
            RHI::ResourceHandle Indirect;
            u64 InstanceOffsetBytes = 0;
            u64 InstanceRangeBytes = 0;
            u32 IndirectOffsetBytes = 0;
        };
        std::array<Tier, 3> Tiers;
    };

    // A batch owns one for each view and submesh. Each compacted SSBO's
    // prefix is large enough for all inputs and its tail holds the shared
    // clip. View history follows a member's stable ID when a clip group
    // changes membership or order.
    class CrowdCull : public RefCounted
    {
      public:
        // `shader` is CrowdCull.comp, shared by every culler of a crowd renderer
        // (one program, not one per part, clip and view); null compiles its own.
        explicit CrowdCull(Ref<ComputeShader> shader = nullptr)
            : m_Shader(std::move(shader))
        {
        }
        // The renderer's shared kernel after it was created again (a retry, a
        // renderer re-init); the buffers and history stay.
        void SetShader(const Ref<ComputeShader>& shader)
        {
            if (m_Shader != shader)
                m_Shader = shader;
        }

        // Clocks and InstanceData::Custom offsets are in cycles. Near interpolates
        // the full clip. Mid and far interpolate the eight intervals of a
        // downsampled clip. Both clock samples feed the velocity-producing programs.
        [[nodiscard]] bool Dispatch(std::span<const InstanceData> instances, const CrowdClip& clip,
                                    f32 now, f32 previous, bool loop, bool resetHistory,
                                    const CrowdAnimationComponent& settings, glm::vec4 localSphere, glm::vec4 cullSphere,
                                    const std::array<CrowdDrawRange, 3>& ranges, std::span<const CrowdVertexFrames> vertexFrames = {});
        [[nodiscard]] RHI::ResourceHandle Instances(u32 tier) const
        {
            return m_Output[tier]->GetRHIHandle();
        }
        [[nodiscard]] RHI::ResourceHandle Indirect(u32 tier) const
        {
            return m_Indirect[tier]->GetRHIHandle();
        }
        [[nodiscard]] CrowdTierDraws Draws() const
        {
            CrowdTierDraws draws;
            for (u32 tier = 0; tier < draws.Tiers.size(); ++tier)
                draws.Tiers[tier] = { Instances(tier), Indirect(tier) };
            return draws;
        }
        // What a successful Dispatch leaves for the crowd's shadow views
        // (CrowdShadowCaster, #2085) until the next one: the members as
        // uploaded, this frame's tier per row (uvec4 StableID, tier, phase
        // offset), and the palette layout each output's tail uses.
        [[nodiscard]] RHI::ResourceHandle Members() const
        {
            return m_Input ? m_Input->GetRHIHandle() : RHI::ResourceHandle{};
        }
        [[nodiscard]] RHI::ResourceHandle Tiers() const
        {
            return m_PreviousHistory ? m_PreviousHistory->GetRHIHandle() : RHI::ResourceHandle{};
        }
        [[nodiscard]] u32 PaletteStart() const
        {
            return m_Capacity;
        }
        [[nodiscard]] glm::uvec4 VertexFrameStrides() const
        {
            return m_VertexFrameStrides;
        }

      private:
        bool PrepareBuffers(u32 count, const CrowdClip& clip, std::span<const CrowdVertexFrames> vertexFrames);
        Ref<ComputeShader> m_Shader;
        Ref<StorageBuffer> m_Input, m_PreviousHistory, m_NextHistory;
        std::array<Ref<StorageBuffer>, 3> m_Output;
        std::array<Ref<StorageBuffer>, 3> m_Indirect;
        Ref<UniformBuffer> m_Parameters;
        u32 m_Capacity = 0;
        TArray<u64> m_PreviousIDs;
        const InstanceData* m_AtlasData = nullptr;
        const CrowdVertexFrames* m_VertexFrames = nullptr;
        glm::uvec4 m_VertexFrameStrides{};
        u64 m_Frame = 0;
        bool m_PreviousLoop = false;
    };
} // namespace OloEngine
