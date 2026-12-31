#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Terrain/Foliage/FoliageLayer.h"
#include "OloEngine/Terrain/TerrainForm.h"
#include "OloEngine/Terrain/TerrainLayer.h"

#include <array>
#include <glm/glm.hpp>
#include "OloEngine/Containers/Array.h"

namespace OloEngine
{
    class TerrainData;
    class TerrainMaterial;

    // Extra height-field shaping applied on top of the base fBm. Every field
    // defaults to an identity transform, so a TerrainHeightShaping{} produces
    // exactly the same field as the legacy single-fBm GenerateProcedural path.
    struct TerrainHeightShaping
    {
        // 0 = pure fBm (rolling hills); 1 = pure ridged multifractal (sharp
        // mountain ridges and valleys). Blended per-sample before normalization.
        f32 RidgeBlend = 0.0f;

        // Domain warp: displaces sample coordinates by a second noise field to
        // break up the grid-aligned look of plain fBm (meandering ridges/erosion
        // feel). 0 = off. In normalized [0,1] coordinate units.
        f32 WarpStrength = 0.0f;
        f32 WarpFrequency = 2.0f;

        // Terracing / stepping: quantize the normalized height into N flat steps
        // (mesa / rice-paddy look). 0 = off. Sharpness in [0,1) controls how flat
        // each plateau is (0 = linear, →1 = hard steps).
        u32 TerraceSteps = 0;
        f32 TerraceSharpness = 0.6f;

        // Height redistribution exponent applied to the normalized field.
        // >1 flattens lowlands and sharpens peaks (island / deep-valley shaping);
        // <1 raises lowlands (plateau-heavy). 1 = identity.
        f32 HeightExponent = 1.0f;

        // Radial island mask (issue #880). 0 = off — the field is a plain tile
        // and whatever the noise happens to leave high at the tile border is a
        // vertical cliff wall where the terrain ends. > 0 multiplies the
        // normalized field by a radial mask that is 1 inside IslandFalloffRadius
        // and smoothly reaches 0 on the tile's inscribed circle (normalized
        // radius ~0.5), so every border texel — corners included, they sit at
        // ~0.707 — is driven to the tile's base height. At strength 1 that is a
        // guarantee, not a tendency: it is what lets a terrain tile meet an ocean
        // without a seam, because the shoreline is then shaped by the mask
        // instead of truncated by the tile boundary.
        //
        // Measured on the Drift island before this existed: 64.9% of the tile
        // border was above sea level. No combination of the knobs above can fix
        // that — they are all uniform over the tile, and this one is the only
        // radial term.
        //
        // Applied straight after the [0,1] normalization and BEFORE the exponent
        // and terrace passes, so those still shape the island's profile; both map
        // 0 to 0, so the border guarantee survives them. The erosion post-pass
        // does NOT preserve it on its own — a droplet dying on the border deposits
        // sediment there — so GenerateHeightField re-applies the mask factor on
        // the zeroed texels afterwards, and only on those.
        f32 IslandFalloff = 0.0f;       // Mask strength [0,1]. 0 = off.
        f32 IslandFalloffRadius = 0.3f; // Normalized radius the mask starts falling at, [0, 0.5).

        auto operator==(const TerrainHeightShaping& o) const -> bool;
    };

    // Hydraulic-erosion knobs for the deterministic CPU generation post-pass
    // (TerrainGenerator::ApplyErosion). These mirror the GPU editor brush's
    // ErosionSettings one-for-one so the physics is identical; the only
    // difference is the CPU path runs droplets sequentially (reproducible)
    // instead of one-thread-per-droplet (racy). Defaults match the editor brush.
    struct ErosionParams
    {
        // Droplets simulated per iteration. 0 → auto: resolution² (one droplet
        // per cell), the standard density. A higher value erodes more per pass.
        u32 DropletCount = 0;
        u32 MaxDropletSteps = 64;        // Max simulation steps per droplet
        f32 Inertia = 0.05f;             // Direction inertia [0,1]
        f32 SedimentCapacity = 4.0f;     // Sediment capacity multiplier
        f32 MinSedimentCapacity = 0.01f; // Minimum capacity floor
        f32 DepositSpeed = 0.3f;         // Deposit rate [0,1]
        f32 ErodeSpeed = 0.3f;           // Erosion rate [0,1]
        f32 EvaporateSpeed = 0.01f;      // Water evaporation per step [0,1]
        f32 Gravity = 4.0f;              // Gravity constant
        f32 InitialWater = 1.0f;         // Starting water volume
        f32 InitialSpeed = 1.0f;         // Starting droplet speed
        u32 ErosionRadius = 3;           // Brush radius for erosion/deposition (texels)
    };

