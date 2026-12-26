#include "OloEnginePCH.h"
#include "OloEngine/Terrain/TerrainGPUQuadtree.h"

#include "OloEngine/Renderer/Buffer.h"
#include "OloEngine/Renderer/ComputeShader.h"
#include "OloEngine/Renderer/MemoryBarrierFlags.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"
#include "OloEngine/Renderer/StorageBuffer.h"
#include "OloEngine/Renderer/UniformBuffer.h"
#include "OloEngine/Renderer/VertexArray.h"
#include "OloEngine/Terrain/TerrainLodMetric.h"
#include "OloEngine/Terrain/TerrainVertex.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <utility>

namespace OloEngine
{
    namespace
    {
        // Must match TerrainNodeSelect.comp / TerrainSeamMap.comp — and
        // TerrainCullArgs.comp, which is where the division actually happens
        // (it turns a node count into a group count without asking the CPU).
        constexpr u32 kSelectWorkgroupSize = 64;
        static_assert(kSelectWorkgroupSize == 64,
                      "TerrainCullArgs.comp hard-codes /64 when writing the dispatch arguments");
        // Must match TerrainLODMap.comp's local_size_x/y.
        constexpr u32 kLODMapWorkgroupSize = 8;

        // How often PollOverflow() is allowed to do its GPU->CPU read. Once
        // every few seconds is plenty for a diagnostic, and anything tighter
        // reintroduces the stall this class removes.
        constexpr u32 kOverflowPollInterval = 240;

        // C++ twin of TerrainCullState in include/TerrainCullParams.glsl. The
        // byte offsets of the two uvec3 members are passed straight to
        // DispatchComputeIndirect, so they are part of the contract, not an
        // implementation detail.
        struct TerrainGpuCullState
        {
            u32 PendingCount = 0;
            u32 NextCount = 0;
            u32 VisibleCount = 0;
            u32 OverflowFlags = 0;
            u32 SelectDispatchX = 0;
            u32 SelectDispatchY = 0;
            u32 SelectDispatchZ = 0;
            u32 Pad0 = 0;
            u32 SeamDispatchX = 0;
            u32 SeamDispatchY = 0;
            u32 SeamDispatchZ = 0;
            u32 Pad1 = 0;
        };
        static_assert(sizeof(TerrainGpuCullState) == 48, "TerrainGpuCullState must match the std430 TerrainCullState block");
        static_assert(offsetof(TerrainGpuCullState, SelectDispatchX) == 16, "SelectDispatch offset is part of the DispatchComputeIndirect contract");
        static_assert(offsetof(TerrainGpuCullState, SeamDispatchX) == 32, "SeamDispatch offset is part of the DispatchComputeIndirect contract");

        constexpr u32 kSelectDispatchOffset = 16;
        constexpr u32 kSeamDispatchOffset = 32;

        constexpr u32 kOverflowNodes = 1u;
        constexpr u32 kOverflowVisible = 2u;

        // Just the OverflowFlags word — the only thing the CPU ever wants back
        // out of the cull state.
        constexpr u64 kOverflowStagingBytes = sizeof(u32);

        // DrawElementsIndirectCommand padded to the std430 block in
        // TerrainCullArgs.comp (5 live fields + 3 pad uints).
        struct TerrainDrawArgsPOD
        {
            u32 Count = 0;
            u32 InstanceCount = 0;
            u32 FirstIndex = 0;
            u32 BaseVertex = 0;
            u32 BaseInstance = 0;
            u32 Pad0 = 0;
            u32 Pad1 = 0;
            u32 Pad2 = 0;
        };
        static_assert(sizeof(TerrainDrawArgsPOD) == 32, "TerrainDrawArgsPOD must match the std430 TerrainDrawArgs block");

        // The shared unit-space patch grid. Process-wide because it carries no
        // terrain-specific data — every visible node of every terrain instances
        // the same [0,1]^2 topology and derives its world rect in the vertex
        // stage from the node coord.
        Ref<VertexArray> s_PatchMesh;
        u32 s_PatchIndexCount = 0;

