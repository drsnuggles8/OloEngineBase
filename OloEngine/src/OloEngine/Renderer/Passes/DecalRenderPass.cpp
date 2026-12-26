#include "OloEnginePCH.h"
#include "OloEngine/Renderer/Passes/DecalRenderPass.h"
#include "OloEngine/Renderer/Debug/FrameCaptureManager.h"
#include "OloEngine/Renderer/Debug/GLStateGuard.h"
#include "OloEngine/Renderer/GBuffer.h"
#include "OloEngine/Renderer/RGBuilder.h"
#include "OloEngine/Renderer/RGCommandContext.h"
#include "OloEngine/Renderer/Renderer.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"
#include "OloEngine/Renderer/Commands/CommandDispatch.h"
#include "OloEngine/Renderer/Commands/CommandPacket.h"
#include "OloEngine/Renderer/Commands/RenderCommand.h"
#include "OloEngine/Renderer/HeapBindingSeam.h"
#include "OloEngine/Renderer/OITBlendState.h"

#include <algorithm>
#include <array>

namespace OloEngine
{
    DecalRenderPass::DecalRenderPass()
    {
        SetName("DecalRenderPass");
        OLO_CORE_INFO("Creating DecalRenderPass.");
    }

    bool DecalRenderPass::AsksWhosePixel() const
    {
        return std::ranges::any_of(m_CommandBucket.GetPackets(), [](const CommandPacket* packet)
                                   {
                                       if (!packet || packet->GetCommandType() != CommandType::DrawDecal)
                                           return false;
                                       const auto* decal = packet->GetCommandData<DrawDecalCommand>();
                                       return decal->receiverEntityID != -1 || decal->plantFreeTerrainID != -1; });
    }

