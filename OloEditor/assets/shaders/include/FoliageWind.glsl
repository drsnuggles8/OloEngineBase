#ifndef OLO_FOLIAGE_WIND_GLSL
#define OLO_FOLIAGE_WIND_GLSL

// Local interaction bending (issue #1238) composes INSIDE foliageDeform below,
// so every consumer of this producer — colour, depth, shadow, velocity, and the
// ray-traced vegetation snapshot — gets wind and interaction as one
// displacement rather than two that could be applied in different places.
#include "FoliageInteraction.glsl"
#include "WindField.glsl"

// THE foliage wind model, one since #1502: every layer — flat or hierarchical,
// card, mesh or impostor — takes the same trunk, the same per-plant modulation
// and the same branch and leaf modes, on the scene animation clock (u_Time).
//
// The trunk follows the wind field when the scene has one (u_WindFlags.w): its
// gusting velocity, capped at 20 m/s. A scene with no wind field sways in still
// air on each layer's own WindSpeed, so a calm scene is not a frozen one.
//
// Every raster consumer evaluates this producer for current and previous
// positions. The field snapshot travels in FoliageParams, including shadows.
// Coordinates of the root are absolute; offsets are terrain local. Bounds
// (FoliageWindMaximumDisplacement) use the same length cap and coefficient sum.
vec3 foliageWindOffset(vec3 vertex, vec3 root, vec2 localRootXZ, float phase, float time)
{
    float h = clamp(vertex.y, 0.0, 1.0);
    // The anchored bend profile now lives in FoliageInteraction.glsl, so a foot
    // and a gust lean the same plant along the same curve.
    float bend = foliageBendMask(vertex);
    vec3 trunk;
    if (u_WindFlags.w > 0.5)
    {
        vec3 velocity = oloWindVelocity(u_WindDirection.xyz, u_WindDirection.w, u_WindGust.xy, root, time);
        velocity *= min(1.0, 20.0 / max(length(velocity), 1e-6));
        trunk = velocity * u_WindStrength * bend * 0.1;
    }
    else
    {
        trunk = foliageStillAirSway(localRootXZ, time, u_WindSpeed, u_WindStrength, bend);
    }
    // Each plant rocks in the gust in a rhythm of its own, so neighbours do not move in step.
    float rhythm = 0.8 + 0.4 * fract(phase * 7.31);
    trunk *= 0.7 + 0.3 * sin(time * u_WindSpeed * rhythm + phase);
    // Macro gust phase is spatially coherent. Identity only modulates smaller
    // branch/leaf modes, so adjacent plants share gusts without moving in lockstep.
    float branchMask = h * h;
    float leafMask = branchMask * smoothstep(0.15, 0.7, length(vertex.xz));
    if (u_WindWeights.y > 0.0)
    {
        float branch = sin(time * u_WindSpeed * 1.7 + phase + vertex.y * 2.0);
        trunk += vec3(branch, 0.0, branch * 0.5) * (0.3 * u_WindStrength * u_WindWeights.y * branchMask);
    }
    if (u_WindWeights.z > 0.0)
    {
        float leaf = sin(time * u_WindSpeed * 8.3 + phase * 2.1 + dot(vertex, vec3(17.0, 11.0, 23.0)));
        trunk += vec3(leaf, leaf * 0.5, 0.0) * (0.13 * u_WindStrength * u_WindWeights.z * leafMask);
    }
    return trunk;
}

// The sway fades out from this fraction of the reach on, so nothing is seen to stop.
const float FOLIAGE_WIND_FADE_START = 0.75;

// How much of the wind a plant at `pivotRelative` still takes, seen from `eye`
// (both render-relative): 1 near the eye, 0 from `end` metres on, where the
// largest sway is below half a pixel (ComputeFoliageWindReach in FoliageWind.h).
// At 0 no wind is evaluated at all.
float foliageWindFade(vec3 pivotRelative, vec3 eye, float end)
{
    if (end <= 0.0)
        return 1.0;
    return 1.0 - smoothstep(FOLIAGE_WIND_FADE_START * end, end, distance(pivotRelative, eye));
}

struct FoliageDeformation
{
    vec3 Current;
    vec3 Previous;
};