        // The LOD kernels every quadtree binds (see PreloadShaders).
        struct SharedKernels
        {
            Ref<ComputeShader> Select;
            Ref<ComputeShader> Args;
            Ref<ComputeShader> LODMap;
            Ref<ComputeShader> Seam;
        };
        SharedKernels s_Kernels;

        void BuildSharedPatchMesh()
        {
            constexpr u32 K = TerrainGPUQuadtree::kPatchGridResolution;
            constexpr u32 vertsPerSide = K + 1;

            TArray<TerrainVertex> vertices;
            vertices.Reserve(static_cast<sizet>(vertsPerSide) * vertsPerSide);
            for (u32 z = 0; z < vertsPerSide; ++z)
            {
                for (u32 x = 0; x < vertsPerSide; ++x)
                {
                    const f32 u = static_cast<f32>(x) / static_cast<f32>(K);
                    const f32 v = static_cast<f32>(z) / static_cast<f32>(K);
                    // Position.xz IS the unit grid coordinate: the vertex stage
                    // rounds it back to an integer grid index to apply the seam
                    // snapping, so it must reproduce x/K exactly. Y is unused —
                    // the tess_eval stage displaces from the heightmap.
                    vertices.Emplace(glm::vec3(u, 0.0f, v), glm::vec2(u, v), glm::vec3(0.0f, 1.0f, 0.0f));
                }
            }

            TArray<u32> indices = TerrainGPUQuadtree::PatchIndices();

            s_PatchMesh = VertexArray::Create();
            auto vbo = VertexBuffer::Create(vertices.GetData(), static_cast<u32>(vertices.Num() * sizeof(TerrainVertex)));
            vbo->SetLayout(TerrainVertex::GetLayout());
            s_PatchMesh->AddVertexBuffer(vbo);

            auto ibo = IndexBuffer::Create(indices.GetData(), static_cast<u32>(indices.Num()));
            s_PatchMesh->SetIndexBuffer(ibo);
            s_PatchIndexCount = static_cast<u32>(indices.Num());
        }
    } // namespace

    TerrainGPUQuadtree::TerrainGPUQuadtree() = default;

    TerrainGPUQuadtree::~TerrainGPUQuadtree()
    {
        // The overflow staging buffer is a raw handle, so unlike the
        // Ref<StorageBuffer> members beside it nothing frees it on its own.
        // Same reasoning — and the same deferred-deletion path — as
        // TerrainGPUPicker::~TerrainGPUPicker releasing its readback ring.
        if (m_OverflowStaging.IsValid())
        {
            RenderCommand::DeleteBuffer(m_OverflowStaging);
            m_OverflowStaging = RHI::NullResource;
        }
    }

    u32 TerrainGPUQuadtree::TotalNodeCount(u32 maxDepth)
    {
        // sum(4^i, i = 0..maxDepth) == (4^(maxDepth+1) - 1) / 3
        u32 total = 0;
        for (u32 level = 0; level <= maxDepth; ++level)
        {
            total += 1u << (2u * level);
        }
        return total;
    }

    u32 TerrainGPUQuadtree::LevelOffset(u32 level)
    {
        return ((1u << (2u * level)) - 1u) / 3u;
    }

    u32 TerrainGPUQuadtree::PackNode(u32 level, u32 nx, u32 ny)
    {
        return (level << 28u) | ((ny & 0x3FFFu) << 14u) | (nx & 0x3FFFu);
    }

    TArray<u32> TerrainGPUQuadtree::PatchIndices()
    {
        constexpr u32 K = kPatchGridResolution;
        constexpr u32 vertsPerSide = K + 1;

        TArray<u32> indices;
        indices.Reserve(static_cast<sizet>(K) * K * 6);
        for (u32 z = 0; z < K; ++z)
        {
            for (u32 x = 0; x < K; ++x)
            {
                const u32 topLeft = z * vertsPerSide + x;
                const u32 topRight = topLeft + 1;
                const u32 bottomLeft = (z + 1) * vertsPerSide + x;
                const u32 bottomRight = bottomLeft + 1;

                // Same winding as TerrainChunk::BuildGeometry — the tess_eval
                // stage declares `ccw`, so a flipped patch here would be
                // back-face culled and the terrain would vanish.
                indices.Add(topLeft);
                indices.Add(bottomLeft);
                indices.Add(topRight);

                indices.Add(topRight);
                indices.Add(bottomLeft);
                indices.Add(bottomRight);
            }
        }
        return indices;
    }

