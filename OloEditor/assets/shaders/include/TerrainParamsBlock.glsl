#ifndef TERRAIN_PARAMS_BLOCK_GLSL
#define TERRAIN_PARAMS_BLOCK_GLSL

// =============================================================================
// The terrain UBO (binding 10) — declared HERE and nowhere else.
//
// This block used to be hand-copied into thirteen places: every stage of
// Terrain_PBR / Terrain_GBuffer / Terrain_Depth, the four voxel shaders, and
// include/TerrainGpuDrivenVertex.glsl. All thirteen were byte-identical, which
// is exactly the state that stops being true the moment someone adds a member.
//
// It stopped being merely untidy with issue #715: `ShaderUBOSizeConsistency.
// CrossStageUBOLayoutAgreesWithinShader` pins every stage of ONE shader to the
// same block layout (glLinkProgram rejects a disagreement outright), so
// appending the VT members to only the stage that reads them would have been a
// link failure, and appending them to twelve of thirteen copies would have been
// a link failure somewhere less obvious. One declaration removes the choice.
//
// C++ twin: ShaderBindingLayout::UBOStructures::TerrainUBO. The GLSL block may
// be SHORTER than that struct (std140 lets the buffer carry trailing bytes the
// shader never reads) but never longer.
//
// No samplers, no images, no OLO_BINDLESS token: including this file does not
// move an includer onto the bindless route.
// =============================================================================

layout(std140, binding = 10) uniform TerrainParams {
    vec4 u_WorldSizeAndHeightScale;
    vec4 u_TerrainParams;
    int u_HeightmapResolution;
    int u_TerrainGpuDriven;
    int u_TerrainGpuGridRes;
    int u_TerrainPrepass; // 0 = colour pass, 1 = prepass writing the view normal, 2 = depth only
    vec4 u_TessFactors;
    vec4 u_TessFactors2;
    vec4 u_LayerTilingScales0;
    vec4 u_LayerTilingScales1;
    vec4 u_LayerBlendSharpness0;
    vec4 u_LayerBlendSharpness1;
    // Virtual texturing (issue #715). Unpacked by oloVTUnpackParams() in
    // include/TerrainVirtualTexture.glsl; every shader gets the members whether
    // or not it has a VT branch, because they all have to agree.
    vec4 u_TerrainVTParams0; // x = pagesWide, y = pageTexels, z = borderTexels, w = tileTexels
    vec4 u_TerrainVTParams1; // x = cacheTexels, y = maxMip, zw = feedback dimensions
    vec4 u_TerrainVTParams2; // x = enabled, y = feedback frame slot, z = downscale, w = log2(downscale)
    vec4 u_TerrainVTParams3; // x = sectorsWide, y = trilinear, zw = reserved
    // The adaptive sector table (issue #715): two vec4s per sector,
    // row-major, decoded by oloVTDecodeSector(). Rides this UBO because the
    // SSBO namespace has exactly one free binding under the 84 minimum and a
    // 2 KB fixed array does not earn it.
    //   [2i]     = (uvPosX, uvPosY, uvSize, derivativeScale)
    //   [2i + 1] = (maxMip, ready, reserved, reserved)
    vec4 u_TerrainVTSectors[128]; // 2 * kTerrainVTMaxSectors
    // The ambient ladder's rung controls (issue #1336) — the same lanes the
    // deferred pass shades terrain with: x = EnableIBL, y = EnableLightProbes,
    // z = IBLIntensity, w = unused. Read by the forward terrain shaders.
    vec4 u_TerrainAmbientLadder;
    // Two-scale layer sampling (issue #1721): x = far tiling ratio (0 = sample
    // each layer at its own tiling only), y = near distance, z = far distance,
    // w = the ledged rock layers and their ledge height (oloTerrainUnpackLedges).
    // xyz are zero for a terrain shading through the virtual texture.
    // Packed by TerrainSurfaceShading::PackLayerScale.
    vec4 u_TerrainLayerScale;
    // The macro map (issue #1721): x = bound (0/1), y = tint scale, z = wet
    // albedo factor, w = wet roughness. All zero with no map, and the macro
    // step is then skipped. Packed by TerrainSurfaceShading::PackMacroParams.
    // A forest recipe instead binds premultiplied canopy coverage. In that
    // mode x = -1, yz = fade distances in metres, w = horizon flag.
    vec4 u_TerrainMacroParams;
    // w > 0: the grid morph of a recipe terrain. w < 0: the finer mesh of rock ledges
    // (oloTerrainLedgeSegments), xyz = eye in the tile. 0 = neither.
    vec4 u_TerrainPatchMorph;
    // The terrain's form (issue #2173): x = relief map bound (0/1), y = distance
    // it is absent within, z = distance it is whole beyond, w = open-sky map
    // bound (0/1). Packed by TerrainSurfaceShading::PackReliefParams.
    vec4 u_TerrainReliefParams;
    // Open ground past the material layers (issue #2173): x = drawn (0/1),
    // y = distance it is absent within, z = distance it is alone beyond, w = the turf's layer.
    // Packed by TerrainOpenGround::PackParams.
    vec4 u_TerrainOpenGround;
    // A closed sky over the snow (#2359): xyz = towards its brightest part, w = how closed it is [0,1].
    vec4 u_TerrainOvercast;
};

#endif // TERRAIN_PARAMS_BLOCK_GLSL
