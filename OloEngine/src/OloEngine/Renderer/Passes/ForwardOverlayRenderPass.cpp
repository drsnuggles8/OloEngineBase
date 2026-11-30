#include "OloEnginePCH.h"
#include "OloEngine/Renderer/Passes/ForwardOverlayRenderPass.h"
#include "OloEngine/Renderer/Debug/FrameCaptureManager.h"
#include "OloEngine/Renderer/Debug/GLStateGuard.h"
#include "OloEngine/Renderer/RGBuilder.h"
#include "OloEngine/Renderer/RGCommandContext.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/Renderer.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/Commands/CommandDispatch.h"

namespace OloEngine
{
    ForwardOverlayRenderPass::ForwardOverlayRenderPass()
    {
        SetName("ForwardOverlayPass");
        OLO_CORE_INFO("Creating ForwardOverlayRenderPass.");
    }

    void ForwardOverlayRenderPass::Setup(RGBuilder& builder, FrameBlackboard& board)
    {
        RenderGraphNode::Setup(builder, board);

        if (!m_RunsOnEveryPath && board.Config.Path != RenderingPath::Deferred)
            return;
        // Draw declarations (#1669): this instance's stream, replayed with the
        // submitted programs into the scene target (Execute restores the full
        // draw list, so every attachment is in the signature). AHEAD of the
        // work check: the pass has no work until something is rerouted to it,
        // and the pipelines of the first thing that is are requested from the
        // lane's targets, which must therefore be known before it arrives
        // (the skip gate of #1651 reads them the same way).
        if (board.Scene.SceneColor.IsValid())
        {
            builder.DeclareContentDraws(board.Scene.SceneColor, m_RunsOnEveryPath ? DrawContentLane::DebugOverlay
                                                                                  : DrawContentLane::ForwardOverlay);
        }
        if (!HasSubmittedCommands())
            return;

        if (board.Scene.SceneColor.IsValid())
        {
            // Inter-pass RMW: read the prior SceneColor version, then
            // advertise a renamed output via WriteNewVersion so the
            // validator does not see a same-pass feedback loop.
            // `WriteNewVersion` republishes the base attachment views as
            // versioned siblings, so downstream name-based readers
            // (`ReadFirstValidVersionedInputForPass`) trace the dependency
            // back to this pass even when every optional RMW chain step
            // (Foliage / Decal / Water / Particle / OITResolve) is empty.
            SetPrimaryInputFramebufferHandle(board.Scene.SceneColor);
            [[maybe_unused]] const auto sceneColorRead = builder.Read(board.Scene.SceneColor, RGReadUsage::RenderTargetRead);
            constexpr std::string_view forwardOverlayVersionTag = "ForwardOverlayPass";
            [[maybe_unused]] const auto sceneColorNew =
                builder.WriteNewVersion(board.Scene.SceneColor, RGWriteUsage::RenderTarget, forwardOverlayVersionTag);
            builder.DependsOnPreviousWriter(ResourceNames::SceneColor);
        }
    }