    void DecalRenderPass::Setup(RGBuilder& builder, FrameBlackboard& board)
    {
        RenderGraphNode::Setup(builder, board);
        m_SelectedOITFramebuffer = {};
        m_SelectedSceneDepthTexture = {};
        m_SelectedSceneEntityTexture = {};

        if (!HasSubmittedCommands())
            return;

        // The SNAPSHOT: decals draw into SceneColor, whose depth SceneDepth is
        // on the forward paths, so sampling SceneDepth would be a feedback loop
        // (issue #1332). On Deferred the snapshot is the G-Buffer's depth.
        const bool hasProjectionDepth = board.Scene.SceneDepthSnapshot.IsValid();
        const bool writesOIT = m_OITEnabled && (board.OIT.OITAccum.IsValid() || board.OIT.OITRevealage.IsValid());
        const bool writesSceneColor = !m_OITEnabled && board.Scene.SceneColor.IsValid();

        if (hasProjectionDepth && (writesOIT || writesSceneColor))
        {
            m_SelectedSceneDepthTexture = board.Scene.SceneDepthSnapshot;
            [[maybe_unused]] const auto sceneDepthRead = builder.Read(board.Scene.SceneDepthSnapshot, RGReadUsage::ShaderSample);
            if (AsksWhosePixel() && board.Scene.DecalSceneEntitySnapshot.IsValid())
            {
                m_SelectedSceneEntityTexture = board.Scene.DecalSceneEntitySnapshot;
                [[maybe_unused]] const auto sceneEntityRead = builder.Read(board.Scene.DecalSceneEntitySnapshot, RGReadUsage::ShaderSample);
            }
        }

        if (m_OITEnabled)
        {
            if (board.Scene.SceneColor.IsValid())
                SetPrimaryInputFramebufferHandle(board.Scene.SceneColor);
            if (board.OIT.OITBuffer.IsValid())
                m_SelectedOITFramebuffer = board.OIT.OITBuffer;
            if (board.OIT.OITDepthAttachment.IsValid())
            {
                [[maybe_unused]] const auto oitDepthRead = builder.Read(board.OIT.OITDepthAttachment, RGReadUsage::RenderTargetRead);
            }
            // Inter-pass RMW into the OIT accum/revealage targets cleared
            // by OITPreparePass. The prior version's RenderTargetRead is the
            // input side; WriteNewVersion renames the output, so the
            // validator sees Read("OITAccum") → Write("OITAccum@DecalPass")
            // with no same-pass feedback loop and downstream readers pick up
            // the new version via the resource-name version map.
            constexpr std::string_view decalOITVersionTag = "DecalPass";
            if (board.OIT.OITAccum.IsValid())
            {
                [[maybe_unused]] const auto oitAccumRead = builder.Read(board.OIT.OITAccum, RGReadUsage::RenderTargetRead);
                [[maybe_unused]] const auto oitAccumNew =
                    builder.WriteNewVersion(board.OIT.OITAccum, RGWriteUsage::RenderTarget, decalOITVersionTag);
            }
            if (board.OIT.OITRevealage.IsValid())
            {
                [[maybe_unused]] const auto oitRevealageRead = builder.Read(board.OIT.OITRevealage, RGReadUsage::RenderTargetRead);
                [[maybe_unused]] const auto oitRevealageNew =
                    builder.WriteNewVersion(board.OIT.OITRevealage, RGWriteUsage::RenderTarget, decalOITVersionTag);
            }

            // Pin OIT writer-chain ordering against OITPreparePass's clear.
            // Without this edge the Decal RMW vs OITPrepare Clear WAW chain is
            // registration-order-sensitive. ParticleRenderPass mirrors this
            // declaration; the contributor-to-contributor edge from Particle to
            // Decal is now derived by Particle's Setup via
            // builder.DependsOnPreviousWriter("OITAccum").
            if (board.OIT.OITAccum.IsValid() || board.OIT.OITRevealage.IsValid())
                builder.DependsOnPass("OITPreparePass");
            // Draw declarations (#1669): under OIT every decal is replayed
            // with Decal_OIT (the per-command program override), into the
            // shared OIT framebuffer.
            if (board.OIT.OITBuffer.IsValid())
                builder.DeclareDraw(board.OIT.OITBuffer, m_OITShader);
        }
        else if (board.Scene.SceneColor.IsValid())
        {
            // Inter-pass RMW: bind the prior SceneColor version as the
            // render target (so Execute resolves the same physical FB via
            // GetPrimaryInputFramebufferHandle) and advertise a new version
            // as this pass's logical output. `WriteNewVersion` republishes
            // the base attachment views as versioned siblings; see
            // ForwardOverlayRenderPass for the rationale.
            SetPrimaryInputFramebufferHandle(board.Scene.SceneColor);
            [[maybe_unused]] const auto sceneColorRead = builder.Read(board.Scene.SceneColor, RGReadUsage::RenderTargetRead);
            constexpr std::string_view decalSceneColorVersionTag = "DecalPass";
            const auto sceneColorNew =
                builder.WriteNewVersion(board.Scene.SceneColor, RGWriteUsage::RenderTarget, decalSceneColorVersionTag);
            builder.DependsOnPreviousWriter(ResourceNames::SceneColor);
            // Draw declarations (#1669): the Decal stream's submitted programs
            // into the scene target.
            builder.DeclareContentDraws(sceneColorNew, DrawContentLane::Decal);
        }
        else
        {
            // No additional handling required.
        }
    }

