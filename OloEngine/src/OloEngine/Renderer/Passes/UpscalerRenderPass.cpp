#include "OloEnginePCH.h"
#include "OloEngine/Renderer/Passes/UpscalerRenderPass.h"

#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/RGCommandContext.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/RenderPipelineBuilderInternal.h"
#include "OloEngine/Renderer/ResourceHandle.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"

#include <algorithm>
#include <span>

namespace OloEngine
{
    UpscalerRenderPass::UpscalerRenderPass()
    {
        SetName("UpscalerPass");
    }

    void UpscalerRenderPass::Setup(RGBuilder& builder, FrameBlackboard& blackboard)
    {
        RenderGraphNode::Setup(builder, blackboard);

        // Runs post-tonemap: prefer the freshest LDR colour. The candidate list
        // mirrors VignettePass (the stage that used to follow ToneMap directly),
        // so when CAS is disabled the chain naturally falls back to ToneMapColor.
        [[maybe_unused]] const auto input = RenderPipelineBuilderInternal::ReadFirstValidVersionedInputForPass(
            builder,
            this,
            {
                RenderPipelineBuilderInternal::MakeCandidateBaseNames(ResourceNames::ToneMapColor, ResourceNames::ToneMapColorTexture),
                RenderPipelineBuilderInternal::MakeCandidateBaseNames(ResourceNames::ColorGradingColor, ResourceNames::ColorGradingColorTexture),
                RenderPipelineBuilderInternal::MakeCandidateBaseNames(ResourceNames::ChromAbColor, ResourceNames::ChromAbColorTexture),
                RenderPipelineBuilderInternal::MakeCandidateBaseNames(ResourceNames::FogColor, ResourceNames::FogColorTexture),
                RenderPipelineBuilderInternal::MakeCandidateBaseNames(ResourceNames::PrecipitationColor, ResourceNames::PrecipitationColorTexture),
                RenderPipelineBuilderInternal::MakeCandidateBaseNames(ResourceNames::TAAColor, ResourceNames::TAAColorTexture),
                RenderPipelineBuilderInternal::MakeCandidateBaseNames(ResourceNames::MotionBlurColor, ResourceNames::MotionBlurColorTexture),
                RenderPipelineBuilderInternal::MakeCandidateBaseNames(ResourceNames::DOFColor, ResourceNames::DOFColorTexture),
                RenderPipelineBuilderInternal::MakeCandidateBaseNames(ResourceNames::BloomColor, ResourceNames::BloomColorTexture),
                RenderPipelineBuilderInternal::MakeCandidateBaseNames(ResourceNames::PostProcessColor, ResourceNames::PostProcessColorTexture),
            });

        if (!m_Enabled)
            return;

        if (blackboard.Post.UpscalerColor.IsValid())
        {
            constexpr std::string_view upscalerVersionTag = "UpscalerPass";
            const auto outputHandle = builder.WriteNewVersion(blackboard.Post.UpscalerColor, RGWriteUsage::RenderTarget, upscalerVersionTag);
            if (!outputHandle.IsValid())
                return;

            SetPrimaryOutputFramebufferHandle(outputHandle);
            // Draw declarations (#1669): CAS and RCAS (chosen at Execute time) into the upscaler colour target (draw buffers 0u).
            if (const auto targets = builder.DrawTargetsOf(outputHandle))
            {
                builder.DeclareDraw(targets->WithDrawBuffers({ 0u }), m_CASShader);
                builder.DeclareDraw(targets->WithDrawBuffers({ 0u }), m_RCASShader);
            }
            SetPrimaryOutputTextureHandle(
                builder.CreateFramebufferAttachmentView(std::string(ResourceNames::UpscalerColorTexture) + "@" +
                                                            std::string(upscalerVersionTag),
                                                        outputHandle,
                                                        0u));
        }
    }

    void UpscalerRenderPass::Init(const FramebufferSpecification& spec)
    {
        OLO_PROFILE_FUNCTION();

        m_FramebufferSpec = spec;

        CreateFramebuffer(spec.Width, spec.Height);

        m_CASShader = Shader::Create("assets/shaders/PostProcess_CAS.glsl");
        m_RCASShader = Shader::Create("assets/shaders/PostProcess_RCAS.glsl");
        m_CASUBO = UniformBuffer::Create(CASUBOData::GetSize(), ShaderBindingLayout::UBO_UPSCALER);

        OLO_CORE_INFO("UpscalerRenderPass: Initialized with viewport {}x{}", spec.Width, spec.Height);
    }

