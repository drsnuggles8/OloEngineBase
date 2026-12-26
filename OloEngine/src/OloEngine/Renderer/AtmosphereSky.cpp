#include "OloEnginePCH.h"
#include "OloEngine/Renderer/AtmosphereSky.h"
#include "OloEngine/Renderer/Commands/CommandDispatch.h"

#include "OloEngine/Renderer/EnvironmentMap.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"
#include "OloEngine/Renderer/SkyCubemapBake.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Renderer/UniformBuffer.h"

#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace OloEngine
{
    namespace
    {
        [[nodiscard("pure computation; discarding the result makes the call a no-op")]] f32 SanitizeClamped(f32 v, f32 lo, f32 hi, f32 fallback)
        {
            return std::isfinite(v) ? std::clamp(v, lo, hi) : fallback;
        }

        [[nodiscard("pure computation; discarding the result makes the call a no-op")]] glm::vec3 SanitizeDirection(const glm::vec3& v, const glm::vec3& fallback)
        {
            const bool finite = std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
            const f32 length = finite ? glm::length(v) : 0.0f;
            return length > 1e-4f && std::isfinite(length) ? v / length : fallback;
        }

        // ── CPU mirrors of the AtmosphereSky.glsl night-layer helpers ──
        // Keep BOTH sides in sync — the shader names each mirrored function.
        //
        // GOLDEN COUPLING: this star path also feeds the Atmosphere_Night*
        // visual goldens (AtmosphereVisualEvidenceTest.cpp). Changing the hash
        // relocates every star, so it MUST rebake those goldens in the SAME PR
        // (--olo-golden-rebase) — see the matching note in the shader and
        // issue #754.
        //
        // The hash chain below IS bit-exact against the shader (integer ops
        // only), so which lattice cell holds a star, and where in that cell it
        // sits, agree between the CPU and every GPU vendor. The surrounding
        // float math (cos/sin/pow/smoothstep/length) is still only
        // structurally identical, so brightness may differ in the last ULP —
        // that is a smooth, sub-quantisation difference, not a star moving.

        // Integer bit-mixer (PCG output permutation). Mirrors pcgHash
        // (AtmosphereSky.glsl) EXACTLY — unsigned wraparound, shift and xor are
        // bit-defined in both languages, so the CPU and every GPU vendor agree.
        //
        // The previous `fract(sin(dot(p, k)) * 43758.5453)` hash could not
        // deliver that. It evaluates sin() at arguments in the tens of
        // thousands, where a 1-ULP input difference shifts the result by a
        // large fraction of a period, and the *= 43758 + fract() then amplified
        // that into an unrelated value. NVIDIA and Mesa disagreed on star
        // positions outright, and std::sin here matched neither — so this
        // "mirror" was unverifiable in principle, not merely in practice.
        [[nodiscard("pure computation; discarding the result makes the call a no-op")]] u32 PcgHash(u32 v)
        {
            const u32 state = v * 747796405u + 2891336453u;
            const u32 word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
            return (word >> 22u) ^ word;
        }

        // Mirrors hashCell (AtmosphereSky.glsl). Integer lattice cell -> u32.
        [[nodiscard("pure computation; discarding the result makes the call a no-op")]] u32 HashCell(const glm::ivec3& c, u32 seed)
        {
            u32 h = PcgHash(static_cast<u32>(c.x) ^ 0x9E3779B9u);
            h = PcgHash(h ^ static_cast<u32>(c.y) ^ 0x85EBCA6Bu);
            h = PcgHash(h ^ static_cast<u32>(c.z) ^ 0xC2B2AE35u);
            return PcgHash(h ^ seed);
        }

        // Mirrors hash1 (AtmosphereSky.glsl). Result in [0,1).
        // Masked to 24 bits so the u32 -> f32 conversion is exact (an f32
        // mantissa holds 24 bits) and scaled by a power of two so the divide
        // rounds nothing.
        [[nodiscard("pure computation; discarding the result makes the call a no-op")]] f32 Hash1(const glm::ivec3& c, u32 seed)
        {
            return static_cast<f32>(HashCell(c, seed) & 0xFFFFFFu) * (1.0f / 16777216.0f);
        }

        // Mirrors hash3 (AtmosphereSky.glsl).
        [[nodiscard("pure computation; discarding the result makes the call a no-op")]] glm::vec3 Hash3(const glm::ivec3& c)
        {
            return { Hash1(c, 0u), Hash1(c, 1u), Hash1(c, 2u) };
        }

        [[nodiscard("pure computation; discarding the result makes the call a no-op")]] f32 SmoothStepF(f32 edge0, f32 edge1, f32 x)
        {
            const f32 t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
            return t * t * (3.0f - 2.0f * t);
        }

        // Mirrors starField() in AtmosphereSky.glsl.
        [[nodiscard("pure computation; discarding the result makes the call a no-op")]] f32 StarField(const glm::vec3& dir, f32 rotation, f32 intensity)
        {
            const f32 c = std::cos(rotation);
            const f32 s = std::sin(rotation);
            const glm::vec3 d(c * dir.x + s * dir.z, dir.y, -s * dir.x + c * dir.z);

            // `dir` is unit, so p stays within +/-60 and the cell index
            // converts to int exactly.
            const glm::vec3 p = d * 60.0f;
            const glm::vec3 cellF = glm::floor(p);
            const glm::ivec3 cell(cellF);
            const glm::vec3 f = p - cellF;
            const glm::vec3 starPos = Hash3(cell);
            const f32 dist = glm::length(f - starPos);
            // Sparse bright stars: gate most cells off, sharpen the rest.
            const f32 lum = std::pow(Hash1(cell, 3u), 14.0f);
            const f32 star = SmoothStepF(0.18f, 0.0f, dist) * lum;
            return star * intensity * 60.0f;
        }

        [[nodiscard("pure computation; discarding the result makes the call a no-op")]] f32 Luma(const glm::vec3& c)
        {
            return glm::dot(c, glm::vec3(0.2126f, 0.7152f, 0.0722f));
        }

        // A disc's brightness from its rim (0) to its centre (1), without a hard edge.
        [[nodiscard("pure computation; discarding the result makes the call a no-op")]] f32 DiskShape(f32 cosAngle, f32 cosRadius)
        {
            return SmoothStepF(0.0f, 1.0f, (cosAngle - cosRadius) / std::max(1.0f - cosRadius, 1e-7f));
        }

        // The night sky without its lights: the horizon slightly brighter than the
        // zenith (airglow); moonlight lifts the whole dome with its illuminated
        // fraction. Mirrors nightGradient() in AtmosphereSky.glsl.
        [[nodiscard("pure computation; discarding the result makes the call a no-op")]] glm::vec3 NightGradient(f32 up, const AtmosphereSkyUBO& ubo)
        {
            const glm::vec3 night = glm::mix(glm::vec3(0.035f, 0.045f, 0.085f), glm::vec3(0.010f, 0.013f, 0.026f), std::clamp(up, 0.0f, 1.0f));
            return night * (1.0f + 1.5f * ubo.NightParams2.y * std::min(ubo.NightParams.z, 1.0f));
        }

        // Mirrors nightLayer() in AtmosphereSky.glsl: base gradient + moon
        // glow + moon disk + stars, all scaled by the night brightness lane.
        [[nodiscard("pure computation; discarding the result makes the call a no-op")]] glm::vec3 NightLayer(const glm::vec3& dir, const AtmosphereSkyUBO& ubo)
        {
            const glm::vec3 moonDir(ubo.MoonDirection);
            const f32 starIntensity = ubo.NightParams.y;
            const f32 moonIntensity = ubo.NightParams.z;
            const f32 nightBrightness = ubo.NightParams.w;
            const f32 starRotation = ubo.NightParams2.x;

            glm::vec3 night = NightGradient(dir.y, ubo);

            // Broad moon halo.
            const f32 cosGamma = std::clamp(glm::dot(dir, moonDir), -1.0f, 1.0f);
            night += glm::vec3(0.28f, 0.33f, 0.42f) *
                     (std::pow(std::max(cosGamma, 0.0f), 24.0f) * 0.6f * moonIntensity);

            // Moon disk, evenly lit: ComputeUBO scales it by the illuminated fraction,
            // a crescent's edge is not drawn.
            if (cosGamma > ubo.MoonDirection.w)
                night += glm::vec3(0.95f, 0.93f, 0.88f) * (ubo.MeanLight.w * DiskShape(cosGamma, ubo.MoonDirection.w));

            // Stars fade near the horizon (atmospheric extinction).
            night += glm::vec3(0.9f, 0.95f, 1.0f) *
                     (StarField(dir, starRotation, starIntensity) * SmoothStepF(-0.05f, 0.15f, dir.y));

            return night * nightBrightness;
        }

        // Mirrors the 2D value-noise FBM cloud tint in AtmosphereSky.glsl.
        [[nodiscard("pure computation; discarding the result makes the call a no-op")]] f32 Hash12(const glm::vec2& p)
        {
            const f32 h = std::sin(glm::dot(p, glm::vec2(127.1f, 311.7f))) * 43758.5453f;
            return h - std::floor(h);
        }

        [[nodiscard("pure computation; discarding the result makes the call a no-op")]] f32 ValueNoise2D(const glm::vec2& p)
        {
            const glm::vec2 i = glm::floor(p);
            const glm::vec2 f = p - i;
            const glm::vec2 u = f * f * (3.0f - 2.0f * f);
            const f32 a = Hash12(i);
            const f32 b = Hash12(i + glm::vec2(1.0f, 0.0f));
            const f32 c = Hash12(i + glm::vec2(0.0f, 1.0f));
            const f32 d = Hash12(i + glm::vec2(1.0f, 1.0f));
            return glm::mix(glm::mix(a, b, u.x), glm::mix(c, d, u.x), u.y);
        }

        [[nodiscard("pure computation; discarding the result makes the call a no-op")]] f32 CloudFBM(const glm::vec2& p)
        {
            f32 sum = 0.0f;
            f32 amp = 0.5f;
            glm::vec2 q = p;
            for (int i = 0; i < 3; ++i)
            {
                sum += amp * ValueNoise2D(q);
                q *= 2.17f;
                amp *= 0.5f;
            }
            return sum;
        }
    } // namespace

    f32 AtmosphereSky::DrawnDiskRadius(f32 radians, u32 resolution)
    {
        // A texel in the middle of a face covers 2 / resolution radians, the others less.
        const f32 texel = 2.0f / static_cast<f32>(std::max(resolution, 1u));
        return std::max(radians, 2.0f * texel);
    }

    f32 AtmosphereSky::DrawnDiskBrightness(f32 radians, u32 resolution)
    {
        const f32 texel = 2.0f / static_cast<f32>(std::max(resolution, 1u));
        const f32 share = std::max(radians, 0.75f * texel) / DrawnDiskRadius(radians, resolution);
        return share * share;
    }

    f32 AtmosphereSky::SunShare(const AtmosphereSkyParameters& params, f32 authoredStrength)
    {
        const f32 strength = SanitizeClamped(params.SunStrength, 0.0f, 10000.0f, 3.0f);
        const f32 authored = SanitizeClamped(authoredStrength, 0.0f, 10000.0f, strength);
        if (authored <= 0.0f)
            return 0.0f;
        const glm::vec3 sunDir = SanitizeDirection(params.SunDirection, glm::vec3(0.0f, 1.0f, 0.0f));
        const glm::vec3 arrives = ClearAir::Sunlight(params.Air, std::asin(std::clamp(sunDir.y, -1.0f, 1.0f)));
        // 0.8 of its light arrives from a high sun through clear air.
        const f32 share = Luma(arrives) * (strength / authored) * (1.0f - SanitizeClamped(params.CloudCover, 0.0f, 1.0f, 0.0f)) / 0.8f;
        return std::clamp(share, 0.0f, 1.0f);
    }

    AtmosphereSkyUBO AtmosphereSky::ComputeUBO(const AtmosphereSkyParameters& params, u32 resolution)
    {
        OLO_PROFILE_FUNCTION();

        AtmosphereSkyUBO ubo{};

        // ── Day ──
        const glm::vec3 sunDir = SanitizeDirection(params.SunDirection, glm::vec3(0.0f, 1.0f, 0.0f));
        const f32 sunElevation = std::asin(std::clamp(sunDir.y, -1.0f, 1.0f));
        const ClearAir::Air air = ClearAir::Sanitize(params.Air);
        const f32 strength = SanitizeClamped(params.SunStrength, 0.0f, 10000.0f, 3.0f);
        const f32 cover = SanitizeClamped(params.CloudCover, 0.0f, 1.0f, 0.0f);
        const f32 wetness = SanitizeClamped(params.CloudWetness, 0.0f, 1.0f, 0.0f);

        const ClearAir::SkyTable table = ClearAir::MixSkyTable(air, sunElevation);
        for (u32 i = 0; i < ClearAir::SkyTable::kTexels; ++i)
        {
            ubo.SkyAir[i] = table.Air[i] * strength;
            ubo.SkyHaze[i] = table.Haze[i] * strength;
            ubo.SkyEven[i] = table.Even[i] * strength;
        }

        const glm::vec3 sunlight = ClearAir::Sunlight(air, sunElevation) * strength;
        const f32 sunRadius = NominalDiskRadius * SanitizeClamped(params.SunDiskSize, 0.1f, 10.0f, 1.0f);
        ubo.SunDirection = glm::vec4(sunDir, std::cos(DrawnDiskRadius(sunRadius, resolution)));
        // The real disc is ten thousand times as bright as the light it sends. Eight
        // is enough to bloom and too little to count as a second sun in the ambient light;
        // in a coarse picture it is spread over a wider disc.
        const f32 diskLight = params.ShowSunDisk ? 8.0f * SanitizeClamped(params.SunDiskLight, 0.0f, 100.0f, 1.0f) * (1.0f - cover) *
                                                       DrawnDiskBrightness(sunRadius, resolution)
                                                 : 0.0f;
        ubo.SunDisk = glm::vec4(sunlight * diskLight, table.Horizon);

        // A closed cover takes the whole light of the sun and the sky and lets a
        // third of it through, a quarter when it is full of water (Kasten and Czeplak
        // 1980 measured that on the mean overcast day). It is three times as
        // bright overhead as at the horizon: the CIE standard overcast sky, whose
        // light on level ground is 7 pi / 9 of its radiance overhead. What the land throws
        // back meets the cloud's underside, which returns three fifths of it from everywhere
        // alike: over snow an overcast day is brighter, and nearly as bright at the horizon.
        constexpr f32 kPi = glm::pi<f32>();
        const f32 wetDarkens = 1.0f - 0.3f * wetness;
        const glm::vec3 above = sunlight * std::max(sunDir.y, 0.0f) + table.LevelLight * strength;
        const f32 through = 0.35f * wetDarkens;
        const f32 bounce = air.GroundBrightness * 0.6f;
        const f32 onGround = through / (1.0f - bounce);
        const f32 fromAbove = through * 9.0f / (7.0f * kPi);
        const f32 returned = onGround * bounce / kPi;
        const glm::vec3 overhead = above * (fromAbove + returned);
        const f32 horizonOverOverhead = (fromAbove / 3.0f + returned) / (fromAbove + returned);
        const f32 groundOverOverhead = onGround * air.GroundBrightness / kPi / (fromAbove + returned);
        ubo.CloudCover = glm::vec4(overhead, cover);
        ubo.CloudTint = glm::vec4(above * (0.7f * wetDarkens / kPi), groundOverOverhead);
        // The cover's own mean: half way between horizon and overhead above, the ground's below.
        const glm::vec3 dayMean = glm::mix(table.MeanLight * strength, overhead * (0.5f * (0.5f * (1.0f + horizonOverOverhead) + groundOverOverhead)), cover);

        // ── Night ──
        // A zero or NaN vector points down (moon absent) rather than poisoning the bake.
        const glm::vec3 moonDir = SanitizeDirection(params.MoonDirection, glm::vec3(0.0f, -1.0f, 0.0f));
        const f32 moonRadius = NominalDiskRadius * SanitizeClamped(params.MoonDiskSize, 0.1f, 10.0f, 1.0f);
        ubo.MoonDirection = glm::vec4(moonDir, std::cos(DrawnDiskRadius(moonRadius, resolution)));

        ubo.NightParams = glm::vec4(SanitizeClamped(params.NightBlendFactor, 0.0f, 1.0f, 0.0f),
                                    SanitizeClamped(params.StarIntensity, 0.0f, 8.0f, 1.0f),
                                    SanitizeClamped(params.MoonIntensity, 0.0f, 10.0f, 1.0f),
                                    SanitizeClamped(params.NightBrightness, 0.0f, 10.0f, 0.35f));
        ubo.NightParams2 = glm::vec4(std::isfinite(params.StarRotationRadians) ? params.StarRotationRadians : 0.0f,
                                     SanitizeClamped(params.MoonIlluminatedFraction, 0.0f, 1.0f, 0.5f),
                                     SanitizeClamped(params.CloudCoverage, 0.0f, 1.0f, 0.0f),
                                     horizonOverOverhead);

        // The night's mean, for the clouds: the gradient (a quarter of the way up
        // stands for the whole sphere), the moon's halo (cos^24 averages 1/50) and the
        // stars. The disc is too small to count.
        const glm::vec3 nightMean = NightGradient(0.25f, ubo) + glm::vec3(0.28f, 0.33f, 0.42f) * (0.6f / 50.0f * ubo.NightParams.z) +
                                    glm::vec3(0.9f, 0.95f, 1.0f) * (0.008f * ubo.NightParams.y);
        const f32 moonLight = 4.0f * ubo.NightParams.z * (0.2f + 0.8f * ubo.NightParams2.y) * DrawnDiskBrightness(moonRadius, resolution);
        ubo.MeanLight = glm::vec4(glm::mix(dayMean, nightMean * ubo.NightParams.w, ubo.NightParams.x), moonLight);
        return ubo;
    }

    glm::vec4 AtmosphereSky::ClosedCover(const AtmosphereSkyUBO& ubo)
    {
        // Single clouds in a blue sky are lit by the sun; a deck that keeps most of it
        // from the ground is lit from above and passes on what comes through. By night
        // it has the night sky's own light, spread evenly.
        const f32 closed = glm::smoothstep(0.2f, 0.8f, ubo.CloudCover.w);
        return { glm::mix(glm::vec3(ubo.CloudCover), glm::vec3(ubo.MeanLight), ubo.NightParams.x), closed };
    }

    u64 AtmosphereSky::HashParameters(const AtmosphereSkyParameters& params, u32 resolution)
    {
        OLO_PROFILE_FUNCTION();

        u64 hash = 1469598103934665603ull;
        const auto mix = [&hash](u32 v) noexcept
        {
            hash ^= static_cast<u64>(v);
            hash *= 1099511628211ull;
        };
        const auto mixFloat = [&mix](f32 v) noexcept
        {
            u32 bits;
            std::memcpy(&bits, &v, sizeof(bits));
            mix(bits);
        };
        for (const glm::vec3& v : { params.SunDirection, params.MoonDirection })
        {
            mixFloat(v.x);
            mixFloat(v.y);
            mixFloat(v.z);
        }
        for (const f32 v : { params.Air.Haze, params.Air.HeightKm, params.Air.GroundBrightness, params.SunStrength, params.SunDiskLight,
                             params.SunDiskSize, params.MoonDiskSize, params.MoonIlluminatedFraction, params.MoonIntensity, params.StarIntensity,
                             params.NightBlendFactor, params.NightBrightness, params.StarRotationRadians, params.CloudCover,
                             params.CloudCoverage, params.CloudWetness })
            mixFloat(v);
        mix(params.ShowSunDisk ? 1u : 0u);
        mix(resolution);
        return hash;
    }

    glm::vec3 AtmosphereSky::DaylightAtDirection(const AtmosphereSkyUBO& ubo, const glm::vec3& viewDir)
    {
        const f32 horizon = ubo.SunDisk.w;
        const f32 elevation = std::asin(std::clamp(viewDir.y, -1.0f, 1.0f));
        // Mirrors daylight() in AtmosphereSky.glsl.
        const auto light = [&ubo, horizon](const glm::vec3& direction, bool sky)
        {
            const glm::vec3 clear = ClearAir::SkyRadiance(ubo.SkyAir, ubo.SkyHaze, ubo.SkyEven, horizon, direction, glm::vec3(ubo.SunDirection));
            const glm::vec3 cover = glm::vec3(ubo.CloudCover) * (sky ? glm::mix(ubo.NightParams2.w, 1.0f, std::max(direction.y, 0.0f)) : ubo.CloudTint.w);
            return glm::mix(clear, cover, ubo.CloudCover.w);
        };
        const glm::vec3 seen = light(viewDir, elevation >= horizon);
        const f32 below = (horizon - elevation) / kLandFadesIn;
        if (below <= 0.0f || below >= 1.0f)
            return seen;
        const f32 up = horizon + 1.0e-3f; // in the sky for certain, whatever asin rounds to
        const f32 level = std::cos(up) / std::max(std::cos(elevation), 1.0e-4f);
        const glm::vec3 edge = light(glm::vec3(viewDir.x * level, std::sin(up), viewDir.z * level), true);
        return glm::mix(edge, seen, below * below * (3.0f - 2.0f * below));
    }

    std::array<glm::vec3, AtmosphereSky::kFogLightSteps> AtmosphereSky::FogLight(const AtmosphereSkyUBO& ubo)
    {
        constexpr f32 kPi = glm::pi<f32>();
        const f32 up = std::sin(glm::radians(4.0f));
        const f32 level = std::sqrt(1.0f - up * up);
        const f32 sunUp = std::clamp(ubo.SunDirection.y, -1.0f, 1.0f);
        const f32 sunLevel = std::sqrt(std::max(1.0f - sunUp * sunUp, 0.0f));
        // The sun's compass direction, or any when it stands overhead.
        const glm::vec2 compass = sunLevel > 1.0e-4f ? glm::vec2(ubo.SunDirection.x, ubo.SunDirection.z) / sunLevel : glm::vec2(1.0f, 0.0f);
        const glm::vec2 aside(-compass.y, compass.x);

        const f32 nightBlend = ubo.NightParams.x;
        const glm::vec3 night = nightBlend > 0.0f ? NightGradient(up, ubo) * ubo.NightParams.w : glm::vec3(0.0f);

        // Under a closed cover fog and falling snow are lit from all round, by the clouds
        // and by the land, and not by the strip of sky behind them.
        const f32 coverAround = 0.5f * (0.5f * (1.0f + ubo.NightParams2.w) + ubo.CloudTint.w);
        const glm::vec3 around = glm::vec3(ubo.CloudCover) * ((coverAround - glm::mix(ubo.NightParams2.w, 1.0f, up)) * ubo.CloudCover.w);

        std::array<glm::vec3, kFogLightSteps> light{};
        for (u32 i = 0; i < kFogLightSteps; ++i)
        {
            const f32 share = static_cast<f32>(i) / static_cast<f32>(kFogLightSteps - 1);
            const f32 cosAngle = std::cos(kPi * share * share);
            // Where the circle at this angle round the sun crosses four degrees; the
            // nearest place on that height where it does not reach it.
            const f32 cosTurn = std::clamp((cosAngle - up * sunUp) / std::max(level * sunLevel, 1.0e-4f), -1.0f, 1.0f);
            const f32 sinTurn = std::sqrt(std::max(1.0f - cosTurn * cosTurn, 0.0f));
            const glm::vec2 toward = (compass * cosTurn + aside * sinTurn) * level;
            const glm::vec3 day = nightBlend < 1.0f ? DaylightAtDirection(ubo, glm::vec3(toward.x, up, toward.y)) + around : glm::vec3(0.0f);
            light[i] = glm::max(glm::mix(day, night, nightBlend), glm::vec3(0.0f));
        }
        return light;
    }

    SkyLook AtmosphereSky::LookOf(const AtmosphereSkyUBO& ubo)
    {
        // Heights and turns from the sun's compass direction, in degrees: the zenith,
        // the horizon band all round, the blue in between, and the ground.
        struct Probe
        {
            f32 Height;
            f32 Turn;
        };
        constexpr std::array<Probe, SkyLook::kProbes> kProbes = { { { 90.0f, 0.0f },
                                                                    { 4.0f, 10.0f },
                                                                    { 4.0f, 60.0f },
                                                                    { 4.0f, 120.0f },
                                                                    { 4.0f, 180.0f },
                                                                    { 25.0f, 20.0f },
                                                                    { 25.0f, 90.0f },
                                                                    { 25.0f, 180.0f },
                                                                    { 55.0f, 90.0f },
                                                                    { -15.0f, 0.0f },
                                                                    { -15.0f, 120.0f } } };
        const f32 sunTurn = std::atan2(ubo.SunDirection.z, ubo.SunDirection.x);
        const f32 nightBlend = ubo.NightParams.x;
        // How much of the sky the cloud pattern hides on average: single clouds appear
        // from a coverage of about 0.3 on (EvaluateAtDirection).
        const f32 coverage = ubo.NightParams2.z;
        const f32 hidden = std::clamp((coverage - 0.3f) / 0.7f, 0.0f, 1.0f) * (0.25f + 0.45f * coverage);

        SkyLook look;
        f32 brightest = 0.0f; // of the whole light
        f32 clearDay = 0.0f;  // of the day's own light between its clouds
        for (u32 i = 0; i < SkyLook::kProbes; ++i)
        {
            const f32 height = glm::radians(kProbes[i].Height);
            const f32 turn = sunTurn + glm::radians(kProbes[i].Turn);
            const glm::vec3 direction(std::cos(height) * std::cos(turn), std::sin(height), std::cos(height) * std::sin(turn));
            glm::vec3 light(0.0f);
            if (nightBlend < 1.0f)
            {
                light += DaylightAtDirection(ubo, direction) * (1.0f - nightBlend);
                clearDay = std::max(clearDay, Luma(light) * (1.0f - ubo.CloudCover.w));
            }
            if (nightBlend > 0.0f)
                light += NightGradient(direction.y, ubo) * (ubo.NightParams.w * nightBlend);
            if (direction.y > 0.12f)
                light = glm::mix(light, glm::vec3(ubo.CloudTint) * (1.0f - nightBlend), hidden);
            look.Light[i] = light;
            brightest = std::max(brightest, Luma(light));
        }

        look.SunDirection = glm::vec3(ubo.SunDirection);
        look.MoonDirection = glm::vec3(ubo.MoonDirection);
        look.StarTurn = ubo.NightParams2.x;
        // A disc may move an eighth of its radius: its rim is soft (DiskShape), so
        // that is a gentle change of every texel under it. The glow round the sun and
        // the moon's halo may turn a quarter of a degree, also when the disc is hidden
        // or below the horizon. A star is 0.17 degrees across its soft edge and has no
        // texel to spare: a fifth of that.
        constexpr f32 kDiskShare = 1.0f / 8.0f;
        constexpr f32 kGlowStep = 0.0044f;
        constexpr f32 kStarStep = 0.0006f;
        // What is not in the picture may move as it likes: a sun without strength or
        // behind a closed cover, a moon in daylight. Seen is what has a fiftieth of the
        // brightest light.
        const auto isSeen = [brightest](f32 light)
        { return light > 0.02f * brightest; };
        if (isSeen(Luma(glm::vec3(ubo.SunDisk)) * (1.0f - nightBlend)))
            look.SunStep = std::min(std::acos(ubo.SunDirection.w) * kDiskShare, kGlowStep);
        else if (isSeen(clearDay))
            look.SunStep = kGlowStep;
        const f32 nightLight = nightBlend * ubo.NightParams.w;
        if (ubo.MoonDirection.y > -0.1f && isSeen(0.93f * ubo.MeanLight.w * nightLight))
            look.MoonStep = std::min(std::acos(ubo.MoonDirection.w) * kDiskShare, kGlowStep);
        else if (isSeen(0.2f * ubo.NightParams.z * nightLight)) // the halo's peak
            look.MoonStep = kGlowStep;
        if (isSeen(ubo.NightParams.y * nightLight))
            look.StarStep = kStarStep;
        return look;
    }

    glm::vec3 AtmosphereSky::EvaluateAtDirection(const AtmosphereSkyUBO& ubo, const glm::vec3& viewDir)
    {
        const glm::vec3 dir = glm::normalize(viewDir);
        const f32 nightBlend = std::clamp(ubo.NightParams.x, 0.0f, 1.0f);

        glm::vec3 day(0.0f);
        if (nightBlend < 1.0f)
        {
            day = DaylightAtDirection(ubo, dir);
            const f32 cosAngle = glm::dot(dir, glm::vec3(ubo.SunDirection));
            if (cosAngle > ubo.SunDirection.w && std::asin(std::clamp(dir.y, -1.0f, 1.0f)) >= ubo.SunDisk.w)
                day += glm::vec3(ubo.SunDisk) * DiskShape(cosAngle, ubo.SunDirection.w);
        }

        glm::vec3 night(0.0f);
        if (nightBlend > 0.0f)
            night = NightLayer(dir, ubo);

        glm::vec3 sky = glm::mix(day, night, nightBlend);

        // The pattern of single clouds (mirrors the shader's cloud block).
        const f32 coverage = ubo.NightParams2.z;
        if (coverage > 0.0f && dir.y > 0.02f)
        {
            const glm::vec2 uv = glm::vec2(dir.x, dir.z) / (dir.y + 0.18f) * 0.55f;
            const f32 fbm = CloudFBM(uv);
            // Damped to a TINT (mirrors AtmosphereSky.glsl; see the shader comment).
            const f32 cloud = SmoothStepF(1.05f - coverage, 1.25f - coverage, fbm) *
                              SmoothStepF(0.02f, 0.12f, dir.y) *
                              (0.25f + 0.45f * coverage);
            const glm::vec3 nightCloud = glm::vec3(0.05f, 0.06f, 0.08f) * ubo.NightParams.w;
            sky = glm::mix(sky, glm::mix(glm::vec3(ubo.CloudTint), nightCloud, nightBlend), cloud);
        }

        return glm::max(sky, glm::vec3(0.0f));
    }

    Ref<EnvironmentMap> AtmosphereSky::Generate(const AtmosphereSkyParameters& params, u32 resolution)
    {
        return Generate(params, resolution, IBLConfiguration{});
    }

    Ref<EnvironmentMap> AtmosphereSky::Generate(const AtmosphereSkyParameters& params, u32 resolution,
                                                const IBLConfiguration& requestedIblConfig)
    {
        OLO_PROFILE_FUNCTION();

        if (resolution < 8 || resolution > 4096)
        {
            OLO_CORE_WARN("AtmosphereSky::Generate: clamping resolution {} to [8, 4096]", resolution);
            resolution = glm::clamp(resolution, 8u, 4096u);
        }

        ShaderLibrary& shaderLibrary = Renderer3D::GetShaderLibrary();
        if (!shaderLibrary.Exists("AtmosphereSky"))
        {
            OLO_CORE_ERROR("AtmosphereSky::Generate: AtmosphereSky shader not found in shader library");
            return nullptr;
        }
        auto shader = shaderLibrary.Get("AtmosphereSky");

        CubemapSpecification cubeSpec;
        cubeSpec.Width = resolution;
        cubeSpec.Height = resolution;
        cubeSpec.Format = ImageFormat::RGBA32F;
        // Mipped so the water's near-mirror reflection can be filtered by its
        // screen-space footprint instead of point-sampled into hard-edged flats
        // (#943). SkyBake::RenderSkyToCubemap generates the chain after the six
        // faces are written; consumers needing the base level ask for it by LOD.
        cubeSpec.GenerateMips = true;
        auto cubemap = TextureCubemap::Create(cubeSpec);
        if (!cubemap)
        {
            OLO_CORE_ERROR("AtmosphereSky::Generate: failed to allocate cubemap");
            return nullptr;
        }

        // The camera buffer below claims the frame-published camera binding the
        // moment it is created. Whatever happens after that, the frame's camera
        // block is bound again when this function returns (issue #1687).
        const CommandDispatch::ScopedFrameCameraRestore restoreFrameCamera;

        auto cameraUBO = UniformBuffer::Create(ShaderBindingLayout::CameraUBO::GetSize(),
                                               ShaderBindingLayout::UBO_CAMERA, "CameraMatrices", "Camera");
        if (!cameraUBO)
        {
            OLO_CORE_ERROR("AtmosphereSky::Generate: failed to allocate camera UBO");
            return nullptr;
        }

        const auto ubo = ComputeUBO(params, resolution);
        auto skyUBO = UniformBuffer::Create(sizeof(AtmosphereSkyUBO),
                                            ShaderBindingLayout::UBO_ATMOSPHERE_SKY);
        if (!skyUBO)
        {
            OLO_CORE_ERROR("AtmosphereSky::Generate: failed to allocate atmosphere sky UBO");
            return nullptr;
        }
        skyUBO->SetData(&ubo, sizeof(AtmosphereSkyUBO));

        if (!SkyBake::RenderSkyToCubemap(cubemap, shader, cameraUBO, skyUBO))
        {
            OLO_CORE_ERROR("AtmosphereSky::Generate: cubemap bake failed");
            return nullptr;
        }

        // The disk cache must stay off: a generated cube map's path is a constant
        // debug name ("Generated Cubemap"), so the cache key cannot tell two skies
        // apart and would serve the ambient light of another one.
        IBLConfiguration iblConfig = requestedIblConfig;
        iblConfig.UseDiskCache = false;
        return EnvironmentMap::CreateFromCubemap(cubemap, iblConfig);
    }
} // namespace OloEngine
