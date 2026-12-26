#include "OloEnginePCH.h"
#include "OloEngine/Renderer/RenderGraphOutOfBand.h"
#include "OloEngine/Renderer/Passes/DeferredLightingPass.h"
#include "OloEngine/Renderer/Passes/SceneRenderPass.h"
#include "OloEngine/Renderer/HeapBindingSeam.h"

#include "OloEngine/Renderer/Debug/GLStateGuard.h"
#include "OloEngine/Renderer/RGBuilder.h"
#include "OloEngine/Renderer/RGCommandContext.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/Commands/CommandDispatch.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/MountainShadeMap.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"
#include "OloEngine/Renderer/Shader.h"
#include "OloEngine/Renderer/UniformBuffer.h"
#include "OloEngine/Renderer/Shadow/ShadowMap.h"
#include "OloEngine/Renderer/SkinProfileTable.h"
#include "OloEngine/Renderer/SkinLayeredSpecular.h"
#include "OloEngine/Renderer/SkinOralSurface.h"
#include "OloEngine/Renderer/SkinTransmission.h"
#include "OloEngine/Renderer/VirtualGeometry/VirtualMeshRegistry.h"

#include <array>
#include <utility>

namespace OloEngine
{
    // Draw slot 0 -> colour attachment 0, nothing else. Hoisted to file
    // scope so the several blit helpers below share one definition.
    static constexpr std::array<u32, 1> kAttachment0Only = { 0u };
    // The LIGHTING draw's targets: scene colour, plus the skin diffusion
    // hand-off at attachment 4 (issue #1241). Attachments 1..3 (entity IDs, view
    // normals, velocity) are deliberately left out -- the G-Buffer pass already
    // filled them and this fullscreen draw has nothing to say about them.
    //
    // A fragment output's `location` indexes THIS LIST, not the attachment
    // number, which is why DeferredLighting.glsl spells the hand-off as
    // `location = 1` where the forward shaders spell it as `location = 4`.
    static constexpr std::array<u32, 2> kLightingAttachments = { 0u, 4u };

    namespace
    {
        // The dynamic render scale's bounds for a frame drawn into
        // `framebuffer`: (active viewport / storage) per axis, (1, 1) without a
        // render viewport. The lighting draw samples the G-Buffer 1:1, so its
        // texture UV maps to the frame's UV by dividing by these (#1537).
        [[nodiscard]] glm::vec2 RenderScaleBoundsOf(const Framebuffer& framebuffer)
        {
            const auto& spec = framebuffer.GetSpecification();
            if (spec.Width == 0u || spec.Height == 0u)
            {
                return glm::vec2(1.0f);
            }
            return { static_cast<f32>(framebuffer.GetActiveViewportWidth()) / static_cast<f32>(spec.Width),
                     static_cast<f32>(framebuffer.GetActiveViewportHeight()) / static_cast<f32>(spec.Height) };
        }

        // Must match the `DeferredLightingControls` block layout in
        // DeferredLighting.glsl / DeferredLighting_MSAA.glsl.
        struct DeferredControlsData
        {
            glm::vec4 Controls;   // x=EnableIBL, y=EnableProbes, z=IBLIntensity, w=CascadeDebug
            glm::vec4 MSAAParams; // x=SampleCount (float), y=ReSTIR DI, z=ReSTIR GI, w=MaterialDebugView
            // Screen-space AO for the AMBIENT term (issue #1336): x = live, y =
            // strength, z/w = the reconstruction projection's (2,2) / (3,2).
            glm::vec4 ScreenAOParams;
            // x = contact shadows multiply Lights[0]'s visibility here (#1336),
            // yz = the dynamic render scale's bounds (#1537).
            glm::vec4 LightingFlags;

            // THE SKIN PROFILE TABLE (issue #1231), indexed by the three-bit
            // slot the G-Buffer flags lane carries.
            //
            // WHY THE PARAMETERS TRAVEL HERE AND NOT IN THE G-BUFFER. The
            // forward paths read a profile's parameters from the per-material
            // UBO, which a fullscreen lighting pass does not have. Without this
            // table the deferred path would know WHICH profile a pixel names and
            // nothing about it — the exact per-path divergence the issue's third
            // acceptance criterion is about. Seven vec4 is 112 bytes on a UBO
            // that is uploaded once per frame, against a G-Buffer channel that
            // would have cost 4 bytes per pixel.
            //
            //   xyz = SpecularTint, LINEAR Rec.709, unitless [0,1]
            //   w   = SkinEvaluationModel, as a float (exact: it is a small int)
            //
            // A slot nobody claimed stays neutral (tint 1,1,1, model 0), so a
            // stale slot reads as "no profile effect" rather than as garbage.
            std::array<glm::vec4, kMaxSkinProfileSlots> SkinProfileParams{};

            // THE LEAF PROFILE TABLE (issue #1234), indexed by the SAME
            // three-bit slot field — read under MaterialKind::Foliage where the
            // skin table is read under MaterialKind::Skin. Here for exactly the
            // argument the skin table's comment makes above: the lobe's shape is
            // authored per foliage LAYER, and without this the deferred path
            // would know WHICH leaf material a pixel is and nothing about it,
            // which is the per-path divergence #1234's third criterion forbids.
            //
            //   Tint: rgb = tint * strength (FoliageLeafProfileTintLane),
            //         w   = the raw strength
            //   Lobe: x = distortion, y = power, z = wrap, w = env scale
            //
            // An unclaimed slot stays all-zero, and zero strength shades as no
            // transmission — so a stale slot loses the effect rather than
            // acquiring someone else's.
            std::array<glm::vec4, kMaxFoliageLeafSlots> LeafProfileTint{};
            std::array<glm::vec4, kMaxFoliageLeafSlots> LeafProfileLobe{};

            // THE SKIN TRANSMISSION TABLE (issue #1242), indexed by the same
            // three-bit slot as SkinProfileParams above and read under the same
            // MaterialKind::Skin test.
            //
            // A SECOND PAIR OF ARRAYS RATHER THAN WIDENING SkinProfileParams,
            // because that block is a vec4 per slot and these are two more: a
            // vec4[7] cannot grow to a vec4[7][3] in std140 without becoming an
            // array of structs, which the GLSL side would have to mirror
            // exactly. Three parallel arrays indexed by one slot is the shape
            // the leaf table above already uses, for the same reason.
            //
            //   Scatter: xyz = ScatterColor * Strength, w = Anisotropy
            //   Scaling: xyz = Burley scaling d (MILLIMETRES), w = Power
            //
            // An unclaimed slot stays all-zero, and a zero scatter lane makes
            // the transmittance black — so a stale slot loses the effect rather
            // than acquiring someone else's.
            std::array<glm::vec4, kMaxSkinProfileSlots> SkinTransmitScatter{};
            std::array<glm::vec4, kMaxSkinProfileSlots> SkinTransmitScaling{};

            // THE LAYERED SPECULAR TABLE (issue #1243), a third tenant of the
            // same three-bit slot, packed by SkinSpecularLane — the SAME
            // function the forward path's submission packs the material UBO's
            // lane with, so the two paths are handed identical bytes.
            //
            //   x = LobeMix (w)              y = LobeRoughnessScale (s)
            //   z = NormalVarianceStrength   w = 0, reserved
            //
            // ONLY x AND y ARE READ ON THIS PATH, and z is carried anyway rather
            // than dropped. The variance filter runs where the NORMAL is built —
            // in the G-Buffer writer — so by the time this pass reads the table
            // z has already been spent and the filtered roughness is sitting in
            // the G-Buffer. Shipping the same four numbers to both places keeps
            // ONE packing function, and a lane that meant different things in
            // the two tables is exactly the trap this arrangement avoids.
            //
            // An unclaimed slot stays all-zero, which is one lobe and no
            // filtering — so a stale slot loses the effect rather than
            // acquiring someone else's.
            std::array<glm::vec4, kMaxSkinProfileSlots> SkinSpecularLobe{};