    // One automatic material-assignment rule: a height band crossed with a slope
    // band selects a material layer. Rules are evaluated per splatmap texel and
    // their weights summed per layer, then normalized — so overlapping rules blend.
    struct TerrainLayerRule
    {
        u32 LayerIndex = 0; // Which material layer (0..MAX_TERRAIN_LAYERS-1) this rule feeds

        // Height band (normalized [0,1] terrain height). Weight is 1 inside
        // [MinHeight, MaxHeight] and smoothly falls to 0 over HeightBlend on each side.
        f32 MinHeight = 0.0f;
        f32 MaxHeight = 1.0f;
        f32 HeightBlend = 0.08f;

        // Slope band (degrees from horizontal; 0 = flat, 90 = vertical cliff).
        f32 MinSlopeDeg = 0.0f;
        f32 MaxSlopeDeg = 90.0f;
        f32 SlopeBlend = 6.0f;

        f32 Strength = 1.0f; // Overall weight multiplier for this rule

        // Degrees by which a fixed noise field shifts the slope this rule reads, so
        // its edge breaks into patches instead of following a smooth contour. All
        // rules read ONE field: give neighbouring bands the same value, or gaps open.
        f32 SlopeNoiseDeg = 0.0f;

        auto operator==(const TerrainLayerRule& o) const -> bool;
    };

    // Rule-based procedural terrain generation. Two responsibilities:
    //   1. Shape a height field (fBm + ridged + domain-warp + terrace + exponent).
    //   2. Auto-assign material layers (the splatmap) from height/slope rules so a
    //      generated terrain comes out textured + ready for slope-aware foliage,
    //      instead of a single untextured layer.
    //
    // The math helpers (Terrace, EvaluateRuleWeight, EvaluateLayerWeights,
    // PackLayerWeights, GenerateHeightField) are pure CPU and unit-tested; the
    // GenerateHeightmap / GenerateSplatmap entry points additionally upload to the GPU.
    class TerrainGenerator
    {
      public:
        // Base fBm parameters (mirror the TerrainComponent procedural fields) plus
        // the extra shaping. Resolution is the heightmap edge length in texels.
        struct HeightParams
        {
            u32 Resolution = 512;
            i32 Seed = 42;
            u32 Octaves = 6;
            f32 Frequency = 3.0f;
            f32 Lacunarity = 2.0f;
            f32 Persistence = 0.45f;
            TerrainHeightShaping Shaping;

            // Optional hydraulic-erosion post-pass. 0 = off (the field is returned
            // un-eroded, exactly as before). > 0 runs that many deterministic
            // erosion iterations on the shaped field, seeded from Seed.
            i32 ErosionIterations = 0;
            ErosionParams Erosion;
        };

        // ── Height field ────────────────────────────────────────────────────

        // Pure CPU. Fills a normalized [0,1] height field (Resolution × Resolution,
        // row-major). No GPU access — safe to call headless / in unit tests. When
        // params.ErosionIterations > 0 the shaped field is run through the
        // deterministic erosion post-pass (ApplyErosion) before returning.
        static void GenerateHeightField(TArray<f32>& outHeights, const HeightParams& params);

        // Generate the field and push it into a TerrainData (re-uploads to GPU).
        static void GenerateHeightmap(TerrainData& data, const HeightParams& params);

        // Deterministic CPU hydraulic erosion. Mutates `heights` (row-major,
        // resolution × resolution) in place: `iterations` batches of water
        // droplets carve channels and deposit sediment, then the field is
        // re-clamped to [0,1]. Reproducible for a given (seed, params) — droplets
        // run sequentially, unlike the GPU editor brush whose parallel writes
        // race. Pure CPU; safe headless / in unit tests. A no-op if iterations or
        // resolution is 0, or `heights` isn't resolution² long.
        static void ApplyErosion(TArray<f32>& heights, u32 resolution, u32 iterations,
                                 const ErosionParams& params, i32 seed);

        // ── Material / splatmap auto-assignment ─────────────────────────────

