#type vertex
#version 460 core

#ifdef OLO_VULKAN
// #691 (ADR 0011 §5): on the Vulkan backend vertex data is PULLED —
// binding 57 is the engine-wide vertex-pull binding; the root struct carries
// this buffer's device address, so the SAME 20-byte {vec3 position, vec2 uv}
// stream the attribute path consumes is read by index instead. OLO_VULKAN is
// defined only on the Vulkan shaderc route; the GL branch below is untouched.
layout(std430, binding = 57) readonly buffer OloVertexPull
{
    float v[];
} b_Vertices;

layout(location = 0) out vec2 v_TexCoord;

void main()
{
    int base = gl_VertexIndex * 5;
    vec3 position = vec3(b_Vertices.v[base + 0], b_Vertices.v[base + 1], b_Vertices.v[base + 2]);
    v_TexCoord = vec2(b_Vertices.v[base + 3], b_Vertices.v[base + 4]);
    gl_Position = vec4(position, 1.0);
}
#else
layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec2 a_TexCoord;

layout(location = 0) out vec2 v_TexCoord;

void main()
{
    v_TexCoord = a_TexCoord;
    gl_Position = vec4(a_Position, 1.0);
}
#endif

#type fragment
#version 460 core

layout(location = 0) out vec4 o_Color;

layout(location = 0) in vec2 v_TexCoord;

#include "include/BindlessHeap.glsl"
// Texture uv vs frame uv under a dynamic render scale (#1537).
#include "include/RenderScaleBounds.glsl"
#include "include/SkyDepth.glsl"
#include "include/AgXToneMapping.glsl"

// Heap-bindless conversion (issue #691, bucket 1). The BODY below is
// byte-identical between the two variants — only these declarations move, and
// each names the same TEX_* constant the pass binds with.
#ifdef OLO_BINDLESS
#define u_Texture OLO_HEAP_TEX_2D(0)
#define u_DepthTexture OLO_HEAP_TEX_2D(19)          // TEX_POSTPROCESS_DEPTH
#define u_WaterSurfaceDepth OLO_HEAP_TEX_2D(32)     // TEX_UNDERWATER_WATER_DEPTH
#else
layout(binding = 0) uniform sampler2D u_Texture;
// Scene depth — used by the underwater fog stage to reconstruct eye-space
// distance for the Beer-Lambert falloff. Bound by ToneMapRenderPass.
layout(binding = 19) uniform sampler2D u_DepthTexture;
// Nearest wavy water-surface depth captured by WaterRenderPass (1.0 = no water
// at this pixel). Lets the fog find the real per-pixel water boundary instead
// of assuming a flat plane. Bound by ToneMapRenderPass (TEX_UNDERWATER_WATER_DEPTH).
layout(binding = 32) uniform sampler2D u_WaterSurfaceDepth;
#endif

#define TONEMAP_NONE      0
#define TONEMAP_REINHARD  1
#define TONEMAP_ACES      2
#define TONEMAP_UNCHARTED2 3
#define TONEMAP_AGX       4

// Depth above this (NDC [0,1], 1.0 = far plane) counts as "open water toward the
// sun" — light gets through there. Opaque scene geometry writes a nearer depth and
// reads as an occluder, casting the dark gaps between shafts. This is what makes
// the radial blur produce discrete light shafts from occlusion (§3.3) rather than
// needing a bright source in the colour buffer (there's no sky/sun rendered
// underwater to scatter).
#define GODRAY_OPEN_DEPTH 0.9995
// Sun-source tightness (u_UnderwaterGodRayShape.y) and surface-wave dapple trough
// floor (u_UnderwaterGodRayShape.x) are driven per-water from the WaterComponent;
// see the GodRayShape vec4 in UnderwaterFogUBOData.

// Automatic-exposure result written by AutoExposureAverage.comp.
//   autoExposureState[0] = exposure multiplier; <= 0 means auto-exposure is off
//   this frame, so the manual u_Exposure from the PostProcess UBO is used.
layout(std430, binding = 20) readonly buffer ExposureState
{
    float autoExposureState[];
};