    void DecalRenderPass::Execute(RGCommandContext& context)
    {
        OLO_PROFILE_FUNCTION();

        // Per-pass command capture (issue #463): register this pass and snapshot its
        // submission-order bucket BEFORE any early-return below, so the decal pass
        // always appears in the frame breakdown's per-pass list. In the deferred
        // path the opaque decals were already drained into the G-Buffer by the
        // separate DeferredOpaqueDecalPass node (which resets the bucket when no
        // transparent decals remain), so this capture sees only the still-queued
        // (transparent) decals — captured under this pass's single name.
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

        // Follow-up — self-resolving SceneDepth
        // (for decal projection). No raw framebuffer fallback; if the
        // blackboard is absent the depth slot is left unbound (acceptable for
        // headless / unit-test contexts where no geometry is dispatched).
        RHI::ResourceHandle depthTextureID{};
        if (m_SelectedSceneDepthTexture.IsValid())
            depthTextureID = context.ResolveTextureHandle(m_SelectedSceneDepthTexture);
        RHI::ResourceHandle entityTextureID{};
        if (m_SelectedSceneEntityTexture.IsValid())
            entityTextureID = context.ResolveTextureHandle(m_SelectedSceneEntityTexture);
        // Both forward variants read depth and entity IDs as pass-level state.
        const auto publishSceneInputs = [&]()
        {
            HeapBinding::PublishTextureOffsetAndBind(ShaderBindingLayout::TEX_POSTPROCESS_DEPTH, depthTextureID,
                                                     RHI::HeapSlotLifetime::FrameTransient);
            // Without a decal that asks whose pixel it paints there is no copy. No draw reads the slot then, but the
            // shader declares an integer sampler there, and an earlier pass may have left a colour texture.
            if (!entityTextureID.IsValid())
            {
                if (!m_NoEntities)
                {
                    TextureSpecification spec;
                    spec.Width = 1;
                    spec.Height = 1;
                    spec.Format = ImageFormat::R32I;
                    spec.SRGB = false;
                    spec.GenerateMips = false;
                    m_NoEntities = Texture2D::Create(spec);
                    i32 nobody = -1;
                    if (m_NoEntities)
                        m_NoEntities->SetData(&nobody, sizeof(nobody));
                }
                if (m_NoEntities)
                    entityTextureID = m_NoEntities->GetRHIHandle();
            }
            HeapBinding::PublishTextureOffsetAndBind(ShaderBindingLayout::TEX_USER_2, entityTextureID,
                                                     RHI::HeapSlotLifetime::FrameTransient);
            CommandDispatch::InvalidateTextureSlot(ShaderBindingLayout::TEX_USER_2);
            HeapBinding::FlushOffsets();
        };

        // ISSUE #895 (fixed): the manual restore below only ever covered
        // DepthMask/BlendState(enable)/DepthFunc/Cull, so DepthTest, the
        // blend func factors, ActiveProgram and VAO escaped every frame that
        // drained a decal -- 2723 GLStateGuard ERROR lines in a couple of
        // minutes under Policy::Log, which rolls nothing back.
        //
        // Policy::Restore is safe here, unlike the DDGI/fog pattern
        // render-pass-published-state.md warns about: GLStateSnapshot::
        // ApplyCore() restores only the *core* GL subset (depth/blend/
        // stencil/cull/polygon-mode/viewport/scissor/FBO/program/VAO) and
        // deliberately never touches per-slot texture bindings. So it fixes
        // exactly the fields above without undoing this pass's texture
        // publishes at TEX_POSTPROCESS_DEPTH / TEX_USER_0 -- both of which
        // are re-published fresh by whichever pass needs them next (every
        // other TEX_POSTPROCESS_DEPTH consumer -- SSAO, Fog, DOF, MotionBlur,
        // TAA, ToneMap -- rebinds it before sampling; TEX_USER_0-2 are
        // documented pass-local-reuse slots), so nothing downstream depends
        // on this pass's texture bindings surviving. Residual texture diffs
        // still surface, just at TRACE instead of ERROR, keeping the log
        // quiet in steady state while staying discoverable for a leak hunt.
        // Same shape as PlanarReflectionRenderPass / OverdrawRenderPass /
        // ShaderDebugDrawPass, which replay geometry with their own
        // programs/VAOs under Policy::Restore.
        GLStateGuard guard("DecalRenderPass", GLStateGuard::Policy::RestoreQuiet); // every frame: restore without the per-field trace

        // Helper: decide whether a packet should be drained by *this*
        // (the graph-scheduled) Execute. In the Deferred path the opaque
        // decals were already written into the G-Buffer by
        // `ExecuteOnGBuffer`, so here we only want the `transparent == 1`
        // packets that need to composite over the already-lit scene colour.
        // In Forward / Forward+, every packet is owned by this pass.
        const bool opaqueAlreadyDrained = m_OpaqueDecalsDrained;
        m_OpaqueDecalsDrained = false; // one-shot
        auto shouldDrawHere = [opaqueAlreadyDrained](const CommandPacket* p) -> bool
        {
            if (!p)
                return false;
            if (!opaqueAlreadyDrained)
                return true;
            if (p->GetCommandType() != CommandType::DrawDecal)
                return true; // defensive — pass-through unknown commands
            const auto* dc = p->GetCommandData<DrawDecalCommand>();
            return dc && dc->transparent != 0;
        };
        // `oitProgramOverride`, when valid, is installed on COPIES of the
        // decal packets rather than on the queued ones (issue #1335). In the
        // Deferred path ExecuteOnGBuffer has already replayed this bucket, so
        // its packets are frozen; the copies start out in preparation, get
        // the override, and are frozen by the replay below. The per-draw cost
        // is one packet copy for each transparent decal, on the OIT path only.
        const auto replaySelected = [&](RendererAPI& api, RHI::ResourceHandle oitProgramOverride = {})
        {
            std::vector<const CommandPacket*> selected;
            selected.reserve(m_CommandBucket.GetCommandCount());
            for (const CommandPacket* packet : m_CommandBucket.GetPackets())
            {
                if (!shouldDrawHere(packet))
                    continue;
                if (oitProgramOverride.IsValid() && packet->GetCommandType() == CommandType::DrawDecal)
                {
                    CommandPacket* variant = packet->Clone(*m_Allocator);
                    if (!variant)
                    {
                        OLO_CORE_ERROR("DecalRenderPass: could not copy a decal packet for the OIT variant; the decal is skipped this frame");
                        continue;
                    }
                    variant->GetCommandData<DrawDecalCommand>()->oitProgramOverride = oitProgramOverride;
                    selected.push_back(variant);
                    continue;
                }
                selected.push_back(packet);
            }
            (void)CommandBucket::RecordPackets(api, selected, m_CommandBucket.GetViewState(), CommandBucket::ReplayFamily::Decal);
        };

        if (!m_SceneFramebuffer)
        {
            ResetCommandBucket();
            return;
        }

        // Early out if no decal commands were submitted this frame, or if
        // every queued packet was already drained by ExecuteOnGBuffer (pure
        // opaque deferred scene with no transparent overlays).
        if (m_CommandBucket.GetCommandCount() == 0)
        {
            ResetCommandBucket();
            return;
        }

        bool hasAnyToDraw = false;
        for (const auto* packet : m_CommandBucket.GetPackets())
        {
            if (shouldDrawHere(packet))
            {
                hasAnyToDraw = true;
                break;
            }
        }
        if (!hasAnyToDraw)
        {
            ResetCommandBucket();
            return;
        }

        // The passes before this one bind and unbind GL state directly -- in
        // Deferred, DeferredLightingPass's fullscreen draws, and this pass's own
        // GLStateGuard restores program and VAO on exit -- so the dispatcher's
        // redundant-bind caches no longer describe the context. A decal whose
        // VAO the cache believed bound skipped the bind and drew from VAO 0: an
        // access violation in the NVIDIA driver on the first frame of a
        // transparent decal after a Forward -> Deferred switch. The same fix
        // ForwardOverlayRenderPass carries for #1404.
        CommandDispatch::InvalidateBindingCaches();

        Ref<Framebuffer> oitFramebuffer;
        if (m_OITEnabled && m_SelectedOITFramebuffer.IsValid())
            oitFramebuffer = context.ResolveFramebuffer(m_SelectedOITFramebuffer);

        if (const bool useOIT = m_OITEnabled && oitFramebuffer && m_OITShader; useOIT)
        {
            // Weighted-blended OIT forward-decal path. Decal draws accumulate
            // into the shared graph-owned OIT framebuffer (RGBA16F accum + RG16F revealage) with
            // per-attachment blend funcs; `OITResolveRenderPass` composites
            // the result over the scene FB. Scene depth is still sampled from
            // the scene framebuffer so decal-world-position reconstruction
            // matches opaque geometry.
            Ref<Framebuffer> oitFB = oitFramebuffer;
            oitFB->Bind();

            RenderCommand::SetDepthTest(true);
            RenderCommand::SetDepthFunc(RHI::CompareOp::LessOrEqual);
            RenderCommand::SetDepthMask(false);

            // Stated here for the pass, and re-stated by CommandDispatch::DrawDecal
            // after each packet's own render state (#1417).
            ApplyWeightedBlendedOITBlend(RenderCommand::GetRendererAPI());

            // The Decal_OIT program override rides on the command (instead of
            // a global on CommandDispatch), which keeps the dispatcher
            // stateless and the replay safe. replaySelected installs it on
            // copies, because the queued packets may already be frozen.
            const RHI::ResourceHandle decalOITProgram = m_OITShader->GetRHIHandle();

            // Bind scene depth (for decal projection) — the OIT variant needs
            // the same `u_SceneDepth` at TEX_POSTPROCESS_DEPTH that the
            // forward variant uses.
            // PUBLISH, not bind: this is pass-level state for whatever the
            // command bucket dispatches below, and each of those draws binds its
            // own program. BindTextureOrHeapOffset would fork on whatever program
            // happens to be in flight here — never the decal shaders — so the seam
            // must stage the offset AND issue the bind (issue #691).
            publishSceneInputs();

            m_CommandBucket.SortCommands();
            // The capture records the bucket's prepared packets. The OIT
            // program is a pass-level variant applied to copies at replay, so
            // captured decals show no oitProgramOverride on this path.
            if (capturing)
                captureManager.OnPostSort(m_CommandBucket);
            auto& rendererAPI = RenderCommand::GetRendererAPI();
            replaySelected(rendererAPI, decalOITProgram);

            // Withdraw the per-attachment opinions this path stated — see
            // issue #896: `false` is a standing DISABLE, not a restore.
            RenderCommand::ResetBlendStateForAttachment(0);
            RenderCommand::ResetBlendStateForAttachment(1);
            RenderCommand::SetBlendFunc(RHI::BlendFactor::SrcAlpha, RHI::BlendFactor::OneMinusSrcAlpha);
            context.SetBlendState(false);
            // A packet's per-attachment mask narrowing (#853) outlives the last
            // packet unless something widens it; the global call does (#1417).
            RenderCommand::SetColorMask(true, true, true, true);

            context.SetDepthMask(true);
            RenderCommand::SetDepthFunc(RHI::CompareOp::Less);
            RenderCommand::BackCull();
            CommandDispatch::InvalidateRenderStateCache();

            oitFB->Unbind();

            ResetCommandBucket();
            return;
        }

        m_SceneFramebuffer->Bind();

        // Bind scene depth texture for decal projection (before dispatching commands).
        // Published, not bound — see the OIT variant above.
        publishSceneInputs();

        // Sort and dispatch decal commands through the command bucket
        m_CommandBucket.SortCommands();

        if (capturing)
            captureManager.OnPostSort(m_CommandBucket);

        auto& rendererAPI = RenderCommand::GetRendererAPI();
        replaySelected(rendererAPI);

        // Restore render state after decals. The global colour mask withdraws
        // any per-attachment narrowing the last packet left behind (#1417).
        context.SetDepthMask(true);
        context.SetBlendState(false);
        RenderCommand::SetColorMask(true, true, true, true);
        RenderCommand::SetDepthFunc(RHI::CompareOp::Less);
        RenderCommand::BackCull();
        CommandDispatch::InvalidateRenderStateCache();

        m_SceneFramebuffer->Unbind();

        // Reset bucket for next frame
        ResetCommandBucket();
    }

