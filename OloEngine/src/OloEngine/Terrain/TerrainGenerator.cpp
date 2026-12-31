#include "OloEnginePCH.h"
#include "OloEngine/Terrain/TerrainGenerator.h"

#include "OloEngine/Math/Math.h"
#include "OloEngine/Task/ParallelFor.h"
#include "OloEngine/Particle/SimplexNoise.h"
#include "OloEngine/Terrain/TerrainData.h"
#include "OloEngine/Terrain/TerrainMaterial.h"

#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>
#include "OloEngine/Containers/Array.h"

namespace OloEngine
{
    struct TerrainMaskedFloor
    {
        sizet first;
        f32 second;
    };

    // Upper bound on heightmap / splatmap edge length — guards against a
    // corrupt resolution from a save file or scene triggering a huge allocation.
    static constexpr u32 kMaxTerrainResolution = 4096u;

    namespace
    {
        // Clamped Hermite smoothstep (matches glm::smoothstep but guards the
        // degenerate edge0 == edge1 case so a zero-width band is a hard cutoff).
        [[nodiscard]] f32 SmoothStep(f32 edge0, f32 edge1, f32 x)
        {
            if (edge1 <= edge0)
                return (x < edge0) ? 0.0f : 1.0f;
            f32 t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
            return t * t * (3.0f - 2.0f * t);
        }

        // Membership in [lo, hi] with a soft `blend`-wide falloff on each side.
        [[nodiscard]] f32 SmoothBand(f32 x, f32 lo, f32 hi, f32 blend)
        {
            if (hi < lo)
                std::swap(lo, hi);
            if (blend <= 1e-6f)
                return (x >= lo && x <= hi) ? 1.0f : 0.0f;
            f32 rising = SmoothStep(lo - blend, lo, x);
            f32 falling = 1.0f - SmoothStep(hi, hi + blend, x);
            return std::clamp(rising * falling, 0.0f, 1.0f);
        }

        // ── Erosion helpers ─────────────────────────────────────────────────
        // PCG hash + uniform [0,1) float, byte-for-byte identical to the GPU
        // editor brush (Terrain_Erosion.comp) so the CPU post-pass and the brush
        // share the same droplet RNG — only the dispatch order differs.
        [[nodiscard]] u32 PcgHash(u32 v)
        {
            u32 state = v * 747796405u + 2891336453u;
            u32 word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
            return (word >> 22u) ^ word;
        }

        [[nodiscard]] f32 RandomFloat(u32 seed)
        {
            return static_cast<f32>(PcgHash(seed)) * (1.0f / 4294967296.0f);
        }

        // One texel offset in the radial erosion brush plus its normalized weight.
        struct ErosionBrushPoint
        {
            i32 Dx;
            i32 Dy;
            f32 Weight;
        };

        // ── Foliage auto-population profiles ────────────────────────────────
        // One vegetation kind for the default sand/grass/rock/snow biome:
        // *what* to scatter (look + density), keyed to the material layer it
        // grows on. The *where* (splat channel + slope band) is not stored here
        // — it's taken from the matching TerrainLayerRule at emit time, so the
        // foliage tracks whatever band the rule paints. Densities (instances per
        // world unit²) are tuned so "generate a vegetated world" comes out
        // visibly lush out of the box, while the per-cell channel/slope mask
        // still keeps the total instance count bounded.
        struct FoliageProfile
        {
            u32 MaterialLayer; // material layer / splat channel this grows on
            const char* Name;
            const char* AlbedoPath; // grass cutout so billboards render as blades, not solid quads
            f32 Density;            // instances per world unit²
            f32 SlopeCeilingDeg;    // own slope ceiling (min'd with the rule's MaxSlopeDeg)
            f32 MinScale;
            f32 MaxScale;
            f32 MinHeight;
            f32 MaxHeight;
            glm::vec3 Color;
            f32 WindStrength;
            f32 WindSpeed;
            f32 ViewDistance;

            // ── Ecology (issue #1254) ────────────────────────────────────────
            // What turns this table from "three kinds of card" into a habitat
            // gradient. FoliageLayer defaults every one of these to OFF so a
            // scene on disk is untouched; a layer the GENERATOR emits is new,
            // so it gets the rules switched on.
            f32 MinMoisture; // band on the topographic moisture proxy
            f32 MaxMoisture;
            f32 MoistureFeather;
            f32 SlopeFeather;   // degrees of soft edge on the inherited slope band
            f32 ClumpStrength;  // 0 = uniform scatter
            f32 ClumpScale;     // world units, roughly one patch across
            f32 ClumpFalloff;   // >1 tightens patches
            f32 ClumpScaleInfl; // bigger plants in a patch's core
            i32 ClumpGroup;     // species sharing a group clump TOGETHER
            f32 SlopeSink;      // how far to sink so downhill roots do not float
        };

        // The clump groups the table below shares. Two species in one group
        // read the SAME noise field, so they appear in the same patches — which
        // is what makes the meadow and the woodland move as two things rather
        // than as five independent noises that average back out to uniform.
        constexpr i32 kMeadowClump = 0;   // grass + wildflowers
        constexpr i32 kWoodlandClump = 1; // shrubs + leaf litter

