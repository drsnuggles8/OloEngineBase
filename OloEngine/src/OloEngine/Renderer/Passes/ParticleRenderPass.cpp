#include "OloEnginePCH.h"
#include "OloEngine/Renderer/RGBuilder.h"
#include "OloEngine/Renderer/OITBlendState.h"
#include "OloEngine/Renderer/RGCommandContext.h"
#include "OloEngine/Renderer/Passes/ParticleRenderPass.h"
#include "OloEngine/Particle/ParticleBatchRenderer.h"
#include "OloEngine/Renderer/Renderer.h"

namespace OloEngine
{
    ParticleRenderPass::ParticleRenderPass()
    {
        SetName("ParticleRenderPass");
    }

    void ParticleRenderPass::Setup(RGBuilder& builder, FrameBlackboard& blackboard)
    {
        RenderGraphNode::Setup(builder, blackboard);
        m_SelectedOITFramebuffer = {};
        m_SelectedSceneDepth = {};

        // Draw declarations (#1669): the particle programs, their OIT
        // variants into the shared OIT framebuffer or the plain ones into the
        // scene target. Ahead of the work check (pso-pass-declarations.md rule
        // 11, #1901): a scene's particle systems attach their render callback
        // when they first run, so declared only after it the first particle
        // draw requested its pipeline in that frame and created it on the draw
        // thread.
        if (m_OITEnabled)
        {
            if (blackboard.OIT.OITBuffer.IsValid())
            {
                if (const auto targets = builder.DrawTargetsOf(blackboard.OIT.OITBuffer); targets.has_value())
                    ParticleBatchRenderer::DeclareDraws(builder, *targets, /*oit=*/true);
            }
        }
        else if (blackboard.Scene.SceneColor.IsValid())
        {
            if (const auto targets = builder.DrawTargetsOf(blackboard.Scene.SceneColor); targets.has_value())
                ParticleBatchRenderer::DeclareDraws(builder, *targets, /*oit=*/false);
        }

        if (!HasRenderCallback())
            return;

        // The soft-particle fade depth (see AcquireSceneDepth). The read is
        // what keeps SceneDepthSnapshotPass alive on a frame whose only reader
        // is this pass, so it is declared only while a soft system asks.
        if (m_SceneDepthWanted && blackboard.Scene.SceneDepthSnapshot.IsValid())
        {
            m_SelectedSceneDepth = blackboard.Scene.SceneDepthSnapshot;
            [[maybe_unused]] const auto softDepthRead =
                builder.Read(blackboard.Scene.SceneDepthSnapshot, RGReadUsage::ShaderSample);
        }

        if (m_OITEnabled)
        {
            if (blackboard.Scene.SceneColor.IsValid())
                SetPrimaryInputFramebufferHandle(blackboard.Scene.SceneColor);
            if (blackboard.OIT.OITBuffer.IsValid())
                m_SelectedOITFramebuffer = blackboard.OIT.OITBuffer;
            if (blackboard.OIT.OITDepthAttachment.IsValid())
            {
                [[maybe_unused]] const auto oitDepthRead = builder.Read(blackboard.OIT.OITDepthAttachment, RGReadUsage::RenderTargetRead);
            }
            // Inter-pass RMW into the OIT accum/revealage targets (cleared
            // by OITPreparePass, possibly already written by Decal). Read the
            // prior version for blending, then advertise a renamed output via
            // WriteNewVersion so the validator does not see a same-pass loop.
            constexpr std::string_view particleOITVersionTag = "ParticlePass";
            if (blackboard.OIT.OITAccum.IsValid())
            {
                [[maybe_unused]] const auto oitAccumRead = builder.Read(blackboard.OIT.OITAccum, RGReadUsage::RenderTargetRead);
                [[maybe_unused]] const auto oitAccumNew =
                    builder.WriteNewVersion(blackboard.OIT.OITAccum, RGWriteUsage::RenderTarget, particleOITVersionTag);
            }
            if (blackboard.OIT.OITRevealage.IsValid())
            {
                [[maybe_unused]] const auto oitRevealageRead = builder.Read(blackboard.OIT.OITRevealage, RGReadUsage::RenderTargetRead);
                [[maybe_unused]] const auto oitRevealageNew =
                    builder.WriteNewVersion(blackboard.OIT.OITRevealage, RGWriteUsage::RenderTarget, particleOITVersionTag);
            }

            // Pin OIT writer-chain ordering: OITPreparePass clears the targets,
            // then contributors RMW into them in a chosen order. WB-OIT is
            // mathematically commutative across contributors, so the chain just
            // disambiguates the WAW order (which is registration-order-sensitive
            // without explicit edges). Particle depends on OITPrepare (declared
            // explicitly so the no-Decal case is still pinned) and on the
            // previous OITAccum writer (the earlier contributor, e.g. Decal in
            // OIT mode) discovered via the graph's last-writer tracker.
            if (blackboard.OIT.OITAccum.IsValid() || blackboard.OIT.OITRevealage.IsValid())
                builder.DependsOnPass("OITPreparePass");
            builder.DependsOnPreviousWriter(ResourceNames::OITAccum);
        }
        else if (blackboard.Scene.SceneColor.IsValid())
        {
            // Inter-pass RMW: read the prior SceneColor version, then
            // advertise a renamed output via WriteNewVersion so the
            // validator does not see a same-pass feedback loop.
            // `WriteNewVersion` republishes the base attachment views as
            // versioned siblings; see ForwardOverlayRenderPass for the
            // rationale.
            SetPrimaryInputFramebufferHandle(blackboard.Scene.SceneColor);
            [[maybe_unused]] const auto sceneColorRead = builder.Read(blackboard.Scene.SceneColor, RGReadUsage::RenderTargetRead);
            constexpr std::string_view particleSceneColorVersionTag = "ParticlePass";
            [[maybe_unused]] const auto sceneColorNew =
                builder.WriteNewVersion(blackboard.Scene.SceneColor, RGWriteUsage::RenderTarget, particleSceneColorVersionTag);
            builder.DependsOnPreviousWriter(ResourceNames::SceneColor);
        }
        else
        {
            // No additional handling required.
        }
    }

