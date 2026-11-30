#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/Passes/CommandBufferRenderPass.h"
#include "OloEngine/Renderer/ResourceHandle.h"
#include "OloEngine/Renderer/RGCommandContext.h"

namespace OloEngine
{
    // @brief Render pass for terrain foliage (grass, plants, etc.)
    //
    // Uses the command bucket system for sorted dispatch of DrawFoliageLayerCommands.
    // Renders into the ScenePass framebuffer after opaque scene geometry.
    // Each foliage layer on each terrain entity becomes one POD command.
    //
    // This pass follows the Molecular Matters design — foliage layers are POD
    // commands submitted to a command bucket, sorted by DrawKey, and dispatched
    // through the standard CommandDispatch table.
    class FoliageRenderPass : public CommandBufferRenderPass
    {
      public:
        FoliageRenderPass();
        ~FoliageRenderPass() override = default;

        void Setup(RGBuilder& builder, FrameBlackboard& blackboard) override;

        // Setup() declares nothing without a submitted draw (#1315), so that is
        // a declaration input.
        void AppendDeclarationInputs(RGDeclarationKey& key) const override
        {
            key.Add(HasSubmittedCommands());
        }
        void Execute(RGCommandContext& context) override;

        // THE FOLIAGE SHARE OF THE FORWARD PREPASS (issues #1474, #1840), run
        // by FoliagePrepassPass on every Forward / Forward+ frame that draws
        // foliage. The foliage bucket is replayed depth + view normal
        // (the instanced program as its own prepass, the impostor's twin) after the scene and GPU-driven
        // prepasses, so Execute()'s colour draws test LEqual without writing
        // depth and shade each pixel about once. With a forward screen-space
        // AO buffer this frame it also runs before the AO passes and makes the
        // AO depth copy again, so the AO buffer holds the leaves' own
        // occlusion. Without AO it was skipped before #1840, and the colour
        // draws wrote depth from a discarding program: every blade behind the
        // front one was shaded, 3-6x Vulkan's FoliagePass on the GL host,
        // which ran without AO.
        void SetupForwardPrepass(RGBuilder& builder, FrameBlackboard& board);
        void ExecuteForwardPrepass(RGCommandContext& context, const Ref<Framebuffer>& sceneTarget);

        [[nodiscard]] Ref<Framebuffer> GetTarget() const override;
        void ReleaseStaleFramebuffers(const std::function<bool(const Framebuffer*)>& isStale) override
        {
            RenderGraphNode::ReleaseStaleFramebuffers(isStale);
            ReleaseIfStale(m_SceneFramebuffer, isStale);
        }
        void SetupFramebuffer(u32 width, u32 height) override;
        void ResizeFramebuffer(u32 width, u32 height) override;
        void OnReset() override;

      private:
        // Copies a scene-target attachment into its graph export (the
        // self-copy and zero-size guards SceneRenderPass's exports have).
        void CopyToExport(RGCommandContext& context, RGTextureHandle handle, RHI::ResourceHandle source) const;

        Ref<Framebuffer> m_SceneFramebuffer;
        // Whether the colour draws read the forward AO buffer (issue #1474).
        bool m_ReadsForwardAO = false;
        // The prepass half's AO depth copy (#1474); SceneDepth and SceneNormals
        // are views of the scene target and need none (#1332).
        RGTextureHandle m_PrepassForwardAODepth;
        // Whether SetupForwardPrepass declared the prepass this frame.
        bool m_PrepassDeclared = false;
        // Whether this frame's forward prepass put every foliage draw's depth
        // in the scene target. Then the colour draws test against it without
        // writing, as ScenePass's do after its own prepass (see Execute).
        bool m_ColourAfterPrepass = false;
    };
} // namespace OloEngine
