#include "OloEnginePCH.h"
#include "OloEngine/Core/DebugLevers.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/Renderer3DInternal.h"
#include "OloEngine/Core/PerformanceProfiler.h"
#include "OloEngine/Renderer/CameraRelative.h"
#include "OloEngine/Renderer/Commands/FrameResourceManager.h"
#include "OloEngine/Renderer/Debug/FrameCaptureManager.h"
#include "OloEngine/Renderer/Debug/GPUPassTimerPool.h"
#include "OloEngine/Renderer/Debug/GPUReadbackStats.h"
#include "OloEngine/Renderer/Debug/RendererProfiler.h"
#include "OloEngine/Renderer/Occlusion/OcclusionQueryPool.h"
#include "OloEngine/Renderer/Passes/ParticleRenderPass.h"
#include "OloEngine/Renderer/Passes/ShadowRenderPass.h"
#include "OloEngine/Renderer/Passes/SceneRenderPass.h"
#include "OloEngine/Renderer/GBuffer.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/Instancing/GPUFrustumCuller.h"

namespace OloEngine
{
    namespace
    {
        // The rendered corner of a depth source under a dynamic render scale
        // (#1822): the occlusion pyramid is storage-sized and the culls map
        // frame uv into it through HZBUVFactor * bounds, so its mip-0 copy
        // clamps to the corner and the unrendered margin, whatever it holds,
        // never reduces into the frame's edge texels. The full extent at
        // scale 1.0, which the copy treats as no clamp.
        void ClampOcclusionHZBToRenderedCorner(HZBGenerator& hzb, u32 width, u32 height, glm::vec2 bounds)
        {
            const glm::uvec2 extent = HZBGenerator::RenderedSourceExtent(width, height, bounds);
            hzb.SetSourceExtent(extent.x, extent.y);
        }
    } // namespace

    void Renderer3D::SetParticleRenderCallback(RenderCallback callback)
    {
        s_Data.Frame.PendingParticleRenderCallback = std::move(callback);
    }

    RHI::ResourceHandle Renderer3D::AcquireSoftParticleDepth()
    {
        if (!s_Data.Pipeline || !s_Data.Pipeline->SceneCompositePasses.Particle)
            return RHI::NullResource;
        return s_Data.Pipeline->SceneCompositePasses.Particle->AcquireSceneDepth();
    }

    void Renderer3D::SubmitFluidDraw(const FluidRenderData& draw)
    {
        s_Data.Frame.PendingFluidDraws.Add(draw);
    }

    void Renderer3D::SetUICompositeRenderCallback(RenderCallback callback)
    {
        s_Data.Frame.PendingUICompositeRenderCallback = std::move(callback);
    }

    void Renderer3D::SetSelectionOutlineEntityIDs(std::span<const i32> ids)
    {
        s_Data.Frame.SelectionOutlineEntityIDs.Reset();
        s_Data.Frame.SelectionOutlineEntityIDs.Append(ids.data(), static_cast<i64>(ids.size()));
    }

