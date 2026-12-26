#type vertex
#version 460 core
layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec2 a_TexCoord;
void main() { gl_Position = vec4(a_Position, 1.0); }

#type fragment
#version 460 core
// The production wind include against WindSystem's own block and volume (#2094).
// Row 0: the gust alone, which FoliageWindShaderTest compares with
// WindField::VelocityAt. Row 1: the turbulence alone. One point per column,
// mirrored by WindTestPoint in that test.
layout(location = 0) out vec4 o_Result;
#include "include/WindSampling.glsl"

void main()
{
    float column = floor(gl_FragCoord.x);
    vec3 point = vec3(column * 5.3 - 20.0, column * 1.9 - 7.0, 15.0 - column * 4.1);
    vec3 turbulence = windTurbulence(point);
    o_Result = vec4(gl_FragCoord.y < 1.0 ? windAt(point) - turbulence : turbulence, 1.0);
}
