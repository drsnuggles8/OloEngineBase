// =============================================================================
// Foliage_Impostor.glsl — octahedral impostor card for distant foliage (issue
// #433), FORWARD variant. Replaces the flat Y-rotated billboard with a fully
// camera-facing card that samples a baked octahedral atlas (albedo +
// object-normal + depth), blending the 3 lattice frames around the current view
// direction (no slice pop), applying single-step depth parallax (kills the
// flat-card look), and relighting from the baked object normal. A
// distance-driven detail ramp across [ImpostorStart, ImpostorStart+Band] fades
// parallax + cross-frame blend in with range so there is no visible transition.
// Forward pass: composites into SceneColor after opaque.
//
// The card's placement (vertex stage) and its atlas sampling + discard rule
// (fragment body) live in shared includes with the deferred sibling,
// Foliage_Impostor_GBuffer.glsl (#1225): the two paths must place and sample
// the same card or it jumps at the Forward/Deferred seam. This file owns only
// its OUTPUT — the self-relight and SceneColor write.
// =============================================================================

#type vertex
#version 460 core

// THE GLSL TEXT ROUTE ON OPENGL (#1533): this program reaches a GL driver as
// SPIRV-Cross GLSL text, not glShaderBinary SPIR-V, because NVIDIA's GLSL front
// end runs the lawn and the terrain several times faster than its SPIR-V
// ingestion. Vulkan is unaffected. docs/agent-rules/gl-shader-route.md.
#define OLO_GL_GLSL_ROUTE 1

// Nothing in this fragment stage reads the instance index — declare no
// varying for it (a written-but-unconsumed output is a per-pipeline Vulkan
// validation interface warning). The deferred sibling omits this define.
#define OLO_INSTANCE_NO_FORWARD 1
#include "include/FoliageImpostorVertexStage.glsl"

#type fragment
#version 460 core

layout(location = 0) out vec4 FragColor;
// Scene attachment 1: whose pixel this is (PlantEntityID.h). Without it a leaf kept
// the ID of whatever stood behind it, or an undefined one (#2282).
layout(location = 1) out int o_EntityID;
// Scene attachment 2: the octahedral view normal, the same value
// Foliage_Impostor_DepthNormal.glsl writes in the forward prepass, so a forward
// colour draw never leaves this output undefined (#1840).
layout(location = 2) out vec2 o_ViewNormal;
layout(location = 3) out vec4 o_Velocity;
// Scene FB RT4: the diffuse half of a SKIN pixel's lighting, for the screen-space
// diffusion pass (issue #1241). This surface never shades skin, so it writes the
// "no diffusion here" code -- but it must WRITE it: an MRT output a shader leaves
// alone is undefined, not zero, and SkinDiffusion.glsl would blur the garbage
// into scene colour. See include/PBRCommon.glsl, "THE DIFFUSION HAND-OFF".
layout(location = 4) out vec4 o_SkinDiffuse;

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

// PBRCommon first — LightData, MAX_LIGHTS and the BRDF come from it, and the
// light block below is declared in terms of its LightData struct.
#include "include/PBRCommon.glsl"
// The ambient ladder (issue #1336) — the SAME function the mesh shaders and the
// deferred pass shade with. Forward foliage used to take the irradiance cube or
// the flat fill only, with no probe volume and no reflection probes, while the
// deferred pass lit the same leaves through the whole ladder.
#define OLO_REFLECTION_PROBE_SAMPLERS
#include "include/ReflectionProbes.glsl"
#include "include/LightProbeSampling.glsl"
#define OLO_AMBIENT_LADDER_EXPLICIT_CONTROLS
#include "include/AmbientLadder.glsl"
#include "include/VirtualShadowSampling.glsl"
#include "include/AtmosphereShading.glsl"
// Screen-space AO for the ambient term (issues #1452, #1474). Foliage is in the
// forward depth-normal prepass (FoliagePrepassPass), so the AO buffer at a
// leaf's pixel is the leaf's own occlusion.
#include "include/ForwardScreenSpaceAO.glsl"
// The vegetation material's LOBE half (issue #1234). No sampling half: an
// impostor has no leaf maps — its atlas baked them in — so it takes the lobe
// parameters and a constant thickness from the UBO, exactly as its deferred
// sibling does.
#include "include/FoliageSurface.glsl"
#include "include/ViewNormalOutput.glsl"