    void Renderer3D::GenerateOcclusionHZB()
    {
        OLO_PROFILE_FUNCTION();

        if (!s_Data.HZBOcclusionCullingEnabled)
            return;

        // Frozen culling camera (issue #726): stop regenerating. The depth that
        // just rendered is the OBSERVER's, and a pyramid built from it would
        // occlusion-cull against surfaces the frozen camera never saw -- a
        // plausible cut that is not the frozen one. Retaining the pre-freeze
        // pyramid keeps it paired with CullPrevViewProjectionMatrix, which is
        // pinned at the same instant, so the occlusion test stays exactly the
        // one the frozen camera made. OcclusionHZBValid deliberately stays true:
        // the pyramid is stale by design here, not missing.
        if (s_Data.View.CullingCameraFrozen)
            return;

        // Any path that fails to regenerate the pyramid must invalidate it:
        // leaving OcclusionHZBValid true would let next frame's phase-1 sample a
        // stale pyramid (older than PrevViewProjectionMatrix) and mis-cull.
        const Ref<SceneRenderPass>& scenePass = s_Data.Pipeline->FrameCorePasses.Scene;
        if (!scenePass)
        {
            s_Data.View.OcclusionHZBValid = false;
            return;
        }

        // Scene depth source: the G-Buffer depth in Deferred, the forward scene
        // target's depth attachment otherwise — mirrors SceneRenderPass's own
        // export resolution (SceneRenderPass.cpp). The depth attachment holds
        // the final geometry depth now that the whole graph has executed.
        //
        // The G-Buffer branch MUST be gated on the deferred path being active,
        // not merely on the G-Buffer existing: `SceneRenderPass::m_GBuffer` is
        // lazily created on the first Deferred frame and outlives the frames a
        // path switch is in flight (it is released when the graph is next
        // configured for another path, #1343), so `GetGBuffer()` can be non-null
        // on a frame that did not write it. In
        // Forward/Forward+ the scene renders to `GetTarget()`, NOT the G-Buffer,
        // so reading the retained-but-stale G-Buffer depth here builds the HZB
        // from a prior Deferred scene's depth — a false occlusion cull that
        // punches a hole in the forward frame. This surfaced as the #549
        // cross-test order-dependence (a Deferred test earlier in the shuffle
        // leaves the G-Buffer non-null), and is equally a runtime Deferred→
        // Forward path-switch bug. Mirror SceneRenderPass's `deferredActive &&
        // m_GBuffer` gate so the HZB always samples the depth the ACTIVE path
        // actually wrote this frame.
        //
        // The depth is taken from the graph's frame-epilogue read (#1331), not
        // from the pass object. EndScene declares it before the graph compiles
        // (before CompileFrameGraph), which roots the writers, keeps a
        // pooled SceneColor backing alive to the end of the frame, and resolves
        // it before the pool releases it. Reading scenePass->GetTarget() here
        // read a transient the pool had already taken back.
        const bool deferredActive = (s_Data.Settings.Path == RenderingPath::Deferred);
        const std::string_view depthSource = deferredActive ? ResourceNames::GBufferResolved : ResourceNames::SceneColor;
        RHI::ResourceHandle depthTex{};
        if (const Ref<Framebuffer> source = s_Data.RGraph ? s_Data.RGraph->GetFrameEpilogueFramebuffer(depthSource) : nullptr)
            depthTex = source->GetDepthAttachmentHandle();

        const auto& spec = scenePass->GetFramebufferSpecification();
        if (!depthTex.IsValid() || spec.Width == 0 || spec.Height == 0)
        {
            s_Data.View.OcclusionHZBValid = false;
            return;
        }

        // Resize is a cheap no-op once the power-of-2 bucket is stable. Max
        // reduction was selected once at Init (conservative occlusion: each
        // coarse texel keeps the FARTHEST nearest-surface depth beneath it).
        s_Data.OcclusionHZB.Resize(spec.Width, spec.Height);
        if (!s_Data.OcclusionHZB.IsValid())
        {
            s_Data.View.OcclusionHZBValid = false;
            return;
        }

        ClampOcclusionHZBToRenderedCorner(s_Data.OcclusionHZB, spec.Width, spec.Height,
                                          s_Data.RGraph ? s_Data.RGraph->GetRenderScaleBounds() : glm::vec2(1.0f));
        s_Data.OcclusionHZB.Generate(depthTex);
        RGOutOfBand::Note(RGOutOfBandBoundaries::OcclusionHZB, RGOutOfBandAccess::Write);
        // Valid from here on — next frame's instance cull may sample it.
        s_Data.View.OcclusionHZBValid = true;
    }

