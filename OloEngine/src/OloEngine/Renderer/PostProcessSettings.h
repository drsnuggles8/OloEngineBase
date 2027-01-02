#pragma once

#include "OloEngine/Renderer/PathTracing/GpuPathTracerTypes.h"
#include "OloEngine/Renderer/ReSTIR/ReSTIRDITechnique.h"
#include "OloEngine/Renderer/ReSTIR/ReSTIRGITechnique.h"
#include "OloEngine/Renderer/ReSTIR/ReSTIRPTTechnique.h"
#include "OloEngine/Renderer/ReflectionTier.h"
#include "OloEngine/Renderer/RHI/RHITypes.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Math/Math.h"
// For SphereProxyAO::kMaxProxies. Taken rather than repeated: the proxy budget
// is the length of the UBO's fixed proxy array, so a literal here could admit
// more proxies than the block can carry.
#include "OloEngine/Renderer/SphereProxyAO.h"
// For SkinDiffusionQuality and kMaxSkinDiffusionTaps (SkinDiffusionUBOData's
// tap array is kMaxSkinProfileSlots * kMaxSkinDiffusionTaps long, and both
// bounds belong to the maths, not to this header).
#include "OloEngine/Renderer/SkinDiffusion.h"
#include <glm/glm.hpp>

#include <algorithm>
#include <array>
#include <optional>
#include <cmath>
#include <string_view>
#include <utility>

namespace OloEngine
{
    // Which of a material's separated lighting outputs replaces the composite
    // (issue #1231). The four values are the four things the issue asks a
    // reference head to expose, and each names its own units and colour space
    // because a debug view whose scale is unstated cannot be read:
    //
    //   Diffuse        linear HDR radiance, Rec.709 primaries, tone-mapped by
    //                  the normal chain (so it is directly comparable with the
    //                  composite, not a raw dump)
    //   Specular       the same, for the surface lobe
    //   ProfileIdentity   the G-Buffer's three-bit skin-profile slot, as a
    //                  distinct hue per slot; BLACK where the pixel names no
    //                  profile, which is every non-skin surface
    //   ScatteringMask unitless [0,1], greyscale, 0 = no subsurface transport
    //
    // Append, never renumber: the value is written into a render setting the
    // MCP surface and the editor both name by token, and it is MIRRORED in GLSL
    // as OLO_MATERIAL_DEBUG_* (include/PBRCommon.glsl), which
    // DeferredLightingShared.glsl branches on. Adding a view means adding both.
    enum class MaterialDebugView : u32
    {
        None = 0,
        Diffuse = 1,
        Specular = 2,
        ProfileIdentity = 3,
        ScatteringMask = 4,
        // The LEAF TRANSMISSION term alone (issue #1234), linear HDR radiance.
        // #1234's fourth criterion asks for diffuse, specular and transmission
        // to be inspected SEPARATELY; Diffuse and Specular above already answer
        // two thirds of that, and a transmission lobe composited into the
        // diffuse half would have made the third unanswerable. Black on every
        // pixel that is not MaterialKind::Foliage, which is itself the check
        // that the kind reached the G-Buffer.
        Transmission = 5,

        Count
    };

    // Debug lighting taps (issue #1526): one split lighting term shown IN PLACE
    // of the lit colour, on every raster path (Forward, Forward+, Deferred) and
    // both backends, so a capture can read the term as SceneColor. The terms
    // partition the composed radiance — DirectDiffuse + DirectSpecular +
    // IndirectDiffuse + IndirectSpecular + Remainder is the lit colour, to
    // rounding — and each is linear HDR radiance, Rec.709; ShadowVisibility is
    // the primary directional light's full visibility, unitless [0,1].
    // See include/PBRCommon.glsl (LIGHTING TAPS) for what each term holds.
    //
    // Append, never renumber: MIRRORED in GLSL as OLO_LIGHTING_TAP_*, named by
    // token in benchmark manifests (RendererSettings.LightingTap).
    enum class LightingTap : u32
    {
        None = 0,
        DirectDiffuse = 1,
        DirectSpecular = 2,
        IndirectDiffuse = 3,
        IndirectSpecular = 4,
        Remainder = 5,
        ShadowVisibility = 6,
        // Not a scene-colour tap: the screen-space reflection tier writes its
        // hit distance (view-space metres along the reflected ray, 0 = no hit)
        // into SSRGuide's alpha instead of its confidence, which that lane holds
        // otherwise (#1057). The lit colour is untouched. Deferred only, since
        // SSR runs on Deferred only.
        ReflectionHitDistance = 7,

        Count
    };

    // Whether the tap replaces the lit colour (the scene-colour taps), as
    // opposed to changing what a reflection tier writes to its own target.
    [[nodiscard]] constexpr bool LightingTapReplacesSceneColor(LightingTap tap) noexcept
    {
        return tap != LightingTap::None && tap != LightingTap::ReflectionHitDistance && tap != LightingTap::Count;
    }

    // The manifest / report spelling of a LightingTap. One table, both ways.
    [[nodiscard]] constexpr const char* ToToken(LightingTap tap) noexcept
    {
        switch (tap)
        {
            case LightingTap::None:
                return "None";
            case LightingTap::DirectDiffuse:
                return "DirectDiffuse";
            case LightingTap::DirectSpecular:
                return "DirectSpecular";
            case LightingTap::IndirectDiffuse:
                return "IndirectDiffuse";
            case LightingTap::IndirectSpecular:
                return "IndirectSpecular";
            case LightingTap::Remainder:
                return "Remainder";
            case LightingTap::ShadowVisibility:
                return "ShadowVisibility";
            case LightingTap::ReflectionHitDistance:
                return "ReflectionHitDistance";
            case LightingTap::Count:
                break;
        }
        return "Unknown";
    }

    [[nodiscard]] constexpr std::optional<LightingTap> ParseLightingTapToken(std::string_view token) noexcept
    {
        for (u32 i = 0; i < std::to_underlying(LightingTap::Count); ++i)
        {
            if (token == ToToken(static_cast<LightingTap>(i)))
                return static_cast<LightingTap>(i);
        }
        return std::nullopt;
    }

    // Tonemap operator constants (match PBRCommon.glsl defines)
    enum class TonemapOperator : i32
    {
        None = 0,
        Reinhard = 1,
        ACES = 2,
        Uncharted2 = 3,
        AgX = 4 // Blender's default view, for scenes whose models are judged there (include/AgXToneMapping.glsl)
    };

    // AO technique selector
    enum class AOTechnique : i32
    {
        None = 0,
        SSAO = 1,
        GTAO = 2
    };

    // FSR1 spatial-upscale quality preset (#480 / #432). Selects the render-scale
    // factor: the scene (and the HDR/screen-space band up to the EASU stage)
    // renders below display resolution, and FSR1 EASU edge-adaptively upscales
    // the HDR scene colour back to display res EARLY (before Bloom/DOF). Off ==
    // native resolution (render scale 1.0, no EASU). The factors are FSR1's
    // canonical presets (Quality 1.5x area, Balanced 1.7x, Performance 2.0x,
    // Ultra Performance 3.0x); see UpscaleModeToRenderScale.
    enum class UpscaleMode : i32
    {
        Off = 0,              // Native resolution, no upscale (render scale 1.0)
        Quality = 1,          // 0.667x linear render scale (FSR1 "Quality")
        Balanced = 2,         // 0.59x  linear render scale (FSR1 "Balanced")
        Performance = 3,      // 0.5x   linear render scale (FSR1 "Performance")
        UltraPerformance = 4, // 0.333x linear render scale (FSR1 "Ultra Performance")
    };

    // WHICH upscaler reconstructs display resolution once UpscaleMode has decided
    // HOW FAR below it the scene renders (#684). The two are orthogonal: the mode
    // picks the render scale, the technique picks the algorithm that undoes it.
    //
    //   Spatial  — FSR1: EASU edge-adaptive upscale of the single current frame,
    //              paired with the RCAS sharpen (#480). Works everywhere, has no
    //              history, and cannot recover detail the render scale threw away.
    //   Temporal — FSR2: accumulates jittered frames through a motion-vector
    //              reprojection, so it reconstructs sub-pixel detail the spatial
    //              path cannot. Subsumes engine TAA (which is forced OFF while it
    //              runs — two temporal accumulators fighting over the same history
    //              is not a configuration, it is a bug), needs depth + velocity +
    //              its own jitter sequence, and is unavailable when the frame is
    //              MSAA-resolved or the backend is not OpenGL. When it is
    //              unavailable the pipeline falls back to Spatial rather than to
    //              native, so the render scale the user chose still holds.
    enum class UpscalerTechnique : i32
    {
        Spatial = 0,  // FSR1 EASU + RCAS
        Temporal = 1, // FSR2
    };

    // Map an UpscaleMode preset to its linear render-scale factor in (0, 1].
    // Off (and any out-of-range value) is native 1.0. Mirrors the FSR1 presets;
    // pinned by EASUMathTest.
    [[nodiscard]] inline constexpr f32 UpscaleModeToRenderScale(UpscaleMode mode) noexcept
    {
        switch (mode)
        {
            case UpscaleMode::Quality:
                return 0.667f;
            case UpscaleMode::Balanced:
                return 0.59f;
            case UpscaleMode::Performance:
                return 0.5f;
            case UpscaleMode::UltraPerformance:
                return 0.333f;
            case UpscaleMode::Off:
            default:
                return 1.0f;
        }
    }

    struct PostProcessSettings
    {
        // Tone mapping (always active)
        TonemapOperator Tonemap = TonemapOperator::Reinhard;
        f32 Exposure = 1.0f;
        f32 Gamma = 2.2f;

        // Automatic exposure / eye adaptation (histogram metering).
        // When enabled, a compute pass meters the HDR scene luminance each frame
        // and drives the exposure multiplier instead of the manual Exposure above
        // (the eye adapting between bright exteriors and dark interiors). The math
        // lives in Renderer/AutoExposure.h and is pinned by AutoExposureMathTest.
        bool AutoExposureEnabled = false;
        f32 AutoExposureMinLogLuminance = -8.0f; // histogram lower bound, log2 luminance
        f32 AutoExposureMaxLogLuminance = 3.5f;  // histogram upper bound, log2 luminance
        f32 AutoExposureSpeedUp = 3.0f;          // adaptation rate when brightening (per second)
        f32 AutoExposureSpeedDown = 1.0f;        // adaptation rate when darkening (per second)
        f32 AutoExposureCompensation = 0.0f;     // EV bias; +1 doubles the resulting brightness
        f32 AutoExposureMinExposure = 0.05f;     // hard clamp on the metered exposure multiplier
        f32 AutoExposureMaxExposure = 16.0f;     // hard clamp on the metered exposure multiplier
        // Percentile band of the non-black population the metering averages
        // (UE EyeAdaptation Low/HighPercent style; (0,1) = plain mean).
        // Keying exposure on the brightest coherent region keeps it stable
        // when composition shifts add broad dark populations (the tilt-up
        // water wash-out) and immune to compact glints above the high bound.
        // Deliberately NOT scene/save-serialized (engine metering tuning, not
        // per-scene art direction) — revisit if a scene needs to override it.
        f32 AutoExposureLowPercentile = 0.80f;
        f32 AutoExposureHighPercentile = 0.98f;

        // Bloom
        bool BloomEnabled = false;
        f32 BloomThreshold = 1.0f;
        f32 BloomIntensity = 0.5f;
        i32 BloomIterations = 5;

        // Vignette
        bool VignetteEnabled = false;
        f32 VignetteIntensity = 0.3f;
        f32 VignetteSmoothness = 0.15f;

        // Chromatic Aberration
        bool ChromaticAberrationEnabled = false;
        f32 ChromaticAberrationIntensity = 0.005f;

        // FXAA
        bool FXAAEnabled = false;

        // Fades the volumetric clouds that lie between a camera inside or above
        // the cloud layer and the scene's geometry (issue #2151): 0 = clouds hide
        // the ground, 1 = the ground is clear. Clouds seen against the sky stay,
        // and a camera below the layer sees no change. Meant for a game played
        // from above, like a strategy camera. Authored in the scene; a save game
        // keeps the live scene's value (RestoreSceneState).
        f32 CloudGroundFade = 0.0f;

        // Depth of Field
        bool DOFEnabled = false;
        f32 DOFFocusDistance = 10.0f;
        f32 DOFFocusRange = 5.0f;
        f32 DOFBokehRadius = 3.0f;

        // Motion Blur
        bool MotionBlurEnabled = false;
        f32 MotionBlurStrength = 0.5f;
        i32 MotionBlurSamples = 8;

        // Temporal Anti-Aliasing (TAA)
        // Velocity-reprojected temporal accumulation with 3x3 neighborhood
        // colour clamping. In Deferred mode consumes G-Buffer RT3 velocity;
        // in Forward / Forward+ reconstructs camera-motion velocity from
        // depth. Does not currently inject projection jitter (sub-pixel AA
        // quality is reduced; ghost-elimination + temporal-aliasing smoothing
        // still function).
        bool TAAEnabled = false;
        f32 TAAFeedback = 0.9f;   // History blend weight (0..1); higher = smoother, slower response
        f32 TAASharpness = 0.25f; // Post-TAA sharpen amount to offset blur (0 = off)

        // Contrast Adaptive Sharpening (CAS) — first slice of the FSR1 spatial
        // upscaler (#432). A FidelityFX contrast-adaptive sharpen kernel applied
        // to the tonemapped (LDR) image: it boosts edge contrast where local
        // contrast is low and backs off on already-high-contrast edges, so the
        // image looks crisper without the ringing/haloing of a naive unsharp
        // mask. Runs AFTER tone mapping (the [0,1] display range the CAS contrast
        // term assumes), i.e. between ToneMap and Vignette in the dynamic chain.
        // The math lives in PostProcess_CAS.glsl, mirrored on the CPU by
        // CASMathTest, and the frame is checked by CASVisualEvidenceTest. The
        // EASU/RCAS spatial-upscale (render below display res, then upscale) is a
        // deferred follow-up tracked under #432.
        bool CASEnabled = false;
        f32 CASSharpness = 0.5f; // 0 = subtle, 1 = maximum sharpening (remapped to the CAS peak coefficient)

        // FSR1 EASU/RCAS spatial upscale (#480 — completes the #432 upscaler epic).
        // When Upscale != Off the scene renders below display resolution at the
        // preset's render-scale factor (UpscaleModeToRenderScale) and FSR1 EASU
        // edge-adaptively upscales the HDR scene colour to display res EARLY
        // (before Bloom/DOF, in EASURenderPass). RCAS is the paired late sharpen
        // applied post-tonemap by UpscalerRenderPass — it replaces the CAS kernel
        // on the upscale path (FSR1 pairs EASU with RCAS, not CAS). The math lives
        // in PostProcess_EASU.glsl / PostProcess_RCAS.glsl, mirrored on the CPU by
        // EASUMathTest / RCASMathTest, and the frame is checked by
        // EASUVisualEvidenceTest. RCASSharpness: 0 = subtle, 1 = maximum (mapped to
        // the FSR1 RCAS attenuation in-shader, where higher UI value = sharper).
        UpscaleMode Upscale = UpscaleMode::Off;
        f32 RCASSharpness = 0.5f;

        // Where the view's first pixel lies in the picture it is a part of: the tone map's
        // deband dither is drawn from that position, so the tiles of a picture continue
        // one pattern and no seam steps where two of them meet. Zero for a whole view.
        glm::vec2 DitherOrigin{ 0.0f };

        // The view is not for the display: its frame is composed for SDR whatever output mode the
        // window has (#1353). For a view that is read back into an 8-bit picture, whose highlights
        // an HDR composition would clip at UI white.
        bool ComposeForSdr = false;