// Multi-Light UBO (binding 5) — THE FULL BLOCK, matching PBR_MultiLight.glsl and
// Foliage_Instance.glsl. It used to be a four-int header plus Light[0]: a
// truncated view of the same buffer that made the other 255 lights unreachable
// on the impostor card while the near-field card could see them, which is a
// per-distance divergence #1234's third and fourth criteria both rule out.
layout(std140, binding = 5) uniform MultiLightBuffer {
    int u_LightCount;
    int u_MaxLights;
    int u_ShadowCasterCount;
    int u_DirectionalLightCount;
    LightData u_Lights[MAX_LIGHTS];
};

// Shadow UBO (binding 6) — declared exactly as PBR_MultiLight.glsl declares it.
layout(std140, binding = 6) uniform ShadowData {
    mat4 u_DirectionalLightSpaceMatrices[4];
    vec4 u_CascadePlaneDistances;
    vec4 u_ShadowParams;
    mat4 u_AtlasEntryMatrices[48];
    vec4 u_AtlasEntryScaleOffset[48];
    int u_DirectionalShadowEnabled;
    int u_AtlasEntryCount;
    int u_ShadowMapResolution;
    int u_AtlasResolution;
    int u_CascadeDebugEnabled;
    int u_SoftShadowMode;
    float u_AtlasDepthBiasTexels;
    float u_ShadowNormalBiasTexels; // cascades' normal offset, in TEXELS of the cascade sampled (#2215)
};

#ifdef OLO_BINDLESS
#define u_ShadowMapCSM OLO_HEAP_TEX_2D_ARRAY_SHADOW(8)
#define u_ShadowAtlas OLO_HEAP_TEX_2D_ARRAY_SHADOW(13)
#define u_ShadowMapCSMRaw OLO_HEAP_TEX_2D_ARRAY(33)
#define u_ShadowAtlasRaw OLO_HEAP_TEX_2D_ARRAY(34)
#define u_IrradianceMap OLO_HEAP_TEX_CUBE(10)  // TEX_USER_0
#define u_PrefilterMap OLO_HEAP_TEX_CUBE(11)   // TEX_USER_1
#define u_BRDFLutMap OLO_HEAP_TEX_2D(12)       // TEX_USER_2
#else
layout(binding = 8) uniform sampler2DArrayShadow u_ShadowMapCSM;  // TEX_SHADOW
layout(binding = 13) uniform sampler2DArrayShadow u_ShadowAtlas;  // TEX_SHADOW_ATLAS
layout(binding = 33) uniform sampler2DArray u_ShadowMapCSMRaw;    // TEX_SHADOW_CSM_RAW
layout(binding = 34) uniform sampler2DArray u_ShadowAtlasRaw;     // TEX_SHADOW_ATLAS_RAW
layout(binding = 10) uniform samplerCube u_IrradianceMap;  // TEX_USER_0
layout(binding = 11) uniform samplerCube u_PrefilterMap;   // TEX_USER_1
layout(binding = 12) uniform sampler2D u_BRDFLutMap;       // TEX_USER_2
#endif

// The main view's dither moves with the frame under a temporal resolve
// (#1533); see OLO_FOLIAGE_DITHER_FRAME in FoliageInstanceGeometry.glsl.
#define OLO_FOLIAGE_DITHER_FRAME u_FoliageDitherFrame
#include "include/FoliageParams.glsl"

// Foliage draws opaque alpha-tested (blending OFF) in Forward as in Deferred,
// so distance and density fades dissolve stochastically identically across all
// paths (matching Foliage_Impostor_DepthNormal.glsl and Foliage_Impostor_GBuffer.glsl).
#include "include/FoliageImpostorSampling.glsl"
#include "include/FoliageSnow.glsl"
#include "include/InstanceBlock_Single.glsl"