layout(std140, binding = 7) uniform PostProcessUBO
{
    int   u_TonemapOperator;
    float u_Exposure;
    float u_Gamma;
    float u_BloomThreshold;

    float u_BloomIntensity;
    float u_VignetteIntensity;
    float u_VignetteSmoothness;
    float u_ChromaticAberrationIntensity;

    float u_DOFFocusDistance;
    float u_DOFFocusRange;
    float u_DOFBokehRadius;
    float u_MotionBlurStrength;

    int   u_MotionBlurSamples;
    float u_InverseScreenWidth;
    float u_InverseScreenHeight;
    // Deband dither amplitude; 0 disables (tests), the pipeline sets 0.5/255.
    float u_DitherAmplitude;

    float u_TexelSizeX;
    float u_TexelSizeY;
    float u_Near;
    float u_Far;

    // Display output (#1353): DisplayOutput.h. Mode 0 = SDR, the pre-#1353 path.
    int   u_DisplayMode;
    float u_DisplayPaperWhiteNits;
    float u_DisplayUIWhiteNits;
    float u_DisplayPeakNits;

    float u_DisplayMinNits;
    float _ppDisplayPad0;
    float u_DitherOriginX;
    float u_DitherOriginY;
};

#include "include/DisplayEncode.glsl"

// Underwater fog UBO (binding 37) — mirrors UnderwaterFogUBOData. Drives a
// per-pixel water-volume fog: each pixel's view ray is fogged by the length of
// its segment that passes below the water plane, so the waterline is handled
// per pixel (underwater half fogged, above-water half clear) rather than as a
// whole-screen toggle. Flags.x < 0.5 disables it. See water-ocean.md §7.2.
layout(std140, binding = 37) uniform UnderwaterFogBlock
{
    vec4 u_UnderwaterColorAndDensity; // rgb = fog colour, a = per-metre density
    vec4 u_UnderwaterFlags;           // x = active (>0.5), y = waterSurfaceY, z = time, w = eye depth under the drawn surface
    vec4 u_UnderwaterCameraPos;       // xyz = camera world position, w = pad
    vec4 u_UnderwaterRefraction;      // x = strength (UV units, 0 = off), y = scale, z = speed, w = chromatic
    vec4 u_UnderwaterCaustics;        // x = intensity (0 = off), y = scale, z = speed, w = maxDepth
    vec4 u_UnderwaterCausticColor;    // rgb = caustic tint, w = sun-overhead factor max(-sunDir.y, 0)
    vec4 u_UnderwaterGodRay;          // x = intensity (0 = off), y = decay, z = density, w = weight
    vec4 u_UnderwaterGodRaySun;       // x = sampleCount, y = sunScreenU, z = sunScreenV, w = sunInFront (>0.5)
    vec4 u_UnderwaterGodRayColor;     // rgb = shaft tint, w = pad
    vec4 u_UnderwaterGodRayShape;     // x = dappleFloor, y = sunFalloff, zw = pad
    mat4 u_UnderwaterInvViewProj;     // NDC -> world reconstruction
    vec4 u_UnderwaterSurfaceGradient; // xy = rest-plane dY/dX and dY/dZ, z = eye tile's vertical wave band
    vec4 u_UnderwaterSurfaceTileU;    // eye tile footprint rows: |dot(row, vec4(p, 1))| <= 1 on the tile
    vec4 u_UnderwaterSurfaceTileV;    // (all-zero rows cover everything)
};

// How much of the full-screen lens (wobble + god rays) an eye sees: none until it
// is under the surface drawn above it, all of it a quarter metre down, eased
// between so a camera bobbing at the waterline does not pop.
// MUST match UnderwaterCaustics::EyeSubmersion (UnderwaterCaustics.h).
float underwaterEyeSubmersion(float eyeDepth)
{
    return clamp(eyeDepth / 0.25, 0.0, 1.0);
}

