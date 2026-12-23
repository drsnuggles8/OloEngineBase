// =============================================================================
// PbrNormalMapAxesProbe.glsl
//
// Test-only probe for getNormalFromMap(): a texel that leans along +U and +V must lean the world normal towards
// dP/du and dP/dv. The flat texel of PbrNormalMapProbe.glsl cannot show a turned axis; this one can (#1748).
//
// The left half's U runs to the right, the right half's U is mirrored, as on the second sleeve of a jacket whose
// two sleeves share one place on their sheet. worldPos = (uv, 0) and N = (0, 0, 1), as in the flat probe.
// Output: world normal * 0.5 + 0.5.
// =============================================================================

#type vertex
#version 460 core

layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec2 a_TexCoord;

layout(location = 0) out vec2 v_TexCoord;
layout(location = 1) out vec3 v_WorldPos;

void main()
{
    v_TexCoord = a_TexCoord;
    v_WorldPos = vec3(a_TexCoord, 0.0);
    gl_Position = vec4(a_Position, 1.0);
}

#type fragment
#version 460 core

layout(location = 0) out vec4 o_Color;

layout(location = 0) in vec2 v_TexCoord;
layout(location = 1) in vec3 v_WorldPos;

#include "include/PBRCommon.glsl"

layout(binding = 0) uniform sampler2D u_NormalMap;

void main()
{
    vec2 uv = vec2(v_TexCoord.x < 0.5 ? v_TexCoord.x : 1.0 - v_TexCoord.x, v_TexCoord.y);
    vec3 n = getNormalFromMap(u_NormalMap, uv, v_WorldPos, vec3(0.0, 0.0, 1.0), 1.0);
    o_Color = vec4(n * 0.5 + 0.5, 1.0);
}