        // Default biome foliage: dense grass + sparse wildflowers on the grass
        // layer (1), and sparse dune grass on the sand layer (0). Rock (2) and
        // snow (3) carry no vegetation. Order here is the emit order.
        //
        // The albedo points at the engine's stock grass-cutout texture (a 512²
        // RGBA blade billboard shipped under OloEditor/assets — the documented
        // run directory, shared by editor + runtime). The foliage shader
        // alpha-tests against this texture's alpha, so without a cutout the
        // billboards would sample whatever was last bound to the diffuse unit and
        // render as solid/garbage quads. The BaseColor tint modulates the
        // texture, differentiating the kinds.
        constexpr const char* kGrassCutout = "assets/textures/grass.png";
        // Five species across two habitats (issue #1254): a MEADOW of grass and
        // wildflowers on the wetter, flatter ground, and a WOODLAND fringe of
        // shrubs with leaf litter under them on the drier, steeper ground. The
        // two moisture bands OVERLAP, and each is feathered, so the boundary
        // between them is a band where both thin out rather than a line.
        //
        // THE BANDS ARE TUNED TO THE RANGE THE PROXY ACTUALLY REACHES, which is
        // not [0, 1]. MoistureAt averages lowness and flatness, and both are
        // HIGH on the gentle, low ground these rules paint, so on the default
        // biome the grass layer only spans about [0.43, 1.0] and the sand layer
        // about [0.83, 1.0]. A first pass here authored bands against an
        // imagined full [0, 1] range, and the arithmetic is unforgiving: Dune
        // Grass's [0.0, 0.55] could not be satisfied anywhere sand exists, so
        // that species emitted ZERO instances and simply vanished from the
        // generated world, having rendered before #1254. If you retune these,
        // check them against MoistureAt over the rule's own height and slope
        // band, not against the slider's range.
        //
        // Densities are raised from their pre-#1254 values because clumping can
        // only multiply suitability DOWN: at ClumpStrength 0.75 a layer keeps
        // roughly a third of its cells, so the same on-screen lushness inside
        // the patches costs about three times the nominal density.
        constexpr std::array<FoliageProfile, 5> kDefaultFoliageProfiles{ {
            // layer, name, albedo, density, slopeCeil, minS, maxS, minH, maxH, colour, windStr, windSpd, viewDist,
            //   minMoist, maxMoist, moistFeather, slopeFeather, clumpStr, clumpScale, clumpFall, clumpScaleInfl, group, sink
            { 1u, "Meadow Grass", kGrassCutout, 16.0f, 30.0f, 0.9f, 1.9f, 1.2f, 2.6f, glm::vec3(0.30f, 0.46f, 0.16f), 0.35f, 1.6f, 180.0f,
              0.45f, 1.0f, 0.16f, 6.0f, 0.65f, 26.0f, 1.1f, 0.35f, kMeadowClump, 0.6f },
            { 1u, "Wildflowers", kGrassCutout, 5.0f, 22.0f, 0.7f, 1.3f, 0.8f, 1.6f, glm::vec3(0.66f, 0.56f, 0.24f), 0.25f, 1.2f, 140.0f,
              0.58f, 1.0f, 0.14f, 5.0f, 0.85f, 14.0f, 1.8f, 0.30f, kMeadowClump, 0.5f },
            { 1u, "Shrubs", kGrassCutout, 1.2f, 34.0f, 1.4f, 2.6f, 1.8f, 3.4f, glm::vec3(0.22f, 0.34f, 0.14f), 0.18f, 0.9f, 220.0f,
              0.0f, 0.76f, 0.14f, 8.0f, 0.80f, 34.0f, 1.4f, 0.45f, kWoodlandClump, 0.9f },
            { 1u, "Leaf Litter", kGrassCutout, 9.0f, 34.0f, 0.5f, 1.0f, 0.25f, 0.55f, glm::vec3(0.40f, 0.29f, 0.14f), 0.05f, 0.6f, 90.0f,
              0.0f, 0.80f, 0.16f, 8.0f, 0.75f, 34.0f, 1.2f, 0.20f, kWoodlandClump, 1.0f },
            { 0u, "Dune Grass", kGrassCutout, 2.5f, 18.0f, 0.8f, 1.4f, 0.9f, 1.8f, glm::vec3(0.62f, 0.60f, 0.32f), 0.40f, 1.4f, 140.0f,
              0.78f, 1.0f, 0.10f, 4.0f, 0.55f, 20.0f, 1.0f, 0.25f, -1, 0.4f },
        } };
    } // namespace

    auto TerrainHeightShaping::operator==(const TerrainHeightShaping& o) const -> bool
    {
        return Math::BitwiseEqual(RidgeBlend, o.RidgeBlend) && Math::BitwiseEqual(WarpStrength, o.WarpStrength) &&
               Math::BitwiseEqual(WarpFrequency, o.WarpFrequency) && TerraceSteps == o.TerraceSteps &&
               Math::BitwiseEqual(TerraceSharpness, o.TerraceSharpness) && Math::BitwiseEqual(HeightExponent, o.HeightExponent) &&
               Math::BitwiseEqual(IslandFalloff, o.IslandFalloff) && Math::BitwiseEqual(IslandFalloffRadius, o.IslandFalloffRadius);
    }

    auto TerrainLayerRule::operator==(const TerrainLayerRule& o) const -> bool
    {
        return LayerIndex == o.LayerIndex && Math::BitwiseEqual(MinHeight, o.MinHeight) && Math::BitwiseEqual(MaxHeight, o.MaxHeight) &&
               Math::BitwiseEqual(HeightBlend, o.HeightBlend) && Math::BitwiseEqual(MinSlopeDeg, o.MinSlopeDeg) &&
               Math::BitwiseEqual(MaxSlopeDeg, o.MaxSlopeDeg) && Math::BitwiseEqual(SlopeBlend, o.SlopeBlend) &&
               Math::BitwiseEqual(Strength, o.Strength) && Math::BitwiseEqual(SlopeNoiseDeg, o.SlopeNoiseDeg);
    }

