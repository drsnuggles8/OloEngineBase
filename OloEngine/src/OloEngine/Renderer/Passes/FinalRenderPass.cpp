#include "OloEnginePCH.h"
#include "OloEngine/Renderer/Passes/FinalRenderPass.h"
#include "OloEngine/Renderer/RGCommandContext.h"
#include "OloEngine/Renderer/RendererAPI.h"
#include "OloEngine/Renderer/Renderer.h"
#include "OloEngine/Renderer/Shader.h"
#include "OloEngine/Renderer/ShaderLibrary.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/RenderPipelineBuilderInternal.h"
#include "OloEngine/Renderer/ResourceHandle.h"

namespace OloEngine
{
    FinalRenderPass::FinalRenderPass()
    {
        SetName("FinalRenderPass");
        OLO_CORE_INFO("Creating FinalRenderPass.");
    }

    void FinalRenderPass::Setup(RGBuilder& builder, FrameBlackboard& blackboard)
    {
        RenderGraphNode::Setup(builder, blackboard);

        [[maybe_unused]] const auto input = RenderPipelineBuilderInternal::ReadFirstValidVersionedInputForPass(
            builder,
            this,
            {
                // Colour-vision adaptation (issue #458) runs after UIComposite, so it
                // outranks it here. Without this entry the stage is silently dropped —
                // the frame still presents, just unadapted (glsl-shaders.md §9).
                RenderPipelineBuilderInternal::MakeCandidateBaseNames(ResourceNames::ColorBlindColor, ResourceNames::ColorBlindColorTexture),
                RenderPipelineBuilderInternal::MakeCandidateBaseNames(ResourceNames::UIComposite, ResourceNames::UICompositeTexture),
                // Overdraw heatmap debug view (#519) — if UIComposite is disabled it
                // still reaches the backbuffer directly.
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

        if (blackboard.Post.Backbuffer.IsValid())
        {
            builder.Write(blackboard.Post.Backbuffer, RGWriteUsage::RenderTarget);
            // Draw declarations (#1669): FullscreenBlit into the backbuffer.
            builder.DeclareDraw(DrawTargetSignature::ForBackbuffer(), m_BlitShader);
        }
    }

    void FinalRenderPass::Init(const FramebufferSpecification& spec)
    {
        OLO_PROFILE_FUNCTION();

        m_FramebufferSpec = spec;

        // Load or create the blit shader
        m_BlitShader = Shader::Create("assets/shaders/FullscreenBlit.glsl");

        // Phase E/F: Mark this pass as side-effecting (Present) so it's never culled.
        // The final pass writes to the swap-chain and must always execute.
        SetSideEffects(RenderGraphNode::SideEffect::Present);

        OLO_CORE_INFO("FinalRenderPass: Initialized with viewport dimensions {}x{}",
                      m_FramebufferSpec.Width, m_FramebufferSpec.Height);
    }

    void FinalRenderPass::Execute(RGCommandContext& context)
    {
        OLO_PROFILE_FUNCTION();

        // Sample-only consumer: input framebuffer is intentionally not
        // resolved here — see ReadFirstValidVersionedInputForPass docs.
        RHI::ResourceHandle inputColorTextureID{};
        if (const auto inputTextureHandle = GetPrimaryInputTextureHandle(); inputTextureHandle.IsValid())
            inputColorTextureID = context.ResolveTextureHandle(inputTextureHandle);
        context.ResetGraphicsStateToDefault();
        context.BindDefaultFramebuffer();
        context.SetViewport(0, 0, m_FramebufferSpec.Width, m_FramebufferSpec.Height);
        context.SetClearColor({ 0.0f, 0.0f, 0.0f, 1.0f });
        context.Clear();

        if (!inputColorTextureID.IsValid() || !m_BlitShader)
        {
            if (static u32 s_MissingFinalInputWarnings = 0; s_MissingFinalInputWarnings++ < 10)
            {
                OLO_CORE_WARN("FinalRenderPass: missing input texture ({}) or blit shader ({})",
                              inputColorTextureID.IsValid(), m_BlitShader != nullptr);
            }
            return;
        }

        m_BlitShader->Bind();

        // Bind the setup-selected input texture view.
        if (!inputColorTextureID.IsValid())
        {
            static u32 s_InvalidFinalInputWarnings = 0;
            if (s_InvalidFinalInputWarnings++ < 10)
            {
                OLO_CORE_WARN("FinalRenderPass: setup-selected input texture view resolved to id=0");
            }
        }
        // FrameTransient: the scene colour is graph-owned.
        context.BindTextureOrHeapOffset(0, inputColorTextureID, RHI::HeapSlotLifetime::FrameTransient);
        m_BlitShader->SetInt("u_Texture", 0);

        const auto va = MeshPrimitives::GetFullscreenTriangle();
        va->Bind();
        context.FlushHeapOffsets();
        context.DrawIndexed(va);
    }

    void FinalRenderPass::SetupFramebuffer(u32 width, u32 height)
    {
        OLO_PROFILE_FUNCTION();

        m_FramebufferSpec.Width = width;
        m_FramebufferSpec.Height = height;

        OLO_CORE_INFO("FinalRenderPass setup with dimensions: {}x{}", width, height);
    }

    void FinalRenderPass::ResizeFramebuffer(u32 width, u32 height)
    {
        OLO_PROFILE_FUNCTION();

        if (width == 0 || height == 0)
        {
            OLO_CORE_WARN("FinalRenderPass::ResizeFramebuffer: Invalid dimensions: {}x{}", width, height);
            return;
        }

        // Update stored dimensions
        m_FramebufferSpec.Width = width;
        m_FramebufferSpec.Height = height;

        OLO_CORE_INFO("FinalRenderPass: Resized viewport to {}x{}", width, height);
    }

    void FinalRenderPass::OnReset()
    {
        OLO_PROFILE_FUNCTION();

        // Intentional no-op — nothing this pass owns can go stale across a reset (#595):
        //
        //  * m_BlitShader is a plain Ref<Shader> GPU asset, not a render-graph
        //    handle. RenderGraph::ResetTopology() only invalidates RG resource
        //    slots / framebuffer handles; it never touches shaders. The only path
        //    that would drop the shader is the heavier RenderPipeline::Setup(),
        //    which destroys every pass object and reconstructs it — so Init()
        //    re-creates m_BlitShader from scratch. A persisting FinalRenderPass
        //    therefore always holds its live shader.
        //
        //  * The fullscreen triangle is NOT owned here: MeshPrimitives::
        //    GetFullscreenTriangle() is a self-healing lazy static VAO, re-fetched
        //    every Execute() and only released at renderer Shutdown(). It survives
        //    every topology reset and re-creates itself on demand regardless.
        //
        //  * The input texture is resolved fresh from the current graph every
        //    Execute(), so no cross-frame handle is cached to invalidate.
        //
        // (OnReset() is in fact never invoked anywhere in the engine — it is a
        // vestigial RenderGraphNode hook from when passes were persistent-and-reset
        // rather than destroyed-and-recreated. Kept as a documented no-op so the
        // contract is explicit rather than a silent gap.)
    }
} // namespace OloEngine
