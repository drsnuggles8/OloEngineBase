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
                float fraction = smoothstep(0.7 * span, span, splitSpan);
                float cells = float(gridRes) / span;
                // The first row inside the high-resolution rim collapses
                // inward, so no additional edge falls onto the rim itself.
                vec2 parent = max(vec2(1.0), floor(uv * cells)) / cells;
                uv = mix(uv, parent, fraction);
                if (fraction < 1.0)
                    break;
            }
        }
    }

    return uv;
}

// Only an exterior edge, where there is no adjacent quadtree node,
// joins the fixed border fan. Interior factors stay exactly one. Both
// endpoints land on posts and both grids are dyadic, so equal spacing
// reproduces the fan's exact positions independently of node level.
float oloTerrainRimSegments(vec2 a, vec2 b, int resolution)
{
    vec2 low = min(a, b);
    vec2 high = max(a, b);
    if (high.x <= 0.0 || low.x >= 1.0 || high.y <= 0.0 || low.y >= 1.0)
    {
        vec2 delta = high - low;
        return clamp(round(max(delta.x, delta.y) * float(resolution - 1)), 1.0, 64.0);
    }
    return 1.0;
}

#endif
