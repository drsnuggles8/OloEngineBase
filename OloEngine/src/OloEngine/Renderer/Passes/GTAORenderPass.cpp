#include "OloEnginePCH.h"
#include "OloEngine/Renderer/RGBuilder.h"
#include "OloEngine/Renderer/Debug/GPUPassTimerPool.h"
#include "OloEngine/Renderer/HeapBindingSeam.h"
#include "OloEngine/Renderer/RGCommandContext.h"
#include "OloEngine/Renderer/Passes/AOTargetIdentity.h"
#include "OloEngine/Renderer/Passes/GTAORenderPass.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/RHI/RHIProjectionSeam.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"

namespace OloEngine
{
    // Hilbert curve LUT: maps (x,y) in a 64×64 grid to a 1D index.
    // Used for spatiotemporal noise in GTAO to decorrelate samples.
    static constexpr u32 HILBERT_SIZE = 64;
    static constexpr u32 GTAO_HZB_TEXTURE_SLOT = 3;
    static constexpr u32 GTAO_NORMALS_TEXTURE_SLOT = 4;
    static constexpr u32 GTAO_HILBERT_TEXTURE_SLOT = 5;
    // VRCS per-tile shading rate (issue #683). Pass-local, like the three
    // above: an index into the shared heap-offset table this dispatch refills,
    // not an engine-wide TEX_* reservation — which is what keeps the feature
    // from consuming a real texture slot and moving HEAP_IMAGE_SLOT_BASE.
    static constexpr u32 GTAO_SHADING_RATE_TEXTURE_SLOT = 6;

    // Generate Hilbert curve index for a given (x, y) coordinate
    static u16 HilbertIndex(u32 x, u32 y)
    {
        u32 d = 0;
        for (u32 s = HILBERT_SIZE / 2; s > 0; s /= 2)
        {
            u32 rx = (x & s) > 0 ? 1 : 0;
            u32 ry = (y & s) > 0 ? 1 : 0;
            d += s * s * ((3 * rx) ^ ry);
            // Rotate
            if (ry == 0)
            {
                if (rx == 1)
                {
                    x = s - 1 - x;
                    y = s - 1 - y;
                }
                std::swap(x, y);
            }
        }
        return static_cast<u16>(d & 0xFFFF);
    }

    GTAORenderPass::GTAORenderPass()
    {
        SetName("GTAOPass");
        // Phase G slice 1 — compute-only; HZB + GTAO main pass + denoise all dispatch compute.
        // Candidate for async-compute overlap once multi-queue scheduling is added.
        SetPassWorkType(PassWorkType::Compute);
        SetAsyncComputeCandidate(true);
    }

