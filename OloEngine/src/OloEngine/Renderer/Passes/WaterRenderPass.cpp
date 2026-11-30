#include "OloEnginePCH.h"
#include "OloEngine/Renderer/RenderGraphOutOfBand.h"
#include "OloEngine/Renderer/RGBuilder.h"
#include "OloEngine/Renderer/RGCommandContext.h"
#include "OloEngine/Renderer/Passes/WaterRenderPass.h"
#include "OloEngine/Renderer/Commands/CommandDispatch.h"
#include "OloEngine/Renderer/Commands/RenderCommand.h"
#include "OloEngine/Renderer/Debug/FrameCaptureManager.h"
#include "OloEngine/Renderer/Debug/GLStateGuard.h"
#include "OloEngine/Renderer/HeapBindingSeam.h"
#include "OloEngine/Renderer/Renderer.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"
#include "OloEngine/Renderer/Water/WaterDisturbanceSystem.h"

namespace OloEngine
{
    WaterRenderPass::WaterRenderPass()
    {
        OLO_PROFILE_FUNCTION();
        SetName("WaterRenderPass");
        OLO_CORE_INFO("Creating WaterRenderPass.");
    }

    void WaterRenderPass::Setup(RGBuilder& builder, FrameBlackboard& board)
    {
        RenderGraphNode::Setup(builder, board);
        m_SelectedSceneColorTexture = {};
        m_SelectedSceneDepthTexture = {};
        m_SelectedSceneNormalsTexture = {};
        m_SelectedRefractionTexture = {};

        // Draw declarations (#1669): the Water stream's submitted program into
        // the scene target (its patch size comes with the draw's note). Ahead
        // of the work check, so a scene's first water surface finds its
        // targets known (see ForwardOverlayRenderPass).
        if (board.Scene.SceneColor.IsValid())
            builder.DeclareContentDraws(board.Scene.SceneColor, DrawContentLane::Water);
        // ...and Water_Depth, which the surface-depth capture swaps in, into
        // this pass's own depth-only target (the underwater fog's input).
        // Ahead of the work check too: declared after it, Water_Depth was
        // requested in the frame the first water surface drew, and that draw
        // created it on the draw thread (#1886). From the attachment list, so
        // a pass set up at 0x0 (the target not built yet) declares it as well.
        {
            FramebufferSpecification depthTargets;
            depthTargets.Attachments = DepthCaptureAttachments();
            Renderer3D::DeclareWaterDepthDraws(builder, DrawTargetSignature::FromSpecification(depthTargets));
        }

        if (!HasSubmittedCommands())
            return;

        // The mirror PlanarReflectionPass renders and publishes (#1331).
        builder.ConsumePublication(RGOutOfBandBoundaries::PlanarReflectionTexture);

        if (board.Scene.SceneColor.IsValid())
        {
            // Inter-pass RMW: bind the prior SceneColor version as the
            // render target (resolved via GetPrimaryInputFramebufferHandle
            // in Execute) and advertise a renamed output. The SceneColorTexture
            // sample below provides the prior-version read. `WriteNewVersion`
            // republishes the base attachment views as versioned siblings; see
            // ForwardOverlayRenderPass for the rationale.
            SetPrimaryInputFramebufferHandle(board.Scene.SceneColor);
            constexpr std::string_view waterSceneColorVersionTag = "WaterPass";
            [[maybe_unused]] const auto sceneColorNew =
                builder.WriteNewVersion(board.Scene.SceneColor, RGWriteUsage::RenderTarget, waterSceneColorVersionTag);
            builder.DependsOnPreviousWriter(ResourceNames::SceneColor);
        }
        if (board.Scene.SceneColorTexture.IsValid())
        {
            m_SelectedSceneColorTexture = board.Scene.SceneColorTexture;
            [[maybe_unused]] const auto sceneColorRead = builder.ReadTransferSourceBeforeWrite(board.Scene.SceneColorTexture);
            // Execute copies this attachment before binding the scene target.
            // Only the independent refraction snapshot is sampled by the draw.
        }

        // Sample the SNAPSHOT depth, never the live attachment.
        //
        // This pass renders INTO SceneColor (WriteNewVersion above), and
        // SceneDepthAttachment is that same framebuffer's depth attachment.
        // Sampling a texture while it is attached to the bound framebuffer is a
        // feedback loop -- undefined behaviour in GL, not merely discouraged.
        //
        // Water.glsl leans on this sample hard: it reconstructs the floor
        // behind the surface (`hasFloorBehind`, `viewPosFromDepth`) to refract
        // it. With garbage depth the refraction shows the floor at full
        // strength, which on Mesa/radeonsi made the magenta seafloor 20 units
        // below the surface read straight through the water in the near field.
        // NVIDIA happened to return usable values from the loop, so it only
        // ever surfaced on AMD.
        //
        // Scene.SceneDepthSnapshot is the copy made for exactly this purpose
        // (issue #1332). SceneDepth is no longer a copy on the forward paths: it
        // is a view of this framebuffer's depth, the same feedback loop.
        // No fallback to SceneDepthAttachment. An earlier version fell back to
        // it when the snapshot was missing, which contradicts the paragraph
        // above: the fallback IS the live attachment, so the "never sample the
        // live attachment" rule held only while the snapshot happened to be
        // published. Absent the snapshot, Execute's `depthTextureID == 0u`
        // guard drops the draw for this frame — losing the water is a visible,
        // debuggable outcome, whereas a feedback loop is undefined behaviour
        // that reads correctly on one vendor and shows the seafloor through
        // the surface on another.
        if (board.Scene.SceneDepthSnapshot.IsValid())
        {
            m_SelectedSceneDepthTexture = board.Scene.SceneDepthSnapshot;
            [[maybe_unused]] const auto sceneDepthRead =
                builder.Read(board.Scene.SceneDepthSnapshot, RGReadUsage::ShaderSample);
        }

        // The view normals the reflection march reads, COPIED for the same
        // reason: Water.glsl writes view normals to RT2 of the framebuffer it
        // draws into, and used to sample that same attachment -- a feedback loop
        // on every path (issue #1332).
        if (board.Scene.SceneViewNormalsSnapshot.IsValid())
        {
            m_SelectedSceneNormalsTexture = board.Scene.SceneViewNormalsSnapshot;
            [[maybe_unused]] const auto sceneNormalsRead =
                builder.Read(board.Scene.SceneViewNormalsSnapshot, RGReadUsage::ShaderSample);
        }

        if (board.Scratch.WaterRefraction.IsValid())
        {
            m_SelectedRefractionTexture = board.Scratch.WaterRefraction;
            // Intra-pass transfer-then-sample: Execute glCopyImageSubData's
            // SceneColor → WaterRefraction and then samples WaterRefraction
            // as a shader resource within the same Execute. Graph-owned
            // scratch with no prior writer to chain against.
            builder.AllowSamePassReadWrite(board.Scratch.WaterRefraction);
            // glCopyImageSubData from SceneColor → WaterRefraction, then sampled
            // back as a shader resource — this is a transfer write, not an
            // image-store. ShaderImage would let the barrier planner schedule
            // an image-access fence instead of a copy-complete fence.
            builder.Write(board.Scratch.WaterRefraction, RGWriteUsage::TransferDest);
            [[maybe_unused]] const auto refractionRead = builder.Read(board.Scratch.WaterRefraction, RGReadUsage::ShaderSample);
        }
    }

