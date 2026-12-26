// =============================================================================
// ShaderUnit_WetSurface.glsl
//
// The rain's answer for a rough surface, by how much of it can shine (issue #2266),
// through the production code: include/WetShine.glsl puts the shine into the
// G-Buffer's flags lane, half-float storage rounds it, and what the lane gives back
// goes into atmosphereApplyWetness, as in DeferredLightingShared.glsl.
//
// Column: 0..15 the shine x / 15, then sealed, rock, rock seen from far, soaked.
// Row 0 faces up, row 1 is a wall. Output: roughness, albedo, the shine that came
// back, and whether kind and profile slot survived beside it (1 = yes).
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

#include "include/PBRCommon.glsl"
#include "include/AtmosphereShading.glsl"

void main()
{
    int column = int(gl_FragCoord.x);
    float shine = float(column) / 15.0;
    if (column == 16)
        shine = OLO_WET_SHINE_SEALED;
    else if (column == 17)
        shine = OLO_WET_SHINE_ROCK;
    else if (column == 18)
        shine = oloWetShineOfManySlopes(OLO_WET_SHINE_ROCK, 5.0);
    else if (column == 19)
        shine = OLO_WET_SHINE_SOAKED;

    const int kind = OLO_MATERIAL_KIND_FOLIAGE;
    const int slot = OLO_SKIN_PROFILE_SLOT_NONE;
    float lane = oloEncodeGBufferPbrFlagsEx(kind, slot) + oloEncodeGBufferWetShine(shine);
    lane = unpackHalf2x16(packHalf2x16(vec2(lane, 0.0))).x;
    int gbFlags = oloDecodeGBufferFlags(lane);
    bool kept = !oloGBufferFlagsAreUnlit(gbFlags) && oloGBufferFlagsMaterialKind(gbFlags) == kind &&
                oloGBufferFlagsSkinProfileSlot(gbFlags) == slot;

    vec3 albedo = vec3(0.5);
    float roughness = 0.92;
    vec3 normal = gl_FragCoord.y < 1.0 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
    float back = oloGBufferFlagsWetShine(gbFlags);
    atmosphereApplyWetness(albedo, roughness, normal, back);
    o_Color = vec4(roughness, albedo.g, back, kept ? 1.0 : 0.0);
}