    const Ref<VertexArray>& TerrainGPUQuadtree::GetSharedPatchMesh()
    {
        if (!s_PatchMesh)
        {
            BuildSharedPatchMesh();
        }
        return s_PatchMesh;
    }

    u32 TerrainGPUQuadtree::GetSharedPatchIndexCount()
    {
        if (!s_PatchMesh)
        {
            BuildSharedPatchMesh();
        }
        return s_PatchIndexCount;
    }

    void TerrainGPUQuadtree::ReleaseSharedPatchMesh()
    {
        s_PatchMesh = nullptr;
        s_PatchIndexCount = 0;
    }

    RHI::ResourceHandle TerrainGPUQuadtree::GetDrawArgsHandle() const
    {
        return m_DrawArgsBuffer ? m_DrawArgsBuffer->GetRHIHandle() : RHI::ResourceHandle{};
    }

    RHI::ResourceHandle TerrainGPUQuadtree::GetVisibleNodesHandle() const
    {
        return m_VisibleNodes ? m_VisibleNodes->GetRHIHandle() : RHI::ResourceHandle{};
    }

    RHI::ResourceHandle TerrainGPUQuadtree::GetNodeBoundsHandle() const
    {
        return m_NodeBoundsBuffer ? m_NodeBoundsBuffer->GetRHIHandle() : RHI::ResourceHandle{};
    }

    u32 TerrainGPUQuadtree::PreloadShaders()
    {
        // An entry that failed is created again, so a quadtree built after the
        // kernel was fixed retries it, as each did when it owned its own.
        const auto ensure = [](Ref<ComputeShader>& kernel, const char* path) -> u32
        {
            if (!kernel || !kernel->IsValid())
                kernel = ComputeShader::Create(path);
            return kernel && kernel->IsValid() ? 1u : 0u;
        };
        return ensure(s_Kernels.Select, "assets/shaders/compute/TerrainNodeSelect.comp") +
               ensure(s_Kernels.Args, "assets/shaders/compute/TerrainCullArgs.comp") +
               ensure(s_Kernels.LODMap, "assets/shaders/compute/TerrainLODMap.comp") +
               ensure(s_Kernels.Seam, "assets/shaders/compute/TerrainSeamMap.comp");
    }

    void TerrainGPUQuadtree::ReleaseSharedShaders()
    {
        s_Kernels = {};
    }

    void TerrainGPUQuadtree::EnsureShaders()
    {
        if (m_ShadersLoaded || m_ShaderLoadFailed)
        {
            return;
        }

        // Normally created at renderer init; a quadtree built without one (a
        // test, a tool) creates them here.
        (void)PreloadShaders();
        m_SelectShader = s_Kernels.Select;
        m_ArgsShader = s_Kernels.Args;
        m_LODMapShader = s_Kernels.LODMap;
        m_SeamShader = s_Kernels.Seam;

        const bool ok = m_SelectShader && m_SelectShader->IsValid() &&
                        m_ArgsShader && m_ArgsShader->IsValid() &&
                        m_LODMapShader && m_LODMapShader->IsValid() &&
                        m_SeamShader && m_SeamShader->IsValid();
        if (!ok)
        {
            // Non-fatal: the caller keeps the CPU quadtree path, which still
            // produces a correct (if slower) frame.
            OLO_CORE_ERROR("TerrainGPUQuadtree: compute shader load failed — falling back to the CPU LOD path");
            m_ShaderLoadFailed = true;
            return;
        }
        m_ShadersLoaded = true;
    }

