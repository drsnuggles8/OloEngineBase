// =============================================================================
// PBRCommon.glsl - Complete PBR shader include file
// Part of OloEngine Enhanced PBR System
// This file combines all PBR constants, functions, and lighting calculations
// =============================================================================

#ifndef PBR_GLSL
#define PBR_GLSL

// =============================================================================
// LIGHT TYPE CONSTANTS
// =============================================================================
#define DIRECTIONAL_LIGHT 0
#define POINT_LIGHT 1
#define SPOT_LIGHT 2
// Sphere area lights reuse the MultiLightData layout: SpotParams.z encodes the
// emitter sphere radius and the standard Position/Range fields drive distance
// falloff. Specular is shaded via the Karis 2013 representative-point trick;
// diffuse uses a solid-angle correction that collapses to a point light as
// the radius approaches zero.
#define SPHERE_AREA_LIGHT 3

// =============================================================================
// MATHEMATICAL CONSTANTS
// =============================================================================
#define PI 3.14159265359
#define TWO_PI 6.28318530718
#define HALF_PI 1.57079632679
#define INV_PI 0.31830988618
#define INV_TWO_PI 0.15915494309
#define EPSILON 0.0001
#define LARGE_EPSILON 0.001

// =============================================================================
// PBR MATERIAL CONSTANTS
// =============================================================================
#define DEFAULT_DIELECTRIC_F0 0.04
#define MAX_REFLECTION_LOD 4.0
#define MIN_ROUGHNESS 0.04  // Minimum roughness to avoid numerical issues
#define MAX_ROUGHNESS 1.0

// =============================================================================
// MATERIAL KIND (issue #1231)
// =============================================================================
// WHAT a surface is, mirroring MaterialKind in Renderer/MaterialKind.h and the
// u_MaterialKind lane of PBRMaterialProperties (UBO binding 2).
#define OLO_MATERIAL_KIND_GENERIC 0
#define OLO_MATERIAL_KIND_SNOW 1
#define OLO_MATERIAL_KIND_SKIN 2
// Authored vegetation (issue #1234) - a THIN TWO-SIDED surface, not a volume.
// The fourth and LAST value the G-Buffer's two-bit kind field can carry; see
// Renderer/MaterialKind.h for why a leaf is not a small-radius skin profile.
#define OLO_MATERIAL_KIND_FOLIAGE 3

// The versioned SKIN transport, mirroring SkinEvaluationModel in
// Renderer/SkinProfile.h. A third independent axis, for the third independent
// question: "which version of the skin maths evaluated this profile?".
// Version 0 splits diffuse and specular and sums them, which is numerically the
// combined term the engine always shaded; #1241's diffusion becomes version 1.
#define OLO_SKIN_MODEL_DIFFUSE_SPECULAR_SPLIT 0
// Version 1 (issue #1241): everything version 0 does, plus the DIFFUSE half is
// handed to the screen-space diffusion pass (SkinDiffusion.glsl) instead of
// being composited sharp. The SPECULAR half is untouched by that pass, which is
// the whole point of the split and of this file's version branch.
#define OLO_SKIN_MODEL_SCREEN_SPACE_DIFFUSION 1
// Version 2 (issue #1242): everything version 1 does, plus a THIN-REGION
// TRANSMISSION term -- light entering the far face of a thin region and leaving
// toward the viewer, attenuated through the authored thickness by the same
// per-channel mean free paths the diffusion kernel uses. Evaluated by
// include/SkinTransmission.glsl, which this file includes below.
#define OLO_SKIN_MODEL_THICKNESS_TRANSMISSION 2

// Version 3 (issue #1243): everything version 2 does, plus the layered surface
// response — a convex two-lobe specular mixture, a roughness filtered by the
// screen-space variance of the shading normal, and an expression-driven pore
// band. See include/SkinLayeredSpecular.glsl and Renderer/SkinLayeredSpecular.h.
#define OLO_SKIN_MODEL_LAYERED_SPECULAR 3

// Version 4 (issue #1245): everything version 3 does, plus the two terms an
// ORAL SURFACE needs — a WET COAT (a thin dielectric film in front of the
// tissue, which TAKES energy from the response underneath rather than adding to
// it) and a CAVITY WEIGHT (which gates the version-2 transmitted lobe by the
// material's own occlusion, so the inside of a closed mouth stops glowing).
// See include/SkinOralSurface.glsl and Renderer/SkinOralSurface.h.
#define OLO_SKIN_MODEL_ORAL_SURFACE 4

// Version 5 (issue #1244): everything version 4 does, plus a CORNEAL
// REFRACTION. The iris sits ~2.5 mm behind a transparent dome of index 1.336,
// so a viewer never sees it where it is; version 5 refracts the view ray at
// that dome, finds the iris point behind it, and applies the iris's own depth
// response (a limbal ring, a pupil and a dish tilt) at THAT point.
//
// UNLIKE EVERY VERSION BEFORE IT, THIS ONE RUNS IN THE MATERIAL STAGE: a
// refraction changes which point you are looking at, not how it reflects, so it
// resolves in PBR_GBuffer*.glsl and PBR_MultiLight*.glsl and the deferred
// lighting pass never sees it. See include/SkinOcularSurface.glsl and
// Renderer/SkinOcularSurface.h.
#define OLO_SKIN_MODEL_OCULAR_SURFACE 5

// Version 6 (issue #1368): everything version 5 does, but the version-1
// diffusion is evaluated by an ISOTROPIC GATHER -- a 25-tap golden-angle disc in
// one pass -- against a REFITTED two-exponential profile.
//
// THE TWO CHANGES ARE ONE VERSION BECAUSE THEY ARE COUPLED. #1361 measured that
// repairing either alone lands FURTHER from transport than version 1 does: the
// separable projection and the narrow fit have opposite signs and partly cancel.
// Together they are a 3-4x improvement on the halo of a bright small feature.
//
// NOTHING IN THIS FILE BRANCHES ON IT. The gather lives entirely in
// SkinDiffusion.glsl, which consumes a tap table whose meaning the CPU decides;
// every term here is inherited from version 5 unchanged, which is why version 6
// simply joins each list below.
#define OLO_SKIN_MODEL_ISOTROPIC_GATHER 6

// "This pixel names no skin profile." The all-ones pattern of the lane's
// three-bit slot field, matching kSkinProfileSlotNone in Renderer/SkinProfile.h.
#define OLO_SKIN_PROFILE_SLOT_NONE 15
// Slots 0..14: the size of every per-slot table (DeferredLighting's UBO arrays).
#define OLO_SKIN_PROFILE_SLOT_COUNT 15

// Which separated output replaces the composite, mirroring MaterialDebugView in
// Renderer/PostProcessSettings.h. Carried in u_MSAAParams.w of the deferred
// controls block; 0 is the normal frame. Named rather than compared against
// literals so the two enumerations drift visibly rather than silently.
#define OLO_MATERIAL_DEBUG_NONE 0
#define OLO_MATERIAL_DEBUG_DIFFUSE 1
#define OLO_MATERIAL_DEBUG_SPECULAR 2
#define OLO_MATERIAL_DEBUG_PROFILE_ID 3
#define OLO_MATERIAL_DEBUG_SCATTERING_MASK 4
// The leaf transmission term alone (issue #1234) — the third of the three
// separated outputs that issue's fourth criterion asks to inspect.
#define OLO_MATERIAL_DEBUG_TRANSMISSION 5

// The G-Buffer RT2 alpha "MaterialFlags" lane, encoded here so its layout has
// ONE executable home shared by every G-Buffer writer (PBR_GBuffer{,_Skinned},
// VirtualGBufferFragment, VirtualVisibilityResolve) and one decode
// (DeferredLightingShared.glsl):
//
//   bit 0      - unlit (the overlay shaders write a literal 1.0; PBR writers 0)
//   bits 1..2  - MATERIAL KIND (issue #1231), a FIXED-WIDTH two-bit field.
//                MaterialKind.h checks the representable range.
//   bits 3..6  - SKIN PROFILE SLOT (issue #1231), four bits since #1393 (it
//                was three, and one complete face used all seven slots),
//                15 == "names no profile". Only meaningful when the kind is Skin, and only read
//                under that test: the G-Buffer writers that do NOT call this
//                function (Terrain, Foliage, Water) write a literal 0.0 lane,
//                whose slot field reads as 0, and gating every read on the kind
//                is what stops that being mistaken for "profile 0".
//   bits 7..10 - WHAT A WET SURFACE SOAKS UP (issue #2266), for every kind:
//                include/WetShine.glsl encodes and decodes it. 0 = sealed.
// AVERAGE-SAFETY (issue #996). The lane is a bitfield, so it must never be
// averaged. In the resolved-MSAA deferred mode (MSAA > 1 with per-sample
// lighting off) `GBuffer::Resolve()` average-blits every colour attachment and
// then runs `GBufferFlagsResolve.glsl`, which overwrites RT2's alpha alone with
// the flags ONE REAL SAMPLE wrote - the first lit sample if the pixel has one,
// sample 0 otherwise. A `texelFetch` at a fixed sample index is exact and fully
// defined on both backends. Averaging kind bits can set the unlit bit at silhouettes. Every reader of
// this lane - both deferred lighting variants - sees a value some sample
// actually wrote, and a pixel a real surface covers is never read as unlit.
float oloEncodeGBufferPbrFlagsEx(int materialKind, int skinProfileSlot)
{
    int kind = clamp(materialKind, 0, 3);
    int slot = clamp(skinProfileSlot, 0, OLO_SKIN_PROFILE_SLOT_NONE);
    return float(slot * 8 + kind * 2);
}

// The matching DECODE, kept here beside the encode so the layout has one
// executable home in BOTH directions. `ComputeDeferredLit`
// (DeferredLightingShared.glsl) is the only production caller; the shader-unit
// probe calls these same functions rather than a copy of them, which is what
// makes the round-trip test a test of the layout instead of a test of a
// transcription.
int oloDecodeGBufferFlags(float flagsLane)
{
    // Exact, not a tie-break: the lane is only ever read from a value one
    // sample wrote (issue #996 - see AVERAGE-SAFETY above), so `round` here is
    // undoing float storage, never resolving a half-way average.
    return int(round(flagsLane));
}

bool oloGBufferFlagsAreUnlit(int gbFlags)
{
    return (gbFlags & 1) != 0;
}

int oloGBufferFlagsMaterialKind(int gbFlags)
{
    return (gbFlags >> 1) & 3;
}

// Only meaningful when oloGBufferFlagsMaterialKind() is Skin - see the field
// list above for why a Generic pixel's slot bits are not "profile 0".
int oloGBufferFlagsSkinProfileSlot(int gbFlags)
{
    return (gbFlags >> 3) & 15;
}

// =============================================================================
// RENDERING CONSTANTS
// =============================================================================
#define GAMMA 2.2
#define INV_GAMMA 0.45454545455
#define MAX_LIGHTS 256
#define MAX_BONES 100

// Tone mapping constants
#define TONEMAP_NONE 0
#define TONEMAP_REINHARD 1
#define TONEMAP_ACES 2
#define TONEMAP_UNCHARTED2 3

// =============================================================================
// TEXTURE BINDING CONSTANTS (from ShaderBindingLayout.h)
// =============================================================================
#define TEX_DIFFUSE 0
#define TEX_SPECULAR 1
#define TEX_NORMAL 2
#define TEX_HEIGHT 3
#define TEX_AMBIENT 4
#define TEX_EMISSIVE 5
#define TEX_ENVIRONMENT 9
#define TEX_USER_0 10  // Irradiance map
#define TEX_USER_1 11  // Prefilter map
#define TEX_USER_2 12  // BRDF LUT

// =============================================================================
// UNIFORM BUFFER BINDING CONSTANTS
// =============================================================================
#define UBO_CAMERA 0
#define UBO_LIGHTS 1
#define UBO_MATERIAL 2
#define UBO_BONES 4
#define UBO_MULTI_LIGHTS 5

// =============================================================================
// QUALITY SETTINGS
// =============================================================================
#define IBL_SAMPLE_COUNT_LOW 256
#define IBL_SAMPLE_COUNT_MEDIUM 512
#define IBL_SAMPLE_COUNT_HIGH 1024
#define IBL_SAMPLE_COUNT_ULTRA 2048

// =============================================================================
// COLOR SPACE CONVERSION
// =============================================================================
#define SRGB_TO_LINEAR(color) pow(color, vec3(GAMMA))
#define LINEAR_TO_SRGB(color) pow(color, vec3(INV_GAMMA))

// =============================================================================
// UTILITY MACROS
// =============================================================================
#define SATURATE(x) clamp(x, 0.0, 1.0)
#define SQUARE(x) ((x) * (x))
#define MAX3(a, b, c) max(a, max(b, c))
#define MIN3(a, b, c) min(a, min(b, c))

// Shared Pow2/4/5, bitwise RadicalInverse_VdC, Hammersley, branchless
// OrthonormalBasis and ImportanceSampleGGX. PI is already defined above, so
// MathCommon's #ifndef guard leaves it alone. Bare path: nested includes
// resolve relative to this file's own directory (assets/shaders/include),
// matching LightProbeSampling.glsl's `#include "SphericalHarmonics.glsl"`.
#include "MathCommon.glsl"

// =============================================================================
// FRESNEL FUNCTIONS
// =============================================================================

// Schlick-Fresnel approximation. Pow5 (multiply chain) over pow(x, 5.0): this
// runs for every light at every lit pixel, so the avoided exp2/log2 pair is a
// real per-frame win, and the result is bit-near-identical for x in [0, 1].
vec3 fresnelSchlick(float cosTheta, vec3 F0)
{
    return F0 + (1.0 - F0) * Pow5(SATURATE(1.0 - cosTheta));
}

// Fresnel with roughness for IBL
vec3 fresnelSchlickRoughness(float cosTheta, vec3 F0, float roughness)
{
    return F0 + (max(vec3(1.0 - roughness), F0) - F0) * Pow5(SATURATE(1.0 - cosTheta));
}

// The split-sum pair (A, B) from the integrated LUT. EVERY read of the LUT goes
// through this.
//
// The LUT is addressed by (NdotV, roughness), both on [0, 1], and its sampler
// REPEATS (a Texture2D's default on both backends). At a coordinate within half
// a texel of either end a bilinear tap therefore reads the OPPOSITE edge: a
// surface seen head-on (NdotV = 1) blended in the grazing column, whose bias
// term is near 1, and a fully rough surface (roughness = 1) the mirror row. A
// rough wall under an environment showed a disc of nearly unattenuated
// environment colour, a few degrees across, wherever it faced the camera
// (#1352). Clamping to the texel centres keeps every tap inside the table,
// whatever the sampler does.
vec2 oloEnvBRDF(sampler2D brdfLut, float NdotV, float roughness)
{
    vec2 halfTexel = 0.5 / vec2(textureSize(brdfLut, 0));
    return texture(brdfLut, clamp(vec2(NdotV, roughness), halfTexel, vec2(1.0) - halfTexel)).rg;
}

// (A spherical-Gaussian Fresnel approximation lived here. It was never wired up,
//  and now that Schlick uses the Pow5 multiply chain it would be slower — its
//  exp2 costs more than five MULs — so it was removed rather than kept as dead
//  code. See issue #262 — shader performance review.)

// Height-correlated Smith visibility includes the microfacet denominator.
// Both visibility and distribution use alpha = roughness squared.
float visibilitySmithGGXCorrelated(vec3 N, vec3 V, vec3 L, float roughness)
{
    float NdotV = max(dot(N, V), 0.0);
    float NdotL = max(dot(N, L), 0.0);

    float alpha = roughness * roughness;
    float a2 = alpha * alpha;
    float GGXV = NdotL * sqrt(NdotV * NdotV * (1.0 - a2) + a2);
    float GGXL = NdotV * sqrt(NdotL * NdotL * (1.0 - a2) + a2);

    return 0.5 / max(GGXV + GGXL, EPSILON);
}

// =============================================================================
// SEPARATE DIFFUSE / SPECULAR OUTPUTS (issue #1231)
// =============================================================================
// Every lighting term in this file is available in two spellings: a vec3 that
// returns the sum, and a `...Split` twin that returns the two halves. The vec3
// spelling is now a WRAPPER over the split one, in every case, so the two can
// never disagree -- the alternative, two parallel bodies, is the shape that
// drifts.
//
// WHY THE SPLIT EXISTS BEFORE ANYTHING BLURS. Skin scattering (issue #1241)
// blurs the DIFFUSE irradiance across the surface and must leave the specular
// highlight sharp. A combined `kD * albedo / PI + specular` cannot be blurred
// without blurring the highlight with it, and no amount of post-processing can
// separate them again afterwards. So the seam has to be cut here, in the
// closure, and #1231 cuts it while the two halves are still summed immediately
// -- which is why this change moves no pixel.
//
// UNITS AND COLOUR SPACE. Both members are LINEAR HDR radiance in Rec.709
// primaries, the same space and scale the combined term always was: `Diffuse`
// is the outgoing radiance from the refracted (body) lobe, `Specular` the
// outgoing radiance from the surface (reflection) lobe. Neither has AO, a
// shadow term or an exposure applied -- those are the caller's, applied to the
// sum or to one half deliberately.
struct OloSurfaceLighting
{
    vec3 Diffuse;
    vec3 Specular;
};

OloSurfaceLighting oloSurfaceLightingZero()
{
    return OloSurfaceLighting(vec3(0.0), vec3(0.0));
}

