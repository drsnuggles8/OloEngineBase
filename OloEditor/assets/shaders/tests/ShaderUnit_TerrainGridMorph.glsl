#type vertex
#version 460 core
layout(location = 0) in vec3 a_Position;
void main()
{
    gl_Position = vec4(a_Position, 1.0);
}

#type fragment
#version 460 core
#include "include/TerrainGridMorph.glsl"
layout(location = 0) out vec4 o_Color;
void main()
{
    vec2 side = vec2(1024.0);
    // An odd vertex one metre from an even one, at the end of the
    // level-4 to level-3 collapse (1024 / 8 metres at this scale).
    vec4 farEye = vec4(513.0, 128.0, 512.0, 1.0);
    vec4 nearEye = vec4(513.0, 0.0, 512.0, 1.0);
    vec2 inner = vec2(513.0, 512.0) / side;
    vec2 edge = vec2(513.0, 0.0) / side;
    o_Color = vec4(oloTerrainMorphGrid(inner, 4u, 64, side, nearEye).x,
                   oloTerrainMorphGrid(inner, 4u, 64, side, farEye).x,
                   oloTerrainMorphGrid(edge, 4u, 64, side, farEye).x,
                   oloTerrainMorphGrid(inner, 4u, 64, side, vec4(0.0)).x);
}
