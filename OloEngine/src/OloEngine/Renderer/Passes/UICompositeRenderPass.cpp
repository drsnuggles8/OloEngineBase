#include "OloEnginePCH.h"
#include "OloEngine/Renderer/Passes/UICompositeRenderPass.h"
#include "OloEngine/Renderer/RGBuilder.h"
#include "OloEngine/Renderer/RGCommandContext.h"
#include "OloEngine/Renderer/RendererAPI.h"
#include "OloEngine/Renderer/Renderer.h"
#include "OloEngine/Renderer/Renderer2D.h"
#include "OloEngine/Renderer/Shader.h"
#include "OloEngine/Renderer/ShaderLibrary.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/ResourceHandle.h"
#include "OloEngine/Renderer/RenderPipelineBuilderInternal.h"

#include <array>
#include <span>

namespace OloEngine
{
    UICompositeRenderPass::UICompositeRenderPass()
    {
        SetName("UICompositePass");
        OLO_CORE_INFO("Creating UICompositeRenderPass.");
    }

    void UICompositeRenderPass::Setup(RGBuilder& builder, FrameBlackboard& blackboard)
    {
        RenderGraphNode::Setup(builder, blackboard);

        if (blackboard.Post.UIComposite.IsValid())
        {
            constexpr std::string_view uiCompositeVersionTag = "UICompositePass";
            const auto outputHandle =
                builder.WriteNewVersion(blackboard.Post.UIComposite, RGWriteUsage::RenderTarget, uiCompositeVersionTag);
            if (outputHandle.IsValid())
            {
                SetPrimaryOutputFramebufferHandle(outputHandle);
                // Draw declarations (#1669): FullscreenBlit into the UI composite colour target (draw buffers 0u).
                if (const auto targets = builder.DrawTargetsOf(outputHandle))
                {
                    builder.DeclareDraw(targets->WithDrawBuffers({ 0u }), m_BlitShader);
                    // ...and the 2D / UI batches the per-frame callback flushes
                    // into the same target, under the three-attachment draw
                    // list Execute sets for them.
                    Renderer2D::DeclareDraws(builder, targets->WithDrawBuffers({ 0u, 1u, 2u }));
                }
                SetPrimaryOutputTextureHandle(
                    builder.CreateFramebufferAttachmentView(std::string(ResourceNames::UICompositeTexture) + "@" +
                                                                std::string(uiCompositeVersionTag),
                                                            outputHandle,
                                                            0u));
            }
        }

        (void)blackboard;
        [[maybe_unused]] const auto input = RenderPipelineBuilderInternal::ReadFirstValidVersionedInputForPass(
            builder,
            this,
            {
                // Overdraw heatmap debug view (#519) replaces the composite when active.
                RenderPipelineBuilderInternal::MakeCandidateBaseNames(ResourceNames::OverdrawColor, ResourceNames::OverdrawColorTexture),
                RenderPipelineBuilderInternal::MakeCandidateBaseNames(ResourceNames::SelectionOutlineColor, ResourceNames::SelectionOutlineColorTexture),
                RenderPipelineBuilderInternal::MakeCandidateBaseNames(ResourceNames::FXAAColor, ResourceNames::FXAAColorTexture),
                RenderPipelineBuilderInternal::MakeCandidateBaseNames(ResourceNames::VignetteColor, ResourceNames::VignetteColorTexture),
                RenderPipelineBuilderInternal::MakeCandidateBaseNames(ResourceNames::UpscalerColor, ResourceNames::UpscalerColorTexture),
                RenderPipelineBuilderInternal::MakeCandidateBaseNames(ResourceNames::ToneMapColor, ResourceNames::ToneMapColorTexture),
                RenderPipelineBuilderInternal::MakeCandidateBaseNames(ResourceNames::ColorGradingColor, ResourceNames::ColorGradingColorTexture),
                RenderPipelineBuilderInternal::MakeCandidateBaseNames(ResourceNames::ChromAbColor, ResourceNames::ChromAbColorTexture),
                RenderPipelineBuilderInternal::MakeCandidateBaseNames(ResourceNames::FogColor, ResourceNames::FogColorTexture),
                RenderPipelineBuilderInternal::MakeCandidateBaseNames(ResourceNames::PrecipitationColor, ResourceNames::PrecipitationColorTexture),
                RenderPipelineBuilderInternal::MakeCandidateBaseNames(ResourceNames::CloudsColor, ResourceNames::CloudsColorTexture),
                RenderPipelineBuilderInternal::MakeCandidateBaseNames(ResourceNames::TAAColor, ResourceNames::TAAColorTexture),
                RenderPipelineBuilderInternal::MakeCandidateBaseNames(ResourceNames::MotionBlurColor, ResourceNames::MotionBlurColorTexture),
                RenderPipelineBuilderInternal::MakeCandidateBaseNames(ResourceNames::DOFColor, ResourceNames::DOFColorTexture),
                RenderPipelineBuilderInternal::MakeCandidateBaseNames(ResourceNames::BloomColor, ResourceNames::BloomColorTexture),
                RenderPipelineBuilderInternal::MakeCandidateBaseNames(ResourceNames::PostProcessColor, ResourceNames::PostProcessColorTexture),
                RenderPipelineBuilderInternal::MakeCandidateBaseNames(ResourceNames::SceneColor, ResourceNames::SceneColorTexture),
            });
    }