OloSurfaceLighting oloSurfaceLightingAdd(OloSurfaceLighting a, OloSurfaceLighting b)
{
    return OloSurfaceLighting(a.Diffuse + b.Diffuse, a.Specular + b.Specular);
}

OloSurfaceLighting oloSurfaceLightingScale(OloSurfaceLighting a, vec3 factor)
{
    return OloSurfaceLighting(a.Diffuse * factor, a.Specular * factor);
}

// The one place the two halves are recombined. Diffuse first, so the sum is the
// same floating-point expression the combined bodies used to evaluate and the
// wrappers below are bit-identical to what they replaced.
vec3 oloSurfaceLightingSum(OloSurfaceLighting lighting)
{
    return lighting.Diffuse + lighting.Specular;
}

// -----------------------------------------------------------------------------
// THE SURFACE COMPOSITION (issue #1336) — the two functions every raster path
// (PBR_MultiLight{,_Skinned}, DeferredLightingShared) composes a lit surface
// with, so what multiplies what is written down once.
// docs/agent-rules/lighting-signal-contract.md has the table this implements.
//
// oloComposeReflectedLighting: the reflected transport, still split.
//   `direct`   — f * L * cos * visibility for every light the raster loop owns.
//                Its shadow is already in it; nothing below touches it.
//   `ambient`  — the ladder rung's indirect diffuse + indirect specular
//                (BRDF-weighted, with iblIntensity), which ASSUMED an
//                unoccluded hemisphere.
//   `ambientVisibility` — oloAmbientVisibility: the material's map and the
//                screen pass, together. The ONLY term it multiplies is
//                `ambient`: visibility belongs to the estimate that assumed none.
//   `diffuseAlbedo` — the surface's diffuse colour. The diffuse half gets back
//                what the occluders throw on it (oloBouncedVisibility).
//   `tracedIndirectDiffuse` — a traced tier's indirect estimate (ReSTIR GI /
//                PT). It traced its own occlusion, so no AO touches it; it
//                joins the diffuse half.
//
// oloComposeSurfaceRadiance: the finished outgoing radiance.
//   `unsplitDirect` — direct light a tier delivered pre-combined (ReSTIR DI).
//   `transmitted`   — the third transport (leaf / skin), shadowed per light.
//   `emissive`      — self-emission. Added exactly once, occluded by nothing.
// -----------------------------------------------------------------------------
// LIGHTING TAPS (issue #1526) — the split terms as debug outputs.
//
// The two compose functions below are the one place every raster lighting path
// still holds direct and indirect light apart, so they record the terms as they
// pass through, and oloLightingTapOutput swaps one of them in for the lit colour
// at the shader's output. The recording is plain stores to private globals and
// the swap is a uniform branch that returns its input when no tap is selected,
// so the shipping expression is untouched: a tap-off frame is bit-identical.
//
// The taps PARTITION the composed radiance: the four split terms plus the
// remainder sum to what oloComposeSurfaceRadiance returns (to rounding), with
// one exception written down rather than hidden: a skin pixel's specular tint
// (oloApplySkinProfile) is applied after these terms were recorded, so on skin
// the two specular taps are the untinted lobes.
//
//   DIRECT_*    — f * L * cos * visibility over the lights the raster loop owns.
//   INDIRECT_*  — the ambient rung times its visibility, plus a traced diffuse
//                 tier (ReSTIR GI) in the diffuse half.
//   REMAINDER   — everything delivered outside the split: a pre-combined tier
//                 (ReSTIR DI direct, ReSTIR PT indirect), transmission, emission.
//   SHADOW_VISIBILITY — the primary directional light's full visibility
//                 (shadow map, VSM or traced, times cloud and contact shadow),
//                 greyscale [0,1]; 1 where no directional light shades.
//
// Mirrored by LightingTap in Renderer/PostProcessSettings.h. Append, never
// renumber.
#define OLO_LIGHTING_TAP_NONE 0
#define OLO_LIGHTING_TAP_DIRECT_DIFFUSE 1
#define OLO_LIGHTING_TAP_DIRECT_SPECULAR 2
#define OLO_LIGHTING_TAP_INDIRECT_DIFFUSE 3
#define OLO_LIGHTING_TAP_INDIRECT_SPECULAR 4
#define OLO_LIGHTING_TAP_REMAINDER 5
#define OLO_LIGHTING_TAP_SHADOW_VISIBILITY 6
// 7 = ReflectionHitDistance: an SSR-target tap (PostProcess_SSR.glsl), never a
// lit-colour one, so oloLightingTapOutput passes the colour through for it.

vec3 g_OloTapDirectDiffuse = vec3(0.0);
vec3 g_OloTapDirectSpecular = vec3(0.0);
vec3 g_OloTapIndirectDiffuse = vec3(0.0);
vec3 g_OloTapIndirectSpecular = vec3(0.0);
vec3 g_OloTapRemainder = vec3(0.0);
float g_OloTapShadowVisibility = 1.0;

// For a shader that composes its own sum instead of calling the two compose
// functions below (forward terrain): record the same five terms from its own.
void oloRecordLightingTapTerms(vec3 directDiffuse, vec3 directSpecular, vec3 indirectDiffuse,
                               vec3 indirectSpecular, vec3 remainder)
{
    g_OloTapDirectDiffuse = directDiffuse;
    g_OloTapDirectSpecular = directSpecular;
    g_OloTapIndirectDiffuse = indirectDiffuse;
    g_OloTapIndirectSpecular = indirectSpecular;
    g_OloTapRemainder = remainder;
}

// Called by a lit shader's light loop with the PRIMARY directional light's
// final visibility (light 0; directional lights lead the light array).
void oloRecordLightingTapShadow(float visibility)
{
    g_OloTapShadowVisibility = visibility;
}

// `lane` is the camera block's u_LightingTap (include/CameraCommon.glsl), which
// only the main view's colour passes set: a probe, reflection or shadow view
// renders its ordinary frame.
vec3 oloLightingTapOutput(vec3 color, float lane)
{
    int tap = int(lane + 0.5);
    if (tap == OLO_LIGHTING_TAP_NONE)
        return color;
    if (tap == OLO_LIGHTING_TAP_DIRECT_DIFFUSE)
        return g_OloTapDirectDiffuse;
    if (tap == OLO_LIGHTING_TAP_DIRECT_SPECULAR)
        return g_OloTapDirectSpecular;
    if (tap == OLO_LIGHTING_TAP_INDIRECT_DIFFUSE)
        return g_OloTapIndirectDiffuse;
    if (tap == OLO_LIGHTING_TAP_INDIRECT_SPECULAR)
        return g_OloTapIndirectSpecular;
    if (tap == OLO_LIGHTING_TAP_REMAINDER)
        return g_OloTapRemainder;
    if (tap == OLO_LIGHTING_TAP_SHADOW_VISIBILITY)
        return vec3(g_OloTapShadowVisibility);
    return color;
}

// Radiance the deferred lighting pass passes through without lighting it —
// the sky behind the G-Buffer, per sample on the MSAA path. Under a tap it
// belongs to the Remainder (it is emission, as far as the split goes), and its
// shadow visibility is 1; every other term is zero there. Without this an edge
// pixel that is part sky carried that sky in all five taps, and the partition
// counted it five times (#1526, found by the MSAA 4 cell).
vec3 oloLightingTapPassThrough(vec3 radiance, float lane)
{
    int tap = int(lane + 0.5);
    if (tap == OLO_LIGHTING_TAP_NONE || tap == OLO_LIGHTING_TAP_REMAINDER || tap > OLO_LIGHTING_TAP_SHADOW_VISIBILITY)
        return radiance;
    if (tap == OLO_LIGHTING_TAP_SHADOW_VISIBILITY)
        return vec3(1.0);
    return vec3(0.0);
}

// How much of the surroundings a point sees, from the two estimates a frame has
// (#2215): the material's occlusion map and the screen-space pass. Often both saw
// the same hollow (a door's panel, the joint of two boards), and multiplied it
// counted twice. The lower one is the answer: it is right when they saw the same,
// and off by the weaker of the two when they did not.
float oloAmbientVisibility(float materialAO, float screenAO)
{
    return min(materialAO, screenAO);
}

// The same for snow under a closed sky (`closed` of it, #2359). Its material AO is the ridges round the valley,
// which hide another part of the sky than the house beside it does: with the lower of the two, a valley
// that has seven tenths of the sky would not show any shade lighter than that. Inside a forest it is the
// trees, and those the screen sees as well: there most of the second share is the first once more.
float oloAmbientVisibilityOnSnow(float materialAO, float screenAO, float closed)
{
    float forest = 1.0 - smoothstep(0.4, 0.65, materialAO);
    float both = materialAO * mix(screenAO, max(screenAO, 0.8), forest);
    return mix(oloAmbientVisibility(materialAO, screenAO), both, closed);
}

// What the hollow of such snow is taken to be made of: what hides the sky over snow (spruces, wooden walls,
// lift towers, rock) is far darker than the snow and a little blue, and does not throw nine tenths back.
vec3 oloBounceAlbedoOnSnow(vec3 diffuseAlbedo, float closed)
{
    return mix(diffuseAlbedo, min(diffuseAlbedo, vec3(0.18, 0.22, 0.30)), closed);
}

// How far the three rules for snow under a closed sky hold at a pixel. The ground's snow cover (`snowWeight`) has
// them everywhere. Snow that is part of a model, as a bank along a wall, has no such cover: it is white, lies
// flat (`up`, the normal's Y) and sees little of the sky. The last keeps the snow on a roof out of it.
float oloClosedSkyOnSnow(float snowWeight, vec3 albedo, float metallic, float up, float screenAO, float closed)
{
    float white = smoothstep(0.35, 0.5, min(albedo.r, min(albedo.g, albedo.b))) * (1.0 - metallic);
    float lies = smoothstep(0.2, 0.5, up);
    float hidden = 1.0 - smoothstep(0.5, 0.75, screenAO);
    return closed * max(snowWeight, white * lies * hidden);
}

// The material AO of such snow. The ground's has the ridges round the valley in it, about a fifth of the sky. A
// model cannot know them, and its snow bank would stay a bright rim beside the ground's shade.
float oloMaterialAOOnSnow(float materialAO, float snowWeight, float closed, float closedOnSnow)
{
    return materialAO * (1.0 - 0.2 * clamp(closedOnSnow - closed * snowWeight, 0.0, 1.0));
}

// The sun's shadow on such snow. What a closed sky lets through of the sun comes from the whole sky: where a
// house hides that, its shadow has already been counted, and with both the shadow's faint edge would be a
// hard one between two shades. Out in the open, and under a clear sky, the shadow stays as it is.
float oloSunShadowOnSnow(float shadow, float screenAO, float closed)
{
    return mix(shadow, 1.0, 0.85 * closed * (1.0 - smoothstep(0.5, 0.95, screenAO)));
}

// The share of the DIFFUSE ambient light that still arrives at that visibility
// (#2215). What hides the sky is not black: it is lit and throws light back, and
// near a crease it has about the surface's own colour. The cubic is the fit of
// Jimenez, Wu, Pesce and Jarabo, "Practical Realtime Strategies for Accurate
// Indirect Occlusion" (2016), to path-traced hollows of one albedo. Dark ground
// keeps its occlusion as it was; the inside of a white lamp shade that sees a
// quarter of the surroundings gets half of their light, not a quarter.
vec3 oloBouncedVisibility(float visibility, vec3 diffuseAlbedo)
{
    vec3 a = 2.0404 * diffuseAlbedo - 0.3324;
    vec3 b = -4.7951 * diffuseAlbedo + 0.6417;
    vec3 c = 2.7552 * diffuseAlbedo + 0.6903;
    vec3 bounced = ((visibility * a + b) * visibility + c) * visibility;
    return clamp(bounced, vec3(visibility), vec3(1.0));
}

OloSurfaceLighting oloComposeReflectedLighting(OloSurfaceLighting direct, OloSurfaceLighting ambient,
                                               float ambientVisibility, vec3 diffuseAlbedo,
                                               vec3 tracedIndirectDiffuse)
{
    vec3 diffuseVisibility = oloBouncedVisibility(ambientVisibility, diffuseAlbedo);
    g_OloTapDirectDiffuse = direct.Diffuse;
    g_OloTapDirectSpecular = direct.Specular;
    g_OloTapIndirectDiffuse = ambient.Diffuse * diffuseVisibility + tracedIndirectDiffuse;
    g_OloTapIndirectSpecular = ambient.Specular * ambientVisibility;
    return OloSurfaceLighting(direct.Diffuse + g_OloTapIndirectDiffuse, direct.Specular + g_OloTapIndirectSpecular);
}

vec3 oloComposeSurfaceRadiance(OloSurfaceLighting lighting, vec3 unsplitDirect, vec3 transmitted, vec3 emissive)
{
    g_OloTapRemainder = unsplitDirect + transmitted + emissive;
    return oloSurfaceLightingSum(lighting) + unsplitDirect + transmitted + emissive;
}

// The scattering mask: how much of THIS pixel scatters below the surface.
// Unitless, [0,1], and identical on the forward, forward+ and deferred paths
// because all three derive it from the same two numbers.
//
// `1 - metallic` rather than an authored map: a metal has no subsurface
// transport at all, and metallic is already per-pixel on every path (a map on
// forward, G-Buffer RT0's alpha on deferred), so this costs nothing and is
// physically the right gate. An AUTHORED mask map is #1241's, together with the
// diffusion it masks -- this is the term that says where scattering may happen,
// not how strong it is.
float oloSkinScatteringMask(int materialKind, float metallic)
{
    if (materialKind != OLO_MATERIAL_KIND_SKIN)
        return 0.0;
    return clamp(1.0 - metallic, 0.0, 1.0);
}

// =============================================================================
// NORMAL MAPPING UTILITIES
// =============================================================================

// -----------------------------------------------------------------------------
// SINGLE SOURCE OF TRUTH for normal mapping. Every path that consumes a normal
// map goes through decodeTangentNormal + applyNormalMapTBN below:
//
//   * classic forward/deferred and the virtual-geometry HARDWARE raster
//     (VirtualMeshGBuffer.glsl)      -> getNormalFromMap      (dFdx/dFdy derivatives)
//   * the virtual-geometry SOFTWARE raster's visibility resolve
//     (VirtualVisibilityResolve.glsl)-> getNormalFromMapGrad  (analytic derivatives)
//
// The resolve pass is a FULLSCREEN draw, so it cannot use dFdx: neighbouring
// pixels can belong to a different triangle, a different cluster, even a
// different instance. It therefore passes explicit per-pixel screen-space
// derivatives of world position and texcoord — the same quantities dFdx/dFdy
// would produce — instead of re-deriving a tangent frame of its own.
//
// It used to re-derive one, and it had DRIFTED from this file: it sampled z from the
// blue channel (re-introducing the #440 BC5/RGTC inversion for software-rasterized
// clusters) and it used the opposite bitangent. Both halves of a single
// virtual-geometry frame shaded the same material differently. Keeping ONE decode and
// ONE TBN construction here is what makes that class of bug impossible rather than
// merely fixed.
//
// The convention is the path tracer's (ReferenceScene::ApplyNormalMap and
// include/RayHitTriangle.glsl): +X of the map leans towards dP/du, +Y towards dP/dv.
// -----------------------------------------------------------------------------

// Decode a tangent-space normal from a normal-map sample's xy.
//
// Reconstruct z from xy rather than sampling the blue channel. A tangent-space
// unit normal always has z = sqrt(1 - x^2 - y^2), so this is correct for ordinary
// 3-channel (RGB) normal maps AND required for 2-channel BC5/RGTC2 normal maps,
// whose blue channel is 0 on the GPU (sampling it would give z = -1 and invert the
// normal). Reconstruction is done after the xy intensity scale so the result stays
// unit length. (#440)
vec3 decodeTangentNormal(vec2 sampledXY, float normalScale)
{
    vec2 nxy = sampledXY * 2.0 - 1.0;
    nxy *= normalScale;
    float nz = sqrt(max(0.0, 1.0 - min(1.0, dot(nxy, nxy))));
    return vec3(nxy, nz);
}

// The epsilon every degeneracy guard below tests a SQUARED length against.
// 1e-20 => a vector shorter than 1e-10, which is where fp32 normalisation stops
// being meaningful (the squared length underflows to a denormal at ~1e-19).
const float kDegenerateEpsilon = 1e-20;