        // FSR2 temporal upscale (#684). Selects which algorithm reconstructs
        // display resolution from the render scale `Upscale` picked — see
        // UpscalerTechnique for the trade-off and for what Temporal forces off.
        // Ignored while Upscale == Off (nothing to reconstruct). Falling back to
        // Spatial when FSR2 is unavailable is a PIPELINE decision, not a settings
        // one: this field keeps what the user asked for, so the temporal path
        // resumes by itself once the frame stops being MSAA-resolved.
        //
        // FSR2Sharpness drives FSR2's built-in RCAS pass, which replaces the
        // late UpscalerRenderPass sharpen on this path (running both would sharpen
        // twice). Kept separate from RCASSharpness because the two feed different
        // implementations at different points in the chain — FSR2's runs on HDR
        // before tone mapping, ours on the LDR result after it — so one value
        // tuned against one of them is wrong for the other.
        UpscalerTechnique Technique = UpscalerTechnique::Spatial;
        bool FSR2SharpeningEnabled = true;
        f32 FSR2Sharpness = 0.5f; // 0 = no sharpening, 1 = maximum

        // Color Grading
        bool ColorGradingEnabled = false;

        // AO technique (None/SSAO/GTAO). The quality tier owns this selection
        // unless the scene says otherwise. A scene only overrides the tier when it explicitly
        // authored a technique (the serializer uses the presence of
        // ActiveAOTechnique as that on-disk marker).
        AOTechnique ActiveAOTechnique = AOTechnique::SSAO;
        bool m_AOTechniqueOverride = false;

        // SSAO
        bool SSAOEnabled = false;
        f32 SSAORadius = 0.5f;
        f32 SSAOBias = 0.025f;
        f32 SSAOIntensity = 1.0f;
        i32 SSAOSamples = 32;
        bool SSAODebugView = false;

        // GTAO
        bool GTAOEnabled = false;
        f32 GTAORadius = 0.5f;             // World-space AO radius
        f32 GTAOPower = 2.2f;              // AO contrast curve
        f32 GTAOFalloffRange = 0.615f;     // Relative falloff distance
        f32 GTAOSampleDistribution = 2.0f; // Sample distance distribution power
        f32 GTAOThinCompensation = 0.0f;   // Thin occluder compensation
        f32 GTAODepthMipOffset = 3.3f;     // HZB mip selection offset
        bool GTAODenoiseEnabled = true;
        i32 GTAODenoisePasses = 4;  // Bilateral blur pass count
        f32 GTAODenoiseBeta = 1.2f; // Edge sensitivity
        bool GTAODebugView = false;

        // ---------------------------------------------------------------------
        // Analytic sphere-proxy AO (issue #710)
        //
        // A complementary AO term for the occluders screen-space AO cannot see:
        // coarse spheres fitted to the frame's occluder bounds, integrated in
        // closed form against the receiver's hemisphere and multiplied into the
        // AO buffer GTAO just wrote. It has no camera term, so a proxy off the
        // edge of the frame — or behind the camera — keeps occluding.
        //
        // Requires the GTAO technique (see SphereProxyAORenderPass for why).
        // ---------------------------------------------------------------------
        bool SphereProxyAOEnabled = false;
        // How much of the proxy term reaches the AO buffer, 0 = none, 1 = all.
        f32 SphereProxyAOStrength = 1.0f;
        // Per-frame proxy budget. Capped by SphereProxyAO::kMaxProxies (128),
        // which is the length of the UBO's proxy array and therefore a hard
        // ceiling, not a preference.
        i32 SphereProxyAOMaxProxies = 64;
        // Occluders whose fitted sphere is larger than this are dropped. This is
        // the "is it an object?" filter: a sphere fitted to a terrain chunk or a
        // ground plane sits under every receiver in the scene and tints the whole
        // frame, and that large-scale occlusion is already the shadow map's job.
        f32 SphereProxyAOMaxRadius = 25.0f;
        // Cutoff in proxy radii: both the tile-binning test and the radius at
        // which a proxy's occlusion is windowed to zero.
        //
        // A proxy contributes at most 1/scale^2, so this is a floor on what is
        // worth evaluating — but its real job is bounding how MANY proxies reach
        // one pixel. The first default here was 12 (admitting everything above
        // ~0.7%), which in Sponza put dozens of negligible contributors into
        // every tile; combined as independent occluders they compounded and the
        // term saturated to near-black across the whole atrium. 4 admits >= 6%
        // and produces a term that discriminates — bright open floor, dark
        // arcades — with no visible tile seams, because InfluenceWindow takes the
        // contribution smoothly to zero at exactly this radius.
        f32 SphereProxyAOInfluenceScale = 4.0f;
        // Ceiling on the occlusion the WHOLE proxy set may produce at one pixel.
        //
        // Not a taste knob — a bound on double counting. Proxies are combined as
        // independent occluders (the product of their visibilities), which is the
        // right rule for occluders that do not overlap and increasingly wrong for
        // ones that do. In dense architecture — a Sponza arcade, where a receiver
        // has columns, arches and a ceiling all within influence — the product
        // compounds to near zero and the frame goes black. A coarse sphere also
        // over-covers the object it stands for, so the error is one-directional.
        // Defaults to 1.0 — the raw product — because the compounding this was
        // added for is fixed at its source by the influence cutoff and window
        // above, and a ceiling that binds at the default would flatten enclosed
        // spaces to a constant instead of shading them. It stays as a bound for
        // a scene dense enough to need one.
        f32 SphereProxyAOMaxOcclusion = 1.0f;
        // Write the proxy term alone into the AO buffer instead of the product,
        // so a capture shows what this pass contributes rather than what GTAO
        // already had.
        bool SphereProxyAODebugView = false;

        // ---------------------------------------------------------------------
        // Variable Rate Compute Shading (VRCS) — issue #683
        //
        // A shared 8x8-tile classification pass rates each tile into a shading
        // FOOTPRINT (1x1 / 2x2 / 4x4); a consuming compute pass then computes
        // once per footprint and broadcasts. See
        // docs/agent-rules/variable-rate-compute-shading.md and
        // OloEditor/assets/shaders/include/VRCS.glsl.
        //
        // TWO GATES, on purpose. `VRCSEnabled` is the GLOBAL kill switch: off,
        // the classification dispatch does not run at all and every consumer
        // reads a footprint of 1, which is byte-for-byte the pre-#683 path.
        // `VRCSGTAO` is the per-pass opt-in. A consumer must check BOTH, so a
        // single toggle can retire the whole feature without visiting each pass
        // — the thing you want when a shading-rate bug is suspected mid-session.
        bool VRCSEnabled = false;
        bool VRCSGTAO = true;

        // 4x4 is off by default. It is a 16:1 reduction and the thresholds that
        // make it safe are much tighter than the 2x2 ones; treat it as opt-in
        // per scene rather than as a free extra tier.
        bool VRCSAllow4x4 = false;

        // Classification thresholds. Each is an UPPER BOUND on a tile metric,
        // and a tile must pass all of them to coarsen — so LOWERING any of them
        // makes classification more conservative (more full-rate tiles), never
        // less. Defaults were chosen to keep silhouettes and creases full-rate;
        // VRCSClassificationTest pins the behaviour at the boundaries.
        //
        // Depth: how far the tile departs from a PLANE, as the largest residual
        // of a least-squares fit over inverse depth, relative to the tile's
        // mean inverse depth. Zero for a flat surface at any angle — including
        // a floor receding steeply toward the horizon, which a depth-RANGE test
        // rejects and which is most of an outdoor frame. Large for a step.
        f32 VRCSDepthThreshold = 0.01f;
        // Normal: 1 - |mean(n)| over the tile — 0 when every normal agrees.
        // 0.02 corresponds to roughly a 10-degree fan; a box edge inside a tile
        // is far past it.
        f32 VRCSNormalThreshold = 0.02f;
        // Luminance: the previous frame's (max - min) relative to the tile's
        // darkest pixel. Only consulted when a colour history exists; with TAA
        // off the term contributes nothing and classification is stricter for
        // it, not looser.
        f32 VRCSLumaThreshold = 0.25f;
        // Tolerance multiplier the 4x4 test applies to all three thresholds, so
        // the 4x4 set is a strict subset of the 2x2 set by construction.
        f32 VRCS4x4ToleranceScale = 0.25f;

        // Paint the footprint each invocation actually used into the AO term
        // (1.0 full rate, 0.5 at 2x2, 0.25 at 4x4) instead of the AO itself.
        // Combine with GTAODebugView to see it on screen. Derived from the
        // shader's own decision, so it cannot disagree with what ran.
        bool VRCSDebugOverlay = false;

        // Screen-Space Reflections (SSR)
        // Deferred-only: reflects the lit scene color off opaque G-Buffer
        // surfaces via a view-space ray march against scene depth. The reflection
        // is composited with a replace/mix blend (lerp toward the reflected
        // colour by reflectance x confidence, NOT additive — adding double-counts
        // the IBL already in the base colour) into a fresh SSRColor target
        // inserted between AOApply and Bloom. The math is pinned by
        // ScreenSpaceReflectionMathTest and the frame is checked by
        // SSRVisualEvidenceTest. A min-depth HZB acceleration is the planned
        // follow-up (the existing HZB pyramid stores max depth for GTAO
        // occlusion, unsuited to front-to-back SSR) — tracked in GitHub issue
        // drsnuggles8/OloEngineBase#284.
        bool SSREnabled = false;
        f32 SSRMaxDistance = 40.0f;   // Max ray length in world/view units before the ray is abandoned
        f32 SSRThickness = 0.8f;      // View-space depth tolerance for accepting a hit (thin-surface guard)
        f32 SSRStride = 0.25f;        // Initial view-space marching step length
        i32 SSRMaxSteps = 64;         // Maximum linear march iterations
        i32 SSRBinarySearchSteps = 6; // Binary-search refinement iterations after a crossing is found
        f32 SSRIntensity = 1.0f;      // Overall reflection strength multiplier
        // Surfaces rougher than this receive no SSR (fade-out cutoff). Raised
        // from 0.6 to 0.8 in issue #902: the cutoff existed because a single
        // VNDF sample per pixel with nothing accumulating it could not carry a
        // wide lobe, and SSR now accumulates its own signal through
        // TemporalResolve.glsl. Turning SSRTemporalResolve off does NOT lower
        // it back — the two are independent knobs, and the off state is a
        // bisect lever, not a supported look.
        f32 SSRMaxRoughness = 0.8f;
        f32 SSREdgeFade = 0.1f;    // Screen-border fade width in UV (0..0.5); larger = softer edges
        bool SSRDebugView = false; // Show the resolved reflection delta instead of the composite
        // Temporal accumulation of the reflection signal (issue #902). The
        // stochastic term is rendered into its own SSRSignal target, resolved
        // against the previous frame through include/TemporalResolve.glsl, and
        // only then composited — so what accumulates is the reflection, never
        // the base colour. Off is a bisect lever: the pass still runs, the
        // resolve just keeps none of the history.
        bool SSRTemporalResolve = true;
        f32 SSRTemporalFeedback = 0.92f; // History weight per frame (0 = no accumulation, 0.98 cap)
        // Denoiser chain (issue #708). SSR gets the two spatial stages that
        // bracket the temporal resolve and NOT the other two: see
        // SSRRenderPass's header for which stages transferred from SSGI and
        // why the other two did not.
        //
        // Both radii are in full-resolution pixels and are scaled per pixel by
        // ROUGHNESS, so a near-mirror is never filtered no matter what these
        // say. 0 disables the stage outright.
        f32 SSRPreBlurRadius = 2.0f;
        f32 SSRPostBlurRadius = 3.0f;

        // The RAY-QUERY reflection tier (issue #1057), one tier BELOW SSR in the
        // hierarchy ADR 0020 specifies: planar > SSR > ray query > probe/IBL.
        // It fills exactly the gap SSR structurally cannot — off-screen and
        // occluded hits — and it composites UNDER SSR, so enabling it changes
        // nothing on a pixel SSR was already confident about.
        //
        // Deferred path + a hardware ray-tracing device only. Everywhere else
        // the tier reports why it stood down and the hierarchy collapses to
        // exactly today's SSR + probe/IBL.
        RayTracedReflectionSettings RayTracedReflection{};

        // The GPU reference path tracer (issue #1055, #979 Phase 2): a
        // progressive ray-query path tracer whose colour REPLACES the
        // rasterised scene colour at the top of the pre-Bloom chain. Not a
        // shipping tier — the oracle the roadmap's later tiers are measured
        // against. A hardware ray-tracing device only; elsewhere the pass
        // reports why it stood down and the raster frame shows.
        GpuPathTracerSettings GpuPathTracer{};
        // ReSTIR DI (issue #1140, #979 Phase 3). It lives here beside the path
        // tracer rather than on a lighting struct for the plumbing's sake — this
        // is the struct the scene serializer, the editor panel, the MCP field
        // registry and the undo snapshot already carry — but it is NOT a post
        // effect: it replaces the deferred lighting pass's direct term, upstream
        // of every stage in this file.
        ReSTIRDISettings ReSTIRDI{};
        // ReSTIR GI (issue #1169, #979 Phase 3, second half). Here for the same
        // plumbing reason and with the same caveat: it is NOT a post effect. It
        // replaces the deferred lighting pass's indirect-DIFFUSE term - the
        // ambient ladder's diffuse rung - upstream of every stage in this file,
        // and it stands SSGI down while it is live, because SSGI composites a
        // THIRD estimate of the same integral and leaving it on double-counts.
        ReSTIRGISettings ReSTIRGI{};
        ReSTIRPTSettings ReSTIRPT{};

