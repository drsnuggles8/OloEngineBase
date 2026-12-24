#ifdef OLO_VSM_FAMILY
#include "VirtualShadowFamilyVertex.glsl"
#endif
#ifdef OLO_VULKAN
// #691 (ADR 0011 §5): V8 foliage two-stream pull — stream 0 = the
// 32-byte {vec3 position, vec3 normal, vec2 uv} geometry vertex on the
// engine-wide binding 57 (the card quad, or the layer's authored plant mesh),
// stream 1 = FoliageRenderer's 48-byte per-instance VB {PositionScale,
// RotationHeight, ColorAlpha} on the reserved stream-1 binding 63, indexed by
// gl_InstanceIndex. Pulled locals under the attribute names in main() keep the
// body shared (FoliageInstanceVertexStage.glsl carries the canonical comment).
layout(std430, binding = 57) readonly buffer OloVertexPull
{
    float v[];
} b_Vertices;
layout(std430, binding = 63) readonly buffer OloBonePull
{
    float v[];
} b_Instances;
#define OLO_PULLED_VERTEX 1
#else
// Per-vertex attributes (card quad or authored mesh — same layout)
layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec3 a_Normal;
layout(location = 2) in vec2 a_TexCoord;

// Per-instance attributes
layout(location = 3) in vec4 a_PositionScale;  // xyz = terrain-local pos, w = scale
layout(location = 4) in vec4 a_RotationHeight; // x = Y rotation (rad), y = height, z = fade, w = unused
layout(location = 5) in vec4 a_ColorAlpha;     // rgb = tint, a = source slot
#endif

// Camera UBO (binding 0) — contains light VP during shadow pass
layout(std140, binding = 0) uniform CameraMatrices
{
    mat4 u_ViewProjection;
    mat4 u_View;
    mat4 u_Projection;
    vec3 u_CameraPosition;
    float _padding0;
};

#define OLO_INSTANCE_NO_FORWARD 1
#include "GPUSceneFoliage.glsl"

// Foliage UBO (binding 12)
#include "FoliageParams.glsl"

#include "FoliageInstanceGeometry.glsl"
#include "FoliageWind.glsl"

layout(location = 0) out vec2 v_TexCoord;
layout(location = 1) out float v_AlphaCutoff;
layout(location = 2) out float v_MeshCoverage;
// (this plant's own draw, its density fade) — issue #1237, the twin of the
// beauty stage's v_InstanceSeed / v_Fade pair. The caster set has to thin with
// the drawn set or a thinned-out plant keeps casting a shadow with nothing
// above it.
layout(location = 3) out vec2 v_LodSeedFade;

