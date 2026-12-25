// =============================================================================
// AtmosphereSky.glsl - the sky, by day and by night (issues #633, #2190)
//
// One bake pass paints one face of the sky's cube map: the day sky computed from
// the air, the sun's disc, a procedural starfield, the moon disk + glow, the
// twilight cross-fade between them, the weather's cloud cover and an optional
// pattern of clouds (so IBL / SSR / water reflections see the cloudscape).
//
// The day is not computed here. The processor adds up the light along the line of
// sight once for each step of haze, height and sun height (Atmosphere/ClearAir.h)
// and hands over a small table for the sun of this moment; a texel reads it and
// multiplies in how air and haze scatter toward it. The sun's light, the fog and
// the clouds come from the same table. AtmosphereSky.cpp mirrors every function
// here for headless tests.
// =============================================================================

#type vertex
#version 460 core

#ifdef OLO_VULKAN
// #691 (ADR 0011 §5): V1 engine-vertex pull. On the Vulkan route the
// pipeline has no vertex-input state, so attributes are READ from binding 57
// (the engine-wide vertex-pull binding; the root struct carries this buffer's
// device address). This bake draws MeshPrimitives::CreateSkyboxCube(), whose
// stream is the engine `Vertex` (32 B: vec3 position @0, vec3 normal @12,
// vec2 uv @24), so the stride is 8 floats even though this stage only needs
// the position. The GL attribute branch below is untouched.
layout(std430, binding = 57) readonly buffer OloVertexPull
{
    float v[];
} b_Vertices;
#define OLO_PULLED_VERTEX 1
#else
layout(location = 0) in vec3 a_Position;
#endif

layout(std140, binding = 0) uniform CameraMatrices {
    mat4 u_ViewProjection;
    mat4 u_View;
    mat4 u_Projection;
    vec3 u_CameraPosition;
    float _padding0;
};

layout(location = 0) out vec3 v_LocalPos;

void main()
{
#ifdef OLO_PULLED_VERTEX
    int vertBase = gl_VertexIndex * 8;
    vec3 a_Position = vec3(b_Vertices.v[vertBase + 0], b_Vertices.v[vertBase + 1], b_Vertices.v[vertBase + 2]);
#endif
    v_LocalPos = a_Position;
    gl_Position = u_ViewProjection * vec4(a_Position, 1.0);
}

#type fragment
#version 460 core

layout(location = 0) in vec3 v_LocalPos;
layout(location = 0) out vec4 o_Color;

// ClearAir::SkyTable's shape.
#define SKY_ROWS 32
#define GROUND_ROWS 16
#define SKY_TURNS 6
#define SKY_TEXELS 288 // (SKY_ROWS + GROUND_ROWS) * SKY_TURNS

#define SKY_PI 3.14159265359

// AtmosphereSkyUBO (AtmosphereSky.h), at ShaderBindingLayout::UBO_ATMOSPHERE_SKY (52).
layout(std140, binding = 52) uniform AtmosphereSkyData {
    vec4 u_SunDirection;  // xyz = toward-sun unit vec, w = cos(angular radius the disc is drawn with)
    vec4 u_SunDisk;       // rgb = radiance at the disc's centre, w = the horizon's height (radians, <= 0)
    vec4 u_CloudCover;    // rgb = radiance of a closed cover overhead, w = share of the sky behind it
    vec4 u_CloudTint;     // rgb = radiance of a cloud of the pattern, w = the ground's radiance under a closed cover over the cover's overhead
    vec4 u_MeanLight;     // rgb = read by the processor only, w = brightness of the moon's disc at its centre
    vec4 u_MoonDirection; // xyz = toward moon (unit), w = cos(angular radius the disk is drawn with)
    vec4 u_NightParams;   // x = night blend, y = star intensity, z = moon intensity, w = night brightness
    vec4 u_NightParams2;  // x = star rotation (rad), y = moon illuminated fraction,
                          // z = cloud coverage, w = a closed cover at the horizon over overhead
    vec4 u_SkyAir[SKY_TEXELS];  // rgb = scattered once by air, without its phase function
    vec4 u_SkyHaze[SKY_TEXELS]; // rgb = scattered once by haze, without its phase function
    vec4 u_SkyEven[SKY_TEXELS]; // rgb = the even glow and the lit ground
};