    void WaterRenderPass::CaptureSurfaceDepth(RGCommandContext& context, Ref<Framebuffer> target,
                                              u32 width, u32 height)
    {
        OLO_PROFILE_FUNCTION();
        if (!target || width == 0u || height == 0u || !HasSubmittedCommands())
            return;
        // Restore runs first at scope exit. Raw GL restoration must then
        // invalidate the dispatch cache before the colour replay can use it.
        struct InvalidateBindings
        {
            ~InvalidateBindings()
            {
                CommandDispatch::InvalidateBindingCaches();
            }
        } invalidateBindings;
        // QUIET: this runs every frame (twice, with the groom's water-depth
        // pass), and handing the caller back its VAO, program, framebuffers and
        // blend factors is this capture's contract, not a leak -- Restore's
        // per-field trace of it was thousands of lines a session.
        GLStateGuard guard("WaterSurfaceDepth", GLStateGuard::Policy::RestoreQuiet);
        target->Bind();
        context.SetViewport(0, 0, width, height);
        CommandDispatch::SetWaterTargetSize(width, height);
        WaterDisturbanceSystem::BindFieldTexture();
        HeapBinding::FlushOffsets();
        RenderCommand::SetDepthMask(true);
        RenderCommand::SetDepthFunc(RHI::CompareOp::Less);
        RenderCommand::SetClearDepth(1.0f);
        RenderCommand::ClearDepthOnly();
        m_CommandBucket.SortCommands();
        CommandDispatch::SetWaterDepthCaptureActive(true);
        m_CommandBucket.ExecuteParallel(RenderCommand::GetRendererAPI(), CommandBucket::ReplayFamily::Water);
        CommandDispatch::SetWaterDepthCaptureActive(false);
        CommandDispatch::InvalidateRenderStateCache();
        target->Unbind();
        context.SetDepthMask(true);
        context.SetBlendState(false);
        RenderCommand::SetDepthFunc(RHI::CompareOp::Less);
        RenderCommand::BackCull();
    }

