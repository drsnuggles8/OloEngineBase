// Crowd shadow casters into a cascade or an atlas tile (#2085). The vertex
// stage is shared with the Virtual Shadow Map route, VSM_CrowdShadowDepth.glsl.

#type vertex
#version 460 core
#include "include/CrowdShadowDepthVertexStage.glsl"

#type fragment
#version 460 core

void main()
{
	// Depth is written automatically by the rasterizer
}
