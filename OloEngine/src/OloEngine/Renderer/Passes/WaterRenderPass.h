#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/UniformBuffer.h"
#include "OloEngine/Renderer/Passes/CommandBufferRenderPass.h"

namespace OloEngine
{
    // @brief Render pass for animated water surfaces.
    //
    // Uses the command bucket system for sorted dispatch of DrawWaterCommands.
    // Renders into the ScenePass framebuffer after foliage, groom strands and
    // decals, and before the screen-space fluid composite.
    // Water is rendered with alpha blending for transparency support.
    //
    // This pass follows the Molecular Matters design — water surfaces are POD
    // commands submitted to a command bucket, sorted by DrawKey, and dispatched
    // through the standard CommandDispatch table.
    class WaterRenderPass : public CommandBufferRenderPass
    {
      public:
        // The surface-depth capture target's attachments (Water_Depth draws
        // into it). One list: the target is built from it and the draw is
        // declared from it, also before the target exists (#1886).
        [[nodiscard]] static FramebufferAttachmentSpecification DepthCaptureAttachments()
        {
            return { FramebufferTextureFormat::ShadowDepth };
        }

        WaterRenderPass();
        ~WaterRenderPass() override = default;

        WaterRenderPass(const WaterRenderPass&) = delete;
        WaterRenderPass& operator=(const WaterRenderPass&) = delete;
        WaterRenderPass(WaterRenderPass&&) = delete;
        WaterRenderPass& operator=(WaterRenderPass&&) = delete;

        void Setup(RGBuilder& builder, FrameBlackboard& blackboard) override;

        // Setup() declares nothing without a submitted draw (#1315), so that is
        // a declaration input.
        void AppendDeclarationInputs(RGDeclarationKey& key) const override
        {
            key.Add(HasSubmittedCommands());
        }
        void Execute(RGCommandContext& context) override;
        void CaptureSurfaceDepth(RGCommandContext& context, Ref<Framebuffer> target, u32 width, u32 height);
        [[nodiscard]] Ref<Framebuffer> GetTarget() const override;
        void ReleaseStaleFramebuffers(const std::function<bool(const Framebuffer*)>& isStale) override
        {
            RenderGraphNode::ReleaseStaleFramebuffers(isStale);
            ReleaseIfStale(m_SceneFramebuffer, isStale);
        }
        void SetupFramebuffer(u32 width, u32 height) override;
        void ResizeFramebuffer(u32 width, u32 height) override;
        void OnReset() override;

        // Binding-43 UBO owned by PlanarReflectionRenderPass (mirror VP + enable
        // / intensity / distortion). Rebound before the water draw so Water.glsl
        // can sample the planar reflection target. Null = no planar reflection.
        void SetPlanarReflectionUBO(const Ref<UniformBuffer>& ubo) noexcept
        {
            m_PlanarReflectionUBO = ubo;
        }

        Ref<Framebuffer> m_SceneFramebuffer;

      private:
        Ref<UniformBuffer> m_PlanarReflectionUBO;

        RGTextureHandle m_SelectedSceneColorTexture{};
        RGTextureHandle m_SelectedSceneDepthTexture{};
        RGTextureHandle m_SelectedSceneNormalsTexture{};
        RGTextureHandle m_SelectedRefractionTexture{};

        // Dedicated depth target capturing the nearest wavy water surface per
        // pixel (depth-only re-render of the water geometry). Published to
        // Renderer3D for the underwater-fog stage. Persists across frames; resized
        // with the viewport. Owned here (not the shared scene FBO) so adding it
        // can't perturb the scene/G-buffer attachment layout.
        Ref<Framebuffer> m_WaterDepthFB;
    };
} // namespace OloEngine
