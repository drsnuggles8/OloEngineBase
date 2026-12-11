// DecalComponent::m_NormalAngleThreshold, shared by every decal fragment shader.
//
// A receiver is covered only while its normal stays within the threshold of the
// decal's projection axis: |cos(normal, axis)| >= threshold. 0 covers every
// receiver; 0.5 rejects surfaces turned more than 60 degrees away, so a top-down
// decal stays off walls. The threshold arrives in u_DecalParams.y.
//
// dpdx / dpdy are dFdx / dFdy of the reconstructed world position, taken BEFORE
// any discard or return (a lane that already left makes them undefined).
//
// The projection axis is the gradient of the decal box's local y: row 1 of the
// inverse decal transform. Its scale and the cross product's sign do not matter,
// only the angle. A derivative that cannot be trusted keeps the fragment rather than
// punching a hole along edges: a degenerate pair, or one screen step that spans a
// depth step (a silhouette). A silhouette is told from a surface seen at a grazing
// angle by how far the distance to the camera changes between neighbouring pixels:
// a step changes it by a large fraction of itself, a continuous surface even at a
// few degrees of elevation by about a percent. Grazing walls are still tested.
//
// Needs u_CameraPosition and u_RenderOrigin (include/CameraCommon.glsl) and the
// reconstructed world position the derivatives were taken of. That position is
// ABSOLUTE (the decal reconstructs through the world inverse view-projection),
// while u_CameraPosition is relative to the render origin (#429), so the camera is
// moved back to absolute before the distance is taken.
#ifndef OLO_DECAL_RECEIVER_FACING_GLSL
#define OLO_DECAL_RECEIVER_FACING_GLSL

// A neighbouring pixel further than this fraction of the distance away is across a
// depth step, not on the same surface.
const float OLO_DECAL_SILHOUETTE_DEPTH_STEP = 0.1;

bool oloDecalCoversReceiver(vec3 dpdx, vec3 dpdy, vec3 worldPos, mat4 inverseDecalTransform, float threshold)
{
    if (threshold <= 0.0)
        return true;
    float viewDistance = length(worldPos - (u_CameraPosition + u_RenderOrigin));
    if (max(length(dpdx), length(dpdy)) > OLO_DECAL_SILHOUETTE_DEPTH_STEP * viewDistance)
        return true;
    vec3 receiverNormal = cross(dpdx, dpdy);
    vec3 projectionAxis = vec3(inverseDecalTransform[0][1], inverseDecalTransform[1][1], inverseDecalTransform[2][1]);
    float scale = length(receiverNormal) * length(projectionAxis);
    if (!(scale > 1e-20))
        return true;
    return abs(dot(receiverNormal, projectionAxis)) >= threshold * scale;
}

#endif