            // THE ORAL SURFACE TABLE (issue #1245), a fourth tenant of the same
            // three-bit slot, packed by SkinOralLane — the SAME function the
            // forward path's submission packs the material UBO's lane with.
            //
            //   x = CoatStrength   y = CoatRoughness
            //   z = CoatF0 (derived from CoatIor)   w = CavityOcclusion
            //
            // ALL FOUR ARE READ ON THIS PATH, unlike the lane above: the coat is
            // a LIGHTING-time term (it is a second BRDF, not a property of the
            // surface normal) and the cavity weight gates the transmitted lobe,
            // which is also evaluated here. So this table is the only route the
            // deferred path has to either of them.
            //
            // An unclaimed slot stays all-zero, which is dry with the
            // transmitted term untouched — so a stale slot loses the effect
            // rather than acquiring someone else's wetness.
            std::array<glm::vec4, kMaxSkinProfileSlots> SkinOralLane{};
        };
        static_assert(kMaxFoliageLeafSlots == kMaxSkinProfileSlots,
                      "The leaf profile table and the skin profile table are two tenants of ONE three-bit "
                      "G-Buffer field; if their slot counts ever differ, the field can no longer name both.");
        static_assert(sizeof(DeferredControlsData) % 16 == 0,
                      "DeferredControlsData must be 16-byte aligned for std140");
        static_assert(sizeof(DeferredControlsData) == 64 + kMaxSkinProfileSlots * 16 +
                                                          kMaxFoliageLeafSlots * 32 +
                                                          kMaxSkinProfileSlots * 32 +
                                                          kMaxSkinProfileSlots * 16 +
                                                          kMaxSkinProfileSlots * 16,
                      "DeferredControlsData no longer matches the DeferredLightingControls block in "
                      "DeferredLighting.glsl / DeferredLighting_MSAA.glsl");

        // The skin profile table's share of the controls block (#1396): every per-slot
        // array the deferred path's skin shading reads. The leaf tables are not skin.
        constexpr u64 kSkinProfileTableBytes =
            sizeof(DeferredControlsData::SkinProfileParams) + sizeof(DeferredControlsData::SkinTransmitScatter) +
            sizeof(DeferredControlsData::SkinTransmitScaling) + sizeof(DeferredControlsData::SkinSpecularLobe) +
            sizeof(DeferredControlsData::SkinOralLane);
    } // namespace

    glm::vec4 DeferredLightingPass::AmbientLadderControls()
    {
        const bool iblAvailable = Renderer3D::GetGlobalIrradianceMapHandle().IsValid() &&
                                  Renderer3D::GetGlobalPrefilterMapHandle().IsValid() &&
                                  Renderer3D::GetGlobalBRDFLutMapHandle().IsValid();
        // Light-probe toggle mirrors RendererSettings::Deferred.EnableLightProbes.
        // Runtime IBL strength multiplier: the global scalar set via
        // Renderer3D::SetGlobalIBL(), so the ImGui slider reaches the deferred
        // path (before, it was pinned at 1.0 and only forward draws honoured it).
        return { iblAvailable ? 1.0f : 0.0f,
                 Renderer3D::GetRendererSettings().Deferred.EnableLightProbes ? 1.0f : 0.0f,
                 Renderer3D::GetGlobalIBLIntensity(), 0.0f };
    }

    DeferredLightingPass::DeferredLightingPass()
    {
        SetName("DeferredLightingPass");
    }

    void DeferredLightingPass::AppendDeclarationInputs(RGDeclarationKey& key) const
    {
        key.Add(static_cast<bool>(m_GBuffer));
        key.Add(m_PerSampleLighting);
        key.Add(m_DebugChannel);
        key.Add(m_GBuffer ? m_GBuffer->GetSampleCount() : 0u);
        key.Add(static_cast<bool>(m_ShaderMSAA));
    }

