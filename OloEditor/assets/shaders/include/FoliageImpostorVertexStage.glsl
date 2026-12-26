// FoliageImpostorVertexStage.glsl — the ONE vertex stage of the octahedral
// impostor card (issue #433), shared by:
//   * Foliage_Impostor.glsl         — forward: relights the card, writes SceneColor
//   * Foliage_Impostor_GBuffer.glsl — deferred: writes the G-Buffer MRT (#1225)
// Included whole after the includer's own `#type vertex` / `#version` lines.
// The two paths must place the card IDENTICALLY or it jumps in world space at
// the Forward/Deferred seam; keeping the whole stage here makes drift
// impossible instead of merely reviewable (the #953 placement fixes were
// exactly one vertex stage drifting from its sibling).
//
// The includer decides ONE thing before including: whether the consuming
// fragment reads the instance index (the instance EntityID) —
//   forward  : `#define OLO_INSTANCE_NO_FORWARD 1` (nothing reads it; a
//              written-but-unconsumed output is a Vulkan validation warning)
//   deferred : no define (the fragment includes InstanceBlock.glsl for the instance EntityID)
//
// Varying contract every consumer must declare:
//   location 0  vec3  v_CardWorld       location 5  float v_Rotation
//   location 1  vec3  v_PivotWorld      location 6  vec3  v_PrevCardWorld
//   location 2  float v_MeshCoverage    location 7  float v_Radius
//   location 4  float v_AlphaCutoff     location 10 vec3  v_CardSway
// (location 3 was an unread tint; retired — the atlas albedo has the tint
// baked in, and re-applying it was the double-tint bug the sampling include's
// comment warns about. Location 2 was an unread uv and now carries the
// authored-mesh hand-over share, issue #1233.)
//
// Sibling includes resolve inside include/.

#ifdef OLO_VULKAN
// #691 (ADR 0011 §5): V8 foliage two-stream pull — stream 0 = the
// 32-byte {vec3 position, vec3 normal, vec2 uv} geometry vertex on the
// engine-wide binding 57, stream 1 = one plant ref per instance on the
// reserved stream-1 binding 63, indexed by gl_InstanceIndex. Pulled locals
// under the attribute names in main() keep the body shared (Foliage_Instance
// carries the canonical comment).
layout(std430, binding = 57) readonly buffer OloVertexPull
{
    float v[];
} b_Vertices;
layout(std430, binding = 63) readonly buffer OloBonePull
{
    int v[];
} b_Instances;
#define OLO_PULLED_VERTEX 1
#else
layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec3 a_Normal;   // unread here — the card builds its own basis
layout(location = 2) in vec2 a_TexCoord;

layout(location = 3) in int a_PlantRef; // FoliageTreeTable.glsl: chunk << 6 | slot
#endif

// The shared camera block (include/CameraCommon.glsl), identical in every
// stage of every program that includes this — GL links a program only if
// its stages agree on the block — and carrying the forward screen-space AO
// lane (issue #1452).
#include "CameraCommon.glsl"

#include "GPUSceneFoliage.glsl"

#include "FoliageParams.glsl"

#include "FoliageInstanceGeometry.glsl"
#include "FoliageWind.glsl"

layout(location = 0) out vec3 v_CardWorld;  // this fragment's card world position
layout(location = 1) out vec3 v_PivotWorld; // card centre (world)
layout(location = 4) out float v_AlphaCutoff;
layout(location = 5) out float v_Rotation;  // instance Y rotation
#ifndef OLO_FOLIAGE_SHADOW
layout(location = 6) out vec3 v_PrevCardWorld;
layout(location = 8) out float v_WindDisplacement;
// Relative per-instance tint (the plant's tint / u_FoliageBaseColor) so forest
// stands retain natural per-tree colour variation across the mesh-to-impostor
// hand-over without double-applying layer.BaseColor (which is baked into the
// atlas). Evaluates to vec3(1.0) whenever the two are equal.
layout(location = 9) out vec3 v_InstanceTint;
#endif
layout(location = 7) out float v_Radius;    // WORLD-space card radius (object radius * scale)
// How far wind and interaction moved this point of the card. v_CardWorld has it, v_PivotWorld
// does not: the baked pictures are looked up where the card stood at rest.
layout(location = 10) out vec3 v_CardSway;
// This plant's authored-mesh share (issue #1233). The impostor is the FAR side
// of the hand-over, so it keeps the pixels the near mesh does not.
layout(location = 2) out float v_MeshCoverage;
// (this plant's own draw, its density fade) — issue #1237. One varying rather
// than two because location 3 is the only free slot in this stage's set, and
// the two are always read together: the seed decorrelates the hand-over and
// thinning dither, the fade is the per-instance thinning alpha the card must
// dissolve by. The flat-card path carries the fade on the instance lane
// instead; the impostor stage never read that lane, so it is carried here.
layout(location = 3) out vec2 v_LodSeedFade;