    f32 TerrainGenerator::Terrace(f32 h, u32 steps, f32 sharpness)
    {
        if (steps == 0)
            return h;

        const f32 s = static_cast<f32>(steps);
        const f32 scaled = std::clamp(h, 0.0f, 1.0f) * s;
        const f32 base = std::floor(scaled);
        const f32 frac = scaled - base; // [0, 1) position within the step

        // sharpness → 1 squeezes the transition into an ever-narrower window
        // around the step centre, flattening the plateaus.
        const f32 k = std::clamp(sharpness, 0.0f, 0.999f);
        f32 t = (frac - 0.5f) / (1.0f - k) + 0.5f;
        t = std::clamp(t, 0.0f, 1.0f);
        const f32 stepped = t * t * (3.0f - 2.0f * t);
        return std::clamp((base + stepped) / s, 0.0f, 1.0f);
    }

    void TerrainGenerator::GenerateHeightField(TArray<f32>& outHeights, const HeightParams& params)
    {
        OLO_PROFILE_FUNCTION();

        // Cap the resolution so a corrupt/huge value (from a save file or scene)
        // can't trigger a multi-GB allocation.
        const u32 resolution = std::clamp(params.Resolution, 2u, kMaxTerrainResolution);
        const sizet totalPixels = static_cast<sizet>(resolution) * resolution;
        outHeights.SetNum(totalPixels, EAllowShrinking::No);

        const TerrainHeightShaping& sh = params.Shaping;
        // Derive bounded noise offsets from the seed. A naive `seed * k` offset
        // explodes for large seeds (the editor's "Randomize Seed" picks any i32):
        // adding the small per-sample coordinate to a ~1e8 offset loses all f32
        // precision, so every sample collapses to one simplex lattice cell and the
        // whole field goes flat. Hash the seed into a small [0, 256) range instead.
        const auto seedOffsetFor = [seed = params.Seed](u32 salt) -> f32
        {
            u32 h = static_cast<u32>(seed) * 374761393u + salt * 668265263u;
            h = (h ^ (h >> 13)) * 1274126177u;
            h ^= h >> 16;
            return static_cast<f32>(h % 256000u) * (1.0f / 1000.0f); // [0, 256)
        };
        const f32 seedOffset = seedOffsetFor(0u);
        // Distinct offsets so the two domain-warp axes decorrelate from each other
        // and from the main field.
        const f32 warpOffsetX = seedOffsetFor(1u);
        const f32 warpOffsetZ = seedOffsetFor(2u);
        const f32 ridgeBlend = std::clamp(sh.RidgeBlend, 0.0f, 1.0f);

        f32 minH = std::numeric_limits<f32>::max();
        f32 maxH = std::numeric_limits<f32>::lowest();

        for (u32 z = 0; z < resolution; ++z)
        {
            for (u32 x = 0; x < resolution; ++x)
            {
                f32 nx = static_cast<f32>(x) / static_cast<f32>(resolution);
                f32 nz = static_cast<f32>(z) / static_cast<f32>(resolution);

                // Domain warp: offset the sample position by a low-frequency noise
                // field so ridges meander instead of following the lattice.
                if (sh.WarpStrength > 1e-6f)
                {
                    f32 wx = SimplexNoise3D(nx * sh.WarpFrequency + warpOffsetX, 0.0f, nz * sh.WarpFrequency + warpOffsetX);
                    f32 wz = SimplexNoise3D(nx * sh.WarpFrequency + warpOffsetZ, 0.0f, nz * sh.WarpFrequency + warpOffsetZ);
                    nx += wx * sh.WarpStrength;
                    nz += wz * sh.WarpStrength;
                }

                f32 fbm = 0.0f;
                f32 ridged = 0.0f;
                f32 freq = params.Frequency;
                f32 amp = 1.0f;
                for (u32 o = 0; o < params.Octaves; ++o)
                {
                    const f32 n = SimplexNoise3D(nx * freq + seedOffset, 0.0f, nz * freq + seedOffset);
                    fbm += n * amp;
                    // Ridged multifractal octave: fold the noise about 0 and square
                    // it so the zero-crossings become sharp ridge lines.
                    const f32 r = 1.0f - std::fabs(n);
                    ridged += r * r * amp;
                    freq *= params.Lacunarity;
                    amp *= params.Persistence;
                }

                const f32 value = glm::mix(fbm, ridged, ridgeBlend);
                const sizet idx = static_cast<sizet>(z) * resolution + x;
                outHeights[idx] = value;
                minH = std::min(minH, value);
                maxH = std::max(maxH, value);
            }
        }

        // Normalize to [0, 1].
        if (const f32 range = maxH - minH; range > 1e-6f)
        {
            const f32 invRange = 1.0f / range;
            for (f32& h : outHeights)
                h = (h - minH) * invRange;
        }
        else
        {
            std::fill(outHeights.GetData(), outHeights.GetData() + outHeights.Num(), 0.0f);
        }

        // Radial island mask (issue #880) — applied on the normalized field and
        // BEFORE the exponent/terrace passes below. Both of those map 0 to 0
        // (pow(0, e) == 0, Terrace(0) == 0), so running them afterwards still
        // leaves the tile border at exactly 0; doing it in this order lets them
        // shape the island's own profile rather than the mask's ramp.
        //
        // The mask reaches 0 on the tile's inscribed circle, which is the
        // smallest radius that still covers every border texel — the corners sit
        // further out again, at ~0.707 — so at strength 1 "the tile edge is at
        // the base height" is a guarantee rather than a tendency.
        const f32 falloffStrength = std::clamp(sh.IslandFalloff, 0.0f, 1.0f);
        const bool applyIslandMask = falloffStrength > 1e-6f;

        const f32 invResolution = 1.0f / static_cast<f32>(resolution);
        // The outer radius is the distance from the tile centre to the CENTRE of a
        // mid-edge texel, not to the tile's geometric edge — that is the outermost
        // sample that actually exists, so putting the ramp's end exactly there
        // makes the whole border land on mask == 0 exactly rather than on a small
        // positive tail. Every other border texel (corners at ~0.707) is further
        // out and clamps to 0 too.
        const f32 maskOuterRadius = 0.5f - 0.5f * invResolution;
        // Kept strictly below the outer radius so the ramp always has width:
        // inner == outer would be a hard step, i.e. the very artefact this mask
        // exists to remove.
        const f32 maskInnerRadius = std::clamp(sh.IslandFalloffRadius, 0.0f, std::max(0.0f, maskOuterRadius * 0.995f));
        const auto islandMaskAt = [&](u32 x, u32 z)
        {
            const f32 dx = (static_cast<f32>(x) + 0.5f) * invResolution - 0.5f;
            const f32 dz = (static_cast<f32>(z) + 0.5f) * invResolution - 0.5f;
            const f32 radius = std::sqrt(dx * dx + dz * dz);
            return 1.0f - SmoothStep(maskInnerRadius, maskOuterRadius, radius);
        };

        if (applyIslandMask)
        {
            for (u32 z = 0; z < resolution; ++z)
            {
                for (u32 x = 0; x < resolution; ++x)
                {
                    const sizet idx = static_cast<sizet>(z) * resolution + x;
                    outHeights[idx] *= std::lerp(1.0f, islandMaskAt(x, z), falloffStrength);
                }
            }
        }

        // Post-normalization shaping (operates in [0, 1]).
        const bool applyExponent = !Math::BitwiseEqual(sh.HeightExponent, 1.0f) && sh.HeightExponent > 1e-4f;
        const bool applyTerrace = sh.TerraceSteps > 0;
        if (applyExponent || applyTerrace)
        {
            for (f32& h : outHeights)
            {
                if (applyExponent)
                    h = std::pow(std::clamp(h, 0.0f, 1.0f), sh.HeightExponent);
                if (applyTerrace)
                    h = Terrace(h, sh.TerraceSteps, sh.TerraceSharpness);
            }
        }

        // Optional hydraulic-erosion post-pass. Carves drainage channels / talus
        // slopes into the shaped field. Deterministic in Seed (sequential droplets),
        // so the generated terrain stays reproducible. Off by default.
        if (params.ErosionIterations > 0)
        {
            // Erosion runs AFTER the mask, so a droplet that dies on the border
            // deposits its sediment on exactly the texels the mask just drove to
            // the floor — undoing the one thing the mask guarantees, on the one
            // edge nothing else looks at. Snapshot those texels first, and cap
            // them against the snapshot afterwards.
            //
            // A CAP, not a second multiply. Re-applying the factor would scale an
            // untouched border texel by (1 - strength) TWICE, which is invisible
            // at strength 1 (zero either way — the only value any shipped scene
            // uses) and a systematic error at every fractional strength in
            // between. Capping also leaves erosion free to carve the border
            // LOWER, which is a legitimate thing for it to do.
            //
            // Only where the mask is zero. The ramp and the interior are
            // deliberately left as erosion left them: reshaping a slope is what
            // erosion is for.
            TArray<TerrainMaskedFloor> maskedFloor;
            if (applyIslandMask)
            {
                for (u32 z = 0; z < resolution; ++z)
                {
                    for (u32 x = 0; x < resolution; ++x)
                    {
                        if (islandMaskAt(x, z) > 0.0f)
                            continue;
                        const sizet idx = static_cast<sizet>(z) * resolution + x;
                        maskedFloor.Emplace(idx, outHeights[idx]);
                    }
                }
            }

            ApplyErosion(outHeights, resolution, static_cast<u32>(params.ErosionIterations), params.Erosion, params.Seed);

            for (const auto& [idx, floorHeight] : maskedFloor)
                outHeights[idx] = std::min(outHeights[idx], floorHeight);
        }
    }