    void UICompositeRenderPass::Init(const FramebufferSpecification& spec)
    {
        OLO_PROFILE_FUNCTION();

        m_FramebufferSpec = spec;

        m_BlitShader = Shader::Create("assets/shaders/FullscreenBlit.glsl");

        CreateFramebuffer(spec.Width, spec.Height);

        OLO_CORE_INFO("UICompositeRenderPass: Initialized {}x{}", spec.Width, spec.Height);
    }

    void UICompositeRenderPass::CreateFramebuffer(u32 width, u32 height)
    {
        if (width == 0 || height == 0)
        {
            OLO_CORE_WARN("UICompositeRenderPass::CreateFramebuffer: Invalid dimensions {}x{}", width, height);
            m_Target = nullptr;
            return;
        }

        m_Target = nullptr;
    }

    void UICompositeRenderPass::Execute(RGCommandContext& context)
    {
        OLO_PROFILE_FUNCTION();

        // Sample-only consumer: input framebuffer is intentionally not
        // resolved here — see ReadFirstValidVersionedInputForPass docs.
        RHI::ResourceHandle inputColorTextureID{};
        const auto inputHandle = GetPrimaryInputFramebufferHandle();
        if (const auto inputTextureHandle = GetPrimaryInputTextureHandle(); inputTextureHandle.IsValid())
            inputColorTextureID = context.ResolveTextureHandle(inputTextureHandle);
        {
            static RGFramebufferHandle s_PreviousInputHandle{};
            static RHI::ResourceHandle s_PreviousInputColorID{};
            static u32 s_TransitionLogCount = 0;
            if (inputHandle != s_PreviousInputHandle ||
                inputColorTextureID != s_PreviousInputColorID)
            {
                if (s_TransitionLogCount < 16)
                {
                    OLO_CORE_TRACE("UICompositePass: scene inputHandle=(idx={}, gen={}) colorTex=(idx={}, gen={})",
                                   inputHandle.Index,
                                   inputHandle.Generation,
                                   inputColorTextureID.Index,
                                   inputColorTextureID.Generation);
                    ++s_TransitionLogCount;
                }
                s_PreviousInputHandle = inputHandle;
                s_PreviousInputColorID = inputColorTextureID;
            }
        }

        Ref<Framebuffer> outputFramebuffer;
        if (const auto outputHandle = GetPrimaryOutputFramebufferHandle(); outputHandle.IsValid())
        {
            if (auto fb = context.ResolveFramebuffer(outputHandle))
                outputFramebuffer = fb;
        }

        if (!outputFramebuffer)
        {
            m_Target = nullptr;
            return;
        }

        m_Target = outputFramebuffer;

        // Bind our FBO and clear all attachments (handles mixed integer/float types)
        outputFramebuffer->Bind();
        const auto& outputSpec = outputFramebuffer->GetSpecification();
        context.SetViewport(0, 0, outputSpec.Width, outputSpec.Height);
        constexpr u32 colorAttachment = 0;
        context.SetDrawBuffers(std::span<const u32>(&colorAttachment, 1));
        context.SetDepthTest(false);
        context.SetDepthMask(false);
        context.SetBlendState(false);
        context.SetCulling(false);
        RenderCommand::DisableStencilTest();
        RenderCommand::DisableScissorTest();
        RenderCommand::SetPolygonMode(RHI::PolygonMode::Fill);
        RenderCommand::SetColorMask(true, true, true, true);
        outputFramebuffer->ClearAllAttachments({ 0.0f, 0.0f, 0.0f, 1.0f }, -1);

        // Blit the post-processed scene as background
        if (inputColorTextureID.IsValid() && m_BlitShader)
        {
            m_BlitShader->Bind();
            // FrameTransient: the scene colour is graph-owned. Shares
            // FullscreenBlit.glsl with FinalRenderPass, so the two convert together.
            context.BindTextureOrHeapOffset(0, inputColorTextureID, RHI::HeapSlotLifetime::FrameTransient);
            m_BlitShader->SetInt("u_Texture", 0);

            const auto va = MeshPrimitives::GetFullscreenTriangle();
            va->Bind();
            context.FlushHeapOffsets();
            context.DrawIndexed(va);
        }
        else if (m_NoInputWarningCount++ < 5)
        {
            OLO_CORE_WARN("UICompositePass: No input texture ({}) or blit shader ({}) — scene background will be black",
                          inputColorTextureID.IsValid(), m_BlitShader != nullptr);
        }
        else
        {
            // No additional handling required.
        }

        // Render 2D overlays and screen-space UI via the per-frame callback
        if (m_RenderCallback)
        {
            // Renderer2D's fragment stages produce colour, entity-ID, and
            // view-normal outputs. The background blit above only needs RT0,
            // but narrowing the callback draw map to that one attachment makes
            // locations 1 and 2 unavailable to its Vulkan pipelines. Keep all
            // three attachments active while Renderer2D draws, then mask the
            // auxiliary targets so UI remains non-pickable and does not alter
            // the composited normal attachment.
            static constexpr std::array<u32, 3> renderer2DAttachments = { 0u, 1u, 2u };
            context.SetDrawBuffers(renderer2DAttachments);
            RenderCommand::SetColorMaskForAttachment(1u, false, false, false, false);
            RenderCommand::SetColorMaskForAttachment(2u, false, false, false, false);
            context.SetBlendState(true);
            context.SetAlphaBlendStandard();
            context.SetDepthTest(false);
            context.SetDepthMask(false);
            context.SetCulling(false);

            // The blit maps equal-sized textures, including their unused margins.
            // The overlay maps the entire canvas into the active scene rectangle.
            // At a reduced render scale a full-size viewport cuts off the HUD.
            const u32 renderWidth = outputFramebuffer->GetRenderViewportWidth();
            const u32 renderHeight = outputFramebuffer->GetRenderViewportHeight();
            const bool scaled = renderWidth != 0 && renderHeight != 0;
            if (scaled)
                context.SetViewport(0, 0, renderWidth, renderHeight);
            m_RenderCallback();
            if (scaled)
                context.SetViewport(0, 0, outputSpec.Width, outputSpec.Height);

            // Restore GL state so later passes don't inherit altered state
            context.SetBlendState(false);
            context.SetOpaqueReplaceBlend();
            context.SetDepthTest(true);
            context.SetDepthMask(true);
            context.SetCulling(true);
            RenderCommand::SetColorMask(true, true, true, true);
            context.SetDrawBuffers(std::span<const u32>(&colorAttachment, 1));

            // One-shot: clear for next frame
            m_RenderCallback = nullptr;
        }
        else if (m_NoCallbackWarningCount++ < 5)
        {
            OLO_CORE_WARN("UICompositePass: No render callback set — UI will not render this frame");
        }
        else
        {
            // No additional handling required.
        }
    }

    void UICompositeRenderPass::SetupFramebuffer(u32 width, u32 height)
    {
        OLO_PROFILE_FUNCTION();

        m_FramebufferSpec.Width = width;
        m_FramebufferSpec.Height = height;

        CreateFramebuffer(width, height);

        OLO_CORE_INFO("UICompositeRenderPass: Setup {}x{}", width, height);
    }

    void UICompositeRenderPass::ResizeFramebuffer(u32 width, u32 height)
    {
        OLO_PROFILE_FUNCTION();

        if (width == 0 || height == 0)
        {
            OLO_CORE_WARN("UICompositeRenderPass::ResizeFramebuffer: Invalid dimensions {}x{}", width, height);
            return;
        }

        m_FramebufferSpec.Width = width;
        m_FramebufferSpec.Height = height;

        CreateFramebuffer(width, height);

        OLO_CORE_INFO("UICompositeRenderPass: Resized to {}x{}", width, height);
    }

    void UICompositeRenderPass::OnReset()
    {
        OLO_PROFILE_FUNCTION();

        m_Target = nullptr;
    }

    void UICompositeRenderPass::SetRenderCallback(RenderCallback callback)
    {
        m_RenderCallback = std::move(callback);
    }
} // namespace OloEngine
