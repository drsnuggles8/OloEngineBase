// =============================================================================
// Foliage_Instance_GBuffer.glsl — Deferred G-Buffer variant of
// Foliage_Instance.glsl. Same instanced VS (wind + fade + rotation); FS writes
// material data into the 4-RT G-Buffer so foliage participates in the deferred
// lighting composite. Alpha-tested cutouts are expressed as hard `discard`
// (G-Buffer has no alpha blending).
//
// `emissive.a` carries the packed G-Buffer material flags. It used to be a
// literal 0.0 — lit, Generic, Legacy closure. Since issue #1234 a layer that
// authored a LEAF MATERIAL encodes MaterialKind::Foliage and its leaf-profile
// slot through oloEncodeGBufferPbrFlagsEx instead, and parks the pixel's
// THICKNESS in RT5's red channel, so DeferredLightingShared can evaluate the
// transmission lobe. A layer that did not stays byte-identical to before.
// Velocity captures camera + per-object motion and also reprojects per-fragment
// wind sway by re-evaluating the wind function at `u_PrevTime` in the VS and
// passing a prev-frame world position through to the fragment stage.
// =============================================================================

#type vertex
#version 460 core

// No OLO_INSTANCE_NO_FORWARD: the deferred fragment includes InstanceBlock.glsl
// for the instance EntityID (picking), so the instance index has to be forwarded.
#include "include/FoliageInstanceVertexStage.glsl"

#type fragment
#version 460 core

layout(location = 0) in vec3 v_WorldPos;
layout(location = 1) in vec3 v_Normal;
layout(location = 2) in vec2 v_TexCoord;
layout(location = 3) in vec3 v_Color;
layout(location = 4) in float v_AlphaCutoff;
layout(location = 5) in float v_Fade;
layout(location = 6) in vec3 v_PrevWorldPos;
layout(location = 7) in float v_MeshCoverage;
layout(location = 8) in float v_InstanceSeed; // this plant's own draw (issue #1237)
layout(location = 9) flat in vec3 v_PlantPivot; // the plant's foot (issue #2165)

// The shared camera block (include/CameraCommon.glsl), identical in every
// stage of every program that includes this — GL links a program only if
// its stages agree on the block — and carrying the forward screen-space AO
// lane (issue #1452).
#include "include/CameraCommon.glsl"

// The main view's dither moves with the frame under a temporal resolve
// (#1533); see OLO_FOLIAGE_DITHER_FRAME in FoliageInstanceGeometry.glsl.
#define OLO_FOLIAGE_DITHER_FRAME u_FoliageDitherFrame
#include "include/FoliageParams.glsl"

#include "include/FoliageInstanceGeometry.glsl"

// Instance SSBO so the entity-ID picking slot is available in the fragment
// stage (instances[v_InstanceIndex].EntityID).
#include "include/InstanceBlock.glsl"

#include "include/BindlessHeap.glsl"
#ifdef OLO_BINDLESS
#define u_DiffuseTexture OLO_HEAP_TEX_2D(0)  // TEX_DIFFUSE
// Leaf maps (issue #1234). TEX_METALLIC carries THICKNESS: foliage is never
// metallic, so the slot is definitionally free on this surface, and the engine
// already repurposes a semantic slot per shader this way (PBR_MultiLight's
// u_MetallicRoughnessMap sits on TEX_SPECULAR).
#define u_LeafNormalMap OLO_HEAP_TEX_2D(2)     // TEX_NORMAL
#define u_LeafRoughnessMap OLO_HEAP_TEX_2D(6)  // TEX_ROUGHNESS
#define u_LeafThicknessMap OLO_HEAP_TEX_2D(7)  // TEX_METALLIC (repurposed)
#else
layout(binding = 0) uniform sampler2D u_DiffuseTexture;
layout(binding = 2) uniform sampler2D u_LeafNormalMap;     // TEX_NORMAL
layout(binding = 6) uniform sampler2D u_LeafRoughnessMap;  // TEX_ROUGHNESS
layout(binding = 7) uniform sampler2D u_LeafThicknessMap;  // TEX_METALLIC (repurposed: thickness)
#endif