    void TerrainGenerator::GenerateHeightmap(TerrainData& data, const HeightParams& params)
    {
        OLO_PROFILE_FUNCTION();

        const u32 resolution = std::max(params.Resolution, 2u);
        TArray<f32> heights;
        GenerateHeightField(heights, params);
        const auto [minIt, maxIt] = std::minmax_element(heights.GetData(), heights.GetData() + heights.Num());
        const f32 hMin = heights.IsEmpty() ? 0.0f : *minIt;
        const f32 hMax = heights.IsEmpty() ? 0.0f : *maxIt;
        data.SetHeights(resolution, std::move(heights));

        OLO_CORE_INFO("TerrainGenerator: Generated {}x{} terrain (seed={}, octaves={}, ridge={:.2f}, warp={:.2f}, terrace={}, island={:.2f}@{:.2f}, erosion={}, height=[{:.2f},{:.2f}])",
                      resolution, resolution, params.Seed, params.Octaves, params.Shaping.RidgeBlend,
                      params.Shaping.WarpStrength, params.Shaping.TerraceSteps, params.Shaping.IslandFalloff,
                      params.Shaping.IslandFalloffRadius, params.ErosionIterations, hMin, hMax);
    }

    void TerrainGenerator::ApplyErosion(TArray<f32>& heights, u32 resolution, u32 iterations,
                                        const ErosionParams& params, i32 seed)
    {
        OLO_PROFILE_FUNCTION();

        if (iterations == 0 || resolution < 2)
            return;
        if (heights.Num() != static_cast<sizet>(resolution) * resolution)
        {
            OLO_CORE_ERROR("TerrainGenerator::ApplyErosion - height buffer ({}) does not match resolution {}x{}",
                           heights.Num(), resolution, resolution);
            return;
        }

        // Cap the iteration count the same way dropletCount/maxSteps below are
        // capped, so a corrupt param can't spin the generator. The editor, Lua,
        // and both serializers already clamp ErosionIterations to [0,64]; this
        // also defends the raw C# binding (generated, unclamped) and any direct
        // caller of this public API. 64 passes is well past the point of relief.
        iterations = std::min(iterations, 64u);

        const i32 maxIdx = static_cast<i32>(resolution) - 1;
        const f32 fMaxIdx = static_cast<f32>(maxIdx);

        // Read/write a single texel with edge clamping (matches the shader's
        // clamp(coord, 0, res-1) on every image access).
        const auto at = [&](i32 cx, i32 cy) -> f32&
        {
            cx = std::clamp(cx, 0, maxIdx);
            cy = std::clamp(cy, 0, maxIdx);
            return heights[static_cast<sizet>(cy) * resolution + cx];
        };

        // Bilinear height + analytic gradient from the four enclosing texels —
        // the same four corners the shader's sampleHeight / calcGradient read, so
        // computing both together is identical, just cheaper.
        struct HeightGrad
        {
            f32 Height;
            f32 GradX;
            f32 GradY;
        };
        const auto sampleHeightGrad = [&](f32 px, f32 py) -> HeightGrad
        {
            const i32 x0 = static_cast<i32>(std::floor(px));
            const i32 y0 = static_cast<i32>(std::floor(py));
            const f32 fx = px - static_cast<f32>(x0);
            const f32 fy = py - static_cast<f32>(y0);
            const f32 h00 = at(x0, y0);
            const f32 h10 = at(x0 + 1, y0);
            const f32 h01 = at(x0, y0 + 1);
            const f32 h11 = at(x0 + 1, y0 + 1);
            const f32 height = glm::mix(glm::mix(h00, h10, fx), glm::mix(h01, h11, fx), fy);
            const f32 gx = (h10 - h00) * (1.0f - fy) + (h11 - h01) * fy;
            const f32 gy = (h01 - h00) * (1.0f - fx) + (h11 - h10) * fx;
            return { height, gx, gy };
        };

        // Pre-compute the radial erosion brush once (depends only on radius):
        // weight falls off linearly to 0 at the radius, normalized to sum to 1.
        const i32 radius = std::clamp(static_cast<i32>(params.ErosionRadius), 1, 16);
        TArray<ErosionBrushPoint> brush;
        {
            f32 weightSum = 0.0f;
            for (i32 dy = -radius; dy <= radius; ++dy)
            {
                for (i32 dx = -radius; dx <= radius; ++dx)
                {
                    const f32 dist = std::sqrt(static_cast<f32>(dx * dx + dy * dy));
                    if (dist > static_cast<f32>(radius))
                        continue;
                    const f32 w = std::max(0.0f, static_cast<f32>(radius) - dist);
                    weightSum += w;
                    brush.Add({ dx, dy, w });
                }
            }
            if (weightSum > 1e-6f)
            {
                const f32 invSum = 1.0f / weightSum;
                for (ErosionBrushPoint& bp : brush)
                    bp.Weight *= invSum;
            }
            else
            {
                brush.Init(ErosionBrushPoint{ 0, 0, 1.0f }, 1);
            }
        }

        const auto erodeAt = [&](f32 px, f32 py, f32 amount)
        {
            const i32 cx = static_cast<i32>(std::floor(px));
            const i32 cy = static_cast<i32>(std::floor(py));
            for (const ErosionBrushPoint& bp : brush)
                at(cx + bp.Dx, cy + bp.Dy) -= amount * bp.Weight;
        };

        const auto depositAt = [&](f32 px, f32 py, f32 amount)
        {
            const i32 x0 = static_cast<i32>(std::floor(px));
            const i32 y0 = static_cast<i32>(std::floor(py));
            const f32 fx = px - static_cast<f32>(x0);
            const f32 fy = py - static_cast<f32>(y0);
            at(x0, y0) += amount * (1.0f - fx) * (1.0f - fy);
            at(x0 + 1, y0) += amount * fx * (1.0f - fy);
            at(x0, y0 + 1) += amount * (1.0f - fx) * fy;
            at(x0 + 1, y0 + 1) += amount * fx * fy;
        };

        // Droplets per iteration: 0 → one per cell (resolution²). Cap so a corrupt
        // param can't spin the generator; the per-cell density is plenty for relief.
        const u64 cells = static_cast<u64>(resolution) * resolution;
        const u64 autoCount = (params.DropletCount == 0) ? cells : params.DropletCount;
        const u32 dropletCount = static_cast<u32>(std::min<u64>(autoCount, 4u * cells));
        const u32 maxSteps = std::min(params.MaxDropletSteps, 256u);

        for (u32 iter = 0; iter < iterations; ++iter)
        {
            // Distinct, deterministic RNG stream per iteration so each pass drops
            // droplets at fresh positions while staying reproducible in `seed`.
            const u32 iterSeed = PcgHash(static_cast<u32>(seed)) + iter;

            for (u32 d = 0; d < dropletCount; ++d)
            {
                u32 rng = PcgHash(d + iterSeed);
                f32 px = RandomFloat(rng) * fMaxIdx;
                rng = PcgHash(rng);
                f32 py = RandomFloat(rng) * fMaxIdx;

                f32 dirX = 0.0f;
                f32 dirY = 0.0f;
                f32 speed = params.InitialSpeed;
                f32 water = params.InitialWater;
                f32 sediment = 0.0f;

                for (u32 step = 0; step < maxSteps; ++step)
                {
                    if (px < 0.0f || px >= fMaxIdx || py < 0.0f || py >= fMaxIdx)
                        break;

                    const HeightGrad hg = sampleHeightGrad(px, py);

                    // Update direction with inertia.
                    dirX = dirX * params.Inertia - hg.GradX * (1.0f - params.Inertia);
                    dirY = dirY * params.Inertia - hg.GradY * (1.0f - params.Inertia);

                    const f32 dirLen = std::sqrt(dirX * dirX + dirY * dirY);
                    if (dirLen < 1e-6f)
                    {
                        rng = PcgHash(rng);
                        const f32 angle = RandomFloat(rng) * glm::two_pi<f32>();
                        dirX = std::cos(angle);
                        dirY = std::sin(angle);
                    }
                    else
                    {
                        dirX /= dirLen;
                        dirY /= dirLen;
                    }

                    f32 newX = std::clamp(px + dirX, 0.0f, fMaxIdx - 0.001f);
                    f32 newY = std::clamp(py + dirY, 0.0f, fMaxIdx - 0.001f);

                    const f32 heightNew = sampleHeightGrad(newX, newY).Height;
                    const f32 heightDiff = heightNew - hg.Height;

                    // Sediment carrying capacity for the current slope/speed/water.
                    const f32 capacity =
                        std::max(-heightDiff * speed * water * params.SedimentCapacity, params.MinSedimentCapacity);

                    if (sediment > capacity || heightDiff > 0.0f)
                    {
                        // Deposit: fill an uphill pit up to the rise, else shed the
                        // over-capacity fraction.
                        const f32 depositAmount =
                            (heightDiff > 0.0f) ? std::min(sediment, heightDiff) : (sediment - capacity) * params.DepositSpeed;
                        sediment -= depositAmount;
                        depositAt(px, py, depositAmount);
                    }
                    else
                    {
                        // Erode: take up to the free capacity, never more than the drop.
                        const f32 erodeAmount = std::min((capacity - sediment) * params.ErodeSpeed, -heightDiff);
                        sediment += erodeAmount;
                        erodeAt(px, py, erodeAmount);
                    }

                    speed = std::sqrt(std::max(0.0f, speed * speed - heightDiff * params.Gravity));
                    water *= (1.0f - params.EvaporateSpeed);
                    if (water < 0.001f)
                        break;

                    px = newX;
                    py = newY;
                }
            }
        }

        // Erosion deposits/erodes without bound, so clamp back into the [0,1]
        // contract every downstream consumer (and the unit tests) rely on.
        for (f32& h : heights)
            h = std::clamp(h, 0.0f, 1.0f);
    }