// The interpolated vertex normal, made SAFE to normalize.
//
// `normalize(normal)` is NaN for a zero-length input, and NaN in => NaN out for a
// non-finite one. Both inputs occur in real imported data: a zero-area triangle has
// no face normal for the generator to accumulate, a vertex whose smooth normals
// cancel sums to zero, and an importer can hand us a NaN outright. MeshOptimization
// DETECTS zero-area triangles and deliberately KEEPS them (they carry real 3D area),
// so the renderer is the thing that has to cope. A NaN normal is written into the
// octahedral G-Buffer and resolves in deferred lighting as a blown-out white pixel —
// the same failure the UV-degenerate guard below fixes, one line higher up.
//
// Fallback: the GEOMETRIC normal of the surface, rebuilt from the screen-space
// position derivatives. cross(dP/dx, dP/dy) is the plane's normal and, with GL's
// lower-left window origin, points TOWARD the viewer; Vulkan's framebuffer y runs the
// other way, so the operands swap there. A fragment we are looking at gets a normal
// facing us, which is the only defensible answer for a surface whose authored normal
// carries no direction at all. It is exact for a flat triangle and
// correct to first order otherwise; unlike a constant it stays orientation-aware, and
// unlike the raw input it is always finite and unit-length. If the position gradient
// is degenerate too (a fully collapsed fragment) there is nothing left to derive, so
// return a fixed axis: still wrong, but finite — a NaN would poison every downstream
// channel, a unit vector only mis-shades one pixel.
//
// Guards are written `!(x > eps)` rather than `x < eps` so a NaN also takes the
// fallback (every comparison against NaN is false).
// Pinned by PbrNormalMapTest.ZeroAndNaNVertexNormalsFallBackToTheGeometricNormal.
vec3 sanitizeSurfaceNormal(vec3 normal, vec3 dpdx, vec3 dpdy)
{
    float nLenSq = dot(normal, normal);
    if (nLenSq > kDegenerateEpsilon)
        return normal * inversesqrt(nLenSq);

#ifdef OLO_VULKAN
    vec3 gRaw = cross(dpdy, dpdx);
#else
    vec3 gRaw = cross(dpdx, dpdy);
#endif
    float gLenSq = dot(gRaw, gRaw);
    if (!(gLenSq > kDegenerateEpsilon))
        return vec3(0.0, 0.0, 1.0);

    return gRaw * inversesqrt(gLenSq);
}

// The smallest |sin| of the angle between the two UV gradients that still defines a
// tangent frame. Below it the UV Jacobian's SIGN is rounding noise, and the frame
// would flip from pixel to pixel.
const float kMinUvGradientSine = 1e-4;

// Rotate a tangent-space normal into world space with a TBN built from the
// surface's derivatives: dpdx/dpdy = d(worldPos)/d(x,y), duvdx/duvdy = d(texCoord)/d(x,y).
//
// THE FRAME BELONGS TO THE SURFACE, not to the view. T points along dP/du and B along
// dP/dv, whichever way the triangle winds on screen, because both solutions below are
// multiplied by the sign of the UV Jacobian. That is what makes the result the same
//   * on both backends: Vulkan's framebuffer y runs opposite to GL's window y, so
//     dFdy has the opposite sign there;
//   * from both sides of a two-sided surface and in a mirrored (planar reflection)
//     view, where only the screen winding differs;
//   * for a mirrored UV chart and a mirrored instance.
// Without the sign, T followed the winding and B was -cross(N, T) whatever the UVs
// said: every map's green channel read inverted on OpenGL and its red one on Vulkan.
// Pinned by PbrNormalMapTest.TheTangentFrameFollowsTheUvsLikeThePathTracers.
vec3 applyNormalMapTBN(vec3 tangentNormal, vec3 dpdx, vec3 dpdy, vec2 duvdx, vec2 duvdy, vec3 normal)
{
    // NOT normalize(normal): that is NaN for a zero/NaN input normal, and the NaN
    // would flow straight through the cross products below into the G-Buffer.
    vec3 N = sanitizeSurfaceNormal(normal, dpdx, dpdy);

    // A UV-DEGENERATE triangle has no tangent frame to rotate the tangent-space normal
    // by, so the only meaningful answer is the geometric normal. Two kinds exist and
    // Sponza's mesh ships 314 of them (mesh simplification, the cluster LOD DAG of
    // issue #629, produces more):
    //   * all three corners share a texcoord, so both UV gradients are zero. Without a
    //     guard this is normalize(vec3(0)), and the NaN reaches the G-Buffer and
    //     resolves as a blown-out white pixel: the white lacework along the potted
    //     vines' leaves;
    //   * the three texcoords are distinct but COLLINEAR (234 of the 314), so dP/du
    //     does not exist and any tangent would be arbitrary.
    // One scale-free test on the Jacobian covers both. Its threshold is near rounding
    // noise on purpose: the same ratio is small for a well-mapped surface seen at a
    // grazing angle, and 1e-4 is a footprint ten thousand times longer than wide,
    // where the map has long been filtered flat.
    //
    // Guards are written `!(x > eps)` so a NaN derivative also takes the fallback.
    // Pinned by PbrNormalMapTest.DegenerateUvGradientFallsBackToGeometricNormal and
    // quadrant C of PbrNormalMapTest.ZeroAndNaNVertexNormalsFallBackToTheGeometricNormal.
    float uvJacobian = duvdx.s * duvdy.t - duvdy.s * duvdx.t;
    if (!(abs(uvJacobian) > kMinUvGradientSine * length(duvdx) * length(duvdy)))
        return N;
    float uvSign = (uvJacobian < 0.0) ? -1.0 : 1.0;

    // dP/du and dP/dv up to a positive scale (the Jacobian's magnitude).
    vec3 dPdu = (dpdx * duvdy.t - dpdy * duvdx.t) * uvSign;
    vec3 dPdv = (dpdy * duvdx.s - dpdx * duvdy.s) * uvSign;

    // Gram-Schmidt against the shading normal: the derivatives lie in the triangle's
    // plane and the interpolated normal need not be perpendicular to it.
    vec3 tRaw = dPdu - N * dot(N, dPdu);
    float tLenSq = dot(tRaw, tRaw);
    if (!(tLenSq > kDegenerateEpsilon))
        return N;

    vec3 T = tRaw * inversesqrt(tLenSq);
    vec3 B = cross(N, T);
    if (dot(B, dPdv) < 0.0)
        B = -B;
    mat3 TBN = mat3(T, B, N);

    return normalize(TBN * tangentNormal);
}

// Get normal from normal map using the derivative method (hardware-rasterized
// fragments: dFdx/dFdy are available and address the real neighbouring pixels).
vec3 getNormalFromMap(sampler2D normalMap, vec2 texCoords, vec3 worldPos, vec3 normal, float normalScale)
{
    vec3 tangentNormal = decodeTangentNormal(texture(normalMap, texCoords).xy, normalScale);
    return applyNormalMapTBN(tangentNormal,
                             dFdx(worldPos), dFdy(worldPos),
                             dFdx(texCoords), dFdy(texCoords),
                             normal);
}

// Same, for callers that must supply their derivatives explicitly (the software
// rasterizer's fullscreen visibility resolve). The texture sample uses the same
// uv gradients as the TBN, so mip selection matches the hardware path too.
vec3 getNormalFromMapGrad(sampler2D normalMap, vec2 texCoords,
                          vec3 dpdx, vec3 dpdy, vec2 duvdx, vec2 duvdy,
                          vec3 normal, float normalScale)
{
    vec3 tangentNormal = decodeTangentNormal(textureGrad(normalMap, texCoords, duvdx, duvdy).xy, normalScale);
    return applyNormalMapTBN(tangentNormal, dpdx, dpdy, duvdx, duvdy, normal);
}

// =============================================================================
// COLOR UTILITIES
// =============================================================================

// Linear to sRGB conversion (accurate)
vec3 linearToSRGB(vec3 color)
{
    return pow(color, vec3(INV_GAMMA));
}

// sRGB to linear conversion (accurate)
vec3 sRGBToLinear(vec3 color)
{
    return pow(color, vec3(GAMMA));
}

// ACES tone mapping
vec3 acesToneMapping(vec3 color)
{
    const float a = 2.51;
    const float b = 0.03;
    const float c = 2.43;
    const float d = 0.59;
    const float e = 0.14;

    return SATURATE((color * (a * color + b)) / (color * (c * color + d) + e));
}

// Reinhard tone mapping
vec3 reinhardToneMapping(vec3 color)
{
    return color / (color + vec3(1.0));
}

// Uncharted 2 tone mapping
vec3 uncharted2ToneMapping(vec3 color)
{
    const float A = 0.15;
    const float B = 0.50;
    const float C = 0.10;
    const float D = 0.20;
    const float E = 0.02;
    const float F = 0.30;

    return ((color * (A * color + C * B) + D * E) / (color * (A * color + B) + D * F)) - E / F;
}

// Unified post-processing function - tone mapping + gamma correction in one pass
// This prevents redundant gamma correction by combining operations
vec3 postProcessColor(vec3 hdrColor, int tonemapOperator, bool applyGamma)
{
    vec3 toneMappedColor;

    // Apply tone mapping
    switch (tonemapOperator)
    {
        case TONEMAP_REINHARD:
            toneMappedColor = reinhardToneMapping(hdrColor);
            break;
        case TONEMAP_ACES:
            toneMappedColor = acesToneMapping(hdrColor);
            break;
        case TONEMAP_UNCHARTED2:
            toneMappedColor = uncharted2ToneMapping(hdrColor);
            break;
        default: // TONEMAP_NONE
            toneMappedColor = SATURATE(hdrColor);
            break;
    }

    // Apply gamma correction only if requested (prevents double application)
    if (applyGamma) {
        return linearToSRGB(toneMappedColor);
    }

    return toneMappedColor;
}

// =============================================================================
// GGX VNDF IMPORTANCE SAMPLING (issue #706)
//
// Heitz, "Sampling the GGX Distribution of Visible Normals", JCGT 7(4), 2018.
//
// MathCommon.glsl's ImportanceSampleGGX samples the FULL normal distribution D. At grazing
// angles most of the microfacets it draws are backfacing or masked, so their
// contribution is thrown away — the sample is wasted and the variance stays
// high exactly where a rough surface is most visible. Sampling the VISIBLE
// normal distribution D_vis(H) = G1(V) * max(0, V.H) * D(H) / (N.V) instead
// only ever draws microfacets the viewer can actually see.
//
// ---------------------------------------------------------------------------
// THE WEIGHT IS NOT OPTIONAL, AND OMITTING IT FAILS SILENTLY
// ---------------------------------------------------------------------------
// With VNDF sampling the specular estimator collapses to
//
//     f * cos(theta_L) / pdf  ==  F * (G2 / G1)
//
// so a VNDF-sampled ray must be weighted by ggxVNDFWeight(). Drop it and every
// sample is weighted 1 instead of G2/G1 <= 1, which OVERESTIMATES the shadowed
// portion of the lobe. Nothing throws, no test that only checks "is the image
// plausible" notices, and the resulting image is believably lit and
// permanently, quietly wrong — brighter than it should be, most at grazing
// angles. Pinned by StochasticSamplerTest.VndfEstimatorMatchesBruteForce,
// which also asserts the unweighted form FAILS the same comparison.
//
// ---------------------------------------------------------------------------
// A NOTE ON ALPHA
// ---------------------------------------------------------------------------
// These functions use alpha = roughness * roughness, matching distributionGGX
// above (whose `a` is roughness*roughness and `a2` its square). The Lambda
// below is the one that pairs with D, which is what unbiasedness requires.
//
// This block used to record a divergence: geometrySmithHeightCorrelated
// squared roughness only once, so the engine's D and G described different
// surfaces, and that was noted here rather than fixed because it was believed
// to move every lit golden. Issue #904 resolved it — the mismatched function
// turned out to be on an unreferenced path, so nothing rendered had to change.
// It is now visibilitySmithGGXCorrelated and agrees with the alpha used here;
// the exact identity between the two is asserted by
// ReferenceBRDFTest.HeightCorrelatedVisibilityMatchesTheVndfLambda. See THE
// ALPHA LEDGER in the GEOMETRY FUNCTIONS section for the whole picture.
// =============================================================================

// Smith's Lambda for GGX, from the cosine with the (macro)surface normal.
float ggxSmithLambda(float NdotX, float alpha)
{
    float c = clamp(abs(NdotX), 1.0e-4, 1.0);
    float c2 = c * c;
    float tan2 = (1.0 - c2) / c2;
    return 0.5 * (-1.0 + sqrt(1.0 + alpha * alpha * tan2));
}

// The VNDF sample weight G2/G1 (Heitz 2018 eq. 20), height-correlated Smith.
// Multiply the sampled direction's radiance by this. Returns 0 below the
// horizon, where the sample carries no energy.
float ggxVNDFWeight(float NdotV, float NdotL, float roughness)
{
    if (NdotL <= 0.0 || NdotV <= 0.0)
        return 0.0;

    float alpha = roughness * roughness;
    float lambdaV = ggxSmithLambda(NdotV, alpha);
    float lambdaL = ggxSmithLambda(NdotL, alpha);
    return (1.0 + lambdaV) / (1.0 + lambdaV + lambdaL);
}

// Sample a visible microfacet normal in TANGENT space (z = macrosurface normal).
// `Ve` is the view direction in the same space, pointing AWAY from the surface.
// Heitz 2018, section 3.2 — the reference listing, transcribed.
vec3 sampleGGXVNDFTangent(vec3 Ve, float alphaX, float alphaY, vec2 Xi)
{
    // 1. Stretch the view direction so the ellipsoid becomes a hemisphere.
    vec3 Vh = normalize(vec3(alphaX * Ve.x, alphaY * Ve.y, Ve.z));

    // 2. Orthonormal basis around Vh (degenerate when Vh is the pole).
    float lenSq = Vh.x * Vh.x + Vh.y * Vh.y;
    vec3 T1 = (lenSq > 0.0) ? (vec3(-Vh.y, Vh.x, 0.0) * inversesqrt(lenSq)) : vec3(1.0, 0.0, 0.0);
    vec3 T2 = cross(Vh, T1);

    // 3. Uniform point on the projected area: a disk, with the half below the
    //    horizon squashed so it lands inside the visible hemisphere's silhouette.
    float r = sqrt(Xi.x);
    float phi = TWO_PI * Xi.y;
    float t1 = r * cos(phi);
    float t2 = r * sin(phi);
    float s = 0.5 * (1.0 + Vh.z);
    t2 = (1.0 - s) * sqrt(max(0.0, 1.0 - t1 * t1)) + s * t2;

    // 4. Lift back onto the hemisphere, then unstretch to the ellipsoid.
    vec3 Nh = t1 * T1 + t2 * T2 + sqrt(max(0.0, 1.0 - t1 * t1 - t2 * t2)) * Vh;
    return normalize(vec3(alphaX * Nh.x, alphaY * Nh.y, max(0.0, Nh.z)));
}

// World-space wrapper: returns a visible half-vector around N for view dir V.
// Isotropic; pass roughness, not alpha.
vec3 sampleGGXVNDF(vec3 N, vec3 V, float roughness, vec2 Xi)
{
    vec3 tangent;
    vec3 bitangent;
    OrthonormalBasis(N, tangent, bitangent);

    vec3 Ve = vec3(dot(V, tangent), dot(V, bitangent), dot(V, N));
    float alpha = roughness * roughness;
    vec3 H = sampleGGXVNDFTangent(Ve, alpha, alpha, Xi);
    return normalize(tangent * H.x + bitangent * H.y + N * H.z);
}

// =============================================================================
// PBR CLOSURE V2 (issue #975)
// =============================================================================
// Height-correlated GGX with a common roughness floor for evaluation, sampling and
// density. The energy table couples diffuse and specular and restores multiple scattering.
#include "PBRClosureV2Energy.glsl"

// v2 perceptual-roughness clamp — the ONLY roughness guard in the v2 closure.
// Applied identically before evaluating, sampling and computing the density.
float closureV2Roughness(float roughness)
{
    return clamp(roughness, MIN_ROUGHNESS, MAX_ROUGHNESS);
}

// Where a mu or roughness value lands on the generated energy table's axis.
// The nodes are node-centred and square-root spaced, value_j = (j / (N - 1))^2
// (issue #1478; PBRClosureV2Energy.glsl says why), so the coordinate is
// sqrt(value) * (N - 1) and both endpoints are nodes: nothing clamps short of
// 0 or 1 and nothing extrapolates. C++ twin: GgxEnergyTableCoordinate.
float ggxEnergyTableCoordinate(float value)
{
    return sqrt(clamp(value, 0.0, 1.0)) * float(OLO_GGX_ENERGY_TABLE_SIZE - 1);
}

// The roughness half of an energy-table lookup: the lower row of the pair and
// the weight between the two. It depends on roughness alone, so a light loop
// finds it once per pixel and every per-light lookup reuses it (issue #997).
// C++ twin: GgxEnergyRow.
struct GgxEnergyRow
{
    int Y0;
    float Fy;
};

GgxEnergyRow ggxEnergyRow(float roughness)
{
    float y = ggxEnergyTableCoordinate(roughness);
    int y0 = min(int(y), OLO_GGX_ENERGY_TABLE_SIZE - 2);
    return GgxEnergyRow(y0, y - float(y0));
}

// Bilinear lookup of both single-scatter moments in the generated 16x16
// table: x = 1 - Ess(mu, r), y = Schlick(mu, r). `roughness` is the AUTHORED
// perceptual roughness (the table rows bake the v2 alpha clamp in, so callers
// pass it un-floored). The lower cell index stops at N - 2 so value 1 reads the
// last node with weight 1. Entries decode from the half-packed constants in
// PBRClosureV2Energy.glsl — see that file's header for why the packing itself
// is load-bearing (NVIDIA C5025 at link). C++ twin: GgxEnergyAtRow / GgxEnergy.
vec2 ggxEnergyAtRow(float mu, GgxEnergyRow row)
{
    float x = ggxEnergyTableCoordinate(mu);
    int x0 = min(int(x), OLO_GGX_ENERGY_TABLE_SIZE - 2);
    int y0 = row.Y0;
    float fx = x - float(x0);
    float fy = row.Fy;
    vec2 v00 = ggxEnergyEntry(y0 * OLO_GGX_ENERGY_TABLE_SIZE + x0);
    vec2 v10 = ggxEnergyEntry(y0 * OLO_GGX_ENERGY_TABLE_SIZE + x0 + 1);
    vec2 v01 = ggxEnergyEntry((y0 + 1) * OLO_GGX_ENERGY_TABLE_SIZE + x0);
    vec2 v11 = ggxEnergyEntry((y0 + 1) * OLO_GGX_ENERGY_TABLE_SIZE + x0 + 1);
    return mix(mix(v00, v10, fx), mix(v01, v11, fx), fy);
}