    void DeferredLightingPass::Setup(RGBuilder& builder, FrameBlackboard& blackboard)
    {
        RenderGraphNode::Setup(builder, blackboard);

        m_SelectedInputs = {};
        m_UseMSAAShading = false;

        if (!m_GBuffer)
            return;

        // Even per-sample lighting copies resolved depth and entity IDs into
        // SceneColor below. These reads retain the final resolve without AO.
        if (blackboard.GBuffer.ResolvedFramebuffer.IsValid())
        {
            [[maybe_unused]] const auto handover =
                builder.Read(blackboard.GBuffer.ResolvedFramebuffer, RGReadUsage::TransferSource);
            if (m_DebugChannel != 0u)
            {
                [[maybe_unused]] const auto debug =
                    builder.Read(blackboard.GBuffer.ResolvedFramebuffer, RGReadUsage::ShaderSample);
            }
        }

        // CPU / engine-slot state it binds rather than reads through the
        // graph (#1331): the Forward+ cluster lists ScenePass culled, and the
        // DDGI probe volume.
        builder.ConsumePublication(RGOutOfBandBoundaries::ForwardPlusLightClusters);
        builder.ReadOutOfBand(RGOutOfBandBoundaries::DDGIProbeVolume);

        m_UseMSAAShading = m_PerSampleLighting && m_GBuffer->GetSampleCount() > 1u && static_cast<bool>(m_ShaderMSAA);
        if (m_UseMSAAShading)
        {
            m_SelectedInputs.GBufferAlbedo = blackboard.GBuffer.GBufferAlbedoMS;
            m_SelectedInputs.GBufferNormal = blackboard.GBuffer.GBufferNormalMS;
            m_SelectedInputs.GBufferEmissive = blackboard.GBuffer.GBufferEmissiveMS;
            m_SelectedInputs.SceneDepth = blackboard.GBuffer.SceneDepthMS;
            m_SelectedInputs.Velocity = blackboard.GBuffer.VelocityMS;
            m_SelectedInputs.GBufferBakedGI = blackboard.GBuffer.GBufferBakedGIMS;
        }
        else
        {
            m_SelectedInputs.GBufferAlbedo = blackboard.GBuffer.GBufferAlbedo;
            m_SelectedInputs.GBufferNormal = blackboard.GBuffer.GBufferNormal;
            m_SelectedInputs.GBufferEmissive = blackboard.GBuffer.GBufferEmissive;
            m_SelectedInputs.SceneDepth = blackboard.Scene.SceneDepth;
            m_SelectedInputs.Velocity = blackboard.GBuffer.Velocity;
            m_SelectedInputs.GBufferBakedGI = blackboard.GBuffer.GBufferBakedGI;
        }

        if (m_SelectedInputs.GBufferAlbedo.IsValid())
        {
            [[maybe_unused]] const auto gbufferAlbedoRead = builder.Read(m_SelectedInputs.GBufferAlbedo, RGReadUsage::ShaderSample);
        }
        if (m_SelectedInputs.GBufferNormal.IsValid())
        {
            [[maybe_unused]] const auto gbufferNormalRead = builder.Read(m_SelectedInputs.GBufferNormal, RGReadUsage::ShaderSample);
        }
        if (m_SelectedInputs.GBufferEmissive.IsValid())
        {
            [[maybe_unused]] const auto gbufferEmissiveRead = builder.Read(m_SelectedInputs.GBufferEmissive, RGReadUsage::ShaderSample);
        }
        if (m_SelectedInputs.SceneDepth.IsValid())
        {
            [[maybe_unused]] const auto sceneDepthRead = builder.Read(m_SelectedInputs.SceneDepth, RGReadUsage::ShaderSample);
        }
        if (m_SelectedInputs.Velocity.IsValid())
        {
            [[maybe_unused]] const auto velocityRead = builder.Read(m_SelectedInputs.Velocity, RGReadUsage::ShaderSample);
        }
        if (m_SelectedInputs.GBufferBakedGI.IsValid())
        {
            [[maybe_unused]] const auto bakedGIRead = builder.Read(m_SelectedInputs.GBufferBakedGI, RGReadUsage::ShaderSample);
        }

        // Raw-depth views alias the array storage tracked via the handles below,
        // so they need no separate Read()/barrier — just carry the GL ids.
        m_SelectedInputs.RayTracedShadowMask = {};
        m_SelectedInputs.ReSTIRDIRadiance = {};
        m_SelectedInputs.ReSTIRGIRadiance = {};
        m_SelectedInputs.UsesReSTIRPT = false;
        m_SelectedInputs.ShadowMapCSMRawID = blackboard.Shadows.ShadowMapCSMRawID;
        m_SelectedInputs.ShadowMapAtlasRawID = blackboard.Shadows.ShadowMapAtlasRawID;
        if (blackboard.Shadows.ShadowMapCSM.IsValid())
        {
            m_SelectedInputs.ShadowMapCSM = blackboard.Shadows.ShadowMapCSM;
            [[maybe_unused]] const auto shadowCSMRead = builder.Read(blackboard.Shadows.ShadowMapCSM, RGReadUsage::ShaderSample);
        }
        if (blackboard.Shadows.ShadowMapAtlas.IsValid())
        {
            m_SelectedInputs.ShadowMapAtlas = blackboard.Shadows.ShadowMapAtlas;
            [[maybe_unused]] const auto shadowAtlasRead = builder.Read(blackboard.Shadows.ShadowMapAtlas, RGReadUsage::ShaderSample);
        }
        if (blackboard.Shadows.RayTracedShadowMaskTexture.IsValid())
        {
            m_SelectedInputs.RayTracedShadowMask = blackboard.Shadows.RayTracedShadowMaskTexture;
            [[maybe_unused]] const auto rtShadowRead =
                builder.Read(blackboard.Shadows.RayTracedShadowMaskTexture, RGReadUsage::ShaderSample);
        }
        if (blackboard.Lighting.ReSTIRDIRadianceTexture.IsValid())
        {
            m_SelectedInputs.ReSTIRDIRadiance = blackboard.Lighting.ReSTIRDIRadianceTexture;
            [[maybe_unused]] const auto restirRead =
                builder.Read(blackboard.Lighting.ReSTIRDIRadianceTexture, RGReadUsage::ShaderSample);
        }
        if (blackboard.Lighting.ReSTIRPTRadianceTexture.IsValid())
        {
            m_SelectedInputs.ReSTIRGIRadiance = blackboard.Lighting.ReSTIRPTRadianceTexture;
            m_SelectedInputs.UsesReSTIRPT = true;
            builder.Read(blackboard.Lighting.ReSTIRPTRadianceTexture, RGReadUsage::ShaderSample);
        }
        else if (blackboard.Lighting.ReSTIRGIRadianceTexture.IsValid())
        {
            m_SelectedInputs.ReSTIRGIRadiance = blackboard.Lighting.ReSTIRGIRadianceTexture;
            [[maybe_unused]] const auto restirGIRead =
                builder.Read(blackboard.Lighting.ReSTIRGIRadianceTexture, RGReadUsage::ShaderSample);
        }
        if (blackboard.AO.AOBuffer.IsValid())
        {
            m_SelectedInputs.AOBuffer = blackboard.AO.AOBuffer;
            [[maybe_unused]] const auto aoRead = builder.Read(blackboard.AO.AOBuffer, RGReadUsage::ShaderSample);
        }
        if (blackboard.IBL.IrradianceMap.IsValid())
        {
            m_SelectedInputs.IrradianceMap = blackboard.IBL.IrradianceMap;
            [[maybe_unused]] const auto irradianceRead = builder.Read(blackboard.IBL.IrradianceMap, RGReadUsage::ShaderSample);
        }
        if (blackboard.IBL.PrefilterMap.IsValid())
        {
            m_SelectedInputs.PrefilterMap = blackboard.IBL.PrefilterMap;
            [[maybe_unused]] const auto prefilterRead = builder.Read(blackboard.IBL.PrefilterMap, RGReadUsage::ShaderSample);
        }
        if (blackboard.IBL.BrdfLut.IsValid())
        {
            m_SelectedInputs.BrdfLut = blackboard.IBL.BrdfLut;
            [[maybe_unused]] const auto brdfRead = builder.Read(blackboard.IBL.BrdfLut, RGReadUsage::ShaderSample);
        }

        if (blackboard.Scene.SceneColor.IsValid())
        {
            SetPrimaryInputFramebufferHandle(blackboard.Scene.SceneColor);
            builder.Write(blackboard.Scene.SceneColor, RGWriteUsage::RenderTarget);
            // Draw declarations (#1669): lighting shader (plain and MSAA, chosen at Execute time) into the scene colour target (draw buffers 0u, 4u); the virtual debug overlay (0u) once loaded.
            if (const auto targets = builder.DrawTargetsOf(blackboard.Scene.SceneColor))
            {
                builder.DeclareDraw(targets->WithDrawBuffers({ 0u, 4u }), m_Shader);
                builder.DeclareDraw(targets->WithDrawBuffers({ 0u, 4u }), m_ShaderMSAA);
                // The debug views this pass draws instead of, or over, the lit
                // frame. Their shaders are loaded here, when the view is on,
                // so that they can be declared: a shader first created inside
                // Execute would be drawn before anything could request it.
                // Keyed on the debug mode alone, which is a declaration input
                // (VirtualGeometryPass); the viewport toggle is not one.
                if (VirtualMeshRegistry::Get().GetDebugMode() != VirtualDebugMode::Off && !m_VirtualDebugOverlay)
                {
                    m_VirtualDebugOverlay = Shader::Create("assets/shaders/VirtualDebugOverlay.glsl");
                }
                builder.DeclareDraw(targets->WithDrawBuffers({ 0u }), m_VirtualDebugOverlay);
                if (m_DebugChannel != 0u && m_ScenePass)
                    builder.DeclareDraw(targets->WithDrawBuffers({ 0u }), m_ScenePass->EnsureGBufferDebugShader(m_DebugChannel));
            }
        }

        // The reflection tiers' input (issue #1325), written by a second draw of
        // the same shading body. Declared only when a tier above probe/IBL runs.
        if (blackboard.Post.IndirectSpecular.IsValid())
        {
            m_SelectedInputs.IndirectSpecular = blackboard.Post.IndirectSpecular;
            builder.Write(blackboard.Post.IndirectSpecular, RGWriteUsage::RenderTarget);
            // Draw declarations (#1669): indirect-specular shader (plain and MSAA) into the indirect-specular target (draw buffers 0u, 1u).
            if (const auto targets = builder.DrawTargetsOf(blackboard.Post.IndirectSpecular))
            {
                builder.DeclareDraw(targets->WithDrawBuffers({ 0u, 1u }), m_IndirectSpecularShader);
                builder.DeclareDraw(targets->WithDrawBuffers({ 0u, 1u }), m_IndirectSpecularShaderMSAA);
            }
        }
    }

    void DeferredLightingPass::Init(const FramebufferSpecification& spec)
    {
        OLO_PROFILE_FUNCTION();

        m_FramebufferSpec = spec;
        m_Shader = Shader::Create("assets/shaders/DeferredLighting.glsl");
        m_ShaderMSAA = Shader::Create("assets/shaders/DeferredLighting_MSAA.glsl");
        m_IndirectSpecularShader = Shader::Create("assets/shaders/DeferredIndirectSpecular.glsl");
        m_IndirectSpecularShaderMSAA = Shader::Create("assets/shaders/DeferredIndirectSpecular_MSAA.glsl");
        m_ControlsUBO = UniformBuffer::Create(sizeof(DeferredControlsData),
                                              ShaderBindingLayout::UBO_DEFERRED_LIGHTING, "DeferredLightingControls");

        // The skin profile table's row in the renderer memory report (#1396). It is a slice
        // of the controls UBO, so its bytes are inside that buffer's own booking: an alias
        // row, never capacity of its own. Demanded when this pass filled the table with at
        // least one assigned skin slot in the current or the previous physical frame: a
        // stamp that ages, because a pass the graph stops running (a path switch) never
        // runs again to clear a flag, and the pending path setting can differ from the
        // path the graph ran.
        m_MemoryReporter = RendererMemoryReporterHandle([this](TArray<MemoryCapacityRow>& rows)
                                                        {
            MemoryCapacityRow row;
            row.Owner = "SkinProfileTable";
            row.Category = "Deferred profile table (a slice of the DeferredLightingControls UBO)";
            row.Lifetime = MemoryLifetime::Persistent;
            row.Source = MemorySizeSource::FormatEstimate;
            const u64 bytes = m_ControlsUBO ? kSkinProfileTableBytes : 0u;
            const u64 serial = Renderer3D::GetPhysicalFrameSerial();
            const bool inUse = m_SkinTableFillSerial != 0u && m_SkinTableFillSerial + 1u >= serial;
            row.CapacityBytes = bytes;
            row.ActiveDemandBytes = inUse ? bytes : 0u;
            row.AliasSavingsBytes = bytes;
            rows.Add(std::move(row)); });

        OLO_CORE_INFO("DeferredLightingPass: Initialized ({}x{}); writes into scene FB color[0]",
                      spec.Width, spec.Height);
    }

