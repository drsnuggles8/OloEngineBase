#include "OloEnginePCH.h"
#include "OloEngine/Renderer/RenderPipelineBuilderInternal.h"

#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Renderer/Passes/SceneAttachmentSnapshotPass.h"
#include "OloEngine/Renderer/Passes/GroomWaterDepthPass.h"
#include "OloEngine/Renderer/Passes/WaterRenderPass.h"

namespace OloEngine::RenderPipelineBuilderInternal
{
    namespace
    {
        // The AO writer and the sphere proxies, in that order: the proxies read
        // AOBuffer and write it back in place, so they follow its producer.
        void RegisterScreenSpaceAONodes(RenderGraph& graph, const SceneLightingStageInputs& inputs)
        {
            switch (inputs.ActiveAOTechnique)
            {
                case AOTechnique::SSAO:
                    graph.AddNode(PrepareGraphNode("SSAOPass", inputs.Passes->SSAO));
                    break;
                case AOTechnique::GTAO:
                    graph.AddNode(PrepareGraphNode("GTAOPass", inputs.Passes->GTAO));
                    break;
                case AOTechnique::None:
                    break;
            }

            // Analytic sphere-proxy AO (#710) reads AOBuffer and writes it back
            // in place, so it must be registered AFTER the producer above and
            // BEFORE the first reader (DeferredLightingPass, or on the forward
            // paths ScenePass's colour sub-pass). Registered unconditionally;
            // the node's own enable gate (set in ConfigurePassesForFrame, which
            // requires the GRAPH's technique to be GTAO) decides whether it does
            // anything, and the pass-state hash makes a flip rebuild the graph.
            if (inputs.Passes->SphereProxyAO)
            {
                graph.AddNode(PrepareGraphNode("SphereProxyAOPass", inputs.Passes->SphereProxyAO));
            }
        }
    } // namespace

    void RegisterRenderStreamNodes(RenderGraph& graph,
                                   const RenderStreamStageInputs& inputs)
    {
        OLO_CORE_ASSERT(inputs.Passes, "RegisterRenderStreamNodes requires pass inputs");

        // The SceneColor RMW chain is now pinned by each modifier's Setup
        // calling builder.DependsOnPreviousWriter("SceneColor") — no
        // class-specific setter wiring is required here. The chain is:
        //   Scene (forward) OR DeferredLighting (deferred)
        //     -> SceneVelocitySeed + ForwardOverlay (deferred only) -> Foliage -> Groom -> Decal -> Water
        //     -> FluidComposite -> Particle -> OITResolve
        // BuildRenderPipelineGraph registers the SceneColor producer
        // (Scene / DeferredLighting) before this stage, so the modifier
        // Setups run in the correct order and the name-based lookup
        // resolves each predecessor.
        if (inputs.Deferred)
        {
            // The G-Buffer's velocity into SceneColor RT3 first (#1552), so
            // every forward pass below overwrites its own pixels and the
            // resolves read SceneVelocity with every surface's motion in it.
            if (inputs.Passes->SceneVelocitySeed)
                AddExistingNode(graph, inputs.Passes->SceneVelocitySeed);
            AddExistingNode(graph, inputs.Passes->ForwardOverlay);
        }

        AddExistingNode(graph, inputs.Passes->Foliage);
        graph.AddNode(Ref<SceneAttachmentSnapshotPass>::Create(nullptr, SceneAttachmentSnapshotPass::Attachment::GroomDepth));
        graph.AddNode(Ref<SceneAttachmentSnapshotPass>::Create(nullptr, SceneAttachmentSnapshotPass::Attachment::GroomEntityID));
        graph.AddNode(Ref<GroomWaterDepthPass>::Create(dynamic_cast<WaterRenderPass*>(inputs.Passes->Water)));

        // Groom strands (#1246). Registered on EVERY path and EVERY backend
        // and self-disabling in Execute when no groom was submitted: the
        // graph fingerprints topology and caches it, so gating registration
        // on a capability or on a scene's contents would cull the node for
        // the whole session (technique-selection-seams.md).
        //
        // After Foliage and before Decal because strands are depth-writing
        // geometry, not a transparent modifier: they belong with the things
        // that still leave a depth value for the transparent band to compose
        // against, and the deferred path has already blitted the G-Buffer's
        // depth into the scene framebuffer by the time this runs.
        AddExistingNode(graph, inputs.Passes->Groom);

        // The depth decals project from and water refracts through, copied after
        // the last depth-writing geometry (groom) because both sample it while
        // drawing into SceneColor (issue #1332). The view normals water marches,
        // copied right before it for the same reason. Culled without a reader.
        if (inputs.Passes->SceneDepthSnapshot)
            AddExistingNode(graph, inputs.Passes->SceneDepthSnapshot);
        graph.AddNode(Ref<SceneAttachmentSnapshotPass>::Create(nullptr, SceneAttachmentSnapshotPass::Attachment::DecalEntityID));
        AddExistingNode(graph, inputs.Passes->Decal);
        if (inputs.Passes->SceneViewNormalsSnapshot)
            AddExistingNode(graph, inputs.Passes->SceneViewNormalsSnapshot);
        AddExistingNode(graph, inputs.Passes->Water);

        // Screen-space fluid (issue #630): intermediates first (name-based
        // dependency discovery is registration-ordered), then the composite
        // joins the SceneColor RMW chain AFTER Water — registering it before
        // Water would compose the fluid under the water surface.
        AddExistingNode(graph, inputs.Passes->FluidIntermediates);
        graph.AddNode(Ref<SceneAttachmentSnapshotPass>::Create(nullptr, SceneAttachmentSnapshotPass::Attachment::FluidDepth));
        AddExistingNode(graph, inputs.Passes->FluidComposite);
    }