    void UpscalerRenderPass::CreateFramebuffer(u32 width, u32 height)
    {
        // The output framebuffer (UpscalerColor) is graph-owned: it is declared
        // in PopulateBlackboard and resolved per-frame in Execute via
        // GetPrimaryOutputFramebufferHandle. This pass never allocates one, so
        // m_Target stays null here and is only set in Execute. The dimension
        // guard just logs an obviously-bad spec (mirrors MotionBlur/TAA).
        if (width == 0 || height == 0)
        {
            OLO_CORE_WARN("UpscalerRenderPass::CreateFramebuffer: Invalid dimensions {}x{}", width, height);
            m_Target = nullptr;
            return;
        }

        m_Target = nullptr;
    }

    void UpscalerRenderPass::Execute(RGCommandContext& context)
    {
        OLO_PROFILE_FUNCTION();

        // Sample-only consumer: input framebuffer is intentionally not
        // resolved here — see ReadFirstValidVersionedInputForPass docs.
        RHI::ResourceHandle inputColorTextureID{};
        if (const auto inputTextureHandle = GetPrimaryInputTextureHandle(); inputTextureHandle.IsValid())
            inputColorTextureID = context.ResolveTextureHandle(inputTextureHandle);

        Ref<Framebuffer> outputFramebuffer;
        if (const auto outputHandle = GetPrimaryOutputFramebufferHandle(); outputHandle.IsValid())
        {
            if (auto resolvedOutput = context.ResolveFramebuffer(outputHandle))
                outputFramebuffer = resolvedOutput;
        }

        if (!m_Enabled)
        {
            m_Target = nullptr;
            return;
        }

        if (!inputColorTextureID.IsValid() || !outputFramebuffer || !m_CASShader || !m_CASUBO)
        {
            m_Target = nullptr;
            return;
        }

        m_Target = outputFramebuffer;

        outputFramebuffer->Bind();

        const auto& outSpec = outputFramebuffer->GetSpecification();
        context.SetViewport(0, 0, outSpec.Width, outSpec.Height);
        context.SetDepthTest(false);
        context.SetDepthMask(false);
        context.SetBlendState(false);
        context.SetCulling(false);
        RenderCommand::DisableStencilTest();
        RenderCommand::DisableScissorTest();
        RenderCommand::SetPolygonMode(RHI::PolygonMode::Fill);
        RenderCommand::SetColorMask(true, true, true, true);

        constexpr u32 colorAttachment = 0;
        context.SetDrawBuffers(std::span<const u32>(&colorAttachment, 1));

        context.SetClearColor({ 0.0f, 0.0f, 0.0f, 1.0f });
        context.Clear();

        // FSR1 pairs EASU with RCAS: when spatial upscaling is active, sharpen
        // with the RCAS kernel (and its RCASSharpness); otherwise use the native
        // CAS kernel (CASSharpness). Both share the binding-44 UBO. Fall back to
        // CAS if RCAS failed to load.
        const bool useRcas = m_Settings.Upscale != UpscaleMode::Off && m_RCASShader && m_RCASShader->IsReady();
        const Ref<Shader>& activeShader = useRcas ? m_RCASShader : m_CASShader;
        const f32 sharpness = useRcas ? m_Settings.RCASSharpness : m_Settings.CASSharpness;

        activeShader->Bind();

        // FrameTransient: graph-resolved input. The `SetInt("u_Texture", 0)`
        // companion is gone — redundant against the shader's own
        // `layout(binding = 0)`, and a "uniform not found" warning every frame
        // under the bindless variant where the name is a #define
        // (issue #691).
        context.BindTextureOrHeapOffset(0, inputColorTextureID, RHI::HeapSlotLifetime::FrameTransient);

        CASUBOData casData;
        casData.Params = glm::vec4(
            std::clamp(sharpness, 0.0f, 1.0f),
            outSpec.Width > 0u ? 1.0f / static_cast<f32>(outSpec.Width) : 0.0f,
            outSpec.Height > 0u ? 1.0f / static_cast<f32>(outSpec.Height) : 0.0f,
            0.0f);
        m_CASUBO->SetData(&casData, CASUBOData::GetSize());
        m_CASUBO->Bind();

        const auto va = MeshPrimitives::GetFullscreenTriangle();
        va->Bind();
        context.FlushHeapOffsets();
        context.DrawIndexed(va);

        context.SetDepthMask(true);
        outputFramebuffer->Unbind();
    }

    void UpscalerRenderPass::SetupFramebuffer(u32 width, u32 height)
    {
        m_FramebufferSpec.Width = width;
        m_FramebufferSpec.Height = height;
        CreateFramebuffer(width, height);
    }

    void UpscalerRenderPass::ResizeFramebuffer(u32 width, u32 height)
    {
        if (width == 0 || height == 0)
            return;
        m_FramebufferSpec.Width = width;
        m_FramebufferSpec.Height = height;
        CreateFramebuffer(width, height);
    }

    void UpscalerRenderPass::OnReset()
    {
        m_Target = nullptr;
    }
} // namespace OloEngine