    void GTAORenderPass::Setup(RGBuilder& builder, FrameBlackboard& blackboard)
    {
        RenderGraphNode::Setup(builder, blackboard);
        m_SelectedSceneDepthTexture = {};
        m_SelectedSceneNormalsTexture = {};
        m_SceneNormalsAreViewSpace = false;
        m_SelectedAOOutputTexture = {};
        m_SelectedEdgeTexture = {};
        m_SelectedHZBDepthTexture = {};
        m_SelectedDenoisePingTexture = {};
        m_SelectedDenoisePongTexture = {};
        m_SelectedPreviousColorTexture = {};

        if (!m_Settings.GTAOEnabled || m_Settings.ActiveAOTechnique != AOTechnique::GTAO)
            return;

        // VRCS luminance term (issue #683). Declared here so the graph knows
        // this pass samples the TAA history — without the Read edge the planner
        // is free to schedule the history's producer after us or alias its
        // storage, and the classifier would read a resource nobody promised it.
        //
        // Gated on the SETTINGS, not on whether classification will actually
        // run: a Setup() that branches on runtime state the fingerprint does
        // not hash is frozen at whatever the first frame decided
        // (virtual-shadow-map-page-cache.md §5). Both VRCS gates are hashed
        // into the blackboard fingerprint in RenderPipeline, so flipping either
        // rebuilds the graph and re-runs this.
        const bool vrcsRequested = m_Settings.VRCSEnabled && m_Settings.VRCSGTAO;
        if (vrcsRequested && blackboard.Temporal.TAAHistory.IsValid())
        {
            m_SelectedPreviousColorTexture = blackboard.Temporal.TAAHistory;
            [[maybe_unused]] const auto prevColorRead =
                builder.Read(blackboard.Temporal.TAAHistory, RGReadUsage::ShaderSample);
        }

        const bool willDispatchDenoise = WillDispatchDenoise();

        if (blackboard.Scene.SceneDepth.IsValid())
        {
            m_SelectedSceneDepthTexture = blackboard.Scene.SceneDepth;
            [[maybe_unused]] const auto sceneDepthRead = builder.Read(blackboard.Scene.SceneDepth, RGReadUsage::ShaderSample);
        }
        if (blackboard.Scene.SceneNormals.IsValid())
        {
            m_SelectedSceneNormalsTexture = blackboard.Scene.SceneNormals;
            // GTAO.comp converts its input to view space with u_ViewMatrix. The
            // deferred G-Buffer stores world-space normals, so that conversion is
            // correct there — but the forward path hands us normals the PBR shader
            // already put in view space, and transforming those again produced
            // garbage that read as full occlusion on every surface.
            m_SceneNormalsAreViewSpace = blackboard.Scene.SceneNormalsAreViewSpace;
            [[maybe_unused]] const auto sceneNormalsRead = builder.Read(blackboard.Scene.SceneNormals, RGReadUsage::ShaderSample);
        }
        if (blackboard.AO.AOBuffer.IsValid())
        {
            m_SelectedAOOutputTexture = blackboard.AO.AOBuffer;
            // AOBuffer is written via glCopyImageSubData from the final denoise
            // ping-pong slot, not a compute image-store. The dispatch path
            // writes to GTAODenoisePing/Pong (declared as ShaderImage above).
            builder.Write(blackboard.AO.AOBuffer, RGWriteUsage::TransferDest);
        }

        if (m_Width == 0u || m_Height == 0u)
            return;

        const auto nextPow2 = [](u32 value)
        {
            u32 result = 1u;
            while (result < value)
                result <<= 1u;
            return result;
        };

        const auto hzbW = nextPow2(m_Width);
        const auto hzbH = nextPow2(m_Height);
        u32 mipCount = 1u;
        for (u32 mipW = hzbW, mipH = hzbH; mipW > 1u || mipH > 1u; ++mipCount)
        {
            mipW = mipW > 1u ? (mipW / 2u) : 1u;
            mipH = mipH > 1u ? (mipH / 2u) : 1u;
        }

        if (blackboard.Scratch.HZBDepth.IsValid())
        {
            m_SelectedHZBDepthTexture = blackboard.Scratch.HZBDepth;
            // Intra-pass HZB mip-chain reduction: each compute dispatch reads
            // mip[i-1] and writes mip[i] of the same texture in sequence.
            builder.AllowSamePassReadWrite(blackboard.Scratch.HZBDepth);

            bool canUseMipViews = mipCount <= static_cast<u32>(blackboard.Scratch.HZBDepthMipViews.size());
            if (canUseMipViews)
            {
                for (u32 mip = 0u; mip < mipCount; ++mip)
                {
                    if (!blackboard.Scratch.HZBDepthMipViews[mip].IsValid())
                    {
                        canUseMipViews = false;
                        break;
                    }
                }
            }

            if (canUseMipViews)
            {
                builder.Write(blackboard.Scratch.HZBDepthMipViews[0u], RGWriteUsage::ShaderImage);
                for (u32 mip = 1u; mip < mipCount; ++mip)
                {
                    [[maybe_unused]] const auto hzbMipRead =
                        builder.Read(blackboard.Scratch.HZBDepthMipViews[mip - 1u], RGReadUsage::ShaderSample);
                    builder.Write(blackboard.Scratch.HZBDepthMipViews[mip], RGWriteUsage::ShaderImage);
                }
            }
            else
            {
                builder.Write(blackboard.Scratch.HZBDepth, RGWriteUsage::ShaderImage, RGSubresourceRange::Mip(0u));
                for (u32 mip = 1u; mip < mipCount; ++mip)
                {
                    [[maybe_unused]] const auto hzbMipRead =
                        builder.Read(blackboard.Scratch.HZBDepth, RGReadUsage::ShaderSample, RGSubresourceRange::Mip(mip - 1u));
                    builder.Write(blackboard.Scratch.HZBDepth, RGWriteUsage::ShaderImage, RGSubresourceRange::Mip(mip));
                }
            }

            [[maybe_unused]] const auto hzbRead = builder.Read(blackboard.Scratch.HZBDepth, RGReadUsage::ShaderSample);
        }

        if (blackboard.Scratch.GTAOEdge.IsValid())
        {
            m_SelectedEdgeTexture = blackboard.Scratch.GTAOEdge;
            // Intra-pass write-then-imageLoad: the GTAO main dispatch writes
            // GTAOEdge, then the denoise dispatch reads it back via imageLoad.
            builder.AllowSamePassReadWrite(blackboard.Scratch.GTAOEdge);
            builder.Write(blackboard.Scratch.GTAOEdge, RGWriteUsage::ShaderImage);
            [[maybe_unused]] const auto edgeRead = builder.Read(blackboard.Scratch.GTAOEdge, RGReadUsage::ShaderImage);
        }

        if (blackboard.Scratch.GTAODenoisePing.IsValid())
        {
            m_SelectedDenoisePingTexture = blackboard.Scratch.GTAODenoisePing;
            if (willDispatchDenoise)
            {
                // Intra-pass denoise ping-pong: each denoise iteration reads
                // one and writes the other; the chain alternates inside this
                // single Execute.
                builder.AllowSamePassReadWrite(blackboard.Scratch.GTAODenoisePing);
                builder.Write(blackboard.Scratch.GTAODenoisePing, RGWriteUsage::ShaderImage);
                [[maybe_unused]] const auto pingRead = builder.Read(blackboard.Scratch.GTAODenoisePing, RGReadUsage::ShaderImage);
            }
            else
            {
                builder.Write(blackboard.Scratch.GTAODenoisePing, RGWriteUsage::ShaderImage);
            }
        }

        if (willDispatchDenoise && blackboard.Scratch.GTAODenoisePong.IsValid())
        {
            m_SelectedDenoisePongTexture = blackboard.Scratch.GTAODenoisePong;
            // Intra-pass denoise ping-pong (see GTAODenoisePing above).
            builder.AllowSamePassReadWrite(blackboard.Scratch.GTAODenoisePong);
            builder.Write(blackboard.Scratch.GTAODenoisePong, RGWriteUsage::ShaderImage);
            [[maybe_unused]] const auto pongRead = builder.Read(blackboard.Scratch.GTAODenoisePong, RGReadUsage::ShaderImage);
        }
    }

    GTAORenderPass::~GTAORenderPass() = default;

    void GTAORenderPass::Init(const FramebufferSpecification& spec)
    {
        OLO_PROFILE_FUNCTION();

        m_FramebufferSpec = spec;
        m_Width = spec.Width;
        m_Height = spec.Height;

        // Initialize HZB generator
        m_HZBGenerator.Initialize();

        // Load compute shaders
        m_GTAOShader = ComputeShader::Create("assets/shaders/compute/GTAO.comp");
        m_DenoiseShader = ComputeShader::Create("assets/shaders/compute/GTAO_Denoise.comp");

        // Generate Hilbert LUT
        GenerateHilbertLUT();

        // Initialize HZB for current viewport
        m_HZBGenerator.Resize(m_Width, m_Height);

        // VRCS classification (issue #683). Initialized unconditionally, like
        // the HZB generator: the cost is one compute program plus a
        // (width/8 x height/8) R8UI image, and gating construction on a runtime
        // toggle would mean the first frame after the toggle flips has no
        // classifier and silently runs full rate.
        m_ShadingRateClassifier.Initialize();
        m_ShadingRateClassifier.Resize(m_Width, m_Height);

        OLO_CORE_INFO("GTAORenderPass: Initialized at {}x{}", m_Width, m_Height);
    }

