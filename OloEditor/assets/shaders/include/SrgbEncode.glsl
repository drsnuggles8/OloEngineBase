// The sRGB transfer function (IEC 61966-2-1), linear light to display-encoded. For a pass that draws after
// the tone map, where colours are display-encoded, and samples an sRGB texture. Values over 1 pass through.

#ifndef OLO_SRGB_ENCODE_GLSL
#define OLO_SRGB_ENCODE_GLSL

vec3 oloLinearToSrgb(vec3 linear)
{
    return mix(12.92 * linear, 1.055 * pow(max(linear, vec3(1e-6)), vec3(1.0 / 2.4)) - 0.055,
               step(vec3(0.0031308), linear));
}

#endif // OLO_SRGB_ENCODE_GLSL
