#include "OloEnginePCH.h"
#include "OloEngine/Renderer/Crowd/CrowdBodyCull.h"

#include "OloEngine/Core/PerformanceProfiler.h"
#include "OloEngine/Renderer/Commands/CommandDispatch.h"
#include "OloEngine/Renderer/Crowd/CrowdPoseStore.h"
#include "OloEngine/Renderer/Debug/RendererMemoryReport.h"
#include "OloEngine/Renderer/Debug/RendererProfiler.h"
#include "OloEngine/Renderer/Frustum.h"
#include "OloEngine/Renderer/MemoryBarrierFlags.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>

namespace OloEngine
{
    namespace
    {
        // CrowdBodyCull.comp binds everything it uses on each dispatch, in the
        // slots CrowdCull borrows for the same reason (see there).
        constexpr u32 kListsSlot = ShaderBindingLayout::SSBO_INSTANCE_DATA;         // 15
        constexpr u32 kMembersSlot = ShaderBindingLayout::SSBO_INSTANCE_CULL_INPUT; // 16
        constexpr u32 kArgsSlot = ShaderBindingLayout::SSBO_INSTANCE_DRAW_INDIRECT; // 17
        constexpr u32 kClipTableSlot = 21;
        constexpr u32 kOldRowsSlot = 22;
        constexpr u32 kPreviousHistorySlot = 25;
        constexpr u32 kNextHistorySlot = 26;
        constexpr u32 kGroupSize = 128;
        // The input is bound whole: the portable minimum range of a storage
        // buffer, 493,447 members.
        constexpr u32 kMaxMembers = (128u * 1024u * 1024u) / sizeof(InstanceData);

        struct DrawArgs
        {
            u32 Count, InstanceCount, FirstIndex, BaseVertex, BaseInstance;
        };
        static_assert(sizeof(DrawArgs) == 20);

        // The GPU's record of a clip: CrowdStoreSampling.glsl reads it as three vectors.
        constexpr u32 kVectorsPerClip = 3;

        struct alignas(16) BodyCullParams
        {
            std::array<glm::vec4, 6> Planes;
            glm::vec4 VisualSphere, Origin, EyeScale, Lod, Clock;
            glm::uvec4 Layout;
            glm::uvec4 Lists;
            glm::uvec4 Clips;
        };
        static_assert(offsetof(BodyCullParams, Layout) == 176);
        static_assert(sizeof(BodyCullParams) == 224);

        [[nodiscard]] Ref<StorageBuffer> MakeStorage(u32 bytes)
        {
            // See CrowdCull: the persistent address must survive on Vulkan.
            return StorageBuffer::TryCreate(bytes, StorageBuffer::kNoBinding, StorageBufferUsage::DynamicCopy);
        }
    } // namespace

    bool CrowdBodyCull::PrepareBuffers(u32 members, u32 parts, u32 clipBytes)
    {
        const RendererMemoryOwnerScope allocationOwner("Crowd cull buffers", MemoryLifetime::Pooled);
        if (members > m_Capacity)
        {
            const u32 capacity = std::clamp(m_Capacity * 2u, members, kMaxMembers);
            const u32 historyBytes = capacity * static_cast<u32>(sizeof(glm::uvec4));
            auto input = MakeStorage(capacity * static_cast<u32>(sizeof(InstanceData)));
            auto previousHistory = MakeStorage(historyBytes);
            auto nextHistory = MakeStorage(historyBytes);
            auto oldRows = MakeStorage(capacity * static_cast<u32>(sizeof(u32)));
            if (!input || !previousHistory || !nextHistory || !oldRows)
                return false;
            if (!m_PreviousIDs.IsEmpty())
            {
                RenderCommand::MemoryBarrier(MemoryBarrierFlags::BufferUpdate);
                RenderCommand::CopyBufferSubData(m_PreviousHistory->GetRHIHandle(), previousHistory->GetRHIHandle(), 0u, 0u,
                                                 static_cast<u64>(m_PreviousIDs.Num()) * sizeof(glm::uvec4));
            }
            m_Members = std::move(input);
            m_PreviousHistory = std::move(previousHistory);
            m_NextHistory = std::move(nextHistory);
            m_OldRows = std::move(oldRows);
            m_Capacity = capacity;
        }
        if (parts > m_ArgsParts)
        {
            auto args = MakeStorage(ArgsOffsetBytes(parts, 0u));
            if (!args)
                return false;
            m_Args = std::move(args);
            m_ArgsParts = parts;
        }
        if (!m_ClipTable || clipBytes > m_ClipTable->GetSize())
        {
            auto table = MakeStorage(std::max(clipBytes, m_ClipTable ? m_ClipTable->GetSize() * 2u : 1024u));
            if (!table)
                return false;
            m_ClipTable = std::move(table);
        }
        if (!m_Parameters)
            m_Parameters = UniformBuffer::Create(sizeof(BodyCullParams), ShaderBindingLayout::UBO_INSTANCE_CULL, "CrowdBodyInstanceCullParams");
        return m_Parameters != nullptr;
    }