    void GTAORenderPass::GenerateHilbertLUT()
    {
        OLO_PROFILE_FUNCTION();

        TextureSpecification lutSpec;
        lutSpec.Width = HILBERT_SIZE;
        lutSpec.Height = HILBERT_SIZE;
        lutSpec.Format = ImageFormat::R16UI;
        lutSpec.GenerateMips = false;
        lutSpec.MipLevels = 1;

        m_HilbertLUT = Texture2D::Create(lutSpec);

        // Generate LUT data
        std::vector<u16> data(HILBERT_SIZE * HILBERT_SIZE);
        for (u32 y = 0; y < HILBERT_SIZE; ++y)
        {
            for (u32 x = 0; x < HILBERT_SIZE; ++x)
            {
                data[y * HILBERT_SIZE + x] = HilbertIndex(x, y);
            }
        }

        m_HilbertLUT->SetData(data.data(), static_cast<u32>(data.size() * sizeof(u16)));
    }

    void GTAORenderPass::Execute(RGCommandContext& context)
    {
        auto prepared = PrepareParallelRecording(context);
        if (prepared.Record)
            prepared.Record(context);
        if (prepared.Publish)
            prepared.Publish();
    }

    RGPreparedPass GTAORenderPass::PrepareNoOcclusion(RHI::ResourceHandle texture, const char* reason)
    {
        // Resolve failures are diagnosed on the caller; the identity clear is
        // recorded only after the graph has issued the incoming transitions.
        if (reason != nullptr)
        {
            if (static u32 warnings = 0; warnings++ < 10)
                OLO_CORE_WARN("GTAORenderPass: {} (publishing fully visible AO)", reason);
        }
        return { .Record = [texture](RGCommandContext&)
                 { PublishNoOcclusion(texture, nullptr); },
                 .Resources = { { texture, true } } };
    }

    RGPreparedPass GTAORenderPass::PrepareParallelRecording(RGCommandContext& context)
    {
        OLO_PROFILE_FUNCTION();

        if (!m_Settings.GTAOEnabled || m_Settings.ActiveAOTechnique != AOTechnique::GTAO || !IsReadyForExecution())
        {
            return {};
        }

        // Follow-up: resolve the GTAO edge scratch texture from
        // the transient pool only. The execute path no longer falls back to
        // an owned edge texture.
        //
        // Resolved BEFORE the depth/normals guard below, deliberately: that
        // guard is one of the early returns that has to leave the AO target in
        // the "no occlusion" state, so it needs the handle in hand (#771).
        RHI::ResourceHandle edgeTexID{};
        RHI::ResourceHandle aoOutputTexID{};
        RHI::ResourceHandle denoisePingTexID{};
        RHI::ResourceHandle denoisePongTexID{};
        if (m_SelectedAOOutputTexture.IsValid())
            aoOutputTexID = context.ResolveTextureHandle(m_SelectedAOOutputTexture);
        if (m_SelectedEdgeTexture.IsValid())
            edgeTexID = context.ResolveTextureHandle(m_SelectedEdgeTexture);
        if (m_SelectedDenoisePingTexture.IsValid())
            denoisePingTexID = context.ResolveTextureHandle(m_SelectedDenoisePingTexture);

        // Whether the denoise chain needs its RESOURCES. Settings only, and
        // deliberately not the same question as whether it will actually
        // dispatch: the rate-heatmap suppression below depends on what
        // classification produced, which is not known until after the HZB.
        // Keeping the resource decision on the settings means Setup's
        // declarations and Execute's resolves cannot disagree.
        const bool willDispatchDenoise = WillDispatchDenoise();
        if (willDispatchDenoise && m_SelectedDenoisePongTexture.IsValid())
            denoisePongTexID = context.ResolveTextureHandle(m_SelectedDenoisePongTexture);

        // Self-resolving SceneDepth and SceneNormals: look
        // up directly from the render graph blackboard so no per-frame
        // side-channel setter calls are needed from EndScene().
        RHI::ResourceHandle depthID{};
        RHI::ResourceHandle normalsID{};
        if (m_SelectedSceneDepthTexture.IsValid())
            depthID = context.ResolveTextureHandle(m_SelectedSceneDepthTexture);
        if (m_SelectedSceneNormalsTexture.IsValid())
            normalsID = context.ResolveTextureHandle(m_SelectedSceneNormalsTexture);
        if (!depthID.IsValid() || !normalsID.IsValid())
        {
            return PrepareNoOcclusion(aoOutputTexID, "scene depth/normals did not resolve");
        }

        // From here on the AO target is RESOLVED, which means AOApplyPass will
        // sample it this frame whether or not we manage to produce anything.
        // Every remaining early return therefore has to leave it holding the
        // "no occlusion" identity (1.0) instead of whatever the transient pool
        // handed us — see PublishNoOcclusion (issue #771).
        if (!edgeTexID.IsValid() || !aoOutputTexID.IsValid() || !denoisePingTexID.IsValid())
        {
            return PrepareNoOcclusion(aoOutputTexID, "edge/AO/denoise-ping scratch did not resolve");
        }
        if (willDispatchDenoise && !denoisePongTexID.IsValid())
        {
            return PrepareNoOcclusion(aoOutputTexID, "denoise-pong scratch did not resolve");
        }

        // Phase D / H follow-up: resolve transient HZB scratch from the render
        // graph and require it to exist for execution.
        RHI::ResourceHandle transientHZBID{};
        if (m_SelectedHZBDepthTexture.IsValid())
            transientHZBID = context.ResolveTextureHandle(m_SelectedHZBDepthTexture);
        if (!transientHZBID.IsValid())
        {
            m_HZBGenerator.ClearExternalHZBTexture();
            return PrepareNoOcclusion(aoOutputTexID, "HZB scratch did not resolve");
        }
        m_HZBGenerator.SetExternalHZBTexture(transientHZBID, m_HZBGenerator.GetMipCount());

        if (!m_RecordingGTAOUBO)
            m_RecordingGTAOUBO = UniformBuffer::Create(UBOStructures::GTAOUBO::GetSize(), ShaderBindingLayout::UBO_GTAO);
        if (!m_DenoiseUBO)
            m_DenoiseUBO = UniformBuffer::Create(UBOStructures::GTAODenoiseUBO::GetSize(), ShaderBindingLayout::UBO_GTAO_DENOISE);
        RHI::ResourceHandle previousColorID{};
        if (m_Settings.VRCSEnabled && m_Settings.VRCSGTAO)
        {
            m_ShadingRateClassifier.Resize(m_Width, m_Height);
            if (m_SelectedPreviousColorTexture.IsValid())
                previousColorID = context.ResolveTextureHandle(m_SelectedPreviousColorTexture);
        }
        auto inputs = std::make_shared<RecordingInputs>(RecordingInputs{
            .Depth = depthID, .Normals = normalsID, .PreviousColor = previousColorID, .AO = aoOutputTexID, .Edge = edgeTexID, .Ping = denoisePingTexID, .Pong = denoisePongTexID, .Denoise = willDispatchDenoise, .GPUData = m_GPUData ? *m_GPUData : UBOStructures::GTAOUBO{} });
        RGPreparedPass prepared;
        if (m_GTAOUBO)
            prepared.Resources.Add({ m_GTAOUBO->GetRHIHandle(), true });
        for (auto resource : { depthID, normalsID, previousColorID, m_HilbertLUT->GetRHIHandle() })
            prepared.Resources.Add({ resource, false });
        for (auto resource : { aoOutputTexID, edgeTexID, denoisePingTexID, denoisePongTexID, transientHZBID,
                               m_ShadingRateClassifier.GetRateTexture(), m_RecordingGTAOUBO->GetRHIHandle(), m_DenoiseUBO->GetRHIHandle() })
            prepared.Resources.Add({ resource, true });
        prepared.Record = [this, inputs](RGCommandContext&)
        { RecordPrepared(*inputs); };
        prepared.Publish = [this, inputs]
        {
            if (m_GPUData)
                *m_GPUData = inputs->GPUData;
            if (m_GTAOUBO)
            {
                m_GTAOUBO->SetData(&inputs->GPUData, UBOStructures::GTAOUBO::GetSize());
                m_GTAOUBO->Bind();
            }
        };
        return prepared;
    }

