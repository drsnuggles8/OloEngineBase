// OLO_NORMAL_MAP_TBN_EXEMPT: terrain is not an imported-mesh material. Its normals come from a
// splat/triplanar blend of a sampler2DArray over an ANALYTIC tangent frame (here: the exact
// axis-aligned face normal of a cubic voxel), not from screen-space UV derivatives. PBRCommon's
// derivative TBN neither applies nor is shared with it. See RenderPathDrift.
// =============================================================================
// Terrain_VoxelGreedy.glsl - Packed-quad voxel PBR shader (issue #727)
//
// Instanced sibling of Terrain_Voxel.glsl. Where that shader draws a marching-
// cubes triangle soup, this one draws ONE shared unit quad instanced once per
// merged greedy quad and rebuilds the corners here from an 8-byte per-instance
// record. Geometry decode lives in include/VoxelQuadUnpack.glsl, which mirrors
// Terrain/Voxel/VoxelQuad.h.
// =============================================================================

#type vertex
#version 460 core

#include "include/VoxelQuadUnpack.glsl"

#ifdef OLO_VULKAN
// #691 (ADR 0011 §5, amendment (76)): two-stream vertex pull, same
// shape as Foliage_Instance.glsl. Stream 0 on binding 57 is the 8-byte shared
// unit quad {vec2 corner}; stream 1 on binding 63 is the per-chunk 8-byte
// instance VB {uint geometry, uint material}, indexed by gl_InstanceIndex.
// Declared as uint[] rather than float[] because the instance stream is
// integer data — the pull binding only carries a device address, so the
// element type is the shader's to choose. The GL attribute branch is untouched.
layout(std430, binding = 57) readonly buffer OloVertexPull
{
    float v[];
} b_Vertices;
layout(std430, binding = 63) readonly buffer OloInstancePull
{
    uint v[];
} b_Instances;
#define OLO_PULLED_VERTEX 1
#else
layout(location = 0) in vec2 a_Corner;       // shared unit quad, (u, v) in [0,1]
layout(location = 1) in int  a_QuadGeometry; // packed geometry word (28 bits used, always >= 0)
layout(location = 2) in int  a_QuadMaterial; // packed material word
#endif

// Camera UBO (binding 0)
// The shared camera block (include/CameraCommon.glsl), identical in every
// stage of every program that includes this — GL links a program only if
// its stages agree on the block — and carrying the forward screen-space AO
// lane (issue #1452).
#include "include/CameraCommon.glsl"

// Model UBO (binding 3 → InstanceBuffer SSBO). gl_InstanceIndex here is the
// QUAD index, not an InstanceData index — the chunk uploads exactly one
// InstanceData entry (its terrain transform * chunk placement), so indexing
// InstanceData by it would read past a 224-byte upload. Same contract, and the
// same past device-loss, as foliage.
#define OLO_INSTANCE_SINGLE 1
#include "include/InstanceBlock_Vertex.glsl"

layout(location = 0) out vec3 v_WorldPos;
layout(location = 1) out vec3 v_Normal;
layout(location = 2) flat out uint v_Material;

void main()
{
#ifdef OLO_PULLED_VERTEX
    int cornerBase = gl_VertexIndex * 2;
    vec2 a_Corner = vec2(b_Vertices.v[cornerBase + 0], b_Vertices.v[cornerBase + 1]);
    int instanceBase = gl_InstanceIndex * 2;
    uint geometryWord = b_Instances.v[instanceBase + 0];
    uint materialWord = b_Instances.v[instanceBase + 1];
#else
    uint geometryWord = uint(a_QuadGeometry);
    uint materialWord = uint(a_QuadMaterial);
#endif
    OLO_INSTANCE_FORWARD();

    OloVoxelQuad quad = oloUnpackVoxelQuad(geometryWord, materialWord);
    // Chunk-local VOXEL units — the chunk origin and voxel size ride the instance Transform,
    // which is what keeps the per-quad record down to 32 bits.
    vec3 localPos = oloVoxelQuadCorner(quad, a_Corner);

    vec4 worldPos = instances[0].Transform * vec4(localPos, 1.0);
    v_WorldPos = worldPos.xyz;
    v_Normal = normalize(mat3(instances[0].Normal) * quad.Normal);
    v_Material = quad.Material;
    gl_Position = u_ViewProjection * worldPos;
}

#type fragment
#version 460 core

#include "include/PBRCommon.glsl"
#include "include/AtmosphereShading.glsl"
#include "include/VirtualShadowSampling.glsl"
#include "include/VoxelQuadUnpack.glsl"