        // Screen-Space Global Illumination (SSGI)
        // Deferred-only: one-bounce indirect *diffuse* lighting. For each opaque
        // pixel it casts a cosine-weighted hemisphere of short rays around the
        // surface normal, marches each against scene depth, and on a hit samples
        // the lit scene colour as incoming indirect radiance — so a saturated
        // wall bleeds its colour onto a neutral floor. The averaged radiance is
        // tinted by the receiver albedo and ADDED to the lit colour (unlike SSR,
        // which is a replace/mix — indirect diffuse is extra bounced light, not a
        // mirror substitution) into a fresh SSGIColor target inserted between
        // AOApply and SSR. The math is pinned by ScreenSpaceGIMathTest and the
        // frame is checked by SSGIVisualEvidenceTest. Screen-space only: light
        // from off-screen or behind surfaces is unknown and contributes nothing,
        // so rays that leave the screen fade out.
        bool SSGIEnabled = false;
        f32 SSGIIntensity = 1.0f;   // Overall indirect-diffuse strength multiplier
        f32 SSGIMaxDistance = 8.0f; // Max ray length in view/world units (GI is local — keep short)
        f32 SSGIThickness = 0.5f;   // View-space depth tolerance for accepting a hit (thin-surface guard)
        f32 SSGIStride = 0.25f;     // Initial view-space marching step length
        i32 SSGIMaxSteps = 24;      // Maximum linear march iterations per ray
        i32 SSGIRayCount = 8;       // Cosine-weighted hemisphere rays per pixel
        f32 SSGIEdgeFade = 0.1f;    // Screen-border fade width in UV (0..0.5); larger = softer edges
        bool SSGIDebugView = false; // Show the indirect-diffuse buffer in isolation instead of the composite
        // Temporal accumulation of the indirect-diffuse signal (issue #902) —
        // same shape as SSRTemporalResolve above: SSGISignal carries only the
        // hemisphere estimate, the resolve accumulates it, the composite adds
        // it to the upstream colour afterwards.
        bool SSGITemporalResolve = true;
        f32 SSGITemporalFeedback = 0.92f; // History weight per frame (0 = no accumulation, 0.98 cap)
        // Denoiser chain (issue #708). The temporal resolve above is stage 3 of
        // five; these four knobs drive the other four. Off, the pass degenerates
        // to exactly the pre-#708 trace -> resolve -> composite shape, which is
        // what makes an A/B against it possible at runtime.
        //
        // Half resolution is the setting that pays for the rest: indirect
        // diffuse is a smooth, slowly-varying signal, so tracing it at a quarter
        // of the pixels costs very little image quality and the guided upscale
        // at the end recovers the surface detail from the full-res depth and
        // normal. It changes the size of every graph resource in the chain, so
        // it is hashed into the blackboard fingerprint.
        bool SSGIHalfResolution = true;
        // Give each pixel of a 2x2 quad a different quarter of the ray strata,
        // so neighbours sample complementary directions and the pre-blur that
        // averages them recovers close to 4x the ray count.
        bool SSGIRayDistribution = true;
        // Pre-blur radius in TRACE-band pixels (0 disables the stage). Small on
        // purpose: it only has to make the signal stable enough for the temporal
        // resolve's neighbourhood clip to mean something.
        //
        // 1.0 AND NOT 2.0, ON MEASUREMENT. The pre-blur spreads each ray hit
        // over its own radius, and where the hemisphere is sparse — a surface
        // whose rays mostly leave the screen — that turns fine grain into soft
        // low-frequency blobs, which read worse than the noise they replaced
        // even though every noise metric improves. Measured on the #708 evidence
        // scene (floor patch, 4 rays, local high-pass noise against an 8-ray
        // unfiltered baseline of 1.215), with the corrected tap offset:
        //
        //     radius 0 : 0.875   mean 142.04   (no blobs, least filtering)
        //     radius 1 : 0.802   mean 143.35   (blobs faint)
        //     radius 2 : 0.800   mean 143.37   (blobs clearly visible)
        //
        // Radius 1 keeps 97% of the noise reduction radius 2 buys, measured
        // against the radius-0 arm — (0.875 - 0.802) / (0.875 - 0.800) — which
        // is the baseline that isolates this stage's own contribution. The
        // blobs are the
        // symptom of the one reference stage this chain does not have — an
        // energy-preserving firefly pre-filter ahead of the pre-blur — so the
        // radius is kept small rather than the stage made stronger.
        f32 SSGIPreBlurRadius = 1.0f;
        // Post-blur MAXIMUM radius in trace-band pixels (0 disables the stage).
        // The per-pixel radius runs from 0 up to this, driven by the accumulated
        // variance and history length — see OloDenoisePostBlurRadius.
        f32 SSGIPostBlurRadius = 4.0f;

        // Screen-Space Contact Shadows (SSCS)
        // Deferred-only: short-range per-pixel hard shadows for the primary
        // directional light. For each lit opaque pixel it reconstructs the
        // view-space position from depth and marches a single ray TOWARD the sun
        // against scene depth; if a nearby occluder crosses the ray within a thin
        // thickness window the pixel is darkened. This grounds dynamic geometry
        // that the coarse shadow map misses (an object's base where it touches a
        // surface). The shadow factor MULTIPLIES the lit colour (occlusion of
        // direct light — unlike SSGI's add or SSR's replace/mix) into a fresh
        // ContactShadowColor target inserted between SSR and Bloom. Screen-space
        // only: occluders off-screen or behind surfaces are unknown, so rays that
        // leave the screen fade out. The math is pinned by ContactShadowMathTest
        // and the frame is checked by ContactShadowVisualEvidenceTest.
        bool ContactShadowEnabled = false;
        f32 ContactShadowIntensity = 1.0f;   // Strength of the darkening at full occlusion (0 = none, 1 = black)
        f32 ContactShadowMaxDistance = 1.0f; // Max ray length toward the light in view/world units (keep short — contact range)
        f32 ContactShadowThickness = 0.3f;   // View-space depth tolerance for accepting an occluder (thin-surface guard)
        f32 ContactShadowStride = 0.04f;     // View-space marching step length
        i32 ContactShadowMaxSteps = 24;      // Maximum linear march iterations along the ray
        f32 ContactShadowBias = 0.02f;       // Depth-proportional start offset along the normal (self-intersection guard)
        f32 ContactShadowEdgeFade = 0.1f;    // Screen-border fade width in UV (0..0.5); larger = softer edges
        bool ContactShadowDebugView = false; // Show the shadow factor as greyscale instead of the composite

        // Overdraw debug view (#519)
        // A GPU perf-diagnostics visualisation (like the SSAO/SSR/SSGI debug
        // views): when active, OverdrawRenderPass re-draws the frame's opaque
        // geometry into a single-channel accumulation target with additive
        // blending and depth testing DISABLED (so occluded fragments count too),
        // then heat-maps the per-pixel fragment count and replaces the viewport
        // image with it — black where nothing drew, blue/green/yellow/red as the
        // layer count rises. The count->colour ramp lives in Renderer/OverdrawHeatmap.h
        // (mirrored by PostProcess_OverdrawHeatmap.glsl), pinned by
        // OverdrawHeatmapMathTest; the frame is checked by OverdrawVisualEvidenceTest.
        // Path-agnostic (works in Forward / Forward+ / Deferred). Not persisted —
        // an ephemeral session render setting, like the other *DebugView flags.
        bool OverdrawDebugView = false;

        // Material debug view (#1231). Replaces the deferred composite with one
        // of the four outputs a skin surface exposes, so "what is this pixel's
        // diffuse half / specular half / profile / scattering mask?" is a
        // question the running editor can answer instead of one that needs a
        // capture tool. DEFERRED ONLY, and deliberately so: the deferred path is
        // the one that carries all four PER PIXEL (the G-Buffer flags lane plus
        // the profile table), and a forward pass has no fullscreen stage to
        // substitute. The forward paths' agreement with it is pinned by
        // SkinMaterialSplitTest instead of by a second visualisation.
        //
        // Not persisted — an ephemeral session render setting, like the other
        // *DebugView flags.
        MaterialDebugView MaterialDebug = MaterialDebugView::None;

        // Debug lighting tap (issue #1526). None renders the shipping frame:
        // the shaders' tap branch returns the lit colour untouched, so a
        // tap-off frame is bit-identical to one without the feature. Not
        // persisted — an ephemeral session render setting.
        LightingTap LightingDebugTap = LightingTap::None;

        bool operator==(const PostProcessSettings&) const = default;
    };

    // Upper bound for every #708 denoiser radius, in the pixels of the band the
    // stage runs at. Shared by both sanitizers, the editor sliders and the MCP
    // field registry so all four agree on what a settable radius is.
    //
    // 16 is where the 8-tap Poisson disc stops reading as a blur and starts
    // reading as eight separate smudges — a kernel limit, not a performance cap.
    inline constexpr f32 kScreenSpaceMaxDenoiseRadius = 16.0f;

    // The #708 denoiser's internal guide constants. Deliberately NOT settings:
    // they describe what "the same surface" means to the bilateral kernel, which
    // is a property of the G-Buffer encoding rather than something an artist
    // tunes per scene, and exposing them would invite a value that silently
    // disables the geometry test.
    //
    // PlaneTolerance is relative to the shading distance, so it is 5 cm at 1 m
    // and 5 m at 100 m — the same 5% the SSGI temporal resolve already uses for
    // its disocclusion test, kept equal on purpose so the spatial and temporal
    // halves of the denoiser agree about what a surface is.
    inline constexpr f32 kSSGIDenoisePlaneTolerance = 0.05f;
    // Raised-cosine exponent for the normal weight. 8 keeps a tap 20 degrees off
    // the centre normal at roughly 0.6 weight and one 60 degrees off at 0.004 —
    // curved surfaces still filter, a wall meeting a floor does not.
    inline constexpr f32 kSSGIDenoiseNormalPower = 8.0f;
    // Accumulated frames at which the post-blur stops widening for a short
    // history. 16 is where the temporal resolve's own variance estimate becomes
    // worth trusting at the default feedback of 0.92 (0.92^16 ~ 0.26, so most of
    // the initial sample has washed out by then).
    inline constexpr f32 kSSGIDenoiseTargetHistoryLength = 16.0f;
    // Relative standard deviation (sigma / mean) at which the variance-driven
    // radius reaches its maximum. 0.5 = "half as noisy as it is bright".
    inline constexpr f32 kSSGIDenoiseVarianceKnee = 0.5f;
    // Roughness at which SSR's spatial stages reach their full radius. Below it
    // the radius ramps to 0, so a mirror is never filtered — see
    // OloDenoiseRoughnessRadius for why specular cannot use the variance guide.
    // 0.3 rather than SSRMaxRoughness's 0.8: the specular lobe is already
    // several pixels wide well before the roughness fade starts.
    inline constexpr f32 kSSRDenoiseRoughnessKnee = 0.3f;

    // Upper bounds for the SSR step counts. These MUST match the runtime UBO
    // upload clamp in RenderPipeline.cpp and the HARD_MAX_* loop caps in
    // PostProcess_SSR.glsl — otherwise a persisted/edited value above the
    // runtime cap is saved but silently ignored when rendering. Shared here so
    // the sanitizer and the upload path use a single source of truth.
    inline constexpr i32 kSSRMaxSteps = 256;
    inline constexpr i32 kSSRMaxBinarySearchSteps = 32;

    // Clamp SSR parameters to finite, sane ranges. Call after loading settings
    // from disk (scene YAML / save-game), per the CLAUDE.md rule that floats read
    // from external data are validated with std::isfinite. The shader also clamps
    // at use-time, but persisted/edited settings should never carry NaN/Inf.
    inline void SanitizeSSR(PostProcessSettings& s) noexcept
    {
        const auto finite = [](f32 v, f32 fallback) noexcept
        { return std::isfinite(v) ? v : fallback; };

        s.SSRMaxDistance = std::clamp(finite(s.SSRMaxDistance, 40.0f), 0.1f, 10000.0f);
        s.SSRThickness = std::clamp(finite(s.SSRThickness, 0.8f), 0.001f, 1000.0f);
        s.SSRStride = std::clamp(finite(s.SSRStride, 0.25f), 0.001f, 100.0f);
        s.SSRMaxSteps = std::clamp(s.SSRMaxSteps, 1, kSSRMaxSteps);
        s.SSRBinarySearchSteps = std::clamp(s.SSRBinarySearchSteps, 0, kSSRMaxBinarySearchSteps);
        s.SSRIntensity = std::clamp(finite(s.SSRIntensity, 1.0f), 0.0f, 16.0f);
        s.SSRMaxRoughness = std::clamp(finite(s.SSRMaxRoughness, 0.8f), 0.0f, 1.0f);
        s.SSREdgeFade = std::clamp(finite(s.SSREdgeFade, 0.1f), 0.0f, 0.5f);
        // 0.98 is the hard cap OloTemporalBlend applies anyway; clamping here
        // keeps a persisted 1.0 from reading as "never updates" in the panel.
        s.SSRTemporalFeedback = std::clamp(finite(s.SSRTemporalFeedback, 0.92f), 0.0f, 0.98f);
        s.SSRPreBlurRadius = std::clamp(finite(s.SSRPreBlurRadius, 2.0f), 0.0f, kScreenSpaceMaxDenoiseRadius);
        s.SSRPostBlurRadius = std::clamp(finite(s.SSRPostBlurRadius, 3.0f), 0.0f, kScreenSpaceMaxDenoiseRadius);
    }

    // Upper bounds for the SSGI ray-march counts. These MUST match the runtime
    // UBO upload clamp in RenderPipeline.cpp and the HARD_MAX_* loop caps in
    // PostProcess_SSGI.glsl — a persisted/edited value above the runtime cap is
    // otherwise saved but silently ignored when rendering. Single source of
    // truth shared by the sanitizer and the upload path.
    inline constexpr i32 kSSGIMaxSteps = 64;
    inline constexpr i32 kSSGIMaxRays = 32;

    // Clamp SSGI parameters to finite, sane ranges. Call after loading settings
    // from disk (scene YAML / save-game), per the CLAUDE.md rule that floats read
    // from external data are validated with std::isfinite. The shader also clamps
    // at use-time, but persisted/edited settings should never carry NaN/Inf.
    inline void SanitizeSSGI(PostProcessSettings& s) noexcept
    {
        const auto finite = [](f32 v, f32 fallback) noexcept
        { return std::isfinite(v) ? v : fallback; };

        s.SSGIIntensity = std::clamp(finite(s.SSGIIntensity, 1.0f), 0.0f, 16.0f);
        s.SSGIMaxDistance = std::clamp(finite(s.SSGIMaxDistance, 8.0f), 0.1f, 10000.0f);
        s.SSGIThickness = std::clamp(finite(s.SSGIThickness, 0.5f), 0.001f, 1000.0f);
        s.SSGIStride = std::clamp(finite(s.SSGIStride, 0.25f), 0.001f, 100.0f);
        s.SSGIMaxSteps = std::clamp(s.SSGIMaxSteps, 1, kSSGIMaxSteps);
        s.SSGIRayCount = std::clamp(s.SSGIRayCount, 1, kSSGIMaxRays);
        s.SSGIEdgeFade = std::clamp(finite(s.SSGIEdgeFade, 0.1f), 0.0f, 0.5f);
        s.SSGITemporalFeedback = std::clamp(finite(s.SSGITemporalFeedback, 0.92f), 0.0f, 0.98f);
        // Radii are in trace-band pixels and the kernel is an 8-tap Poisson disc,
        // so a radius past ~16 leaves visible holes between taps rather than
        // blurring more. The upper bounds are the point at which the pattern
        // stops reading as a blur, not a performance cap.
        s.SSGIPreBlurRadius = std::clamp(finite(s.SSGIPreBlurRadius, 1.0f), 0.0f, kScreenSpaceMaxDenoiseRadius);
        s.SSGIPostBlurRadius = std::clamp(finite(s.SSGIPostBlurRadius, 4.0f), 0.0f, kScreenSpaceMaxDenoiseRadius);
    }

    // Upper bound for the contact-shadow march step count. MUST match the runtime
    // UBO upload clamp in RenderPipeline.cpp and the HARD_MAX_STEPS loop cap in
    // PostProcess_ContactShadow.glsl — a persisted/edited value above the runtime
    // cap is otherwise saved but silently ignored when rendering. Single source of
    // truth shared by the sanitizer and the upload path.
    inline constexpr i32 kContactShadowMaxSteps = 128;

    // Clamp contact-shadow parameters to finite, sane ranges. Call after loading
    // settings from disk (scene YAML / save-game), per the CLAUDE.md rule that
    // floats read from external data are validated with std::isfinite. The shader
    // also clamps at use-time, but persisted/edited settings should never carry
    // NaN/Inf.
    inline void SanitizeContactShadow(PostProcessSettings& s) noexcept
    {
        const auto finite = [](f32 v, f32 fallback) noexcept
        { return std::isfinite(v) ? v : fallback; };

        s.ContactShadowIntensity = std::clamp(finite(s.ContactShadowIntensity, 1.0f), 0.0f, 1.0f);
        s.ContactShadowMaxDistance = std::clamp(finite(s.ContactShadowMaxDistance, 1.0f), 0.01f, 1000.0f);
        s.ContactShadowThickness = std::clamp(finite(s.ContactShadowThickness, 0.3f), 0.001f, 1000.0f);
        s.ContactShadowStride = std::clamp(finite(s.ContactShadowStride, 0.04f), 0.001f, 100.0f);
        s.ContactShadowMaxSteps = std::clamp(s.ContactShadowMaxSteps, 1, kContactShadowMaxSteps);
        s.ContactShadowBias = std::clamp(finite(s.ContactShadowBias, 0.02f), 0.0f, 1.0f);
        s.ContactShadowEdgeFade = std::clamp(finite(s.ContactShadowEdgeFade, 0.1f), 0.0f, 0.5f);
    }

