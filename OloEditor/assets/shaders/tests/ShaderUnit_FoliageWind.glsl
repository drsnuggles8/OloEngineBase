#type vertex
#version 460 core
layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec2 a_TexCoord;
void main() { gl_Position = vec4(a_Position, 1.0); }

#type fragment
#version 460 core
layout(location = 0) out vec4 o_Result;
vec4 u_WindWeights = vec4(0.0);
vec4 u_WindFlags = vec4(0.0);
vec4 u_ImpostorParams1 = vec4(0.0);
vec4 u_WindDirection = vec4(1.0, 0.0, 0.0, 10.0);
vec4 u_WindGust = vec4(1.0, 0.3, 0.0, 0.0);
float u_WindStrength = 2.0;
float u_WindSpeed = 1.0;
float u_Time = 2.0;
float u_PrevTime = 1.9;
float u_WindHistoryValid = 1.0;
vec4 u_MeshViewPos = vec4(0.0); // the main eye, for where the wind stops (#2094)
vec4 u_PrevMeshViewPos = vec4(0.0);
// Issue #1238: FoliageWind.glsl now composes the interaction offset into
// foliageDeform, so this harness has to declare the lanes it reads. Left EMPTY
// on purpose — a zero count is the case where the interaction term contributes
// exactly nothing, so every wind expectation below still measures wind alone.
vec4 u_InteractionParams = vec4(0.0);
vec4 u_Interactions[64];
#include "include/FoliageInstanceGeometry.glsl"
#include "include/FoliageWind.glsl"

