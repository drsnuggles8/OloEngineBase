// GBufferNormalEncode.glsl — the G-Buffer's octahedral world-normal encoder.
// Every G-Buffer writer stores normals through THIS definition, and every
// reader decodes the inverse (OctDecodeGB in DeferredLightingShared.glsl,
// GBufferRaySurface.glsl, SpatialDenoise.glsl, the SSGI/SSR/contact-shadow and
// ray-traced passes). ShaderStageContractTest pins that no writer carries a
// copy of its own.
#ifndef GBUFFER_NORMAL_ENCODE_GLSL
#define GBUFFER_NORMAL_ENCODE_GLSL

// The nearest value a 16-bit float holds (issue #1874). RT1 is RGBA16F, and
// the target's own float-to-half conversion is implementation-defined: on
// NVIDIA OpenGL it rounds toward zero, so a stored normal was off by up to a
// whole half-float step and biased toward the octahedral origin. That is
// 0.02 degrees, which is half the cosine on a pixel lit at N.L = 0.0006
// (DeferredPointLightParitySceneTest's silhouette pixel). A value already on
// the half grid converts exactly under any rounding mode.
float oloRoundToHalfFloat(float x)
{
    // x = m * 2^e with |m| in [0.5, 1): a half keeps 11 significant bits,
    // and below 2^-14 its subnormals keep a fixed step of 2^-24.
    int e;
    frexp(x, e);
    float halfStep = exp2(float(max(e, -13) - 11));
    return roundEven(x / halfStep) * halfStep;
}

vec2 octEncodeGB(vec3 n)
{
    n /= (abs(n.x) + abs(n.y) + abs(n.z));
    if (n.z < 0.0)
        n.xy = (1.0 - abs(n.yx)) * vec2(n.x >= 0.0 ? 1.0 : -1.0,
                                        n.y >= 0.0 ? 1.0 : -1.0);
    return vec2(oloRoundToHalfFloat(n.x), oloRoundToHalfFloat(n.y));
}

#endif // GBUFFER_NORMAL_ENCODE_GLSL
