#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/BoundingVolume.h"
#include "OloEngine/Renderer/Crowd/CrowdCull.h"
#include "OloEngine/Renderer/Mesh.h"

#include <array>
#include <span>

#include <glm/glm.hpp>

namespace OloEngine
{
    // The world box of one guest's posed envelope: `sphere` (centre xyz,
    // radius w, model space) under `transform`. The half-extent along world
    // axis i is the radius times the length of the 3x3's row i, the exact
    // reach of a sphere through any linear map, sheared ones included, so the
    // box matches the shadow cull's support test (CrowdCullCommon.glsl).
    [[nodiscard]] inline BoundingBox CrowdShadowMemberBounds(const glm::mat4& transform, const glm::vec4& sphere)
    {
        const glm::vec3 center = transform * glm::vec4(glm::vec3(sphere), 1.0f);
        const glm::mat3 linear(transform);
        const glm::vec3 reach = sphere.w * glm::vec3(glm::length(glm::vec3(linear[0][0], linear[1][0], linear[2][0])),
                                                     glm::length(glm::vec3(linear[0][1], linear[1][1], linear[2][1])),
                                                     glm::length(glm::vec3(linear[0][2], linear[1][2], linear[2][2])));
        return { center - reach, center + reach };
    }

    // One crowd batch's guests as a shadow caster family (#2085), for one
    // camera view: those of one clip, or with the pose store (#1928) all guests
    // of a body. Before it each guest's every body part was a CPU mesh
    // caster, which every cascade culled and batched on the CPU: 431,510 of
    // 437,580 caster instances at the busiest KESTREL view.
    //
    // The camera's crowd cull (CrowdCull) leaves this frame's members, their
    // tiers and the clip palette on the GPU. Cull() tests them against up to
    // kMaxViews shadow views at once and writes, per part and view, the rows
    // each level draws; Draw() issues those indirect draws for one view. Near
    // and mid guests cast with the mid geometry and far guests with the far
    // geometry, posed at their own phase of the coarse clip.
    class CrowdShadowCaster : public RefCounted
    {
      public:
        // Shadow views one Cull() serves: a cascade region's four, or a batch
        // of atlas tiles or Virtual Shadow Map levels.
        static constexpr u32 kMaxViews = 4;
        // The levels a guest can cast at: the mid geometry (near and mid
        // guests) and the far geometry.
        static constexpr u32 kLevels = 2;
        // CrowdShadowDepthVertexStage.glsl's CrowdShadowDraw block: UBO_USER_1,
        // a pass-local slot the shadow pass has no other user of. The pass
        // creates one such buffer per recording item.
        static constexpr u32 kDrawParamsBinding = 8;
        struct DrawParams
        {
            glm::uvec4 FirstRow{ 0u }; // x first row, y nonzero when reading downwards
        };

        struct Part
        {
            Ref<CrowdCull> Cull; // the camera cull that drew this part this frame; null with the pose store
            std::array<Ref<Mesh>, kLevels> Meshes;
            bool TwoSided = false;
        };

        // What the camera's crowd cull ran with this frame.
        struct Members
        {
            RHI::ResourceHandle Records; // CrowdCull::Members of every part: the same rows
            RHI::ResourceHandle Tiers;   // CrowdCull::Tiers: this frame's tier per row
            u32 Count = 0;
            u32 FrameCount = 0;
            u32 BoneCount = 0;
            f32 Clock = 0.0f; // cycles
            bool Loop = true;
            glm::vec4 Sphere{ 0.0f }; // the posed envelope, local

            // With the pose store (#1928): the buffer the draws read poses from,
            // the body's clip table (CrowdBodyCull::ClipTable) and where its
            // lookup lies. Every part then draws the same rows, FrameCount and
            // Sphere come from each member's clip, and one dispatch serves all parts.
            RHI::ResourceHandle Store;
            RHI::ResourceHandle Clips;
            glm::uvec2 ClipLookup{ 0u };
            [[nodiscard]] bool UsesStore() const
            {
                return Store.IsValid();
            }
        };

