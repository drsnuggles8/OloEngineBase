#pragma once

#include "OloEngine/Renderer/FrameGraphDeclarationConfig.h"
#include "OloEngine/Renderer/RHI/RHITypes.h"
#include "OloEngine/Renderer/ResourceHandle.h"

#include <array>

namespace OloEngine
{
    // @brief Typed per-frame blackboard for canonical RenderGraph resource handles.
    //
    // `RenderPipeline::PopulateBlackboard(...)` populates this at frame start
    // by declaring graph-owned transients, declaring frame-local resources
    // with explicit external backing, and importing long-lived external
    // resources or prior-frame histories, then storing the returned typed
    // handles here.
    //
    // Passes that need to declare resources by slot read handles from the
    // blackboard (e.g. `board.Scene.SceneColor`, `board.Post.BloomColor`) and
    // pass them to `DeclareRead`/`DeclareWrite` instead of using raw string
    // constants directly.
    //
    // Layout
    // ------
    // Fields are grouped into per-subsystem nested slot structs. Each pass
    // reads/writes only the slots it cares about, so adding a new pass means
    // adding a field to the relevant slot struct(s) only — the central
    // FrameBlackboard layout never needs to change.
    //
    //  - Scene    (`SceneSlot`)            — outputs from SceneRenderPass
    //  - GBuffer  (`GBufferSlot`)          — deferred G-Buffer attachments (+ MSAA companions)
    //  - AO       (`AOSlot`)               — the shared AO producer/consumer surface
    //  - Scratch  (`ScratchSlot`)          — graph-internal transients (SSAO, JFA, Bloom mips,
    //                                        GTAO denoise/edge, HZB, water refraction,
    //                                        fluid refraction, fog half-res, clouds half-res)
    //  - Shadows  (`ShadowSlot`)           — CSM + the unified shadow atlas (spot & point
    //                                        entries share one texture, issue #435)
    //  - Post     (`PostProcessSlot`)      — post-process chain framebuffers + attachment views
    //  - OIT      (`OITSlot`)              — weighted-blended OIT MRT buffers
    //  - Temporal (`TemporalHistorySlot`)  — imported prior-frame histories (TAA, clouds; the
    //                                        fog history lives in VolumetricFogPass's own volume)
    //  - IBL      (`IBLSlot`)              — global imported IBL textures
    //
    // Unset handles (IsValid() == false) mean the resource is not available in
    // the current frame — passes must guard against this when consuming optional
    // resources (e.g. AO when no AO technique is enabled).
    struct FrameBlackboard
    {
        // Cross-subsystem static dimensions. These describe maximum capacities
        // of fixed-size arrays nested inside ShadowSlot / ScratchSlot and are
        // referenced by passes and pipeline code without going through any
        // particular slot.
        static constexpr u32 MaxHZBMipViews = 16u;
        static constexpr u32 MaxShadowMapCascades = 4u;

        // The configuration this blackboard was populated from, and the only
        // place a pass's Setup() should read a pipeline-level choice (the path,
        // the AO technique the graph was built for) from (issue #1333). It is
        // captured once per frame, it is part of the declaration key by
        // construction, and it survives with the cached build it produced, so
        // Setup() can never see a different configuration than the one the
        // cache was keyed on. Reading the live setting instead is how a
        // declaration goes stale.
        FrameGraphDeclarationConfig Config;

