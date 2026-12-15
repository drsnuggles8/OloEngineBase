#version 460 core

#include "../include/FarFieldLOD.glsl"

layout(local_size_x = 1) in;
layout(std430, binding = 1) writeonly buffer Outputs
{
    ivec4 u_Outputs[];
};

void main()
{
    int vertex = int(gl_GlobalInvocationID.x);
    u_Outputs[vertex] = ivec4(
        oloRigidInstanceIndex(uvec4(0u), 5, vertex),
        oloRigidInstanceIndex(uvec4(0u, 0u, 2u, 0u), 0, vertex),
        oloRigidInstanceIndex(uvec4(0u, 0u, 3u, 0u), 0, vertex),
        oloRigidInstanceIndex(uvec4(3u, 1u, 2u, 4u), 7, vertex));
}