vec2 ggxEnergy(float mu, float roughness)
{
    return ggxEnergyAtRow(mu, ggxEnergyRow(roughness));
}

// Linear lookup of the averages row over the same roughness axis:
// x = 1 - E_avg(r), y = Schlick_avg(r). C++ twin: GgxEnergyAverage.
vec2 ggxEnergyAverageAtRow(GgxEnergyRow row)
{
    return mix(ggxEnergyAvgEntry(row.Y0), ggxEnergyAvgEntry(row.Y0 + 1), row.Fy);
}

vec2 ggxEnergyAverage(float roughness)
{
    return ggxEnergyAverageAtRow(ggxEnergyRow(roughness));
}

// The directional albedo of the WHOLE v2 specular lobe from one table read
// `energy` = (1 - Ess, Schlick):
//
//     E_spec = F0 (Ess - Schlick) + Schlick   single scatter, Schlick F
//            + F_ms (1 - Ess)                 the Kulla-Conty lobe's integral
//
// The second line is exact: the lobe's l-dependence is (1 - Ess(mu_l)) /
// (1 - E_avg) and 2 int (1 - Ess) mu dmu = 1 - E_avg. The same expression on
// the averages row gives E_spec_avg. C++ twin: ClosureV2SpecularAlbedo.
vec3 closureV2SpecularAlbedo(vec2 energy, vec3 F0, vec3 fresnelMs)
{
    return F0 * (1.0 - energy.x - energy.y) + energy.y + fresnelMs * energy.x;
}

// What the energy tables give closureV2EvaluateSplit for one (V, L) pair.
// C++ twin: ClosureV2EnergyTerms.
struct ClosureV2Energy
{
    vec3 MultiScatter;    // Kulla-Conty lobe, cosine NOT included
    vec3 DiffuseCoupling; // the Lambert weight that replaces (1 - F(V.H))
};

// Every table-driven term of the v2 closure, from one lookup per direction
// and one of the averages row. C++ twin: ClosureV2Energy.
//
// (a) Kulla-Conty multiple-scattering compensation lobe:
//
//     f_ms = F_ms * (1 - Ess(NdotV)) * (1 - Ess(NdotL)) / (pi * (1 - E_avg))
//     F_ms = F_avg^2 * E_avg / (1 - F_avg * (1 - E_avg)),  F_avg = F0 + (1-F0)/21
//
// Symmetric in NdotV/NdotL, so it preserves reciprocity. With F_avg == 1 the
// hemispherical integral of f_ms * cos is exactly 1 - Ess(NdotV): the white
// furnace closes to 1 analytically, which is what the furnace test asserts.
//
// (b) The energy-conserving diffuse coupling (issue #1479):
//
//     w_d = (1 - E_spec(NdotV)) (1 - E_spec(NdotL)) / (1 - E_spec_avg)
//
// per channel. Its cosine integral over L is exactly 1 - E_spec(NdotV), so a
// white dielectric reflects what it receives. The (1 - F(V.H)) weight it
// replaces subtracted each pair's own half-vector Fresnel instead, and at
// grazing view left the diffuse almost all its energy while the specular took
// ~0.9 of it (1.83x at roughness 0.05). Symmetric, so v2 stays reciprocal. A
// negative 1 - E_spec (bilinear overshoot) reads as 0; the 1e-4 denominator
// floor is reached only by an F0 -> 1 channel, whose numerator is ~0 too.
//
// SPLIT IN TWO (issue #997). Everything above except the NdotL lookup depends
// on the view and the material alone, so closureV2EnergyView computes it once
// per shading point and closureV2EnergyForLight does the per-light rest: one
// table lookup at NdotL (on the row the view already found) and the products.
// Every expression is the one the single-call body evaluated, operand for
// operand, so the hoist is bit-identical; closureV2Energy below is the two
// halves composed. C++ twins: ClosureV2EnergyView / ClosureV2EnergyForLight.
struct ClosureV2EnergyViewTerms
{
    vec3 F0;
    GgxEnergyRow Row;   // the authored roughness's table row
    float LossV;        // energyV.x = 1 - Ess(NdotV)
    bool Compensates;   // lossAvg >= 1e-4: the Kulla-Conty lobe is on
    float PiLossAvg;    // PI * lossAvg, the lobe's denominator
    vec3 FresnelMs;     // F_ms, zero when the lobe is off
    vec3 RemainingV;    // max(1 - E_spec(NdotV), 0)
    vec3 RemainingAvg;  // max(1 - E_spec_avg, 1e-4)
};

ClosureV2EnergyViewTerms closureV2EnergyView(float NdotV, float roughness, vec3 F0)
{
    ClosureV2EnergyViewTerms view;
    view.F0 = F0;
    view.Row = ggxEnergyRow(roughness);
    vec2 average = ggxEnergyAverageAtRow(view.Row);
    vec2 energyV = ggxEnergyAtRow(NdotV, view.Row);
    float lossAvg = average.x;
    view.LossV = energyV.x;

    vec3 fresnelMs = vec3(0.0);
    // Below the table's resolution the lobe is near-mirror and sheds nothing
    // worth compensating; this also guards the 1/lossAvg denominator.
    view.Compensates = lossAvg >= 1.0e-4;
    view.PiLossAvg = PI * lossAvg;
    if (view.Compensates)
    {
        float eAvg = 1.0 - lossAvg;
        vec3 fAvg = F0 + (vec3(1.0) - F0) * (1.0 / 21.0);
        fresnelMs = fAvg * fAvg * eAvg / (vec3(1.0) - fAvg * lossAvg);
    }
    view.FresnelMs = fresnelMs;

    view.RemainingV = max(vec3(1.0) - closureV2SpecularAlbedo(energyV, F0, fresnelMs), vec3(0.0));
    view.RemainingAvg = max(vec3(1.0) - closureV2SpecularAlbedo(average, F0, fresnelMs), vec3(1.0e-4));
    return view;
}

ClosureV2Energy closureV2EnergyForLight(ClosureV2EnergyViewTerms view, float NdotL)
{
    vec2 energyL = ggxEnergyAtRow(NdotL, view.Row);

    ClosureV2Energy terms;
    terms.MultiScatter = vec3(0.0);
    if (view.Compensates)
        terms.MultiScatter = view.FresnelMs * (view.LossV * energyL.x) / view.PiLossAvg;

    vec3 remainingL = max(vec3(1.0) - closureV2SpecularAlbedo(energyL, view.F0, view.FresnelMs), vec3(0.0));
    terms.DiffuseCoupling = view.RemainingV * remainingL / view.RemainingAvg;
    return terms;
}

ClosureV2Energy closureV2Energy(float NdotV, float NdotL, float roughness, vec3 F0)
{
    return closureV2EnergyForLight(closureV2EnergyView(NdotV, roughness, F0), NdotL);
}

// Single-scatter GGX for punctual and finite emitters. The caller supplies
// the clamped perceptual roughness used by both D and visibility.
vec3 closureV2SingleScatter(vec3 N, vec3 V, vec3 L, vec3 F0, float r)
{
    vec3 H = normalize(V + L);
    float D = distributionGGXUnclampedNH(N, H, r);
    float Vis = visibilitySmithGGXCorrelated(N, V, L, r);
    vec3 F = fresnelSchlick(max(dot(H, V), 0.0), F0);
    return D * Vis * F;
}

// One shading point's view of the v2 closure: everything Evaluate needs that
// does not depend on L (issue #997). A light loop builds it once, before the
// loop, with closureV2PrepareSurface, and hands it to every per-light
// evaluator; the per-light cost is then the single-scatter lobe plus one
// energy-table lookup. C++ twin: ClosureV2Surface.
struct ClosureV2Surface
{
    vec3 Albedo;
    float Metallic;
    float Roughness;  // AUTHORED: what the energy lookups take
    float R;          // closureV2Roughness(Roughness): what D and Vis take
    vec3 F0;
    ClosureV2EnergyViewTerms Energy;
};

ClosureV2Surface closureV2PrepareSurface(vec3 N, vec3 V, vec3 albedo, float metallic, float roughness)
{
    ClosureV2Surface s;
    s.Albedo = albedo;
    s.Metallic = metallic;
    s.Roughness = roughness;
    s.R = closureV2Roughness(roughness);
    s.F0 = mix(vec3(DEFAULT_DIELECTRIC_F0), albedo, metallic);
    // The energy lookup takes the AUTHORED roughness per its contract — the
    // table rows bake the v2 clamp in (rows 0-3 all hold the r = 0.04 lobe,
    // and 0.04 lands on node 3, so the clamped r would read the same value).
    // C++ twin agrees (ClosureV2Evaluate).
    s.Energy = closureV2EnergyView(max(dot(N, V), 0.0), roughness, s.F0);
    return s;
}

// v2 Evaluate: f(V, L) WITHOUT the cosine term, matching cookTorranceBRDF's
// convention — callers multiply by NdotL. `s` is closureV2PrepareSurface of
// the same N and V.
OloSurfaceLighting closureV2EvaluateSplitPrepared(ClosureV2Surface s, vec3 N, vec3 V, vec3 L)
{
    float NdotL = max(dot(N, L), 0.0);
    ClosureV2Energy energy = closureV2EnergyForLight(s.Energy, NdotL);
    vec3 specular = closureV2SingleScatter(N, V, L, s.F0, s.R) + energy.MultiScatter;

    vec3 kD = energy.DiffuseCoupling * (1.0 - s.Metallic);
    // Split, not summed (issue #1231). The multiple-scattering compensation is
    // part of the SPECULAR half (it folds back into the specular lobe the
    // single-scatter GGX term lost); the coupling belongs to the DIFFUSE half.
    return OloSurfaceLighting(kD * s.Albedo * INV_PI, specular);
}

// The one-shot spelling, for a caller that evaluates one direction per
// shading point (a probe, a path vertex, a ReSTIR shade).
OloSurfaceLighting closureV2EvaluateSplit(vec3 N, vec3 V, vec3 L, vec3 albedo, float metallic, float roughness)
{
    return closureV2EvaluateSplitPrepared(closureV2PrepareSurface(N, V, albedo, metallic, roughness), N, V, L);
}

// The combined spelling. Same expression, same order, as the body it replaced.
vec3 closureV2Evaluate(vec3 N, vec3 V, vec3 L, vec3 albedo, float metallic, float roughness)
{
    return oloSurfaceLightingSum(closureV2EvaluateSplit(N, V, L, albedo, metallic, roughness));
}

// ---------------------------------------------------------------------------
// v2 Sample / Pdf — the other two thirds of the contract triple. No raster
// pass calls these yet; they exist so a GPU path tracer / ReSTIR pass
// inherits a sampler and density that already agree with Evaluate. Coverage
// is honest about its shape: closureV2Pdf and closureV2Evaluate are
// parity-tested texel-for-texel against the C++ twins
// (ClosureV2GpuParityTest); closureV2SampleBRDF is compile-covered through
// that probe's include and its DENSITY is the pinned closureV2Pdf, but the
// draw itself runs for the first time in its first consumer — extend the
// parity probe with a sampled-tuple channel in that PR.
// ---------------------------------------------------------------------------

// Rec. 709 luminance — twin of ReferenceBRDF.h's Luminance.
float closureV2Luminance(vec3 c)
{
    return dot(c, vec3(0.2126, 0.7152, 0.0722));
}

// Lobe selection probability — twin of ReferenceBRDF.h's
// SpecularLobeProbability (see its comment for why the clamp to [0.1, 0.9]
// is load-bearing: a zero probability on a lobe that carries energy is the
// classic silent bias of one-sample mixture estimators).
float closureV2SpecularProbability(vec3 albedo, float metallic)
{
    vec3 F0 = mix(vec3(DEFAULT_DIELECTRIC_F0), albedo, metallic);
    vec3 diffuse = albedo * (1.0 - metallic);
    float specularWeight = closureV2Luminance(F0);
    float diffuseWeight = closureV2Luminance(diffuse);
    float total = specularWeight + diffuseWeight;
    if (!(total > 0.0))
        return 0.5;
    return clamp(specularWeight / total, 0.1, 0.9);
}

// Cosine-weighted hemisphere sample about N (Malley's method) — twin of
// ReferenceBRDF.h's CosineSampleHemisphere. Body-identical to
// StochasticCommon.glsl's OloCosineHemisphere, which this file CANNOT call
// (StochasticCommon includes PBRCommon, not the reverse); if the shared
// sampler ever moves to MathCommon.glsl, delete this copy and call it — and
// keep StochasticCommon's stratification contract in mind (Xi.x drives the
// radius and must be the stratified component).
vec3 closureV2CosineSampleHemisphere(vec2 Xi, vec3 N)
{
    float r = sqrt(max(Xi.x, 0.0));
    float phi = TWO_PI * Xi.y;
    float x = r * cos(phi);
    float y = r * sin(phi);
    float z = sqrt(max(0.0, 1.0 - Xi.x));

    vec3 tangent;
    vec3 bitangent;
    OrthonormalBasis(N, tangent, bitangent);
    return normalize(tangent * x + bitangent * y + N * z);
}

// Conditional density of the visible-normal specular draw, shared with the
// replay chart. Directions here already passed the positive NdotL check.
float closureV2SpecularPdf(vec3 N, vec3 V, vec3 L, float roughness)
{
    float NdotV = dot(N, V);
    if (NdotV <= 0.0)
        return 0.0;
    float r = closureV2Roughness(roughness);
    float G1V = 1.0 / (1.0 + ggxSmithLambda(NdotV, r * r));
    return G1V * distributionGGXUnclampedNH(N, normalize(V + L), r) / (4.0 * NdotV);
}


// v2 Pdf: the density of closureV2SampleBRDF below, and nothing else. The
// specular term is the VNDF density through the reflection Jacobian,
//     pdf(L) = G1(NdotV) * D(NdotH) / (4 * NdotV),
// on the SAME clamped-alpha D that Evaluate uses. Directions below the
// horizon report 0.
float closureV2Pdf(vec3 N, vec3 V, vec3 L, vec3 albedo, float metallic, float roughness)
{
    float NdotL = dot(N, L);
    if (NdotL <= 0.0)
        return 0.0;

    float pSpecular = closureV2SpecularProbability(albedo, metallic);
    float pdfDiffuse = NdotL * INV_PI;
    float pdfSpecular = closureV2SpecularPdf(N, V, L, roughness);
    return pSpecular * pdfSpecular + (1.0 - pSpecular) * pdfDiffuse;
}

struct ClosureV2Sample
{
    vec3 L;       // sampled direction
    vec3 Value;   // full closureV2Evaluate(V, L); cosine NOT included
    float Pdf;    // the mixture density; closureV2Pdf(L) returns the same number
};

// v2 Sample: one-sample mixture over the VNDF specular lobe and the cosine
// diffuse lobe. Always evaluates the FULL closure and reports the COMBINED
// density — the standard unbiased one-sample MIS estimator.
//
// FAILURE CONVENTION (differs from the C++ twin, on purpose — GLSL has no
// out-bool ergonomics): a below-horizon draw comes back with Pdf == 0 and
// Value == vec3(0). The consumer MUST treat Pdf <= 0 as a terminated path
// and never form Value / Pdf there — 0/0 is NaN, and one NaN in an
// accumulation buffer spreads through temporal reuse. The C++ twin
// (BSDF::Sample) expresses the same event as `return false`, so its
// integrator structurally cannot divide; a GLSL consumer must write the
// guard itself.
ClosureV2Sample closureV2SampleBRDF(vec3 N, vec3 V, vec3 albedo, float metallic,
                                    float roughness, float lobeXi, vec2 Xi)
{
    ClosureV2Sample s;
    float pSpecular = closureV2SpecularProbability(albedo, metallic);
    if (lobeXi < pSpecular)
    {
        // The VNDF sampler is defined only for views ABOVE the surface; a
        // backfacing shading normal would feed it garbage while closureV2Pdf
        // reports zero specular density. Terminate via the documented
        // Pdf <= 0 convention (C++ twin returns false here).
        if (dot(N, V) <= 0.0)
        {
            s.L = vec3(0.0, 0.0, 1.0);
            s.Value = vec3(0.0);
            s.Pdf = 0.0;
            return s;
        }
        vec3 H = sampleGGXVNDF(N, V, closureV2Roughness(roughness), Xi);
        s.L = reflect(-V, H);
    }
    else
    {
        s.L = closureV2CosineSampleHemisphere(Xi, N);
    }
    s.Pdf = closureV2Pdf(N, V, s.L, albedo, metallic, roughness);
    s.Value = (s.Pdf > 0.0) ? closureV2Evaluate(N, V, s.L, albedo, metallic, roughness)
                            : vec3(0.0);
    return s;
}

// =============================================================================
// LIGHT DATA STRUCTURE
// =============================================================================

struct LightData {
    vec4 position;         // Position in world space (w = light type)
    vec4 direction;        // Direction for directional/spot lights
    vec4 color;            // Light color and intensity (w = intensity)
    vec4 attenuationParams; // (constant, linear, quadratic, range)
    vec4 spotParams;       // (inner_cutoff, outer_cutoff, falloff, enabled)
};

// =============================================================================
// ATTENUATION FUNCTIONS
// =============================================================================

