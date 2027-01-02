// OLO_NORMAL_MAP_TBN_EXEMPT: terrain is not an imported-mesh material. Its normals come from a
// splat/triplanar blend of a sampler2DArray over a heightfield whose tangent frame is ANALYTIC
// (derived from the height gradient / the triplanar axis), not from screen-space UV derivatives.
// PBRCommon's derivative TBN neither applies nor is shared with it. See RenderPathDrift.
// =============================================================================
// Terrain_PBR.glsl - Terrain PBR Rendering Shader with GPU Tessellation
// Part of OloEngine Terrain System
// VS → TCS → TES → FS pipeline with adaptive tessellation from quadtree LOD
// =============================================================================

#type vertex
#version 460 core

// THE GLSL TEXT ROUTE ON OPENGL (#1533): this program reaches a GL driver as
// SPIRV-Cross GLSL text, not glShaderBinary SPIR-V, because NVIDIA's GLSL front
// end runs the lawn and the terrain several times faster than its SPIR-V
// ingestion. Vulkan is unaffected. docs/agent-rules/gl-shader-route.md.
#define OLO_GL_GLSL_ROUTE 1

#ifdef OLO_VULKAN
// #691 (ADR 0011 §5, amendment (76)): vertex pull from the engine-wide
// binding 57. Draw site is the terrain patch VBO (TerrainChunk.cpp /
// TerrainVertex.h — 32 B: vec3 Position @0, vec2 TexCoord @12, vec3 Normal
// @20), so the stride is 8 floats but the FIELD ORDER differs from the
// engine `Vertex` (uv before normal). Only the vertex stage pulls; the
// tess control/eval stages read the vertex stage's outputs unchanged. The
// GL attribute branch below is untouched.
layout(std430, binding = 57) readonly buffer OloVertexPull
{
    float v[];
} b_Vertices;
#define OLO_PULLED_VERTEX 1
#else
layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec2 a_TexCoord;
layout(location = 2) in vec3 a_Normal;
#endif

// Pass through to tessellation control shader
// GPU-driven LOD (issue #714). Inert when u_TerrainGpuDriven == 0, which is
// every chunk-geometry draw including the shadow casters.
#include "include/TerrainGpuDrivenVertex.glsl"

layout(location = 0) out vec3 v_Position;
layout(location = 1) out vec2 v_TexCoord;
layout(location = 2) out vec3 v_Normal;

void main()
{
#ifdef OLO_PULLED_VERTEX
    int vertBase = gl_VertexIndex * 8;
    vec3 a_Position = vec3(b_Vertices.v[vertBase + 0], b_Vertices.v[vertBase + 1], b_Vertices.v[vertBase + 2]);
    vec2 a_TexCoord = vec2(b_Vertices.v[vertBase + 3], b_Vertices.v[vertBase + 4]);
    vec3 a_Normal = vec3(b_Vertices.v[vertBase + 5], b_Vertices.v[vertBase + 6], b_Vertices.v[vertBase + 7]);
#endif
    // Copies, because the GL branch's a_* are `in` variables.
    vec3 position = a_Position;
    vec2 texCoord = a_TexCoord;
    vec3 normal = a_Normal;
    oloTerrainApplyGpuDrivenNode(position, texCoord, normal);

    v_Position = position;
    v_TexCoord = texCoord;
    v_Normal = normal;
}

#type tess_control
#version 460 core

layout(vertices = 3) out;

layout(location = 0) in vec3 v_Position[];
layout(location = 1) in vec2 v_TexCoord[];
layout(location = 2) in vec3 v_Normal[];

layout(location = 0) out vec3 tc_Position[];
layout(location = 1) out vec2 tc_TexCoord[];
layout(location = 2) out vec3 tc_Normal[];

// Camera UBO (binding 0)
// The shared camera block (include/CameraCommon.glsl), identical in every
// stage of every program that includes this — GL links a program only if
// its stages agree on the block — and carrying the forward screen-space AO
// lane (issue #1452).
#include "include/CameraCommon.glsl"

// Terrain UBO (binding 10)
#include "include/TerrainParamsBlock.glsl"

// Distance-based tessellation with quadtree LOD override
float calcTessLevel(vec3 p0, vec3 p1)
{
    vec3 mid = (p0 + p1) * 0.5;
    float dist = distance(mid, u_CameraPosition);
    float edgeLen = distance(p0, p1);
    // abs(): u_Projection[1][1] is NEGATIVE on Vulkan (the projection-seam y
    // flip, #691) — unsigned it would clamp every edge to the minimum
    // tessellation level. A magnitude is wanted here; abs is a no-op on GL.
    float projScale = abs(u_Projection[1][1]) * 0.5;
    float screenLen = (edgeLen * projScale) / max(dist, 0.001);
    return clamp(screenLen / 8.0, 1.0, 64.0);
}

#include "include/TerrainGridMorph.glsl"
#include "include/BindlessHeap.glsl"
#ifdef OLO_BINDLESS
#define u_TerrainHeightmap OLO_HEAP_TEX_2D(23) // TEX_TERRAIN_HEIGHTMAP
#else
layout(binding = 23) uniform sampler2D u_TerrainHeightmap;
#endif
#define OLO_TERRAIN_LEDGE_GEOMETRY
#include "include/TerrainLedgeShape.glsl"