    // Clamp the auto-exposure parameters to a finite, ordered, sane range.
    // Call after loading settings from disk (scene YAML / save-game), per the
    // CLAUDE.md rule that floats read from external data are validated with
    // std::isfinite. The renderer also defends against bad values at use-time,
    // but persisted/edited settings should never carry NaN/Inf or min>max.
    inline void SanitizeAutoExposure(PostProcessSettings& s) noexcept
    {
        const auto finite = [](f32 v, f32 fallback) noexcept
        { return std::isfinite(v) ? v : fallback; };

        s.AutoExposureMinLogLuminance = finite(s.AutoExposureMinLogLuminance, -8.0f);
        s.AutoExposureMaxLogLuminance = finite(s.AutoExposureMaxLogLuminance, 3.5f);
        s.AutoExposureSpeedUp = std::max(0.0f, finite(s.AutoExposureSpeedUp, 3.0f));
        s.AutoExposureSpeedDown = std::max(0.0f, finite(s.AutoExposureSpeedDown, 1.0f));
        s.AutoExposureCompensation = std::clamp(finite(s.AutoExposureCompensation, 0.0f), -16.0f, 16.0f);
        s.AutoExposureMinExposure = std::max(0.0f, finite(s.AutoExposureMinExposure, 0.05f));
        s.AutoExposureMaxExposure = std::max(0.0f, finite(s.AutoExposureMaxExposure, 16.0f));
        s.AutoExposureLowPercentile = std::clamp(finite(s.AutoExposureLowPercentile, 0.80f), 0.0f, 1.0f);
        s.AutoExposureHighPercentile = std::clamp(finite(s.AutoExposureHighPercentile, 0.98f), 0.0f, 1.0f);

        if (s.AutoExposureMinLogLuminance > s.AutoExposureMaxLogLuminance)
            std::swap(s.AutoExposureMinLogLuminance, s.AutoExposureMaxLogLuminance);
        if (s.AutoExposureMinExposure > s.AutoExposureMaxExposure)
            std::swap(s.AutoExposureMinExposure, s.AutoExposureMaxExposure);
        if (s.AutoExposureLowPercentile > s.AutoExposureHighPercentile)
            std::swap(s.AutoExposureLowPercentile, s.AutoExposureHighPercentile);
    }

    // GPU-side UBO layout for post-process parameters (std140, binding 7)
    struct PostProcessUBOData
    {
        i32 TonemapOperator = 1; // Reinhard
        f32 Exposure = 1.0f;
        f32 Gamma = 2.2f;
        f32 BloomThreshold = 1.0f;

        f32 BloomIntensity = 0.5f;
        f32 VignetteIntensity = 0.3f;
        f32 VignetteSmoothness = 0.15f;
        f32 ChromaticAberrationIntensity = 0.005f;

        f32 DOFFocusDistance = 10.0f;
        f32 DOFFocusRange = 5.0f;
        f32 DOFBokehRadius = 3.0f;
        f32 MotionBlurStrength = 0.5f;

        i32 MotionBlurSamples = 8;
        f32 InverseScreenWidth = 0.0f;
        f32 InverseScreenHeight = 0.0f;
        // Deband dither amplitude for the tonemap output (occupies the former
        // padding slot — same std140 layout). Defaults to 0 so tests that
        // fill this struct directly measure the pure tonemap curve; the live
        // pipeline sets half an 8-bit LSB in UploadExecutionState.
        f32 DitherAmplitude = 0.0f;

        // Per-pass volatile data (re-uploaded before each effect)
        f32 TexelSizeX = 0.0f;
        f32 TexelSizeY = 0.0f;
        f32 CameraNear = 0.1f;
        f32 CameraFar = 1000.0f;

        // Display output (#1353), read by PostProcess_ToneMap.glsl and
        // DisplayEncode.glsl; DisplayOutput.h defines the spaces. Mode 0 (SDR)
        // leaves the tone map on its pre-#1353 path bit for bit, which is the
        // default a test filling this struct directly gets.
        i32 DisplayMode = 0; // DisplayOutputMode
        f32 DisplayPaperWhiteNits = 200.0f;
        f32 DisplayUIWhiteNits = 200.0f;
        f32 DisplayPeakNits = 1000.0f;

        f32 DisplayMinNits = 0.0f;
        f32 DisplayPad0 = 0.0f;
        // PostProcessSettings::DitherOrigin, in the view's own pixel rows.
        f32 DitherOriginX = 0.0f;
        f32 DitherOriginY = 0.0f;

        static constexpr u32 GetSize()
        {
            return sizeof(PostProcessUBOData);
        }
    };
    static_assert(sizeof(PostProcessUBOData) == 112, "PostProcessUBOData is a std140 mirror: 7 rows of 16 bytes");

    // GPU-side UBO layout for motion blur matrices (std140, binding 8)
    struct MotionBlurUBOData
    {
        glm::mat4 InverseViewProjection = glm::mat4(1.0f);
        glm::mat4 PrevViewProjection = glm::mat4(1.0f);
        // xy this frame's TAA jitter offset, zw the previous frame's, in
        // velocity units (CameraUBO::JitterUV): the camera-velocity
        // reconstruction subtracts them, as every velocity writer does (#1552).
        glm::vec4 JitterUV = glm::vec4(0.0f);

        static constexpr u32 GetSize()
        {
            return sizeof(MotionBlurUBOData);
        }
    };

    // GPU-side UBO layout for motion-blur per-pass flags (std140, binding 42).
    // Set by MotionBlurRenderPass each frame from whether a per-pixel velocity
    // texture resolved for this path. x = hasVelocityTexture (0/1): when 1 the
    // shader reads full camera+object motion from the velocity buffer on
    // geometry pixels; when 0 every pixel falls back to camera-only
    // reconstruction from depth.
    struct MotionBlurParamsUBOData
    {
        glm::vec4 Params = glm::vec4(0.0f); // x = hasVelocityTexture, yzw reserved

        static constexpr u32 GetSize()
        {
            return sizeof(MotionBlurParamsUBOData);
        }
    };

    // GPU-side UBO layout for TAA (std140, binding 32)
    struct TAAUBOData
    {
        // xyzw = feedback, sharpness, hasVelocityTexture (0/1),
        //        hasSurfaceHistory (0/1) — the #1256 coverage/profile term is
        //        inert without last frame's RT3 to compare against.
        glm::vec4 FeedbackSharpnessHasVelocity = glm::vec4(0.9f, 0.25f, 0.0f, 0.0f);
        // xyzw = 1/width, 1/height, hasHistory (0/1, #1348), pad
        glm::vec4 TexelSize = glm::vec4(0.0f);

        static constexpr u32 GetSize()
        {
            return sizeof(TAAUBOData);
        }
    };

    // GPU-side UBO layout for CAS / spatial-upscaler parameters (std140, binding 44).
    // Set by UpscalerRenderPass each frame. Mirrored on the CPU by CASMathTest so
    // the contrast-adaptive sharpening contract is pinned without a GL context.
    struct CASUBOData
    {
        // x = sharpness in [0,1] (remapped to the CAS peak coefficient in-shader),
        // y = 1/textureWidth, z = 1/textureHeight, w = pad.
        glm::vec4 Params = glm::vec4(0.5f, 0.0f, 0.0f, 0.0f);

        static constexpr u32 GetSize()
        {
            return sizeof(CASUBOData);
        }
    };

    static_assert(sizeof(CASUBOData) % 16 == 0, "CASUBOData must be 16-byte aligned for std140");
    static_assert(sizeof(CASUBOData) == 16, "CASUBOData std140 size drifted — update PostProcess_CAS.glsl layout");

    // Clamp the CAS parameters to a finite, sane range. Call after loading
    // settings from disk (scene YAML / save-game), per the CLAUDE.md rule that
    // floats read from external data are validated with std::isfinite. The shader
    // also clamps sharpness at use-time, but persisted/edited settings should
    // never carry NaN/Inf.
    inline void SanitizeCAS(PostProcessSettings& s) noexcept
    {
        const auto finite = [](f32 v, f32 fallback) noexcept
        { return std::isfinite(v) ? v : fallback; };

        s.CASSharpness = std::clamp(finite(s.CASSharpness, 0.5f), 0.0f, 1.0f);
    }

    // Clamp the cloud ground fade to its fraction. Call after loading settings
    // from disk: a NaN would reach every geometry pixel of the cloud composite.
    inline void SanitizeCloudGroundFade(PostProcessSettings& s) noexcept
    {
        s.CloudGroundFade = std::isfinite(s.CloudGroundFade) ? std::clamp(s.CloudGroundFade, 0.0f, 1.0f) : 0.0f;
    }

    // Clamp the sphere-proxy AO parameters to a finite, sane range (issue #710).
    // Call after loading settings from disk, per the CLAUDE.md rule that floats
    // read from external data are validated with std::isfinite. The clamps are
    // not cosmetic: a NaN MaxRadius makes every fitted proxy fail its `radius >
    // maxRadius` test in the direction that ADMITS it, and a NaN Strength
    // propagates straight into the AO buffer.
    inline void SanitizeSphereProxyAO(PostProcessSettings& s) noexcept
    {
        const auto finite = [](f32 v, f32 fallback) noexcept
        { return std::isfinite(v) ? v : fallback; };

        s.SphereProxyAOStrength = std::clamp(finite(s.SphereProxyAOStrength, 1.0f), 0.0f, 1.0f);
        // The bounds below are the SAME numbers the MCP field registry
        // (McpPostProcessSettings.h) and the editor panel's drag ranges advertise.
        // Three different maxima would mean a value one surface accepts is
        // silently truncated the first time another touches it.
        s.SphereProxyAOMaxRadius = std::clamp(finite(s.SphereProxyAOMaxRadius, 25.0f), 0.0f, 1000.0f);
        s.SphereProxyAOInfluenceScale = std::clamp(finite(s.SphereProxyAOInfluenceScale, 4.0f), 1.0f, 64.0f);
        s.SphereProxyAOMaxOcclusion = std::clamp(finite(s.SphereProxyAOMaxOcclusion, 1.0f), 0.0f, 1.0f);
        s.SphereProxyAOMaxProxies =
            std::clamp(s.SphereProxyAOMaxProxies, 0, static_cast<i32>(SphereProxyAO::kMaxProxies));
    }

    // GPU-side UBO layout for FSR1 EASU upscale constants (std140, binding 45).
    // Uploaded by EASURenderPass each frame from the render-resolution input and
    // the display-resolution output. EASU samples its 12-tap kernel in the source
    // texture: InputSizeAndTexel.xy is the actually-rendered region size in pixels
    // (renderWidth, renderHeight — output UV maps into this), and .zw is the
    // source texel size (1 / physicalTextureWidth, 1 / physicalTextureHeight)
    // since the DRS-rendered region lives in the corner of a full-size target.
    // SampleBounds.xy clamps tap UVs to the rendered region (= DRSUBOData
    // RenderScaleBounds) so EASU never samples uninitialised texels. Mirrored on
    // the CPU by EASUMathTest.
    struct EASUUBOData
    {
        // x = render viewport width, y = render viewport height (rendered region,
        // px); z = 1/physicalTextureWidth, w = 1/physicalTextureHeight (tap texel).
        glm::vec4 InputSizeAndTexel = glm::vec4(0.0f);
        // x = max U, y = max V (DRS bounds; clamp taps), z = sharpness/unused, w = pad.
        glm::vec4 SampleBounds = glm::vec4(1.0f, 1.0f, 0.0f, 0.0f);

        static constexpr u32 GetSize()
        {
            return sizeof(EASUUBOData);
        }
    };

    static_assert(sizeof(EASUUBOData) % 16 == 0, "EASUUBOData must be 16-byte aligned for std140");
    static_assert(sizeof(EASUUBOData) == 32, "EASUUBOData std140 size drifted — update PostProcess_EASU.glsl layout");

    // Clamp the FSR1 upscale parameters to a finite, sane range. Call after
    // loading settings from disk (scene YAML / save-game), per the CLAUDE.md rule
    // that floats read from external data are validated with std::isfinite. The
    // EASU/RCAS shaders also clamp at use-time, but persisted/edited settings
    // should never carry NaN/Inf or an out-of-range enum.
    inline void SanitizeUpscale(PostProcessSettings& s) noexcept
    {
        const auto finite = [](f32 v, f32 fallback) noexcept
        { return std::isfinite(v) ? v : fallback; };

        const i32 mode = static_cast<i32>(s.Upscale);
        if (mode < static_cast<i32>(UpscaleMode::Off) || mode > static_cast<i32>(UpscaleMode::UltraPerformance))
            s.Upscale = UpscaleMode::Off;

        s.RCASSharpness = std::clamp(finite(s.RCASSharpness, 0.5f), 0.0f, 1.0f);

        // Technique is a DISCRIMINATED value, so an out-of-range one falls back to
        // the constructor default rather than saturating — saturating an unknown
        // ordinal would silently select the other, valid, algorithm. Same reasoning
        // as OLO_SERIALIZE(Reject, ...) in the component codegen.
        const i32 technique = static_cast<i32>(s.Technique);
        if (technique < static_cast<i32>(UpscalerTechnique::Spatial) || technique > static_cast<i32>(UpscalerTechnique::Temporal))
            s.Technique = UpscalerTechnique::Spatial;

        s.FSR2Sharpness = std::clamp(finite(s.FSR2Sharpness, 0.5f), 0.0f, 1.0f);
    }

    // GPU-side UBO layout for Dynamic Resolution Scaling parameters (std140, binding 33).
    // RenderScaleBounds.xy = (renderWidth / physicalWidth, renderHeight / physicalHeight).
    // Screen-space passes that read DRS-scaled framebuffers clamp their UV to this range
    // so they never sample uninitialised texels beyond the rendered region.
    // Both components are 1.0 when DRS is inactive (scale == 1.0).
    struct DRSUBOData
    {
        glm::vec2 RenderScaleBounds = glm::vec2(1.0f);
        glm::vec2 Pad = glm::vec2(0.0f); // pad to 16 bytes (std140 vec2 alignment)

        static constexpr u32 GetSize()
        {
            return sizeof(DRSUBOData);
        }
    };

    // GPU-side UBO layout for SSAO parameters (std140, binding 9)
    struct SSAOUBOData
    {
        f32 Radius = 0.5f;
        f32 Bias = 0.025f;
        f32 Intensity = 1.0f;
        i32 Samples = 32;

        i32 ScreenWidth = 0;
        i32 ScreenHeight = 0;
        i32 DebugView = 0;
        f32 Pad1 = 0.0f;

        glm::mat4 Projection = glm::mat4(1.0f);
        glm::mat4 InverseProjection = glm::mat4(1.0f);
        // World-to-view rotation for the NORMAL input. The deferred G-Buffer
        // stores world-space normals and the forward scene target stores
        // view-space ones, so SSAORenderPass uploads the camera view there and
        // identity here -- the same split GTAORenderPass and
        // SphereProxyAORenderPass make with FrameBlackboard's
        // SceneNormalsAreViewSpace. Appended, so a reader declaring a prefix of
        // the block (PostProcess_SSAOApply.glsl) is unaffected.
        glm::mat4 View = glm::mat4(1.0f);

        static constexpr u32 GetSize()
        {
            return sizeof(SSAOUBOData);
        }
    };