// Calculate physically-based attenuation for point and spot lights
float calculateAttenuation(vec3 lightPos, vec3 fragPos, vec4 attenuationParams)
{
    float distance = length(lightPos - fragPos);
    float range = attenuationParams.w;

    // Early exit if beyond range
    if (distance > range) return 0.0;

    float constant = attenuationParams.x;
    float linear = attenuationParams.y;
    float quadratic = attenuationParams.z;

    // Standard attenuation formula
    float attenuation = 1.0 / (constant + linear * distance + quadratic * (distance * distance));

    // Smooth cutoff at range boundary
    float falloff = SATURATE(1.0 - Pow4(distance / range));
    return attenuation * falloff * falloff;
}

// =============================================================================
// SPOT LIGHT FUNCTIONS
// =============================================================================

// Calculate spot light intensity with smooth falloff
float calculateSpotIntensity(vec3 lightDir, vec3 spotDir, vec4 spotParams)
{
    float innerCutoff = spotParams.x;
    float outerCutoff = spotParams.y;

    float theta = dot(lightDir, normalize(-spotDir));
    float epsilon = innerCutoff - outerCutoff;
    float intensity = SATURATE((theta - outerCutoff) / epsilon);

    // Smooth falloff function
    return intensity * intensity;
}

// =============================================================================
// SPHERE AREA LIGHT (Karis 2013 representative point)
// =============================================================================

// Compute the representative light direction for a sphere area light's specular
// term. Conceptually: find the point on the emitter sphere that the surface's
// reflection ray would hit, then shade as if the light were that point.
// fragPos     — surface position (world space)
// N           — surface normal (world space)
// V           — view vector (world space, from surface to camera)
// lightPos    — sphere center (world space)
// sphereRadius — physical emitter radius
//
// Reference: Karis, "Real Shading in Unreal Engine 4", SIGGRAPH 2013, eq. 12.
vec3 calculateSphereAreaLightRepresentativePoint(vec3 fragPos, vec3 N, vec3 V,
                                                  vec3 lightPos, float sphereRadius)
{
    vec3 r = reflect(-V, N);
    vec3 L = lightPos - fragPos;
    vec3 centerToRay = dot(L, r) * r - L;
    vec3 closestPoint = L + centerToRay * clamp(sphereRadius / max(length(centerToRay), EPSILON), 0.0, 1.0);
    return normalize(closestPoint);
}

// Energy-conservation rescale for the GGX normalization when the light has
// a physical radius. Without this, larger radii produce brighter highlights.
// (Karis 2013, eq. 14 — derived from the analytic solid angle of a sphere.)
float sphereAreaLightNormalization(float roughness, float distance, float sphereRadius)
{
    float alpha = roughness * roughness;
    float alphaPrime = clamp(alpha + sphereRadius / max(2.0 * distance, EPSILON), 0.0, 1.0);
    // Squared ratio so the BRDF integrates to 1 as radius -> 0 (point light).
    float ratio = alpha / max(alphaPrime, EPSILON);
    return ratio * ratio;
}

// Evaluate a sphere area light at the surface.
// Returns the radiance contribution (radiance * NdotL * BRDF). `s` is
// closureV2PrepareSurface of the same N and V (issue #997).
OloSurfaceLighting calculateSphereAreaLightContributionSplitPrepared(ClosureV2Surface s, vec3 N, vec3 V,
                                                                     vec3 lightPos, float sphereRadius,
                                                                     vec3 lightColor, float lightIntensity,
                                                                     float range, vec3 worldPos)
{
    vec3 toLight = lightPos - worldPos;
    float distance = length(toLight);

    // Early-out: outside range. Range is measured from the centre, matching
    // the way light culling treats the bounding sphere.
    if (distance > range) return oloSurfaceLightingZero();

    // Standard L for diffuse — use the light centre, not the representative
    // point (the diffuse term integrates over the full hemisphere already).
    vec3 Ldiff = toLight / max(distance, EPSILON);
    float NdotL = max(dot(N, Ldiff), 0.0);
    if (NdotL <= EPSILON) return oloSurfaceLightingZero();

    // Smooth distance attenuation matching the Forward+ point-light falloff.
    float distRatio = distance / max(range, EPSILON);
    float distAtten = max(1.0 - distRatio * distRatio, 0.0);
    distAtten = distAtten * distAtten / (distance * distance + 1.0);

    // Representative point for specular. Closer-to-zero radius converges to
    // the centre direction, recovering point-light behaviour.
    vec3 Lspec = calculateSphereAreaLightRepresentativePoint(worldPos, N, V, lightPos, sphereRadius);

    // The GGX peak is 1/(pi alpha^2). Broadening alpha to alpha' for
    // the emitter footprint therefore scales its peak by (alpha/alpha')^2.
    // Keep the material visibility at the representative direction. The
    // broad multi-scatter and coupled diffuse lobes use the centre cosine
    // and have no GGX peak to renormalize.
    float peakRatio = sphereAreaLightNormalization(s.R, distance, sphereRadius);
    float NdotLspec = max(dot(N, Lspec), 0.0);
    ClosureV2Energy energy = closureV2EnergyForLight(s.Energy, NdotL);
    vec3 single = closureV2SingleScatter(N, V, Lspec, s.F0, s.R);
    vec3 diffuse = energy.DiffuseCoupling * (1.0 - s.Metallic) * s.Albedo * INV_PI;
    vec3 radiance = lightColor * lightIntensity * distAtten;
    return OloSurfaceLighting(diffuse * NdotL * radiance,
                              (single * (NdotLspec * peakRatio) + energy.MultiScatter * NdotL) * radiance);
}

OloSurfaceLighting calculateSphereAreaLightContributionSplit(vec3 N, vec3 V, vec3 lightPos, float sphereRadius,
                                                             vec3 lightColor, float lightIntensity, float range,
                                                             vec3 albedo, float metallic, float roughness, vec3 worldPos)
{
    return calculateSphereAreaLightContributionSplitPrepared(closureV2PrepareSurface(N, V, albedo, metallic, roughness),
                                                             N, V, lightPos, sphereRadius, lightColor, lightIntensity,
                                                             range, worldPos);
}

vec3 calculateSphereAreaLightContribution(vec3 N, vec3 V, vec3 lightPos, float sphereRadius,
                                          vec3 lightColor, float lightIntensity, float range,
                                          vec3 albedo, float metallic, float roughness, vec3 worldPos)
{
    return oloSurfaceLightingSum(calculateSphereAreaLightContributionSplit(
        N, V, lightPos, sphereRadius, lightColor, lightIntensity, range, albedo, metallic, roughness, worldPos));
}

// =============================================================================
// MULTI-LIGHT CALCULATION
// =============================================================================

// The light's GEOMETRY, factored out of the BRDF (issue #1234).
//
// Returns the unit direction TO the light and the radiance arriving along it,
// with every type's attenuation and spot cone already folded in -- everything
// calculateLightContributionSplit below needs before it knows anything about
// the surface. Returns false for a light that contributes nothing (unknown
// type, or attenuated to zero), and the caller must treat that as "skip", not
// as "zero radiance from a valid direction".
//
// IT EXISTS BECAUSE TWO LOBES HAVE TO AGREE. A thin two-sided surface's
// TRANSMISSION lobe (include/FoliageSurface.glsl) is evaluated for the same
// light as the reflected lobe but on the OTHER side of the surface, so the
// reflected evaluator's `NdotL <= 0 -> return zero` early-out -- which is
// exactly the case a backlit leaf is in -- cannot be the thing that supplies
// it. Before this existed the only way to get L and the radiance was to copy
// the fifteen lines above, and a copy that drifts by one spot-cone term is a
// leaf that transmits light the reflected lobe says is not there.
//
// SPHERE_AREA_LIGHT is deliberately absent: it has no single L (the split
// evaluator uses a representative point that depends on N and V), so a caller
// that wants a direction for one must say which representative it means.
// Returning false here makes that omission loud rather than approximate.
bool oloLightSample(LightData light, vec3 worldPos, out vec3 L, out vec3 radiance)
{
    L = vec3(0.0, 1.0, 0.0);
    radiance = vec3(0.0);

    int lightType = int(light.position.w);
    float attenuation = 1.0;

    if (lightType == DIRECTIONAL_LIGHT)
    {
        L = normalize(-light.direction.xyz);
        // No attenuation for directional lights
    }
    else if (lightType == POINT_LIGHT)
    {
        L = normalize(light.position.xyz - worldPos);
        attenuation = calculateAttenuation(light.position.xyz, worldPos, light.attenuationParams);
    }
    else if (lightType == SPOT_LIGHT)
    {
        L = normalize(light.position.xyz - worldPos);
        attenuation = calculateAttenuation(light.position.xyz, worldPos, light.attenuationParams);
        float spotIntensity = calculateSpotIntensity(L, light.direction.xyz, light.spotParams);
        attenuation *= spotIntensity;
    }
    else
    {
        return false; // Unknown type, or a sphere area light -- see above.
    }

    if (attenuation <= EPSILON)
        return false;

    radiance = light.color.rgb * light.color.w * attenuation;
    return true;
}

// Split direct lighting into the diffuse and specular outputs consumed by the
// frame graph. `s` is closureV2PrepareSurface of the same N and V, built once
// before the caller's light loop (issue #997).
OloSurfaceLighting calculateLightContributionSplitPrepared(LightData light, ClosureV2Surface s, vec3 N, vec3 V,
                                                           vec3 worldPos)
{
    int lightType = int(light.position.w);
    vec3 lightColor = light.color.rgb;
    float lightIntensity = light.color.w;

    // Sphere area lights take a dedicated evaluator — the representative-point
    // trick splits the BRDF differently, so we cannot route it through the
    // common L + evaluatePBRClosure path below.
    if (lightType == SPHERE_AREA_LIGHT)
    {
        float sphereRadius = light.spotParams.z;       // Packed by Scene::ProcessScene3DSharedLogic
        float range        = light.attenuationParams.w;
        return calculateSphereAreaLightContributionSplitPrepared(s, N, V, light.position.xyz, sphereRadius,
                                                                lightColor, lightIntensity, range, worldPos);
    }

    vec3 L;
    vec3 radiance;
    if (!oloLightSample(light, worldPos, L, radiance))
        return oloSurfaceLightingZero();

    float NdotL = max(dot(N, L), 0.0);
    if (NdotL <= EPSILON) return oloSurfaceLightingZero();
    OloSurfaceLighting brdf = closureV2EvaluateSplitPrepared(s, N, V, L);

    return oloSurfaceLightingScale(brdf, radiance * NdotL);
}

OloSurfaceLighting calculateLightContributionSplit(LightData light, vec3 N, vec3 V, vec3 albedo,
                                                   float metallic, float roughness, vec3 worldPos)
{
    return calculateLightContributionSplitPrepared(light, closureV2PrepareSurface(N, V, albedo, metallic, roughness),
                                                   N, V, worldPos);
}

// Combined direct lighting for surfaces that use a single colour output.
vec3 calculateLightContribution(LightData light, vec3 N, vec3 V, vec3 albedo,
                                float metallic, float roughness, vec3 worldPos)
{
    return oloSurfaceLightingSum(
        calculateLightContributionSplit(light, N, V, albedo, metallic, roughness, worldPos));
}

// =============================================================================
// SHADOW FUNCTIONS
// =============================================================================

// What a comparison sampler answers for `at` (uv, layer, reference), from an array WITHOUT
// one: four depths, each compared (lit where reference <= depth), then blended by the
// place between them. Outside the array the border reads as far, so lit, as there.
float oloShadowCompareRaw(sampler2DArray depths, vec4 at)
{
    vec4 lit = step(vec4(at.w), textureGather(depths, at.xyz, 0)); // (0,1) (1,1) (1,0) (0,0)
    // Half of the 1/256 the hardware rounds a place to: without it a place right at a texel's
    // middle takes its four depths from one side of it and its weights from the other.
    vec2 between = fract(at.xy * vec2(textureSize(depths, 0).xy) - 0.5 + 1.0 / 512.0);
    return mix(mix(lit.w, lit.z, between.x), mix(lit.x, lit.y, between.x), between.y);
}

// OpenGL links 32 textures into a stage. A program that needs more defines
// OLO_SHADOW_COMPARE_FROM_RAW before this include and passes the raw arrays of the PCSS
// blocker search in both places: they hold the same depths, and two units are free.
#ifdef OLO_SHADOW_COMPARE_FROM_RAW
#define OLO_SHADOW_ARRAY sampler2DArray
#define oloShadowCompare(depths, at) oloShadowCompareRaw(depths, at)
#else
#define OLO_SHADOW_ARRAY sampler2DArrayShadow
#define oloShadowCompare(depths, at) texture(depths, at)
#endif

// PCF (Percentage Closer Filtering) for soft shadow edges
float sampleShadowPCF(OLO_SHADOW_ARRAY shadowMap, vec3 projCoords, float layer, float bias, int resolution)
{
    float shadow = 0.0;
    float texelSize = 1.0 / float(resolution);

    // 3x3 PCF kernel
    for (int x = -1; x <= 1; ++x)
    {
        for (int y = -1; y <= 1; ++y)
        {
            vec2 offset = vec2(float(x), float(y)) * texelSize;
            // sampler2DArrayShadow: texture(sampler, vec4(uv.x, uv.y, layer, compareRef))
            shadow += oloShadowCompare(shadowMap, vec4(projCoords.xy + offset, layer, projCoords.z - bias));
        }
    }
    return shadow / 9.0;
}

// =============================================================================
// PCSS — Percentage-Closer Soft Shadows (contact-hardening variable penumbra)
// =============================================================================
// Sharp where an occluder meets the receiver, softening with separation. Two
// stages: (1) a blocker search over the RAW depth array (a comparison-OFF view
// bound alongside the hardware-comparison array — the comparison sampler can't
// return raw occluder depth) to find the average occluder depth, then (2) a
// variable-radius PCF whose radius is the estimated penumbra. Gated by
// u_SoftShadowMode (passed in as softMode) so the legacy fixed PCF stays the
// default fallback.

// Shared 16-tap Poisson disk (unit disk) for both the blocker search and PCF.
const vec2 POISSON_DISK_16[16] = vec2[](
    vec2(-0.94201624, -0.39906216), vec2( 0.94558609, -0.76890725),
    vec2(-0.09418410, -0.92938870), vec2( 0.34495938,  0.29387760),
    vec2(-0.91588581,  0.45771432), vec2(-0.81544232, -0.87912464),
    vec2(-0.38277543,  0.27676845), vec2( 0.97484398,  0.75648379),
    vec2( 0.44323325, -0.97511554), vec2( 0.53742981, -0.47373420),
    vec2(-0.26496911, -0.41893023), vec2( 0.79197514,  0.19090188),
    vec2(-0.24188840,  0.99706507), vec2(-0.81409955,  0.91437590),
    vec2( 0.19984126,  0.78641367), vec2( 0.14383161, -0.14100790)
);

// Per-fragment rotation angle to decorrelate the Poisson pattern (cheap hash of
// world position — turns sampling banding into noise the eye tolerates better).
float pcssRotationAngle(vec3 worldPos)
{
    float h = fract(sin(dot(worldPos.xy + worldPos.yz, vec2(12.9898, 78.233))) * 43758.5453);
    return h * 6.2831853; // 0..2pi
}

// Blocker search on the raw (comparison-OFF) array. Returns the average blocker
// depth in shadow-map NDC depth space, or -1.0 if no blocker is found.
// searchRadiusUV / depths are in shadow-map UV / NDC units.
float pcssBlockerSearch(sampler2DArray rawMap, vec2 uv, float layer, float zReceiver,
                        float searchRadiusUV, mat2 rot, out int numBlockers)
{
    float blockerSum = 0.0;
    numBlockers = 0;
    for (int i = 0; i < 16; ++i)
    {
        vec2 offs = (rot * POISSON_DISK_16[i]) * searchRadiusUV;
        float d = texture(rawMap, vec3(uv + offs, layer)).r;
        if (d < zReceiver) // closer to the light than the receiver -> occluder
        {
            blockerSum += d;
            numBlockers += 1;
        }
    }
    return (numBlockers == 0) ? -1.0 : (blockerSum / float(numBlockers));
}

// Variable-radius PCF using the hardware comparison sampler (free 2x2 bilinear
// PCF per tap). filterRadiusUV in shadow-map UV units.
float pcssVariablePCF(OLO_SHADOW_ARRAY shadowMap, vec2 uv, float layer, float zReceiver,
                      float bias, float filterRadiusUV, mat2 rot)
{
    float sum = 0.0;
    for (int i = 0; i < 16; ++i)
    {
        vec2 offs = (rot * POISSON_DISK_16[i]) * filterRadiusUV;
        sum += oloShadowCompare(shadowMap, vec4(uv + offs, layer, zReceiver - bias));
    }
    return sum / 16.0;
}

