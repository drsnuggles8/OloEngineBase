#include "OloEnginePCH.h"
#include "OloEngine/Renderer/Passes/FoliageRenderPass.h"
#include "OloEngine/Renderer/Commands/CommandDispatch.h"
#include "OloEngine/Renderer/Debug/FrameCaptureManager.h"
#include "OloEngine/Renderer/Passes/ForwardScreenSpaceAOInputs.h"
#include "OloEngine/Renderer/RGBuilder.h"
#include "OloEngine/Renderer/RGCommandContext.h"
#include "OloEngine/Renderer/Renderer.h"
#include "OloEngine/Renderer/Renderer3D.h"

namespace OloEngine
{
    FoliageRenderPass::FoliageRenderPass()
    {
        SetName("FoliageRenderPass");
        OLO_CORE_INFO("Creating FoliageRenderPass.");
    }

    void FoliageRenderPass::Setup(RGBuilder& builder, FrameBlackboard& board)
    {
        RenderGraphNode::Setup(builder, board);
        m_ReadsForwardAO = false;

        // Draw declarations (#1669): the Foliage stream's submitted programs
        // (instances and impostors) into the scene target. Ahead of the work
        // check, so a scene's first foliage layer finds its targets known
        // (see ForwardOverlayRenderPass).
        if (board.Scene.SceneColor.IsValid())
            builder.DeclareContentDraws(board.Scene.SceneColor, DrawContentLane::Foliage);

        if (!HasSubmittedCommands())
            return;

        // The forward foliage programs apply screen-space AO to their ambient
        // term (issue #1474): FoliagePrepassPass put the leaves in the AO input.
        m_ReadsForwardAO = ReadForwardScreenSpaceAOInputs(builder, board);

        if (board.Scene.SceneColor.IsValid())
        {
            // Inter-pass RMW: read the prior SceneColor version, then
            // advertise a renamed output via WriteNewVersion so the
            // validator does not see a same-pass feedback loop.
            // `WriteNewVersion` republishes the base attachment views as
            // versioned siblings; see ForwardOverlayRenderPass for the
            // rationale.
            SetPrimaryInputFramebufferHandle(board.Scene.SceneColor);
            [[maybe_unused]] const auto sceneColorRead = builder.Read(board.Scene.SceneColor, RGReadUsage::RenderTargetRead);
            constexpr std::string_view foliageVersionTag = "FoliagePass";
            [[maybe_unused]] const auto sceneColorNew =
                builder.WriteNewVersion(board.Scene.SceneColor, RGWriteUsage::RenderTarget, foliageVersionTag);
            builder.DependsOnPreviousWriter(ResourceNames::SceneColor);
        }
        // Nothing to re-export: on the forward paths SceneDepth and Velocity are
        // views of SceneColor (issue #1332), so the write above is what puts
        // the leaves in front of every reader registered after this pass, and
        // the readers registered before it (page marking, the AO passes) are
        // ordered ahead of it by that same write.
    }

