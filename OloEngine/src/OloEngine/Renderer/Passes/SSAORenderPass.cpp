#include "OloEnginePCH.h"
#include "OloEngine/Renderer/RenderGraphOutOfBand.h"
#include "OloEngine/Renderer/RHI/RHIDescriptorHeap.h"
#include "OloEngine/Renderer/Passes/AOTargetIdentity.h"
#include "OloEngine/Renderer/Passes/SSAORenderPass.h"
#include "OloEngine/Renderer/RGBuilder.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/RGCommandContext.h"
#include "OloEngine/Renderer/RendererAPI.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"

#include <array>
#include <random>

namespace OloEngine
{
    SSAORenderPass::SSAORenderPass()
    {
        SetName("SSAOPass");
    }

    void SSAORenderPass::Setup(RGBuilder& builder, FrameBlackboard& blackboard)
    {
        RenderGraphNode::Setup(builder, blackboard);
        m_SelectedSceneDepthTexture = {};
        m_SelectedSceneNormalsTexture = {};
        m_SceneNormalsAreViewSpace = false;
        m_SelectedAOOutputTexture = {};
        m_SelectedBlurFramebuffer = {};

        if (!m_Settings.SSAOEnabled || m_Settings.ActiveAOTechnique != AOTechnique::SSAO)
            return;

        // The shared SSAO parameter block AOApplyPass binds is published after
        // this pass records (#1331).
        builder.Publish(RGOutOfBandBoundaries::SSAOParameters);

        if (blackboard.Scene.SceneDepth.IsValid())
        {
            m_SelectedSceneDepthTexture = blackboard.Scene.SceneDepth;
            [[maybe_unused]] const auto sceneDepthRead = builder.Read(blackboard.Scene.SceneDepth, RGReadUsage::ShaderSample);
        }
        if (blackboard.Scene.SceneNormals.IsValid())
        {
            m_SelectedSceneNormalsTexture = blackboard.Scene.SceneNormals;
            // SSAO.glsl rotates its normal input by u_ViewMatrix. The deferred
            // G-Buffer's normals are WORLD-space; decoding them as view-space
            // tilted every hemisphere by the camera's rotation, so deferred
            // SSAO found occlusion the forward path (view-space normals) did
            // not, on identical geometry.
            m_SceneNormalsAreViewSpace = blackboard.Scene.SceneNormalsAreViewSpace;
            [[maybe_unused]] const auto sceneNormalsRead = builder.Read(blackboard.Scene.SceneNormals, RGReadUsage::ShaderSample);
        }
        if (blackboard.AO.AOBuffer.IsValid())
        {
            m_SelectedAOOutputTexture = blackboard.AO.AOBuffer;
            builder.Write(blackboard.AO.AOBuffer, RGWriteUsage::RenderTarget);
        }

        if (blackboard.Scratch.SSAORaw.IsValid())
        {
            SetPrimaryOutputFramebufferHandle(blackboard.Scratch.SSAORaw);
            // Intra-pass write-then-sample: Pass 1 renders raw SSAO into this
            // framebuffer; Pass 2 (bilateral blur) samples it back as a
            // texture within the same Execute. Graph-owned scratch with no
            // prior writer to chain against.
            builder.AllowSamePassReadWrite(blackboard.Scratch.SSAORaw);
            builder.Write(blackboard.Scratch.SSAORaw, RGWriteUsage::RenderTarget);
            [[maybe_unused]] const auto rawRead = builder.Read(blackboard.Scratch.SSAORaw, RGReadUsage::RenderTargetRead);
            // Draw declarations (#1669): the SSAO shader into the raw SSAO target (no draw-buffer list).
            builder.DeclareDraw(blackboard.Scratch.SSAORaw, m_SSAOShader);
        }

        if (blackboard.Scratch.SSAOBlur.IsValid())
        {
            m_SelectedBlurFramebuffer = blackboard.Scratch.SSAOBlur;
            builder.Write(blackboard.Scratch.SSAOBlur, RGWriteUsage::RenderTarget);
            // Draw declarations (#1669): the SSAO blur shader into the SSAO blur target (no draw-buffer list).
            builder.DeclareDraw(blackboard.Scratch.SSAOBlur, m_SSAOBlurShader);
        }

        // Publish the pass-owned raw GL noise texture so it resolves through
        // RenderGraph::GetRegisteredResources() — without this both
        // olo_render_list_targets and olo_render_capture_target are blind to it
        // (issue #607). Import-only: the pass samples it directly by raw id, so
        // there is deliberately no Read/Write declaration to change the graph's
        // ordering or culling.
        //
        // Reached only past the early-out above, so the import appears exactly on
        // the frames the pass runs. That gate (SSAOEnabled + ActiveAOTechnique)
        // is already hashed into the pipeline fingerprint (RenderPipeline.cpp
        // HashBool(SSAOEnabled) / HashU32(ActiveAOTechnique)), so the
        // topology-keyed caches invalidate correctly when it flips
        // (docs/agent-rules/render-pipeline-caches.md).
        if (m_NoiseTexture.IsValid())
        {
            RGResourceDesc noiseDesc =
                RGResourceDesc::FromHandleKind(RGResourceHandle::Kind::Texture2D, kNoiseTargetName);
            noiseDesc.Format = RGResourceFormat::RG16Float;
            noiseDesc.Width = 4;
            noiseDesc.Height = 4;
            noiseDesc.FixedExtent = true;
            [[maybe_unused]] const RGTextureHandle noiseHandle =
                builder.ImportTextureHandle(kNoiseTargetName, m_NoiseTexture, noiseDesc);
        }
    }

