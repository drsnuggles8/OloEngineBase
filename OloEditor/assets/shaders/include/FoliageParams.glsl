#ifndef OLO_FOLIAGE_PARAMS_GLSL
#define OLO_FOLIAGE_PARAMS_GLSL
// ShaderBindingLayout::FoliageUBO, 1408 bytes. One declaration for every stage,
// including depth and impostors, prevents cross-stage block-link mismatches.
layout(std140, binding = 12) uniform FoliageParams
{
    float u_Time;
    float u_WindStrength;
    float u_WindSpeed;
    float u_ViewDistance;
    float u_FadeStart;
    float u_AlphaCutoff;
    float u_PrevTime;
    float u_WindHistoryValid;
    vec3 u_FoliageBaseColor;
    // The dither's frame (#1533): an integer in [0, 64) that advances while a
    // temporal resolve accumulates, 0 otherwise. Read only through
    // OLO_FOLIAGE_DITHER_FRAME (include/FoliageInstanceGeometry.glsl).
    float u_FoliageDitherFrame;
    vec4 u_ImpostorParams0;
    vec4 u_ImpostorParams1; // on (2 = with the far level, #2093), radius, parallax, prepass
    vec4 u_MeshParams;  // level (0 picture, 1 near mesh, 2 middle mesh), mesh band start and end, card normal lane (impostor: half width of the plant in the card, #2093)
    vec4 u_MeshViewPos; // xyz = the main view, w = the layer's own FadeStart (issue #2204)
    vec4 u_LeafSurface;
    vec4 u_LeafTransmit;
    vec4 u_LeafLobe;
    vec4 u_LeafIds;
    vec4 u_WindWeights; // stiffness, branch, leaf, displacement debug
    vec4 u_WindDirection; // unit direction, speed
    vec4 u_WindGust; // strength, frequency, then where the wind ended last frame and ends now (m from that frame's main eye; 0 = nowhere)
    vec4 u_WindFlags; // absolute render origin, field enabled
    vec4 u_PrevMeshViewPos; // xyz = the main view last frame, w = the layer's own ViewDistance
    // LOD transition + coverage-preserving density (issue #1237).
    //   0 = (densityEnabled, start, end, minFraction)
    //   1 = (fadeFraction, maxScale, transitionSpread, hysteresis)
    // Decoded by include/FoliageLodTransition.glsl — never read lane by lane.
    vec4 u_LodTransition0;
    vec4 u_LodTransition1;
    // Local interaction bending (issue #1238).
    //   x = active influence count, y = this layer's response scale (0 = the
    //   layer does not react at all), z = the summed-push ceiling in world
    //   units — the same number FoliageInteractionMaximumDisplacement pads the
    //   instance AABB by, which is what makes a bent plant uncullable,
    //   w = how far away a plant one metre tall is still drawn (#2093, foliageScreenSizeAlpha), 0 = no limit.
    vec4 u_InteractionParams;
    // OLO_FOLIAGE_INTERACTION_SLOTS influences, four vec4 each, laid out
    // exactly as FoliageInteractionSlot: Center/radius, Push/falloff,
    // PrevCenter/height, PrevPush. Flat vec4[] rather than a struct array
    // because std140's vec4 stride is already the struct's own.
    vec4 u_Interactions[64];
    // Snow in the trees (issue #2165), read by include/FoliageSnow.glsl:
    // the published map's frame and rgb = snow colour, a = strength (0 = off).
    vec4 u_FoliageSnowMapU;
    vec4 u_FoliageSnowMapV;
    vec4 u_FoliageSnowTree;
    // xyz = the impostor's middle in the mesh's unit-height space, w = 1 on stone.
    vec4 u_ImpostorAnchor;
    // The near-to-middle hand-over (#2093): x = start, y = end, 0 = no middle mesh.
    vec4 u_MiddleBand;
};
#endif
