// =============================================================================
// WetShine.glsl — how much a surface can shine when it is wet (issue #2266).
//
// Rain leaves a film of water on a surface that is sealed: asphalt, a roof, a
// painted panel. Turf, needles, litter and snow soak it up: they turn darker and
// hardly glossier. Bare rock lies between. Only the caller knows which it lights,
// so it hands atmosphereApplyWetness (include/AtmosphereShading.glsl) a SHINE:
// 1 = the whole film, 0 = no gloss at all. All of them turn darker; what soaks and is
// dark by itself, turf and trees, a little less, or a rainy noon looks like dusk.
//
// On the deferred path the shine travels in the G-Buffer's flags lane (RT2.a, laid
// out in include/PBRCommon.glsl), bits 7..10, as what the surface SOAKS UP:
// 0 there, which is what a writer that knows nothing of this leaves, is a sealed
// surface. Four bits: the lane is half float, exact up to 2048.
//
// No resources, so the G-Buffer writers can include it.
// =============================================================================

#ifndef WET_SHINE_GLSL
#define WET_SHINE_GLSL

#define OLO_WET_SHINE_SEALED 1.0
#define OLO_WET_SHINE_ROCK 0.45   // and gravel
#define OLO_WET_SHINE_SOAKED (1.0 / 15.0) // turf, forest floor, leaves, snow: one step of the lane

#define OLO_WET_SOAK_LEVELS 15.0
#define OLO_WET_SOAK_FLAG_SHIFT 7

// Added to the flags the lane carries already.
float oloEncodeGBufferWetShine(float shine)
{
    return round((1.0 - clamp(shine, 0.0, 1.0)) * OLO_WET_SOAK_LEVELS) * float(1 << OLO_WET_SOAK_FLAG_SHIFT);
}

float oloGBufferFlagsWetShine(int gbFlags)
{
    return 1.0 - float((gbFlags >> OLO_WET_SOAK_FLAG_SHIFT) & 15) / OLO_WET_SOAK_LEVELS;
}

// Snow covers what lies under it, and soaks.
float oloWetShineUnderSnow(float shine, float snowWeight)
{
    return mix(shine, OLO_WET_SHINE_SOAKED, clamp(snowWeight, 0.0, 1.0));
}

// A mesh's material. C++ twin: WetSurface in Renderer/Material.h.
#define OLO_WET_SURFACE_SEALED 0
#define OLO_WET_SURFACE_STONY 1   // gravel
#define OLO_WET_SURFACE_SOAKING 2 // snow

float oloMeshWetShine(int wetSurface, float snowWeight)
{
    float shine = wetSurface == OLO_WET_SURFACE_SOAKING ? OLO_WET_SHINE_SOAKED
                  : wetSurface == OLO_WET_SURFACE_STONY ? OLO_WET_SHINE_ROCK
                                                        : OLO_WET_SHINE_SEALED;
    return oloWetShineUnderSnow(shine, snowWeight);
}

// Rough ground whose pixel is `metres` wide. From some decimetres on it holds many
// slopes, each with its own highlight: together they are one wide, weak gloss.
float oloWetShineOfManySlopes(float shine, float metres)
{
    return shine * mix(1.0, 0.35, smoothstep(0.2, 3.0, metres));
}

// What a soaked surface that faces up keeps of its colour. From twice the shine of turf
// on it is the same for all, so rock has one colour near and far.
float oloWetColourKept(float shine)
{
    return mix(0.87, 0.72, smoothstep(OLO_WET_SHINE_SOAKED, 2.0 * OLO_WET_SHINE_SOAKED, shine));
}

#endif // WET_SHINE_GLSL