    Ref<Framebuffer> DecalRenderPass::GetTarget() const
    {
        OLO_PROFILE_FUNCTION();
        // Return the ScenePass framebuffer since that's where we render
        return m_SceneFramebuffer;
    }

    void DecalRenderPass::SetupFramebuffer(u32 width, u32 height)
    {
        OLO_PROFILE_FUNCTION();
        // No own framebuffer — dimensions tracked for consistency
        m_FramebufferSpec.Width = width;
        m_FramebufferSpec.Height = height;
    }

    void DecalRenderPass::ResizeFramebuffer(u32 width, u32 height)
    {
        OLO_PROFILE_FUNCTION();
        m_FramebufferSpec.Width = width;
        m_FramebufferSpec.Height = height;
    }

    void DecalRenderPass::OnReset()
    {
        OLO_PROFILE_FUNCTION();
        // Clear the opaque-drain guard so a graph reset (resize, path switch,
        // hot-reload) doesn't leave it latched to "true" from the previous
        // frame, which would cause ExecuteOnGBuffer to skip all opaque decals.
        m_OpaqueDecalsDrained = false;
        m_SelectedOITFramebuffer = {};
        m_SelectedSceneDepthTexture = {};
        m_SelectedSceneEntityTexture = {};
        // No own framebuffer to reset
    }