void main()
{
    tc_Position[gl_InvocationID] = v_Position[gl_InvocationID];
    tc_TexCoord[gl_InvocationID] = v_TexCoord[gl_InvocationID];
    tc_Normal[gl_InvocationID]   = v_Normal[gl_InvocationID];

    if (gl_InvocationID == 0)
    {
        if (u_TessFactors2.w > 0.5)
        {
            // Use quadtree-provided tessellation factors
            gl_TessLevelInner[0] = u_TessFactors.x;
            gl_TessLevelOuter[0] = u_TessFactors.y;
            gl_TessLevelOuter[1] = u_TessFactors.z;
            gl_TessLevelOuter[2] = u_TessFactors.w;
            if (u_TerrainGpuDriven != 0 && u_TerrainPatchMorph.w > 0.0)
            {
                gl_TessLevelOuter[0] = oloTerrainRimSegments(v_TexCoord[1], v_TexCoord[2], u_HeightmapResolution);
                gl_TessLevelOuter[1] = oloTerrainRimSegments(v_TexCoord[2], v_TexCoord[0], u_HeightmapResolution);
                gl_TessLevelOuter[2] = oloTerrainRimSegments(v_TexCoord[0], v_TexCoord[1], u_HeightmapResolution);
            }
            // Rock is cut finer than the height map (include/TerrainLedgeShape.glsl).
            gl_TessLevelOuter[0] = max(gl_TessLevelOuter[0], oloTerrainLedgeSegments(v_TexCoord[1], v_TexCoord[2]));
            gl_TessLevelOuter[1] = max(gl_TessLevelOuter[1], oloTerrainLedgeSegments(v_TexCoord[2], v_TexCoord[0]));
            gl_TessLevelOuter[2] = max(gl_TessLevelOuter[2], oloTerrainLedgeSegments(v_TexCoord[0], v_TexCoord[1]));
            gl_TessLevelInner[0] = max(gl_TessLevelInner[0], max(gl_TessLevelOuter[0], max(gl_TessLevelOuter[1], gl_TessLevelOuter[2])));
        }
        else
        {
            // Fallback: distance-based tessellation
            float e0 = calcTessLevel(v_Position[1], v_Position[2]);
            float e1 = calcTessLevel(v_Position[2], v_Position[0]);
            float e2 = calcTessLevel(v_Position[0], v_Position[1]);

            gl_TessLevelInner[0] = (e0 + e1 + e2) / 3.0;
            gl_TessLevelOuter[0] = e0;
            gl_TessLevelOuter[1] = e1;
            gl_TessLevelOuter[2] = e2;
        }
    }
}

#type tess_evaluation
#version 460 core

layout(triangles, equal_spacing, ccw) in;

layout(location = 0) in vec3 tc_Position[];
layout(location = 1) in vec2 tc_TexCoord[];
layout(location = 2) in vec3 tc_Normal[];

// Camera UBO (binding 0)
// The shared camera block (include/CameraCommon.glsl), identical in every
// stage of every program that includes this — GL links a program only if
// its stages agree on the block — and carrying the forward screen-space AO
// lane (issue #1452).
#include "include/CameraCommon.glsl"

// Model UBO (binding 3)
#include "include/InstanceBlock_Single.glsl"

// Terrain UBO (binding 10)
#include "include/TerrainParamsBlock.glsl"

#include "include/BindlessHeap.glsl"
#ifdef OLO_BINDLESS
#define u_TerrainHeightmap OLO_HEAP_TEX_2D(23)  // TEX_TERRAIN_HEIGHTMAP
#define u_SnowDepthMap OLO_HEAP_TEX_2D(30)  // TEX_SNOW_DEPTH
#else
layout(binding = 23) uniform sampler2D u_TerrainHeightmap;
layout(binding = 30) uniform sampler2D u_SnowDepthMap;
#endif

#include "include/TerrainHeightSampling.glsl"
#include "include/TerrainDisplacedHeight.glsl"
#define OLO_TERRAIN_LEDGE_GEOMETRY
#include "include/TerrainLedgeShape.glsl"

// Snow Accumulation UBO (binding 16)
layout(std140, binding = 16) uniform SnowAccumulationParams {
    mat4 u_ClipmapViewProj[3];
    vec4 u_ClipmapCenterAndExtent[3];
    vec4 u_AccumulationParams;   // x=rate, y=maxDepth, z=meltRate, w=restorationRate
    vec4 u_DisplacementParams;   // x=displacementScale, y=snowDensity, z=enabled, w=numRings
};

// Brush Preview UBO (binding 11) — editor-only terrain brush visualization.
// Read HERE and handed to the fragment stage below, not declared there (#1565).
layout(std140, binding = 11) uniform BrushPreview {
    vec4 u_BrushPosAndRadius;  // xyz = world position, w = radius
    vec4 u_BrushParams;        // x = active (1.0/0.0), y = falloff, z = mode, w = unused
};

layout(location = 0) out vec3 v_WorldPos;
layout(location = 1) out vec3 v_Normal;
layout(location = 2) out vec2 v_TexCoord;

// The fragment stage's per-frame snow-clipmap and brush constants, as FLAT
// varyings rather than the two uniform blocks it used to declare (#1565). On
// the raw bindless route the driver counts every active fragment block, and
// NVIDIA allows 14: with OloHeapOffsetBlock the fragment stage needed 15 and
// Terrain_PBR fell off the route (C5058). Every vertex writes the same values,
// so `flat` delivers them to the fragment bit-exactly. Terrain_GBuffer carries
// the same four at the same locations.
layout(location = 3) flat out vec4 v_SnowClip;          // xy = ring-0 centre (world XZ), z = ring-0 extent, w = max depth
layout(location = 4) flat out float v_SnowAccumulation; // u_DisplacementParams.z: > 0.5 when the clipmap is live
layout(location = 5) flat out vec4 v_BrushPosAndRadius;
layout(location = 6) flat out vec4 v_BrushParams;
// The instance's normal matrix, for the fragment stage's per-pixel normal
// (include/TerrainPixelNormal.glsl, issue #1721): that normal is computed in
// the tile's own frame and has to be turned into the world's. Flat for the
// reason the four above are: one value per draw, and no new block in a stage
// that has none to spare.
layout(location = 7) flat out vec3 v_NormalMatrixX;
layout(location = 8) flat out vec3 v_NormalMatrixY;
layout(location = 9) flat out vec3 v_NormalMatrixZ;
layout(location = 10) out vec3 v_LedgeOffset; // how far a rock ledge moved this point (include/TerrainLedgeShape.glsl)

