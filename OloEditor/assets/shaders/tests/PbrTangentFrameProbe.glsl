// =============================================================================
// PbrTangentFrameProbe.glsl
//
// Test-only probe for the ORIENTATION of PBRCommon's normal-map tangent frame,
// through getNormalFromMapGrad. The other probes sample a flat map or a degenerate
// surface, and both give the same answer whichever way T and B point.
//
// Columns are four UV charts on one tilted surface: upright, v mirrored, u mirrored,
// and turned a quarter. Rows are four screen orientations of that same surface, made
// by negating the derivatives:
//
//   row 0  as rasterized here (OpenGL's window y)
//   row 1  d/dy negated: Vulkan's framebuffer y
//   row 2  d/dx negated: the surface seen from behind, or in a mirror
//   row 3  both
//
// The frame belongs to the surface, so every row of a column must return the same
// normal, and it must be ReferenceScene::ApplyNormalMap's. The chart matrices, the
// surface and the vertex normal are repeated in
// PbrNormalMapTest.TheTangentFrameFollowsTheUvsLikeThePathTracers.
// =============================================================================

#type vertex
#version 460 core

layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec2 a_TexCoord;

layout(location = 0) out vec2 v_Region;
layout(location = 1) out vec3 v_WorldPos;

void main()
{
    v_Region = a_TexCoord;
    v_WorldPos = vec3(2.0 * a_TexCoord.x, a_TexCoord.y, 0.5 * a_TexCoord.x + 0.25 * a_TexCoord.y);
    gl_Position = vec4(a_Position, 1.0);
}

#type fragment
#version 460 core

layout(location = 0) out vec4 o_Color;

layout(location = 0) in vec2 v_Region;
layout(location = 1) in vec3 v_WorldPos;

#include "include/PBRCommon.glsl"

layout(binding = 0) uniform sampler2D u_NormalMap;

void main()
{
    // Derivatives in uniform control flow, before the cell is chosen.
    vec3 dpdx = dFdx(v_WorldPos);
    vec3 dpdy = dFdy(v_WorldPos);
    vec2 regionDx = dFdx(v_Region);
    vec2 regionDy = dFdy(v_Region);

    int column = min(int(v_Region.x * 4.0), 3);
    int row = min(int(v_Region.y * 4.0), 3);

    mat2 chart = mat2(1.0, 0.0, 0.0, 1.0);
    if (column == 1)
        chart = mat2(1.0, 0.0, 0.0, -1.0);
    else if (column == 2)
        chart = mat2(-1.0, 0.0, 0.0, 1.0);
    else if (column == 3)
        chart = mat2(0.0, 1.0, -1.0, 0.0);

    vec2 duvdx = chart * regionDx;
    vec2 duvdy = chart * regionDy;
    if ((row & 1) != 0)
    {
        dpdy = -dpdy;
        duvdy = -duvdy;
    }
    if ((row & 2) != 0)
    {
        dpdx = -dpdx;
        duvdx = -duvdx;
    }

    vec3 normal = vec3(-0.3, 0.2, 1.0);
    vec3 n = getNormalFromMapGrad(u_NormalMap, chart * v_Region, dpdx, dpdy, duvdx, duvdy, normal, 1.0);
    o_Color = vec4(n * 0.5 + 0.5, 1.0);
}
