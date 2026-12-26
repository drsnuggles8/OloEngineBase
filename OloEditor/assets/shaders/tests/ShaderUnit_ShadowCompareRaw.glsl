// =============================================================================
// ShaderUnit_ShadowCompareRaw.glsl
//
// Test-only: one shadow comparison answered twice, by the comparison sampler (R) and
// by oloShadowCompareRaw from the raw view of the same depths (G). The picture shows
// the map with a quarter of its width around it, so the border is read too.
// ShadowCompareTest.FromTheRawArrayIsWhatTheHardwareAnswers compares the two.
// =============================================================================

#type vertex
#version 460 core

layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec2 a_TexCoord;

layout(location = 0) out vec2 v_TexCoord;

void main()
{
    v_TexCoord = a_TexCoord;
    gl_Position = vec4(a_Position, 1.0);
}

#type fragment
#version 460 core

layout(location = 0) in vec2 v_TexCoord;
layout(location = 0) out vec4 o_Color;

#include "include/PBRCommon.glsl"

layout(binding = 8) uniform sampler2DArrayShadow u_ShadowMapCSM;
layout(binding = 33) uniform sampler2DArray u_ShadowMapCSMRaw;

void main()
{
    vec4 at = vec4(v_TexCoord * 1.5 - 0.25, 1.0, 0.5);
    o_Color = vec4(texture(u_ShadowMapCSM, at), oloShadowCompareRaw(u_ShadowMapCSMRaw, at), 0.0, 1.0);
}
