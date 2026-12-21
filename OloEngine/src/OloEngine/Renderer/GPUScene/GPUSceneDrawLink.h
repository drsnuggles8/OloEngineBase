#pragma once

#include "OloEngine/Renderer/GPUScene/GPUSceneTypes.h"
#include "OloEngine/Renderer/CameraRelative.h"
#include "OloEngine/Renderer/Instancing/InstanceData.h"

#include <glm/glm.hpp>

#include <limits>

// The seam between GPU Scene extraction and the raster consumer (issue #994).
//
// Extraction and submission are interleaved: Scene walks the registry once and,
// per submesh, stages a GPU Scene instance AND builds the draw packet. Slots are
// not assigned until EndExtraction commits in key order, so at submit time the
// draw cannot know which record it will become. It records a LINK INDEX instead
// — a plain position in this frame's link table — and the table is resolved in
// one pass immediately after the commit, before any pass configuration can look
// at the buffers.
//
// That ordering is the ownership boundary the epic asks for, stated as code:
//
//   BeginGPUSceneExtraction  -> the frame's link table is cleared
//   ExtractGPUSceneMesh      -> stages a record, appends its key, returns an index
//   DrawMesh                 -> carries that index in the command packet
//   EndScene: EndExtraction  -> slots and generations become final
//            Upload
//            ResolveGPUSceneDrawLinks -> every link gets its record, once
//   command dispatch         -> reads resolved links only, never the registry
//
// A consumer therefore never reads a staged record, and never resolves a key
// per draw. A link that does not resolve (its record was rejected at extraction,
// or retired between staging and commit) stays Unresolved, and the draw falls
// back to exactly the data it used before the migration. Geometry never
// disappears because its link is missing.
namespace OloEngine
{
    inline constexpr u32 GPUSceneDrawLinkNone = std::numeric_limits<u32>::max();

    // Callers that cannot consume a link (e.g. GPU-compacted scatter)
    // request none to avoid staging thousands of unused links per frame.
    enum class GPUSceneDrawLinkRequest
    {
        None,
        Link,
    };

    // One frame's link: the key staged at submit time, and — after
    // ResolveGPUSceneDrawLinks — the committed record it names.
    struct GPUSceneDrawLink
    {
        GPUSceneInstanceKey m_InstanceKey;

        // Resolved half. m_Resolved is the only thing a consumer may test; the
        // transforms are render-origin-relative because the record encodes them
        // that way, so a consumer must NOT shift them again.
        bool m_Resolved = false;
        GPUSceneHandle m_Instance{};
        GPUSceneHandle m_Material{};
        glm::mat4 m_CurrentTransform{ 1.0f };
        glm::mat4 m_PreviousTransform{ 1.0f };

        // Crowd ranges commit before culling. Their (owner, StableID) is
        // independent of the optional ray surface and its changing geometry.
        // Carry the owner-local row plus one through the frame link table.
        u32 m_CrowdRow = 0;
        void ResolveCrowdRaster(u64 owner, const InstanceData& member, const glm::vec3& origin)
        {
            m_InstanceKey.m_EntityId = owner;
            m_InstanceKey.m_InstanceId = member.StableID;
            m_CurrentTransform = MakeModelRelative(member.Transform, origin);
            m_PreviousTransform = MakeModelRelative(member.PrevTransform, origin);
            m_CrowdRow = member.GPUSceneRef.x;
            m_Resolved = true;
        }

        // The deformation half of the resolved record (issue #1228). Zero on a
        // rigid draw and on an unresolved link alike, so m_Animated is what
        // separates them — the same rule the record itself states through
        // GPUSceneInstanceFlagAnimated.
        bool m_Animated = false;
        u32 m_DeformationRevision = 0;
        u32 m_PreviousDeformationRevision = 0;
        u32 m_DeformationResetCause = 0;

        // True only for an animated surface whose previous pose is one this
        // surface was actually in, i.e. a surface a velocity may be measured
        // across. This is the record-side spelling of
        // SkeletonData::HasContinuousDeformation(), and the two are pinned
        // against each other rather than left to agree by inspection.
        [[nodiscard]] bool HasContinuousDeformation() const
        {
            return m_Resolved && m_Animated &&
                   m_DeformationRevision == static_cast<u32>(m_PreviousDeformationRevision + 1u);
        }

        // The value InstanceData::GPUSceneRef carries to the shader:
        // (instance slot, instance generation, material slot, material
        // generation). Both generation lanes are zero while unresolved, which
        // is the invalid generation, so a shader cannot read an unlinked draw
        // as a linked one.
        [[nodiscard]] glm::uvec4 Ref() const
        {
            return m_Resolved && m_Instance.IsValid() ? glm::uvec4(m_Instance.m_Index, m_Instance.m_Generation, m_Material.m_Index,
                                                                   m_Material.m_Generation)
                                                      : glm::uvec4(0u);
        }
    };

    struct GPUSceneRasterPose
    {
        glm::mat4 Current;
        glm::mat4 Previous;
    };

    // Both lanes use the extraction origin. Move both by the same delta
    // if a later view uses a different origin in this physical frame.
    [[nodiscard]] inline bool ReadGPUSceneRasterPose(const GPUSceneDrawLink* link, GPUSceneGeometryKind kind, const glm::vec3& originDelta,
                                                     GPUSceneRasterPose& pose)
    {
        if (!link || !link->m_Resolved || link->m_InstanceKey.m_Geometry.m_Kind != kind)
        {
            return false;
        }
        pose = { link->m_CurrentTransform, link->m_PreviousTransform };
        pose.Current[3] += glm::vec4(originDelta, 0.0f);
        pose.Previous[3] += glm::vec4(originDelta, 0.0f);
        return true;
    }

    // A GPUSceneTransform is three affine ROWS of the render-relative matrix
    // (GPUScene.cpp, EncodeTransform); the fourth row is the invariant
    // (0,0,0,1). This is the one place the rows are turned back into the
    // column-major glm matrix the raster path uploads, so a transposition
    // mistake has exactly one home.
    [[nodiscard]] inline glm::mat4 DecodeGPUSceneTransform(const GPUSceneTransform& transform)
    {
        glm::mat4 matrix(1.0f);
        matrix[0] = glm::vec4(transform.Row0.x, transform.Row1.x, transform.Row2.x, 0.0f);
        matrix[1] = glm::vec4(transform.Row0.y, transform.Row1.y, transform.Row2.y, 0.0f);
        matrix[2] = glm::vec4(transform.Row0.z, transform.Row1.z, transform.Row2.z, 0.0f);
        matrix[3] = glm::vec4(transform.Row0.w, transform.Row1.w, transform.Row2.w, 1.0f);
        return matrix;
    }
} // namespace OloEngine