vec3 interpolate3(vec3 a, vec3 b, vec3 c)
{
    return gl_TessCoord.x * a + gl_TessCoord.y * b + gl_TessCoord.z * c;
}

vec2 interpolate2(vec2 a, vec2 b, vec2 c)
{
    return gl_TessCoord.x * a + gl_TessCoord.y * b + gl_TessCoord.z * c;
}

void main()
{
    vec3 pos = interpolate3(tc_Position[0], tc_Position[1], tc_Position[2]);
    vec2 uv  = interpolate2(tc_TexCoord[0], tc_TexCoord[1], tc_TexCoord[2]);
    vec3 nrm = normalize(interpolate3(tc_Normal[0], tc_Normal[1], tc_Normal[2]));

    float heightScale = u_WorldSizeAndHeightScale.z;
    float heightMip = oloTerrainHeightMip(tc_TexCoord[0], tc_TexCoord[1], tc_TexCoord[2]);
    float sampledHeight = oloTerrainFilteredHeight(uv, heightMip) * heightScale;

    // Displace Y from heightmap
    pos.y = sampledHeight;

    // Snow accumulation displacement
    float snowDisplacement = 0.0;
    if (u_DisplacementParams.z > 0.5)
    {
        // Convert world XZ to clipmap UV (ring 0)
        vec2 clipCenter = u_ClipmapCenterAndExtent[0].xy;
        float clipExtent = u_ClipmapCenterAndExtent[0].z;
        // Compute world position for this vertex. The instance Transform is render-relative
        // (issue #429), so add the render origin back for the world-anchored
        // snow clipmap lookup (clipCenter is absolute world).
        vec3 worldP = (instances[0].Transform * vec4(pos, 1.0)).xyz + u_RenderOrigin;
        vec2 snowUV = (worldP.xz - clipCenter) / clipExtent + 0.5;
        if (snowUV.x >= 0.0 && snowUV.x <= 1.0 && snowUV.y >= 0.0 && snowUV.y <= 1.0)
        {
            float snowDepth = texture(u_SnowDepthMap, snowUV).r;
            snowDisplacement = snowDepth * u_DisplacementParams.x;
            pos.y += snowDisplacement;
        }
    }

    // Recompute normal from heightmap derivatives
    float texelSize = u_TerrainParams.x * exp2(heightMip);
    float worldSizeX = u_WorldSizeAndHeightScale.x;
    float worldSizeZ = u_WorldSizeAndHeightScale.y;

    float hL = oloTerrainFilteredHeight(uv + vec2(-texelSize, 0.0), heightMip) * heightScale;
    float hR = oloTerrainFilteredHeight(uv + vec2( texelSize, 0.0), heightMip) * heightScale;
    float hD = oloTerrainFilteredHeight(uv + vec2(0.0, -texelSize), heightMip) * heightScale;
    float hU = oloTerrainFilteredHeight(uv + vec2(0.0,  texelSize), heightMip) * heightScale;

    float dX = (hR - hL) / (2.0 * texelSize * worldSizeX);
    float dZ = (hU - hD) / (2.0 * texelSize * worldSizeZ);
    nrm = normalize(vec3(-dX, 1.0, -dZ));

    // LOD morph blending to prevent popping
    float morphFactor = u_TessFactors2.y;
    float meshHeight = interpolate3(tc_Position[0], tc_Position[1], tc_Position[2]).y;
    vec3 meshNormal = normalize(interpolate3(tc_Normal[0], tc_Normal[1], tc_Normal[2]));
    pos.y = oloTerrainDisplacedHeight(sampledHeight, snowDisplacement, meshHeight, morphFactor);
    nrm = normalize(mix(nrm, meshNormal, abs(morphFactor)));

    vec4 worldPos = instances[0].Transform * vec4(pos, 1.0);
    v_LedgeOffset = morphFactor < 0.0 ? vec3(0.0) : oloTerrainLedgeOffset(uv, worldPos.xyz + u_RenderOrigin);
    worldPos.xyz += v_LedgeOffset;
    v_WorldPos = worldPos.xyz;
    v_Normal = mat3(instances[0].Normal) * nrm;
    v_NormalMatrixX = instances[0].Normal[0].xyz;
    v_NormalMatrixY = instances[0].Normal[1].xyz;
    v_NormalMatrixZ = instances[0].Normal[2].xyz;
    v_TexCoord = uv;
    v_SnowClip = vec4(u_ClipmapCenterAndExtent[0].xyz, u_AccumulationParams.y);
    v_SnowAccumulation = u_DisplacementParams.z;
    v_BrushPosAndRadius = u_BrushPosAndRadius;
    v_BrushParams = u_BrushParams;

    gl_Position = u_ViewProjection * worldPos;
}

#type fragment
#version 460 core