        // `shader` is CrowdShadowCull.comp, or CrowdBodyShadowCull.comp for
        // members with a pose store, shared by every caster of a crowd renderer;
        // null compiles its own. A caster keeps to one of the two.
        explicit CrowdShadowCaster(Ref<ComputeShader> shader = nullptr)
            : m_Shader(std::move(shader))
        {
        }
        // The renderer's shared kernel after it was created again (a retry, a
        // renderer re-init). A new kernel may fail anew, so it warns again.
        void SetShader(const Ref<ComputeShader>& shader)
        {
            if (m_Shader == shader)
                return;
            m_Shader = shader;
            m_WarnedFailure = false;
        }

        // At submission, once per frame: the members and the parts that cast.
        void Set(const Members& members, TArray<Part>&& parts);
        [[nodiscard]] bool HasParts() const
        {
            return !m_Parts.IsEmpty();
        }

        // Render thread, before a region forks: culls the members against
        // `worldViewProjections` (at most kMaxViews, GL clip convention, world
        // space) into view slots 0..N-1. Returns false when nothing could be
        // culled; Draw then casts nothing.
        bool Cull(std::span<const glm::mat4> worldViewProjections, const glm::vec3& renderOrigin);

        // Draws view `slot`'s rows into the bound target with the bound crowd
        // shadow program. Binds and draws only, so a parallel recording item
        // may call it. `drawParams` is the item's CrowdShadowDraw block (UBO 8).
        // Leaves the pass's front-face cull enabled. Returns the draws issued.
        u32 Draw(u32 slot, UniformBuffer& drawParams) const;

        // Pure layout of the row lists and draw arguments, for the tests. With
        // the pose store all parts draw part zero's lists.
        [[nodiscard]] static constexpr u32 ListIndex(u32 part, u32 slot)
        {
            return part * kMaxViews + slot;
        }
        [[nodiscard]] static constexpr u32 ArgsOffsetBytes(u32 part, u32 slot, u32 level)
        {
            return (ListIndex(part, slot) * kLevels + level) * 5u * static_cast<u32>(sizeof(u32));
        }
        // The first row a level's draw reads, and whether it reads downwards:
        // the mid level fills its list from the front, the far level from the back.
        [[nodiscard]] static constexpr glm::uvec2 FirstRow(u32 part, u32 slot, u32 level, u32 rowsPerList)
        {
            const u32 base = ListIndex(part, slot) * rowsPerList;
            return level == 0u ? glm::uvec2(base, 0u) : glm::uvec2(base + rowsPerList - 1u, 1u);
        }

        [[nodiscard]] RHI::ResourceHandle Rows() const;
        [[nodiscard]] RHI::ResourceHandle Args() const;
        [[nodiscard]] u32 RowsPerList() const
        {
            return m_RowsPerList;
        }
        [[nodiscard]] u32 PartCount() const
        {
            return static_cast<u32>(m_Parts.Num());
        }
        [[nodiscard]] u32 MemberCount() const
        {
            return m_Members.Count;
        }

      private:
        bool PrepareBuffers();
        // Says once, per caster, that its guests cast no shadow this frame.
        bool Fail(const char* reason);

        Ref<ComputeShader> m_Shader;
        Members m_Members;
        TArray<Part> m_Parts;
        Ref<StorageBuffer> m_Rows, m_Args, m_PartTable;
        Ref<UniformBuffer> m_Parameters;
        u32 m_RowsPerList = 0;
        u32 m_RowLists = 0;
        u32 m_ArgsParts = 0;
        u32 m_PartTableParts = 0;
        bool m_Culled = false;
        bool m_WarnedFailure = false;
        u64 m_CullFrame = ~u64{ 0 };
    };

    template<>
    struct TIsTriviallyRelocatable<CrowdShadowCaster::Part>
    {
        using Record = CrowdShadowCaster::Part;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Record::Cull)> &&
                                      TIsTriviallyRelocatable_V<Ref<Mesh>> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::TwoSided)>;
    };
} // namespace OloEngine