    bool CrowdBodyCull::UploadClips(const Input& input, const CrowdStoreBuffer& store, bool tables)
    {
        const u32 stride = CrowdStoreLayout::BoneRecords(input.BoneCount);
        const i32 lookup = static_cast<i32>(input.Clips.size() * kVectorsPerClip);
        m_ClipScratch.SetNum(lookup + static_cast<i32>((input.ClipOfIndex.size() + 3u) / 4u), EAllowShrinking::No);
        i32 at = 0;
        for (const CrowdBodyClip& clip : input.Clips)
        {
            const auto table = [&store, tables](const CrowdStoreBuffer::Table& entry)
            { return tables && entry.Stride != 0u ? glm::uvec2(store.TableBase() + entry.Offset, entry.Stride) : glm::uvec2(0u); };
            m_ClipScratch[at++] = { store.PoseBase() + clip.PoseOffset, clip.FrameCount, stride, 0u };
            m_ClipScratch[at++] = glm::uvec4(table(clip.Tables[0]), table(clip.Tables[1]));
            m_ClipScratch[at++] = glm::floatBitsToUint(clip.Sphere);
        }
        for (sizet i = 0; i < input.ClipOfIndex.size(); ++i)
            m_ClipScratch[lookup + static_cast<i32>(i / 4u)][static_cast<i32>(i % 4u)] = input.ClipOfIndex[i];
        return RenderCommand::TryUploadBufferSubData(m_ClipTable->GetRHIHandle(), 0u, static_cast<u64>(m_ClipScratch.Num()) * sizeof(glm::uvec4), m_ClipScratch.GetData());
    }

    std::optional<bool> CrowdBodyCull::UploadOldRows(std::span<const InstanceData> members, u32 previousCount, bool sameOrder)
    {
        if (previousCount == 0u || sameOrder)
            return false;
        // Members came, went or changed rows: give each its old row plus one.
        // The common unchanged frame skips the walk and the upload.
        std::unordered_map<u64, u32> previousRows;
        previousRows.reserve(previousCount);
        for (u32 row = 0; row < previousCount; ++row)
            previousRows.emplace(m_PreviousIDs[static_cast<i32>(row)], row + 1u);
        TArray<u32> oldRows;
        oldRows.Reserve(static_cast<i32>(members.size()));
        for (const InstanceData& member : members)
        {
            const auto it = previousRows.find(member.StableID);
            oldRows.Add(it != previousRows.end() ? it->second : 0u);
        }
        if (!RenderCommand::TryUploadBufferSubData(m_OldRows->GetRHIHandle(), 0u, static_cast<u64>(oldRows.Num()) * sizeof(u32), oldRows.GetData()))
            return std::nullopt;
        return true;
    }

