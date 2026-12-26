#ifndef OLO_WIND_FIELD_GLSL
#define OLO_WIND_FIELD_GLSL

// The one gust formula (issue #2094). C++ twin: WindField::VelocityAt in
// OloEngine/src/OloEngine/Wind/WindField.h; ShaderUnit_WindField.glsl compares
// the two. No bindings here: foliage passes its own block's snapshot of the
// wind, particles pass WindUBO's.

// Radians per metre along the wind. Mirrors WindField::kGustWaveNumber.
const float OLO_GUST_WAVE_NUMBER = 0.05;

// `direction` is unit length, `gust` is (strength, frequency in Hz) and
// `worldPosition` is scene world space, not render-relative. A strength above 1
// is a lull between gusts, never a reversed wind.
vec3 oloWindVelocity(vec3 direction, float speed, vec2 gust, vec3 worldPosition, float time)
{
    float phase = time * gust.y * 6.2831853 - dot(worldPosition, direction) * OLO_GUST_WAVE_NUMBER;
    return direction * (speed * max(1.0 + gust.x * sin(phase), 0.0));
}

#endif // OLO_WIND_FIELD_GLSL