    void RegisterSceneAndLightingNodes(RenderGraph& graph,
                                       const SceneLightingStageInputs& inputs)
    {
        OLO_CORE_ASSERT(inputs.Passes, "RegisterSceneAndLightingNodes requires pass inputs");

        // Acceleration-structure build (#978) goes FIRST, before ShadowPass.
        // Every ray-query consumer that lands later reads what it produces,
        // and its own input — the GPU Scene — was uploaded before the graph
        // was compiled, so nothing in the frame can order ahead of it.
        // Registered on every path and on every backend; it self-disables in
        // Execute when the device has no ray tracing (topology is cached, so
        // gating registration on a capability would cull it for the session).
        // ...and the deformation that feeds it goes before THAT (#1229): the
        // animated BLASes are built from buffers this node writes. Registered
        // on every path and every backend, self-disabling in Execute for the
        // same topology-caching reason as the node below it.
        if (inputs.Passes->SkeletalDeform)
        {
            graph.AddNode(PrepareGraphNode("SkeletalDeformPass", inputs.Passes->SkeletalDeform));
        }

        if (inputs.Passes->RayTracingScene)
        {
            graph.AddNode(PrepareGraphNode("RayTracingScenePass", inputs.Passes->RayTracingScene));
        }

        graph.AddNode(PrepareGraphNode("ShadowPass", inputs.Passes->Shadow));

        // Realtime DDGI probe update (#632): its relight stage samples the
        // CSM/shadow atlas (after ShadowPass), and BOTH lit paths consume the
        // atlases it publishes at TEX_DDGI_* — ScenePass's forward PBR shaders
        // and DeferredLightingPass alike — so it must execute before ScenePass.
        // Self-disables (disabled-UBO upload only) when no Realtime/Hybrid
        // volume was submitted this frame; registered on every path since DDGI
        // is path-agnostic.
        if (inputs.Passes->DDGIProbeUpdate)
        {
            graph.AddNode(PrepareGraphNode("DDGIProbeUpdatePass", inputs.Passes->DDGIProbeUpdate));
        }

        // THE FORWARD AO ORDER (issue #1452). Screen-space AO is visibility for
        // the ambient term, so a forward shader can only apply it there if the
        // AO buffer exists before forward colour runs. On Forward and Forward+
        // the prepass is therefore its own node, and the AO writer and the
        // sphere proxies are registered between it and ScenePass: they read the
        // depth and view normals the prepass exported, and ScenePass's colour
        // sub-pass reads the AO buffer. Deferred keeps the order below, because
        // its AO reads the finished G-Buffer. Every forward geometry pass whose
        // shaders apply that AO has its share here: the GPU-driven instanced
        // batches (#1452) and foliage (#1474).
        if (!inputs.Deferred && inputs.Passes->ScenePrepass)
        {
            graph.AddNode(PrepareGraphNode("ScenePrepassPass", inputs.Passes->ScenePrepass));
            if (inputs.Passes->GPUOcclusionPrepass)
            {
                graph.AddNode(PrepareGraphNode("GPUDrivenOcclusionPrepassPass", inputs.Passes->GPUOcclusionPrepass));
            }
            if (inputs.Passes->FoliagePrepass)
            {
                graph.AddNode(PrepareGraphNode("FoliagePrepassPass", inputs.Passes->FoliagePrepass));
            }
            RegisterScreenSpaceAONodes(graph, inputs);
        }

        AddExistingNode(graph, inputs.Passes->Scene);
        if (inputs.Deferred && inputs.Passes->GBufferEarlyResolve)
            AddExistingNode(graph, inputs.Passes->GBufferEarlyResolve);

        // Virtualized geometry (#629): DAG-cut cull compute + hardware MDI
        // raster into the borrowed G-Buffer. Registered right after ScenePass
        // (the G-Buffer owner and first writer) and BEFORE decals / AO /
        // lighting so every downstream G-Buffer consumer sees the clusters.
        // Self-disables outside Deferred.
        if (inputs.Deferred && inputs.Passes->VirtualGeometry)
        {
            graph.AddNode(PrepareGraphNode("VirtualGeometryPass", inputs.Passes->VirtualGeometry));
        }

        // GPU-driven occlusion cull (#431) — runs right after ScenePass so the
        // non-instanced opaque occluders are already in the scene depth, and
        // BEFORE the AO pass so it is the first SceneColor writer in the
        // post-Scene chain. Self-disables in Deferred / when no batches routed.
        if (inputs.Passes->GPUOcclusion)
        {
            graph.AddNode(PrepareGraphNode("GPUDrivenOcclusionPass", inputs.Passes->GPUOcclusion));
        }

        // Planar reflection replays ScenePass's batched opaque bucket from the
        // mirrored camera into its own target (forward path only; self-disables
        // otherwise). Registered right after ScenePass so the bucket is batched;
        // runs before the render-stream WaterPass that samples the result.
        if (inputs.Passes->PlanarReflection)
        {
            graph.AddNode(PrepareGraphNode("PlanarReflectionPass", inputs.Passes->PlanarReflection));
        }

        // DeferredGPUOcclusionPass (#486) draws the disoccluded instanced statics
        // into the G-Buffer (phase 2 of the deferred two-phase occlusion cull)
        // and re-exports the G-Buffer attachments. Register it BEFORE
        // DeferredOpaqueDecalPass and AO so its G-Buffer writes are ordered ahead
        // of the decal writes and the AO/lighting reads; the phase-2 HZB is built
        // from ScenePass's depth (occluders + phase-1 survivors), so it must run
        // after ScenePass. Self-disables in Forward / Forward+ (no G-Buffer).
        if (inputs.Deferred && inputs.Passes->DeferredGPUOcclusion)
        {
            graph.AddNode(PrepareGraphNode("DeferredGPUOcclusionPass", inputs.Passes->DeferredGPUOcclusion));
        }

        // DeferredOpaqueDecalPass writes G-Buffer attachments (incl. SceneNormals)
        // so it must finish before AO reads those normals. Register it BEFORE AO
        // so the AO pass's `builder.Read(SceneNormals)` resolves to the final
        // G-Buffer version and no WAR hazard fires.
        if (inputs.Deferred && inputs.Passes->DeferredOpaqueDecal)
        {
            graph.AddNode(PrepareGraphNode("DeferredOpaqueDecalPass", inputs.Passes->DeferredOpaqueDecal));
        }

        // Publish multisample attachments once before resolved consumers.
        if (inputs.Deferred && inputs.Passes->GBufferResolve)
            AddExistingNode(graph, inputs.Passes->GBufferResolve);

        // Deferred: the AO writer is registered between the last G-Buffer
        // producer (Scene + DeferredOpaqueDecalPass) and DeferredLightingPass so
        // the builder's read-from-AOBuffer edge derivation discovers the
        // producer in registration order. DLP's `builder.Read(AOBuffer)` then
        // auto-derives the chain without per-pass DependsOnPass pinning. The
        // forward paths registered it above, ahead of ScenePass.
        if (inputs.Deferred || !inputs.Passes->ScenePrepass)
            RegisterScreenSpaceAONodes(graph, inputs);

        // Virtual Shadow Map page marking (#702). Registered here, after the last
        // depth writer, because it projects the FINISHED scene depth into the clip
        // levels — and ShadowPass, which consumes what it marks, is the first node
        // in the graph. The one-frame lag that creates is the system's design (see
        // VirtualShadowMap.h), not an ordering accident: registering it earlier
        // would mark against a depth buffer the frame has not finished writing.
        //
        // Deliberately BEFORE the deferred-only early-out below, so the forward and
        // Forward+ paths mark their pages too. It owns no render target, so it
        // never joins the SceneColor chain on any path.
        if (inputs.Passes->VirtualShadowMapMark)
        {
            graph.AddNode(PrepareGraphNode("VirtualShadowMapMarkPass", inputs.Passes->VirtualShadowMapMark));
        }

        if (!inputs.Deferred)
            return;

        // Hybrid ray-traced shadows (#1056). Deferred-only — the mask is
        // reconstructed from the G-Buffer's depth and world normal, so there is
        // nothing to trace from on the forward paths. Registered here, after
        // every G-Buffer writer and immediately before DeferredLightingPass, so
        // the builder derives the read edge on the mask in registration order
        // exactly the way it derives AOBuffer's. Its OTHER edge — on
        // RayTracingScenePass, which builds the acceleration structure it
        // traces against — cannot be derived that way because an acceleration
        // structure is not a graph resource, so the pass declares it by name.
        if (inputs.Passes->RayTracedShadow)
        {
            graph.AddNode(PrepareGraphNode("RayTracedShadowPass", inputs.Passes->RayTracedShadow));
        }

        // ReSTIR DI (#1140). Deferred-only for the same reason: the reservoirs
        // are built from the G-Buffer's depth, normal, albedo and flags, so there
        // is nothing to resample from on the forward paths. Registered after
        // RayTracedShadowPass and immediately before DeferredLightingPass, which
        // is the node that reads its radiance — so the builder derives that edge
        // in registration order the way it derives the shadow mask's. Its edge on
        // RayTracingScenePass is declared BY NAME, because an acceleration
        // structure is not a graph resource.
        if (inputs.Passes->ReSTIRDI)
        {
            graph.AddNode(PrepareGraphNode("ReSTIRDIPass", inputs.Passes->ReSTIRDI));
        }

        // ReSTIR GI (issue #1169), on the same terms and for the same reasons as
        // the DI node above, AFTER it. The order between the two is not a
        // preference: the GI tier's bounce vertex reads the PROBE CACHE as its
        // path tail, and the probe update pass has to have published its atlases
        // first - which it has, several nodes earlier - while the DI tier owns a
        // term this one never touches. Registering GI second also keeps
        // DeferredLightingPass the immediate successor of whichever of the two is
        // last, so the builder derives both radiance edges in registration order.
        if (inputs.Passes->ReSTIRPT)
        {
            graph.AddNode(PrepareGraphNode("ReSTIRPTPass", inputs.Passes->ReSTIRPT));
        }
        if (inputs.Passes->ReSTIRGI)
        {
            graph.AddNode(PrepareGraphNode("ReSTIRGIPass", inputs.Passes->ReSTIRGI));
        }

        graph.AddNode(PrepareGraphNode("DeferredLightingPass", inputs.Passes->DeferredLighting));
    }
} // namespace OloEngine::RenderPipelineBuilderInternal