    void GTAORenderPass::RecordPrepared(RecordingInputs& inputs)
    {
        // The structural event (issue #771). A render-band change — the FSR1
        // `Upscale` toggle is the one that bites — resizes every GTAO scratch
        // target, and RenderPipeline::PopulateBlackboard evicts the transient
        // pool on the same edge (#563), so this frame's AO chain lands on
        // FRESHLY ALLOCATED storage. Fresh VRAM is not specified, and when the
        // driver hands back zeroes the AO target reads as AO = 0 — *maximum*
        // occlusion — which PostProcess_SSAOApply multiplies straight through
        // to an exactly-black frame. Recycled (dirty, non-zero) pages hid it,
        // which is why the failure tracked allocation history rather than any
        // code path. Seed the identity before the dispatch so the band-change
        // frame can never present uninitialised storage as full occlusion.
        // Only the AO TARGET is seeded here, not the ping/pong/edge scratch:
        // GTAO.comp and GTAO_Denoise.comp both bounds-check against
        // u_ScreenWidth/Height and write every texel inside it, and the denoise
        // reads nothing outside that region — so the scratch chain has no
        // read-before-write to protect. The AO target does: the final
        // CopyImageSubData covers only m_Width x m_Height of it.
        if (m_Width != m_LastExecutedWidth || m_Height != m_LastExecutedHeight)
        {
            PublishNoOcclusion(inputs.AO, nullptr);
            m_LastExecutedWidth = m_Width;
            m_LastExecutedHeight = m_Height;
        }

        // (The previous "log on input change" diagnostic was dropped: the AO
        // output is double-buffered, so the texture ID flips every frame and
        // the dedup never holds — it fired ~60 times per second. If you need
        // to trace AO inputs again, drop a one-shot OLO_CORE_TRACE here.)

        // Step 1: Generate HZB from scene depth
        //
        // Sub-pass brackets (issue #720) isolate each dispatch's GPU-ms under
        // GPUPassTimerPool's "GTAOPass" bracket instead of folding HZB, GTAO
        // and denoise into one undifferentiated number. This is what let the
        // per-shader thread-group swizzle measurement find that GTAO.comp and
        // HZB.comp regress under the swizzle (see ThreadGroupSwizzle.glsl) —
        // both dispatches below are therefore UNSWIZZLED; only GTAO_Denoise
        // adopted it. The brackets stay regardless, for future profiling.
        auto* gpuSubTimers = RenderCommand::IsRecordingParallelItem() ? nullptr : &GPUPassTimerPool::GetInstance();
        if (gpuSubTimers)
            gpuSubTimers->BeginSubPass("HZB");
        {
            // The rendered corner of the depth under a dynamic render scale.
            const glm::vec2 bounds = RenderViewportBounds(m_Width, m_Height);
            m_HZBGenerator.SetSourceExtent(static_cast<u32>(std::lround(static_cast<f32>(m_Width) * bounds.x)),
                                           static_cast<u32>(std::lround(static_cast<f32>(m_Height) * bounds.y)));
        }
        m_HZBGenerator.Generate(inputs.Depth);
        if (gpuSubTimers)
            gpuSubTimers->EndSubPass();

        // Step 1b: Variable Rate Compute Shading classification (issue #683).
        //
        // Its own sub-pass bracket, like HZB and the denoise, so its GPU-ms is
        // separable from the saving it is supposed to buy: a classification
        // that costs more than it saves is the failure mode this feature has,
        // and folding it into the GTAO number would hide exactly that.
        //
        // Ordered AFTER the HZB and BEFORE the GTAO dispatch because it reads
        // scene depth (not the pyramid) and GTAO reads its output. It runs on
        // its own program, so the seam's per-program bindless fork is
        // re-evaluated for the GTAO dispatch below.
        ++m_FrameCounter;
        m_VRCSActiveLastExecute = false;
        if (m_Settings.VRCSEnabled && m_Settings.VRCSGTAO)
        {
            ShadingRateClassifier::Inputs rateInputs;
            rateInputs.SceneDepth = inputs.Depth;
            rateInputs.ViewNormals = inputs.Normals;
            rateInputs.PreviousColor = inputs.PreviousColor;
            // Both come from the render graph's transient pool, so a Persistent
            // view would memoise an offset onto an object the planner may
            // reassign next frame (issue #691). The lifetime follows the
            // RESOURCE, not the slot.
            rateInputs.SceneDepthLifetime = RHI::HeapSlotLifetime::FrameTransient;
            rateInputs.ViewNormalsLifetime = RHI::HeapSlotLifetime::FrameTransient;
            rateInputs.PreviousColorLifetime = RHI::HeapSlotLifetime::FrameTransient;
            // The same two projection coefficients GTAO uploads; computed once
            // in UploadGTAOUniforms, but that runs after this, so derive them
            // here from the same matrix rather than reading stale UBO state.
            rateInputs.DepthLinearizeA = m_Projection[2][2];
            rateInputs.DepthLinearizeB = m_Projection[3][2];

            ShadingRateClassifier::Thresholds thresholds;
            thresholds.Depth = m_Settings.VRCSDepthThreshold;
            thresholds.Normal = m_Settings.VRCSNormalThreshold;
            thresholds.Luma = m_Settings.VRCSLumaThreshold;
            thresholds.Coarse4x4Scale = m_Settings.VRCS4x4ToleranceScale;
            thresholds.Allow4x4 = m_Settings.VRCSAllow4x4;

            if (gpuSubTimers)
                gpuSubTimers->BeginSubPass("VRCSClassify");
            m_VRCSActiveLastExecute = m_ShadingRateClassifier.Classify(m_FrameCounter, rateInputs, thresholds);
            if (gpuSubTimers)
                gpuSubTimers->EndSubPass();
        }

        // Step 2: Upload GTAO uniforms
        UploadGTAOUniforms(inputs.GPUData, *m_RecordingGTAOUBO);

        // The rate heatmap suppresses the denoise (issue #683): GTAO.comp
        // writes a per-tile block pattern into the AO term instead of AO, and
        // four bilateral blur passes over that is a blur of the very thing the
        // overlay exists to show.
        //
        // Keyed on the SAME condition the shader's heatmap branch is
        // (m_VRCSActiveLastExecute && VRCSDebugOverlay, set by
        // UploadGTAOUniforms just above), never on the settings alone. Those
        // two disagree whenever classification declines — a VRCSClassify.comp
        // that failed to compile, a missing input — and settings-keyed
        // suppression then left the shader writing REAL AO with the denoise
        // switched off, compositing a raw noisy AO buffer with no heatmap to
        // explain it and no diagnostic anywhere.
        const bool vrcsHeatmapActive = inputs.GPUData.VRCSParams.y != 0;
        const bool dispatchDenoise = inputs.Denoise && !vrcsHeatmapActive;

        // Step 3: Dispatch GTAO main pass
        if (gpuSubTimers)
            gpuSubTimers->BeginSubPass("GTAO");
        DispatchGTAO(inputs.Ping, inputs.Normals, inputs.Edge);
        if (gpuSubTimers)
            gpuSubTimers->EndSubPass();

        // Step 4: Denoise (if enabled)
        if (dispatchDenoise)
        {
            if (gpuSubTimers)
                gpuSubTimers->BeginSubPass("GTAO_Denoise");
            DispatchDenoise(inputs.Edge, inputs.Ping, inputs.Pong);
            if (gpuSubTimers)
                gpuSubTimers->EndSubPass();
        }

        const RHI::ResourceHandle finalAOTextureID = (dispatchDenoise && (m_Settings.GTAODenoisePasses % 2 != 0))
                                                         ? inputs.Pong
                                                         : inputs.Ping;
        if (finalAOTextureID.IsValid() && finalAOTextureID != inputs.AO)
        {
            RenderCommand::MemoryBarrier(
                MemoryBarrierFlags::ShaderImageAccess |
                MemoryBarrierFlags::TextureFetch |
                MemoryBarrierFlags::TextureUpdate);

            RenderCommand::CopyImageSubData(finalAOTextureID, RendererAPI::TextureTargetType::Texture2D,
                                            inputs.AO, RendererAPI::TextureTargetType::Texture2D,
                                            m_Width, m_Height);
        }
    }