    void WaterRenderPass::Execute(RGCommandContext& context)
    {
        OLO_PROFILE_FUNCTION();

        // Per-pass command capture (issue #463): register this pass and snapshot its
        // submission-order bucket BEFORE any early-return below, so even an empty
        // water frame appears in the frame breakdown's per-pass list.
        auto& captureManager = FrameCaptureManager::GetInstance();
        const bool capturing = captureManager.IsCapturing();
        if (capturing)
        {
            captureManager.BeginPass(GetName());
            captureManager.OnPreSort(m_CommandBucket);
        }

        // Clear any previously-published water-surface depth up front so the
        // underwater fog never samples a stale texture if this pass early-exits
        // (no scene FB, no water commands, zero-size, failed texture resolve)
        // before the capture runs. The successful capture path re-publishes it.
        Renderer3D::SetWaterSurfaceDepthTextureID(RHI::NullResource);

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

        // Early out if no water commands were submitted this frame
        if (m_CommandBucket.GetCommandCount() == 0)
        {
            ResetCommandBucket();
            return;
        }

        // Temporary: keep WaterRenderPass diagnostics focused on functional
        // rendering errors while we migrate remaining command-bucket state
        // interactions. The pass still performs explicit state restores below.
        GLStateGuard guard("WaterRenderPass", GLStateGuard::Policy::Ignore);

        u32 const fbWidth = m_SceneFramebuffer->GetSpecification().Width;
        u32 const fbHeight = m_SceneFramebuffer->GetSpecification().Height;

        // Guard against zero-sized framebuffers (minimized window, etc.)
        if (fbWidth == 0 || fbHeight == 0)
        {
            ResetCommandBucket();
            return;
        }

        // Scene-band reconstruction can resize the shared target independently
        // of this pass's persistent fog-depth backing. Normalized UVs in the
        // display-size tone mapper must cover the entire captured water image.
        if (!m_WaterDepthFB || m_WaterDepthFB->GetSpecification().Width != fbWidth ||
            m_WaterDepthFB->GetSpecification().Height != fbHeight)
            ResizeFramebuffer(fbWidth, fbHeight);

        // Water always renders through the forward alpha-blend path now.
        // Copy scene colour for refraction sampling, then render into the
        // scene FB directly.
        // Follow-up: resolve both the source scene attachments and
        // the water refraction scratch from graph-published handles only.
        RHI::ResourceHandle sceneColorID{};
        RHI::ResourceHandle depthTextureID{};
        RHI::ResourceHandle normalsTextureID{};
        RHI::ResourceHandle refractionTexID{};
        if (m_SelectedSceneColorTexture.IsValid())
            sceneColorID = context.ResolveTextureHandle(m_SelectedSceneColorTexture);
        if (m_SelectedSceneDepthTexture.IsValid())
            depthTextureID = context.ResolveTextureHandle(m_SelectedSceneDepthTexture);
        if (m_SelectedSceneNormalsTexture.IsValid())
            normalsTextureID = context.ResolveTextureHandle(m_SelectedSceneNormalsTexture);
        if (m_SelectedRefractionTexture.IsValid())
            refractionTexID = context.ResolveTextureHandle(m_SelectedRefractionTexture);
        if (!sceneColorID.IsValid() || !depthTextureID.IsValid() || !normalsTextureID.IsValid() || !refractionTexID.IsValid())
        {
            ResetCommandBucket();
            return;
        }

        RenderCommand::CopyImageSubData(sceneColorID, RendererAPI::TextureTargetType::Texture2D,
                                        refractionTexID, RendererAPI::TextureTargetType::Texture2D,
                                        fbWidth, fbHeight);

        m_SceneFramebuffer->Bind();
        CommandDispatch::SetWaterTargetSize(fbWidth, fbHeight);

        // PUBLISH, NOT BIND — and the distinction is forced by this pass's shape.
        //
        // These four are pass-LEVEL state consumed by whatever the command bucket
        // dispatches below, not inputs to a draw issued here. `BindTextureOrHeap-
        // Offset` forks on Shader::IsBoundProgramBindless(), i.e. on the program
        // in flight — and at this point that is whatever ran last, never the water
        // shaders, which each bind themselves inside CommandBucket::Execute. The
        // fork has no correct answer here, so the seam must do BOTH: stage the
        // offset for a bindless consumer and issue the bind for a slot-based one
        // (issue #691; HeapBindingSeam.h, "published-global bindings").
        //
        // FrameTransient throughout: every one is graph-resolved or a per-frame
        // renderer target, so none may be memoised onto a pooled object.

        // Bind scene depth for depth softening and shoreline foam
        HeapBinding::PublishTextureOffsetAndBind(ShaderBindingLayout::TEX_WATER_DEPTH, depthTextureID,
                                                 RHI::HeapSlotLifetime::FrameTransient);

        // Bind refraction color copy
        HeapBinding::PublishTextureOffsetAndBind(ShaderBindingLayout::TEX_WATER_REFRACTION, refractionTexID,
                                                 RHI::HeapSlotLifetime::FrameTransient);

        // Bind scene view-space normals for SSR ray marching
        HeapBinding::PublishTextureOffsetAndBind(ShaderBindingLayout::TEX_SCENE_NORMALS, normalsTextureID,
                                                 RHI::HeapSlotLifetime::FrameTransient);

        // Planar reflection (mirror) — bind the reflection colour target produced
        // by PlanarReflectionRenderPass and rebind its binding-43 UBO so the shader
        // has a live mirror VP + enable flag. The UBO's enable flag (set to 0 when
        // the pass is disabled / the texture id is 0) gates the shader, so a stale
        // texture is never sampled as a reflection.
        RGOutOfBand::Note(RGOutOfBandBoundaries::PlanarReflectionTexture, RGOutOfBandAccess::Read);
        HeapBinding::PublishTextureOffsetAndBind(ShaderBindingLayout::TEX_WATER_PLANAR_REFLECTION,
                                                 Renderer3D::GetPlanarReflectionTextureID(),
                                                 RHI::HeapSlotLifetime::FrameTransient);
        if (m_PlanarReflectionUBO)
            m_PlanarReflectionUBO->Bind();

        // Boat / actor wake foam field (issue #967). Published HERE rather than
        // at the RenderPipeline dispatch site for the same reason as the four
        // above: it is pass-level state for whatever the command bucket
        // dispatches below, and a slot bind issued several passes earlier is
        // not guaranteed to survive to the water draw. Unlike them the
        // descriptor is Persistent, not FrameTransient — the field is a
        // system-owned texture that lives across frames, not a graph resource.
        // No-op when the system never initialised, which leaves the offset at
        // the reserved null and the water UBO's intensity at 0.
        WaterDisturbanceSystem::BindFieldTexture();

        // Publish the offsets before the bucket runs. Nothing inside
        // CommandBucket::Execute flushes on this pass's behalf, so without this
        // the bindless water shaders would index the PREVIOUS frame's offsets
        // while the slot-based bind above worked perfectly — a divergence that
        // shows as wrong reflections rather than as an error.
        HeapBinding::FlushOffsets();

        // Sort and dispatch water commands through the command bucket
        m_CommandBucket.SortCommands();

        if (capturing)
            captureManager.OnPostSort(m_CommandBucket);

        auto& rendererAPI = RenderCommand::GetRendererAPI();

        // --- Water surface-depth capture ---------------------------------------
        // Re-render the same (already-sorted) water geometry depth-only into a
        // dedicated target so the underwater fog knows, per pixel, exactly where
        // the wavy surface is (the colour pass below writes no depth). The
        // CommandDispatch override forces depth-only state even though water is
        // blended; CommandBucket::Execute is re-entrant (it does not consume the
        // packets). The waterline discard still runs, so only the visible surface
        // side is captured. The bound scene textures stay bound (unit state).
        if (m_WaterDepthFB)
        {
            CaptureSurfaceDepth(context, m_WaterDepthFB, m_SceneFramebuffer->GetActiveViewportWidth(),
                                m_SceneFramebuffer->GetActiveViewportHeight());
            Renderer3D::SetWaterSurfaceDepthTextureID(m_WaterDepthFB->GetDepthAttachmentHandle());
            // Rebind the scene target for the colour pass below.
            m_SceneFramebuffer->Bind();
        }
        else
        {
            Renderer3D::SetWaterSurfaceDepthTextureID(RHI::NullResource);
        }

        m_CommandBucket.ExecuteParallel(rendererAPI, CommandBucket::ReplayFamily::Water);

        // Restore render state after water (water uses blending + depth write off)
        context.SetDepthMask(true);
        context.SetBlendState(false);
        RenderCommand::SetDepthFunc(RHI::CompareOp::Less);
        RenderCommand::BackCull();
        CommandDispatch::InvalidateRenderStateCache();

        // Unbind the three texture slots we sampled into — leaving them
        // bound lets water-depth / scene-normals / refraction slots leak
        // into subsequent passes that share the same sampler layout.
        // Cleared through the same publish seam, so BOTH consumers see the clear:
        // the slot-based one loses its binding, the bindless one gets the reserved
        // null offset. Clearing only the bind would leave a later bindless pass
        // sampling this frame's refraction copy through a still-valid index.
        HeapBinding::PublishTextureOffsetAndBind(ShaderBindingLayout::TEX_WATER_DEPTH, RHI::NullResource,
                                                 RHI::HeapSlotLifetime::FrameTransient);
        HeapBinding::PublishTextureOffsetAndBind(ShaderBindingLayout::TEX_SCENE_NORMALS, RHI::NullResource,
                                                 RHI::HeapSlotLifetime::FrameTransient);
        HeapBinding::PublishTextureOffsetAndBind(ShaderBindingLayout::TEX_WATER_REFRACTION, RHI::NullResource,
                                                 RHI::HeapSlotLifetime::FrameTransient);
        HeapBinding::PublishTextureOffsetAndBind(ShaderBindingLayout::TEX_WATER_PLANAR_REFLECTION,
                                                 RHI::NullResource, RHI::HeapSlotLifetime::FrameTransient);
        HeapBinding::FlushOffsets();

        m_SceneFramebuffer->Unbind();

        // Reset bucket for next frame
        ResetCommandBucket();
    }

