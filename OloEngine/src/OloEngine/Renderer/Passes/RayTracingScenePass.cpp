#include "OloEnginePCH.h"
#include "OloEngine/Renderer/Passes/RayTracingScenePass.h"

#include "OloEngine/Renderer/Debug/GPUPassTimerPool.h"
#include "OloEngine/Renderer/FrameBlackboard.h"
#include "OloEngine/Renderer/GPUScene/GPUScene.h"
#include "OloEngine/Renderer/RGBuilder.h"
#include "OloEngine/Renderer/RGCommandContext.h"
#include "OloEngine/Renderer/RayTracing/RayTracingDemand.h"
#include "OloEngine/Renderer/RayTracing/RayTracingProbe.h"
#include "OloEngine/Renderer/RayTracing/RayTracingScene.h"
#include "OloEngine/Renderer/RayTracing/DeformedSurfaceCache.h"
#include "OloEngine/Renderer/RayTracing/GroomSurfaceCache.h"
#include "OloEngine/Renderer/RayTracing/VegetationSurfaceCache.h"

namespace OloEngine
{
    RayTracingScenePass::RayTracingScenePass()
    {
        OLO_PROFILE_FUNCTION();
        SetName("RayTracingScenePass");
        // The TLAS is the SceneTLAS out-of-band boundary (#1331), so a tracing
        // pass that reads it roots this node. NeverCull stays for the frames
        // whose graph has NO tracer: the MCP ray probe (olo_rt_trace_ray) runs
        // inside Execute, and so does dropping the structures (SkipFrame).
        SetSideEffects(SideEffect::NeverCull);
        // Compute work, and an async candidate: nothing in the frame's
        // graphics work depends on it until a ray-query consumer declares a
        // read, so the hoister is free to move it earlier.
        SetPassWorkType(RenderGraphPassWorkType::Compute);
    }

    bool RayTracingScenePass::IsEnabled() const noexcept
    {
        // Deliberately NOT "is ray tracing available". The graph caches its
        // topology behind a frame fingerprint that does not include a device
        // capability, so a node gated on one would stay culled for the whole
        // session if the answer ever changed — and the symptom is a
        // permanently empty TLAS with nothing in the log.
        return m_Scene != nullptr && m_GPUScene != nullptr;
    }

    void RayTracingScenePass::Setup(RGBuilder& builder, FrameBlackboard& blackboard)
    {
        RenderGraphNode::Setup(builder, blackboard);
        // The one edge this node declares (issue #1229). An animated surface's
        // BLAS is built from a vertex buffer SkeletalDeformPass wrote with a
        // compute dispatch earlier in this same command buffer; a build that
        // ran first would hold whatever that memory contained, with no error
        // and no validation message, because every API call involved is legal.
        //
        // Declared as named out-of-band boundaries (#1331) rather than left
        // to registration order: an ordering that holds because two AddNode
        // calls happen to be adjacent is invisible to the graph and silently
        // wrong the first time someone reorders the pipeline. The deformed
        // buffers and the TLAS are reached by device address, so neither is a
        // graph resource; the boundary orders the passes, keeps SkeletalDeform
        // reachable, and lets the ledger report an access nobody declared. The
        // memory hazards are still the explicit deform -> build and
        // build -> read barriers Execute emits.
        builder.ReadOutOfBand(RGOutOfBandBoundaries::DeformedVertices);
        builder.WriteOutOfBand(RGOutOfBandBoundaries::SceneTLAS);
    }