// Full PCSS visibility for one shadow-map layer. `softness` is the light's
// apparent size knob (ShadowParams.z); larger -> softer. Returns [0,1] (1 lit).
float pcssShadowFactor(OLO_SHADOW_ARRAY shadowMap, sampler2DArray rawMap,
                       vec2 uv, float layer, float zReceiver, float bias,
                       float softness, int resolution, mat2 rot)
{
    float texelSizeUV = 1.0 / float(resolution);

    // Light apparent size in texels. Softness == 1 -> ~4-texel light.
    float lightSizeTexels = max(softness, 0.05) * 4.0;
    float searchRadiusUV = max(lightSizeTexels, 2.0) * texelSizeUV;

    int numBlockers;
    float avgBlocker = pcssBlockerSearch(rawMap, uv, layer, zReceiver, searchRadiusUV, rot, numBlockers);
    if (numBlockers == 0)
        return 1.0; // no occluder -> fully lit
    if (numBlockers == 16)
        return 0.0; // every search tap occluded -> deep umbra, skip the filter

    // Penumbra from occluder/receiver depth gap (contact-hardening). The gain
    // absorbs the cascade depth scale; tuned for a natural soft edge. Clamp to
    // [1 texel, lightSizeTexels*4] to bound cost and avoid over-blurring —
    // wide scattered Poisson taps thrash the texture cache, and this radius
    // cap (down from *8) measured as one of the biggest PCSS costs on Sponza.
    const float PCSS_PENUMBRA_GAIN = 220.0;
    float depthGap = max(zReceiver - avgBlocker, 0.0);
    float filterRadiusTexels = clamp(depthGap * lightSizeTexels * PCSS_PENUMBRA_GAIN,
                                     1.0, lightSizeTexels * 4.0);

    // Contact-hardened fragments (radius clamped to the 1-texel floor) collapse
    // to a single hardware-PCF tap — its 2x2 bilinear footprint already covers
    // a 1-texel radius, so the 16-tap Poisson disk adds cost but no quality.
    if (filterRadiusTexels <= 1.0)
        return oloShadowCompare(shadowMap, vec4(uv, layer, zReceiver - bias));

    float filterRadiusUV = filterRadiusTexels * texelSizeUV;

    return pcssVariablePCF(shadowMap, uv, layer, zReceiver, bias, filterRadiusUV, rot);
}

// Dispatch one layer's shadow test to PCSS (softMode==1) or the legacy 3x3 PCF.
float sampleShadowLayer(OLO_SHADOW_ARRAY shadowMap, sampler2DArray rawMap,
                        vec3 projCoords, float layer, float bias, int resolution,
                        int softMode, float softness, mat2 rot)
{
    if (softMode == 1)
        return pcssShadowFactor(shadowMap, rawMap, projCoords.xy, layer, projCoords.z, bias, softness, resolution, rot);
    return sampleShadowPCF(shadowMap, projCoords, layer, bias, resolution);
}

// Where a cascade is asked about a receiver: the point moved off its surface along
// the normal, by a fixed distance in metres and by a number of the cascade's OWN
// texels (#2215).
//
// Why texels. A flat surface at angle t to the light changes its depth by
// texel * tan(t) from one texel to the next, and a filter of r texels sees r times
// that. Moving the receiver by r * sin(t) texels along the normal clears exactly
// that much, at every angle, and shifts the shadow by no more than r texels. A
// constant depth bias has to be sized for the flattest sun instead: a snow field in
// a 15 degree sun needs about 8 texels of it, which in a 6 cm texel lets half a
// metre of light through behind everything that stands close to a wall. The virtual
// shadow map and the local lights' atlas have their own offset of 1.5 texels.
vec3 oloCascadeReceiver(vec3 worldPos, vec3 unitNormal, mat4 lightSpaceMatrix, float metres,
                        float normalBiasTexels, int shadowMapResolution)
{
    vec3 row0 = vec3(lightSpaceMatrix[0][0], lightSpaceMatrix[1][0], lightSpaceMatrix[2][0]);
    vec3 row2 = vec3(lightSpaceMatrix[0][2], lightSpaceMatrix[1][2], lightSpaceMatrix[2][2]);
    float texelMetres = 2.0 / (float(shadowMapResolution) * max(length(row0), 1e-8));
    float cosine = dot(unitNormal, row2) / max(length(row2), 1e-12);
    float sine = sqrt(max(1.0 - cosine * cosine, 0.0));
    return worldPos + unitNormal * (metres + normalBiasTexels * texelMetres * sine);
}

// Calculate CSM shadow factor for directional lights
// shadowMap: sampler2DArrayShadow bound at TEX_SHADOW (binding 8)
// worldPos: fragment world position
// surfaceNormal: fragment shading normal for world-space receiver offset
// viewDepth: fragment view-space depth (needed for cascade selection)
// lightSpaceMatrices[4]: per-cascade light VP matrices
// cascadePlaneDistances: view-space far distances for each cascade
// shadowParams: x=csmDepthBiasTexels, y=normalBias (world metres),
//               z=softness, w=maxShadowDistance
// normalBiasTexels: normal offset in texels of the cascade sampled (oloCascadeReceiver)
// shadowMapResolution: shadow map size in pixels
float calculateCascadedShadowFactorCSMLayer(
    OLO_SHADOW_ARRAY shadowMap,
    sampler2DArray rawShadowMap,
    vec3 worldPos,
    vec3 surfaceNormal,
    float viewDepth,
    mat4 lightSpaceMatrices[4],
    vec4 cascadePlaneDistances,
    vec4 shadowParams,
    float normalBiasTexels,
    int shadowMapResolution,
    int softMode, int layerBase)
{
    float maxShadowDistance = shadowParams.w;

    // PCSS sampling state (ignored by the legacy PCF path). softness == light
    // apparent size (ShadowParams.z); rot decorrelates the Poisson kernel.
    float softness = shadowParams.z;
    float rotAngle = pcssRotationAngle(worldPos);
    mat2 shadowRot = mat2(cos(rotAngle), -sin(rotAngle), sin(rotAngle), cos(rotAngle));
    if (-viewDepth > maxShadowDistance)
    {
        return 1.0; // Beyond shadow distance
    }

    // Select cascade based on view-space depth
    int cascadeIndex = 3; // Default to last cascade
    float cascadeDists[4] = float[4](
        cascadePlaneDistances.x,
        cascadePlaneDistances.y,
        cascadePlaneDistances.z,
        cascadePlaneDistances.w
    );

    for (int i = 0; i < 4; ++i)
    {
        if (-viewDepth < cascadeDists[i])
        {
            cascadeIndex = i;
            break;
        }
    }

    // Offset the receiver along its shading normal before projection. The
    // light component's normal-bias setting is in world metres (as VSM's
    // normal offset is), so applying it to compare depth would be both the
    // wrong space and wildly over-biased. This prevents a thin receiver from
    // comparing against its own rasterized depth at grazing angles.
    vec3 unitNormal = normalize(surfaceNormal);

    // Transform to light space
    mat4 M = lightSpaceMatrices[cascadeIndex];
    vec4 lightSpacePos = M * vec4(oloCascadeReceiver(worldPos, unitNormal, M, shadowParams.y, normalBiasTexels,
                                                     shadowMapResolution),
                                  1.0);
    vec3 projCoords = lightSpacePos.xyz / lightSpacePos.w;
    projCoords = projCoords * 0.5 + 0.5; // NDC [-1,1] -> [0,1]

    // Out of shadow map bounds
    if (projCoords.x < 0.0 || projCoords.x > 1.0 ||
        projCoords.y < 0.0 || projCoords.y > 1.0 ||
        projCoords.z > 1.0)
    {
        return 1.0;
    }

    // Constant depth bias, authored in TEXELS of the sampling cascade and
    // converted here to that cascade's normalized [0,1] depth (issue #1119).
    //
    // Both factors come out of the light-space matrix, so nothing extra is
    // uploaded and the conversion cannot drift from the cascade it describes.
    // The matrix is an orthographic projection composed with a lookAt, whose
    // rotation is orthonormal, so
    //   length(row 0) = 1 / half-extent  -> one texel spans
    //                   2 / (resolution * length(row 0)) world metres
    //   length(row 2) = 2 / (far - near) -> one world metre along the light
    //                   spans length(row 2) * 0.5 of the [0,1] depth
    // and the two collapse to the single ratio below. Texel snapping and the
    // camera-relative translate only touch the translation column, so neither
    // affects these lengths.
    //
    // This is why the previous formulation was wrong rather than merely
    // mistuned: it took shadowParams.x as normalized depth directly, and the
    // cascade's orthographic range is 400 m of fixed z-padding plus the
    // cascade's own extent. A bias of 0.005 was therefore 2 m of world depth
    // in cascade 0 and 13 m in cascade 3, which lifts a ground shadow clear of
    // its caster. The per-cascade scaling the old `* (cascadeIndex + 1)`
    // approximated is now exact: a farther cascade has larger texels, and the
    // texel size is what the bias is measured in.
    float lenRow0 = max(length(vec3(M[0][0], M[1][0], M[2][0])), 1e-8);
    float lenRow2 = length(vec3(M[0][2], M[1][2], M[2][2]));
    float cascadeBias = shadowParams.x * lenRow2 / (float(shadowMapResolution) * lenRow0);

    // PCSS only for the two nearest cascades: distant fragments cover too few
    // shadow-map texels for contact hardening to read, while the blocker
    // search + wide Poisson PCF stay just as expensive. Cascades 2-3 fall back
    // to the legacy 3x3 hardware PCF (the cascade cross-fade below blends the
    // transition).
    int layerSoftMode = (cascadeIndex < 2) ? softMode : 0;

    float shadow = sampleShadowLayer(shadowMap, rawShadowMap, projCoords, float(cascadeIndex + layerBase),
                                     cascadeBias, shadowMapResolution, layerSoftMode, softness, shadowRot);

    // Cascade blending: smooth cross-fade in the last 10% of each cascade
    if (cascadeIndex < 3)
    {
        float cascadeFar = cascadeDists[cascadeIndex];
        float blendZone = cascadeFar * 0.1;
        float blendFactor = smoothstep(cascadeFar - blendZone, cascadeFar, -viewDepth);

        if (blendFactor > 0.0)
        {
            // Sample next cascade
            mat4 nextM = lightSpaceMatrices[cascadeIndex + 1];
            vec4 nextLightSpacePos = nextM * vec4(oloCascadeReceiver(worldPos, unitNormal, nextM, shadowParams.y,
                                                                     normalBiasTexels, shadowMapResolution),
                                                  1.0);
            vec3 nextProjCoords = nextLightSpacePos.xyz / nextLightSpacePos.w;
            nextProjCoords = nextProjCoords * 0.5 + 0.5;
            float nextLenRow0 = max(length(vec3(nextM[0][0], nextM[1][0], nextM[2][0])), 1e-8);
            float nextLenRow2 = length(vec3(nextM[0][2], nextM[1][2], nextM[2][2]));
            float nextBias = shadowParams.x * nextLenRow2 / (float(shadowMapResolution) * nextLenRow0);
            int nextSoftMode = (cascadeIndex + 1 < 2) ? softMode : 0;
            float nextShadow = sampleShadowLayer(shadowMap, rawShadowMap, nextProjCoords, float(cascadeIndex + 1 + layerBase),
                                                 nextBias, shadowMapResolution, nextSoftMode, softness, shadowRot);
            shadow = mix(shadow, nextShadow, blendFactor);
        }
    }

    // Distance fade: smoothly transition to no shadow at max shadow distance.
    // The fade band is (1 - fadeStartFraction) of MaxShadowDistance — at 0.7
    // that's the last 30% of the range, wide enough that a player walking
    // toward the edge of CSM coverage sees a gradual falloff rather than a
    // hard "pop" appearing within a few meters. Tightening this fraction
    // (e.g. 0.95) compresses the fade into a narrow band and reads as a
    // sudden binary transition; loosening it (e.g. 0.5) starts the fade
    // earlier and shadows visibly thin out at mid-range.
    // TODO(olbu): future enhancements to lift the cascade-reach vs. fade-distance coupling:
    //   - Expose fadeStartFraction as a per-scene/per-light parameter instead
    //     of a shader literal.
    //   - Add a separate ShadowFadeDistance distinct from MaxShadowDistance so
    //     cascade splits don't stretch when you only want a longer fade tail.
    //   - Unreal-style Far Shadow Cascades: a second pool of low-res cascades
    //     for long-range geometry tagged with bCastFarShadow, so we get
    //     "shadows visible to the horizon" without losing near-camera resolution.
    //   - Distance Field Shadows beyond CSM range as a cheap soft-shadow fallback.
    float fadeStart = maxShadowDistance * 0.7;
    float distanceFade = 1.0 - smoothstep(fadeStart, maxShadowDistance, -viewDepth);
    shadow = mix(1.0, shadow, distanceFade);

    return shadow;
}

float calculateCascadedShadowFactorCSM(
    OLO_SHADOW_ARRAY shadowMap,
    sampler2DArray rawShadowMap,
    vec3 worldPos,
    vec3 surfaceNormal,
    float viewDepth,
    mat4 lightSpaceMatrices[4],
    vec4 cascadePlaneDistances,
    vec4 shadowParams,
    float normalBiasTexels,
    int shadowMapResolution,
    int softMode)
{
    return calculateCascadedShadowFactorCSMLayer(shadowMap, rawShadowMap, worldPos, surfaceNormal, viewDepth, lightSpaceMatrices, cascadePlaneDistances, shadowParams, normalBiasTexels, shadowMapResolution, softMode, 0);
}

// =============================================================================
// SHADOW ATLAS SAMPLING (issue #435)
// =============================================================================
// Every shadowed local light lives in ONE budgeted atlas texture (a 1-layer
// depth array): a spot light owns one square tile, a point / sphere-area light
// owns six (its cube faces, rendered projectively — no more linear-distance
// cubemaps). Each atlas ENTRY carries a light VP matrix plus the UV
// scale/offset of its tile; these helpers take them as parameters so callers
// index the ShadowData UBO arrays (u_AtlasEntryMatrices /
// u_AtlasEntryScaleOffset) themselves. All filter taps are clamped inside the
// tile (half-texel inset) so neighbouring tiles can never bleed.

// Dominant-axis cube face selector — face order matches
// ShadowMap::BuildPointLightFaceMatrices: +X,-X,+Y,-Y,+Z,-Z.
int atlasCubeFace(vec3 dir)
{
    vec3 a = abs(dir);
    if (a.x >= a.y && a.x >= a.z)
        return dir.x > 0.0 ? 0 : 1;
    if (a.y >= a.z)
        return dir.y > 0.0 ? 2 : 3;
    return dir.z > 0.0 ? 4 : 5;
}

// 3x3 PCF over an atlas tile. projCoords are the entry's light-space [0,1]
// coords; scaleOffset (xy = scale, zw = offset) maps them into the atlas.
// THE ...Layer VARIANTS (#1533) sample the map from a given array layer: a groom
// reads the opaque copy ShadowRenderPass keeps in the upper layers of the same
// cascade and atlas arrays (ShadowMap::OPAQUE_CSM_LAYER_BASE /
// OPAQUE_ATLAS_LAYER) and the full map from the lower ones. The plain names are
// these at layer 0, so every other receiver is unchanged.
float sampleShadowAtlasPCFLayer(OLO_SHADOW_ARRAY atlas, vec3 projCoords, vec4 scaleOffset,
                           float bias, int atlasResolution, float layer)
{
    float texel = 1.0 / float(atlasResolution);
    vec2 tileMin = scaleOffset.zw + vec2(texel * 0.5);
    vec2 tileMax = scaleOffset.zw + scaleOffset.xy - vec2(texel * 0.5);
    vec2 baseUV = projCoords.xy * scaleOffset.xy + scaleOffset.zw;

    float shadow = 0.0;
    for (int x = -1; x <= 1; ++x)
    {
        for (int y = -1; y <= 1; ++y)
        {
            vec2 uv = clamp(baseUV + vec2(float(x), float(y)) * texel, tileMin, tileMax);
            shadow += oloShadowCompare(atlas, vec4(uv, layer, projCoords.z - bias));
        }
    }
    return shadow / 9.0;
}

float sampleShadowAtlasPCF(OLO_SHADOW_ARRAY atlas, vec3 projCoords, vec4 scaleOffset,
                           float bias, int atlasResolution)
{
    return sampleShadowAtlasPCFLayer(atlas, projCoords, scaleOffset, bias, atlasResolution, 0.0);
}

// PCSS over an atlas tile (spot entries): the same two-stage blocker-search +
// variable-radius Poisson PCF as the CSM path, with every tap clamped to the
// entry's tile.
float pcssShadowAtlasFactorLayer(OLO_SHADOW_ARRAY atlas, sampler2DArray rawAtlas,
                            vec3 projCoords, vec4 scaleOffset, float bias,
                            float softness, int atlasResolution, mat2 rot, float layer)
{
    float texel = 1.0 / float(atlasResolution);
    vec2 tileMin = scaleOffset.zw + vec2(texel * 0.5);
    vec2 tileMax = scaleOffset.zw + scaleOffset.xy - vec2(texel * 0.5);
    vec2 baseUV = projCoords.xy * scaleOffset.xy + scaleOffset.zw;
    float zReceiver = projCoords.z;

    float lightSizeTexels = max(softness, 0.05) * 4.0;
    float searchRadiusUV = max(lightSizeTexels, 2.0) * texel;

    float blockerSum = 0.0;
    int numBlockers = 0;
    for (int i = 0; i < 16; ++i)
    {
        vec2 uv = clamp(baseUV + (rot * POISSON_DISK_16[i]) * searchRadiusUV, tileMin, tileMax);
        float d = texture(rawAtlas, vec3(uv, layer)).r;
        if (d < zReceiver)
        {
            blockerSum += d;
            numBlockers += 1;
        }
    }
    if (numBlockers == 0)
        return 1.0;
    if (numBlockers == 16)
        return 0.0;
    float avgBlocker = blockerSum / float(numBlockers);

    const float PCSS_PENUMBRA_GAIN = 220.0;
    float depthGap = max(zReceiver - avgBlocker, 0.0);
    float filterRadiusTexels = clamp(depthGap * lightSizeTexels * PCSS_PENUMBRA_GAIN,
                                     1.0, lightSizeTexels * 4.0);
    if (filterRadiusTexels <= 1.0)
        return oloShadowCompare(atlas, vec4(clamp(baseUV, tileMin, tileMax), layer, zReceiver - bias));

    float filterRadiusUV = filterRadiusTexels * texel;
    float sum = 0.0;
    for (int i = 0; i < 16; ++i)
    {
        vec2 uv = clamp(baseUV + (rot * POISSON_DISK_16[i]) * filterRadiusUV, tileMin, tileMax);
        sum += oloShadowCompare(atlas, vec4(uv, layer, zReceiver - bias));
    }
    return sum / 16.0;
}