    // GPU-side UBO layout for screen-space reflections (std140, binding 38).
    // All math the PostProcess_SSR.glsl ray march needs: camera matrices to
    // reconstruct/project view-space positions, plus the ray-march parameters.
    // Mirrored on the CPU by ScreenSpaceReflectionMathTest so the contract is
    // pinned without a GL context.
    struct SSRUBOData
    {
        glm::mat4 Projection = glm::mat4(1.0f);
        glm::mat4 InverseProjection = glm::mat4(1.0f);
        glm::mat4 View = glm::mat4(1.0f);

        // x = MaxSteps, y = MaxDistance (view units), z = Thickness, w = Stride (view units)
        glm::vec4 RayParams = glm::vec4(64.0f, 40.0f, 0.8f, 0.25f);
        // x = Intensity, y = MaxRoughness, z = EdgeFade (UV), w = BinarySearchSteps
        glm::vec4 ShadeParams = glm::vec4(1.0f, 0.6f, 0.1f, 6.0f);
        // x = width, y = height, z = 1/width, w = 1/height
        glm::vec4 ScreenParams = glm::vec4(0.0f);
        // x = DebugView (0/1), y = StochasticFrameIndex,
        // z = TierDebugView (0/1), w = RayTierActive (0/1).
        //
        // (DenoiseParams.y below, otherwise unused, is the hit-distance tap:
        // 1 makes the trace write its hit distance into the guide plane's
        // alpha instead of its confidence, issue #1526.)
        //
        // The last two are the reflection-hierarchy tier debug view (#1057). It
        // is composited in SSR's composite draw because that draw is the only
        // point in the frame where every tier's confidence is reachable at once:
        // SSR's own from the guide plane's alpha, the ray-query tier's from the
        // alpha of the colour it handed SSR, and probe/IBL's as the residual.
        // w says whether that alpha means anything — every other pass in the
        // chain writes 1.0 there.
        glm::vec4 Flags = glm::vec4(0.0f);
        // Min-depth HZB acceleration (#284). x = HZB UVFactor.x, y = HZB
        // UVFactor.y (hzbUV = screenUV * UVFactor), z = HZB mip count, w =
        // UseHiZ (0 = pure linear march, 1 = hierarchical-Z skip). The HZB
        // texture itself is bound separately at TEX_SSR_HZB.
        glm::vec4 HZBParams = glm::vec4(1.0f, 1.0f, 1.0f, 0.0f);
        // Temporal resolve (issue #902), shared by PostProcess_SSRResolve.glsl
        // and PostProcess_SSRComposite.glsl (both read this same block).
        // x = Feedback, y = HasVelocity (0/1), z = HistoryUsable (0/1 — the
        // resolve toggle AND a valid previous frame), w = neighbourhood clip
        // gamma. z is what makes the FIRST frame correct: with no history the
        // resolve must output the current frame, not blend against garbage.
        glm::vec4 TemporalParams = glm::vec4(0.92f, 0.0f, 0.0f, 1.25f);
        // Denoiser chain (issue #708). No trace-band lane: SSR stays at full
        // resolution, because a reflection carries the sharpest detail in the
        // frame and a half-resolution trace loses exactly that.
        // x = PreBlurRadius (px), y = unused, z = PostBlurMaxRadius, w = unused
        glm::vec4 DenoiseParams = glm::vec4(2.0f, 0.0f, 3.0f, 0.0f);
        // x = PlaneTolerance (relative), y = NormalPower, z = RoughnessKnee,
        // w = MaxRoughness — the TRACE's own cutoff, so the spatial stages can
        // reject taps it deliberately produced a zero delta for instead of
        // averaging those zeros into a rough neighbour.
        glm::vec4 DenoiseGuide = glm::vec4(kSSGIDenoisePlaneTolerance, kSSGIDenoiseNormalPower,
                                           kSSRDenoiseRoughnessKnee, 0.8f);

        static constexpr u32 GetSize()
        {
            return sizeof(SSRUBOData);
        }
    };

    static_assert(sizeof(SSRUBOData) % 16 == 0, "SSRUBOData must be 16-byte aligned for std140");
    static_assert(sizeof(SSRUBOData) == 320, "SSRUBOData std140 size drifted — update PostProcess_SSR.glsl layout");

    // GPU-side UBO layout for screen-space global illumination (std140, binding 40).
    // All math the PostProcess_SSGI.glsl hemisphere gather needs: camera matrices
    // to reconstruct/project view-space positions, plus the ray-march + shading
    // parameters. Mirrored on the CPU by ScreenSpaceGIMathTest so the contract is
    // pinned without a GL context.
    struct SSGIUBOData
    {
        glm::mat4 Projection = glm::mat4(1.0f);
        glm::mat4 InverseProjection = glm::mat4(1.0f);
        glm::mat4 View = glm::mat4(1.0f);

        // x = MaxSteps, y = MaxDistance (view units), z = Thickness, w = Stride (view units)
        glm::vec4 RayParams = glm::vec4(24.0f, 8.0f, 0.5f, 0.25f);
        // x = Intensity, y = RayCount, z = EdgeFade (UV), w = unused
        glm::vec4 ShadeParams = glm::vec4(1.0f, 8.0f, 0.1f, 0.0f);
        // x = width, y = height, z = 1/width, w = 1/height
        glm::vec4 ScreenParams = glm::vec4(0.0f);
        // x = DebugView (0/1), y = StochasticFrameIndex, zw = pad
        glm::vec4 Flags = glm::vec4(0.0f);
        // Temporal resolve (issue #902) — same lanes as SSRUBOData::TemporalParams.
        glm::vec4 TemporalParams = glm::vec4(0.92f, 0.0f, 0.0f, 1.25f);
        // Denoiser chain (issue #708). TraceParams is the resolution the trace,
        // pre-blur, resolve and post-blur actually run at — half of ScreenParams
        // with SSGIHalfResolution on, equal to it otherwise. SSGIRenderPass
        // patches it in Execute() rather than RenderPipeline filling it, for the
        // same reason TemporalParams' runtime lanes are patched there: only
        // Execute knows the size the graph actually allocated the signal targets
        // at, and a value derived from the settings would be wrong on the frame
        // a resize lands.
        // x = trace width, y = trace height, z = 1/width, w = 1/height
        glm::vec4 TraceParams = glm::vec4(1.0f, 1.0f, 1.0f, 1.0f);
        // x = PreBlurRadius (px), y = PostBlurMinRadius, z = PostBlurMaxRadius, w = VarianceKnee
        glm::vec4 DenoiseParams = glm::vec4(1.0f, 0.0f, 4.0f, kSSGIDenoiseVarianceKnee);
        // x = PlaneTolerance (relative), y = NormalPower, z = TargetHistoryLength, w = RayDistribution (0/1)
        glm::vec4 DenoiseGuide = glm::vec4(kSSGIDenoisePlaneTolerance, kSSGIDenoiseNormalPower,
                                           kSSGIDenoiseTargetHistoryLength, 1.0f);
        // THE LADDER SSGI REPLACES (issue #1336). The trace re-selects the
        // ambient ladder's diffuse rung at its receiver — the same function the
        // lighting pass shaded it with — so it can hand back the fraction of it
        // the on-screen hits now answer for instead of adding the hits on top.
        // x = EnableIBL, y = EnableLightProbes, z = IBLIntensity (the deferred
        // pass's DeferredLightingControls lanes), w = unused
        glm::vec4 LadderParams = glm::vec4(0.0f, 0.0f, 1.0f, 0.0f);
        // The screen-space AO the lighting pass multiplied the ambient by, so
        // the replaced fraction is the ambient the frame actually carries.
        // x = live, y = strength, z/w = reconstruction projection (2,2) / (3,2)
        glm::vec4 ScreenAOParams = glm::vec4(0.0f);
        // Issue #1336: inverse of the RENDER-RELATIVE view, read by the trace to
        // place its ladder sample in the space the probe-volume bounds are
        // uploaded in (the lit passes subtract the render origin for the same
        // reason). `View` above is the absolute view the marcher needs.
        glm::mat4 InverseRelativeView = glm::mat4(1.0f);

        static constexpr u32 GetSize()
        {
            return sizeof(SSGIUBOData);
        }
    };

    static_assert(sizeof(SSGIUBOData) % 16 == 0, "SSGIUBOData must be 16-byte aligned for std140");
    static_assert(sizeof(SSGIUBOData) == 416, "SSGIUBOData std140 size drifted — update PostProcess_SSGI.glsl layout");

    // GPU-side UBO layout for screen-space contact shadows (std140, binding 41).
    // All math the PostProcess_ContactShadow.glsl ray march needs: camera matrices
    // to reconstruct/project view-space positions, the world-space toward-light
    // direction, plus the ray-march + shading parameters. Mirrored on the CPU by
    // ContactShadowMathTest so the contract is pinned without a GL context.
    struct ContactShadowUBOData
    {
        glm::mat4 Projection = glm::mat4(1.0f);
        glm::mat4 InverseProjection = glm::mat4(1.0f);
        glm::mat4 View = glm::mat4(1.0f);

        // xyz = world-space direction TOWARD the light (normalized, = -lightTravelDir),
        // w = HasDirectionalLight (0/1). When 0 the pass passes the colour through.
        glm::vec4 LightDirection = glm::vec4(0.0f, 1.0f, 0.0f, 0.0f);
        // x = MaxSteps, y = MaxDistance (view units), z = Thickness, w = Stride (view units)
        glm::vec4 RayParams = glm::vec4(24.0f, 1.0f, 0.3f, 0.04f);
        // x = Intensity, y = EdgeFade (UV), z = Bias (depth-proportional), w = unused
        glm::vec4 ShadeParams = glm::vec4(1.0f, 0.1f, 0.02f, 0.0f);
        // x = width, y = height, z = 1/width, w = 1/height
        glm::vec4 ScreenParams = glm::vec4(0.0f);
        // x = DebugView (0/1), yzw = pad
        glm::vec4 Flags = glm::vec4(0.0f);

        static constexpr u32 GetSize()
        {
            return sizeof(ContactShadowUBOData);
        }
    };

    static_assert(sizeof(ContactShadowUBOData) % 16 == 0, "ContactShadowUBOData must be 16-byte aligned for std140");
    static_assert(sizeof(ContactShadowUBOData) == 272, "ContactShadowUBOData std140 size drifted — update PostProcess_ContactShadow.glsl layout");
    // Snow rendering settings (scene-level, separate from PostProcess)
    // How one kind of snow looks (issue #2165). Six of these describe a mountain;
    // the ground's snow state mixes them per pixel (include/SnowSurface.glsl).
    struct SnowSurfaceLook
    {
        glm::vec3 Albedo = glm::vec3(0.9f);
        // Also decides the sparkle: loose crystals (rough) glint, crust and wet
        // snow (smooth) shine instead. The deferred light pass knows only this.
        f32 Roughness = 0.8f;
        f32 Relief = 1.0f; // Multiplier on this kind's ripples, tracks or pits

        bool operator==(const SnowSurfaceLook&) const = default;
    };

    // Snow whose depth and condition come from a map the game publishes
    // (Scene::SetSnowSurface, Snow/SnowSurfaceMap.h) instead of from height and
    // slope alone. It acts only while a map is published, and does not need
    // SnowSettings::Enabled, which is the procedural cover's own switch.
    struct SnowSurfaceSettings
    {
        bool Enabled = false;

        SnowSurfaceLook Powder{ glm::vec3(0.93f, 0.94f, 0.95f), 0.90f, 1.0f };
        SnowSurfaceLook Packed{ glm::vec3(0.87f, 0.89f, 0.91f), 0.78f, 1.0f }; // wind-packed and settled
        SnowSurfaceLook Groomed{ glm::vec3(0.90f, 0.91f, 0.92f), 0.70f, 1.0f };
        SnowSurfaceLook Tracked{ glm::vec3(0.83f, 0.85f, 0.88f), 0.80f, 1.0f }; // skied out
        SnowSurfaceLook Ice{ glm::vec3(0.66f, 0.73f, 0.79f), 0.24f, 1.0f };
        SnowSurfaceLook Wet{ glm::vec3(0.74f, 0.76f, 0.78f), 0.46f, 1.0f };

        // Surfaces steeper than this shed their snow (normal.y, on the height
        // map's own normal): full cover above SlopeStart, bare rock below SlopeFull.
        f32 SlopeStart = 0.66f;
        f32 SlopeFull = 0.50f;
        // Metres of snow at which ground of ordinary roughness is half covered.
        // Above roughly three times this nothing shows through.
        f32 HalfCoverDepth = 0.06f;

        f32 WindDirectionDegrees = 90.0f; // The way the prevailing wind blows, from world +Z toward +X
        f32 CorduroySpacing = 0.045f;     // Metres between a groomer's comb lines
        f32 GroomerWidth = 5.5f;          // Metres per groomer pass

        // How much of a published canopy load the foliage shows, and the crown's snow colour.
        f32 TreeSnow = 1.0f;
        glm::vec3 TreeAlbedo = glm::vec3(0.90f, 0.92f, 0.94f);

        bool operator==(const SnowSurfaceSettings&) const = default;
    };

    struct SnowSettings
    {
        bool Enabled = false;

        // Coverage parameters
        f32 HeightStart = -5.0f; // World-Y where snow starts appearing
        f32 HeightFull = 5.0f;   // World-Y where snow reaches full coverage
        f32 SlopeStart = 0.7f;   // Normal.y threshold where snow starts reducing
        f32 SlopeFull = 0.3f;    // Normal.y threshold where snow is gone

        // Snow material
        glm::vec3 Albedo = glm::vec3(0.92f, 0.93f, 0.98f);
        f32 Roughness = 0.65f;

        // Subsurface scattering (issue #1451). SSSIntensity is the fraction of
        // a snow pixel's DIFFUSE light the blur redistributes (strength =
        // snowWeight * SSSIntensity, 0..1); it acts only with SSSBlurEnabled.
        // SSSColor is carried and serialized but NOT READ by any shader: in
        // the old per-light snow BRDF it tinted a transmission term that the
        // BRDF's own cosine always multiplied by zero, so it never changed a
        // pixel, and the snow layer that replaced that BRDF has no such term.
        glm::vec3 SSSColor = glm::vec3(0.4f, 0.6f, 0.9f);
        f32 SSSIntensity = 0.6f;

        // Sparkle
        f32 SparkleIntensity = 0.8f;
        f32 SparkleDensity = 80.0f;
        f32 SparkleScale = 1.0f;

        // Normal perturbation
        f32 NormalPerturbStrength = 0.25f;

        // Wind drift (snow coverage responds to wind direction)
        f32 WindDriftFactor = 0.0f; // 0 = no wind effect, 1 = full wind-driven accumulation bias

        // SSS blur pass
        bool SSSBlurEnabled = false;
        f32 SSSBlurRadius = 2.0f;
        f32 SSSBlurFalloff = 1.0f;

        // Snow from a published map (issue #2165)
        SnowSurfaceSettings Surface;

        bool operator==(const SnowSettings&) const = default;
    };

    // GPU-side UBO layout for snow parameters (std140, binding 13)
    struct SnowUBOData
    {
        // vec4(HeightStart, HeightFull, SlopeStart, SlopeFull)
        glm::vec4 CoverageParams = glm::vec4(-5.0f, 5.0f, 0.7f, 0.3f);
        // vec4(Albedo.rgb, Roughness)
        glm::vec4 AlbedoAndRoughness = glm::vec4(0.92f, 0.93f, 0.98f, 0.65f);
        // vec4(SSSColor.rgb, SSSIntensity)
        glm::vec4 SSSColorAndIntensity = glm::vec4(0.4f, 0.6f, 0.9f, 0.6f);
        // vec4(SparkleIntensity, SparkleDensity, SparkleScale, NormalPerturbStrength)
        glm::vec4 SparkleParams = glm::vec4(0.8f, 80.0f, 1.0f, 0.25f);
        // vec4(AnySnow, WindDriftFactor, map published and enabled, procedural cover enabled)
        glm::vec4 Flags = glm::vec4(0.0f);

