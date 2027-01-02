#include "OloEnginePCH.h"

#include <span>
#include "OloEngine/Core/DebugLevers.h"
#include "OloEngine/Core/LaunchProgress.h"
#include "OloEngine/Renderer/Upscaling/TemporalUpscalePolicy.h"
#include "OloEngine/Accessibility/AccessibilitySettings.h"
#include "OloEngine/Renderer/DisplayOutput.h"
#include "OloEngine/Renderer/PipelineManifest.h"
#include "OloEngine/Renderer/HeapBindingSeam.h"
#include "OloEngine/Renderer/RHI/RHIProjectionSeam.h"
#include "OloEngine/Renderer/Renderer3DInternal.h"
#include "OloEngine/Renderer/Instancing/GPUFrustumCuller.h"
#include "OloEngine/Core/PerformanceProfiler.h"
#include "OloEngine/Utils/PlatformUtils.h"
#include "OloEngine/Precipitation/PrecipitationSystem.h"
#include "OloEngine/Precipitation/ScreenSpacePrecipitation.h"
#include "OloEngine/Renderer/Commands/CommandDispatch.h"
#include "OloEngine/Renderer/Commands/FrameDataBuffer.h"
#include "OloEngine/Renderer/Commands/FrameResourceManager.h"
#include "OloEngine/Renderer/Debug/GPUPassTimerPool.h"
#include "OloEngine/Renderer/Debug/RenderGraphResourceIdentity.h"
#include "OloEngine/Renderer/Debug/RendererProfiler.h"
#include "OloEngine/Renderer/Debug/GPUReadbackStats.h"
#include "OloEngine/Renderer/Debug/ShaderDebugDraw.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/GBuffer.h"
#include "OloEngine/Renderer/GPUResourceQueue.h"
#include "OloEngine/Renderer/Occlusion/OcclusionCuller.h"
#include "OloEngine/Renderer/Occlusion/OcclusionQueryPool.h"
#include "OloEngine/Renderer/Occlusion/OcclusionState.h"
#include "OloEngine/Renderer/OITBlendState.h"
#include "OloEngine/Renderer/CameraRelative.h"
#include "OloEngine/Renderer/CloudNoise.h"
#include "OloEngine/Renderer/CloudShadowMap.h"
#include "OloEngine/Renderer/MountainShadeMap.h"
#include "OloEngine/Renderer/VolumetricShadowMap.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/RenderPipelineBuilder.h"
#include "OloEngine/Renderer/ReSTIR/ReSTIRPTGPU.h"
#include "OloEngine/Renderer/LightingSignalContract.h"
#include "OloEngine/Renderer/ShaderLibrary.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"
#include "OloEngine/Renderer/ShaderResourceRegistry.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Renderer/TextureCubemap.h"
#include "OloEngine/Renderer/UniformBuffer.h"
#include "OloEngine/Renderer/VirtualGeometry/VirtualMeshRegistry.h"
#include "OloEngine/Renderer/Water/WaterRainRippleSystem.h"
#include "OloEngine/Renderer/Water/WaterSpraySystem.h"
#include "OloEngine/Snow/SnowRelief.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <utility>
#include <variant>

namespace OloEngine
{
    namespace
    {
        // The Snow block's lanes for a published map (issue #2165).
        void PackSnowSurface(SnowUBOData& gpu, const SnowSurfaceSettings& look, const SnowSurfaceMap& map,
                             const glm::mat4& projection, f32 viewHeight, u32 detail)
        {
            gpu.MapU = glm::vec4(map.GetWorldToU(), static_cast<f32>(map.GetColumns()));
            gpu.MapV = glm::vec4(map.GetWorldToV(), static_cast<f32>(map.GetRows()));
            // abs: projection[1][1] is negative on Vulkan.
            const f32 focal = std::max(std::abs(projection[1][1]), 1e-3f);
            gpu.MapInfo = glm::vec4(SnowSurfaceMap::kMaxDepthMetres, 2.0f / (focal * std::max(viewHeight, 1.0f)), static_cast<f32>(detail),
                                    static_cast<f32>(map.GetRunColumns()));
            const f32 wind = glm::radians(look.WindDirectionDegrees);
            gpu.WindAndOutside = glm::vec4(std::sin(wind), std::cos(wind), map.GetOutsideRange());
            for (i32 i = 0; i < 8; ++i)
                gpu.OutsideDepth[i / 4][i % 4] = map.GetOutsideDepth()[static_cast<sizet>(i)];
            gpu.SurfaceShape = glm::vec4(look.SlopeStart, look.SlopeFull, look.HalfCoverDepth, look.GroomerWidth);
            gpu.SurfaceShape2 = glm::vec4(look.CorduroySpacing, map.GetOutsideTypical());
            gpu.TreeSnow = glm::vec4(look.TreeAlbedo, look.TreeSnow);
            const std::array looks{ &look.Powder, &look.Packed, &look.Groomed, &look.Tracked, &look.Ice, &look.Wet };
            for (i32 i = 0; i < 6; ++i)
            {
                const SnowSurfaceLook& one = *looks[static_cast<sizet>(i)];
                gpu.Look[i] = glm::vec4(one.Albedo, one.Roughness);
                gpu.LookRelief[i / 4][i % 4] = one.Relief;
            }
        }

        // Whether the skin diffusion pass runs this frame. The ONE place the
        // answer is decided, because three sites need the same one: the
        // pass's own settings, the scratch target's declaration and the
        // blackboard fingerprint — two of them disagreeing is a declared target
        // with no writer, or a stale cached graph.
        //
        // OFF UNDER A MATERIAL DEBUG VIEW OTHER THAN DIFFUSE (issue #1394). The
        // pass ADDS blur(aux) - aux into scene colour in place, and under a
        // debug view scene colour is no longer the composite: the deferred
        // lighting pass has returned the Specular, Transmission, profile-id or
        // mask output instead. The high-pass of the DIFFUSE half then lands on
        // top of it, and the Transmission view of a backlit head showed every
        // silhouette and crease as an edge — at version 1, where the term it
        // claims to show is identically zero. The Diffuse view keeps the pass:
        // the diffused diffuse half is the thing that view is for. The deferred
        // G-Buffer DEBUG CHANNEL views (albedo, normal, ...) are the same case
        // and are covered too.
        //
        // Passes that MULTIPLY scene colour in place (AO apply) are not gated
        // here: a multiply cannot put signal into a view that should be black,
        // and an add can, which is how this one was found.
        //
        // A lighting tap (#1526) is the same case on EVERY path: the tapped
        // scene colour holds one term, and the diffusion's add would put the
        // skin's diffuse difference into it. This gate is also how the tap
        // reaches the frame-graph fingerprint (SkinDiffusionEnabled is hashed).
        //
        // OFF WHEN NO ASSIGNED PROFILE DIFFUSES (#1396). The pass already skipped
        // both draws then, but only after the graph had allocated its scratch and
        // both input snapshots and run the two full-screen snapshot copies: 41.5 MB
        // of transients at 1080p in every scene without skin, measured by
        // SkinMemoryEvidence. Gating here keeps all three sites in step.
        [[nodiscard]] bool SkinDiffusionRunsThisFrame(const SkinDiffusionSettings& settings, RenderingPath path,
                                                      MaterialDebugView materialDebug, i32 deferredDebugChannel,
                                                      LightingTap lightingTap, bool anyProfileDiffuses) noexcept
        {
            if (!settings.Enabled || !anyProfileDiffuses || LightingTapReplacesSceneColor(lightingTap))
                return false;
            const bool deferred = path == RenderingPath::Deferred;
            const bool isolatingAMaterialView = (materialDebug != MaterialDebugView::None) &&
                                                (materialDebug != MaterialDebugView::Diffuse);
            const bool isolatingAGBufferChannel = deferredDebugChannel != 0;
            return !(deferred && (isolatingAMaterialView || isolatingAGBufferChannel));
        }

        constexpr ImageFormat kTemporalHistoryFormat = ImageFormat::RGBA16F;
        constexpr u32 kSSGIHistoryLayoutVersion = 1u;

        constexpr TemporalHistoryKey kSSGIHistoryKey{
            .Effect = TemporalHistoryEffect::SSGI,
            .View = 0,
            .Resolution = TemporalHistoryResolution::Scene,
            .Plane = TemporalHistoryPlane::Signal,
        };
        // TAA's surface plane (#1256): last frame's G-Buffer RT3, so the
        // resolve can compare this pixel's COVERAGE and MATERIAL PROFILE
        // against the frame it is blending with. Display band, because TAA
        // runs after any upscale.
        constexpr u32 kTAASurfaceHistoryLayoutVersion = 1u;
        constexpr TemporalHistoryKey kTAASurfaceHistoryKey{
            .Effect = TemporalHistoryEffect::TAA,
            .View = 0,
            .Resolution = TemporalHistoryResolution::Display,
            .Plane = TemporalHistoryPlane::SurfaceGeometry,
        };
        // TAA's, SSR's and the cloudscape's accumulated colour (#1348). They
        // were renderer-owned textures with a bool of their own until #1348, so
        // no invalidation ever reached them: a camera cut, a projection change,
        // a sampling-sequence restart and every Manual(TAA) reset dropped the
        // registry planes around them and kept the colour they blend with.
        // Dropping TAA's surface plane alone even turned its coverage term
        // OFF, so the history it kept was trusted more, not less. In the
        // registry they share SSGI's reprojection dependencies and lineage.
        constexpr u32 kTAAHistoryLayoutVersion = 1u;
        constexpr TemporalHistoryKey kTAAHistoryKey{
            .Effect = TemporalHistoryEffect::TAA,
            .View = 0,
            .Resolution = TemporalHistoryResolution::Display,
            .Plane = TemporalHistoryPlane::Signal,
        };
        // Alpha carries the view depth its depth-confidence test reads.
        constexpr u32 kSSRHistoryLayoutVersion = 1u;
        constexpr TemporalHistoryKey kSSRHistoryKey{
            .Effect = TemporalHistoryEffect::SSR,
            .View = 0,
            .Resolution = TemporalHistoryResolution::Scene,
            .Plane = TemporalHistoryPlane::Signal,
        };
        // Half the cloudscape pass's size, rounded up: the resolved scratch the
        // pass extracts from.
        constexpr u32 kCloudsHistoryLayoutVersion = 1u;
        constexpr TemporalHistoryKey kCloudsHistoryKey{
            .Effect = TemporalHistoryEffect::Cloudscape,
            .View = 0,
            .Resolution = TemporalHistoryResolution::Half,
            .Plane = TemporalHistoryPlane::Signal,
        };
        constexpr TemporalHistoryKey kSSGISurfaceHistoryKey{
            .Effect = TemporalHistoryEffect::SSGI,
            .View = 0,
            .Resolution = TemporalHistoryResolution::Scene,
            .Plane = TemporalHistoryPlane::SurfaceGeometry,
        };
        constexpr TemporalHistoryKey kSSGIFirstMomentsHistoryKey{
            .Effect = TemporalHistoryEffect::SSGI,
            .View = 0,
            .Resolution = TemporalHistoryResolution::Scene,
            .Plane = TemporalHistoryPlane::MomentsFirst,
        };
        constexpr TemporalHistoryKey kSSGISecondMomentsHistoryKey{
            .Effect = TemporalHistoryEffect::SSGI,
            .View = 0,
            .Resolution = TemporalHistoryResolution::Scene,
            .Plane = TemporalHistoryPlane::MomentsSecond,
        };
        // Hybrid ray-traced shadows (issue #1056). Three planes, the same
        // shape SSGI uses: the resolved visibility, the packed surface plane
        // its disocclusion test compares against, and the moment pair that
        // drives the spatial filter's radius.
        constexpr u32 kRayTracedShadowHistoryLayoutVersion = 1u;
        constexpr TemporalHistoryKey kRayTracedShadowHistoryKey{
            .Effect = TemporalHistoryEffect::RayTracedShadow,
            .View = 0,
            .Resolution = TemporalHistoryResolution::Scene,
            .Plane = TemporalHistoryPlane::Signal,
        };
        constexpr TemporalHistoryKey kRayTracedShadowSurfaceHistoryKey{
            .Effect = TemporalHistoryEffect::RayTracedShadow,
            .View = 0,
            .Resolution = TemporalHistoryResolution::Scene,
            .Plane = TemporalHistoryPlane::SurfaceGeometry,
        };
        constexpr TemporalHistoryKey kRayTracedShadowMomentsHistoryKey{
            .Effect = TemporalHistoryEffect::RayTracedShadow,
            .View = 0,
            .Resolution = TemporalHistoryResolution::Scene,
            .Plane = TemporalHistoryPlane::MomentsFirst,
        };

        // The GPU reference path tracer's accumulation (issue #1055): four
        // RGBA32F planes at the scene band — the radiance sum with the sample
        // count in alpha, the squared sums, the first-hit albedo sum and the
        // first-hit normal sum. 32-bit on purpose: a sum of thousands of
        // samples loses its low bits in half precision, and the sample count
        // has to stay an exact integer.
        constexpr u32 kPathTracerHistoryLayoutVersion = 1u;
        constexpr TemporalHistoryKey kPathTracerHistoryKey{
            .Effect = TemporalHistoryEffect::PathTracer,
            .View = 0,
            .Resolution = TemporalHistoryResolution::Scene,
            .Plane = TemporalHistoryPlane::Signal,
        };
        constexpr TemporalHistoryKey kPathTracerMomentsHistoryKey{
            .Effect = TemporalHistoryEffect::PathTracer,
            .View = 0,
            .Resolution = TemporalHistoryResolution::Scene,
            .Plane = TemporalHistoryPlane::MomentsSecond,
        };
        constexpr TemporalHistoryKey kPathTracerAlbedoHistoryKey{
            .Effect = TemporalHistoryEffect::PathTracer,
            .View = 0,
            .Resolution = TemporalHistoryResolution::Scene,
            .Plane = TemporalHistoryPlane::Albedo,
        };
        constexpr TemporalHistoryKey kPathTracerNormalHistoryKey{
            .Effect = TemporalHistoryEffect::PathTracer,
            .View = 0,
            .Resolution = TemporalHistoryResolution::Scene,
            .Plane = TemporalHistoryPlane::SurfaceGeometry,
        };

        // ReSTIR DI (issue #1140): five RGBA32F planes at the scene band — the
        // three planes one packed reservoir occupies, the #976 surface record
        // those reservoirs were selected against, and the resolved moments the
        // Variance view reads.
        //
        // 32-bit is not a default here. A reservoir carries an emitter POSITION,
        // and the shift Jacobian is a ratio of squared distances to that point:
        // half-precision drift in the position moves the Jacobian, which is the
        // one term whose error is invisible in the image. The LAYOUT VERSION is
        // what makes a packing change invalidate last frame's reservoirs instead
        // of reinterpreting them — reading a v1 reservoir as v2 is not a crash,
        // it is a plausible wrong image.
        constexpr u32 kReSTIRDIHistoryLayoutVersion = ReSTIR::kReservoirLayoutVersion;
        constexpr TemporalHistoryKey kReSTIRDIReservoirSampleHistoryKey{
            .Effect = TemporalHistoryEffect::ReSTIRDI,
            .View = 0,
            .Resolution = TemporalHistoryResolution::Scene,
            .Plane = TemporalHistoryPlane::ReservoirSample,
        };
        constexpr TemporalHistoryKey kReSTIRDIReservoirRadianceHistoryKey{
            .Effect = TemporalHistoryEffect::ReSTIRDI,
            .View = 0,
            .Resolution = TemporalHistoryResolution::Scene,
            .Plane = TemporalHistoryPlane::ReservoirRadiance,
        };
        constexpr TemporalHistoryKey kReSTIRDIReservoirStateHistoryKey{
            .Effect = TemporalHistoryEffect::ReSTIRDI,
            .View = 0,
            .Resolution = TemporalHistoryResolution::Scene,
            .Plane = TemporalHistoryPlane::ReservoirState,
        };
        constexpr TemporalHistoryKey kReSTIRDISurfaceHistoryKey{
            .Effect = TemporalHistoryEffect::ReSTIRDI,
            .View = 0,
            .Resolution = TemporalHistoryResolution::Scene,
            .Plane = TemporalHistoryPlane::SurfaceGeometry,
        };
        constexpr TemporalHistoryKey kReSTIRDIMomentsHistoryKey{
            .Effect = TemporalHistoryEffect::ReSTIRDI,
            .View = 0,
            .Resolution = TemporalHistoryResolution::Scene,
            .Plane = TemporalHistoryPlane::MomentsFirst,
        };

        // ReSTIR GI (#1169). The same five planes, at ITS OWN layout version.
        // Sharing DI's number would make a DI packing bump invalidate GI's
        // reservoirs for a change that cannot affect them, which reads as "the
        // tier restarts by itself": the two layouts share an ENCODING but not a
        // SHAPE, because DI's identity lane carries a light index and GI's
        // carries a sample age.
        constexpr u32 kReSTIRGIHistoryLayoutVersion = ReSTIR::kGIReservoirLayoutVersion;
        constexpr TemporalHistoryKey kReSTIRGIReservoirSampleHistoryKey{
            .Effect = TemporalHistoryEffect::ReSTIRGI,
            .View = 0,
            .Resolution = TemporalHistoryResolution::Scene,
            .Plane = TemporalHistoryPlane::ReservoirSample,
        };
        constexpr TemporalHistoryKey kReSTIRGIReservoirRadianceHistoryKey{
            .Effect = TemporalHistoryEffect::ReSTIRGI,
            .View = 0,
            .Resolution = TemporalHistoryResolution::Scene,
            .Plane = TemporalHistoryPlane::ReservoirRadiance,
        };
        constexpr TemporalHistoryKey kReSTIRGIReservoirStateHistoryKey{
            .Effect = TemporalHistoryEffect::ReSTIRGI,
            .View = 0,
            .Resolution = TemporalHistoryResolution::Scene,
            .Plane = TemporalHistoryPlane::ReservoirState,
        };
        constexpr TemporalHistoryKey kReSTIRGISurfaceHistoryKey{
            .Effect = TemporalHistoryEffect::ReSTIRGI,
            .View = 0,
            .Resolution = TemporalHistoryResolution::Scene,
            .Plane = TemporalHistoryPlane::SurfaceGeometry,
        };
        constexpr TemporalHistoryKey kReSTIRGIMomentsHistoryKey{
            .Effect = TemporalHistoryEffect::ReSTIRGI,
            .View = 0,
            .Resolution = TemporalHistoryResolution::Scene,
            .Plane = TemporalHistoryPlane::MomentsFirst,
        };
        // ReSTIR PT's path records (#1348): an external lineage. The records
        // live in the pass's ping-pong buffers; the registry decides whether
        // they still describe the frame the pass is about to render.
        constexpr TemporalHistoryKey kReSTIRPTLineageKey{
            .Effect = TemporalHistoryEffect::ReSTIRPT,
            .View = 0,
            .Resolution = TemporalHistoryResolution::Scene,
            .Plane = TemporalHistoryPlane::ReservoirState,
        };
        // The froxel fog's scatter volume (#1348): an external lineage too. The
        // volume lives in VolumetricFogPass and is reprojected through last
        // frame's view-projection, so a camera cut must reach it.
        constexpr TemporalHistoryKey kVolumetricFogLineageKey{
            .Effect = TemporalHistoryEffect::VolumetricFog,
            .View = 0,
            .Resolution = TemporalHistoryResolution::Scene,
            .Plane = TemporalHistoryPlane::Signal,
        };

        // The path tracer's accumulation: everything a reprojecting history
        // depends on EXCEPT the jitter (its rays come from the unjittered
        // projection, so a TAA / FSR2 toggle must not throw the sum away),
        // PLUS the scene's content: it cannot reproject a moved object, so a
        // dirty GPU Scene record restarts it where TAA, SSR and SSGI carry on.
        constexpr TemporalHistoryDependency kPathTracerHistoryDependencies =
            TemporalHistoryDependency::ViewTransform |
            TemporalHistoryDependency::Projection |
            TemporalHistoryDependency::Viewport |
            TemporalHistoryDependency::RenderScale |
            TemporalHistoryDependency::Scene |
            TemporalHistoryDependency::SceneContent |
            TemporalHistoryDependency::Backend |
            TemporalHistoryDependency::FeatureState;
        // ReSTIR DI (#1140). SSGI's set MINUS the jitter, and the omission is the
        // point: this tier is handed the UNJITTERED projection (like the path
        // tracer, and for the same reason — its reservoirs are reprojected
        // through the velocity buffer and gated per pixel by the #976 validity
        // layer, not resolved against a jittered sample grid). Declaring a jitter
        // dependency while rendering unjittered invalidates the whole history on
        // every frame TAA moves the jitter, which is every frame: measured as
        // historyPlanesAvailable 0 of 5, with temporal reuse silently never
        // running and the tier merely noisier rather than broken.
        //
        // SceneContent is NOT declared either, unlike the path tracer's: a
        // reprojecting history survives a moved object by design, and the #976
        // layer rejects the pixels it must.
        constexpr TemporalHistoryDependency kReSTIRDIHistoryDependencies =
            TemporalHistoryDependency::ViewTransform |
            TemporalHistoryDependency::Projection |
            TemporalHistoryDependency::Viewport |
            TemporalHistoryDependency::RenderScale |
            TemporalHistoryDependency::Scene |
            TemporalHistoryDependency::Backend |
            TemporalHistoryDependency::FeatureState;
        // ReSTIR GI (#1169). The same set as DI's and for the same two
        // omissions: no Jitter, because this tier is handed the unjittered
        // projection and declaring a jitter dependency while rendering unjittered
        // invalidates the whole history on every frame TAA moves it, which is
        // every frame; and no SceneContent, because a reprojecting history
        // survives a moved object by design and the #976 layer rejects the pixels
        // it must.
        constexpr TemporalHistoryDependency kReSTIRGIHistoryDependencies = kReSTIRDIHistoryDependencies;
        constexpr TemporalHistoryDependency kSSGIHistoryDependencies =
            TemporalHistoryDependency::ViewTransform |
            TemporalHistoryDependency::Projection |
            TemporalHistoryDependency::Viewport |
            TemporalHistoryDependency::RenderScale |
            TemporalHistoryDependency::Scene |
            TemporalHistoryDependency::Backend |
            TemporalHistoryDependency::FeatureState |
            TemporalHistoryDependency::Jitter;

        // Halton low-discrepancy sequence used for TAA sub-pixel jitter. Index is
        // 1-based (index 0 is undefined for Halton); the sequence repeats every
        // kHaltonSequenceLength samples which is long enough to de-correlate the
        // jitter pattern from any typical framerate / scene loop.
        constexpr u32 kHaltonSequenceLength = 8;

        f32 HaltonSample(u32 index, u32 base)
        {
            f32 f = 1.0f;
            f32 r = 0.0f;
            while (index > 0)
            {
                f /= static_cast<f32>(base);
                r += f * static_cast<f32>(index % base);
                index /= base;
            }
            return r;
        }

        // The ONE mockable per-frame dt idiom (issue #974) shared by every
        // renderer-side accumulator (auto-exposure adaptation, fog noise, wind
        // field, wake decay, cloud advection): sample Time::GetTime() — the
        // mock when Time::SetMockTime is active, else the wall clock — clamp
        // against the stored previous sample so a breakpoint / clock jump
        // cannot hand an accumulator a giant dt, and store the new sample.
        // Under a stepped mock clock every caller integrates identically run
        // to run; unmocked, GetTime() IS the wall clock, so live behavior
        // matches the steady_clock code this replaced. `prevSeconds` lives in
        // RendererData (reset by Renderer3DLifecycle on Init/Shutdown) so a
        // renderer re-init in one process cannot leak a stale sample across
        // sessions. FSR2's dt deliberately does NOT use this: its temporal
        // locks decay on real elapsed time by contract (see its block).
        f32 SampleMockableDt(f32& prevSeconds, f32 clampSeconds)
        {
            const f32 now = Time::GetTime();
            const f32 dt = std::clamp(now - prevSeconds, 0.0f, clampSeconds);
            prevSeconds = now;
            return dt;
        }

        // A registry history's texture and whether it holds a usable previous
        // frame, for the code outside PopulateBlackboard that hands a history to
        // a pass by handle rather than through the blackboard.
        struct RegistryHistoryView
        {
            RHI::ResourceHandle Texture{};
            bool Valid = false;
        };
        [[nodiscard]] RegistryHistoryView LookUpHistory(const RenderGraph* graph, const TemporalHistoryKey& key)
        {
            if (!graph)
                return {};
            const TemporalHistoryRegistry& registry = graph->GetTemporalHistoryRegistry();
            const TemporalHistoryToken token = registry.Find(key);
            const Ref<Texture2D> texture = registry.GetTexture(token);
            if (!texture)
                return {};
            return { .Texture = texture->GetRHIHandle(), .Valid = registry.IsValid(token) };
        }

        // Whether precipitation draws its screen-space effects this frame. One
        // predicate for the pass enable and the PrecipitationColor declaration,
        // which disagreed with the old fingerprint by omission (issue #1333).
        // A template because Renderer3DData is private to Renderer3D.
        template<typename TData>
        [[nodiscard]] bool PrecipitationScreenEffectsEnabled(const TData& data)
        {
            return data.Scene.Precipitation.Enabled &&
                   (data.Scene.Precipitation.ScreenStreaksEnabled || data.Scene.Precipitation.LensImpactsEnabled);
        }
    } // namespace

    void Renderer3D::RenderPipeline::Setup(Renderer3DData& data,
                                           ShaderLibrary& shaderLibrary,
                                           const FramebufferSpecification& shadowPassSpec,
                                           const FramebufferSpecification& scenePassSpec,
                                           const FramebufferSpecification& finalPassSpec)
    {
        if (data.RGraph)
        {
            data.RGraph->ResetTopology();
            data.RGraph->InvalidateTemporalHistories(TemporalHistoryInvalidationCause::Manual);
        }

        Reset();
        CreateFramePasses(data, shaderLibrary, shadowPassSpec, scenePassSpec, finalPassSpec);
        CreatePostProcessPasses(finalPassSpec);
    }

    void Renderer3D::RenderPipeline::PrepareFrame(Renderer3DData& data, ShaderLibrary& shaderLibrary)
    {
        OLO_PROFILE_FUNCTION();

        // Any shadow array a groom asked to grow (#1533), before this frame
        // reads a single shadow handle below.
        data.Shadow->ApplyPendingOpaqueLayers();

        // Open the profiler bracket before any per-frame work so the wall
        // bracket covers the whole render section, including the fence wait
        // inside FrameResourceManager::BeginFrame below. The wait itself is
        // measured and handed to AddGPUWaitTime, and EndFrame subtracts it so
        // the CPUTime metric reflects actual CPU work.
        auto& profiler = RendererProfiler::GetInstance();
        profiler.BeginFrame();

        // Arm sphere-proxy AO occluder collection for the frame (issue #710).
        // HERE, not in ConfigurePassesForFrame: this runs at BeginScene, and the
        // bounds are gathered during the scene traversal that follows.
        //
        // Gated on the same three conditions the pass's own enable gate uses, and
        // NOT on SphereProxyAOEnabled alone, because arming this is not free:
        // Renderer3D::IsDDGICollectingCasters then answers yes, and Scene.cpp
        // builds a full DDGIMeshCaster — transform, material, albedo handle,
        // transformed AABB — for every static opaque submesh in the scene. Paying
        // that to fill a list the GTAO gate will discard is the kind of cost that
        // shows up as "the renderer got slower when I ticked a box that did
        // nothing". All three inputs are known at BeginScene.
        data.Frame.AOProxyCollecting = data.PostProcess.SphereProxyAOEnabled &&
                                       data.PostProcess.GTAOEnabled &&
                                       data.ActiveGraphAOTechnique == AOTechnique::GTAO;
        data.Frame.AOProxyBounds.Reset();

        // Process any pending GPU resource creation commands from async loaders.
        GPUResourceQueue::ProcessAll();

        // Poll shaders that are still being linked asynchronously by the driver
        // (GL_ARB_parallel_shader_compile). Finalize any that are done.
        if (shaderLibrary.HasPendingShaders())
        {
            const u32 completed = shaderLibrary.PollPendingShaders();
            if (completed > 0)
            {
                OLO_CORE_TRACE("{} shader(s) finished async linking ({} still pending)",
                               completed, shaderLibrary.GetPendingCount());
            }
        }

        // Begin new frame for double-buffered resources. May block on the
        // frame fence when the GPU is behind — that wait IS the gpuWait metric.
        //
        // Once per PHYSICAL frame (ADR 0026): the allocators and the deferred
        // deletions it cycles belong to the frame the backend executes, and a
        // later view of the same frame keeps allocating from the same set. A
        // cycle per view would have the third view of a frame wait on the
        // fence of the first, which a backend that submits at the end of the
        // frame has not issued yet.
        const bool primaryView = Renderer3D::IsPrimaryViewFrame();
        const bool firstViewOfFrame = data.PhysicalFrame.InPrimaryView;
        if (firstViewOfFrame)
        {
            // Its own CPU-ring zone (#2088): on OpenGL this wait was most of
            // Renderer3D::BeginScene when the GPU fell behind, and read as
            // unexplained scene self time.
            OLO_PERF_SCOPE_AUTO("FrameResources::BeginFrame");
            FrameResourceManager::Get().BeginFrame();
            data.PhysicalFrame.FrameResourcesBegun = true;
        }

        // Virtualized geometry (#629): reset this frame's instance submissions.
        VirtualMeshRegistry::Get().BeginFrame();
        profiler.AddGPUWaitTime(firstViewOfFrame ? FrameResourceManager::Get().GetLastBeginFrameWaitMs() : 0.0);

        // Advance the always-on GPU frame/pass timers: resolve a completed
        // earlier frame's timestamps (non-blocking) and stamp this frame's
        // begin. Feed the resolved whole-frame GPU time to the profiler — it
        // lags 1-3 frames, which is fine for steady-state metrics.
        //
        // The VALIDITY travels with it (#1337). A frame whose timestamps were
        // dropped, refused or read back out of order has no GPU time, and
        // publishing 0.0 for it made the profiler, the MCP snapshot and the
        // bottleneck analysis all report a frame with no GPU work — which reads
        // as the fastest frame of the session rather than as a missing one.
        auto& gpuTimers = GPUPassTimerPool::GetInstance();
        gpuTimers.BeginFrame();
        profiler.SetFrameGpuSample(gpuTimers.GetLastFrameGpuSample(), gpuTimers.GetLastResolvedFrameNumber());

        if (!FrameCorePasses.Scene)
        {
            OLO_CORE_ERROR("Renderer3D::BeginScene: ScenePass is null!");
            return;
        }

        // Reset frame data buffer for new frame.
        FrameDataBufferManager::Get().Reset();

        // On a reset the next GPU Scene commit seeds previous poses from
        // current ones. Reset the camera separately once its projection exists.
        // The scene's own flag, not the view's (ADR 0025): object poses are
        // measured once per physical frame whatever camera looks at them, so a
        // view reset must not drop them and a scene reset must.
        if (primaryView && data.Scene.PoseHistoryResetPending)
        {
            data.SceneGPU.ForgetMotionHistory();
            ++data.PhysicalFrame.PoseHistoryResetGeneration;
            data.Scene.PoseHistoryResetPending = false;
        }

        // The water-surface-depth and planar-reflection texture publications are
        // strictly per-frame: the owning pass re-publishes when it executes.
        // Clear them HERE rather than trusting the passes' own Execute-entry
        // clears — when the render graph culls the publisher entirely (any
        // no-water frame), Execute never runs, and a consumer that binds
        // unconditionally (ToneMap's underwater-fog water-depth slot) would
        // bind a texture name whose owning framebuffer died in an earlier graph
        // resize/rebuild — the #505 stale-texture GL_INVALID_OPERATION.
        data.Frame.WaterSurfaceDepthTextureID = {};
        data.Frame.PlanarReflectionTextureID = {};

        // GPU frustum-cull pool reset — slot cursor recycles from 0 each
        // frame. Buffers stay allocated (lifetime = engine, not frame) so
        // steady-state scatter scenes don't re-allocate on every frame.

        // Camera-relative render origin (issue #429). Computed up-front — before
        // the Hi-Z occlusion cull below — because that cull reprojects instance
        // bounds that GPUFrustumCuller::Cull shifts render-relative by this same
        // origin, so its prev-VP must be made relative to it too. data.View.ViewPos /
        // data.CameraRelativeEnabled are populated before PrepareFrame runs.
        //
        // One origin per physical frame, the primary view's (ADR 0026). The GPU
        // Scene records and the acceleration structures are encoded against
        // the origin of the frame that extracted them, and every view of the
        // frame reads those records, so every view renders about that origin.
        if (primaryView)
            data.PhysicalFrame.RenderOrigin =
                data.CameraRelativeEnabled ? ComputeRenderOrigin(data.View.ViewPos) : glm::vec3(0.0f);
        data.View.RenderOrigin = data.PhysicalFrame.RenderOrigin;

        // The GPU readback-stats channel (issue #721): retire whatever the ring
        // has finished, then zero the live block for this frame.
        //
        // HERE, IN PrepareFrame (i.e. BeginScene) — NOT in UploadExecutionState
        // where the sibling ShaderDebugDraw::BeginFrame lives. This call and
        // EndFrame() in EndScene have to bracket every dispatch that can publish
        // a counter, and the GPU instance cull dispatches at SUBMISSION time,
        // between BeginScene and EndScene — see GPUFrustumCuller::BeginFrame
        // immediately below, which is why the two sit together. Clearing in
        // UploadExecutionState instead wipes the cull's counters after it has
        // already run, and the channel then reports a permanent zero for its
        // first adopter while every test that drives the calls by hand still
        // passes.
        GPUReadbackStats::SetEnabled(data.Settings.GPUReadbackStatsEnabled);
        GPUReadbackStats::BeginFrame();

        if (data.GPUFrustumCuller)
        {
            data.GPUFrustumCuller->BeginFrame();

            // Hand the GPU instance cull this frame's Hi-Z occlusion inputs
            // (#431). The retained occlusion pyramid still holds LAST frame's
            // depth at this point (it is regenerated at the tail of EndScene),
            // so bounds are reprojected with `PrevViewProjectionMatrix` — which
            // is likewise still last frame's VP until EndScene rotates it. The
            // OcclusionHZBValid guard skips frame 0, where no depth exists yet.
            if (data.HZBOcclusionCullingEnabled && data.View.OcclusionHZBValid && data.OcclusionHZB.IsValid())
            {
                GPUFrustumCuller::HZBOcclusionInputs occ;
                occ.Enabled = true;
                occ.HZBTexture = data.OcclusionHZB.GetHZBTexture();
                occ.MipCount = data.OcclusionHZB.GetMipCount();
                // The instance transforms fed to the cull are shifted render-
                // relative (GPUFrustumCuller::Cull), so reproject with the prev-VP
                // made relative to the same origin, else clip = VP_world *
                // relativeCenter is garbage far from origin (issue #429).
                // Stays GL-convention here; the A8 seam is applied where this
                // becomes GPU-visible (GPUFrustumCuller's cullParams upload and
                // VirtualGeometryPass's), so it cannot be double-applied by a
                // second producer.
                // CullPrevViewProjectionMatrix, not PrevViewProjectionMatrix
                // (issue #726): this matrix must describe the depth the bound
                // pyramid actually holds. While the culling camera is frozen the
                // pyramid stops being regenerated, so its VP is pinned with it;
                // PrevViewProjectionMatrix keeps tracking the observer because
                // TAA / motion-blur velocity depends on it doing exactly that.
                occ.PrevViewProjection = MakeViewProjectionRelative(data.View.CullPrevViewProjectionMatrix, data.View.RenderOrigin);
                occ.HZBSize = glm::vec2(static_cast<f32>(data.OcclusionHZB.GetHZBWidth()),
                                        static_cast<f32>(data.OcclusionHZB.GetHZBHeight()));
                // FRAME uv -> pyramid through the corner of the depth the pyramid
                // was BUILT from (#1537), which a scale change since then
                // (SetRenderScale, an upscale preset holding the scale this
                // frame) does not move (#1822).
                occ.HZBUVFactor = data.OcclusionHZB.GetGeneratedUVFactor();
                occ.DepthBias = data.HZBOcclusionDepthBias;
                data.GPUFrustumCuller->SetOcclusion(occ);
                // A prologue read of the retained pyramid (#1331): the phase-1
                // cull dispatches at submission, before any pass.
                RGOutOfBand::Note(RGOutOfBandBoundaries::OcclusionHZB, RGOutOfBandAccess::ReadPreviousFrame);
            }
        }

        // Get main-thread allocator for this frame (already reset by BeginFrame).
        CommandAllocator* frameAllocator = FrameResourceManager::Get().GetMainAllocator();
        const auto setRenderStreamAllocator = [frameAllocator](CommandBufferRenderPass* node)
        {
            if (node)
                node->SetCommandAllocator(frameAllocator);
        };
        ForEachRenderStreamNode(setRenderStreamAllocator);

        // The engine-wide stochastic frame counter (issue #706). Every pass that
        // draws from the shared blue-noise sampler advances its sequence by this,
        // so they all step in lockstep and none has to invent a counter.
        //
        // Advanced UNCONDITIONALLY, unlike TAAJitterFrameIndex below (zeroed when
        // TAA is off) or CloudFrameIndex (only when clouds are on). This is the
        // engine's clock, so it must not depend on which passes happen to be
        // enabled; whether a given pass SAMPLES with it is that pass's decision,
        // taken at its UBO fill (see `stochasticFrameIndex` further down, which
        // deliberately freezes it for passes that have nothing accumulating them).
        //
        // Wrapped to a power of two so it stays exactly representable as the f32
        // the params UBOs carry it in (2^24 is the last integer f32 can count to
        // one at a time; 2^20 leaves headroom and is ~4.8 hours at 60 Hz).
        //
        // The world's clock: one step per physical frame, taken by its primary
        // view, so every view of a frame samples the same index (ADR 0026).
        if (primaryView)
        {
            data.Clock.StochasticFrameIndex = (data.Clock.StochasticFrameIndex + 1u) & 0xFFFFFu;
            ++data.PhysicalFrame.Counters.StochasticIndexSteps;
        }

        // FSR2 (#684): decide ONCE, here, whether the temporal upscaler runs this
        // frame — see Renderer3D.h's TemporalUpscaleActive for why nothing
        // downstream may re-derive it. The rule itself lives in
        // TemporalUpscalePolicy so it can be tested without a GPU; this is only
        // where its inputs are gathered and where the user is told what happened.
        TemporalUpscalePolicy::ActivationInputs activation;
        activation.Mode = data.PostProcess.Upscale;
        activation.Technique = data.PostProcess.Technique;
        activation.BackendAvailable = PostProcessPasses.FSR2 && PostProcessPasses.FSR2->IsUpscalerAvailable();
        // The scene band's REAL sample count. On Deferred, MSAA lives in the
        // G-buffer (PrepareDeferredResources below sizes it from this same
        // setting), while the Scene colour framebuffer is created single-sample
        // on every path — so reading its spec alone made the MSAA guard
        // unreachable, and FSR2 ran over a resolved G-buffer.
        const u32 sceneFramebufferSamples = FrameCorePasses.Scene
                                                ? FrameCorePasses.Scene->GetFramebufferSpecification().Samples
                                                : 1u;
        activation.SceneSampleCount = data.Settings.Path == RenderingPath::Deferred
                                          ? std::max(sceneFramebufferSamples, data.Settings.Deferred.MSAASampleCount)
                                          : sceneFramebufferSamples;
        activation.Api = RendererAPI::GetAPI() == RendererAPI::API::Vulkan
                             ? RendererSupport::Backend::Vulkan
                             : RendererSupport::Backend::OpenGL;
        data.View.TemporalUpscaleActive = TemporalUpscalePolicy::ShouldRunTemporalUpscale(activation);
        // The same decision, classified for whoever has to REPORT it (the MCP
        // renderer-settings readback): requested and resolved are different
        // facts, and the reason is latched here rather than re-derived there.
        data.View.UpscaleResolution.Result = TemporalUpscalePolicy::Resolve(activation);
        data.View.UpscaleResolution.UpscalerStatus = PostProcessPasses.FSR2 ? PostProcessPasses.FSR2->GetUpscalerStatus()
                                                                            : TemporalUpscalerStatus::NotConfigured;
        data.View.UpscaleResolution.SceneSampleCount = activation.SceneSampleCount;
        data.View.UpscaleResolution.Mode = activation.Mode;
        data.View.UpscaleResolution.Technique = activation.Technique;
        data.View.UpscaleResolution.Path = data.Settings.Path;
        data.View.UpscaleResolution.DeferredMSAASampleCount = data.Settings.Deferred.MSAASampleCount;
        data.View.UpscaleResolution.Latched = true;

        // Say WHY when the user asked for FSR2 and did not get it. Silence here is
        // the worst outcome: the frame still renders, at the render scale they
        // asked for, just reconstructed by the other algorithm — there is nothing
        // to notice. Latched on the REASON rather than on a plain bool, so a
        // different obstruction (MSAA switched on after a driver refusal) still
        // reports, while a steady state does not spam the log every frame.
        if (const bool temporalRequested = activation.Mode != UpscaleMode::Off &&
                                           activation.Technique == UpscalerTechnique::Temporal;
            temporalRequested && !data.View.TemporalUpscaleActive)
        {
            const bool msaaSceneBand = TemporalUpscalePolicy::IsMSAAResolved(activation.SceneSampleCount);
            const TemporalUpscalerStatus status = data.View.UpscaleResolution.UpscalerStatus;

            // -1 == "nothing reported yet"; the MSAA case is folded in as a
            // distinct code because it is not a backend status at all.
            constexpr i32 kMsaaReason = -2;
            const i32 reason = msaaSceneBand ? kMsaaReason : static_cast<i32>(status);
            if (reason != data.Reported.UpscaleFallbackReason)
            {
                if (msaaSceneBand)
                    OLO_CORE_WARN("FSR2 requested but the scene band is MSAA-resolved ({} samples) — MSAA is not "
                                  "supported with temporal upscaling; falling back to the FSR1 spatial upscaler",
                                  activation.SceneSampleCount);
                else
                    OLO_CORE_INFO("FSR2 requested but temporal upscaling is {} — falling back to the FSR1 spatial upscaler",
                                  ToString(status));
                data.Reported.UpscaleFallbackReason = reason;
            }
        }

        // Engine TAA, wanted by the user OR by the scene (#1429). Latched ONCE,
        // here, before the jitter below reads it, for the TemporalUpscaleActive
        // reason: every later site reads data.Frame.EngineTAAWanted, so the jitter, the
        // resolved velocity, the TAA pass and the groom's composition decision
        // cannot disagree about whether a resolve runs. The scene's request is
        // consumed, so a frame whose scene did not re-publish it gets exactly the
        // user's setting.
        //
        // A request is only granted when the TAA pass can RUN. Granting one to a
        // pass whose shader is still compiling (or failed to) would jitter the
        // whole frame with nothing to average it, while the groom — which checks
        // the same readiness — falls back anyway. The user's own tick is left
        // exactly as it always behaved.
        data.Frame.SceneTemporalResolveGrooms = data.Frame.PendingSceneTemporalResolveGrooms;
        data.Frame.PendingSceneTemporalResolveGrooms = 0;
        const bool taaPassReady = PostProcessPasses.TAA && PostProcessPasses.TAA->IsReadyForExecution();
        data.Frame.EngineTAAWanted = TemporalUpscalePolicy::WantsEngineTAA(
            data.PostProcess.TAAEnabled, data.Frame.SceneTemporalResolveGrooms > 0u && taaPassReady,
            data.Settings.HonourSceneTemporalResolveRequests);
        {
            // Say so when TAA runs that the user did not tick: it changes the
            // whole image (jitter, history), and a checkbox reading "off" over a
            // frame that is plainly being resolved is its own silent surprise.
            // Latched on the answer, not logged per frame. Keyed on the pass
            // actually RUNNING: while FSR2 owns the frame it is the resolve and
            // engine TAA is off, so "TAA is running" would be false — and the
            // latch then reports again when FSR2 stops and engine TAA takes over.
            const bool onSceneBehalf =
                TemporalUpscalePolicy::ShouldRunEngineTAA(data.Frame.EngineTAAWanted, data.View.TemporalUpscaleActive) &&
                !data.PostProcess.TAAEnabled;
            if (onSceneBehalf != m_ReportedSceneTemporalResolve)
            {
                m_ReportedSceneTemporalResolve = onSceneBehalf;
                if (onSceneBehalf)
                    OLO_CORE_INFO("TAA is running on the scene's request: {} groom(s) use stochastic composition, "
                                  "which needs a temporal resolve to draw sub-pixel hair (TAAEnabled itself is off)",
                                  data.Frame.SceneTemporalResolveGrooms);
            }
        }

        // TAA projection jitter. We bake a sub-pixel Halton offset into the
        // projection matrix so the same pixel samples a slightly different
        // geometric position each frame; the TAA accumulator then averages
        // across frames for sub-pixel anti-aliasing. The jitter is applied
        // uniformly to ProjectionMatrix and therefore ViewProjectionMatrix,
        // so every downstream pass (G-Buffer, lighting, decals, water,
        // SSAO/GTAO, post-process) observes the same jittered camera. Both
        // the current and previous ViewProjection carry their respective
        // jitters so depth-based reprojection in TAA remains self-consistent
        // without requiring an explicit unjitter uniform.
        const u8 jitterMode = data.View.TemporalUpscaleActive ? 2u : (data.Frame.EngineTAAWanted ? 1u : 0u);
        if (m_HasJitterMode && jitterMode != m_PreviousJitterMode && data.RGraph)
            data.RGraph->InvalidateTemporalHistories(TemporalHistoryInvalidationCause::JitterReset);
        m_HasJitterMode = true;
        m_PreviousJitterMode = jitterMode;

        // THIS frame's jitter offset, set below where a jitter is applied. The
        // previous frame's is rotated with PrevViewProjectionMatrix, at the end
        // of the frame that used it (Renderer3D::ExecuteFrame), so the two
        // always describe the same frame (#1552).
        data.View.CurrJitterUV = glm::vec2(0.0f);
        data.View.TemporalUpscaleJitterPixels = glm::vec2(0.0f);
        const glm::mat4 unjitteredProjection = data.View.ProjectionMatrix;

        // Jitter is needed by EITHER temporal accumulator, and the two disagree on
        // the sequence: engine TAA walks a fixed 8-sample Halton(2,3), while FSR2 derives
        // both the phase count and the offsets from the render/display ratio
        // (a 67% scale needs ~2.2x more phases than a 100% one to cover the
        // display grid). Feeding FSR2 that 8-sample cycle would under-sample exactly the
        // reconstruction it exists to perform, so the branch below picks the
        // upscaler's sequence whenever it owns the frame.
        if (data.View.TemporalUpscaleActive && FrameCorePasses.Scene)
        {
            const auto& spec = FrameCorePasses.Scene->GetFramebufferSpecification();
            const u32 displayW = data.RGraph ? data.RGraph->GetPhysicalWidth() : spec.Width;
            if (spec.Width > 0u && spec.Height > 0u && displayW > 0u)
            {
                const i32 phaseCount = PostProcessPasses.FSR2->GetJitterPhaseCount(spec.Width, displayW);
                const glm::vec2 jitterPixels =
                    PostProcessPasses.FSR2->GetJitterOffset(static_cast<i32>(data.ViewClock.TemporalUpscalePhaseIndex), phaseCount);

                // FSR2 hands back an offset in RENDER-resolution pixels, already
                // centred on [-0.5, 0.5]. The scene renders into a viewport of
                // exactly spec.Width x spec.Height, so one rendered pixel spans
                // 2 / spec.Width in NDC — NOT 2 / displayWidth, which is the
                // mistake that makes the jitter shrink as the render scale drops
                // and quietly turns FSR2 back into a blurry bilinear upscale.
                const glm::vec2 jitterNdc =
                    TemporalUpscalePolicy::JitterPixelsToNDC(jitterPixels, spec.Width, spec.Height);
                const f32 jitterNdcX = jitterNdc.x;
                const f32 jitterNdcY = jitterNdc.y;

                if (const bool isOrthographic = glm::abs(data.View.ProjectionMatrix[3][3] - 1.0f) < 1e-5f; isOrthographic)
                {
                    data.View.ProjectionMatrix[3][0] += jitterNdcX;
                    data.View.ProjectionMatrix[3][1] += jitterNdcY;
                }
                else
                {
                    data.View.ProjectionMatrix[2][0] += jitterNdcX;
                    data.View.ProjectionMatrix[2][1] += jitterNdcY;
                }
                data.View.ViewProjectionMatrix = data.View.ProjectionMatrix * data.View.ViewMatrix;

                data.View.CurrJitterUV = TemporalUpscalePolicy::ProjectionJitterVelocityOffset(
                    RHI::AdjustProjectionForBackend(unjitteredProjection), RHI::AdjustProjectionForBackend(data.View.ProjectionMatrix));
                // NOT jitterPixels — see UpscalerJitterFromProjectionJitter. The
                // projection was given +jitter, so the image carries -jitter, and
                // that is what FSR2 has to be told or it never converges.
                data.View.TemporalUpscaleJitterPixels =
                    TemporalUpscalePolicy::UpscalerJitterFromProjectionJitter(jitterPixels);
                data.ViewClock.TemporalUpscalePhaseIndex =
                    (data.ViewClock.TemporalUpscalePhaseIndex + 1u) % static_cast<u32>(std::max(1, phaseCount));
            }
            // The engine TAA index is parked while FSR2 owns the jitter, so a
            // switch back to TAA restarts its sequence from a known phase rather
            // than from wherever it happened to stop.
            data.ViewClock.TAAJitterFrameIndex = 0;
        }
        else if (data.Frame.EngineTAAWanted && FrameCorePasses.Scene)
        {
            data.ViewClock.TemporalUpscalePhaseIndex = 0;
            const auto& spec = FrameCorePasses.Scene->GetFramebufferSpecification();
            if (spec.Width > 0 && spec.Height > 0)
            {
                // 1-based Halton index; Halton(0) is undefined. Loop modulo
                // kHaltonSequenceLength keeps the pattern short and stable.
                const u32 idx = (data.ViewClock.TAAJitterFrameIndex % kHaltonSequenceLength) + 1;
                // Halton samples land in [0, 1]; remap to [-0.5, 0.5] so the
                // jitter is centred around the unperturbed pixel.
                // TAAJitterRotation is the run seed's toroidal shift (#1348),
                // zero for seeds 0..7; fract(h + 0) == h for these samples.
                const f32 jx = glm::fract(HaltonSample(idx, 2) + data.Clock.TAAJitterRotation.x) - 0.5f;
                const f32 jy = glm::fract(HaltonSample(idx, 3) + data.Clock.TAAJitterRotation.y) - 0.5f;

                // Convert pixel offset to NDC — 2 NDC units span the screen,
                // so one pixel in NDC = 2 / resolution.
                const f32 jitterNdcX = jx * (2.0f / static_cast<f32>(spec.Width));
                const f32 jitterNdcY = jy * (2.0f / static_cast<f32>(spec.Height));

                // For perspective projections (P[3][3] == 0, P[2][3] == -1),
                // inject jitter via the z-column of the projection matrix.
                // After the perspective divide this becomes a constant NDC
                // offset (x_ndc = P[2][0] * z / w_clip = P[2][0] * z / -z = -P[2][0])
                // which is exactly the sub-pixel shift we want.
                //
                // For orthographic projections (P[3][3] == 1, P[2][3] == 0),
                // writing to P[2][0/1] produces a *depth-dependent* shear:
                // x_ndc = P[0][0]*x + P[2][0]*z + P[3][0]. Instead, add the
                // jitter to the translation row so every fragment gets the
                // same sub-pixel shift independent of depth.
                if (const bool isOrthographic = glm::abs(data.View.ProjectionMatrix[3][3] - 1.0f) < 1e-5f; isOrthographic)
                {
                    data.View.ProjectionMatrix[3][0] += jitterNdcX;
                    data.View.ProjectionMatrix[3][1] += jitterNdcY;
                }
                else
                {
                    data.View.ProjectionMatrix[2][0] += jitterNdcX;
                    data.View.ProjectionMatrix[2][1] += jitterNdcY;
                }
                data.View.ViewProjectionMatrix = data.View.ProjectionMatrix * data.View.ViewMatrix;

                // The offset this jitter puts on every vertex, in velocity
                // units and the uploaded convention: what every velocity
                // writer subtracts (#1552).
                data.View.CurrJitterUV = TemporalUpscalePolicy::ProjectionJitterVelocityOffset(
                    RHI::AdjustProjectionForBackend(unjitteredProjection), RHI::AdjustProjectionForBackend(data.View.ProjectionMatrix));

                data.ViewClock.TAAJitterFrameIndex = (data.ViewClock.TAAJitterFrameIndex + 1) % kHaltonSequenceLength;
            }
        }
        else
        {
            data.ViewClock.TAAJitterFrameIndex = 0;
            data.ViewClock.TemporalUpscalePhaseIndex = 0;
        }

        // Re-mirror the culling camera's projection AFTER the jitter (issue
        // #726). BeginScene mirrored the unjittered matrices, but the jitter is
        // baked into ProjectionMatrix HERE, and before #726 the frustum cull ran
        // against the jittered VP. Re-mirroring keeps the unfrozen path
        // byte-identical to the pre-#726 behaviour instead of quietly moving
        // every cull plane by half a pixel -- a difference far too small to see
        // and exactly the kind that turns up later as an unexplained golden
        // delta. The view matrix and the camera position are untouched by
        // jitter, so only these two need it.
        if (!data.View.CullingCameraFrozen)
        {
            data.View.CullProjectionMatrix = data.View.ProjectionMatrix;
            data.View.CullViewProjectionMatrix = data.View.ViewProjectionMatrix;
        }

        // Camera-relative rendering (issue #429): data.View.RenderOrigin was snapped
        // to a coarse grid above (hoisted so the Hi-Z occlusion cull could use
        // it). Every world position / matrix is uploaded to the GPU relative to
        // it so the GPU works near 0 far from the world origin. Within the first
        // grid cell the origin is exactly (0,0,0), so all of the arithmetic below
        // is a byte-identical no-op — existing near-origin scenes are unaffected.
        const glm::vec3 renderOrigin = data.View.RenderOrigin;
        const glm::mat4 relativeView = MakeViewRelative(data.View.ViewMatrix, renderOrigin);
        const glm::mat4 relativeViewProjection =
            MakeViewProjectionRelative(data.View.ProjectionMatrix, data.View.ViewMatrix, renderOrigin);
        // The camera half of a frame with no motion history (#1348): last
        // frame IS this frame, jitter included, so camera velocity is zero.
        if (data.View.MotionHistoryResetPending)
        {
            data.View.PrevViewProjectionMatrix = data.View.ViewProjectionMatrix;
            data.View.PrevJitterUV = data.View.CurrJitterUV;
            // Foliage scales, turns and fades its previous position by the
            // previous eye: that is this frame's too.
            data.View.HasPreviousViewPosition = false;
            data.View.MotionHistoryResetPending = false;
        }
        const glm::mat4 relativePrevViewProjection = MakeViewProjectionRelative(data.View.PrevViewProjectionMatrix, renderOrigin);

        // The frame's recording view, set whole (ADR 0025). CommandDispatch keeps
        // the *world* camera matrices — depth sort keys and the planar-reflection
        // mirror derivation read them and must stay in world space; the
        // camera-UBO packing there re-derives the relative matrices from these
        // plus the render origin. The previous view-projection and the two
        // jitters ride with it so the dispatch paths that upload the shared
        // CameraUBO themselves (Terrain / Voxel / Decal) fill
        // `CameraUBO::PrevViewProjection` with the true history instead of
        // aliasing the current VP, which would wipe the matrix every other
        // consumer (TAA velocity reconstruction, motion blur) reads this frame.
        {
            DispatchView recordingView;
            recordingView.ViewMatrix = data.View.ViewMatrix;
            recordingView.ProjectionMatrix = data.View.ProjectionMatrix;
            recordingView.ViewProjectionMatrix = data.View.ViewProjectionMatrix;
            recordingView.PrevViewProjectionMatrix = data.View.PrevViewProjectionMatrix;
            recordingView.JitterUV = glm::vec4(data.View.CurrJitterUV, data.View.PrevJitterUV);
            recordingView.ViewPosition = data.View.ViewPos;
            recordingView.RenderOrigin = renderOrigin;
            CommandDispatch::SetView(recordingView);
        }

        // Depth-reconstruction consumers (decals, motion blur, fog, underwater)
        // invert the *world* view-projection. Because the depth was written by
        // the render-relative geometry (ndc = VP_rel * worldPos_rel) and
        // inverse(VP_world) * ndc == worldPos_ABSOLUTE, they reconstruct an
        // absolute world position for free — the same value the pre-#429 world
        // pipeline produced, so those passes need no per-fragment origin add-back
        // (a world-anchored *pattern* that also reads the relative camera UBO
        // position — e.g. volumetric fog — adds u_RenderOrigin to that position
        // only). See docs/agent-rules/camera-relative-rendering.md.
        data.View.InverseViewProjectionMatrix = glm::inverse(data.View.ViewProjectionMatrix);
        // Frustum culling stays in world space: submitted transforms and mesh
        // bounds are world-space, so cull against the world view-projection.
        data.View.ViewFrustum.Update(data.View.CullViewProjectionMatrix);

        // Render-origin-relative culling camera (issue #726). The GPU culls read
        // instance transforms that GPUFrustumCuller / VirtualMeshRegistry have
        // already shifted by data.View.RenderOrigin, so the culling VP has to be made
        // relative to the SAME origin. Note the origin keeps following the
        // RENDER camera even while the culling camera is frozen: the origin
        // exists for f32 precision in the frame that is actually being drawn,
        // and shifting both sides by it leaves the cull result unchanged.
        data.View.CullViewProjectionRelative = MakeViewProjectionRelative(data.View.CullViewProjectionMatrix, renderOrigin);
        data.View.CullViewPosRelative = MakePositionRelative(data.View.CullViewPos, renderOrigin);
        data.View.CullProjParams = glm::vec2(
            std::abs(data.View.CullProjectionMatrix[1][1]),
            // Near plane recovered from the GL-form perspective projection,
            // n = P[3][2] / (P[2][2] - 1), matching VirtualClusterCull.comp's
            // NearPlane(). Guarded so a degenerate/orthographic projection
            // cannot hand the shader a zero or negative denominator.
            [&data]
            {
                const f32 denom = data.View.CullProjectionMatrix[2][2] - 1.0f;
                const f32 nearPlane = (std::abs(denom) > 1e-6f) ? (data.View.CullProjectionMatrix[3][2] / denom) : data.View.CullNearClip;
                return (std::isfinite(nearPlane) && nearPlane > 0.0f) ? nearPlane : 1e-4f;
            }());

        // Pixel-error mesh-LOD inputs (issue #711). Everything here comes from the
        // CULLING camera's POSITION and projection plus the render-target height —
        // never from the view matrix, because a rotation-sensitive input is exactly
        // what makes LODs pop when the camera sways.
        //
        // CullProjParams.x is cot(fovY/2) for a PERSPECTIVE projection, so its
        // reciprocal is tan(fovY/2).
        //
        // Orthographic has to be detected structurally, not by magnitude: there
        // P[1][1] is 2/orthoHeight, which for a 20-unit height is 0.1 — a perfectly
        // ordinary-looking positive number that a "near zero" guard waves through
        // and then reads as tan(fovY/2) = 10, making every mesh look ~10x smaller
        // and selecting levels far too coarse. The P[3][3] == 1 test is the same
        // one the TAA jitter block above uses, with an epsilon rather than a float
        // equality (cpp-coding-quality.md §2).
        //
        // An orthographic view has no perspective divide, so there is no single
        // "distance" the estimate is a function of; the 90-degree fallback keeps it
        // finite and conservative rather than pretending otherwise.
        {
            const bool cullIsOrthographic = std::abs(data.View.CullProjectionMatrix[3][3] - 1.0f) < 1e-5f;
            const f32 cotHalfFovY = data.View.CullProjParams.x;
            data.View.LODView.ViewPosition = data.View.CullViewPos;
            data.View.LODView.TanHalfFovY = (!cullIsOrthographic && std::isfinite(cotHalfFovY) && cotHalfFovY > 1e-6f)
                                                ? (1.0f / cotHalfFovY)
                                                : 1.0f;
            // Render height, not physical: the scene is rasterised at the DRS-scaled
            // size, so that is where a pixel of error is actually a pixel.
            const u32 renderHeight = data.RGraph ? data.RGraph->GetRenderHeight() : 0u;
            data.View.LODView.ScreenHeight = (renderHeight > 0u) ? renderHeight : 1080u;
            data.View.LODView.PixelErrorThreshold = data.Settings.LODPixelErrorThreshold;
        }

        data.Frame.Stats.Reset();
        data.Frame.CommandCounter = 0;

        // Advance the occlusion culling frame and take the answers that arrived.
        // The frame number advances with culling off too: it is how an object
        // notices that it was not tested for a while (OcclusionState).
        OcclusionCuller::GetInstance().BeginView(OcclusionViewerBounds(data.View.ViewMatrix, data.View.ProjectionMatrix));
        OcclusionStateManager::GetInstance().BeginFrame();
        if (data.OcclusionCullingEnabled)
            OcclusionQueryPool::GetInstance().BeginFrame(OcclusionStateManager::GetInstance().GetCurrentFrame());

        {
            // Camera-relative (issue #429): the view / view-projection are
            // built about the render origin and the camera position is supplied
            // relative to it, so the GPU's world-space lighting math (which is
            // all differences — V = camPos - worldPos, lightPos - worldPos) is
            // unchanged while every coordinate stays near 0.
            // A8 projection seam: `data.*` stays GL-convention for CPU culling
            // and picking; only the UPLOADED copies flip (identity on GL) —
            // the rasterizer flavour, since vertex stages feed these to
            // gl_Position. See RHI/RHIProjectionSeam.h.
            ShaderBindingLayout::CameraUBO cameraData;
            cameraData.ViewProjection = RHI::AdjustProjectionForBackend(relativeViewProjection);
            cameraData.View = relativeView;
            cameraData.Projection = RHI::AdjustProjectionForBackend(data.View.ProjectionMatrix);
            cameraData.Position = MakePositionRelative(data.View.ViewPos, renderOrigin);
            cameraData.Pad0 = 0.0f;
            // Previous-frame view-projection is maintained in
            // `data.View.PrevViewProjectionMatrix`. Forward PBR shaders consume
            // this through the CameraMatrices UBO (binding 0) to emit screen-
            // space velocity into scene FB RT3 — mirroring what the deferred
            // G-Buffer PBR shader does through u_PrevViewProjection. It is made
            // relative to the *current* origin, matching PrevModel which is
            // shifted by the same origin, so velocity is invariant.
            cameraData.PrevViewProjection = RHI::AdjustProjectionForBackend(relativePrevViewProjection);
            // The jitter each of those two carries, for the velocity writers to
            // take out (#1552): static content then writes zero.
            cameraData.JitterUV = glm::vec4(data.View.CurrJitterUV, data.View.PrevJitterUV);
            // The render origin itself, so pattern shaders can rebuild an
            // absolute world position (triplanar tiling, procedural noise, etc.).
            cameraData.RenderOrigin = renderOrigin;
            // The reconstruction flavour (#691): for shaders doing
            // their own z remap / near-far extraction / inverse — identical to
            // Projection on GL, row-flip-only on Vulkan.
            cameraData.ProjectionForReconstruction =
                RHI::AdjustProjectionForShaderReconstruction(data.View.ProjectionMatrix);
            // The forward screen-space AO lane (issue #1452) starts every frame
            // NOT live. This upload runs before CommandDispatch::ResetState, so
            // reading the dispatcher here would publish the PREVIOUS frame's
            // lane: after a Forward -> Deferred switch the forward-lit draws on
            // Deferred would multiply their ambient by whatever the AO slots
            // hold. ScenePass's colour half re-uploads the block once this
            // frame's AO buffer exists.
            cameraData.ScreenSpaceAOParams = glm::vec4(0.0f);
            // The debug lighting tap (issue #1526), on the main view's block.
            // The deferred lighting pass reads it from this upload; the forward
            // colour passes from CommandDispatch's re-upload, which is fed the
            // same value here.
            // Only a tap that replaces the lit colour: ReflectionHitDistance is
            // the SSR pass's, and the lit shaders would only waste work on it.
            const u32 lightingTap = LightingTapReplacesSceneColor(data.PostProcess.LightingDebugTap)
                                        ? std::to_underlying(data.PostProcess.LightingDebugTap)
                                        : 0u;
            cameraData.LightingTap = static_cast<f32>(lightingTap);
            CommandDispatch::SetLightingTap(lightingTap);

            constexpr auto expectedSize = ShaderBindingLayout::CameraUBO::GetSize();
            static_assert(sizeof(ShaderBindingLayout::CameraUBO) == expectedSize, "CameraUBO size mismatch");

            data.SharedSceneUBOs.Camera->SetData(&cameraData, expectedSize);

            // Re-bind to ensure this UBO is active at binding point 0.
            // Other subsystems (e.g. ShadowMap) create their own camera UBOs at the
            // same binding point, which can overwrite the persistent binding.
            data.SharedSceneUBOs.Camera->Bind();
        }

        const auto resetRenderStreamBucket = [](CommandBufferRenderPass* node)
        {
            if (node)
                node->ResetCommandBucket();
        };
        ForEachRenderStreamNode(resetRenderStreamBucket);
        FrameCorePasses.Scene->GetFarFieldHLOD().BeginView(FrameCorePasses.Scene->GetCommandBucket().GetConfig());

        CommandDispatch::ResetState();

        // Set shadow texture IDs AFTER ResetState() so they aren't zeroed out.
        CommandDispatch::SetShadowTextures(
            data.Shadow->GetCSMHandle(),
            data.Shadow->GetAtlasHandle(),
            data.Shadow->GetCSMRawHandle(),
            data.Shadow->GetAtlasRawHandle());

        data.Frame.ParallelSubmissionActive = false;
    }

    void Renderer3D::RenderPipeline::ConfigurePassesForFrame(Renderer3DData& data)
    {
        // The scene's own passes run in the frame's primary view only (ADR
        // 0026): each view's pipeline has one of each, and they write the one
        // deformed-vertex cache and the one acceleration-structure scene.
        {
            const bool advancesScene = Renderer3D::IsPrimaryViewFrame();
            if (FrameCorePasses.SkeletalDeform)
                FrameCorePasses.SkeletalDeform->SetAdvancesScene(advancesScene);
            if (FrameCorePasses.RayTracingScene)
                FrameCorePasses.RayTracingScene->SetAdvancesScene(advancesScene);
        }

        // The production pass layer no longer needs per-frame blackboard
        // handle setter plumbing for canonical scene/post resources.
        // Setup() selects and stores the relevant graph handles on each pass,
        // so Execute() resolves that setup-owned state directly instead of
        // repeating blackboard lookup ladders here.
        {
            // DeferredLightingPass follows the same pattern: setup selects the
            // canonical G-buffer/depth/velocity family and scene target, while
            // this frame hook only pushes dynamic settings like debug channel
            // and per-sample lighting.
        }

        if (FrameCorePasses.Scene && data.Settings.Path == RenderingPath::Deferred)
        {
            FrameCorePasses.Scene->PrepareDeferredResources(data.Settings.Deferred.MSAASampleCount);
        }

        if (SceneCompositePasses.Particle)
        {
            SceneCompositePasses.Particle->SetRenderCallback(std::move(data.Frame.PendingParticleRenderCallback));
        }

        if (RenderStreamPasses.FluidIntermediates)
        {
            // Must happen before the declaration config is captured: the composite's
            // Setup and the FluidRefraction declaration both key off
            // HasPendingDraws() (issue #630).
            RenderStreamPasses.FluidIntermediates->SetFrameDraws(std::move(data.Frame.PendingFluidDraws));
            data.Frame.PendingFluidDraws.Reset();
        }

        // The AO PRODUCERS must be handed the same technique the consumers are
        // gated on (issue #771). SSAORenderPass / GTAORenderPass both bail out of
        // Setup and Execute when `m_Settings.ActiveAOTechnique` is not theirs, so
        // feeding them the REQUESTED technique while the AOBuffer declaration and
        // AOApplyPass key off the GRAPH's technique re-opens the same hole in the
        // mirror direction: graph wired for GTAO, request flipped to SSAO without
        // ApplyRendererSettings(), AOBuffer declared and AOApply enabled, and the
        // registered GTAOPass declining to run. One source of truth for both ends.
        PostProcessSettings aoProducerSettings = data.PostProcess;
        aoProducerSettings.ActiveAOTechnique = data.ActiveGraphAOTechnique;
        // GTAO animates its noise only when a TAA resolve will average it, so it
        // must see the resolve a scene requested too (#1429), not just the box.
        aoProducerSettings.TAAEnabled = data.Frame.EngineTAAWanted;

        if (SceneCompositePasses.SSAO)
        {
            SceneCompositePasses.SSAO->SetSettings(aoProducerSettings);
            SceneCompositePasses.SSAO->SetViewMatrix(data.View.ViewMatrix);
            // SSAOPass resolves its setup-selected depth/normal handles at
            // execution time; only technique settings and UBO contents vary here.

            // Upload projection matrices for SSAO position reconstruction.
            // A8 seam, shader-reconstruction flavour: the shader consumes both
            // against `uv*2-1 / depth*2-1` inputs (and extracts rows 2/3
            // coefficients, which the row flip leaves untouched).
            data.PostProcessGPU.SSAOData.Projection =
                RHI::AdjustProjectionForShaderReconstruction(data.View.ProjectionMatrix);
            data.PostProcessGPU.SSAOData.InverseProjection =
                RHI::AdjustedInverseForShaderReconstruction(data.View.ProjectionMatrix);
            data.PostProcessGPU.SSAOData.DebugView = data.PostProcess.SSAODebugView ? 1 : 0;
        }
        if (SceneCompositePasses.GTAO)
        {
            SceneCompositePasses.GTAO->SetSettings(aoProducerSettings);
            SceneCompositePasses.GTAO->SetProjectionMatrix(data.View.ProjectionMatrix);
            SceneCompositePasses.GTAO->SetViewMatrix(data.View.ViewMatrix);
            // GTAOPass likewise keeps its canonical graph handles in setup-owned
            // state; this hook only updates dynamic technique parameters.

            // When GTAO is active, override the SSAO UBO debug/intensity fields
            // so the PostProcess_SSAOApply shader reads correct values for GTAO,
            // and upload the UBO since SSAORenderPass::Execute() is skipped.
            //
            // Keyed on the GRAPH's technique, like the enable gate below (#771).
            if (data.ActiveGraphAOTechnique == AOTechnique::GTAO && data.PostProcess.GTAOEnabled)
            {
                data.PostProcessGPU.SSAOData.DebugView = data.PostProcess.GTAODebugView ? 1 : 0;
                // GTAO power is baked in compute; intensity=1 for the apply pass
                data.PostProcessGPU.SSAOData.Intensity = 1.0f;
                data.PostProcessGPU.SSAO->SetData(&data.PostProcessGPU.SSAOData, SSAOUBOData::GetSize());
                data.PostProcessGPU.SSAO->Bind();
            }
        }
        // Analytic sphere-proxy AO (issue #710). Configured HERE, in the
        // per-frame hook, and not in the pass's own Setup(): Setup is
        // fingerprint-cached and does not re-run every frame, so a proxy list
        // gathered there would freeze at whatever the first frame saw. The
        // caster lists it reads are alive exactly now — submission has finished
        // and ShadowRenderPass::Execute (which clears them) has not run yet.
        if (SceneCompositePasses.SphereProxyAO)
        {
            auto& proxyPass = *SceneCompositePasses.SphereProxyAO;
            // The GRAPH's technique, like every other AO gate here (#771): the
            // pass reads and writes AOBuffer, which only exists when the
            // technique the graph was BUILT for has a producer registered.
            const bool gtaoActive = data.ActiveGraphAOTechnique == AOTechnique::GTAO && data.PostProcess.GTAOEnabled;
            const bool proxyEnabled = data.PostProcess.SphereProxyAOEnabled && gtaoActive &&
                                      proxyPass.IsReadyForExecution();

            if (data.PostProcess.SphereProxyAOEnabled && !gtaoActive)
            {
                if (static u32 s_TechniqueWarnings = 0; s_TechniqueWarnings++ < 3)
                {
                    OLO_CORE_WARN("SphereProxyAOPass: enabled but the active AO technique is not GTAO; "
                                  "the proxy term needs GTAO's full-resolution R8 AO buffer and is skipped.");
                }
            }

            proxyPass.SetEnabled(proxyEnabled);
            proxyPass.SetSettings(data.PostProcess);
            proxyPass.SetProjectionMatrix(data.View.ProjectionMatrix);
            proxyPass.SetViewMatrix(data.View.ViewMatrix, Renderer3D::GetRenderOrigin());
            proxyPass.SetViewPosition(data.View.ViewPos);

            proxyPass.SetProxySourceBounds(proxyEnabled ? std::span<const BoundingBox>(data.Frame.AOProxyBounds.GetData(), static_cast<sizet>(data.Frame.AOProxyBounds.Num()))
                                                        : std::span<const BoundingBox>{});
            data.Frame.AOProxyCollecting = false;
        }

        // Hybrid ray-traced shadows (issue #1056). Configured HERE for the same
        // reason SphereProxyAO above is: Setup() is fingerprint-cached and does
        // not re-run every frame, so a light list gathered there would freeze
        // at whatever the first frame saw — and a shadow that freezes on a
        // moving light is precisely the artefact this feature exists to avoid.
        //
        // The enable gate is the SETTING and the deferred path, not the
        // capability, so that a machine WITHOUT a ray-tracing device still
        // enables the pass, still declares nothing, and still reaches the
        // warning below rather than silence.
        //
        // Note what this does NOT buy: on such a machine the mask is never
        // declared, so the node is culled and Execute — which owns
        // ShadowTechniqueStats — never runs. The per-reason breakdown in the
        // settings panel is therefore EMPTY there, and the warning below is the
        // only thing that speaks. Counting outside the pass would fix that; it
        // is deliberately not done here because the counters' other job is
        // per-light channel routing, which only Execute can know.
        if (SceneCompositePasses.RayTracedShadow)
        {
            auto& rtShadowPass = *SceneCompositePasses.RayTracedShadow;
            const auto& shadowSettings = Renderer3D::GetShadowMap().GetSettings();
            const bool deferred = data.Settings.Path == RenderingPath::Deferred;
            const bool techniqueRequested = shadowSettings.Enabled &&
                                            shadowSettings.Technique == ShadowTechnique::RayTraced;

            // WHEN LIGHTS ASKED AND THE PASS WILL NOT RUN, SAY WHY — with the
            // values, not a verdict. This gate is upstream of the pass's own
            // counters: a pass that is never enabled is never executed, so
            // ShadowTechniqueStats stays all-zero and "I ticked the box and
            // nothing happened" has no answer anywhere else. Naming the three
            // inputs is what turns that into a five-second diagnosis instead of
            // a bisect. (Learned the hard way bringing this feature up on
            // Courtyard: the technique read back as armed while the master
            // shadow switch was off, and every counter read a truthful,
            // useless zero.)
            //
            // Once per change of verdict, not per frame.
            const sizet requestedLightCount = Renderer3D::GetRayTracedShadowLightRequests().size();
            if (requestedLightCount > 0 && !(deferred && techniqueRequested))
            {
                // Keyed on the VERDICT, not a one-shot bool: a user who fixes one
                // half of the gate and trips the other must get the second message,
                // and a one-shot static would have swallowed it.
                const u32 verdict = (deferred ? 1u : 0u) | (techniqueRequested ? 2u : 0u) |
                                    (shadowSettings.Enabled ? 4u : 0u);
                if (m_ReportedRayTracedShadowGateVerdict != verdict)
                {
                    m_ReportedRayTracedShadowGateVerdict = verdict;
                    OLO_CORE_WARN("RayTracedShadowPass: {} light(s) asked for it, but the pass will not run — "
                                  "ShadowSettings::Enabled={} Technique={} RenderingPath={}",
                                  requestedLightCount, shadowSettings.Enabled,
                                  ToString(shadowSettings.Technique), deferred ? "Deferred" : "not Deferred");
                }
            }
            else
            {
                // The gate is healthy (or nothing asked), so the next failure is
                // news again. Without this the latch would hold the last bad
                // verdict forever and a user who fixes the cause and later
                // reintroduces the SAME one would never be told a second time.
                m_ReportedRayTracedShadowGateVerdict = kNoRayTracedShadowVerdict;
            }

            rtShadowPass.SetEnabled(deferred && techniqueRequested);
            rtShadowPass.SetSettings(shadowSettings.RayTraced);
            rtShadowPass.SetShadowMap(&Renderer3D::GetShadowMap());
            rtShadowPass.SetCameraMatrices(data.View.ViewMatrix, data.View.ProjectionMatrix,
                                           Renderer3D::GetRenderOrigin());
            rtShadowPass.SetFrameIndex(data.Clock.StochasticFrameIndex);
            rtShadowPass.SetLightRequests(Renderer3D::GetRayTracedShadowLightRequests());
        }
        if (PostProcessPasses.SkinDiffusion)
        {
            SkinDiffusionSettings effective = data.Scene.SkinDiffusion;
            effective.Enabled = SkinDiffusionRunsThisFrame(data.Scene.SkinDiffusion, data.Settings.Path,
                                                           data.PostProcess.MaterialDebug,
                                                           static_cast<i32>(data.Settings.Deferred.DebugChannel),
                                                           data.PostProcess.LightingDebugTap,
                                                           Renderer3D::GetSkinProfileTable().AnyAssignedSlotDiffuses());
            PostProcessPasses.SkinDiffusion->SetSettings(effective);
            // P[1][1] and the clip planes, straight off the frame's projection.
            // Taken from the matrix rather than from a stored field of view so a
            // custom or orthographic projection reaches the pass as what it
            // actually is -- the diffusion radius is a projected length, and a
            // field of view is only one way to produce one.
            const glm::mat4& projection = data.View.ProjectionMatrix;
            const f32 projectionScaleY = std::isfinite(projection[1][1]) ? std::abs(projection[1][1]) : 1.0f;
            // P[2][2] / P[3][2], the same depth-linearisation pair GTAO uses,
            // rather than near/far: it is what the camera's actual projection
            // says, and the two shaders must agree about what a depth texel is.
            PostProcessPasses.SkinDiffusion->SetCameraParameters(projectionScaleY, projection[2][2],
                                                                 projection[3][2]);
        }
        if (PostProcessPasses.SSS)
        {
            PostProcessPasses.SSS->SetSettings(data.Scene.Snow);
        }
        // Wire AOApplyPass before the dynamic post chain.
        if (PostProcessPasses.AOApply)
        {
            // GRAPH technique, not the pending setting (issue #771). Which AO
            // pass is REGISTERED is decided once, at topology-build time, by
            // RegisterSceneAndLightingNodes' switch on ActiveAOTechnique — so
            // `PostProcess.ActiveAOTechnique` describes what the caller WANTS
            // and `ActiveGraphAOTechnique` describes what the graph can
            // actually produce. Keying the consumer off the former let the two
            // disagree for as long as nobody called ApplyRendererSettings():
            // AOApplyPass ran, sampled an AOBuffer with no producer in the
            // graph, and multiplied the whole frame by it. On a freshly
            // allocated (zeroed) transient that is `sceneColor * 0` — an
            // EXACTLY black frame; on a recycled one it is merely very dark,
            // which is why it presented as an order-dependent flake. Keying
            // both the consumer and the AOBuffer declaration off the graph
            // makes an unapplied technique change degrade to "no AO" instead.
            const bool ssaoEnabled = data.ActiveGraphAOTechnique == AOTechnique::SSAO && data.PostProcess.SSAOEnabled;
            const bool gtaoEnabled = data.ActiveGraphAOTechnique == AOTechnique::GTAO && data.PostProcess.GTAOEnabled;
            // WHO MULTIPLIES THE AO IN (issues #1336, #1452). The AO buffer is
            // visibility for the AMBIENT term, and every path now applies it
            // there: DeferredLighting on Deferred, and on Forward / Forward+ the
            // forward shaders themselves, reading an AO buffer the depth prepass
            // fed before forward colour ran. So this pass stands down on every
            // path, and no longer darkens direct light, emission, transmission
            // or the traced indirect tiers with it.
            const bool aoProduced = ssaoEnabled || gtaoEnabled;
            const ScreenSpaceAOApplication aoApplication = SelectScreenSpaceAOApplication(aoProduced);
            // The AO debug view replaces the frame with the AO term itself, so it
            // keeps this pass on whichever path applies the AO.
            const bool aoDebugView = gtaoEnabled ? data.PostProcess.GTAODebugView : data.PostProcess.SSAODebugView;
            const bool aoApplyEnabled = aoApplication == ScreenSpaceAOApplication::AmbientTermInLighting && aoDebugView &&
                                        PostProcessPasses.AOApply->IsReadyForExecution();
            PostProcessPasses.AOApply->SetEnabled(aoApplyEnabled);
            // The SAME strength and depth linearisation on every consumer: SSAO's
            // slider, or 1 for GTAO (its power is baked in the compute pass), and
            // the reconstruction projection SSAORenderPass uploads, so a forward
            // and a deferred pixel of one surface are multiplied by one number.
            const f32 aoStrength = gtaoEnabled ? 1.0f : data.PostProcess.SSAOIntensity;
            const bool aoToAmbient = aoApplication == ScreenSpaceAOApplication::AmbientTermInLighting && !aoDebugView;
            if (SceneCompositePasses.DeferredLighting)
            {
                const glm::mat4 aoProjection = RHI::AdjustProjectionForShaderReconstruction(data.View.ProjectionMatrix);
                SceneCompositePasses.DeferredLighting->SetScreenSpaceAO(aoToAmbient, aoStrength, aoProjection[2][2],
                                                                        aoProjection[3][2]);
            }
            if (FrameCorePasses.Scene)
            {
                // Forward / Forward+: the prepass writes the view normals the AO
                // passes read whenever a buffer is PRODUCED (the debug view needs
                // real AO too), and the forward shaders apply it whenever it goes
                // to the ambient term. The deferred path ignores both.
                const bool forwardPath = data.Settings.Path != RenderingPath::Deferred;
                FrameCorePasses.Scene->SetForwardScreenSpaceAO(forwardPath && aoProduced, forwardPath && aoToAmbient,
                                                               aoStrength);
            }
            // AO texture selection is setup-owned too; the per-frame hook only
            // updates the enable state and bound UBOs.
            PostProcessPasses.AOApply->SetPostProcessUBO(data.PostProcessGPU.PostProcess);
            PostProcessPasses.AOApply->SetSSAOUBO(data.PostProcessGPU.SSAO);
        }
        // The frame index each stochastic pass samples with.
        //
        // No longer keyed on TAA (issue #902): SSR and SSGI each accumulate
        // their own signal through include/TemporalResolve.glsl, so advancing
        // the sampler is what makes them CONVERGE, whatever TAA is doing.
        //
        // But the RULE the old gate expressed still holds, and it is per-pass:
        // a pass with no accumulator behind it must sample with a FROZEN index,
        // because advancing one with nothing averaging it only replaces a
        // stable dither with grain redrawn every frame — strictly worse to look
        // at. The resolve toggles are user-reachable (panel, MCP, scene YAML),
        // not just a bisect lever, so turning one off has to restore the frozen
        // index rather than leave the pass sampling into a void. See
        // docs/agent-rules/stochastic-sampling-and-temporal-resolve.md §3.
        const auto stochasticFrameIndexFor = [&data](const bool passHasAccumulator)
        { return static_cast<f32>(passHasAccumulator ? data.Clock.StochasticFrameIndex : 0u); };

        // Wire SSGIPass (screen-space global illumination) before SSR in the
        // dynamic post chain. Deferred-only: when the path is forward / forward+
        // the SSGIColor resource is never declared (see PopulateBlackboard), so
        // the pass self-skips and downstream aliases back to the upstream colour.
        // ReSTIR GI IS CONFIGURED BEFORE SSGI, AND THE ORDER IS LOAD-BEARING.
        //
        // #979's non-goal is that the GI tiers must not double-count, and SSGI's
        // composite is a THIRD estimate of the same indirect-diffuse integral: if
        // it runs while ReSTIR GI is live the frame adds both. The stand-down
        // therefore has to be decided from THIS frame's verdict, which only
        // exists once ResolveAvailabilityForFrame has run - so this block cannot
        // sit with the other ray-tracing tiers further down, where SSGI would
        // already have been enabled and the stats would be a frame stale. A
        // one-frame stale verdict is a one-frame double count on every toggle,
        // and "the room flashes brighter for a frame" is not a bug anyone files.
        // Resolve the full indirect tier before any fallback consumer this frame.
        if (SceneCompositePasses.ReSTIRPT)
        {
            auto& pt = *SceneCompositePasses.ReSTIRPT;
            pt.SetSettings(data.PostProcess.ReSTIRPT);
            if (data.RGraph && data.RGraph->GetPhysicalWidth() > 0u && data.RGraph->GetPhysicalHeight() > 0u)
            {
                const f32 scale = UpscaleModeToRenderScale(data.PostProcess.Upscale);
                const u32 width = std::max(1u, static_cast<u32>(glm::floor(static_cast<f32>(data.RGraph->GetPhysicalWidth()) * scale)));
                const u32 height = std::max(1u, static_cast<u32>(glm::floor(static_cast<f32>(data.RGraph->GetPhysicalHeight()) * scale)));
                pt.ResizeFramebuffer(width, height);
            }
            pt.SetEnabled(data.PostProcess.ReSTIRPT.Enabled);
            pt.SetEmissiveTable(&data.PathTracerEmissive);
            pt.SetMaterialTextureTable(&data.PathTracerMaterialTextures);
            pt.SetEnvironment(data.PostProcess.GpuPathTracer.UniformEnvironmentRadiance,
                              data.PostProcess.GpuPathTracer.EnvironmentCubeIntensity,
                              data.Scene.GlobalPrefilterMapID.IsValid());
            pt.SetCameraMatrices(data.View.ViewMatrix,
                                 data.View.HasTemporalProjectionMatrix ? data.View.TemporalProjectionMatrix : data.View.ProjectionMatrix,
                                 Renderer3D::GetRenderOrigin());
            pt.SetFrameIndex(data.Clock.StochasticFrameIndex);
            pt.SetSceneEpoch(ReSTIRPTSceneEpoch);
            pt.ResolveAvailabilityForFrame(data.Settings.Path == RenderingPath::Deferred, data.Scene.Fog.Enabled);
        }
        const auto ptOwnership = SelectReSTIRPTOwnership({
            .PTActive = SceneCompositePasses.ReSTIRPT && SceneCompositePasses.ReSTIRPT->GetStats().Active,
            .SSGIActive = data.PostProcess.SSGIEnabled,
            .SSRActive = data.PostProcess.SSREnabled,
            .RTReflectionActive = data.PostProcess.RayTracedReflection.Enabled,
        });
        // ReSTIR GI (#1169, #979 Phase 3, second half).
        if (SceneCompositePasses.ReSTIRGI)
        {
            auto& giPass = *SceneCompositePasses.ReSTIRGI;
            auto giSettings = data.PostProcess.ReSTIRGI;
            giSettings.Enabled &= !ptOwnership.PTIndirectDiffuse;
            // UBO before the readiness check, for the reason the tiers above
            // give: IsReadyForExecution() validates it.
            giPass.SetParamsUBO(data.PostProcessGPU.ReSTIRGI);
            giPass.SetSettings(giSettings);
            giPass.SetEnabled(giSettings.Enabled && giPass.IsReadyForExecution());
            // The SAME tables the path tracer's NEE samples: the bounce vertex's
            // NEE draw and the oracle share the emitter set and the 1/totalArea
            // density rather than each building one.
            giPass.SetEmissiveTable(&data.PathTracerEmissive);
            giPass.SetMaterialTextureTable(&data.PathTracerMaterialTextures);
            // The SAME environment pair the path tracer uses, from the same
            // settings, so a bounce ray that escapes collects what the oracle's
            // escaping ray collects. Two definitions of "the sky" is how the two
            // stop agreeing about an outdoor scene's ambient.
            // The third argument is the frame fact the intensity cannot carry:
            // whether a prefiltered cube is bound at all. Execute gates the
            // shader's ENVIRONMENT flag on the resolved heap slot for the same
            // reason; this is the CPU-side half, so the engagement criterion and
            // the shader agree about whether the scene has a sky.
            giPass.SetEnvironment(data.PostProcess.GpuPathTracer.UniformEnvironmentRadiance,
                                  data.PostProcess.GpuPathTracer.EnvironmentCubeIntensity,
                                  data.Scene.GlobalPrefilterMapID.IsValid());
            // Whether the probe ladder is switched on at all - the DDGI tail,
            // and half of the hand-off this tier must not break. THE SAME SWITCH
            // the deferred shader's `enableProbes` reads, so the cache is read at
            // the bounce vertex exactly when it would otherwise have been read at
            // the primary one; a second source of truth here is how the cache
            // ends up read twice or not at all.
            //
            // Whether a volume actually COVERS a given bounce vertex is a
            // per-vertex fact no CPU flag can carry:
            // sampleProbeVolumeIrradiance returns zero there, and the tail is
            // simply absent for that sample.
            giPass.SetProbeVolumeAvailable(
                Renderer3D::GetRendererSettings().Deferred.EnableLightProbes);
            // The SSGI switch as the USER set it. The pass stands SSGI down while
            // it is live (a third estimate of the same integral double-counts) and
            // COUNTS doing so, which is what makes "my SSGI slider does nothing"
            // answerable from the statistics.
            giPass.SetSSGIRequested(data.PostProcess.SSGIEnabled);
            // The UNJITTERED projection, for the reason the DI tier takes one -
            // and with one extra consequence here: the temporal draw reconstructs
            // LAST FRAME'S SHADING POINT from the previous projection for its
            // reconnection Jacobian, and a jittered matrix would move that point
            // by a sub-pixel every frame inside a term that divides by the
            // distance to a vertex which can be centimetres away.
            const glm::mat4& giProjection =
                data.View.HasTemporalProjectionMatrix ? data.View.TemporalProjectionMatrix : data.View.ProjectionMatrix;
            giPass.SetCameraMatrices(data.View.ViewMatrix, giProjection, Renderer3D::GetRenderOrigin());
            giPass.SetFrameIndex(data.Clock.StochasticFrameIndex);
            giPass.ResolveAvailabilityForFrame();
        }

        if (PostProcessPasses.SSGI)
        {
            const bool deferredPath = data.Settings.Path == RenderingPath::Deferred;
            // Bind the UBO before the readiness check: IsReadyForExecution() now
            // also validates the UBO, so setting it first avoids dropping the
            // first frame SSGI is enabled.
            PostProcessPasses.SSGI->SetSSGIUBO(data.PostProcessGPU.SSGI);
            // STOOD DOWN WHILE ReSTIR GI OWNS THE TERM (issue #1169). The
            // condition comes from SelectIndirectDiffuseSources, through the pass
            // that just resolved it above - one function decides who adds
            // indirect diffuse to this frame, and every consumer reads its
            // answer rather than re-deriving one. The pass COUNTS the stand-down
            // (ReSTIRGIStats::SSGIStoodDown), which is what makes "my SSGI slider
            // does nothing" answerable without a bisect.
            const bool ssgiOwnedElsewhere =
                SceneCompositePasses.ReSTIRGI &&
                !SceneCompositePasses.ReSTIRGI->GetIndirectDiffuseSources().SSGIComposite &&
                data.PostProcess.SSGIEnabled;
            // SSGI runs when the lighting-signal contract (issue #1336) gives it
            // the indirect-diffuse term, from the tier decisions just made: PT
            // owning the term, or ReSTIR GI owning it, stands SSGI down.
            LightingFrameConfiguration lightingFrame;
            lightingFrame.Path = data.Settings.Path;
            lightingFrame.ReSTIRPTActive = ptOwnership.PTIndirectDiffuse;
            lightingFrame.ReSTIRGIActive = ssgiOwnedElsewhere;
            lightingFrame.SSGIRequested = ptOwnership.DiffuseFallbacks.SSGIComposite;
            const bool ssgiOwnsIndirectDiffuse = ResolveLightingSignalOwnership(lightingFrame).SSGI ==
                                                 SSGIComposition::ReplacesLadderDiffuseOverResolvedDirections;
            const bool ssgiEnabled = ssgiOwnsIndirectDiffuse && deferredPath && PostProcessPasses.SSGI->IsReadyForExecution();
            // Half resolution changes the SIZE of all four SSGI histories, so
            // flipping it has to drop them exactly as toggling the feature does
            // — a history texture reprojected into a resolve running at another
            // resolution reads every fetch at the wrong place, which looks like
            // a uniform smear rather than an error and would persist until the
            // camera happened to move enough to reject it.
            const bool ssgiHalfRes = data.PostProcess.SSGIHalfResolution;
            if (m_HasSSGIEnableState &&
                (ssgiEnabled != m_PreviousSSGIEnabled || ssgiHalfRes != m_PreviousSSGIHalfResolution) &&
                data.RGraph)
            {
                data.RGraph->InvalidateTemporalHistories(
                    TemporalHistoryInvalidationCause::FeatureToggled, TemporalHistoryEffect::SSGI);
            }
            m_HasSSGIEnableState = true;
            m_PreviousSSGIEnabled = ssgiEnabled;
            m_PreviousSSGIHalfResolution = ssgiHalfRes;
            PostProcessPasses.SSGI->SetEnabled(ssgiEnabled);
            // The ladder SSGI replaces (issue #1336): the SAME rung controls and
            // screen-space AO the deferred lighting pass shades this frame with,
            // so the fraction the trace takes back is the fraction that is there.
            PostProcessPasses.SSGI->SetAmbientLadder(
                DeferredLightingPass::AmbientLadderControls(),
                SceneCompositePasses.DeferredLighting ? SceneCompositePasses.DeferredLighting->ScreenSpaceAOParams()
                                                      : glm::vec4(0.0f));

            if (ssgiEnabled)
            {
                auto& ssgi = data.PostProcessGPU.SSGIData;
                // A8 seam, shader-reconstruction flavour (uv/depth marcher).
                ssgi.Projection = RHI::AdjustProjectionForShaderReconstruction(data.View.ProjectionMatrix);
                ssgi.InverseProjection = RHI::AdjustedInverseForShaderReconstruction(data.View.ProjectionMatrix);
                ssgi.View = data.View.ViewMatrix;
                {
                    glm::mat4 inverseRelativeView = glm::inverse(data.View.ViewMatrix);
                    inverseRelativeView[3] -= glm::vec4(Renderer3D::GetRenderOrigin(), 0.0f);
                    ssgi.InverseRelativeView = inverseRelativeView;
                }
                ssgi.RayParams = glm::vec4(static_cast<f32>(std::clamp(data.PostProcess.SSGIMaxSteps, 1, kSSGIMaxSteps)),
                                           std::max(0.1f, data.PostProcess.SSGIMaxDistance),
                                           std::max(0.001f, data.PostProcess.SSGIThickness),
                                           std::max(0.001f, data.PostProcess.SSGIStride));
                ssgi.ShadeParams = glm::vec4(std::max(0.0f, data.PostProcess.SSGIIntensity),
                                             static_cast<f32>(std::clamp(data.PostProcess.SSGIRayCount, 1, kSSGIMaxRays)),
                                             std::clamp(data.PostProcess.SSGIEdgeFade, 0.0f, 0.5f),
                                             0.0f);
                f32 ssgiWidth = 1.0f;
                f32 ssgiHeight = 1.0f;
                if (FrameCorePasses.Scene)
                {
                    const auto& spec = FrameCorePasses.Scene->GetFramebufferSpecification();
                    ssgiWidth = spec.Width > 0 ? static_cast<f32>(spec.Width) : 1.0f;
                    ssgiHeight = spec.Height > 0 ? static_cast<f32>(spec.Height) : 1.0f;
                }
                ssgi.ScreenParams = glm::vec4(ssgiWidth, ssgiHeight, 1.0f / ssgiWidth, 1.0f / ssgiHeight);
                ssgi.Flags = glm::vec4(data.PostProcess.SSGIDebugView ? 1.0f : 0.0f,
                                       stochasticFrameIndexFor(data.PostProcess.SSGITemporalResolve),
                                       0.0f, 0.0f);
                // Temporal resolve (#902). The HasVelocity / HistoryUsable
                // lanes are placeholders here — SSGIRenderPass::Execute patches
                // them once it knows whether those resources actually resolved,
                // which is the only place that answer exists.
                ssgi.TemporalParams = glm::vec4(data.PostProcess.SSGITemporalFeedback,
                                                0.0f,
                                                data.PostProcess.SSGITemporalResolve ? 1.0f : 0.0f,
                                                0.0f); // reserved: no radiance clip (#1586)
                PostProcessPasses.SSGI->SetTemporalSettings(data.PostProcess.SSGITemporalResolve,
                                                            data.PostProcess.SSGITemporalFeedback);

                // Denoiser chain (issue #708). TraceParams is deliberately left
                // alone here — SSGIRenderPass::Execute patches it from the size
                // the graph actually allocated the signal targets at, which is
                // the only place that answer exists on the frame a resize lands.
                //
                // The radii are sanitized rather than trusted: SanitizeSSGI runs
                // on settings loaded from disk, but these values also arrive
                // from a live editor edit, a script or an MCP write, and a NaN
                // radius would make `radius > 0.0` false in the shader and
                // silently disable the stage instead of failing loudly.
                const auto finiteRadius = [](f32 value, f32 fallback) noexcept
                {
                    return std::clamp(std::isfinite(value) ? value : fallback, 0.0f, kScreenSpaceMaxDenoiseRadius);
                };
                const f32 ssgiPreBlurRadius = finiteRadius(data.PostProcess.SSGIPreBlurRadius, 1.0f);
                const f32 ssgiPostBlurRadius = finiteRadius(data.PostProcess.SSGIPostBlurRadius, 4.0f);
                ssgi.DenoiseParams = glm::vec4(ssgiPreBlurRadius,
                                               0.0f,
                                               ssgiPostBlurRadius,
                                               kSSGIDenoiseVarianceKnee);
                ssgi.DenoiseGuide = glm::vec4(kSSGIDenoisePlaneTolerance,
                                              kSSGIDenoiseNormalPower,
                                              kSSGIDenoiseTargetHistoryLength,
                                              data.PostProcess.SSGIRayDistribution ? 1.0f : 0.0f);
                // Gate the DRAWS on the SANITIZED radii, not the raw settings.
                // `NaN > 0.0f` is false, so gating on the raw value would skip
                // the stage while the UBO carried the sanitized fallback saying
                // it was on — a silent disable, which is the exact failure the
                // sanitizing above exists to prevent.
                PostProcessPasses.SSGI->SetDenoiseSettings(ssgiPreBlurRadius > 0.0f,
                                                           ssgiPostBlurRadius > 0.0f);

                data.PostProcessGPU.SSGI->SetData(&ssgi, SSGIUBOData::GetSize());
                data.PostProcessGPU.SSGI->Bind();
            }
        }
        // Wire the ray-query reflection tier (#1057) — registered BEFORE SSR,
        // because ADR 0020 composites the hierarchy bottom-up and SSR lerps over
        // this tier's output. Deferred-only for the same reason SSR is: it reads
        // the G-Buffer. On a non-RT device the pass's shader never loaded, so
        // IsReadyForExecution() is false and the tier reports itself unavailable
        // rather than quietly producing nothing.
        if (PostProcessPasses.RayTracedReflection)
        {
            auto& rtReflectionPass = *PostProcessPasses.RayTracedReflection;
            const bool deferredPath = data.Settings.Path == RenderingPath::Deferred;
            const auto& rtReflectionSettings = data.PostProcess.RayTracedReflection;

            // Bind the UBO BEFORE the readiness check, the same ordering (and
            // for the same reason) as SSR: IsReadyForExecution() validates the
            // UBO, so setting it afterwards would drop the first frame the tier
            // is enabled. It cannot be done at pass-construction time because
            // CreatePostProcessPasses has no frame data to take it from.
            rtReflectionPass.SetParamsUBO(data.PostProcessGPU.RayTracedReflection);
            rtReflectionPass.SetSettings(rtReflectionSettings);
            rtReflectionPass.SetEnabled(ptOwnership.RTReflection && deferredPath &&
                                        rtReflectionPass.IsReadyForExecution());
            rtReflectionPass.SetCameraMatrices(data.View.ViewMatrix, data.View.ProjectionMatrix,
                                               Renderer3D::GetRenderOrigin());
            rtReflectionPass.SetFrameIndex(data.Clock.StochasticFrameIndex);

            // PrimaryDirectionalLightDir is the light's TRAVEL direction (it
            // points away from the sun), and the shader wants the direction
            // TOWARD it — the same negation FogRenderPass's scatter term makes.
            // Getting this backwards lights every reflected surface from below,
            // which reads as "the reflections are strangely flat" rather than as
            // an error.
            const glm::vec3& sunTravel = Renderer3D::GetPrimaryDirectionalLightDirection();
            const glm::vec3& sunRadiance = Renderer3D::GetPrimaryDirectionalLightRadiance();
            const f32 sunLen2 = glm::dot(sunTravel, sunTravel);
            const bool hasSun = std::isfinite(sunLen2) && sunLen2 > 1e-8f &&
                                glm::dot(sunRadiance, sunRadiance) > 0.0f;
            rtReflectionPass.SetSunLight(hasSun ? -glm::normalize(sunTravel) : glm::vec3(0.0f, 1.0f, 0.0f),
                                         sunRadiance, hasSun);
        }
        // Wire the GPU reference path tracer (#1055). Not path-gated: it traces
        // its own primary rays and needs nothing from the G-Buffer, so it runs
        // on the forward paths as well. On a non-RT device the shader never
        // loaded, IsReadyForExecution() is false, and the pass reports itself
        // unavailable rather than quietly producing nothing.
        // ReSTIR DI (#1140). Deferred-only, and armed only when the shaders
        // actually loaded — on a non-RT device they never were, so
        // IsReadyForExecution() is also the "this device can ray trace" test and
        // the pass reports itself unavailable rather than quietly producing
        // nothing.
        if (SceneCompositePasses.ReSTIRDI)
        {
            auto& restirPass = *SceneCompositePasses.ReSTIRDI;
            const auto& restirSettings = data.PostProcess.ReSTIRDI;
            // UBO before the readiness check, for the reason the tiers above
            // give: IsReadyForExecution() validates it.
            restirPass.SetParamsUBO(data.PostProcessGPU.ReSTIRDI);
            restirPass.SetSettings(restirSettings);
            restirPass.SetEnabled(restirSettings.Enabled && restirPass.IsReadyForExecution());
            // The SAME tables the path tracer's NEE samples, so the tier and the
            // oracle it is validated against share the emitter set and the
            // 1/totalArea density rather than each building one.
            restirPass.SetEmissiveTable(&data.PathTracerEmissive);
            restirPass.SetMaterialTextureTable(&data.PathTracerMaterialTextures);
            // The UNJITTERED projection, like the path tracer's: TAA's sub-pixel
            // jitter is baked into data.View.ProjectionMatrix, and the reservoir
            // reprojection compares surfaces rather than resolving them, so a
            // jittered matrix would move every reconstructed shading point by a
            // sub-pixel every frame and make the #976 depth test noisier for no
            // benefit.
            const glm::mat4& restirProjection =
                data.View.HasTemporalProjectionMatrix ? data.View.TemporalProjectionMatrix : data.View.ProjectionMatrix;
            restirPass.SetCameraMatrices(data.View.ViewMatrix, restirProjection, Renderer3D::GetRenderOrigin());
            // The engine-wide stochastic counter, advanced once per frame
            // regardless of which passes are enabled — the same one the blue-noise
            // consumers use. A FIXED value makes a run reproducible, which is what
            // the oracle comparison needs.
            restirPass.SetFrameIndex(data.Clock.StochasticFrameIndex);
            // The verdict and the counters, every frame, whether or not the graph
            // goes on to declare a target: a culled pass never executes, and a
            // tier that only reported from Execute would report nothing on
            // exactly the machines where it stood down.
            restirPass.ResolveAvailabilityForFrame();
        }

        if (PostProcessPasses.GpuPathTracer)
        {
            auto& pathTracerPass = *PostProcessPasses.GpuPathTracer;
            const auto& pathTracerSettings = data.PostProcess.GpuPathTracer;

            // UBO before the readiness check, for the reason the tiers above
            // give: IsReadyForExecution() validates it.
            pathTracerPass.SetParamsUBO(data.PostProcessGPU.GpuPathTracer);
            pathTracerPass.SetSettings(pathTracerSettings);
            pathTracerPass.SetEnabled(pathTracerSettings.Enabled && pathTracerPass.IsReadyForExecution());
            pathTracerPass.SetEmissiveTable(&data.PathTracerEmissive);
            pathTracerPass.SetMaterialTextureTable(&data.PathTracerMaterialTextures);
            // The UNJITTERED projection. TAA's sub-pixel jitter is baked into
            // data.View.ProjectionMatrix; to a tracer that restarts on any camera
            // change it would read as a camera that never holds still.
            const glm::mat4& unjitteredProjection =
                data.View.HasTemporalProjectionMatrix ? data.View.TemporalProjectionMatrix : data.View.ProjectionMatrix;
            pathTracerPass.SetCameraMatrices(data.View.ViewMatrix, unjitteredProjection, Renderer3D::GetRenderOrigin());

            // A camera move or an integral-changing setting restarts the
            // accumulation THROUGH THE REGISTRY, scoped to this effect: TAA,
            // SSR and SSGI reproject a moving camera by design and must keep
            // their histories. This runs before PopulateBlackboard acquires the
            // frame's histories, so the restart lands this frame, not next.
            if (const auto restart = pathTracerPass.ConsumeAccumulationRestartRequest(); restart && data.RGraph)
                data.RGraph->InvalidateTemporalHistories(*restart, TemporalHistoryEffect::PathTracer);
            // The verdict and the counters, every frame, whether or not the
            // graph goes on to declare a target: a culled pass never executes,
            // and a pass that only reported from Execute would report nothing
            // on exactly the machines where it stood down.
            pathTracerPass.ResolveAvailabilityForFrame();
        }
        // Wire SSRPass (screen-space reflections) before Bloom in the dynamic
        // post chain. Deferred-only: when the path is forward / forward+ the
        // SSRColor resource is never declared (see PopulateBlackboard), so the
        // pass self-skips and downstream aliases back to the upstream colour.
        if (PostProcessPasses.SSR)
        {
            const bool deferredPath = data.Settings.Path == RenderingPath::Deferred;
            // Bind the UBO before the readiness check: IsReadyForExecution() now
            // also validates the UBO, so setting it first avoids dropping the
            // first frame SSR is enabled.
            PostProcessPasses.SSR->SetSSRUBO(data.PostProcessGPU.SSR);
            const bool ssrEnabled = ptOwnership.SSR && deferredPath &&
                                    PostProcessPasses.SSR->IsReadyForExecution();
            PostProcessPasses.SSR->SetEnabled(ssrEnabled);

            if (ssrEnabled)
            {
                auto& ssr = data.PostProcessGPU.SSRData;
                // A8 seam, shader-reconstruction flavour (uv/depth marcher).
                ssr.Projection = RHI::AdjustProjectionForShaderReconstruction(data.View.ProjectionMatrix);
                ssr.InverseProjection = RHI::AdjustedInverseForShaderReconstruction(data.View.ProjectionMatrix);
                ssr.View = data.View.ViewMatrix;
                ssr.RayParams = glm::vec4(static_cast<f32>(std::clamp(data.PostProcess.SSRMaxSteps, 1, kSSRMaxSteps)),
                                          std::max(0.1f, data.PostProcess.SSRMaxDistance),
                                          std::max(0.001f, data.PostProcess.SSRThickness),
                                          std::max(0.001f, data.PostProcess.SSRStride));
                ssr.ShadeParams = glm::vec4(std::max(0.0f, data.PostProcess.SSRIntensity),
                                            std::clamp(data.PostProcess.SSRMaxRoughness, 0.0f, 1.0f),
                                            std::clamp(data.PostProcess.SSREdgeFade, 0.0f, 0.5f),
                                            static_cast<f32>(std::clamp(data.PostProcess.SSRBinarySearchSteps, 0, kSSRMaxBinarySearchSteps)));
                f32 ssrWidth = 1.0f;
                f32 ssrHeight = 1.0f;
                if (FrameCorePasses.Scene)
                {
                    const auto& spec = FrameCorePasses.Scene->GetFramebufferSpecification();
                    ssrWidth = spec.Width > 0 ? static_cast<f32>(spec.Width) : 1.0f;
                    ssrHeight = spec.Height > 0 ? static_cast<f32>(spec.Height) : 1.0f;
                }
                ssr.ScreenParams = glm::vec4(ssrWidth, ssrHeight, 1.0f / ssrWidth, 1.0f / ssrHeight);
                // z/w carry the reflection-hierarchy tier debug view (#1057).
                // It is composited in SSR's composite draw because that is the
                // only point in the frame where every tier's confidence is
                // reachable at once. w says whether the ray-query tier's pass
                // WROTE the colour SSR is about to read: without it the
                // composite would read the alpha of an upstream colour that
                // every other pass writes as 1.0 and paint the whole frame as
                // "the ray tier answered".
                //
                // It is the pass's ENABLED state, deliberately, and not its
                // GetStats().RayQueryTierActive: the stats are produced during
                // Execute, which runs AFTER this upload, so reading them here
                // would report the PREVIOUS frame. Enabled is the honest
                // question anyway — it is exactly the condition under which
                // RTReflectionColor was declared, and therefore the condition
                // under which that alpha means anything at all. A tier that is
                // enabled but internally standing down writes confidence 0 on
                // every pixel, which the debug view then shows correctly.
                const bool tierDebugView = data.PostProcess.RayTracedReflection.TierDebugView;
                const bool rayTierActive = PostProcessPasses.RayTracedReflection &&
                                           PostProcessPasses.RayTracedReflection->IsEnabled();
                ssr.Flags = glm::vec4(data.PostProcess.SSRDebugView ? 1.0f : 0.0f,
                                      stochasticFrameIndexFor(data.PostProcess.SSRTemporalResolve),
                                      tierDebugView ? 1.0f : 0.0f,
                                      rayTierActive ? 1.0f : 0.0f);

                // Min-depth HZB acceleration (#284). UVFactor + mip count come
                // straight from the SSR pass so they always describe the very
                // texture its generator builds (both derive from the pass's
                // framebuffer size). HiZ skipping needs at least two mips; below
                // that, fall back to the plain linear march.
                const glm::vec2 hzbUV = PostProcessPasses.SSR->GetHZBUVFactor();
                const u32 hzbMips = PostProcessPasses.SSR->GetHZBMipCount();
                ssr.HZBParams = glm::vec4(hzbUV.x, hzbUV.y, static_cast<f32>(hzbMips),
                                          (hzbMips >= 2u) ? 1.0f : 0.0f);
                // Temporal resolve (#902) — see the SSGI block above for why
                // the HasVelocity / HistoryUsable lanes are filled in the pass.
                ssr.TemporalParams = glm::vec4(data.PostProcess.SSRTemporalFeedback,
                                               0.0f,
                                               data.PostProcess.SSRTemporalResolve ? 1.0f : 0.0f,
                                               0.0f); // reserved: no radiance clip (#1586)
                PostProcessPasses.SSR->SetTemporalSettings(data.PostProcess.SSRTemporalResolve,
                                                           data.PostProcess.SSRTemporalFeedback);

                // Denoiser chain (issue #708). Same sanitizing reason as the
                // SSGI block above: these radii can arrive from a live edit, a
                // script or an MCP write, and a NaN would make `radius > 0.0`
                // false in the shader and silently disable the stage.
                const auto finiteSSRRadius = [](f32 value, f32 fallback) noexcept
                {
                    return std::clamp(std::isfinite(value) ? value : fallback, 0.0f,
                                      kScreenSpaceMaxDenoiseRadius);
                };
                const f32 ssrPreBlurRadius = finiteSSRRadius(data.PostProcess.SSRPreBlurRadius, 2.0f);
                const f32 ssrPostBlurRadius = finiteSSRRadius(data.PostProcess.SSRPostBlurRadius, 3.0f);
                // y: the reflection hit-distance tap (issue #1526), see SSRUBOData::Flags.
                ssr.DenoiseParams =
                    glm::vec4(ssrPreBlurRadius,
                              data.PostProcess.LightingDebugTap == LightingTap::ReflectionHitDistance ? 1.0f : 0.0f,
                              ssrPostBlurRadius, 0.0f);
                ssr.DenoiseGuide = glm::vec4(kSSGIDenoisePlaneTolerance,
                                             kSSGIDenoiseNormalPower,
                                             kSSRDenoiseRoughnessKnee,
                                             // The trace's roughness cutoff, so the
                                             // spatial stages can reject the pixels it
                                             // deliberately produced no reflection for.
                                             std::clamp(data.PostProcess.SSRMaxRoughness, 0.0f, 1.0f));
                // Sanitized, for the same reason as the SSGI gate above.
                PostProcessPasses.SSR->SetDenoiseSettings(ssrPreBlurRadius > 0.0f,
                                                          ssrPostBlurRadius > 0.0f);

                data.PostProcessGPU.SSR->SetData(&ssr, SSRUBOData::GetSize());
                data.PostProcessGPU.SSR->Bind();
            }
        }
        // Wire the planar reflection pass: forward the dominant-water-surface
        // reflection request from Scene.cpp, gated to the forward / forward+ path
        // (the deferred opaque bucket writes a G-Buffer, not lit colour, so a
        // single-target replay can't capture a usable reflection — water falls
        // back to its cubemap / SSR reflection there). Hand the binding-43 UBO to
        // the water pass so it can rebind it before its draw.
        if (SceneCompositePasses.PlanarReflection)
        {
            const bool forwardPath = data.Settings.Path != RenderingPath::Deferred;
            SceneCompositePasses.PlanarReflection->SetReflectionState(
                data.Frame.PlanarReflectionPlane,
                data.Frame.PlanarReflectionEnabled && forwardPath,
                data.Frame.PlanarReflectionIntensity,
                data.Frame.PlanarReflectionDistortion);

            if (RenderStreamPasses.Water)
                RenderStreamPasses.Water->SetPlanarReflectionUBO(SceneCompositePasses.PlanarReflection->GetReflectionUBO());
        }
        // Wire ContactShadowPass (screen-space contact shadows) before Bloom in
        // the dynamic post chain. Deferred-only: when the path is forward /
        // forward+ the ContactShadowColor resource is never declared (see
        // PopulateBlackboard), so the pass self-skips and downstream aliases back
        // to the upstream colour.
        if (PostProcessPasses.ContactShadow)
        {
            // Bind the UBO before the readiness check: IsReadyForExecution() also
            // validates the UBO, so setting it first avoids dropping the first
            // frame contact shadows are enabled.
            PostProcessPasses.ContactShadow->SetContactShadowUBO(data.PostProcessGPU.ContactShadow);
            // WHO APPLIES IT (issue #1336). A contact shadow is visibility for
            // the primary directional light, so DeferredLighting multiplies it
            // into THAT light's term. The post pass used to multiply the whole
            // frame — ambient, emission, reflections, every other light — and
            // now runs only for the debug view, which shows the same factor.
            const bool contactShadowRequested =
                SelectContactShadowApplication(data.PostProcess.ContactShadowEnabled, data.Settings.Path) ==
                ContactShadowApplication::PrimaryDirectionalLightInLighting;
            const bool contactShadowDebug = contactShadowRequested && data.PostProcess.ContactShadowDebugView;
            PostProcessPasses.ContactShadow->SetEnabled(contactShadowDebug &&
                                                        PostProcessPasses.ContactShadow->IsReadyForExecution());
            if (SceneCompositePasses.DeferredLighting)
            {
                SceneCompositePasses.DeferredLighting->SetContactShadow(contactShadowRequested && !contactShadowDebug,
                                                                        data.PostProcessGPU.ContactShadow);
            }

            if (contactShadowRequested)
            {
                auto& cs = data.PostProcessGPU.ContactShadowData;
                // A8 seam, shader-reconstruction flavour (uv/depth marcher).
                cs.Projection = RHI::AdjustProjectionForShaderReconstruction(data.View.ProjectionMatrix);
                cs.InverseProjection = RHI::AdjustedInverseForShaderReconstruction(data.View.ProjectionMatrix);
                cs.View = data.View.ViewMatrix;

                // World-space direction TOWARD the light (= -lightTravelDir). Mark
                // HasDirectionalLight=0 when the scene has no usable sun so the
                // shader passes the colour through instead of marching at a
                // meaningless default direction.
                glm::vec3 towardLight(0.0f, 1.0f, 0.0f);
                f32 hasLight = 0.0f;
                if (const f32 dirLen2 = glm::dot(data.Scene.PrimaryDirectionalLightDir, data.Scene.PrimaryDirectionalLightDir);
                    std::isfinite(dirLen2) && dirLen2 > 1e-8f)
                {
                    towardLight = glm::normalize(-data.Scene.PrimaryDirectionalLightDir);
                    hasLight = 1.0f;
                }
                cs.LightDirection = glm::vec4(towardLight, hasLight);

                cs.RayParams = glm::vec4(static_cast<f32>(std::clamp(data.PostProcess.ContactShadowMaxSteps, 1, kContactShadowMaxSteps)),
                                         std::max(0.01f, data.PostProcess.ContactShadowMaxDistance),
                                         std::max(0.001f, data.PostProcess.ContactShadowThickness),
                                         std::max(0.001f, data.PostProcess.ContactShadowStride));
                cs.ShadeParams = glm::vec4(std::clamp(data.PostProcess.ContactShadowIntensity, 0.0f, 1.0f),
                                           std::clamp(data.PostProcess.ContactShadowEdgeFade, 0.0f, 0.5f),
                                           std::clamp(data.PostProcess.ContactShadowBias, 0.0f, 1.0f),
                                           0.0f);
                f32 csWidth = 1.0f;
                f32 csHeight = 1.0f;
                if (FrameCorePasses.Scene)
                {
                    const auto& spec = FrameCorePasses.Scene->GetFramebufferSpecification();
                    csWidth = spec.Width > 0 ? static_cast<f32>(spec.Width) : 1.0f;
                    csHeight = spec.Height > 0 ? static_cast<f32>(spec.Height) : 1.0f;
                }
                cs.ScreenParams = glm::vec4(csWidth, csHeight, 1.0f / csWidth, 1.0f / csHeight);
                cs.Flags = glm::vec4(data.PostProcess.ContactShadowDebugView ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f);

                data.PostProcessGPU.ContactShadow->SetData(&cs, ContactShadowUBOData::GetSize());
                data.PostProcessGPU.ContactShadow->Bind();
            }
        }
        // Overdraw heatmap debug view (#519). Gated purely on the debug flag — it
        // needs no backing effect and works on every rendering path. Its enable is
        // hashed into the blackboard fingerprint so toggling it rebuilds the graph
        // (declaring / dropping the OverdrawColor resource).
        if (PostProcessPasses.Overdraw)
        {
            PostProcessPasses.Overdraw->SetEnabled(data.PostProcess.OverdrawDebugView);
        }
        // Standalone dynamic post-chain configuration.
        if (PostProcessPasses.Bloom)
        {
            PostProcessPasses.Bloom->SetEnabled(data.PostProcess.BloomEnabled && PostProcessPasses.Bloom->IsReadyForExecution());
            PostProcessPasses.Bloom->SetPostProcessUBO(data.PostProcessGPU.PostProcess);
            PostProcessPasses.Bloom->SetPostProcessGPUData(&data.PostProcessGPU.PostProcessData);
        }

        if (PostProcessPasses.DOF)
        {
            PostProcessPasses.DOF->SetEnabled(data.PostProcess.DOFEnabled);
            PostProcessPasses.DOF->SetPostProcessUBO(data.PostProcessGPU.PostProcess);
        }

        if (PostProcessPasses.MotionBlur)
        {
            PostProcessPasses.MotionBlur->SetEnabled(data.PostProcess.MotionBlurEnabled);
            PostProcessPasses.MotionBlur->SetMotionBlurUBO(data.PostProcessGPU.MotionBlur);
            PostProcessPasses.MotionBlur->SetPostProcessUBO(data.PostProcessGPU.PostProcess);
        }

        if (PostProcessPasses.TAA)
        {
            // FSR2 SUBSUMES engine TAA (#684) — it is itself a temporal resolve,
            // fed by the same jitter and the same motion vectors. Running both
            // means two accumulators reprojecting the same history one after the
            // other, which does not merely double-blur: TAA would be resolving an
            // ALREADY-resolved, already-upscaled image whose velocity buffer
            // describes the pre-upscale frame. The user's TAAEnabled setting is
            // left untouched so it comes back when the technique changes.
            PostProcessPasses.TAA->SetEnabled(
                TemporalUpscalePolicy::ShouldRunEngineTAA(data.Frame.EngineTAAWanted, data.View.TemporalUpscaleActive));
            PostProcessPasses.TAA->SetSettings(data.PostProcess);
        }

        if (PostProcessPasses.Cloudscape)
        {
            PostProcessPasses.Cloudscape->SetEnabled(data.Scene.Cloudscape.Enabled);
            // Full 288-byte camera UBO so the cloud shaders' u_CameraPosition /
            // u_RenderOrigin reads stay in-bounds even if an earlier stage left
            // a smaller ViewProjection-only camera UBO bound at slot 0 (same
            // rationale as the FogRenderPass camera re-bind below).
            PostProcessPasses.Cloudscape->SetCameraUBO(data.SharedSceneUBOs.Camera);

            if (data.Scene.Cloudscape.Enabled)
            {
                // Fill this frame's CloudscapeUBO snapshot. EndScene runs this
                // hook FIRST (Renderer3DFrameExecution.cpp), then
                // UploadExecutionState uploads + binds the snapshot pre-graph
                // because CloudShadow_Generate.comp consumes the same UBO
                // outside the graph. The wind accumulators are advanced there
                // too, so this snapshot carries the previous advance — a
                // one-frame lag that is identical for every consumer.
                const auto& cloud = data.Scene.Cloudscape;
                UBOStructures::CloudscapeUBO cloudUBO;
                const f32 layerThickness = std::max(cloud.LayerTop - cloud.LayerBottom, 1.0f);
                cloudUBO.Layer = glm::vec4(cloud.LayerBottom, cloud.LayerTop, 1.0f / layerThickness, cloud.Density);
                cloudUBO.Field = glm::vec4(cloud.Coverage, cloud.TypeBlend, cloud.Erosion, cloud.CloudWetness);
                cloudUBO.Wind = glm::vec4(data.Clock.CloudWindOffset, cloud.WindAnimationScale, data.Clock.CloudTime);
                cloudUBO.Map = glm::vec4(1.0f / std::max(cloud.WeatherMapExtentMeters, 1.0f),
                                         static_cast<f32>(cloud.MaxSteps),
                                         static_cast<f32>(cloud.LightSteps),
                                         cloud.PhaseG);
                cloudUBO.Light = glm::vec4(cloud.SunLightScale, cloud.AmbientScale, cloud.MultiScatterStrength, cloud.PowderStrength);
                // Misc.x (temporal blend) is re-gated against the
                // post-PopulateBlackboard history validity inside
                // CloudscapeRenderPass::UploadAndBindUBO — the value here is
                // the registry's validity before this frame's populate, which
                // a resize may still invalidate later in EndScene.
                cloudUBO.Misc = glm::vec4(LookUpHistory(data.RGraph.get(), kCloudsHistoryKey).Valid ? cloud.TemporalBlend : 0.0f,
                                          static_cast<f32>(data.ViewClock.CloudFrameIndex),
                                          cloud.ShadowStrength,
                                          1.0f);
                cloudUBO.SunDirection = glm::vec4(cloud.SunDirection, cloud.NightBlend);
                cloudUBO.SunColor = glm::vec4(cloud.SunColor, data.PostProcess.CloudGroundFade);
                cloudUBO.Ambient = glm::vec4(cloud.AmbientColor, cloud.CoverAtHorizon);
                cloudUBO.Cover = cloud.Cover;
                PostProcessPasses.Cloudscape->SetUBOData(cloudUBO);
            }
        }

        if (PostProcessPasses.Precipitation)
        {
            PostProcessPasses.Precipitation->SetEnabled(PrecipitationScreenEffectsEnabled(data));
        }

        if (PostProcessPasses.VolumetricFog)
        {
            // The froxel compute chain runs only in the fog's volumetric mode
            // (issue #435); analytic fog stays a pure screen-space evaluation.
            PostProcessPasses.VolumetricFog->SetEnabled(data.Scene.Fog.Enabled && data.Scene.Fog.EnableVolumetric);
        }

        if (PostProcessPasses.Fog)
        {
            PostProcessPasses.Fog->SetEnabled(data.Scene.Fog.Enabled);
            PostProcessPasses.Fog->SetPostProcessUBO(data.PostProcessGPU.PostProcess);
            // Full 288-byte camera UBO so the fog shaders' u_CameraPosition /
            // u_Projection reads stay in-bounds even if an earlier stage left a
            // smaller ViewProjection-only camera UBO bound at slot 0.
            PostProcessPasses.Fog->SetCameraUBO(data.SharedSceneUBOs.Camera);
        }

        if (PostProcessPasses.ChromAberration)
        {
            PostProcessPasses.ChromAberration->SetEnabled(data.PostProcess.ChromaticAberrationEnabled);
            PostProcessPasses.ChromAberration->SetPostProcessUBO(data.PostProcessGPU.PostProcess);
        }
        if (PostProcessPasses.ColorGrading)
        {
            PostProcessPasses.ColorGrading->SetEnabled(data.PostProcess.ColorGradingEnabled);
            PostProcessPasses.ColorGrading->SetPostProcessUBO(data.PostProcessGPU.PostProcess);
        }
        if (PostProcessPasses.ToneMap)
        {
            // ToneMap always runs; m_Enabled stays true.
            PostProcessPasses.ToneMap->SetPostProcessUBO(data.PostProcessGPU.PostProcess);
            PostProcessPasses.ToneMap->SetUnderwaterFogUBO(data.UnderwaterFogBuffer);

            // Auto-exposure / eye adaptation parameters (+ frame dt for the
            // temporal adaptation step). dt uses the same wall-clock fallback as
            // the wind/precipitation update until a real Timestep is threaded
            // through BeginScene (mirrors the dt computation later in this file).
            const auto& pp = data.PostProcess;
            AutoExposureFrameParams ae;
            ae.Enabled = pp.AutoExposureEnabled;
            ae.MinLogLuminance = pp.AutoExposureMinLogLuminance;
            ae.MaxLogLuminance = pp.AutoExposureMaxLogLuminance;
            ae.SpeedUp = pp.AutoExposureSpeedUp;
            ae.SpeedDown = pp.AutoExposureSpeedDown;
            ae.Compensation = pp.AutoExposureCompensation;
            ae.MinExposure = pp.AutoExposureMinExposure;
            ae.MaxExposure = pp.AutoExposureMaxExposure;
            ae.LowPercentile = pp.AutoExposureLowPercentile;
            ae.HighPercentile = pp.AutoExposureHighPercentile;
            // Mockable dt (issue #974) — deterministic auto-exposure
            // convergence captures. See SampleMockableDt.
            ae.DeltaTime = SampleMockableDt(data.ViewClock.AutoExposurePrevTimeSeconds, 0.1f);
            PostProcessPasses.ToneMap->SetAutoExposure(ae);
        }

        // The two upscalers are mutually exclusive: whichever one is NOT running
        // must be disabled, or both declare a display-res output into the same
        // slot and the PostProcessColor alias below picks one arbitrarily.
        // data.View.TemporalUpscaleActive is the single decision both read (#684).
        if (PostProcessPasses.EASU)
        {
            PostProcessPasses.EASU->SetEnabled(data.PostProcess.Upscale != UpscaleMode::Off && !data.View.TemporalUpscaleActive);
            PostProcessPasses.EASU->SetSettings(data.PostProcess);
            PostProcessPasses.EASU->SetRenderScale(UpscaleModeToRenderScale(data.PostProcess.Upscale));
        }

        if (PostProcessPasses.FSR2)
        {
            PostProcessPasses.FSR2->SetEnabled(data.View.TemporalUpscaleActive);
            PostProcessPasses.FSR2->SetSettings(data.PostProcess);
            PostProcessPasses.FSR2->SetRenderScale(UpscaleModeToRenderScale(data.PostProcess.Upscale));
            // The jitter is handed over rather than recomputed — see
            // FSR2RenderPass::SetJitterPixels.
            PostProcessPasses.FSR2->SetJitterPixels(data.View.TemporalUpscaleJitterPixels);
            // Vertical FOV comes back out of the projection matrix rather than
            // from a stored camera field, because the projection is what the
            // frame was actually rendered with — an editor camera, a runtime
            // camera and a cubemap face all reach here through the same matrix.
            // P[1][1] == 1 / tan(fovY / 2) for glm::perspective, and the jitter
            // above only ever touches the [2] or [3] column, so it is unaffected.
            // An orthographic projection has no FOV; FSR2 only uses this for its
            // depth reconstruction, so hand it the perspective default rather
            // than a divide by an ortho P[1][1] that means something else.
            const f32 projYScale = data.View.ProjectionMatrix[1][1];
            const bool isOrthoProjection = glm::abs(data.View.ProjectionMatrix[3][3] - 1.0f) < 1e-5f;
            const f32 verticalFov = (!isOrthoProjection && std::isfinite(projYScale) && glm::abs(projYScale) > 1e-6f)
                                        ? 2.0f * std::atan(1.0f / glm::abs(projYScale))
                                        : glm::radians(45.0f);
            PostProcessPasses.FSR2->SetCameraParams(data.View.CameraNearClip, data.View.CameraFarClip, verticalFov);

            // FSR2 reads the frame delta as a wall-clock hint for how fast its
            // temporal locks decay, so it must be REAL elapsed time and not a
            // fixed timestep — which is why this block deliberately keeps a raw
            // steady_clock and does NOT use SampleMockableDt (a mocked clock
            // must not stall lock decay; benchmark manifests keep Upscale off
            // instead, enforced by the capture entry points). Clamped so a
            // breakpoint or a stalled frame does not expire every lock.
            //
            // Under a mocked clock (Time::SetMockTime: a test or a deterministic
            // capture) the delta is a nominal frame instead. The caller has
            // pinned every other clock, and the wall clock was the one input
            // left that differed from run to run and with whatever else the GPU
            // was doing: with a game using two thirds of the GPU beside it,
            // DogPlayEvidenceTest's temporally upscaled cell measured a repeat
            // of an unchanged coat as 3,400 changed pixels and failed, on master
            // and on every branch. A nominal frame keeps the property this block
            // exists for, the locks still decay, and makes them decay the same
            // way every time.
            constexpr f32 kMockedClockFrameSeconds = 1.0f / 60.0f;
            //
            // The view's own baseline (ADR 0026): a view's locks decay by the
            // time since IT last rendered. One baseline for every view gave
            // the second view of a frame a delta of zero.
            const auto temporalNow = std::chrono::steady_clock::now();
            if (!data.ViewClock.HasTemporalUpscalePrevTime)
                data.ViewClock.TemporalUpscalePrevTime = temporalNow;
            const f32 wallClockDt = std::clamp(
                std::chrono::duration<f32>(temporalNow - data.ViewClock.TemporalUpscalePrevTime).count(), 0.0f, 0.1f);
            data.ViewClock.TemporalUpscalePrevTime = temporalNow;
            data.ViewClock.HasTemporalUpscalePrevTime = true;
            const f32 temporalDt = Time::HasMockTime() ? kMockedClockFrameSeconds : wallClockDt;
            PostProcessPasses.FSR2->SetDeltaTimeSeconds(temporalDt);
        }

        if (PostProcessPasses.DepthVelocityUpscale)
        {
            PostProcessPasses.DepthVelocityUpscale->SetEnabled(data.PostProcess.Upscale != UpscaleMode::Off);
            PostProcessPasses.DepthVelocityUpscale->SetRenderScale(UpscaleModeToRenderScale(data.PostProcess.Upscale));
        }

        if (PostProcessPasses.Upscaler)
        {
            // The late sharpen pass runs for CAS (native) OR RCAS (FSR1 upscale):
            // enable it whenever either is active. UpscalerRenderPass picks the
            // RCAS kernel over CAS when upscaling.
            //
            // On the FSR2 path the RCAS half is already done — FSR2 runs its own
            // RCAS inside the upscale, on HDR, before tone mapping. Sharpening
            // again here would be a SECOND RCAS over the same edges and shows up
            // as ringing on high-contrast silhouettes. So the upscale no longer
            // implies the late pass; only an explicit CAS request does (#684).
            PostProcessPasses.Upscaler->SetEnabled(
                TemporalUpscalePolicy::ShouldRunLateSharpen(data.PostProcess.CASEnabled, data.PostProcess.Upscale,
                                                            data.View.TemporalUpscaleActive));
            PostProcessPasses.Upscaler->SetSettings(data.PostProcess);
        }

        if (PostProcessPasses.Vignette)
        {
            PostProcessPasses.Vignette->SetEnabled(data.PostProcess.VignetteEnabled);
            PostProcessPasses.Vignette->SetPostProcessUBO(data.PostProcessGPU.PostProcess);
        }

        if (PostProcessPasses.FXAA)
        {
            PostProcessPasses.FXAA->SetEnabled(data.PostProcess.FXAAEnabled);
            PostProcessPasses.FXAA->SetPostProcessUBO(data.PostProcessGPU.PostProcess);
        }

        if (PostProcessPasses.SelectionOutline)
        {
            PostProcessPasses.SelectionOutline->SetSelectedEntityIDs({ data.Frame.SelectionOutlineEntityIDs.GetData(), static_cast<sizet>(data.Frame.SelectionOutlineEntityIDs.Num()) });
            const bool selectionOutlineEnabled = data.EnableSelectionOutline &&
                                                 !data.Frame.SelectionOutlineEntityIDs.IsEmpty() &&
                                                 PostProcessPasses.SelectionOutline->IsReadyForExecution();
            PostProcessPasses.SelectionOutline->SetEnabled(selectionOutlineEnabled);
        }

        if (PostProcessPasses.UIComposite)
        {
            PostProcessPasses.UIComposite->SetRenderCallback(std::move(data.Frame.PendingUICompositeRenderCallback));
        }

        // Colour-vision deficiency adaptation (issue #458). Driven by the
        // process-global accessibility settings, NOT by data.PostProcess: these
        // are player preferences, so they must survive a scene load and must not
        // be reachable by QualityTiering's downgrade path. Snapshotted into the
        // pass here so the render thread never reads the live global mid-frame.
        if (PostProcessPasses.ColorBlind)
        {
            const auto& accessibility = Accessibility::Get();
            PostProcessPasses.ColorBlind->SetEnabled(accessibility.ColorBlind != ColorBlindMode::None);
            // Display gamma comes from PostProcessSettings, NOT from the
            // accessibility settings: this stage must decode exactly what
            // ToneMapPass just encoded with, so there is only one source.
            PostProcessPasses.ColorBlind->SetParams(MakeColorBlindUBOData(accessibility, data.PostProcess.Gamma));
        }

        // Wire deferred lighting pass inputs each frame so it reflects the
        // current G-Buffer / debug-channel selection. The pass no-ops when
        // the path is Forward / Forward+ (GBuffer is never created).
        if (SceneCompositePasses.DeferredLighting && FrameCorePasses.Scene)
        {
            const bool deferred = (data.Settings.Path == RenderingPath::Deferred);
            SceneCompositePasses.DeferredLighting->SetGBuffer(deferred ? FrameCorePasses.Scene->GetGBuffer() : nullptr);
            SceneCompositePasses.DeferredLighting->SetScenePass(FrameCorePasses.Scene.Raw());
            SceneCompositePasses.DeferredLighting->SetDebugChannel(deferred ? data.Settings.Deferred.DebugChannel : 0);
            SceneCompositePasses.DeferredLighting->SetPerSampleLighting(deferred && data.Settings.Deferred.PerSampleLighting);
            // Material debug view (issue #1231). Forced off outside Deferred so
            // the setting cannot sit armed on a path that never reads it and
            // then surprise someone who switched paths back.
            SceneCompositePasses.DeferredLighting->SetMaterialDebugView(
                deferred ? data.PostProcess.MaterialDebug : MaterialDebugView::None);
        }

        for (auto* resolve : { SceneCompositePasses.GBufferEarlyResolve.Raw(), SceneCompositePasses.GBufferResolve.Raw() })
        {
            if (resolve && FrameCorePasses.Scene)
            {
                const bool deferred = data.Settings.Path == RenderingPath::Deferred;
                resolve->SetGBuffer(deferred ? FrameCorePasses.Scene->GetGBuffer() : nullptr);
                resolve->SetPerSampleLighting(deferred && data.Settings.Deferred.PerSampleLighting);
            }
        }

        // Wire the opaque-decal graph shim: in Deferred mode it drains the
        // DecalRenderPass bucket into the G-Buffer between ScenePass and
        // DeferredLightingPass. Safe to update unconditionally — the pass
        // no-ops when it isn't registered in the graph (Forward paths).
        if (SceneCompositePasses.DeferredOpaqueDecal && RenderStreamPasses.Decal && FrameCorePasses.Scene)
        {
            const bool deferred = (data.Settings.Path == RenderingPath::Deferred);
            SceneCompositePasses.DeferredOpaqueDecal->SetDecalPass(RenderStreamPasses.Decal);
            SceneCompositePasses.DeferredOpaqueDecal->SetGBuffer(deferred ? FrameCorePasses.Scene->GetGBuffer() : nullptr);
            SceneCompositePasses.DeferredOpaqueDecal->SetPerSampleLighting(deferred && data.Settings.Deferred.PerSampleLighting);
        }

        // Wire the deferred two-phase occlusion pass (#486): in Deferred mode it
        // rebuilds the HZB from this frame's G-Buffer depth and draws the
        // disoccluded instanced statics into the G-Buffer before AO / lighting.
        // Null G-Buffer (Forward paths) makes it a no-op. Safe to update
        // unconditionally.
        if (SceneCompositePasses.DeferredGPUOcclusion && FrameCorePasses.Scene)
        {
            const bool deferred = (data.Settings.Path == RenderingPath::Deferred);
            SceneCompositePasses.DeferredGPUOcclusion->SetGBuffer(deferred ? FrameCorePasses.Scene->GetGBuffer() : nullptr);
            SceneCompositePasses.DeferredGPUOcclusion->SetPerSampleLighting(deferred && data.Settings.Deferred.PerSampleLighting);
        }

        // Virtualized geometry (#629): same per-sample rule — in per-sample MSAA
        // it rasterizes into the multisample G-Buffer and resolves afterwards.
        if (RenderStreamPasses.VirtualGeometry)
        {
            const bool deferred = (data.Settings.Path == RenderingPath::Deferred);
            RenderStreamPasses.VirtualGeometry->SetPerSampleLighting(deferred && data.Settings.Deferred.PerSampleLighting);
            // Cluster-bounds visualization (#725) — gated on the debug-draw
            // master switch as well as its own mode, so one toggle turns the
            // whole instrument off rather than leaving a compute shader
            // atomic-appending into channels nothing draws.
            RenderStreamPasses.VirtualGeometry->SetClusterBoundsDebug(
                data.Settings.ShaderDebugDrawEnabled ? data.Settings.ShaderDebugDrawClusterBounds : 0u,
                data.Settings.ShaderDebugDrawClusterStride);
        }

        // GPU-pushable shader debug draws (issue #725). The settings toggle drives
        // BOTH the channel state (which is what the GLSL push helpers see, via
        // Capacity) and the pass enable (which is what gates the graph
        // declaration), so the two can never disagree about whether the feature
        // is on. Gate the pass on shader readiness as well: an un-ready pass that
        // still declared its SceneColor RMW would insert a version alias that
        // resolves to a pass which draws nothing.
        if (RenderStreamPasses.ShaderDebugDraw)
        {
            const bool wanted = data.Settings.ShaderDebugDrawEnabled;
            ShaderDebugDraw::SetEnabled(wanted);
            ShaderDebugDraw::SetLineWidth(data.Settings.ShaderDebugDrawLineWidth);
            RenderStreamPasses.ShaderDebugDraw->SetEnabled(
                wanted && RenderStreamPasses.ShaderDebugDraw->IsReadyForExecution());
        }

        // Propagate OIT toggle to transparent passes that still
        // participate in the WB-OIT path, plus the prepare/resolve passes,
        // every frame so UI changes take effect immediately.
        {
            // OIT is path-agnostic — the shaders work in Forward, Forward+,
            // and Deferred. Previously locked to Deferred which prevented
            // enabling OIT at all from the Forward UI; relaxed so the toggle
            // is the single source of truth.
            // And only where the RGBA32F accumulator can be blended (#1468).
            const bool oitEnabled =
                WeightedBlendedOITIsActive(data.Settings.OITEnabled, RenderCommand::GetRendererAPI());
            const bool hasOITContributors =
                (SceneCompositePasses.Particle && SceneCompositePasses.Particle->HasRenderCallback()) ||
                (RenderStreamPasses.Decal && RenderStreamPasses.Decal->HasSubmittedCommands());
            // Groom strands (#1246). Handed the frame's RESOLVED temporal
            // state rather than its requests: SelectGroomComposition refuses
            // the stochastic mode without a resolve to converge it, and
            // reading PostProcess.TAAEnabled alone would report a resolve that
            // a temporal upscaler has taken over — ShouldRunEngineTAA forces
            // engine TAA off while FSR2 runs, and FSR2 is itself a resolve.
            if (RenderStreamPasses.Groom)
            {
                GroomFrameState groomFrame;
                groomFrame.FrameIndex = data.Clock.StochasticFrameIndex;
                //
                // EngineTAAWanted, not TAAEnabled: a scene holding a stochastic
                // groom asks for the resolve itself (#1429). And the TAA pass
                // must be able to RUN — its graph output is declared only when it
                // is ready, so a TAA shader that failed to compile is no resolve
                // at all, and claiming one would ship the noise rule 6 refuses.
                groomFrame.TemporalResolveActive =
                    data.View.TemporalUpscaleActive ||
                    (TemporalUpscalePolicy::ShouldRunEngineTAA(data.Frame.EngineTAAWanted, data.View.TemporalUpscaleActive) &&
                     PostProcessPasses.TAA && PostProcessPasses.TAA->IsReadyForExecution());
                groomFrame.OITTargetsAvailable = oitEnabled;
                const auto& links = data.Frame.GPUSceneDrawLinks;
                groomFrame.DrawLinks = { links.GetData(), static_cast<sizet>(links.Num()) };
                groomFrame.OriginDelta = data.SceneGPU.GetRenderOrigin() - data.View.RenderOrigin;
                RenderStreamPasses.Groom->SetFrameState(groomFrame);
                RenderStreamPasses.Groom->SetCoatRebakePolicy(Renderer3D::GetGroomCoatRebakePolicy());
                RenderStreamPasses.Groom->SetGpuDeformationEnabled(data.Settings.GroomGpuDeformation);
                RenderStreamPasses.Groom->SetRequests(Renderer3D::GetGroomStrandRequests());
                // The groom cache's frame boundary (#1323), HERE and before the
                // graph executes, because two nodes now acquire from it --
                // ShadowRenderPass first, GroomRenderPass second -- and neither
                // may own it: a tick advanced inside the strand pass would hand
                // the shadow pass last frame's, and a bound coat would cast from
                // the previous pose.
                RenderStreamPasses.Groom->BeginFrame();
            }
            if (SceneCompositePasses.Particle)
                SceneCompositePasses.Particle->SetOITEnabled(oitEnabled);
            if (RenderStreamPasses.Decal)
                RenderStreamPasses.Decal->SetOITEnabled(oitEnabled);
            if (SceneCompositePasses.OITPrepare)
            {
                SceneCompositePasses.OITPrepare->SetEnabled(oitEnabled);
                SceneCompositePasses.OITPrepare->SetHasContributors(hasOITContributors);
            }
            if (SceneCompositePasses.OITResolve)
            {
                SceneCompositePasses.OITResolve->SetEnabled(oitEnabled);
                SceneCompositePasses.OITResolve->SetHasContributors(hasOITContributors);
            }
        }
    }

    void Renderer3D::RenderPipeline::ApplyGlobalResources(Renderer3DData& data) const
    {
        OLO_PROFILE_FUNCTION();

        const auto& shaderRegistries = ShaderResourceRegistry::GetRegisteredRegistries();
        const auto& globalResources = data.GlobalResourceRegistry.GetBoundResources();

        for (const auto& shaderRegistryEntry : shaderRegistries)
        {
            auto* registry = shaderRegistryEntry.second;
            if (!registry)
            {
                continue;
            }

            for (const auto& [resourceName, resource] : globalResources)
            {
                if (registry->GetBindingInfo(resourceName) == nullptr || std::holds_alternative<std::monostate>(resource))
                {
                    continue;
                }

                registry->SetResource(resourceName, resource);
            }
        }
    }

    void Renderer3D::RenderPipeline::UploadExecutionState(Renderer3DData& data)
    {
        auto& profiler = RendererProfiler::GetInstance();
        // The world advances once per physical frame, in its primary view (ADR
        // 0026): the time accumulators and every simulation below step there,
        // anchored at that view's camera. A later view of the frame uploads and
        // binds what the primary view left, and steps nothing.
        const bool primaryView = Renderer3D::IsPrimaryViewFrame();
        if (primaryView)
            ++data.PhysicalFrame.Counters.WorldSimulationSteps;
        if (FrameCorePasses.Scene)
        {
            const auto& commandBucket = FrameCorePasses.Scene->GetCommandBucket();
            profiler.IncrementCounter(RendererProfiler::MetricType::CommandPackets, static_cast<u32>(commandBucket.GetCommandCount()));
        }

        ApplyGlobalResources(data);
        // Every buffer Init bound once, back on its slot before anything reads
        // it: a slot another buffer or test emptied in the meantime would
        // otherwise read as zeroes all frame (#446, #1511).
        Renderer3D::RebindPersistentBuffers();

        // GPU-pushable shader debug draws (issue #725). This is the seam where
        // the CPU-staged pushes become GPU-visible, and it has to be exactly
        // here: scene traversal (which is where CPU pushes come from) has
        // finished, and the render graph — which is where GPU pushes come from —
        // has not started. Doing it earlier drops that frame's CPU pushes; doing
        // it later would reset the counters the GPU had already appended to.
        if (RenderStreamPasses.ShaderDebugDraw)
        {
            // ObserverCameraNDC (issue #726, the line #725 left for it) is the
            // CULLING camera's NDC: a shader that computes something in the
            // space the cull ran in pushes it here and it lands correctly in the
            // observer's view. Identical to MainCameraNDC whenever nothing is
            // frozen, so the space stays an exact identity round-trip in the
            // normal case, exactly as #725 left it.
            // A8 seam, rasterizer flavour (#691): u_DebugViewProjection
            // feeds gl_Position, so without F every debug primitive would draw
            // vertically mirrored AND half of them would fall outside Vulkan's
            // [0,w] clip volume. The partner matrix must be the inverse of the
            // SAME adjusted matrix, or the observer-NDC -> world -> clip round
            // trip stops being the identity the comment above relies on — which
            // is why this pays for one extra 4x4 inverse per frame rather than
            // reusing PrepareFrame's GL-convention one. Identity on GL.
            const glm::mat4 debugVP = RHI::AdjustProjectionForBackend(data.View.ViewProjectionMatrix);
            const glm::mat4 debugCullVP = RHI::AdjustProjectionForBackend(data.View.CullViewProjectionMatrix);
            RenderStreamPasses.ShaderDebugDraw->SetCameraState(debugVP, glm::inverse(debugCullVP));
        }

        // The frozen frustum itself, as a wireframe box, pushed through the same
        // channel (issue #726). Deliberately here and not in the editor layer:
        // the frozen cut is a renderer-level fact, so the runtime and any
        // headless capture get the same picture the editor does. One push, so
        // the channel cannot overflow from this consumer.
        if (data.View.CullingCameraFrozen && data.Settings.ObserverCameraDrawFrustum)
        {
            Renderer3D::DrawFrustumWireframe(data.View.CullViewProjectionMatrix);
        }
        ShaderDebugDraw::BeginFrame();

        // Upload post-process settings to GPU
        {
            const auto& pp = data.PostProcess;
            auto& gpu = data.PostProcessGPU.PostProcessData;
            gpu.TonemapOperator = std::to_underlying(pp.Tonemap);
            gpu.Exposure = pp.Exposure;
            gpu.Gamma = pp.Gamma;
            gpu.BloomThreshold = pp.BloomThreshold;
            gpu.BloomIntensity = pp.BloomIntensity;
            gpu.VignetteIntensity = pp.VignetteIntensity;
            gpu.VignetteSmoothness = pp.VignetteSmoothness;
            gpu.ChromaticAberrationIntensity = pp.ChromaticAberrationIntensity;
            gpu.DOFFocusDistance = pp.DOFFocusDistance;
            gpu.DOFFocusRange = pp.DOFFocusRange;
            gpu.DOFBokehRadius = pp.DOFBokehRadius;
            gpu.MotionBlurStrength = pp.MotionBlurStrength;
            gpu.MotionBlurSamples = pp.MotionBlurSamples;
            // Deband dither: half an 8-bit LSB at the tonemap output breaks
            // FP16/R8/8-bit quantization interference on smooth gradients.
            gpu.DitherAmplitude = 0.5f / 255.0f;
            gpu.DitherOriginX = pp.DitherOrigin.x;
            gpu.DitherOriginY = pp.DitherOrigin.y;
            gpu.CameraNear = data.View.CameraNearClip;
            gpu.CameraFar = data.View.CameraFarClip;
            // Display output (#1353): the mapping for the mode the presenting
            // backend selected and the user's current luminances.
            {
                // The composition space's gamma is the one this tone map encodes
                // with; the display encode decodes with the same value. A view
                // that is not presented has no say in it.
                if (!pp.ComposeForSdr)
                    DisplayOutput::SetCompositionGamma(pp.Gamma);
                const DisplayMapping display = DisplayOutput::GetViewMapping(pp.ComposeForSdr);
                gpu.DisplayMode = std::to_underlying(display.Mode);
                gpu.DisplayPaperWhiteNits = display.PaperWhiteNits;
                gpu.DisplayUIWhiteNits = display.UIWhiteNits;
                gpu.DisplayPeakNits = display.PeakNits;
                gpu.DisplayMinNits = display.MinNits;
                // HDR: encode with exactly the sanitized gamma the display
                // encode decodes with, so the round trip is the identity even
                // for an out-of-range authored gamma. SDR keeps the raw value
                // it always had (its output is unchanged by #1353).
                if (display.IsHdr())
                    gpu.Gamma = DisplayOutput::GetCompositionGamma();
            }
            if (FrameCorePasses.Scene)
            {
                const auto& spec = FrameCorePasses.Scene->GetFramebufferSpecification();
                gpu.InverseScreenWidth = 1.0f / static_cast<f32>(spec.Width);
                gpu.InverseScreenHeight = 1.0f / static_cast<f32>(spec.Height);
            }
            data.PostProcessGPU.PostProcess->SetData(&gpu, PostProcessUBOData::GetSize());
        }

        // Upload DRS bounds so screen-space shaders can clamp UVs to the rendered region.
        {
            // An upscale preset owns the internal scale this frame: hold the
            // dynamic scale at 1.0 before anything reads the bounds
            // (RenderGraph::SetRenderScaleHeld).
            if (data.RGraph)
                data.RGraph->SetRenderScaleHeld(data.PostProcess.Upscale != UpscaleMode::Off);
            const glm::vec2 bounds = data.RGraph ? data.RGraph->GetRenderScaleBounds() : glm::vec2(1.0f);
            data.SceneEffectsGPU.DRSData.RenderScaleBounds = bounds;
            data.SceneEffectsGPU.DRS->SetData(&data.SceneEffectsGPU.DRSData, DRSUBOData::GetSize());
        }

        // The snow map a game published (issue #2165). Uploading does nothing
        // on a frame that changed nothing.
        const bool snowMapped = data.Scene.Snow.Surface.Enabled && data.Scene.SnowSurface && data.Scene.SnowSurface->Upload();
        CommandDispatch::SetSnowSurfaceTextures(snowMapped ? data.Scene.SnowSurface->GetStateHandle() : RHI::ResourceHandle{},
                                                snowMapped ? data.Scene.SnowSurface->GetRunHandle() : RHI::ResourceHandle{},
                                                snowMapped ? SnowRelief::GetTexture() : RHI::ResourceHandle{});

        // Upload snow settings to GPU
        if (data.Scene.Snow.Enabled || snowMapped)
        {
            const auto& snow = data.Scene.Snow;
            auto& gpu = data.SceneEffectsGPU.SnowData;
            gpu.CoverageParams = glm::vec4(snow.HeightStart, snow.HeightFull, snow.SlopeStart, snow.SlopeFull);
            gpu.AlbedoAndRoughness = glm::vec4(snow.Albedo, snow.Roughness);
            gpu.SSSColorAndIntensity = glm::vec4(snow.SSSColor, snow.SSSIntensity);
            gpu.SparkleParams = glm::vec4(snow.SparkleIntensity, snow.SparkleDensity, snow.SparkleScale, snow.NormalPerturbStrength);
            gpu.Flags = glm::vec4(1.0f, snow.WindDriftFactor, snowMapped ? 1.0f : 0.0f, snow.Enabled ? 1.0f : 0.0f);
            if (snowMapped)
                PackSnowSurface(gpu, snow.Surface, *data.Scene.SnowSurface, data.View.ProjectionMatrix,
                                static_cast<f32>(FrameCorePasses.Scene ? FrameCorePasses.Scene->GetFramebufferSpecification().Height : 0u),
                                data.Settings.SnowDetail);
            data.SceneEffectsGPU.Snow->SetData(&gpu, SnowUBOData::GetSize());

            // SSS blur parameters
            auto& sssGpu = data.SceneEffectsGPU.SSSData;
            sssGpu.BlurParams = glm::vec4(snow.SSSBlurRadius, snow.SSSBlurFalloff, 0.0f, 0.0f);
            sssGpu.Flags = glm::vec4(snow.SSSBlurEnabled ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f);
            if (FrameCorePasses.Scene)
            {
                const auto& spec = FrameCorePasses.Scene->GetFramebufferSpecification();
                sssGpu.BlurParams.z = static_cast<f32>(spec.Width);
                sssGpu.BlurParams.w = static_cast<f32>(spec.Height);
            }
            data.SceneEffectsGPU.SSS->SetData(&sssGpu, SSSUBOData::GetSize());
        }
        else
        {
            // Upload disabled state so shaders skip snow
            auto& gpu = data.SceneEffectsGPU.SnowData;
            gpu.Flags = glm::vec4(0.0f);
            data.SceneEffectsGPU.Snow->SetData(&gpu, SnowUBOData::GetSize());
        }

        // Upload fog & atmospheric scattering settings to GPU
        if (data.Scene.Fog.Enabled)
        {
            const auto& fog = data.Scene.Fog;
            auto& gpu = data.SceneEffectsGPU.FogData;
            // The froxel volume carries one transmittance for all colours.
            gpu.AirParams = fog.EnableVolumetric ? glm::vec4(1.0f, 1.0f, 1.0f, 0.0f) : fog.PackAirParams(data.Scene.FogAirLeft);
            gpu.DistanceParams = glm::vec4(fog.Start, fog.End, fog.HeightFalloff, fog.HeightOffset);
            gpu.RayleighColorAndMaxOpacity = glm::vec4(fog.RayleighColor, fog.MaxOpacity);
            // Derive sun direction from the scene's primary directional light
            // Guard against zero-length direction to prevent NaN from normalize
            glm::vec3 sunDir(0.0f, -1.0f, 0.0f);
            if (const f32 dirLen2 = glm::dot(data.Scene.PrimaryDirectionalLightDir, data.Scene.PrimaryDirectionalLightDir); std::isfinite(dirLen2) && dirLen2 > 1e-8f)
            {
                sunDir = glm::normalize(data.Scene.PrimaryDirectionalLightDir);
            }
            // Pack fog frame index into SunDirection.w (bare uniforms fail SPIR-V)
            // Wrap at 1024 to stay well within float32 integer-exact range
            gpu.SunDirection = glm::vec4(sunDir, static_cast<f32>(data.ViewClock.FogFrameIndex));
            data.ViewClock.FogFrameIndex = (data.ViewClock.FogFrameIndex + 1u) & 0x3FFu;
            gpu.Flags = glm::vec4(1.0f, static_cast<f32>(std::to_underlying(fog.Mode)),
                                  0.0f, // PackColour
                                  fog.EnableVolumetric ? 1.0f : 0.0f);
            // The colour: the computed sky's, or the authored one without it.
            gpu.PackColour(fog, data.Scene.Sky, data.Scene.FogLowSun);

            // Accumulate time for noise animation. Mockable dt (issue #974) —
            // a fog golden holds still / steps exactly with a mocked clock.
            // Sampled in a weather pause too, so its length is not owed afterwards.
            if (primaryView)
            {
                const f32 fogDt = SampleMockableDt(data.Clock.FogPrevTimeSeconds, 0.1f);
                data.Clock.FogTime += data.WeatherPaused ? 0.0f : fogDt;
            }

            const f32 effectiveNoiseIntensity = fog.EnableNoise ? fog.NoiseIntensity : 0.0f;
            gpu.NoiseParams = glm::vec4(fog.NoiseScale, fog.NoiseSpeed, effectiveNoiseIntensity, data.Clock.FogTime);
            gpu.VolumetricParams = glm::vec4(static_cast<f32>(fog.VolumetricSamples), fog.AbsorptionCoefficient,
                                             fog.LightShaftIntensity, fog.EnableLightShafts ? 1.0f : 0.0f);
            data.SceneEffectsGPU.Fog->SetData(&gpu, FogUBOData::GetSize());
        }
        else
        {
            auto& gpu = data.SceneEffectsGPU.FogData;
            gpu.Flags = glm::vec4(0.0f);
            data.SceneEffectsGPU.Fog->SetData(&gpu, FogUBOData::GetSize());
        }

        // Re-establish the binding-17 / binding-20 bindings every upload, for the
        // same reason the motion-blur UBO re-binds binding 8 below: the Fog and
        // FogVolumes UBOs are bound once in their constructor and then only ever
        // have their *contents* updated via SetData. The late post-process fog
        // pass (PostProcess_Fog.glsl, FogData @17 / FogVolumes @20) reads them
        // relying on that constructor bind — but deleting *any* buffer that GL
        // currently has bound at a slot reverts the slot to 0 (the standalone
        // FogRenderPass owns neither UBO and so can't rebind them itself). Across
        // a long process (e.g. the full test suite) that left binding 17 reading
        // an unbound buffer: zero fog params -> u_FogFlags.x == 0 -> the shader's
        // disabled early-out -> fog silently not applied, byte-identical with
        // fog OFF (issue #446). Re-binding here keeps the slot pinned to the
        // real UBO regardless of cross-frame / cross-test buffer churn.
        data.SceneEffectsGPU.Fog->Bind();

        // Upload fog volumes (collected by the scene). Camera-relative (issue
        // #429): the fog pass reconstructs an *absolute* world position (world
        // inverse-VP, see PrepareFrame), so each volume's world-space
        // WorldToLocal box transform consumes it directly — no shift here.
        data.SceneEffectsGPU.FogVolumes->SetData(&data.SceneEffectsGPU.FogVolumesData, FogVolumesUBOData::GetSize());
        data.SceneEffectsGPU.FogVolumes->Bind();

        // Invalidate the froxel fog's temporal history whenever the chain is
        // OFF — here, where the enable is decided, not downstream.
        //
        // The history is PASS state (VolumetricFogPass's scatter ping-pong) and
        // therefore outlives the scene. Its only invalidation site was
        // FogRenderPass::Execute's `else` branch, which is unreachable when fog
        // is off ENTIRELY: that pass does not run, so nothing clears the flag
        // and a valid history from the previous scene survives. The next frame
        // that turns fog back on then reprojects against another scene's fog
        // and blends toward the truth at the history weight (0.9), so several
        // frames read visibly wrong — thinner or thicker fog than the scene
        // actually has, converging slowly enough to look like a lighting bug
        // rather than a stale buffer.
        //
        // Found via issue #723: a new fog test left a valid history behind and
        // VolumetricFogVisualEvidenceTest's coloured glow dropped below its
        // threshold, while its fog-DISABLED baseline stayed bit-identical —
        // which is the signature of history, not of settings. The same defect
        // is reachable in a shipped game through a runtime scene switch
        // (docs/agent-rules/runtime-scene-switching.md).
        if (PostProcessPasses.VolumetricFog && !(data.Scene.Fog.Enabled && data.Scene.Fog.EnableVolumetric))
        {
            PostProcessPasses.VolumetricFog->UploadDisabledUBO();
        }

        // The systems the frame's wind blows through
        {
            // Mockable dt (issue #974) — the snow / ejecta / precipitation
            // updates below all ride it, so they freeze or step exactly with a
            // mocked clock. See SampleMockableDt. The wind itself is on the
            // scene's clock, the one the foliage sways on.
            const f32 dt = primaryView ? SampleMockableDt(data.Clock.WindPrevTimeSeconds, 0.1f) : 0.0f;
            // What lies, floats or was thrown up stands in a weather pause with what falls (#2281).
            const f32 weatherDt = data.WeatherPaused ? 0.0f : dt;

            // A scene published the frame's wind before anything read it
            // (Renderer3D::PublishWind). Only a caller that draws without a
            // scene has not, and it has no clock for the wind to move on.
            if (primaryView && !std::exchange(data.Clock.WindPublished, false))
                WindSystem::Update(data.Scene.Wind, data.View.ViewPos, data.Clock.WindTime, data.Clock.WindTime);
            WindSystem::BindWindTexture();

            // Publish disabled state too, so receivers and depth casters stop
            // sampling the previous frame's accumulated displacement.
            if (primaryView)
                SnowAccumulationSystem::Update(data.Scene.SnowAccumulation, data.View.ViewPos, Timestep(weatherDt));
            if (data.Scene.SnowAccumulation.Enabled)
            {
                SnowAccumulationSystem::BindSnowDepthTexture();
                CommandDispatch::SetSnowDepthTexture(SnowAccumulationSystem::GetSnowDepthTextureHandle());
            }

            // Boat / actor wake foam field (issue #967). Dispatched HERE, in
            // the same pre-graph block as the wind/snow computes, for two
            // reasons: the field must be written before the water shading that
            // samples it, and it is a PERSISTENT cross-frame texture — exactly
            // the resource the render graph's transient aliasing is wrong for
            // (docs/agent-rules/render-graph-transient-aliasing.md).
            //
            // Called unconditionally: Update()
            // itself handles the disabled case by dropping the queued splats
            // and marking the field for a clear, so a scene that turns wake off
            // cannot leave a frozen — rather than decayed — trail behind for
            // whenever it is turned back on.
            //
            // The window follows the VIEW position, so the field always covers
            // the water the camera can see; the boat is wherever it happens to
            // be inside it.
            // Mockable dt (see SampleMockableDt): Time::SetMockTime FREEZES the
            // decay, so a golden capture of a wake trail is deterministic and a
            // test can advance the field by an exact number of seconds. A
            // wall-clock dt would decay the field by however long the previous
            // frame happened to take, making every wake golden flaky.
            // Sampled in a weather pause too, so its length is not owed afterwards.
            const f32 wakePassed =
                primaryView ? SampleMockableDt(data.Clock.WaterDisturbancePrevTimeSeconds, 0.25f) : 0.0f;
            const f32 wakeDt = data.WeatherPaused ? 0.0f : wakePassed;
            // The same dispatch also advects the open-ocean foam channel
            // (issue #1034 §2.2) — same window, same lattice, same dt. It is
            // fed as a second settings block rather than folded into the first
            // because the two features gate independently, and the pass runs
            // when EITHER is on.
            if (primaryView)
                WaterDisturbanceSystem::Update(data.Scene.WaterDisturbance, data.Scene.WaterFoamAdvection,
                                               glm::vec2(data.View.ViewPos.x, data.View.ViewPos.z),
                                               Timestep(wakeDt));

            // Crest spray particles (issue #1034, §2.3). Driven from the same
            // block, on the same mockable dt as the field above, so a golden
            // capture of spray is reproducible for the reason the wake's is.
            // Called unconditionally: Update() drains particles already in
            // the air when spray is switched off, rather than deleting them
            // mid-arc.
            if (primaryView)
                WaterSpraySystem::Update(data.View.ViewPos, Timestep(wakeDt));

            // Boat / actor wake SHAPE (issue #968). No dispatch and no dt: the
            // records are plain CPU state that BoatWakeSystem rebuilt during the
            // tick, so all the render path does is hand the service this frame's
            // scene settings before CommandDispatch packs them into WaterUBO.
            // Forwarded unconditionally, including the disabled default, for the
            // same reason the disturbance settings are.
            WaterWakeSystem::SetSettings(data.Scene.WaterWakeShape);

            // Update snow ejecta particle simulation
            if (primaryView && data.Scene.SnowEjecta.Enabled)
            {
                SnowEjectaSystem::Update(data.Scene.SnowEjecta, Timestep(weatherDt));
            }

            // Update precipitation system (always run so disabled particles can drain)
            {
                // The frame's one wind, which has no speed while it is switched off.
                const auto published = WindSystem::GetGPUData();
                const glm::vec4 wind = published.TimeAndFlags.y > 0.5f ? published.DirectionAndSpeed : glm::vec4(1.0f, 0.0f, 0.0f, 0.0f);
                glm::vec3 windXZ = glm::vec3(wind.x, 0.0f, wind.z);
                f32 windXZLen = glm::length(windXZ);
                glm::vec3 windDir = (windXZLen > 1e-6f) ? (windXZ / windXZLen) : glm::vec3(1.0f, 0.0f, 0.0f);
                f32 windSpeed = wind.w;
                if (primaryView)
                    PrecipitationSystem::Update(data.Scene.Precipitation,
                                                PrecipitationView::FromMatrices(data.View.ViewPos, data.View.ViewMatrix, data.View.ProjectionMatrix), windDir, windSpeed, Timestep(dt), data.WeatherPaused);

                // Rain-impact ripples (issue #1034, §7.3) — the SKY half of the
                // gate. The water half was published by the scene; the two meet
                // in WaterRainRippleSystem, which is the only place that knows
                // both.
                //
                // Fed unconditionally, exactly like the disturbance settings
                // above, so switching the weather off actively drops the
                // stipple instead of freezing it.
                //
                // The SMOOTHED intensity, not `data.Scene.Precipitation.Intensity`:
                // the smoothed one is what the raindrops themselves are flying
                // at, so the surface dries as the shower thins out rather than
                // snapping dry a full drain-time before the last drop lands.
                //
                // Snow is excluded because a snowflake landing on water melts,
                // it does not ring. Rain, hail and sleet all strike hard enough.
                {
                    const bool rippleCapable =
                        data.Scene.Precipitation.Type != PrecipitationType::Snow;
                    WaterRainRippleSystem::SetPrecipitation(
                        rippleCapable, PrecipitationSystem::GetCurrentIntensity());
                }

                if (data.Scene.Precipitation.Enabled)
                {
                    glm::vec2 windDirScreen = glm::vec2(windDir.x, -windDir.z);
                    if (primaryView)
                        ScreenSpacePrecipitation::Update(data.Scene.Precipitation, PrecipitationSystem::GetCurrentIntensity(), windDirScreen, windSpeed, weatherDt);
                    PrecipitationSystem::UpdateScreenEffectsUBO(data.Scene.Precipitation, windDirScreen, data.Clock.FogTime);
                }

                // Heavy snow thickens the fog and hangs in it, known only now: the block above went up without it.
                if (data.Scene.Fog.Enabled)
                {
                    const auto& veil = PrecipitationSystem::GetVeil();
                    auto& gpu = data.SceneEffectsGPU.FogData;
                    if (veil.IsVisible() || gpu.SnowSheets.x > 0.0f || gpu.SnowSheets.y > 0.0f || gpu.SnowBanks.w > 0.0f)
                    {
                        gpu.SnowSheets = veil.GetSheets();
                        // The veil counts up the picture, the shader along the rows of its texture, and Vulkan's run down.
                        const f32 up = RHI::RenderTargetRowsAreBottomUp() ? 1.0f : -1.0f;
                        gpu.SnowScroll = veil.GetScroll() * glm::vec4(1.0f, up, 1.0f, up);
                        gpu.SnowBanks = veil.GetBanks() * glm::vec4(1.0f, 1.0f, up, 1.0f);
                        data.SceneEffectsGPU.Fog->SetData(&gpu, FogUBOData::GetSize());
                        data.SceneEffectsGPU.Fog->Bind();
                    }
                }
                else if (static bool told = false; !told && PrecipitationSystem::GetVeil().IsVisible())
                {
                    told = true;
                    OLO_CORE_WARN("The scene's StormVeil and StormHaze are drawn by the fog, which is switched off: a storm shows only its flakes.");
                }
            }
        }

        // Volumetric cloudscape (issue #633). EndScene call order
        // (Renderer3DFrameExecution.cpp): ConfigurePassesForFrame (fills the
        // pass's CloudscapeUBO snapshot) -> PopulateBlackboard (history
        // storage/sink) -> THIS -> BuildFrameGraph -> Execute. The UBO is
        // uploaded + bound HERE — before graph execution — because
        // CloudShadow_Generate.comp consumes UBO 53 and the noise samplers
        // 59/60/61 outside the graph.
        // Whether the cloud NOISE FIELD is actually usable this frame. The
        // volumetric shadow generator marches the same volumes the raymarch
        // does, so it has to fail safe on the same condition — and that
        // condition is NOT `data.Scene.Cloudscape.Enabled`, which stays true down the
        // generation-failed path below.
        bool cloudFieldReady = false;
        if (PostProcessPasses.Cloudscape && data.Scene.Cloudscape.Enabled)
        {
            if (CloudNoise::EnsureGenerated())
            {
                cloudFieldReady = true;
                const auto& cloudState = data.Scene.Cloudscape;

                // Advance the wind-advection accumulators (shared by the
                // raymarch and the cloud-shadow compute so both sample the
                // field at the same scroll position). Mockable dt (see
                // SampleMockableDt): Time::SetMockTime freezes the cloud field
                // for deterministic golden captures
                // (AtmosphereVisualEvidenceTest).
                if (primaryView)
                {
                    const f32 cloudPassed = SampleMockableDt(data.Clock.CloudPrevTimeSeconds, 0.1f);
                    const f32 cloudDt = data.WeatherPaused ? 0.0f : cloudPassed;
                    // The frame's one wind; the clouds drift at the authored
                    // speed even while the wind near the ground is switched off.
                    const auto published = WindSystem::GetGPUData();
                    const glm::vec4 cloudWind = published.TimeAndFlags.y > 0.5f ? published.DirectionAndSpeed
                                                                                : glm::vec4(data.Scene.Wind.Direction, data.Scene.Wind.Speed);
                    const glm::vec2 cloudWindXZ(cloudWind.x, cloudWind.z);
                    if (const f32 cloudWindLen = glm::length(cloudWindXZ); cloudWindLen > 1e-6f)
                    {
                        data.Clock.CloudWindOffset += (cloudWindXZ / cloudWindLen) *
                                                      (cloudWind.w * cloudState.WindAnimationScale * cloudDt);
                    }
                    data.Clock.CloudTime += cloudDt;
                }
                // Wrap at 1024 to stay well within float32 integer-exact
                // range (the raymarch reads Misc.y as f32 — same rationale
                // as the fog frame index above).
                data.ViewClock.CloudFrameIndex = (data.ViewClock.CloudFrameIndex + 1u) & 0x3FFu;

                // Weather map: scene-authored override or the procedural default.
                const RHI::ResourceHandle weatherMapID = cloudState.WeatherMapTextureID.IsValid()
                                                             ? cloudState.WeatherMapTextureID
                                                             : CloudNoise::GetDefaultWeatherMapTexture();
                // Noise ids are handed over here (not in ConfigurePassesForFrame)
                // because on the first enabled frame EnsureGenerated() has only
                // just run — the getters returned 0 before this point.
                PostProcessPasses.Cloudscape->SetNoiseTextures(CloudNoise::GetBaseNoiseTexture(),
                                                               CloudNoise::GetDetailNoiseTexture(),
                                                               weatherMapID);
                // History AFTER PopulateBlackboard: an acquire there may have
                // (re)created the texture this frame, so the id handed to the
                // pass must be read post-populate.
                const RegistryHistoryView cloudsHistory = LookUpHistory(data.RGraph.get(), kCloudsHistoryKey);
                PostProcessPasses.Cloudscape->SetHistory(cloudsHistory.Texture, cloudsHistory.Valid);

                PostProcessPasses.Cloudscape->UploadAndBindUBO();

                // PUBLISHED-GLOBAL: staged here at pipeline level for the Cloudscape
                // pass, whose program is not bound yet (only its UBO is), so the
                // seam's IsBoundProgramBindless() fork is meaningless — publish does
                // both (issue #691).
                //
                // The two noise volumes are CloudNoise-owned and never pooled
                // (Persistent); the weather map is FrameTransient because it can
                // come from the graph, and a Persistent view of a pooled target
                // memoises an offset the planner may invalidate next frame.
                HeapBinding::PublishTextureOffsetAndBind(ShaderBindingLayout::TEX_CLOUD_BASE_NOISE,
                                                         CloudNoise::GetBaseNoiseTexture(),
                                                         RHI::HeapSlotLifetime::Persistent);
                HeapBinding::PublishTextureOffsetAndBind(ShaderBindingLayout::TEX_CLOUD_DETAIL_NOISE,
                                                         CloudNoise::GetDetailNoiseTexture(),
                                                         RHI::HeapSlotLifetime::Persistent);
                HeapBinding::PublishTextureOffsetAndBind(ShaderBindingLayout::TEX_CLOUD_WEATHER_MAP, weatherMapID,
                                                         RHI::HeapSlotLifetime::FrameTransient);
                HeapBinding::FlushOffsets();

                if (cloudState.CastShadows)
                {
                    // data.View.ViewPos IS the absolute world camera position (the
                    // render origin is derived FROM it in PrepareFrame and
                    // only the camera-UBO copy is made relative), so hand it
                    // to the shadow map directly — the cloud field lives in
                    // absolute world space (issue #429).
                    CloudShadowMap::Update(cloudState, data.View.ViewPos);
                    // Publish for the PBR mesh dispatch bind at
                    // TEX_CLOUD_SHADOW (62); CommandDispatch::ResetState()
                    // zeroed it in PrepareFrame (same lifecycle as the snow
                    // depth id above).
                    CommandDispatch::SetCloudShadowTexture(CloudShadowMap::GetTextureHandle());
                }
            }
            else
            {
                // Noise generation failed (latched): the pass was already
                // declared enabled for this frame, so fail safe by forcing
                // the UBO's enabled lane off — the cloud shaders early-out
                // instead of sampling unbound noise volumes.
                PostProcessPasses.Cloudscape->UploadDisabledUBO();
            }
        }

        // Volumetric shadow map (issue #723), phase 1 of 2 — CPU only. Fits
        // both cascades to this frame's media. It runs unconditionally because
        // the FOG cascade does not depend on the cloudscape at all, and it must
        // run BEFORE the atmosphere UBO is filled below: that UBO is where the
        // generator reads its transforms from.
        {
            // The fog scatter shades with -sunDir (FogCommon's u_FogSunDirection
            // is the sun's TRAVEL direction), so the cascade is fitted toward
            // the light: the negated travel direction.
            glm::vec3 fogTowardLight(0.0f, 1.0f, 0.0f);
            if (const f32 dirLen2 = glm::dot(data.Scene.PrimaryDirectionalLightDir, data.Scene.PrimaryDirectionalLightDir);
                std::isfinite(dirLen2) && dirLen2 > 1e-8f)
            {
                fogTowardLight = -glm::normalize(data.Scene.PrimaryDirectionalLightDir);
            }
            VolumetricShadowMap::PrepareFrame(data.Scene.Cloudscape, data.Scene.Fog, data.SceneEffectsGPU.FogVolumesData,
                                              data.View.ViewPos, Renderer3D::GetRenderOrigin(), fogTowardLight,
                                              cloudFieldReady);
        }

        // Surface weather response + volumetric-shadow transforms
        // (AtmosphereShadingUBO, binding 54) — ALWAYS uploaded: the weather
        // director's global wetness signal applies with or without clouds, and
        // a zeroed upload is the canonical "everything off" state the PBR
        // surface shaders gate on.
        if (AtmosphereShadingUBO)
        {
            UBOStructures::AtmosphereShadingUBO atmosphere{};
            atmosphere.Params0.x = data.Scene.Cloudscape.SurfaceWetness;

            // Volumetric shadow cascades (issue #723). Uploaded even when both
            // are disabled: the per-cascade enable lane is what the sampler and
            // the generator gate on, so a zeroed upload is the "no volumetric
            // shadowing" state rather than a stale transform nobody clears.
            atmosphere.VsmVolume = glm::vec4(static_cast<f32>(VolumetricShadowMap::kSlicesPerCascade),
                                             static_cast<f32>(VolumetricShadowMap::kCascadeCount),
                                             1.0f / static_cast<f32>(VolumetricShadowMap::kVolumeDepth),
                                             static_cast<f32>(VolumetricShadowMap::kResolution));
            for (u32 cascade = 0; cascade < UBOStructures::AtmosphereShadingUBO::kVsmCascades; ++cascade)
            {
                const auto& state =
                    VolumetricShadowMap::GetCascade(static_cast<VolumetricShadowMap::Cascade>(cascade));
                atmosphere.RelWorldToVsmTex[cascade] = state.RelWorldToTex;
                atmosphere.VsmTexToAbsWorld[cascade] = state.TexToAbsWorld;
                atmosphere.VsmParams[cascade] = glm::vec4(state.Enabled ? 1.0f : 0.0f, state.Strength,
                                                          state.StepLength, 0.0f);
            }
            const bool cloudShadowActive = data.Scene.Cloudscape.Enabled &&
                                           data.Scene.Cloudscape.CastShadows &&
                                           CloudShadowMap::IsReady();
            if (cloudShadowActive)
            {
                // SPACE CONTRACT (AtmosphereShading.glsl): consumers pass
                // RENDER-RELATIVE positions (mesh v_WorldPos / froxel relPos,
                // issue #429), so the map center — absolute world, where the
                // shadow compute marches the field — must be shifted by the
                // render origin before upload.
                const glm::vec3& renderOrigin = Renderer3D::GetRenderOrigin();
                const glm::vec2 shadowCenter = CloudShadowMap::GetCenter() -
                                               glm::vec2(renderOrigin.x, renderOrigin.z);
                const f32 shadowWorldSize = CloudShadowMap::GetWorldSize();
                atmosphere.Params0.y = data.Scene.Cloudscape.ShadowStrength;
                atmosphere.Params0.z = 1.0f;
                atmosphere.Params1 = glm::vec4(shadowCenter, shadowWorldSize,
                                               shadowWorldSize > 0.0f ? 1.0f / shadowWorldSize : 0.0f);
            }
            // Shade between mountains (issue #2173), for the light that is up: at night
            // the moon stands behind ridges too.
            {
                MountainShadeMap::SetQuality(data.Settings.MountainShade);
                const f32 elapsed = SampleMockableDt(data.Clock.MountainShadePrevTimeSeconds, 0.5f);
                MountainShadeMap::Update(-data.Scene.PrimaryDirectionalLightDir, primaryView ? elapsed : 0.0f);
                const auto lanes = MountainShadeMap::GetLanes(Renderer3D::GetRenderOrigin());
                atmosphere.MountainShade = lanes.Params;
                atmosphere.MountainShadeNear = lanes.Near;
                atmosphere.MountainShadeWide = lanes.Wide;
                atmosphere.MountainShadeHeight = lanes.Height;
                CommandDispatch::SetMountainShadeTexture(MountainShadeMap::GetTextureHandle());
            }
            AtmosphereShadingUBO->SetData(&atmosphere, UBOStructures::AtmosphereShadingUBO::GetSize());
            // Re-establish the binding-54 slot every upload — same rationale
            // as the binding-17 fog re-bind above: consumers rely on a
            // persistent glBindBufferBase, and any transient UBO created on
            // this slot (then destroyed) reverts it to 0.
            AtmosphereShadingUBO->Bind();

            // Volumetric shadow map, phase 2 of 2 — the dispatch, which reads
            // the transforms just uploaded above plus the cloud field (UBO 53 +
            // samplers 59/60/61) and the fog fields (UBOs 17/20), all bound
            // earlier in this function. Ordering is the contract, not a
            // preference: run this before the UBO upload and the generator
            // marches last frame's cascade boxes.
            VolumetricShadowMap::Dispatch();
        }

        // Upload motion blur / inverse VP matrices (needed by motion blur AND fog depth reconstruction
        // AND the deferred lighting pass, which reconstructs world-space position from G-Buffer depth
        // AND TAA for camera-only velocity reprojection in Forward / Forward+
        // AND the cloudscape raymarch/resolve ray reconstruction).
        if (data.PostProcess.MotionBlurEnabled || data.Frame.EngineTAAWanted || data.Scene.Fog.Enabled ||
            data.Scene.Cloudscape.Enabled || data.Settings.Path == RenderingPath::Deferred)
        {
            auto& mb = data.PostProcessGPU.MotionBlurData;
            // A8 projection seam, SHADER-RECONSTRUCTION flavour: every consumer
            // of this block feeds it GL-shaped `vec3(uv*2-1, depth*2-1)` input
            // (motion blur, fog, deferred world reconstruction, TAA, cloud
            // rays), so on Vulkan the inverse is recomputed from the ROW-flipped
            // forward matrix — never the rasterizer (z-remapped) one, and never
            // by flipping an existing inverse. Identity on GL (bit-identical to
            // data.View.InverseViewProjectionMatrix there).
            mb.InverseViewProjection = RHI::AdjustedInverseForShaderReconstruction(data.View.ViewProjectionMatrix);
            mb.PrevViewProjection = RHI::AdjustProjectionForShaderReconstruction(data.View.PrevViewProjectionMatrix);
            // Their jitters, which TAA's and motion blur's camera-velocity
            // reconstruction takes out as the velocity writers do (#1552). The
            // reconstruction flavour agrees with the uploaded one on .xy.
            mb.JitterUV = glm::vec4(data.View.CurrJitterUV, data.View.PrevJitterUV);
            data.PostProcessGPU.MotionBlur->SetData(&mb, MotionBlurUBOData::GetSize());
            // Bound here as well, but no reader may count on it: binding 8 is
            // pass-scoped (it has another tenant, the Gaussian-splat sort
            // block), and every pass whose shader declares these matrices
            // calls Renderer3D::BindMotionMatrices before it draws; the scene
            // buckets get it from CommandDispatch::BindSceneResources (#1687).
            // A reader that skips that reads whatever ran before it: zero
            // matrices, broken world-position reconstruction, silently wrong
            // deferred frames.
            data.PostProcessGPU.MotionBlur->Bind();
        }
    }

    // ------------------------------------------------------------------
    // Declaration configuration (issue #1333)
    // ------------------------------------------------------------------
    // This replaces a fingerprint assembled by hand, input by input, where a
    // declaration input had to be remembered once where it was read and again
    // where it was hashed. It was forgotten often enough to be a bug class:
    // SSR's enable, the IBL identities, the ray-traced shadow technique, the
    // ReSTIR history planes, the four bucket-gated stream passes (#1315),
    // precipitation, the GTAO denoise gate and the display size under FSR1 all
    // shipped missing from it at one point. Now the pipeline-level inputs are
    // the fields of FrameGraphDeclarationConfig, whose key is generated from
    // the same list, and every pass contributes its own inputs through
    // RenderGraphNode::AppendDeclarationInputs, walked over EVERY pass the
    // pipeline owns rather than over a list of the ones someone thought of.
    FrameGraphDeclarationConfig Renderer3D::RenderPipeline::CaptureDeclarationConfig(const Renderer3DData& data,
                                                                                     TArray<u64>* passKeys) const
    {
        OLO_PROFILE_FUNCTION();

        FrameGraphDeclarationConfig config;

        if (data.RGraph)
        {
            config.TopologyGeneration = data.RGraph->GetTopologyGeneration();
            config.DisplayWidth = data.RGraph->GetPhysicalWidth();
            config.DisplayHeight = data.RGraph->GetPhysicalHeight();
            config.TemporalHistoryValidity = data.RGraph->GetTemporalHistoryRegistry().ComputeValidityKey();
        }
        if (FrameCorePasses.Scene)
        {
            const auto& sceneSpec = FrameCorePasses.Scene->GetFramebufferSpecification();
            config.SceneBandWidth = sceneSpec.Width;
            config.SceneBandHeight = sceneSpec.Height;
        }

        config.Path = data.Settings.Path;
        // The G-Buffer OBJECT, not the MSAA setting: PopulateBlackboard sizes
        // and samples its declarations from what the G-Buffer is, and the two
        // disagree for the frame between a settings change and EnsureGBuffer.
        if (data.Settings.Path == RenderingPath::Deferred && FrameCorePasses.Scene)
        {
            if (const auto& gbuffer = FrameCorePasses.Scene->GetGBuffer())
            {
                config.GBufferWidth = gbuffer->GetWidth();
                config.GBufferHeight = gbuffer->GetHeight();
                config.GBufferSamples = gbuffer->GetSampleCount();
            }
        }
        // The same answer the passes were handed: no OIT targets where the RGBA32F
        // accumulator cannot be blended (#1468).
        config.OITEnabled = WeightedBlendedOITIsActive(data.Settings.OITEnabled, RenderCommand::GetRendererAPI());
        // The technique the graph was BUILT for (#771), not the requested one:
        // only the built one has a pass registered to write AOBuffer.
        config.GraphAOTechnique = data.ActiveGraphAOTechnique;

        config.ShadowResolution = data.Shadow->GetResolution();
        config.ShadowAtlasResolution = data.Shadow->GetAtlasResolution();
        config.ShadowCSM = data.Shadow->GetCSMHandle();
        config.ShadowAtlas = data.Shadow->GetAtlasHandle();
        config.ShadowCSMRaw = data.Shadow->GetCSMRawHandle();
        config.ShadowAtlasRaw = data.Shadow->GetAtlasRawHandle();

        config.IrradianceMap = data.Scene.GlobalIrradianceMapID;
        config.PrefilterMap = data.Scene.GlobalPrefilterMapID;
        config.BRDFLut = data.Scene.GlobalBRDFLutMapID;
        config.VolumetricShadowVolume = VolumetricShadowMap::GetTextureHandle();

        const auto& post = data.PostProcess;
        config.SSAOEnabled = post.SSAOEnabled;
        config.GTAOEnabled = post.GTAOEnabled;
        config.SSGIHalfResolution = post.SSGIHalfResolution;
        config.Upscale = post.Upscale;
        config.TemporalUpscaleActive = data.View.TemporalUpscaleActive;
        config.DOFEnabled = post.DOFEnabled;
        config.MotionBlurEnabled = post.MotionBlurEnabled;
        config.EngineTAA = TemporalUpscalePolicy::ShouldRunEngineTAA(data.Frame.EngineTAAWanted, data.View.TemporalUpscaleActive);
        config.CloudscapeEnabled = data.Scene.Cloudscape.Enabled;
        config.PrecipitationScreenEffects = PrecipitationScreenEffectsEnabled(data);
        config.FogEnabled = data.Scene.Fog.Enabled;
        config.ChromaticAberrationEnabled = post.ChromaticAberrationEnabled;
        config.ColorGradingEnabled = post.ColorGradingEnabled;
        config.LateSharpen = TemporalUpscalePolicy::ShouldRunLateSharpen(post.CASEnabled, post.Upscale, data.View.TemporalUpscaleActive);
        config.VignetteEnabled = post.VignetteEnabled;
        config.FXAAEnabled = post.FXAAEnabled;
        config.SkinDiffusionEnabled = SkinDiffusionRunsThisFrame(data.Scene.SkinDiffusion, data.Settings.Path, post.MaterialDebug,
                                                                 static_cast<i32>(data.Settings.Deferred.DebugChannel),
                                                                 post.LightingDebugTap,
                                                                 Renderer3D::GetSkinProfileTable().AnyAssignedSlotDiffuses());
        config.SelectionOutlineActive = data.EnableSelectionOutline && !data.Frame.SelectionOutlineEntityIDs.IsEmpty();
        config.OverdrawDebugView = post.OverdrawDebugView;
        config.ColorBlind = Accessibility::Get().ColorBlind;
        // What the presenting backend selected (VulkanContext publishes it after
        // every swapchain (re)creation; GL never leaves SDR).
        config.HdrPostChain = DisplayOutput::GetViewMapping(post.ComposeForSdr).IsHdr();

        RGDeclarationKey passStates;
        if (passKeys)
            passKeys->Reset();
        ForEachPass([&passStates, passKeys](const auto& pass)
                    {
                        RGDeclarationKey passKey;
                        passKey.Add(static_cast<bool>(pass));
                        if (pass)
                        {
                            if (pass->IsEnableADeclarationInput())
                                passKey.Add(pass->IsEnabled());
                            passKey.Add(pass->IsReadyForExecution());
                            pass->AppendDeclarationInputs(passKey);
                        }
                        if (passKeys)
                            passKeys->Add(passKey.Get());
                        passStates.Add(passKey.Get()); });
        // A negative control for #1349, never a behaviour: with the fault on,
        // no pass-level declaration input reaches the key, which is the #1315
        // class of bad cache invalidation re-created on purpose.
        config.PassStates = Levers::FaultStaleDeclarationKey() ? 0u : passStates.Get();

        return config;
    }

    // Everything that changes a declaration input as a SIDE EFFECT of
    // preparing the frame, run before the configuration is captured so the
    // capture sees the frame's final values. Both of these used to run inside
    // PopulateBlackboard, where they moved an input after it had been hashed:
    //
    //  * the FSR1 scene-band resize ran after the build key had been computed
    //    from the pre-resize size, so the two cache layers were keyed on
    //    different values for the same frame;
    //  * a history-storage resize clears the history's valid flag, but the flag
    //    had already been hashed as true. FlushExtractions set it true again by
    //    the end of the frame, the next frame reproduced the cached key, and
    //    TAA ran without its history until something unrelated moved.
    void Renderer3D::RenderPipeline::PrepareDeclarationInputs(Renderer3DData& data)
    {
        OLO_PROFILE_FUNCTION();

        if (!data.RGraph)
            return;

        auto& graph = *data.RGraph;

        // FSR1 render-scale (#480): size the scene band below display res.
        // When an FSR1 upscale preset is active, resize the Scene pass (and its
        // G-buffer, which SceneRenderPass::ResizeFramebuffer keeps in lockstep)
        // plus every scene-band consumer to the reduced render resolution. This
        // cascades to SceneColor / SceneDepth / SceneNormals / Velocity and the
        // screen-space band (all derive from the Scene pass spec); EASU then
        // upscales the result to full display res while the post chain stays
        // full. Guarded on a real size change so steady-state frames never
        // reallocate. The display size comes from the graph's physical size,
        // which this reduced scene resize does not touch.
        if (FrameCorePasses.Scene)
        {
            const u32 displayW = graph.GetPhysicalWidth();
            const u32 displayH = graph.GetPhysicalHeight();
            if (displayW > 0u && displayH > 0u)
            {
                const f32 renderScale = UpscaleModeToRenderScale(data.PostProcess.Upscale);
                const u32 sceneW = std::max(1u, static_cast<u32>(glm::floor(static_cast<f32>(displayW) * renderScale)));
                const u32 sceneH = std::max(1u, static_cast<u32>(glm::floor(static_cast<f32>(displayH) * renderScale)));
                if (const auto& curSpec = FrameCorePasses.Scene->GetFramebufferSpecification();
                    curSpec.Width != sceneW || curSpec.Height != sceneH)
                {
                    FrameCorePasses.Scene->ResizeFramebuffer(sceneW, sceneH);
                    if (SceneCompositePasses.SSAO)
                        SceneCompositePasses.SSAO->ResizeFramebuffer(sceneW, sceneH);
                    if (SceneCompositePasses.GTAO)
                        SceneCompositePasses.GTAO->ResizeFramebuffer(sceneW, sceneH);
                    if (SceneCompositePasses.SphereProxyAO)
                        SceneCompositePasses.SphereProxyAO->ResizeFramebuffer(sceneW, sceneH);
                    if (SceneCompositePasses.RayTracedShadow)
                        SceneCompositePasses.RayTracedShadow->ResizeFramebuffer(sceneW, sceneH);
                    if (SceneCompositePasses.ReSTIRDI)
                        SceneCompositePasses.ReSTIRDI->ResizeFramebuffer(sceneW, sceneH);
                    if (SceneCompositePasses.ReSTIRPT)
                        SceneCompositePasses.ReSTIRPT->ResizeFramebuffer(sceneW, sceneH);
                    if (SceneCompositePasses.ReSTIRGI)
                        SceneCompositePasses.ReSTIRGI->ResizeFramebuffer(sceneW, sceneH);
                    if (RenderStreamPasses.FluidIntermediates)
                        RenderStreamPasses.FluidIntermediates->ResizeFramebuffer(sceneW, sceneH);

                    // The scene-band size just changed WITHOUT a window/viewport
                    // resize (a runtime FSR1 Upscale-mode toggle), so the
                    // transient pool now holds stale-size framebuffers/textures
                    // that the alias-group resolver could hand to a downstream
                    // pass for the first frames after the transition, rendering
                    // black (issue #563). Route through the graph's node-resize
                    // eviction chokepoint, as RenderGraph::Resize does.
                    graph.NotifyNodeFramebufferResized();

                    // A render-scale change, raised as RenderGraph::SetRenderScale
                    // raises it for a dynamic scale (#1348). The scene-band
                    // histories are resized anyway (DescriptorChanged); TAA's is
                    // display-sized, kept its lineage through every preset
                    // toggle, and blended a history accumulated at another scale,
                    // whose jitter offsets were other texels, into the first
                    // upscaled frames.
                    (void)graph.InvalidateTemporalHistories(TemporalHistoryInvalidationCause::DynamicResolutionChanged);

                    // A physical resize also clears each resized framebuffer's
                    // render viewport, which is where a dynamic render scale
                    // lives. RenderGraph::Resize re-applies it; this path did
                    // not, so an Upscale -> Off switch under a scale below 1.0
                    // drew the scene full-size while every other pass kept the
                    // reduced corner (found by #1526's sub-scale capture test).
                    // Re-applying an unchanged scale invalidates no history.
                    if (graph.GetRenderScale() < 1.0f)
                        graph.SetRenderScale(graph.GetRenderScale());
                }
            }
        }
    }

    namespace
    {
        // Labels present in only one of two sorted digest lists, or present in
        // both with different digests. Capped: this names a culprit, it is not
        // a dump.
        [[nodiscard]] std::string DescribePlanDifferences(const std::vector<RenderGraph::PlanDigestEntry>& before,
                                                          const std::vector<RenderGraph::PlanDigestEntry>& after)
        {
            constexpr sizet kMaxNamed = 16u;
            std::string out;
            sizet named = 0u;
            sizet total = 0u;
            const auto note = [&out, &named, &total](std::string_view label)
            {
                ++total;
                if (named >= kMaxNamed)
                    return;
                if (!out.empty())
                    out += ',';
                out += label;
                ++named;
            };

            auto a = before.begin();
            auto b = after.begin();
            while (a != before.end() || b != after.end())
            {
                if (b == after.end() || (a != before.end() && a->Label < b->Label))
                {
                    note(a->Label);
                    ++a;
                }
                else if (a == before.end() || b->Label < a->Label)
                {
                    note(b->Label);
                    ++b;
                }
                else
                {
                    if (a->Digest != b->Digest)
                        note(a->Label);
                    ++a;
                    ++b;
                }
            }
            if (total > named)
                out += fmt::format(",(+{} more)", total - named);
            return out;
        }
    } // namespace

    // The external lineages (#1348): ReSTIR PT's path records and the froxel
    // fog's scatter volume live in their passes, and the registry decides
    // whether they still describe the frame about to render. Begun after the
    // frame is compiled, so every invalidation the frame raised (a resize, a
    // render-scale change, a populate release) is seen this frame rather
    // than the next; ended after it executed, so a pass that did not run
    // breaks its lineage instead of aging it.
    void Renderer3D::RenderPipeline::BeginExternalLineages(Renderer3DData& data)
    {
        if (!data.RGraph)
            return;
        auto& graph = *data.RGraph;
        const auto& sceneSpec = FrameCorePasses.Scene ? FrameCorePasses.Scene->GetFramebufferSpecification()
                                                      : FramebufferSpecification{};
        const bool sized = sceneSpec.Width > 0u && sceneSpec.Height > 0u;

        if (SceneCompositePasses.ReSTIRPT)
        {
            if (data.PostProcess.ReSTIRPT.Enabled && sized)
            {
                // ReSTIR DI's dependencies, for DI's reasons (unjittered,
                // reprojected, gated per pixel). Its receiver test compares a
                // normal and a roughness, which a cut to a similar surface
                // passes, so before the registry a cut never reached it.
                TemporalHistoryDescriptor descriptor;
                descriptor.Width = sceneSpec.Width;
                descriptor.Height = sceneSpec.Height;
                descriptor.Format = ImageFormat::RGBA32F;
                descriptor.LayoutVersion = ReSTIR::PT::kLayoutVersion;
                SceneCompositePasses.ReSTIRPT->SetLineageContinues(graph.BeginTemporalLineage(
                    kReSTIRPTLineageKey, descriptor, kReSTIRDIHistoryDependencies, "ReSTIRPTPathRecords"));
            }
            else
            {
                (void)graph.ReleaseTemporalHistory(kReSTIRPTLineageKey, TemporalHistoryInvalidationCause::FeatureToggled);
            }
        }

        if (PostProcessPasses.VolumetricFog)
        {
            if (data.Scene.Fog.Enabled && data.Scene.Fog.EnableVolumetric && sized)
            {
                TemporalHistoryDescriptor descriptor;
                descriptor.Width = sceneSpec.Width;
                descriptor.Height = sceneSpec.Height;
                descriptor.Format = ImageFormat::RGBA16F;
                descriptor.LayoutVersion = 1u;
                PostProcessPasses.VolumetricFog->SetLineageContinues(graph.BeginTemporalLineage(
                    kVolumetricFogLineageKey, descriptor, kReSTIRDIHistoryDependencies, "VolumetricFogScatter"));
            }
            else
            {
                (void)graph.ReleaseTemporalHistory(kVolumetricFogLineageKey,
                                                   TemporalHistoryInvalidationCause::FeatureToggled);
            }
        }
    }

    void Renderer3D::RenderPipeline::EndExternalLineages(Renderer3DData& data)
    {
        if (!data.RGraph)
            return;
        auto& graph = *data.RGraph;
        const TemporalHistoryRegistry& registry = graph.GetTemporalHistoryRegistry();
        if (SceneCompositePasses.ReSTIRPT && registry.IsCurrent(registry.Find(kReSTIRPTLineageKey)) &&
            data.PostProcess.ReSTIRPT.Enabled)
        {
            graph.EndTemporalLineage(kReSTIRPTLineageKey, SceneCompositePasses.ReSTIRPT->ProducedRecordsThisFrame());
        }
        if (PostProcessPasses.VolumetricFog && registry.IsCurrent(registry.Find(kVolumetricFogLineageKey)) &&
            data.Scene.Fog.Enabled && data.Scene.Fog.EnableVolumetric)
        {
            graph.EndTemporalLineage(kVolumetricFogLineageKey, PostProcessPasses.VolumetricFog->RanThisFrame());
        }
    }

    void Renderer3D::RenderPipeline::CompileFrameGraph(Renderer3DData& data, const bool forExecution)
    {
        OLO_PROFILE_FUNCTION();

        if (!data.RGraph)
            return;

        auto& graph = *data.RGraph;

        PrepareDeclarationInputs(data);

        // THE configuration for this frame. Both cache layers are keyed on it,
        // PopulateBlackboard reads its gates from it, and it is stored on the
        // blackboard for Setup() to read, so no part of the compile can see a
        // different configuration than the one the cache was keyed on.
        TArray<u64> passKeys;
        const FrameGraphDeclarationConfig config = CaptureDeclarationConfig(data, &passKeys);
        const u64 key = config.ComputeKey();

        // The PSO precache's selected configuration (#1345): the inputs that
        // change which attachment formats and sample counts the passes draw
        // into, and whether the upscaler's passes run at all. The resolution
        // is not one of them — viewport and scissor are dynamic state.
        RenderCommand::SetPipelineConfigurationTag(MakePipelineConfigurationTag(
            ToToken(config.Path), config.GBufferSamples, config.Upscale == UpscaleMode::Off ? "native" : "upscaled",
            config.TemporalUpscaleActive, config.OITEnabled));

        // History validity is keyed, generations are not; bring the sinks up to
        // the generations this configuration was captured against, so a cached
        // frame can still hand its extraction to a history that was invalidated
        // again while it was already invalid.
        graph.RefreshHistorySinkTokens();

        // A frame the cache would serve. Under verify mode it is rebuilt
        // anyway, and the rebuilt plan must match the cached one.
        const bool cacheWouldHit = m_HasValidBlackboardCache && key == m_BlackboardFingerprint &&
                                   graph.HasValidBuildFrameGraphCache(key);
        const bool verify = cacheWouldHit && Levers::VerifyDeclarationCache();
        if (verify)
        {
            InvalidateBlackboardCache();
            graph.InvalidateBuildFrameGraphCache();
        }

        const u64 compilesBefore = graph.GetBuildCacheCounters().Compiles;
        const auto start = std::chrono::steady_clock::now();
        {
            OLO_PERF_SCOPE_AUTO("Renderer3D::PopulateBlackboard");
            PopulateBlackboard(data, config);
        }
        if (forExecution)
        {
            OLO_PERF_SCOPE_AUTO("Renderer3D::UploadExecutionState");
            UploadExecutionState(data);
        }
        graph.BuildFrameGraph(key);
        const f64 micros = std::chrono::duration<f64, std::micro>(std::chrono::steady_clock::now() - start).count();
        const bool compiled = graph.GetBuildCacheCounters().Compiles != compilesBefore;

        // What the passes of this plan draw, into what (#1669): requested by
        // the backend before the frame executes. After the timing above, so
        // the declaration cache's own cost stays what it measures.
        CollectAndPublishDeclaredDraws(graph);

        auto& stats = m_DeclarationStats;
        ++stats.Frames;
        if (!compiled)
        {
            ++stats.CacheHits;
            stats.LastCacheHitMicros = micros;
            stats.CacheHitMicrosTotal += micros;
            return;
        }

        std::vector<RenderGraph::PlanDigestEntry> entries;
        const auto digestStart = std::chrono::steady_clock::now();
        const u64 digest = graph.ComputeCompiledPlanDigest(&entries);
        stats.DigestMicrosTotal +=
            std::chrono::duration<f64, std::micro>(std::chrono::steady_clock::now() - digestStart).count();

        if (verify)
        {
            ++stats.CacheHits;
            ++stats.VerifiedHits;
            if (m_HasCompiledConfig && digest != m_CompiledPlanDigest)
            {
                ++stats.StaleCacheDetections;
                std::string detail = DescribePlanDifferences(m_CompiledPlanEntries, entries);
                if (detail != stats.LastStaleCacheDetail)
                {
                    // No silent fallback: this frame is correct only because
                    // verify mode rebuilt it. Without the lever it would have
                    // run the cached plan.
                    OLO_CORE_ERROR("RenderGraph declaration cache was STALE: the configuration key did not change, "
                                   "but a forced rebuild compiled a different plan than the cached build. "
                                   "Differing: {}. An input one of these passes' Setup() or PopulateBlackboard "
                                   "reads is missing from FrameGraphDeclarationConfig / "
                                   "RenderGraphNode::AppendDeclarationInputs (issue #1333).",
                                   detail);
                }
                stats.LastStaleCacheDetail = std::move(detail);
            }
        }
        else
        {
            ++stats.Compiles;
            stats.LastCompileMicros = micros;
            stats.CompileMicrosTotal += micros;

            std::string cause;
            if (m_HasCompiledConfig)
            {
                cause = config.DescribeDifferences(m_CompiledConfig);
                // Name the passes behind a PassStates change: "PassStates" alone
                // says a pass changed, not which.
                if (config.PassStates != m_CompiledConfig.PassStates &&
                    m_CompiledPassKeys.Num() == passKeys.Num())
                {
                    std::string passes;
                    i32 index = 0;
                    ForEachPass([this, &passes, &index, &passKeys](const auto& pass)
                                {
                                    if (m_CompiledPassKeys[index] != passKeys[index])
                                    {
                                        passes += passes.empty() ? "" : ",";
                                        passes += pass ? std::string(pass->GetName()) : fmt::format("<pass {} removed>", index);
                                    }
                                    ++index; });
                    cause += fmt::format("[{}]", passes);
                }
                if (cause.empty())
                    cause = "cache invalidated out of band";
                if (digest == m_CompiledPlanDigest)
                    ++stats.RedundantCompiles;
            }
            else
            {
                cause = "first compile";
            }
            if (Levers::RenderGraphDiagnostics())
            {
                OLO_CORE_TRACE("RenderGraph declaration compile #{} ({:.1f} us): {}{}", stats.Compiles, micros, cause,
                               m_HasCompiledConfig && digest == m_CompiledPlanDigest ? " -- REDUNDANT, the plan did not change" : "");
            }
            stats.LastCompileCause = std::move(cause);
        }

        m_CompiledConfig = config;
        m_HasCompiledConfig = true;
        m_CompiledPassKeys = std::move(passKeys);
        m_CompiledPlanDigest = digest;
        m_CompiledPlanEntries = std::move(entries);
    }

    // ------------------------------------------------------------------
    // Pass draw declarations (issue #1669)
    // ------------------------------------------------------------------
    void Renderer3D::RenderPipeline::CollectAndPublishDeclaredDraws(RenderGraph& graph)
    {
        // The engine's own mesh programs are content before any mesh is: noted
        // ahead of the publication, so the request below already covers them.
        // (A known note costs one thread-local comparison.)
        Renderer3D::NoteEngineContentPrograms();
        // The passes' declarations are the graph's to publish; done here,
        // right after the compile, so the requests precede the frame.
        graph.PublishDeclaredDraws();
        // The bakes the engine draws outside the graph are this pipeline's:
        // the same list for every configuration, built once and published
        // every frame like the graph's (the backend may have forgotten).
        PublishBakeDeclarations();
        m_HasPublishedGraph = true;
    }

    void Renderer3D::RenderPipeline::PublishBakeDeclarations()
    {
        if (!m_HasDeclaredDraws)
        {
            m_DeclaredDraws.Empty();
            Renderer3D::AppendBakeDeclarations(m_DeclaredDraws);
            m_DeclaredDrawsHash = HashDrawDeclarations(GetDeclaredDraws());
            m_HasDeclaredDraws = true;
        }
        RenderCommand::PublishDeclaredDraws(reinterpret_cast<u64>(this), GetDeclaredDraws(), m_DeclaredDrawsHash);
    }

    void Renderer3D::RenderPipeline::RetireDeclaredDraws()
    {
        if (m_HasDeclaredDraws)
            RenderCommand::RetireDeclaredDraws(reinterpret_cast<u64>(this));
        // Reset, not Empty: these hold the passes' shaders.
        m_DeclaredDraws.Reset();
        m_DeclaredDrawsHash = 0;
        m_HasDeclaredDraws = false;
        m_HasPublishedGraph = false;
        m_HasPredeclaredKey = false;
    }

    void Renderer3D::RenderPipeline::PredeclareDraws(Renderer3DData& data)
    {
        OLO_PROFILE_FUNCTION();

        if (!data.RGraph || !FrameCorePasses.Scene)
            return;
        // A graph that has never been sized has no targets to describe; the
        // first frame's own compile declares.
        if (data.RGraph->GetPhysicalWidth() == 0u || data.RGraph->GetPhysicalHeight() == 0u)
            return;

        // What a frame does between submission and its execution, minus the
        // execution. The per-frame pass configuration comes first because
        // Setup() relies on it: a pass created for a path just switched to has
        // no G-Buffer, scene pass or settings wired until it has run, and
        // compiling without it dereferenced exactly that. It is a frame's step
        // and advances a few per-frame clocks once; nothing a frame owns
        // beyond that runs here (no execution state is uploaded).
        ConfigurePassesForFrame(data);
        PrepareDeclarationInputs(data);
        // Settings are applied far more often than they change what is
        // declared (a slider dragged in the editor applies every frame): only
        // a configuration not predeclared yet is compiled.
        const u64 key = ComputeDeclarationKey(data);
        if (m_HasPredeclaredKey && key == m_PredeclaredKey)
            return;
        m_PredeclaredKey = key;
        m_HasPredeclaredKey = true;

        // The declaration STATISTICS count frames ("first compile",
        // "RedundantCompiles"), and this compile is not one, so they are left
        // as found. The compiled configuration, pass keys and plan digest are
        // NOT put back: the graph's build cache now holds this compile's plan,
        // and the next frame, if it serves that cache, is checked against
        // these. Restoring the previous configuration's digest made the
        // verify mode report a cache as stale that was not.
        const FrameGraphDeclarationStats statsBefore = m_DeclarationStats;
        CompileFrameGraph(data, /*forExecution=*/false);
        m_DeclarationStats = statsBefore;
    }

    void Renderer3D::RenderPipeline::PopulateBlackboard(Renderer3DData& data, const FrameGraphDeclarationConfig& config)
    {
        OLO_PROFILE_FUNCTION();

        if (!data.RGraph)
            return;

        auto& graph = *data.RGraph;
        auto& pipeline = *this;

        // ------------------------------------------------------------------
        // Cache short-circuit
        // ------------------------------------------------------------------
        // PopulateBlackboard declares ~80 transient resources per frame, and
        // every declaration touches multiple unordered_map<std::string, X>
        // entries, so in MSVC Debug the whole function runs ~65ms per frame on
        // a stable scene. While the configuration's key matches the one the
        // blackboard was populated from, the handles in FrameBlackboard and the
        // imported-resource maps are still valid and the body is skipped.
        //
        // Read every gate below from `config`, not from `data` or the live
        // settings: `config` is what the key was computed from, so a gate read
        // from it cannot change without the key changing (issue #1333).
        {
            const u64 key = config.ComputeKey();
            if (m_HasValidBlackboardCache && key == m_BlackboardFingerprint)
                return;
            m_BlackboardFingerprint = key;
            m_HasValidBlackboardCache = true;
        }

        // Clear prior-frame handles so stale handles are never accidentally resolved.
        graph.ClearBlackboard();
        graph.ClearImportedResources();
        // Every history this populate acquires is marked; the end of the body
        // releases the rest (#1348).
        graph.BeginTemporalHistoryPopulate();

        auto& board = graph.GetBlackboard();
        board.Config = config;

        // ------------------------------------------------------------------
        // Scene outputs
        // ------------------------------------------------------------------
        if (pipeline.FrameCorePasses.Scene)
        {
            const auto& sceneSpec = pipeline.FrameCorePasses.Scene->GetFramebufferSpecification();
            if (sceneSpec.Width > 0u && sceneSpec.Height > 0u)
            {
                RGResourceDesc sceneDesc;
                sceneDesc.Kind = RGResourceHandle::Kind::Framebuffer;
                sceneDesc.Width = sceneSpec.Width;
                sceneDesc.Height = sceneSpec.Height;
                // MUST mirror SceneRenderPass::SceneMRTAttachments(), which is
                // what the non-graph framebuffer is built from -- the transient
                // pool's aliasing key is the attachment list, so a disagreement
                // hands a pass a framebuffer with the wrong layout.
                sceneDesc.Attachments = {
                    RGResourceFormat::RGBA16Float,
                    RGResourceFormat::R32Int,
                    RGResourceFormat::RG16Float,
                    // [3] velocity + coverage + profile (#1256).
                    RGResourceFormat::RGBA16Float,
                    // [4] the skin diffusion hand-off (issue #1241).
                    RGResourceFormat::RGBA16Float,
                    RGResourceFormat::Depth24Stencil8,
                };
                sceneDesc.DebugName = ResourceNames::SceneColor;
                board.Scene.SceneColor = graph.DeclareTransientFramebuffer(ResourceNames::SceneColor, sceneDesc);
                board.Scene.SceneColorTexture = graph.CreateFramebufferAttachmentView(ResourceNames::SceneColorTexture, board.Scene.SceneColor, 0u);
                board.Scene.SceneEntityID = graph.CreateFramebufferAttachmentView(ResourceNames::SceneEntityID, board.Scene.SceneColor, 1u);
                board.Scene.SceneViewNormals = graph.CreateFramebufferAttachmentView(ResourceNames::SceneViewNormals, board.Scene.SceneColor, 2u);
                board.Scene.SkinDiffuse = graph.CreateFramebufferAttachmentView(ResourceNames::SceneSkinDiffuse, board.Scene.SceneColor, 4u);
                board.Scene.SceneDepthAttachment = graph.CreateFramebufferDepthAttachmentView(ResourceNames::SceneDepthAttachment, board.Scene.SceneColor);
            }

            // Attachment-backed snapshots preserve the source's linear,
            // clamp-to-edge sampling on both backends. Bare Texture2D pool
            // allocations default to repeat, and GL bindless residency freezes
            // texture parameters before a copy could correct them.
            const auto allocateAttachmentSnapshot = [&graph, &sceneSpec](std::string_view name, RGResourceFormat format)
            {
                const FString backingName = FString(name) + "Backing";
                RGResourceDesc desc;
                desc.Kind = RGResourceHandle::Kind::Framebuffer;
                desc.Format = format;
                desc.Width = sceneSpec.Width;
                desc.Height = sceneSpec.Height;
                desc.Attachments = { format };
                desc.DebugName = backingName;
                const auto backing = graph.DeclareTransientFramebuffer(backingName.ToView(), desc);
                return format == RGResourceFormat::Depth24Stencil8
                           ? graph.CreateFramebufferDepthAttachmentView(name, backing)
                           : graph.CreateFramebufferAttachmentView(name, backing, 0u);
            };

            // AO/Deferred consumers need true geometric depth + view-space
            // normals. In Deferred mode these come from the prepared
            // G-Buffer resolved attachments (not from ScenePass target
            // attachments, which are cleared for overlay consumers).
            const bool deferredActive = (config.Path == RenderingPath::Deferred);
            const auto gbuffer = deferredActive ? pipeline.FrameCorePasses.Scene->GetGBuffer() : Ref<GBuffer>{};
            OLO_CORE_ASSERT(!deferredActive || gbuffer,
                            "Renderer3D: Deferred path requires a prepared GBuffer before blackboard population");

            if (sceneSpec.Width > 0u && sceneSpec.Height > 0u && !deferredActive)
            {
                // GRAPH-OWNED ATTACHMENT VIEWS (issue #1332). These were transient
                // textures ScenePass filled by copying its attachments, and every
                // later geometry writer had to copy again; one that drew without
                // copying (groom, the GPU-driven batches' velocity, water's) left
                // its consumers a version from before it. As views of SceneColor,
                // a write to the framebuffer is a write to them: a reader sees
                // every write the graph ordered before it, and nothing is copied.
                board.Scene.SceneDepth = graph.CreateFramebufferDepthAttachmentView(ResourceNames::SceneDepth, board.Scene.SceneColor);
                board.Scene.SceneNormals = graph.CreateFramebufferAttachmentView(ResourceNames::SceneNormals, board.Scene.SceneColor, 2u);
                // The PBR shader writes RT2 in VIEW space — unlike the deferred
                // G-Buffer's world-space normal. Flag it so AO doesn't transform
                // it a second time.
                board.Scene.SceneNormalsAreViewSpace = true;

                // Decals and water use this pre-modifier depth snapshot on
                // forward paths while drawing into SceneColor, which a view
                // cannot serve (SceneAttachmentSnapshotPass).
                board.Scene.SceneDepthSnapshot = allocateAttachmentSnapshot(ResourceNames::SceneDepthSnapshot, RGResourceFormat::Depth24Stencil8);
            }

            // Issue #1554: same-framebuffer shader sampling needs independent
            // storage on Vulkan even with depth writes disabled. Keep these
            // snapshots distinct: fluid and diffusion observe different points
            // in the geometry/modifier chain. Unused copies are culled.
            if (sceneSpec.Width > 0u && sceneSpec.Height > 0u)
            {
                board.Scene.FluidSceneDepthSnapshot = allocateAttachmentSnapshot("FluidSceneDepthSnapshot", RGResourceFormat::Depth24Stencil8);
                board.Scene.GroomSceneDepthSnapshot = allocateAttachmentSnapshot("GroomSceneDepthSnapshot", RGResourceFormat::Depth24Stencil8);
                board.Scene.GroomSceneEntitySnapshot = allocateAttachmentSnapshot("GroomSceneEntitySnapshot", RGResourceFormat::R32Int);
                board.Scene.DecalSceneEntitySnapshot = allocateAttachmentSnapshot("DecalSceneEntitySnapshot", RGResourceFormat::R32Int);
                if (pipeline.RenderStreamPasses.Water && pipeline.RenderStreamPasses.Water->HasSubmittedCommands())
                {
                    RGResourceDesc waterDepth;
                    waterDepth.Kind = RGResourceHandle::Kind::Framebuffer;
                    waterDepth.Width = sceneSpec.Width;
                    waterDepth.Height = sceneSpec.Height;
                    waterDepth.Attachments = { RGResourceFormat::Depth32Float };
                    waterDepth.DebugName = "GroomWaterSurface";
                    board.Scene.GroomWaterSurface = graph.DeclareTransientFramebuffer("GroomWaterSurface", waterDepth);
                    board.Scene.GroomWaterSurfaceDepth = graph.CreateFramebufferDepthAttachmentView("GroomWaterSurfaceDepth", board.Scene.GroomWaterSurface);
                }
                board.Scene.DiffusionDepthSnapshot = allocateAttachmentSnapshot("DiffusionDepthSnapshot", RGResourceFormat::Depth24Stencil8);
                board.Scene.DiffusionHandoffSnapshot = allocateAttachmentSnapshot("DiffusionHandoffSnapshot", RGResourceFormat::RGBA16Float);
            }

            // Water also marches the view normals it writes: a copy on every path.
            if (sceneSpec.Width > 0u && sceneSpec.Height > 0u && board.Scene.SceneViewNormals.IsValid())
            {
                board.Scene.SceneViewNormalsSnapshot =
                    allocateAttachmentSnapshot(ResourceNames::SceneViewNormalsSnapshot, RGResourceFormat::RG16Float);
            }
        }

        // ------------------------------------------------------------------
        // G-Buffer (deferred path only)
        // ------------------------------------------------------------------
        const bool deferredActive = (config.Path == RenderingPath::Deferred);
        if (deferredActive && pipeline.FrameCorePasses.Scene)
        {
            const auto& gbuffer = pipeline.FrameCorePasses.Scene->GetGBuffer();
            OLO_CORE_ASSERT(gbuffer,
                            "Renderer3D: Deferred path requires a prepared GBuffer before GBuffer import");

            // G-Buffer attachments come from the dedicated GBuffer object,
            // NOT from ScenePass->GetTarget() (which is the lit-output FB in
            // deferred mode and only has a single color attachment).
            //
            // Layout matches GBuffer::AttachmentIndex:
            //   RT0 Albedo   — albedo.rgb + metallic.a
            //   RT1 Normal   — octahedral normal + roughness + AO
            //   RT2 Emissive — emissive HDR
            //   RT3 Velocity — screen-space motion vectors
            //   RT5 BakedGI  — baked lightmap irradiance + coverage (issue #865)
            auto buildGBufferFramebufferDesc = [&config](const u32 sampleCount, std::string_view debugName) -> RGResourceDesc
            {
                RGResourceDesc desc;
                desc.Kind = RGResourceHandle::Kind::Framebuffer;
                desc.Width = config.GBufferWidth;
                desc.Height = config.GBufferHeight;
                desc.Samples = sampleCount;
                // RT layout must match `GBuffer::AttachmentIndex` so the
                // transient-pool aliasing key matches the physical G-Buffer.
                // Index 4 (R32Int) is the per-pixel entity-ID slot blitted
                // into Scene FB RT1 by `DeferredLightingPass` so picking +
                // selection-outline see real IDs in Deferred just like
                // Forward.
                desc.Attachments = {
                    RGResourceFormat::RGBA8UNorm,
                    RGResourceFormat::RGBA16Float,
                    RGResourceFormat::RGBA16Float,
                    // [3] velocity + coverage + profile (#1256).
                    RGResourceFormat::RGBA16Float,
                    RGResourceFormat::R32Int,
                    // Index 5 (RGBA16Float) is the baked-lightmap irradiance +
                    // coverage target the G-Buffer pass fills and
                    // DeferredLightingPass consumes as the ambient ladder's top
                    // rung (issue #865).
                    RGResourceFormat::RGBA16Float,
                    RGResourceFormat::Depth24Stencil8,
                };
                desc.DebugName = debugName;
                return desc;
            };

            const auto resolvedGBuffer = graph.DeclareTransientFramebuffer(
                ResourceNames::GBufferResolved,
                buildGBufferFramebufferDesc(1u, ResourceNames::GBufferResolved),
                gbuffer->GetSamplingFramebuffer());
            board.GBuffer.ResolvedFramebuffer = resolvedGBuffer;

            // Multisample companion handles. Declared only when MSAA is active
            // so the typed-handle path can drive per-sample shading without
            // going through the raw GBuffer accessor. DeferredOpaqueDecalPass
            // publishes these post-decal to preserve the same semantics as the
            // single-sample deferred exports. SceneDepthMS is also exposed here
            // (rather than alongside SceneDepth) because the multisample depth
            // lives on the G-Buffer, not on the lit scene framebuffer.
            if (config.GBufferSamples > 1u)
            {
                const auto buildResolvedBackingName = [](std::string_view resourceName)
                {
                    return std::string(resourceName) + "__ResolvedBacking";
                };

                const auto multisampleGBuffer = graph.DeclareTransientFramebuffer(
                    ResourceNames::GBufferMS,
                    buildGBufferFramebufferDesc(config.GBufferSamples, ResourceNames::GBufferMS),
                    gbuffer->GetFramebuffer());
                board.GBuffer.MultisampleFramebuffer = multisampleGBuffer;

                board.GBuffer.GBufferAlbedoMS = graph.CreateFramebufferAttachmentView(ResourceNames::GBufferAlbedoMS, multisampleGBuffer, 0u);
                board.GBuffer.GBufferNormalMS = graph.CreateFramebufferAttachmentView(ResourceNames::GBufferNormalMS, multisampleGBuffer, 1u);
                board.GBuffer.GBufferEmissiveMS = graph.CreateFramebufferAttachmentView(ResourceNames::GBufferEmissiveMS, multisampleGBuffer, 2u);
                board.GBuffer.VelocityMS = graph.CreateFramebufferAttachmentView(ResourceNames::VelocityMS, multisampleGBuffer, 3u);
                board.GBuffer.GBufferBakedGIMS = graph.CreateFramebufferAttachmentView(ResourceNames::GBufferBakedGIMS, multisampleGBuffer, 5u);
                board.GBuffer.SceneDepthMS = graph.CreateFramebufferDepthAttachmentView(ResourceNames::SceneDepthMS, multisampleGBuffer);

                const auto sceneDepthResolvedBacking =
                    graph.CreateFramebufferDepthAttachmentView(buildResolvedBackingName(ResourceNames::SceneDepth), resolvedGBuffer);
                const auto sceneNormalsResolvedBacking =
                    graph.CreateFramebufferAttachmentView(buildResolvedBackingName(ResourceNames::SceneNormals), resolvedGBuffer, 1u);
                const auto gbufferAlbedoResolvedBacking =
                    graph.CreateFramebufferAttachmentView(buildResolvedBackingName(ResourceNames::GBufferAlbedo), resolvedGBuffer, 0u);
                const auto gbufferNormalResolvedBacking =
                    graph.CreateFramebufferAttachmentView(buildResolvedBackingName(ResourceNames::GBufferNormal), resolvedGBuffer, 1u);
                const auto gbufferEmissiveResolvedBacking =
                    graph.CreateFramebufferAttachmentView(buildResolvedBackingName(ResourceNames::GBufferEmissive), resolvedGBuffer, 2u);
                const auto velocityResolvedBacking =
                    graph.CreateFramebufferAttachmentView(buildResolvedBackingName(ResourceNames::Velocity), resolvedGBuffer, 3u);
                const auto bakedGIResolvedBacking =
                    graph.CreateFramebufferAttachmentView(buildResolvedBackingName(ResourceNames::GBufferBakedGI), resolvedGBuffer, 5u);

                // Canonical deferred single-sample handles remain the semantic
                // read surface for downstream passes, but when MSAA is active
                // model them explicitly as resolve views over the multisample
                // attachments rather than as unrelated sibling names.
                board.Scene.SceneDepth = graph.CreateTextureMultisampleResolveView(ResourceNames::SceneDepth,
                                                                                   board.GBuffer.SceneDepthMS,
                                                                                   sceneDepthResolvedBacking);
                board.Scene.SceneNormals = graph.CreateTextureMultisampleResolveView(ResourceNames::SceneNormals,
                                                                                     board.GBuffer.GBufferNormalMS,
                                                                                     sceneNormalsResolvedBacking);
                // Deferred G-Buffer normals are WORLD space — set explicitly rather
                // than relying on the default, so a forward frame's `true` can never
                // leak into a deferred frame through a reused blackboard.
                board.Scene.SceneNormalsAreViewSpace = false;
                board.GBuffer.GBufferAlbedo = graph.CreateTextureMultisampleResolveView(ResourceNames::GBufferAlbedo,
                                                                                        board.GBuffer.GBufferAlbedoMS,
                                                                                        gbufferAlbedoResolvedBacking);
                board.GBuffer.GBufferNormal = graph.CreateTextureMultisampleResolveView(ResourceNames::GBufferNormal,
                                                                                        board.GBuffer.GBufferNormalMS,
                                                                                        gbufferNormalResolvedBacking);
                board.GBuffer.GBufferEmissive = graph.CreateTextureMultisampleResolveView(ResourceNames::GBufferEmissive,
                                                                                          board.GBuffer.GBufferEmissiveMS,
                                                                                          gbufferEmissiveResolvedBacking);
                board.GBuffer.Velocity = graph.CreateTextureMultisampleResolveView(ResourceNames::Velocity,
                                                                                   board.GBuffer.VelocityMS,
                                                                                   velocityResolvedBacking);
                board.GBuffer.GBufferBakedGI = graph.CreateTextureMultisampleResolveView(ResourceNames::GBufferBakedGI,
                                                                                         board.GBuffer.GBufferBakedGIMS,
                                                                                         bakedGIResolvedBacking);
            }
            else
            {
                board.Scene.SceneDepth = graph.CreateFramebufferDepthAttachmentView(ResourceNames::SceneDepth, resolvedGBuffer);
                board.Scene.SceneNormals = graph.CreateFramebufferAttachmentView(ResourceNames::SceneNormals, resolvedGBuffer, 1u);
                board.Scene.SceneNormalsAreViewSpace = false; // world-space G-Buffer normals
                board.GBuffer.GBufferAlbedo = graph.CreateFramebufferAttachmentView(ResourceNames::GBufferAlbedo, resolvedGBuffer, 0u);
                board.GBuffer.GBufferNormal = graph.CreateFramebufferAttachmentView(ResourceNames::GBufferNormal, resolvedGBuffer, 1u);
                board.GBuffer.GBufferEmissive = graph.CreateFramebufferAttachmentView(ResourceNames::GBufferEmissive, resolvedGBuffer, 2u);
                board.GBuffer.Velocity = graph.CreateFramebufferAttachmentView(ResourceNames::Velocity, resolvedGBuffer, 3u);
                board.GBuffer.GBufferBakedGI = graph.CreateFramebufferAttachmentView(ResourceNames::GBufferBakedGI, resolvedGBuffer, 5u);
            }

            // The decal and water passes draw into SceneColor, not the G-Buffer,
            // so they sample the G-Buffer's depth directly: no copy (#1332). The
            // name answers too, for by-name lookups (the MCP captures).
            board.Scene.SceneDepthSnapshot = board.Scene.SceneDepth;
            graph.RegisterTextureAlias(ResourceNames::SceneDepthSnapshot, ResourceNames::SceneDepth);
        }

        // ------------------------------------------------------------------
        // Velocity buffer: SceneColor RT3 on the forward paths (issue #1332)
        // ------------------------------------------------------------------
        if (!deferredActive && board.Scene.SceneColor.IsValid())
            board.GBuffer.Velocity = graph.CreateFramebufferAttachmentView(ResourceNames::Velocity, board.Scene.SceneColor, 3u);
        // ...and the velocity the resolves read once every pass has written
        // its own (#1552): that same attachment on the forward paths; on
        // Deferred SceneColor RT3 too, seeded with the G-Buffer's velocity
        // (SceneVelocitySeedPass) so the groom, foliage, particles and water
        // drawn over the lit frame reach TAA with their own motion.
        if (board.Scene.SceneColor.IsValid())
        {
            board.Scene.SceneVelocity =
                deferredActive ? graph.CreateFramebufferAttachmentView(ResourceNames::SceneVelocity, board.Scene.SceneColor, 3u)
                               : board.GBuffer.Velocity;
        }

        // ------------------------------------------------------------------
        // AO buffer
        // ------------------------------------------------------------------
        {
            // ActiveGraphAOTechnique, not PostProcess.ActiveAOTechnique: only
            // the technique the graph was BUILT for has its pass registered and
            // therefore able to write AOBuffer (issue #771 — see the AOApply
            // enable gate in the per-frame hook for the full reasoning).
            // Declaring the buffer for a producer that is not in the graph is
            // what let AOApplyPass sample never-written storage.
            const bool ssaoReady = pipeline.SceneCompositePasses.SSAO &&
                                   config.SSAOEnabled &&
                                   config.GraphAOTechnique == AOTechnique::SSAO &&
                                   pipeline.SceneCompositePasses.SSAO->IsReadyForExecution();
            const bool gtaoReady = pipeline.SceneCompositePasses.GTAO &&
                                   config.GTAOEnabled &&
                                   config.GraphAOTechnique == AOTechnique::GTAO &&
                                   pipeline.SceneCompositePasses.GTAO->IsReadyForExecution();

            if (ssaoReady)
            {
                u32 aoWidth = 1u;
                u32 aoHeight = 1u;
                if (pipeline.FrameCorePasses.Scene)
                {
                    const auto& sceneSpec = pipeline.FrameCorePasses.Scene->GetFramebufferSpecification();
                    aoWidth = std::max(1u, sceneSpec.Width / 2u);
                    aoHeight = std::max(1u, sceneSpec.Height / 2u);
                }

                RGResourceDesc aoDesc;
                aoDesc.Kind = RGResourceHandle::Kind::Texture2D;
                aoDesc.Format = RGResourceFormat::RG16Float;
                aoDesc.Width = aoWidth;
                aoDesc.Height = aoHeight;
                aoDesc.DebugName = ResourceNames::AOBuffer;
                board.AO.AOBuffer = graph.AllocateTransientTextureHandle(ResourceNames::AOBuffer, aoDesc);
            }
            else if (gtaoReady)
            {
                u32 aoWidth = 1u;
                u32 aoHeight = 1u;
                if (pipeline.FrameCorePasses.Scene)
                {
                    const auto& sceneSpec = pipeline.FrameCorePasses.Scene->GetFramebufferSpecification();
                    aoWidth = sceneSpec.Width > 0u ? sceneSpec.Width : 1u;
                    aoHeight = sceneSpec.Height > 0u ? sceneSpec.Height : 1u;
                }

                RGResourceDesc aoDesc;
                aoDesc.Kind = RGResourceHandle::Kind::Texture2D;
                aoDesc.Format = RGResourceFormat::R8UNorm;
                aoDesc.Width = aoWidth;
                aoDesc.Height = aoHeight;
                aoDesc.DebugName = ResourceNames::AOBuffer;
                board.AO.AOBuffer = graph.AllocateTransientTextureHandle(ResourceNames::AOBuffer, aoDesc);
            }
            else
            {
                // No additional handling required.
            }

            // The forward AO upsample's depth (issue #1452): written by the
            // prepass node, read by every forward shader that applies AO.
            if (board.AO.AOBuffer.IsValid() && config.Path != RenderingPath::Deferred &&
                board.Scene.SceneDepth.IsValid() && pipeline.FrameCorePasses.Scene &&
                pipeline.FrameCorePasses.Scene->GetFramebufferSpecification().Width > 0u &&
                pipeline.FrameCorePasses.Scene->GetFramebufferSpecification().Height > 0u)
            {
                const auto& aoSceneSpec = pipeline.FrameCorePasses.Scene->GetFramebufferSpecification();
                RGResourceDesc aoDepthDesc;
                aoDepthDesc.Kind = RGResourceHandle::Kind::Texture2D;
                aoDepthDesc.Format = RGResourceFormat::Depth24Stencil8;
                aoDepthDesc.Width = aoSceneSpec.Width;
                aoDepthDesc.Height = aoSceneSpec.Height;
                aoDepthDesc.DebugName = ResourceNames::ForwardAODepth;
                board.Scene.ForwardAODepth = graph.AllocateTransientTextureHandle(ResourceNames::ForwardAODepth, aoDepthDesc);
            }

            // This view's last traced state (RendererViewReported).
            auto& reported = data.Reported;
            // The GRAPH's technique is the one that decides whether an AO
            // pass exists to write AOBuffer; the requested one is logged beside
            // it because a disagreement between the two is exactly the state
            // issue #771 turned into a black frame.
            const i32 activeTechnique = std::to_underlying(config.GraphAOTechnique);
            const i32 requestedTechnique = std::to_underlying(data.PostProcess.ActiveAOTechnique);
            const bool aoHandleValid = board.AO.AOBuffer.IsValid();
            if (activeTechnique != reported.GraphAOTechnique ||
                requestedTechnique != reported.RequestedAOTechnique ||
                config.SSAOEnabled != reported.SSAOEnabled ||
                config.GTAOEnabled != reported.GTAOEnabled ||
                ssaoReady != reported.SSAOReady ||
                gtaoReady != reported.GTAOReady ||
                aoHandleValid != reported.AOHandleValid)
            {
                if (Levers::RenderGraphDiagnostics())
                {
                    OLO_CORE_TRACE("Renderer3D: AO output state: graphTechnique={}, requestedTechnique={}, ssaoEnabled={}, gtaoEnabled={}, ssaoReady={}, gtaoReady={}, aoHandleValid={}",
                                   activeTechnique,
                                   requestedTechnique,
                                   config.SSAOEnabled,
                                   config.GTAOEnabled,
                                   ssaoReady,
                                   gtaoReady,
                                   aoHandleValid);
                }
                reported.GraphAOTechnique = activeTechnique;
                reported.RequestedAOTechnique = requestedTechnique;
                reported.SSAOEnabled = config.SSAOEnabled;
                reported.GTAOEnabled = config.GTAOEnabled;
                reported.SSAOReady = ssaoReady;
                reported.GTAOReady = gtaoReady;
                reported.AOHandleValid = aoHandleValid;
            }
        }

        // ------------------------------------------------------------------
        // Shadow maps
        // ------------------------------------------------------------------
        {
            const auto shadowResolution = std::max(config.ShadowResolution, 1u);

            // Comparison-OFF raw-depth views for the deferred PCSS blocker search.
            // These alias the CSM array / atlas storage declared below, so they
            // ride that storage's barriers and need no separate graph resource.
            board.Shadows.ShadowMapCSMRawID = config.ShadowCSMRaw;
            board.Shadows.ShadowMapAtlasRawID = config.ShadowAtlasRaw;

            const auto buildShadowTextureDesc = [shadowResolution](const RGResourceHandle::Kind kind,
                                                                   std::string_view debugName,
                                                                   const u32 depthOrLayers)
            {
                auto desc = RGResourceDesc::FromHandleKind(kind, debugName);
                desc.Format = RGResourceFormat::Depth32Float;
                desc.Width = shadowResolution;
                desc.Height = shadowResolution;
                desc.DepthOrLayers = depthOrLayers;
                return desc;
            };

            // The native ids are the diagnostics currency and follow the
            // identities above, which is what the configuration keys on.
            const u32 csmID = data.Shadow->GetCSMRendererID();
            const u32 atlasID = data.Shadow->GetAtlasRendererID();
            // Both currencies: the identity is what every consumer reads
            // through ResolveTextureHandle, the native id is what the
            // diagnostics and the capture endpoints read.
            const RHI::ResourceHandle csmTexture = config.ShadowCSM;
            const RHI::ResourceHandle atlasTexture = config.ShadowAtlas;
            // Gate on the IDENTITY, not the native GL name (#691): the
            // renderer id is the diagnostics currency and is 0 by contract on
            // the Vulkan backend, so an `id != 0` gate silently kept the CSM
            // and atlas OUT of the Vulkan graph — every shadow consumer then
            // sampled the unfed compare-sampler fallback, which reads fully
            // shadowed, and the whole directional-light term (diffuse AND the
            // specular highlights) vanished from the frame. It presented as an
            // exposure difference, not as missing shadows.
            if (csmTexture.IsValid())
            {
                board.Shadows.ShadowMapCSM = graph.DeclareTransientTexture(
                    ResourceNames::ShadowMapCSM,
                    buildShadowTextureDesc(RGResourceHandle::Kind::Texture2DArray,
                                           ResourceNames::ShadowMapCSM,
                                           FrameBlackboard::MaxShadowMapCascades),
                    csmID, csmTexture);

                for (u32 cascade = 0; cascade < FrameBlackboard::MaxShadowMapCascades; ++cascade)
                {
                    board.Shadows.ShadowMapCSMCascades[cascade] = graph.CreateTextureArrayLayerView(
                        ResourceNames::ShadowMapCSMCascade[cascade], board.Shadows.ShadowMapCSM, cascade);
                }
            }
            // Local-light shadow atlas (issue #435): a single 1-layer depth
            // array — every prioritised spot / point-face tile is a viewport
            // sub-rect of it, so one graph resource covers all local shadows.
            // Identity gate, same rationale as the CSM above.
            if (atlasTexture.IsValid())
            {
                const u32 atlasResolution = std::max(config.ShadowAtlasResolution, 1u);
                auto atlasDesc = RGResourceDesc::FromHandleKind(RGResourceHandle::Kind::Texture2DArray,
                                                                ResourceNames::ShadowMapAtlas);
                atlasDesc.Format = RGResourceFormat::Depth32Float;
                atlasDesc.Width = atlasResolution;
                atlasDesc.Height = atlasResolution;
                atlasDesc.DepthOrLayers = 1;
                board.Shadows.ShadowMapAtlas = graph.DeclareTransientTexture(
                    ResourceNames::ShadowMapAtlas, atlasDesc, atlasID, atlasTexture);
            }

            // Publish the comparison-OFF raw-depth views as graph resources too
            // (issue #607). They alias the SAME immutable storage as the two
            // declarations above, so this adds no memory and no barrier — it
            // exists purely so the PCSS blocker search's actual input is
            // reachable by name from olo_render_list_targets /
            // olo_render_capture_target. Without it a raw view is an invisible
            // pass-owned GL id and "is the blocker search reading the depth I
            // think it is?" can only be answered by adding a one-off test.
            //
            // Declaration-presence gate (#530 / docs/agent-rules/render-pipeline-caches.md):
            // whether these resources exist depends on the raw views existing,
            // so the declaration config carries BOTH raw handles — not
            // just the CSM/atlas ones. They are created and destroyed with the
            // parent textures in ShadowMap::Init/Shutdown, so in practice they
            // move in lockstep, but hashing the actual gate condition is the
            // rule: a view-creation failure (or a future lazy creation) would
            // otherwise freeze the cached topology with the resource
            // permanently absent.
            //
            // The gate reads the IDENTITY, not a native id (issue #890). It
            // used to test `GetCSMRawRendererID() != 0`, and every Vulkan
            // texture class answers 0 to that by design — so on Vulkan the
            // gate's correctness rested entirely on a truncated `VkImage`
            // happening to be nonzero, and a view whose low 32 bits came out
            // zero would have silently deleted `ShadowCSMRaw` /
            // `ShadowAtlasRaw` from the graph. The native id is still what the
            // declaration carries as its native currency; it is no longer what
            // decides whether the declaration happens.
            const RHI::ResourceHandle csmRawTexture = config.ShadowCSMRaw;
            const RHI::ResourceHandle atlasRawTexture = config.ShadowAtlasRaw;
            const u32 csmRawID = Debug::NativeTextureIdForDiagnostics(csmRawTexture);
            const u32 atlasRawID = Debug::NativeTextureIdForDiagnostics(atlasRawTexture);
            if (csmRawTexture.IsValid())
            {
                [[maybe_unused]] const RGTextureHandle csmRaw = graph.DeclareTransientTexture(
                    ShadowMap::kCSMRawTargetName,
                    buildShadowTextureDesc(RGResourceHandle::Kind::Texture2DArray,
                                           ShadowMap::kCSMRawTargetName,
                                           FrameBlackboard::MaxShadowMapCascades),
                    csmRawID, csmRawTexture);
            }
            if (atlasRawTexture.IsValid())
            {
                auto atlasRawDesc = buildShadowTextureDesc(RGResourceHandle::Kind::Texture2DArray,
                                                           ShadowMap::kAtlasRawTargetName, 1u);
                atlasRawDesc.Width = std::max(config.ShadowAtlasResolution, 1u);
                atlasRawDesc.Height = atlasRawDesc.Width;
                [[maybe_unused]] const RGTextureHandle atlasRaw = graph.DeclareTransientTexture(
                    ShadowMap::kAtlasRawTargetName, atlasRawDesc, atlasRawID, atlasRawTexture);
            }
        }

        // ------------------------------------------------------------------
        // Post-process chain outputs
        // Full-resolution single-attachment post outputs are now declared as
        // graph-owned transient framebuffers from scene dimensions, so execute
        // paths can bind graph materialization directly instead of borrowing
        // pass-owned output framebuffers at declaration time. Internal
        // histories and scratch resources (for example TAA / fog history)
        // remain owned by the passes that manage them.
        // ------------------------------------------------------------------
        // FSR1 (#480): the post chain runs at FULL display resolution because
        // EASU upscales into it, so post targets are sized from the graph's
        // physical size — NOT the (possibly reduced) Scene pass spec. The
        // screen-space band that feeds EASU is sized separately at the reduced
        // scene resolution (sceneBandWidth/Height). With Upscale == Off the two
        // are equal, so this is identical to the previous behaviour.
        u32 postProcessWidth = 1u;
        u32 postProcessHeight = 1u;
        u32 sceneBandWidth = 1u;
        u32 sceneBandHeight = 1u;
        if (pipeline.FrameCorePasses.Scene)
        {
            sceneBandWidth = config.SceneBandWidth > 0u ? config.SceneBandWidth : 1u;
            sceneBandHeight = config.SceneBandHeight > 0u ? config.SceneBandHeight : 1u;

            postProcessWidth = config.DisplayWidth > 0u ? config.DisplayWidth : sceneBandWidth;
            postProcessHeight = config.DisplayHeight > 0u ? config.DisplayHeight : sceneBandHeight;
        }

        // The SSGI denoiser chain's own band (issue #708). Every stage from the
        // trace to the post-blur runs here, and only the final composite draw
        // (which also does the guided upscale) runs at the scene band. The
        // rounding is `+1 / 2` so an odd viewport keeps a texel rather than
        // losing the last column, matching the cloudscape and fog half-res
        // scratch above.
        //
        // SSGIHalfResolution therefore changes the SIZE of every resource in the
        // chain, including the four temporal histories, which is why it is
        // hashed into the blackboard fingerprint (#530 class) AND why toggling
        // it invalidates those histories: a history texture allocated at one
        // size cannot be reprojected into a resolve running at another.
        const bool ssgiHalfResolution = config.SSGIHalfResolution;
        const u32 ssgiTraceWidth = ssgiHalfResolution ? (sceneBandWidth + 1u) / 2u : sceneBandWidth;
        const u32 ssgiTraceHeight = ssgiHalfResolution ? (sceneBandHeight + 1u) / 2u : sceneBandHeight;

        auto declareGraphOnlyFramebuffer =
            [&graph](std::string_view name, const RGResourceDesc& desc) -> RGFramebufferHandle
        {
            return graph.DeclareTransientFramebuffer(name, desc);
        };

        auto declareGraphOnlyTexture =
            [&graph](std::string_view name, const RGResourceDesc& desc) -> RGTextureHandle
        {
            return graph.AllocateTransientTextureHandle(name, desc);
        };

        auto declareGraphOnlyPostProcessFB =
            [&postProcessWidth, &postProcessHeight, &declareGraphOnlyFramebuffer](std::string_view name, const RGResourceFormat fmt) -> RGFramebufferHandle
        {
            RGResourceDesc desc;
            desc.Kind = RGResourceHandle::Kind::Framebuffer;
            desc.Width = postProcessWidth;
            desc.Height = postProcessHeight;
            desc.Format = fmt;
            desc.DebugName = name;
            return declareGraphOnlyFramebuffer(name, desc);
        };

        struct GraphOnlyPostProcessOutput
        {
            RGFramebufferHandle Framebuffer;
            RGTextureHandle Texture;
        };

        auto declareGraphOnlyPostProcessOutput =
            [&declareGraphOnlyPostProcessFB, &graph](std::string_view framebufferName,
                                                     std::string_view textureName,
                                                     const RGResourceFormat fmt) -> GraphOnlyPostProcessOutput
        {
            const auto framebuffer = declareGraphOnlyPostProcessFB(framebufferName, fmt);
            const auto texture = framebuffer.IsValid()
                                     ? graph.CreateFramebufferAttachmentView(textureName, framebuffer, 0u)
                                     : RGTextureHandle{};
            return GraphOnlyPostProcessOutput{ .Framebuffer = framebuffer, .Texture = texture };
        };

        // FSR1 (#480): the screen-space band (SSS / AOApply / SSGI / SSR /
        // ContactShadow) reads the reduced-resolution G-buffer and is consumed by
        // EASU, so its targets are sized at the reduced scene resolution — unlike
        // the full-res post chain above. With Upscale == Off sceneBand == post, so
        // these collapse to the same size as before.
        auto declareSceneBandOutput =
            [&sceneBandWidth, &sceneBandHeight, &declareGraphOnlyFramebuffer, &graph](
                std::string_view framebufferName, std::string_view textureName,
                const RGResourceFormat fmt) -> GraphOnlyPostProcessOutput
        {
            RGResourceDesc desc;
            desc.Kind = RGResourceHandle::Kind::Framebuffer;
            desc.Width = sceneBandWidth;
            desc.Height = sceneBandHeight;
            desc.Format = fmt;
            desc.DebugName = framebufferName;
            const auto framebuffer = declareGraphOnlyFramebuffer(framebufferName, desc);
            const auto texture = framebuffer.IsValid()
                                     ? graph.CreateFramebufferAttachmentView(textureName, framebuffer, 0u)
                                     : RGTextureHandle{};
            return GraphOnlyPostProcessOutput{ .Framebuffer = framebuffer, .Texture = texture };
        };

        // ------------------------------------------------------------------
        // Graph-owned scratch resources
        // ------------------------------------------------------------------
        if (pipeline.SceneCompositePasses.SSAO &&
            config.GraphAOTechnique == AOTechnique::SSAO &&
            config.SSAOEnabled &&
            board.AO.AOBuffer.IsValid())
        {
            // SSAORaw / SSAOBlur must match the SSAO pass's half-res viewport.
            // Using the full-res FramebufferSpecification here was the cause of
            // "ghost copies" with SSAO enabled: the blur sampled SSAO data only
            // in the FB's top-left quarter and spatially-shifted AO across the
            // rest of the screen.
            const u32 ssaoWidth = pipeline.SceneCompositePasses.SSAO->GetHalfWidth();
            const u32 ssaoHeight = pipeline.SceneCompositePasses.SSAO->GetHalfHeight();
            if (ssaoWidth > 0u && ssaoHeight > 0u)
            {
                RGResourceDesc rawDesc;
                rawDesc.Kind = RGResourceHandle::Kind::Framebuffer;
                rawDesc.Format = RGResourceFormat::RG16Float;
                rawDesc.Width = ssaoWidth;
                rawDesc.Height = ssaoHeight;
                rawDesc.DebugName = "SSAORaw";
                board.Scratch.SSAORaw = declareGraphOnlyFramebuffer("SSAORaw", rawDesc);

                RGResourceDesc blurDesc = rawDesc;
                blurDesc.DebugName = ResourceNames::SSAOBlur;
                board.Scratch.SSAOBlur = declareGraphOnlyFramebuffer(ResourceNames::SSAOBlur, blurDesc);
            }
        }

        if (pipeline.SceneCompositePasses.GTAO &&
            config.GraphAOTechnique == AOTechnique::GTAO &&
            config.GTAOEnabled &&
            board.AO.AOBuffer.IsValid() &&
            board.Scene.SceneDepth.IsValid() &&
            board.Scene.SceneNormals.IsValid())
        {
            const auto nextPow2 = [](u32 value)
            {
                u32 result = 1u;
                while (result < value)
                    result <<= 1u;
                return result;
            };

            // GTAO reads SceneDepth/SceneNormals (scene-band resolution, reduced
            // below display res under FSR1) and writes AOBuffer (also declared
            // at sceneBandWidth/Height above) — every GTAO scratch resource must
            // match that same scene-band size, not postProcessWidth/Height (the
            // full display size the post chain runs at). Using postProcessWidth/
            // Height here left GTAODenoisePing/Pong/Edge/HZB at display size
            // while AOBuffer shrank with the scene band, so the final
            // glCopyImageSubData in GTAORenderPass::Execute copied a
            // display-sized region into the smaller AOBuffer and overran its Y
            // bound (GL_INVALID_VALUE id 1281) — invisible when Upscale == Off
            // since sceneBandWidth/Height == postProcessWidth/Height then (#504).
            const u32 hzbW = nextPow2(sceneBandWidth);
            const u32 hzbH = nextPow2(sceneBandHeight);
            u32 mipCount = 1u;
            for (u32 mipW = hzbW, mipH = hzbH; mipW > 1u || mipH > 1u; ++mipCount)
            {
                mipW = mipW > 1u ? (mipW / 2u) : 1u;
                mipH = mipH > 1u ? (mipH / 2u) : 1u;
            }

            RGResourceDesc hzbDesc;
            hzbDesc.Kind = RGResourceHandle::Kind::Texture2D;
            hzbDesc.Format = RGResourceFormat::R32Float;
            hzbDesc.Width = hzbW;
            hzbDesc.Height = hzbH;
            hzbDesc.MipLevels = mipCount;
            hzbDesc.DebugName = ResourceNames::HZBDepth;
            board.Scratch.HZBDepth = declareGraphOnlyTexture(ResourceNames::HZBDepth, hzbDesc);

            if (board.Scratch.HZBDepth.IsValid())
            {
                const auto declaredMipViewCount = std::min<u32>(mipCount, FrameBlackboard::MaxHZBMipViews);
                for (u32 mip = 0u; mip < declaredMipViewCount; ++mip)
                {
                    const auto mipViewName = std::string(ResourceNames::HZBDepth) + "Mip" + std::to_string(mip);
                    board.Scratch.HZBDepthMipViews[mip] = graph.CreateTextureMipView(mipViewName, board.Scratch.HZBDepth, mip);
                }
            }

            RGResourceDesc edgeDesc;
            edgeDesc.Kind = RGResourceHandle::Kind::Texture2D;
            edgeDesc.Format = RGResourceFormat::R8UNorm;
            edgeDesc.Width = sceneBandWidth;
            edgeDesc.Height = sceneBandHeight;
            edgeDesc.DebugName = "GTAOEdge";
            board.Scratch.GTAOEdge = declareGraphOnlyTexture("GTAOEdge", edgeDesc);

            RGResourceDesc denoiseDesc;
            denoiseDesc.Kind = RGResourceHandle::Kind::Texture2D;
            denoiseDesc.Format = RGResourceFormat::R8UNorm;
            denoiseDesc.Width = sceneBandWidth;
            denoiseDesc.Height = sceneBandHeight;
            denoiseDesc.DebugName = ResourceNames::GTAODenoisePing;
            board.Scratch.GTAODenoisePing = declareGraphOnlyTexture(ResourceNames::GTAODenoisePing, denoiseDesc);

            denoiseDesc.DebugName = ResourceNames::GTAODenoisePong;
            board.Scratch.GTAODenoisePong = declareGraphOnlyTexture(ResourceNames::GTAODenoisePong, denoiseDesc);
        }

        if (pipeline.RenderStreamPasses.Water &&
            pipeline.RenderStreamPasses.Water->HasSubmittedCommands() &&
            board.Scene.SceneColor.IsValid())
        {
            RGResourceDesc refrDesc;
            refrDesc.Kind = RGResourceHandle::Kind::Texture2D;
            refrDesc.Format = RGResourceFormat::RGBA16Float;
            // Copy and sampling both use scene-band coordinates. A display-size
            // scratch would leave an unwritten margin when spatial upscaling.
            refrDesc.Width = sceneBandWidth;
            refrDesc.Height = sceneBandHeight;
            refrDesc.DebugName = "WaterRefraction";
            board.Scratch.WaterRefraction = declareGraphOnlyTexture("WaterRefraction", refrDesc);
        }

        // Fluid refraction scratch (issue #630): only when fluid draws exist
        // this frame — the gate is hashed into the frame fingerprint.
        if (pipeline.RenderStreamPasses.FluidIntermediates &&
            pipeline.RenderStreamPasses.FluidIntermediates->HasPendingDraws() &&
            board.Scene.SceneColor.IsValid())
        {
            RGResourceDesc fluidRefrDesc;
            fluidRefrDesc.Kind = RGResourceHandle::Kind::Texture2D;
            fluidRefrDesc.Format = RGResourceFormat::RGBA16Float;
            fluidRefrDesc.Width = sceneBandWidth;
            fluidRefrDesc.Height = sceneBandHeight;
            fluidRefrDesc.DebugName = "FluidRefraction";
            board.Scratch.FluidRefraction = declareGraphOnlyTexture("FluidRefraction", fluidRefrDesc);
        }

        // The skin diffusion scratch (issue #1241) — the horizontal half of the
        // separable blur. Declared only when the pass can actually run, so a
        // scene with no skin pays nothing for it; the pass itself skips both
        // draws when no authored profile in the frame asks to be diffused, which
        // is the second gate and the one a scene WITH skin but no version-1
        // profile hits.
        //
        // No matching scene-band OUTPUT: the diffusion ADDS into scene colour in
        // place rather than producing a new image, so the post-process chain is
        // not rewired and the result needs no handle of its own.
        if (pipeline.PostProcessPasses.SkinDiffusion &&
            config.SkinDiffusionEnabled &&
            board.Scene.SkinDiffuse.IsValid() &&
            pipeline.PostProcessPasses.SkinDiffusion->IsReadyForExecution())
        {
            const auto scratch = declareSceneBandOutput(
                ResourceNames::SkinDiffusionScratch,
                ResourceNames::SkinDiffusionScratchTexture,
                SkinDiffusionPass::kScratchFormat);
            board.Post.SkinDiffusionScratch = scratch.Framebuffer;
            board.Post.SkinDiffusionScratchTexture = scratch.Texture;
        }

        // AOApplyColor exists only when AO apply is actually executable for
        // this frame: the pass is enabled, the AO producer imported a valid
        // AOBuffer, and SceneDepth is available for bilateral upsampling.
        if (pipeline.PostProcessPasses.AOApply)
        {
            if (pipeline.PostProcessPasses.AOApply->IsEnabled() &&
                pipeline.PostProcessPasses.AOApply->IsReadyForExecution() &&
                board.AO.AOBuffer.IsValid() &&
                board.Scene.SceneDepth.IsValid())
            {
                const auto aoApplyOutput = declareSceneBandOutput(
                    ResourceNames::AOApplyColor,
                    ResourceNames::AOApplyColorTexture,
                    RGResourceFormat::RGBA16Float);
                board.Post.AOApplyColor = aoApplyOutput.Framebuffer;
                board.Post.AOApplyColorTexture = aoApplyOutput.Texture;
            }
        }

        // SSGIColor exists only on the deferred path when SSGI is enabled, ready,
        // and the G-Buffer normal/albedo + scene depth it gathers against are
        // available. Forward / forward+ never declares it, so downstream aliases
        // back to the upstream colour.
        if (pipeline.PostProcessPasses.SSGI)
        {
            if (pipeline.PostProcessPasses.SSGI->IsEnabled() &&
                pipeline.PostProcessPasses.SSGI->IsReadyForExecution() &&
                board.Scene.SceneDepth.IsValid() &&
                board.GBuffer.GBufferNormal.IsValid() &&
                board.GBuffer.GBufferAlbedo.IsValid())
            {
                const auto ssgiOutput = declareSceneBandOutput(
                    ResourceNames::SSGIColor,
                    ResourceNames::SSGIColorTexture,
                    RGResourceFormat::RGBA16Float);
                board.Post.SSGIColor = ssgiOutput.Framebuffer;
                board.Post.SSGIColorTexture = ssgiOutput.Texture;

                // The stochastic-signal pair the temporal resolve needs (#902).
                // Same scene-band size as SSGIColor and same gate, so they can
                // never exist without each other; SSGIRenderPass bails if either
                // is missing rather than silently skipping the resolve.
                // Every stage of the denoiser chain is declared at the TRACE
                // band, never the scene band (issue #708). The composite draw
                // is the one that crosses back to full resolution, and it does
                // it by reading these as textures rather than by any of them
                // being declared at the larger size.
                RGResourceDesc ssgiSignalDesc;
                ssgiSignalDesc.Kind = RGResourceHandle::Kind::Framebuffer;
                ssgiSignalDesc.Format = RGResourceFormat::RGBA16Float;
                ssgiSignalDesc.Width = ssgiTraceWidth;
                ssgiSignalDesc.Height = ssgiTraceHeight;
                ssgiSignalDesc.DebugName = ResourceNames::SSGISignal;
                // Attachment 1 is the guide plane: the trace-band copy of the
                // G-Buffer normal/roughness every guided stage weights against,
                // and the source SSGISurfaceHistory is extracted from. It must
                // live on the SIGNAL framebuffer rather than being sampled from
                // the full-resolution G-Buffer, because at half resolution
                // those are different images and a guide the signal cannot see
                // rejects history along every silhouette.
                ssgiSignalDesc.Attachments = {
                    RGResourceFormat::RGBA16Float,
                    RGResourceFormat::RGBA16Float,
                };
                board.Scratch.SSGISignal = declareGraphOnlyFramebuffer(ResourceNames::SSGISignal, ssgiSignalDesc);
                board.Scratch.SSGIGuide = graph.CreateFramebufferAttachmentView(
                    ResourceNames::SSGIGuide, board.Scratch.SSGISignal, 1u);

                // Pre-blur (stage 2) and post-blur (stage 4) outputs. Single
                // attachment each: rgb = the filtered signal, a = the centre
                // pixel's view depth carried through untouched so the next
                // stage's geometry test still has it.
                ssgiSignalDesc.Attachments.Reset();
                ssgiSignalDesc.DebugName = ResourceNames::SSGIPreBlurred;
                board.Scratch.SSGIPreBlurred =
                    declareGraphOnlyFramebuffer(ResourceNames::SSGIPreBlurred, ssgiSignalDesc);
                ssgiSignalDesc.DebugName = ResourceNames::SSGIDenoised;
                board.Scratch.SSGIDenoised =
                    declareGraphOnlyFramebuffer(ResourceNames::SSGIDenoised, ssgiSignalDesc);

                ssgiSignalDesc.Attachments = {
                    RGResourceFormat::RGBA16Float,
                    RGResourceFormat::RGBA16Float,
                    RGResourceFormat::RGBA16Float,
                    RGResourceFormat::RGBA16Float,
                    RGResourceFormat::RGBA16Float,
                };
                ssgiSignalDesc.DebugName = ResourceNames::SSGIResolved;
                board.Scratch.SSGIResolved = declareGraphOnlyFramebuffer(ResourceNames::SSGIResolved, ssgiSignalDesc);
                board.Scratch.SSGIMomentsFirst = graph.CreateFramebufferAttachmentView(
                    ResourceNames::SSGIMomentsFirst, board.Scratch.SSGIResolved, 1u);
                board.Scratch.SSGIMomentsSecond = graph.CreateFramebufferAttachmentView(
                    ResourceNames::SSGIMomentsSecond, board.Scratch.SSGIResolved, 2u);
                board.Scratch.SSGIHistoryDiagnostics = graph.CreateFramebufferAttachmentView(
                    ResourceNames::SSGIHistoryDiagnostics, board.Scratch.SSGIResolved, 3u);
                board.Scratch.SSGIReprojectionDiagnostics = graph.CreateFramebufferAttachmentView(
                    ResourceNames::SSGIReprojectionDiagnostics, board.Scratch.SSGIResolved, 4u);
            }
        }

        // Hybrid ray-traced shadow targets (issue #1056). Deferred-only and
        // gated on the pass being enabled AND ready — "ready" here means the
        // three ray-query shaders were actually created, which only happens on
        // a backend with GL_EXT_ray_query. On every other machine (which is
        // every CI runner) this block does not run, no mask is declared, and
        // RayTracedShadowPass counts every opted-in light as a fallback with
        // reason RayTracingUnavailable. That is the fallback path, and it is
        // structural: there is no mask to sample, not a flag to remember.
        if (pipeline.SceneCompositePasses.RayTracedShadow)
        {
            const auto& rtShadowPass = *pipeline.SceneCompositePasses.RayTracedShadow;
            const bool rtShadowEnabled = rtShadowPass.IsEnabled();
            const bool rtShadowReady = rtShadowPass.IsReadyForExecution();
            const bool rtShadowHasDepth = board.Scene.SceneDepth.IsValid();
            const bool rtShadowHasNormal = board.GBuffer.GBufferNormal.IsValid();

            // WITHOUT THIS, ARMING THE TECHNIQUE AND GETTING NOTHING IS SILENT.
            // The counters live in the PASS, and a pass whose mask was never
            // declared writes no graph resource, so backward reachability culls
            // the node and Execute — the only thing that counts a fallback —
            // never runs. Every counter then reads zero, which is
            // indistinguishable from "no light asked". This is the one place
            // that can see the gate itself, so it is the one place that can
            // say which half of it failed.
            //
            // Once per change of verdict, not per frame: a per-frame version of
            // a message about a setting that is not moving is spam, and spam is
            // read as noise.
            if (rtShadowEnabled && !(rtShadowReady && rtShadowHasDepth && rtShadowHasNormal))
            {
                const u32 maskVerdict = (rtShadowReady ? 1u : 0u) | (rtShadowHasDepth ? 2u : 0u) |
                                        (rtShadowHasNormal ? 4u : 0u);
                if (pipeline.m_ReportedRayTracedShadowMaskVerdict != maskVerdict)
                {
                    pipeline.m_ReportedRayTracedShadowMaskVerdict = maskVerdict;
                    OLO_CORE_WARN("RayTracedShadowPass: the technique is armed but the graph declared no shadow "
                                  "mask this frame, so the pass is culled and every opted-in light silently "
                                  "keeps its shadow map. shadersReady={} sceneDepth={} gbufferNormal={}",
                                  rtShadowReady, rtShadowHasDepth, rtShadowHasNormal);
                }
            }
            else
            {
                // Same recovery as the gate latch above: the pass is disabled or
                // all three inputs are present, so a later failure is a new event
                // and must warn again rather than being swallowed by the latch.
                pipeline.m_ReportedRayTracedShadowMaskVerdict = kNoRayTracedShadowVerdict;
            }

            if (rtShadowEnabled && rtShadowReady && rtShadowHasDepth && rtShadowHasNormal)
            {
                const auto maskOutput = declareSceneBandOutput(
                    ResourceNames::RayTracedShadowMask,
                    ResourceNames::RayTracedShadowMaskTexture,
                    RGResourceFormat::RGBA16Float);
                board.Shadows.RayTracedShadowMask = maskOutput.Framebuffer;
                board.Shadows.RayTracedShadowMaskTexture = maskOutput.Texture;

                // Draw A's pair: attachment 0 = per-light visibility,
                // attachment 1 = per-light blocker distance. Declared under the
                // same gate as the mask so the three can never exist apart; the
                // pass bails if any is missing rather than silently skipping a
                // stage.
                RGResourceDesc signalDesc;
                signalDesc.Kind = RGResourceHandle::Kind::Framebuffer;
                signalDesc.Format = RGResourceFormat::RGBA16Float;
                signalDesc.Width = sceneBandWidth;
                signalDesc.Height = sceneBandHeight;
                signalDesc.Attachments = {
                    RGResourceFormat::RGBA16Float,
                    RGResourceFormat::RGBA16Float,
                };
                signalDesc.DebugName = ResourceNames::RayTracedShadowSignal;
                board.Scratch.RayTracedShadowSignal =
                    declareGraphOnlyFramebuffer(ResourceNames::RayTracedShadowSignal, signalDesc);

                // Draw B's pair: attachment 0 = resolved visibility (the
                // RayTracedShadowHistory source), attachment 1 = the moment
                // summary plus the view depth and blocker distance next frame's
                // disocclusion test compares against.
                signalDesc.DebugName = ResourceNames::RayTracedShadowResolved;
                board.Scratch.RayTracedShadowResolved =
                    declareGraphOnlyFramebuffer(ResourceNames::RayTracedShadowResolved, signalDesc);
                board.Scratch.RayTracedShadowMoments = graph.CreateFramebufferAttachmentView(
                    ResourceNames::RayTracedShadowMoments, board.Scratch.RayTracedShadowResolved, 1u);
            }
        }

        // ReSTIR DI's targets (issue #1140) share an availability gate. Spatial
        // scratch also follows the configured stage count. The pass requires
        // every target that its scheduled draws use.
        //
        // Deliberately NOT gated on the TLAS being built or on the engagement
        // criterion: both are per-frame runtime state, and making the GRAPH SHAPE
        // depend on them would rebuild the graph on the frame geometry first
        // appears and again every time a light drifts across the threshold. The
        // pass handles both instead, by clearing the radiance target to alpha 0,
        // which the lighting shader reads as "the clustered tier answers this
        // pixel". Same decision, and the same reasoning, as RTReflectionColor.
        if (pipeline.SceneCompositePasses.ReSTIRDI)
        {
            const auto& restir = *pipeline.SceneCompositePasses.ReSTIRDI;
            const bool restirEnabled = restir.IsEnabled();
            const bool restirReady = restir.IsReadyForExecution();
            const bool restirHasDepth = board.Scene.SceneDepth.IsValid();
            const bool restirHasAlbedo = board.GBuffer.GBufferAlbedo.IsValid();
            const bool restirHasNormal = board.GBuffer.GBufferNormal.IsValid();
            const bool restirHasEmissive = board.GBuffer.GBufferEmissive.IsValid();
            const bool restirDeclared = restirEnabled && restirReady && restirHasDepth && restirHasAlbedo &&
                                        restirHasNormal && restirHasEmissive;

            // WHEN THE PASS IS ARMED AND READY AND THE GRAPH STILL DECLARES
            // NOTHING, SAY WHY — with the values, not a verdict.
            //
            // Gated on restirEnabled, which ConfigurePassesForFrame already folds
            // readiness into, so this does NOT fire for a missing device or
            // unloaded shaders: the pass reports those itself, every frame, from
            // ResolveAvailabilityForFrame, and two log lines for one event is how
            // a log stops being read. What is left is the case only this site can
            // explain — a G-Buffer input the pass cannot see is absent — and the
            // five values are what turn that into a five-second diagnosis instead
            // of a bisect.
            //
            // Keyed on the VERDICT, not a one-shot bool, so a user who fixes one
            // half of the gate and trips another gets the second message.
            if (restirEnabled && !restirDeclared)
            {
                const u32 verdict = (restirReady ? 2u : 0u) | (restirHasDepth ? 4u : 0u) |
                                    (restirHasAlbedo ? 8u : 0u) | (restirHasNormal ? 16u : 0u) |
                                    (restirHasEmissive ? 32u : 0u);
                if (pipeline.m_ReportedReSTIRDIVerdict != verdict)
                {
                    pipeline.m_ReportedReSTIRDIVerdict = verdict;
                    OLO_CORE_WARN("ReSTIRDIPass: the tier is armed and its shaders are loaded, but the graph "
                                  "declared no reservoir targets this frame, so the pass is culled and direct "
                                  "lighting silently stays clustered. shadersReady={} sceneDepth={} "
                                  "gbufferAlbedo={} gbufferNormal={} gbufferEmissive={}",
                                  restirReady, restirHasDepth, restirHasAlbedo, restirHasNormal,
                                  restirHasEmissive);
                }
            }
            else
            {
                pipeline.m_ReportedReSTIRDIVerdict = kNoReSTIRDIVerdict;
            }

            if (restirDeclared)
            {
                // Declared explicitly rather than through declareSceneBandOutput,
                // which builds a SINGLE-attachment framebuffer: the resolve draw
                // writes two. Attachment 0 is the RGBA16F radiance the lighting
                // shader samples; attachment 1 is the RGBA32F variance moments,
                // 32-bit because a second moment accumulated over 255 frames
                // loses its low bits in half precision and the Variance view
                // would then read a floor rather than the variance.
                RGResourceDesc radianceDesc;
                radianceDesc.Kind = RGResourceHandle::Kind::Framebuffer;
                radianceDesc.Width = sceneBandWidth;
                radianceDesc.Height = sceneBandHeight;
                radianceDesc.Format = RGResourceFormat::RGBA16Float;
                radianceDesc.Attachments = {
                    RGResourceFormat::RGBA16Float,
                    RGResourceFormat::RGBA32Float,
                };
                radianceDesc.DebugName = ResourceNames::ReSTIRDIRadiance;
                board.Lighting.ReSTIRDIRadiance =
                    declareGraphOnlyFramebuffer(ResourceNames::ReSTIRDIRadiance, radianceDesc);
                board.Lighting.ReSTIRDIRadianceTexture =
                    board.Lighting.ReSTIRDIRadiance.IsValid()
                        ? graph.CreateFramebufferAttachmentView(ResourceNames::ReSTIRDIRadianceTexture,
                                                                board.Lighting.ReSTIRDIRadiance, 0u)
                        : RGTextureHandle{};

                // The reservoir framebuffers. RGBA32F, and the attachment counts
                // differ per stage: the initial draw also writes the #976 surface
                // record and the raw un-reused candidate, the temporal draw also
                // writes the validity verdict, and each spatial target carries
                // the three reservoir planes alone.
                RGResourceDesc reservoirDesc;
                reservoirDesc.Kind = RGResourceHandle::Kind::Framebuffer;
                reservoirDesc.Format = RGResourceFormat::RGBA32Float;
                reservoirDesc.Width = sceneBandWidth;
                reservoirDesc.Height = sceneBandHeight;

                reservoirDesc.Attachments = {
                    RGResourceFormat::RGBA32Float,
                    RGResourceFormat::RGBA32Float,
                    RGResourceFormat::RGBA32Float,
                    RGResourceFormat::RGBA32Float,
                    RGResourceFormat::RGBA32Float,
                };
                reservoirDesc.DebugName = ResourceNames::ReSTIRDIInitial;
                board.Scratch.ReSTIRDIInitial =
                    declareGraphOnlyFramebuffer(ResourceNames::ReSTIRDIInitial, reservoirDesc);

                reservoirDesc.Attachments = {
                    RGResourceFormat::RGBA32Float,
                    RGResourceFormat::RGBA32Float,
                    RGResourceFormat::RGBA32Float,
                    RGResourceFormat::RGBA32Float,
                };
                reservoirDesc.DebugName = ResourceNames::ReSTIRDITemporal;
                board.Scratch.ReSTIRDITemporal =
                    declareGraphOnlyFramebuffer(ResourceNames::ReSTIRDITemporal, reservoirDesc);

                reservoirDesc.Attachments = {
                    RGResourceFormat::RGBA32Float,
                    RGResourceFormat::RGBA32Float,
                    RGResourceFormat::RGBA32Float,
                };
                const u32 spatialScratchCount = restir.SpatialScratchCount();
                if (spatialScratchCount >= 1u)
                {
                    reservoirDesc.DebugName = ResourceNames::ReSTIRDISpatial0;
                    board.Scratch.ReSTIRDISpatial0 =
                        declareGraphOnlyFramebuffer(ResourceNames::ReSTIRDISpatial0, reservoirDesc);
                }
                if (spatialScratchCount >= 2u)
                {
                    reservoirDesc.DebugName = ResourceNames::ReSTIRDISpatial1;
                    board.Scratch.ReSTIRDISpatial1 =
                        declareGraphOnlyFramebuffer(ResourceNames::ReSTIRDISpatial1, reservoirDesc);
                }
            }
        }

        // ReSTIR GI (#1169), declared on exactly the terms the DI block above
        // states: gated on the setting, the shaders and the four G-Buffer inputs,
        // and deliberately NOT on the TLAS or the engagement criterion, because
        // both are per-frame runtime state and making the GRAPH SHAPE depend on
        // them would rebuild the graph on the frame geometry first appears and
        // again every time the scene's last light is deleted. The pass handles
        // both by clearing the radiance target to alpha 0, which the lighting
        // shader reads as "the ambient ladder answers this pixel".
        if (pipeline.SceneCompositePasses.ReSTIRPT && pipeline.SceneCompositePasses.ReSTIRPT->GetStats().Active)
        {
            RGResourceDesc desc;
            desc.Kind = RGResourceHandle::Kind::Framebuffer;
            desc.Width = sceneBandWidth;
            desc.Height = sceneBandHeight;
            desc.Format = RGResourceFormat::RGBA32Float;
            desc.Attachments = { RGResourceFormat::RGBA32Float, RGResourceFormat::RGBA32Float,
                                 RGResourceFormat::RGBA32Float, RGResourceFormat::RGBA32Float };
            const auto target = [&](std::string_view name)
            {
                desc.DebugName = name;
                return declareGraphOnlyFramebuffer(name, desc);
            };
            board.Scratch.ReSTIRPTInitial = target(ResourceNames::ReSTIRPTInitial);
            board.Scratch.ReSTIRPTTemporal = target(ResourceNames::ReSTIRPTTemporal);
            board.Scratch.ReSTIRPTSpatial = target(ResourceNames::ReSTIRPTSpatial);
            board.Lighting.ReSTIRPTRadiance = target(ResourceNames::ReSTIRPTRadiance);
            board.Lighting.ReSTIRPTRadianceTexture = graph.CreateFramebufferAttachmentView(
                ResourceNames::ReSTIRPTRadianceTexture, board.Lighting.ReSTIRPTRadiance, 0u);
        }

        if (pipeline.SceneCompositePasses.ReSTIRGI)
        {
            const auto& gi = *pipeline.SceneCompositePasses.ReSTIRGI;
            const bool giEnabled = gi.IsEnabled();
            const bool giReady = gi.IsReadyForExecution();
            const bool giHasDepth = board.Scene.SceneDepth.IsValid();
            const bool giHasAlbedo = board.GBuffer.GBufferAlbedo.IsValid();
            const bool giHasNormal = board.GBuffer.GBufferNormal.IsValid();
            const bool giHasEmissive = board.GBuffer.GBufferEmissive.IsValid();
            const bool giDeclared =
                giEnabled && giReady && giHasDepth && giHasAlbedo && giHasNormal && giHasEmissive;

            // WHEN THE PASS IS ARMED AND READY AND THE GRAPH STILL DECLARES
            // NOTHING, SAY WHY - with the values, not a verdict. Keyed on the
            // VERDICT rather than a one-shot bool, so a user who fixes one half of
            // the gate and trips another gets the second message.
            if (giEnabled && !giDeclared)
            {
                const u32 verdict = (giReady ? 2u : 0u) | (giHasDepth ? 4u : 0u) | (giHasAlbedo ? 8u : 0u) |
                                    (giHasNormal ? 16u : 0u) | (giHasEmissive ? 32u : 0u);
                if (pipeline.m_ReportedReSTIRGIVerdict != verdict)
                {
                    pipeline.m_ReportedReSTIRGIVerdict = verdict;
                    OLO_CORE_WARN("ReSTIRGIPass: the tier is armed and its shaders are loaded, but the graph "
                                  "declared no reservoir targets this frame, so the pass is culled and "
                                  "indirect diffuse silently stays on the probe ladder. shadersReady={} "
                                  "sceneDepth={} gbufferAlbedo={} gbufferNormal={} gbufferEmissive={}",
                                  giReady, giHasDepth, giHasAlbedo, giHasNormal, giHasEmissive);
                }
            }
            else
            {
                pipeline.m_ReportedReSTIRGIVerdict = kNoReSTIRGIVerdict;
            }

            if (giDeclared)
            {
                // Attachment 0 is the RGBA16F indirect radiance the lighting
                // shader samples; attachment 1 is the RGBA32F variance moments,
                // 32-bit because a second moment accumulated over 255 frames loses
                // its low bits in half precision and the Variance view would then
                // read a floor rather than the variance.
                RGResourceDesc giRadianceDesc;
                giRadianceDesc.Kind = RGResourceHandle::Kind::Framebuffer;
                giRadianceDesc.Width = sceneBandWidth;
                giRadianceDesc.Height = sceneBandHeight;
                giRadianceDesc.Format = RGResourceFormat::RGBA16Float;
                giRadianceDesc.Attachments = {
                    RGResourceFormat::RGBA16Float,
                    RGResourceFormat::RGBA32Float,
                };
                giRadianceDesc.DebugName = ResourceNames::ReSTIRGIRadiance;
                board.Lighting.ReSTIRGIRadiance =
                    declareGraphOnlyFramebuffer(ResourceNames::ReSTIRGIRadiance, giRadianceDesc);
                board.Lighting.ReSTIRGIRadianceTexture =
                    board.Lighting.ReSTIRGIRadiance.IsValid()
                        ? graph.CreateFramebufferAttachmentView(ResourceNames::ReSTIRGIRadianceTexture,
                                                                board.Lighting.ReSTIRGIRadiance, 0u)
                        : RGTextureHandle{};

                // The reservoir framebuffers, RGBA32F, with the same per-stage
                // attachment counts DI's chain uses: the initial draw also writes
                // the #976 surface record and the raw un-reused candidate, the
                // temporal draw also writes the validity verdict, and each
                // spatial target carries the three reservoir planes alone.
                RGResourceDesc giReservoirDesc;
                giReservoirDesc.Kind = RGResourceHandle::Kind::Framebuffer;
                giReservoirDesc.Format = RGResourceFormat::RGBA32Float;
                giReservoirDesc.Width = sceneBandWidth;
                giReservoirDesc.Height = sceneBandHeight;

                giReservoirDesc.Attachments = {
                    RGResourceFormat::RGBA32Float,
                    RGResourceFormat::RGBA32Float,
                    RGResourceFormat::RGBA32Float,
                    RGResourceFormat::RGBA32Float,
                    RGResourceFormat::RGBA32Float,
                };
                giReservoirDesc.DebugName = ResourceNames::ReSTIRGIInitial;
                board.Scratch.ReSTIRGIInitial =
                    declareGraphOnlyFramebuffer(ResourceNames::ReSTIRGIInitial, giReservoirDesc);

                giReservoirDesc.Attachments = {
                    RGResourceFormat::RGBA32Float,
                    RGResourceFormat::RGBA32Float,
                    RGResourceFormat::RGBA32Float,
                    RGResourceFormat::RGBA32Float,
                };
                giReservoirDesc.DebugName = ResourceNames::ReSTIRGITemporal;
                board.Scratch.ReSTIRGITemporal =
                    declareGraphOnlyFramebuffer(ResourceNames::ReSTIRGITemporal, giReservoirDesc);

                giReservoirDesc.Attachments = {
                    RGResourceFormat::RGBA32Float,
                    RGResourceFormat::RGBA32Float,
                    RGResourceFormat::RGBA32Float,
                };
                const u32 spatialScratchCount = gi.SpatialScratchCount();
                if (spatialScratchCount >= 1u)
                {
                    giReservoirDesc.DebugName = ResourceNames::ReSTIRGISpatial0;
                    board.Scratch.ReSTIRGISpatial0 =
                        declareGraphOnlyFramebuffer(ResourceNames::ReSTIRGISpatial0, giReservoirDesc);
                }
                if (spatialScratchCount >= 2u)
                {
                    giReservoirDesc.DebugName = ResourceNames::ReSTIRGISpatial1;
                    board.Scratch.ReSTIRGISpatial1 =
                        declareGraphOnlyFramebuffer(ResourceNames::ReSTIRGISpatial1, giReservoirDesc);
                }
            }
        }

        // RTReflectionColor exists only on the deferred path when the ray-query
        // tier is enabled AND its shader loaded — the shader is created only on
        // a backend with GL_EXT_ray_query, so IsReadyForExecution() is also the
        // "this device can ray trace" test. Forward / forward+ and every non-RT
        // device never declare it, so the chain aliases straight back to the
        // upstream colour and the output is byte-identical to today's.
        //
        // Deliberately NOT gated on the TLAS being built: that is a per-frame
        // runtime state, and making the GRAPH SHAPE depend on it would rebuild
        // the graph on the frame geometry first appears. The pass handles an
        // empty TLAS instead, by uploading a zero address the shader treats as
        // "trace nothing" — a pass-through, counted as
        // ReflectionTierFallbackReason::AccelerationStructureEmpty.
        if (pipeline.PostProcessPasses.RayTracedReflection)
        {
            const auto& rtReflection = *pipeline.PostProcessPasses.RayTracedReflection;
            const bool rtReflectionEnabled = rtReflection.IsEnabled();
            const bool rtReflectionReady = rtReflection.IsReadyForExecution();
            const bool rtReflectionHasDepth = board.Scene.SceneDepth.IsValid();
            const bool rtReflectionHasNormal = board.GBuffer.GBufferNormal.IsValid();
            const bool rtReflectionDeclared = rtReflectionEnabled && rtReflectionReady &&
                                              rtReflectionHasDepth && rtReflectionHasNormal;

            // WHEN THE TIER IS ARMED AND THE GRAPH DECLARES NOTHING, SAY WHY —
            // with the values, not a verdict. This is upstream of the pass's own
            // counters and has to be: a pass whose output was never declared is
            // CULLED, so it never executes, never fills ReflectionTierStats, and
            // "I ticked the box and the frame did not change" has no answer
            // anywhere in the log. Naming the four inputs turns that into a
            // five-second diagnosis instead of a bisect. Same shape, and the
            // same lesson, as the RayTracedShadowPass mask verdict above.
            //
            // Keyed on the VERDICT, not a one-shot bool: a user who fixes one
            // half of the gate and trips another must get the second message.
            if (data.PostProcess.RayTracedReflection.Enabled && !rtReflectionDeclared)
            {
                const u32 verdict = (rtReflectionEnabled ? 1u : 0u) | (rtReflectionReady ? 2u : 0u) |
                                    (rtReflectionHasDepth ? 4u : 0u) | (rtReflectionHasNormal ? 8u : 0u);
                if (pipeline.m_ReportedRayTracedReflectionVerdict != verdict)
                {
                    pipeline.m_ReportedRayTracedReflectionVerdict = verdict;
                    // NOT "silently" — this warning is the report. shaderReady
                    // false with everything else true is the ordinary non-RT
                    // machine: the shader is only created where GL_EXT_ray_query
                    // exists, so that combination means "this GPU cannot ray
                    // trace", not "something went wrong".
                    OLO_CORE_WARN("RayTracedReflectionPass: the ray-query reflection tier is switched on, but the "
                                  "graph declared no target this frame, so the pass is culled and the hierarchy "
                                  "stays on SSR + probe/IBL. passEnabled={} shaderReady={} sceneDepth={} "
                                  "gbufferNormal={}",
                                  rtReflectionEnabled, rtReflectionReady, rtReflectionHasDepth,
                                  rtReflectionHasNormal);
                }
            }
            else
            {
                // The gate is healthy (or the tier is off), so a later failure is
                // a new event and must warn again rather than be swallowed.
                pipeline.m_ReportedRayTracedReflectionVerdict = kNoRayTracedShadowVerdict;
            }

            if (rtReflectionDeclared)
            {
                // TWO attachments (issue #1325): the composited colour, and the
                // indirect specular term the tier handed on, which SSR replaces
                // next. The pass publishes the second one's view from its Setup.
                RGResourceDesc rtReflectionDesc;
                rtReflectionDesc.Kind = RGResourceHandle::Kind::Framebuffer;
                rtReflectionDesc.Format = RGResourceFormat::RGBA16Float;
                rtReflectionDesc.Width = sceneBandWidth;
                rtReflectionDesc.Height = sceneBandHeight;
                rtReflectionDesc.Attachments = {
                    RGResourceFormat::RGBA16Float, // 0 colour
                    RGResourceFormat::RGBA16Float, // 1 the handed-on indirect specular term
                };
                rtReflectionDesc.DebugName = ResourceNames::RTReflectionColor;
                board.Post.RTReflectionColor =
                    declareGraphOnlyFramebuffer(ResourceNames::RTReflectionColor, rtReflectionDesc);
                board.Post.RTReflectionColorTexture =
                    board.Post.RTReflectionColor.IsValid()
                        ? graph.CreateFramebufferAttachmentView(ResourceNames::RTReflectionColorTexture,
                                                                board.Post.RTReflectionColor, 0u)
                        : RGTextureHandle{};
            }
        }

        // PathTracerColor (issue #1055) exists when the GPU path tracer is
        // enabled AND its shader loaded — created only on a backend with
        // GL_EXT_ray_query, so IsReadyForExecution() is also the "this device
        // can ray trace" test. Not path-gated: the tracer needs nothing from
        // the G-Buffer. Every non-RT device never declares it, the alias chain
        // below never sees it, and the output is byte-identical to today's.
        //
        // ONE six-attachment framebuffer: colour for the post chain, then the
        // four accumulation planes the pass extracts into its histories, then
        // the per-frame variance. Same "not gated on the TLAS" reasoning as the
        // reflection tier: an empty TLAS is a per-frame runtime state the pass
        // handles with a zero address, not a graph shape.
        if (pipeline.PostProcessPasses.GpuPathTracer)
        {
            // IsEnabled() already folds in readiness (ConfigurePassesForFrame);
            // a switched-on tracer whose target is not declared here is one
            // the pass itself reports every frame from
            // ResolveAvailabilityForFrame, so nothing is said twice.
            const bool pathTracerDeclared = pipeline.PostProcessPasses.GpuPathTracer->IsEnabled();

            if (pathTracerDeclared)
            {
                RGResourceDesc pathTracerDesc;
                pathTracerDesc.Kind = RGResourceHandle::Kind::Framebuffer;
                pathTracerDesc.Format = RGResourceFormat::RGBA16Float;
                pathTracerDesc.Width = sceneBandWidth;
                pathTracerDesc.Height = sceneBandHeight;
                pathTracerDesc.Attachments = {
                    RGResourceFormat::RGBA16Float, // 0 colour
                    RGResourceFormat::RGBA32Float, // 1 radiance sum + count
                    RGResourceFormat::RGBA32Float, // 2 squared sums
                    RGResourceFormat::RGBA32Float, // 3 first-hit albedo sum
                    RGResourceFormat::RGBA32Float, // 4 first-hit normal sum
                    RGResourceFormat::RGBA16Float, // 5 variance of the mean
                };
                pathTracerDesc.DebugName = ResourceNames::PathTracerColor;
                board.Post.PathTracerColor = declareGraphOnlyFramebuffer(ResourceNames::PathTracerColor, pathTracerDesc);
                board.Post.PathTracerColorTexture =
                    board.Post.PathTracerColor.IsValid()
                        ? graph.CreateFramebufferAttachmentView(ResourceNames::PathTracerColorTexture,
                                                                board.Post.PathTracerColor, 0u)
                        : RGTextureHandle{};
            }
        }

        // SSRColor exists only on the deferred path when SSR is enabled, ready,
        // and the G-Buffer normal + scene depth it ray-marches against are
        // available. Forward / forward+ never declares it, so downstream aliases
        // back to the upstream colour.
        if (pipeline.PostProcessPasses.SSR)
        {
            if (pipeline.PostProcessPasses.SSR->IsEnabled() &&
                pipeline.PostProcessPasses.SSR->IsReadyForExecution() &&
                board.Scene.SceneDepth.IsValid() &&
                board.GBuffer.GBufferNormal.IsValid())
            {
                const auto ssrOutput = declareSceneBandOutput(
                    ResourceNames::SSRColor,
                    ResourceNames::SSRColorTexture,
                    RGResourceFormat::RGBA16Float);
                board.Post.SSRColor = ssrOutput.Framebuffer;
                board.Post.SSRColorTexture = ssrOutput.Texture;

                // The stochastic-signal pair the temporal resolve needs (#902);
                // see the SSGI block above.
                RGResourceDesc ssrSignalDesc;
                ssrSignalDesc.Kind = RGResourceHandle::Kind::Framebuffer;
                ssrSignalDesc.Format = RGResourceFormat::RGBA16Float;
                ssrSignalDesc.Width = sceneBandWidth;
                ssrSignalDesc.Height = sceneBandHeight;
                ssrSignalDesc.DebugName = ResourceNames::SSRSignal;
                // Attachment 1 is the guide plane the two spatial denoiser
                // stages weight their taps by (issue #708); its ROUGHNESS
                // channel is what sets their radius, so a mirror is filtered
                // with radius 0 and left exactly as traced.
                ssrSignalDesc.Attachments = {
                    RGResourceFormat::RGBA16Float,
                    RGResourceFormat::RGBA16Float,
                };
                board.Scratch.SSRSignal = declareGraphOnlyFramebuffer(ResourceNames::SSRSignal, ssrSignalDesc);
                board.Scratch.SSRGuide = graph.CreateFramebufferAttachmentView(
                    ResourceNames::SSRGuide, board.Scratch.SSRSignal, 1u);

                ssrSignalDesc.Attachments.Reset();
                ssrSignalDesc.DebugName = ResourceNames::SSRPreBlurred;
                board.Scratch.SSRPreBlurred =
                    declareGraphOnlyFramebuffer(ResourceNames::SSRPreBlurred, ssrSignalDesc);

                ssrSignalDesc.DebugName = ResourceNames::SSRResolved;
                board.Scratch.SSRResolved = declareGraphOnlyFramebuffer(ResourceNames::SSRResolved, ssrSignalDesc);

                ssrSignalDesc.DebugName = ResourceNames::SSRDenoised;
                board.Scratch.SSRDenoised =
                    declareGraphOnlyFramebuffer(ResourceNames::SSRDenoised, ssrSignalDesc);
            }
        }

        // THE REFLECTION TIERS' INPUT (issue #1325), wherever a tier above
        // probe/IBL runs. A tier replaces the indirect specular term the lighting
        // composed into SceneColor, so it needs that term and its BRDF weight
        // apart from the colour: DeferredLightingPass writes both here, from the
        // same shading body it composed them with. Declared on the tiers' own
        // gates, so a frame with no tier allocates and draws nothing extra.
        if (board.Post.RTReflectionColor.IsValid() || board.Post.SSRColor.IsValid())
        {
            RGResourceDesc indirectSpecularDesc;
            indirectSpecularDesc.Kind = RGResourceHandle::Kind::Framebuffer;
            indirectSpecularDesc.Format = RGResourceFormat::RGBA16Float;
            indirectSpecularDesc.Width = sceneBandWidth;
            indirectSpecularDesc.Height = sceneBandHeight;
            indirectSpecularDesc.Attachments = {
                RGResourceFormat::RGBA16Float, // 0 S: the indirect specular radiance, as composed
                RGResourceFormat::RGBA16Float, // 1 W: its weight per unit of incident radiance
            };
            indirectSpecularDesc.DebugName = ResourceNames::IndirectSpecular;
            board.Post.IndirectSpecular = declareGraphOnlyFramebuffer(ResourceNames::IndirectSpecular, indirectSpecularDesc);
            if (board.Post.IndirectSpecular.IsValid())
            {
                board.Post.IndirectSpecularTexture = graph.CreateFramebufferAttachmentView(
                    ResourceNames::IndirectSpecularTexture, board.Post.IndirectSpecular, 0u);
                board.Post.IndirectSpecularWeightTexture = graph.CreateFramebufferAttachmentView(
                    ResourceNames::IndirectSpecularWeightTexture, board.Post.IndirectSpecular, 1u);
            }
        }

        // ContactShadowColor exists only on the deferred path when contact
        // shadows are enabled, ready, and the G-Buffer normal + scene depth the
        // ray march needs are available. Forward / forward+ never declares it, so
        // downstream aliases back to the upstream colour. It runs after SSR, so
        // its composite darkens the freshest pre-Bloom colour.
        if (pipeline.PostProcessPasses.ContactShadow)
        {
            if (pipeline.PostProcessPasses.ContactShadow->IsEnabled() &&
                pipeline.PostProcessPasses.ContactShadow->IsReadyForExecution() &&
                board.Scene.SceneDepth.IsValid() &&
                board.GBuffer.GBufferNormal.IsValid())
            {
                const auto contactShadowOutput = declareSceneBandOutput(
                    ResourceNames::ContactShadowColor,
                    ResourceNames::ContactShadowColorTexture,
                    RGResourceFormat::RGBA16Float);
                board.Post.ContactShadowColor = contactShadowOutput.Framebuffer;
                board.Post.ContactShadowColorTexture = contactShadowOutput.Texture;
            }
        }

        // The upscaled colour target is declared only when upscaling is active.
        // It is a full display-resolution HDR target (declareGraphOnly... sizes it
        // at the physical post-process dimensions): the upscaler turns the
        // reduced-resolution pre-Bloom scene colour into it, and every downstream
        // display-res post stage reads it instead of the reduced SceneColor chain.
        //
        // Which of the two names it goes under is the technique's choice (#684).
        // EXACTLY ONE is ever declared in a frame — config.TemporalUpscaleActive is
        // the same decision that disabled the losing pass above, so the two can
        // not disagree and the alias selection further down stays a simple
        // "whichever is valid".
        const bool upscaleActive = config.Upscale != UpscaleMode::Off;
        const bool declareTemporalUpscale = upscaleActive && config.TemporalUpscaleActive &&
                                            pipeline.PostProcessPasses.FSR2 &&
                                            pipeline.PostProcessPasses.FSR2->IsReadyForExecution();
        const bool declareSpatialUpscale = upscaleActive && !config.TemporalUpscaleActive &&
                                           pipeline.PostProcessPasses.EASU &&
                                           pipeline.PostProcessPasses.EASU->IsReadyForExecution();

        if (declareSpatialUpscale || declareTemporalUpscale)
        {
            if (declareTemporalUpscale)
            {
                const auto fsr2Output = declareGraphOnlyPostProcessOutput(
                    ResourceNames::FSR2Color,
                    ResourceNames::FSR2ColorTexture,
                    RGResourceFormat::RGBA16Float);
                board.Post.FSR2Color = fsr2Output.Framebuffer;
                board.Post.FSR2ColorTexture = fsr2Output.Texture;
            }
            else
            {
                const auto easuOutput = declareGraphOnlyPostProcessOutput(
                    ResourceNames::EASUColor,
                    ResourceNames::EASUColorTexture,
                    RGResourceFormat::RGBA16Float);
                board.Post.EASUColor = easuOutput.Framebuffer;
                board.Post.EASUColorTexture = easuOutput.Texture;
            }

            // Companion full-res depth+velocity target for DepthVelocityUpscalePass
            // (RT0 = R32F depth, RT1 = RG16F velocity), full display resolution.
            // The pass nearest-upscales the reduced depth/velocity into it and
            // swaps the blackboard handles so the post band reads full-res depth.
            if (pipeline.PostProcessPasses.DepthVelocityUpscale &&
                pipeline.PostProcessPasses.DepthVelocityUpscale->IsReadyForExecution())
            {
                RGResourceDesc dvDesc;
                dvDesc.Kind = RGResourceHandle::Kind::Framebuffer;
                dvDesc.Width = postProcessWidth;
                dvDesc.Height = postProcessHeight;
                dvDesc.Attachments = { RGResourceFormat::R32Float, RGResourceFormat::RGBA16Float };
                dvDesc.DebugName = ResourceNames::UpscaledDepthVelocity;
                // Only declare the FBO here; DepthVelocityUpscalePass creates the
                // RT0/RT1 attachment views (and publishes them to board.Post) in
                // its Setup, so board.Post.Upscaled*Texture is valid ONLY when the
                // pass actually ran — consumers gate on .IsValid() and fall back to
                // the reduced depth/velocity otherwise.
                board.Post.UpscaledDepthVelocity = graph.DeclareTransientFramebuffer(ResourceNames::UpscaledDepthVelocity, dvDesc);
            }
        }

        // PostProcessColor is an alias handle to the latest upstream graph
        // resource in the dynamic chain, NOT a separate imported resource.
        // This preserves declaration-derived reachability:
        //   AOApplyColor -> Bloom, or SceneColor -> Bloom. (The snow blur writes
        //   SceneColor in place since #1451, so it has no output of its own.)
        // Importing a fresh `PostProcessColor` framebuffer here severs that
        // producer/consumer chain, which lets AO/SSS get culled and can feed
        // stale/black data into the post stack.
        //
        // The handle copies below keep board.Post.PostProcessColor usable by code
        // paths that already hold the typed handle. RegisterFramebufferAlias /
        // RegisterTextureAlias also make the base-name "PostProcessColor"
        // resolvable via graph.GetFramebufferHandle / GetTextureHandle, so
        // post-process passes that read by name (DOF, MotionBlur, TAA, ...)
        // pick up whichever upstream is active without each having to list
        // every possible chain source explicitly in their candidate arrays.
        std::string_view postProcessTargetFramebuffer;
        std::string_view postProcessTargetTexture;
        if (board.Post.FSR2Color.IsValid())
        {
            // FSR2 ran: same role as the EASU branch below, one branch each
            // because only one of the two is ever declared (#684).
            board.Post.PostProcessColor = board.Post.FSR2Color;
            board.Post.PostProcessColorTexture = board.Post.FSR2ColorTexture;
            postProcessTargetFramebuffer = ResourceNames::FSR2Color;
            postProcessTargetTexture = ResourceNames::FSR2ColorTexture;
        }
        else if (board.Post.EASUColor.IsValid())
        {
            // FSR1 EASU ran: its full-display-resolution upscale of the reduced
            // scene colour is THE freshest pre-Bloom source, and the one every
            // downstream display-res pass must read (the reduced SS-band colours
            // below it are now stale low-res inputs that EASU already consumed).
            board.Post.PostProcessColor = board.Post.EASUColor;
            board.Post.PostProcessColorTexture = board.Post.EASUColorTexture;
            postProcessTargetFramebuffer = ResourceNames::EASUColor;
            postProcessTargetTexture = ResourceNames::EASUColorTexture;
        }
        else if (board.Post.PathTracerColor.IsValid())
        {
            // The GPU path tracer (#1055) REPLACES the rasterised colour: it
            // runs after the whole screen-space chain, so when no upscaler ran
            // its output is the freshest pre-Bloom colour by construction.
            board.Post.PostProcessColor = board.Post.PathTracerColor;
            board.Post.PostProcessColorTexture = board.Post.PathTracerColorTexture;
            postProcessTargetFramebuffer = ResourceNames::PathTracerColor;
            postProcessTargetTexture = ResourceNames::PathTracerColorTexture;
        }
        else if (board.Post.ContactShadowColor.IsValid())
        {
            // ContactShadow runs after SSR (last in the screen-space chain), so
            // its contact-shadow composite is the freshest pre-Bloom colour. Keep
            // it first so name-based readers (DOF/MotionBlur/TAA) pick up the
            // shadowed colour even when Bloom is disabled.
            board.Post.PostProcessColor = board.Post.ContactShadowColor;
            board.Post.PostProcessColorTexture = board.Post.ContactShadowColorTexture;
            postProcessTargetFramebuffer = ResourceNames::ContactShadowColor;
            postProcessTargetTexture = ResourceNames::ContactShadowColorTexture;
        }
        else if (board.Post.SSRColor.IsValid())
        {
            // SSR runs after SSGI/AOApply, so its output is the freshest pre-Bloom
            // colour. Keep it first so name-based readers (DOF/MotionBlur/TAA)
            // pick up reflections even when Bloom is disabled.
            board.Post.PostProcessColor = board.Post.SSRColor;
            board.Post.PostProcessColorTexture = board.Post.SSRColorTexture;
            postProcessTargetFramebuffer = ResourceNames::SSRColor;
            postProcessTargetTexture = ResourceNames::SSRColorTexture;
        }
        else if (board.Post.RTReflectionColor.IsValid())
        {
            // The ray-query reflection tier runs after SSGI and before SSR, so
            // when SSR is off its output is the freshest pre-Bloom colour. It
            // ranks directly below SSRColor for the same reason it runs before
            // it: SSR composites OVER this tier, so an SSRColor that exists has
            // already absorbed it.
            board.Post.PostProcessColor = board.Post.RTReflectionColor;
            board.Post.PostProcessColorTexture = board.Post.RTReflectionColorTexture;
            postProcessTargetFramebuffer = ResourceNames::RTReflectionColor;
            postProcessTargetTexture = ResourceNames::RTReflectionColorTexture;
        }
        else if (board.Post.SSGIColor.IsValid())
        {
            // SSGI runs after AOApply (and before the ray tier and SSR); when
            // both of those are off its indirect-diffuse composite is the
            // freshest pre-Bloom colour.
            board.Post.PostProcessColor = board.Post.SSGIColor;
            board.Post.PostProcessColorTexture = board.Post.SSGIColorTexture;
            postProcessTargetFramebuffer = ResourceNames::SSGIColor;
            postProcessTargetTexture = ResourceNames::SSGIColorTexture;
        }
        else if (board.Post.AOApplyColor.IsValid())
        {
            board.Post.PostProcessColor = board.Post.AOApplyColor;
            board.Post.PostProcessColorTexture = board.Post.AOApplyColorTexture;
            postProcessTargetFramebuffer = ResourceNames::AOApplyColor;
            postProcessTargetTexture = ResourceNames::AOApplyColorTexture;
        }
        else
        {
            board.Post.PostProcessColor = board.Scene.SceneColor;
            board.Post.PostProcessColorTexture = board.Scene.SceneColorTexture;
            postProcessTargetFramebuffer = ResourceNames::SceneColor;
            postProcessTargetTexture = ResourceNames::SceneColorTexture;
        }
        graph.RegisterFramebufferAlias(ResourceNames::PostProcessColor, postProcessTargetFramebuffer);
        graph.RegisterTextureAlias(ResourceNames::PostProcessColorTexture, postProcessTargetTexture);

        // BloomColor exists only when bloom is executable for this frame and
        // the scene dimensions are large enough for the graph-owned mip chain
        // the pass consumes internally.
        if (pipeline.PostProcessPasses.Bloom)
        {
            auto computeBloomMipCount = [postProcessWidth, postProcessHeight]() -> u32
            {
                u32 mipCount = 0u;
                u32 mipW = postProcessWidth / 2u;
                u32 mipH = postProcessHeight / 2u;
                for (u32 i = 0; i < 5u; ++i)
                {
                    if (mipW < 2u || mipH < 2u)
                        break;
                    ++mipCount;
                    mipW /= 2u;
                    mipH /= 2u;
                }
                return mipCount;
            };

            if (pipeline.PostProcessPasses.Bloom->IsEnabled() &&
                pipeline.PostProcessPasses.Bloom->IsReadyForExecution() &&
                computeBloomMipCount() > 0u)
            {
                const auto bloomOutput = declareGraphOnlyPostProcessOutput(
                    ResourceNames::BloomColor,
                    ResourceNames::BloomColorTexture,
                    RGResourceFormat::RGBA16Float);
                board.Post.BloomColor = bloomOutput.Framebuffer;
                board.Post.BloomColorTexture = bloomOutput.Texture;

                u32 mipW = postProcessWidth / 2u;
                u32 mipH = postProcessHeight / 2u;
                for (u32 i = 0; i < 5u; ++i)
                {
                    if (mipW < 2u || mipH < 2u)
                        break;

                    RGResourceDesc mipDesc;
                    mipDesc.Kind = RGResourceHandle::Kind::Framebuffer;
                    mipDesc.Format = RGResourceFormat::RGBA16Float;
                    mipDesc.Width = mipW;
                    mipDesc.Height = mipH;
                    mipDesc.DebugName = "BloomMip" + std::to_string(i);
                    board.Scratch.BloomMips[i] = declareGraphOnlyFramebuffer(mipDesc.DebugName.ToView(), mipDesc);

                    mipW /= 2u;
                    mipH /= 2u;
                }
            }
        }

        // DOFColor is declared only when DOF is enabled.
        if (pipeline.PostProcessPasses.DOF && config.DOFEnabled &&
            pipeline.PostProcessPasses.DOF->IsReadyForExecution())
        {
            const auto dofOutput = declareGraphOnlyPostProcessOutput(
                ResourceNames::DOFColor,
                ResourceNames::DOFColorTexture,
                RGResourceFormat::RGBA16Float);
            board.Post.DOFColor = dofOutput.Framebuffer;
            board.Post.DOFColorTexture = dofOutput.Texture;
        }

        // MotionBlurColor is declared only when motion blur is enabled.
        if (pipeline.PostProcessPasses.MotionBlur && config.MotionBlurEnabled &&
            pipeline.PostProcessPasses.MotionBlur->IsReadyForExecution())
        {
            const auto motionBlurOutput = declareGraphOnlyPostProcessOutput(
                ResourceNames::MotionBlurColor,
                ResourceNames::MotionBlurColorTexture,
                RGResourceFormat::RGBA16Float);
            board.Post.MotionBlurColor = motionBlurOutput.Framebuffer;
            board.Post.MotionBlurColorTexture = motionBlurOutput.Texture;
        }

        // TAAColor is declared only when TAA actually runs — which is NOT the same
        // as TAAEnabled once FSR2 can suppress it (#684). Declaring it while the
        // pass is off leaves a resource with no producer, and a consumer that
        // selects it culls the entire chain behind it. Both gates read the same
        // predicate for exactly that reason.
        if (pipeline.PostProcessPasses.TAA && config.EngineTAA &&
            pipeline.PostProcessPasses.TAA->IsReadyForExecution())
        {
            // Two attachments (#1533): 0 is the frame the chain shows, sharpened;
            // 1 is the resolve before the sharpen, the one TAAHistory keeps
            // (TAARenderPass::Setup says why the history must not be sharpened).
            RGResourceDesc taaDesc;
            taaDesc.Kind = RGResourceHandle::Kind::Framebuffer;
            taaDesc.Width = postProcessWidth;
            taaDesc.Height = postProcessHeight;
            taaDesc.Format = TAARenderPass::kTargetFormat;
            taaDesc.Attachments = { TAARenderPass::kTargetFormat, TAARenderPass::kTargetFormat };
            taaDesc.DebugName = ResourceNames::TAAColor;
            board.Post.TAAColor = declareGraphOnlyFramebuffer(ResourceNames::TAAColor, taaDesc);
            board.Post.TAAColorTexture =
                board.Post.TAAColor.IsValid()
                    ? graph.CreateFramebufferAttachmentView(ResourceNames::TAAColorTexture, board.Post.TAAColor, 0u)
                    : RGTextureHandle{};
        }

        // CloudsColor is declared only when the cloudscape is enabled (issue
        // #633); the two half-resolution scratch framebuffers (raymarch
        // output + temporal resolve) ride the same gate. Both gates are
        // part of the declaration configuration.
        if (pipeline.PostProcessPasses.Cloudscape && config.CloudscapeEnabled &&
            pipeline.PostProcessPasses.Cloudscape->IsReadyForExecution())
        {
            const auto cloudsOutput = declareGraphOnlyPostProcessOutput(
                ResourceNames::CloudsColor,
                ResourceNames::CloudsColorTexture,
                CloudscapeRenderPass::kTargetFormat);
            board.Post.CloudsColor = cloudsOutput.Framebuffer;
            board.Post.CloudsColorTexture = cloudsOutput.Texture;

            const auto& cloudsSpec = pipeline.PostProcessPasses.Cloudscape->GetFramebufferSpecification();
            if (cloudsSpec.Width > 0u && cloudsSpec.Height > 0u)
            {
                RGResourceDesc cloudsHalfDesc;
                cloudsHalfDesc.Kind = RGResourceHandle::Kind::Framebuffer;
                cloudsHalfDesc.Format = CloudscapeRenderPass::kTargetFormat;
                cloudsHalfDesc.Width = (cloudsSpec.Width + 1u) / 2u;
                cloudsHalfDesc.Height = (cloudsSpec.Height + 1u) / 2u;
                cloudsHalfDesc.DebugName = ResourceNames::CloudsRaw;
                board.Scratch.CloudsRaw = declareGraphOnlyFramebuffer(ResourceNames::CloudsRaw, cloudsHalfDesc);

                cloudsHalfDesc.DebugName = ResourceNames::CloudsResolved;
                board.Scratch.CloudsResolved = declareGraphOnlyFramebuffer(ResourceNames::CloudsResolved, cloudsHalfDesc);
            }
        }

        // PrecipitationColor is declared only when screen FX are active.
        if (pipeline.PostProcessPasses.Precipitation && config.PrecipitationScreenEffects &&
            pipeline.PostProcessPasses.Precipitation->IsReadyForExecution())
        {
            const auto precipitationOutput = declareGraphOnlyPostProcessOutput(
                ResourceNames::PrecipitationColor,
                ResourceNames::PrecipitationColorTexture,
                RGResourceFormat::RGBA16Float);
            board.Post.PrecipitationColor = precipitationOutput.Framebuffer;
            board.Post.PrecipitationColorTexture = precipitationOutput.Texture;
        }

        // FogColor is declared only when fog is enabled.
        if (pipeline.PostProcessPasses.Fog && config.FogEnabled &&
            pipeline.PostProcessPasses.Fog->IsReadyForExecution())
        {
            const auto fogOutput = declareGraphOnlyPostProcessOutput(
                ResourceNames::FogColor,
                ResourceNames::FogColorTexture,
                RGResourceFormat::RGBA16Float);
            board.Post.FogColor = fogOutput.Framebuffer;
            board.Post.FogColorTexture = fogOutput.Texture;

            const auto& fogSpec = pipeline.PostProcessPasses.Fog->GetFramebufferSpecification();
            if (fogSpec.Width > 0u && fogSpec.Height > 0u)
            {
                RGResourceDesc fogHalfDesc;
                fogHalfDesc.Kind = RGResourceHandle::Kind::Framebuffer;
                fogHalfDesc.Format = RGResourceFormat::RGBA16Float;
                fogHalfDesc.Width = (fogSpec.Width + 1u) / 2u;
                fogHalfDesc.Height = (fogSpec.Height + 1u) / 2u;
                fogHalfDesc.DebugName = ResourceNames::FogHalfRes;
                board.Scratch.FogHalfRes = declareGraphOnlyFramebuffer(ResourceNames::FogHalfRes, fogHalfDesc);
            }
        }

        // Extracted effect sub-chain. Each handle is
        // declared only when its effect is enabled so downstream consumers
        // can rely on IsValid() as the canonical "effect ran" signal.
        // ToneMap is declared unconditionally (no settings gate).
        if (pipeline.PostProcessPasses.ChromAberration && config.ChromaticAberrationEnabled &&
            pipeline.PostProcessPasses.ChromAberration->IsReadyForExecution())
        {
            const auto chromAbOutput = declareGraphOnlyPostProcessOutput(
                ResourceNames::ChromAbColor,
                ResourceNames::ChromAbColorTexture,
                RGResourceFormat::RGBA16Float);
            board.Post.ChromAbColor = chromAbOutput.Framebuffer;
            board.Post.ChromAbColorTexture = chromAbOutput.Texture;
        }
        if (pipeline.PostProcessPasses.ColorGrading && config.ColorGradingEnabled &&
            pipeline.PostProcessPasses.ColorGrading->IsReadyForExecution())
        {
            const auto colorGradingOutput = declareGraphOnlyPostProcessOutput(
                ResourceNames::ColorGradingColor,
                ResourceNames::ColorGradingColorTexture,
                RGResourceFormat::RGBA16Float);
            board.Post.ColorGradingColor = colorGradingOutput.Framebuffer;
            board.Post.ColorGradingColorTexture = colorGradingOutput.Texture;
        }
        if (pipeline.PostProcessPasses.ToneMap && pipeline.PostProcessPasses.ToneMap->IsReadyForExecution())
        {
            const auto toneMapOutput = declareGraphOnlyPostProcessOutput(
                ResourceNames::ToneMapColor,
                ResourceNames::ToneMapColorTexture,
                RGResourceFormat::RGBA16Float);
            board.Post.ToneMapColor = toneMapOutput.Framebuffer;
            board.Post.ToneMapColorTexture = toneMapOutput.Texture;
        }

        // UpscalerColor (CAS / RCAS sharpening) is declared when CAS is enabled OR
        // FSR1 upscaling is active (which uses the RCAS kernel in the same pass) —
        // but NOT on the FSR2 path, which does its own RCAS before tone mapping.
        // Same predicate as the enable site above, and it has to be: declaring
        // this while the pass is off made UICompositePass select an unwritten
        // UpscalerColor and culled the whole post chain back to ScenePass, for a
        // silently black frame (#684).
        // It runs post-tonemap on the LDR image; carries LDR values in an
        // RGBA16Float target to match the ToneMapColor it consumes.
        if (pipeline.PostProcessPasses.Upscaler && config.LateSharpen &&
            pipeline.PostProcessPasses.Upscaler->IsReadyForExecution())
        {
            const auto upscalerOutput = declareGraphOnlyPostProcessOutput(
                ResourceNames::UpscalerColor,
                ResourceNames::UpscalerColorTexture,
                RGResourceFormat::RGBA16Float);
            board.Post.UpscalerColor = upscalerOutput.Framebuffer;
            board.Post.UpscalerColorTexture = upscalerOutput.Texture;
        }

        // The display-resolution targets after the tone map hold the COMPOSITION
        // space (DisplayOutput.h): [0, 1] in SDR, where RGBA8 is exact and was
        // always the format, and values above 1.0 in an HDR output mode (#1353),
        // which an UNORM target would clip to UI white.
        const RGResourceFormat postToneMapFormat = config.HdrPostChain ? RGResourceFormat::RGBA16Float
                                                                       : RGResourceFormat::RGBA8UNorm;
        if (pipeline.PostProcessPasses.Vignette && config.VignetteEnabled &&
            pipeline.PostProcessPasses.Vignette->IsReadyForExecution())
        {
            const auto vignetteOutput = declareGraphOnlyPostProcessOutput(
                ResourceNames::VignetteColor,
                ResourceNames::VignetteColorTexture,
                postToneMapFormat);
            board.Post.VignetteColor = vignetteOutput.Framebuffer;
            board.Post.VignetteColorTexture = vignetteOutput.Texture;
        }

        // Only declare FXAAColor when FXAA is active so
        // downstream consumers can rely on `board.Post.FXAAColor.IsValid()` as
        // the canonical "anti-aliased post-process available" signal.
        if (pipeline.PostProcessPasses.FXAA && config.FXAAEnabled &&
            pipeline.PostProcessPasses.FXAA->IsReadyForExecution())
        {
            const auto fxaaOutput = declareGraphOnlyPostProcessOutput(
                ResourceNames::FXAAColor,
                ResourceNames::FXAAColorTexture,
                postToneMapFormat);
            board.Post.FXAAColor = fxaaOutput.Framebuffer;
            board.Post.FXAAColorTexture = fxaaOutput.Texture;
        }

        // Gated on the selection itself (the toggle AND a non-empty
        // selection), which the configuration carries as one field.
        if (pipeline.PostProcessPasses.SelectionOutline &&
            config.SelectionOutlineActive &&
            pipeline.PostProcessPasses.SelectionOutline->IsReadyForExecution())
        {
            const auto selectionOutlineOutput = declareGraphOnlyPostProcessOutput(
                ResourceNames::SelectionOutlineColor,
                ResourceNames::SelectionOutlineColorTexture,
                postToneMapFormat);
            board.Post.SelectionOutlineColor = selectionOutlineOutput.Framebuffer;
            board.Post.SelectionOutlineColorTexture = selectionOutlineOutput.Texture;

            const auto& outlineSpec = pipeline.PostProcessPasses.SelectionOutline->GetFramebufferSpecification();
            if (outlineSpec.Width > 0u && outlineSpec.Height > 0u)
            {
                RGResourceDesc jfaDesc;
                jfaDesc.Kind = RGResourceHandle::Kind::Framebuffer;
                jfaDesc.Format = RGResourceFormat::RGBA32Float;
                jfaDesc.Width = outlineSpec.Width;
                jfaDesc.Height = outlineSpec.Height;

                jfaDesc.DebugName = "JFAPing";
                board.Scratch.JFAPing = declareGraphOnlyFramebuffer("JFAPing", jfaDesc);

                jfaDesc.DebugName = "JFAPong";
                board.Scratch.JFAPong = declareGraphOnlyFramebuffer("JFAPong", jfaDesc);
            }
        }

        // Overdraw heatmap debug view (#519). Declared only when the debug flag is
        // on AND the heatmap composite shader is ready (IsReadyForExecution).
        // Without the readiness gate, toggling the view on before the (possibly
        // async) shader finishes compiling would still declare OverdrawColor;
        // Execute() would then no-op on shaderReady==false and leave the
        // graph-allocated target with stale/uninitialised contents for
        // UICompositePass/FinalRenderPass to pick up. Display-res LDR target: it
        // runs late (post tone-map) and replaces the composite. While off (or
        // not yet ready), the resource is absent and downstream aliases back to
        // the normal chain.
        if (pipeline.PostProcessPasses.Overdraw && pipeline.PostProcessPasses.Overdraw->IsReadyForExecution() &&
            config.OverdrawDebugView)
        {
            const auto overdrawOutput = declareGraphOnlyPostProcessOutput(
                ResourceNames::OverdrawColor,
                ResourceNames::OverdrawColorTexture,
                postToneMapFormat);
            board.Post.OverdrawColor = overdrawOutput.Framebuffer;
            board.Post.OverdrawColorTexture = overdrawOutput.Texture;
        }

        if (pipeline.PostProcessPasses.UIComposite)
        {
            RGResourceDesc uiCompositeDesc;
            uiCompositeDesc.Kind = RGResourceHandle::Kind::Framebuffer;
            uiCompositeDesc.Width = postProcessWidth;
            uiCompositeDesc.Height = postProcessHeight;
            uiCompositeDesc.Attachments = { postToneMapFormat, RGResourceFormat::R32Int, RGResourceFormat::RG16Float };
            uiCompositeDesc.DebugName = ResourceNames::UIComposite;
            board.Post.UIComposite = graph.DeclareTransientFramebuffer(ResourceNames::UIComposite, uiCompositeDesc);
            board.Post.UICompositeTexture = graph.CreateFramebufferAttachmentView(ResourceNames::UICompositeTexture, board.Post.UIComposite, 0u);
        }

        // Colour-vision adaptation target (issue #458). Declared only when a
        // mode is active AND the shader is ready — same readiness gate as
        // Overdraw above: without it, toggling a mode before the (possibly
        // async) shader finishes compiling would declare ColorBlindColor while
        // Execute() no-ops, leaving FinalPass to present an uninitialised
        // target. Display-res LDR, matching the UIComposite RT0 it consumes.
        if (pipeline.PostProcessPasses.ColorBlind &&
            config.ColorBlind != ColorBlindMode::None &&
            pipeline.PostProcessPasses.ColorBlind->IsReadyForExecution())
        {
            const auto colorBlindOutput = declareGraphOnlyPostProcessOutput(
                ResourceNames::ColorBlindColor,
                ResourceNames::ColorBlindColorTexture,
                postToneMapFormat);
            board.Post.ColorBlindColor = colorBlindOutput.Framebuffer;
            board.Post.ColorBlindColorTexture = colorBlindOutput.Texture;
        }

        // Default framebuffer / swapchain target represented as an imported
        // external output resource. Backing framebuffer is null by design;
        // FinalPass presents via RGCommandContext::BindDefaultFramebuffer().
        board.Post.Backbuffer = graph.ImportFramebuffer(
            ResourceNames::Backbuffer, nullptr,
            RGResourceDesc::FromHandleKind(RGResourceHandle::Kind::Framebuffer, ResourceNames::Backbuffer));

        // ------------------------------------------------------------------
        // OIT buffers
        // ------------------------------------------------------------------
        // OIT graph resources are declared only when weighted-blended OIT is
        // *actually* active for this frame. Skipping the declaration when OIT
        // is disabled means transparent contributor
        // passes (Particle / Water / Decal) bail out of their
        // `builder.Write(board.OIT.OITAccum, ...)` declarations
        // (`if (board.OIT.OITAccum.IsValid())` is already guarded), so the
        // graph never sees write edges into a buffer that nothing reads.
        // OITPreparePass and OITResolvePass also self-skip via `m_Enabled`.
        if (const bool oitActive = config.OITEnabled && pipeline.SceneCompositePasses.OITResolve; oitActive)
        {
            // Declare as a shared transient MRT framebuffer (RT0 = RGBA32F
            // accumulation, kOITAccumFormat -- see there for why not 16F;
            // RT1 = RG16F revealage, depth = DEPTH24_STENCIL8).
            // Both blackboard handles point to the same physical transient FB;
            // passes distinguish the two colour attachments by index (0 and 1).
            RGResourceDesc oitDesc;
            oitDesc.Kind = RGResourceHandle::Kind::Framebuffer;
            oitDesc.Width = postProcessWidth;
            oitDesc.Height = postProcessHeight;
            oitDesc.Attachments = {
                kOITAccumFormat,
                RGResourceFormat::RG16Float,
                RGResourceFormat::Depth24Stencil8
            };
            oitDesc.DebugName = ResourceNames::OITBuffer;

            const auto oitHandle = graph.DeclareTransientFramebuffer(ResourceNames::OITBuffer, oitDesc);
            board.OIT.OITBuffer = oitHandle;
            board.OIT.OITAccum = graph.CreateFramebufferAttachmentView(ResourceNames::OITAccum, oitHandle, 0u);
            board.OIT.OITRevealage = graph.CreateFramebufferAttachmentView(ResourceNames::OITRevealage, oitHandle, 1u);
            board.OIT.OITDepthAttachment = graph.CreateFramebufferDepthAttachmentView(ResourceNames::OITDepthAttachment, oitHandle);
        }

        // ------------------------------------------------------------------
        // Temporal histories (imported from prior frame)
        // ------------------------------------------------------------------
        // TAAHistory is a registry history (#1348) at the TAA pass's display
        // size, imported only when the previous frame produced a valid one and
        // nothing has invalidated it since. The registry's validity key is part
        // of the declaration configuration, so a history that becomes valid or
        // is invalidated re-runs this block. Gated on TAA running, as its pass
        // is: a history acquired while TAA is off is never released by the
        // populate sweep, and stays allocated for nothing.
        if (pipeline.PostProcessPasses.TAA && config.EngineTAA)
        {
            const auto& taaSpec = pipeline.PostProcessPasses.TAA->GetFramebufferSpecification();
            if (taaSpec.Width > 0u && taaSpec.Height > 0u)
            {
                TemporalHistoryDescriptor descriptor;
                descriptor.Width = taaSpec.Width;
                descriptor.Height = taaSpec.Height;
                descriptor.Format = kTemporalHistoryFormat;
                descriptor.LayoutVersion = kTAAHistoryLayoutVersion;
                board.Temporal.TAAHistory = graph.AcquireTemporalHistory(
                                                     kTAAHistoryKey, descriptor, kSSGIHistoryDependencies,
                                                     ResourceNames::TAAHistory)
                                                .Previous;
            }
        }

        // TAA's surface plane (#1256). Gated on the pass running AND on a
        // velocity target existing: without RT3 there is nothing to snapshot,
        // and the forward paths that reconstruct velocity from depth carry no
        // coverage at all. The shader's own u_HasSurfaceHistory gate means an
        // absent plane costs the term nothing rather than reading garbage.
        if (pipeline.PostProcessPasses.TAA && config.EngineTAA && board.Scene.SceneVelocity.IsValid())
        {
            const auto& taaSurfaceSpec = pipeline.PostProcessPasses.TAA->GetFramebufferSpecification();
            if (taaSurfaceSpec.Width > 0u && taaSurfaceSpec.Height > 0u)
            {
                TemporalHistoryDescriptor descriptor;
                descriptor.Width = taaSurfaceSpec.Width;
                descriptor.Height = taaSurfaceSpec.Height;
                descriptor.Format = kTemporalHistoryFormat;
                descriptor.LayoutVersion = kTAASurfaceHistoryLayoutVersion;
                const auto surfaceBinding = graph.AcquireTemporalHistory(
                    kTAASurfaceHistoryKey, descriptor, kSSGIHistoryDependencies,
                    ResourceNames::TAASurfaceHistory);
                board.Temporal.TAASurfaceHistory = surfaceBinding.Previous;
            }
        }

        // CloudsHistory (issue #633): half-resolution resolved-cloud
        // accumulation — the same registry mechanics as TAAHistory above, at
        // ceil(viewport/2) to match the CloudsResolved scratch the pass
        // extracts from.
        if (pipeline.PostProcessPasses.Cloudscape)
        {
            const auto& cloudsSpec = pipeline.PostProcessPasses.Cloudscape->GetFramebufferSpecification();
            if (cloudsSpec.Width > 0u && cloudsSpec.Height > 0u)
            {
                TemporalHistoryDescriptor descriptor;
                descriptor.Width = (cloudsSpec.Width + 1u) / 2u;
                descriptor.Height = (cloudsSpec.Height + 1u) / 2u;
                descriptor.Format = kTemporalHistoryFormat;
                descriptor.LayoutVersion = kCloudsHistoryLayoutVersion;
                board.Temporal.CloudsHistory = graph.AcquireTemporalHistory(
                                                        kCloudsHistoryKey, descriptor, kSSGIHistoryDependencies,
                                                        ResourceNames::CloudsHistory)
                                                   .Previous;
            }
        }

        // SSGIHistory / SSRHistory (issue #902): the per-pass stochastic-signal
        // accumulators. Unlike TAA and the cloudscape above, these are gated on
        // the pass having actually declared its scratch this frame — SSR and
        // SSGI are both off by default and deferred-only, so an unconditional
        // acquire would hold scene-band RGBA16F textures for every scene that
        // never enables them.
        if (board.Scratch.SSGIResolved.IsValid())
        {
            TemporalHistoryDescriptor descriptor;
            // The trace band, not the scene band: the resolve reads and writes
            // these at the resolution the chain runs at (issue #708). Sizing
            // them at the scene band while the resolve runs at half would make
            // every reprojected fetch land at a quarter of the intended
            // position — a silent, uniform smear rather than an error.
            descriptor.Width = ssgiTraceWidth;
            descriptor.Height = ssgiTraceHeight;
            descriptor.Format = kTemporalHistoryFormat;
            descriptor.LayoutVersion = kSSGIHistoryLayoutVersion;
            const auto binding = graph.AcquireTemporalHistory(
                kSSGIHistoryKey, descriptor, kSSGIHistoryDependencies, ResourceNames::SSGIHistory);
            board.Temporal.SSGIHistory = binding.Previous;

            const auto surfaceBinding = graph.AcquireTemporalHistory(
                kSSGISurfaceHistoryKey, descriptor, kSSGIHistoryDependencies, ResourceNames::SSGISurfaceHistory);
            board.Temporal.SSGISurfaceHistory = surfaceBinding.Previous;

            const auto firstMomentsBinding = graph.AcquireTemporalHistory(
                kSSGIFirstMomentsHistoryKey, descriptor, kSSGIHistoryDependencies,
                ResourceNames::SSGIMomentsFirstHistory);
            const auto secondMomentsBinding = graph.AcquireTemporalHistory(
                kSSGISecondMomentsHistoryKey, descriptor, kSSGIHistoryDependencies,
                ResourceNames::SSGIMomentsSecondHistory);
            board.Temporal.SSGIMomentsFirstHistory = firstMomentsBinding.Previous;
            board.Temporal.SSGIMomentsSecondHistory = secondMomentsBinding.Previous;
        }

        // Ray-traced shadow history (issue #1056), gated on the pass having
        // declared its scratch this frame for exactly the reason SSGI's is: the
        // technique is off by default and deferred-only, so an unconditional
        // acquire would hold three scene-band RGBA16F textures for every scene
        // that never asks for a ray-traced shadow.
        if (board.Scratch.RayTracedShadowResolved.IsValid())
        {
            TemporalHistoryDescriptor descriptor;
            descriptor.Width = sceneBandWidth;
            descriptor.Height = sceneBandHeight;
            descriptor.Format = kTemporalHistoryFormat;
            descriptor.LayoutVersion = kRayTracedShadowHistoryLayoutVersion;

            const auto visibilityBinding =
                graph.AcquireTemporalHistory(kRayTracedShadowHistoryKey, descriptor, kSSGIHistoryDependencies,
                                             ResourceNames::RayTracedShadowHistory);
            board.Temporal.RayTracedShadowHistory = visibilityBinding.Previous;

            const auto surfaceBinding =
                graph.AcquireTemporalHistory(kRayTracedShadowSurfaceHistoryKey, descriptor, kSSGIHistoryDependencies,
                                             ResourceNames::RayTracedShadowSurfaceHistory);
            board.Temporal.RayTracedShadowSurfaceHistory = surfaceBinding.Previous;

            const auto momentsBinding =
                graph.AcquireTemporalHistory(kRayTracedShadowMomentsHistoryKey, descriptor, kSSGIHistoryDependencies,
                                             ResourceNames::RayTracedShadowMomentsHistory);
            board.Temporal.RayTracedShadowMomentsHistory = momentsBinding.Previous;
        }

        // ReSTIR DI's five planes (issue #1140), gated on the pass having
        // declared its radiance target this frame for the reason the ones above
        // are: the tier is off by default and five scene-band RGBA32F textures
        // are not free.
        //
        // The dependency set is the REPROJECTING one, not the path tracer's.
        // Reservoirs are reprojected through the velocity buffer and gated
        // per-pixel by the #976 validity layer, so a moving camera and a moving
        // object are both handled per pixel and must NOT throw the whole history
        // away — which is exactly the distinction
        // TemporalHistoryDependency::SceneContent draws, and why this tier does
        // not declare it.
        if (board.Lighting.ReSTIRDIRadiance.IsValid())
        {
            TemporalHistoryDescriptor descriptor;
            descriptor.Width = sceneBandWidth;
            descriptor.Height = sceneBandHeight;
            descriptor.Format = ImageFormat::RGBA32F;
            descriptor.LayoutVersion = kReSTIRDIHistoryLayoutVersion;

            const auto reservoirSampleBinding = graph.AcquireTemporalHistory(
                kReSTIRDIReservoirSampleHistoryKey, descriptor, kReSTIRDIHistoryDependencies,
                ResourceNames::ReSTIRDIReservoirSampleHistory);
            board.Temporal.ReSTIRDIReservoirSampleHistory = reservoirSampleBinding.Previous;

            const auto reservoirRadianceBinding = graph.AcquireTemporalHistory(
                kReSTIRDIReservoirRadianceHistoryKey, descriptor, kReSTIRDIHistoryDependencies,
                ResourceNames::ReSTIRDIReservoirRadianceHistory);
            board.Temporal.ReSTIRDIReservoirRadianceHistory = reservoirRadianceBinding.Previous;

            const auto reservoirStateBinding = graph.AcquireTemporalHistory(
                kReSTIRDIReservoirStateHistoryKey, descriptor, kReSTIRDIHistoryDependencies,
                ResourceNames::ReSTIRDIReservoirStateHistory);
            board.Temporal.ReSTIRDIReservoirStateHistory = reservoirStateBinding.Previous;

            const auto restirSurfaceBinding =
                graph.AcquireTemporalHistory(kReSTIRDISurfaceHistoryKey, descriptor, kReSTIRDIHistoryDependencies,
                                             ResourceNames::ReSTIRDISurfaceHistory);
            board.Temporal.ReSTIRDISurfaceHistory = restirSurfaceBinding.Previous;

            const auto restirMomentsBinding =
                graph.AcquireTemporalHistory(kReSTIRDIMomentsHistoryKey, descriptor, kReSTIRDIHistoryDependencies,
                                             ResourceNames::ReSTIRDIMomentsHistory);
            board.Temporal.ReSTIRDIMomentsHistory = restirMomentsBinding.Previous;

            // READ THE RECORDED LAYOUT VERSIONS BACK, and tell the pass.
            //
            // ReSTIRDIPass cannot derive this itself: the registry drops a
            // history whose descriptor changed, so from inside Execute a version
            // bump is indistinguishable from a resize or a first frame. Here is
            // the only place that can see what the registry actually holds — so
            // this is where ReSTIRDIFallbackReason::LayoutVersionMismatch gets a
            // real input. It was a hard-coded `true` in the pass first, which
            // made that reason unreachable in precisely the case it names.
            //
            // All five share `descriptor` today, so today this is always true.
            // What it exists to catch is a SIXTH plane, or a second acquire site,
            // pinned to a stale version constant — which would otherwise
            // reinterpret last frame's reservoirs under the wrong packing and
            // produce a plausible wrong image with nothing in the log.
            if (SceneCompositePasses.ReSTIRDI)
            {
                const auto& historyRegistry = graph.GetTemporalHistoryRegistry();
                const std::array restirTokens{ reservoirSampleBinding.Token, reservoirRadianceBinding.Token,
                                               reservoirStateBinding.Token, restirSurfaceBinding.Token,
                                               restirMomentsBinding.Token };
                bool restirLayoutMatches = true;
                for (const auto& token : restirTokens)
                {
                    const TemporalHistoryDescriptor* recorded = historyRegistry.GetDescriptor(token);
                    // A token with no descriptor is a plane the registry never
                    // took, which is the ordinary first-frame path and the other
                    // reasons already cover it — not a version disagreement.
                    if (recorded != nullptr && recorded->LayoutVersion != ReSTIR::kReservoirLayoutVersion)
                    {
                        restirLayoutMatches = false;
                        break;
                    }
                }
                SceneCompositePasses.ReSTIRDI->SetHistoryLayoutMatches(restirLayoutMatches);
            }
        }

        // ReSTIR GI's five planes (#1169), gated on its radiance target having
        // been declared this frame for the reason DI's are: the tier is off by
        // default and five scene-band RGBA32F planes are not free.
        if (board.Lighting.ReSTIRGIRadiance.IsValid())
        {
            TemporalHistoryDescriptor descriptor;
            descriptor.Width = sceneBandWidth;
            descriptor.Height = sceneBandHeight;
            descriptor.Format = ImageFormat::RGBA32F;
            descriptor.LayoutVersion = kReSTIRGIHistoryLayoutVersion;

            const auto giSampleBinding = graph.AcquireTemporalHistory(
                kReSTIRGIReservoirSampleHistoryKey, descriptor, kReSTIRGIHistoryDependencies,
                ResourceNames::ReSTIRGIReservoirSampleHistory);
            board.Temporal.ReSTIRGIReservoirSampleHistory = giSampleBinding.Previous;

            const auto giRadianceBinding = graph.AcquireTemporalHistory(
                kReSTIRGIReservoirRadianceHistoryKey, descriptor, kReSTIRGIHistoryDependencies,
                ResourceNames::ReSTIRGIReservoirRadianceHistory);
            board.Temporal.ReSTIRGIReservoirRadianceHistory = giRadianceBinding.Previous;

            const auto giStateBinding = graph.AcquireTemporalHistory(
                kReSTIRGIReservoirStateHistoryKey, descriptor, kReSTIRGIHistoryDependencies,
                ResourceNames::ReSTIRGIReservoirStateHistory);
            board.Temporal.ReSTIRGIReservoirStateHistory = giStateBinding.Previous;

            const auto giSurfaceBinding = graph.AcquireTemporalHistory(
                kReSTIRGISurfaceHistoryKey, descriptor, kReSTIRGIHistoryDependencies,
                ResourceNames::ReSTIRGISurfaceHistory);
            board.Temporal.ReSTIRGISurfaceHistory = giSurfaceBinding.Previous;

            const auto giMomentsBinding = graph.AcquireTemporalHistory(
                kReSTIRGIMomentsHistoryKey, descriptor, kReSTIRGIHistoryDependencies,
                ResourceNames::ReSTIRGIMomentsHistory);
            board.Temporal.ReSTIRGIMomentsHistory = giMomentsBinding.Previous;

            // READ THE RECORDED LAYOUT VERSIONS BACK, and tell the pass - the same
            // arrangement, and the same reason, as DI's above: from inside Execute
            // a version bump is indistinguishable from a resize or a first frame,
            // because the registry drops a mismatched history before a handle ever
            // gets there. This is the only place that can see what the registry
            // actually holds, so this is where
            // ReSTIRGIFallbackReason::LayoutVersionMismatch gets a real input.
            if (SceneCompositePasses.ReSTIRGI)
            {
                const auto& historyRegistry = graph.GetTemporalHistoryRegistry();
                const std::array giTokens{ giSampleBinding.Token, giRadianceBinding.Token,
                                           giStateBinding.Token, giSurfaceBinding.Token,
                                           giMomentsBinding.Token };
                bool giLayoutMatches = true;
                for (const auto& token : giTokens)
                {
                    const TemporalHistoryDescriptor* recorded = historyRegistry.GetDescriptor(token);
                    // A token with no descriptor is a plane the registry never
                    // took, which is the ordinary first-frame path and the other
                    // reasons already cover it - not a version disagreement.
                    if (recorded != nullptr && recorded->LayoutVersion != ReSTIR::kGIReservoirLayoutVersion)
                    {
                        giLayoutMatches = false;
                        break;
                    }
                }
                SceneCompositePasses.ReSTIRGI->SetHistoryLayoutMatches(giLayoutMatches);
            }
        }

        // The GPU path tracer's accumulation (issue #1055), gated on its target
        // having been declared this frame for the reason the two above are:
        // the tracer is off by default and four scene-band RGBA32F planes are
        // not free. Every plane goes through the registry — no private
        // mechanism — so a camera cut, a projection change, a resize or a scene
        // reset restarts the sum the same way it drops every other history,
        // and the SceneContent dependency is what makes a scene MUTATION
        // (a dirty record after commit) restart it alone.
        if (board.Post.PathTracerColor.IsValid())
        {
            TemporalHistoryDescriptor descriptor;
            descriptor.Width = sceneBandWidth;
            descriptor.Height = sceneBandHeight;
            descriptor.Format = ImageFormat::RGBA32F;
            descriptor.LayoutVersion = kPathTracerHistoryLayoutVersion;

            board.Temporal.PathTracerHistory =
                graph.AcquireTemporalHistory(kPathTracerHistoryKey, descriptor, kPathTracerHistoryDependencies,
                                             ResourceNames::PathTracerHistory)
                    .Previous;
            board.Temporal.PathTracerMomentsHistory =
                graph.AcquireTemporalHistory(kPathTracerMomentsHistoryKey, descriptor, kPathTracerHistoryDependencies,
                                             ResourceNames::PathTracerMomentsHistory)
                    .Previous;
            board.Temporal.PathTracerAlbedoHistory =
                graph.AcquireTemporalHistory(kPathTracerAlbedoHistoryKey, descriptor, kPathTracerHistoryDependencies,
                                             ResourceNames::PathTracerAlbedoHistory)
                    .Previous;
            board.Temporal.PathTracerNormalHistory =
                graph.AcquireTemporalHistory(kPathTracerNormalHistoryKey, descriptor, kPathTracerHistoryDependencies,
                                             ResourceNames::PathTracerNormalHistory)
                    .Previous;
        }

        if (board.Scratch.SSRResolved.IsValid())
        {
            TemporalHistoryDescriptor descriptor;
            descriptor.Width = sceneBandWidth;
            descriptor.Height = sceneBandHeight;
            descriptor.Format = kTemporalHistoryFormat;
            descriptor.LayoutVersion = kSSRHistoryLayoutVersion;
            board.Temporal.SSRHistory = graph.AcquireTemporalHistory(
                                                 kSSRHistoryKey, descriptor, kSSGIHistoryDependencies,
                                                 ResourceNames::SSRHistory)
                                            .Previous;
        }

        // (The 2D FogHistory sink/import died with the screen-space fog
        // raymarch — the froxel fog's temporal accumulation lives in
        // VolumetricFogPass's own 3D scatter volume, issue #435.)

        // ------------------------------------------------------------------
        // IBL resources
        // ------------------------------------------------------------------
        // Handle imports since issue #691. The IBL trio used to
        // carry a SECOND, native currency purely so these three lines could
        // import it — the last reason SetGlobalIBL took both. That parameter
        // triple is gone with it.
        if (config.IrradianceMap.IsValid())
        {
            board.IBL.IrradianceMap = graph.ImportTextureHandle(
                ResourceNames::IrradianceMap, config.IrradianceMap,
                RGResourceDesc::FromHandleKind(RGResourceHandle::Kind::TextureCube, ResourceNames::IrradianceMap));
        }
        if (config.PrefilterMap.IsValid())
        {
            board.IBL.PrefilterMap = graph.ImportTextureHandle(
                ResourceNames::PrefilterMap, config.PrefilterMap,
                RGResourceDesc::FromHandleKind(RGResourceHandle::Kind::TextureCube, ResourceNames::PrefilterMap));
        }
        if (config.BRDFLut.IsValid())
        {
            board.IBL.BrdfLut = graph.ImportTextureHandle(
                ResourceNames::BrdfLut, config.BRDFLut,
                RGResourceDesc::FromHandleKind(RGResourceHandle::Kind::Texture2D, ResourceNames::BrdfLut));
        }

        // ------------------------------------------------------------------
        // Volumetric shadow volume (issue #723)
        // ------------------------------------------------------------------
        // Import-only, so a diagnostic can SEE it. The volume is owned by the
        // VolumetricShadowMap system and written outside the graph entirely
        // (UploadExecutionState, before the graph is even built), so no Read or
        // Write declaration here changes ordering or culling — this exists
        // purely to put it in RenderGraph::GetRegisteredResources() where
        // olo_render_capture_target can slice it.
        //
        // That is not a nicety for THIS feature. Every failure mode in
        // docs/agent-rules/volumetric-cloud-debugging.md presents as the same
        // uniform veil, and the one question that separates them — "does the
        // volume itself hold a gradient, or is it flat?" — is unanswerable from
        // the composited frame. #607 added exactly this for the froxel volumes
        // after a scatter-vs-integrate defect could not be bisected without it.
        //
        // Guarded on validity because the volume is created lazily on the first
        // frame a cascade is enabled, and this runs BEFORE that (the same
        // reason the IBL trio above is guarded): frame 1 imports nothing.
        if (const RHI::ResourceHandle volumetricShadow = config.VolumetricShadowVolume;
            volumetricShadow.IsValid())
        {
            static constexpr const char* kVolumetricShadowTargetName = "VolumetricShadowVolume";
            RGResourceDesc desc =
                RGResourceDesc::FromHandleKind(RGResourceHandle::Kind::Texture3D, kVolumetricShadowTargetName);
            desc.Format = RGResourceFormat::R32Float;
            desc.Width = VolumetricShadowMap::kResolution;
            desc.Height = VolumetricShadowMap::kResolution;
            // Both cascades, stacked: slices [0, kSlicesPerCascade) are the
            // cloud layer and the rest are fog, so a capture's `layer` picks
            // which medium AND which depth along the light in one number.
            desc.DepthOrLayers = VolumetricShadowMap::kVolumeDepth;
            [[maybe_unused]] const RGTextureHandle handle =
                graph.ImportTextureHandle(kVolumetricShadowTargetName, volumetricShadow, desc);
        }

        // A history this populate did not acquire belongs to an effect that
        // stopped declaring it: disabled, stood down, or off this path. Its pass
        // is culled and will never acquire it again, so release it here, or a
        // re-enable resumes the lineage from whenever it last ran and the
        // texture stays allocated meanwhile (#1348). One sweep rather than a
        // branch per effect, so an effect added later cannot be left out.
        (void)graph.ReleaseUnacquiredTemporalHistories(TemporalHistoryInvalidationCause::FeatureToggled);
    }

    auto Renderer3D::RenderPipeline::BuildInputs(Renderer3DData& data) -> RenderPipelineInputs
    {
        RenderPipelineInputs inputs{};
        inputs.Graph = data.RGraph.Raw();
        inputs.ActiveAOTechnique = data.PostProcess.ActiveAOTechnique;

        inputs.Passes.Scene = FrameCorePasses.Scene.Raw();
        inputs.Passes.ScenePrepass = FrameCorePasses.ScenePrepass.Raw();
        inputs.Passes.GPUOcclusionPrepass = FrameCorePasses.GPUOcclusionPrepass.Raw();
        inputs.Passes.FoliagePrepass = FrameCorePasses.FoliagePrepass.Raw();
        inputs.Passes.SceneDepthSnapshot = FrameCorePasses.SceneDepthSnapshot.Raw();
        inputs.Passes.SceneViewNormalsSnapshot = FrameCorePasses.SceneViewNormalsSnapshot.Raw();
        inputs.Passes.SceneVelocitySeed = FrameCorePasses.SceneVelocitySeed.Raw();
        inputs.Passes.Shadow = FrameCorePasses.Shadow.Raw();
        inputs.Passes.DDGIProbeUpdate = FrameCorePasses.DDGIProbeUpdate.Raw();
        inputs.Passes.VirtualShadowMapMark = FrameCorePasses.VirtualShadowMapMark.Raw();
        inputs.Passes.SkeletalDeform = FrameCorePasses.SkeletalDeform.Raw();
        inputs.Passes.RayTracingScene = FrameCorePasses.RayTracingScene.Raw();
        inputs.Passes.DeferredLighting = SceneCompositePasses.DeferredLighting.Raw();
        inputs.Passes.DeferredOpaqueDecal = SceneCompositePasses.DeferredOpaqueDecal.Raw();
        inputs.Passes.DeferredGPUOcclusion = SceneCompositePasses.DeferredGPUOcclusion.Raw();
        inputs.Passes.GBufferEarlyResolve = SceneCompositePasses.GBufferEarlyResolve.Raw();
        inputs.Passes.GBufferResolve = SceneCompositePasses.GBufferResolve.Raw();
        inputs.Passes.PlanarReflection = SceneCompositePasses.PlanarReflection.Raw();
        inputs.Passes.GPUOcclusion = RenderStreamPasses.GPUOcclusion.Raw();
        inputs.Passes.ForwardOverlay = RenderStreamPasses.ForwardOverlay.Raw();
        inputs.Passes.Foliage = RenderStreamPasses.Foliage.Raw();
        inputs.Passes.Groom = RenderStreamPasses.Groom.Raw();
        inputs.Passes.Water = RenderStreamPasses.Water.Raw();
        inputs.Passes.FluidIntermediates = RenderStreamPasses.FluidIntermediates.Raw();
        inputs.Passes.FluidComposite = RenderStreamPasses.FluidComposite.Raw();
        inputs.Passes.VirtualGeometry = RenderStreamPasses.VirtualGeometry.Raw();
        inputs.Passes.ShaderDebugDraw = RenderStreamPasses.ShaderDebugDraw.Raw();
        inputs.Passes.DebugOverlay = RenderStreamPasses.DebugOverlay.Raw();
        inputs.Passes.Decal = RenderStreamPasses.Decal.Raw();
        inputs.Passes.SSAO = SceneCompositePasses.SSAO.Raw();
        inputs.Passes.GTAO = SceneCompositePasses.GTAO.Raw();
        inputs.Passes.SphereProxyAO = SceneCompositePasses.SphereProxyAO.Raw();
        inputs.Passes.RayTracedShadow = SceneCompositePasses.RayTracedShadow.Raw();
        inputs.Passes.ReSTIRDI = SceneCompositePasses.ReSTIRDI.Raw();
        inputs.Passes.ReSTIRPT = SceneCompositePasses.ReSTIRPT.Raw();
        inputs.Passes.ReSTIRGI = SceneCompositePasses.ReSTIRGI.Raw();
        inputs.Passes.Particle = SceneCompositePasses.Particle.Raw();
        inputs.Passes.OITPrepare = SceneCompositePasses.OITPrepare.Raw();
        inputs.Passes.OITResolve = SceneCompositePasses.OITResolve.Raw();
        inputs.Passes.SkinDiffusion = PostProcessPasses.SkinDiffusion.Raw();
        inputs.Passes.SSS = PostProcessPasses.SSS.Raw();
        inputs.Passes.AOApply = PostProcessPasses.AOApply.Raw();
        inputs.Passes.SSGI = PostProcessPasses.SSGI.Raw();
        inputs.Passes.RayTracedReflection = PostProcessPasses.RayTracedReflection.Raw();
        inputs.Passes.SSR = PostProcessPasses.SSR.Raw();
        inputs.Passes.ContactShadow = PostProcessPasses.ContactShadow.Raw();
        inputs.Passes.GpuPathTracer = PostProcessPasses.GpuPathTracer.Raw();
        inputs.Passes.EASU = PostProcessPasses.EASU.Raw();
        inputs.Passes.FSR2 = PostProcessPasses.FSR2.Raw();
        inputs.Passes.DepthVelocityUpscale = PostProcessPasses.DepthVelocityUpscale.Raw();
        inputs.Passes.Bloom = PostProcessPasses.Bloom.Raw();
        inputs.Passes.DOF = PostProcessPasses.DOF.Raw();
        inputs.Passes.MotionBlur = PostProcessPasses.MotionBlur.Raw();
        inputs.Passes.TAA = PostProcessPasses.TAA.Raw();
        inputs.Passes.Cloudscape = PostProcessPasses.Cloudscape.Raw();
        inputs.Passes.Precipitation = PostProcessPasses.Precipitation.Raw();
        inputs.Passes.VolumetricFog = PostProcessPasses.VolumetricFog.Raw();
        inputs.Passes.Fog = PostProcessPasses.Fog.Raw();
        inputs.Passes.ChromAberration = PostProcessPasses.ChromAberration.Raw();
        inputs.Passes.ColorGrading = PostProcessPasses.ColorGrading.Raw();
        inputs.Passes.ToneMap = PostProcessPasses.ToneMap.Raw();
        inputs.Passes.Upscaler = PostProcessPasses.Upscaler.Raw();
        inputs.Passes.Vignette = PostProcessPasses.Vignette.Raw();
        inputs.Passes.FXAA = PostProcessPasses.FXAA.Raw();
        inputs.Passes.SelectionOutline = PostProcessPasses.SelectionOutline.Raw();
        inputs.Passes.Overdraw = PostProcessPasses.Overdraw.Raw();
        inputs.Passes.UIComposite = PostProcessPasses.UIComposite.Raw();
        inputs.Passes.ColorBlind = PostProcessPasses.ColorBlind.Raw();
        inputs.Passes.Final = PostProcessPasses.Final.Raw();

        return inputs;
    }

    void Renderer3D::RenderPipeline::CreateFramePasses(Renderer3DData& data,
                                                       ShaderLibrary& shaderLibrary,
                                                       const FramebufferSpecification& shadowPassSpec,
                                                       const FramebufferSpecification& scenePassSpec,
                                                       const FramebufferSpecification& finalPassSpec)
    {
        // Shadow pass (renders before scene, doesn't need scene framebuffer dimensions)
        FrameCorePasses.Shadow = Ref<ShadowRenderPass>::Create();
        FrameCorePasses.Shadow->SetName("ShadowPass");
        LaunchProgressChannel::Report({ "Preparing render passes", 0, 12 });
        FrameCorePasses.Shadow->Init(shadowPassSpec);
        FrameCorePasses.Shadow->SetShadowMap(data.Shadow.get());

        // Virtual Shadow Map page marking (#702). Registered late in the graph
        // (see RegisterSceneAndLightingNodes) because it needs the finished scene
        // depth; the shadow spec here is only lifetime bookkeeping, since the pass
        // owns no framebuffer at all.
        FrameCorePasses.VirtualShadowMapMark = Ref<VirtualShadowMapMarkPass>::Create();
        FrameCorePasses.VirtualShadowMapMark->SetName("VirtualShadowMapMarkPass");
        FrameCorePasses.VirtualShadowMapMark->Init(shadowPassSpec);
        FrameCorePasses.VirtualShadowMapMark->SetShadowMap(data.Shadow.get());

        // Acceleration-structure build (#978). Owns no framebuffer and reads
        // no graph resource — it consumes the GPU Scene directly and produces
        // a TLAS the graph's resource model cannot represent, which is why it
        // is NeverCull. Wired with the two things it borrows for the session;
        // on a backend without ray tracing its Execute is one predicate.
        // Skinning to memory (#1229). Registered and wired immediately before
        // the acceleration-structure build because it writes the vertex buffers
        // that build reads; the graph carries the edge by name so the ordering
        // survives someone reordering the pipeline.
        FrameCorePasses.SkeletalDeform = Ref<SkeletalDeformPass>::Create();
        FrameCorePasses.SkeletalDeform->SetName("SkeletalDeformPass");
        FrameCorePasses.SkeletalDeform->SetDeformedSurfaceCache(&Renderer3D::GetDeformedSurfaceCache());
        FrameCorePasses.SkeletalDeform->SetRayTracingScene(&Renderer3D::GetRayTracingScene());

        FrameCorePasses.RayTracingScene = Ref<RayTracingScenePass>::Create();
        FrameCorePasses.RayTracingScene->SetName("RayTracingScenePass");
        FrameCorePasses.RayTracingScene->SetRayTracingScene(&Renderer3D::GetRayTracingScene());
        FrameCorePasses.RayTracingScene->SetGPUScene(&Renderer3D::GetGPUScene());
        FrameCorePasses.RayTracingScene->SetVegetationSurfaceCache(&Renderer3D::GetVegetationSurfaceCache());
        FrameCorePasses.RayTracingScene->SetGroomSurfaceCache(&Renderer3D::GetGroomSurfaceCache());
        FrameCorePasses.RayTracingScene->SetDeformedSurfaceCache(&Renderer3D::GetDeformedSurfaceCache());
        FrameCorePasses.RayTracingScene->SetRayTracingProbe(&Renderer3D::GetRayTracingProbe());
        FrameCorePasses.RayTracingScene->SetRayTracingDemand(&Renderer3D::GetRayTracingDemand());

        FrameCorePasses.Scene = Ref<SceneRenderPass>::Create();
        FrameCorePasses.Scene->SetName("ScenePass");
        LaunchProgressChannel::Report({ "Preparing render passes", 1, 12 });
        FrameCorePasses.Scene->Init(scenePassSpec);
        // Forward prepass as its own node (issue #1452): renders the Scene
        // pass's bucket into the Scene pass's target, so it owns neither.
        FrameCorePasses.ScenePrepass = Ref<ScenePrepassRenderPass>::Create(FrameCorePasses.Scene.Raw());
        // The explicit attachment copies for the passes that sample one while
        // drawing into SceneColor (issue #1332). Sized by the Scene pass's spec.
        FrameCorePasses.SceneDepthSnapshot =
            Ref<SceneAttachmentSnapshotPass>::Create(FrameCorePasses.Scene.Raw(), SceneAttachmentSnapshotPass::Attachment::Depth);
        FrameCorePasses.SceneViewNormalsSnapshot =
            Ref<SceneAttachmentSnapshotPass>::Create(FrameCorePasses.Scene.Raw(), SceneAttachmentSnapshotPass::Attachment::ViewNormals);
        // Deferred's velocity, every surface's, for the resolves (#1552).
        FrameCorePasses.SceneVelocitySeed = Ref<SceneVelocitySeedPass>::Create(FrameCorePasses.Scene.Raw());

        // Realtime DDGI probe update (#632) — path-agnostic, self-disables
        // when no Realtime/Hybrid volume is submitted for the frame. All its
        // GPU targets are probe-grid-sized (screen-decoupled), so the shadow
        // spec is only lifetime bookkeeping.
        FrameCorePasses.DDGIProbeUpdate = Ref<DDGIProbeUpdatePass>::Create();
        FrameCorePasses.DDGIProbeUpdate->SetName("DDGIProbeUpdatePass");
        FrameCorePasses.DDGIProbeUpdate->Init(shadowPassSpec);

        // Deferred lighting composition — no-op when Settings.Path is
        // Forward / Forward+ (no G-Buffer supplied). Writes into
        // ScenePass's colour[0] so downstream passes stay path-agnostic.
        SceneCompositePasses.DeferredLighting = Ref<DeferredLightingPass>::Create();
        SceneCompositePasses.DeferredLighting->SetName("DeferredLightingPass");
        LaunchProgressChannel::Report({ "Preparing render passes", 2, 12 });
        SceneCompositePasses.DeferredLighting->Init(scenePassSpec);

        // Graph-scheduled opaque-decal shim. Pulls the decal bucket into
        // the G-Buffer between ScenePass and DeferredLightingPass (was
        // previously a synchronous call inside SceneRenderPass::Execute,
        // now a proper graph node with declared resource edges).
        SceneCompositePasses.DeferredOpaqueDecal = Ref<DeferredOpaqueDecalPass>::Create();
        SceneCompositePasses.DeferredOpaqueDecal->SetName("DeferredOpaqueDecalPass");
        SceneCompositePasses.DeferredOpaqueDecal->Init(scenePassSpec);

        // Deferred two-phase occlusion phase-2 pass (#486) — runs after
        // ScenePass in Deferred, rebuilding the HZB from this frame's G-Buffer
        // depth and drawing the disoccluded instanced statics into the G-Buffer
        // before DeferredOpaqueDecal / AO / DeferredLighting. No-ops in Forward /
        // Forward+ (no G-Buffer) and when no phase-2 reject set was routed to it.
        SceneCompositePasses.DeferredGPUOcclusion = Ref<DeferredGPUOcclusionPass>::Create();
        SceneCompositePasses.DeferredGPUOcclusion->SetName("DeferredGPUOcclusionPass");
        SceneCompositePasses.DeferredGPUOcclusion->Init(scenePassSpec);
        SceneCompositePasses.GBufferEarlyResolve = Ref<GBufferResolvePass>::Create(false);
        SceneCompositePasses.GBufferResolve = Ref<GBufferResolvePass>::Create(true);

        // Planar reflection — runs after ScenePass (replays its batched opaque
        // bucket from the mirrored camera) and before WaterPass (which samples
        // the result). Holds a borrowed pointer to ScenePass for the replay.
        SceneCompositePasses.PlanarReflection = Ref<PlanarReflectionRenderPass>::Create();
        SceneCompositePasses.PlanarReflection->SetName("PlanarReflectionPass");
        SceneCompositePasses.PlanarReflection->Init(scenePassSpec);
        SceneCompositePasses.PlanarReflection->SetScenePass(FrameCorePasses.Scene.Raw());

        // GPU-driven two-phase occlusion cull pass (#431) — runs right after
        // ScenePass in Forward / Forward+, drawing occlusion-culled instanced
        // statics into the scene framebuffer. No-ops in Deferred (those batches
        // stay on the SceneRenderPass G-Buffer path) and when no dense instanced
        // batches were routed to it.
        RenderStreamPasses.GPUOcclusion = Ref<GPUDrivenOcclusionPass>::Create();
        RenderStreamPasses.GPUOcclusion->SetName("GPUDrivenOcclusionPass");
        LaunchProgressChannel::Report({ "Preparing render passes", 3, 12 });
        RenderStreamPasses.GPUOcclusion->Init(scenePassSpec);
        // Its forward-prepass share (issue #1452), in the core set beside the
        // scene prepass it follows.
        FrameCorePasses.GPUOcclusionPrepass =
            Ref<GPUDrivenOcclusionPrepassPass>::Create(RenderStreamPasses.GPUOcclusion.Raw());

        // Forward overlay pass — runs after DeferredLightingPass in Deferred
        // mode to render skybox / terrain / voxel terrain / infinite grid /
        // light-cube geometry that cannot participate in the G-Buffer MRT
        // write. No-ops in Forward / Forward+.
        RenderStreamPasses.ForwardOverlay = Ref<ForwardOverlayRenderPass>::Create();
        RenderStreamPasses.ForwardOverlay->SetName("ForwardOverlayPass");
        RenderStreamPasses.ForwardOverlay->Init(finalPassSpec);

        // The see-through debug draws' pass (#1533): the same replay into the
        // scene framebuffer, on EVERY path, registered after the last
        // scene-colour writer (RegisterTransparencyAndAONodes). In ScenePass, or
        // ForwardOverlayPass on Deferred, a gizmo was drawn before the foliage,
        // the fur and the water, which then painted over it.
        RenderStreamPasses.DebugOverlay = Ref<ForwardOverlayRenderPass>::Create();
        RenderStreamPasses.DebugOverlay->SetName("DebugOverlayPass");
        RenderStreamPasses.DebugOverlay->SetRunsOnEveryPath(true);
        RenderStreamPasses.DebugOverlay->Init(finalPassSpec);

        SceneCompositePasses.Particle = Ref<ParticleRenderPass>::Create();
        SceneCompositePasses.Particle->SetName("ParticlePass");
        SceneCompositePasses.Particle->Init(finalPassSpec);

        RenderStreamPasses.Foliage = Ref<FoliageRenderPass>::Create();
        RenderStreamPasses.Foliage->SetName("FoliagePass");
        LaunchProgressChannel::Report({ "Preparing render passes", 4, 12 });
        RenderStreamPasses.Foliage->Init(finalPassSpec);
        // Its forward-prepass share (issue #1474), in the core set beside the
        // scene and GPU-driven prepasses it follows.
        FrameCorePasses.FoliagePrepass = Ref<FoliagePrepassPass>::Create(RenderStreamPasses.Foliage.Raw());

        // Groom strand visibility (#1246). Path- and backend-agnostic: it
        // draws into the scene framebuffer, which carries a populated depth
        // attachment on every path by the time the render-stream band runs.
        RenderStreamPasses.Groom = Ref<GroomRenderPass>::Create();
        RenderStreamPasses.Groom->SetName("GroomPass");
        RenderStreamPasses.Groom->Init(finalPassSpec);
        // The groom caster family (#1323) borrows the strand pass's geometry:
        // the shadow map is rasterised BEFORE the strand pass runs, so the
        // shadow pass acquires a caster's buffers through the groom pass rather
        // than keeping a second cache that the other could never see.
        if (FrameCorePasses.Shadow)
        {
            FrameCorePasses.Shadow->SetGroomPass(RenderStreamPasses.Groom.Raw());
        }

        RenderStreamPasses.Water = Ref<WaterRenderPass>::Create();
        RenderStreamPasses.Water->SetName("WaterPass");
        RenderStreamPasses.Water->Init(finalPassSpec);

        // Virtualized geometry (issue #629): DAG-cut cull compute + hardware
        // MDI raster into the borrowed ScenePass G-Buffer. Deferred-path only.
        RenderStreamPasses.VirtualGeometry = Ref<VirtualGeometryPass>::Create();
        LaunchProgressChannel::Report({ "Preparing render passes", 5, 12 });
        RenderStreamPasses.VirtualGeometry->Init(scenePassSpec);
        RenderStreamPasses.VirtualGeometry->SetScenePass(FrameCorePasses.Scene);

        // GPU-pushable shader debug draws (issue #725): seven indirect draws
        // expanding the append channels into screen-space line quads. Sized to
        // the SCENE pass spec, not the final one — it draws into the scene
        // framebuffer, sharing its depth attachment.
        RenderStreamPasses.ShaderDebugDraw = Ref<ShaderDebugDrawPass>::Create();
        RenderStreamPasses.ShaderDebugDraw->Init(scenePassSpec);

        // Screen-space fluid (issue #630): intermediates (depth splat + smooth
        // + thickness into pass-owned targets) feeding the SceneColor-RMW
        // composite. Names are set in the ctors.
        RenderStreamPasses.FluidIntermediates = Ref<FluidIntermediatesPass>::Create();
        RenderStreamPasses.FluidIntermediates->Init(finalPassSpec);
        RenderStreamPasses.FluidIntermediates->SetupFramebuffer(finalPassSpec.Width, finalPassSpec.Height);
        RenderStreamPasses.FluidComposite = Ref<FluidCompositePass>::Create();
        RenderStreamPasses.FluidComposite->Init(finalPassSpec);
        RenderStreamPasses.FluidComposite->SetIntermediatesPass(RenderStreamPasses.FluidIntermediates);

        RenderStreamPasses.Decal = Ref<DecalRenderPass>::Create();
        RenderStreamPasses.Decal->SetName("DecalPass");
        RenderStreamPasses.Decal->Init(finalPassSpec);
        RenderStreamPasses.Decal->SetOITShader(shaderLibrary.Get("Decal_OIT"));

        SceneCompositePasses.SSAO = Ref<SSAORenderPass>::Create();
        SceneCompositePasses.SSAO->SetName("SSAOPass");
        LaunchProgressChannel::Report({ "Preparing render passes", 6, 12 });
        SceneCompositePasses.SSAO->Init(scenePassSpec);
        // Input binding deferred to per-frame handoff in EndScene().
        SceneCompositePasses.SSAO->SetSSAOUBO(data.PostProcessGPU.SSAO, &data.PostProcessGPU.SSAOData);

        SceneCompositePasses.GTAO = Ref<GTAORenderPass>::Create();
        SceneCompositePasses.GTAO->SetName("GTAOPass");
        SceneCompositePasses.GTAO->Init(scenePassSpec);
        // Input binding deferred to per-frame handoff in EndScene().
        SceneCompositePasses.GTAO->SetGTAOUBO(data.PostProcessGPU.GTAO, &data.PostProcessGPU.GTAOData);

        SceneCompositePasses.SphereProxyAO = Ref<SphereProxyAORenderPass>::Create();
        SceneCompositePasses.SphereProxyAO->SetName("SphereProxyAOPass");
        SceneCompositePasses.SphereProxyAO->Init(scenePassSpec);
        // Proxy bounds, matrices and the enable gate are all per-frame handoff
        // in ConfigurePassesForFrame().

        SceneCompositePasses.RayTracedShadow = Ref<RayTracedShadowPass>::Create();
        SceneCompositePasses.RayTracedShadow->SetName("RayTracedShadowPass");
        LaunchProgressChannel::Report({ "Preparing render passes", 7, 12 });
        SceneCompositePasses.RayTracedShadow->Init(scenePassSpec);
        SceneCompositePasses.RayTracedShadow->SetRayTracingScene(&Renderer3D::GetRayTracingScene());
        SceneCompositePasses.RayTracedShadow->SetParamsUBO(data.PostProcessGPU.RayTracedShadow);
        // The light list, the settings, the camera and the ShadowMap pointer
        // are per-frame handoff in ConfigurePassesForFrame().

        // ReSTIR DI (#1140, #979 Phase 3). Same slot band as the ray-traced
        // shadow tier: after every G-Buffer writer, before DeferredLightingPass.
        // The emissive and material-texture tables, the settings, the camera and
        // the clustered light count are per-frame handoff in
        // ConfigurePassesForFrame().
        SceneCompositePasses.ReSTIRDI = Ref<ReSTIRDIPass>::Create();
        SceneCompositePasses.ReSTIRDI->SetName("ReSTIRDIPass");
        SceneCompositePasses.ReSTIRDI->Init(scenePassSpec);
        SceneCompositePasses.ReSTIRDI->SetRayTracingScene(&Renderer3D::GetRayTracingScene());
        SceneCompositePasses.ReSTIRDI->SetGPUScene(&Renderer3D::GetGPUScene());
        SceneCompositePasses.ReSTIRDI->SetParamsUBO(data.PostProcessGPU.ReSTIRDI);

        // ReSTIR GI (#1169, #979 Phase 3, second half). Same slot band, AFTER the
        // DI tier: the two own different terms and never contend, and the GI
        // tier's bounce vertex reads the probe atlases the DDGI update pass
        // published several nodes earlier. The tables, the settings, the
        // environment, the camera and the probe-volume flag are per-frame handoff
        // in ConfigurePassesForFrame().
        SceneCompositePasses.ReSTIRPT = Ref<ReSTIRPTPass>::Create();
        SceneCompositePasses.ReSTIRPT->SetName("ReSTIRPTPass");
        SceneCompositePasses.ReSTIRPT->Init(scenePassSpec);
        SceneCompositePasses.ReSTIRPT->SetRayTracingScene(&Renderer3D::GetRayTracingScene());
        SceneCompositePasses.ReSTIRPT->SetGPUScene(&Renderer3D::GetGPUScene());

        SceneCompositePasses.ReSTIRGI = Ref<ReSTIRGIPass>::Create();
        SceneCompositePasses.ReSTIRGI->SetName("ReSTIRGIPass");
        SceneCompositePasses.ReSTIRGI->Init(scenePassSpec);
        SceneCompositePasses.ReSTIRGI->SetRayTracingScene(&Renderer3D::GetRayTracingScene());
        SceneCompositePasses.ReSTIRGI->SetGPUScene(&Renderer3D::GetGPUScene());
        SceneCompositePasses.ReSTIRGI->SetParamsUBO(data.PostProcessGPU.ReSTIRGI);

        SceneCompositePasses.OITPrepare = Ref<OITPrepareRenderPass>::Create();
        SceneCompositePasses.OITPrepare->SetName("OITPreparePass");
        SceneCompositePasses.OITPrepare->Init(finalPassSpec);

        PostProcessPasses.SkinDiffusion = Ref<SkinDiffusionPass>::Create();
        PostProcessPasses.SkinDiffusion->SetName("SkinDiffusionPass");
        LaunchProgressChannel::Report({ "Preparing render passes", 8, 12 });
        PostProcessPasses.SkinDiffusion->Init(scenePassSpec);

        PostProcessPasses.SSS = Ref<SSSRenderPass>::Create();
        PostProcessPasses.SSS->SetName("SSSPass");
        PostProcessPasses.SSS->Init(finalPassSpec);
        // Input binding deferred to per-frame handoff in EndScene().
        PostProcessPasses.SSS->SetSSSUBO(data.SceneEffectsGPU.SSS, &data.SceneEffectsGPU.SSSData);

        // OIT resolve pass. Composites weighted-blended transparent
        // accumulation (produced by ParticlePass when OITEnabled) over the
        // scene FB, then acts as a passthrough for downstream piping.
        SceneCompositePasses.OITResolve = Ref<OITResolveRenderPass>::Create();
        SceneCompositePasses.OITResolve->SetName("OITResolvePass");
        SceneCompositePasses.OITResolve->Init(finalPassSpec);
        // Input binding deferred to per-frame handoff in EndScene().
    }

    void Renderer3D::RenderPipeline::CreatePostProcessPasses(const FramebufferSpecification& finalPassSpec)
    {
        // AO apply standalone post stage.
        // Sits between SSSPass (or SceneColor) and BloomPass in dynamic mode.
        PostProcessPasses.AOApply = Ref<AOApplyRenderPass>::Create();
        PostProcessPasses.AOApply->SetName("AOApplyPass");
        LaunchProgressChannel::Report({ "Preparing render passes", 9, 12 });
        PostProcessPasses.AOApply->Init(finalPassSpec);

        // Screen-space global illumination standalone pass.
        // Sits between AOApply and SSR in dynamic mode (deferred path only).
        PostProcessPasses.SSGI = Ref<SSGIRenderPass>::Create();
        PostProcessPasses.SSGI->SetName("SSGIPass");
        PostProcessPasses.SSGI->Init(finalPassSpec);

        // The ray-query reflection tier (#1057). Sits between SSGI and SSR:
        // ADR 0020 composites the hierarchy bottom-up, so the LOWER tier runs
        // FIRST and SSR lerps over its output.
        PostProcessPasses.RayTracedReflection = Ref<RayTracedReflectionPass>::Create();
        PostProcessPasses.RayTracedReflection->SetName("RayTracedReflectionPass");
        PostProcessPasses.RayTracedReflection->Init(finalPassSpec);
        PostProcessPasses.RayTracedReflection->SetRayTracingScene(&Renderer3D::GetRayTracingScene());
        PostProcessPasses.RayTracedReflection->SetGPUScene(&Renderer3D::GetGPUScene());

        // Screen-space reflections standalone pass.
        // Sits between the ray-query tier and ContactShadow in dynamic mode (deferred path only).
        PostProcessPasses.SSR = Ref<SSRRenderPass>::Create();
        PostProcessPasses.SSR->SetName("SSRPass");
        PostProcessPasses.SSR->Init(finalPassSpec);

        // Screen-space contact shadows standalone pass.
        // Sits between SSR and Bloom in dynamic mode (deferred path only).
        PostProcessPasses.ContactShadow = Ref<ContactShadowRenderPass>::Create();
        PostProcessPasses.ContactShadow->SetName("ContactShadowPass");
        PostProcessPasses.ContactShadow->Init(finalPassSpec);

        // The GPU reference path tracer (#1055). After the screen-space chain,
        // before the upscalers; its colour replaces the rasterised one.
        PostProcessPasses.GpuPathTracer = Ref<GpuPathTracerPass>::Create();
        PostProcessPasses.GpuPathTracer->SetName("GpuPathTracerPass");
        PostProcessPasses.GpuPathTracer->Init(finalPassSpec);
        PostProcessPasses.GpuPathTracer->SetRayTracingScene(&Renderer3D::GetRayTracingScene());
        PostProcessPasses.GpuPathTracer->SetGPUScene(&Renderer3D::GetGPUScene());

        // FSR1 EASU spatial-upscale pass (#480). Sits between the screen-space
        // band and Bloom: it upscales the reduced-resolution HDR scene colour to
        // display res so every downstream display-res post stage runs at full
        // resolution. EASU itself is the upscale, so it does NOT participate in
        // render-scale (always full viewport).
        PostProcessPasses.EASU = Ref<EASURenderPass>::Create();
        PostProcessPasses.EASU->SetName("EASUPass");
        LaunchProgressChannel::Report({ "Preparing render passes", 10, 12 });
        PostProcessPasses.EASU->Init(finalPassSpec);

        // FSR2 temporal-upscale pass (#684). The Temporal alternative to EASU
        // above, in the same slot and with the same output contract. Constructed
        // unconditionally so the settings toggle is a pure runtime decision — the
        // pass itself reports whether the backend can actually run it.
        PostProcessPasses.FSR2 = Ref<FSR2RenderPass>::Create();
        PostProcessPasses.FSR2->SetName("FSR2Pass");
        PostProcessPasses.FSR2->Init(finalPassSpec);

        // FSR1 depth+velocity upscale (#480). Runs right after EASU: brings the
        // reduced-res depth + motion vectors up to display res so the full-res
        // post band (DOF/Fog/MotionBlur/TAA/underwater) reads full-res depth.
        PostProcessPasses.DepthVelocityUpscale = Ref<DepthVelocityUpscalePass>::Create();
        PostProcessPasses.DepthVelocityUpscale->SetName("DepthVelocityUpscalePass");
        PostProcessPasses.DepthVelocityUpscale->Init(finalPassSpec);

        // Bloom standalone pass.
        // Sits between PostProcess and DOF.
        PostProcessPasses.Bloom = Ref<BloomRenderPass>::Create();
        PostProcessPasses.Bloom->SetName("BloomPass");
        PostProcessPasses.Bloom->Init(finalPassSpec);

        // DOF standalone pass.
        // Sits between Bloom and MotionBlur.
        PostProcessPasses.DOF = Ref<DOFRenderPass>::Create();
        PostProcessPasses.DOF->SetName("DOFPass");
        PostProcessPasses.DOF->Init(finalPassSpec);

        // MotionBlur standalone pass.
        // Sits between DOF and TAA.
        PostProcessPasses.MotionBlur = Ref<MotionBlurRenderPass>::Create();
        PostProcessPasses.MotionBlur->SetName("MotionBlurPass");
        PostProcessPasses.MotionBlur->Init(finalPassSpec);

        // TAA standalone pass.
        // Sits between PostProcess and Fog.
        PostProcessPasses.TAA = Ref<TAARenderPass>::Create();
        PostProcessPasses.TAA->SetName("TAAPass");
        PostProcessPasses.TAA->Init(finalPassSpec);

        // Volumetric cloudscape (issue #633): half-res raymarch + temporal
        // resolve + full-res composite. Sits between TAA and Precipitation.
        PostProcessPasses.Cloudscape = Ref<CloudscapeRenderPass>::Create();
        PostProcessPasses.Cloudscape->SetName("CloudscapePass");
        LaunchProgressChannel::Report({ "Preparing render passes", 11, 12 });
        PostProcessPasses.Cloudscape->Init(finalPassSpec);

        // Surface weather response UBO (binding 54, issue #633): wetness +
        // cloud-shadow map transform for the PBR surface shaders. Uploaded
        // every frame by UploadExecutionState (zeroed when nothing is
        // enabled).
        AtmosphereShadingUBO = UniformBuffer::Create(UBOStructures::AtmosphereShadingUBO::GetSize(),
                                                     ShaderBindingLayout::UBO_ATMOSPHERE_SHADING);

        // Screen-space precipitation standalone pass.
        // Sits between TAA and Fog.
        PostProcessPasses.Precipitation = Ref<PrecipitationRenderPass>::Create();
        PostProcessPasses.Precipitation->SetName("PrecipitationPass");
        PostProcessPasses.Precipitation->Init(finalPassSpec);

        // Froxel volumetric fog compute chain (issue #435): builds the 3D
        // in-scatter/transmittance volume the fog composite samples when the
        // fog is in volumetric mode.
        PostProcessPasses.VolumetricFog = Ref<VolumetricFogPass>::Create();
        PostProcessPasses.VolumetricFog->SetName("VolumetricFogPass");
        PostProcessPasses.VolumetricFog->Init(finalPassSpec);

        // Volumetric fog standalone pass.
        // Sits between Precipitation and the late post-effect sub-chain.
        PostProcessPasses.Fog = Ref<FogRenderPass>::Create();
        PostProcessPasses.Fog->SetName("FogPass");
        PostProcessPasses.Fog->Init(finalPassSpec);
        PostProcessPasses.Fog->SetVolumetricFogPass(PostProcessPasses.VolumetricFog);

        // Four standalone effects in
        // in chain order. Each pass self-skips when its effect is disabled;
        // the graph topology stays constant regardless of settings.
        PostProcessPasses.ChromAberration = Ref<ChromaticAberrationRenderPass>::Create();
        PostProcessPasses.ChromAberration->SetName("ChromAberrationPass");
        PostProcessPasses.ChromAberration->Init(finalPassSpec);

        PostProcessPasses.ColorGrading = Ref<ColorGradingRenderPass>::Create();
        PostProcessPasses.ColorGrading->SetName("ColorGradingPass");
        PostProcessPasses.ColorGrading->Init(finalPassSpec);

        PostProcessPasses.ToneMap = Ref<ToneMapRenderPass>::Create();
        PostProcessPasses.ToneMap->SetName("ToneMapPass");
        PostProcessPasses.ToneMap->Init(finalPassSpec);

        // Spatial upscaler / CAS sharpening pass.
        // Sits between ToneMap and Vignette (operates on the tonemapped LDR image).
        PostProcessPasses.Upscaler = Ref<UpscalerRenderPass>::Create();
        PostProcessPasses.Upscaler->SetName("UpscalerPass");
        PostProcessPasses.Upscaler->Init(finalPassSpec);

        PostProcessPasses.Vignette = Ref<VignetteRenderPass>::Create();
        PostProcessPasses.Vignette->SetName("VignettePass");
        PostProcessPasses.Vignette->Init(finalPassSpec);

        // FXAA extracted into its own graph pass.
        // Always created so the graph topology can stay constant; the
        // pass self-skips when `Settings.FXAAEnabled` is false and the
        // blackboard import is gated on the same flag.
        PostProcessPasses.FXAA = Ref<FXAARenderPass>::Create();
        PostProcessPasses.FXAA->SetName("FXAAPass");
        PostProcessPasses.FXAA->Init(finalPassSpec);

        // SelectionOutline is always created so the post/UI topology stays
        // stable. Per-frame blackboard declarations decide whether its graph
        // resources materialize, and ConfigurePassesForFrame drives
        // the runtime enabled flag + selected entity IDs.
        PostProcessPasses.SelectionOutline = Ref<SelectionOutlineRenderPass>::Create();
        PostProcessPasses.SelectionOutline->SetName("SelectionOutlinePass");
        PostProcessPasses.SelectionOutline->Init(finalPassSpec);

        // Overdraw heatmap debug view (#519). Replays ScenePass's opaque bucket to
        // count per-pixel overdraw, so it borrows the scene pass constructed above
        // in CreateFramePasses.
        PostProcessPasses.Overdraw = Ref<OverdrawRenderPass>::Create();
        PostProcessPasses.Overdraw->SetName("OverdrawPass");
        PostProcessPasses.Overdraw->Init(finalPassSpec);
        PostProcessPasses.Overdraw->SetScenePass(FrameCorePasses.Scene.Raw());

        PostProcessPasses.UIComposite = Ref<UICompositeRenderPass>::Create();
        PostProcessPasses.UIComposite->SetName("UICompositePass");
        PostProcessPasses.UIComposite->Init(finalPassSpec);

        // Colour-vision deficiency adaptation (issue #458). Always created so
        // the post/UI topology stays stable; the per-frame blackboard
        // declaration and SetEnabled decide whether it does any work.
        PostProcessPasses.ColorBlind = Ref<ColorBlindRenderPass>::Create();
        PostProcessPasses.ColorBlind->SetName("ColorBlindPass");
        PostProcessPasses.ColorBlind->Init(finalPassSpec);

        PostProcessPasses.Final = Ref<FinalRenderPass>::Create();
        PostProcessPasses.Final->SetName("FinalPass");
        PostProcessPasses.Final->Init(finalPassSpec);
    }
} // namespace OloEngine