float pcssShadowAtlasFactor(OLO_SHADOW_ARRAY atlas, sampler2DArray rawAtlas,
                            vec3 projCoords, vec4 scaleOffset, float bias,
                            float softness, int atlasResolution, mat2 rot)
{
    return pcssShadowAtlasFactorLayer(atlas, rawAtlas, projCoords, scaleOffset, bias, softness, atlasResolution, rot, 0.0);
}

// The receiver's offset along its normal, in texels of the entry at the
// receiver (#1533). See calculateAtlasEntryShadow.
const float ATLAS_NORMAL_OFFSET_TEXELS = 1.5;

// Visibility for one atlas entry: project worldPos by the entry matrix,
// remap into its tile, and filter. Returns 1.0 (lit) outside the entry's
// frustum. Spot entries pass softMode = u_SoftShadowMode (PCSS-capable);
// point cube-face entries pass softMode = 0 (PCF only, matching the old
// cubemap path which never had PCSS).
//
// THE BIAS IS IN TEXELS of the entry's tile (u_AtlasDepthBiasTexels, #1533), the
// perspective twin of the cascades' #1119 conversion; ShadowAtlasBias.h is the
// C++ twin. The constant [0,1] depth it replaces was 0.05 d^2 metres of world
// depth with the 0.1 m near plane -- 1.8 m six metres from a spot, so a crate on
// the floor there cast nothing. A texel grows with distance (2 d / (P00 * tile)
// metres) while the depth compresses (d(z01)/dd = |P32| / (2 d^2)), so the
// depth `bias` texels span is bias * |P32| / (P00 * tile * d). P00, P22 and P32
// come out of the entry matrix: row 3 is the view axis, row 2 is P22 times it
// plus P32 in w, and |row 0| is P00 -- unchanged by the camera-relative shift
// and by Vulkan's row-1 flip.
//
// `normal` moves the receiver ATLAS_NORMAL_OFFSET_TEXELS texels along itself,
// measured at the receiver: a depth bias alone cannot cover a grazing receiver,
// whose own plane a 3x3 kernel sees tan(theta) texels nearer per texel. Pass
// vec3(0.0) where there is no surface (a volume tap) or the caller offsets its
// own receiver.
float calculateAtlasEntryShadowLayer(vec3 worldPos, vec3 normal, mat4 entryMatrix, vec4 scaleOffset,
                                OLO_SHADOW_ARRAY atlas, sampler2DArray rawAtlas,
                                float biasTexels, int atlasResolution, int softMode, float softness, float layer)
{
    vec4 receiverClip = entryMatrix * vec4(worldPos, 1.0);
    if (receiverClip.w <= 0.0)
        return 1.0; // behind the light's perspective projection

    vec4 row2 = vec4(entryMatrix[0][2], entryMatrix[1][2], entryMatrix[2][2], entryMatrix[3][2]);
    vec4 row3 = vec4(entryMatrix[0][3], entryMatrix[1][3], entryMatrix[2][3], entryMatrix[3][3]);
    float p22 = -dot(row2.xyz, row3.xyz) / max(dot(row3.xyz, row3.xyz), 1e-12);
    float p32 = row2.w + p22 * row3.w;
    float p00 = max(length(vec3(entryMatrix[0][0], entryMatrix[1][0], entryMatrix[2][0])), 1e-8);
    float tileTexels = max(scaleOffset.x * float(atlasResolution), 1.0);
    float texelWorld = 2.0 * receiverClip.w / (p00 * tileTexels);

    vec3 receiver = worldPos + normal * (texelWorld * ATLAS_NORMAL_OFFSET_TEXELS);
    vec4 lightSpacePos = entryMatrix * vec4(receiver, 1.0);
    if (lightSpacePos.w <= 0.0)
        return 1.0;
    vec3 projCoords = lightSpacePos.xyz / lightSpacePos.w;
    projCoords = projCoords * 0.5 + 0.5;
    float bias = biasTexels * abs(p32) / (p00 * tileTexels * lightSpacePos.w);

    if (projCoords.x < 0.0 || projCoords.x > 1.0 ||
        projCoords.y < 0.0 || projCoords.y > 1.0 ||
        projCoords.z > 1.0 || projCoords.z < 0.0)
    {
        return 1.0;
    }

    if (softMode == 1)
    {
        float rotAngle = pcssRotationAngle(worldPos);
        mat2 rot = mat2(cos(rotAngle), -sin(rotAngle), sin(rotAngle), cos(rotAngle));
        return pcssShadowAtlasFactorLayer(atlas, rawAtlas, projCoords, scaleOffset, bias, softness, atlasResolution, rot, layer);
    }
    return sampleShadowAtlasPCFLayer(atlas, projCoords, scaleOffset, bias, atlasResolution, layer);
}

float calculateAtlasEntryShadow(vec3 worldPos, vec3 normal, mat4 entryMatrix, vec4 scaleOffset,
                                OLO_SHADOW_ARRAY atlas, sampler2DArray rawAtlas,
                                float biasTexels, int atlasResolution, int softMode, float softness)
{
    return calculateAtlasEntryShadowLayer(worldPos, normal, entryMatrix, scaleOffset, atlas, rawAtlas, biasTexels, atlasResolution, softMode, softness, 0.0);
}

// =============================================================================
// IBL LIGHTING FUNCTIONS
// =============================================================================

// calculateIBL with the specular prefilter fetch hoisted out: the caller
// resolves `prefilteredColor` itself (global prefilter map, or the
// distance-impostor probe blend from include/ReflectionProbes.glsl — issue
// #705) and this applies the identical BRDF split. Keep the body in lockstep
// with calculateIBL above.
OloSurfaceLighting calculateIBLPrefilteredSplit(vec3 N, vec3 V, vec3 albedo, float metallic, float roughness,
                                                samplerCube irradianceMap, sampler2D brdfLUT, vec3 prefilteredColor)
{
    vec3 F0 = vec3(DEFAULT_DIELECTRIC_F0);
    F0 = mix(F0, albedo, metallic);

    vec3 F = fresnelSchlickRoughness(max(dot(N, V), 0.0), F0, roughness);

    vec3 kS = F;
    vec3 kD = 1.0 - kS;
    kD *= 1.0 - metallic;

    // Diffuse IBL
    vec3 irradiance = texture(irradianceMap, N).rgb;
    vec3 diffuse = irradiance * albedo;

    // Specular from the caller-resolved prefiltered radiance
    vec2 envBRDF = oloEnvBRDF(brdfLUT, max(dot(N, V), 0.0), roughness);
    vec3 specular = prefilteredColor * (F * envBRDF.x + envBRDF.y);

    return OloSurfaceLighting(kD * diffuse, specular);
}

vec3 calculateIBLPrefiltered(vec3 N, vec3 V, vec3 albedo, float metallic, float roughness,
                             samplerCube irradianceMap, sampler2D brdfLUT, vec3 prefilteredColor)
{
    return oloSurfaceLightingSum(calculateIBLPrefilteredSplit(N, V, albedo, metallic, roughness,
                                                              irradianceMap, brdfLUT, prefilteredColor));
}

// Simple ambient lighting fallback when IBL is not available
// NOTE: Does NOT include AO — caller applies AO uniformly via `ambient * ao`
// to match the IBL / light-probe paths which also omit AO from their returns.
vec3 calculateSimpleAmbient(vec3 albedo, float metallic, float ao)
{
    vec3 ambient = vec3(0.03) * albedo;
    return ambient;
}

// The flat fill is entirely DIFFUSE -- it is a constant times albedo, with no
// reflection lobe in it at all. Naming that explicitly is the point of the
// split: a pass that blurs the diffuse half must blur this rung too.
OloSurfaceLighting calculateSimpleAmbientSplit(vec3 albedo, float metallic, float ao)
{
    return OloSurfaceLighting(calculateSimpleAmbient(albedo, metallic, ao), vec3(0.0));
}

// =============================================================================

// THE ONE IRRADIANCE CONVERSION OF THE AMBIENT LADDER (issue #1336).
//
// Every ambient helper here computes `kD * X * albedo` with no 1/pi, so X is
// NORMALIZED irradiance E/pi -- the quantity the IBL irradiance cube stores
// (IrradianceConvolutionAdvanced.glsl, IBLPrecompute's SH path) and the radiance of the
// uniform sky that would produce E. The lightmap, the DDGI atlas and the
// probe-volume sampler all return full irradiance E instead, so each of them
// enters the ladder through this function and nowhere else. Feeding one in raw
// shades the pixel pi times brighter than the reference path tracer's
// `albedo / pi * E`, which is what the lightmap and DDGI rungs did before.
// See docs/agent-rules/lighting-signal-contract.md.
vec3 oloNormalizedIrradiance(vec3 irradianceE)
{
    return irradianceE * INV_PI;
}

// Calculate ambient lighting from light probe irradiance.
// `probeIrradiance` is NORMALIZED irradiance E/pi -- see oloNormalizedIrradiance.
// Mirrors calculateIBL energy conservation: kD *= (1.0 - metallic)
vec3 calculateLightProbeAmbient(vec3 probeIrradiance, vec3 albedo, float metallic, float roughness,
                                vec3 N, vec3 V)
{
    vec3 F0 = vec3(DEFAULT_DIELECTRIC_F0);
    F0 = mix(F0, albedo, metallic);

    vec3 F = fresnelSchlickRoughness(max(dot(N, V), 0.0), F0, roughness);

    vec3 kS = F;
    vec3 kD = 1.0 - kS;
    kD *= 1.0 - metallic;

    return kD * probeIrradiance * albedo;
}

// Probe irradiance is a DIFFUSE source with no specular half (the specular
// ambient comes from the prefilter map, on a different rung of the ladder).
OloSurfaceLighting calculateLightProbeAmbientSplit(vec3 probeIrradiance, vec3 albedo, float metallic,
                                                   float roughness, vec3 N, vec3 V)
{
    return OloSurfaceLighting(calculateLightProbeAmbient(probeIrradiance, albedo, metallic, roughness, N, V),
                              vec3(0.0));
}

// Combine light probe diffuse with IBL specular
// Probes provide diffuse irradiance -- NORMALIZED, E/pi, see
// oloNormalizedIrradiance; IBL prefilter map provides specular reflections
vec3 calculateCombinedAmbient(vec3 probeIrradiance, vec3 N, vec3 V, vec3 albedo,
                              float metallic, float roughness,
                              samplerCube prefilterMap, sampler2D brdfLUT)
{
    vec3 F0 = vec3(DEFAULT_DIELECTRIC_F0);
    F0 = mix(F0, albedo, metallic);

    vec3 F = fresnelSchlickRoughness(max(dot(N, V), 0.0), F0, roughness);

    vec3 kS = F;
    vec3 kD = 1.0 - kS;
    kD *= 1.0 - metallic;

    // Diffuse from probes
    vec3 diffuse = probeIrradiance * albedo;

    // Specular from IBL prefilter
    vec3 R = reflect(-V, N);
    vec3 prefilteredColor = textureLod(prefilterMap, R, roughness * MAX_REFLECTION_LOD).rgb;
    vec2 envBRDF = oloEnvBRDF(brdfLUT, max(dot(N, V), 0.0), roughness);
    vec3 specular = prefilteredColor * (F * envBRDF.x + envBRDF.y);

    return kD * diffuse + specular;
}

// calculateCombinedAmbient with the specular prefilter fetch hoisted out —
// same contract as calculateIBLPrefiltered (issue #705). Keep the body in
// lockstep with calculateCombinedAmbient above.
OloSurfaceLighting calculateCombinedAmbientPrefilteredSplit(vec3 probeIrradiance, vec3 N, vec3 V, vec3 albedo,
                                                            float metallic, float roughness,
                                                            sampler2D brdfLUT, vec3 prefilteredColor)
{
    vec3 F0 = vec3(DEFAULT_DIELECTRIC_F0);
    F0 = mix(F0, albedo, metallic);

    vec3 F = fresnelSchlickRoughness(max(dot(N, V), 0.0), F0, roughness);

    vec3 kS = F;
    vec3 kD = 1.0 - kS;
    kD *= 1.0 - metallic;

    // Diffuse from probes
    vec3 diffuse = probeIrradiance * albedo;

    // Specular from the caller-resolved prefiltered radiance
    vec2 envBRDF = oloEnvBRDF(brdfLUT, max(dot(N, V), 0.0), roughness);
    vec3 specular = prefilteredColor * (F * envBRDF.x + envBRDF.y);

    return OloSurfaceLighting(kD * diffuse, specular);
}

vec3 calculateCombinedAmbientPrefiltered(vec3 probeIrradiance, vec3 N, vec3 V, vec3 albedo,
                                         float metallic, float roughness,
                                         sampler2D brdfLUT, vec3 prefilteredColor)
{
    return oloSurfaceLightingSum(calculateCombinedAmbientPrefilteredSplit(
        probeIrradiance, N, V, albedo, metallic, roughness, brdfLUT, prefilteredColor));
}

// =============================================================================
// SKIN PROFILE APPLICATION (issue #1231)
// =============================================================================

// Apply the authored profile's contribution to an already-evaluated split.
//
// TODAY THAT IS THE SPECULAR TINT AND NOTHING ELSE, and that is the honest
// scope: scattering is #1241. The tint is the one profile parameter whose
// effect is visible without diffusion, and it is applied to the SPECULAR half
// alone -- which is the whole argument for the split in one line. A combined
// term could not be tinted without tinting the scattering with it.
//
// THE VERSION BRANCH IS HERE, AND IT IS WHY THE PROFILE CARRIES A VERSION AT
// ALL. This is to the skin transport what `evaluatePBRClosure` is to the BRDF:
// #1241 appends OLO_SKIN_MODEL_* version 1 and a second arm, and every profile
// authored against version 0 keeps shading exactly as it does today.
//
// A profile naming a version this shader has no arm for applies NOTHING rather
// than guessing at version 0's meaning for it -- a tint is not necessarily what
// a later transport does with `SpecularTint`. That arm is unreachable by
// construction (SkinProfileParameters::Sanitize and SkinProfileSerializer both
// reject an out-of-range version to 0 and log it before anything is uploaded),
// which is the point: the loudness lives on the CPU and the shader does not
// have to invent a plausible answer.
//
// Non-skin materials upload a neutral 1,1,1 tint and never reach the branch, so
// their result is bit-identical to the pre-#1231 shader.
OloSurfaceLighting oloApplySkinProfile(OloSurfaceLighting lighting, int materialKind,
                                       int evaluationModel, vec3 specularTint)
{
    if (materialKind != OLO_MATERIAL_KIND_SKIN)
        return lighting;
    // Both shipped transports tint the specular, and they tint it identically --
    // #1241 ADDS diffusion, it does not restate what version 0 did to the
    // surface lobe. Spelling both arms out rather than testing `<= 1` keeps the
    // property this branch exists for: a version this shader has no arm for
    // applies NOTHING rather than guessing.
    if (evaluationModel != OLO_SKIN_MODEL_DIFFUSE_SPECULAR_SPLIT &&
        evaluationModel != OLO_SKIN_MODEL_SCREEN_SPACE_DIFFUSION &&
        evaluationModel != OLO_SKIN_MODEL_THICKNESS_TRANSMISSION &&
        evaluationModel != OLO_SKIN_MODEL_LAYERED_SPECULAR &&
        evaluationModel != OLO_SKIN_MODEL_ORAL_SURFACE &&
        evaluationModel != OLO_SKIN_MODEL_OCULAR_SURFACE &&
        evaluationModel != OLO_SKIN_MODEL_ISOTROPIC_GATHER)
        return lighting;
    return OloSurfaceLighting(lighting.Diffuse, lighting.Specular * specularTint);
}

// =============================================================================
// THE DIFFUSION HAND-OFF (issue #1241)
// =============================================================================
//
// Every lit pass that can shade skin writes a second render target beside scene
// colour: the DIFFUSE half of a skin pixel's lighting, plus the identity of the
// profile that should blur it. SkinDiffusion.glsl reads that target, blurs it
// with the profile's kernel, and adds the DIFFERENCE back into scene colour.
//
// SCENE COLOUR STILL GETS THE WHOLE COMPOSITE. That is deliberate and it is what
// makes the feature fail safe: with the diffusion pass culled, disabled, or not
// yet run, the frame is exactly the #1231 frame rather than a head missing its
// diffuse lighting. The pass adds `blur(aux) - aux`, which is zero when the blur
// is an identity and needs no cooperation from any of the twenty-odd shaders
// that write this target.
//
// THE ALPHA LANE IS AN IDENTITY, NOT A WEIGHT. 0 means "no diffusion here" --
// which is what every non-skin surface writes, and what a skin surface whose
// profile is authored against version 0 writes too. A slot s in [0, 6] encodes
// as (s + 1) / 8: exact in a half float, and never 0 for a real slot, so a
// cleared target and slot 0 cannot be confused.
// The encoding itself lives in its own tiny file, because SkinDiffusion.glsl --
// the pass that CONSUMES this target -- needs it and wants none of the two
// thousand lines around it.
#include "SkinDiffusionCommon.glsl"