    f32 TerrainGenerator::EvaluateRuleWeight(f32 height01, f32 slopeDeg, const TerrainLayerRule& rule)
    {
        const f32 hw = SmoothBand(height01, rule.MinHeight, rule.MaxHeight, rule.HeightBlend);
        const f32 sw = SmoothBand(slopeDeg, rule.MinSlopeDeg, rule.MaxSlopeDeg, rule.SlopeBlend);
        return hw * sw * std::max(0.0f, rule.Strength);
    }

    f32 TerrainGenerator::SlopeNoise(f32 metresX, f32 metresZ)
    {
        // Patches of about 90, 37, 15 and 7 m: a tongue of scree, its lobes, its frayed edge.
        const auto octave = [&](f32 wavelength, f32 plane)
        { return SimplexNoise3D(metresX / wavelength, plane, metresZ / wavelength); };
        return 0.42f * octave(90.0f, 3.7f) + 0.26f * octave(37.0f, 11.3f) + 0.18f * octave(15.0f, 23.9f) +
               0.14f * octave(7.0f, 41.3f);
    }

    void TerrainGenerator::EvaluateLayerWeights(f32 height01, f32 slopeDeg,
                                                const TArray<TerrainLayerRule>& rules,
                                                std::array<f32, MAX_TERRAIN_LAYERS>& outWeights, f32 slopeNoise)
    {
        outWeights.fill(0.0f);
        for (const TerrainLayerRule& rule : rules)
        {
            if (rule.LayerIndex < MAX_TERRAIN_LAYERS)
                outWeights[rule.LayerIndex] += EvaluateRuleWeight(height01, std::clamp(slopeDeg + slopeNoise * rule.SlopeNoiseDeg, 0.0f, 90.0f), rule);
        }

        f32 sum = 0.0f;
        for (const f32 w : outWeights)
            sum += w;

        if (sum > 1e-6f)
        {
            const f32 invSum = 1.0f / sum;
            for (f32& w : outWeights)
                w *= invSum;
        }
        else
        {
            // No rule claimed this texel — keep layer 0 fully on so the terrain is
            // never rendered with an all-zero splat weight (which reads as black).
            outWeights[0] = 1.0f;
        }
    }