void main()
{
    o_EntityID = instances[0].EntityID; // one record per layer draw

    ImpostorSample card = SampleImpostorCard();
    card.Albedo *= v_InstanceTint;
    if (u_WindWeights.w > 0.5) card.Albedo = vec3(v_WindDisplacement, 0.0, 1.0);

    // Relight from the baked object-space normal (dynamic sun direction),
    // through the SAME evaluation the near-field card and the authored mesh use
    // (issue #1234): the full light loop, real shadows, image-based ambient and
    // the two-sided transmission lobe. The `* 0.5` back-face hack this replaced
    // was the impostor's own private idea of two-sidedness, and the near card
    // had a different one.
    vec3 geometricN = normalize(rotateY(card.LocalNormal, v_Rotation));
    vec3 V = normalize(u_CameraPosition - v_CardWorld);
    // The one shared rule for which way a leaf faces. Same function, same
    // argument order, same answer as the instance shaders.
    vec3 N = oloFoliageFaceNormal(geometricN, V);
    o_ViewNormal = oloForwardViewNormalOutput(u_View, N);

    const float metallic = 0.0;
    const float ao = 1.0;
    float roughness = clamp(u_LeafSurface.x, 0.02, 1.0);

    bool isLeaf = u_LeafTransmit.w > 0.0;
    vec3 leafTint = u_LeafTransmit.rgb; // ALREADY tint * strength
    // Constant across the card — an impostor atlas has no thickness channel;
    // see Foliage_Impostor_GBuffer.glsl for why that is the representation's
    // property rather than a gap.
    float leafThickness = isLeaf ? clamp(u_LeafSurface.z, 0.0, 1.0) : 0.0;

    // Snow, by the call the near tree makes (issue #2165): the atlas normal, turned
    // to the viewer, is the side the eye sees.
    // Neither snow nor shade while the wind is shown as a colour, as in the G-Buffer twin.
    bool windShown = u_WindWeights.w > 0.5;
    float snowLoad = windShown ? 0.0 : oloFoliageSnowLoad(v_PivotWorld.xz + u_WindFlags.xz);
    float snowCover = oloFoliageSnowCoverSpread(snowLoad, N, card.NormalLength, V, oloImpostorRestPoint() - v_PivotWorld);
    vec2 foot = v_PivotWorld.xz + u_WindFlags.xz;
    if (!oloFoliageSnowOnStone())
        snowCover = oloImpostorCrownSnow(snowCover, oloFoliageSnowLump(oloImpostorRestPoint() - v_PivotWorld, foot),
                                     oloFoliageSnowNoise(vec3(foot.x, 3.7, foot.y) * 0.9));
    if (!windShown)
    {
        oloFoliageSnowApply(snowCover, snowLoad, card.Albedo, N, roughness, leafThickness);
        if (!oloFoliageSnowOnStone())
            card.Albedo *= oloImpostorCrownShade(snowLoad);
        // Weather response (issue #633), as the deferred path gives it to foliage too.
        atmosphereApplyWetness(card.Albedo, roughness, N, oloFoliageWetShine(snowCover));
    }

    float viewDepth = (u_View * vec4(v_CardWorld, 1.0)).z;

    OloSurfaceLighting Lo = oloSurfaceLightingZero();
    vec3 transmitted = vec3(0.0);

    float sunVisibility = atmosphereSunVisibility(v_CardWorld);
    int lightCount = min(u_LightCount, MAX_LIGHTS);
    // The closure's per-pixel terms, once, before the loop (issue #997).
    ClosureV2Surface closureSurface = closureV2PrepareSurface(N, V, card.Albedo, metallic, roughness);
    for (int i = 0; i < lightCount; ++i)
    {
        int lightType = int(u_Lights[i].position.w);

        vec3 L;
        vec3 radiance;
        bool hasDirection = oloLightSample(u_Lights[i], v_CardWorld, L, radiance);

        // ONE visibility factor, biased along the LIT-SIDE normal, serving both
        // lobes — see oloFoliageShadowNormal.
        vec3 Ns = hasDirection ? oloFoliageShadowNormal(N, L) : N;
        // Clouds and mountains first (issue #2173): the deferred path takes both from
        // the lighting pass, so a tree must not stay lit where its slope lies in the shade.
        float shadow = lightType == DIRECTIONAL_LIGHT ? sunVisibility : 1.0;

        // The cascades (and VSM's clip map) are the FIRST directional light's:
        // Scene.cpp builds them for UBO index 0 only. A second directional light
        // is unshadowed here rather than shadowed by the first one's map.
        if (lightType == DIRECTIONAL_LIGHT && i == 0 && u_DirectionalShadowEnabled != 0)
        {
            if (VSM_ENABLED != 0)
            {
                shadow *= vsmShadowFactor(v_CardWorld, Ns);
            }
            else
            {
                shadow *= calculateCascadedShadowFactorCSM(
                    u_ShadowMapCSM, u_ShadowMapCSMRaw, v_CardWorld, Ns, viewDepth,
                    u_DirectionalLightSpaceMatrices, u_CascadePlaneDistances,
                    u_ShadowParams, u_ShadowNormalBiasTexels, u_ShadowMapResolution, u_SoftShadowMode);
            }
        }
        else if (lightType == SPOT_LIGHT)
        {
            int atlasEntry = int(u_Lights[i].direction.w);
            float localShadow;
            if (vsmLocalShadow(v_CardWorld, Ns, atlasEntry, false, localShadow))
            {
                shadow = localShadow;
            }
            else if (atlasEntry >= 0 && atlasEntry < u_AtlasEntryCount)
            {
                shadow = calculateAtlasEntryShadow(
                    v_CardWorld, Ns, u_AtlasEntryMatrices[atlasEntry], u_AtlasEntryScaleOffset[atlasEntry],
                    u_ShadowAtlas, u_ShadowAtlasRaw, u_AtlasDepthBiasTexels, u_AtlasResolution,
                    u_SoftShadowMode, u_ShadowParams.z);
            }
        }
        else if (lightType == POINT_LIGHT || lightType == SPHERE_AREA_LIGHT)
        {
            int baseEntry = int(u_Lights[i].direction.w);
            float localShadow;
            if (vsmLocalShadow(v_CardWorld, Ns, baseEntry, true, localShadow))
            {
                shadow = localShadow;
            }
            else if (baseEntry >= 0 && baseEntry + 5 < u_AtlasEntryCount)
            {
                int entry = baseEntry + atlasCubeFace(v_CardWorld - u_Lights[i].position.xyz);
                shadow = calculateAtlasEntryShadow(
                    v_CardWorld, Ns, u_AtlasEntryMatrices[entry], u_AtlasEntryScaleOffset[entry],
                    u_ShadowAtlas, u_ShadowAtlasRaw, u_AtlasDepthBiasTexels, u_AtlasResolution,
                    0, u_ShadowParams.z);
            }
        }

        OloSurfaceLighting contrib = calculateLightContributionSplitPrepared(
            u_Lights[i], closureSurface, N, V, v_CardWorld);
        // The primary sun's full visibility, for the lighting tap (#1526).
        if (i == 0 && lightType == DIRECTIONAL_LIGHT)
            oloRecordLightingTapShadow(shadow);
        Lo = oloSurfaceLightingAdd(Lo, oloSurfaceLightingScale(contrib, vec3(shadow)));

        if (isLeaf && hasDirection)
        {
            transmitted += oloFoliageTransmissionDirect(N, V, L, radiance, shadow, leafThickness,
                                                        leafTint, u_LeafLobe);
        }
    }

    // Same IBL-bound test and same fallback as Foliage_Instance.glsl — see the
    // comment there for why a typed-null cubemap read as black is not an
    // acceptable substitute for "there is no environment".
    // THE LADDER (issue #1336): u_LeafIds.y says whether the global IBL trio is
    // bound, .z is its intensity and .w is the probe switch — the same three
    // controls DeferredLightingPass shades foliage with. Unbound IBL falls
    // through to the flat fill inside the ladder, as it always did here.
    bool foliageEnableIBL = u_LeafIds.y > 0.5;
    vec3 foliageR = reflect(-V, N);
    vec3 prefilteredColor = vec3(0.0);
    if (foliageEnableIBL)
    {
        prefilteredColor = textureLod(u_PrefilterMap, foliageR, roughness * MAX_REFLECTION_LOD).rgb;
        float probeViewDepth = -(u_View * vec4(v_CardWorld, 1.0)).z;
        vec4 probeSpecular =
            oloSampleReflectionProbes(v_CardWorld, N, foliageR, roughness * MAX_REFLECTION_LOD, probeViewDepth);
        prefilteredColor = mix(prefilteredColor, probeSpecular.rgb, probeSpecular.a);
    }
    OloSurfaceLighting ambientSplit = evaluateAmbientLadderSplitEx(
        vec4(0.0), v_CardWorld, N, V, card.Albedo, metallic, roughness, u_IrradianceMap, u_BRDFLutMap, prefilteredColor,
        foliageEnableIBL, u_LeafIds.w > 0.5, u_LeafIds.z);

    if (isLeaf && u_LeafIds.y > 0.5)
    {
        transmitted += oloFoliageTransmissionAmbient(
            leafThickness, leafTint, texture(u_IrradianceMap, -N).rgb * u_LeafIds.z, u_LeafLobe);
    }

    // Screen-space AO on the ambient term only, as DeferredLighting applies it
    // to the G-Buffer twin (oloComposeReflectedLighting), with direct light and
    // both halves of the transmission untouched (issue #1474).
    float ambientVisibility = oloAmbientVisibility(ao, oloForwardScreenSpaceAO(gl_FragCoord.xy));
    OloSurfaceLighting seenAmbient = OloSurfaceLighting(ambientSplit.Diffuse * oloBouncedVisibility(ambientVisibility, card.Albedo),
                                                        ambientSplit.Specular * ambientVisibility);
    vec3 litColor = oloSurfaceLightingSum(seenAmbient) + oloSurfaceLightingSum(Lo) + transmitted;
    // The lighting tap's terms (issue #1526): this shader composes its own sum,
    // so it records the partition from its halves (transmission is the
    // remainder) and swaps the tapped term in at the output below.
    oloRecordLightingTapTerms(Lo.Diffuse, Lo.Specular, seenAmbient.Diffuse, seenAmbient.Specular, transmitted);

    // Foliage blends are OFF (opaque alpha-tested), so this alpha is never
    // seen; the visible fade is the discard SampleImpostorCard applies.
    FragColor = vec4(u_WindWeights.w > 0.5 ? card.Albedo : oloLightingTapOutput(litColor, u_LightingTap),
                     card.Coverage * card.DistFade);

    // Camera-motion velocity (impostor has no per-instance prev history).
    vec4 clipCurr = u_ViewProjection * vec4(v_CardWorld, 1.0);
    vec4 clipPrev = u_PrevViewProjection * vec4(v_PrevCardWorld, 1.0);
    vec2 ndcCurr = clipCurr.xy / clipCurr.w;
    vec2 ndcPrev = clipPrev.xy / clipPrev.w;
    // .b is the card's blended atlas coverage times its distance fade
    // (#1256) — the same quantity this program already uses as its output
    // alpha, and the same one Foliage_Impostor_GBuffer.glsl writes.
    o_Velocity = vec4(oloVelocityFromNdc(ndcCurr, ndcPrev),
                      clamp(card.Coverage * card.DistFade, 0.0, 1.0), 0.0);
    o_SkinDiffuse = vec4(0.0); // not skin -- see the declaration above (#1241)
}