// Camera UBO (binding 0)
// The shared camera block (include/CameraCommon.glsl), identical in every
// stage of every program that includes this — GL links a program only if
// its stages agree on the block — and carrying the forward screen-space AO
// lane (issue #1452).
#include "include/CameraCommon.glsl"

// Multi-Light UBO (binding 5)
layout(std140, binding = 5) uniform MultiLightBuffer {
    int u_LightCount;
    int u_MaxLights;
    int u_ShadowCasterCount;
    int u_DirectionalLightCount;
    LightData u_Lights[MAX_LIGHTS];
};

// Shadow UBO (binding 6)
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
    float u_AtlasDepthBiasTexels; // local-light atlas depth bias, in TEXELS of the entry's tile (#1533)
    float u_ShadowNormalBiasTexels; // cascades' normal offset, in TEXELS of the cascade sampled (#2215)
};

// Model UBO (binding 3)
#include "include/InstanceBlock.glsl"

// Terrain UBO (binding 10)
#include "include/TerrainParamsBlock.glsl"
#include "include/TerrainVoxelTiling.glsl"

#include "include/BindlessHeap.glsl"
#ifdef OLO_BINDLESS
#define u_ShadowMapCSM OLO_HEAP_TEX_2D_ARRAY_SHADOW(8)  // TEX_SHADOW
#define u_ShadowAtlas OLO_HEAP_TEX_2D_ARRAY_SHADOW(13)  // TEX_SHADOW_ATLAS
#else
layout(binding = 8) uniform sampler2DArrayShadow u_ShadowMapCSM;
layout(binding = 13) uniform sampler2DArrayShadow u_ShadowAtlas;
#endif
#ifdef OLO_BINDLESS
#define u_ShadowMapCSMRaw OLO_HEAP_TEX_2D_ARRAY(33)  // TEX_SHADOW_CSM_RAW
#define u_ShadowAtlasRaw OLO_HEAP_TEX_2D_ARRAY(34)  // TEX_SHADOW_ATLAS_RAW
#else
layout(binding = 33) uniform sampler2DArray u_ShadowMapCSMRaw;
layout(binding = 34) uniform sampler2DArray u_ShadowAtlasRaw;
#endif

#ifdef OLO_BINDLESS
#define u_IrradianceMap OLO_HEAP_TEX_CUBE(10)  // TEX_USER_0
#define u_PrefilterMap OLO_HEAP_TEX_CUBE(11)  // TEX_USER_1
#define u_BRDFLutMap OLO_HEAP_TEX_2D(12)  // TEX_USER_2
#else
layout(binding = 10) uniform samplerCube u_IrradianceMap;
layout(binding = 11) uniform samplerCube u_PrefilterMap;
layout(binding = 12) uniform sampler2D u_BRDFLutMap;
#endif

#ifdef OLO_BINDLESS
#define u_TerrainAlbedoArray OLO_HEAP_TEX_2D_ARRAY(25)  // TEX_TERRAIN_ALBEDO_ARRAY
#define u_TerrainNormalArray OLO_HEAP_TEX_2D_ARRAY(26)  // TEX_TERRAIN_NORMAL_ARRAY
#define u_TerrainARMArray OLO_HEAP_TEX_2D_ARRAY(27)  // TEX_TERRAIN_ARM_ARRAY
#else
layout(binding = 25) uniform sampler2DArray u_TerrainAlbedoArray;
layout(binding = 26) uniform sampler2DArray u_TerrainNormalArray;
layout(binding = 27) uniform sampler2DArray u_TerrainARMArray;
#endif

// The ambient ladder (issue #1336) — see Terrain_PBR.glsl; controls from the
// terrain UBO's AmbientLadder lane, which DrawVoxelMesh now uploads.
#define OLO_REFLECTION_PROBE_SAMPLERS
#include "include/ReflectionProbes.glsl"
#include "include/LightProbeSampling.glsl"
#define OLO_AMBIENT_LADDER_EXPLICIT_CONTROLS
#include "include/AmbientLadder.glsl"
// Screen-space AO for the ambient term (issue #1452).
#include "include/ForwardScreenSpaceAO.glsl"

layout(location = 0) in vec3 v_WorldPos;
layout(location = 1) in vec3 v_Normal;
layout(location = 2) flat in uint v_Material;