    GPUFrustumCuller::HZBOcclusionInputs Renderer3D::BuildCurrentOcclusionHZB(RHI::ResourceHandle depthTexture,
                                                                              u32 width, u32 height)
    {
        GPUFrustumCuller::HZBOcclusionInputs inputs; // Enabled = false by default

        if (!depthTexture.IsValid() || width == 0 || height == 0)
            return inputs;

        // Frozen culling camera (issue #726): refuse. This rebuild overwrites
        // the retained pyramid IN PLACE, so running it while frozen would
        // destroy the frozen depth every phase-1 cull is testing against. Both
        // callers already gate their two-phase paths on the freeze; this is the
        // backstop, because the failure it prevents is silent -- the frame still
        // renders, with a cut that is not the frozen one.
        if (s_Data.View.CullingCameraFrozen)
            return inputs;

        // Rebuild the persistent pyramid from THIS frame's partial depth
        // (occluders + phase-1 survivors). This overwrites the previous-frame
        // pyramid, which phase 1 already consumed at submission; the tail-of-
        // EndScene GenerateOcclusionHZB() rebuilds it again from the final depth
        // for next frame's phase 1.
        s_Data.OcclusionHZB.Resize(width, height);
        if (!s_Data.OcclusionHZB.IsValid())
            return inputs;
        ClampOcclusionHZBToRenderedCorner(s_Data.OcclusionHZB, width, height,
                                          s_Data.RGraph ? s_Data.RGraph->GetRenderScaleBounds() : glm::vec2(1.0f));
        s_Data.OcclusionHZB.Generate(depthTexture);
        RGOutOfBand::Note(RGOutOfBandBoundaries::OcclusionHZB, RGOutOfBandAccess::Write);

        inputs.Enabled = true;
        inputs.HZBTexture = s_Data.OcclusionHZB.GetHZBTexture();
        inputs.MipCount = s_Data.OcclusionHZB.GetMipCount();
        // Current-frame pyramid → reproject phase-2 bounds with the CURRENT VP.
        inputs.PrevViewProjection = s_Data.View.ViewProjectionMatrix;
        inputs.HZBSize = glm::vec2(static_cast<f32>(s_Data.OcclusionHZB.GetHZBWidth()),
                                   static_cast<f32>(s_Data.OcclusionHZB.GetHZBHeight()));
        // The cull maps FRAME uv into the pyramid through the corner of the
        // depth the pyramid was BUILT from (#1537), which the generator recorded:
        // a scale change since then (SetRenderScale, an upscale preset holding
        // the scale, a frozen culling camera) must not move it, or last frame's
        // depth is tested through the new corner (#1822).
        inputs.HZBUVFactor = s_Data.OcclusionHZB.GetGeneratedUVFactor();
        inputs.DepthBias = s_Data.HZBOcclusionDepthBias;
        return inputs;
    }

    GPUFrustumCuller::HZBOcclusionInputs Renderer3D::GetRetainedOcclusionHZB()
    {
        GPUFrustumCuller::HZBOcclusionInputs inputs; // Enabled = false by default

        // Same three-part guard RenderPipeline applies before handing the pyramid
        // to the instance cull: the global toggle (which also honours the
        // force-disable-culling debug override), the frame-0 / post-invalidation
        // validity flag, and the generator actually holding a texture.
        if (!IsHZBOcclusionCullingEnabled() || !s_Data.View.OcclusionHZBValid || !s_Data.OcclusionHZB.IsValid())
            return inputs;

        RGOutOfBand::Note(RGOutOfBandBoundaries::OcclusionHZB, RGOutOfBandAccess::ReadPreviousFrame);
        inputs.Enabled = true;
        inputs.HZBTexture = s_Data.OcclusionHZB.GetHZBTexture();
        inputs.MipCount = s_Data.OcclusionHZB.GetMipCount();
        // The pyramid is in LAST frame's screen space; the transforms the cull
        // reads are shifted by THIS frame's render origin, so the previous VP has
        // to be made relative to that same origin or `clip = VP_world *
        // relativePos` is garbage far from the origin (issue #429).
        inputs.PrevViewProjection = MakeViewProjectionRelative(s_Data.View.CullPrevViewProjectionMatrix, s_Data.View.RenderOrigin);
        inputs.HZBSize = glm::vec2(static_cast<f32>(s_Data.OcclusionHZB.GetHZBWidth()),
                                   static_cast<f32>(s_Data.OcclusionHZB.GetHZBHeight()));
        // The cull maps FRAME uv into the pyramid through the corner of the
        // depth the pyramid was BUILT from (#1537), which the generator recorded:
        // a scale change since then (SetRenderScale, an upscale preset holding
        // the scale, a frozen culling camera) must not move it, or last frame's
        // depth is tested through the new corner (#1822).
        inputs.HZBUVFactor = s_Data.OcclusionHZB.GetGeneratedUVFactor();
        inputs.DepthBias = s_Data.HZBOcclusionDepthBias;
        return inputs;
    }