// The shared vegetation material. PBRCommon first: FoliageSurface's G-Buffer
// flag encoding and the kind constants live there.
#include "include/PBRCommon.glsl"
#define OLO_FOLIAGE_SURFACE_SAMPLING 1
#include "include/FoliageSurface.glsl"
#include "include/FoliageSnow.glsl"

layout(location = 0) out vec4 o_GBufferAlbedo;
layout(location = 1) out vec4 o_GBufferNormal;
layout(location = 2) out vec4 o_GBufferEmissive;
layout(location = 3) out vec4 o_GBufferVelocity;
layout(location = 4) out int  o_GBufferEntityID;
// Baked lightmap irradiance target (G-Buffer RT5, issue #865). This shader
// draws no lightmapped receiver, but an MRT output it never writes is
// UNDEFINED in that attachment, and RT5's .a is a coverage flag — undefined
// there reads as "this pixel has baked GI" and the deferred ambient ladder
// shades it from whatever the target happened to hold. Writing vec4(0) is the
// explicit "no baked GI here" every non-lightmapped G-Buffer writer owes the
// lighting pass.
layout(location = 5) out vec4 o_GBufferBakedGI;

// The G-Buffer normal encoder, shared by every writer (issue #1874).
#include "include/GBufferNormalEncode.glsl"