    void FoliageRenderPass::Execute(RGCommandContext& context)
    {
        OLO_PROFILE_FUNCTION();

        // Taken and cleared here, before any early return: it describes THIS
        // frame's prepass, and a frame without one must write its own depth.
        const bool colourAfterPrepass = std::exchange(m_ColourAfterPrepass, false);

        // Per-pass command capture (issue #463): register this pass and snapshot its
        // submission-order bucket BEFORE any early-return below, so even an empty
        // foliage frame appears in the frame breakdown's per-pass list.
        auto& captureManager = FrameCaptureManager::GetInstance();
        const bool capturing = captureManager.IsCapturing();
        if (capturing)
        {
            captureManager.BeginPass(GetName());
            captureManager.OnPreSort(m_CommandBucket);
        }

        // Resolve the setup-selected scene framebuffer instead of replaying
        // a blackboard lookup ladder at execute time.
        if (const auto sceneHandle = GetPrimaryInputFramebufferHandle(); sceneHandle.IsValid())
        {
            if (auto resolvedSceneFB = context.ResolveFramebuffer(sceneHandle))
                m_SceneFramebuffer = resolvedSceneFB;
        }

        if (!m_SceneFramebuffer)
        {
            ResetCommandBucket();
            return;
        }

        // Early out if no foliage commands were submitted this frame
        if (m_CommandBucket.GetCommandCount() == 0)
        {
            ResetCommandBucket();
            return;
        }

        m_SceneFramebuffer->Bind();

        // Republish the forward AO inputs (issue #1474) right before the colour
        // draws, as ScenePass does for its own: the passes between it and this
        // one may have rebound TEX_SSAO / TEX_POSTPROCESS_DEPTH. With no forward
        // AO this frame CommandDispatch binds white and the camera block says
        // it is not live.
        if (m_ReadsForwardAO)
            CommandDispatch::BindForwardScreenSpaceAO();

        // Sort and dispatch foliage commands through the command bucket
        m_CommandBucket.SortCommands();

        if (capturing)
            captureManager.OnPostSort(m_CommandBucket);

        auto& rendererAPI = RenderCommand::GetRendererAPI();
        // AFTER THE FORWARD PREPASS the depth of every blade that survives its
        // alpha test is already in the target, so the colour draws test LEqual
        // and write nothing, the ScenePass colour mode. Writing depth from a
        // program that discards forced the late depth test: every blade behind
        // the front one was shaded -- lit, shadowed, IBL-sampled -- and only
        // then rejected, 7.5 ms of the dog showcase's 21 ms frame on the lawn
        // at 1080p (#1533). With writes off the discard no longer holds the
        // test back, and a lawn is shaded about once a pixel.
        if (colourAfterPrepass)
            CommandDispatch::SetDepthPrepassColorPassActive(true);
        m_CommandBucket.ExecuteParallel(rendererAPI, CommandBucket::ReplayFamily::Foliage);
        if (colourAfterPrepass)
        {
            CommandDispatch::SetDepthPrepassColorPassActive(false);
            rendererAPI.SetDepthMask(true);
        }

        // Restore defaults for subsequent passes
        RenderCommand::SetDepthFunc(RHI::CompareOp::Less);
        CommandDispatch::InvalidateRenderStateCache();

        m_SceneFramebuffer->Unbind();

        // Reset bucket for next frame
        ResetCommandBucket();
    }

    void FoliageRenderPass::SetupForwardPrepass(RGBuilder& builder, FrameBlackboard& board)
    {
        // On every forward frame that draws foliage, AO or not (#1840): the
        // prepass is what lets the colour draws skip the late depth test. With
        // a forward AO buffer the share also rewrites the AO depth copy, the
        // same declaration GPUDrivenOcclusionPass's share makes.
        m_PrepassForwardAODepth = {};
        m_PrepassDeclared = false;
        if (board.Config.Path == RenderingPath::Deferred || !board.Scene.SceneColor.IsValid())
            return;

        // Draw declarations (#1669): the prepass replays the foliage bucket
        // into the scene target. The instanced program draws as its own
        // prepass, the Foliage content lane FoliageRenderPass::Setup already
        // declares on this target; the impostor swaps in its depth-normal twin.
        // Ahead of the work check (pso-pass-declarations.md rule 11, #1886):
        // declared after it, a scene's first impostor layer requested the twin
        // in its own frame, after the packaged runtime's gate had opened.
        if (const auto targets = builder.DrawTargetsOf(board.Scene.SceneColor); targets.has_value())
            Renderer3D::DeclareFoliagePrepassDraws(builder, *targets);

        if (!HasSubmittedCommands())
            return;
        ForwardPrepassShareExports exports;
        if (DeclareForwardPrepassShare(builder, board, exports))
        {
            m_PrepassForwardAODepth = exports.ForwardAODepth;
        }
        else if (!board.AO.AOBuffer.IsValid())
        {
            builder.DependsOnPass("ScenePrepassPass");
            builder.Write(board.Scene.SceneColor, RGWriteUsage::RenderTarget);
        }
        else
        {
            // An AO buffer with no AO depth copy: the scene prepass wrote view
            // normals for it, and a depth-only share here would pair leaf
            // depth with the ground's normal. Stay out, as before #1840.
            return;
        }
        m_PrepassDeclared = true;
    }

