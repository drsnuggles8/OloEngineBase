#include "OloEnginePCH.h"
#include "OloEngine/Renderer/Crowd/CrowdBody.h"

#include "OloEngine/Renderer/Renderer3D.h"

#include <cmath>

namespace OloEngine
{
    bool CrowdBody::Init(const Ref<MeshSource>& source, const Ref<Skeleton>& rig)
    {
        m_Rig = rig;
        m_BoneCount = static_cast<u32>(rig->m_BoneNames.size());
        return m_Tiers[0].Set(source) && m_Tiers[1].Set(MakeCrowdMidGeometry(source, true)) && m_Tiers[2].Set(MakeCrowdFarGeometry(source)) &&
               m_Tiers[1].Meshes.Num() == m_Tiers[0].Meshes.Num() && m_Tiers[2].Meshes.Num() == m_Tiers[0].Meshes.Num() &&
               MeasureCrowdPoseBounds(*source, m_BoneCount, m_Bounds);
    }

    void CrowdBody::Release(CrowdPoseStore& poses, CrowdStoreBuffer& store)
    {
        for (CrowdClipUse& clip : m_Clips)
        {
            for (const u64 table : clip.Tables)
                store.FreeTable(table);
            if (const auto range = poses.Release(clip.Stored))
                store.FreePoses(range->First, range->Count);
        }
        m_Clips.Reset();
        m_Views.clear();
    }

    void CrowdBody::BeginFrame(const AnimationStateComponent& animation)
    {
        const u64 serial = Renderer3D::GetPhysicalFrameSerial();
        if (m_Serial == serial)
            return;
        m_Discontinuous = m_Serial == std::numeric_limits<u64>::max() || serial != m_Serial + 1u || !m_Rig->HasBoneHistory();
        m_PreviousClock = m_Clock;
        // A member with a clip of its own plays it at the owner's phase, so one
        // clock in cycles serves every clip.
        const auto& current = animation.m_CurrentClip;
        m_Clock = current && current->Duration > 0.0f ? animation.m_CurrentTime / current->Duration : 0.0f;
        if (!std::isfinite(m_Clock))
        {
            m_Clock = 0.0f;
            m_Discontinuous = true;
        }
        if (m_Discontinuous)
            m_PreviousClock = m_Clock;
        m_Serial = serial;
        std::erase_if(m_Views, [](const auto& view)
                      { return !Renderer3D::IsViewAlive(RenderViewId{ view.first }); });
    }

    i32 CrowdBody::UseClip(const Ref<AnimationClip>& clip, CrowdPoseStore& poses, CrowdStoreBuffer& store, bool& fresh)
    {
        i32 index = 0;
        while (index < m_Clips.Num() && m_Clips[index].Source != clip)
            ++index;
        if (index == m_Clips.Num())
        {
            fresh = true;
            CrowdClipUse use;
            use.Source = clip;
            use.Stored = poses.Acquire(*m_Rig, clip);
            if (use.Stored != CrowdPoseStore::kNone)
            {
                const CrowdStoredClip& stored = poses[use.Stored];
                use.Sphere = m_Bounds.PosedSphere(stored.FrameCount, [&stored](u32 frame, u32 bone)
                                                  { return stored.Bone(frame, bone); });
            }
            else
            {
                OLO_CORE_WARN("CrowdRenderer: clip '{}' cannot be held in the crowd's pose store, so its members are skinned one by one", clip->Name);
            }
            m_Clips.Add(MoveTemp(use));
        }
        CrowdClipUse& use = m_Clips[index];
        if (use.Stored == CrowdPoseStore::kNone)
            return -1;
        CrowdStoredClip& stored = poses[use.Stored];
        if (!stored.Offset)
            stored.Offset = store.StorePoses({ stored.Records.GetData(), static_cast<sizet>(stored.Records.Num()) });
        if (!stored.Offset)
            return -1; // the upload failed; asked again next frame
        use.LastFrame = m_Serial;
        return index;
    }