    Ref<Framebuffer> WaterRenderPass::GetTarget() const
    {
        OLO_PROFILE_FUNCTION();
        // Return the ScenePass framebuffer since that's where we render
        return m_SceneFramebuffer;
    }

    void WaterRenderPass::SetupFramebuffer(u32 width, u32 height)
    {
        OLO_PROFILE_FUNCTION();
        // Colour is rendered into the shared scene FBO (tracked dims for
        // consistency); we additionally own a depth-only target for the water
        // surface-depth capture used by the underwater fog.
        m_FramebufferSpec.Width = width;
        m_FramebufferSpec.Height = height;

        if (width > 0 && height > 0)
        {
            FramebufferSpecification depthSpec;
            depthSpec.Width = width;
            depthSpec.Height = height;
            // Depth-only: the capture replays the water draws through the
            // Water_Depth program (CommandDispatch swaps it in while
            // WaterDepthCaptureActive) — same VS/TCS/TES displacement chain,
            // no color outputs — so the pipeline interface matches a bare
            // depth target on both backends. The scene-MRT color attachments
            // this target used to mirror for Vulkan interface parity are
            // gone (#691).
            depthSpec.Attachments = DepthCaptureAttachments();
            m_WaterDepthFB = Framebuffer::Create(depthSpec);
        }
    }

    void WaterRenderPass::ResizeFramebuffer(u32 width, u32 height)
    {
        OLO_PROFILE_FUNCTION();
        m_FramebufferSpec.Width = width;
        m_FramebufferSpec.Height = height;

        if (width > 0 && height > 0)
        {
            if (m_WaterDepthFB)
                m_WaterDepthFB->Resize(width, height);
            else
            {
                FramebufferSpecification depthSpec;
                depthSpec.Width = width;
                depthSpec.Height = height;
                // Same layout as SetupFramebuffer above (see the comment there).
                depthSpec.Attachments = DepthCaptureAttachments();
                m_WaterDepthFB = Framebuffer::Create(depthSpec);
            }
        }
    }

    void WaterRenderPass::OnReset()
    {
        OLO_PROFILE_FUNCTION();
        m_SelectedSceneColorTexture = {};
        m_SelectedSceneDepthTexture = {};
        m_SelectedSceneNormalsTexture = {};
        m_SelectedRefractionTexture = {};
        // No own framebuffer to reset
    }
} // namespace OloEngine
