#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/ComputeShader.h"
#include "OloEngine/Renderer/Crowd/CrowdAnimationComponent.h"
#include "OloEngine/Renderer/Crowd/CrowdCull.h"
#include "OloEngine/Renderer/Crowd/CrowdStoreBuffer.h"
#include "OloEngine/Renderer/StorageBuffer.h"
#include "OloEngine/Renderer/UniformBuffer.h"

#include <array>
#include <optional>
#include <span>
#include <utility>

#include <glm/glm.hpp>

namespace OloEngine
{
    // One clip as one body plays it: where its poses and the body's posed
    // vertex tables lie in the store, and the sphere the posed body stays in.
    struct CrowdBodyClip
    {
        u32 PoseOffset = 0;                            // records from CrowdStoreBuffer::PoseBase()
        u32 FrameCount = 0;                            // zero for a clip that is not in the store
        std::array<CrowdStoreBuffer::Table, 2> Tables; // mid, far; a zero stride poses from the bones
        glm::vec4 Sphere{ 0.0f };
    };

    // Culls all members of a body for one view, whatever clip each plays
    // (#1928). The members are uploaded once and every body part draws the same
    // three lists, which hold this frame's survivors by tier; before, each part
    // of each clip had its own upload, dispatch and lists.
    //
    // A member names its clip by InstanceData::GetCrowdClipIndex, and the view's
    // history keeps the tier, the clip and the phase it was drawn with. So a
    // member keeps its bone motion across a clip change as well as a tier change.
    class CrowdBodyCull : public RefCounted
    {
      public:
        struct Input
        {
            std::span<const InstanceData> Members;
            // The body's clips. An index means the same clip for as long as the
            // history is kept, so a clip is only ever added.
            std::span<const CrowdBodyClip> Clips;
            // Entry of Clips per member clip index plus one; element zero is the
            // owner's own clip, which also stands in for an index past the end.
            std::span<const u32> ClipOfIndex;
            u32 BoneCount = 0;
            f32 Now = 0.0f; // cycles, as InstanceData::Custom offsets
            f32 Previous = 0.0f;
            bool Loop = true;
            bool ResetHistory = false;
            glm::vec4 VisualSphere{ 0.0f }; // the rest pose, for the projected size
            // The index ranges of the parts that draw, per tier.
            std::span<const std::array<CrowdDrawRange, 3>> Parts;
        };

        // `shader` is CrowdBodyCull.comp, shared by every body; null compiles its own.
        explicit CrowdBodyCull(Ref<ComputeShader> shader = nullptr)
            : m_Shader(std::move(shader))
        {
        }
        void SetShader(const Ref<ComputeShader>& shader)
        {
            if (m_Shader != shader)
                m_Shader = shader;
        }

        [[nodiscard]] bool Dispatch(const Input& input, const CrowdAnimationComponent& settings, CrowdStoreBuffer& store);

        // What a successful Dispatch leaves until the next one. The buffer
        // handles are this frame's: a store that grows gets a new buffer, and
        // the draws recorded before keep the old.
        [[nodiscard]] CrowdTierDraws Draws(u32 part) const;
        [[nodiscard]] RHI::ResourceHandle Members() const
        {
            return m_Members ? m_Members->GetRHIHandle() : RHI::ResourceHandle{};
        }
        // Per row: uvec4 StableID, tier | clip << 2, phase offset.
        [[nodiscard]] RHI::ResourceHandle History() const
        {
            return m_PreviousHistory ? m_PreviousHistory->GetRHIHandle() : RHI::ResourceHandle{};
        }
        [[nodiscard]] RHI::ResourceHandle ClipTable() const
        {
            return m_ClipTable ? m_ClipTable->GetRHIHandle() : RHI::ResourceHandle{};
        }
        // Start and length of the table's lookup by member clip index.
        [[nodiscard]] glm::uvec2 ClipLookup() const
        {
            return m_ClipLookup;
        }
        [[nodiscard]] RHI::ResourceHandle Store() const
        {
            return m_Store;
        }
        [[nodiscard]] RHI::ResourceHandle Indirect() const
        {
            return m_Args ? m_Args->GetRHIHandle() : RHI::ResourceHandle{};
        }
        // First record of a tier's list in Store().
        [[nodiscard]] u32 ListStart(u32 tier) const
        {
            return m_ListStart[tier];
        }

        // Byte offset of a part's draw command for one tier, for the tests too.
        [[nodiscard]] static constexpr u32 ArgsOffsetBytes(u32 part, u32 tier)
        {
            return (part * 3u + tier) * 5u * static_cast<u32>(sizeof(u32));
        }

      private:
        [[nodiscard]] bool PrepareBuffers(u32 members, u32 parts, u32 clipBytes);
        // `tables` false leaves the vertex tables out: every tier reads the bones.
        [[nodiscard]] bool UploadClips(const Input& input, const CrowdStoreBuffer& store, bool tables);
        // Fills the old-row buffer when the members moved between rows, and says
        // whether it did. Empty when the upload failed.
        [[nodiscard]] std::optional<bool> UploadOldRows(std::span<const InstanceData> members, u32 previousCount, bool sameOrder);

        Ref<ComputeShader> m_Shader;
        Ref<StorageBuffer> m_Members, m_PreviousHistory, m_NextHistory, m_OldRows, m_Args, m_ClipTable;
        Ref<UniformBuffer> m_Parameters;
        RHI::ResourceHandle m_Store;
        std::array<u32, 3> m_ListStart{};
        glm::uvec2 m_ClipLookup{ 0u };
        u32 m_StoreRecords = 0;
        u32 m_Capacity = 0;
        u32 m_ArgsParts = 0;
        TArray<u64> m_PreviousIDs;
        TArray<glm::uvec4> m_ClipScratch;
        u64 m_Frame = 0;
        bool m_PreviousLoop = false;
    };
} // namespace OloEngine
