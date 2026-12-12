#ifndef OLO_TERRAIN_DISPLACED_HEIGHT_GLSL
#define OLO_TERRAIN_DISPLACED_HEIGHT_GLSL

// Beauty and every shadow technique must morph the same displaced surface.
float oloTerrainDisplacedHeight(float sampledHeight, float snowDisplacement,
                               float meshHeight, float morphFactor)
{
    // A negative factor denotes the fixed horizon mesh. Its rim has the
    // same base height as the centre and must follow the same snow sample.
    if (morphFactor < 0.0)
        return meshHeight + snowDisplacement;
    return mix(sampledHeight + snowDisplacement, meshHeight, morphFactor);
}

#endif