// `model` / `prevModel` place the pivot in (render-relative) world space for
// this frame and the previous one: the draw's instance transform in a raster
// stage, the dispatch's own matrix in the ray-traced vegetation snapshot.
FoliageDeformation foliageDeform(vec3 rest, vec3 vertex, vec3 pivot, float phase,
                                 mat4 model, mat4 prevModel, vec3 previousPivot)
{
    vec3 pivotRelative = (model * vec4(pivot, 1.0)).xyz;
    vec3 root = pivotRelative + u_WindFlags.xyz;
    vec3 prevPivotRelative = (prevModel * vec4(previousPivot, 1.0)).xyz;
    vec3 prevRoot = prevPivotRelative + u_WindFlags.xyz;
    FoliageDeformation result;
    float currentTime = u_Time;
    float previousTime = u_PrevTime;
    if (u_WindHistoryValid <= 0.5 || abs(u_Time - u_PrevTime) < 1e-6) previousTime = currentTime;
    result.Current = rest + foliageInteractionOffset(vertex, root, 0);
    result.Previous = rest + foliageInteractionOffset(vertex, prevRoot, 1);
    // Each endpoint fades as its own frame drew it: a plant the camera has just
    // left behind swayed last frame. Without a wind history the previous endpoint
    // takes this frame's wind, and with it this frame's fade.
    float windFade = foliageWindFade(pivotRelative, u_MeshViewPos.xyz, u_WindGust.w);
    float prevWindFade = u_WindHistoryValid > 0.5
                             ? foliageWindFade(prevPivotRelative, u_PrevMeshViewPos.xyz, u_WindGust.z)
                             : windFade;
    if (windFade > 0.0)
        result.Current += windFade * foliageWindOffset(vertex, root, pivot.xz, phase, currentTime);
    if (prevWindFade > 0.0)
        result.Previous += prevWindFade * foliageWindOffset(vertex, prevRoot, previousPivot.xz, phase, previousTime);
    return result;
}

// Single-pose consumers (including ray tracing snapshots) use one local root.
FoliageDeformation foliageDeform(vec3 rest, vec3 vertex, vec3 pivot, float phase,
                                 mat4 model, mat4 prevModel)
{
    return foliageDeform(rest, vertex, pivot, phase, model, prevModel, pivot);
}

// The cofactor Jacobian transports authored mesh normals with the same bend.
// A layer with no hierarchical weights keeps its rest normal: its only motion
// is the trunk lean, and the transport costs three extra wind evaluations per
// vertex. Shadows need no normals.
vec3 foliageWindNormal(vec3 normal, vec3 vertex, vec3 pivot, float phase,
                       mat3 restJacobian, vec3 offset, mat4 model)
{
    // A layer with no hierarchical weights keeps its rest normal, EXCEPT where
    // an interaction is bending it — a plant
    // pushed flat under a foot and shaded as if upright is the same defect the
    // cofactor transport exists to prevent, and issue #1238's layers are not
    // required to opt into hierarchical wind first.
    bool interacting = u_InteractionParams.x >= 0.5 && u_InteractionParams.y > 0.0;
    vec3 pivotRelative = (model * vec4(pivot, 1.0)).xyz;
    float windFade = foliageWindFade(pivotRelative, u_MeshViewPos.xyz, u_WindGust.w);
    if ((dot(u_WindWeights.xyz, vec3(1.0)) <= 0.0 || windFade <= 0.0) && !interacting)
        return normalize(restJacobian * normal);
    vec3 root = pivotRelative + u_WindFlags.xyz;
    const float epsilon = 0.001;
    mat3 jacobian = restJacobian;
    // Hoisted: the influence loop depends on the ROOT, which is the same for all
    // three perturbations. Only the rooted mask below varies with the vertex.
    vec3 interaction = foliageInteractionPush(root, 0);
    for (int axis = 0; axis < 3; ++axis)
    {
        vec3 step = vec3(0.0);
        step[axis] = epsilon;
        vec3 stepped = foliageInteractionOffsetFromPush(interaction, vertex + step);
        if (windFade > 0.0)
            stepped += windFade * foliageWindOffset(vertex + step, root, pivot.xz, phase, u_Time);
        jacobian[axis] += (stepped - offset) / epsilon;
    }
    mat3 cofactor = mat3(cross(jacobian[1], jacobian[2]), cross(jacobian[2], jacobian[0]),
                         cross(jacobian[0], jacobian[1]));
    vec3 bent = cofactor * normal;
    return dot(bent, bent) > 1e-12 ? normalize(bent) : normalize(restJacobian * normal);
}
#endif