// OpenGL without its descriptor heap: 32 textures are all a fragment stage gets, and this one
// reads 32 only because the shadows are compared from the raw arrays (issue #2173).
#if !defined(OLO_VULKAN) && !defined(OLO_BINDLESS)
#define OLO_SHADOW_COMPARE_FROM_RAW
#endif
#include "include/PBRCommon.glsl"
#include "include/AtmosphereShading.glsl"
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
    mat4 u_AtlasEntryMatrices[48];    // light VP per shadow-atlas entry (spot = 1 entry, point = 6 face entries)
    vec4 u_AtlasEntryScaleOffset[48]; // xy = UV scale, zw = UV offset of the entry's atlas tile
    int u_DirectionalShadowEnabled;
    int u_AtlasEntryCount;
    int u_ShadowMapResolution;
    int u_AtlasResolution;
    int u_CascadeDebugEnabled;
    int u_SoftShadowMode;  // 0 = legacy hardware PCF, 1 = PCSS (contact-hardening)
    float u_AtlasDepthBiasTexels; // local-light atlas depth bias, in TEXELS of the entry's tile (#1533)
    float u_ShadowNormalBiasTexels; // cascades' normal offset, in TEXELS of the cascade sampled (#2215)
};

// Instance SSBO (binding 15). Terrain is single-instance — the tess_eval
// stage uses InstanceBlock_Single (which doesn't write `v_InstanceIndex`),
// so the fragment stage must match it rather than including the regular
// InstanceBlock.glsl that declares `flat in int v_InstanceIndex` and would
// fail to link.
#include "include/InstanceBlock_Single.glsl"

// Terrain UBO (binding 10)
#include "include/TerrainParamsBlock.glsl"

// The brush preview (binding 11) and snow accumulation (binding 16) blocks are
// NOT declared in this stage: their values arrive as the flat varyings below
// (locations 3-6), written by the tessellation-evaluation stage (#1565).

#include "include/BindlessHeap.glsl"
#ifdef OLO_BINDLESS
#define u_SnowDepthMapFS OLO_HEAP_TEX_2D(30)  // TEX_SNOW_DEPTH
#else
layout(binding = 30) uniform sampler2D u_SnowDepthMapFS;
#endif

// Snow as a material layer (issue #1451), and the terrain's cover: the
// procedural weight raised by the accumulation clipmap, shared with
// Terrain_GBuffer so the two paths carry the same snow.
#include "include/SnowLayer.glsl"
#include "include/TerrainSnowWeight.glsl"

// Shadow maps — CSM array + the budgeted local-light shadow atlas (issue #435)
#ifdef OLO_BINDLESS
#define u_ShadowMapCSM OLO_HEAP_TEX_2D_ARRAY_SHADOW(8)  // TEX_SHADOW
#define u_ShadowAtlas OLO_HEAP_TEX_2D_ARRAY_SHADOW(13)  // TEX_SHADOW_ATLAS
#elif defined(OLO_SHADOW_COMPARE_FROM_RAW)
#define u_ShadowMapCSM u_ShadowMapCSMRaw
#define u_ShadowAtlas u_ShadowAtlasRaw
#else
layout(binding = 8) uniform sampler2DArrayShadow u_ShadowMapCSM;
layout(binding = 13) uniform sampler2DArrayShadow u_ShadowAtlas;
#endif
// Comparison-OFF raw-depth views of the same textures for the PCSS blocker search.
#ifdef OLO_BINDLESS
#define u_ShadowMapCSMRaw OLO_HEAP_TEX_2D_ARRAY(33)  // TEX_SHADOW_CSM_RAW
#define u_ShadowAtlasRaw OLO_HEAP_TEX_2D_ARRAY(34)  // TEX_SHADOW_ATLAS_RAW
#else
layout(binding = 33) uniform sampler2DArray u_ShadowMapCSMRaw;
layout(binding = 34) uniform sampler2DArray u_ShadowAtlasRaw;
#endif

// Clustered light lists (issue #435) — included after the ShadowData block +
// atlas samplers so the evaluator can attenuate culled lights by their entry.
#define FPLUS_ATLAS_SHADOWS 1
#include "include/ForwardPlusCommon.glsl"

// The ambient ladder (issue #1336) — the SAME function PBR_MultiLight and the
// deferred pass shade with, controls from the terrain UBO's AmbientLadder lane
// (filled at dispatch from DeferredLightingPass::AmbientLadderControls). This
// shader used to take only the flat fill, so forward terrain was lit by 0.03 *
// albedo while the deferred pass lit the same terrain with the IBL / probes.
#define OLO_REFLECTION_PROBE_SAMPLERS
#include "include/ReflectionProbes.glsl"
#include "include/LightProbeSampling.glsl"
#define OLO_AMBIENT_LADDER_EXPLICIT_CONTROLS
#include "include/AmbientLadder.glsl"
// Screen-space AO for the ambient term (issue #1452).
#include "include/ForwardScreenSpaceAO.glsl"

// IBL textures
#ifdef OLO_BINDLESS
#define u_IrradianceMap OLO_HEAP_TEX_CUBE(10)  // TEX_USER_0
#define u_PrefilterMap OLO_HEAP_TEX_CUBE(11)  // TEX_USER_1
#define u_BRDFLutMap OLO_HEAP_TEX_2D(12)  // TEX_USER_2
#else
layout(binding = 10) uniform samplerCube u_IrradianceMap;
layout(binding = 11) uniform samplerCube u_PrefilterMap;
layout(binding = 12) uniform sampler2D u_BRDFLutMap;
#endif

