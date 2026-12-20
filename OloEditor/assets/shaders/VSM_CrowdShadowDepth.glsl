// Crowd shadow casters into the Virtual Shadow Map's pages (#2085), through
// the family route (#1524); the vertex stage is CrowdShadowDepth.glsl's.

#type vertex
#version 460 core
#define OLO_VSM_FAMILY 1
#include "include/CrowdShadowDepthVertexStage.glsl"

#type fragment
#version 460 core
#define OLO_VSM_FAMILY 1
#include "include/VirtualShadowFamilyFragment.glsl"

void main()
{
	vsmFamilyWriteDepth();
}
