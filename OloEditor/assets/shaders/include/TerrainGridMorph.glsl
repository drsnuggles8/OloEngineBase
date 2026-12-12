#ifndef OLO_TERRAIN_GRID_MORPH_GLSL
#define OLO_TERRAIN_GRID_MORPH_GLSL

vec2 oloTerrainMorphGrid(vec2 uv, uint level, int gridRes, vec2 extent, vec4 eyeAndScale)
{
    float span = 1.0 / float(1u << level);
    if (eyeAndScale.w > 0.0)
    {
        // The four neighbours fan out to all the centre's rim samples.
        // Keep these positions fixed even when the camera recedes.
        float rim = min(min(uv.x, uv.y), min(1.0 - uv.x, 1.0 - uv.y));
        if (rim > 0.0)
        {
            // Both sides of a seam start at the same snapped UV. Collapse
            // odd vertices towards their previous even neighbour. When the
            // parent is selected, all of its children have already collapsed:
            // distance to any post >= distance to the nearest point of the
            // parent footprint. A very oblique patch can span several bands.
            vec3 relative = vec3(uv.x * extent.x, 0.0, uv.y * extent.y) - eyeAndScale.xyz;
            float splitSpan = length(relative) / (max(extent.x, extent.y) * eyeAndScale.w);
            for (uint i = 0u; i < level; ++i)
            {
                span *= 2.0;
                float fraction = smoothstep(0.7 * span, span, splitSpan) * smoothstep(0.0, span, rim);
                float cells = float(gridRes) / span;
                uv = mix(uv, floor(uv * cells) / cells, fraction);
                if (fraction < 1.0)
                    break;
            }
        }
    }

    return uv;
}

#endif