    SSAORenderPass::~SSAORenderPass()
    {
        if (m_NoiseTexture.IsValid())
        {
            // Retire the heap descriptors naming this texture BEFORE deleting it.
            // ResourceRegistry deliberately keeps a handle alive across an
            // in-place reload, so a view's own generation cannot detect that its
            // descriptor now names a deleted object — OffsetOf would go on
            // answering a valid offset, and the persistent view cache would keep
            // serving the stale entry on a hit (issue #691).
            RHI::DescriptorHeap::Get().InvalidateResource(m_NoiseTexture);
            RenderCommand::DeleteTexture(m_NoiseTexture);
        }
    }

    void SSAORenderPass::Init(const FramebufferSpecification& spec)
    {
        OLO_PROFILE_FUNCTION();

        m_FramebufferSpec = spec;

        m_HalfWidth = std::max(1u, spec.Width / 2);
        m_HalfHeight = std::max(1u, spec.Height / 2);

        // Load SSAO shaders
        m_SSAOShader = Shader::Create("assets/shaders/SSAO.glsl");
        m_SSAOBlurShader = Shader::Create("assets/shaders/SSAO_Blur.glsl");

        // Create 4x4 noise texture for random rotation
        CreateNoiseTexture();

        OLO_CORE_INFO("SSAORenderPass: Initialized with half-res {}x{}", m_HalfWidth, m_HalfHeight);
    }

    void SSAORenderPass::CreateNoiseTexture()
    {
        OLO_PROFILE_FUNCTION();

        // Generate 4x4 random rotation vectors in tangent space (xy rotation, z=0)
        std::mt19937 gen(42); // Fixed seed for deterministic noise
        std::uniform_real_distribution<f32> dist(-1.0f, 1.0f);

        std::array<glm::vec2, 16> noise;
        for (auto& n : noise)
        {
            glm::vec2 v(dist(gen), dist(gen));
            f32 len = glm::length(v);
            n = (len > 1e-6f) ? v / len : glm::vec2(1.0f, 0.0f);
        }

        m_NoiseTexture = RenderCommand::CreateTexture2DHandle(4, 4, RHI::Format::RG16Float);
        RenderCommand::UploadTextureSubImage2D(m_NoiseTexture, 4, 4, RHI::Format::RG32Float, noise.data());
        RenderCommand::SetTextureFilter(m_NoiseTexture, RHI::Filter::Nearest, RHI::Filter::Nearest);
        RenderCommand::SetTextureWrap(m_NoiseTexture, RHI::AddressMode::Repeat);
    }