        // -----------------------------------------------------------------------
        // Scene outputs (produced by SceneRenderPass / GBuffer fill)
        // -----------------------------------------------------------------------
        struct SceneSlot
        {
            RGFramebufferHandle SceneColor;    // HDR scene framebuffer (RGBA16F + editor/depth MRT attachments)
            RGTextureHandle SceneColorTexture; // Live SceneColor RT0 attachment view
            RGTextureHandle SceneEntityID;     // Live SceneColor RT1 entity-ID attachment view
            RGTextureHandle SceneViewNormals;  // Live SceneColor RT2 view-space normals attachment view
            // Live SceneColor RT4 (issue #1241): the diffuse half of a skin
            // pixel's lighting plus the identity of the profile that should
            // blur it. Written by every lit pass, read by SkinDiffusionPass.
            RGTextureHandle SkinDiffuse;
            RGTextureHandle SceneDepthAttachment; // Live SceneColor depth attachment view
            // The semantic scene depth and AO/deferred normals. On the forward
            // paths they are attachment views of SceneColor -- its depth and RT2
            // -- so a consumer sees every write the graph ordered before it, and
            // nothing copies them (issue #1332). On Deferred they are the
            // G-Buffer's attachment views, or MSAA resolve views over them.
            RGTextureHandle SceneDepth;
            RGTextureHandle SceneNormals;
            // Which space SceneNormals is encoded in, because the two paths differ:
            // the FORWARD scene shader writes VIEW-space normals
            // (PBR_MultiLight.glsl: octEncode(mat3(u_View) * N)) and SceneNormals is
            // that attachment, whereas the DEFERRED G-Buffer
            // stores WORLD-space normals. Consumers that convert to view space must
            // check this or they double-transform on one path — which is exactly
            // what made GTAO shade every surface fully occluded in forward, with
            // the artefact swimming as the camera turned (issue #438 follow-up).
            bool SceneNormalsAreViewSpace = false;
            // Forward paths with screen-space AO only (issue #1452): the
            // prepass depth, copied once, read by every forward shader's
            // ambient AO upsample. See ResourceNames::ForwardAODepth.
            RGTextureHandle ForwardAODepth;
            // Copies for the passes that sample an attachment while drawing into
            // SceneColor (decals, water): see ResourceNames::SceneDepthSnapshot.
            // SceneDepthSnapshot == SceneDepth on Deferred.
            RGTextureHandle SceneDepthSnapshot;
            // Copies made immediately before the affected writer, on every
            // path: writable Vulkan depth attachments cannot also be sampled.
            RGTextureHandle FluidSceneDepthSnapshot;
            RGTextureHandle GroomSceneDepthSnapshot;
            RGTextureHandle GroomSceneEntitySnapshot;
            // The entity IDs before the first decal, for a mark that covers its ground alone.
            RGTextureHandle DecalSceneEntitySnapshot;
            RGFramebufferHandle GroomWaterSurface;
            RGTextureHandle GroomWaterSurfaceDepth;
            RGTextureHandle DiffusionDepthSnapshot;
            RGTextureHandle DiffusionHandoffSnapshot;
            RGTextureHandle SceneViewNormalsSnapshot;
            // The velocity AFTER every writer (#1552): what the temporal
            // resolves and the late post-process read (TAA, motion blur, FSR2,
            // the depth/velocity upscale). SceneColor RT3 on every path; on
            // the forward paths the same handle as GBuffer.Velocity, on
            // Deferred seeded with the G-Buffer's by SceneVelocitySeedPass
            // before the forward passes draw their own motion into it. The
            // passes that run before those (SSR, SSGI, ReSTIR, RT shadows)
            // keep GBuffer.Velocity, the opaque scene's.
            RGTextureHandle SceneVelocity;
        };

        // -----------------------------------------------------------------------
        // G-Buffer (deferred rendering path only)
        // -----------------------------------------------------------------------
        // Layout matches GBuffer::AttachmentIndex:
        //   RT0 Albedo   (RGBA8)  — albedo.rgb + metallic.a
        //   RT1 Normal   (RGBA16F)— octahedral normal + roughness + AO
        //   RT2 Emissive (RGBA16F)— emissive HDR (+ unlit flag in .a)
        //   RT3 Velocity (RGBA16F)— velocity (rg) + coverage (b) + profile (a), via `Velocity`.
        //   RT5 BakedGI  (RGBA16F)— baked lightmap irradiance E + coverage (#865)
        //
        // Multisample companions are populated only when
        // `GBuffer::GetSampleCount() > 1`. These are graph-owned multisample
        // texture handles (`GL_TEXTURE_2D_MULTISAMPLE`) published post-decal
        // from the live GBuffer attachments. The canonical single-sample
        // handles above become explicit multisample-resolve views over these
        // sources, while consumers that need per-sample shading — today only
        // `DeferredLightingPass` — read these multisample handles directly and
        // still fall back to `GBuffer::GetMSColorAttachmentID()` for headless /
        // unit-test contexts.
        struct GBufferSlot
        {
            RGFramebufferHandle ResolvedFramebuffer;
            RGFramebufferHandle MultisampleFramebuffer;
            RGTextureHandle GBufferAlbedo;   // RT0 — canonical single-sample albedo + metallic view (direct attachment or MSAA resolve view)
            RGTextureHandle GBufferNormal;   // RT1 — canonical single-sample normal + roughness + AO view (direct attachment or MSAA resolve view)
            RGTextureHandle GBufferEmissive; // RT2 — canonical single-sample emissive HDR view (direct attachment or MSAA resolve view)
            RGTextureHandle Velocity;        // RT3 — screen-space motion vectors (forward: SceneColor RT3 view; deferred attachment view, or deferred MSAA resolve view)
            RGTextureHandle GBufferBakedGI;  // RT5 — canonical single-sample baked lightmap irradiance + coverage view (issue #865)