// A disc's brightness from its rim (0) to its centre (1). Mirrors DiskShape (AtmosphereSky.cpp).
float diskShape(float cosAngle, float cosRadius)
{
    return smoothstep(0.0, 1.0, clamp((cosAngle - cosRadius) / max(1.0 - cosRadius, 1e-7), 0.0, 1.0));
}

// ── Day: mirrors ClearAir::SkyRadiance ──

vec3 clearAirSky(vec3 viewDir, float elevation)
{
    vec3 sunDir = u_SunDirection.xyz;
    float horizon = u_SunDisk.w;

    // Rows are finest at the horizon; sky and ground have their own, so that
    // neither bleeds into the other.
    bool sky = elevation >= horizon;
    float span = 0.5 * SKY_PI + (sky ? -horizon : horizon);
    float share = sqrt(clamp(abs(elevation - horizon) / span, 0.0, 1.0));
    int rows = sky ? SKY_ROWS : GROUND_ROWS;
    float row = share * float(rows - 1);
    int low = min(int(row), rows - 2);
    float alongRow = row - float(low);

    float lengths = sqrt(dot(viewDir.xz, viewDir.xz) * dot(sunDir.xz, sunDir.xz));
    float cosTurn = lengths > 1e-6 ? dot(viewDir.xz, sunDir.xz) / lengths : 1.0;
    float turn = clamp(0.5 - 0.5 * cosTurn, 0.0, 1.0) * float(SKY_TURNS - 1);
    int left = min(int(turn), SKY_TURNS - 2);
    float alongTurn = turn - float(left);

    int at = (low + (sky ? 0 : SKY_ROWS)) * SKY_TURNS + left;
    vec4 w = vec4((1.0 - alongRow) * (1.0 - alongTurn), (1.0 - alongRow) * alongTurn,
                  alongRow * (1.0 - alongTurn), alongRow * alongTurn);
    vec3 air = u_SkyAir[at].rgb * w.x + u_SkyAir[at + 1].rgb * w.y +
               u_SkyAir[at + SKY_TURNS].rgb * w.z + u_SkyAir[at + SKY_TURNS + 1].rgb * w.w;
    vec3 haze = u_SkyHaze[at].rgb * w.x + u_SkyHaze[at + 1].rgb * w.y +
                u_SkyHaze[at + SKY_TURNS].rgb * w.z + u_SkyHaze[at + SKY_TURNS + 1].rgb * w.w;
    vec3 even = u_SkyEven[at].rgb * w.x + u_SkyEven[at + 1].rgb * w.y +
                u_SkyEven[at + SKY_TURNS].rgb * w.z + u_SkyEven[at + SKY_TURNS + 1].rgb * w.w;

    // Air scatters forward and back alike, haze mostly forward (Cornette-Shanks, g = 0.8).
    float c = clamp(dot(viewDir, sunDir), -1.0, 1.0);
    const float g = 0.8;
    float spread = 1.0 + g * g - 2.0 * g * c;
    float airPhase = 3.0 / (16.0 * SKY_PI) * (1.0 + c * c);
    float hazePhase = 3.0 / (8.0 * SKY_PI) * (1.0 - g * g) * (1.0 + c * c) / ((2.0 + g * g) * spread * sqrt(spread));
    return air * airPhase + haze * hazePhase + even;
}

// The light under a closed cloud cover: three times as bright overhead as at the
// horizon (CIE standard overcast sky) over dark land and more even over snow, and what
// the ground throws back of it.
// Mirrors AtmosphereSky::DaylightAtDirection.
vec3 closedCover(vec3 viewDir, float elevation)
{
    return u_CloudCover.rgb * (elevation >= u_SunDisk.w ? mix(u_NightParams2.w, 1.0, max(viewDir.y, 0.0)) : u_CloudTint.w);
}

vec3 daylight(vec3 viewDir, float elevation)
{
    return mix(clearAirSky(viewDir, elevation), closedCover(viewDir, elevation), u_CloudCover.w);
}