    bool TerrainGPUQuadtree::EnsureBuffers(u32 maxDepth)
    {
        const u32 totalNodes = TotalNodeCount(maxDepth);
        const u32 lodMapResolution = 1u << maxDepth;
        // The worst case for one level is 4^maxDepth nodes, but a camera never
        // splits the whole tree; cap and let the overflow flag report it.
        const u32 nodeListCapacity = std::min(1u << (2u * maxDepth), kMaxNodeListEntries);

        const bool shapeUnchanged = m_MaxDepth == maxDepth && m_NodeBoundsBuffer &&
                                    m_TotalNodes == totalNodes && m_NodeListCapacity == nodeListCapacity;
        if (shapeUnchanged)
        {
            return true;
        }

        using SBL = ShaderBindingLayout;
        m_NodeBoundsBuffer = StorageBuffer::Create(totalNodes * static_cast<u32>(sizeof(glm::vec2)),
                                                   SBL::SSBO_TERRAIN_NODE_BOUNDS, StorageBufferUsage::DynamicDraw);
        m_NodeListA = StorageBuffer::Create(nodeListCapacity * static_cast<u32>(sizeof(u32)),
                                            SBL::SSBO_TERRAIN_NODE_LIST_IN, StorageBufferUsage::DynamicCopy);
        m_NodeListB = StorageBuffer::Create(nodeListCapacity * static_cast<u32>(sizeof(u32)),
                                            SBL::SSBO_TERRAIN_NODE_LIST_OUT, StorageBufferUsage::DynamicCopy);
        m_CullStateBuffer = StorageBuffer::Create(static_cast<u32>(sizeof(TerrainGpuCullState)),
                                                  SBL::SSBO_TERRAIN_CULL_STATE, StorageBufferUsage::DynamicCopy);
        m_VisibleNodes = StorageBuffer::Create(kMaxVisibleNodes * static_cast<u32>(sizeof(glm::uvec2)),
                                               SBL::SSBO_TERRAIN_VISIBLE_NODES, StorageBufferUsage::DynamicCopy);
        m_SplitMap = StorageBuffer::Create(totalNodes * static_cast<u32>(sizeof(u32)),
                                           SBL::SSBO_TERRAIN_SPLIT_MAP, StorageBufferUsage::DynamicCopy);
        m_LODMap = StorageBuffer::Create(lodMapResolution * lodMapResolution * static_cast<u32>(sizeof(u32)),
                                         SBL::SSBO_TERRAIN_LOD_MAP, StorageBufferUsage::DynamicCopy);
        m_DrawArgsBuffer = StorageBuffer::Create(static_cast<u32>(sizeof(TerrainDrawArgsPOD)),
                                                 SBL::SSBO_TERRAIN_DRAW_ARGS, StorageBufferUsage::DynamicCopy);

        if (!m_NodeBoundsBuffer || !m_NodeListA || !m_NodeListB || !m_CullStateBuffer ||
            !m_VisibleNodes || !m_SplitMap || !m_LODMap || !m_DrawArgsBuffer)
        {
            OLO_CORE_ERROR("TerrainGPUQuadtree: GPU buffer allocation failed for depth {}", maxDepth);
            m_NodeBoundsBuffer = nullptr;
            return false;
        }

        // Seed the draw args with the patch index count so a draw issued before
        // the first Dispatch() reads instanceCount 0 rather than uninitialised
        // memory (it would draw garbage patches for exactly one frame).
        TerrainDrawArgsPOD seed{};
        seed.Count = GetSharedPatchIndexCount();
        m_DrawArgsBuffer->SetData(&seed, static_cast<u32>(sizeof(seed)), 0);

        m_MaxDepth = maxDepth;
        m_TotalNodes = totalNodes;
        m_NodeListCapacity = nodeListCapacity;
        m_LODMapResolution = lodMapResolution;
        return true;
    }