            RGTextureHandle GBufferAlbedoMS;   // RT0 multisample attachment view
            RGTextureHandle GBufferNormalMS;   // RT1 multisample attachment view
            RGTextureHandle GBufferEmissiveMS; // RT2 multisample attachment view
            RGTextureHandle VelocityMS;        // RT3 multisample attachment view
            RGTextureHandle GBufferBakedGIMS;  // RT5 multisample attachment view
            RGTextureHandle SceneDepthMS;      // multisample depth/stencil attachment view
        };

        // -----------------------------------------------------------------------
        // Ambient occlusion shared output
        // -----------------------------------------------------------------------
        // The single AO producer/consumer surface. Producer-internal scratch
        // (SSAO blur stages, GTAO denoise ping-pong / edge / HZB) lives in
        // `ScratchSlot` instead — `AOBuffer` is the only AO handle consumed
        // externally (by AOApplyRenderPass).
        struct AOSlot
        {
            RGTextureHandle AOBuffer; // SSAO or GTAO output (depending on active technique)
        };

        // -----------------------------------------------------------------------
        // Graph-internal transient scratch resources
        // -----------------------------------------------------------------------
        // "Scratch" = intermediate resources internal to a single pass (or a
        // tightly-coupled pass pair like SSAO main + SSAO blur). These are
        // pool-allocated, never persist across frames, and are not consumed by
        // any unrelated subsystem.
        struct ScratchSlot
        {
            // SSAO scratch: noisy half-res AO written by SSAO pass 1 and
            // consumed by SSAO blur pass 2. Internal to SSAORenderPass.
            RGFramebufferHandle SSAORaw;  // half-res RG16F scratch; transient, not imported
            RGFramebufferHandle SSAOBlur; // half-res RG16F bilateral-blur scratch; copied into AOBuffer after blur

            // JFA ping-pong framebuffers for SelectionOutlineRenderPass.
            // Full-res RGBA32F; ping-pong alternated by the jump-flood passes.
            // Internal to SelectionOutlineRenderPass.
            RGFramebufferHandle JFAPing; // RGBA32F full-res JFA ping buffer
            RGFramebufferHandle JFAPong; // RGBA32F full-res JFA pong buffer

            // Bloom mip-chain scratch framebuffers. Up to 5 entries (matches
            // BloomRenderPass::MAX_BLOOM_MIPS); each level is half the size of
            // the previous (starting at viewport/2). RGBA16F. Internal to
            // BloomRenderPass.
            std::array<RGFramebufferHandle, 5> BloomMips{}; // RGBA16F half-res mip chain

            // GTAO denoise scratch textures (R8, viewport-sized). The main
            // GTAO dispatch writes into Ping, denoise ping-pongs Ping/Pong,
            // and the final result is copied into AOBuffer.
            RGTextureHandle GTAODenoisePing;
            RGTextureHandle GTAODenoisePong;

            // GTAO edge scratch texture (R8, viewport-sized). Written by the
            // GTAO main dispatch (bilateral edge weights), read by the denoise
            // pass. Internal to GTAORenderPass.
            RGTextureHandle GTAOEdge;

            // HZB depth pyramid scratch texture (R32F mip chain). Written by
            // HZB generation and sampled by GTAO. Internal to GTAORenderPass.
            RGTextureHandle HZBDepth;
            std::array<RGTextureHandle, MaxHZBMipViews> HZBDepthMipViews{}; // Logical single-mip views over HZBDepth

            // Water refraction scratch texture (RGBA16F, viewport-sized).
            // Copied from scene color before water renders; sampled by water
            // shaders for refraction distortion. Internal to WaterRenderPass.
            RGTextureHandle WaterRefraction;

            // Fluid refraction scratch texture (RGBA16F, viewport-sized).
            // Copied from scene color before the fluid composite; sampled for
            // screen-space refraction. Internal to FluidCompositePass (#630).
            RGTextureHandle FluidRefraction;