void main()
{
#ifdef OLO_PULLED_VERTEX
    int vertBase = gl_VertexIndex * 8;
    vec3 a_Position = vec3(b_Vertices.v[vertBase + 0], b_Vertices.v[vertBase + 1], b_Vertices.v[vertBase + 2]);
    vec2 a_TexCoord = vec2(b_Vertices.v[vertBase + 6], b_Vertices.v[vertBase + 7]);
    int instBase = gl_InstanceIndex * 12;
    vec4 a_PositionScale = vec4(b_Instances.v[instBase + 0], b_Instances.v[instBase + 1],
                                b_Instances.v[instBase + 2], b_Instances.v[instBase + 3]);
    vec4 a_RotationHeight = vec4(b_Instances.v[instBase + 4], b_Instances.v[instBase + 5],
                                 b_Instances.v[instBase + 6], b_Instances.v[instBase + 7]);
    vec4 a_ColorAlpha = vec4(b_Instances.v[instBase + 8], b_Instances.v[instBase + 9],
                             b_Instances.v[instBase + 10], b_Instances.v[instBase + 11]);
#endif
#ifndef OLO_INSTANCE_NO_FORWARD
    v_InstanceIndex = 0;
#endif
    uint sourceSlot = uint(a_ColorAlpha.w);
    PlantMotion plant;
    if (!resolvePlantMotion(sourceSlot, a_PositionScale, a_RotationHeight.xy, plant))
    {
        gl_Position = vec4(0.0, 0.0, -2.0, 1.0);
        return;
    }
    float scale = plant.positionScale.w;
    float rotation = plant.rotationHeight.x;
    float height = plant.rotationHeight.y;
    bool isAuthoredMesh = u_MeshParams.x > 0.5;

    // LOD transition + density (issue #1237), from the same pivot, the same
    // hash and the same UBO parameters the beauty stage uses — the caster and
    // the drawn plant are the same plant at the same size or the shadow is of
    // something that is not there.
    vec3 lodPivot = (plantParent.current * vec4(plant.positionScale.xyz, 1.0)).xyz;
    vec3 lodPivotPrev = (plant.previousModel * vec4(plant.previousPositionScale.xyz, 1.0)).xyz;
    float lodDist = distance(lodPivot, u_MeshViewPos.xyz);
    float lodPrevDist = distance(lodPivotPrev, u_PrevMeshViewPos.xyz);
    float instanceSeed = foliageLodInstanceHash(plant.positionScale.xyz);
    vec2 lodFade = foliageLodFadeAt(u_LodTransition0, u_LodTransition1, instanceSeed, lodDist, u_MeshViewPos.w,
                                    u_PrevMeshViewPos.w);
    float densityAlpha = lodFade.x;
    scale *= lodFade.y;
    v_LodSeedFade = vec2(instanceSeed, densityAlpha * foliageInstanceFade(a_RotationHeight.z));

    // A mesh layer's far card faces the MAIN view and is scaled like the mesh,
    // exactly as the beauty stage places it (#1533), so it casts the shape the
    // lit frame draws.
    bool meshLayerCard = foliageIsMeshLayerCard(isAuthoredMesh, u_MeshParams);
    float facing = meshLayerCard
                       ? foliageCardFacingYaw(lodPivot, u_MeshViewPos.xyz, plantParent.current, rotation)
                       : rotation;
    vec3 rotatedPos = foliageInstanceRotation(facing) *
                      foliageInstanceLocalPos(a_Position, scale, height, isAuthoredMesh || meshLayerCard);

    rotatedPos = foliageDeform(rotatedPos, a_Position, plant.positionScale.xyz, a_RotationHeight.w,
                               plantParent.current, plant.previousModel).Current;

    vec3 instancePos = plant.positionScale.xyz;
    vec3 worldPos = (plantParent.current * vec4(instancePos + rotatedPos, 1.0)).xyz;

    // Same per-instance hand-over as the beauty pass, measured from the render
    // origin rather than the camera for exactly the reason this stage exists:
    // u_CameraPosition is the LIGHT's here, and a hand-over keyed on it would
    // shadow the card where the lit frame drew the mesh.
    float meshShare = foliageMeshCoverageLod(lodDist, lodPrevDist, u_MeshParams.y, u_MeshParams.z,
                                             instanceSeed, foliageLodSpread(u_LodTransition1),
                                             foliageLodHysteresis(u_LodTransition1));
    // The solid hand-over's line, seen from the MAIN view like the share itself.
    v_MeshCoverage = foliageSolidFade(u_LodTransition0)
                         ? foliageSweepMargin(meshShare, foliageSweepCoordinate(worldPos, lodPivot, u_MeshViewPos.xyz, height * scale))
                         : meshShare;

    v_TexCoord = a_TexCoord;
    v_AlphaCutoff = u_AlphaCutoff;

    gl_Position = u_ViewProjection * vec4(worldPos, 1.0);
#ifdef OLO_VSM_FAMILY
    gl_Position = vsmFamilyPosition(gl_Position);
#endif

    // Collapse whole instances this draw does not own — see the same guard in
    // FoliageInstanceVertexStage.glsl.
    bool outsideCasterRange = u_ViewDistance > 0.0 && lodDist > u_ViewDistance;
    if (outsideCasterRange || (isAuthoredMesh ? (meshShare <= 0.0) : (meshShare >= 1.0)) || densityAlpha <= 0.0)
    {
        gl_Position = vec4(0.0, 0.0, -2.0, 1.0);
    }
}