void main()
{
    int column = int(gl_FragCoord.x);
    vec3 pivot = vec3(10.0, 0.0, 20.0);
    vec3 vertex = vec3(0.7, 0.8, 0.2);
    if (column == 0)
    {
        // No wind field, no weights: the still-air sway, with the same
        // per-plant modulation every layer takes (#1502).
        vec3 actual = foliageWindOffset(vertex, pivot, pivot.xz, 1.0, u_Time);
        vec3 expected = foliageStillAirSway(pivot.xz, u_Time, u_WindSpeed, u_WindStrength, vertex.y) *
                        (0.7 + 0.3 * sin(u_Time * u_WindSpeed * (0.8 + 0.4 * fract(7.31)) + 1.0));
        o_Result = vec4(actual - expected, 1.0);
        return;
    }
    if (column == 10)
    {
        vec3 oldPivot = pivot + vec3(7.0, -2.0, 3.0);
        FoliageDeformation pair = foliageDeform(vec3(0.0), vertex, pivot, 1.0, mat4(1.0), mat4(1.0), oldPivot);
        vec3 expected = foliageWindOffset(vertex, oldPivot, oldPivot.xz, 1.0, u_PrevTime);
        o_Result = vec4(pair.Previous - expected, 1.0);
        return;
    }
    if (column == 7)
    {
        u_WindFlags.w = 1.0;
        u_WindDirection.w = 100.0;
        // A flat layer under the field: the same capped field velocity on the
        // same clock (u_Time) and the same modulation as a hierarchical one.
        FoliageDeformation actual = foliageDeform(vec3(0.0), vertex, pivot, 1.0, mat4(1.0), mat4(1.0));
        float gust = 1.0 + u_WindGust.x * sin(u_Time * u_WindGust.y * 6.2831853 - pivot.x * 0.05);
        vec3 expected = u_WindDirection.xyz * min(100.0 * gust, 20.0) * u_WindStrength * vertex.y * 0.1 *
                        (0.7 + 0.3 * sin(u_Time * u_WindSpeed * (0.8 + 0.4 * fract(7.31)) + 1.0));
        o_Result = vec4(actual.Current - expected, 1.0);
        return;
    }
    if (column == 11 || column == 12)
    {
        // Where the wind stops (#2094). The plant stands at 22.4 m from the eye.
        // 11: past the end, a hierarchical layer under a strong field keeps its
        // rest position in both frames AND its rest normal. 12: halfway through
        // the fade it takes half of the sway it has at full reach.
        u_WindFlags.w = 1.0;
        u_WindWeights = vec4(0.4, 1.0, 1.0, 0.0);
        FoliageDeformation full = foliageDeform(vec3(0.0), vertex, pivot, 1.0, mat4(1.0), mat4(1.0));
        float eyeDistance = distance(pivot, u_MeshViewPos.xyz);
        u_WindGust.zw = vec2(column == 11 ? eyeDistance * 0.9 : eyeDistance / 0.875);
        FoliageDeformation faded = foliageDeform(vec3(0.0), vertex, pivot, 1.0, mat4(1.0), mat4(1.0));
        if (column == 12)
        {
            o_Result = vec4(faded.Current - 0.5 * full.Current, length(full.Current));
            return;
        }
        vec3 rest = normalize(vec3(0.3, 0.8, 0.2));
        vec3 normal = foliageWindNormal(rest, vertex, pivot, 1.0, mat3(1.0), faded.Current, mat4(1.0));
        o_Result = vec4(abs(faded.Current) + abs(faded.Previous) + abs(normal - rest), length(full.Current));
        return;
    }
    if (column >= 13)
    {
        // Each frame's sway fades from that frame's own view, or the velocity
        // loses the plant's way back to rest. 13: the camera left a plant it
        // stood beside. 14: the camera zoomed in on one that stood still.
        // 15: the wind has no history, so no velocity comes from the fade.
        u_WindFlags.w = 1.0;
        u_WindWeights = vec4(0.4, 1.0, 1.0, 0.0);
        FoliageDeformation full = foliageDeform(vec3(0.0), vertex, pivot, 1.0, mat4(1.0), mat4(1.0));
        float eyeDistance = distance(pivot, u_MeshViewPos.xyz);
        if (column != 14) u_PrevMeshViewPos.xyz = pivot + vec3(1.0, 0.0, 0.0);
        if (column == 15) u_WindHistoryValid = 0.0;
        u_WindGust.zw = column == 13   ? vec2(eyeDistance * 0.9)
                        : column == 14 ? vec2(eyeDistance * 0.9, 0.0)
                                       : vec2(eyeDistance / 0.875);
        FoliageDeformation moved = foliageDeform(vec3(0.0), vertex, pivot, 1.0, mat4(1.0), mat4(1.0));
        if (column == 13)
            o_Result = vec4(abs(moved.Current) + abs(moved.Previous - full.Previous), length(full.Previous));
        else if (column == 14)
            o_Result = vec4(abs(moved.Current - full.Current) + abs(moved.Previous), length(full.Current));
        else
            o_Result = vec4(moved.Current - moved.Previous, length(moved.Current));
        return;
    }
    if (column == 8)
    {
        vec3 eye = vec3(5.0, 3.0, 10.0);
        vec3 previous = vec3(0.0);
        vec3 current = vec3(1.0, 0.0, 0.0);
        vec2 offset = vec2(2.0, 1.0);
        vec3 correct = foliageImpostorPoint(previous, eye, offset);
        vec3 stale = previous + foliageImpostorPoint(current, eye, offset) - current;
        o_Result = vec4(correct - stale, 1.0);
        return;
    }
    // A layer with no hierarchical weights under an ENABLED wind field, with an
    // interaction bending it — the combination issue #1238 made reachable in
    // foliageWindNormal. Its finite difference divides by epsilon = 0.001, so
    // it must evaluate the wind at the same instant as the displacement it
    // differences against, or the transported normal points anywhere at all.
    // (Before #1502 such a layer ran on a second clock, which is how it broke.)
    if (column == 9)
    {
        u_WindWeights = vec4(0.0);
        u_WindFlags.w = 1.0;
        u_ImpostorParams1.x = 0.0;
        u_Time = 2.0;
        u_InteractionParams = vec4(1.0, 1.0, 1.0, 0.0);
        u_Interactions[0] = vec4(pivot, 6.0);              // centre, radius
        u_Interactions[1] = vec4(0.3, 0.1, 0.4, 1.0);      // push xy, radial, falloff
        u_Interactions[2] = vec4(pivot, 4.0);              // previous centre, height
        u_Interactions[3] = vec4(0.3, 0.1, 0.4, 0.0);      // previous push
        vec3 low = vec3(0.2, 0.15, 0.1);                   // near the root: a small bend
        FoliageDeformation legacy = foliageDeform(vec3(0.0), low, pivot, 1.0, mat4(1.0), mat4(1.0));
        vec3 bent = foliageWindNormal(vec3(0.0, 1.0, 0.0), low, pivot, 1.0, mat3(1.0), legacy.Current, mat4(1.0));
        o_Result = vec4(dot(bent, vec3(0.0, 1.0, 0.0)), 0.0, 0.0, 1.0);
        return;
    }

    u_WindWeights = vec4(0.4, 1.0, 1.0, 0.0);
    u_WindFlags.w = 1.0;
    if (column == 1) vertex.y = 0.0;
    if (column == 3) u_PrevTime = u_Time;
    if (column == 4) u_WindHistoryValid = 0.0;
    if (column == 5)
    {
        vec3 a = foliageWindOffset(vertex, pivot, pivot.xz, 1.0, u_Time);
        vec3 b = foliageWindOffset(vertex, pivot, pivot.xz, 2.0, u_Time);
        o_Result = vec4(a - b, 1.0);
        return;
    }
    if (column == 6)
    {
        u_WindDirection.w = 20000.0;
        u_WindGust.x = 20000.0;
    }
    FoliageDeformation deformed = foliageDeform(vec3(0.0), vertex, pivot, 1.0, mat4(1.0), mat4(1.0));
    o_Result = (column == 2 || column == 3 || column == 4)
               ? vec4(deformed.Current - deformed.Previous, 1.0)
               : vec4(deformed.Current, 1.0);
}