    void RayTracingScenePass::Execute(RGCommandContext& context)
    {
        OLO_PROFILE_FUNCTION();
        static_cast<void>(context);
        // A later view of a physical frame (ADR 0026): the frame's structures
        // are built, and a second Update would advance the scene's frame
        // counter and its compaction handshake a second time. The probe's ring
        // counts frames too, so it is not polled again either.
        if (!m_AdvancesScene)
        {
            return;
        }
        // FIRST, and before every early return below: the probe's ring retires
        // on a frame count, and Result::Latency is measured in it. Polling only
        // on frames that also dispatched would report a two-frame-old answer as
        // zero-latency — the reading that makes a fenced ring and a synchronous
        // readback look identical. Polling costs a fence query per pending slot
        // and nothing at all when the ring is empty, which it is on every frame
        // nobody asked a question.
        if (m_Probe != nullptr)
        {
            m_Probe->Poll();
        }
        if (m_Scene == nullptr || m_GPUScene == nullptr)
        {
            return;
        }
        // Self-disabling here, not in IsEnabled(): see the header. On a
        // machine without a ray-tracing device this is one predicate and a
        // return.
        if (!m_Scene->IsAvailable())
        {
            // The probe still gets its turn: its Dispatch() REFUSES with a
            // reason and consumes the queued batch. Returning first would leave
            // that batch queued forever, so olo_rt_trace_ray would report a
            // settle timeout instead of "this device has no ray tracing" — the
            // difference between a diagnosis and a shrug.
            if (m_Probe != nullptr)
            {
                static_cast<void>(m_Probe->Dispatch(*m_Scene, *m_GPUScene));
            }
            return;
        }

        // Nobody traces this frame (#2167): the crowd's and the virtual meshes'
        // proxies were not extracted, so a build now would be a partial scene.
        // A batch the probe received after the extraction decided this stays
        // queued. It makes the probe a consumer of the next frame.
        if (m_Demand != nullptr && !m_Demand->Any())
        {
            m_Scene->SkipFrame();
            return;
        }

        auto& gpuTimers = GPUPassTimerPool::GetInstance();
        bool vegetationOutputTrusted = true;
        if (m_Vegetation != nullptr)
        {
            const bool hasWork = m_Vegetation->HasWork();
            if (hasWork)
                gpuTimers.BeginSubPass("VegetationDeformToBuffer");
            const u32 dispatched = m_Vegetation->Dispatch();
            if (hasWork)
                gpuTimers.EndSubPass();
            if (dispatched > 0u)
                m_Scene->RecordDeformToBuildBarrier();
            m_Scene->SetVegetationReady(m_Vegetation->GetStats().Complete);
            m_Scene->SetVegetationCastersReady(m_Vegetation->GetStats().CastersComplete);
            // A failed producer withholds the CANOPY, not the rest of the
            // scene. Returning here instead would skip every other build, the
            // retire-by-absence sweep, the multi-frame compaction handshake
            // and the TLAS — the same class of mistake the unconditional
            // RecordBlasBuilds call inside Update() exists to avoid.
            vegetationOutputTrusted = !m_Vegetation->GetStats().ProducerFailed;
        }
        // The coat proxies built on the GPU (#1533): their ribbons are written
        // before the builds that refit from them, behind the same edge.
        if (m_Grooms != nullptr && m_Grooms->HasGpuWork())
        {
            gpuTimers.BeginSubPass("GroomProxyDeformToBuffer");
            if (m_Grooms->Dispatch() > 0u)
                m_Scene->RecordDeformToBuildBarrier();
            gpuTimers.EndSubPass();
        }
        gpuTimers.BeginSubPass("AccelerationStructureBuild");
        // SkeletalDeformPass ran before this node; a dispatch it could not
        // record leaves streams the records already name as rewritten (#1354).
        if (m_Deformed != nullptr)
            m_Deformed->GetUntrustedOutputs(m_UntrustedDeformedOutputs);
        else
            m_UntrustedDeformedOutputs.Reset();
        m_Scene->Update(*m_GPUScene, vegetationOutputTrusted,
                        std::span<const u64>{ m_UntrustedDeformedOutputs.GetData(), static_cast<sizet>(m_UntrustedDeformedOutputs.Num()) });
        gpuTimers.EndSubPass();
        // The vegetation builds the backend could not record come back next
        // frame; the producer leaves room for them (VegetationBuildDebt).
        if (m_Vegetation != nullptr)
            m_Vegetation->ChargeBuildDebt(m_Scene->GetVegetationBuildDebt());

        // The build -> read edge. Emitted here rather than by each consumer so
        // there is exactly one place that can get it wrong, and emitted even
        // when nothing was built this frame is cheap: the backend no-ops when
        // it has nothing outstanding.
        m_Scene->RecordBuildToReadBarrier();

        // The diagnostic probe's trace (#607), AFTER that barrier — it is a
        // ray-query consumer like any other, and this node is the one place
        // where the structures are known built and readable. It runs only on a
        // frame where an MCP caller queued a batch; otherwise it is one
        // predicate. Placing it here rather than in its own node is deliberate:
        // a separate node would need the same build->read edge declared a
        // second time, which is exactly the duplication this node exists to
        // avoid.
        if (m_Probe != nullptr)
        {
            static_cast<void>(m_Probe->Dispatch(*m_Scene, *m_GPUScene));
        }
    }
} // namespace OloEngine