    void TerrainGPUQuadtree::Build(const TArray<glm::vec2>& nodeMinMaxY, u32 maxDepth,
                                   f32 worldSizeX, f32 worldSizeZ)
    {
        OLO_PROFILE_FUNCTION();

        m_HasDispatched = false;
        m_OverflowWarned = false;
        // A copy outstanding across a rebuild would report the OLD tree's
        // overflow against the new one's capacities — a warning that is stale
        // rather than wrong, which is the harder kind to disbelieve.
        m_OverflowCopyPending = false;
        m_FramesSinceOverflowPoll = 0;

        if (maxDepth == 0 || maxDepth > kMaxDepth)
        {
            OLO_CORE_WARN("TerrainGPUQuadtree::Build: depth {} outside [1, {}] — GPU LOD disabled", maxDepth, kMaxDepth);
            m_MaxDepth = 0;
            m_NodeBoundsBuffer = nullptr;
            return;
        }

        const u32 expected = TotalNodeCount(maxDepth);
        if (nodeMinMaxY.Num() != expected)
        {
            OLO_CORE_ERROR("TerrainGPUQuadtree::Build: node pyramid has {} entries, expected {} for depth {}",
                           nodeMinMaxY.Num(), expected, maxDepth);
            m_MaxDepth = 0;
            m_NodeBoundsBuffer = nullptr;
            return;
        }

        if (!EnsureBuffers(maxDepth))
        {
            m_MaxDepth = 0;
            return;
        }

        m_WorldSizeX = worldSizeX;
        m_WorldSizeZ = worldSizeZ;
        m_NodeBoundsBuffer->SetData(nodeMinMaxY.GetData(),
                                    static_cast<u32>(nodeMinMaxY.Num() * sizeof(glm::vec2)), 0);
    }

    void TerrainGPUQuadtree::UploadCullParams(const CullInputs& inputs)
    {
        UBOStructures::TerrainCullUBO params{};

        // Order must match Frustum::Planes — the shader indexes 0..5 blindly.
        using enum Frustum::Planes;
        constexpr std::array<Frustum::Planes, 6> kOrder = { Near, Far, Left, Right, Top, Bottom };
        for (sizet i = 0; i < kOrder.size(); ++i)
        {
            const Plane& plane = inputs.ViewFrustum.GetPlane(kOrder[i]);
            params.FrustumPlanes[i] = glm::vec4(plane.Normal, plane.Distance);
        }

        // The scale TerrainQuadtree::CalculateScreenSpaceError uses, from the
        // same function, so the two paths cannot disagree by a rounding step.
        // It already carries the division by the node's quads per edge: the
        // kernel multiplies a node's extent by it and gets one quad's pixels.
        static_assert(kPatchGridResolution == TerrainLodMetric::kNodeQuads,
                      "the patch grid and the LOD metric must agree on a node's quads per edge");
        const f32 projScale = TerrainLodMetric::QuadProjectionScale(inputs.ViewProjection, inputs.ViewportHeight);
        params.CameraAndProjScale = glm::vec4(inputs.CameraPos, projScale);
        params.SizeAndTarget = glm::vec4(m_WorldSizeX, m_WorldSizeZ, inputs.TargetTriangleSize, inputs.ContinuousLod ? 1.0f : 0.0f);
        params.LevelParams = glm::uvec4(m_MaxDepth, kMaxVisibleNodes, kPatchGridResolution, kMaxSeamDelta);
        params.BufferParams = glm::uvec4(m_NodeListCapacity, m_LODMapResolution, m_TotalNodes,
                                         GetSharedPatchIndexCount());

        if (!m_CullParamsUBO)
        {
            m_CullParamsUBO = UniformBuffer::Create(UBOStructures::TerrainCullUBO::GetSize(),
                                                    ShaderBindingLayout::UBO_TERRAIN_CULL);
        }
        // Upload then bind, in that order: on the Vulkan route every SetData
        // mints a fresh arena address, so a Bind() hoisted above the upload
        // would publish the previous frame's allocation (ADR 0011 §4).
        m_CullParamsUBO->SetData(&params, UBOStructures::TerrainCullUBO::GetSize());
        m_CullParamsUBO->Bind();
    }