            // Fog half-resolution scratch framebuffer. RGBA16F at
            // ceil(viewport/2). Written by Fog pass A (analytic evaluation or
            // froxel-volume fetch), sampled by Fog pass B (bilateral
            // upsample) within the same Execute.
            RGFramebufferHandle FogHalfRes;

            // Cloudscape half-resolution scratch framebuffers (issue #633).
            // RGBA16F at ceil(viewport/2). CloudsRaw is written by the
            // raymarch (pass A) and sampled by the temporal resolve (pass B);
            // CloudsResolved is written by pass B, sampled by the full-res
            // composite (pass C) and extracted into the CloudsHistory sink.
            // All within the same Execute; internal to CloudscapeRenderPass.
            RGFramebufferHandle CloudsRaw;
            RGFramebufferHandle CloudsResolved;

            // SSGI / SSR stochastic-signal scratch framebuffers (issue #902).
            // RGBA16F at the scene band resolution: rgb carries ONLY the
            // stochastic term (SSGI's indirect diffuse, SSR's reflection
            // delta) and a carries the positive view-space depth the temporal
            // resolve's disocclusion test needs. *Signal is written by draw A
            // and sampled by the resolve (draw B); *Resolved is written by
            // draw B, sampled by the composite (draw C) and extracted into
            // the matching history sink. All within one Execute; internal to
            // SSGIRenderPass / SSRRenderPass. This split is what makes the
            // signal accumulable at all — the composited colour is not.
            RGFramebufferHandle SSGISignal;
            // The five-stage denoiser chain's own scratch (issue #708). All at
            // the TRACE band, which is half the scene band when
            // SSGIHalfResolution is on:
            //   SSGISignal[0] raw signal -> SSGIPreBlurred -> SSGIResolved[0]
            //   -> SSGIDenoised -> (guided upscale inside the composite draw).
            // SSGIGuide is SSGISignal's second attachment, the trace-band
            // surface plane every guided stage weights taps against and the
            // source SSGISurfaceHistory is extracted from. The passes reach it
            // through the framebuffer rather than this view; the view exists so
            // the chain's intermediates are addressable by name from
            // olo_render_capture_target, which is how the half-resolution band
            // and the guide were verified in the live editor.
            RGTextureHandle SSGIGuide;
            RGFramebufferHandle SSGIPreBlurred;
            RGFramebufferHandle SSGIDenoised;
            RGFramebufferHandle SSGIResolved;
            RGTextureHandle SSGIMomentsFirst;
            RGTextureHandle SSGIMomentsSecond;
            RGTextureHandle SSGIHistoryDiagnostics;
            RGTextureHandle SSGIReprojectionDiagnostics;
            RGFramebufferHandle SSRSignal;
            // SSR's half of the denoiser chain (issue #708). Full resolution,
            // unlike SSGI's: a reflection carries the sharpest detail in the
            // frame, so there is no half-res trace and no upscale here.
            // SSRGuide is SSRSignal's second attachment, the surface plane
            // whose ROUGHNESS sets both blur radii.
            RGTextureHandle SSRGuide;
            RGFramebufferHandle SSRPreBlurred;
            RGFramebufferHandle SSRResolved;
            RGFramebufferHandle SSRDenoised;

            // Ray-traced shadow scratch (issue #1056). RGBA16F at the scene
            // band; one channel per ray-traced light, 1 = lit. Signal is draw
            // A's raw one-sample-per-pixel trace, Resolved is draw B's
            // temporal accumulation (attachment 0) plus its moments
            // (attachment 1) — draw C reads both and writes the graph-visible
            // RayTracedShadowMask. All three live inside one Execute; same
            // idiom as SSGISignal / SSGIResolved.
            RGFramebufferHandle RayTracedShadowSignal;
            RGFramebufferHandle RayTracedShadowResolved;
            RGTextureHandle RayTracedShadowMoments;

