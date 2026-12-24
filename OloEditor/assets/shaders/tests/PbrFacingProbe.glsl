// =============================================================================
// PbrFacingProbe.glsl
//
// Test-only truth table for include/SurfaceFacing.glsl. Columns are the four
// combinations of winding and instance handedness:
//
//   0  front-facing, plain instance        -> front, normal kept
//   1  back-facing,  plain instance        -> back,  normal reversed
//   2  front-facing, mirrored instance     -> back,  normal reversed
//   3  back-facing,  mirrored instance     -> front, normal kept
//
// Rows: 0 a usable vertex normal; 1 a zero-length one, whose shading normal came from
// sanitizeSurfaceNormal's viewer-facing fallback and must be kept in every column.
//
// Output: the facing normal of (0.6, 0, 0.8), encoded n * 0.5 + 0.5.
// Read by PbrFacingTest.
// =============================================================================

#type vertex
#version 460 core

layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec2 a_TexCoord;

layout(location = 0) out vec2 v_Region;

void main()
{
    v_Region = a_TexCoord;
    gl_Position = vec4(a_Position, 1.0);
}

#type fragment
#version 460 core

layout(location = 0) out vec4 o_Color;

layout(location = 0) in vec2 v_Region;

#include "include/PBRCommon.glsl"
#include "include/SurfaceFacing.glsl"

void main()
{
    int column = min(int(v_Region.x * 4.0), 3);
    bool degenerate = v_Region.y >= 0.5;

    // A rotated, unevenly scaled basis; the mirrored one negates its first axis.
    vec3 axisX = vec3(0.0, 2.0, 0.0);
    vec3 axisY = vec3(-0.5, 0.0, 0.0);
    vec3 axisZ = vec3(0.0, 0.0, 3.0);
    if (column >= 2)
        axisX = -axisX;
    mat4 objectToWorld = mat4(vec4(axisX, 0.0), vec4(axisY, 0.0), vec4(axisZ, 0.0), vec4(5.0, -7.0, 9.0, 1.0));

    bool frontFacing = (column & 1) == 0;
    vec3 vertexNormal = degenerate ? vec3(0.0) : vec3(0.0, 0.0, 1.0);
    vec3 n = oloFacingNormal(vec3(0.6, 0.0, 0.8), vertexNormal, oloIsBackFace(frontFacing, objectToWorld));
    o_Color = vec4(n * 0.5 + 0.5, 1.0);
}
