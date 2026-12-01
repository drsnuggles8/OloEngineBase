#include "OloEnginePCH.h"
#include "OloEngine/Renderer/HeapBindingSeam.h"
#include "OloEngine/Renderer/Instancing/GPUFrustumCuller.h"

#include "OloEngine/Renderer/ComputeShader.h"
#include "OloEngine/Renderer/Debug/GPUReadbackStats.h"
#include "OloEngine/Renderer/RHI/RHIProjectionSeam.h"
#include "OloEngine/Renderer/StorageBuffer.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/MemoryBarrierFlags.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"
#include "OloEngine/Renderer/CameraRelative.h"
#include "OloEngine/Renderer/Commands/CommandDispatch.h"
#include "OloEngine/Renderer/Renderer3D.h"

#include <algorithm>
#include <vector>

namespace OloEngine
{
    namespace
    {
        constexpr u32 kCullWorkgroupSize = 256;
        // DrawElementsIndirectCommand padded to 32 bytes to match the std430
        // shader-side struct (5 active fields + 3 pad uints).
        constexpr u32 kIndirectBufferSize = 32;

        // Two-phase reject-list SSBO bindings (#431). These overlap the
        // nominal SSBO_FPLUS_SPHERE_AREA_LIGHTS (18) / SSBO_AUTO_EXPOSURE_HISTOGRAM
        // (19) slots, but the cull is a STANDALONE compute dispatch where neither
        // of those systems is bound, so the reuse is conflict-free. Must match
        // InstanceOcclusionCull.comp bindings 18 / 19.
        constexpr u32 kRejectedBinding = 18;
        constexpr u32 kRejectedCountBinding = 19;
        // Frustum-only culling uses these same short-lived dispatch-local
        // slots for its §4.2 root seed and output. The occlusion shader owns
        // 18/19 for its reject list, so the root-data path intentionally runs
        // only on the frustum tenant. This keeps every binding within the
        // portable 0..83 engine namespace.
        constexpr u32 kRootSeedBinding = 18;
        constexpr u32 kRootDataBinding = 19;

        // 5 u32 fields + a reservation cursor + 2 padding uints. The tail must be
        // present even though the GL spec only reads the first 5 — the SSBO
        // declares them so the C++ side has to match.
        struct IndirectCommandPOD
        {
            u32 Count;
            u32 InstanceCount;
            u32 FirstIndex;
            u32 BaseVertex;
            u32 BaseInstance;
            // Was a pad slot. The cull shaders' monotonic slot cursor (issue #721) —
            // see the `reserveCursor` comment in InstanceFrustumCull.comp. The
            // CPU only ever has to ZERO it, which the value-initialised `seed`
            // below already does; a cursor carried over from the last dispatch
            // would put every append past the capacity and truncate the whole
            // batch.
            u32 ReserveCursor;
            u32 Pad1;
            u32 Pad2;
        };

        // Twin of the two-word InstanceCullRejectedCount block (issue #721):
        // `Count` is the exact number of records written and is what bounds the
        // phase-2 dispatch; `Reserve` is the monotonic cursor. Both are zeroed
        // before every phase-1 dispatch.
        struct RejectCounterPOD
        {
            u32 Count;
            u32 Reserve;
        };
        static_assert(sizeof(IndirectCommandPOD) == kIndirectBufferSize,
                      "IndirectCommandPOD size must match the std430 InstanceCullIndirect layout");
    } // namespace

    GPUFrustumCuller::GPUFrustumCuller() = default;
    GPUFrustumCuller::~GPUFrustumCuller() = default;

    void GPUFrustumCuller::UploadCullParams(const UBOStructures::InstanceCullUBO& params)
    {
        if (!m_CullParamsUBO)
        {
            m_CullParamsUBO = UniformBuffer::Create(UBOStructures::InstanceCullUBO::GetSize(),
                                                    ShaderBindingLayout::UBO_INSTANCE_CULL, "InstanceCullParams");
        }
        m_CullParamsUBO->SetData(&params, sizeof(params));
        m_CullParamsUBO->Bind();
    }