    void Renderer3D::DispatchOcclusionPhase2(const GPUFrustumCuller::TwoPhaseCullResult& cull,
                                             const GPUFrustumCuller::HZBOcclusionInputs& currentHZB)
    {
        if (s_Data.GPUFrustumCuller)
        {
            ++s_Data.Frame.Stats.OcclusionPhase2Batches;
            s_Data.GPUFrustumCuller->DispatchPhase2(cull, currentHZB);
        }
    }

    GPUDrivenOcclusionPass* Renderer3D::GetGPUOcclusionPass()
    {
        if (!s_Data.Pipeline)
            return nullptr;
        return s_Data.Pipeline->RenderStreamPasses.GPUOcclusion.Raw();
    }

    DeferredGPUOcclusionPass* Renderer3D::GetDeferredGPUOcclusionPass()
    {
        if (!s_Data.Pipeline)
            return nullptr;
        return s_Data.Pipeline->SceneCompositePasses.DeferredGPUOcclusion.Raw();
    }

    void Renderer3D::EndScene()
    {
        OLO_PROFILE_FUNCTION();
        OLO_PERF_SCOPE_AUTO("Renderer3D::EndScene");

        // Closes this view's frame on every exit, and the physical frame with
        // it when a lone BeginScene opened one (ADR 0026).
        struct ViewFrameCloser
        {
            ViewFrameCloser() = default;
            ViewFrameCloser(const ViewFrameCloser&) = delete;
            ViewFrameCloser& operator=(const ViewFrameCloser&) = delete;
            ~ViewFrameCloser()
            {
                Renderer3D::EndViewFrame();
            }
        };
        const ViewFrameCloser closeViewFrame;

        // Commit exactly once per scene/view frame, before pass configuration
        // can expose the buffers to consumers. StorageBuffer::SetData is the
        // shared GL/Vulkan path; Vulkan snapshots these writes in command order.
        // Binding stays pass-local because the portable SSBO namespace is full;
        // the raster consumer added by #994 will bind immediately before use.
        if (s_Data.Frame.GPUSceneExtractionActive)
        {
            ExtractGPUSceneEnvironment();
            // Close the deformed-vertex producer's frame BEFORE GPU Scene
            // commits (#1229). It uploads the bone palettes its queued
            // dispatches read and retires the surfaces nothing offered this
            // frame — the same retire-by-absence rule GPU Scene applies to its
            // own records, on the same frame, so a despawned character's
            // deformed buffer and the record that named it die together.
            s_Data.DeformedSurfaces.EndFrame();
            s_Data.VegetationSurfaces.FinishExtraction(s_Data.SceneGPU);
            // The groom coats' ray-space proxies (#1253), on the same frame
            // and under the same retire-by-absence rule. It reads this
            // frame's request vector directly and keeps nothing past the
            // call, so a second camera replacing that vector cannot leave a
            // dangling read behind.
            //
            // Not on a frame whose vegetation casters are incomplete (#1870):
            // the scene then withholds BOTH TLAS addresses (the shadow one
            // needs every caster, the full one every group), so no ray reads
            // a coat proxy built now. The acceptance hybrid cell paid 30-100 ms
            // of GroomProxy::Deform/Pack/GpuStage a frame for them. The coats
            // count as NotRequested, which is what they are, and the
            // vegetation stats say why (tlasWithheld, pressure). Only once the
            // shadow TLAS is ALREADY withheld: one incomplete frame after a
            // published run keeps the coats, so demand at the budget does not
            // throw them away and rebuild them each time it flips. Back to
            // complete, the coats rebuild inside the TLAS recovery run.
            const bool vegetationLetsRaysRead =
                s_Data.VegetationSurfaces.GetStats().CastersComplete || !s_Data.SceneRT.IsShadowTlasWithheld();
            s_Data.GroomSurfaces.Extract(s_Data.SceneGPU,
                                         std::span<const GroomStrandRequest>(s_Data.Frame.GroomStrandRequests.GetData(),
                                                                             static_cast<sizet>(s_Data.Frame.GroomStrandRequests.Num())),
                                         WantsRayTracingGrooms() && vegetationLetsRaysRead, s_Data.Settings.GroomDetailBias);
            if (s_Data.VegetationSurfaces.GetStats().HistoryReset)
            {
                // A change of the TRACED vegetation (plants entering or leaving
                // the scene, a tier or time-resolution switch, a lost wind
                // history) cannot be reprojected from raster velocity: the
                // raster plant did not move, its ray-traced stand-in did. Reset
                // the histories whose samples hit that stand-in (#1354): the
                // shadow mask, and the reservoirs whose visibility and bounce
                // rays trace the same TLAS. TAA accumulates the raster frame,
                // which did not change, so it is left alone: before #1354 a
                // camera move that re-sliced the plants (10 of 12 frames of a
                // live dolly through the IntegratedRenderer meadow) threw the
                // whole raster history away with it.
                // ReSTIR PT's path records bounce off the same stand-ins (#1348).
                for (const TemporalHistoryEffect effect :
                     { TemporalHistoryEffect::RayTracedShadow, TemporalHistoryEffect::ReSTIRDI,
                       TemporalHistoryEffect::ReSTIRGI, TemporalHistoryEffect::ReSTIRPT })
                    InvalidateWorldTemporalHistories(effect);
            }
            if (s_Data.GroomSurfaces.GetStats().StreamingInvalidations != 0)
            {
                // A shape/time-resolution switch cannot be reprojected from
                // raster velocity. Reset the histories that consume hybrid RT.
                InvalidateWorldTemporalHistories(TemporalHistoryEffect::RayTracedShadow);
                InvalidateWorldTemporalHistories(TemporalHistoryEffect::TAA);
            }
            const GPUSceneFrameUpdate& frameUpdate = s_Data.SceneGPU.EndExtraction();
            ++s_Data.PhysicalFrame.Counters.PoseHistoryRotations;
            s_Data.SceneGPU.Upload();
            // The deferred path's material table. Kept while ANY view shades
            // deferred (ADR 0026): a later view of this frame may be the one
            // that reads it, and it refreshes it itself below.
            if (s_Data.Settings.Path == RenderingPath::Deferred)
                s_Data.RasterMaterialTextures.Update(s_Data.SceneGPU);
            else if (!AnyViewRendersDeferred())
                s_Data.RasterMaterialTextures.Shutdown();
            // The path tracer's tables (#1055), committed right after the
            // records they resolve against and before any pass can read them:
            // the material texture table first (the emissive table reads an
            // emitter's map offset from it), then the area-light table.
            s_Data.PathTracerMaterialTextures.EndFrame(s_Data.SceneGPU);
            s_Data.PathTracerEmissive.EndFrame(s_Data.SceneGPU, s_Data.PathTracerMaterialTextures);
            // A DIRTY RECORD IS A SCENE MUTATION. RecordTable::Commit marks a
            // slot dirty only when its bytes changed (or it is new), so any
            // non-empty range after commit means something the tracer shades —
            // an instance transform, a material factor, a light, the
            // environment — is not what last frame's samples saw, and an
            // accumulation that kept summing would converge to a mixture of
            // two scenes. Unscoped: the cause maps to the SceneContent
            // dependency, which only a history that cannot reproject declares
            // (the path tracer's planes); TAA, SSR and SSGI survive a moving
            // object by design and do not declare it.
            // The path tracer's two by-address tables are part of the same
            // integrand: a map that resolves a frame late changes what every
            // hit shades with, and a table whose upload failed turns a term off,
            // neither with a dirty range of its own.
            // The scene is every view's: each view's histories take the
            // invalidation, not only those of the view that extracted.
            if (!frameUpdate.m_InstanceDirtyRanges.IsEmpty() || !frameUpdate.m_GeometryDirtyRanges.IsEmpty() ||
                !frameUpdate.m_MaterialDirtyRanges.IsEmpty() || !frameUpdate.m_LightDirtyRanges.IsEmpty() ||
                !frameUpdate.m_EnvironmentDirtyRanges.IsEmpty() || s_Data.PathTracerMaterialTextures.ChangedThisFrame() ||
                s_Data.PathTracerEmissive.ChangedThisFrame() || s_Data.Scene.EnvironmentContentChanged)
            {
                ForEachViewResident([](RendererViewResident& view)
                                    {
                                        if (view.RGraph)
                                            view.RGraph->InvalidateTemporalHistories(TemporalHistoryInvalidationCause::SceneMutated);
                                        if (view.Pipeline)
                                            ++view.Pipeline->ReSTIRPTSceneEpoch; });
            }
            // Consumed: a sky that keeps changing raises it again next frame.
            s_Data.Scene.EnvironmentContentChanged = false;
            // The commit-to-consumer step (issue #994): slots and generations
            // are final here, so every draw link staged during submission is
            // turned into the record it names, once, before any pass can read
            // a buffer. Command dispatch resolves nothing itself.
            ResolveGPUSceneDrawLinks();
            RendererProfiler::GetInstance().SetGPUSceneStats(s_Data.SceneGPU.GetLastFrameUpdate().m_Stats);
            RendererProfiler::GetInstance().SetGPUSceneDrawLinkCounts(s_Data.Frame.GPUSceneLinkedDraws,
                                                                      s_Data.Frame.GPUSceneUnlinkedDraws);
            s_Data.Frame.GPUSceneExtractionActive = false;
            s_Data.PhysicalFrame.SceneExtracted = true;
            ++s_Data.PhysicalFrame.Counters.SceneExtractions;
        }
        else if (s_Data.PhysicalFrame.LinkingDraws)
        {
            // A later view of a frame whose scene is already committed (ADR
            // 0026): nothing is extracted, deformed, rebuilt or retired a
            // second time. What it does is resolve the links its draws staged
            // against the committed records, and bring the deferred path's
            // material table up to them if this is the view that reads it.
            if (s_Data.Settings.Path == RenderingPath::Deferred)
                s_Data.RasterMaterialTextures.Update(s_Data.SceneGPU);
            ResolveGPUSceneDrawLinks();
            RendererProfiler::GetInstance().SetGPUSceneDrawLinkCounts(s_Data.Frame.GPUSceneLinkedDraws,
                                                                      s_Data.Frame.GPUSceneUnlinkedDraws);
        }

        // Cull whole records only after both primary and later views have
        // resolved their links, before the graph sees the pass buckets.
        FlushInstanceCulls();
        auto& pipeline = *s_Data.Pipeline;

        if (!s_Data.RGraph)
        {
            OLO_CORE_ERROR("Renderer3D::EndScene: Render graph is null!");
            return;
        }

        {
            OLO_PERF_SCOPE_AUTO("Renderer3D::ConfigurePassesForFrame");
            pipeline.ConfigurePassesForFrame(s_Data);
        }

        // Compile the frame graph AFTER per-frame pass configuration, so the
        // declaration configuration sees this frame's enables and readiness.
        // One immutable configuration keys both the blackboard populate and
        // every pass's Setup() (issue #1333); while its key holds, both are
        // served from the cache.
        // The final occlusion-pyramid rebuild reads the scene depth after the
        // graph (#1331): declared before the compile, because it is part of
        // the plan. Both names are managed so a path switch drops the stale
        // one; Declare/Remove invalidate the compiled plan only when the set
        // of epilogue reads actually changes.
        {
            constexpr std::string_view consumer = "Renderer3D::GenerateOcclusionHZB";
            const bool deferredActive = (s_Data.Settings.Path == RenderingPath::Deferred);
            const std::string_view wanted = deferredActive ? ResourceNames::GBufferResolved : ResourceNames::SceneColor;
            const std::string_view other = deferredActive ? ResourceNames::SceneColor : ResourceNames::GBufferResolved;
            s_Data.RGraph->RemoveFrameEpilogueRead(other);
            if (s_Data.HZBOcclusionCullingEnabled)
                s_Data.RGraph->DeclareFrameEpilogueRead(wanted, consumer);
            else
                s_Data.RGraph->RemoveFrameEpilogueRead(wanted);
        }

        {
            OLO_PERF_SCOPE_AUTO("Renderer3D::CompileFrameGraph");
            pipeline.CompileFrameGraph(s_Data);
        }

        bool buildStatsChanged = false;
        {
            const auto& buildStats = s_Data.RGraph->GetLastBuildStats();
            // This VIEW's last stats (RendererViewReported): two views of
            // different configuration would otherwise change them every frame.
            auto& reported = s_Data.Reported;

            buildStatsChanged = !reported.HasBuildStats ||
                                buildStats.PassesVisited != reported.BuildStats.PassesVisited ||
                                buildStats.DeclaredReads != reported.BuildStats.DeclaredReads ||
                                buildStats.DeclaredWrites != reported.BuildStats.DeclaredWrites ||
                                buildStats.DerivedEdges != reported.BuildStats.DerivedEdges ||
                                buildStats.OrderSensitiveResults != reported.BuildStats.OrderSensitiveResults;

            if (buildStatsChanged)
            {
                if (Levers::RenderGraphDiagnostics())
                {
                    OLO_CORE_TRACE("RenderGraph BuildFrameGraph stats: passes={}, reads={}, writes={}, derivedEdges={}, orderSensitiveResults={}",
                                   buildStats.PassesVisited,
                                   buildStats.DeclaredReads,
                                   buildStats.DeclaredWrites,
                                   buildStats.DerivedEdges,
                                   buildStats.OrderSensitiveResults);
                }
                reported.BuildStats = buildStats;
                reported.HasBuildStats = true;
            }
        }

        bool validateCompiledHazards = Levers::RenderGraphDiagnostics();
#if !defined(OLO_DIST)
        validateCompiledHazards = validateCompiledHazards || buildStatsChanged;
#endif

        if (validateCompiledHazards)
        {
            const auto compiledHazards = s_Data.RGraph->ValidateCompiledResourceHazards();
            if (!compiledHazards.IsEmpty())
            {
                OLO_CORE_ERROR("Renderer3D::EndScene: compiled RenderGraph validation found {} resource hazards — see previous log entries for details.",
                               compiledHazards.Num());
                OLO_CORE_ASSERT(compiledHazards.IsEmpty(), "Compiled RenderGraph resource hazard detected (see log). Fix the offending setup-time resource declarations or ordering edges.");
            }
            else if (Levers::RenderGraphDiagnostics() && buildStatsChanged)
            {
                OLO_CORE_TRACE("Renderer3D::EndScene: compiled RenderGraph validation passed.");
            }
            else
            {
                // No additional handling required.
            }
        }

        pipeline.BeginExternalLineages(s_Data);
        s_Data.RGraph->Execute();
        pipeline.EndExternalLineages(s_Data);

        // Rebuild the persistent Hi-Z occlusion pyramid (#431) from this frame's
        // final scene depth and retain it for next frame's GPU instance cull.
        // Runs after Execute() so geometry depth is complete; no-op when HZB
        // occlusion is disabled.
        GenerateOcclusionHZB();

        // Central frame-capture commit (issue #463 / #316). The whole render
        // graph has now executed, so every command-bucket pass (Scene, Water,
        // Foliage, Decal, ForwardOverlay) has accumulated its own per-pass bucket
        // into the pending capture. Commit it here — relocated out of
        // SceneRenderPass::OnFrameEnd, which used to commit mid-graph (before the
        // other passes ran) and thus only ever captured the scene pass's bucket.
        // No-op when not capturing.
        FrameCaptureManager::GetInstance().CommitFrame();

        // End occlusion query frame after render graph execution
        if (s_Data.OcclusionCullingEnabled)
        {
            OcclusionQueryPool::GetInstance().EndFrame();
        }

        // Store current VP as previous for next frame's motion blur, and the
        // jitter it carried with it, so the velocity writers take out exactly
        // the offset that VP put on every vertex (#1552).
        s_Data.View.PrevViewProjectionMatrix = s_Data.View.ViewProjectionMatrix;
        s_Data.View.PrevJitterUV = s_Data.View.CurrJitterUV;
        s_Data.View.PreviousViewPos = s_Data.View.ViewPos;
        s_Data.View.HasPreviousViewPosition = true;
        // The culling camera's own history rotates only while unfrozen, so it
        // keeps describing the pyramid GenerateOcclusionHZB() last produced
        // (issue #726). Two matrices because they answer different questions:
        // PrevViewProjectionMatrix is "where was the camera last frame" (motion
        // vectors), CullPrevViewProjectionMatrix is "what VP does the bound
        // depth pyramid correspond to".
        if (!s_Data.View.CullingCameraFrozen)
            s_Data.View.CullPrevViewProjectionMatrix = s_Data.View.CullViewProjectionMatrix;

        // Don't return the allocator to the pool - it's managed by FrameResourceManager
        // The allocator will be reset at the start of the next frame when this buffer is reused
        const auto clearRenderStreamAllocator = [](CommandBufferRenderPass* node)
        {
            if (node)
                node->SetCommandAllocator(nullptr);
        };
        pipeline.ForEachRenderStreamNode(clearRenderStreamAllocator);

        // Close the GPU readback-stats frame (issue #721): barrier, copy the live
        // stats block into the next ring slot, fence it. Here — after the graph,
        // the HZB rebuild and the capture commit — because everything above can
        // publish a counter, and a copy issued earlier would silently omit
        // whatever ran after it. That omission is invisible: the number is still
        // a plausible number, just a smaller one.
        GPUReadbackStats::EndFrame();
        // The foliage cull slots' overflow demand (#1581), copied out here for
        // the same reason: every cull of the frame has run, and an epilogue
        // copy waits on nothing a later pass of this frame needed.
        if (auto shadowPass = s_Data.Pipeline->FrameCorePasses.Shadow; shadowPass)
            shadowPass->CaptureFoliageCullDemand();

        // Stamp the whole-frame GPU end timestamp after all of this frame's GPU
        // work has been submitted (graph execute, HZB rebuild, capture commit).
        GPUPassTimerPool::GetInstance().EndFrame();

        auto& profiler = RendererProfiler::GetInstance();
        if (auto* geometry = static_cast<SceneRenderPass*>(GetRenderStreamNode(RenderStreamType::Geometry)))
            profiler.SetSkinnedBatchedCommands(geometry->GetCommandBucket().GetStatistics().SkinnedBatchedCommands);
        profiler.EndFrame();

        // End frame for double-buffered resources (inserts GPU fence). Once
        // per physical frame: a bracketed frame ends them in EndFrame, after
        // its last view (ADR 0026).
        if (!s_Data.PhysicalFrame.Explicit && s_Data.PhysicalFrame.FrameResourcesBegun)
        {
            FrameResourceManager::Get().EndFrame();
            s_Data.PhysicalFrame.FrameResourcesBegun = false;
        }

        // Check every out-of-band access this frame made against what the
        // compiled graph declared (#1331). Logged once per distinct result and
        // kept for olo_render_graph_schedule; not an assert, because the
        // negative controls provoke exactly these hazards on purpose. Stripped
        // in Dist like the compiled-hazard validation above.
#if !defined(OLO_DIST)
        (void)s_Data.RGraph->ValidateOutOfBandLedger();
#endif
        s_Data.RGraph->GetOutOfBandLedger().EndFrame();
    }

    FrameGraphDeclarationStats Renderer3D::GetFrameGraphDeclarationStats()
    {
        return s_Data.Pipeline ? s_Data.Pipeline->GetDeclarationStats() : FrameGraphDeclarationStats{};
    }

    void Renderer3D::ResetFrameGraphDeclarationStats()
    {
        if (s_Data.Pipeline)
            s_Data.Pipeline->ResetDeclarationStats();
    }
} // namespace OloEngine