            // ReSTIR DI's four reservoir framebuffers (issue #1140), all
            // scene-band RGBA32F. Initial is draw A (three reservoir planes
            // plus the #976 surface record and the raw un-reused candidate),
            // Temporal is draw B (three planes plus the validity verdict), and
            // Spatial0 / Spatial1 PING-PONG for draw C so SpatialPasses can run
            // it more than once. All four live inside one Execute, the same
            // idiom RayTracedShadowSignal / RayTracedShadowResolved use.
            //
            // 32-bit on purpose: a reservoir's WeightSum and its emitter
            // POSITION both lose meaningful precision in half, and a position
            // that drifts moves the Jacobian, which is the one term whose error
            // is invisible in the image.
            RGFramebufferHandle ReSTIRDIInitial;
            RGFramebufferHandle ReSTIRDITemporal;
            RGFramebufferHandle ReSTIRDISpatial0;
            RGFramebufferHandle ReSTIRDISpatial1;
            // ReSTIR GI (issue #1169), the same chain shape and the same
            // reasons - 32-bit because a reservoir's WeightSum and its SAMPLE
            // VERTEX both lose meaningful precision in half, and a vertex that
            // drifts moves the Jacobian, which is the one term whose error is
            // invisible in the image.
            RGFramebufferHandle ReSTIRPTInitial;
            RGFramebufferHandle ReSTIRPTTemporal;
            RGFramebufferHandle ReSTIRPTSpatial;
            RGFramebufferHandle ReSTIRGIInitial;
            RGFramebufferHandle ReSTIRGITemporal;
            RGFramebufferHandle ReSTIRGISpatial0;
            RGFramebufferHandle ReSTIRGISpatial1;
        };

        // -----------------------------------------------------------------------
        // Shadow maps
        // -----------------------------------------------------------------------
        struct ShadowSlot
        {
            RGTextureHandle ShadowMapCSM;                                             // Cascaded shadow map array root (frame-local transient with explicit backing when available)
            std::array<RGTextureHandle, MaxShadowMapCascades> ShadowMapCSMCascades{}; // Explicit per-cascade array-layer views over ShadowMapCSM
            // The budgeted local-light shadow atlas (issue #435): one 1-layer
            // depth array holding every prioritised spot shadow / point-light
            // cube face as square sub-tiles. Replaces the old fixed spot array
            // + four point cubemaps.
            RGTextureHandle ShadowMapAtlas;
            // Comparison-OFF raw-depth views of the CSM array / atlas for the
            // PCSS blocker search. Plain external GL ids (the views alias the
            // graph-tracked textures above, so they need no separate barrier
            // tracking); 0 when the ShadowMap is uninitialised.
            RHI::ResourceHandle ShadowMapCSMRawID{};
            RHI::ResourceHandle ShadowMapAtlasRawID{};

            // Ray-traced shadow visibility mask (issue #1056). RGBA16F,
            // one channel per ray-traced light, 1 = lit. Written by
            // RayTracedShadowPass's final draw and sampled by the deferred
            // lighting shaders at TEX_RAY_TRACED_SHADOW. Invalid whenever the
            // technique fell back — which is what makes the fallback visible
            // to the graph rather than only to the shader.
            RGFramebufferHandle RayTracedShadowMask;
            RGTextureHandle RayTracedShadowMaskTexture;
        };

        // -----------------------------------------------------------------------
        // Post-process chain outputs
        // -----------------------------------------------------------------------
        // -----------------------------------------------------------------------
        // Direct lighting produced by a TIER rather than by the lighting shader
        // -----------------------------------------------------------------------

        // Its own slot rather than a corner of Shadows or Scratch, because the
        // blackboard's grouping is how a reader finds out which pass owns a
        // resource — and this one is neither a shadow nor pass-local scratch: it
        // is a lighting RESULT that DeferredLightingPass consumes in place of
        // work it would otherwise do itself.
        struct LightingSlot
        {
            // ReSTIR DI's resolved direct lighting (issue #1140). RGBA16F at the
            // scene band; attachment 1 carries the variance moments. Sampled by
            // the deferred lighting shader at TEX_RESTIR_DI_RADIANCE INSTEAD of
            // its own punctual / area light loop, and alpha 0 marks a pixel the
            // tier produced no value for.
            //
            // Invalid whenever the tier stood down — which is what makes the
            // fallback visible to the GRAPH rather than only to the shader, and
            // is the half of the guard that cannot be forgotten.
            RGFramebufferHandle ReSTIRDIRadiance;
            RGTextureHandle ReSTIRDIRadianceTexture;
            // ReSTIR GI's resolved one-bounce INDIRECT DIFFUSE (issue #1169).
            // The deferred lighting pass uses it INSTEAD of the ambient ladder's
            // diffuse rung, and alpha 0 marks a pixel the tier produced no value
            // for - so a sky pixel, an unlit pixel and a stood-down frame all
            // fall through to the ladder per-pixel rather than going dark.
            //
            // Invalid whenever the tier stood down, which is what makes the
            // fallback visible to the GRAPH rather than only to the shader.
            RGFramebufferHandle ReSTIRPTRadiance;
            RGTextureHandle ReSTIRPTRadianceTexture;
            RGFramebufferHandle ReSTIRGIRadiance;
            RGTextureHandle ReSTIRGIRadianceTexture;
        };

