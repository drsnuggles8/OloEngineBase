// =============================================================================
// Foliage_Impostor_GBuffer.glsl — the DEFERRED variant of Foliage_Impostor.
//
// Same card, same atlas sampling, same discard rule — all three come from the
// shared includes (FoliageImpostorVertexStage.glsl, FoliageImpostorSampling.glsl)
// so the two paths cannot drift. The only thing this file owns is the OUTPUT:
// instead of relighting the card from one directional light and compositing
// into SceneColor, it writes the G-Buffer MRT and lets DeferredLightingPass
// shade it like any other opaque surface.
//
// Why this exists (#1225): the forward card is drawn AFTER DeferredLightingPass,
// so it never appeared in GBufferAlbedo / GBufferNormal. Everything derived
// from the G-Buffer therefore treated the canopy as empty sky — SSAO, SSGI and
// SSR got no canopy occluder, and the forest floor was lit like open ground. It
// also meant the canopy saw exactly ONE light plus a flat 0.3 ambient while
// every other surface received the full deferred light list, shadows and IBL.
//
// This is legal because the impostor path was never alpha-BLENDED: the card is
// opaque alpha-TESTED with depth write on and blending disabled by its render
// state, which is exactly the contract an MRT G-Buffer write requires.
//
// Known, deliberate difference from the forward relight: that path had a
// back-lit fallback (`NdotL < 0.01 -> 0.5 * dot(-N, L)`). The G-Buffer carries
// one normal and no two-sided flag, so a sun behind the canopy contributes no
// direct term here and the card is lit by shadows/IBL/probes only — the same
// behaviour Foliage_Instance_GBuffer has always had. Restoring it is a
// DeferredLighting feature (a foliage flag lane), not something to fake here.
// =============================================================================

#type vertex
#version 460 core

// The fragment below reads the instance EntityID through InstanceBlock.glsl, so the
// instance index IS forwarded: no OLO_INSTANCE_NO_FORWARD here.
#include "include/FoliageImpostorVertexStage.glsl"

#type fragment
#version 460 core

layout(location = 0) out vec4 o_GBufferAlbedo;
layout(location = 1) out vec4 o_GBufferNormal;
layout(location = 2) out vec4 o_GBufferEmissive;
layout(location = 3) out vec4 o_GBufferVelocity;
layout(location = 4) out int  o_GBufferEntityID;
// RT5 coverage flag — an MRT output this shader never writes is UNDEFINED in
// that attachment, and undefined there reads as "this pixel has baked GI"
// (issue #865). Write the explicit zero every non-lightmapped writer owes.
layout(location = 5) out vec4 o_GBufferBakedGI;

layout(location = 0) in vec3 v_CardWorld;
layout(location = 1) in vec3 v_PivotWorld;
layout(location = 4) in float v_AlphaCutoff;
layout(location = 5) in float v_Rotation;
layout(location = 6) in vec3 v_PrevCardWorld;
layout(location = 8) in float v_WindDisplacement;
layout(location = 9) in vec3 v_InstanceTint;
layout(location = 10) in vec3 v_CardSway;
layout(location = 7) in float v_Radius;
layout(location = 2) in float v_MeshCoverage;
layout(location = 3) in vec2 v_LodSeedFade; // (instance draw, thinning fade) — issue #1237 // WORLD-space card radius

// The shared camera block (include/CameraCommon.glsl), identical in every
// stage of every program that includes this — GL links a program only if
// its stages agree on the block — and carrying the forward screen-space AO
// lane (issue #1452).
#include "include/CameraCommon.glsl"

// The main view's dither moves with the frame under a temporal resolve
// (#1533); see OLO_FOLIAGE_DITHER_FRAME in FoliageInstanceGeometry.glsl.
#define OLO_FOLIAGE_DITHER_FRAME u_FoliageDitherFrame
#include "include/FoliageParams.glsl"

// the instance EntityID rides the per-draw instance SSBO (foliage uploads ONE shared
// entry — OLO_INSTANCE_SINGLE in the vertex stage).
#include "include/InstanceBlock.glsl"
#include "include/FoliageImpostorSampling.glsl"
#include "include/GBufferNormalEncode.glsl"

// The shared vegetation material (issue #1234). No sampling half: an impostor
// has no leaf maps to sample — its atlas already baked them in — so it takes
// the kind, the lobe parameters and the constant thickness from the UBO.
#include "include/PBRCommon.glsl"
#include "include/FoliageSurface.glsl"
#include "include/FoliageSnow.glsl"

// oloLeafEnabled lives behind OLO_FOLIAGE_SURFACE_SAMPLING (it reads the
// foliage UBO), and this shader deliberately does not compile that half. The
// one predicate it needs is one line, spelled here against the same lane.
bool oloLeafEnabled()
{
    return u_LeafTransmit.w > 0.0;
}