    void GTAORenderPass::PublishNoOcclusion(RHI::ResourceHandle aoOutputTexture, const char* skipReason)
    {
        if (!aoOutputTexture.IsValid())
            return;

        // 1.0 == fully visible. AOApplyPass computes `sceneColor * mix(1, ao,
        // intensity)`, so this is the only value that makes "GTAO produced
        // nothing this frame" a no-op rather than a black frame. GTAO.comp
        // itself never emits below 0.03 (its visibility clamp), so an AO texel
        // of exactly 0 reaching the apply pass always means unwritten storage.
        PublishAOTargetAsFullyVisible(aoOutputTexture);

        // Every skip that reaches here used to be a bare `return;`, which is
        // what let issue #771 read as an order-dependent flake for weeks.
        // Rate-limited: a persistent resolve failure would otherwise log once
        // per frame.
        if (skipReason != nullptr)
        {
            if (static u32 s_SkipWarnings = 0; s_SkipWarnings++ < 10)
            {
                OLO_CORE_WARN("GTAORenderPass: skipped this frame ({}); AO target published as "
                              "fully visible so the apply pass does not multiply the scene by "
                              "uninitialised storage.",
                              skipReason);
            }
        }
    }

    void GTAORenderPass::UploadGTAOUniforms(UBOStructures::GTAOUBO& data, UniformBuffer& upload)
    {
        // THE ROW ORDER OF THE TEXTURES THIS PASS READS (issue #1463). On
        // Vulkan the projection seam flips clip y, so memory row 0 (uv v = 0)
        // holds the TOP of the view where GL holds the bottom
        // (RHIProjectionSeam.h). The seam's reconstruction projection carries
        // exactly that row flip and is identity on GL, so proj11 below is
        // negative on Vulkan and every reconstructed position lands the right
        // way up. With the raw projection Vulkan reconstructed the scene
        // mirrored against its (unmirrored) view normals; the old symmetric
        // horizon seed hid most of it, XeGTAO's side-sensitive one does not
        // (a 45-degree floor read 0.22 live). GTAO.comp takes +omega's view
        // direction from sign(u_NDCToViewMul) for the same reason.
        const glm::mat4 reconstruction = RHI::AdjustProjectionForShaderReconstruction(m_Projection);

        // NDCToView: unproject from normalized screen [0,1] to view-space XY.
        //
        // GL convention on BOTH axes: (2u - 1) / proj00 and (2v - 1) / proj11,
        // with the projection's own offset where its middle is not the camera's axis
        // (a tile of a large picture): RHI::ScreenToView.
        // The XeGTAO reference negates the Y pair (-2/proj11, +1/proj11)
        // because D3D texture coordinates put v = 0 at the TOP row; this port
        // consumes GL-convention inputs everywhere (the compute's pixCoord
        // row 0 is the framebuffer BOTTOM: the HZB is a 1:1 texelFetch copy
        // of the scene depth and the view-normals texture is fetched with the
        // same coordinates), so keeping the D3D flip NEGATED view-space Y for
        // every reconstructed sample position while the decoded surface
        // normals stayed correct. All horizon angles were reflected about the
        // horizontal plane: invisible looking straight down (symmetric), a
        // full-frame visibility collapse to the 0.03 floor at grazing views
        // (the sea / quay "goosebumps" weave rode on that collapsed AO).
        //
        // Under a dynamic render scale (#1537) the frame fills only the
        // [0, render) corner of these display-sized targets, so the [0,1]
        // screen position the compute derives from its pixel is the frame's
        // position times the bounds: dividing Mul by the bounds unprojects the
        // corner as the whole frame, and the pixel radius (1 / Mul.x) shrinks
        // with it. Add is unchanged (the corner starts at 0).
        const glm::vec2 renderBounds = RenderViewportBounds(m_Width, m_Height);
        const RHI::ScreenToView toView = RHI::ScreenToViewOf(reconstruction);
        data.NDCToViewMul = toView.Mul / renderBounds;
        data.RenderBounds = glm::vec4(renderBounds, 0.0f, 0.0f);
        data.NDCToViewAdd = toView.Add;

        f32 pixelSizeX = 1.0f / static_cast<f32>(m_Width);
        f32 pixelSizeY = 1.0f / static_cast<f32>(m_Height);
        data.NDCToViewMul_x_PixelSize = data.NDCToViewMul * glm::vec2(pixelSizeX, pixelSizeY);

        data.EffectRadius = m_Settings.GTAORadius;
        data.FinalValuePower = m_Settings.GTAOPower;
        data.EffectFalloffRange = m_Settings.GTAOFalloffRange;
        data.SampleDistributionPower = m_Settings.GTAOSampleDistribution;
        data.ThinOccluderCompensation = m_Settings.GTAOThinCompensation;
        data.DepthMIPSamplingOffset = m_Settings.GTAODepthMipOffset;
        data.DenoiseBlurBeta = m_Settings.GTAODenoiseBeta;

        // Depth linearization: proj[2][2] and proj[3][2]
        data.DepthLinearizeA = m_Projection[2][2];
        data.DepthLinearizeB = m_Projection[3][2];

        data.HZBUVFactor = m_HZBGenerator.GetUVFactor();
        data.ScreenWidth = static_cast<i32>(m_Width);
        data.ScreenHeight = static_cast<i32>(m_Height);

        data.DenoiseEnabled = m_Settings.GTAODenoiseEnabled ? 1 : 0;
        data.DenoisePasses = m_Settings.GTAODenoisePasses;
        data.DebugView = m_Settings.GTAODebugView ? 1 : 0;

        // Transforms world-space G-Buffer normals to view space. When the source is
        // ALREADY view space (the forward path's scene-colour RT2, written as
        // octEncode(mat3(u_View) * N) by PBR_MultiLight.glsl) this must be identity
        // instead — applying the view matrix a second time rotates every normal out
        // of the hemisphere the horizon search assumes and drives AO to zero
        // everywhere, swimming as the camera turns.
        data.ViewMatrix = m_SceneNormalsAreViewSpace ? glm::mat4(1.0f) : m_ViewMatrix;

        // VRCS (issue #683). Keyed on what classification ACTUALLY produced
        // this frame, never on the settings alone: if Classify() declined —
        // shader failed to compile, inputs missing, viewport not sized yet —
        // the rate image holds no rates for this frame, and telling GTAO.comp
        // to consume it anyway would coarsen off whatever it happened to
        // contain. The heatmap follows the same gate, so a debug view that
        // shows nothing means "no rates", not "all tiles full rate".
        data.VRCSParams = glm::ivec4(m_VRCSActiveLastExecute ? 1 : 0,
                                     (m_VRCSActiveLastExecute && m_Settings.VRCSDebugOverlay) ? 1 : 0, 0, 0);

        const f32 wideRadius = std::isfinite(m_Settings.GTAOWideRadius) ? std::max(m_Settings.GTAOWideRadius, 0.0f) : 0.0f;
        const f32 wideThin = std::isfinite(m_Settings.GTAOWideThinCompensation) ? std::max(m_Settings.GTAOWideThinCompensation, 0.0f) : 0.0f;
        const f32 wideStrength = std::isfinite(m_Settings.GTAOWideStrength) ? std::clamp(m_Settings.GTAOWideStrength, 0.0f, 1.0f) : 1.0f;
        data.WideAOParams = glm::vec4(wideRadius, 0.70f, wideThin, wideStrength);
        data.WideUp = glm::vec4(glm::normalize(glm::vec3(m_ViewMatrix[1])), 0.0f);

        upload.SetData(&data, UBOStructures::GTAOUBO::GetSize());
        upload.Bind();
    }