    bool TerrainGPUQuadtree::Dispatch(const CullInputs& inputs)
    {
        OLO_PROFILE_FUNCTION();

        if (!IsBuilt())
        {
            return false;
        }

        EnsureShaders();
        if (!m_ShadersLoaded)
        {
            return false;
        }

        // The patch mesh has to exist before the args kernel writes its index
        // count into the draw command.
        GetSharedPatchIndexCount();

        UploadCullParams(inputs);

        // Reset the persistent state. Level 0 has exactly one node (the root),
        // so the first dispatch is direct — every later level's group count is
        // written by TerrainCullArgs.comp and read back through
        // DispatchComputeIndirect without a CPU round trip.
        TerrainGpuCullState state{};
        state.PendingCount = 1;
        state.SelectDispatchX = 1;
        state.SelectDispatchY = 1;
        state.SelectDispatchZ = 1;
        state.SeamDispatchY = 1;
        state.SeamDispatchZ = 1;
        m_CullStateBuffer->SetData(&state, static_cast<u32>(sizeof(state)), 0);

        const u32 rootNode = PackNode(0, 0, 0);
        m_NodeListA->SetData(&rootNode, static_cast<u32>(sizeof(rootNode)), 0);

        // A stale split flag would make the LOD map descend past a node that did
        // not split this frame, so the whole map must start clean.
        m_SplitMap->ClearData();

        using SBL = ShaderBindingLayout;
        RenderCommand::BindStorageBuffer(SBL::SSBO_TERRAIN_NODE_BOUNDS, m_NodeBoundsBuffer->GetRHIHandle());
        RenderCommand::BindStorageBuffer(SBL::SSBO_TERRAIN_CULL_STATE, m_CullStateBuffer->GetRHIHandle());
        RenderCommand::BindStorageBuffer(SBL::SSBO_TERRAIN_VISIBLE_NODES, m_VisibleNodes->GetRHIHandle());
        RenderCommand::BindStorageBuffer(SBL::SSBO_TERRAIN_SPLIT_MAP, m_SplitMap->GetRHIHandle());
        RenderCommand::BindStorageBuffer(SBL::SSBO_TERRAIN_LOD_MAP, m_LODMap->GetRHIHandle());
        RenderCommand::BindStorageBuffer(SBL::SSBO_TERRAIN_DRAW_ARGS, m_DrawArgsBuffer->GetRHIHandle());

        StorageBuffer* listIn = m_NodeListA.get();
        StorageBuffer* listOut = m_NodeListB.get();

        for (u32 level = 0; level <= m_MaxDepth; ++level)
        {
            RenderCommand::BindStorageBuffer(SBL::SSBO_TERRAIN_NODE_LIST_IN, listIn->GetRHIHandle());
            RenderCommand::BindStorageBuffer(SBL::SSBO_TERRAIN_NODE_LIST_OUT, listOut->GetRHIHandle());

            m_SelectShader->Bind();
            if (level == 0)
            {
                RenderCommand::DispatchCompute(1, 1, 1);
            }
            else
            {
                RenderCommand::DispatchComputeIndirect(m_CullStateBuffer->GetRHIHandle(), kSelectDispatchOffset);
            }
            // The args kernel reads the counters this dispatch atomically bumped.
            RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage);

            m_ArgsShader->Bind();
            RenderCommand::DispatchCompute(1, 1, 1);
            // Command: the next iteration's DispatchComputeIndirect (and, on the
            // last pass, glDrawElementsIndirect) sources its arguments from the
            // buffer this kernel just wrote.
            RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage | MemoryBarrierFlags::Command);

