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
// only the angle. A degenerate derivative (a depth step at a silhouette) keeps the
// fragment rather than punching a hole along edges.
#ifndef OLO_DECAL_RECEIVER_FACING_GLSL
#define OLO_DECAL_RECEIVER_FACING_GLSL

bool oloDecalCoversReceiver(vec3 dpdx, vec3 dpdy, mat4 inverseDecalTransform, float threshold)
{
    if (threshold <= 0.0)
        return true;
    vec3 receiverNormal = cross(dpdx, dpdy);
    vec3 projectionAxis = vec3(inverseDecalTransform[0][1], inverseDecalTransform[1][1], inverseDecalTransform[2][1]);
    float scale = length(receiverNormal) * length(projectionAxis);
    if (!(scale > 1e-20))
        return true;
    return abs(dot(receiverNormal, projectionAxis)) >= threshold * scale;
}

#endif