        struct PostProcessSlot
        {
            // Scratch target for the HORIZONTAL half of the separable skin
            // diffusion (issue #1241). Declared only when the pass can
            // actually run, so a scene with no skin pays no full-resolution
            // RGBA16F for it. NOT a scene-band OUTPUT: the diffusion adds
            // into scene colour in place, so nothing downstream rebinds.
            RGFramebufferHandle SkinDiffusionScratch;
            RGTextureHandle SkinDiffusionScratchTexture;
            RGFramebufferHandle AOApplyColor;    // After AO apply (only valid when SSAO or GTAO is enabled)
            RGTextureHandle AOApplyColorTexture; // Color attachment view of AOApplyColor
            RGFramebufferHandle SSGIColor;       // After SSGI composite (only valid when SSGI is enabled, deferred path)
            RGTextureHandle SSGIColorTexture;    // Color attachment view of SSGIColor
            // The ray-query reflection tier (#1057), one tier BELOW SSR: it
            // runs first and SSR composites over its output (ADR 0020).
            RGFramebufferHandle RTReflectionColor;    // After the ray-query reflection tier (deferred path, RT device only)
            RGTextureHandle RTReflectionColorTexture; // Color attachment view of RTReflectionColor
            // The indirect specular term that tier handed on (issue #1325):
            // attachment 1 of the version RayTracedReflectionPass wrote, published
            // by its Setup so SSR replaces the term the ray tier left, not the
            // lighting pass's.
            RGTextureHandle RTReflectionSpecularTexture;
            // The reflection tiers' input (issue #1325): the indirect specular
            // term the deferred lighting composed into SceneColor (attachment 0)
            // and its BRDF weight per unit of incident radiance (attachment 1).
            // Declared only when a reflection tier runs; ADR 0020 section 1.
            RGFramebufferHandle IndirectSpecular;
            RGTextureHandle IndirectSpecularTexture;
            RGTextureHandle IndirectSpecularWeightTexture;
            // The GPU reference path tracer (issue #1055). Declared only when
            // the tracer is enabled on a ray-tracing device; its colour REPLACES
            // the rasterised scene colour at the top of the pre-Bloom chain.
            // The other five attachments are the accumulation and AOV planes
            // (ResourceHandle.h's PathTracer* names).
            RGFramebufferHandle PathTracerColor;          // Six attachments; 0 = colour for the post chain
            RGTextureHandle PathTracerColorTexture;       // Color attachment 0 view of PathTracerColor
            RGFramebufferHandle SSRColor;                 // After SSR composite (only valid when SSR is enabled, deferred path)
            RGTextureHandle SSRColorTexture;              // Color attachment view of SSRColor
            RGFramebufferHandle ContactShadowColor;       // After contact-shadow composite (only valid when ContactShadow is enabled, deferred path)
            RGTextureHandle ContactShadowColorTexture;    // Color attachment view of ContactShadowColor
            RGFramebufferHandle OverdrawColor;            // Overdraw heatmap debug view (only valid when OverdrawDebugView is on); replaces the viewport late in the post chain
            RGTextureHandle OverdrawColorTexture;         // Color attachment view of OverdrawColor
            RGFramebufferHandle EASUColor;                // After FSR1 EASU spatial upscale (only valid when Upscale != Off AND Technique == Spatial; display-res HDR, runs early before Bloom)
            RGTextureHandle EASUColorTexture;             // Color attachment view of EASUColor
            RGFramebufferHandle FSR2Color;                // After FSR2 temporal upscale (#684) — the Temporal-technique sibling of EASUColor, same slot, same display-res HDR contract. Exactly one of the two is ever valid in a frame.
            RGTextureHandle FSR2ColorTexture;             // Color attachment view of FSR2Color
            RGFramebufferHandle UpscaledDepthVelocity;    // FSR1 full-res depth+velocity FBO (RT0 R32F depth, RT1 RG16F velocity), only valid when Upscale != Off
            RGTextureHandle UpscaledSceneDepthTexture;    // RT0 view (nearest-upscaled scene depth)
            RGTextureHandle UpscaledVelocityTexture;      // RT1 view (nearest-upscaled motion vectors)
            RGFramebufferHandle PostProcessColor;         // Alias for the latest upstream full-resolution post-chain source (ContactShadow, SSR, AOApply, SSS, or SceneColor)
            RGTextureHandle PostProcessColorTexture;      // Color attachment view alias matching PostProcessColor
            RGFramebufferHandle BloomColor;               // After Bloom composite (only valid when Bloom is enabled)
            RGTextureHandle BloomColorTexture;            // Color attachment view of BloomColor
            RGFramebufferHandle DOFColor;                 // After depth-of-field (only valid when DOF is enabled)
            RGTextureHandle DOFColorTexture;              // Color attachment view of DOFColor
            RGFramebufferHandle MotionBlurColor;          // After motion blur (only valid when motion blur is enabled)
            RGTextureHandle MotionBlurColorTexture;       // Color attachment view of MotionBlurColor
            RGFramebufferHandle TAAColor;                 // After temporal AA resolve (only valid when TAA is enabled)
            RGTextureHandle TAAColorTexture;              // Color attachment view of TAAColor
            RGFramebufferHandle CloudsColor;              // After volumetric cloudscape composite (only valid when the cloudscape is enabled, issue #633)
            RGTextureHandle CloudsColorTexture;           // Color attachment view of CloudsColor
            RGFramebufferHandle PrecipitationColor;       // After screen-space precipitation overlay (only valid when precipitation screen FX enabled)
            RGTextureHandle PrecipitationColorTexture;    // Color attachment view of PrecipitationColor
            RGFramebufferHandle FogColor;                 // After volumetric fog composite (only valid when fog is enabled)
            RGTextureHandle FogColorTexture;              // Color attachment view of FogColor
            RGFramebufferHandle ChromAbColor;             // After chromatic aberration (only valid when ChromAb enabled)
            RGTextureHandle ChromAbColorTexture;          // Color attachment view of ChromAbColor
            RGFramebufferHandle ColorGradingColor;        // After colour grading (only valid when ColorGrading enabled)
            RGTextureHandle ColorGradingColorTexture;     // Color attachment view of ColorGradingColor
            RGFramebufferHandle ToneMapColor;             // After tone mapping (always valid when ToneMapPass exists)
            RGTextureHandle ToneMapColorTexture;          // Color attachment view of ToneMapColor
            RGFramebufferHandle UpscalerColor;            // After CAS sharpening (only valid when CAS is enabled; runs post-tonemap on LDR)
            RGTextureHandle UpscalerColorTexture;         // Color attachment view of UpscalerColor
            RGFramebufferHandle VignetteColor;            // After vignette (only valid when Vignette enabled)
            RGTextureHandle VignetteColorTexture;         // Color attachment view of VignetteColor
            RGFramebufferHandle FXAAColor;                // Anti-aliased post-process output (only valid when FXAA enabled)
            RGTextureHandle FXAAColorTexture;             // Color attachment view of FXAAColor
            RGFramebufferHandle SelectionOutlineColor;    // PostProcess output with selection outline composited
            RGTextureHandle SelectionOutlineColorTexture; // Color attachment view of SelectionOutlineColor
            RGFramebufferHandle UIComposite;              // UI composited over post-processed scene
            RGTextureHandle UICompositeTexture;           // UIComposite RT0 attachment view
            RGFramebufferHandle ColorBlindColor;          // Colour-vision adaptation over the UI composite (only valid when a mode is active)
            RGTextureHandle ColorBlindColorTexture;       // Color attachment view of ColorBlindColor
            RGFramebufferHandle Backbuffer;               // Imported external output target (default framebuffer / swapchain)
        };