    void SSAORenderPass::Execute(RGCommandContext& context)
    {
        auto prepared = PrepareParallelRecording(context);
        if (prepared.Record)
            prepared.Record(context);
        if (prepared.Publish)
            prepared.Publish();
    }

    RGPreparedPass SSAORenderPass::PrepareParallelRecording(RGCommandContext& context)
    {
        OLO_PROFILE_FUNCTION();

        m_Target = nullptr;

        if (!m_Settings.SSAOEnabled || m_Settings.ActiveAOTechnique != AOTechnique::SSAO || !IsReadyForExecution())
        {
            return {};
        }

        // Self-resolving SceneDepth and SceneNormals: look
        // up directly from the render graph blackboard so no per-frame
        // side-channel setter calls are needed from EndScene().
        // Identities (issue #691). These resolve now that the
        // transient planner records a handle alongside the native id — before
        // that, ResolveTextureHandle answered null for every pooled texture and
        // this pass had to stay on driver names.
        RHI::ResourceHandle depthTexture{};
        RHI::ResourceHandle normalsTexture{};
        RHI::ResourceHandle aoOutputTexture{};
        if (m_SelectedSceneDepthTexture.IsValid())
            depthTexture = context.ResolveTextureHandle(m_SelectedSceneDepthTexture);
        if (m_SelectedSceneNormalsTexture.IsValid())
            normalsTexture = context.ResolveTextureHandle(m_SelectedSceneNormalsTexture);
        if (m_SelectedAOOutputTexture.IsValid())
            aoOutputTexture = context.ResolveTextureHandle(m_SelectedAOOutputTexture);
        if (!depthTexture.IsValid() || !normalsTexture.IsValid() || !aoOutputTexture.IsValid())
        {
            // AOApplyPass samples AOBuffer whether or not we produced anything,
            // so a skipped frame must leave the "no occlusion" identity behind
            // rather than whatever the transient pool handed us — see
            // AOTargetIdentity.h and issue #771. (The clear-to-white further
            // down only covers this pass's own SSAORaw/SSAOBlur scratch, and it
            // sits AFTER these returns, so it never protected AOBuffer.)
            RGPreparedPass skipped;
            skipped.Resources.Add({ aoOutputTexture, true });
            skipped.Record = [aoOutputTexture](RGCommandContext&)
            { PublishAOTargetAsFullyVisible(aoOutputTexture); };
            return skipped;
        }

        // Follow-up: resolve the raw SSAO scratch framebuffer from
        // the transient pool via the blackboard. This pass now requires the
        // graph-owned scratch target; the owned fallback framebuffer has been
        // retired.
        Ref<Framebuffer> rawFB;
        if (const auto outputHandle = GetPrimaryOutputFramebufferHandle(); outputHandle.IsValid())
            rawFB = context.ResolveFramebuffer(outputHandle);
        Ref<Framebuffer> blurFB;
        if (m_SelectedBlurFramebuffer.IsValid())
            blurFB = context.ResolveFramebuffer(m_SelectedBlurFramebuffer);
        if (!rawFB || !blurFB)
        {
            RGPreparedPass skipped;
            skipped.Resources.Add({ aoOutputTexture, true });
            skipped.Record = [aoOutputTexture](RGCommandContext&)
            { PublishAOTargetAsFullyVisible(aoOutputTexture); };
            return skipped;
        }

        m_Target = blurFB;

        // (Dropped the per-frame "inputs depthTex=N" trace: the AO output is
        // double-buffered so the texture ID flips every frame and the dedup
        // never held — fired ~60 times per second. Same broken pattern as the
        // GTAORenderPass / AOApplyRenderPass logs that were removed earlier.)

        SSAOUBOData parameters = m_GPUData ? *m_GPUData : SSAOUBOData{};
        if (!m_RecordingSSAOUBO)
            m_RecordingSSAOUBO = UniformBuffer::Create(SSAOUBOData::GetSize(), ShaderBindingLayout::UBO_SSAO);
        parameters.Radius = m_Settings.SSAORadius;
        parameters.Bias = m_Settings.SSAOBias;
        parameters.Intensity = m_Settings.SSAOIntensity;
        parameters.Samples = m_Settings.SSAOSamples;
        parameters.ScreenWidth = static_cast<i32>(m_HalfWidth);
        parameters.ScreenHeight = static_cast<i32>(m_HalfHeight);
        parameters.View = m_SceneNormalsAreViewSpace ? glm::mat4(1.0f) : m_ViewMatrix;
        m_RecordingSSAOUBO->SetData(&parameters, SSAOUBOData::GetSize());
        m_RecordingSSAOUBO->PrepareForParallelRead();
        auto triangle = MeshPrimitives::GetFullscreenTriangle();
        RGPreparedPass prepared;
        prepared.Resources = { { depthTexture, false }, { normalsTexture, false }, { m_NoiseTexture, false }, { m_RecordingSSAOUBO->GetRHIHandle(), false }, { aoOutputTexture, true }, { rawFB->GetColorAttachmentHandle(0), true }, { blurFB->GetColorAttachmentHandle(0), true } };
        if (m_SSAOUBO)
            prepared.Resources.Add({ m_SSAOUBO->GetRHIHandle(), true });
        prepared.Record = [this, rawFB, blurFB, depthTexture, normalsTexture, aoOutputTexture, triangle](RGCommandContext& context) mutable
        {
            m_RecordingSSAOUBO->Bind();
            // --- Pass 1: Generate raw SSAO ---
            rawFB->Bind();
            context.SetViewport(0, 0, m_HalfWidth, m_HalfHeight);
            // This pass opens its own colour mask (a-pass-opens-its-own-colour-
            // mask.md). It used to inherit it: a predecessor that left colour
            // writes masked off made both the clear and the draw below write
            // nothing, and the frame was shaded with whatever the AO buffer
            // held before. FramePredecessorPoison found it (issue #1330).
            RenderCommand::SetColorMask(true, true, true, true);
            context.SetClearColor({ 1.0f, 1.0f, 1.0f, 1.0f }); // White = no occlusion
            context.Clear();
            context.SetDepthTest(false);
            context.SetBlendState(false);

            m_SSAOShader->Bind();

            // Heap-bindless where available, slot-based otherwise — one call, and the
            // slot constant keeps its meaning either way (issue #691). The
            // LIFETIME argument is the only judgement each site needs, and it is not
            // cosmetic: a FrameTransient view is retired at the frame boundary so a
            // held offset reports stale, while a Persistent one is memoised and its
            // offset is stable for the object's life.
            //
            // Depth and normals are graph-owned attachments that can be reallocated
            // or aliased between frames, so they are transient. The noise texture is
            // created once in Init and lives as long as the pass.
            context.BindTextureOrHeapOffset(ShaderBindingLayout::TEX_POSTPROCESS_DEPTH, depthTexture,
                                            RHI::HeapSlotLifetime::FrameTransient);
            context.BindTextureOrHeapOffset(ShaderBindingLayout::TEX_SCENE_NORMALS, normalsTexture,
                                            RHI::HeapSlotLifetime::FrameTransient);

            // Nearest+Repeat — the combination the original two-bool sampler could
            // not express, and the reason RHI::Filter / RHI::AddressMode exist. Under
            // the heap this sampler state rides in the descriptor rather than on the
            // texture object, which is what a split sampler heap will need.
            RHI::SamplerDesc noiseSampler;
            noiseSampler.Source = RHI::SamplerSource::Explicit;
            noiseSampler.MinFilter = RHI::Filter::Nearest;
            noiseSampler.MagFilter = RHI::Filter::Nearest;
            noiseSampler.LinearMipFilter = false;
            noiseSampler.AddressU = RHI::AddressMode::Repeat;
            noiseSampler.AddressV = RHI::AddressMode::Repeat;
            context.BindTextureOrHeapOffset(ShaderBindingLayout::TEX_SSAO_NOISE, m_NoiseTexture,
                                            RHI::HeapSlotLifetime::Persistent, noiseSampler);

            context.FlushHeapOffsets();

            triangle->Bind();
            context.DrawIndexed(triangle);
            rawFB->Unbind();

            // --- Pass 2: Bilateral blur ---
            blurFB->Bind();
            context.SetViewport(0, 0, m_HalfWidth, m_HalfHeight);
            RenderCommand::SetColorMask(true, true, true, true);
            context.SetClearColor({ 1.0f, 1.0f, 1.0f, 1.0f });
            context.Clear();
            context.SetDepthTest(false);
            context.SetBlendState(false);

            m_SSAOBlurShader->Bind();

            // Bind raw SSAO result at slot 0 (texture from the transient or fallback FB).
            // The attachment's identity, not its GL name — attachments started
            // minting handles in slice 3, so this consumer can take one.
            // FrameTransient: it is a graph-pooled attachment either way
            // (issue #691).
            context.BindTextureOrHeapOffset(0, rawFB->GetColorAttachmentHandle(0),
                                            RHI::HeapSlotLifetime::FrameTransient);

            // Bind scene depth at TEX_POSTPROCESS_DEPTH (slot 19) for bilateral edge detection
            context.BindTextureOrHeapOffset(ShaderBindingLayout::TEX_POSTPROCESS_DEPTH, depthTexture,
                                            RHI::HeapSlotLifetime::FrameTransient);

            // A flush per DRAW, not per pass: this is the pass's second draw and it
            // rebinds slot 0 to a different texture than pass 1 did, so the offsets
            // staged above are unpublished until here.
            context.FlushHeapOffsets();

            triangle->Bind();
            context.DrawIndexed(triangle);
            blurFB->Unbind();

            // Both operands are identities now, so the self-copy guard compares
            // OBJECTS rather than driver names — a recycled name can no longer make
            // two distinct textures look like the same one and skip a real copy.
            if (const RHI::ResourceHandle blurredAO = blurFB->GetColorAttachmentHandle(0);
                blurredAO.IsValid() && blurredAO != aoOutputTexture)
            {
                RenderCommand::CopyImageSubData(blurredAO, RendererAPI::TextureTargetType::Texture2D,
                                                aoOutputTexture, RendererAPI::TextureTargetType::Texture2D,
                                                m_HalfWidth, m_HalfHeight);
            }

            // Restore full-res viewport (will be set by next pass anyway, but be clean)
            context.SetViewport(0, 0, m_FramebufferSpec.Width, m_FramebufferSpec.Height);
        };
        prepared.Publish = [this, parameters]
        {
            RGOutOfBand::Note(RGOutOfBandBoundaries::SSAOParameters, RGOutOfBandAccess::Write);
            if (m_GPUData)
                *m_GPUData = parameters;
            if (m_SSAOUBO)
            {
                m_SSAOUBO->SetData(&parameters, SSAOUBOData::GetSize());
                m_SSAOUBO->Bind();
            }
        };
        return prepared;
    }

    void SSAORenderPass::SetupFramebuffer(u32 width, u32 height)
    {
        OLO_PROFILE_FUNCTION();

        if (width == 0 || height == 0)
        {
            return;
        }

        m_FramebufferSpec.Width = width;
        m_FramebufferSpec.Height = height;
        m_HalfWidth = std::max(1u, width / 2);
        m_HalfHeight = std::max(1u, height / 2);
        m_Target = nullptr;
    }

    void SSAORenderPass::ResizeFramebuffer(u32 width, u32 height)
    {
        OLO_PROFILE_FUNCTION();

        if (width == 0 || height == 0)
        {
            return;
        }

        m_FramebufferSpec.Width = width;
        m_FramebufferSpec.Height = height;
        m_HalfWidth = std::max(1u, width / 2);
        m_HalfHeight = std::max(1u, height / 2);
        m_Target = nullptr;
    }

    void SSAORenderPass::OnReset()
    {
        m_SelectedSceneDepthTexture = {};
        m_SelectedSceneNormalsTexture = {};
        m_SelectedAOOutputTexture = {};
        m_SelectedBlurFramebuffer = {};
        m_Target = nullptr;
    }
} // namespace OloEngine
