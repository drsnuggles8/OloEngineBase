#include "OloEnginePCH.h"
#include "OloEngine/Renderer/Crowd/CrowdShadowCaster.h"

#include "OloEngine/Renderer/CameraRelative.h"
#include "OloEngine/Renderer/Commands/CommandDispatch.h"
#include "OloEngine/Renderer/Debug/RendererMemoryReport.h"
#include "OloEngine/Renderer/Frustum.h"
#include "OloEngine/Renderer/MemoryBarrierFlags.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace OloEngine
{
    namespace
    {
        // The compute's bindings, all rebound on each dispatch (CrowdCull's
        // convention: the instance cull owns 15/16/17 while it runs and 21..26
        // are private to the fluid solver while its kernels run).
        constexpr u32 kMembersSlot = ShaderBindingLayout::SSBO_INSTANCE_CULL_INPUT; // 16
        constexpr u32 kTiersSlot = 25;
        constexpr u32 kPartsSlot = 22;
        constexpr u32 kRowsSlot = 21;
        constexpr u32 kArgsSlot = ShaderBindingLayout::SSBO_INSTANCE_DRAW_INDIRECT; // 17
        constexpr u32 kGroupSize = 128;
        static_assert(CrowdShadowCaster::kDrawParamsBinding == ShaderBindingLayout::UBO_USER_1);

        struct DrawArgs
        {
            u32 Count, InstanceCount, FirstIndex, BaseVertex, BaseInstance;
        };
        static_assert(sizeof(DrawArgs) == 20);

        struct alignas(16) ShadowCullParams
        {
            std::array<glm::vec4, CrowdShadowCaster::kMaxViews * 6> Planes;
            glm::vec4 Sphere;
            glm::vec4 Origin;
            glm::vec4 Clock;
            glm::uvec4 Layout;
            glm::uvec4 Views;
            glm::uvec4 Clips; // only CrowdBodyShadowCull.comp's block has it
        };
        static_assert(offsetof(ShadowCullParams, Sphere) == 384);
        static_assert(offsetof(ShadowCullParams, Clips) == 464);
        static_assert(sizeof(ShadowCullParams) == 480);
        [[nodiscard]] constexpr u32 ParamsBytes(bool store)
        {
            return static_cast<u32>(store ? sizeof(ShadowCullParams) : offsetof(ShadowCullParams, Clips));
        }

        Ref<StorageBuffer> MakeStorage(u32 bytes)
        {
            // GPU-written and GPU-read in the same frame: keep the persistent
            // address on Vulkan (see CrowdCull's MakeStorage).
            return StorageBuffer::TryCreate(bytes, StorageBuffer::kNoBinding, StorageBufferUsage::DynamicCopy);
        }
    } // namespace

    void CrowdShadowCaster::Set(const Members& members, TArray<Part>&& parts)
    {
        m_Members = members;
        m_Parts = std::move(parts);
        m_Culled = false;
    }

    RHI::ResourceHandle CrowdShadowCaster::Rows() const
    {
        return m_Rows ? m_Rows->GetRHIHandle() : RHI::ResourceHandle{};
    }

    RHI::ResourceHandle CrowdShadowCaster::Args() const
    {
        return m_Args ? m_Args->GetRHIHandle() : RHI::ResourceHandle{};
    }

    bool CrowdShadowCaster::Fail(const char* reason)
    {
        if (!m_WarnedFailure)
        {
            m_WarnedFailure = true;
            OLO_CORE_WARN("CrowdShadowCaster: {}, so {} crowd guests cast no shadow", reason, m_Members.Count);
        }
        return false;
    }

    bool CrowdShadowCaster::PrepareBuffers()
    {
        const u32 parts = static_cast<u32>(m_Parts.Num());
        const u32 commands = parts * kMaxViews * kLevels;
        const bool store = m_Members.UsesStore();
        const u32 lists = (store ? 1u : parts) * kMaxViews;
        const RendererMemoryOwnerScope allocationOwner("Crowd shadow cull buffers", MemoryLifetime::Pooled);
        if (m_Members.Count > m_RowsPerList || lists > m_RowLists || !m_Rows)
        {
            // Grow geometrically so a crowd filling up does not reallocate every frame.
            const u32 rowsPerList = std::max({ m_Members.Count, m_RowsPerList * 2u, 64u });
            const u32 rowLists = std::max(lists, m_RowLists);
            const u64 bytes = static_cast<u64>(rowsPerList) * rowLists * sizeof(glm::uvec4);
            if (bytes > std::numeric_limits<u32>::max())
                return false;
            auto rows = MakeStorage(static_cast<u32>(bytes));
            if (!rows)
                return false;
            m_Rows = std::move(rows);
            m_RowsPerList = rowsPerList;
            m_RowLists = rowLists;
        }
        if (parts > m_ArgsParts || !m_Args)
        {
            auto args = MakeStorage(commands * static_cast<u32>(sizeof(DrawArgs)));
            if (!args)
                return false;
            m_Args = std::move(args);
            m_ArgsParts = parts;
        }
        if (!store && (parts > m_PartTableParts || !m_PartTable))
        {
            auto table = MakeStorage(parts * 2u * static_cast<u32>(sizeof(glm::uvec4)));
            if (!table)
                return false;
            m_PartTable = std::move(table);
            m_PartTableParts = parts;
        }
        if (!m_Parameters)
            m_Parameters = store ? UniformBuffer::Create(ParamsBytes(true), ShaderBindingLayout::UBO_INSTANCE_CULL, "CrowdBodyShadowInstanceCullParams")
                                 : UniformBuffer::Create(ParamsBytes(false), ShaderBindingLayout::UBO_INSTANCE_CULL, "CrowdShadowInstanceCullParams");
        return m_Parameters != nullptr;
    }

    bool CrowdShadowCaster::Cull(std::span<const glm::mat4> worldViewProjections, const glm::vec3& renderOrigin)
    {
        m_Culled = false;
        const u32 views = static_cast<u32>(std::min<sizet>(worldViewProjections.size(), kMaxViews));
        const bool store = m_Members.UsesStore();
        if (views == 0u || m_Parts.IsEmpty() || m_Members.Count == 0u || !m_Members.Records.IsValid() || !m_Members.Tiers.IsValid() ||
            (store ? !m_Members.Clips.IsValid() : m_Members.FrameCount < 2u) || m_Members.BoneCount == 0u || !std::isfinite(m_Members.Clock))
            return false;
        if (!m_Shader)
            m_Shader = ComputeShader::Create(store ? "assets/shaders/compute/CrowdBodyShadowCull.comp" : "assets/shaders/compute/CrowdShadowCull.comp");
        if (!m_Shader || !m_Shader->IsValid())
            return Fail("the CrowdShadowCull program is not valid");
        if (!PrepareBuffers())
            return Fail("its cull buffers could not be allocated");

        // A second cull in one frame (the atlas after the cascades, the next
        // batch of a region, a VSM level) rewrites the args and rows the
        // previous view's draws read.
        const u64 frame = Renderer3D::GetPhysicalFrameSerial();
        if (m_CullFrame == frame)
            RenderCommand::MemoryBarrier(MemoryBarrierFlags::Command | MemoryBarrierFlags::ShaderStorage | MemoryBarrierFlags::BufferUpdate |
                                         MemoryBarrierFlags::VertexAttribArray);
        m_CullFrame = frame;

        const u32 parts = static_cast<u32>(m_Parts.Num());
        TArray<DrawArgs> seeds;
        seeds.SetNum(static_cast<i32>(parts * kMaxViews * kLevels));
        TArray<glm::uvec4> table;
        table.SetNum(static_cast<i32>(parts * 2u));
        for (u32 part = 0; part < parts; ++part)
        {
            const auto& entry = m_Parts[static_cast<i32>(part)];
            table[static_cast<i32>(part * 2u)] = glm::uvec4(entry.Cull ? entry.Cull->PaletteStart() : 0u, 0u, 0u, 0u);
            table[static_cast<i32>(part * 2u + 1u)] = entry.Cull ? entry.Cull->VertexFrameStrides() : glm::uvec4(0u);
            for (u32 slot = 0; slot < kMaxViews; ++slot)
                for (u32 level = 0; level < kLevels; ++level)
                {
                    const auto& mesh = entry.Meshes[level];
                    seeds[static_cast<i32>(ArgsOffsetBytes(part, slot, level) / sizeof(DrawArgs))] =
                        DrawArgs{ mesh ? mesh->GetIndexCount() : 0u, 0u, mesh ? mesh->GetBaseIndex() : 0u, 0u, 0u };
                }
        }
        if (!RenderCommand::TryUploadBufferSubData(m_Args->GetRHIHandle(), 0u, static_cast<u32>(seeds.Num() * sizeof(DrawArgs)), seeds.GetData()) ||
            (!store && !RenderCommand::TryUploadBufferSubData(m_PartTable->GetRHIHandle(), 0u, static_cast<u32>(table.Num() * sizeof(glm::uvec4)), table.GetData())))
            return Fail("its draw arguments could not be uploaded");

        ShadowCullParams params{};
        for (u32 view = 0; view < views; ++view)
        {
            // CPU clip convention (-w..w in z), render-origin relative, as the
            // camera's crowd cull and ShadowRenderPass::ShouldCull use.
            const Frustum frustum(MakeViewProjectionRelative(worldViewProjections[view], renderOrigin));
            for (u32 plane = 0; plane < 6u; ++plane)
            {
                const auto& p = frustum.GetPlane(static_cast<Frustum::Planes>(plane));
                params.Planes[view * 6u + plane] = glm::vec4(p.Normal, p.Distance);
            }
        }
        params.Sphere = m_Members.Sphere;
        params.Origin = glm::vec4(renderOrigin, 0.0f);
        params.Clock = glm::vec4(m_Members.Clock, m_Members.Loop ? 1.0f : 0.0f, 0.0f, 0.0f);
        params.Layout = glm::uvec4(m_Members.Count, m_RowsPerList, store ? CrowdCoarseIntervals : m_Members.FrameCount, m_Members.BoneCount);
        params.Views = glm::uvec4(views, kMaxViews, parts, store ? 0u : CrowdCoarseIntervals);
        params.Clips = glm::uvec4(m_Members.ClipLookup, 0u, 0u);
        m_Parameters->SetData(&params, ParamsBytes(store));
        m_Parameters->Bind();
        RenderCommand::BindStorageBuffer(kMembersSlot, m_Members.Records);
        RenderCommand::BindStorageBuffer(kTiersSlot, m_Members.Tiers);
        RenderCommand::BindStorageBuffer(kPartsSlot, store ? m_Members.Clips : m_PartTable->GetRHIHandle());
        RenderCommand::BindStorageBuffer(kRowsSlot, m_Rows->GetRHIHandle());
        RenderCommand::BindStorageBuffer(kArgsSlot, m_Args->GetRHIHandle());
        CommandDispatch::InvalidateGPUSceneMaterialBinding(); // the material table also uses slot 17
        m_Shader->Bind();
        const u64 recorded = m_Shader->GetRecordedDispatchCount();
        RenderCommand::DispatchCompute((m_Members.Count + kGroupSize - 1u) / kGroupSize, store ? 1u : parts, 1u);
        if (RendererAPI::GetAPI() == RendererAPI::API::Vulkan && m_Shader->GetRecordedDispatchCount() == recorded)
            return Fail("the shadow cull dispatch was not recorded");
        // BufferUpdate: rows and arguments are also read back (the L4 cull
        // contract), as the camera cull's are.
        RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage | MemoryBarrierFlags::Command | MemoryBarrierFlags::VertexAttribArray |
                                     MemoryBarrierFlags::BufferUpdate);
        m_Culled = true;
        m_WarnedFailure = false;
        return true;
    }

    u32 CrowdShadowCaster::Draw(u32 slot, UniformBuffer& drawParams) const
    {
        if (!m_Culled || slot >= kMaxViews)
            return 0;
        u32 draws = 0;
        bool cullingDisabled = false;
        const bool store = m_Members.UsesStore();
        RenderCommand::BindStorageBuffer(ShaderBindingLayout::SSBO_INSTANCE_CULL_INPUT, m_Members.Records);
        RenderCommand::BindStorageBuffer(kRowsSlot, m_Rows->GetRHIHandle());
        for (u32 part = 0; part < static_cast<u32>(m_Parts.Num()); ++part)
        {
            const auto& entry = m_Parts[static_cast<i32>(part)];
            if (!entry.Cull && !store)
                continue;
            if (entry.TwoSided != cullingDisabled)
            {
                // Two-sided parts cast with culling off (issue #650), the rest
                // with the pass's front-face cull.
                if (entry.TwoSided)
                    RenderCommand::DisableCulling();
                else
                {
                    RenderCommand::EnableCulling();
                    RenderCommand::FrontCull();
                }
                cullingDisabled = entry.TwoSided;
            }
            for (u32 level = 0; level < kLevels; ++level)
            {
                const auto& mesh = entry.Meshes[level];
                if (!mesh || !mesh->GetVertexArray())
                    continue;
                const glm::uvec2 first = FirstRow(store ? 0u : part, slot, level, m_RowsPerList);
                const glm::uvec4 block(first.x, first.y, 0u, 0u);
                drawParams.SetData(&block, sizeof(block));
                drawParams.Bind();
                // What the pose addresses point into: the pose store, or the clip
                // palette in the tail of the camera cull's tier output (mid level:
                // tier 1, far: tier 2).
                RenderCommand::BindStorageBuffer(ShaderBindingLayout::SSBO_INSTANCE_DATA, store ? m_Members.Store : entry.Cull->Instances(level + 1u));
                // BindVertexArrayRaw, not VertexArray::Bind(), which is a no-op
                // on Vulkan (see FoliageRenderer's indirect shadow draw).
                RenderCommand::BindVertexArrayRaw(mesh->GetVertexArray()->GetRHIHandle());
                RenderCommand::DrawBoundElementsIndirect(m_Args->GetRHIHandle(), RHI::PrimitiveTopology::TriangleList,
                                                         ArgsOffsetBytes(part, slot, level));
                ++draws;
            }
        }
        if (cullingDisabled)
        {
            RenderCommand::EnableCulling();
            RenderCommand::FrontCull();
        }
        return draws;
    }
} // namespace OloEngine