// Animated screen-space UV offset for the submerged refraction wobble.
// MUST match UnderwaterCaustics::RefractionOffset (UnderwaterCaustics.h).
vec2 underwaterRefractionOffset(vec2 uv, float time, float strength, float scale, float speed)
{
    if (strength <= 0.0)
        return vec2(0.0);
    float s = clamp(strength, 0.0, 0.1);
    float phase = time * speed;
    float ox = sin(uv.y * scale + phase);
    float oy = cos(uv.x * scale + phase * 0.9 + 1.3);
    return vec2(ox, oy) * s;
}

// One octave of the caustic web — a thin wavy ridge along the zero-contour of a
// pair of drifting sines. MUST match UnderwaterCaustics::CausticOctave.
float underwaterCausticOctave(float x, float y, float t)
{
    float s = (sin(x + t) + sin(y * 1.2 - t * 0.8)) * 0.5;
    float r = max(1.0 - abs(s), 0.0);
    return r * r * r;
}

// Procedural caustic pattern in [0,1] from a world-space XZ point — two octaves
// of wavy ridge lines unioned into a caustic web. MUST match
// UnderwaterCaustics::CausticPattern.
float underwaterCausticPattern(vec2 worldXZ, float time, float scale, float speed)
{
    vec2 q = worldXZ * scale;
    float t = time * speed;
    float o1 = underwaterCausticOctave(q.x, q.y, t);
    float o2 = underwaterCausticOctave(q.x * 1.7 + 5.0, q.y * 1.7 - 3.0, -t * 1.1);
    return max(o1, o2);
}

// Depth fade for caustics. MUST match UnderwaterCaustics::CausticDepthFade.
float underwaterCausticDepthFade(float depthBelowSurface, float maxDepth)
{
    if (depthBelowSurface <= 0.0 || maxDepth <= 0.0)
        return 0.0;
    return clamp(1.0 - depthBelowSurface / maxDepth, 0.0, 1.0);
}

// Broad animated wave pattern in [0,1] (sum of sines, ~half-duty) used to dapple
// the god-ray shafts with the surface waves. Deliberately broader/smoother than the
// sparse seabed caustic web (underwaterCausticPattern) so the modulation survives
// the radial blur's averaging and reads as shimmer rather than washing out.
float underwaterGodRayDapple(vec2 worldXZ, float time, float scale, float speed)
{
    vec2 q = worldXZ * scale;
    float t = time * speed;
    float a = sin(q.x + t) + sin(q.y * 1.3 - t * 0.8) + sin((q.x + q.y) * 0.7 + t * 1.1);
    return clamp(a * (1.0 / 3.0) * 0.5 + 0.5, 0.0, 1.0);
}