void main()
{
    ImpostorSample card = SampleImpostorCard();
    card.Albedo *= v_InstanceTint;
    if (u_WindWeights.w > 0.5) card.Albedo = vec3(v_WindDisplacement, 0.0, 1.0);

    // The baked object-space normal, rotated into world space by the instance
    // rotation — the same normal the forward card relights with, handed to
    // DeferredLightingPass instead.
    vec3 geometricN = normalize(rotateY(card.LocalNormal, v_Rotation));
    // THE SAME TWO-SIDED RULE THE OTHER THREE PROGRAMS APPLY (issue #1234).
    // Without it this was the one foliage program writing an un-flipped normal:
    // an impostor whose baked normal happens to face away from the viewer would
    // invert BOTH transmission terms — glowing when front-lit and going black
    // when backlit, the exact opposite of the near card it hands over from, so
    // a plant would visibly flip as it crossed the band. `V` is surface -> eye.
    vec3 V = normalize(u_CameraPosition - v_CardWorld);
    vec3 worldN = oloFoliageFaceNormal(geometricN, V);

    // Matches Foliage_Instance_GBuffer: foliage is diffuse and non-metallic.
    // The ROUGHNESS is the layer's authored value since issue #1234 — it used
    // to be a hard-coded 0.9 here and in the instance shader, which meant a
    // plant changed its specular response as it crossed the impostor hand-over.
    float metallic = 0.0;
    float roughness = clamp(u_LeafSurface.x, 0.02, 1.0);
    float ao = 1.0;

    // THE SAME MATERIAL KIND AND THE SAME LOBE PARAMETERS as the near-field
    // card and the authored mesh (issue #1234), so a plant does not stop being
    // a leaf when it becomes an impostor.
    //
    // THE THICKNESS IS CONSTANT HERE, AND THAT IS A PROPERTY OF THE
    // REPRESENTATION, NOT AN OMISSION. An octahedral impostor atlas bakes
    // albedo + coverage and an object-space normal/depth pair; it has no
    // thickness channel, and adding one would mean re-baking every atlas to
    // carry a quantity that varies across a leaf nobody can resolve at the
    // distance an impostor is used. So the card transmits at the layer's
    // authored thickness scale uniformly. The map's VARIATION is what is lost
    // at distance, not the transmission.
    bool isLeaf = oloLeafEnabled() && u_WindWeights.w <= 0.5;
    float leafThickness = isLeaf ? clamp(u_LeafSurface.z, 0.0, 1.0) : 0.0;
    // Snow, by the call the near tree makes (issue #2165): the atlas normal, turned
    // to the viewer, is the side the eye sees.
    if (u_WindWeights.w <= 0.5)
    {
        float snowLoad = oloFoliageSnowLoad(v_PivotWorld.xz + u_WindFlags.xz);
        float snowCover = oloFoliageSnowCoverSpread(snowLoad, worldN, card.NormalLength, V,
                                              oloImpostorRestPoint() - v_PivotWorld);
        vec2 foot = v_PivotWorld.xz + u_WindFlags.xz;
        if (!oloFoliageSnowOnStone())
            snowCover = oloImpostorCrownSnow(snowCover, oloFoliageSnowLump(oloImpostorRestPoint() - v_PivotWorld, foot),
                                         oloFoliageSnowNoise(vec3(foot.x, 3.7, foot.y) * 0.9));
        oloFoliageSnowApply(snowCover, snowLoad, card.Albedo, worldN, roughness, leafThickness);
        if (!oloFoliageSnowOnStone())
            card.Albedo *= oloImpostorCrownShade(snowLoad);
    }
    o_GBufferAlbedo   = vec4(u_WindWeights.w > 0.5 ? vec3(0.0) : card.Albedo, metallic);
    o_GBufferNormal   = vec4(octEncodeGB(worldN), roughness, ao);
    o_GBufferEmissive = vec4(u_WindWeights.w > 0.5 ? card.Albedo : vec3(0.0),
                             u_WindWeights.w > 0.5 ? 1.0 : isLeaf ? oloEncodeGBufferPbrFlagsEx(
                                                                 OLO_MATERIAL_KIND_FOLIAGE,
                                                                 int(u_LeafIds.x + 0.5))
                                    : 0.0); // debug sets unlit bit 0

    // Camera-motion velocity (impostor has no per-instance prev history).
    vec4 clipCurr = u_ViewProjection * vec4(v_CardWorld, 1.0);
    vec4 clipPrev = u_PrevViewProjection * vec4(v_PrevCardWorld, 1.0);
    vec2 ndcCurr = clipCurr.xy / clipCurr.w;
    vec2 ndcPrev = clipPrev.xy / clipPrev.w;
    // .b is the card's blended atlas coverage times its distance fade
    // (#1256) — the impostor's equivalent of the near card's leaf alpha,
    // so a plant's coverage does not jump as it crosses the hand-over.
    o_GBufferVelocity = vec4(oloVelocityFromNdc(ndcCurr, ndcPrev),
                             clamp(card.Coverage * card.DistFade, 0.0, 1.0), 0.0);

    o_GBufferEntityID = instances[v_InstanceIndex].EntityID;
    // RT5's red channel is the THICKNESS LANE for a foliage pixel (issue
    // #1234) — see Foliage_Instance_GBuffer.glsl for why coverage 0 makes that
    // free. Constant across the card, for the reason stated above.
    o_GBufferBakedGI = vec4(leafThickness, 0.0, 0.0, 0.0);
}