    void DecalRenderPass::ExecuteOnGBuffer(Ref<Framebuffer> writeTargetFB,
                                           RHI::ResourceHandle depthTexture)
    {
        OLO_PROFILE_FUNCTION();

        if (!writeTargetFB || !depthTexture.IsValid() || m_CommandBucket.GetCommandCount() == 0)
            return;

        const RHI::ResourceHandle gbufferID = writeTargetFB->GetRHIHandle();
        writeTargetFB->Bind();
        // Same reason as Execute(): the passes before this one bound GL state
        // behind the dispatcher's redundant-bind caches.
        CommandDispatch::InvalidateBindingCaches();

        // Bind the depth attachment of the *depth-sampling* framebuffer
        // (resolved single-sample in MSAA mode) at TEX_POSTPROCESS_DEPTH so
        // the decal fragment shader can reconstruct world positions via
        // plain sampler2D regardless of the write target's sample count.
        // The caller supplies storage independent of the raster depth attachment.
        // Disabling depth writes does not make attachment feedback legal on Vulkan.
        // Published, not bound — see the OIT variant above.
        HeapBinding::PublishTextureOffsetAndBind(ShaderBindingLayout::TEX_POSTPROCESS_DEPTH, depthTexture,
                                                 RHI::HeapSlotLifetime::FrameTransient);
        HeapBinding::FlushOffsets();

        m_CommandBucket.SortCommands();
        // This pass replays through its own per-packet loop below rather than
        // RecordPackets, so it freezes the bucket and brackets the loop itself
        // (issue #1335). Execute() later replays the transparent remainder of
        // the same, now frozen, bucket.
        m_CommandBucket.Freeze();

        auto& rendererAPI = RenderCommand::GetRendererAPI();

        // Manual per-packet dispatch — each DrawDecalCommand::mode selects a
        // different drawbuffer + colorMask configuration so the decal only
        // writes into the intended G-Buffer channels. Arrays are sized to
        // `GBuffer::Count` so RT4 (entity ID) and RT5 (baked GI) stay unwritten
        // during decal rendering — decals must not stamp their own pickability
        // over the underlying mesh's entity ID, nor disturb its baked irradiance.
        // RHI::NoAttachment is the neutral spelling of "this draw slot writes
        // nowhere". It exists precisely for these lists: it is not an attachment
        // index, and both backends need it (GL_NONE / VK_ATTACHMENT_UNUSED).
        constexpr sizet kGBufferCount = static_cast<sizet>(std::to_underlying(GBuffer::Count));
        //
        // RT5 (baked lightmap irradiance, issue #865) is NoAttachment in every
        // decal MODE — a decal changes surface albedo, normal and RMA, none of
        // which alter the baked indirect irradiance already stored for the
        // geometry underneath — but it IS present in `fullDrawBufs`, which is the
        // RESTORE set handed back to later passes, not a decal configuration.
        // The per-mode lists live in DecalGBufferDrawAttachments (RenderCommand.h),
        // which DeferredOpaqueDecalPass also declares its pipelines with.
        static_assert(kDecalGBufferAttachmentCount == kGBufferCount, "one decal draw-map entry per G-Buffer attachment");
        const std::array<u32, kGBufferCount> drawAlbedoOnly = DecalGBufferDrawAttachments(DrawDecalCommand::DecalMode::Albedo);
        const std::array<u32, kGBufferCount> drawNormalOnly = DecalGBufferDrawAttachments(DrawDecalCommand::DecalMode::Normal);
        const std::array<u32, kGBufferCount> drawAlbedoAndNormal = DecalGBufferDrawAttachments(DrawDecalCommand::DecalMode::RMA);
        const std::array<u32, kGBufferCount> drawEmissiveOnly = DecalGBufferDrawAttachments(DrawDecalCommand::DecalMode::Emissive);
        const std::array<u32, kGBufferCount> fullDrawBufs = { 0, 1, 2, 3, 4, 5 };

        bool anyTransparentQueued = false;
        std::vector<const CommandPacket*> opaquePackets;
        opaquePackets.reserve(m_CommandBucket.GetCommandCount());
        for (const CommandPacket* packet : m_CommandBucket.GetPackets())
        {
            if (!packet)
                continue;
            if (packet->GetCommandType() == CommandType::DrawDecal &&
                packet->GetCommandData<DrawDecalCommand>()->transparent != 0)
                anyTransparentQueued = true;
            else
                opaquePackets.push_back(packet);
        }
        // Every mode may select a different subset. Settle all attachment
        // layouts on the primary; the per-item mode cache then changes only
        // routing and channel masks, preserving sorted blend order.
        RenderCommand::SetFramebufferDrawAttachments(gbufferID, fullDrawBufs);
        const auto policy = CommandBucket::EffectiveReplayPolicy(CommandBucket::ReplayFamily::Decal);
        const auto plan = CommandBucket::PlanParallelReplay(opaquePackets, policy);
        const bool replayable = CommandBucket::BeginReplay(opaquePackets);
        const ParallelRegionHint hint{ .Family = policy.Family,
                                       .WorkUnits = static_cast<u32>(opaquePackets.size()),
                                       .MinWorkUnitsToFork = policy.MinPacketsToFork,
                                       .PolicyDecision = plan.Decision };
        RenderCommand::RecordParallelRegion(opaquePackets.empty() || !replayable ? 0u : plan.ItemCount, [&](u32 item)
                                            {
                                          using DecalMode = DrawDecalCommand::DecalMode;
                                          // Sentinel outside the valid enumerator range — forces the first
                                          // packet to reconfigure the draw buffers + masks.
                                          auto currentMode = static_cast<DecalMode>(0xFF);

                                          const sizet begin = opaquePackets.size() * item / plan.ItemCount;
                                          const sizet end = opaquePackets.size() * (item + 1u) / plan.ItemCount;
                                          for (sizet index = begin; index < end; ++index)
                                          {
                                              const auto* packet = opaquePackets[index];
                                              if (!packet)
                                                  continue;

                                              DecalMode packetMode = DecalMode::Albedo;
                                              if (packet->GetCommandType() == CommandType::DrawDecal)
                                              {
                                                  const auto* decalCmd = packet->GetCommandData<DrawDecalCommand>();
                                                  packetMode = decalCmd ? decalCmd->mode : DecalMode::Albedo;
                                              }

                                              if (packetMode != currentMode)
                                              {
                                                  // Emissive mode additively accumulates into RT2.rgb so
                                                  // overlapping emissive decals sum their contributions; all
                                                  // other modes overwrite (the previous value is preserved for
                                                  // channels outside the colour mask).
                                                  const bool wantAdditive = (packetMode == DecalMode::Emissive);
                                                  RenderCommand::SetBlendFuncForAttachment(2, RHI::BlendFactor::One, RHI::BlendFactor::One);
                                                  RenderCommand::SetBlendStateForAttachment(2, wantAdditive);

                                                  switch (packetMode)
                                                  {
                                                      case DecalMode::Normal: // RT1 only, xy writable, zw preserved
                                                          RenderCommand::SetFramebufferDrawAttachments(gbufferID, drawNormalOnly);
                                                          break;
                                                      case DecalMode::RMA: // RT0.a + RT1.zw writable
                                                          RenderCommand::SetFramebufferDrawAttachments(gbufferID, drawAlbedoAndNormal);
                                                          break;
                                                      case DecalMode::Emissive: // RT2.rgb writable, RT2.a (unlit flag) preserved
                                                          RenderCommand::SetFramebufferDrawAttachments(gbufferID, drawEmissiveOnly);
                                                          break;
                                                      case DecalMode::Albedo:
                                                      default: // RT0.rgb writable, RT0.a preserved
                                                          RenderCommand::SetFramebufferDrawAttachments(gbufferID, drawAlbedoOnly);
                                                          break;
                                                  }

                                                  // The mode's per-attachment CHANNEL routing, read out of the
                                                  // one shared table (issue #853). These calls used to be four
                                                  // literal SetColorMaskForAttachment lines per mode inside the
                                                  // switch above; they now come from DecalGBufferChannelMask,
                                                  // which is also what Renderer3D::DrawDecal stamps onto each
                                                  // packet's PODRenderState -- so the masks the pass installs and
                                                  // the masks the draw re-asserts cannot drift apart. Only the
                                                  // four RGBA colour attachments are touched: RT4 is R32I (entity
                                                  // id), where a colour mask is a no-op, and no decal mode's draw
                                                  // map attaches it anyway.
                                                  //
                                                  // Setting them HERE is still load-bearing: it is what a draw
                                                  // that does not route through ApplyPODRenderState would see,
                                                  // and it is the state the pass restores from at the end.
                                                  const u32 modeChannelMask = DecalGBufferChannelMask(packetMode);
                                                  for (u32 rt = 0; rt < 4u; ++rt)
                                                  {
                                                      const u8 channels = GetColorChannelMask(modeChannelMask, rt);
                                                      RenderCommand::SetColorMaskForAttachment(rt, (channels & 0x1u) != 0u,
                                                                                               (channels & 0x2u) != 0u,
                                                                                               (channels & 0x4u) != 0u,
                                                                                               (channels & 0x8u) != 0u);
                                                  }
                                                  currentMode = packetMode;

                                                  // The per-attachment state above bypasses our cached render-state
                                                  // tracking; invalidate so the next dispatched packet
                                                  // re-applies its POD state instead of skipping as a no-op.
                                                  CommandDispatch::InvalidateRenderStateCache();
                                              }

                                              packet->Execute(rendererAPI);
                                          } }, plan.InstanceCapacity, hint);
        if (replayable)
            CommandBucket::EndReplay(opaquePackets);

        RenderCommand::SetDepthMask(true);
        RenderCommand::SetBlendState(false);
        RenderCommand::SetDepthFunc(RHI::CompareOp::Less);
        RenderCommand::BackCull();

        // Restore full colour masks + draw buffers for subsequent passes.
        // Only the RGBA-colour attachments need a colour-mask restore — RT4 is
        // integer (R32I, entity ID) and a per-attachment colour mask is a no-op
        // there (the mask only applies to floating-point / normalised outputs).
        // RT5 (baked GI, RGBA16F) is a colour attachment and IS restored, even
        // though no decal mode masks it: the restore's job is to leave the
        // G-Buffer in the state the next pass expects, not to undo only what this
        // pass touched.
        for (u32 rt = 0; rt < std::to_underlying(GBuffer::Count); ++rt)
        {
            if (rt == std::to_underlying(GBuffer::EntityID))
                continue;
            RenderCommand::SetColorMaskForAttachment(rt, true, true, true, true);
        }
        RenderCommand::SetFramebufferDrawAttachments(gbufferID, fullDrawBufs);

        // Restore RT2 blend state — emissive additive blending leaks into
        // the next pass otherwise (observed as SSAO / GTAO darkening the
        // emissive channel during composite). WITHDRAW the opinion rather than
        // disabling: a standing disable would leak just as far, in the other
        // direction (issue #896).
        RenderCommand::ResetBlendStateForAttachment(2);
        // ...and the FUNC divert that went with it. SetBlendFuncForAttachment
        // above pointed RT2 at One/One, and only a GLOBAL SetBlendFunc takes
        // that back (glBlendFunc overwrites every buffer's func). This path,
        // unlike the OIT one below, had no global func call of its own — so
        // RT2 kept One/One and would have blended additively with it the next
        // time anything enabled blending. Same restore line the OIT path and
        // ParticleRenderPass already use.
        RenderCommand::SetBlendFunc(RHI::BlendFactor::SrcAlpha, RHI::BlendFactor::OneMinusSrcAlpha);

        // The per-attachment mask / blend / draw-buffer calls above bypass the
        // cached render-state tracking; invalidate so the
        // next pass's first packet reapplies its POD state instead of being
        // elided as a no-op against the now-stale cache snapshot.
        CommandDispatch::InvalidateRenderStateCache();

        writeTargetFB->Unbind();

        // If any transparent decals are still queued, preserve the bucket so
        // the graph-scheduled Execute() (running after DeferredLightingPass)
        // can composite them over the lit scene colour. Mark the opaque
        // drain so Execute knows to skip already-rendered opaque packets.
        // Otherwise drain the bucket here — Execute will early-out on empty.
        if (anyTransparentQueued)
        {
            m_OpaqueDecalsDrained = true;
        }
        else
        {
            // Bucket is drained here — the regular graph-scheduled Execute()
            // will observe an empty bucket and no-op this frame.
            ResetCommandBucket();
        }
    }
} // namespace OloEngine