layout(location = 0) out vec4 o_Color;
layout(location = 1) out int o_EntityID;
layout(location = 2) out vec2 o_ViewNormal;
layout(location = 3) out vec4 o_Velocity;
// Scene FB RT4: the diffuse half of a SKIN pixel's lighting, for the screen-space
// diffusion pass (issue #1241). This surface never shades skin, so it writes the
// "no diffusion here" code -- but it must WRITE it: an MRT output a shader leaves
// alone is undefined, not zero, and SkinDiffusion.glsl would blur the garbage
// into scene colour. See include/PBRCommon.glsl, "THE DIFFUSION HAND-OFF".
layout(location = 4) out vec4 o_SkinDiffuse;

vec2 octEncode(vec3 n)
{
    n /= (abs(n.x) + abs(n.y) + abs(n.z));
    if (n.z < 0.0)
        n.xy = (1.0 - abs(n.yx)) * vec2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    return n.xy;
}

// The material index doubles as the terrain texture-array layer. Clamped to the
// 8 layers the TerrainParams tiling vectors describe, so a material index a
// scene invented cannot sample outside the array.
float voxelLayerIndex()
{
    return float(min(v_Material, 7u));
}

// Repeats per metre along world (X, Z): include/TerrainVoxelTiling.glsl.
vec2 voxelLayerTiling()
{
    uint layer = min(v_Material, 7u);
    return oloTerrainVoxelTiling((layer < 4u) ? u_LayerTilingScales0[layer] : u_LayerTilingScales1[layer - 4u]);
}

