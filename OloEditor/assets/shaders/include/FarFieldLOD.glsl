#ifndef OLO_FAR_FIELD_LOD_GLSL
#define OLO_FAR_FIELD_LOD_GLSL

// Rigid PBR and both opaque depth variants must select the same transform.
// A merged HLOD puts each section in a power-of-two vertex block and draws
// the whole buffer once. Its block number is the original instance ordinal.
// The pose lane is unused by rigid meshes. A zero shift keeps ordinary
// instance indexing, including indirect cull draws.
int oloRigidInstanceIndex(uvec4 pose, int hardwareInstance, int vertexIndex)
{
    if (pose.z > 0u && pose.z < 32u && (pose.x | pose.y | pose.w) == 0u)
        return int(uint(vertexIndex) >> pose.z);
    return hardwareInstance;
}

#endif
