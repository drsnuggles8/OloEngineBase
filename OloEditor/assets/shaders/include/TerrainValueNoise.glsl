#ifndef OLO_TERRAIN_VALUE_NOISE_GLSL
#define OLO_TERRAIN_VALUE_NOISE_GLSL

// Smooth noise from 0 to 1 with a cell of 1, usable in every stage.
float oloTerrainValueNoise(vec2 p)
{
    vec2 cell = floor(p);
    vec2 t = fract(p);
    t = t * t * (3.0 - 2.0 * t);
    vec4 corner = vec4(cell.x + 57.0 * cell.y) + vec4(0.0, 1.0, 57.0, 58.0);
    corner = fract(sin(mod(corner, 6283.1853)) * 4375.8545);
    return mix(mix(corner.x, corner.y, t.x), mix(corner.z, corner.w, t.x), t.y);
}

#endif // OLO_TERRAIN_VALUE_NOISE_GLSL
