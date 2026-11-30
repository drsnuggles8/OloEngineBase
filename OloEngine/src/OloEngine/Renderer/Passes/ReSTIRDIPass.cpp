#include "OloEnginePCH.h"
#include "OloEngine/Renderer/Passes/ReSTIRDIPass.h"

#include "OloEngine/Renderer/CameraRelative.h"
#include "OloEngine/Renderer/Debug/GPUPassTimerPool.h"
#include "OloEngine/Renderer/FrameBlackboard.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/GPUScene/GPUScene.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/PathTracing/EmissiveTriangleTable.h"
#include "OloEngine/Renderer/PathTracing/MaterialTextureTable.h"
#include "OloEngine/Renderer/RGBuilder.h"
#include "OloEngine/Renderer/RGCommandContext.h"
#include "OloEngine/Renderer/RHI/RHIProjectionSeam.h"
#include "OloEngine/Renderer/RayTracing/RayTracingScene.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace OloEngine
{
    namespace
    {
        // The live lights the shader's draw reaches: the first entries of the
        // live light list (OLO_LIGHT_MAX_SLOTS in include/LightSampling.glsl,
        // issue #1897). Live lights past it light the clustered frame and the
        // path tracer but not this tier, so the bound is COUNTED rather than
        // merely applied. ReSTIRDIContract.SharedLightSamplingSlotBoundMatchesTheMultiLightUBO
        // pins the shader's define to this constant.
        constexpr u32 kReSTIRDIMaxLightSlots = ShaderBindingLayout::MultiLightUBO::MAX_LIGHTS;
    } // namespace

    ReSTIRDIPass::ReSTIRDIPass()
    {
        SetName("ReSTIRDIPass");
        OLO_CORE_INFO("Creating ReSTIRDIPass.");
    }

    void ReSTIRDIPass::Setup(RGBuilder& builder, FrameBlackboard& blackboard)
    {
        RenderGraphNode::Setup(builder, blackboard);
        m_SelectedSceneDepth = {};
        m_SelectedGBufferAlbedo = {};
        m_SelectedGBufferNormal = {};
        m_SelectedGBufferEmissive = {};
        m_SelectedVelocity = {};
        m_SelectedInitial = {};
        m_SelectedTemporal = {};
        m_SelectedSpatial = {};
        m_SelectedReservoirSampleHistory = {};
        m_SelectedReservoirRadianceHistory = {};
        m_SelectedReservoirStateHistory = {};
        m_SelectedSurfaceHistory = {};
        m_SelectedMomentsHistory = {};

        if (!m_Enabled || !blackboard.Lighting.ReSTIRDIRadiance.IsValid() ||
            !blackboard.Scene.SceneDepth.IsValid() || !blackboard.GBuffer.GBufferAlbedo.IsValid() ||
            !blackboard.GBuffer.GBufferNormal.IsValid() || !blackboard.GBuffer.GBufferEmissive.IsValid())
        {
            return;
        }

        // The acceleration structure this pass traces against (#1331). Not a
        // graph resource, so it is a named out-of-band boundary: every writer
        // (RayTracingScenePass) runs first wherever it was registered, and the
        // ledger reports a trace nobody declared. The symptom of a missing
        // edge would be a frame traced against last frame's TLAS, or none.
        builder.ReadOutOfBand(RGOutOfBandBoundaries::SceneTLAS);

        m_SelectedSceneDepth = blackboard.Scene.SceneDepth;
        m_SelectedGBufferAlbedo = blackboard.GBuffer.GBufferAlbedo;
        m_SelectedGBufferNormal = blackboard.GBuffer.GBufferNormal;
        m_SelectedGBufferEmissive = blackboard.GBuffer.GBufferEmissive;
        [[maybe_unused]] const auto depthRead = builder.Read(m_SelectedSceneDepth, RGReadUsage::ShaderSample);
        [[maybe_unused]] const auto albedoRead = builder.Read(m_SelectedGBufferAlbedo, RGReadUsage::ShaderSample);
        [[maybe_unused]] const auto normalRead = builder.Read(m_SelectedGBufferNormal, RGReadUsage::ShaderSample);
        [[maybe_unused]] const auto emissiveRead =
            builder.Read(m_SelectedGBufferEmissive, RGReadUsage::ShaderSample);

        if (blackboard.GBuffer.Velocity.IsValid())
        {
            m_SelectedVelocity = blackboard.GBuffer.Velocity;
            [[maybe_unused]] const auto velocityRead = builder.Read(m_SelectedVelocity, RGReadUsage::ShaderSample);
        }

        // The declared reservoir framebuffers, each written then sampled inside this
        // one Execute — the same intra-pass idiom SSGISignal and
        // RayTracedShadowSignal use.
        const auto declareReservoirTarget = [&builder](RGFramebufferHandle handle)
        {
            if (!handle.IsValid())
                return;
            builder.AllowSamePassReadWrite(handle);
            builder.Write(handle, RGWriteUsage::RenderTarget);
            [[maybe_unused]] const auto read = builder.Read(handle, RGReadUsage::ShaderSample);
        };
        m_SelectedInitial = blackboard.Scratch.ReSTIRDIInitial;
        m_SelectedTemporal = blackboard.Scratch.ReSTIRDITemporal;
        m_SelectedSpatial[0] = blackboard.Scratch.ReSTIRDISpatial0;
        m_SelectedSpatial[1] = blackboard.Scratch.ReSTIRDISpatial1;
        declareReservoirTarget(m_SelectedInitial);
        declareReservoirTarget(m_SelectedTemporal);
        declareReservoirTarget(m_SelectedSpatial[0]);
        declareReservoirTarget(m_SelectedSpatial[1]);
        // Draw declarations (#1669): initial (draw buffers 0u-4u), temporal (0u-3u) and spatial (0u-2u) reservoir shaders into their reservoir targets.
        if (const auto targets = builder.DrawTargetsOf(m_SelectedInitial))
            builder.DeclareDraw(targets->WithDrawBuffers({ 0u, 1u, 2u, 3u, 4u }), m_InitialShader);
        if (const auto targets = builder.DrawTargetsOf(m_SelectedTemporal))
            builder.DeclareDraw(targets->WithDrawBuffers({ 0u, 1u, 2u, 3u }), m_TemporalShader);
        for (const RGFramebufferHandle spatialTarget : m_SelectedSpatial)
        {
            if (const auto targets = builder.DrawTargetsOf(spatialTarget))
                builder.DeclareDraw(targets->WithDrawBuffers({ 0u, 1u, 2u }), m_SpatialShader);
        }

        // The #976 surface record this frame's reservoirs were selected against.
        // Declared from Setup, not from PopulateBlackboard: BuildFrameGraph
        // clears and rebuilds extraction contracts before visiting nodes, so an
        // earlier declaration is discarded on every cache miss.
        //
        // The extraction sources are attachments of the INITIAL target for the
        // surface plane and of the LAST SPATIAL target for the reservoir planes,
        // because the reservoir next frame's temporal draw should merge is the
        // one that survived every reuse — extracting the initial reservoir
        // instead would throw the spatial work away once per frame, which is a
        // noisier image and no error anywhere.
        if (m_SelectedInitial.IsValid())
        {
            builder.ExtractHistoryTexture(ResourceNames::ReSTIRDISurfaceHistory, m_SelectedInitial, 3u);
        }
        const u32 extractionSource = ReservoirExtractionSource();
        const RGFramebufferHandle finalReservoir =
            extractionSource == 0u ? m_SelectedTemporal : m_SelectedSpatial[extractionSource - 1u];
        if (finalReservoir.IsValid())
        {
            builder.ExtractHistoryTexture(ResourceNames::ReSTIRDIReservoirSampleHistory,
                                          finalReservoir, 0u);
            builder.ExtractHistoryTexture(ResourceNames::ReSTIRDIReservoirRadianceHistory,
                                          finalReservoir, 1u);
            builder.ExtractHistoryTexture(ResourceNames::ReSTIRDIReservoirStateHistory,
                                          finalReservoir, 2u);
        }
        // THE NODE'S OWN OUTPUT. Declaring the reads and the scratch writes is not
        // enough: without a WriteNewVersion on the radiance target this node has
        // no primary output, GetPrimaryOutputFramebufferHandle() comes back
        // invalid, and Execute reports TargetUnavailable — while the graph has in
        // fact declared every resource, which is a diagnosis that sends you
        // looking in exactly the wrong place. Same shape as
        // RayTracedShadowPass's mask.
        constexpr std::string_view versionTag = "ReSTIRDIPass";
        const auto outputHandle =
            builder.WriteNewVersion(blackboard.Lighting.ReSTIRDIRadiance, RGWriteUsage::RenderTarget, versionTag);
        if (!outputHandle.IsValid())
            return;

        SetPrimaryOutputFramebufferHandle(outputHandle);
        // Draw declarations (#1669): the resolve shader into the ReSTIR DI radiance target (draw buffers 0u, 1u).
        if (const auto targets = builder.DrawTargetsOf(outputHandle))
            builder.DeclareDraw(targets->WithDrawBuffers({ 0u, 1u }), m_ResolveShader);
        SetPrimaryOutputTextureHandle(builder.CreateFramebufferAttachmentView(
            std::string(ResourceNames::ReSTIRDIRadianceTexture) + "@" + std::string(versionTag), outputHandle, 0u));
        blackboard.Lighting.ReSTIRDIRadianceTexture = GetPrimaryOutputTextureHandle();

        // The moments ride on attachment 1 of the version this node just wrote,
        // not on the pre-write handle: extracting from the latter would publish
        // whatever the transient pool held before the resolve ran.
        builder.ExtractHistoryTexture(ResourceNames::ReSTIRDIMomentsHistory, outputHandle, 1u);

        const auto readHistory = [&builder](RGTextureHandle handle, RGTextureHandle& out)
        {
            if (!handle.IsValid())
                return;
            out = handle;
            [[maybe_unused]] const auto read = builder.Read(handle, RGReadUsage::ShaderSample);
        };
        readHistory(blackboard.Temporal.ReSTIRDIReservoirSampleHistory, m_SelectedReservoirSampleHistory);
        readHistory(blackboard.Temporal.ReSTIRDIReservoirRadianceHistory, m_SelectedReservoirRadianceHistory);
        readHistory(blackboard.Temporal.ReSTIRDIReservoirStateHistory, m_SelectedReservoirStateHistory);
        readHistory(blackboard.Temporal.ReSTIRDISurfaceHistory, m_SelectedSurfaceHistory);
        readHistory(blackboard.Temporal.ReSTIRDIMomentsHistory, m_SelectedMomentsHistory);
    }

    void ReSTIRDIPass::Init(const FramebufferSpecification& spec)
    {
        m_FramebufferSpec = spec;

        // Created ONLY where GL_EXT_ray_query exists. Loading them anywhere else
        // is not a graceful degradation, it is four compile errors in the log on
        // every OpenGL run — and the tier this falls back TO does not need them.
        // The null shaders are what IsReadyForExecution reports, and
        // ResolveTechniqueForFrame turns that into a counted
        // RayTracingUnavailable rather than a warning nobody reads.
        if (!RenderCommand::SupportsRayTracing())
        {
            OLO_CORE_INFO("ReSTIRDIPass: hardware ray tracing unavailable — the pass stays inert and direct "
                          "lighting comes from the clustered tier.");
            return;
        }

        m_InitialShader = Shader::Create("assets/shaders/ReSTIR_DI_InitialSample.glsl");
        m_TemporalShader = Shader::Create("assets/shaders/ReSTIR_DI_TemporalReuse.glsl");
        m_SpatialShader = Shader::Create("assets/shaders/ReSTIR_DI_SpatialReuse.glsl");
        m_ResolveShader = Shader::Create("assets/shaders/ReSTIR_DI_Resolve.glsl");

        OLO_CORE_INFO("ReSTIRDIPass: Initialized with viewport {}x{}", spec.Width, spec.Height);
    }

    bool ReSTIRDIPass::ResolveTechniqueForFrame(bool graphResourcesResolved)
    {
        m_Stats.Reset();
        m_Stats.BiasMode = m_Settings.BiasMode;
        m_Stats.ReservoirLayoutVersion = ReSTIR::kReservoirLayoutVersion;
        m_Stats.SettingsClamped = m_SettingsClamped;

        const bool rayTracingAvailable = m_RayTracingScene != nullptr && m_RayTracingScene->IsAvailable();
        // A TLAS device address of zero means no TLAS has ever been built —
        // a DIFFERENT state from "no RT device", and conflating them is how "the
        // first frame is clustered" gets misread as "this GPU cannot ray trace".
        // Shadow rays only (the caster lane): the shadow TLAS readiness (#1533).
        const bool tlasReady = rayTracingAvailable && m_RayTracingScene->GetShadowTlasDeviceAddress() != 0u;
        const bool gpuSceneAvailable = m_GPUScene != nullptr && m_GPUScene->GetInstanceSlotCount() != 0u;

        // The emitter set, counted the way the shader's source pdf weights it:
        // one candidate per live punctual / sphere-area light slot the shader's
        // loop can reach, plus one per emissive triangle. The criterion that
        // decides whether this tier runs and the pdf that runs inside it must
        // count the same thing, or the tier can engage on a scene whose emitters
        // it cannot actually sample.
        if (m_GPUScene != nullptr)
        {
            // Over the LIVE light list, in the order the shader draws from it
            // (issue #1897): the list position, not the slot, is what the
            // shader's bound cuts off.
            const std::span<const u32> liveLights = m_GPUScene->GetLiveLightSlots();
            for (u32 position = 0; position < static_cast<u32>(liveLights.size()); ++position)
            {
                const GPUSceneLight* light = m_GPUScene->GetLiveLightRecordBySlot(liveLights[position]);
                if (light == nullptr)
                    continue;
                // Directional lights are NOT this tier's — the clustered loop
                // keeps them so they keep their cascades, their mask channel and
                // their cloud shadow (OloReSTIROwnsLight in
                // include/ReSTIRDICommon.glsl is the shader-side twin). Counting
                // them as candidates here would let the engagement criterion
                // engage the tier for lights it will not touch.
                if (light->Type == std::to_underlying(GPUSceneLightType::Directional))
                    continue;
                // Past the draw's bound, or at a slot the reservoir's identity
                // lane cannot name (see the lane below).
                if (position >= kReSTIRDIMaxLightSlots || !ReSTIR::IsEncodableLightIndex(liveLights[position]))
                    ++m_Stats.LightsBeyondShaderBound;
                else if (light->Type == std::to_underlying(GPUSceneLightType::SphereArea))
                    ++m_Stats.SphereAreaLights;
                else
                    ++m_Stats.PunctualLights;
            }
        }
        const u32 emissiveTriangles =
            (m_EmissiveTable != nullptr && m_EmissiveTable->GetDeviceAddress() != 0u)
                ? m_EmissiveTable->GetTriangleCount()
                : 0u;
        m_Stats.EmissiveTriangles = emissiveTriangles;

        m_Stats.Engagement.CandidateLightCount =
            m_Stats.PunctualLights + m_Stats.SphereAreaLights + emissiveTriangles;
        // The other half of the criterion: this frame's per-pixel candidate
        // budget, taken from the SANITIZED settings rather than the raw ones, so
        // a clamped value is what the criterion sees too.
        m_Stats.Engagement.CandidateBudget = m_Settings.InitialCandidates;

        const ReSTIRDITechniqueInputs inputs{
            .Requested = m_Settings.Enabled,
            // The reservoir passes are G-Buffer consumers, and this pass is only
            // registered on the deferred path — so reaching Execute at all IS
            // that fact. The field is still passed rather than hard-coded so the
            // policy function has one caller-independent shape.
            .DeferredPathActive = true,
            .ShadersReady = IsReadyForExecution(),
            .RayTracingAvailable = rayTracingAvailable,
            .TlasReady = tlasReady,
            .TlasWithheld = rayTracingAvailable && m_RayTracingScene->IsShadowTlasWithheld(),
            .GPUSceneAvailable = gpuSceneAvailable,
            .TargetsAvailable = graphResourcesResolved,
            // Fed by the pipeline from the registry's RECORDED descriptors, not
            // derived here — see SetHistoryLayoutMatches. This pass cannot tell
            // a version bump from a resize or a first frame, because the registry
            // drops a mismatched history before a handle ever reaches Execute.
            // It is reported as its own reason rather than as "no history"
            // because the two need different fixes.
            .HistoryLayoutMatches = m_HistoryLayoutMatches,
            .LightsBeyondShaderBound = m_Stats.LightsBeyondShaderBound,
            .Api = RendererAPI::GetAPI() == RendererAPI::API::Vulkan
                       ? RendererSupport::Backend::Vulkan
                       : RendererSupport::Backend::OpenGL,
            .Engagement = m_Stats.Engagement,
            .EngagementMargin = m_Settings.EngagementMargin,
        };
        const auto decision = SelectReSTIRDITechnique(inputs);
        m_Stats.Record(decision);

        if (!decision.IsReSTIR() && decision.Reason != ReSTIRDIFallbackReason::NotRequested)
        {
            if (decision.Reason != m_LastReportedFallback)
            {
                m_LastReportedFallback = decision.Reason;
                OLO_CORE_WARN("ReSTIRDIPass: direct lighting fell back to the clustered tier — {} "
                              "(candidate emitters={}, per-pixel candidate budget={}, margin={})",
                              ToString(decision.Reason), m_Stats.Engagement.CandidateLightCount,
                              m_Stats.Engagement.CandidateBudget, m_Settings.EngagementMargin);
            }
        }
        else
        {
            // Nothing fell back this frame, so the next one that does is news
            // again. Without this, a user who fixes the cause and later
            // reintroduces it would get silence the second time.
            m_LastReportedFallback = ReSTIRDIFallbackReason::None;
        }

        return decision.IsReSTIR();
    }

    void ReSTIRDIPass::Execute(RGCommandContext& context)
    {
        OLO_PROFILE_FUNCTION();

        Ref<Framebuffer> radianceFramebuffer;
        Ref<Framebuffer> initialFramebuffer;
        Ref<Framebuffer> temporalFramebuffer;
        std::array<Ref<Framebuffer>, 2> spatialFramebuffers{};
        if (const auto outputHandle = GetPrimaryOutputFramebufferHandle(); outputHandle.IsValid())
            radianceFramebuffer = context.ResolveFramebuffer(outputHandle);
        if (m_SelectedInitial.IsValid())
            initialFramebuffer = context.ResolveFramebuffer(m_SelectedInitial);
        if (m_SelectedTemporal.IsValid())
            temporalFramebuffer = context.ResolveFramebuffer(m_SelectedTemporal);
        for (sizet i = 0; i < spatialFramebuffers.size(); ++i)
        {
            if (m_SelectedSpatial[i].IsValid())
                spatialFramebuffers[i] = context.ResolveFramebuffer(m_SelectedSpatial[i]);
        }

        const auto resolveTexture = [&context](RGTextureHandle handle)
        { return handle.IsValid() ? context.ResolveTextureHandle(handle) : RHI::ResourceHandle{}; };
        const RHI::ResourceHandle sceneDepthID = resolveTexture(m_SelectedSceneDepth);
        const RHI::ResourceHandle albedoID = resolveTexture(m_SelectedGBufferAlbedo);
        const RHI::ResourceHandle normalID = resolveTexture(m_SelectedGBufferNormal);
        const RHI::ResourceHandle emissiveID = resolveTexture(m_SelectedGBufferEmissive);
        const RHI::ResourceHandle velocityID = resolveTexture(m_SelectedVelocity);
        const RHI::ResourceHandle sampleHistoryID = resolveTexture(m_SelectedReservoirSampleHistory);
        const RHI::ResourceHandle radianceHistoryID = resolveTexture(m_SelectedReservoirRadianceHistory);
        const RHI::ResourceHandle stateHistoryID = resolveTexture(m_SelectedReservoirStateHistory);
        const RHI::ResourceHandle surfaceHistoryID = resolveTexture(m_SelectedSurfaceHistory);
        const RHI::ResourceHandle momentsHistoryID = resolveTexture(m_SelectedMomentsHistory);

        const u32 spatialPasses = SpatialPassCount();
        const bool spatialTargetsResolved = (spatialPasses == 0u || spatialFramebuffers[0]) &&
                                            (spatialPasses < 2u || spatialFramebuffers[1]);
        const bool graphResourcesResolved = radianceFramebuffer && initialFramebuffer && temporalFramebuffer &&
                                            spatialTargetsResolved &&
                                            sceneDepthID.IsValid() && albedoID.IsValid() && normalID.IsValid() &&
                                            emissiveID.IsValid();

        // Decide FIRST, and unconditionally. Every exit below has already
        // counted its reason.
        const bool active = ResolveTechniqueForFrame(graphResourcesResolved);
        if (!active)
        {
            // EVERY target this node owns keeps whatever the transient pool left
            // in it, and nothing downstream may read that. Clearing to zero is
            // what makes "the tier stood down" a value a consumer can see: for
            // the radiance target that is alpha 0 = "no value", so the deferred
            // lighting shader takes its clustered branch instead of multiplying a
            // leftover frame into the image.
            //
            // AND THE RESERVOIR PLANES, not just the radiance one. Setup()
            // declares ExtractHistoryTexture on the reservoir targets
            // unconditionally — an extraction CONTRACT, established before this
            // verdict exists — so a stand-down that clears only the radiance
            // target publishes transient-pool contents as next frame's reservoir
            // history. Zero is the EMPTY reservoir (kind 0 = None), which every
            // consumer already handles; garbage is a reservoir that claims a
            // light index it never sampled. The original version of this block
            // stopped one target short and the comment above it still claimed to
            // prevent exactly this.
            // Ref<T> propagates const through its dereference, and Bind/Unbind
            // mutate the framebuffer, so this takes a non-const reference.
            const auto clearToZero = [&context](Ref<Framebuffer>& targetRef)
            {
                if (!targetRef)
                    return;
                Framebuffer& target = *targetRef;
                target.Bind();
                const auto& spec = target.GetSpecification();
                context.SetViewport(0, 0, spec.Width, spec.Height);
                const u32 attachmentCount = static_cast<u32>(spec.Attachments.Attachments.Num());
                std::array<u32, 4> attachmentIndices{ 0u, 1u, 2u, 3u };
                RenderCommand::SetDrawBuffers(
                    std::span<const u32>(attachmentIndices.data(), std::min(attachmentCount, 4u)));
                RenderCommand::SetColorMask(true, true, true, true);
                // A scissor box left enabled by an earlier pass would confine
                // this clear to its rectangle and leave stale values everywhere
                // outside it — a partially cleared stand-down, which is worse
                // than an uncleared one because it looks deliberate. The four
                // draws disable it in setFullscreenState; this hand-rolled block
                // did not.
                RenderCommand::DisableScissorTest();
                context.SetClearColor({ 0.0f, 0.0f, 0.0f, 0.0f });
                context.Clear();
                target.Unbind();
            };
            clearToZero(radianceFramebuffer);
            clearToZero(initialFramebuffer);
            clearToZero(temporalFramebuffer);
            clearToZero(spatialFramebuffers[0]);
            clearToZero(spatialFramebuffers[1]);
            return;
        }

        m_Target = radianceFramebuffer;

        // ------------------------------------------------------------------
        // The one UBO, shared verbatim by all four draws.
        // ------------------------------------------------------------------
        const auto& outSpec = radianceFramebuffer->GetSpecification();
        const auto width = static_cast<f32>(std::max(outSpec.Width, 1u));
        const auto height = static_cast<f32>(std::max(outSpec.Height, 1u));

        UBOStructures::ReSTIRDIUBO params{};
        // RENDER-RELATIVE, not world (issue #429) — see the header. The same
        // helper the ray-traced shadow tier uses, so the two cannot disagree
        // about the space their rays live in.
        const glm::mat4 relativeView = MakeViewRelative(m_View, m_RenderOrigin);
        params.InvView = glm::inverse(relativeView);
        // THE SHADER-RECONSTRUCTION SEAM, not a plain inverse. These shaders do
        // the `ndc = vec3(uv*2-1, depth*2-1)` reconstruction, the family
        // RHIProjectionSeam.h says must carry the Vulkan row flip — sampled uv
        // v=0 is the TOP row there. A plain glm::inverse renders correctly on GL
        // and reconstructs every shading point vertically mirrored on Vulkan,
        // which puts a hard diagonal band of wrong lighting across the frame.
        params.InvProjection = RHI::AdjustedInverseForShaderReconstruction(m_Projection);
        params.View = relativeView;

        const u64 tlasAddress = m_RayTracingScene != nullptr ? m_RayTracingScene->GetShadowTlasDeviceAddressForTrace() : 0u;
        params.TlasAddressAndFrame = glm::uvec4(static_cast<u32>(tlasAddress & 0xFFFFFFFFull),
                                                static_cast<u32>(tlasAddress >> 32u),
                                                // The .z lane is the cull mask of ONE ray in this pass:
                                                // ReSTIRDICommon.glsl's visibility ray, which is a shadow
                                                // ray. It takes the shadow-caster lane so an instance that
                                                // opted out of casting (issue #1144) is skipped here too,
                                                // rather than being shadowed by ReSTIR and not by the RT
                                                // shadow tier.
                                                RayTracing::kInstanceMaskShadowCaster, m_FrameIndex);

        // .w is the light SLOT bound a stored sample is checked against; which
        // light a draw picks comes from the live list (issue #1897).
        params.SlotCounts = glm::uvec4(m_GPUScene->GetInstanceSlotCount(), m_GPUScene->GetGeometrySlotCount(),
                                       m_GPUScene->GetMaterialSlotCount(), m_GPUScene->GetLightSlotCount());
        // A sample names its light by SLOT in the identity lane, which carries at
        // most ReSTIR::kMaxEncodableLightIndex; a larger slot would alias onto a
        // smaller one. The list is ascending, so the encodable lights are a
        // prefix of it and the reachable count stops there. Counted with the
        // bound above as LightsBeyondShaderBound.
        {
            glm::uvec4 lightList = m_GPUScene->GetLiveLightListLane(kReSTIRDIMaxLightSlots);
            const std::span<const u32> liveLights = m_GPUScene->GetLiveLightSlots();
            const auto encodable = static_cast<u32>(
                std::upper_bound(liveLights.begin(), liveLights.end(), ReSTIR::kMaxEncodableLightIndex) -
                liveLights.begin());
            lightList.z = std::min(lightList.z, encodable);
            params.LightList = lightList;
        }

        const u64 emissiveAddress = m_EmissiveTable != nullptr ? m_EmissiveTable->GetDeviceAddress() : 0u;
        const u32 rawEmissiveCount = (emissiveAddress != 0u) ? m_EmissiveTable->GetTriangleCount() : 0u;
        // CLAMPED TO WHAT THE RESERVOIR CAN NAME, and the remainder is counted.
        //
        // The identity lane packs `kind | index << 3` as a NUMBER, so an index
        // past ReSTIR::kMaxEncodableLightIndex aliases onto a smaller one: the
        // reservoir comes back naming a different triangle, with a plausible
        // radiance and no error anywhere. Publishing the full count and letting
        // the shader sample into the unaddressable tail is the silent version;
        // this is the countable one. The excess emitters light NOTHING on this
        // frame's direct term: while this tier is live it is the only raster
        // estimator of emissive-geometry lighting (the clustered loop never
        // evaluates emissive triangles) — so they are a counted dropped term,
        // not a hand-off (issue #1336, lighting-signal-contract.md). The path
        // tracer still sees them.
        const u32 emissiveCount = std::min(rawEmissiveCount, ReSTIR::kMaxEncodableLightIndex + 1u);
        m_Stats.EmittersBeyondEncodableIndex = rawEmissiveCount - emissiveCount;
        if (m_Stats.EmittersBeyondEncodableIndex != 0u && !m_ReportedEncodableIndexOverflow)
        {
            m_ReportedEncodableIndexOverflow = true;
            OLO_CORE_WARN("ReSTIRDIPass: emissive table has {} triangles but the reservoir identity lane "
                          "can name only {}; {} emitters are excluded from resampling and light nothing on "
                          "the raster frame (no other raster estimator lights from emissive geometry)",
                          rawEmissiveCount, emissiveCount, m_Stats.EmittersBeyondEncodableIndex);
        }

        const bool texturesAvailable = m_MaterialTextures != nullptr &&
                                       m_MaterialTextures->GetDeviceAddress() != 0u &&
                                       m_MaterialTextures->GetSamplerHeapOffset() != RHI::HeapOffset::Invalid;
        m_Stats.TexturesAvailable = texturesAvailable;
        m_Stats.MaskedAlphaFromFactorOnly = !texturesAvailable;
        // The MOMENTS plane is in this conjunction too, and that is not
        // belt-and-braces. The resolve reads the HISTORY_VALID flag before
        // trusting unit 5, and when the moments history is absent that unit is
        // bound to draw A's raw-candidate target instead (a dangling sampler is
        // undefined behaviour, not a zero read). Without the moments here, a
        // frame with valid reservoir histories and no moments history would read
        // the raw candidate's blue channel as an accumulated history length —
        // which only corrupts the Variance debug view, but corrupts it in a way
        // that looks like real variance.
        //
        // All five are acquired under one gate, so in practice they are valid
        // together; saying so explicitly is what stops that from becoming an
        // assumption a later change can break silently.
        m_Stats.HistoryPlanesAvailable =
            (sampleHistoryID.IsValid() ? 1u : 0u) + (radianceHistoryID.IsValid() ? 1u : 0u) +
            (stateHistoryID.IsValid() ? 1u : 0u) + (surfaceHistoryID.IsValid() ? 1u : 0u) +
            (momentsHistoryID.IsValid() ? 1u : 0u);
        // THE VELOCITY PLANE IS IN THIS CONJUNCTION TOO. The temporal draw
        // reprojects through it and has no other way back to last frame's pixel;
        // when it is missing the C++ binds reservoir plane 0 to that unit so the
        // sampler is not dangling, and reservoir data read as motion vectors is
        // garbage that happens to be finite. The surface-validity test would
        // reject most of it, which is exactly the failure that never gets
        // reported — a temporal stage that runs, finds nothing valid, and looks
        // like a scene with no coherence. Requiring the plane makes it a
        // stand-down that TemporalReuseRan counts.
        const bool historyUsable = m_Settings.TemporalReuse && velocityID.IsValid() &&
                                   sampleHistoryID.IsValid() && radianceHistoryID.IsValid() &&
                                   stateHistoryID.IsValid() && surfaceHistoryID.IsValid() &&
                                   momentsHistoryID.IsValid();

        u32 flags = 0;
        if (historyUsable)
            flags |= 1u; // OLO_RESTIR_FLAG_HISTORY_VALID
        if (texturesAvailable)
            flags |= 2u; // OLO_RESTIR_FLAG_TEXTURES
        if (m_Settings.VisibilityReuse)
            flags |= 4u; // OLO_RESTIR_FLAG_VISIBILITY_REUSE
        if (m_Settings.TemporalReuse)
            flags |= 8u; // OLO_RESTIR_FLAG_TEMPORAL_REUSE
        if (m_Settings.SpatialReuse)
            flags |= 16u; // OLO_RESTIR_FLAG_SPATIAL_REUSE
        // The moments plane on its own terms: bound, therefore accumulating.
        // NOT gated on TemporalReuse, because the Variance view is a diagnostic
        // for the temporal-reuse-off configuration too — and unit 5 falls back
        // to the raw-candidate target when this is clear, so the flag is what
        // keeps the accumulator off that target's blue channel.
        if (momentsHistoryID.IsValid())
            flags |= 32u; // OLO_RESTIR_FLAG_MOMENTS_VALID
        params.EmissiveTable = glm::uvec4(static_cast<u32>(emissiveAddress & 0xFFFFFFFFull),
                                          static_cast<u32>(emissiveAddress >> 32u), emissiveCount, flags);

        const u64 materialAddress = texturesAvailable ? m_MaterialTextures->GetDeviceAddress() : 0u;
        params.MaterialTable = glm::uvec4(
            static_cast<u32>(materialAddress & 0xFFFFFFFFull), static_cast<u32>(materialAddress >> 32u),
            materialAddress != 0u ? m_MaterialTextures->GetRecordCount() : 0u,
            materialAddress != 0u ? static_cast<u32>(m_MaterialTextures->GetSamplerHeapOffset())
                                  : static_cast<u32>(RHI::HeapOffset::Invalid));

        params.ReuseParams = glm::vec4(m_Settings.TemporalMCap, m_Settings.SpatialRadiusPixels,
                                       // The ray epsilon is the same 1e-3 the path tracer uses; sharing it
                                       // keeps a sample the oracle calls visible visible here too.
                                       1.0e-3f, m_Settings.RayOriginNormalBias);
        // The emissive AREA pdf is READ FROM THE SAME TABLE the path tracer's NEE
        // reads it from, not recomputed. That is the "shared with the PT's NEE
        // rather than re-derived" requirement at the data level, and it is why a
        // parity run between the two is meaningful.
        const f32 pdfArea = (emissiveCount != 0u) ? m_EmissiveTable->GetPdfArea() : 0.0f;
        params.EstimatorParams =
            glm::vec4(pdfArea, 1.0e5f, m_Settings.MaxRadianceClamp,
                      static_cast<f32>(std::to_underlying(m_Settings.DebugView)));
        params.ScreenParams = glm::vec4(width, height, 1.0f / width, 1.0f / height);
        // Filled BEFORE the first upload, not only inside the spatial loop:
        // draws A, B and D read this lane too, and a zero here would mean one
        // candidate per pixel and the biased normalisation whatever the settings
        // said. The loop below overwrites only the pass index.
        params.ResamplingCounts = glm::uvec4(m_Settings.InitialCandidates, m_Settings.SpatialNeighbours, 0u,
                                             static_cast<u32>(std::to_underlying(m_Settings.BiasMode)));

        m_Stats.InitialCandidatesPerPixel = m_Settings.InitialCandidates;
        m_Stats.SpatialNeighboursPerPixel = m_Settings.SpatialReuse ? m_Settings.SpatialNeighbours : 0u;
        m_Stats.SpatialPasses = spatialPasses;
        m_Stats.TemporalReuseRan = historyUsable;
        m_Stats.VisibilityReuseRan = m_Settings.VisibilityReuse;

        // The issue's ray-count telemetry. An UPPER BOUND, derived rather than
        // measured — the honest form the shadow, reflection and path-tracing
        // tiers all use. Per pixel: the initial draw's one visibility ray plus
        // the resolve's one. Sky pixels and pixels whose reservoir is empty
        // trace none, and the shader cannot report how many did. The spatial
        // draw traces NO rays at all: the target function is deliberately
        // unshadowed, which is the whole reason reuse is cheap.
        //
        // BOTH rays are gated on VisibilityReuse, so OFF is ZERO, not one. The
        // resolve honours the flag as well as the initial draw does — it did
        // not at first, and this line still said 1, which made the one setting
        // that exists to separate the ray cost from the resampling cost report a
        // number that matched neither the old behaviour nor the new one.
        const u64 pixels = static_cast<u64>(outSpec.Width) * static_cast<u64>(outSpec.Height);
        m_Stats.RaysDispatchedUpperBound = m_Settings.VisibilityReuse ? pixels * 2ull : 0ull;

        // Rebind binding 65 before writing: other passes may displace this
        // indexed binding, and the path tracer and shadow tier declare their own
        // blocks at the same number.
        m_ParamsUBO->Bind();
        m_ParamsUBO->SetData(&params, UBOStructures::ReSTIRDIUBO::GetSize());

        // The instance / geometry / material / LIGHT tables at their canonical
        // SSBO bindings. Bound HERE rather than relied on from an earlier pass:
        // an indexed buffer binding is global state any draw may displace.
        //
        // Omitting this does not fail loudly. Every light record reads back
        // inactive, so OloReSTIRSampleCandidate rejects every draw; M still
        // counts the rejections, so the reservoir looks populated while its
        // weight sum stays zero, W is zero, and the resolve writes a BLACK
        // radiance target. The deferred shader then drops its own light loop in
        // favour of that black — so the frame goes dark and every reservoir
        // setting stops mattering, which reads as "the tier does nothing" rather
        // than "a buffer was not bound". Measured exactly that way before this
        // call existed.
        if (m_GPUScene != nullptr)
            m_GPUScene->Bind();

        const auto setFullscreenState = [&context](std::span<const u32> attachments)
        {
            RenderCommand::SetDepthTest(false);
            RenderCommand::SetDepthMask(false);
            RenderCommand::DisableStencilTest();
            RenderCommand::SetBlendState(false);
            RenderCommand::DisableCulling();
            RenderCommand::DisableScissorTest();
            RenderCommand::SetPolygonMode(RHI::PolygonMode::Fill);
            RenderCommand::SetColorMask(true, true, true, true);
            RenderCommand::SetDrawBuffers(attachments);
            // Clear to ZERO, which for a reservoir is the EMPTY reservoir
            // (kind 0 = None) and for the radiance target is alpha 0 = "no
            // value". So a draw that fails after the clear produces a frame lit
            // by the clustered tier rather than a black one — the same
            // asymmetry the shadow tier's clear-to-lit encodes.
            context.SetClearColor({ 0.0f, 0.0f, 0.0f, 0.0f });
            context.Clear();
        };

        const auto drawFullscreen = [&context]()
        {
            const auto va = MeshPrimitives::GetFullscreenTriangle();
            va->Bind();
            context.FlushHeapOffsets();
            RenderCommand::DrawIndexed(va);
        };

        // Every ReSTIR draw reads the same G-Buffer set, so the four bindings
        // are one helper rather than four copies that can drift apart.
        const auto bindGBuffer = [&context, sceneDepthID, albedoID, normalID, emissiveID]()
        {
            context.BindTextureOrHeapOffset(ShaderBindingLayout::TEX_POSTPROCESS_DEPTH, sceneDepthID,
                                            RHI::HeapSlotLifetime::FrameTransient);
            context.BindTextureOrHeapOffset(ShaderBindingLayout::TEX_GBUFFER_ALBEDO, albedoID,
                                            RHI::HeapSlotLifetime::FrameTransient);
            context.BindTextureOrHeapOffset(ShaderBindingLayout::TEX_GBUFFER_NORMAL, normalID,
                                            RHI::HeapSlotLifetime::FrameTransient);
            context.BindTextureOrHeapOffset(ShaderBindingLayout::TEX_GBUFFER_EMISSIVE, emissiveID,
                                            RHI::HeapSlotLifetime::FrameTransient);
        };

        auto& gpuTimers = GPUPassTimerPool::GetInstance();

        // ------------------------------------------------------------------
        // Draw A — RIS over the emitter set, one visibility ray on the survivor.
        // ------------------------------------------------------------------
        gpuTimers.BeginSubPass("ReSTIRDIInitialSample");
        initialFramebuffer->Bind();
        {
            const auto& spec = initialFramebuffer->GetSpecification();
            context.SetViewport(0, 0, spec.Width, spec.Height);
        }
        {
            constexpr std::array<u32, 5> attachments{ 0u, 1u, 2u, 3u, 4u };
            setFullscreenState(attachments);
        }
        m_InitialShader->Bind();
        bindGBuffer();
        drawFullscreen();
        initialFramebuffer->Unbind();
        gpuTimers.EndSubPass();

        // ------------------------------------------------------------------
        // Draw B — temporal reuse, gated on the #976 validity layer.
        // ------------------------------------------------------------------
        const RHI::ResourceHandle initial0 = initialFramebuffer->GetColorAttachmentHandle(0);
        const RHI::ResourceHandle initial1 = initialFramebuffer->GetColorAttachmentHandle(1);
        const RHI::ResourceHandle initial2 = initialFramebuffer->GetColorAttachmentHandle(2);
        const RHI::ResourceHandle initialSurface = initialFramebuffer->GetColorAttachmentHandle(3);
        const RHI::ResourceHandle initialRaw = initialFramebuffer->GetColorAttachmentHandle(4);

        gpuTimers.BeginSubPass("ReSTIRDITemporalReuse");
        temporalFramebuffer->Bind();
        {
            const auto& spec = temporalFramebuffer->GetSpecification();
            context.SetViewport(0, 0, spec.Width, spec.Height);
        }
        {
            constexpr std::array<u32, 4> attachments{ 0u, 1u, 2u, 3u };
            setFullscreenState(attachments);
        }
        m_TemporalShader->Bind();
        context.BindTextureOrHeapOffset(0, initial0, RHI::HeapSlotLifetime::FrameTransient);
        context.BindTextureOrHeapOffset(1, initial1, RHI::HeapSlotLifetime::FrameTransient);
        context.BindTextureOrHeapOffset(2, initial2, RHI::HeapSlotLifetime::FrameTransient);
        context.BindTextureOrHeapOffset(3, initialSurface, RHI::HeapSlotLifetime::FrameTransient);
        // With no history the shader ignores units 4..7 (the HISTORY_VALID flag
        // is clear), but they must still be bound to something valid or the
        // samplers dangle — a dangling sampler is undefined behaviour, not a
        // zero read.
        const auto bindHistoryOr = [&context](u32 unit, RHI::ResourceHandle history, RHI::ResourceHandle fallback)
        {
            context.BindTextureOrHeapOffset(unit, history.IsValid() ? history : fallback,
                                            history.IsValid() ? RHI::HeapSlotLifetime::Persistent
                                                              : RHI::HeapSlotLifetime::FrameTransient);
        };
        bindHistoryOr(4, sampleHistoryID, initial0);
        bindHistoryOr(5, radianceHistoryID, initial1);
        bindHistoryOr(6, stateHistoryID, initial2);
        bindHistoryOr(7, surfaceHistoryID, initialSurface);
        bindGBuffer();
        context.BindTextureOrHeapOffset(ShaderBindingLayout::TEX_GBUFFER_VELOCITY,
                                        velocityID.IsValid() ? velocityID : initial0,
                                        RHI::HeapSlotLifetime::FrameTransient);
        drawFullscreen();
        temporalFramebuffer->Unbind();
        gpuTimers.EndSubPass();

        // ------------------------------------------------------------------
        // Draw C — spatial reuse, ping-ponged across SpatialPasses.
        // ------------------------------------------------------------------
        Ref<Framebuffer> finalReservoir = temporalFramebuffer;
        for (u32 pass = 0; pass < spatialPasses; ++pass)
        {
            // By value, not by const reference: Framebuffer::Bind / Unbind are
            // non-const, and a const Ref<T>& yields a const T.
            Ref<Framebuffer> target = spatialFramebuffers[pass % 2u];
            Ref<Framebuffer> source = (pass == 0u) ? temporalFramebuffer : spatialFramebuffers[(pass + 1u) % 2u];

            // The pass index goes into the UBO so each pass draws a DIFFERENT
            // neighbour set. Without it, a second pass at the same radius would
            // resample the same neighbours and only re-normalise — more cost,
            // no more independent samples.
            params.ResamplingCounts =
                glm::uvec4(m_Settings.InitialCandidates, m_Settings.SpatialNeighbours, pass,
                           static_cast<u32>(std::to_underlying(m_Settings.BiasMode)));
            m_ParamsUBO->Bind();
            m_ParamsUBO->SetData(&params, UBOStructures::ReSTIRDIUBO::GetSize());

            gpuTimers.BeginSubPass("ReSTIRDISpatialReuse");
            target->Bind();
            {
                const auto& spec = target->GetSpecification();
                context.SetViewport(0, 0, spec.Width, spec.Height);
            }
            {
                constexpr std::array<u32, 3> attachments{ 0u, 1u, 2u };
                setFullscreenState(attachments);
            }
            m_SpatialShader->Bind();
            context.BindTextureOrHeapOffset(0, source->GetColorAttachmentHandle(0),
                                            RHI::HeapSlotLifetime::FrameTransient);
            context.BindTextureOrHeapOffset(1, source->GetColorAttachmentHandle(1),
                                            RHI::HeapSlotLifetime::FrameTransient);
            context.BindTextureOrHeapOffset(2, source->GetColorAttachmentHandle(2),
                                            RHI::HeapSlotLifetime::FrameTransient);
            bindGBuffer();
            drawFullscreen();
            target->Unbind();
            gpuTimers.EndSubPass();

            finalReservoir = target;
        }

        // ------------------------------------------------------------------
        // Draw D — resolve: one visibility ray, the AOVs, the moments.
        // ------------------------------------------------------------------
        gpuTimers.BeginSubPass("ReSTIRDIResolve");
        radianceFramebuffer->Bind();
        context.SetViewport(0, 0, outSpec.Width, outSpec.Height);
        {
            constexpr std::array<u32, 2> attachments{ 0u, 1u };
            setFullscreenState(attachments);
        }
        m_ResolveShader->Bind();
        context.BindTextureOrHeapOffset(0, finalReservoir->GetColorAttachmentHandle(0),
                                        RHI::HeapSlotLifetime::FrameTransient);
        context.BindTextureOrHeapOffset(1, finalReservoir->GetColorAttachmentHandle(1),
                                        RHI::HeapSlotLifetime::FrameTransient);
        context.BindTextureOrHeapOffset(2, finalReservoir->GetColorAttachmentHandle(2),
                                        RHI::HeapSlotLifetime::FrameTransient);
        context.BindTextureOrHeapOffset(3, initialRaw, RHI::HeapSlotLifetime::FrameTransient);
        context.BindTextureOrHeapOffset(4, temporalFramebuffer->GetColorAttachmentHandle(3),
                                        RHI::HeapSlotLifetime::FrameTransient);
        bindHistoryOr(5, momentsHistoryID, initialRaw);
        bindGBuffer();
        drawFullscreen();

        RenderCommand::SetDepthMask(true);
        radianceFramebuffer->Unbind();
        gpuTimers.EndSubPass();
    }

    void ReSTIRDIPass::SetupFramebuffer(u32 width, u32 height)
    {
        m_FramebufferSpec.Width = width;
        m_FramebufferSpec.Height = height;
    }

    void ReSTIRDIPass::ResizeFramebuffer(u32 width, u32 height)
    {
        if (width == 0 || height == 0)
            return;
        m_FramebufferSpec.Width = width;
        m_FramebufferSpec.Height = height;
    }

    void ReSTIRDIPass::OnReset()
    {
        m_Target = nullptr;
        m_SelectedSceneDepth = {};
        m_SelectedGBufferAlbedo = {};
        m_SelectedGBufferNormal = {};
        m_SelectedGBufferEmissive = {};
        m_SelectedVelocity = {};
        m_SelectedInitial = {};
        m_SelectedTemporal = {};
        m_SelectedSpatial = {};
        m_SelectedReservoirSampleHistory = {};
        m_SelectedReservoirRadianceHistory = {};
        m_SelectedReservoirStateHistory = {};
        m_SelectedSurfaceHistory = {};
        m_SelectedMomentsHistory = {};
    }
} // namespace OloEngine