    void TerrainGenerator::PackLayerWeights(const std::array<f32, MAX_TERRAIN_LAYERS>& weights,
                                            u8 outSplat0[4], u8 outSplat1[4])
    {
        for (u32 i = 0; i < 4; ++i)
        {
            outSplat0[i] = static_cast<u8>(std::lround(std::clamp(weights[i], 0.0f, 1.0f) * 255.0f));
            outSplat1[i] = static_cast<u8>(std::lround(std::clamp(weights[4 + i], 0.0f, 1.0f) * 255.0f));
        }
    }

    void TerrainGenerator::GenerateSplatmap(TerrainMaterial& material, const TerrainData& data,
                                            const TArray<TerrainLayerRule>& rules, u32 splatmapResolution,
                                            f32 worldSizeX, f32 worldSizeZ, f32 heightScale, const TerrainFormLayers& formLayers)
    {
        OLO_PROFILE_FUNCTION();

        if (rules.IsEmpty() || data.GetResolution() == 0)
        {
            OLO_CORE_WARN("TerrainGenerator::GenerateSplatmap - no rules or empty terrain; skipping");
            return;
        }

        const u32 res = std::clamp(splatmapResolution, 2u, kMaxTerrainResolution);
        material.InitializeCPUSplatmaps(res);
        RefreshSplatmapRegion(material, data, rules, { worldSizeX, worldSizeZ, heightScale },
                              { 0, 0, data.GetResolution(), data.GetResolution() }, formLayers);
        material.SetHandPainted(false);
        OLO_CORE_TRACE("TerrainGenerator: Auto-assigned splatmap ({}x{}, {} rules)", res, res, rules.Num());
    }