    void GPUFrustumCuller::EnsureInitialised()
    {
        if (m_Initialised)
            return;

        m_CullShader = ComputeShader::Create("assets/shaders/compute/InstanceFrustumCull.comp");
        // Frustum + Hi-Z occlusion variant (#431). A load failure is non-fatal:
        // m_OcclusionCullShader stays null and Cull() keeps using the
        // frustum-only path even when occlusion inputs are supplied.
        m_OcclusionCullShader = ComputeShader::Create("assets/shaders/compute/InstanceOcclusionCull.comp");
        // A failed compile (or a missing file) still returns an object on
        // both backends. Neither is kept: the frustum kernel's absence routes
        // instanced draws to the CPU cull (IsUsable), the occlusion kernel's
        // to the frustum-only path, as the comments above intend.
        if (m_CullShader && !m_CullShader->IsValid())
        {
            OLO_CORE_WARN("GPUFrustumCuller: InstanceFrustumCull.comp did not load; instanced draws cull on the CPU");
            m_CullShader = nullptr;
        }
        if (m_OcclusionCullShader && !m_OcclusionCullShader->IsValid())
        {
            OLO_CORE_WARN("GPUFrustumCuller: InstanceOcclusionCull.comp did not load; GPU culling is frustum-only");
            m_OcclusionCullShader = nullptr;
        }
        m_Initialised = true;
    }

    bool GPUFrustumCuller::IsUsable()
    {
        EnsureInitialised();
        return m_CullShader != nullptr;
    }

    bool GPUFrustumCuller::HasOcclusionKernel()
    {
        EnsureInitialised();
        return m_OcclusionCullShader != nullptr;
    }

    void GPUFrustumCuller::BeginFrame()
    {
        m_NextSlot = 0;
        // Drop last frame's occlusion inputs; the owner re-supplies them via
        // SetOcclusion() only when a valid retained HZB exists this frame.
        m_Occlusion = {};
    }

    GPUFrustumCuller::PoolSlot& GPUFrustumCuller::AcquireSlot(u32 requiredCapacity)
    {
        // Either reuse an existing pool slot or grow the pool by one.
        if (m_NextSlot >= static_cast<sizet>(m_Pool.Num()))
        {
            PoolSlot slot;
            slot.OutputBuffer = Ref<InstanceBuffer>::Create(std::max(requiredCapacity, 64u));
            slot.InputBuffer = StorageBuffer::Create(
                std::max(requiredCapacity, 64u) * static_cast<u32>(sizeof(InstanceData)),
                ShaderBindingLayout::SSBO_INSTANCE_CULL_INPUT,
                StorageBufferUsage::DynamicDraw);
            slot.IndirectBuffer = StorageBuffer::Create(
                kIndirectBufferSize,
                ShaderBindingLayout::SSBO_INSTANCE_DRAW_INDIRECT,
                StorageBufferUsage::DynamicCopy);
            slot.Capacity = std::max(requiredCapacity, 64u);
            m_Pool.Add(std::move(slot));
        }

        PoolSlot& slot = m_Pool[m_NextSlot++];
        EnsureSlotCapacity(slot, requiredCapacity);
        return slot;
    }

    u32 GPUFrustumCuller::ResolveOutputCapacity(u32 inputCount) const
    {
        if (m_DebugOutputCapacity == 0)
            return inputCount;
        return std::min(inputCount, m_DebugOutputCapacity);
    }

    void GPUFrustumCuller::EnsureSlotCapacity(PoolSlot& slot, u32 requiredCapacity) const
    {
        if (requiredCapacity <= slot.Capacity)
            return;

        // Geometric growth to amortise reallocations across frames.
        u32 newCapacity = slot.Capacity * 2;
        if (newCapacity < requiredCapacity)
            newCapacity = requiredCapacity;

        slot.OutputBuffer->EnsureCapacity(newCapacity);
        slot.InputBuffer->Resize(newCapacity * static_cast<u32>(sizeof(InstanceData)));
        slot.Capacity = newCapacity;
    }