    void GTAORenderPass::DispatchGTAO(RHI::ResourceHandle aoOutputTextureID, RHI::ResourceHandle normalsTextureID,
                                      RHI::ResourceHandle edgeTexID)
    {
        OLO_PROFILE_FUNCTION();

        m_GTAOShader->Bind();

        // Bind output images.
        //
        // FrameTransient: every one of these comes from context.ResolveTextureHandle,
        // i.e. the render graph's transient pool, so their descriptors must come from
        // the per-frame ring. A Persistent view of a pooled target would memoise an
        // offset onto an object the pool can hand to a different logical resource next
        // frame — the aliasing hazard the two lifetime classes exist to separate.
        HeapBinding::BindImageOrOffset(0, aoOutputTextureID, 0, false, 0, RHI::Access::StorageWrite,
                                       RHI::Format::R8UNorm, RHI::HeapSlotLifetime::FrameTransient);
        HeapBinding::BindImageOrOffset(1, edgeTexID, 0, false, 0, RHI::Access::StorageWrite,
                                       RHI::Format::R8UNorm, RHI::HeapSlotLifetime::FrameTransient);

        // Bind inputs. The lifetimes differ per input and are not interchangeable,
        // and the HZB's is NOT a property of this pass — it must be asked for.
        //
        // GetHZBTexture() returns the generator's own pyramid only when nothing has
        // called SetExternalHZBTexture. The GTAO path routinely supplies the
        // graph-pooled Scratch.HZBDepth instead, and a Persistent view of a pooled
        // target memoises an offset onto an object the planner may reassign next
        // frame — so GetHZBLifetime() answers FrameTransient in exactly that case.
        // An earlier version of this comment called the HZB "pass-owned
        // (memoisable, Persistent)", which is true only for the generator-owned
        // half and was the reasoning behind the wrong hard-coded lifetime here.
        //
        // The Hilbert LUT genuinely is pass-owned and stays Persistent; the view
        // normals come from the transient pool and take a per-frame ring slot
        // (issue #691).
        //
        // THE HZB'S SAMPLER IS STATED, NOT INHERITED (issue #1503). GTAO.comp
        // reads it with textureLod at a per-sample mip, so it needs trilinear
        // filtering and clamp-to-edge. Inherited, it got neither: the texture is
        // created Repeat, and on GL its chain is written by compute, so the
        // object never counts as mipmapped and its min filter stays GL_LINEAR:
        // every GL read came from level 0 (a GTAODepthMipOffset change moved 21
        // pixels on GL against 350k on Vulkan). HZBGenerator::Generate put
        // SamplingDesc() on the texture object before its first bind (GL's slot
        // path samples with that); the bind carries it for Vulkan and the heap.
        const RHI::ResourceHandle hzbID = m_HZBGenerator.GetHZBTexture();
        HeapBinding::BindTextureOrOffset(GTAO_HZB_TEXTURE_SLOT, hzbID, m_HZBGenerator.GetHZBLifetime(),
                                         HZBGenerator::SamplingDesc());

        HeapBinding::BindTextureOrOffset(GTAO_NORMALS_TEXTURE_SLOT, normalsTextureID,
                                         RHI::HeapSlotLifetime::FrameTransient);

        HeapBinding::BindTextureOrOffset(GTAO_HILBERT_TEXTURE_SLOT, m_HilbertLUT->GetRHIHandle(),
                                         RHI::HeapSlotLifetime::Persistent);

        // VRCS per-tile shading rate (issue #683). Bound UNCONDITIONALLY, with
        // the Hilbert LUT standing in when no rate image exists — same reason
        // the classifier always binds its previous-colour slot. The heap-offset
        // table is shared and persistent across dispatches, so a slot this
        // dispatch never writes keeps whatever the previous flush left there.
        // The substitute is the only other UNSIGNED sampler this shader binds,
        // which matters: a heap handle carries no type, so standing in a float
        // texture would have GTAO.comp reinterpret it through usampler2D and
        // read garbage (glsl-shaders.md §5d). u_VRCSParams.x is 0 in that case
        // so the shader never fetches it.
        //
        // Persistent, not FrameTransient: the rate image is the classifier's
        // OWN texture, never a graph-pooled target, so its view is memoisable.
        const RHI::ResourceHandle rateTexID = m_ShadingRateClassifier.GetRateTexture();
        const bool rateReady = m_VRCSActiveLastExecute && rateTexID.IsValid();
        HeapBinding::BindTextureOrOffset(GTAO_SHADING_RATE_TEXTURE_SLOT,
                                         rateReady ? rateTexID : m_HilbertLUT->GetRHIHandle(),
                                         rateReady ? ShadingRateClassifier::GetRateLifetime()
                                                   : RHI::HeapSlotLifetime::Persistent);

        // Dispatch 16×16 workgroups
        u32 groupsX = (m_Width + 15) / 16;
        u32 groupsY = (m_Height + 15) / 16;
        HeapBinding::FlushOffsets();
        RenderCommand::DispatchCompute(groupsX, groupsY, 1);

        // Barrier: AO + edges must be visible for denoise
        RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderImageAccess | MemoryBarrierFlags::TextureFetch);