    bool TerrainGenerator::RefreshSplatmapRegion(TerrainMaterial& material, const TerrainData& data,
                                                 const TArray<TerrainLayerRule>& rules, glm::vec3 extent, glm::uvec4 bounds,
                                                 const TerrainFormLayers& formLayers)
    {
        const u32 res = material.GetSplatmapResolution();
        const u32 n = data.GetResolution();
        if (n < 2 || res < 2 || bounds.x >= bounds.z || bounds.y >= bounds.w || bounds.z > n || bounds.w > n)
            return false;

        TArray<u8>& splat0 = material.GetSplatmapData(0);
        TArray<u8>& splat1 = material.GetSplatmapData(1);
        if (splat0.Num() != static_cast<sizet>(res) * res * 4 || splat1.Num() != static_cast<sizet>(res) * res * 4)
        {
            OLO_CORE_ERROR("TerrainGenerator::GenerateSplatmap - splatmap buffers not allocated");
            return false;
        }

        // Expand in height samples before mapping to the splat grid. A
        // slope uses two bilinear samples one texel from its centre.
        const auto toSplat = [n, res](u32 sample)
        {
            return static_cast<u32>(u64{ sample } * (res - 1) / (n - 1));
        };
        const u32 x0 = toSplat(bounds.x > 2 ? bounds.x - 2 : 0);
        const u32 z0 = toSplat(bounds.y > 2 ? bounds.y - 2 : 0);
        const u32 x1 = toSplat(std::min(n - 1, bounds.z + 1)) + 1;
        const u32 z1 = toSplat(std::min(n - 1, bounds.w + 1)) + 1;
        const f32 invRes = 1.0f / static_cast<f32>(res - 1);
        // The CPU mirror can require a GPU sync. Resolve it once here.
        // Each job owns disjoint rows, and uploads stay on the caller.
        const auto& heights = data.GetHeightData();
        const bool noisy = std::ranges::any_of(rules, [](const TerrainLayerRule& rule)
                                               { return rule.SlopeNoiseDeg > 0.0f; });
        const TerrainForm* const form = data.GetForm().get();
        std::atomic<bool> plane0Changed{ false };
        std::atomic<bool> plane1Changed{ false };
        ParallelFor("TerrainSplatRows", static_cast<i32>(z1 - z0), 16, [&](i32 row)
                    {
            const u32 z = z0 + static_cast<u32>(row);
            std::array<f32, MAX_TERRAIN_LAYERS> weights{};
            bool row0Changed = false;
            bool row1Changed = false;
            for (u32 x = x0; x < x1; ++x)
            {
                const f32 nx = static_cast<f32>(x) * invRes;
                const f32 nz = static_cast<f32>(z) * invRes;

                const f32 h01 = TerrainData::SampleHeight(heights, n, nx, nz);
                // One implementation of the slope metric, shared with the
                // headless coverage tests — a rule band is expressed in these
                // degrees, so a second spelling of the conversion here would be
                // a mirror that can drift.
                f32 slopeDeg = 0.0f;
                if (!form)
                {
                    slopeDeg = TerrainData::SampleSlopeDegrees(heights, n, nx, nz, extent.x, extent.y, extent.z);
                }
                else
                {
                    // The same sum the light is computed from (TerrainRelief.glsl).
                    const glm::vec3 normal = TerrainData::SampleNormal(heights, n, nx, nz, extent.x, extent.y, extent.z);
                    const glm::vec2 slope = -glm::vec2(normal.x, normal.z) / std::max(normal.y, 1e-4f) + form->ReliefAt(nx, nz);
                    slopeDeg = glm::degrees(std::atan(glm::length(slope)));
                }

                EvaluateLayerWeights(h01, slopeDeg, rules, weights, noisy ? SlopeNoise(nx * extent.x, nz * extent.y) : 0.0f);
                if (form)
                    TerrainForm::Apply(form->SharesAt(nx, nz), formLayers, weights);

                const sizet idx = (static_cast<sizet>(z) * res + x) * 4;
                std::array<u8, 4> packed0{};
                std::array<u8, 4> packed1{};
                PackLayerWeights(weights, packed0.data(), packed1.data());
                if (std::memcmp(&splat0[idx], packed0.data(), 4) != 0)
                {
                    std::memcpy(&splat0[idx], packed0.data(), 4);
                    row0Changed = true;
                }
                if (std::memcmp(&splat1[idx], packed1.data(), 4) != 0)
                {
                    std::memcpy(&splat1[idx], packed1.data(), 4);
                    row1Changed = true;
                }
            }
            if (row0Changed)
                plane0Changed.store(true, std::memory_order_relaxed);
            if (row1Changed)
                plane1Changed.store(true, std::memory_order_relaxed); });

        const bool changed0 = plane0Changed.load(std::memory_order_relaxed);
        const bool changed1 = plane1Changed.load(std::memory_order_relaxed);
        if (changed0)
            material.UploadSplatmapRegion(0, x0, z0, x1 - x0, z1 - z0);
        if (changed1)
            material.UploadSplatmapRegion(1, x0, z0, x1 - x0, z1 - z0);
        return changed0 || changed1;
    }