    GPUFrustumCuller::CullResult GPUFrustumCuller::Cull(std::span<const InstanceData> instances,
                                                        u32 indexCount, u32 baseIndex,
                                                        const glm::vec4& localBoundingSphere,
                                                        f32 radiusExpansion)
    {
        return Cull(instances, indexCount, baseIndex, localBoundingSphere, radiusExpansion, GpuDrivenRootDataLayout{});
    }

    GPUFrustumCuller::CullResult GPUFrustumCuller::Cull(std::span<const InstanceData> instances,
                                                        u32 indexCount, u32 baseIndex,
                                                        const glm::vec4& localBoundingSphere,
                                                        f32 radiusExpansion,
                                                        const GpuDrivenRootDataLayout rootDataLayout)
    {
        OLO_PROFILE_FUNCTION();

        EnsureInitialised();

        const u32 inputCount = static_cast<u32>(instances.size());
        PoolSlot& slot = AcquireSlot(inputCount);

        // Grow the output buffer to the worst case (all instances survive).
        // Bigger than strictly necessary on average, but predictable and avoids
        // per-frame resizes when the survivor count fluctuates.
        //
        // This USED to be the reason the shader could append without a bounds
        // check. It is not any more (issue #721): the shader checks against
        // `u_OutputCapacity` and reports a refusal through the readback-stats
        // channel. The growth is still what makes the check never fire in
        // production — but "never fires" and "is not there" are different
        // things, and only one of them tells you when the assumption breaks.
        slot.OutputBuffer->EnsureCapacity(inputCount);

        // ── 1. Upload the full input list ────────────────────────────────
        // Camera-relative (issue #429): the compute shader culls these instances
        // against world-space frustum planes it extracts from u_ViewProjection
        // (now the *relative* view-projection) and writes the survivors straight
        // into the model instance buffer the draw reads, so the transforms must
        // be render-relative. Shift each instance's transform (and prev
        // transform) into a scratch copy before upload. No-op at the origin.
        if (inputCount > 0)
        {
            const glm::vec3 origin = Renderer3D::GetRenderOrigin();
            thread_local TArray<InstanceData> scratch;
            scratch.Reset();
            scratch.Append(instances.data(), static_cast<i32>(instances.size()));
            for (InstanceData& inst : scratch)
            {
                inst.Transform = MakeModelRelative(inst.Transform, origin);
                inst.PrevTransform = MakeModelRelative(inst.PrevTransform, origin);
            }
            RenderCommand::UploadBufferSubData(slot.InputBuffer->GetRHIHandle(), 0,
                                               inputCount * sizeof(InstanceData), scratch.GetData());
        }

        // ── 2. Seed the indirect command (instanceCount = 0; compute atomic-adds)
        // The indices count / firstIndex / baseVertex come from the mesh; the
        // compute only touches `instanceCount`.
        IndirectCommandPOD seed{};
        seed.Count = indexCount;
        seed.InstanceCount = 0;
        seed.FirstIndex = baseIndex;
        seed.BaseVertex = 0;
        seed.BaseInstance = 0;
        RenderCommand::UploadBufferSubData(slot.IndirectBuffer->GetRHIHandle(), 0, sizeof(seed), &seed);

        // ── 3. Bind SSBOs and dispatch ───────────────────────────────────
        // Pick the frustum-only or frustum + Hi-Z occlusion compute (#431).
        // The latter owns bindings 18/19 for its reject list, whereas the
        // former reuses them for its root-data seed/output pair.
        const bool useOcclusion = IsOcclusionActive();
        bool gpuRootDataEnabled = false;

        slot.InputBuffer->Bind();    // SSBO_INSTANCE_CULL_INPUT (16)
        slot.OutputBuffer->Bind();   // SSBO_INSTANCE_DATA (15)
        slot.IndirectBuffer->Bind(); // SSBO_INSTANCE_DRAW_INDIRECT (17)
        // Slot 17 is shared with the GPU Scene material table (#994): tell the
        // dispatcher its cached "materials are bound" answer is stale.
        CommandDispatch::InvalidateGPUSceneMaterialBinding();

        const bool usesRootBindings = !useOcclusion && inputCount > 0u;
        if (usesRootBindings)
        {
            // The shader declares both bindings even when the selected
            // graphics shader has no compatible root field. Bind safe storage
            // unconditionally on that route; the disabled UINT_MAX offset keeps
            // the shader from touching it. Backends without pointer-shaped root
            // data simply decline WriteBufferDeviceAddress below.
            if (!slot.RootSeedBuffer)
                slot.RootSeedBuffer = StorageBuffer::Create(16u, kRootSeedBinding, StorageBufferUsage::DynamicCopy);
            if (!slot.RootDataBuffer)
                slot.RootDataBuffer = StorageBuffer::Create(
                    std::max(rootDataLayout.SizeBytes, 16u), kRootDataBinding, StorageBufferUsage::DynamicCopy);
            if (slot.RootSeedBuffer && slot.RootDataBuffer)
            {
                if (slot.RootDataBuffer->GetSize() < rootDataLayout.SizeBytes)
                    slot.RootDataBuffer->Resize(rootDataLayout.SizeBytes);
                slot.RootSeedBuffer->Bind(); // dispatch-local root seed (18)
                slot.RootDataBuffer->Bind(); // GPU-written root data (19)

                // The recorded transfer writes only the address seed. The compute
                // below publishes the compute-owned instance-data field directly
                // into the draw's reflected root layout. No CPU reads the survivor
                // count or the generated address. A non-address backend simply
                // retains its ordinary root/bind path.
                gpuRootDataEnabled = rootDataLayout.IsValid() && RenderCommand::WriteBufferDeviceAddress(
                                                                     slot.RootSeedBuffer->GetRHIHandle(), 0u, slot.OutputBuffer->GetStorage()->GetRHIHandle());
                if (gpuRootDataEnabled)
                    RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage);
            }
        }