// Volumetric light shafts ("god rays", §3.3). Screen-space radial blur of an
// OCCLUSION signal: march from this pixel toward the sun's screen position and, at
// each step, add `weight` (scaled by a per-step decay) whenever the sampled pixel
// is open water toward the sun rather than solid geometry. The result is how much
// unobstructed sunlight reaches along that screen ray — bright where the path to
// the sun is clear, dark in the silhouette of occluders — i.e. crepuscular shafts.
// Occlusion-based on purpose: nothing bright is rendered in the colour buffer
// underwater (no sky/sun), so a colour radial blur would only produce a uniform
// glow; sampling depth lets the shafts come from real geometry occlusion.
// Returns the bounded [0,1] openness scaled by `weight` in each channel (un-tinted
// — the caller applies intensity, the sun-overhead fade and the colour tint). The
// decay normaliser (the sum it divides by) mirrors UnderwaterCaustics::GodRayDecaySum,
// which the CPU contract test pins. `density` controls how far along the screen-space
// ray toward the sun it marches.
vec3 underwaterGodRays(vec2 uv, vec2 sunUV, int samples, float decay, float density, float weight)
{
    // Step from the pixel toward the sun, covering `density` of the screen-space
    // distance over `samples` steps.
    // The march runs in FRAME uv, the space sunUV is in; depth is read at the
    // texture uv of each tap (#1537).
    uv = oloFrameUV(uv);
    vec2 delta = (uv - sunUV) * (density / float(samples));
    vec2 coord = uv;
    float illum = 1.0;
    float accum = 0.0;
    float norm = 0.0;
    for (int i = 0; i < samples; i++)
    {
        coord -= delta;
        illum *= decay; // decay BEFORE the add — matches the CPU mirror's loop
        // Explicit LOD 0: the march UV is data-dependent, so an implicit-derivative
        // sample inside the loop would be undefined; the depth texture has no mips.
        vec2 c = clamp(coord, 0.0, 1.0);
        // Half a texel inside the rendered corner: a tap clamped to the frame
        // edge must not read the first texel of the unrendered margin.
        vec2 depthHalfTexel = 0.5 / vec2(textureSize(u_DepthTexture, 0));
        float depth = textureLod(u_DepthTexture, min(oloTextureUV(c), oloRenderScaleBounds() - depthHalfTexel), 0.0).r;
        float open = step(GODRAY_OPEN_DEPTH, depth); // 1 = clear toward sun, 0 = occluded
        // Localise the source around the sun so shafts radiate from it and fade out,
        // instead of the whole open sky lighting up uniformly (a white wash).
        vec2 toSun = c - sunUV;
        float disk = exp(-dot(toSun, toSun) * u_UnderwaterGodRayShape.y);
        accum += open * disk * illum;
        norm += illum; // = sum of decay^i (the normaliser; UnderwaterCaustics::GodRayDecaySum)
    }
    // Normalised openness toward the sun in [0,1] (1 = wholly unobstructed). Dividing
    // by the decay sum makes the shaft brightness BOUNDED and independent of the
    // sample count, so quality/intensity changes can't blow the frame to white.
    // `weight` is the shaft strength; the caller then applies intensity + sun fade.
    float openness = (norm > 1e-5) ? accum / norm : 0.0;

    // Surface-wave dapple: modulate the shaft by the animated wave pattern where THIS
    // pixel's view ray crosses the water surface, so the shafts shimmer with the
    // waves. Applied once per pixel at full resolution — NOT inside the march — so it
    // isn't averaged away by the radial blur (and it's far cheaper: one reconstruction
    // instead of one per sample). Reuses the caustic scale/speed so the shimmer and
    // the seabed caustics ride the same waves.
    float dapple = 1.0;
    vec4 farH = u_UnderwaterInvViewProj * vec4(uv * 2.0 - 1.0, 1.0, 1.0);
    vec3 dir = farH.xyz / farH.w - u_UnderwaterCameraPos.xyz;
    float riseFromPlane = dir.y - dot(u_UnderwaterSurfaceGradient.xy, dir.xz);
    if (riseFromPlane > 1e-4)
    {
        // The eye can be submerged by a crest above the still plane.
        float tHit = max(u_UnderwaterFlags.w, 0.0) / riseFromPlane;
        vec3 hit = u_UnderwaterCameraPos.xyz + dir * tHit;
        float pat = underwaterGodRayDapple(hit.xz, u_UnderwaterFlags.z,
                                           u_UnderwaterCaustics.y, u_UnderwaterCaustics.z);
        dapple = mix(u_UnderwaterGodRayShape.x, 1.0, pat);
    }
    return vec3(openness * weight * dapple);
}

// The slope a captured surface point slides along to the eye's column: the eye
// tile's own where that tile drew it, none for a surface another tile drew. The
// eye tile drew a point over its footprint AND within its wave band of its
// plane; another tile over the same footprint lies off that plane.
// MUST match UnderwaterFog::PixelSurfaceGradient (UnderwaterFog.h).
vec2 underwaterPixelSurfaceGradient(vec3 surface)
{
    vec4 p = vec4(surface, 1.0);
    bool overFootprint = abs(dot(u_UnderwaterSurfaceTileU, p)) <= 1.0 && abs(dot(u_UnderwaterSurfaceTileV, p)) <= 1.0;
    float planeY = u_UnderwaterFlags.y + dot(u_UnderwaterSurfaceGradient.xy, surface.xz - u_UnderwaterCameraPos.xz);
    bool onPlane = abs(surface.y - planeY) <= u_UnderwaterSurfaceGradient.z;
    return (overFootprint && onPlane) ? u_UnderwaterSurfaceGradient.xy : vec2(0.0);
}

