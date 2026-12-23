// The screen-space class pattern of a terrain data overlay (TerrainDataOverlay.h, #2207).
//
// Each texel of an overlay's image carries its class's TerrainOverlayPattern in the low three
// bits of its alpha. The marks are drawn here, in the pixels of the frame, not baked into the
// image: an image over 10 km has 5 m texels, so a baked dot was a 15 m square. Drawn here they
// have one size and one spacing at any distance, slope and resolution. The colour comes from the
// filtered image; the pattern from the texel under the fragment, because bits do not filter.
//
// u_DecalParams.w is the spacing of the marks in pixels of a 1080-line frame; 0 is a plain decal,
// whose alpha means only opacity.
//
// The CPU mirror, and a counted guard on the lines it copies:
// OloEngine/tests/Rendering/DecalPatternContractTest.cpp. Change both together.
#ifndef OLO_DECAL_PATTERN_GLSL
#define OLO_DECAL_PATTERN_GLSL

// Never closer together than this many pixels of the rendered frame, or a small frame shows a tint.
const float OLO_DECAL_PATTERN_LEAST_PERIOD = 5.0;
// A line's width and a dot's diameter, as shares of the spacing.
const float OLO_DECAL_PATTERN_LINE = 0.18;
const float OLO_DECAL_PATTERN_DOT = 0.32;
// How far a mark moves the class colour: towards white on a colour darker than the limit, else towards black.
const float OLO_DECAL_PATTERN_STRENGTH = 0.45;
const float OLO_DECAL_PATTERN_LIGHTEN_BELOW = 0.2;

// TerrainOverlayPattern, value for value.
const int OLO_DECAL_PATTERN_DIAGONAL = 1;
const int OLO_DECAL_PATTERN_ANTI_DIAGONAL = 2;
const int OLO_DECAL_PATTERN_CROSS_HATCH = 3;
const int OLO_DECAL_PATTERN_DOTS = 4;
const int OLO_DECAL_PATTERN_HORIZONTAL = 5;
const int OLO_DECAL_PATTERN_VERTICAL = 6;

int oloDecalPatternCode(float alpha)
{
    return int(alpha * 255.0 + 0.5) & 7;
}

// The pixel of the rendered frame, counted from its top left corner on both backends: frame uv
// runs up on OpenGL and down on Vulkan, where the projection's y scale is negative.
vec2 oloDecalPatternPixel(vec2 frameUV, vec2 frameSize, float projectionYScale)
{
    return vec2(frameUV.x, projectionYScale < 0.0 ? frameUV.y : 1.0 - frameUV.y) * frameSize;
}

float oloDecalPatternPeriod(float period, float frameHeight)
{
    return max(period * frameHeight / 1080.0, OLO_DECAL_PATTERN_LEAST_PERIOD);
}

// Distance from `at` to the nearest multiple of `period`.
float oloDecalPatternOffset(float at, float period)
{
    return abs(at - period * floor(at / period + 0.5));
}

// How much of the pixel a line covers, `width` pixels wide.
float oloDecalPatternLine(float at, float period, float width)
{
    return clamp(0.5 + width * 0.5 - oloDecalPatternOffset(at, period), 0.0, 1.0);
}

// How much of the pixel `pattern`'s marks cover. A diagonal rises to the right, as "/" does.
float oloDecalPatternMark(int pattern, vec2 pixel, float period)
{
    float width = max(period * OLO_DECAL_PATTERN_LINE, 1.0);
    float diagonal = oloDecalPatternLine((pixel.x + pixel.y) * 0.70710678, period, width);
    float antiDiagonal = oloDecalPatternLine((pixel.x - pixel.y) * 0.70710678, period, width);
    if (pattern == OLO_DECAL_PATTERN_DIAGONAL)
        return diagonal;
    if (pattern == OLO_DECAL_PATTERN_ANTI_DIAGONAL)
        return antiDiagonal;
    if (pattern == OLO_DECAL_PATTERN_CROSS_HATCH)
        return max(diagonal, antiDiagonal);
    if (pattern == OLO_DECAL_PATTERN_DOTS)
    {
        vec2 offset = vec2(oloDecalPatternOffset(pixel.x, period), oloDecalPatternOffset(pixel.y, period));
        return clamp(0.5 + max(period * OLO_DECAL_PATTERN_DOT, 1.5) * 0.5 - length(offset), 0.0, 1.0);
    }
    if (pattern == OLO_DECAL_PATTERN_HORIZONTAL)
        return oloDecalPatternLine(pixel.y, period, width);
    if (pattern == OLO_DECAL_PATTERN_VERTICAL)
        return oloDecalPatternLine(pixel.x, period, width);
    return 0.0;
}

// `color` with a mark over it that covers `mark` of the pixel. A mark also hides a little more of
// the ground, so it reads the same on snow and on rock.
vec4 oloDecalPatterned(vec4 color, float mark)
{
    float strength = mark * OLO_DECAL_PATTERN_STRENGTH;
    bool dark = dot(color.rgb, vec3(0.2126, 0.7152, 0.0722)) < OLO_DECAL_PATTERN_LIGHTEN_BELOW;
    vec3 marked = dark ? mix(color.rgb, vec3(1.0), strength) : color.rgb * (1.0 - strength);
    return vec4(marked, color.a > 0.0 ? mix(color.a, 1.0, strength * 0.5) : 0.0);
}

#endif
