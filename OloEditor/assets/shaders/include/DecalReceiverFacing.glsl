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
// depth step (a silhouette). A screen step moves across the view ray by one pixel's
// footprint and along it by the depth change; a silhouette's depth change is many
// footprints, a continuous surface's is cot(angle to the ray) footprints, so only a
// surface within about a degree of the ray is taken for a step. Measured in pixel
// footprints, the test is the same for perspective and orthographic cameras and at
// any distance. Grazing walls are still tested.
//
// Needs u_CameraPosition, u_RenderOrigin, u_View and u_Projection
// (include/CameraCommon.glsl) and the reconstructed world position the derivatives
// were taken of. That position is ABSOLUTE (the decal reconstructs through the world
// inverse view-projection), while u_CameraPosition is relative to the render origin
// (#429), so the camera is moved back to absolute before the ray is taken.
// The CPU mirror of both functions, and a counted guard on the lines it copies:
// OloEngine/tests/Rendering/DecalReceiverFacingContractTest.cpp. Change both together.
#ifndef OLO_DECAL_RECEIVER_FACING_GLSL
#define OLO_DECAL_RECEIVER_FACING_GLSL

// A screen step whose depth change along the view ray exceeds this many pixel
// footprints is across a depth step, not on the same surface (cot 0.9 degrees).
const float OLO_DECAL_SILHOUETTE_DEPTH_STEP = 64.0;

// True when one screen step spans more depth along the ray than a surface can.
bool oloDecalStepCrossesSilhouette(vec3 step, vec3 ray)
{
    float along = abs(dot(step, ray));
    float across = length(step - dot(step, ray) * ray);
    return along > OLO_DECAL_SILHOUETTE_DEPTH_STEP * across;
}

bool oloDecalCoversReceiver(vec3 dpdx, vec3 dpdy, vec3 worldPos, mat4 inverseDecalTransform, float threshold)
{
    if (threshold <= 0.0)
        return true;
    // The view ray through this pixel: the camera's forward axis for an orthographic
    // projection (no perspective divide: projection[2][3] is 0), else from the camera.
    vec3 ray;
    if (abs(u_Projection[2][3]) < 0.5)
        ray = -vec3(u_View[0][2], u_View[1][2], u_View[2][2]);
    else
        ray = worldPos - (u_CameraPosition + u_RenderOrigin);
    if (!(dot(ray, ray) > 1e-20))
        return true;
    ray = normalize(ray);
    if (oloDecalStepCrossesSilhouette(dpdx, ray) || oloDecalStepCrossesSilhouette(dpdy, ray))
        return true;
    vec3 receiverNormal = cross(dpdx, dpdy);
    vec3 projectionAxis = vec3(inverseDecalTransform[0][1], inverseDecalTransform[1][1], inverseDecalTransform[2][1]);
    float scale = length(receiverNormal) * length(projectionAxis);
    if (!(scale > 1e-20))
        return true;
    return abs(dot(receiverNormal, projectionAxis)) >= threshold * scale;
}

#endif
