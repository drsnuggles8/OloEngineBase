#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/RenderGraphNode.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Renderer/ResourceHandle.h"
#include "OloEngine/Renderer/Shader.h"
#include "OloEngine/Renderer/UniformBuffer.h"

namespace OloEngine
{
    // @brief Standalone temporal anti-aliasing post-process pass.
    //
    // Standalone TAA stage in the dynamic chain:
    //   AOApply/Bloom/DOF/MotionBlur/Precipitation → TAA → Fog → ...
    //
    // Uses:
    //   * Renderer-owned persistent RGBA16F history texture imported next
    //     frame as `TAAHistory`
    //   * TAA parameters UBO at binding 32
    //
    // Writes the current-frame `TAAColor` output through the setup-selected
    // graph-owned framebuffer target: two attachments, the shown frame and the
    // unsharpened resolve the history keeps (kHistoryAttachment).
    //
    // Inputs (selected during `Setup()`):
    //   * Post-process colour input framebuffer
    //   * Scene depth texture (required)
    //   * Velocity texture (optional, 0 = camera-only reprojection path)
    //   * MotionBlur UBO at binding 8 is uploaded globally by Renderer3D
    //
    // Passthrough semantics: when disabled the pass no-ops and GetTarget()
    // returns the input framebuffer so downstream stages naturally fall back
    // to PostProcessColor.
    class TAARenderPass : public RenderGraphNode
    {
      public:
        // The format of both attachments of the TAA colour target. One list:
        // RenderPipeline declares the target with it, and the pass declares
        // its draw from it before the target exists (#1901).
        static constexpr RGResourceFormat kTargetFormat = RGResourceFormat::RGBA16Float;

        // The output framebuffer's attachments: 0 the frame the chain shows
        // (the resolve, sharpened), 1 the resolve before the sharpen, which
        // becomes next frame's `TAAHistory` (#1533).
        static constexpr u32 kHistoryAttachment = 1;

        TAARenderPass();
        ~TAARenderPass() override = default;

        void Setup(RGBuilder& builder, FrameBlackboard& blackboard) override;
        void Init(const FramebufferSpecification& spec) override;
        void Execute(RGCommandContext& context) override;
        void SetupFramebuffer(u32 width, u32 height) override;
        void ResizeFramebuffer(u32 width, u32 height) override;
        void OnReset() override;

        void SetEnabled(bool enabled) noexcept
        {
            m_Enabled = enabled;
        }
        [[nodiscard]] bool IsEnabled() const noexcept override
        {
            return m_Enabled;
        }

        [[nodiscard]] bool IsReadyForExecution() const noexcept override
        {
            return m_TAAShader && m_TAAShader->IsReady() && m_TAAUBO;
        }

        void SetSettings(const PostProcessSettings& settings)
        {
            m_Settings = settings;
        }

        // The velocity the resolve samples, as its last Setup selected it: the
        // blackboard's SceneVelocity, or its upscaled view (#1552). What a
        // test pins instead of the declared accesses, which name every view of
        // a framebuffer the pass reads any of.
        [[nodiscard]] RGTextureHandle GetSelectedVelocityTexture() const
        {
            return m_SelectedVelocityTexture;
        }

      private:
        void CreateFramebuffers(u32 width, u32 height);

      private:
        bool m_Enabled = false;
        PostProcessSettings m_Settings;

        Ref<Shader> m_TAAShader;
        Ref<UniformBuffer> m_TAAUBO;
        RGTextureHandle m_SelectedSceneDepthTexture{};
        RGTextureHandle m_SelectedVelocityTexture{};
        RGTextureHandle m_SelectedHistoryTexture{};
        // Last frame's G-Buffer RT3 (#1256) — coverage and material profile.
        RGTextureHandle m_SelectedSurfaceHistoryTexture{};
    };
} // namespace OloEngine