void main()
{
    vec3 N = normalize(v_Normal);
    float triplanarSharpness = max(u_TerrainParams.w, 4.0);

    vec3 absNormal = abs(N);
    vec3 triWeights = pow(absNormal, vec3(triplanarSharpness));
    triWeights /= (triWeights.x + triWeights.y + triWeights.z + 0.0001);

    vec2 tiling = voxelLayerTiling();
    float layer = voxelLayerIndex();

    // Camera-relative (issue #429): triplanar tiling is world-anchored.
    vec3 wpTri = v_WorldPos + u_RenderOrigin;
    vec4 albedoX = texture(u_TerrainAlbedoArray, vec3(wpTri.yz * tiling.y, layer));
    vec4 albedoY = texture(u_TerrainAlbedoArray, vec3(wpTri.xz * tiling, layer));
    vec4 albedoZ = texture(u_TerrainAlbedoArray, vec3(wpTri.xy * tiling.x, layer));
    vec3 albedo = (albedoX.rgb * triWeights.x + albedoY.rgb * triWeights.y + albedoZ.rgb * triWeights.z);

    vec4 armX = texture(u_TerrainARMArray, vec3(wpTri.yz * tiling.y, layer));
    vec4 armY = texture(u_TerrainARMArray, vec3(wpTri.xz * tiling, layer));
    vec4 armZ = texture(u_TerrainARMArray, vec3(wpTri.xy * tiling.x, layer));
    vec4 arm = armX * triWeights.x + armY * triWeights.y + armZ * triWeights.z;

    float ao = arm.r;
    float roughness = arm.g;
    float metallic = arm.b;

    // Blend the normal map in 0..1 texel space and decode AFTERWARDS, so an
    // unbound / empty terrain normal array is detectable.
    //
    // Decoding first is a trap: an unbound sampler reads solid black, and
    // `black * 2 - 1` is (-1,-1,-1) — a unit-length vector indistinguishable
    // from a legitimate perturbation. Feeding that through the TBN rotates the
    // face normal ~55 degrees off true, so most faces end up pointing away from
    // the sun and the whole mesh renders black while the geometry, the
    // materials and the lighting are all provably fine. A cubic voxel face
    // normal is EXACT and analytic; perturbing it with garbage is strictly
    // worse than leaving it alone.
    vec3 packedNormal = texture(u_TerrainNormalArray, vec3(wpTri.yz * tiling.y, layer)).rgb * triWeights.x
                      + texture(u_TerrainNormalArray, vec3(wpTri.xz * tiling, layer)).rgb * triWeights.y
                      + texture(u_TerrainNormalArray, vec3(wpTri.xy * tiling.x, layer)).rgb * triWeights.z;

    if (dot(packedNormal, packedNormal) > 1e-5)
    {
        vec3 triNormal = normalize(packedNormal * 2.0 - 1.0);

        // Pick the reference axis BEFORE crossing, rather than crossing and
        // testing the result.
        //
        // N here is an EXACT axis-aligned face normal, so cross(N, (0,0,1)) is
        // the zero vector for every +/-Z quad - a third of the mesh - and
        // normalize(0) is NaN. The usual `if (length(T) < 0.001)` rescue cannot
        // fire on that, because every comparison against NaN is false, so the
        // fallback axis is dead code and the NaN propagates into the lit normal
        // (and, in the deferred variant, into the G-Buffer). Terrain_Voxel.glsl
        // gets away with the same lines only because an exactly-axis-aligned
        // normal is measure-zero on a marching-cubes isosurface; on cubic
        // voxels it is the common case.
        vec3 reference = (abs(N.z) < 0.99) ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
        vec3 T = normalize(cross(N, reference));
        vec3 B = cross(N, T);
        N = normalize(mat3(T, B, N) * triNormal);
    }

    // No texture arrays bound → the per-material fallback palette, so a scene
    // with no terrain layer textures still shows its strata.
    if (albedo == vec3(0.0))
    {
        albedo = oloVoxelFallbackAlbedo(v_Material);
        roughness = 0.9;
        metallic = 0.0;
        ao = 1.0;
    }

    vec3 V = normalize(u_CameraPosition - v_WorldPos);

    atmosphereApplyWetness(albedo, roughness, N, OLO_WET_SHINE_ROCK);
    float sunVisibility = atmosphereSunVisibility(v_WorldPos);

    vec3 Lo = vec3(0.0);
    // The lighting tap (issue #1526) needs the diffuse half of the direct sum,
    // tracked beside it; `Lo` is the same expression it always was.
    vec3 LoDiffuse = vec3(0.0);
    // The closure's per-pixel terms, once, before the loop (issue #997).
    ClosureV2Surface closureSurface = closureV2PrepareSurface(N, V, albedo, metallic, roughness);
    for (int i = 0; i < min(u_LightCount, MAX_LIGHTS); ++i)
    {
        // calculateLightContribution is the sum of this split, evaluated once.
        OloSurfaceLighting lightSplit = calculateLightContributionSplitPrepared(u_Lights[i], closureSurface,
                                                                                N, V, v_WorldPos);
        vec3 lightContrib = oloSurfaceLightingSum(lightSplit);
        float lightVisibility = 1.0;

        int lightType = int(u_Lights[i].position.w);
        if (lightType == DIRECTIONAL_LIGHT)
        {
            lightContrib *= sunVisibility;
            lightVisibility *= sunVisibility;
        }
        // The cascades (and VSM's clip map) are the FIRST directional light's:
        // Scene.cpp builds them for UBO index 0 only. A second directional light
        // is unshadowed here rather than shadowed by the first one's map.
        if (lightType == DIRECTIONAL_LIGHT && i == 0 && u_DirectionalShadowEnabled != 0)
        {
            vec4 viewSpacePos = u_View * vec4(v_WorldPos, 1.0);
            float viewDepth = viewSpacePos.z;

            float shadow;
            if (VSM_ENABLED != 0)
                shadow = vsmShadowFactor(v_WorldPos, N);
            else
            {
                shadow = calculateCascadedShadowFactorCSM(
                u_ShadowMapCSM,
                u_ShadowMapCSMRaw,
                v_WorldPos,
                N,
                viewDepth,
                u_DirectionalLightSpaceMatrices,
                u_CascadePlaneDistances,
                u_ShadowParams, u_ShadowNormalBiasTexels,
                u_ShadowMapResolution,
                u_SoftShadowMode
            );
            }
            lightContrib *= shadow;
            lightVisibility *= shadow;
        }
        else if (lightType == SPOT_LIGHT)
        {
            // Spot shadows come from the light's shadow-atlas entry (issue
            // #435); direction.w carries the entry index (-1 = none).
            int atlasEntry = int(u_Lights[i].direction.w);
            float localShadow;
            if (vsmLocalShadow(v_WorldPos, N, atlasEntry, false, localShadow))
            {
                lightContrib *= localShadow;
                lightVisibility *= localShadow;
            }
            else if (atlasEntry >= 0 && atlasEntry < u_AtlasEntryCount)
            {
                float shadow = calculateAtlasEntryShadow(
                    v_WorldPos,
                    N,
                    u_AtlasEntryMatrices[atlasEntry],
                    u_AtlasEntryScaleOffset[atlasEntry],
                    u_ShadowAtlas,
                    u_ShadowAtlasRaw,
                    u_AtlasDepthBiasTexels,
                    u_AtlasResolution,
                    u_SoftShadowMode,
                    u_ShadowParams.z
                );
                lightContrib *= shadow;
                lightVisibility *= shadow;
            }
        }
        else if (lightType == POINT_LIGHT || lightType == SPHERE_AREA_LIGHT)
        {
            // Sphere area lights shadow from the emitter centre (the
            // representative point), so both types share the point path:
            // direction.w carries the BASE atlas entry of the 6 face tiles.
            int baseEntry = int(u_Lights[i].direction.w);
            float localShadow;
            if (vsmLocalShadow(v_WorldPos, N, baseEntry, true, localShadow))
            {
                lightContrib *= localShadow;
                lightVisibility *= localShadow;
            }
            else if (baseEntry >= 0 && baseEntry + 5 < u_AtlasEntryCount)
            {
                vec3 lightPos = u_Lights[i].position.xyz;
                int entry = baseEntry + atlasCubeFace(v_WorldPos - lightPos);
                float shadow = calculateAtlasEntryShadow(
                    v_WorldPos,
                    N,
                    u_AtlasEntryMatrices[entry],
                    u_AtlasEntryScaleOffset[entry],
                    u_ShadowAtlas,
                    u_ShadowAtlasRaw,
                    u_AtlasDepthBiasTexels,
                    u_AtlasResolution,
                    0, // PCF only on cube faces (matches the old cubemap path)
                    u_ShadowParams.z
                );
                lightContrib *= shadow;
                lightVisibility *= shadow;
            }
        }

        // The primary sun's full visibility, for the lighting tap (#1526).
        if (i == 0 && lightType == DIRECTIONAL_LIGHT)
            oloRecordLightingTapShadow(lightVisibility);
        LoDiffuse += lightSplit.Diffuse * lightVisibility;
        Lo += lightContrib;
    }

    // Ambient — the shared ladder (issue #1336), as Terrain_PBR.glsl does.
    bool terrainEnableIBL = u_TerrainAmbientLadder.x > 0.5;
    vec3 terrainR = reflect(-V, N);
    vec3 terrainPrefiltered = vec3(0.0);
    if (terrainEnableIBL)
    {
        terrainPrefiltered = textureLod(u_PrefilterMap, terrainR, roughness * MAX_REFLECTION_LOD).rgb;
        float probeViewDepth = -(u_View * vec4(v_WorldPos, 1.0)).z;
        vec4 probeSpecular = oloSampleReflectionProbes(v_WorldPos, N, terrainR, roughness * MAX_REFLECTION_LOD,
                                                       probeViewDepth);
        terrainPrefiltered = mix(terrainPrefiltered, probeSpecular.rgb, probeSpecular.a);
    }
    OloSurfaceLighting ambientSplit = evaluateAmbientLadderSplitEx(
        vec4(0.0), v_WorldPos, N, V, albedo, metallic, roughness, u_IrradianceMap, u_BRDFLutMap,
        terrainPrefiltered, terrainEnableIBL, u_TerrainAmbientLadder.y > 0.5, u_TerrainAmbientLadder.z);
    // AO is visibility for the AMBIENT term only (issue #1336) — the old
    // `mix(color, color * ao, 0.5)` also darkened every light's direct term.
    // The material AO times the SCREEN-SPACE AO (issue #1452), on the ambient
    // term alone — the same product DeferredLighting multiplies its ambient
    // split by.
    float ambientVisibility = oloAmbientVisibility(ao, oloForwardScreenSpaceAO(gl_FragCoord.xy));
    OloSurfaceLighting seenAmbient =
        OloSurfaceLighting(ambientSplit.Diffuse * oloBouncedVisibility(ambientVisibility, albedo * (1.0 - metallic)),
                           ambientSplit.Specular * ambientVisibility);
    vec3 color = oloSurfaceLightingSum(seenAmbient) + Lo;
    oloRecordLightingTapTerms(LoDiffuse, Lo - LoDiffuse, seenAmbient.Diffuse, seenAmbient.Specular, vec3(0.0));

    o_Color = vec4(oloLightingTapOutput(color, u_LightingTap), 1.0);
    o_EntityID = instances[v_InstanceIndex].EntityID;

    vec3 viewNormal = normalize(mat3(u_View) * N);
    o_ViewNormal = octEncode(viewNormal);

    vec4 clipCurr = u_ViewProjection     * vec4(v_WorldPos, 1.0);
    vec4 clipPrev = u_PrevViewProjection * vec4(v_WorldPos, 1.0);
    vec2 ndcCurr = clipCurr.xy / clipCurr.w;
    vec2 ndcPrev = clipPrev.xy / clipPrev.w;
    o_Velocity = vec4(oloVelocityFromNdc(ndcCurr, ndcPrev), 1.0, 0.0);
    o_SkinDiffuse = vec4(0.0); // not skin -- see the declaration above (#1241)
}
