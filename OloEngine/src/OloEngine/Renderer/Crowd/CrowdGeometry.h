#pragma once

#include "OloEngine/Renderer/BoundingVolume.h"
#include "OloEngine/Renderer/Crowd/CrowdClip.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/MeshSource.h"

#include <utility>

#include <glm/glm.hpp>

namespace OloEngine
{
    // Each tier keeps the source's submesh order, material slots and rig.
    // Each submesh draws once per LOD tier across all animation phases.
    // `compact` leaves out the vertices no remaining triangle names, so a table
    // of posed vertices is as small as the tier; without it the result indexes
    // the source's own vertex stream.
    [[nodiscard]] Ref<MeshSource> MakeCrowdMidGeometry(const Ref<MeshSource>& source, bool compact = false);
    [[nodiscard]] Ref<MeshSource> MakeCrowdFarGeometry(const Ref<MeshSource>& source);

    // One tier's geometry and a mesh per submesh to draw it with.
    struct CrowdSurface
    {
        Ref<MeshSource> Source;
        TArray<Ref<Mesh>> Meshes;

        bool Set(Ref<MeshSource> source)
        {
            if (!source || source->GetSubmeshes().IsEmpty())
                return false;
            Source = std::move(source);
            for (i32 i = 0; i < Source->GetSubmeshes().Num(); ++i)
                Meshes.Add(Ref<Mesh>::Create(Source, static_cast<u32>(i)));
            return true;
        }
    };

    // What a body's bounds follow from, measured once: its rest pose, and the
    // box of the vertices each bone moves.
    struct CrowdPoseBounds
    {
        BoundingBox Rest;
        TArray<BoundingBox> Bones; // empty box (Min > Max) for a bone that moves nothing

        // The visual diameter, from actual vertices. MeshSource's
        // general-purpose skinned bound includes a large culling margin.
        [[nodiscard]] glm::vec4 RestSphere() const
        {
            return { 0.5f * (Rest.Min + Rest.Max), 0.5f * glm::length(Rest.Max - Rest.Min) };
        }

        // Contains the body in every frame of a clip. Weighted skinning lies
        // inside the union's convex hull, and so does linear interpolation
        // between frames, even when a limb swings outside the rest mesh.
        // `boneAt(frame, bone)` returns the skinning matrix.
        template<typename BoneAt>
        [[nodiscard]] glm::vec4 PosedSphere(u32 frameCount, const BoneAt& boneAt) const
        {
            glm::vec3 lo = Rest.Min, hi = Rest.Max;
            for (u32 bone = 0; bone < static_cast<u32>(Bones.Num()); ++bone)
            {
                const BoundingBox& box = Bones[static_cast<i32>(bone)];
                if (box.Min.x > box.Max.x)
                    continue;
                for (u32 frame = 0; frame < frameCount; ++frame)
                {
                    const glm::mat4 pose = boneAt(frame, bone);
                    for (u32 corner = 0; corner < 8; ++corner)
                    {
                        const glm::vec3 v{ corner & 1u ? box.Max.x : box.Min.x,
                                           corner & 2u ? box.Max.y : box.Min.y,
                                           corner & 4u ? box.Max.z : box.Min.z };
                        const glm::vec3 posed = pose * glm::vec4(v, 1.0f);
                        lo = glm::min(lo, posed);
                        hi = glm::max(hi, posed);
                    }
                }
            }
            return { 0.5f * (lo + hi), 0.5f * glm::length(hi - lo) };
        }
    };
    // False for a mesh without vertices or without one influence per vertex.
    [[nodiscard]] bool MeasureCrowdPoseBounds(const MeshSource& source, u32 boneCount, CrowdPoseBounds& out);

    struct CrowdVertexFrames
    {
        TArray<InstanceData> Records;
        u32 RecordsPerFrame = 0;
    };

    template<>
    struct TIsTriviallyRelocatable<CrowdVertexFrames>
    {
        static constexpr bool Value = TIsTriviallyRelocatable<decltype(CrowdVertexFrames::Records)>::Value &&
                                      TIsTriviallyRelocatable<decltype(CrowdVertexFrames::RecordsPerFrame)>::Value;
    };

    // One submesh in absolute draw-index space. Each frame starts with
    // CrowdPose.xy = (base vertex, frame stride in records), followed by
    // four homogeneous positions and four unnormalised normals per record.
    [[nodiscard]] CrowdVertexFrames BakeCrowdVertexFrames(const MeshSource& geometry, u32 submeshIndex,
                                                          const CrowdClip& clip, u32 maxRecords);

    // All submeshes of one tier, posed at every frame of `clip` and packed for
    // the pose store (CrowdStoreLayout). The table is indexed by the draw's
    // absolute vertex, so the parts of a body share one pose address. A frame
    // starts with a header: CrowdPose.x its stride, Color.xyz the corner and
    // LightmapScaleOffset.xyz the step of the packed positions, w that of the
    // normals. Empty for a mesh
    // whose weights do not sum to one, which only the bones can pose, and for a
    // sample that is not finite.
    struct CrowdStoredVertices
    {
        TArray<InstanceData> Records;
        u32 Stride = 0;
    };
    [[nodiscard]] CrowdStoredVertices BakeCrowdStoredVertices(const MeshSource& geometry, const CrowdClip& clip);

    // A rigid, posed copy shared by all members of a phase cohort. Existing
    // CSM/VSM instancing and canonical GPU Scene records can consume its VAO.
    [[nodiscard]] Ref<MeshSource> BakeCrowdProxy(const Ref<MeshSource>& geometry, const CrowdClip& clip, u32 frame);

    // CrowdProxyCount of them, one per frame of the coarse clip for the mid and
    // then the far tier. Empty when any cannot be made: a member picks one by its
    // phase, so a missing one would drop the member from the rays now and then.
    [[nodiscard]] TArray<Ref<MeshSource>> BakeCrowdProxies(const Ref<MeshSource>& midTier, const Ref<MeshSource>& farTier, const CrowdClip& coarse);
} // namespace OloEngine