        m_GTAOShader->Unbind();
    }

    void GTAORenderPass::DispatchDenoise(RHI::ResourceHandle edgeTexID, RHI::ResourceHandle pingTextureID,
                                         RHI::ResourceHandle pongTextureID)
    {
        OLO_PROFILE_FUNCTION();

        m_DenoiseShader->Bind();

        u32 groupsX = (m_Width + 7) / 8;
        u32 groupsY = (m_Height + 7) / 8;

        // Edge texture is always read-only.
        //
        // NOTE this is the SAME texture DispatchGTAO just bound for WRITING. GL folds
        // the two to one image handle (glGetImageHandleARB takes no access), so the
        // backend widens its residency to READ_WRITE rather than transitioning it
        // twice — reading a WRITE_ONLY-resident handle is undefined, and a second
        // residency transition is an INVALID_OPERATION.
        HeapBinding::BindImageOrOffset(2, edgeTexID, 0, false, 0, RHI::Access::StorageRead,
                                       RHI::Format::R8UNorm, RHI::HeapSlotLifetime::FrameTransient);

        i32 passes = m_Settings.GTAODenoisePasses;
        bool readFromTex0 = true;

        // Former bare uniform via ComputeShader::SetInt — a no-op on the
        // Vulkan route (issue #691). Refilled per pass: each SetData
        // is a fresh per-dispatch address on the arena-versioned backend.

        for (i32 pass = 0; pass < passes; ++pass)
        {
            // Alternate horizontal/vertical
            UBOStructures::GTAODenoiseUBO denoiseParams{};
            denoiseParams.BlurHorizontal = (pass % 2 == 0) ? 1 : 0;
            m_DenoiseUBO->SetData(&denoiseParams, sizeof(denoiseParams));
            m_DenoiseUBO->Bind();

            if (readFromTex0)
            {
                HeapBinding::BindImageOrOffset(0, pingTextureID, 0, false, 0, RHI::Access::StorageRead,
                                               RHI::Format::R8UNorm, RHI::HeapSlotLifetime::FrameTransient);
                HeapBinding::BindImageOrOffset(1, pongTextureID, 0, false, 0, RHI::Access::StorageWrite,
                                               RHI::Format::R8UNorm, RHI::HeapSlotLifetime::FrameTransient);
            }
            else
            {
                HeapBinding::BindImageOrOffset(0, pongTextureID, 0, false, 0, RHI::Access::StorageRead,
                                               RHI::Format::R8UNorm, RHI::HeapSlotLifetime::FrameTransient);
                HeapBinding::BindImageOrOffset(1, pingTextureID, 0, false, 0, RHI::Access::StorageWrite,
                                               RHI::Format::R8UNorm, RHI::HeapSlotLifetime::FrameTransient);
            }

            // Per ITERATION: ping and pong swap roles every pass, so a flush hoisted
            // out of the loop would publish only the final pass's pair.
            HeapBinding::FlushOffsets();
            RenderCommand::DispatchCompute(groupsX, groupsY, 1);
            RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderImageAccess | MemoryBarrierFlags::TextureFetch);

            readFromTex0 = !readFromTex0;
        }

        m_DenoiseShader->Unbind();
    }
    void GTAORenderPass::SetupFramebuffer(u32 width, u32 height)
    {
        OLO_PROFILE_FUNCTION();

        if (width == 0 || height == 0)
        {
            return;
        }

        m_FramebufferSpec.Width = width;
        m_FramebufferSpec.Height = height;
        m_Width = width;
        m_Height = height;

        m_HZBGenerator.Resize(width, height);
        m_ShadingRateClassifier.Resize(width, height);
    }

    void GTAORenderPass::ResizeFramebuffer(u32 width, u32 height)
    {
        OLO_PROFILE_FUNCTION();

        if (width == 0 || height == 0)
        {
            return;
        }

        m_FramebufferSpec.Width = width;
        m_FramebufferSpec.Height = height;
        m_Width = width;
        m_Height = height;

        m_HZBGenerator.Resize(width, height);
        m_ShadingRateClassifier.Resize(width, height);

        OLO_CORE_INFO("GTAORenderPass: Resized to {}x{}", width, height);
    }

    void GTAORenderPass::OnReset()
    {
        // Advance the spatio-temporal noise phase ONLY when TAA is enabled.
        // XeGTAO's animated noise index exists to be temporally resolved by
        // TAA; without TAA the R1/Hilbert pattern visibly boils every frame —
        // the "goosebumps" weave over the water and distant quay. With a
        // fixed phase the residual pattern is static and the (edge-aware)
        // denoise output is temporally stable, matching reference XeGTAO
        // behavior for the no-TAA configuration.
        if (m_GPUData && m_Settings.TAAEnabled)
        {
            m_GPUData->NoiseIndex = (m_GPUData->NoiseIndex + 1) % 256;
        }
        m_SelectedSceneDepthTexture = {};
        m_SelectedSceneNormalsTexture = {};
        m_SceneNormalsAreViewSpace = false;
        m_SelectedAOOutputTexture = {};
        m_SelectedEdgeTexture = {};
        m_SelectedHZBDepthTexture = {};
        m_SelectedDenoisePingTexture = {};
        m_SelectedDenoisePongTexture = {};
        m_SelectedPreviousColorTexture = {};
    }
} // namespace OloEngine