// The thin-region transmission term (issue #1242). Included here rather than by
// each lit pass so every shader that can shade skin gets the SAME arithmetic --
// the forward paths through this file, the deferred pass through
// include/DeferredLightingShared.glsl, which includes this one.
#include "SkinTransmission.glsl"

// The layered surface response (issue #1243) — the two-lobe mixture, the
// screen-space variance filter and the expression-driven detail band. Included
// here, after evaluatePBRClosureSplit and calculateLightContributionSplit, for
// the same reason SkinTransmission.glsl is: every shader that can shade skin
// gets ONE copy of the arithmetic.
#include "SkinLayeredSpecular.glsl"

// The wet coat and the cavity weight (issue #1245) — the oral surface terms.
// Included here, after SkinLayeredSpecular.glsl, for the reason that file is
// included after evaluatePBRClosureSplit: every shader that can shade skin gets
// ONE copy of the arithmetic, and this one needs distributionGGX and
// visibilitySmithGGXCorrelated above it.
#include "SkinOralSurface.glsl"

// The corneal refraction and the iris response (issue #1244) — the ocular
// terms. Included LAST of the four skin includes because it is the only one
// called from the material stage rather than the lighting stage, and because
// its doc comment refers to the coat above it: the tear line IS that coat.
#include "SkinOcularSurface.glsl"

// The aux value for a pixel that HAS been shaded.
//
// `scatteringMask` is oloSkinScatteringMask's [0,1]: the fraction of this
// pixel's diffuse that goes through the surface at all. Only that fraction is
// handed over, and the remainder stays sharp in scene colour -- which is what
// makes a metallic or masked-out region of a skin material stop scattering
// without a second branch anywhere downstream.
vec4 oloSkinDiffusionOutput(OloSurfaceLighting lighting, int materialKind, int evaluationModel,
                            int skinProfileSlot, float scatteringMask)
{
    if (materialKind != OLO_MATERIAL_KIND_SKIN)
        return vec4(0.0);
    // BOTH DIFFUSING VERSIONS, and the `||` is load-bearing. Version 2 is
    // "everything version 1 does, plus transmission" (Renderer/SkinProfile.h),
    // so a version-2 profile must still hand its diffuse half to the diffusion
    // pass. Testing only for version 1 here would have made moving a profile to
    // version 2 SILENTLY TURN THE DIFFUSION OFF while turning transmission on --
    // a head that gains backlit ears and loses its soft terminator in one
    // authoring click, which reads as "the new feature broke scattering".
    // ALL THREE DIFFUSING VERSIONS, and the list is load-bearing for the reason
    // the two-entry version of it was: the versions are CUMULATIVE, so a
    // version-3 profile must still hand its diffuse half to the diffusion pass.
    // Omitting version 3 here would have made moving a profile to it SILENTLY
    // TURN THE DIFFUSION OFF while turning the lobes on — a head that gains a
    // sheen and loses its soft terminator in one authoring click, which reads as
    // "the new feature broke scattering".
    // ALL FOUR DIFFUSING VERSIONS. Version 4 is "everything version 3 does,
    // plus the oral terms", so omitting it here would have made moving a
    // profile to it SILENTLY TURN THE DIFFUSION OFF while turning the coat on —
    // the same trap this comment block has now recorded three times.
    // ALL FIVE DIFFUSING VERSIONS. Version 5 is "everything version 4 does,
    // plus the cornea", so omitting it here would have made moving a profile to
    // it SILENTLY TURN THE DIFFUSION OFF while turning the eye on — the same
    // trap this comment block has now recorded four times. It matters more here
    // than anywhere: an eye's SCLERA is the surface that needs the diffusion,
    // and a sclera that stopped scattering reads as a chalk-white ball.
    if (evaluationModel != OLO_SKIN_MODEL_SCREEN_SPACE_DIFFUSION &&
        evaluationModel != OLO_SKIN_MODEL_THICKNESS_TRANSMISSION &&
        evaluationModel != OLO_SKIN_MODEL_LAYERED_SPECULAR &&
        evaluationModel != OLO_SKIN_MODEL_ORAL_SURFACE &&
        evaluationModel != OLO_SKIN_MODEL_OCULAR_SURFACE &&
        evaluationModel != OLO_SKIN_MODEL_ISOTROPIC_GATHER)
        return vec4(0.0);
    if (skinProfileSlot < 0 || skinProfileSlot >= OLO_SKIN_PROFILE_SLOT_NONE)
        return vec4(0.0);

    return vec4(lighting.Diffuse * clamp(scatteringMask, 0.0, 1.0),
                oloSkinDiffusionEncodeSlot(skinProfileSlot));
}
// =============================================================================
// MATERIAL SAMPLING FUNCTIONS
//
// OPTIMIZATION NOTE: These functions now avoid unnecessary texture lookups
// by checking use flags before sampling. This reduces memory bandwidth usage
// and improves performance when textures are not used.
//
// GAMMA CORRECTION NOTE: Albedo textures should be in sRGB format and will be
// automatically converted to linear space by the GPU. Metallic, roughness,
// normal, and AO maps should already be in linear space.
// =============================================================================

// Sample base color/albedo (assumes sRGB texture, GPU converts to linear)
vec3 sampleAlbedo(sampler2D albedoMap, vec2 texCoord, vec3 baseColorFactor, bool useMap)
{
    if (useMap)
    {
        return baseColorFactor.rgb * texture(albedoMap, texCoord).rgb;
    }
    return baseColorFactor.rgb;
}

// Sample metallic and roughness (linear textures)
vec2 sampleMetallicRoughness(sampler2D metallicRoughnessMap, vec2 texCoord,
                             float metallicFactor, float roughnessFactor, bool useMap)
{
    if (useMap) {
        vec3 metallicRoughness = texture(metallicRoughnessMap, texCoord).rgb;
        return vec2(metallicFactor * metallicRoughness.b,   // Blue channel = metallic
                    roughnessFactor * metallicRoughness.g); // Green channel = roughness
    }
    return vec2(metallicFactor, roughnessFactor);
}

// Sample ambient occlusion (linear texture)
float sampleAO(sampler2D aoMap, vec2 texCoord, float occlusionStrength, bool useMap)
{
    if (useMap) {
        float ao = texture(aoMap, texCoord).r;
        return mix(1.0, ao, occlusionStrength);
    }
    return 1.0;
}

// Sample emissive (assumes sRGB texture if used for color, linear for HDR)
vec3 sampleEmissive(sampler2D emissiveMap, vec2 texCoord, vec3 emissiveFactor, bool useMap)
{
    if (useMap) {
        return emissiveFactor * texture(emissiveMap, texCoord).rgb;
    }
    return emissiveFactor;
}

// =============================================================================
// THE MATERIAL SAMPLE MACROS (ADR 0011 amendment (96)).
//
// WHY A CONVERTED SHADER CANNOT CALL THE FOUR HELPERS ABOVE DIRECTLY. On the
// Vulkan heap arm a material map is a combined sampler built from a SEPARATE
// texture and sampler (GL_EXT_descriptor_heap), and GLSL requires such a
// constructor to appear at its POINT OF USE: it cannot be passed as a function
// argument. glslc rejects `sampleAlbedo(u_AlbedoMap, ...)` with
//
//     error: 'call argument' : sampler constructor must appear at point of use
//
// GL_ARB_bindless_texture's `sampler2D(uvec2)` has no such restriction, which is
// why this is the ONE place the two bindless arms cannot share a spelling
// (amendment (96)); everything else about a conversion is a declaration change.
//
// So every material fetch goes through a macro whose `map` parameter expands at
// the point of use, and the call site reads the same in all three arms.
//
// NOTHING MOVES ON GL OR THE SLOT PATH: there these expand to the helper call
// they replaced, argument for argument. Only the Vulkan arm inlines the fetch,
// and it keeps the helper's `useMap` branch rather than sampling
// unconditionally — an absent map resolves to the reserved null descriptor, so
// the fetch would be SAFE, but it would still be a texture read this shader
// never used to issue.
//
// ONE FETCH PER MAP, which is why metallic-roughness swizzles `.bg` instead of
// reading `.b` and `.g` separately. The helper it mirrors reads the texel into a
// local once; a macro has no local, and spelling `texture(map, uv)` twice is two
// fetches unless the compiler happens to common them up. `.bg` is the same two
// channels in the same order the helper multiplies — blue is metallic, green is
// roughness — with the fetch written once.
#ifdef OLO_MATERIAL_VULKAN_HEAP_READER
#define OLO_MAT_ALBEDO(map, uv, factor, use) \
    ((use) ? (factor) * texture(map, uv).rgb : (factor))
#define OLO_MAT_METALLIC_ROUGHNESS(map, uv, metallicFactor, roughnessFactor, use) \
    ((use) ? vec2((metallicFactor), (roughnessFactor)) * texture(map, uv).bg      \
           : vec2((metallicFactor), (roughnessFactor)))
#define OLO_MAT_AO(map, uv, strength, use) \
    ((use) ? mix(1.0, texture(map, uv).r, (strength)) : 1.0)
#define OLO_MAT_EMISSIVE(map, uv, factor, use) \
    ((use) ? (factor) * texture(map, uv).rgb : (factor))
// getNormalFromMap's body, inlined for the same point-of-use reason. `uv` and
// `worldPos` appear more than once, so pass VARIABLES — every call site does
// (v_TexCoord, v_WorldPos), and an expression with a side effect would be
// evaluated several times.
#define OLO_MAT_NORMAL(map, uv, worldPos, normal, scale)               \
    applyNormalMapTBN(decodeTangentNormal(texture(map, uv).xy, scale), \
                      dFdx(worldPos), dFdy(worldPos), dFdx(uv), dFdy(uv), normal)
#else
#define OLO_MAT_ALBEDO(map, uv, factor, use) sampleAlbedo(map, uv, factor, use)
#define OLO_MAT_METALLIC_ROUGHNESS(map, uv, metallicFactor, roughnessFactor, use) \
    sampleMetallicRoughness(map, uv, metallicFactor, roughnessFactor, use)
#define OLO_MAT_AO(map, uv, strength, use) sampleAO(map, uv, strength, use)
#define OLO_MAT_EMISSIVE(map, uv, factor, use) sampleEmissive(map, uv, factor, use)
#define OLO_MAT_NORMAL(map, uv, worldPos, normal, scale) getNormalFromMap(map, uv, worldPos, normal, scale)
#endif

// The SKIN normal (issue #1243): the same normal, with the pore band of the map
// scaled by `detail`. A macro pair beside OLO_MAT_NORMAL and not one function,
// for the reason that one is a macro pair — the Vulkan heap reader cannot pass a
// sampler as a function argument, so the body has to be inlined at the point of
// use on that path.
//
// Costs a SECOND sample of the normal map, so every call site branches on
// `detail != 0` and takes OLO_MAT_NORMAL when the author has not asked for any.
// A skin material at the neutral default therefore pays exactly what it paid
// before this feature existed.
//
// The coarse tap is taken at the LOD the hardware would have chosen, plus a
// fixed offset — see OLO_SKIN_DETAIL_LOD_OFFSET in include/SkinLayeredSpecular.glsl
// for why two mips and not one. textureQueryLod rather than a hand-computed
// gradient so the two taps cannot disagree about which mip chain they are on.
#ifdef OLO_MATERIAL_VULKAN_HEAP_READER
#define OLO_SKIN_MAT_NORMAL(map, uv, worldPos, normal, scale, detail)                              applyNormalMapTBN(                                                                                  oloSkinDetailTangentNormal(                                                                         decodeTangentNormal(texture(map, uv).xy, scale),                                                decodeTangentNormal(                                                                                textureLod(map, uv, textureQueryLod(map, uv).y + OLO_SKIN_DETAIL_LOD_OFFSET).xy,                 scale),                                                                                     detail),                                                                                    dFdx(worldPos), dFdy(worldPos), dFdx(uv), dFdy(uv), normal)
#else
#define OLO_SKIN_MAT_NORMAL(map, uv, worldPos, normal, scale, detail)     oloSkinNormalFromMap(map, uv, worldPos, normal, scale, detail)
#endif

// =============================================================================
// PHYSICAL TRANSMISSION / IOR / VOLUME (issue #970)
//
// KHR_materials_transmission, KHR_materials_ior and KHR_materials_volume.
// Pure math plus one environment sample the CALLER makes: nothing here takes a
// sampler, because u_PrefilterMap is a plain uniform on the slot arm and a
// macro over the bindless heap on the other, and passing that through a
// function parameter differs between the two. The caller samples, these
// functions decide what to sample and what to do with the result.
//
// EVERY FUNCTION IS EXACTLY NEUTRAL AT transmission == 0: oloApplyTransmission
// returns its input colour unchanged, so a material that never touched the
// #970 setters shades bit-for-bit as it did before this block existed. That
// is the property MaterialTransmissionTest and the RMSE-0 capture both pin.
// =============================================================================

// Fresnel reflectance at normal incidence from the index of refraction.
// The glTF default IOR of 1.5 gives ((1.5-1)/(1.5+1))^2 == 0.04 exactly, which
// is the dielectric F0 the rest of this file already hardcodes -- that equality
// is why importing an IOR cannot disturb a non-transmissive material.
//
// BELOW 1.0 THE FORMULA IS NOT MERELY WRONG, IT INVERTS. glTF defines ior 0.0 as
// "no refraction", and Material::SetIOR deliberately preserves that sentinel --
// but ((0-1)/(0+1))^2 is 1.0, a perfect mirror, which would drive the
// transmission weight to zero and render fully clear glass SOLID. So the
// sentinel (and anything else the setter let through under 1) means "no Fresnel
// at this interface" and returns 0, matching what oloTransmissionRefractDir
// already does with the direction.
float oloIorToF0(float ior)
{
    if (ior < 1.0)
        return 0.0;
    float r = (ior - 1.0) / (ior + 1.0);
    return r * r;
}

// Beer-Lambert transmittance through a slab of the given thickness.
//
// sigma is the extinction coefficient the CPU already derived from the glTF
// attenuation colour and distance (Material::GetAttenuationSigma), so there is
// no log() here and no infinity: sigma is finite and >= 0, and a zero sigma or
// a zero thickness both give exp(0) == 1, i.e. no absorption.
//
// This is the whole of "attenuation is depth-dependent": thickness scales the
// exponent, so a thicker slab of the same medium transmits strictly less, and
// the result is bounded to (0, 1] for every input.
vec3 oloVolumeTransmittance(vec3 sigma, float thickness)
{
    return exp(-max(sigma, vec3(0.0)) * max(thickness, 0.0));
}

// The direction to sample the environment through a transmissive surface.
//
// V points FROM the surface TO the eye, so the incident direction is -V.
// Two guarded cases, neither of which may return a zero vector -- sampling a
// cubemap at the origin is undefined and reads as a hard seam:
//   * ior < 1.0 covers glTF's explicit 0.0 "no refraction" sentinel, and any
//     value the setter let through below 1; light passes straight on.
//   * refract() returns exactly vec3(0) under total internal reflection.
vec3 oloTransmissionRefractDir(vec3 V, vec3 N, float ior)
{
    if (ior < 1.0)
        return -V;

    vec3 refracted = refract(-V, N, 1.0 / ior);
    if (dot(refracted, refracted) <= 0.0)
        return -V;
    return normalize(refracted);
}

// Mix the transmitted radiance into an already-shaded surface colour.
//
// `shadedColor`      the surface as the opaque path shaded it (ambient + direct + emissive)
// `transmittedEnv`   environment radiance the caller sampled along oloTransmissionRefractDir
// `baseColor`        tints what passes through, per the glTF transmission BTDF
// `sigma`,`thickness` the KHR_materials_volume absorption; thickness 0 = thin-walled, no tint
// `NdotV`            for the Fresnel weight
//
// THE MIX WEIGHT, and why it keeps the specular highlight. The weight is
//     transmission * (1 - metallic) * (1 - F(NdotV, ior))
// so it vanishes in the two places it must: a metal never transmits, and at
// grazing angles F -> 1, which is exactly where the specular highlight lives.
// Head-on, F ~= 0.04 and the surface goes almost fully transmissive, which is
// where a real pane of glass has almost no highlight to lose. The result is a
// convex combination, so the output can never exceed the brighter of its two
// inputs -- the "physically bounded" half of the acceptance criteria.
vec3 oloApplyTransmission(vec3 shadedColor, vec3 transmittedEnv, vec3 baseColor,
                          float transmission, float metallic, float NdotV,
                          float ior, vec3 sigma, float thickness)
{
    if (transmission <= 0.0)
        return shadedColor;

    float f0 = oloIorToF0(ior);
    float fresnel = f0 + (1.0 - f0) * pow(clamp(1.0 - NdotV, 0.0, 1.0), 5.0);

    float weight = clamp(transmission * (1.0 - metallic) * (1.0 - fresnel), 0.0, 1.0);

    // baseColor tints the transmitted light; the volume absorbs it further.
    // At thickness 0 the transmittance is exactly vec3(1), which is what makes
    // "thin-walled" a real state rather than a special case.
    vec3 transmitted = transmittedEnv * baseColor * oloVolumeTransmittance(sigma, thickness);

    return mix(shadedColor, transmitted, weight);
}

#endif // PBR_GLSL