void main()
{
    // Taken before the first discard: after it, texture()'s mip level and every
    // derivative are undefined where a lane of the quad has left (glsl-shaders.md rule 31).
    vec4 texColor = texture(u_DiffuseTexture, v_TexCoord);
    OloFoliageDerivatives derivatives = oloFoliageDerivatives(v_WorldPos, v_TexCoord);

    // Mesh-to-card hand-over (issue #1233). STOCHASTIC on purpose: the G-Buffer
    // has no alpha to blend, so the two draws partition the pixels between them
    // instead of each fading — see FoliageInstanceGeometry.glsl.
    if (!foliageHandoverKeep(u_LodTransition0, u_MeshParams.x > 0.5, v_MeshCoverage, gl_FragCoord.xy, v_InstanceSeed))
        discard;

    vec3 albedo = texColor.rgb * v_Color;

    if (texColor.a < v_AlphaCutoff)
        discard;

    float dist = distance(v_WorldPos, u_CameraPosition);
    float fadeFactor = foliageFragmentFarFade(u_LodTransition0, dist, u_FadeStart, u_ViewDistance);
    if (fadeFactor <= 0.001)
        discard;

    // G-Buffer has no alpha blending, so a partial fade has to become a
    // keep-or-discard. The hard 0.3 threshold below is what this pass always
    // did, and it is exactly the "hard cutoff band" the issue names: every
    // plant in a layer crosses it at the same distance, so the far field ends
    // on a line that sweeps as the camera moves.
    //
    // With stochastic coverage authored on (issue #1237) the same fade is
    // resolved by DITHER instead: a plant at fade 0.4 keeps four tenths of its
    // pixels and dissolves. The dither is decorrelated per plant, so
    // neighbours do not dissolve in lockstep. Off, this is the 0.3 cut-off
    // unchanged — including for every scene authored before #1237, which is
    // why the switch exists rather than the new path simply replacing it.
    float alpha = texColor.a * fadeFactor * v_Fade;
    if (foliageStochasticCoverage(u_LodTransition0))
    {
        // THE FADE, not the alpha product. `texColor.a` is the leaf cutout and
        // it was already tested against v_AlphaCutoff above; feeding the
        // product here would dither the blade's own semi-transparent EDGE
        // pixels at every distance, turning a clean cutout into permanent
        // stipple on near-field foliage that is not fading at all. The fade is
        // the only part that needs resolving, because it is the only part the
        // G-Buffer cannot express.
        if (!foliageDensityKeep(fadeFactor * v_Fade, gl_FragCoord.xy, v_InstanceSeed))
            discard;
    }
    else if (alpha < 0.3)
    {
        discard;
    }

    // THE SURFACE, from the shared evaluation (issue #1234). Roughness used to
    // be a hard-coded 0.9 here and the normal the raw interpolated one — the
    // "hardcoded deferred surface attributes" the issue's first criterion
    // replaces. Both now come from oloFoliageSampleSurface, which the FORWARD
    // program calls with the same arguments, so the two paths cannot mean
    // different things by "this leaf".
    vec3 V = normalize(u_CameraPosition - v_WorldPos);
    OloFoliageSurface leaf = oloFoliageSampleSurface(derivatives, v_Normal, v_TexCoord, V, v_Color, texColor);

    // SNOW IN THE TREES (issue #2165), by the side of the leaf the eye sees and
    // before its normal map. Every foliage program makes this call.
    float snowLoad = oloFoliageSnowLoad(v_PlantPivot.xz + u_WindFlags.xz);
    float snowCover = oloFoliageSnowCover(snowLoad,
                                          oloFoliageFaceNormal(leaf.GeometricNormal, V), V, v_WorldPos - v_PlantPivot, leaf.SnowCatch, leaf.Normal);
    oloFoliageSnowApply(snowCover, snowLoad, leaf.Albedo, leaf.Normal, leaf.Roughness, leaf.Thickness);

    // Foliage is never metallic and carries no baked AO map.
    float metallic = 0.0;
    float ao = 1.0;

    o_GBufferAlbedo   = vec4(u_WindWeights.w > 0.5 ? vec3(0.0) : leaf.Albedo, metallic);
    o_GBufferNormal   = vec4(octEncodeGB(leaf.Normal), leaf.Roughness, ao);

    // Carry the leaf profile through deferred lighting.
    bool isLeaf = oloLeafEnabled();
    float flags = isLeaf
                      ? oloEncodeGBufferPbrFlagsEx(OLO_MATERIAL_KIND_FOLIAGE,
                                                   int(u_LeafIds.x + 0.5))
                      : 0.0;
    flags += oloEncodeGBufferWetShine(oloFoliageWetShine(snowCover));
    o_GBufferEmissive = vec4(u_WindWeights.w > 0.5 ? v_Color : vec3(0.0), u_WindWeights.w > 0.5 ? 1.0 : flags); // debug sets unlit bit 0; normal foliage is lit

    // Camera + wind-reprojection velocity. v_PrevWorldPos already includes the
    // prev-frame wind displacement (evaluated at u_PrevTime in the VS).
    vec4 clipCurr = u_ViewProjection     * vec4(v_WorldPos,     1.0);
    vec4 clipPrev = u_PrevViewProjection * vec4(v_PrevWorldPos, 1.0);
    vec2 ndcCurr = clipCurr.xy / clipCurr.w;
    vec2 ndcPrev = clipPrev.xy / clipPrev.w;
    // .b is this leaf's COVERAGE (#1256): the cutout alpha times the LOD
    // fade. A density LOD step moves this while the instance, primitive,
    // material and depth all stay put, which is precisely the change no
    // other history channel can see.
    o_GBufferVelocity = vec4(oloVelocityFromNdc(ndcCurr, ndcPrev), clamp(alpha, 0.0, 1.0), 0.0);

    o_GBufferEntityID = instances[v_InstanceIndex].EntityID;

    // RT5 — the baked-lightmap target, and the THICKNESS LANE (issue #1234).
    //
    // WHY HERE, AND WHY IT IS SAFE. The transmission lobe needs one per-pixel
    // scalar in the deferred path and the G-Buffer had no spare channel: RT0.a
    // is metallic, RT1.zw are roughness and AO, RT2.rgb is emission that ten
    // ReSTIR shaders read. RT5 is different — its ALPHA is a coverage flag, and
    // every reader of the target already gates on it (there are exactly two:
    // DeferredLighting.glsl and DeferredLighting_MSAA.glsl). Foliage has always
    // written coverage 0 here, so putting thickness in .r and leaving .a at 0
    // changes NOTHING for any existing reader, on any pixel, in any mode: a
    // coverage-0 pixel's rgb is already ignored. The foliage-kind test in the
    // lighting pass is what turns it back into a number.
    //
    // 0 when this layer is not a leaf material, so the lane means "does not
    // transmit" rather than "uninitialised".
    o_GBufferBakedGI = vec4(isLeaf ? leaf.Thickness : 0.0, 0.0, 0.0, 0.0);
}