// Length of the part of segment [camPos -> worldPos] below the water plane.
// MUST match UnderwaterFog::UnderwaterSegmentLength (UnderwaterFog.h).
float underwaterSegmentLength(vec3 camPos, vec3 worldPos, float waterY, vec2 gradient)
{
    bool camUnder = camPos.y < waterY;
    float fragmentY = worldPos.y - dot(gradient, worldPos.xz - camPos.xz);
    bool fragUnder = fragmentY < waterY;
    if (camUnder && fragUnder)
        return length(worldPos - camPos);
    if (!camUnder && !fragUnder)
        return 0.0;
    float dy = fragmentY - camPos.y;
    if (abs(dy) < 1e-6)
        return 0.0;
    float tCross = (waterY - camPos.y) / dy;
    vec3 crossPoint = camPos + (worldPos - camPos) * tCross;
    return camUnder ? length(crossPoint - camPos) : length(worldPos - crossPoint);
}

// Whether the eye itself is in the water, for the fog: 0 in the air, 1 from five
// centimetres under the surface drawn above it. This is NOT the lens weight
// above. The wobble is a look and eases in over a quarter metre; the fog is the
// water in front of the eye, and an eye a hand's breadth under has all of it:
// eased like the lens, a camera at the waterline saw two thirds of the way
// through the sea to its bed. The five centimetres are the width of a lens, so
// the crossing takes a few frames and not one.
// MUST match UnderwaterFog::EyeInWater (UnderwaterFog.h).
float underwaterEyeInWater(float eyeDepth)
{
    return clamp(eyeDepth / 0.05, 0.0, 1.0);
}

// How much of the underwater shading a pixel takes, given the height of the
// water surface in front of it: the one the water pass drew there, or the still
// plane where it drew none. A surface BELOW the eye is seen from above: the water
// shader has already put its reflection and its own depth tint there, and fog
// laid over that replaces the whole sea with one flat colour. So an eye in the
// air leaves such a pixel alone; an eye in the water (eyeInWater, above) has
// water between it and everything, and fogs it. A surface ABOVE the eye is a
// crest's underside, with water on this side of it, and is always fogged.
// MUST match UnderwaterFog::SurfacePixelFogShare (UnderwaterFog.h).
float underwaterSurfacePixelFogShare(float cameraY, float surfaceY, float eyeInWater)
{
    return (cameraY >= surfaceY) ? clamp(eyeInWater, 0.0, 1.0) : 1.0;
}

