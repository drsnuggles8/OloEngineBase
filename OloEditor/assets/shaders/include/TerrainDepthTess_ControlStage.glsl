layout(vertices = 3) out;

layout(location = 0) in vec3 v_Position[];
layout(location = 1) in vec2 v_TexCoord[];

layout(location = 0) out vec3 tc_Position[];
layout(location = 1) out vec2 tc_TexCoord[];

// Terrain UBO (binding 10)
#include "TerrainParamsBlock.glsl"

#include "TerrainGridMorph.glsl"
#include "BindlessHeap.glsl"
#ifdef OLO_BINDLESS
#define u_TerrainHeightmap OLO_HEAP_TEX_2D(23) // TEX_TERRAIN_HEIGHTMAP
#else
layout(binding = 23) uniform sampler2D u_TerrainHeightmap;
#endif
#define OLO_TERRAIN_LEDGE_GEOMETRY
#include "TerrainLedgeShape.glsl"

void main()
{
    tc_Position[gl_InvocationID] = v_Position[gl_InvocationID];
    tc_TexCoord[gl_InvocationID] = v_TexCoord[gl_InvocationID];

    if (gl_InvocationID == 0)
    {
        if (u_TessFactors2.w > 0.5)
        {
            // Use quadtree-provided tessellation factors
            gl_TessLevelInner[0] = u_TessFactors.x;
            gl_TessLevelOuter[0] = u_TessFactors.y;
            gl_TessLevelOuter[1] = u_TessFactors.z;
            gl_TessLevelOuter[2] = u_TessFactors.w;
            if (u_TerrainGpuDriven != 0 && u_TerrainPatchMorph.w > 0.0)
            {
                gl_TessLevelOuter[0] = oloTerrainRimSegments(v_TexCoord[1], v_TexCoord[2], u_HeightmapResolution);
                gl_TessLevelOuter[1] = oloTerrainRimSegments(v_TexCoord[2], v_TexCoord[0], u_HeightmapResolution);
                gl_TessLevelOuter[2] = oloTerrainRimSegments(v_TexCoord[0], v_TexCoord[1], u_HeightmapResolution);
            }
            // Rock is cut finer than the height map (include/TerrainLedgeShape.glsl).
            gl_TessLevelOuter[0] = max(gl_TessLevelOuter[0], oloTerrainLedgeSegments(v_TexCoord[1], v_TexCoord[2]));
            gl_TessLevelOuter[1] = max(gl_TessLevelOuter[1], oloTerrainLedgeSegments(v_TexCoord[2], v_TexCoord[0]));
            gl_TessLevelOuter[2] = max(gl_TessLevelOuter[2], oloTerrainLedgeSegments(v_TexCoord[0], v_TexCoord[1]));
            gl_TessLevelInner[0] = max(gl_TessLevelInner[0], max(gl_TessLevelOuter[0], max(gl_TessLevelOuter[1], gl_TessLevelOuter[2])));
        }
        else
        {
            // Shadow maps use moderate fixed tessellation
            gl_TessLevelInner[0] = 4.0;
            gl_TessLevelOuter[0] = 4.0;
            gl_TessLevelOuter[1] = 4.0;
            gl_TessLevelOuter[2] = 4.0;
        }
    }
}