// Terrain texture arrays
#ifdef OLO_BINDLESS
#define u_TerrainSplatmap0 OLO_HEAP_TEX_2D(24)  // Layers 0-3 weights — TEX_TERRAIN_SPLATMAP
#define u_TerrainAlbedoArray OLO_HEAP_TEX_2D_ARRAY(25)  // TEX_TERRAIN_ALBEDO_ARRAY
#define u_TerrainNormalArray OLO_HEAP_TEX_2D_ARRAY(26)  // TEX_TERRAIN_NORMAL_ARRAY
#define u_TerrainARMArray OLO_HEAP_TEX_2D_ARRAY(27)  // TEX_TERRAIN_ARM_ARRAY
#define u_TerrainSplatmap1 OLO_HEAP_TEX_2D(28)  // Layers 4-7 weights — TEX_TERRAIN_SPLATMAP_1
#define u_TerrainMacroMap OLO_HEAP_TEX_2D(0)  // TEX_DIFFUSE, see below
#define u_TerrainSharesMap OLO_HEAP_TEX_2D(1)  // TEX_SPECULAR, see below
#define u_TerrainReliefMap OLO_HEAP_TEX_2D(2)  // TEX_NORMAL, see below
#define u_TerrainCoverMap OLO_HEAP_TEX_2D(6)  // TEX_ROUGHNESS, see below
#define u_TerrainGroundDetail OLO_HEAP_TEX_2D_ARRAY(7)  // TEX_METALLIC, see below
#define u_TerrainHeightmap OLO_HEAP_TEX_2D(23)  // TEX_TERRAIN_HEIGHTMAP, for the per-pixel normal
#else
layout(binding = 23) uniform sampler2D u_TerrainHeightmap;     // for the per-pixel normal
layout(binding = 24) uniform sampler2D u_TerrainSplatmap0;     // Layers 0-3 weights
layout(binding = 25) uniform sampler2DArray u_TerrainAlbedoArray;
layout(binding = 26) uniform sampler2DArray u_TerrainNormalArray;
layout(binding = 27) uniform sampler2DArray u_TerrainARMArray;
layout(binding = 28) uniform sampler2D u_TerrainSplatmap1;     // Layers 4-7 weights
layout(binding = 0) uniform sampler2D u_TerrainMacroMap;
layout(binding = 1) uniform sampler2D u_TerrainSharesMap;
layout(binding = 2) uniform sampler2D u_TerrainReliefMap;
layout(binding = 6) uniform sampler2D u_TerrainCoverMap;
layout(binding = 7) uniform sampler2DArray u_TerrainGroundDetail;
#endif
// The macro map (issue #1721) sits on TEX_DIFFUSE: terrain is not drawn
// through the material system, so no material texture can occupy that slot
// under it — the same reasoning that puts the foliage leaf-thickness map on
// TEX_METALLIC — and it costs no new engine texture slot. The form's maps
// (issue #2173) sit on 1, 2, 6 and 7 for the same reason; the snow surface has
// 3 to 5.

// =============================================================================
// INPUT/OUTPUT
// =============================================================================

layout(location = 0) in vec3 v_WorldPos;
layout(location = 1) in vec3 v_Normal;
layout(location = 2) in vec2 v_TexCoord;
layout(location = 3) flat in vec4 v_SnowClip;
layout(location = 4) flat in float v_SnowAccumulation;
layout(location = 5) flat in vec4 v_BrushPosAndRadius;
layout(location = 6) flat in vec4 v_BrushParams;
layout(location = 7) flat in vec3 v_NormalMatrixX;
layout(location = 8) flat in vec3 v_NormalMatrixY;
layout(location = 9) flat in vec3 v_NormalMatrixZ;
layout(location = 10) in vec3 v_LedgeOffset;

// Virtual texturing writes feedback, which turns the hardware's early depth test
// off: ground behind a hill or a tree would be shaded in full, then thrown away.
layout(early_fragment_tests) in;

layout(location = 0) out vec4 o_Color;
layout(location = 1) out int o_EntityID;
layout(location = 2) out vec2 o_ViewNormal;
// Scene FB RT3 velocity — world-static terrain; NDC delta = camera motion.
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

// =============================================================================
// SPLATMAP MATERIAL HELPERS
// =============================================================================

// The blend MATH lives in include/TerrainLayerBlend.glsl, shared with the
// deferred path and with compute/TerrainVTTileBake.comp — three evaluators of
// one blend (issue #715). The SAMPLING of the two fragment paths lives in
// include/TerrainLayerSampling.glsl (issue #1721), shared with Terrain_GBuffer
// so Forward and Deferred cannot drift.
#include "include/TerrainLayerBlend.glsl"
#include "include/TerrainVirtualTexture.glsl"
#include "include/TerrainLayerSampling.glsl"
#include "include/TerrainLedges.glsl"
#include "include/TerrainPixelNormal.glsl"
#include "include/TerrainRelief.glsl"
#include "include/TerrainOpenGround.glsl"
#include "include/TerrainWetShine.glsl"

// =============================================================================
// MAIN FRAGMENT SHADER
// =============================================================================