        // The published map (issue #2165). uv = (dot(MapU.xyz, (x, z, 1)), dot(MapV.xyz, (x, z, 1)))
        // in ABSOLUTE world metres. MapU.w / MapV.w: state cells across / down.
        glm::vec4 MapU = glm::vec4(0.0f);
        glm::vec4 MapV = glm::vec4(0.0f);
        // vec4(max encoded depth, radians per pixel, detail level, run map cells across)
        glm::vec4 MapInfo = glm::vec4(0.0f);
        // vec4(x, z of the wind direction, lowest Y, highest Y of OutsideDepth)
        glm::vec4 WindAndOutside = glm::vec4(0.0f);
        // Metres of snow at eight heights, for ground outside the map
        glm::vec4 OutsideDepth[2] = {};
        // vec4(SlopeStart, SlopeFull, HalfCoverDepth, GroomerWidth)
        glm::vec4 SurfaceShape = glm::vec4(0.0f);
        // vec4(CorduroySpacing, powder, wetness, canopy load outside the map)
        glm::vec4 SurfaceShape2 = glm::vec4(0.0f);
        // vec4(TreeAlbedo.rgb, TreeSnow)
        glm::vec4 TreeSnow = glm::vec4(0.0f);
        // Powder, Packed, Groomed, Tracked, Ice, Wet: vec4(Albedo.rgb, Roughness)
        glm::vec4 Look[6] = {};
        // The same six kinds' Relief: vec4(Powder, Packed, Groomed, Tracked), vec4(Ice, Wet, pad, pad)
        glm::vec4 LookRelief[2] = {};

        static constexpr u32 GetSize()
        {
            return sizeof(SnowUBOData);
        }
    };

    // GPU-side UBO layout for SSS blur parameters (std140, binding 14)
    struct SSSUBOData
    {
        // vec4(BlurRadius, BlurFalloff, ScreenWidth, ScreenHeight)
        glm::vec4 BlurParams = glm::vec4(2.0f, 1.0f, 0.0f, 0.0f);
        // vec4(Enabled, Strength = SnowSettings::SSSIntensity, pad, pad)
        glm::vec4 Flags = glm::vec4(0.0f);

        static constexpr u32 GetSize()
        {
            return sizeof(SSSUBOData);
        }
    };

    // -------------------------------------------------------------------------
    // Skin diffusion (issue #1241)
    // -------------------------------------------------------------------------

    // The renderer's side of skin scattering. It decides whether the PASS RUNS;
    // whether a given profile is diffused at all is the profile's own
    // `EvaluationModel`, and no setting here overrides that. The two are
    // separate for the reason ADR 0024 gives — turning a renderer switch on must
    // not restate every authored head.
    //
    // NOT in SSSUBOData and not in SnowSettings: the existing SSS blur is snow's
    // wrap-lighting mask (SSS_Blur.glsl, MaterialKind.h), it blurs the COMBINED
    // scene colour, and sharing a settings block with it is how "make skin less
    // waxy" ends up changing snow.
    struct SkinDiffusionSettings
    {
        // Master switch. Off costs nothing: the pass is culled out of the graph
        // and the aux target is never allocated.
        bool Enabled = true;

        // Taps per axis. See SkinDiffusionQuality in Renderer/SkinDiffusion.h
        // for the measured quality of each tier.
        SkinDiffusionQuality Quality = SkinDiffusionQuality::Medium;

        // How hard a depth discontinuity has to be before a tap is rejected,
        // as a MULTIPLE of the kernel's own world-space support. Unitless.
        //
        // Scaled by the support rather than fixed in metres so the test means
        // the same thing on a close-up and at conversational distance: a tap two
        // scattering radii deeper than the centre is on another surface, whatever
        // the camera is doing. Below about 0.5 the filter starts rejecting the
        // curvature of the cheek itself.
        f32 DepthRejectionScale = 2.0f;

        // Global multiplier on the screen-space radius, for art direction. 1 is
        // the physical answer; the slider exists because "physically correct and
        // slightly too much" is a real note to get on a face.
        f32 RadiusScale = 1.0f;

        bool operator==(const SkinDiffusionSettings&) const = default;
    };

    // GPU-side UBO layout for the skin diffusion pass (std140, binding 14 —
    // shared with SSSUBOData, see UBO_SSS in ShaderBindingLayout.h). Mirrors the
    // `SkinDiffusionParams` block in SkinDiffusion.glsl.
    struct SkinDiffusionUBOData
    {
        // x = tap count (float, exact small integer)
        // y = blur axis: 0 = horizontal, 1 = vertical
        // z = viewport width in pixels of the target being blurred
        // w = viewport height in pixels of the target being blurred
        glm::vec4 PassParams = glm::vec4(1.0f, 0.0f, 0.0f, 0.0f);

        // x = projection scale Y, P[1][1] of the projection matrix
        // y = P[2][2], z = P[3][2] — the depth-linearisation pair, the same two
        //     coefficients GTAO's u_DepthLinearize{A,B} carry. The projection
        //     matrix rather than near/far, because that form works for any
        //     projection the camera actually has, including an infinite far
        //     plane, and because two shaders disagreeing about what a depth
        //     texel means is a bug that gets chased in the wrong file.
        // w = depth rejection scale, unitless (SkinDiffusionSettings)
        glm::vec4 ProjectionParams = glm::vec4(1.0f, -1.0f, -0.2f, 2.0f);

        // Per slot: x = support radius MILLIMETRES (0 disables the slot),
        // y = radius scale, z/w reserved. Indexed by the three-bit profile slot
        // the aux target's alpha names.
        std::array<glm::vec4, kMaxSkinProfileSlots> SlotParams{};

        // Per slot, per tap, row-major [slot * kMaxSkinDiffusionTaps + tap]:
        // x = normalised offset in [-1, 1], yzw = per-channel weight.
        std::array<glm::vec4, kMaxSkinProfileSlots * kMaxSkinDiffusionTaps> Taps{};

        static constexpr u32 GetSize()
        {
            return sizeof(SkinDiffusionUBOData);
        }
    };
    static_assert(sizeof(SkinDiffusionUBOData) % 16 == 0,
                  "SkinDiffusionUBOData must be 16-byte aligned for std140");
    static_assert(sizeof(SkinDiffusionUBOData) == 32 + (kMaxSkinProfileSlots * 16) +
                                                      (kMaxSkinProfileSlots * kMaxSkinDiffusionTaps * 16),
                  "SkinDiffusionUBOData no longer matches the SkinDiffusionParams block in SkinDiffusion.glsl");
    // GL 4.6 guarantees 16 KB for a uniform block; this is the one number that
    // would break the feature on a conforming driver rather than in a test.
    static_assert(sizeof(SkinDiffusionUBOData) <= 16384,
                  "SkinDiffusionUBOData exceeds the GL 4.6 guaranteed uniform block size");

    // Snow accumulation & deformation settings (scene-level)
    struct SnowAccumulationSettings
    {
        bool Enabled = false;

        // Accumulation
        f32 AccumulationRate = 0.02f; // Meters of snow per second when snowing
        f32 MaxDepth = 0.5f;          // Maximum snow depth (meters)
        f32 MeltRate = 0.005f;        // Meters of snow lost per second (temperature-driven)
        f32 RestorationRate = 0.01f;  // How fast deformed snow fills back in (m/s)

        // Displacement
        f32 DisplacementScale = 1.0f; // Multiplier for vertex displacement from snow depth

        // Clipmap
        u32 ClipmapResolution = 2048; // Texels per axis for the snow depth texture
        f32 ClipmapExtent = 128.0f;   // World-space side length of innermost clipmap ring (meters)
        u32 NumClipmapRings = 3;      // Number of clipmap LOD rings

        // Physics
        f32 SnowDensity = 0.3f; // Density factor for compaction (0 = powder, 1 = packed ice)

        bool operator==(const SnowAccumulationSettings&) const = default;
    };

    // GPU-side UBO layout for snow accumulation (std140, binding 16)
    // Contains clipmap matrices + accumulation parameters
    struct SnowAccumulationUBOData
    {
        static constexpr u32 MAX_CLIPMAP_RINGS = 3;

        // Orthographic view-projection for each clipmap ring (top-down)
        glm::mat4 ClipmapViewProj[MAX_CLIPMAP_RINGS] = { glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f) };
        // vec4(centerX, centerZ, extent, invExtent) per ring
        glm::vec4 ClipmapCenterAndExtent[MAX_CLIPMAP_RINGS] = { glm::vec4(0.0f), glm::vec4(0.0f), glm::vec4(0.0f) };
        // vec4(AccumulationRate, MaxDepth, MeltRate, RestorationRate)
        glm::vec4 AccumulationParams = glm::vec4(0.02f, 0.5f, 0.005f, 0.01f);
        // vec4(DisplacementScale, SnowDensity, Enabled, NumRings)
        glm::vec4 DisplacementParams = glm::vec4(1.0f, 0.3f, 0.0f, 3.0f);