            std::swap(listIn, listOut);
        }

        // Split map -> per-texel selected level.
        m_LODMapShader->Bind();
        const u32 lodGroups = (m_LODMapResolution + kLODMapWorkgroupSize - 1) / kLODMapWorkgroupSize;
        RenderCommand::DispatchCompute(lodGroups, lodGroups, 1);
        RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage);

        // Per-visible-node seam deltas, dispatched from the GPU's own count.
        m_SeamShader->Bind();
        RenderCommand::DispatchComputeIndirect(m_CullStateBuffer->GetRHIHandle(), kSeamDispatchOffset);
        // ShaderStorage for the vertex stage's read of the node list, Command
        // for glDrawElementsIndirect's read of the draw arguments.
        RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage | MemoryBarrierFlags::Command);

        m_HasDispatched = true;
        PollOverflow();
        return true;
    }

    void TerrainGPUQuadtree::PollOverflow()
    {
        // Staged, never read in place. m_CullStateBuffer is GL_DYNAMIC_COPY and
        // has to stay that way: the compute passes atomically write it AND
        // DispatchComputeIndirect reads it twice per frame as the
        // GL_DISPATCH_INDIRECT_BUFFER, so it must live in video memory. A CPU
        // glGetNamedBufferSubData straight off it makes NVIDIA log "CPU is
        // consuming buffer object data ... inconsistent with this usage pattern"
        // (131188) and then migrate the buffer VIDEO -> HOST (131186) — which
        // does not just cost this one 4-byte read, it permanently slows every
        // atomic the select/args/seam passes do against it, every frame, for the
        // life of the buffer. Same trap, same fix, as
        // ShaderDebugDraw::StageStatsForReadback, VirtualMeshRegistry::
        // ReadFrameCullStats, and TerrainGPUPicker's own result ring.
        //
        // So: one call issues a GPU-side copy into a DeviceToHost staging
        // buffer, a LATER call reads that. The flags are then a frame or more
        // stale and the read never blocks on this frame's GPU work, which for a
        // warn-once diagnostic costs nothing. See
        // docs/agent-rules/gpu-readback-stats-channel.md.
        if (m_OverflowWarned || !m_CullStateBuffer)
        {
            return;
        }

        u32 flags = 0;
        if (m_OverflowCopyPending)
        {
            // The copy was issued on an earlier frame, so by now a SwapBuffers
            // flush has retired it and this read finds the bytes already there.
            m_OverflowCopyPending = false;
            RenderCommand::ReadBufferSubData(m_OverflowStaging, 0, kOverflowStagingBytes, &flags);
        }

        if (flags == 0)
        {
            if (++m_FramesSinceOverflowPoll < kOverflowPollInterval)
            {
                return;
            }
            m_FramesSinceOverflowPoll = 0;

            if (!m_OverflowStaging.IsValid())
            {
                m_OverflowStaging = RenderCommand::CreateBufferHandle();
                RenderCommand::AllocateBufferStorage(m_OverflowStaging, kOverflowStagingBytes,
                                                     RHI::MemoryResidency::DeviceToHost);
            }
            if (m_OverflowStaging.IsValid())
            {
                // The select pass set these bits with a SHADER atomic; the copy
                // below is a buffer-update client and needs its own barrier
                // class. Dispatch() already issued ShaderStorage | Command for
                // the vertex stage and the indirect draw, and neither of those
                // orders a glCopyNamedBufferSubData against the atomics — so
                // BufferUpdate has to be added here or the copy reads a value
                // that is right most of the time. Same pairing as
                // TerrainGPUPicker::CaptureResult.
                RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage | MemoryBarrierFlags::BufferUpdate);
                RenderCommand::CopyBufferSubData(m_CullStateBuffer->GetRHIHandle(), m_OverflowStaging,
                                                 static_cast<u64>(offsetof(TerrainGpuCullState, OverflowFlags)), 0,
                                                 kOverflowStagingBytes);
                m_OverflowCopyPending = true;
            }
            return;
        }

        // Warn once — a persistent overflow would otherwise spam every poll, and
        // the fix (raise the caps or lower the depth) is a one-time decision.
        m_OverflowWarned = true;
        if ((flags & kOverflowNodes) != 0)
        {
            OLO_CORE_WARN("TerrainGPUQuadtree: per-level node list overflowed {} entries — some terrain nodes were dropped. "
                          "Lower the quadtree depth or raise kMaxNodeListEntries.",
                          m_NodeListCapacity);
        }
        if ((flags & kOverflowVisible) != 0)
        {
            OLO_CORE_WARN("TerrainGPUQuadtree: visible node list overflowed {} entries — some terrain patches were dropped. "
                          "Raise the target triangle size or kMaxVisibleNodes.",
                          kMaxVisibleNodes);
        }
    }
} // namespace OloEngine
