// =============================================================================
// AgXToneMapping.glsl — Blender's default view transform as a tone curve
// (TonemapOperator::AgX, #2215).
//
// AgX (Troy Sobotka) with the look "AgX - Medium High Contrast", the view KESTREL's
// models are judged in. Where ACES clips a bright colour channel by channel and
// keeps it saturated, this curve lets it run towards white, and it keeps more
// light in the shade: snow in the shade at the same white is 125 159 195 here and
// 89 136 183 under ACES.
//
// The numbers are a least-squares fit to Blender 5.3's own output for 9600 colours
// between 2^-11 and 2^5: mean difference 0.2 (CIEDE2000), 95 % of them below 0.7.
// The curve is a toe and a shoulder of the same slope, so it rises everywhere.
// =============================================================================

#ifndef AGX_TONE_MAPPING_GLSL
#define AGX_TONE_MAPPING_GLSL

// Scene-linear Rec. 709 in, display-linear (gamma 2.2) in [0, 1] out, like the other operators.
vec3 agxToneMapping(vec3 color)
{
    // The channels leak into each other first, so that no single one can clip alone.
    const mat3 inset = mat3(0.733638, 0.078473, 0.054724,
                            0.213570, 0.804277, 0.129544,
                            0.052792, 0.117250, 0.815733);
    const mat3 outset = mat3(1.321490, -0.091798, -0.080911,
                             -0.256815, 1.130946, -0.166869,
                             -0.064675, -0.039148, 1.247781);
    // 16.5 stops, middle grey at 0.606.
    vec3 stops = clamp((log2(max(inset * max(color, vec3(0.0)), vec3(1e-10))) + 12.47393) / 16.5, 0.0, 1.0);

    const float pivotIn = 0.620813;
    const float pivotOut = 0.503432;
    vec3 rise = 2.980190 * (stops - pivotIn);
    vec3 toe = rise / pow(1.0 + pow(abs(rise) / 0.576594, vec3(1.919191)), vec3(1.0 / 1.919191));
    vec3 shoulder = rise / pow(1.0 + pow(abs(rise) / 0.728523, vec3(1.393251)), vec3(1.0 / 1.393251));
    vec3 curved = clamp(pivotOut + mix(toe, shoulder, step(vec3(pivotIn), stops)), 0.0, 1.0);

    // What comes out is a pixel's value; the caller applies the gamma.
    return pow(clamp(outset * curved, 0.0, 1.0), vec3(2.2));
}

#endif // AGX_TONE_MAPPING_GLSL