// THE FORWARD PREPASS CONTRACT (issue #1474): Foliage_Impostor_DepthNormal.glsl
// writes this stage's depth and Foliage_Impostor.glsl re-tests it at GL_LEQUAL.
// See FoliageInstanceVertexStage.glsl for why that needs `invariant`.
invariant gl_Position;

// How high a point of the card lies on the stem: 0 at the foot, 1 at the tip. `anchor` is the
// card centre's own height, `size` the plant's. Seen from high above the stem has no length on
// the card; the card then moves as one piece.
float foliageCardStemHeight(vec3 point, vec3 centre, vec3 eye, float anchor, float size)
{
    vec3 view = normalize(eye - centre);
    vec3 stem = vec3(0.0, 1.0, 0.0) - view * view.y;
    return anchor + dot(point - centre, stem) / (max(dot(stem, stem), 0.25) * max(size, 1.0e-4));
}

void main()
{
#ifdef OLO_PULLED_VERTEX
    int vertBase = gl_VertexIndex * 8;
    vec3 a_Position = vec3(b_Vertices.v[vertBase + 0], b_Vertices.v[vertBase + 1], b_Vertices.v[vertBase + 2]);
    vec2 a_TexCoord = vec2(b_Vertices.v[vertBase + 6], b_Vertices.v[vertBase + 7]);
    int a_PlantRef = b_Instances.v[gl_InstanceIndex];
#endif
#ifndef OLO_INSTANCE_NO_FORWARD
    v_InstanceIndex = 0;
#endif
    PlantMotion plant;
    if (!resolvePlantMotion(uint(a_PlantRef), plant))
    {
        gl_Position = vec4(0.0, 0.0, -2.0, 1.0);
        return;
    }

    float scale = plant.positionScale.w;
    float rotation = plant.rotationHeight.x;
    float height = plant.rotationHeight.y;

    // World-space card radius. u_ImpostorParams1.y is the OBJECT-space radius the
    // bake framed the mesh with, and the meshes are authored unit-height
    // (pine.obj spans y in [0,1], radius 0.560) — so the per-instance world
    // height has to come back in here, exactly as the near path applies it
    // (`localPos.y *= height * scale` in Foliage_Instance.glsl). This used to
    // read only `scale`, drawing a 9-16 m pine as a ~1.5 m card: an ~8x shrink
    // the moment an instance crossed ImpostorStartDistance (issue #953).
    //
    // UNIFORM, not anisotropic. Matching the near quad's aspect exactly would
    // mean stretching the card 1:16, which renders the baked pine as a needle —
    // and the near quad is a deliberately different thing anyway (a tufted
    // billboard; the impostor is what "gives the tree line a 3D silhouette from
    // any azimuth at range", issue #433). Scaling uniformly puts the drawn tree
    // at exactly `height * scale` tall, so nothing pops vertically across the
    // transition, and leaves it its own proportions.
    // ── LOD transition + density (issue #1237) ──────────────────────────────
    //
    // Evaluated here, BEFORE the card is sized, and folded into `scale` rather
    // than into `radius`: `radius` and the card's vertical anchor below are
    // both built from `height * scale`, so compensating only the radius would
    // grow the card while leaving its centre where a smaller plant's was — the
    // tree sinking into the ground as the layer thins. One multiply on the lane
    // they share is what keeps a grown plant standing on its own base.
    //
    // `instWorld` is the pivot and is computed below from the instance Transform alone, so it
    // is hoisted here; nothing above this point depends on it.
    vec3 instWorldPivot = (plantParent.current * vec4(plant.positionScale.xyz, 1.0)).xyz;
    vec3 instWorldPrev = (plant.previousModel * vec4(plant.previousPositionScale.xyz, 1.0)).xyz;
    float lodDist = distance(instWorldPivot, u_MeshViewPos.xyz);
    float lodPrevDist = distance(instWorldPrev, u_PrevMeshViewPos.xyz);
    float instanceSeed = plant.seed;
    vec2 lodFade = foliagePlantFadeAt(u_LodTransition0, u_LodTransition1, instanceSeed, lodDist, u_MeshViewPos.w,
                                      u_PrevMeshViewPos.w, height * scale, u_InteractionParams.w);
    float densityAlpha = lodFade.x;
    float lodScale = lodFade.y;
    // The previous frame's compensation, so the growth reaches this card's
    // motion vector too — see the twin note in FoliageInstanceVertexStage.glsl.
    float lodScalePrev = foliagePlantFadeAt(u_LodTransition0, u_LodTransition1, instanceSeed, lodPrevDist, u_MeshViewPos.w,
                                            u_PrevMeshViewPos.w, height * scale, u_InteractionParams.w)
                             .y;
    scale *= lodScale;
    // The thinning alpha travels with the seed the dither needs.
    v_LodSeedFade = vec2(instanceSeed, densityAlpha);

    float radius = u_ImpostorParams1.y * height * scale;

    vec3 instWorld = instWorldPivot;

    // Authored-mesh hand-over (issue #1233), decided per INSTANCE from the
    // render-relative pivot exactly as the flat card and the shadow pass decide
    // it. Without this a layer that has BOTH an authored mesh and an impostor
    // draws the pine and a card of that pine on top of each other up close.
    //
    // Decorrelated per plant and hysteretic since #1237, from the same hash and
    // the same parameters those stages use — the impostor is one rung of the
    // same ladder, and a stage that sized its own band would leave a stretch
    // where both rungs are opaque.
    float levelShare = foliageLevelShare(0.0,
                                         foliageMeshShares(lodDist, lodPrevDist, u_MiddleBand.xy, u_MeshParams.yz, instanceSeed,
                                                           foliageLodSpread(u_LodTransition1), foliageLodHysteresis(u_LodTransition1)));
    // Anchor the card on the MESH CENTRE, because that is what the bake framed:
    // ImpostorBaker centres each tile on the source mesh's bounding-box centre
    // and spans +-u_ImpostorParams1.y around it, so the card's centre has to
    // land on that same point in world space or the tree floats inside its own
    // card. For a tree that is about half its height up; a rock face reaches
    // underground and leans, so its middle lies elsewhere and turns with it.
    //
    // This offset by `radius` instead, which was indistinguishable while radius
    // was the UNIT-mesh radius (~0.5 m). The moment radius became
    // R0 * height * scale (6-12 m for Drift's pines) the same line lifted the
    // card centre — and the tree drawn around it — metres into the air: trees in
    // the sky. The card's BOTTOM stayed on the terrain, so the card extent
    // looked right and only its contents floated, which is what made this read
    // as a placement bug rather than an anchoring one.
    vec3 cardCenter = instWorld + foliageInstanceRotation(rotation) * u_ImpostorAnchor.xyz * (height * scale);

    // The card leans as the mesh it takes over from: its foot stands, its tip moves as far as
    // the mesh's tip, and in between it is a straight line where the mesh bends (issue #2094).
    // Fine leaf flutter is baked away; the near mesh remains its detailed consumer.
    FoliageDeformation tipSway = foliageDeform(vec3(0.0), vec3(0.0, 1.0, 0.0), plant.positionScale.xyz, plant.windPhase,
                                               plantParent.current, plant.previousModel, plant.previousPositionScale.xyz);
    vec3 prevInstWorld = (plant.previousModel * vec4(plant.previousPositionScale.xyz, 1.0)).xyz;
    float previousSize = plant.previousRotationHeight.y * plant.previousPositionScale.w * lodScalePrev;
    vec3 cardCenterPrev = prevInstWorld +
                          foliageInstanceRotation(plant.previousRotationHeight.x) * u_ImpostorAnchor.xyz * previousSize;

    // Camera-facing basis. u_CameraPosition is treated in the same space as the
    // render-relative pivot (renderOrigin ~ 0 for authored scenes) — matches the
    // existing foliage distance/fade convention.
    #ifdef OLO_FOLIAGE_SHADOW
    vec3 toCam = u_MeshViewPos.xyz - cardCenter;
#else
    vec3 toCam = u_CameraPosition - cardCenter;
#endif
    // The card is a square around the plant's bounding sphere, and a conifer fills a third of it. Cut it
    // down to the upright cylinder around the plant, as it looks from here (#2093): the fragments
    // project onto the baked pictures themselves, so nothing but empty card is lost. The margin
    // covers the perspective of the near side and the spread of the coarser mips. Near, where the
    // parallax shifts the picture, the card stays whole; the two meet where that has faded.
    vec2 cardCrop = vec2(1.0);
#ifndef OLO_FOLIAGE_SHADOW
    if (u_MeshParams.w > 0.0)
    {
        float eyeDistance = max(length(toCam), 1e-3);
        float rise = abs(toCam.y) / eyeDistance;
        float halfWidth = min(u_MeshParams.w, 1.0);
        float halfHeight = sqrt(1.0 - halfWidth * halfWidth);
        vec2 tight = vec2(halfWidth, halfHeight * sqrt(max(1.0 - rise * rise, 0.0)) + halfWidth * rise) + 0.04;
        cardCrop = mix(vec2(1.0), min(tight, vec2(1.0)), smoothstep(140.0, 220.0, eyeDistance));
    }
#endif
    vec2 offset = (a_TexCoord - 0.5) * (2.0 * radius) * cardCrop;
    vec3 cardWorld = foliageImpostorPoint(cardCenter, cardCenter + toCam, offset);
    v_CardSway = mat3(plantParent.current) * tipSway.Current *
                 foliageCardStemHeight(cardWorld, cardCenter, cardCenter + toCam, u_ImpostorAnchor.y, height * scale);
    cardWorld += v_CardSway;
    // Carry the previous main eye explicitly. VP alone cannot recover an
    // orthographic eye; a current-eye fallback loses camera-facing history.
    // The plant can change height or scale even when its LOD stays fixed.
    // Use the same previous size for the card's extent and its centre.
    // The crop is this frame's on both, or a card cropped further would look like it moved.
    vec2 previousOffset = (a_TexCoord - 0.5) * (2.0 * u_ImpostorParams1.y * previousSize) * cardCrop;
    vec3 cardWorldPrev = foliageImpostorPoint(cardCenterPrev, u_PrevMeshViewPos.xyz, previousOffset);
    cardWorldPrev += mat3(plant.previousModel) * tipSway.Previous *
                     foliageCardStemHeight(cardWorldPrev, cardCenterPrev, u_PrevMeshViewPos.xyz, u_ImpostorAnchor.y, previousSize);

    // The card's side of the solid hand-over's line: the same height, on the same
    // plane, the mesh stages find through the view ray (foliageSweepCoordinate).
    v_MeshCoverage = foliageHandover(u_LodTransition0, levelShare, cardWorld, instWorldPivot, cardCenter + toCam, height * scale);

#ifndef OLO_FOLIAGE_SHADOW
    // A rock face is half in the ground, and the flat card through its middle would lose what
    // stands out. Drawn towards the eye it covers the same pixels, in front of the slope. An
    // orthographic view has no eye point to go towards.
    if (u_ImpostorAnchor.w > 0.5 && u_Projection[3][3] < 0.5)
        cardWorld = u_CameraPosition + (cardWorld - u_CameraPosition) * (1.0 - min(0.12 * radius / max(length(toCam), 1e-3), 0.5));
#endif

    v_CardWorld = cardWorld;
    #ifndef OLO_FOLIAGE_SHADOW
    v_PrevCardWorld = cardWorldPrev;
    v_WindDisplacement = clamp(length(v_CardSway) / max(abs(u_WindStrength) * 2.5, 1e-5), 0.0, 1.0);
    vec3 baseSafe = max(u_FoliageBaseColor, vec3(1e-4));
    v_InstanceTint = clamp(plant.tint / baseSafe, vec3(0.5), vec3(1.5));
#endif
    v_PivotWorld = cardCenter;
    v_AlphaCutoff = u_AlphaCutoff;
    v_Rotation = rotation;
    v_Radius = radius; // world-space half-size, needed by the fragment's virtual-plane UV

    gl_Position = u_ViewProjection * vec4(cardWorld, 1.0);
#ifdef OLO_VSM_FAMILY
    gl_Position = vsmFamilyPosition(gl_Position);
#endif

    // A plant the density LOD has thinned all the way out costs nothing past
    // here (issue #1237) — the same collapse idiom the flat-card and mesh
    // stage uses, and for the same reason: on the UNCOMPACTED path there is no
    // cull to have dropped the row, and a fully transparent card still pays
    // the atlas fetches and the parallax march. A plant one of the meshes covers
    // whole is collapsed for the same reason: every fragment would discard.
    if (densityAlpha <= 0.0 || foliageLevelIsEmpty(false, levelShare))
    {
        gl_Position = vec4(0.0, 0.0, -2.0, 1.0);
    }
}