vec3 dayLayer(vec3 viewDir)
{
    float elevation = asin(clamp(viewDir.y, -1.0, 1.0));
    vec3 day = daylight(viewDir, elevation);
    // The land takes over within three degrees below the horizon (kLandFadesIn).
    float below = (u_SunDisk.w - elevation) / 0.0523599;
    if (below > 0.0 && below < 1.0)
    {
        float up = u_SunDisk.w + 1.0e-3;
        vec3 edge = daylight(vec3(viewDir.xz * (cos(up) / max(cos(elevation), 1.0e-4)), sin(up)).xzy, up);
        day = mix(edge, day, below * below * (3.0 - 2.0 * below));
    }
    float c = dot(viewDir, u_SunDirection.xyz);
    if (c > u_SunDirection.w && elevation >= u_SunDisk.w)
        day += u_SunDisk.rgb * diskShape(c, u_SunDirection.w);
    return day;
}

// ── Night half — mirrored CPU-side in AtmosphereSky.cpp ──
//
// GOLDEN COUPLING: the star hash / positions / brightness below feed the
// Atmosphere_Night{Clear,Overcast,Storm} visual goldens
// (OloEngine/tests/Rendering/PropertyTests/AtmosphereVisualEvidenceTest.cpp).
// Any change here relocates or re-lights the star field, so it MUST rebake
// those goldens in the SAME PR — run the test with --olo-golden-rebase
// on the baseline GPU. Skipping it leaves the night cells permanently red
// (see issue #754: f4fef24b changed this hash but did not rebase, and the
// red normalised as "the expected failure" for 10 days).

// Integer bit-mixer (PCG output permutation). Mirrors PcgHash
// (AtmosphereSky.cpp) EXACTLY: unsigned wrap, shift and xor are bit-defined
// operations, so every vendor and the CPU produce identical results.
//
// This replaces the classic `fract(sin(dot(p, k)) * 43758.5453)` hash, which
// is NOT portable. That hash feeds sin() an argument in the tens of thousands,
// where a 1-ULP difference in the argument moves the result by a large
// fraction of a period; NVIDIA and Mesa do not implement sin() to identical
// precision there, so the *= 43758 and fract() amplified the disagreement into
// completely different values. The stars therefore landed in different places
// on different GPUs, and the C++ mirror (std::sin) could match neither.
uint pcgHash(uint v)
{
    uint state = v * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

// Mirrors HashCell (AtmosphereSky.cpp). Integer lattice cell -> uint.
uint hashCell(ivec3 c, uint seed)
{
    uint h = pcgHash(uint(c.x) ^ 0x9E3779B9u);
    h = pcgHash(h ^ uint(c.y) ^ 0x85EBCA6Bu);
    h = pcgHash(h ^ uint(c.z) ^ 0xC2B2AE35u);
    return pcgHash(h ^ seed);
}

// Mirrors Hash1 (AtmosphereSky.cpp). Result in [0,1).
// Masked to 24 bits so the uint->float conversion is EXACT on every
// implementation (a float mantissa holds 24 bits), and scaled by a power of
// two so the divide introduces no rounding of its own.
float hash1(ivec3 c, uint seed)
{
    return float(hashCell(c, seed) & 0xFFFFFFu) * (1.0 / 16777216.0);
}

// Mirrors Hash3 (AtmosphereSky.cpp).
vec3 hash3(ivec3 c)
{
    return vec3(hash1(c, 0u), hash1(c, 1u), hash1(c, 2u));
}

// Mirrors StarField (AtmosphereSky.cpp).
float starField(vec3 dir, float rotation, float intensity)
{
    float c = cos(rotation);
    float s = sin(rotation);
    vec3 d = vec3(c * dir.x + s * dir.z, dir.y, -s * dir.x + c * dir.z);

    // `dir` is unit, so p stays within +/-60 and the cell index converts to
    // int exactly. A 1-ULP disagreement in cos/sin between vendors now only
    // matters exactly on a cell boundary, instead of re-rolling every star.
    vec3 p = d * 60.0;
    vec3 cellF = floor(p);
    ivec3 cell = ivec3(cellF);
    vec3 f = p - cellF;
    vec3 starPos = hash3(cell);
    float dist = length(f - starPos);
    float lum = pow(hash1(cell, 3u), 14.0);
    float star = (1.0 - smoothstep(0.0, 0.18, dist)) * lum;
    return star * intensity * 60.0;
}

// The night sky without its lights. Mirrors NightGradient (AtmosphereSky.cpp).
vec3 nightGradient(float up)
{
    vec3 night = mix(vec3(0.035, 0.045, 0.085), vec3(0.010, 0.013, 0.026), clamp(up, 0.0, 1.0));
    return night * (1.0 + 1.5 * u_NightParams2.y * min(u_NightParams.z, 1.0));
}

// Mirrors NightLayer (AtmosphereSky.cpp).
vec3 nightLayer(vec3 dir)
{
    vec3 moonDir = u_MoonDirection.xyz;
    float starIntensity = u_NightParams.y;
    float moonIntensity = u_NightParams.z;
    float nightBrightness = u_NightParams.w;
    float starRotation = u_NightParams2.x;

    vec3 night = nightGradient(dir.y);

    float cosGamma = clamp(dot(dir, moonDir), -1.0, 1.0);
    night += vec3(0.28, 0.33, 0.42) * (pow(max(cosGamma, 0.0), 24.0) * 0.6 * moonIntensity);

    if (cosGamma > u_MoonDirection.w)
    {
        night += vec3(0.95, 0.93, 0.88) * (u_MeanLight.w * diskShape(cosGamma, u_MoonDirection.w));
    }

    night += vec3(0.9, 0.95, 1.0) *
             (starField(dir, starRotation, starIntensity) * smoothstep(-0.05, 0.15, dir.y));

    return night * nightBrightness;
}

// ── Bake-time cloud tint — mirrors Hash12/ValueNoise2D/CloudFBM (AtmosphereSky.cpp) ──

float hash12(vec2 p)
{
    return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453);
}