        // The occlusion variant rejects, in addition to the frustum test,
        // instances whose screen-space bounds are fully behind the retained
        // depth pyramid.
        const Ref<ComputeShader>& cullShader = useOcclusion ? m_OcclusionCullShader : m_CullShader;

        cullShader->Bind();
        // One std140 refill per dispatch — the former bare uniforms (issue #691
        // Phase 7). Fresh struct, so the occlusion tail is zero on the
        // frustum-only path (u_OcclusionEnabled == 0), exactly as the old
        // "just don't call Set*" code behaved.
        UBOStructures::InstanceCullUBO cullParams{};
        // The culling camera, render-origin-relative and in the rasterizer
        // flavour the camera UBO's u_ViewProjection uses -- the shader's plane
        // extraction reads this instead of the camera UBO (issue #726). Filled
        // on every dispatch, frozen or not, so this is the only path.
        cullParams.CullViewProjection =
            RHI::AdjustProjectionForBackend(Renderer3D::GetCullViewProjectionRelative());
        cullParams.InstanceCount = inputCount;
        cullParams.LocalBoundingSphere = localBoundingSphere;
        cullParams.RadiusExpansion = radiusExpansion;
        cullParams.OutputCapacity = ResolveOutputCapacity(inputCount);
        if (gpuRootDataEnabled)
            cullParams.RootDataOffsetBytes = rootDataLayout.GpuWrittenFieldOffsetBytes;

        if (useOcclusion)
        {
            // Bind the previous-frame HZB at texture unit 0 (matches
            // `layout(binding = 0) uniform sampler2D u_HZB` in the shader). The
            // cull runs at submission time on scratch GL texture state, so unit
            // 0 is safe to clobber — the real draws rebind their own textures at
            // graph-execute time.
            // Persistent: the HZB pyramid is owned by the culler's own generator,
            // not acquired from the graph's transient pool (issue #691).
            HeapBinding::BindTextureOrOffset(0, m_Occlusion.HZBTexture,
                                             RHI::HeapSlotLifetime::Persistent);
            cullParams.OcclusionEnabled = 1;
            // A8 seam, shader-reconstruction flavour (#691): the cull
            // samples the HZB at `ndc.xy * 0.5 + 0.5`, and that pyramid reduces
            // the row-mirrored scene depth — so the reprojection must mirror
            // with it. Row flip only: `ndc.z * 0.5 + 0.5` is already right
            // against GL-shaped stored depth. Applied HERE, at the upload, not
            // at the producer — three producers feed this field. Identity on GL.
            cullParams.PrevViewProjection = RHI::AdjustProjectionForShaderReconstruction(m_Occlusion.PrevViewProjection);
            cullParams.HZBSize = m_Occlusion.HZBSize;
            cullParams.HZBUVFactor = m_Occlusion.HZBUVFactor;
            cullParams.HZBMipCount = static_cast<i32>(m_Occlusion.MipCount);
            cullParams.OcclusionDepthBias = m_Occlusion.DepthBias;
        }
        UploadCullParams(cullParams);