    void ForwardOverlayRenderPass::Execute(RGCommandContext& context)
    {
        OLO_PROFILE_FUNCTION();

        // Per-pass command capture (issue #463): register this pass and snapshot its
        // submission-order bucket BEFORE any early-return below, so even an empty
        // overlay frame appears in the frame breakdown's per-pass list.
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

        // The forward-overlay instance is registered solely for
        // RenderingPath::Deferred (Forward/Forward+ route overlay draws through
        // SceneRenderPass); the debug-overlay instance on every path (#1533).
        // Remaining guards are for invalid-state safety only.
        if (!m_SceneFramebuffer || m_CommandBucket.GetCommandCount() == 0)
        {
            ResetCommandBucket();
            return;
        }

        // Silent guard: kept in scope so future leak hunts can flip the
        // policy back to Log/Restore without editing the pass. Policy::Ignore
        // is correct because the pass explicitly restores every critical
        // field at exit (depth/blend/blend-func/cull/polygon) and unbinds
        // its shader + VAO, so the only diffs Policy::Restore would surface
        // are the unbinds themselves (entry program/VAO != 0). The
        // SceneFramebuffer::Unbind() call below covers FBO state.
        GLStateGuard guard("ForwardOverlayPass", GLStateGuard::Policy::Ignore);

        m_SceneFramebuffer->Bind();

        const RHI::ResourceHandle sceneFBID = m_SceneFramebuffer->GetRHIHandle();

        // Count color attachments on the scene FB from its specification so
        // the full-layout restore below is exact regardless of the configured
        // attachment set (TAA velocity may or may not be present).
        const auto& sceneSpec = m_SceneFramebuffer->GetSpecification();
        u32 sceneColorAttachmentCount = 0;
        for (const auto& att : sceneSpec.Attachments.Attachments)
        {
            const bool isDepth = (att.TextureFormat == FramebufferTextureFormat::DEPTH24STENCIL8 ||
                                  att.TextureFormat == FramebufferTextureFormat::DEPTH_COMPONENT32F);
            if (!isDepth && att.TextureFormat != FramebufferTextureFormat::None)
                ++sceneColorAttachmentCount;
        }

        // Forward-overlay draws (grid / blended / transmissive / debug, and
        // the skybox / terrain / voxel fallback) use the forward fragment layout that writes o_Color
        // (location 0), o_EntityID (location 1) and o_ViewNormal (location 2),
        // and attachments 0-2 must be written: binding only attachment 0
        // silently discarded the entity-ID and view-normal writes, breaking
        // picking for any entity rendered through this pass and leaving stale
        // SSAO/SSR normals in RT2. RT3 (velocity) and RT4 (skin diffuse) are
        // NOT written: overlay shaders don't track motion vectors.
        //
        // EVERY ATTACHMENT IN SCOPE, the later ones write-masked (#1533). The
        // same fragment layout also writes o_Velocity and o_SkinDiffuse, and a
        // scope narrowed to {0, 1, 2} left those outputs with no attachment at
        // all, which the Vulkan validation layer reports on every overlay draw
        // (ShaderOutputNotConsumed; a null view in the slot does not silence
        // it). A real attachment with its writes masked off consumes them.
        if (sceneColorAttachmentCount > 0)
        {
            RenderCommand::RestoreAllFramebufferDrawAttachments(sceneFBID, sceneColorAttachmentCount);
        }
        constexpr u8 kOverlayWritableAttachments = (1u << 0) | (1u << 1) | (1u << 2);
        CommandDispatch::SetPassAttachmentWriteLimit(kOverlayWritableAttachments);

        auto& rendererAPI = RenderCommand::GetRendererAPI();
        context.SetDepthTest(true);
        context.ResetOpaqueForwardDrawState();

        // The fullscreen passes before this one (DeferredLightingPass above
        // all) bind and unbind GL state directly, so the dispatcher's
        // redundant-bind caches no longer describe the context. Without this
        // the first overlay draw of a mesh the G-Buffer pass drew last skips
        // its VAO bind and draws from VAO 0 — an access violation in the
        // NVIDIA driver, found when blended meshes started routing here (#1404).
        CommandDispatch::InvalidateBindingCaches();

        // Rebind shared scene resources so overlay shaders see the same
        // view/projection/light data forward shaders expect.
        CommandDispatch::BindSceneResources();

        // Sort and dispatch — skybox sorts last via its large depth key, so
        // terrain/voxel/grid render first, then the sky fills pixels with
        // depth == 1.0 via GL_LEQUAL (applied by the DrawSkybox dispatcher).
        if (m_CommandBucket.GetCommandCount() > 0)
        {
            m_CommandBucket.SortCommands();
            if (capturing)
                captureManager.OnPostSort(m_CommandBucket);
            m_CommandBucket.ExecuteParallel(rendererAPI, CommandBucket::ReplayFamily::Overlay);
        }

        // The write ceiling ends with the pass; the full draw list it ran with
        // is already what later passes expect.
        CommandDispatch::SetPassAttachmentWriteLimit(0xFF);

        // Restores cull face + polygon mode too — skybox / debug commands inside
        // the bucket may flip these and would otherwise leak into the next pass.
        context.ResetOpaqueForwardDrawState();

        // The same mask withdrawal as ScenePass: on the Deferred path this
        // bucket carries the editor's grid, skeleton and joint draws, which
        // narrow draw buffers through their render state, and the last one's
        // narrowing would outlive the pass (#1417, #1422).
        RenderCommand::SetColorMask(true, true, true, true);
        CommandDispatch::InvalidateRenderStateCache();

        // Reset blend func to the default (GL_ONE, GL_ZERO). Bucket commands
        // (skybox / debug / grid) call glBlendFunc(SRC_ALPHA, ONE_MINUS_SRC_ALPHA)
        // for alpha-blended draws and don't restore it; SetBlendState(false)
        // above disables blending but leaves the func sticky. Any downstream
        // pass that enables blending without setting its own func would inherit
        // the leak.
        RenderCommand::SetBlendFuncSeparate(RHI::BlendFactor::One, RHI::BlendFactor::Zero,
                                            RHI::BlendFactor::One, RHI::BlendFactor::Zero);

        m_SceneFramebuffer->Unbind();

        // Unbind shader program + VAO so the GLStateGuard surfaces only
        // genuine regressions in downstream passes (the bucket's last
        // command leaves both bound).
        RenderCommand::BindVertexArrayRaw(RHI::NullResource);
        RenderCommand::BindShaderProgram(RHI::NullResource);

        ResetCommandBucket();
    }

    Ref<Framebuffer> ForwardOverlayRenderPass::GetTarget() const
    {
        return m_SceneFramebuffer;
    }

    void ForwardOverlayRenderPass::SetupFramebuffer(u32 width, u32 height)
    {
        m_FramebufferSpec.Width = width;
        m_FramebufferSpec.Height = height;
    }

    void ForwardOverlayRenderPass::ResizeFramebuffer(u32 width, u32 height)
    {
        m_FramebufferSpec.Width = width;
        m_FramebufferSpec.Height = height;
    }

    void ForwardOverlayRenderPass::OnReset()
    {
        // No own framebuffer to reset
    }
} // namespace OloEngine