    void FoliageRenderPass::ExecuteForwardPrepass(RGCommandContext& context, const Ref<Framebuffer>& sceneTarget)
    {
        OLO_PROFILE_FUNCTION();
        // Latched by SetupForwardPrepass, which re-runs only when the
        // declaration key moves, so it is read here, never cleared.
        if (!m_PrepassDeclared)
            return;
        if (sceneTarget)
            m_SceneFramebuffer = sceneTarget;
        if (!m_SceneFramebuffer || m_CommandBucket.GetCommandCount() == 0)
            return;

        // The prepass is the bucket's FIRST touch this frame, so its capture
        // entry is the one that sees the submission order; Execute()'s then
        // records the sorted bucket its colour draws replay (issue #463).
        auto& captureManager = FrameCaptureManager::GetInstance();
        const bool capturing = captureManager.IsCapturing();
        if (capturing)
        {
            captureManager.BeginPass("FoliagePrepassPass");
            captureManager.OnPreSort(m_CommandBucket);
        }

        m_SceneFramebuffer->Bind();
        m_CommandBucket.SortCommands();
        if (capturing)
            captureManager.OnPostSort(m_CommandBucket);
        // DrawFoliageLayer draws the instanced program as its own prepass and
        // swaps the impostor for its depth-normal twin. With a forward AO buffer it opens
        // attachment 2 for the view normal the AO passes read; without one
        // the prepass is depth-only, like ScenePrepassPass's that frame, and
        // leaves attachment 2 as that prepass left it (#1840).
        const bool writesViewNormals = m_PrepassForwardAODepth.IsValid();
        CommandDispatch::SetDepthPrepassActive(true, writesViewNormals);
        m_CommandBucket.ExecuteParallel(RenderCommand::GetRendererAPI(), CommandBucket::ReplayFamily::Foliage);
        CommandDispatch::SetDepthPrepassActive(false);
        // The instanced program is its own prepass (#1840); the impostor's
        // twin can fail to load, and then the impostor skips the prepass (see
        // ResolveFoliageDepthNormalPrepassShader) and its colour draw is the
        // only one that can write its depth.
        const auto prepassPrograms = Renderer3D::GetDepthPrepassShaderIDs();
        m_ColourAfterPrepass = prepassPrograms.FoliageImpostorDepthNormal.IsValid();
        // The prepass masked every colour write; the AO passes that follow
        // must not inherit that (see SceneRenderPass::RunDepthPrepass).
        RenderCommand::GetRendererAPI().SetColorMask(true, true, true, true);
        RenderCommand::SetDepthFunc(RHI::CompareOp::Less);
        CommandDispatch::InvalidateRenderStateCache();
        m_SceneFramebuffer->Unbind();

        // The AO depth copy again, now with the leaves in it. SceneDepth and
        // SceneNormals are views of the target this drew into (#1332).
        CopyToExport(context, m_PrepassForwardAODepth, m_SceneFramebuffer->GetDepthAttachmentHandle());
    }

    void FoliageRenderPass::CopyToExport(RGCommandContext& context, RGTextureHandle handle, RHI::ResourceHandle source) const
    {
        if (!handle.IsValid() || !source.IsValid() || !m_SceneFramebuffer)
            return;
        const auto& spec = m_SceneFramebuffer->GetSpecification();
        if (spec.Width == 0u || spec.Height == 0u)
            return;
        const auto destination = context.ResolveTextureHandle(handle);
        if (!destination.IsValid() || destination == source)
            return;
        RenderCommand::CopyImageSubData(source, RendererAPI::TextureTargetType::Texture2D,
                                        destination, RendererAPI::TextureTargetType::Texture2D,
                                        spec.Width, spec.Height);
    }

    Ref<Framebuffer> FoliageRenderPass::GetTarget() const
    {
        OLO_PROFILE_FUNCTION();
        // Return the ScenePass framebuffer since that's where we render
        return m_SceneFramebuffer;
    }

    void FoliageRenderPass::SetupFramebuffer(u32 width, u32 height)
    {
        OLO_PROFILE_FUNCTION();
        // No own framebuffer — dimensions tracked for consistency
        m_FramebufferSpec.Width = width;
        m_FramebufferSpec.Height = height;
    }

    void FoliageRenderPass::ResizeFramebuffer(u32 width, u32 height)
    {
        OLO_PROFILE_FUNCTION();
        m_FramebufferSpec.Width = width;
        m_FramebufferSpec.Height = height;
    }

    void FoliageRenderPass::OnReset()
    {
        OLO_PROFILE_FUNCTION();
        // No own framebuffer to reset
    }
} // namespace OloEngine