void main()
{
    // A depth-only prepass keeps nothing this stage computes.
    if (u_TerrainPrepass == 2)
        return;

    // Camera-relative (issue #429): v_WorldPos is render-relative. Rebuild the
    // absolute world position for the world-anchored patterns below (editor
    // brush, snow height/clipmap/noise). Lighting/shadow/velocity below keep
    // the relative v_WorldPos (they are differences / relative-matrix products).
    vec3 worldPosAbs = v_WorldPos + u_RenderOrigin;
    int layerCount = int(u_TerrainParams.z);
    float triplanarSharpness = u_TerrainParams.w;
    // Where the layers are sampled and their screen-space gradients, taken here
    // before any per-pixel branch (include/TerrainLayerSampling.glsl says why).
    OloTerrainLayerCoords layerCoords = oloTerrainLayerCoords(v_TexCoord, worldPosAbs.y);
    // The geometric normal, from the height map at this pixel's own scale
    // rather than the vertex stage's (include/TerrainPixelNormal.glsl).
    mat3 terrainNormalMatrix = mat3(v_NormalMatrixX, v_NormalMatrixY, v_NormalMatrixZ);
    vec3 heightNormal = oloTerrainPixelNormalLocal(v_TexCoord, layerCoords.TopDx, layerCoords.TopDy);
    // The layers are projected by the height map's own normal, as the virtual
    // texture's tiles are baked. The light and the snow see the surveyed slope
    // (include/TerrainRelief.glsl).
    vec3 layerN = normalize(terrainNormalMatrix * heightNormal);
    vec3 surveyedNormal = oloTerrainReliefNormalLocal(heightNormal, v_TexCoord, layerCoords.TopDx, layerCoords.TopDy,
                                                      distance(u_CameraPosition, v_WorldPos));
    vec3 N = normalize(terrainNormalMatrix * surveyedNormal);
    // For the open ground's pattern, which lies in the world and not in a tile.
    vec2 placeDx = dFdx(v_WorldPos.xz);
    vec2 placeDy = dFdy(v_WorldPos.xz);

    // For the snow (issue #2165): the ground's normal without its material's, and
    // the position's derivatives, taken before any per-pixel branch.
    vec3 geometricN = N;
    vec3 positionDx = dFdx(v_WorldPos);
    vec3 positionDy = dFdy(v_WorldPos);

    // Determine if we should use splatmap or procedural fallback
    bool useSplatmap = (layerCount > 0);
    // Where open ground stands alone (issue #2173) nothing of the layers would be left:
    // they are not read. The virtual texture still is, which keeps its pages ready.
    bool layersSeen = oloTerrainLayersSeen(distance(u_CameraPosition, v_WorldPos));

    vec3 albedo;
    float metallic;
    float roughness;
    float ao;
    vec3 normalMap = vec3(0.0, 0.0, 1.0);

    // Virtual texturing (issue #715). One indirection lookup + one cache sample
    // replaces the whole loop below, so shading cost stops scaling with
    // layerCount. `Enabled` is a UBO value, so the branch is uniform across the
    // draw — which is what makes the dFdx inside oloVTSectorMip legal here.
    //
    // Adaptive (slice 3): the pixel's sector maps terrain UV into that
    // sector's image inside the virtual atlas. A sector whose coarsest page
    // is not yet resident (freshly allocated or just resized) falls back to
    // the splat path PER PIXEL — but still writes feedback, which is what
    // converges it.
    OloVTParams vtParams = oloVTUnpackParams(u_TerrainVTParams0, u_TerrainVTParams1, u_TerrainVTParams2,
                                             u_TerrainVTParams3);
    bool vtResolved = false;
    float vtFiner = 0.0;

    if (useSplatmap && vtParams.Enabled > 0.5)
    {
        int vtSectorIdx = oloVTSectorIndex(vtParams, v_TexCoord);
        vtResolved = oloVTResolveSurface(vtParams, u_TerrainVTSectors[2 * vtSectorIdx],
                                         u_TerrainVTSectors[2 * vtSectorIdx + 1], v_TexCoord, gl_FragCoord.xy,
                                         albedo, ao, normalMap, roughness, metallic, vtFiner);
        // Projected by layerN, as the tiles were baked.
        if (vtResolved && layersSeen)
        {
            oloTerrainBlendLayersNear(vtFiner, layerCoords, layerN, distance(u_CameraPosition, v_WorldPos), layerCount,
                                      triplanarSharpness, albedo, ao, normalMap, roughness, metallic);
            oloTerrainApplyFarDetail(layerCoords, layerN, distance(u_CameraPosition, v_WorldPos), layerCount, triplanarSharpness,
                                     albedo, normalMap);
        }
    }

    if (!vtResolved && useSplatmap && !layersSeen)
    {
        albedo = vec3(0.0);
        metallic = 0.0;
        roughness = 1.0;
        ao = 1.0;
    }
    else if (!vtResolved && useSplatmap)
    {
        // The splat blend. Both positions are camera-relative, so their
        // distance is the view distance the two-scale sampling fades on.
        oloTerrainBlendLayers(layerCoords, layerN, distance(u_CameraPosition, v_WorldPos), layerCount, triplanarSharpness,
                              albedo, ao, normalMap, roughness, metallic);
    }
    else if (!vtResolved)
    {
        // Procedural fallback (no splatmap assigned)
        float slope = 1.0 - N.y;
        vec3 grassColor = vec3(0.15, 0.35, 0.08);
        vec3 rockColor = vec3(0.45, 0.4, 0.35);
        albedo = mix(grassColor, rockColor, smoothstep(0.3, 0.7, slope));
        metallic = 0.0;
        roughness = mix(0.85, 0.95, slope);
        ao = 1.0;
    }

    // Apply tangent-space normal mapping (when splatmap is active). The frame
    // is the one the layer blend expressed normalMap in (terrain-specific:
    // T always ~X, B always ~-Z).
    if (useSplatmap && layersSeen)
    {
        N = normalize(oloTerrainTangentFrame(N) * normalMap);
        oloTerrainApplyLedges(layerCoords, worldPosAbs - v_LedgeOffset, max(length(positionDx), length(positionDy)), geometricN, layerCount,
                              albedo, N, ao);
    }

    // Where on a slope the snow stays: seeded from the heightmap's own normal `layerN`,
    // not the view-distance-dependent relief or open-ground normals, so snow cover stays
    // consistent across camera distances while real steep rock faces still shed snow.
    OloSnowPlace snowPlace = OloSnowPlace(layerN, oloTerrainSnowDrift(v_TexCoord, layerCoords.TopDx, layerCoords.TopDy));
    // Past a hundred metres the open ground takes the layers' place (issue #2173),
    // whichever way they were resolved. The forest and the snow lie on top of it.
    oloTerrainApplyOpenGround(worldPosAbs, placeDx, placeDy, v_TexCoord, layerCoords.TopDx, layerCoords.TopDy,
                              distance(u_CameraPosition, v_WorldPos), surveyedNormal, terrainNormalMatrix, albedo, N,
                              roughness, metallic, ao);

    // The macro map (issue #1721): after the layer blend or the virtual-texture
    // resolve, before snow and weather.
    float viewDistance = distance(u_CameraPosition, v_WorldPos);
    float canopyCover = oloTerrainApplyMacroMap(layerCoords, viewDistance, normalize(u_CameraPosition - v_WorldPos), terrainNormalMatrix, albedo, N, roughness, ao);
    // The ridges around a place take its sky away (issue #2173). Before the snow,
    // which settles in the hollows this marks, and once more after it: snow fills
    // small crevices, not a gully.
    float openSky = oloTerrainOpenSky(v_TexCoord, layerCoords.TopDx, layerCoords.TopDy);
    ao *= openSky;

    // THE SNOW LAYER (issue #1451) — include/SnowLayer.glsl, the same calls
    // Terrain_GBuffer makes. The material is blended toward snow before any
    // light is evaluated, the FILLED normal is what attachment 2 stores, and
    // the SHADING normal derived from it lights the surface.
    float crownSnow;
    float snowWeight = oloTerrainApplySnow(worldPosAbs, positionDx, positionDy, v_Normal, geometricN, snowPlace, canopyCover, v_SnowClip,
                                           v_SnowAccumulation > 0.5, albedo, metallic, roughness, ao, N, crownSnow);
    ao = min(ao, openSky);
    oloTerrainApplyStandShade(layerCoords, viewDistance, canopyCover, crownSnow, albedo, ao);
    float matte = oloTerrainMatte(canopyCover, crownSnow, snowWeight, roughness);
    float sparkleRoughness = roughness;
    vec3 snowFilledN = N;
    // The prepass wants the normal of the finished surface and no light on it.
    if (u_TerrainPrepass == 1)
    {
        o_ViewNormal = octEncode(normalize(mat3(u_View) * snowFilledN));
        return;
    }
    ao *= oloTerrainOvercastShape(snowFilledN, v_TexCoord, layerCoords.TopDx, layerCoords.TopDy, terrainNormalMatrix, snowWeight);
    N = oloSnowLayerShadingNormal(snowFilledN, worldPosAbs, snowWeight);

    vec3 V = normalize(u_CameraPosition - v_WorldPos);

    // Weather response + cloud shadow (issue #633) — same order as
    // PBR_MultiLight.glsl. Terrain is mostly up-facing, so it carries the
    // strongest rain-wet darkening and the clearest cloud shadows.
    atmosphereApplyWetness(albedo, roughness, N,
                           oloTerrainWetShine(v_TexCoord, layerCoords.TopDx, layerCoords.TopDy, geometricN, placeDx, placeDy, canopyCover, snowWeight));
    float sunVisibility = atmosphereSunVisibility(v_WorldPos);

    // Calculate direct lighting from all lights. `LoDiffuse` is the diffuse
    // half of the same sum, for the snow hand-off (issue #1451); `Lo` keeps
    // the combined value it always had, so a pixel without snow is
    // unchanged to the bit.
    vec3 Lo = vec3(0.0);
    vec3 LoDiffuse = vec3(0.0);

    // The closure's per-pixel terms, ONCE, for both light loops below
    // (issue #997). Terrain is never skin: one lobe, no oral coat.
    OloSkinClosureSurface closureSurface = oloSkinPrepareClosure(N, V, albedo, metallic, roughness, vec2(0.0, 1.0));

    // Forward+ path: per-cluster culled point/spot lights
    bool fplusActive = (fplus_Params.z != 0u);
    if (fplusActive)
    {
        float fplusViewDepth = -(u_View * vec4(v_WorldPos, 1.0)).z;
        OloSurfaceLighting fplusLit = fplusEvaluateTileLightsSplitPrepared(closureSurface, N, V, v_WorldPos,
                                                                           fplusViewDepth, vec4(0.0));
        fplusLit.Specular *= 1.0 - matte;
        Lo += oloSurfaceLightingSum(fplusLit);
        LoDiffuse += fplusLit.Diffuse;
    }

    float screenAO = oloForwardScreenSpaceAO(gl_FragCoord.xy);
    // As on the deferred path, which cannot tell pale bare ground from snow on a model (#2359).
    float closedOnSnow = oloClosedSkyOnSnow(snowWeight, albedo, metallic, N.y, screenAO, u_AtmoParams0.w);

    // UBO light loop: when Forward+ is active, only directional lights (at array start).
    int loopCount = fplusActive ? min(u_DirectionalLightCount, MAX_LIGHTS)
                                : min(u_LightCount, MAX_LIGHTS);
    for (int i = 0; i < loopCount; ++i)
    {
        int lightType = int(u_Lights[i].position.w);

        OloSurfaceLighting lightSplit = calculateLightContributionSplitPrepared(u_Lights[i], closureSurface.Narrow,
                                                                                N, V, v_WorldPos);
        lightSplit.Specular *= 1.0 - matte;
        vec3 lightContrib = oloSurfaceLightingSum(lightSplit);
        // The visibility every branch below multiplies in, tracked alongside
        // so the diffuse twin is gated identically.
        float lightVisibility = 1.0;
        // Snow sparkle (issue #1451): a glint lobe for directional lights,
        // added BEFORE the shadow factors so they gate it with the rest.
        vec3 sparkleL;
        vec3 sparkleRadiance;
        if (lightType == DIRECTIONAL_LIGHT && oloSnowLayerActive(snowWeight) &&
            oloLightSample(u_Lights[i], v_WorldPos, sparkleL, sparkleRadiance))
        {
            vec3 softEdge = oloSnowLayerSoftEdge(N, sparkleL, sparkleRadiance, albedo, snowWeight);
            lightSplit.Diffuse += softEdge;
            lightContrib += softEdge + oloSnowLayerSparkle(N, V, sparkleL, sparkleRadiance, worldPosAbs, snowWeight,
                                                           sparkleRoughness, viewDistance);
        }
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
            shadow = oloSunShadowOnSnow(shadow, screenAO, closedOnSnow);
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
        Lo += lightContrib;
        LoDiffuse += lightSplit.Diffuse * lightVisibility;
    }

    // Ambient — the shared ladder (issue #1336). No lightmap on terrain (it
    // has no second UV set), so the ladder starts at the probe rung. The
    // specular source is the global prefilter parallax-corrected by the
    // reflection probes, exactly as PBR_MultiLight and the deferred pass do.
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
    ambientSplit.Specular *= 1.0 - 0.5 * matte;

    // AO is visibility for the AMBIENT term only (issue #1336), exactly as the
    // deferred path composes this surface (Terrain_GBuffer writes the same `ao`
    // into RT1.w and DeferredLightingShared multiplies the ambient split by it).
    // The old `mix(color, color * ao, 0.5)` also darkened every light's direct
    // contribution, which the light's own shadow already accounts for.
    // The material AO times the SCREEN-SPACE AO (issue #1452), on the ambient
    // term alone — the same product DeferredLighting multiplies its ambient
    // split by.
    float ambientVisibility = oloAmbientVisibilityOnSnow(oloMaterialAOOnSnow(ao, snowWeight, u_AtmoParams0.w, closedOnSnow), screenAO, closedOnSnow);
    // Open snow (ambientVisibility == 1.0) is unchanged, and so is a day without a closed sky (#2359).
    vec3 bounceAlbedo = oloBounceAlbedoOnSnow(albedo * (1.0 - metallic), closedOnSnow);
    OloSurfaceLighting seenAmbient =
        OloSurfaceLighting(ambientSplit.Diffuse * oloBouncedVisibility(ambientVisibility, bounceAlbedo),
                           ambientSplit.Specular * ambientVisibility);
    vec3 color = oloSurfaceLightingSum(seenAmbient) + Lo;
    // The lighting tap's terms (issue #1526). This shader sums its own light
    // rather than going through oloComposeReflectedLighting, so it records the
    // same partition from its halves: the specular half of the direct light is
    // what the combined sum holds beyond its diffuse twin.
    oloRecordLightingTapTerms(LoDiffuse, Lo - LoDiffuse, seenAmbient.Diffuse, seenAmbient.Specular, vec3(0.0));

    // Brush preview overlay
    if (v_BrushParams.x > 0.5)
    {
        vec3 brushCenter = v_BrushPosAndRadius.xyz;
        float brushRadius = v_BrushPosAndRadius.w;
        float falloff = v_BrushParams.y;

        float dist = length(worldPosAbs.xz - brushCenter.xz);
        float normalizedDist = dist / max(brushRadius, 0.001);

        if (normalizedDist < 1.0)
        {
            // Cosine falloff matches the actual brush strength
            float innerRadius = falloff;
            float weight = normalizedDist < innerRadius ? 1.0 :
                0.5 + 0.5 * cos(3.14159265 * (normalizedDist - innerRadius) / (1.0 - innerRadius));

            // Brush color: cyan for sculpt, green for paint
            vec3 brushColor = v_BrushParams.z < 0.5 ? vec3(0.0, 0.8, 1.0) : vec3(0.2, 1.0, 0.3);

            // Ring at outer edge
            float edgeDist = abs(normalizedDist - 1.0);
            float ring = 1.0 - smoothstep(0.0, 0.03, edgeDist);

            // Fill with falloff visualization
            float fill = weight * 0.15;

            color = mix(color, brushColor, fill + ring * 0.6);
        }
    }

    // Output. Alpha is 1: the snow mask rides the hand-off (issue #1451).
    o_Color = vec4(oloLightingTapOutput(color, u_LightingTap), 1.0);
    o_EntityID = instances[0].EntityID;

    // The snow-FILLED normal for AO (include/SnowLayer.glsl): snow fills the
    // crevices, and the crystalline micro-perturbation stays out of the AO
    // input, where it read as grey speckle.
    o_ViewNormal = octEncode(normalize(mat3(u_View) * snowFilledN));

    vec4 clipCurr = u_ViewProjection     * vec4(v_WorldPos, 1.0);
    vec4 clipPrev = u_PrevViewProjection * vec4(v_WorldPos, 1.0);
    vec2 ndcCurr = clipCurr.xy / clipCurr.w;
    vec2 ndcPrev = clipPrev.xy / clipPrev.w;
    // .a: the material profile (#1256) is the snow weight, as in G-Buffer RT3.a.
    o_Velocity = vec4(oloVelocityFromNdc(ndcCurr, ndcPrev), 1.0, snowWeight);
    // Not skin (#1241); a snow pixel hands its diffuse half to the snow blur
    // in the lane's negative range (issue #1451).
    o_SkinDiffuse = oloSnowLayerActive(snowWeight)
                        ? vec4(LoDiffuse + seenAmbient.Diffuse,
                               oloSnowDiffusionEncodeWeight(snowWeight))
                        : vec4(0.0);
}
