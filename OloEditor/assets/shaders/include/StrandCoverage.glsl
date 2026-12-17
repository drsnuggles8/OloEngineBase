#ifndef OLO_STRAND_COVERAGE_GLSL
#define OLO_STRAND_COVERAGE_GLSL

// BakeStrandVertex stores the corner's radial direction in the unused UV
// of an untextured square strand. The linked draw carries one rigid pose.
// Expand all faces sharing a corner together, without moving the centre.
vec3 oloStrandPosition(int index, vec3 position, vec2 uv)
{
    uvec4 pose = instances[0].CrowdPose;
    if (pose.z != 0x524F5045u || pose.x == 0u) // BakedStrandTag
        return position;

    float width = instances[index].Custom;
    vec3 radial = vec3(uv, 1.0 - abs(uv.x) - abs(uv.y));
    radial.xy -= mix(vec2(-1.0), vec2(1.0), greaterThanEqual(radial.xy, vec2(0.0))) * max(-radial.z, 0.0);
    radial = normalize(radial);
    const float halfDiagonal = 0.70710678;
    vec3 centre = position - radial * (width * halfDiagonal);
    // Clip w and the vertical scale are independent of subpixel jitter.
    // Orthographic w is one. Vulkan's projection flips the vertical axis.
    float w = (u_ViewProjection * (instances[index].Transform * vec4(centre, 1.0))).w;
    float pixelsPerUnit = 0.5 * float(pose.x) * abs(u_Projection[1][1]);
    // Cover a sample even between rows, with a margin for reconstruction.
    // Limit widening in distant overviews so separate strands stay separate.
    float minimum = min(1.5 * w / max(pixelsPerUnit, 1e-6), 4.0 * width);
    return position + radial * (halfDiagonal * max(minimum - width, 0.0));
}

#endif