    void DeferredLightingPass::Execute(RGCommandContext& context)
    {
        OLO_PROFILE_FUNCTION();

        // Resolve the setup-selected scene framebuffer instead of replaying
        // a blackboard lookup ladder at execute time.
        if (const auto sceneHandle = GetPrimaryInputFramebufferHandle(); sceneHandle.IsValid())
        {
            if (auto resolvedSceneFB = context.ResolveFramebuffer(sceneHandle))
                m_SceneFramebuffer = resolvedSceneFB;
        }

        // THE REFLECTION TIERS' INPUT STARTS AT ZERO (issue #1325), before any
        // early return below. It is a transient the tiers read whenever it is
        // declared, and an unwritten one holds whatever the pool last put there;
        // zero is S = W = 0, which makes every tier pass the colour through. The
        // draw near the end overwrites it when this pass gets that far.
        Ref<Framebuffer> indirectSpecularTarget;
        if (m_SelectedInputs.IndirectSpecular.IsValid())
        {
            indirectSpecularTarget = context.ResolveFramebuffer(m_SelectedInputs.IndirectSpecular);
            if (indirectSpecularTarget)
            {
                indirectSpecularTarget->ClearAttachment(0, glm::vec4(0.0f));
                indirectSpecularTarget->ClearAttachment(1, glm::vec4(0.0f));
            }
        }

        // Only runs when registered in the graph, which `Renderer3D::
        // ConfigureRenderGraph` does solely for RenderingPath::Deferred.
        // The guards here are for genuine invalid states (shader load
        // failure, G-Buffer not yet lazily created, explicit debug-channel
        // override bypassing lighting) — not for path selection.
        if (m_DebugChannel != 0u)
        {
            if (m_ScenePass)
                m_ScenePass->BlitGBufferDebug(m_DebugChannel);
            return;
        }
        if (!m_Shader || !m_GBuffer || !m_SceneFramebuffer || !m_ControlsUBO)
            return;

        // Silent guard: kept in scope (rather than removed) so future leak
        // hunts can flip the policy back to Log/Restore and rerun without
        // touching the pass. Policy::Ignore is correct here because every
        // critical state field the guard tracks is explicitly restored
        // below (FBO/draw-buffers/depth/blend/cull/polygon) and the pass
        // unbinds its shader + VAO at exit, so the only "mutations" the
        // guard would otherwise diff are the unbinds themselves (entry
        // VAO != 0). Per-slot texture / UBO bindings are intentionally
        // left as-is — downstream passes set their own.
        GLStateGuard guard("DeferredLightingPass", GLStateGuard::Policy::Ignore);

        m_SceneFramebuffer->Bind();

        const u32 w = m_GBuffer->GetWidth();
        const u32 h = m_GBuffer->GetHeight();
        context.SetViewport(0, 0, w, h);

        const RHI::ResourceHandle sceneFBID = m_SceneFramebuffer->GetRHIHandle();

        // Count color attachments on the scene FB from its specification so
        // the full-layout restore below is exact regardless of the configured
        // attachment set (TAA velocity RT3 may or may not be present).
        const auto& sceneSpec = m_SceneFramebuffer->GetSpecification();
        u32 sceneColorAttachmentCount = 0;
        for (const auto& att : sceneSpec.Attachments.Attachments)
        {
            const bool isDepth = (att.TextureFormat == FramebufferTextureFormat::DEPTH24STENCIL8 ||
                                  att.TextureFormat == FramebufferTextureFormat::DEPTH_COMPONENT32F);
            if (!isDepth && att.TextureFormat != FramebufferTextureFormat::None)
                ++sceneColorAttachmentCount;
        }

        RenderCommand::SetFramebufferDrawAttachments(sceneFBID, kLightingAttachments);
        // EVERY attachment writable, through the GLOBAL setter, which also
        // resets per-attachment masks. The G-Buffer bucket can end on a draw
        // whose render state narrows the mask to attachment 0 (the debug line
        // and skeleton draws, colorAttachmentWriteMask = 0x01), and the
        // indexed masks it leaves outlive the pass. This draw's second output,
        // the diffusion hand-off in attachment 4, then reached nothing: skin
        // had no deferred diffusion and snow no deferred blur whenever such a
        // draw came last (issue #1451).
        RenderCommand::SetColorMask(true, true, true, true);

        context.SetDepthTest(false);
        context.SetDepthMask(false);
        context.SetBlendState(false);
        // CULLING OFF, like every other fullscreen pass -- and it is not
        // cosmetic (issue #1002). This pass used to set the cull FACE only,
        // leaving whatever enable the last geometry pass recorded standing,
        // and on Vulkan that silently removed the whole draw: the deferred
        // lighting output reached no render target at all and the viewport
        // showed the AO buffer over the clear colour.
        //
        // The fullscreen triangle writes NDC directly. Every OTHER triangle in
        // the frame reaches clip space through the Vulkan projection seam,
        // which NEGATES clip y -- and VulkanPipelineBuilder::FlushDynamicState
        // maps the recorded GL winding to the SAME VkFrontFace precisely
        // because that negation and Vulkan's y-down framebuffer compose to
        // identity for such geometry. An NDC-passthrough triangle gets only
        // the y-down half of that pair, so its apparent winding is the
        // OPPOSITE of every projected mesh's: measured 2026-09-01, the shared
        // fullscreen triangle is front-facing on GL under glFrontFace(GL_CCW)
        // and back-facing on Vulkan under VK_FRONT_FACE_COUNTER_CLOCKWISE.
        // Neither backend is wrong; the two conventions simply cannot both be
        // served by one winding, so a fullscreen draw must not be face-culled
        // at all. Pinned by the culling-enabled arm of
        // VulkanPassSuite.DeferredLightingShadesAKnownGBufferAndBlitsEntityIds.
        RenderCommand::DisableCulling();

        const u32 sampleCount = m_GBuffer->GetSampleCount();
        const bool useMSAAShading = m_UseMSAAShading;
        auto& forwardPlus = Renderer3D::GetForwardPlus();
        const auto va = MeshPrimitives::GetFullscreenTriangle();

        // ONE BINDING SEQUENCE, RUN FOR EACH PROGRAM THAT SHADES THE G-BUFFER:
        // the lighting itself, and the reflection tiers' input below (issue
        // #1325). The heap seam stages offsets against the program bound when
        // they are staged, so the second program gets the whole sequence again
        // rather than a flush of the first one's.
        const auto shadeGBuffer = [&](const Ref<Shader>& shader) -> bool
        {
            shader->Bind();

            CommandDispatch::BindSceneResources();

            // Clustered Forward+ light lists (issue #435): BindSceneResources just
            // uploaded the disabled-UBO baseline, and ScenePass unbound the cluster
            // SSBOs after the G-Buffer pass — so without this re-bind the deferred
            // lighting shader's `fplusActive` gate reads 0 and every local light
            // falls back to the 256-cap MultiLight UBO loop. Re-bind so the
            // deferred lighting draw consumes the same per-cluster lists as the
            // forward paths (this was silently dead in the 2D-tile era).
            //
            // Unconditional: on an inactive frame BindForShading still publishes the
            // buffers (the lighting shader declares them) and the UBO keeps
            // fplusActive at 0 — see TiledForwardPlus.cpp.
            forwardPlus.BindForShading();

            // Distance-impostor reflection probes (issue #705): re-publish the
            // probe arrays + UBO + cluster-mask SSBO for the fullscreen lighting
            // draw — the same re-bind rationale as the Forward+ lists above
            // (BindSceneResources / intermediate passes may have disturbed the
            // binding points since ScenePass published them).
            Renderer3D::GetReflectionProbes().BindForShading();

            // Shade between mountains (issue #2173): its slot number is also the fluid
            // composite's, so this pass binds it for itself.
            MountainShadeMap::BindForShading();

            // Upload per-frame controls — IBL enable + intensity + cascade-debug
            // flag. Light-probe toggle mirrors RendererSettings::Deferred
            // .EnableLightProbes: Scene::OnUpdateRender always uploads the
            // LightProbeVolume UBO + SH SSBO every frame (a "disabled" UBO is
            // uploaded when no active volume exists), so the shader can safely
            // sample whenever this flag is on. When off, the shader falls back
            // to the global IBL cubemap.
            DeferredControlsData controls{};
            const glm::vec4 ladderControls = AmbientLadderControls();
            const bool iblAvailable = ladderControls.x > 0.5f;
            controls.Controls.x = ladderControls.x;
            controls.Controls.y = ladderControls.y;
            controls.Controls.z = ladderControls.z;
            // Cascade-debug visualization flag mirrors ShadowMap::SetCascadeDebugEnabled,
            // which is the single source of truth across forward and deferred paths.
            controls.Controls.w = Renderer3D::GetShadowMap().IsCascadeDebugEnabled() ? 1.0f : 0.0f;
            controls.MSAAParams.x = static_cast<f32>(useMSAAShading ? sampleCount : 1u);
            // The ReSTIR DI tier's "I answer for the direct term" lane (issue
            // #1140). Raised only when the pass actually produced a radiance target
            // this frame, so a tier that stood down for ANY reason — no RT device,
            // an empty TLAS, too few lights — leaves the clustered loop running by
            // construction rather than by remembering to clear a flag. The shader
            // additionally tests the target's alpha per pixel, which is what covers
            // sky and unlit pixels inside a live frame.
            controls.MSAAParams.y = m_SelectedInputs.ReSTIRDIRadiance.IsValid() ? 1.0f : 0.0f;
            // The ReSTIR GI tier's "I answer for the indirect diffuse term" lane
            // (issue #1169), on exactly the terms the DI lane above states: raised
            // only when the pass actually produced a radiance target this frame, so a
            // tier that stood down for ANY reason leaves the ambient ladder running by
            // construction rather than by remembering to clear a flag. The shader
            // additionally tests the target's alpha per pixel, which covers sky and
            // unlit pixels inside a live frame.
            controls.MSAAParams.z = m_SelectedInputs.ReSTIRGIRadiance.IsValid() ? (m_SelectedInputs.UsesReSTIRPT ? 2.0f : 1.0f) : 0.0f;
            // Material debug view (issue #1231) — which of the four separated
            // outputs replaces the composite. 0 (None) is the normal frame.
            controls.MSAAParams.w = static_cast<f32>(std::to_underlying(m_MaterialDebugView));
            // Screen-space AO for the ambient term (issue #1336). Raised only when
            // RenderPipeline handed the AO buffer to this pass AND the graph
            // actually produced one, so a technique that did not run leaves the
            // ambient unoccluded by construction — never multiplied by a stale or
            // zeroed transient.
            const bool screenAOLive = m_ScreenAOToAmbient && m_SelectedInputs.AOBuffer.IsValid();
            controls.ScreenAOParams = glm::vec4(screenAOLive ? 1.0f : 0.0f, m_ScreenAOIntensity, m_ScreenAOProjA,
                                                m_ScreenAOProjB);
            // Contact shadows for the primary directional light (issue #1336) —
            // raised only with the UBO the march reads actually in hand.
            const bool contactShadowLive = m_ContactShadowInLighting && m_ContactShadowUBO;
            // yz = the dynamic render scale's bounds (#1537): the G-Buffer was
            // drawn into its [0, bounds) corner, so screen UVs map to the frame
            // through them (include/RenderScaleBounds.glsl).
            const glm::vec2 renderBounds = m_GBuffer ? RenderScaleBoundsOf(*m_GBuffer->GetFramebuffer()) : glm::vec2(1.0f);
            controls.LightingFlags =
                glm::vec4(contactShadowLive ? 1.0f : 0.0f, renderBounds.x, renderBounds.y, 0.0f);
            if (contactShadowLive)
                m_ContactShadowUBO->Bind();

            // The skin profile table. Filled from the SAME SkinProfileTable that
            // assigned the slots the G-Buffer wrote, so the two cannot disagree
            // about what slot N means, and filled EVERY frame so a profile edited in
            // the editor reaches the deferred path on the next one.
            {
                const SkinProfileTable& profiles = Renderer3D::GetSkinProfileTable();
                // The memory report's demand stamp (#1396): this frame shaded with skin slots.
                m_SkinTableFillSerial = profiles.GetAssignedSlotCount() > 0u ? Renderer3D::GetPhysicalFrameSerial() : 0u;
                for (u32 slot = 0; slot < kMaxSkinProfileSlots; ++slot)
                {
                    const SkinProfileParameters parameters = profiles.GetParametersForSlot(slot);
                    controls.SkinProfileParams[slot] = glm::vec4(parameters.SpecularTint,
                                                                 static_cast<f32>(std::to_underlying(parameters.EvaluationModel)));
                    // The transmission lanes (issue #1242), packed by the SAME two
                    // functions the forward path's submission uses — so the two
                    // paths hand include/SkinTransmission.glsl identical numbers for
                    // the same profile, by construction rather than by review.
                    //
                    // Packed for EVERY slot regardless of transport version, unlike
                    // the forward path which skips them below version 2. The version
                    // test on this path lives in the SHADER (it reads the version out
                    // of SkinProfileParams[slot].w), so zeroing them here would put
                    // the same decision in two places and let them disagree.
                    controls.SkinTransmitScatter[slot] = SkinTransmissionScatterLane(parameters);
                    controls.SkinTransmitScaling[slot] = SkinTransmissionScalingLane(parameters);
                    // The layered specular lane (issue #1243), packed for EVERY slot
                    // regardless of transport version for the reason the two above
                    // are: the version test on this path lives in the SHADER, which
                    // reads the version out of SkinProfileParams[slot].w, and zeroing
                    // the lane here as well would put one decision in two places.
                    controls.SkinSpecularLobe[slot] = SkinSpecularLane(parameters);
                    // The oral surface lane (issue #1245), packed for EVERY slot
                    // regardless of transport version for the reason the three
                    // above are: the version test on this path lives in the SHADER,
                    // which reads the version out of SkinProfileParams[slot].w, and
                    // zeroing the lane here as well would put one decision in two
                    // places and let them disagree.
                    controls.SkinOralLane[slot] = SkinOralLane(parameters);
                    // NO OCULAR LANE HERE, AND THAT IS THE POINT (issue #1244).
                    // The cornea, the iris and the tear line resolve in the
                    // MATERIAL stage — PBR_GBuffer{,_Skinned}.glsl writes an albedo
                    // and a normal that already have the refraction in them — so
                    // this pass is handed a finished G-Buffer and needs none of the
                    // twelve ocular numbers. Stated rather than left as an absence,
                    // because "the fourth table is missing" is otherwise
                    // indistinguishable from the fourth table having been forgotten,
                    // which is exactly the shape of the #1288 lane bug.
                }
            }

            // The leaf profile table (issue #1234). Filled from the SAME
            // FoliageLeafProfileTable that assigned the slots the foliage G-Buffer
            // writer wrote, and filled EVERY frame, for the two reasons the skin
            // table above states: the two sides cannot disagree about what slot N
            // means, and a value dragged in the foliage inspector reaches this pass
            // on the next frame.
            {
                const FoliageLeafProfileTable& leafProfiles = Renderer3D::GetFoliageLeafProfileTable();
                for (u32 slot = 0; slot < kMaxFoliageLeafSlots; ++slot)
                {
                    const FoliageLeafProfile profile = leafProfiles.GetProfileForSlot(slot);
                    controls.LeafProfileTint[slot] = FoliageLeafProfileTintLane(profile);
                    controls.LeafProfileLobe[slot] = FoliageLeafProfileLobeLane(profile);
                }
            }
            m_ControlsUBO->SetData(&controls, sizeof(controls));
            m_ControlsUBO->Bind();

            // G-Buffer samplers (slots 43-47 + 69). Setup already chose the canonical
            // handle family (MSAA vs resolved); Execute only resolves those chosen
            // handles. When a chosen handle resolves to 0 (headless / unit-test /
            // when not in deferred path), fall back to raw `m_GBuffer` accessors
            // that match the setup-selected family.
            //
            // Defensive: if any required attachment ID is zero we bail before
            // issuing the fullscreen draw. A zero ID means the G-Buffer was
            // constructed but a format/attachment was dropped (e.g. velocity RT
            // disabled in a non-TAA configuration). Binding 0 to a sampler
            // reads undefined data, which on NVIDIA surfaces as random black
            // pixels and on AMD as driver crashes.
            const auto resolveSelectedTexture = [&context](RGTextureHandle handle,
                                                           RHI::ResourceHandle fallback) -> RHI::ResourceHandle
            {
                RHI::ResourceHandle id{};
                if (handle.IsValid())
                    id = context.ResolveTextureHandle(handle);
                if (!id.IsValid())
                    id = fallback;
                return id;
            };

            const RHI::ResourceHandle albedoID = resolveSelectedTexture(
                m_SelectedInputs.GBufferAlbedo,
                useMSAAShading ? m_GBuffer->GetMSColorAttachmentHandle(GBuffer::Albedo)
                               : m_GBuffer->GetColorAttachmentHandle(GBuffer::Albedo));
            const RHI::ResourceHandle normalID = resolveSelectedTexture(
                m_SelectedInputs.GBufferNormal,
                useMSAAShading ? m_GBuffer->GetMSColorAttachmentHandle(GBuffer::Normal)
                               : m_GBuffer->GetColorAttachmentHandle(GBuffer::Normal));
            const RHI::ResourceHandle emissiveID = resolveSelectedTexture(
                m_SelectedInputs.GBufferEmissive,
                useMSAAShading ? m_GBuffer->GetMSColorAttachmentHandle(GBuffer::Emissive)
                               : m_GBuffer->GetColorAttachmentHandle(GBuffer::Emissive));
            const RHI::ResourceHandle velocityID = resolveSelectedTexture(
                m_SelectedInputs.Velocity,
                useMSAAShading ? m_GBuffer->GetMSColorAttachmentHandle(GBuffer::Velocity)
                               : m_GBuffer->GetColorAttachmentHandle(GBuffer::Velocity));
            const RHI::ResourceHandle bakedGIID = resolveSelectedTexture(
                m_SelectedInputs.GBufferBakedGI,
                useMSAAShading ? m_GBuffer->GetMSColorAttachmentHandle(GBuffer::BakedGI)
                               : m_GBuffer->GetColorAttachmentHandle(GBuffer::BakedGI));
            const RHI::ResourceHandle depthID = resolveSelectedTexture(
                m_SelectedInputs.SceneDepth,
                useMSAAShading ? m_GBuffer->GetMSDepthAttachmentHandle()
                               : m_GBuffer->GetDepthAttachmentHandle());
            if (!albedoID.IsValid() || !normalID.IsValid() || !emissiveID.IsValid() || !depthID.IsValid())
            {
                OLO_CORE_ERROR("DeferredLightingPass: required G-Buffer attachment missing (albedo={}, normal={}, emissive={}, depth={}) - aborting lighting",
                               albedoID, normalID, emissiveID, depthID);
                return false;
            }
            context.BindTextureOrHeapOffset(ShaderBindingLayout::TEX_GBUFFER_ALBEDO, albedoID, RHI::HeapSlotLifetime::FrameTransient);
            context.BindTextureOrHeapOffset(ShaderBindingLayout::TEX_GBUFFER_NORMAL, normalID, RHI::HeapSlotLifetime::FrameTransient);
            context.BindTextureOrHeapOffset(ShaderBindingLayout::TEX_GBUFFER_EMISSIVE, emissiveID, RHI::HeapSlotLifetime::FrameTransient);
            // Velocity RT is optional (skipped outside TAA-enabled configs);
            // the fragment shader already handles a zero bind as "no motion".
            context.BindTextureOrHeapOffset(ShaderBindingLayout::TEX_GBUFFER_VELOCITY, velocityID, RHI::HeapSlotLifetime::FrameTransient);
            context.BindTextureOrHeapOffset(ShaderBindingLayout::TEX_GBUFFER_DEPTH, depthID, RHI::HeapSlotLifetime::FrameTransient);
            // Baked-GI RT (issue #865). Like velocity this is bound unconditionally:
            // a zero bind reads as coverage 0, which is exactly "no baked GI here" and
            // drops the lighting pass onto the probe/IBL rungs it used before the bake
            // existed.
            context.BindTextureOrHeapOffset(ShaderBindingLayout::TEX_GBUFFER_BAKEDGI, bakedGIID, RHI::HeapSlotLifetime::FrameTransient);

            // IBL — resolve through the graph from the setup-stored handles.
            // The graph imports these textures (see RenderPipeline::PopulateBlackboard),
            // so the resolved ID is identical to Renderer3D::GetGlobal*MapID() but the
            // bind now goes through the graph's resolve path for consistency with the
            // rest of the pass and future barrier / transition / debug-capture
            // infrastructure. The shader branches on DeferredControls.iblAvailable.
            if (iblAvailable)
            {
                const RHI::ResourceHandle irradianceID = m_SelectedInputs.IrradianceMap.IsValid()
                                                             ? context.ResolveTextureHandle(m_SelectedInputs.IrradianceMap)
                                                             : RHI::NullResource;
                const RHI::ResourceHandle prefilterID = m_SelectedInputs.PrefilterMap.IsValid()
                                                            ? context.ResolveTextureHandle(m_SelectedInputs.PrefilterMap)
                                                            : RHI::NullResource;
                const RHI::ResourceHandle brdfLutID = m_SelectedInputs.BrdfLut.IsValid()
                                                          ? context.ResolveTextureHandle(m_SelectedInputs.BrdfLut)
                                                          : RHI::NullResource;
                context.BindTextureOrHeapOffset(ShaderBindingLayout::TEX_USER_0, irradianceID, RHI::HeapSlotLifetime::FrameTransient);
                context.BindTextureOrHeapOffset(ShaderBindingLayout::TEX_USER_1, prefilterID, RHI::HeapSlotLifetime::FrameTransient);
                context.BindTextureOrHeapOffset(ShaderBindingLayout::TEX_USER_2, brdfLutID, RHI::HeapSlotLifetime::FrameTransient);
            }

            // Shadow maps — resolve through the graph from setup-stored handles.
            // The Forward shader expects these in the same slots so binding 6 (shadow
            // matrices UBO) carries compatible data either path.
            // Bind 1x1 placeholder shadow textures of the correct target type
            // when no real shadow map is available — the shader's
            // u_*ShadowEnabled flags still prevent sampling, but some drivers
            // validate the bound target against the sampler type at draw time.
            const RHI::ResourceHandle csmShadowID = m_SelectedInputs.ShadowMapCSM.IsValid()
                                                        ? context.ResolveTextureHandle(m_SelectedInputs.ShadowMapCSM)
                                                        : ShadowMap::GetCSMPlaceholderHandle();
            const RHI::ResourceHandle atlasShadowID = m_SelectedInputs.ShadowMapAtlas.IsValid()
                                                          ? context.ResolveTextureHandle(m_SelectedInputs.ShadowMapAtlas)
                                                          : ShadowMap::GetAtlasPlaceholderHandle();
            // Comparison sampler — see HeapBinding::ShadowDepthSampler. The seam's
            // default carries Compare = Never, which mints a compare-DISABLED
            // descriptor and makes every `sampler2DArrayShadow` read of it undefined.
            // Virtual Shadow Maps (issue #702). Publishes the globals block, the page
            // table and the physical pool for include/VirtualShadowSampling.glsl.
            // Called unconditionally: when VSM is inactive it uploads a DISABLED
            // globals block, which is what lets the shader carry one runtime branch
            // instead of needing a second variant. It must precede the pass's
            // FlushHeapOffsets so the offset it stages is published with the rest.
            Renderer3D::GetShadowMap().GetVirtualShadowMap().BindForSampling();

            const RHI::SamplerDesc shadowSampler = HeapBinding::ShadowDepthSampler(true);
            context.BindTextureOrHeapOffset(ShaderBindingLayout::TEX_SHADOW, csmShadowID,
                                            RHI::HeapSlotLifetime::FrameTransient, shadowSampler,
                                            RHI::NullSamplerKind::Texture2DArrayShadow);
            context.BindTextureOrHeapOffset(ShaderBindingLayout::TEX_SHADOW_ATLAS, atlasShadowID,
                                            RHI::HeapSlotLifetime::FrameTransient, shadowSampler,
                                            RHI::NullSamplerKind::Texture2DArrayShadow);
            // Ray-traced shadow mask (issue #1056). Bound to a WHITE 1x1 when the
            // pass did not produce one, never left unbound: a dangling sampler is
            // undefined behaviour rather than a zero read, and white is "fully lit",
            // so even if the routing lanes were somehow on with no mask the frame
            // would be unshadowed rather than black. The routing in the ShadowData
            // block — not this binding — is what decides whether it is sampled.
            const RHI::ResourceHandle rayTracedShadowMaskID =
                m_SelectedInputs.RayTracedShadowMask.IsValid()
                    ? context.ResolveTextureHandle(m_SelectedInputs.RayTracedShadowMask)
                    : (Renderer3D::GetWhiteTexture() ? Renderer3D::GetWhiteTexture()->GetRHIHandle()
                                                     : RHI::ResourceHandle{});
            context.BindTextureOrHeapOffset(ShaderBindingLayout::TEX_RAY_TRACED_SHADOW, rayTracedShadowMaskID,
                                            RHI::HeapSlotLifetime::FrameTransient);

            // ReSTIR DI's resolved direct lighting (issue #1140). Bound to the
            // white placeholder when the tier stood down, the same stand-in the mask
            // above uses, and for the same narrow reason: a dangling sampler is
            // undefined behaviour, not a zero read.
            //
            // WHITE IS NOT A SAFE VALUE HERE and that is worth stating rather than
            // trusting: its alpha is 1, so if it were ever sampled the shader would
            // read it as "the tier produced full white direct lighting". What stops
            // that is the ORDER of the two guards in oloReSTIRDIDirectLighting — the
            // MSAAParams.y lane is tested FIRST and is raised only when this handle
            // is valid, so the placeholder is never reached by a sample. The
            // per-pixel alpha test is the second guard and covers sky and unlit
            // pixels inside a live frame.
            const RHI::ResourceHandle restirRadianceID =
                m_SelectedInputs.ReSTIRDIRadiance.IsValid()
                    ? context.ResolveTextureHandle(m_SelectedInputs.ReSTIRDIRadiance)
                    : (Renderer3D::GetWhiteTexture() ? Renderer3D::GetWhiteTexture()->GetRHIHandle()
                                                     : RHI::ResourceHandle{});
            context.BindTextureOrHeapOffset(ShaderBindingLayout::TEX_RESTIR_DI_RADIANCE, restirRadianceID,
                                            RHI::HeapSlotLifetime::FrameTransient);

            // Screen-space AO (issue #1336), for the ambient term. White when not
            // live — ScreenAOParams.x is what gates the read, so the placeholder is
            // never multiplied in; it exists so the declared sampler cannot dangle.
            const RHI::ResourceHandle screenAOID =
                (screenAOLive)
                    ? context.ResolveTextureHandle(m_SelectedInputs.AOBuffer)
                    : (Renderer3D::GetWhiteTexture() ? Renderer3D::GetWhiteTexture()->GetRHIHandle()
                                                     : RHI::ResourceHandle{});
            context.BindTextureOrHeapOffset(ShaderBindingLayout::TEX_SSAO, screenAOID, RHI::HeapSlotLifetime::FrameTransient);

            // ReSTIR GI's resolved indirect diffuse (issue #1169), on the same terms
            // and with the same caveat: the white placeholder's alpha is 1, so if it
            // were ever sampled the shader would read it as "the tier produced full
            // white indirect light". What stops that is the ORDER of the two guards in
            // oloReSTIRGIIndirectDiffuse — the MSAAParams.z lane is tested FIRST and is
            // raised only when this handle is valid, so the placeholder is never
            // reached by a sample.
            const RHI::ResourceHandle restirGIRadianceID =
                m_SelectedInputs.ReSTIRGIRadiance.IsValid()
                    ? context.ResolveTextureHandle(m_SelectedInputs.ReSTIRGIRadiance)
                    : (Renderer3D::GetWhiteTexture() ? Renderer3D::GetWhiteTexture()->GetRHIHandle()
                                                     : RHI::ResourceHandle{});
            context.BindTextureOrHeapOffset(ShaderBindingLayout::TEX_RESTIR_GI_RADIANCE, restirGIRadianceID,
                                            RHI::HeapSlotLifetime::FrameTransient);

            // Comparison-OFF raw-depth views for the PCSS blocker search (plain
            // sampler2DArray). Fall back to the raw placeholder so the declared
            // sampler always has a valid same-type binding.
            const RHI::ResourceHandle csmRawID = m_SelectedInputs.ShadowMapCSMRawID.IsValid()
                                                     ? m_SelectedInputs.ShadowMapCSMRawID
                                                     : ShadowMap::GetCSMRawPlaceholderHandle();
            const RHI::ResourceHandle atlasRawID = m_SelectedInputs.ShadowMapAtlasRawID.IsValid()
                                                       ? m_SelectedInputs.ShadowMapAtlasRawID
                                                       : ShadowMap::GetAtlasRawPlaceholderHandle();
            // THE RAW VIEWS NEED THEIR OWN SAMPLER, not the seam's default. Comparison
            // is off — that is what makes them raw — but the rest of the state still has
            // to match what the texture OBJECT carries, which is what the slot path
            // samples with: ClampToBorder with an opaque-white border and no mip
            // filtering (OpenGLTexture2DArray sets exactly that for a depth array). The
            // seam's default SamplerDesc{} is ClampToEdge with mip filtering on, so a
            // converted shader read outside the cascade returned the edge texel instead
            // of 'lit' — the same parity break the comparison samplers had before
            // HeapBinding::ShadowDepthSampler existed (issue #691).
            const RHI::SamplerDesc rawShadowSampler = HeapBinding::ShadowDepthSampler(false);
            context.BindTextureOrHeapOffset(ShaderBindingLayout::TEX_SHADOW_CSM_RAW, csmRawID,
                                            RHI::HeapSlotLifetime::FrameTransient, rawShadowSampler,
                                            RHI::NullSamplerKind::Texture2DArray);
            context.BindTextureOrHeapOffset(ShaderBindingLayout::TEX_SHADOW_ATLAS_RAW, atlasRawID,
                                            RHI::HeapSlotLifetime::FrameTransient, rawShadowSampler,
                                            RHI::NullSamplerKind::Texture2DArray);

            va->Bind();
            context.FlushHeapOffsets();
            context.DrawIndexed(va);
            return true;
        };
        if (!shadeGBuffer(useMSAAShading ? m_ShaderMSAA : m_Shader))
            return;

        // THE REFLECTION TIERS' INPUT (issue #1325): the indirect specular term
        // the draw above composed into scene colour, and its BRDF weight, into
        // their own target -- the same shading body with only those two
        // outputs, so a tier replaces exactly the term that is in the colour.
        // Declared only when RT reflections or SSR run this frame.
        if (m_SelectedInputs.IndirectSpecular.IsValid())
        {
            const Ref<Shader>& specularShader =
                useMSAAShading ? m_IndirectSpecularShaderMSAA : m_IndirectSpecularShader;
            if (specularShader && indirectSpecularTarget)
            {
                indirectSpecularTarget->Bind();
                context.SetViewport(0, 0, w, h);
                constexpr std::array<u32, 2> kSpecularAttachments{ 0u, 1u };
                RenderCommand::SetDrawBuffers(kSpecularAttachments);
                RenderCommand::SetColorMask(true, true, true, true);
                (void)shadeGBuffer(specularShader);
                m_SceneFramebuffer->Bind();
                context.SetViewport(0, 0, w, h);
            }
            else if (!m_ReportedMissingIndirectSpecular)
            {
                // Not silent: the tiers read the zeros the target was cleared to
                // and pass the colour through, so say why the reflections vanished.
                m_ReportedMissingIndirectSpecular = true;
                OLO_CORE_ERROR("DeferredLightingPass: the reflection tiers' indirect specular input was declared "
                               "but cannot be written (shader={}, target={}); RT reflections and SSR pass the "
                               "colour through",
                               static_cast<bool>(specularShader), static_cast<bool>(indirectSpecularTarget));
            }
        }

        forwardPlus.UnbindAfterShading();

        // Restore the full multi-attachment draw-buffer list so later passes
        // writing into RT1 (normal) / RT2 (emissive) / RT3 (velocity) target
        // the correct attachments. Build the list dynamically from the scene
        // FB spec so removing e.g. the velocity RT doesn't leave dangling
        // GL_COLOR_ATTACHMENT3 entries.
        if (sceneColorAttachmentCount > 0)
        {
            RenderCommand::RestoreAllFramebufferDrawAttachments(sceneFBID, sceneColorAttachmentCount);
        }

        context.SetDepthTest(true);
        context.SetDepthMask(true);

        // Copy G-Buffer depth into the scene framebuffer so every downstream
        // pass (ForwardOverlayPass, FoliagePass, WaterPass, SSAO, GTAO,
        // ParticlePass for soft-particle fade, PostProcess fog/DoF/MB) sees
        // the same depth values deferred geometry wrote. Without this the
        // scene FB depth attachment remains at whatever clear value it had
        // and downstream depth tests/samples are meaningless in Deferred.
        if (auto const& samplingFB = m_GBuffer->GetSamplingFramebuffer())
        {
            const RHI::ResourceHandle samplingFBID = samplingFB->GetRHIHandle();
            RenderCommand::BlitFramebuffer(
                samplingFBID, sceneFBID,
                0, 0, static_cast<i32>(w), static_cast<i32>(h),
                0, 0, static_cast<i32>(w), static_cast<i32>(h),
                RHI::BlitAspect::Depth, RHI::Filter::Nearest);

            // Copy the G-Buffer's per-pixel entity-ID attachment (RT4) into
            // the scene FB's entity-ID attachment (RT1). The forward path
            // writes entity IDs directly into Scene FB RT1 during ScenePass;
            // the deferred path's PBR shaders write into the G-Buffer
            // instead, so without this blit SelectionOutline (and the
            // viewport's pixel-picking readback) sees only the cleared
            // sentinel (-1) and selection never seeds.
            //
            // glBlitFramebuffer copies "the currently-selected colour
            // attachment", which `glNamedFramebufferReadBuffer` /
            // `glNamedFramebufferDrawBuffer` redirect. Integer attachments
            // require GL_NEAREST (per the GL 4.6 spec); MSAA → single-
            // sample resolution takes sample 0, which is correct for
            // discrete entity IDs.
            RenderCommand::SetFramebufferReadAttachment(samplingFBID, static_cast<u32>(std::to_underlying(GBuffer::EntityID)));
            RenderCommand::SetFramebufferDrawAttachments(sceneFBID, std::array<u32, 1>{ 1u });
            RenderCommand::BlitFramebuffer(
                samplingFBID, sceneFBID,
                0, 0, static_cast<i32>(w), static_cast<i32>(h),
                0, 0, static_cast<i32>(w), static_cast<i32>(h),
                RHI::BlitAspect::Color, RHI::Filter::Nearest);

            // Restore the scene FB's draw-buffer set so the following
            // ForwardOverlayPass write-RT0-RT2 path still sees its intended
            // targets (it sets its own draw buffers but expects all
            // attachments to be available on bind).
            if (sceneColorAttachmentCount > 0)
            {
                RenderCommand::RestoreAllFramebufferDrawAttachments(sceneFBID, sceneColorAttachmentCount);
            }
        }

        // Virtualized-geometry debug view (issue #629). Composited HERE, after the lighting
        // draw, because anything drawn before it is overwritten by it.
        BlitVirtualGeometryDebugOverlay();

        m_SceneFramebuffer->Unbind();

        // Unbind the fullscreen-triangle VAO and the deferred-lighting shader
        // so downstream passes see a clean slate. The GLStateGuard would
        // otherwise restore both via ApplyCore() — explicit clears here keep
        // the safety net pristine so it surfaces only genuine regressions.
        RenderCommand::BindVertexArrayRaw(RHI::NullResource);
        RenderCommand::BindShaderProgram(RHI::NullResource);
    }