    TArray<TerrainLayer> TerrainGenerator::MakeDefaultLayers()
    {
        TArray<TerrainLayer> layers;
        layers.Reserve(4);

        TerrainLayer sand;
        sand.Name = "Sand";
        sand.BaseColor = { 0.76f, 0.70f, 0.50f };
        sand.Roughness = 0.95f;
        sand.TilingScale = 16.0f;
        layers.Add(sand);

        TerrainLayer grass;
        grass.Name = "Grass";
        grass.BaseColor = { 0.28f, 0.45f, 0.17f };
        grass.Roughness = 0.9f;
        grass.TilingScale = 20.0f;
        layers.Add(grass);

        TerrainLayer rock;
        rock.Name = "Rock";
        rock.BaseColor = { 0.42f, 0.40f, 0.38f };
        rock.Roughness = 0.8f;
        rock.TilingScale = 12.0f;
        layers.Add(rock);

        TerrainLayer snow;
        snow.Name = "Snow";
        snow.BaseColor = { 0.92f, 0.93f, 0.96f };
        snow.Roughness = 0.6f;
        snow.TilingScale = 18.0f;
        layers.Add(snow);

        return layers;
    }

    TArray<TerrainLayerRule> TerrainGenerator::MakeDefaultRules()
    {
        TArray<TerrainLayerRule> rules;
        rules.Reserve(4);

        // 0: Sand — beaches / low flats.
        rules.Add({ 0, 0.0f, 0.12f, 0.06f, 0.0f, 35.0f, 8.0f, 1.0f });
        // 1: Grass — low-to-mid gentle slopes.
        rules.Add({ 1, 0.08f, 0.55f, 0.14f, 0.0f, 28.0f, 8.0f, 1.0f });
        // 2: Rock — any steep slope (cliffs) at any altitude.
        rules.Add({ 2, 0.0f, 1.0f, 0.0f, 32.0f, 90.0f, 10.0f, 1.0f });
        // 3: Snow — high altitude, not too steep.
        rules.Add({ 3, 0.62f, 1.0f, 0.14f, 0.0f, 50.0f, 10.0f, 1.0f });

        return rules;
    }

    TArray<FoliageLayer> TerrainGenerator::MakeFoliageLayersFromRules(const TArray<TerrainLayerRule>& rules)
    {
        TArray<FoliageLayer> layers;
        layers.Reserve(kDefaultFoliageProfiles.size());

        for (const FoliageProfile& profile : kDefaultFoliageProfiles)
        {
            // Find the first rule that paints this profile's material layer. No
            // rule → the layer is never textured, so growing foliage on it would
            // float over bare ground; skip it.
            const TerrainLayerRule* match = nullptr;
            for (const TerrainLayerRule& rule : rules)
            {
                if (rule.LayerIndex == profile.MaterialLayer)
                {
                    match = &rule;
                    break;
                }
            }
            if (!match)
                continue;

            FoliageLayer layer;
            layer.Name = profile.Name;
            layer.AlbedoPath = profile.AlbedoPath; // grass cutout → visible blades
            // Placement mask derived from the material rule, so vegetation
            // follows the exact band the splatmap paints.
            layer.SplatmapChannel = static_cast<i32>(profile.MaterialLayer);
            layer.MinSlopeAngle = std::clamp(match->MinSlopeDeg, 0.0f, 90.0f);
            // Tighten the rule's slope ceiling by the profile's own (grass falls
            // off cliffs sooner than the rock band it might overlap).
            layer.MaxSlopeAngle = std::clamp(std::min(match->MaxSlopeDeg, profile.SlopeCeilingDeg), layer.MinSlopeAngle, 90.0f);

            layer.Density = profile.Density;
            layer.MinScale = profile.MinScale;
            layer.MaxScale = profile.MaxScale;
            layer.MinHeight = profile.MinHeight;
            layer.MaxHeight = profile.MaxHeight;
            layer.BaseColor = profile.Color;
            layer.WindStrength = profile.WindStrength;
            layer.WindSpeed = profile.WindSpeed;
            layer.ViewDistance = profile.ViewDistance;
            layer.FadeStartDistance = profile.ViewDistance * 0.8f; // begin fade before the cull distance
            layer.RandomRotation = true;
            layer.Enabled = true;

            // ── Ecology (issue #1254) ────────────────────────────────────────
            // A GENERATED layer is new, so it gets the habitat rules switched
            // on. Nothing here touches a layer already on disk — FoliageLayer's
            // constructor defaults, which are what a stored scene deserializes
            // to, leave every one of these off.
            // Not clamped to half the band here any more — FoliagePlacement's
            // slope gate does that for every caller, including a value typed
            // straight into the inspector.
            layer.SlopeFeather = profile.SlopeFeather;
            layer.UseMoisture = true;
            layer.MinMoisture = profile.MinMoisture;
            layer.MaxMoisture = profile.MaxMoisture;
            layer.MoistureFeather = profile.MoistureFeather;
            layer.ClumpStrength = profile.ClumpStrength;
            layer.ClumpScale = profile.ClumpScale;
            layer.ClumpFalloff = profile.ClumpFalloff;
            layer.ClumpScaleInfluence = profile.ClumpScaleInfl;
            layer.ClumpGroup = profile.ClumpGroup;
            layer.SlopeSinkFactor = profile.SlopeSink;

            layers.Add(std::move(layer));
        }

        return layers;
    }

    TArray<FoliageLayer> TerrainGenerator::MakeDefaultFoliageLayers()
    {
        return MakeFoliageLayersFromRules(MakeDefaultRules());
    }
} // namespace OloEngine