    void ParticleRenderPass::Init(const FramebufferSpecification& spec)
    {
        OLO_PROFILE_FUNCTION();

        m_FramebufferSpec = spec;
        // No own framebuffer — this pass renders into the ScenePass target
        // (classic) or into the graph-owned OIT framebuffer (WB-OIT path).
    }

    void ParticleRenderPass::Execute(RGCommandContext& context)
    {
        OLO_PROFILE_FUNCTION();

        // Resolve the setup-selected scene framebuffer instead of replaying
        // a blackboard lookup ladder at execute time.
        if (const auto sceneHandle = GetPrimaryInputFramebufferHandle(); sceneHandle.IsValid())
        {
            if (auto resolvedSceneFB = context.ResolveFramebuffer(sceneHandle))
                m_SceneFramebuffer = resolvedSceneFB;
        }

        if (!m_RenderCallback || !m_SceneFramebuffer)
        {
            return;
        }

        m_SceneDepthID = m_SelectedSceneDepth.IsValid() ? context.ResolveTextureHandle(m_SelectedSceneDepth) : RHI::NullResource;
        m_SceneDepthAsked = false;

        Ref<Framebuffer> oitFramebuffer;
        if (m_OITEnabled && m_SelectedOITFramebuffer.IsValid())
            oitFramebuffer = context.ResolveFramebuffer(m_SelectedOITFramebuffer);

        if (const bool useOIT = m_OITEnabled && oitFramebuffer; useOIT)
        {
            // Weighted-blended OIT path. Transparent particles
            // accumulate into the graph-owned OIT target and OITResolveRenderPass composites
            // the result over the scene FB.
            Ref<Framebuffer> oitFB = oitFramebuffer;

            oitFB->Bind();

            context.SetDepthTest(true);
            RenderCommand::SetDepthFunc(RHI::CompareOp::LessOrEqual);
            context.SetDepthMask(false);

            // Per-attachment blend state: accum additive, revealage multiplicative.
            ApplyWeightedBlendedOITBlend(RenderCommand::GetRendererAPI());

            // Particles are CAMERA-FACING quads: their winding is whatever the
            // billboard basis happens to produce, and it is not a statement
            // about facing (issue #1171). This pass never had an opinion on
            // culling, so it inherited the previous pass's — and under Vulkan's
            // flipped clip-space Y the same quad that is front-facing on OpenGL
            // comes out BACK-facing, so every particle in the scene was culled.
            // Nothing warned: the draws were issued, never dropped, and simply
            // produced no fragments. Say it explicitly, and withdraw it below
            // like the blend and depth opinions around it (issue #896).
            //
            // NOT re-enabled afterwards, deliberately: culling is per-draw state
            // that CommandDispatch applies from each packet's own render state,
            // and every other camera-facing-quad pass here (FluidIntermediates,
            // Overdraw, DeferredLighting) disables and leaves it. Re-enabling
            // would impose "culling on" as ambient state on whatever follows,
            // which is not what this pass found.
            RenderCommand::DisableCulling();

            ParticleBatchRenderer::SetOITMode(true);

            m_RenderCallback();

            ParticleBatchRenderer::SetOITMode(false);

            // Restore global blend state so subsequent passes don't inherit
            // the per-attachment WB-OIT factors. WITHDRAW the enables rather
            // than disabling them — a per-attachment opinion outranks the
            // global flag until it is withdrawn (issue #896).
            RenderCommand::ResetBlendStateForAttachment(0);
            RenderCommand::ResetBlendStateForAttachment(1);
            RenderCommand::SetBlendFunc(RHI::BlendFactor::SrcAlpha, RHI::BlendFactor::OneMinusSrcAlpha);
            context.SetBlendState(false);

            RenderCommand::SetDepthFunc(RHI::CompareOp::Less);
            context.SetDepthMask(true);

            oitFB->Unbind();
        }
        else
        {
            // Classic alpha-blended path.
            m_SceneFramebuffer->Bind();

            context.SetDepthTest(true);
            RenderCommand::SetDepthFunc(RHI::CompareOp::LessOrEqual);
            context.SetDepthMask(false);

            // Enable blending only on draw buffer 0 (color).
            // Draw buffer 1 is RED_INTEGER (entity ID); Draw buffer 2 is view-space normals.
            RenderCommand::SetBlendStateForAttachment(0, true);
            RenderCommand::SetBlendStateForAttachment(1, false);
            RenderCommand::SetBlendStateForAttachment(2, false);
            RenderCommand::SetBlendFunc(RHI::BlendFactor::SrcAlpha, RHI::BlendFactor::OneMinusSrcAlpha);

            // Particles are CAMERA-FACING quads: their winding is whatever the
            // billboard basis happens to produce, and it is not a statement
            // about facing (issue #1171). This pass never had an opinion on
            // culling, so it inherited the previous pass's — and under Vulkan's
            // flipped clip-space Y the same quad that is front-facing on OpenGL
            // comes out BACK-facing, so every particle in the scene was culled.
            // Nothing warned: the draws were issued, never dropped, and simply
            // produced no fragments. Say it explicitly, and withdraw it below
            // like the blend and depth opinions around it (issue #896).
            //
            // NOT re-enabled afterwards, deliberately: culling is per-draw state
            // that CommandDispatch applies from each packet's own render state,
            // and every other camera-facing-quad pass here (FluidIntermediates,
            // Overdraw, DeferredLighting) disables and leaves it. Re-enabling
            // would impose "culling on" as ambient state on whatever follows,
            // which is not what this pass found.
            RenderCommand::DisableCulling();

            m_RenderCallback();

            RenderCommand::SetDepthFunc(RHI::CompareOp::Less);
            context.SetDepthMask(true);
            // All three opinions this path stated, withdrawn (issue #896) —
            // attachments 1 and 2 were disabled above and would otherwise stay
            // disabled for the rest of the process.
            RenderCommand::ResetBlendStateForAttachment(0);
            RenderCommand::ResetBlendStateForAttachment(1);
            RenderCommand::ResetBlendStateForAttachment(2);
            context.SetBlendState(false);

            m_SceneFramebuffer->Unbind();
        }

        m_SceneDepthWanted = m_SceneDepthAsked;
        m_SceneDepthID = RHI::NullResource;
        m_RenderCallback = nullptr;
    }

    Ref<Framebuffer> ParticleRenderPass::GetTarget() const
    {
        // Always report the scene FB as our target: OIT composite lands
        // back into the scene FB via OITResolvePass.
        return m_SceneFramebuffer;
    }

    void ParticleRenderPass::SetRenderCallback(RenderCallback callback)
    {
        m_RenderCallback = std::move(callback);
    }

    void ParticleRenderPass::SetupFramebuffer(u32 width, u32 height)
    {
        m_FramebufferSpec.Width = width;
        m_FramebufferSpec.Height = height;
    }

    void ParticleRenderPass::ResizeFramebuffer(u32 width, u32 height)
    {
        m_FramebufferSpec.Width = width;
        m_FramebufferSpec.Height = height;
    }

    void ParticleRenderPass::OnReset()
    {
        m_SelectedOITFramebuffer = {};
        m_SelectedSceneDepth = {};
        m_SceneDepthID = RHI::NullResource;
        m_SceneDepthWanted = false;
        m_SceneDepthAsked = false;
        // No own framebuffer to reset
    }
} // namespace OloEngine