    CrowdBody::TableNeed CrowdBody::PrepareClips(const CrowdPoseStore& poses, CrowdStoreBuffer& store, TArray<CrowdBodyClip>& out)
    {
        TableNeed need;
        out.Empty(m_Clips.Num());
        for (CrowdClipUse& use : m_Clips)
        {
            CrowdBodyClip& clip = out.Emplace_GetRef();
            if (use.Stored == CrowdPoseStore::kNone || !poses[use.Stored].Offset)
                continue;
            const CrowdStoredClip& stored = poses[use.Stored];
            clip.PoseOffset = *stored.Offset;
            clip.FrameCount = stored.FrameCount;
            clip.Sphere = use.Sphere;
            for (u32 level = 0; level < clip.Tables.size(); ++level)
            {
                if (use.LastFrame != m_Serial)
                {
                    clip.Tables[level] = store.PeekTable(use.Tables[level]);
                    continue;
                }
                clip.Tables[level] = store.UseTable(use.Tables[level]);
                if (clip.Tables[level].Stride != 0u || use.NoTable[level])
                    continue;
                const MeshSource& geometry = *m_Tiers[level + 1u].Source;
                const u32 records = CrowdStoreLayout::VertexRecords(static_cast<u32>(geometry.GetVertices().Num())) * stored.Coarse.FrameCount;
                if (const auto room = store.FindTableRoom(records); room != CrowdStoreBuffer::Room::Now)
                {
                    ++need.Missing;
                    need.Full |= room == CrowdStoreBuffer::Room::Full;
                    continue;
                }
                const auto baked = BakeCrowdStoredVertices(geometry, stored.Coarse);
                use.NoTable[level] = baked.Records.IsEmpty();
                if (use.NoTable[level])
                {
                    OLO_CORE_WARN("CrowdRenderer: the {} tier of clip '{}' has no table of posed vertices (skin weights that do not sum to one, or a pose that is not finite), "
                                  "so it is skinned from the bones",
                                  level == 0u ? "mid" : "far", use.Source->Name);
                    continue;
                }
                use.Tables[level] = store.StoreTable({ baked.Records.GetData(), static_cast<sizet>(baked.Records.Num()) }, baked.Stride);
                clip.Tables[level] = store.UseTable(use.Tables[level]);
            }
        }
        return need;
    }

    std::span<const Ref<MeshSource>> CrowdBody::RayProxies(const CrowdPoseStore& poses)
    {
        if (!Renderer3D::WantsRayTracingRecords())
            return {};
        m_RayProxiesUsed = m_Serial;
        m_RayProxies.SetNum(m_Clips.Num() * static_cast<i32>(CrowdProxyCount));
        for (i32 i = 0; i < m_Clips.Num(); ++i)
        {
            const CrowdClipUse& use = m_Clips[i];
            const i32 first = i * static_cast<i32>(CrowdProxyCount);
            if (use.LastFrame != m_Serial || use.Stored == CrowdPoseStore::kNone || m_RayProxies[first])
                continue;
            for (u32 level = 0; level < 2u; ++level)
                for (u32 pose = 0; pose <= CrowdCoarseIntervals; ++pose)
                    m_RayProxies[first + static_cast<i32>(level * (CrowdCoarseIntervals + 1u) + pose)] =
                        BakeCrowdProxy(m_Tiers[level + 1u].Source, poses[use.Stored].Coarse, pose);
        }
        return { m_RayProxies.GetData(), static_cast<sizet>(m_RayProxies.Num()) };
    }

    void CrowdBody::DropIdleRayProxies(u64 frame, u64 retainFrames)
    {
        if (!m_RayProxies.IsEmpty() && m_RayProxiesUsed + retainFrames < frame)
            m_RayProxies.Reset();
    }
} // namespace OloEngine