        static constexpr u32 GetSize()
        {
            return sizeof(SnowAccumulationUBOData);
        }
    };

    // Snow ejecta particle settings (scene-level)
    struct SnowEjectaSettings
    {
        bool Enabled = false;                                  // Whether snow deformers emit ejecta particles
        u32 ParticlesPerDeform = 8;                            // Particles emitted per deformer stamp per frame
        f32 EjectaSpeed = 2.5f;                                // Base outward velocity (m/s)
        f32 SpeedVariance = 0.8f;                              // Random speed variation factor (0–1)
        f32 UpwardBias = 0.6f;                                 // Fraction of velocity directed upward vs outward
        f32 LifetimeMin = 0.4f;                                // Minimum particle lifetime (seconds)
        f32 LifetimeMax = 1.2f;                                // Maximum particle lifetime (seconds)
        f32 InitialSize = 0.04f;                               // Starting particle size (meters)
        f32 SizeVariance = 0.02f;                              // Random size variation (meters)
        f32 GravityScale = 0.3f;                               // Gravity multiplier (snow falls slowly)
        f32 DragCoefficient = 2.0f;                            // Air drag for quick deceleration
        glm::vec4 Color = glm::vec4(0.95f, 0.97f, 1.0f, 0.7f); // RGBA snow puff color
        f32 VelocityThreshold = 0.1f;                          // Min deformer speed to emit (m/s)
        u32 MaxParticles = 8192;                               // Max GPU particles in the ejecta pool

        // --- Advanced Simulation (modify with care) ---
        f32 WindInfluence = 0.5f;     // How strongly wind affects snow puffs (0–1)
        f32 NoiseStrength = 0.3f;     // Turbulence intensity for organic motion
        f32 NoiseFrequency = 2.0f;    // Spatial frequency of turbulence noise
        f32 GroundY = 0.0f;           // Ground plane Y for collision
        f32 CollisionBounce = 0.0f;   // Bounce factor on ground hit (0 = no bounce)
        f32 CollisionFriction = 1.0f; // Friction on ground contact (1 = full stop)

        bool operator==(const SnowEjectaSettings&) const = default;
    };

    // Fog mode constants (match FogCommon.glsl defines)
    enum class FogMode : i32
    {
        Linear = 0,
        Exponential = 1,
        ExponentialSquared = 2
    };

    // Fog & atmospheric scattering settings (scene-level)
    struct FogSettings
    {
        bool Enabled = false;
        FogMode Mode = FogMode::ExponentialSquared;

        // Base fog
        // The colour in a scene without a computed sky. With one the fog takes the
        // sky's (SkyLightState), and this stands aside.
        glm::vec3 Color = glm::vec3(0.5f, 0.6f, 0.7f);
        f32 Density = 0.02f; // For Exponential / Exponential² modes
        f32 Start = 10.0f;   // For Linear mode (near plane)
        f32 End = 300.0f;    // For Linear mode (far plane)

        // Height fog
        f32 HeightFalloff = 0.1f; // Density decay rate above reference height
        f32 HeightOffset = 0.0f;  // Sea-level reference for height fog

        // Opacity
        f32 MaxOpacity = 1.0f; // Clamp fog factor (0 = no fog, 1 = fully opaque at distance)

        // Atmospheric scattering
        bool EnableScattering = false;
        f32 RayleighStrength = 1.0f;
        f32 MieStrength = 0.005f;
        f32 MieDirectionality = 0.76f;                            // Henyey-Greenstein g (0 = isotropic, ~1 = full forward scatter)
        glm::vec3 RayleighColor = glm::vec3(0.27f, 0.51f, 0.83f); // Sky blue
        f32 SunIntensity = 22.0f;

        // Volumetric ray-marching
        bool EnableVolumetric = false;
        i32 VolumetricSamples = 32;        // Ray-march steps (16-64)
        f32 AbsorptionCoefficient = 0.02f; // Beer-Lambert absorption (separate from scatter density)

        // Noise / turbulence (modulates fog density spatially)
        bool EnableNoise = false;
        f32 NoiseScale = 0.01f;    // 3D noise spatial frequency (world-space)
        f32 NoiseSpeed = 0.1f;     // Animation speed (units/sec)
        f32 NoiseIntensity = 0.3f; // Noise modulation strength (0 = uniform, 1 = full variation)

        // Volumetric light shafts (god rays through shadow map)
        bool EnableLightShafts = false;
        f32 LightShaftIntensity = 1.0f; // In-scattering boost for lit volume samples

        // Volumetric SELF-shadowing (issue #723) — the fog cascade of the
        // shared volumetric shadow map: the medium's own density attenuates
        // the light path, not just the view ray. Rides the FROXEL path
        // (EnableVolumetric); the analytic fallback has no per-sample march to
        // attach a transmittance to.
        bool EnableVolumetricSelfShadow = true;
        f32 VolumetricSelfShadowStrength = 1.0f;
        // World extent of the cascade's camera-centred window — a FLOOR, not
        // the final size. The window always reaches at least the froxel
        // volume's far plane (clamp(End, 20, 500)), because any froxel outside
        // it reads back unshadowed and the boundary shows up as a lighting
        // seam. Fog volumes reaching further still widen it, up to 4x.
        f32 VolumetricSelfShadowExtent = 300.0f;

        // Haze over kilometres (issue #2173). Clean air scatters blue four times as much
        // as red, dust and mist all colours alike. 0 = mist only, one veil for every
        // colour; 1 = clean air only. The far mountains turn blue by it while the near
        // ones keep their colours. Not for the froxel path, which has one transmittance. With a
        // weather director it is a clear day's share: rain and snow add grey haze to the same air.
        f32 AirShare = 0.0f;
        // How much thicker the fog is with the sun low or down than at noon. 1 = the same.
        // Needs a clock (TimeOfDayComponent).
        f32 LowSunDensity = 1.0f;

        // Rayleigh extinction at 650, 550 and 450 nm over that at 550: wavelength^-4.
        static constexpr glm::vec3 kAirExtinction{ 0.51f, 1.0f, 2.23f };

        // FogUBOData::AirParams: each colour's density over Density, and whether they differ.
        // `left` is the part of AirShare the weather leaves (RendererSceneState::FogAirLeft).
        [[nodiscard]] glm::vec4 PackAirParams(f32 left = 1.0f) const
        {
            const f32 share = AirShare * left;
            return glm::vec4(glm::mix(glm::vec3(1.0f), kAirExtinction, share), share > 0.0f ? 1.0f : 0.0f);
        }

        bool operator==(const FogSettings&) const = default;
    };

    // What a computed sky (Atmosphere/ClearAir.h) sheds on the things that are lit
    // by it without its cube map: fog, distant haze and clouds.
    struct SkyLightState
    {
        // AtmosphereSky::kFogLightSteps: the sky four degrees up, by the angle to the sun.
        static constexpr u32 kFogSteps = 16;

        bool Active = false; // false: no computed sky, everything keeps its authored colour
        std::array<glm::vec3, kFogSteps> Fog{};
        glm::vec3 TowardSun = glm::vec3(0.0f, 1.0f, 0.0f); // the angle's zero; at night the directional light is the moon
        glm::vec3 MeanLight = glm::vec3(0.0f);             // the radiance averaged over all directions, by day and by night
        glm::vec4 Cover = glm::vec4(0.0f);                 // rgb = what a closed cloud cover sends down, overhead; w = how closed it is
        f32 CoverAtHorizon = 1.0f;                         // the same at the horizon, over overhead
        // The sun's light at the ground over what a high sun in clear air gives: what
        // the authored glow of the sun in fog (FogSettings::SunIntensity) goes with.
        f32 SunShare = 1.0f;
    };

    // GPU-side UBO layout for fog parameters (std140, binding 17)
    struct FogUBOData
    {
        // vec4(Color.rgb, Density)
        glm::vec4 ColorAndDensity = glm::vec4(0.5f, 0.6f, 0.7f, 0.02f);
        // vec4(Start, End, HeightFalloff, HeightOffset)
        glm::vec4 DistanceParams = glm::vec4(10.0f, 300.0f, 0.1f, 0.0f);
        // vec4(RayleighStrength, MieStrength, MieG, SunIntensity)
        glm::vec4 ScatterParams = glm::vec4(1.0f, 0.005f, 0.76f, 22.0f);
        // vec4(RayleighColor.rgb, MaxOpacity)
        glm::vec4 RayleighColorAndMaxOpacity = glm::vec4(0.27f, 0.51f, 0.83f, 1.0f);
        // vec4(SunDirection.xyz, fogFrameIndex) — w = temporal jitter frame counter
        glm::vec4 SunDirection = glm::vec4(0.0f, -1.0f, 0.0f, 0.0f);
        // vec4(Enabled, Mode, ScatteringEnabled, VolumetricEnabled)
        glm::vec4 Flags = glm::vec4(0.0f);
        // vec4(NoiseScale, NoiseSpeed, NoiseIntensity, Time)
        glm::vec4 NoiseParams = glm::vec4(0.01f, 0.1f, 0.3f, 0.0f);
        // vec4(VolumetricSamples, AbsorptionCoeff, LightShaftIntensity, LightShaftsEnabled)
        glm::vec4 VolumetricParams = glm::vec4(32.0f, 0.02f, 1.0f, 0.0f);
        // rgb = what ColorAndDensity.rgb is multiplied by, by the angle to the sun
        // (fogColorToward() in FogCommon.glsl). All 1 without a computed sky; the sky's
        // light under one, and the colour above is white. The w of the first three is
        // the direction toward the sun.
        std::array<glm::vec4, SkyLightState::kFogSteps> SkyLight = []()
        {
            std::array<glm::vec4, SkyLightState::kFogSteps> white{};
            white.fill(glm::vec4(1.0f, 1.0f, 1.0f, 0.0f));
            white[1].w = 1.0f;
            return white;
        }();

        // vec4(density of red, green and blue over Density, 1 if they differ)
        glm::vec4 AirParams = glm::vec4(1.0f, 1.0f, 1.0f, 0.0f);

        // What heavy snow adds (PrecipitationVeil, include/SnowVeil.glsl). All 0: nothing.
        // vec4(how many flakes the near and the far sheet have, 0-1, the distance of each in metres)
        glm::vec4 SnowSheets = glm::vec4(0.0f);
        // vec4(how far the near sheet and the far one have moved over the picture, in half heights)
        glm::vec4 SnowScroll = glm::vec4(0.0f);
        // vec4(how far the banks of haze have blown in x and z, in banks; banks a metre; how many times more haze)
        glm::vec4 SnowBanks = glm::vec4(0.0f);

        // Colour, density and the sun's authored glow, from the settings and the light
        // of a computed sky. Under one the sky says what the fog looks like from here
        // to the horizon, its glow round the sun included; the authored glow is left
        // only to the froxel path, which shadows it, over the sky's light from aside.
        // `lowSun` is RendererSceneState::FogLowSun.
        void PackColour(const FogSettings& fog, const SkyLightState& sky, f32 lowSun = 0.0f)
        {
            const bool authoredGlow = fog.EnableScattering && (!sky.Active || fog.EnableVolumetric);
            ColorAndDensity = glm::vec4(sky.Active ? glm::vec3(1.0f) : fog.Color,
                                        fog.Density * glm::mix(1.0f, fog.LowSunDensity, lowSun));
            ScatterParams = glm::vec4(fog.RayleighStrength, fog.MieStrength, fog.MieDirectionality,
                                      fog.SunIntensity * (sky.Active ? sky.SunShare : 1.0f));
            Flags.z = authoredGlow ? 1.0f : 0.0f;
            // Step 11 of 15 is a hundred degrees from the sun: no glow of its own.
            constexpr u32 kAside = 11;
            for (u32 i = 0; i < SkyLightState::kFogSteps; ++i)
                SkyLight[i] = glm::vec4(sky.Active ? sky.Fog[authoredGlow ? kAside : i] : glm::vec3(1.0f), 0.0f);
            for (glm::length_t i = 0; i < 3; ++i)
                SkyLight[static_cast<sizet>(i)].w = sky.TowardSun[i];
        }

        static constexpr u32 GetSize()
        {
            return sizeof(FogUBOData);
        }
    };

    // Precipitation type constants
    enum class PrecipitationType : i32
    {
        Snow = 0,
        Rain = 1,
        Hail = 2,
        Sleet = 3
    };

    /// Maximum number of simultaneous lens impacts for screen-space precipitation.
    /// Shared between ScreenSpacePrecipitation and PrecipitationScreenUBOData.
    inline constexpr u32 kMaxLensImpacts = 16;

    // Precipitation intensity presets (map to parameter sets)
    enum class PrecipitationIntensity : i32
    {
        None = 0,
        Light = 1,
        Moderate = 2,
        Heavy = 3,
        Blizzard = 4
    };

    // Scene-global precipitation settings (camera-relative, multi-layer)
    struct PrecipitationSettings
    {
        bool Enabled = false;
        PrecipitationType Type = PrecipitationType::Snow;
        f32 Intensity = 0.5f;       // 0–1 continuous
        f32 TransitionSpeed = 1.0f; // Interpolation speed toward target

        // Emission
        u32 BaseEmissionRate = 4000; // Particles/sec at intensity=1
        u32 MaxParticlesNearField = 100000;
        u32 MaxParticlesFarField = 200000;

        // Near-field layer (detailed, close to camera)
        glm::vec3 NearFieldExtent = glm::vec3(15.0f, 20.0f, 15.0f);
        f32 NearFieldParticleSize = 0.04f;
        f32 NearFieldSizeVariance = 0.02f;
        f32 NearFieldSpeedMin = 0.8f;
        f32 NearFieldSpeedMax = 2.0f;
        f32 NearFieldLifetime = 10.0f;

        // Far-field layer (atmospheric, larger volume)
        glm::vec3 FarFieldExtent = glm::vec3(60.0f, 30.0f, 60.0f);
        f32 FarFieldParticleSize = 0.025f;
        f32 FarFieldSpeedMin = 0.5f;
        f32 FarFieldSpeedMax = 1.5f;
        f32 FarFieldLifetime = 15.0f;
        f32 FarFieldAlphaMultiplier = 0.5f;

        // Physics
        f32 GravityScale = 0.8f;
        f32 WindInfluence = 1.0f;
        // Metres a second the wind carries a particle at most, approached as it blows harder; 0: no
        // limit. For a camera that looks down: a flake that drifts away from it climbs the screen
        // when it drifts faster than it falls times the cotangent of the angle it is seen at (#2281).
        f32 WindDriftLimit = 0.0f;
        // For a camera that looks down and moves fast: no particle climbs the picture, whatever the tilt,
        // and none does because the camera pulls back or tilts (PrecipitationView.h). Off: it falls
        // through the world as it is, also up the picture below the point straight under the camera.
        bool FallsDownTheScreen = false;
        // Metres a second snow and sleet fall; 0: as gravity and drag have it, about 6. Real flakes fall at
        // about 1. What falls farther in a frame than its neighbour is away seems to go any way, also up.
        // As many are in the air as without it, in a lower layer around the camera.
        f32 SnowFallSpeed = 0.0f;
        // Draws each particle as the way it came since the last frame, as a film does, so that the next
        // picture begins where this one ends: at a low frame rate the eye can follow it.
        bool MotionStreaks = false;
        // What a storm adds to a snowfall (#2308), growing with the intensity. The flakes: nothing up to half of the full
        // one. The veil (PrecipitationVeil.h): nothing up to a quarter, half of the near sheet at half. The haze: nothing
        // up to half. Snow, and sleet half as much for the last two.
        f32 StormFlakeSize = 1.0f; // how many times larger near flakes are than authored, far ones half as much; 1: as large at any strength
        f32 StormVeil = 0.0f;      // 0-1: how many of the blurred flakes hang in the middle distance. Needs the scene's fog
        f32 StormHaze = 0.0f;      // how thick the haze is that closes in with the distance, over the scene's fog (SnowVeil.glsl); 0: none
        f32 DragCoefficient = 0.3f;
        f32 TurbulenceStrength = 0.8f;
        f32 TurbulenceFrequency = 0.5f;

        // Ground interaction
        bool GroundCollisionEnabled = true;
        f32 GroundY = 0.0f;
        f32 CollisionBounce = 0.0f;   // 0=stick/splash, >0=bounce (hail)
        f32 CollisionFriction = 1.0f; // Friction on ground contact
        bool FeedAccumulation = true;
        f32 AccumulationFeedRate = 0.0001f;

        // Screen-space effects
        bool ScreenStreaksEnabled = true;
        f32 ScreenStreakIntensity = 0.3f;
        f32 ScreenStreakLength = 0.15f;
        bool LensImpactsEnabled = true;
        f32 LensImpactRate = 3.0f; // Impacts/sec at intensity=1
        f32 LensImpactLifetime = 1.5f;
        f32 LensImpactSize = 0.03f;

        // LOD / performance budget
        f32 LODNearDistance = 30.0f;
        f32 LODFarDistance = 120.0f;
        f32 FrameBudgetMs = 1.0f;

        // Visual
        glm::vec4 ParticleColor = glm::vec4(0.95f, 0.97f, 1.0f, 0.85f);
        f32 ColorVariance = 0.05f;
        f32 RotationSpeed = 30.0f; // deg/s

        /// @brief Return sensible default parameters for the given precipitation type.
        ///        The caller can further tweak individual fields after applying defaults.
        [[nodiscard]] static PrecipitationSettings GetDefaultsForType(PrecipitationType type)
        {
            PrecipitationSettings s;
            s.Enabled = true;
            s.Type = type;
            switch (type)
            {
                case PrecipitationType::Snow:
                    // Already the struct defaults — snow is the baseline
                    break;
                case PrecipitationType::Rain:
                    s.BaseEmissionRate = 8000;
                    s.NearFieldParticleSize = 0.02f;
                    s.NearFieldSizeVariance = 0.005f;
                    s.NearFieldSpeedMin = 5.0f;
                    s.NearFieldSpeedMax = 10.0f;
                    s.NearFieldLifetime = 4.0f;
                    s.FarFieldParticleSize = 0.015f;
                    s.FarFieldSpeedMin = 4.0f;
                    s.FarFieldSpeedMax = 8.0f;
                    s.FarFieldLifetime = 6.0f;
                    s.FarFieldAlphaMultiplier = 0.35f;
                    s.GravityScale = 2.5f;
                    s.WindInfluence = 0.6f;
                    s.DragCoefficient = 0.05f;
                    s.TurbulenceStrength = 0.1f;
                    s.TurbulenceFrequency = 0.3f;
                    s.CollisionBounce = 0.0f;
                    s.CollisionFriction = 1.0f;
                    s.FeedAccumulation = false;
                    s.ScreenStreakIntensity = 0.5f;
                    s.ScreenStreakLength = 0.35f;
                    s.LensImpactRate = 5.0f;
                    s.LensImpactLifetime = 1.0f;
                    s.LensImpactSize = 0.025f;
                    s.ParticleColor = glm::vec4(0.7f, 0.75f, 0.85f, 0.45f);
                    s.ColorVariance = 0.08f;
                    s.RotationSpeed = 0.0f;
                    break;
                case PrecipitationType::Hail:
                    s.BaseEmissionRate = 2000;
                    s.NearFieldParticleSize = 0.05f;
                    s.NearFieldSizeVariance = 0.02f;
                    s.NearFieldSpeedMin = 8.0f;
                    s.NearFieldSpeedMax = 15.0f;
                    s.NearFieldLifetime = 3.0f;
                    s.FarFieldParticleSize = 0.03f;
                    s.FarFieldSpeedMin = 6.0f;
                    s.FarFieldSpeedMax = 12.0f;
                    s.FarFieldLifetime = 5.0f;
                    s.FarFieldAlphaMultiplier = 0.4f;
                    s.GravityScale = 3.0f;
                    s.WindInfluence = 0.3f;
                    s.DragCoefficient = 0.02f;
                    s.TurbulenceStrength = 0.05f;
                    s.TurbulenceFrequency = 0.2f;
                    s.CollisionBounce = 0.35f;
                    s.CollisionFriction = 0.6f;
                    s.FeedAccumulation = false;
                    s.ScreenStreakIntensity = 0.15f;
                    s.ScreenStreakLength = 0.05f;
                    s.LensImpactRate = 2.0f;
                    s.LensImpactLifetime = 2.5f;
                    s.LensImpactSize = 0.06f;
                    s.ParticleColor = glm::vec4(0.9f, 0.92f, 0.95f, 0.9f);
                    s.ColorVariance = 0.03f;
                    s.RotationSpeed = 5.0f;
                    break;
                case PrecipitationType::Sleet:
                    s.BaseEmissionRate = 5000;
                    s.NearFieldParticleSize = 0.03f;
                    s.NearFieldSizeVariance = 0.01f;
                    s.NearFieldSpeedMin = 3.0f;
                    s.NearFieldSpeedMax = 6.0f;
                    s.NearFieldLifetime = 6.0f;
                    s.FarFieldParticleSize = 0.02f;
                    s.FarFieldSpeedMin = 2.0f;
                    s.FarFieldSpeedMax = 5.0f;
                    s.FarFieldLifetime = 9.0f;
                    s.FarFieldAlphaMultiplier = 0.4f;
                    s.GravityScale = 1.5f;
                    s.WindInfluence = 0.8f;
                    s.DragCoefficient = 0.15f;
                    s.TurbulenceStrength = 0.3f;
                    s.TurbulenceFrequency = 0.4f;
                    s.CollisionBounce = 0.05f;
                    s.CollisionFriction = 0.9f;
                    s.FeedAccumulation = true;
                    s.AccumulationFeedRate = 0.00005f;
                    s.ScreenStreakIntensity = 0.35f;
                    s.ScreenStreakLength = 0.2f;
                    s.LensImpactRate = 4.0f;
                    s.LensImpactLifetime = 1.2f;
                    s.LensImpactSize = 0.03f;
                    s.ParticleColor = glm::vec4(0.82f, 0.85f, 0.9f, 0.6f);
                    s.ColorVariance = 0.06f;
                    s.RotationSpeed = 10.0f;
                    break;
                default:
                    // Unknown enum value — preserve Snow/baseline defaults
                    OLO_CORE_WARN("GetDefaultsForType: unknown PrecipitationType {}", static_cast<i32>(type));
                    break;
            }
            return s;
        }

        bool operator==(const PrecipitationSettings&) const = default;
    };

    // GPU-side UBO layout for precipitation parameters (std140, binding 18)
    struct PrecipitationUBOData
    {
        // vec4(Intensity, WindInfluence, StreakIntensity, StreakLength)
        glm::vec4 IntensityAndScreenFX = glm::vec4(0.5f, 1.0f, 0.3f, 0.15f);
        // vec4(LensImpactRate, LensImpactLifetime, LensImpactSize, Enabled)
        glm::vec4 LensParams = glm::vec4(3.0f, 1.5f, 0.03f, 0.0f);
        // vec4(ScreenWindDirX, ScreenWindDirY, Time, StreaksEnabled)
        glm::vec4 ScreenWindAndTime = glm::vec4(0.0f);
        // vec4(ParticleColor rgba)
        glm::vec4 ParticleColor = glm::vec4(0.95f, 0.97f, 1.0f, 0.85f);
        // vec4(Type, 0, 0, 0) — x: 0=Snow, 1=Rain, 2=Hail, 3=Sleet
        glm::vec4 TypeParams = glm::vec4(0.0f);

        static constexpr u32 GetSize()
        {
            return sizeof(PrecipitationUBOData);
        }
    };

    // GPU-side UBO layout for precipitation screen-space effects (std140, binding 19)
    struct PrecipitationScreenUBOData
    {
        // vec4(DirX, DirY, Intensity, Length)
        glm::vec4 StreakParams = glm::vec4(0.0f);
        // LensImpacts[16] — each element has 2 vec4 (PositionAndSize, TimeParams)
        struct LensImpactGPU
        {
            glm::vec4 PositionAndSize{ 0.0f };
            glm::vec4 TimeParams{ 0.0f };
        } LensImpacts[kMaxLensImpacts]{};

        static constexpr u32 GetSize()
        {
            return sizeof(PrecipitationScreenUBOData);
        }
    };

    // Wind simulation settings (scene-level, separate from PostProcess)
    struct WindSettings
    {
        bool Enabled = false;

        // Base wind
        glm::vec3 Direction = glm::vec3(1.0f, 0.0f, 0.0f); // Normalized wind direction
        f32 Speed = 5.0f;                                  // Wind speed in m/s

        // Gust modulation
        f32 GustStrength = 0.3f;  // a gust peaks at Speed * (1 + this); above 1 the wind lulls between gusts
        f32 GustFrequency = 0.5f; // Hz — how rapidly gusts oscillate

        // Turbulence (noise-driven spatial variation), GPU particles only
        f32 TurbulenceIntensity = 0.5f; // Strength of turbulent fluctuations
        f32 TurbulenceScale = 0.1f;     // Spatial frequency of turbulence noise

        // The turbulence volume. At 200 m, 64 voxels are 3 m each against
        // eddies of about 10 m at the default scale.
        f32 GridWorldSize = 200.0f; // Side length of cube centered on camera (meters)
        u32 GridResolution = 64;    // Voxels per axis: 64 or 128

        bool operator==(const WindSettings&) const = default;
    };

    // GPU-side UBO layout for wind parameters (std140, binding 15)
    struct WindUBOData
    {
        // vec4(Direction.xyz, Speed)
        glm::vec4 DirectionAndSpeed = glm::vec4(1.0f, 0.0f, 0.0f, 5.0f);
        // vec4(GustStrength, GustFrequency, TurbulenceIntensity, TurbulenceScale);
        // intensity 0 while there is no volume to read
        glm::vec4 GustAndTurbulence = glm::vec4(0.3f, 0.5f, 0.5f, 0.1f);
        // vec4(GridMin.xyz, GridWorldSize)
        glm::vec4 GridMinAndSize = glm::vec4(0.0f);
        // vec4(Time, Enabled, GridResolution, PrevTime)
        glm::vec4 TimeAndFlags = glm::vec4(0.0f);

        static constexpr u32 GetSize()
        {
            return sizeof(WindUBOData);
        }
    };

    // Volumetric cloudscape render state (issue #633). Populated each frame by
    // the scene (Scene::ProcessScene3DSharedLogic) from the first enabled
    // CloudscapeComponent — with the weather director's blended
    // coverage/type/wetness overrides applied — plus the atmosphere signals
    // the surface shaders need even without clouds (global wetness). Consumed
    // by RenderPipeline (CloudscapeRenderPass UBO, CloudShadowMap dispatch,
    // AtmosphereShadingUBO upload). Default construction = everything off.
    struct CloudscapeRenderState
    {
        bool Enabled = false;

        // Field shape (weather-blended where a director is active)
        f32 LayerBottom = 1500.0f;
        f32 LayerTop = 4000.0f;
        f32 Coverage = 0.35f;
        f32 Density = 1.0f;
        f32 TypeBlend = 0.5f;
        f32 Erosion = 0.5f;
        f32 CloudWetness = 0.0f;
        f32 WindAnimationScale = 1.0f;

        // Weather map (resolved scene-side; null = use the procedural default)
        RHI::ResourceHandle WeatherMapTextureID{};
        f32 WeatherMapExtentMeters = 30000.0f;

        // Raymarch quality + lighting
        i32 MaxSteps = 64;
        i32 LightSteps = 6;
        f32 SunLightScale = 1.0f;
        f32 AmbientScale = 1.0f;
        f32 MultiScatterStrength = 0.5f;
        f32 PhaseG = 0.6f;
        f32 PowderStrength = 1.0f;
        f32 TemporalBlend = 0.9f;

        // Ground shadows
        bool CastShadows = true;
        f32 ShadowStrength = 0.8f;
        f32 ShadowWorldSize = 8000.0f;

        // Volumetric SELF-shadowing (issue #723) — the cloud cascade of the
        // shared volumetric shadow map. Distinct from the ground shadow above:
        // that one darkens the SCENE under the clouds, this one darkens the
        // clouds' own undersides.
        bool VolumetricSelfShadow = true;
        f32 VolumetricShadowStrength = 1.0f;
        // World extent of the cascade's camera-centred window. Bigger than the
        // visible layer patch on purpose: at a low sun the light path into a
        // sample leaves the window sideways long before it leaves vertically.
        f32 VolumetricShadowExtent = 12000.0f;

        // Lighting inputs mirrored from the active directional body + sky
        glm::vec3 SunDirection = glm::vec3(0.0f, 1.0f, 0.0f); // toward sun/moon
        glm::vec3 SunColor = glm::vec3(1.0f);                 // colour * intensity
        glm::vec3 AmbientColor = glm::vec3(0.4f, 0.5f, 0.7f);
        glm::vec4 Cover = glm::vec4(0.0f); // SkyLightState::Cover: the underside of a closed deck takes this light
        f32 CoverAtHorizon = 1.0f;
        f32 NightBlend = 0.0f;

        // Surface weather response (applies with or without clouds)
        f32 SurfaceWetness = 0.0f;

        bool operator==(const CloudscapeRenderState&) const = default;
    };

    // Underwater rendering state. Populated each frame by the scene when the
    // camera sits inside a water volume (water-ocean.md §7.2).
    // `Active == false` short-circuits the underwater fog pass; the pass
    // itself decides whether to skip or just pass through the input texture
    // unchanged so render-graph wiring stays stable.
    struct UnderwaterFogState
    {
        bool Active = false; // Camera is below an enabled water surface
        glm::vec3 FogColor = glm::vec3(0.05f, 0.15f, 0.25f);
        f32 Density = 0.08f;      // Per-metre exponential absorption coefficient
        f32 WaterSurfaceY = 0.0f; // World-Y of the dominant water plane (debug / depth-fade tuning)

        // Float members go through Math::BitwiseEqual rather than a defaulted
        // operator== so the comparison doesn't rely on `==` over floats (per the
        // project's float-comparison rule); bitwise equality is exactly the
        // "did this state change" semantics this struct needs.
        bool operator==(const UnderwaterFogState& other) const
        {
            return Active == other.Active &&
                   Math::BitwiseEqual(FogColor, other.FogColor) &&
                   Math::BitwiseEqual(Density, other.Density) &&
                   Math::BitwiseEqual(WaterSurfaceY, other.WaterSurfaceY);
        }
    };

    // GPU-side UBO layout for underwater fog (std140, binding 36).
    // Drives the per-pixel water-volume fog in the tone-map pass: it fogs the
    // portion of each pixel's view ray that passes below the water plane, so
    // the waterline is handled per-pixel (underwater half fogged, above-water
    // half clear) rather than as a full-screen toggle.
    struct UnderwaterFogUBOData
    {
        // vec4(FogColor.rgb, Density)
        glm::vec4 ColorAndDensity = glm::vec4(0.05f, 0.15f, 0.25f, 0.08f);
        // vec4(Active, WaterSurfaceY, Time, EyeDepth). Active is a float for
        // straightforward branch-free GLSL evaluation; tested as > 0.5. Time
        // drives the refraction wobble + caustic animation (§7.1/§7.2).
        // EyeDepth is how far the camera is under the surface drawn above it,
        // waves included (negative in air): it weights the full-screen lens.
        glm::vec4 Flags = glm::vec4(0.0f);
        // vec4(CameraPos.xyz, pad) — ray origin for the underwater-segment test.
        glm::vec4 CameraPos = glm::vec4(0.0f);
        // Submerged refraction distortion (§7.2): vec4(Strength, Scale, Speed,
        // ChromaticStrength). Strength is in UV units; 0 disables. Mirrored by
        // UnderwaterCaustics::RefractionOffset.
        glm::vec4 RefractionParams = glm::vec4(0.0f);
        // Caustics (§7.1): vec4(Intensity, Scale, Speed, MaxDepth). Intensity 0
        // disables. Mirrored by UnderwaterCaustics::CausticPattern / CausticDepthFade.
        glm::vec4 CausticParams = glm::vec4(0.0f);
        // vec4(CausticTint.rgb, SunOverhead). SunOverhead is max(-sunDir.y, 0) —
        // precomputed so the tone-map pass needs no light UBO; fades caustics as
        // the sun drops toward the horizon.
        glm::vec4 CausticColorAndSun = glm::vec4(0.7f, 0.85f, 1.0f, 0.0f);
        // Volumetric light shafts / god rays (§3.3): vec4(Intensity, Decay,
        // Density, Weight). Occlusion radial blur toward the sun; the normalised
        // openness in [0,1] is scaled by Weight then Intensity. Intensity 0
        // disables. The decay normaliser is mirrored by UnderwaterCaustics::GodRayDecaySum.
        glm::vec4 GodRayParams = glm::vec4(0.0f);
        // vec4(SampleCount, SunScreenU, SunScreenV, SunInFront). The sun's
        // screen-space vanishing point is projected on the CPU each frame (so the
        // shader needs no extra matrix); SunInFront > 0.5 means the sun is on
        // screen / in front of the camera — god rays are skipped otherwise.
        glm::vec4 GodRaySun = glm::vec4(48.0f, 0.5f, 0.5f, 0.0f);
        // vec4(GodRayTint.rgb, pad) — warm sun colour multiplied into the shafts.
        glm::vec4 GodRayColor = glm::vec4(1.0f, 0.95f, 0.8f, 0.0f);
        // vec4(DappleFloor, SunFalloff, pad, pad). DappleFloor = trough darkness of
        // the surface-wave shimmer (0 = full extinction, 1 = no dapple); SunFalloff =
        // Gaussian tightness of the sun source (higher = narrower shafts).
        glm::vec4 GodRayShape = glm::vec4(0.35f, 16.0f, 0.0f, 0.0f);
        // Reconstructs world position from depth (NDC → world). Avoids a
        // per-fragment matrix inverse in the shader.
        glm::mat4 InverseViewProjection = glm::mat4(1.0f);

        // xy = world rest-height change per X/Z metre. The eye's column anchors the plane.
        // z = UnderwaterFog::EyeTileSurfaceBand: how far from that plane the eye
        // tile's drawn surface can lie.
        glm::vec4 SurfaceGradient{ 0.0f };
        // UnderwaterFog::TileFootprintRows of the eye tile: SurfaceGradient
        // applies only to surface pixels that tile drew. Zero rows cover everything.
        glm::vec4 SurfaceTileU{ 0.0f };
        glm::vec4 SurfaceTileV{ 0.0f };

        static constexpr u32 GetSize()
        {
            return sizeof(UnderwaterFogUBOData);
        }
    };

    static_assert(sizeof(UnderwaterFogUBOData) % 16 == 0, "UnderwaterFogUBOData must be 16-byte aligned for std140");
    static_assert(sizeof(UnderwaterFogUBOData) == 272, "UnderwaterFogUBOData unexpected size — update GLSL layout");

    // Local fog volume shape type (matches FogVolumeShape enum in Components.h)
    static constexpr i32 FOG_VOLUME_SHAPE_BOX = 0;
    static constexpr i32 FOG_VOLUME_SHAPE_SPHERE = 1;
    static constexpr i32 FOG_VOLUME_SHAPE_CYLINDER = 2;
    // OpenVDB-imported density grid (#724) — samples a Texture3D bound
    // separately (see VolumetricFogPass.cpp) rather than an SDF falloff.
    static constexpr i32 FOG_VOLUME_SHAPE_TEXTURE3D = 3;

    // GPU-side per-volume data (std140 aligned)
    struct FogVolumeData
    {
        glm::mat4 WorldToLocal = glm::mat4(1.0f);                       // Inverse transform for local-space conversion
        glm::vec4 ColorAndDensity = glm::vec4(0.6f, 0.65f, 0.7f, 0.5f); // rgb = color, a = density
        glm::vec4 ShapeAndFalloff = glm::vec4(0.0f, 1.0f, 1.0f, 0.0f);  // x = shape, y = falloff, z = blendWeight, w = pad
        glm::vec4 Extents = glm::vec4(5.0f, 5.0f, 5.0f, 0.0f);          // xyz = half-extents/radius, w = pad

        static constexpr u32 GetSize()
        {
            return sizeof(FogVolumeData);
        }
    };

    // GPU-side UBO layout for fog volumes (std140, binding 20)
    struct FogVolumesUBOData
    {
        static constexpr u32 MAX_FOG_VOLUMES = 16;

        FogVolumeData Volumes[MAX_FOG_VOLUMES];
        glm::ivec4 VolumeCount = glm::ivec4(0); // x = active count, yzw = reserved

        static constexpr u32 GetSize()
        {
            return sizeof(FogVolumesUBOData);
        }
    };

    // Compile-time layout guards — must match GLSL std140 declaration in FogVolumeCommon.glsl
    static_assert(std::is_standard_layout_v<FogVolumeData>, "FogVolumeData must be standard layout for GPU upload");
    static_assert(std::is_standard_layout_v<FogVolumesUBOData>, "FogVolumesUBOData must be standard layout for GPU upload");
    static_assert(sizeof(FogVolumeData) == 112, "FogVolumeData unexpected size — update GLSL layout");
    static_assert(sizeof(FogVolumeData) % 16 == 0, "FogVolumeData size must be 16-byte aligned for std140");
    static_assert(sizeof(FogVolumesUBOData) % 16 == 0, "FogVolumesUBOData size must be 16-byte aligned for std140");
    static_assert(sizeof(FogVolumesUBOData) == FogVolumeData::GetSize() * FogVolumesUBOData::MAX_FOG_VOLUMES + sizeof(glm::ivec4),
                  "FogVolumesUBOData unexpected size — update GLSL layout");
    static_assert(offsetof(FogVolumesUBOData, VolumeCount) == FogVolumeData::GetSize() * FogVolumesUBOData::MAX_FOG_VOLUMES,
                  "FogVolumesUBOData::VolumeCount offset mismatch — packing/alignment drift");
} // namespace OloEngine