    void DeferredLightingPass::BlitVirtualGeometryDebugOverlay()
    {
        OLO_PROFILE_FUNCTION();

        const auto& settings = Renderer3D::GetRendererSettings();
        if (!settings.VirtualDebugToViewport || !m_SceneFramebuffer)
        {
            return;
        }

        auto& registry = VirtualMeshRegistry::Get();
        if (registry.GetDebugMode() == VirtualDebugMode::Off)
        {
            return;
        }

        const RHI::ResourceHandle debugTexID = registry.GetDebugColorTexture();
        if (!debugTexID.IsValid())
        {
            return;
        }

        // The debug image is sized to the G-Buffer. If the viewport resized this frame and the
        // debug target has not caught up yet, skip rather than sample a mismatched texture —
        // the overlay is a diagnostic, and a diagnostic that lies for one frame is worse than
        // one that is briefly absent. texelFetch (not a sampler) means the dimensions must
        // actually agree, not merely be filterable.
        if (m_GBuffer && (registry.GetDebugWidth() != m_GBuffer->GetWidth() ||
                          registry.GetDebugHeight() != m_GBuffer->GetHeight()))
        {
            return;
        }

        if (!m_VirtualDebugOverlay)
        {
            m_VirtualDebugOverlay = Shader::Create("assets/shaders/VirtualDebugOverlay.glsl");
        }
        if (!m_VirtualDebugOverlay)
        {
            return;
        }

        GLStateGuard guard("DeferredLightingPass::VirtualDebugOverlay", GLStateGuard::Policy::Restore);

        // Scene colour only (RT0). The scene FB also carries entity-id / normals attachments;
        // writing the overlay into those would corrupt mouse picking with cluster-hash colours.
        const RHI::ResourceHandle sceneFBID = m_SceneFramebuffer->GetRHIHandle();
        RenderCommand::SetFramebufferDrawAttachments(sceneFBID, kAttachment0Only);

        RenderCommand::SetViewport(0, 0, m_SceneFramebuffer->GetSpecification().Width,
                                   m_SceneFramebuffer->GetSpecification().Height);
        RenderCommand::SetDepthTest(false);
        RenderCommand::SetDepthMask(false);
        RenderCommand::SetBlendState(false); // the shader discards; it does not blend

        m_VirtualDebugOverlay->Bind();
        // Slot 0 is the engine's documented pass-local fullscreen-input slot (see
        // ShaderBindingLayout::IsKnownTextureBinding) — no material is bound during this draw.
        HeapBinding::BindTextureOrOffset(ShaderBindingLayout::TEX_DIFFUSE, debugTexID,
                                         RHI::HeapSlotLifetime::FrameTransient);

        auto va = MeshPrimitives::GetFullscreenTriangle();
        va->Bind();
        HeapBinding::FlushOffsets();
        RenderCommand::DrawIndexed(va);

        // Restore the scene FB's full draw-buffer set — ForwardOverlayPass runs next and
        // expects every attachment to be available on bind (same contract as the lighting
        // draw's own restore above).
        const auto& spec = m_SceneFramebuffer->GetSpecification();
        u32 colorCount = 0;
        for (const auto& att : spec.Attachments.Attachments)
        {
            const bool isDepth = (att.TextureFormat == FramebufferTextureFormat::DEPTH24STENCIL8 ||
                                  att.TextureFormat == FramebufferTextureFormat::DEPTH_COMPONENT32F);
            if (!isDepth && att.TextureFormat != FramebufferTextureFormat::None)
                ++colorCount;
        }
        if (colorCount > 0)
        {
            RenderCommand::RestoreAllFramebufferDrawAttachments(sceneFBID, colorCount);
        }

        RenderCommand::BindVertexArrayRaw(RHI::NullResource);
        RenderCommand::BindShaderProgram(RHI::NullResource);
    }

    Ref<Framebuffer> DeferredLightingPass::GetTarget() const
    {
        // The pass writes into the externally-owned scene framebuffer; no
        // target of its own to expose.
        return m_SceneFramebuffer;
    }

    void DeferredLightingPass::SetupFramebuffer(u32 width, u32 height)
    {
        m_FramebufferSpec.Width = width;
        m_FramebufferSpec.Height = height;
    }

    void DeferredLightingPass::ResizeFramebuffer(u32 width, u32 height)
    {
        m_FramebufferSpec.Width = width;
        m_FramebufferSpec.Height = height;
    }

    void DeferredLightingPass::OnReset()
    {
        m_SelectedInputs = {};
        m_UseMSAAShading = false;
    }
} // namespace OloEngine