// Underwater shading for this pixel: adds animated caustics to the submerged
// surface radiance (§7.1) and then applies Beer-Lambert absorption over the
// underwater segment of the view ray (§7.2). The fog blend mirrors UnderwaterFog
// (UnderwaterFog.h) and the caustic math mirrors UnderwaterCaustics
// (UnderwaterCaustics.h); both are pinned by the WaterRendering tests.
// eyeInWater is underwaterEyeInWater of the eye's depth (see main).
vec3 applyUnderwaterFog(vec3 color, vec2 uv, float eyeInWater)
{
    if (u_UnderwaterFlags.x < 0.5)
        return color;

    vec3 drawn = color;
    float depth = texture(u_DepthTexture, uv).r;
    // Reconstruct the world position of the opaque geometry (or far plane) at
    // this pixel; the segment between the camera and it that lies underwater is
    // what absorbs light.
    vec4 ndc = vec4(oloFrameUV(uv) * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    vec4 worldH = u_UnderwaterInvViewProj * ndc;
    vec3 worldPos = worldH.xyz / worldH.w;

    // Express the sampled surface height at the camera's XZ. A captured
    // wave offsets the local rest plane; an uncaptured pixel uses the rest plane.
    // A surface another tile drew keeps its own height: the eye tile's slope
    // does not describe it.
    float surfaceY = u_UnderwaterFlags.y;
    vec2 gradient = u_UnderwaterSurfaceGradient.xy;
    // The nearest of the four texels around uv, never a blend: at a water
    // silhouette a filtered sample mixes surface depth with "no water" and
    // reconstructs a point beyond the tile, which reads as another tile's
    // surface. It shows where the capture is coarser than this pass (upscaling).
    vec4 wTaps = textureGather(u_WaterSurfaceDepth, uv, 0);
    float wDepth = min(min(wTaps.x, wTaps.y), min(wTaps.z, wTaps.w));
    if (!oloDepthIsSky(wDepth))
    {
        vec4 sNdc = vec4(oloFrameUV(uv) * 2.0 - 1.0, wDepth * 2.0 - 1.0, 1.0);
        vec4 sH = u_UnderwaterInvViewProj * sNdc;
        vec3 surface = sH.xyz / sH.w;
        gradient = underwaterPixelSurfaceGradient(surface);
        surfaceY = surface.y - dot(gradient, surface.xz - u_UnderwaterCameraPos.xz);
    }
    float share = underwaterSurfacePixelFogShare(u_UnderwaterCameraPos.y, surfaceY, eyeInWater);

    // Caustics (§7.1): animated light projected onto submerged geometry. Added to
    // the surface radiance BEFORE the Beer-Lambert absorption below, so distant
    // caustics fade into the fog exactly like the rest of the seabed's light.
    // Derivatives are taken in uniform control flow (this whole function is gated
    // by the UBO-uniform Active flag), then the per-pixel terms branch.
    vec3 dPdx = dFdx(worldPos);
    vec3 dPdy = dFdy(worldPos);
    vec3 nCross = cross(dPdx, dPdy);
    vec3 geoN = (dot(nCross, nCross) > 1e-12) ? normalize(nCross) : vec3(0.0, 1.0, 0.0);
    // The cross product's sign follows the framebuffer's y axis, which points down
    // on Vulkan: the seabed read as a ceiling there and lost its caustics. What the
    // camera sees faces the camera.
    if (dot(geoN, u_UnderwaterCameraPos.xyz - worldPos) < 0.0)
        geoN = -geoN;
    if (depth < 0.9999 && u_UnderwaterCaustics.x > 0.0)
    {
        float upFacing = max(geoN.y, 0.0);
        float localSurfaceY = surfaceY + dot(gradient, worldPos.xz - u_UnderwaterCameraPos.xz);
        float fade = underwaterCausticDepthFade(localSurfaceY - worldPos.y, u_UnderwaterCaustics.w);
        float pattern = underwaterCausticPattern(worldPos.xz, u_UnderwaterFlags.z,
                                                 u_UnderwaterCaustics.y, u_UnderwaterCaustics.z);
        float caustic = pattern * fade * upFacing * u_UnderwaterCausticColor.w * u_UnderwaterCaustics.x;
        color += u_UnderwaterCausticColor.rgb * caustic;
    }

    float underwaterDist = underwaterSegmentLength(u_UnderwaterCameraPos.xyz, worldPos, surfaceY, gradient);

    float density = clamp(u_UnderwaterColorAndDensity.a, 0.0, 10.0);
    float transmittance = exp(-density * underwaterDist);
    vec3 fogColor = u_UnderwaterColorAndDensity.rgb;
    vec3 fogged = color * transmittance + fogColor * (1.0 - transmittance);
    // Blended at the end, not returned early: the derivatives above want uniform
    // control flow.
    return mix(drawn, fogged, share);
}

vec3 reinhardToneMapping(vec3 color)
{
    return color / (color + vec3(1.0));
}

vec3 acesToneMapping(vec3 color)
{
    const float a = 2.51;
    const float b = 0.03;
    const float c = 2.43;
    const float d = 0.59;
    const float e = 0.14;
    return clamp((color * (a * color + b)) / (color * (c * color + d) + e), 0.0, 1.0);
}

vec3 uncharted2ToneMapping(vec3 color)
{
    const float A = 0.15;
    const float B = 0.50;
    const float C = 0.10;
    const float D = 0.20;
    const float E = 0.02;
    const float F = 0.30;
    return ((color * (A * color + C * B) + D * E) / (color * (A * color + B) + D * F)) - E / F;
}

void main()
{
    // Submerged refraction distortion (§7.2, bullet 2): when the camera is below
    // the surface, wobble the scene-colour sample UV and split RGB for a cheap
    // chromatic refraction. Gated on the underwater flag so above-water rendering
    // is bit-for-bit unchanged. The depth/world reconstruction in
    // applyUnderwaterFog still uses the TRUE pixel UV (v_TexCoord) so fog distance
    // and caustic projection stay geometrically correct.
    //
    // "Below the surface" is NOT the underwater flag. The scene raises that flag
    // from a wave's reach ABOVE the still surface (two metres, more on an FFT
    // sea) so the per-pixel fog in applyUnderwaterFog can follow a crest across
    // the lens. The wobble and the shafts are full-screen: gated on the flag
    // alone they bent the whole frame, with coloured edges, for any camera that
    // was merely low over the water. They take the eye's own depth instead,
    // under the surface DRAWN above it (the scene samples the waves at the
    // camera, so an eye in a trough is in the air and one in a crest is not).
    float eyeSubmersion = (u_UnderwaterFlags.x >= 0.5)
        ? underwaterEyeSubmersion(u_UnderwaterFlags.w)
        : 0.0;

    vec3 hdrColor;
    if (eyeSubmersion > 0.0 && u_UnderwaterRefraction.x > 0.0)
    {
        vec2 off = underwaterRefractionOffset(v_TexCoord, u_UnderwaterFlags.z,
                                              u_UnderwaterRefraction.x * eyeSubmersion,
                                              u_UnderwaterRefraction.y,
                                              u_UnderwaterRefraction.z);
        // The rendered corner (#1537), half a texel in so a bilinear tap at
        // the edge does not blend in the unrendered margin.
        vec2 bounds = oloRenderScaleBounds() - 0.5 / vec2(textureSize(u_Texture, 0));
        vec2 baseUV = clamp(v_TexCoord + off, vec2(0.0), bounds);
        float chroma = u_UnderwaterRefraction.w;
        if (chroma > 0.0)
        {
            vec2 cOff = off * chroma;
            hdrColor.r = texture(u_Texture, clamp(baseUV + cOff, vec2(0.0), bounds)).r;
            hdrColor.g = texture(u_Texture, baseUV).g;
            hdrColor.b = texture(u_Texture, clamp(baseUV - cOff, vec2(0.0), bounds)).b;
        }
        else
        {
            hdrColor = texture(u_Texture, baseUV).rgb;
        }
    }
    else
    {
        hdrColor = texture(u_Texture, v_TexCoord).rgb;
    }

    // Underwater absorption + caustics — applied in linear HDR radiance before
    // exposure so the in-scatter colour is exposed/tonemapped with the rest of
    // the scene.
    hdrColor = applyUnderwaterFog(hdrColor, v_TexCoord, underwaterEyeInWater(u_UnderwaterFlags.w));

    // Volumetric light shafts (§3.3): additive sunlight streaming down through the
    // surface. Gated on the eye being submerged (eyeSubmersion above, not the
    // flag), god rays enabled (intensity), the sun being on screen / in front
    // (GodRaySun.w) and above the horizon (CausticColor.w = sun-overhead factor).
    // Added on top of the fogged image — the shafts are in-scatter toward the
    // eye, not absorbed by the same fog.
    if (eyeSubmersion > 0.0 && u_UnderwaterGodRay.x > 0.0
        && u_UnderwaterGodRaySun.w > 0.5 && u_UnderwaterCausticColor.w > 0.0)
    {
        int samples = clamp(int(u_UnderwaterGodRaySun.x), 1, 256);
        vec3 shafts = underwaterGodRays(v_TexCoord, u_UnderwaterGodRaySun.yz, samples,
                                        u_UnderwaterGodRay.y, u_UnderwaterGodRay.z, u_UnderwaterGodRay.w);
        hdrColor += shafts * (u_UnderwaterGodRay.x * eyeSubmersion) * u_UnderwaterCausticColor.w * u_UnderwaterGodRayColor.rgb;
    }

    // Apply exposure. Auto-exposure (when enabled) writes a positive metered
    // multiplier into autoExposureState[0]. A non-positive sentinel — or an
    // out-of-range value from an unbound buffer when a test/tool drives this
    // shader without the metering pass — falls back to the manual u_Exposure.
    // The finite upper bound keeps a stray read from overflowing the tone-map
    // operators on extreme HDR input.
    float autoExp = autoExposureState[0];
    float exposure = (autoExp > 0.0 && autoExp < 1.0e6) ? autoExp : u_Exposure;
    hdrColor *= exposure;

    vec3 mapped;
    if (u_DisplayMode != OLO_DISPLAY_SDR)
    {
        // HDR output (#1353): scene -> display nits with the BT.2390 EETF to the
        // display's peak (the "None" operator clips at the peak instead), then
        // the composition space -- gamma-encoded, 1.0 = UI white -- so the post
        // chain and the UI compose exactly as they do in SDR. The SDR operators
        // are SDR curves: each compresses to a 1.0 white, which on an HDR
        // display would put every highlight at paper white.
        vec3 nits = oloToneMapForHdrDisplay(hdrColor, u_DisplayPaperWhiteNits, u_DisplayPeakNits, u_DisplayMinNits,
                                            u_TonemapOperator == TONEMAP_NONE);
        mapped = oloNitsToComposition(nits, u_DisplayUIWhiteNits, u_Gamma);
    }
    else
    {
        // Tone mapping
        switch (u_TonemapOperator)
        {
            case TONEMAP_REINHARD:
                mapped = reinhardToneMapping(hdrColor);
                break;
            case TONEMAP_ACES:
                mapped = acesToneMapping(hdrColor);
                break;
            case TONEMAP_UNCHARTED2:
                mapped = uncharted2ToneMapping(hdrColor);
                break;
            case TONEMAP_AGX:
                mapped = agxToneMapping(hdrColor);
                break;
            default:
                mapped = clamp(hdrColor, 0.0, 1.0);
                break;
        }

        // Gamma correction
        mapped = pow(mapped, vec3(1.0 / u_Gamma));
    }

    // Deband dither. Ultra-smooth gradients (distant quay / hazy water)
    // otherwise quantize into a pixel-locked interference weave — the FP16
    // scene buffer collapses the gradient to two adjacent quanta per channel,
    // the R8 AO multiplies its own step lattice in, and the first RGBA8
    // target downstream re-quantizes the beat pattern into visible ±1–2 LSB
    // "goosebumps" that shimmer as the camera moves. One triangular-
    // distributed dither (two IGN taps) at the final shading stage breaks
    // every downstream quantization contour into invisible noise. Static
    // (not frame-animated): without TAA an animated dither would shimmer.
    // Amplitude comes from the pass (0.5/255); an unset uniform defaults to
    // 0 in GL, so operator-property tests that drive this shader directly
    // (ToneMapMonotonicityTest's strict non-decreasing ramp) measure the
    // pure curve without the per-pixel dither.
    // Drawn from the pixel's place in the whole picture: a picture's tile continues its
    // neighbours' pattern (PostProcessSettings::DitherOrigin).
    {
        const vec3 kIGN = vec3(0.06711056, 0.00583715, 52.9829189);
        const vec2 pixel = gl_FragCoord.xy + vec2(u_DitherOriginX, u_DitherOriginY);
        float n1 = fract(kIGN.z * fract(dot(pixel, kIGN.xy)));
        float n2 = fract(kIGN.z * fract(dot(pixel + vec2(47.0, 17.0), kIGN.xy)));
        mapped += (n1 + n2 - 1.0) * u_DitherAmplitude;
    }

    o_Color = vec4(mapped, 1.0);
}