        if (const u32 groups = (inputCount + kCullWorkgroupSize - 1) / kCullWorkgroupSize; groups > 0)
        {
            // Publish the HZB offset staged above before the dispatch reads it.
            // Harmless on the frustum-only path, where nothing was staged.
            HeapBinding::FlushOffsets();
            // Issue #721: this dispatch publishes counters, and the cull binds five
            // of its own SSBOs above. Re-bind the stats block right before the
            // dispatch rather than trusting the frame-level bind — a wrong bind
            // here lands the atomics in an unrelated buffer, which reads as
            // "the channel reports zero" with no other symptom.
            GPUReadbackStats::BindForDispatch();
            RenderCommand::DispatchCompute(groups, 1, 1);
        }

        // ── 4. Barrier — the draw must see the compacted output AND the
        // updated indirect command before it reads them. SHADER_STORAGE for
        // the InstanceData SSBO read by the vertex shader; COMMAND for the
        // indirect-args buffer read by glDrawElementsIndirect.
        RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage | MemoryBarrierFlags::Command);

        CullResult result;
        result.OutputBuffer = slot.OutputBuffer;
        result.IndirectBuffer = slot.IndirectBuffer;
        result.RootDataBuffer = gpuRootDataEnabled ? slot.RootDataBuffer : nullptr;
        result.RootDataAddressOffsetBytes =
            gpuRootDataEnabled ? rootDataLayout.GpuWrittenFieldOffsetBytes : 0u;
        result.InputCount = inputCount;
        return result;
    }

    void GPUFrustumCuller::EnsureTwoPhaseBuffers(PoolSlot& slot, u32 requiredCapacity) const
    {
        const u32 cap = std::max(requiredCapacity, 64u);
        if (slot.RejectedBuffer && slot.RejectedCounter && slot.Phase2Output && slot.Phase2Indirect &&
            cap <= slot.TwoPhaseCapacity)
            return;

        u32 newCapacity = slot.TwoPhaseCapacity ? slot.TwoPhaseCapacity * 2 : cap;
        if (newCapacity < cap)
            newCapacity = cap;

        const u32 instanceBytes = newCapacity * static_cast<u32>(sizeof(InstanceData));
        if (!slot.RejectedBuffer)
            slot.RejectedBuffer = StorageBuffer::Create(instanceBytes, kRejectedBinding, StorageBufferUsage::DynamicCopy);
        else
            slot.RejectedBuffer->Resize(instanceBytes);

        if (!slot.RejectedCounter)
            slot.RejectedCounter = StorageBuffer::Create(static_cast<u32>(sizeof(RejectCounterPOD)),
                                                         kRejectedCountBinding, StorageBufferUsage::DynamicCopy);

        if (!slot.Phase2Output)
            slot.Phase2Output = Ref<InstanceBuffer>::Create(newCapacity);
        else
            slot.Phase2Output->EnsureCapacity(newCapacity);

        if (!slot.Phase2Indirect)
            slot.Phase2Indirect = StorageBuffer::Create(kIndirectBufferSize, ShaderBindingLayout::SSBO_INSTANCE_DRAW_INDIRECT, StorageBufferUsage::DynamicCopy);

        slot.TwoPhaseCapacity = newCapacity;
    }

    GPUFrustumCuller::TwoPhaseCullResult GPUFrustumCuller::CullTwoPhasePhase1(std::span<const InstanceData> instances,
                                                                              u32 indexCount, u32 baseIndex,
                                                                              const glm::vec4& localBoundingSphere,
                                                                              f32 radiusExpansion)
    {
        OLO_PROFILE_FUNCTION();
        EnsureInitialised();

        const u32 inputCount = static_cast<u32>(instances.size());
        PoolSlot& slot = AcquireSlot(inputCount);
        EnsureTwoPhaseBuffers(slot, inputCount);
        slot.OutputBuffer->EnsureCapacity(inputCount);
        slot.Phase2Output->EnsureCapacity(inputCount);

        // Camera-relative (issue #429): the phase-1/phase-2 survivors are written
        // straight into the model instance buffer the draw reads (binding 15) and
        // the cull tests against the *relative* view-projection, so the uploaded
        // transforms must be render-relative — mirror the single-phase Cull()
        // shift. No-op at the origin.
        if (inputCount > 0)
        {
            const glm::vec3 origin = Renderer3D::GetRenderOrigin();
            thread_local TArray<InstanceData> scratch;
            scratch.Reset();
            scratch.Append(instances.data(), static_cast<i32>(instances.size()));
            for (InstanceData& inst : scratch)
            {
                inst.Transform = MakeModelRelative(inst.Transform, origin);
                inst.PrevTransform = MakeModelRelative(inst.PrevTransform, origin);
            }
            RenderCommand::UploadBufferSubData(slot.InputBuffer->GetRHIHandle(), 0,
                                               inputCount * sizeof(InstanceData), scratch.GetData());
        }

        // Seed the phase-1 indirect command (compute atomic-adds survivors) and
        // zero the reject counter (compute atomic-adds rejects).
        IndirectCommandPOD seed{};
        seed.Count = indexCount;
        seed.FirstIndex = baseIndex;
        RenderCommand::UploadBufferSubData(slot.IndirectBuffer->GetRHIHandle(), 0, sizeof(seed), &seed);
        // BOTH words. `Reserve` left over from the previous dispatch would start
        // this frame's reject cursor past the capacity, so every reject would be
        // refused and phase 2 would recover nothing — with an overflow flag
        // faithfully reporting a truncation that was really a stale counter.
        const RejectCounterPOD rejectSeed{};
        RenderCommand::UploadBufferSubData(slot.RejectedCounter->GetRHIHandle(), 0, sizeof(rejectSeed), &rejectSeed);

        slot.InputBuffer->Bind();    // 16 — full input
        slot.OutputBuffer->Bind();   // 15 — phase-1 survivors
        slot.IndirectBuffer->Bind(); // 17 — phase-1 indirect
        // Slot 17 is shared with the GPU Scene material table (#994): tell the
        // dispatcher its cached "materials are bound" answer is stale.
        CommandDispatch::InvalidateGPUSceneMaterialBinding();
        RenderCommand::BindStorageBuffer(kRejectedBinding, slot.RejectedBuffer->GetRHIHandle());
        RenderCommand::BindStorageBuffer(kRejectedCountBinding, slot.RejectedCounter->GetRHIHandle());

        // Use the occlusion variant when a previous-frame HZB is available; else
        // (frame 0 / no HZB) fall back to the frustum-only shader — no rejects
        // are produced and every frustum survivor draws in phase 1.
        const bool occlusionActive = IsOcclusionActive();
        const Ref<ComputeShader>& shader = occlusionActive ? m_OcclusionCullShader : m_CullShader;

        shader->Bind();
        // One std140 refill per dispatch (issue #691).
        UBOStructures::InstanceCullUBO cullParams{};
        // The culling camera, render-origin-relative and in the rasterizer
        // flavour the camera UBO's u_ViewProjection uses -- the shader's plane
        // extraction reads this instead of the camera UBO (issue #726). Filled
        // on every dispatch, frozen or not, so this is the only path.
        cullParams.CullViewProjection =
            RHI::AdjustProjectionForBackend(Renderer3D::GetCullViewProjectionRelative());
        cullParams.InstanceCount = inputCount;
        cullParams.LocalBoundingSphere = localBoundingSphere;
        cullParams.RadiusExpansion = radiusExpansion;
        cullParams.OutputCapacity = ResolveOutputCapacity(inputCount);
        if (occlusionActive)
        {
            // Persistent — culler-owned pyramid.
            HeapBinding::BindTextureOrOffset(0, m_Occlusion.HZBTexture,
                                             RHI::HeapSlotLifetime::Persistent); // previous-frame HZB
            cullParams.OcclusionEnabled = 1;
            // A8 seam, shader-reconstruction flavour (#691): the cull
            // samples the HZB at `ndc.xy * 0.5 + 0.5`, and that pyramid reduces
            // the row-mirrored scene depth — so the reprojection must mirror
            // with it. Row flip only: `ndc.z * 0.5 + 0.5` is already right
            // against GL-shaped stored depth. Applied HERE, at the upload, not
            // at the producer — three producers feed this field. Identity on GL.
            cullParams.PrevViewProjection = RHI::AdjustProjectionForShaderReconstruction(m_Occlusion.PrevViewProjection);
            cullParams.HZBSize = m_Occlusion.HZBSize;
            cullParams.HZBUVFactor = m_Occlusion.HZBUVFactor;
            cullParams.HZBMipCount = static_cast<i32>(m_Occlusion.MipCount);
            cullParams.OcclusionDepthBias = m_Occlusion.DepthBias;
            cullParams.WriteRejected = 1; // defer occluded instances to phase 2
            cullParams.Phase2 = 0;
        }
        UploadCullParams(cullParams);

        if (const u32 groups = (inputCount + kCullWorkgroupSize - 1) / kCullWorkgroupSize; groups > 0)
        {
            // Publish the HZB offset staged above before the dispatch reads it.
            // Harmless on the frustum-only path, where nothing was staged.
            HeapBinding::FlushOffsets();
            // Issue #721: this dispatch publishes counters, and the cull binds five
            // of its own SSBOs above. Re-bind the stats block right before the
            // dispatch rather than trusting the frame-level bind — a wrong bind
            // here lands the atomics in an unrelated buffer, which reads as
            // "the channel reports zero" with no other symptom.
            GPUReadbackStats::BindForDispatch();
            RenderCommand::DispatchCompute(groups, 1, 1);
        }

        // The phase-1 draw reads survivors + indirect; phase 2 reads the reject
        // buffer + counter. Make all of them visible.
        RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage | MemoryBarrierFlags::Command);

        TwoPhaseCullResult result;
        result.Phase1Output = slot.OutputBuffer;
        result.Phase1Indirect = slot.IndirectBuffer;
        result.Phase2Output = slot.Phase2Output;
        result.Phase2Indirect = slot.Phase2Indirect;
        result.RejectedBuffer = slot.RejectedBuffer;
        result.RejectedCounter = slot.RejectedCounter;
        result.InputCount = inputCount;
        result.IndexCount = indexCount;
        result.BaseIndex = baseIndex;
        result.LocalBoundingSphere = localBoundingSphere;
        result.RadiusExpansion = radiusExpansion;
        return result;
    }

    void GPUFrustumCuller::DispatchPhase2(const TwoPhaseCullResult& result, const HZBOcclusionInputs& currentHZB)
    {
        OLO_PROFILE_FUNCTION();

        // Nothing to recover without a current-frame HZB, the phase-2 shader, or
        // any input. (Frame 0 falls here: phase 1 ran frustum-only, no rejects.)
        if (!m_OcclusionCullShader || !currentHZB.IsUsable() || result.InputCount == 0 ||
            !result.RejectedBuffer || !result.Phase2Output || !result.Phase2Indirect || !result.RejectedCounter)
            return;

        IndirectCommandPOD seed{};
        seed.Count = result.IndexCount;
        seed.FirstIndex = result.BaseIndex;
        // Copy the Ref to a non-const handle so SetData() (non-const) is callable
        // even though `result` is const — the underlying GPU buffer is shared.
        Ref<StorageBuffer> phase2Indirect = result.Phase2Indirect;
        phase2Indirect->SetData(&seed, sizeof(seed), 0);

        // Bind the reject buffer AS the input (16); phase-2 survivors (15) and
        // indirect (17) are this slot's phase-2 buffers; the reject counter (19)
        // bounds the dispatch in-shader.
        RenderCommand::BindStorageBuffer(ShaderBindingLayout::SSBO_INSTANCE_CULL_INPUT,
                                         result.RejectedBuffer->GetRHIHandle());
        result.Phase2Output->Bind(); // 15
        RenderCommand::BindStorageBuffer(ShaderBindingLayout::SSBO_INSTANCE_DRAW_INDIRECT,
                                         result.Phase2Indirect->GetRHIHandle());
        CommandDispatch::InvalidateGPUSceneMaterialBinding();
        RenderCommand::BindStorageBuffer(kRejectedCountBinding, result.RejectedCounter->GetRHIHandle());

        // SHADER MOVED ABOVE THE TEXTURE BIND. The seam forks on
        // Shader::IsBoundProgramBindless(), which describes the program in
        // flight, so the HZB bound here first would have taken the slot-path
        // fallback while InstanceOcclusionCull.comp — a bindless variant once its
        // u_HZB is converted — read an offset nobody wrote. The two sibling call
        // sites in this file already bound the shader first; only this one did
        // not (issue #691). The storage-buffer binds above are unaffected:
        // they do not go through the heap.
        m_OcclusionCullShader->Bind();
        // Persistent — culler-owned pyramid.
        HeapBinding::BindTextureOrOffset(0, currentHZB.HZBTexture,
                                         RHI::HeapSlotLifetime::Persistent); // current-frame HZB
        // Dispatch the worst case (whole batch); the shader clamps to the live
        // reject count read from binding 19.
        UBOStructures::InstanceCullUBO cullParams{};
        // The culling camera, render-origin-relative and in the rasterizer
        // flavour the camera UBO's u_ViewProjection uses -- the shader's plane
        // extraction reads this instead of the camera UBO (issue #726). Filled
        // on every dispatch, frozen or not, so this is the only path.
        cullParams.CullViewProjection =
            RHI::AdjustProjectionForBackend(Renderer3D::GetCullViewProjectionRelative());
        cullParams.InstanceCount = result.InputCount;
        cullParams.LocalBoundingSphere = result.LocalBoundingSphere;
        cullParams.RadiusExpansion = result.RadiusExpansion;
        cullParams.OutputCapacity = ResolveOutputCapacity(result.InputCount);
        cullParams.OcclusionEnabled = 1;
        // Current-frame HZB is in CURRENT screen space → reproject with the
        // current VP (the caller stores it in PrevViewProjection).
        // Same A8 seam as the phase-1 uploads above (row flip only).
        cullParams.PrevViewProjection = RHI::AdjustProjectionForShaderReconstruction(currentHZB.PrevViewProjection);
        cullParams.HZBSize = currentHZB.HZBSize;
        cullParams.HZBUVFactor = currentHZB.HZBUVFactor;
        cullParams.HZBMipCount = static_cast<i32>(currentHZB.MipCount);
        cullParams.OcclusionDepthBias = currentHZB.DepthBias;
        cullParams.WriteRejected = 0;
        cullParams.Phase2 = 1;
        UploadCullParams(cullParams);

        if (const u32 groups = (result.InputCount + kCullWorkgroupSize - 1) / kCullWorkgroupSize; groups > 0)
        {
            // Publish the HZB offset staged above before the dispatch reads it.
            HeapBinding::FlushOffsets();
            // Issue #721: this dispatch publishes counters, and the cull binds five
            // of its own SSBOs above. Re-bind the stats block right before the
            // dispatch rather than trusting the frame-level bind — a wrong bind
            // here lands the atomics in an unrelated buffer, which reads as
            // "the channel reports zero" with no other symptom.
            GPUReadbackStats::BindForDispatch();
            RenderCommand::DispatchCompute(groups, 1, 1);
        }

        RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage | MemoryBarrierFlags::Command);
    }
} // namespace OloEngine
