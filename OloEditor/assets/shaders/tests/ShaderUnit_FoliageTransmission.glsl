// =============================================================================
// ShaderUnit_FoliageTransmission.glsl
//
// Pins the two contracts issue #1234 added to the shading language, by CALLING
// the production functions in include/FoliageSurface.glsl rather than
// transcribing them — the same discipline ShaderUnit_GBufferFlagsLane.glsl uses
// for the flags lane, and for the same reason: a transcription tests the copy.
//
// The other callers of these exact functions are Foliage_Instance.glsl,
// Foliage_Impostor.glsl (forward) and DeferredLightingShared.glsl (deferred).
// If this probe agrees with the CPU expectations, all three do, because there
// is one implementation.
//
// ONE COLUMN PER NAMED CLAIM. Each texel's x coordinate selects a case; the
// CPU side asserts the claim the case is named for. A row index is unused, so
// the probe is 1 pixel tall and every row would repeat — the harness draws it
// at height 1.
//
//   0  BACKLIT, LIT       — a backlit leaf transmits: the direct lobe is > 0.
//   1  BACKLIT, SHADOWED  — the SAME geometry with shadow 0 transmits NOTHING.
//                           This is #1234's second acceptance criterion stated
//                           as a number: transmission is not an unshadowed
//                           constant, so removing the light removes the term.
//   2  AMBIENT HALF       — the environment half is > 0 and is NOT a function
//                           of `shadow` (it takes no shadow argument at all;
//                           the claim here is that it is driven by the supplied
//                           irradiance, so zero irradiance gives zero).
//   3  FRONT-LIT          — the same leaf lit from the FRONT transmits far less
//                           than the backlit case. Forward scattering is what
//                           this lobe models; a term that was equally bright
//                           front and back would be an ambient fill wearing a
//                           lobe's name.
//   4  ZERO THICKNESS     — thickness 0 transmits nothing, in both halves. This
//                           is the "layer is not a leaf material" path and the
//                           pre-#1234 behaviour.
//   5  FACE NORMAL, FRONT — oloFoliageFaceNormal(N, V) with V on the +N side
//                           returns N unchanged: dot(result, N) == +1.
//   6  FACE NORMAL, BACK  — with V on the -N side it returns -N:
//                           dot(result, N) == -1, and dot(result, V) > 0. The
//                           second half is the actual contract — "faces the
//                           viewer" — and the first is how it achieves it.
//   7  SHADOW NORMAL      — oloFoliageShadowNormal(N, L) for a BACKLIT leaf
//                           (dot(N, L) < 0) returns the LIT-SIDE normal:
//                           dot(result, L) > 0. This is the one that decides
//                           whether a backlit leaf shadow-acnes itself to black.
//   8  SHADOW NORMAL, LIT — with dot(N, L) > 0 it returns N UNCHANGED, which is
//                           what makes one shadow lookup serve both lobes
//                           instead of the reflected lobe silently changing its
//                           bias on foliage.
//   9  TANGENTS, Y UP     — oloFoliageTangentFrameFrom for a leaf whose u runs
//                           right and v up, with OpenGL's screen derivatives:
//                           .r = dot(T, dP/du), .g = dot(B, dP/dv), both +1.
//   10 TANGENTS, Y DOWN   — the same leaf with Vulkan's derivatives (screen y
//                           runs down). The same frame, or the relief of the
//                           leaf turns inside out between the backends.
//   11 TANGENTS, BACK     — the same leaf seen from behind, y down.
//   12 CARD, Y UP         — a flat card, whose normal is straight up: B points
//                           away from the viewer whether the card leans towards
//                           (.r) or away from (.g) the viewer.
//   13 CARD, Y DOWN       — the same card with Vulkan's derivatives.
//   14 CLOSE UP           — case 9 with a hundredth of a millimetre of leaf to
//                           the pixel: the same frame, not the degenerate one.
//   15 NO UVS             — a constant texcoord: .r = dot(mapped, N), exactly 1.
//   16 FAR CARD, Y UP     — the card that stands in for a mesh, its normal 53
//                           degrees up, seen from 45 degrees below. The normal is
//                           turned round, the front stays in view: .r and .g are
//                           case 9's, 0.6 here because the normal leans.
//   17 FAR CARD, Y DOWN   — the same card with Vulkan's derivatives.
//
// Output channel usage (per case, meanings differ by column — the CPU side
// names them):
//   .r = the primary quantity the claim is about
//   .g = a secondary quantity (a comparison arm, or dot(result, V))
//   .b = a third quantity where the claim needs one
//   .a = unused, written 0 so no channel is undefined
// =============================================================================