        // -----------------------------------------------------------------------
        // OIT buffers (produced by ParticleRenderPass / DecalRenderPass)
        // -----------------------------------------------------------------------
        struct OITSlot
        {
            RGFramebufferHandle OITBuffer;      // Shared WB-OIT MRT framebuffer
            RGTextureHandle OITAccum;           // WB-OIT RGBA32F accumulation attachment view
            RGTextureHandle OITRevealage;       // WB-OIT RG16F revealage attachment view
            RGTextureHandle OITDepthAttachment; // WB-OIT depth attachment view seeded from SceneDepthAttachment
        };

        // -----------------------------------------------------------------------
        // Temporal histories (imported from prior frame)
        // -----------------------------------------------------------------------
        struct TemporalHistorySlot
        {
            RGTextureHandle TAAHistory;         // Previous TAA accumulation buffer
            RGTextureHandle TAASurfaceHistory;  // Previous G-Buffer RT3: velocity + coverage + profile (#1256)
            RGTextureHandle CloudsHistory;      // Previous cloudscape resolve buffer (half-res, issue #633)
            RGTextureHandle SSGIHistory;        // Previous resolved SSGI signal (issue #902)
            RGTextureHandle SSGISurfaceHistory; // Previous normal/roughness surface plane (#976)
            RGTextureHandle SSGIMomentsFirstHistory;
            RGTextureHandle SSGIMomentsSecondHistory;
            RGTextureHandle SSRHistory; // Previous resolved SSR signal (issue #902)
            // Ray-traced shadow temporal state (issue #1056).
            RGTextureHandle RayTracedShadowHistory;
            RGTextureHandle RayTracedShadowSurfaceHistory;
            RGTextureHandle RayTracedShadowMomentsHistory;
            // ReSTIR DI temporal state (issue #1140): last frame's three
            // reservoir planes, the #976 surface record they were selected
            // against, and the resolved moments the Variance view reads.
            // Invalid on the first frame and after any invalidation, in which
            // case the temporal draw passes this frame's reservoir through.
            RGTextureHandle ReSTIRDIReservoirSampleHistory;
            RGTextureHandle ReSTIRDIReservoirRadianceHistory;
            RGTextureHandle ReSTIRDIReservoirStateHistory;
            RGTextureHandle ReSTIRDISurfaceHistory;
            RGTextureHandle ReSTIRDIMomentsHistory;
            // ReSTIR GI temporal state (issue #1169). The surface plane carries
            // one extra job here: the temporal draw reconstructs LAST FRAME'S
            // SHADING POINT from its view depth for the reconnection Jacobian,
            // which DI is licensed to treat as exactly 1 and GI is not.
            RGTextureHandle ReSTIRGIReservoirSampleHistory;
            RGTextureHandle ReSTIRGIReservoirRadianceHistory;
            RGTextureHandle ReSTIRGIReservoirStateHistory;
            RGTextureHandle ReSTIRGISurfaceHistory;
            RGTextureHandle ReSTIRGIMomentsHistory;
            // GPU path tracer accumulation (issue #1055): last frame's running
            // sums, all RGBA32F. Invalid on the first frame and after any
            // invalidation, in which case the pass restarts its sample count.
            RGTextureHandle PathTracerHistory;
            RGTextureHandle PathTracerMomentsHistory;
            RGTextureHandle PathTracerAlbedoHistory;
            RGTextureHandle PathTracerNormalHistory;
            // (Fog's temporal history moved into VolumetricFogPass's own 3D
            // scatter volume with the froxel fog rework — issue #435.)
        };

        // -----------------------------------------------------------------------
        // IBL resources (global, imported once per IBL change)
        // -----------------------------------------------------------------------
        struct IBLSlot
        {
            RGTextureHandle IrradianceMap; // Diffuse irradiance cube
            RGTextureHandle PrefilterMap;  // Specular pre-filter mip chain
            RGTextureHandle BrdfLut;       // BRDF integration LUT
        };

        // Per-subsystem typed slots. Each pass reads/writes the slot for the
        // subsystem it cares about — adding a new pass touches only the slot
        // struct(s) it actually uses, not the central blackboard layout.
        SceneSlot Scene;
        GBufferSlot GBuffer;
        AOSlot AO;
        ScratchSlot Scratch;
        ShadowSlot Shadows;
        LightingSlot Lighting;
        PostProcessSlot Post;
        OITSlot OIT;
        TemporalHistorySlot Temporal;
        IBLSlot IBL;

        // Resets all handles to the default (invalid) state.
        // Called at the start of each frame before imports are registered.
        void Reset()
        {
            *this = FrameBlackboard{};
        }
    };

} // namespace OloEngine