float valueNoise2D(vec2 p)
{
    vec2 i = floor(p);
    vec2 f = p - i;
    vec2 u = f * f * (3.0 - 2.0 * f);
    float a = hash12(i);
    float b = hash12(i + vec2(1.0, 0.0));
    float c = hash12(i + vec2(0.0, 1.0));
    float d = hash12(i + vec2(1.0, 1.0));
    return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}

float cloudFBM(vec2 p)
{
    float sum = 0.0;
    float amp = 0.5;
    vec2 q = p;
    for (int i = 0; i < 3; ++i)
    {
        sum += amp * valueNoise2D(q);
        q *= 2.17;
        amp *= 0.5;
    }
    return sum;
}

void main()
{
    vec3 viewDir = normalize(v_LocalPos);
    float nightBlend = clamp(u_NightParams.x, 0.0, 1.0);

    vec3 day = (nightBlend < 1.0) ? dayLayer(viewDir) : vec3(0.0);
    vec3 night = (nightBlend > 0.0) ? nightLayer(viewDir) : vec3(0.0);
    vec3 sky = mix(day, night, nightBlend);

    float coverage = u_NightParams2.z;
    if (coverage > 0.0 && viewDir.y > 0.02)
    {
        vec2 uv = viewDir.xz / (viewDir.y + 0.18) * 0.55;
        float fbm = cloudFBM(uv);
        // Damped to a TINT (max ~0.7 opacity at full storm coverage): the
        // real clouds are the raymarched layer — this only keeps IBL and
        // reflections from staying cloudless-blue under an overcast sky.
        // Tuned live: an undamped mix washed the whole cubemap white.
        float cloud = smoothstep(1.05 - coverage, 1.25 - coverage, fbm) *
                      smoothstep(0.02, 0.12, viewDir.y) *
                      (0.25 + 0.45 * coverage);
        vec3 nightCloud = vec3(0.05, 0.06, 0.08) * u_NightParams.w;
        sky = mix(sky, mix(u_CloudTint.rgb, nightCloud, nightBlend), cloud);
    }

    o_Color = vec4(max(sky, vec3(0.0)), 1.0);
}