#type vertex
#version 460 core

layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec2 a_TexCoord;

layout(location = 0) out vec2 v_TexCoord;

void main()
{
    v_TexCoord = a_TexCoord;
    gl_Position = vec4(a_Position, 1.0);
}

#type fragment
#version 460 core

layout(location = 0) out vec4 o_Color;

layout(location = 0) in vec2 v_TexCoord;

// The LOBE half only — no OLO_FOLIAGE_SURFACE_SAMPLING, because the sampling
// half needs the foliage UBO and the leaf samplers, which this probe has
// neither of and does not need: it is testing the maths, not the plumbing.
#include "include/FoliageSurface.glsl"

float luma(vec3 c)
{
    return dot(c, vec3(0.2126, 0.7152, 0.0722));
}

void main()
{
    int caseIndex = int(gl_FragCoord.x);

    // A leaf facing the camera, the sun directly behind it. The canonical
    // backlit configuration this material exists for.
    vec3 N = vec3(0.0, 0.0, 1.0);  // shading normal, towards the eye
    vec3 V = vec3(0.0, 0.0, 1.0);  // surface -> eye
    vec3 Lback = vec3(0.0, 0.0, -1.0); // surface -> light, BEHIND the leaf
    vec3 Lfront = vec3(0.0, 0.0, 1.0); // surface -> light, in front

    vec3 radiance = vec3(1.0);
    vec3 tint = vec3(1.0);
    float thickness = 0.75;
    // distortion, power, wrap, environment scale
    vec4 lobe = vec4(0.35, 4.0, 0.5, 0.5);

    vec4 result = vec4(0.0);

    if (caseIndex == 0)
    {
        result.r = luma(oloFoliageTransmissionDirect(N, V, Lback, radiance, 1.0, thickness, tint, lobe));
    }
    else if (caseIndex == 1)
    {
        result.r = luma(oloFoliageTransmissionDirect(N, V, Lback, radiance, 0.0, thickness, tint, lobe));
        // The lit arm beside it, so the CPU can assert the pair rather than a
        // bare zero that a broken probe would also produce.
        result.g = luma(oloFoliageTransmissionDirect(N, V, Lback, radiance, 1.0, thickness, tint, lobe));
    }
    else if (caseIndex == 2)
    {
        result.r = luma(oloFoliageTransmissionAmbient(thickness, tint, vec3(1.0), lobe));
        result.g = luma(oloFoliageTransmissionAmbient(thickness, tint, vec3(0.0), lobe));
    }
    else if (caseIndex == 3)
    {
        result.r = luma(oloFoliageTransmissionDirect(N, V, Lfront, radiance, 1.0, thickness, tint, lobe));
        result.g = luma(oloFoliageTransmissionDirect(N, V, Lback, radiance, 1.0, thickness, tint, lobe));
    }
    else if (caseIndex == 4)
    {
        result.r = luma(oloFoliageTransmissionDirect(N, V, Lback, radiance, 1.0, 0.0, tint, lobe));
        result.g = luma(oloFoliageTransmissionAmbient(0.0, tint, vec3(1.0), lobe));
    }
    else if (caseIndex == 5)
    {
        vec3 n = oloFoliageFaceNormal(N, V);
        result.r = dot(n, N);
        result.g = dot(n, V);
    }
    else if (caseIndex == 6)
    {
        // The viewer is on the OTHER side of the lamina.
        vec3 vBack = vec3(0.0, 0.0, -1.0);
        vec3 n = oloFoliageFaceNormal(N, vBack);
        result.r = dot(n, N);
        result.g = dot(n, vBack);
    }
    else if (caseIndex == 7)
    {
        vec3 n = oloFoliageShadowNormal(N, Lback);
        result.r = dot(n, Lback);
        result.g = dot(n, N);
    }
    else if (caseIndex == 8)
    {
        vec3 n = oloFoliageShadowNormal(N, Lfront);
        result.r = dot(n, Lfront);
        result.g = dot(n, N);
    }
    else if (caseIndex >= 9 && caseIndex <= 11)
    {
        // P = (u, v, 0), so dP/du is x and dP/dv is y. A step along screen x
        // moves right as the viewer sees it, one along screen y up or down.
        float right = caseIndex == 11 ? -1.0 : 1.0;
        float up = caseIndex == 9 ? 1.0 : -1.0;
        vec3 towardsViewer = vec3(0.0, 0.0, right);
        mat3 frame = oloFoliageTangentFrameFrom(vec3(right, 0.0, 0.0), vec3(0.0, up, 0.0), vec2(right, 0.0), vec2(0.0, up), towardsViewer,
                                                oloFoliageFront(towardsViewer, towardsViewer, vec4(1.0, 0.0, 0.0, 0.0)));
        result.r = dot(frame[0], vec3(1.0, 0.0, 0.0));
        result.g = dot(frame[1], vec3(0.0, 1.0, 0.0));
    }
    else if (caseIndex == 12 || caseIndex == 13)
    {
        float up = caseIndex == 12 ? 1.0 : -1.0;
        vec3 N = vec3(0.0, 1.0, 0.0);
        vec3 towardsViewer = vec3(0.0, 0.0, 1.0);
        vec3 front = oloFoliageFront(N, towardsViewer, vec4(0.0));
        const float lean = 0.05;
        mat3 leaningIn = oloFoliageTangentFrameFrom(vec3(1.0, 0.0, 0.0), vec3(0.0, up, up * lean), vec2(1.0, 0.0), vec2(0.0, up), N, front);
        mat3 leaningOut = oloFoliageTangentFrameFrom(vec3(1.0, 0.0, 0.0), vec3(0.0, up, -up * lean), vec2(1.0, 0.0), vec2(0.0, up), N, front);
        result.r = dot(leaningIn[1], -towardsViewer);
        result.g = dot(leaningOut[1], -towardsViewer);
    }
    else if (caseIndex == 14)
    {
        vec3 N = vec3(0.0, 0.0, 1.0);
        mat3 frame = oloFoliageTangentFrameFrom(vec3(1.0e-5, 0.0, 0.0), vec3(0.0, 1.0e-5, 0.0), vec2(1.0e-4, 0.0), vec2(0.0, 1.0e-4), N, N);
        result.r = dot(frame[0], vec3(1.0, 0.0, 0.0));
        result.g = dot(frame[1], vec3(0.0, 1.0, 0.0));
    }
    else if (caseIndex == 15)
    {
        vec3 N = vec3(0.0, 0.0, 1.0);
        mat3 frame = oloFoliageTangentFrameFrom(vec3(0.01, 0.0, 0.0), vec3(0.0, 0.01, 0.0), vec2(0.0), vec2(0.0), N, N);
        result.r = dot(normalize(frame * vec3(0.4, 0.4, 0.8)), N);
    }
    else if (caseIndex == 16 || caseIndex == 17)
    {
        float up = caseIndex == 16 ? 1.0 : -1.0;
        vec3 towardsViewer = normalize(vec3(0.0, -1.0, 1.0));
        vec3 N = oloFoliageFaceNormal(vec3(0.0, 0.8, 0.6), towardsViewer);
        mat3 frame = oloFoliageTangentFrameFrom(vec3(1.0, 0.0, 0.0), vec3(0.0, up, 0.0), vec2(1.0, 0.0), vec2(0.0, up), N,
                                                oloFoliageFront(N, towardsViewer, vec4(0.0, 0.0, 0.0, 1.9)));
        result.r = dot(frame[0], vec3(1.0, 0.0, 0.0));
        result.g = dot(frame[1], vec3(0.0, 1.0, 0.0));
    }

    o_Color = result;
}