        // Evaluate the rules across the terrain and write the two RGBA8 splatmaps
        // (layers 0-3 → splatmap 0, layers 4-7 → splatmap 1), then upload.
        // Without a graphics device the weights exist on the CPU only.
        // Height comes from data.GetHeightAt; slope from data.GetNormalAt. Where the
        // data has a form (TerrainForm, issue #2173) the rules see the surveyed slope,
        // and `formLayers` take exactly the share the form gives them.
        static void GenerateSplatmap(TerrainMaterial& material, const TerrainData& data,
                                     const TArray<TerrainLayerRule>& rules, u32 splatmapResolution,
                                     f32 worldSizeX, f32 worldSizeZ, f32 heightScale,
                                     const TerrainFormLayers& formLayers = {});

        // Refresh existing maps after a half-open height-sample edit. Returns true if any
        // packed splatmap texel in the refreshed region changed (only changed planes upload
        // and bump the splatmap revision).
        static bool RefreshSplatmapRegion(TerrainMaterial& material, const TerrainData& data,
                                          const TArray<TerrainLayerRule>& rules, glm::vec3 extent, glm::uvec4 bounds,
                                          const TerrainFormLayers& formLayers = {});

        // ── Pure helpers (unit-tested) ──────────────────────────────────────

        // Map a normalized height [0,1] onto `steps` flat plateaus. Monotonic
        // non-decreasing; Terrace(0)=0, Terrace(1)=1; steps==0 returns h unchanged.
        [[nodiscard]] static f32 Terrace(f32 h, u32 steps, f32 sharpness);

        // Membership weight of a single rule at the given height/slope, in [0, Strength].
        [[nodiscard]] static f32 EvaluateRuleWeight(f32 height01, f32 slopeDeg, const TerrainLayerRule& rule);

        // Sum every rule's contribution per layer and normalize so the weights sum
        // to 1. If no rule matches, falls back to layer 0 fully on (so the terrain
        // is never left with an all-zero splat texel).
        static void EvaluateLayerWeights(f32 height01, f32 slopeDeg,
                                         const TArray<TerrainLayerRule>& rules,
                                         std::array<f32, MAX_TERRAIN_LAYERS>& outWeights, f32 slopeNoise = 0.0f);

        // The field behind SlopeNoiseDeg, about [-1, 1], at a point in metres.
        [[nodiscard]] static f32 SlopeNoise(f32 metresX, f32 metresZ);

        // Quantize normalized layer weights into the two RGBA8 splatmap texels.
        static void PackLayerWeights(const std::array<f32, MAX_TERRAIN_LAYERS>& weights,
                                     u8 outSplat0[4], u8 outSplat1[4]);

        // ── Presets ─────────────────────────────────────────────────────────

        // A ready-to-use sand → grass → rock → snow layer set (solid colours, no
        // texture files required) and the matching height/slope rules. Together
        // they turn "enable procedural + auto material" into a textured planet
        // out of the box.
        [[nodiscard]] static TArray<TerrainLayer> MakeDefaultLayers();
        [[nodiscard]] static TArray<TerrainLayerRule> MakeDefaultRules();

        // ── Foliage auto-population ─────────────────────────────────────────

        // Emit a FoliageComponent layer set from the terrain's auto-material
        // rules. The foliage system already places vegetation by reading a
        // splatmap channel + slope; this closes the loop so the *same* rules
        // that paint the splatmap also vegetate the world — "generate a
        // textured world" becomes "generate a vegetated world" in one step.
        //
        // For each built-in vegetation profile (grass + wildflowers on the
        // grass layer, sparse dune grass on the sand layer — the default
        // sand/grass/rock/snow biome shared with MakeDefaultLayers /
        // MakeDefaultRules, layer indices 0..3) the emitted FoliageLayer takes
        // its placement mask straight from the matching TerrainLayerRule:
        // SplatmapChannel = the layer it grows on, and the slope band is the
        // rule's slope band tightened by the profile's own slope ceiling — so
        // vegetation lands exactly where its ground texture is and never on the
        // cliffs above it. A profile whose layer no rule references is skipped
        // (no painted texture → no vegetation), and bare rock / snow get none.
        // Pure CPU — safe headless / in unit tests; the returned layers are
        // ordinary serialized FoliageLayers (no new ECS state).
        [[nodiscard]] static TArray<FoliageLayer> MakeFoliageLayersFromRules(const TArray<TerrainLayerRule>& rules);

        // One-click preset: the foliage that matches MakeDefaultLayers() /
        // MakeDefaultRules(). Equivalent to
        // MakeFoliageLayersFromRules(MakeDefaultRules()).
        [[nodiscard]] static TArray<FoliageLayer> MakeDefaultFoliageLayers();
    };
} // namespace OloEngine