    bool CrowdBodyCull::Dispatch(const Input& input, const CrowdAnimationComponent& settings, CrowdStoreBuffer& store)
    {
        const auto dispatch = ScopedHeadlessProfiler::Zone("Crowd::CullDispatch");
        if (input.Members.empty() || input.Members.size() > kMaxMembers || input.Clips.empty() || input.ClipOfIndex.empty() || input.Parts.empty() ||
            input.BoneCount == 0u || input.BoneCount > UBOStructures::AnimationConstants::MAX_BONES || !std::isfinite(input.Now) || !std::isfinite(input.Previous))
            return false;
        if (!m_Shader)
            m_Shader = ComputeShader::Create("assets/shaders/compute/CrowdBodyCull.comp");
        if (!m_Shader || !m_Shader->IsValid())
            return false;
        const u32 count = static_cast<u32>(input.Members.size());
        const u32 parts = static_cast<u32>(input.Parts.size());
        const u32 clipBytes = static_cast<u32>((input.Clips.size() * kVectorsPerClip + (input.ClipOfIndex.size() + 3u) / 4u) * sizeof(glm::uvec4));
        if (!PrepareBuffers(count, parts, clipBytes))
            return false;

        const u64 frame = Renderer3D::GetPhysicalFrameSerial();
        store.BeginFrame(frame);
        // One list per tier with room for every member. Reserve them before
        // reading the store's bases: this is what may still move them, and it can
        // take away the tables the clips were prepared with.
        const u64 tables = store.TableGeneration();
        const u32 listRecords = (count + CrowdStoreBuffer::kListAlignment - 1u) / CrowdStoreBuffer::kListAlignment * CrowdStoreBuffer::kListAlignment;
        const auto lists = store.AllocateLists(listRecords * 3u);
        if (!lists)
            return false;
        for (u32 tier = 0; tier < m_ListStart.size(); ++tier)
            m_ListStart[tier] = *lists + tier * listRecords;
        m_Store = store.Handle();
        m_StoreRecords = store.Records();

        const u32 previousCount = !input.ResetHistory && frame == m_Frame + 1u ? static_cast<u32>(m_PreviousIDs.Num()) : 0u;
        const bool sameOrder = static_cast<u32>(m_PreviousIDs.Num()) == count &&
                               std::equal(input.Members.begin(), input.Members.end(), m_PreviousIDs.GetData(),
                                          [](const InstanceData& member, u64 id)
                                          { return member.StableID == id; });
        {
            const auto upload = ScopedHeadlessProfiler::Zone("Crowd::UploadMembers");
            if (!RenderCommand::TryUploadBufferSubData(m_Members->GetRHIHandle(), 0u, input.Members.size_bytes(), input.Members.data()))
                return false;
        }
        RendererProfiler::GetInstance().RecordCrowdInputBytes(input.Members.size_bytes());
        const auto moved = UploadOldRows(input.Members, previousCount, sameOrder);
        if (!moved || !UploadClips(input, store, store.TableGeneration() == tables))
            return false;
        TArray<DrawArgs> seeds;
        seeds.Reserve(static_cast<i32>(parts * 3u));
        for (const auto& ranges : input.Parts)
            for (const CrowdDrawRange& range : ranges)
                seeds.Add({ range.Count, 0u, range.FirstIndex, 0u, 0u });
        if (!RenderCommand::TryUploadBufferSubData(m_Args->GetRHIHandle(), 0u, static_cast<u64>(seeds.Num()) * sizeof(DrawArgs), seeds.GetData()))
            return false;

        BodyCullParams params{};
        // CPU clip convention (-w..w in z), relative to the render origin, as
        // CrowdCull: the same planes work on both backends and a frozen camera.
        const Frustum frustum(Renderer3D::GetCullViewProjectionRelative());
        for (sizet i = 0; i < params.Planes.size(); ++i)
        {
            const auto& plane = frustum.GetPlane(static_cast<Frustum::Planes>(i));
            params.Planes[i] = glm::vec4(plane.Normal, plane.Distance);
        }
        const auto& projection = Renderer3D::GetCullProjectionMatrix();
        const auto& view = Renderer3D::GetLODViewParams();
        const f32 farPixels = std::max(1.0f, settings.m_FarPixels);
        params.VisualSphere = input.VisualSphere;
        params.Origin = glm::vec4(Renderer3D::GetRenderOrigin(), Renderer3D::IsFrustumCullingEnabled() ? 1.0f : 0.0f);
        params.EyeScale = glm::vec4(Renderer3D::GetCullViewPositionRelative(), std::abs(projection[1][1]) * static_cast<f32>(view.ScreenHeight));
        params.Lod = { std::max(farPixels, settings.m_NearPixels), farPixels, std::clamp(settings.m_Hysteresis, 0.0f, 0.45f),
                       std::abs(projection[3][3]) > 0.5f ? 1.0f : 0.0f };
        params.Clock = { input.Now, input.Previous, input.Loop ? 1.0f : 0.0f, m_PreviousLoop ? 1.0f : 0.0f };
        params.Layout = { count, previousCount, *moved ? 1u : 0u, input.BoneCount };
        params.Lists = { m_ListStart[0], m_ListStart[1], m_ListStart[2], parts };
        m_ClipLookup = { static_cast<u32>(input.Clips.size()) * kVectorsPerClip, static_cast<u32>(input.ClipOfIndex.size()) };
        params.Clips = { m_ClipLookup.x, m_ClipLookup.y, CrowdCoarseIntervals, 0u };
        m_Parameters->SetData(&params, sizeof(params));
        m_Parameters->Bind();
        RenderCommand::BindStorageBuffer(kMembersSlot, m_Members->GetRHIHandle());
        RenderCommand::BindStorageBuffer(kListsSlot, m_Store);
        RenderCommand::BindStorageBuffer(kArgsSlot, m_Args->GetRHIHandle());
        RenderCommand::BindStorageBuffer(kClipTableSlot, m_ClipTable->GetRHIHandle());
        RenderCommand::BindStorageBuffer(kOldRowsSlot, m_OldRows->GetRHIHandle());
        RenderCommand::BindStorageBuffer(kPreviousHistorySlot, m_PreviousHistory->GetRHIHandle());
        RenderCommand::BindStorageBuffer(kNextHistorySlot, m_NextHistory->GetRHIHandle());
        CommandDispatch::InvalidateGPUSceneMaterialBinding(); // the material table also uses slot 17
        m_Shader->Bind();
        const u64 recorded = m_Shader->GetRecordedDispatchCount();
        RenderCommand::DispatchCompute((count + kGroupSize - 1u) / kGroupSize, 1u, 1u);
        if (RendererAPI::GetAPI() == RendererAPI::API::Vulkan && m_Shader->GetRecordedDispatchCount() == recorded)
            return false;
        RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage | MemoryBarrierFlags::Command | MemoryBarrierFlags::BufferUpdate);
        std::swap(m_PreviousHistory, m_NextHistory);
        if (!sameOrder)
        {
            m_PreviousIDs.SetNum(static_cast<i32>(count), EAllowShrinking::No);
            for (u32 row = 0; row < count; ++row)
                m_PreviousIDs[static_cast<i32>(row)] = input.Members[row].StableID;
        }
        m_Frame = frame;
        m_PreviousLoop = input.Loop;
        return true;
    }

    CrowdTierDraws CrowdBodyCull::Draws(u32 part) const
    {
        CrowdTierDraws draws;
        for (u32 tier = 0; tier < draws.Tiers.size(); ++tier)
        {
            const u64 offset = static_cast<u64>(m_ListStart[tier]) * sizeof(InstanceData);
            draws.Tiers[tier] = { m_Store, Indirect(), offset, static_cast<u64>(m_StoreRecords) * sizeof(InstanceData) - offset, ArgsOffsetBytes(part, tier) };
        }
        return draws;
    }
} // namespace OloEngine
