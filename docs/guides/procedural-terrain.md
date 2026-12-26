# Procedural Terrain Generation

Implements [issue #113](https://github.com/drsnuggles8/OloEngineBase/issues/113)
(terrain side). OloEngine already had a mature terrain *rendering* stack —
chunked + quadtree LOD + tessellation, streaming, splat-mapped PBR material
layers, voxel overrides and foliage instancing — plus a single-fBm
`TerrainData::GenerateProcedural`. What it lacked was a real **generation**
system: the procedural path produced a grey, untextured noise heightmap that
you then had to hand-paint. This feature closes that gap.

Two things are now generated, not authored:

1. **A richer height field** — fBm plus ridged multifractal, domain warp,
   terracing and height redistribution.
2. **The material splatmap** — material layers are auto-assigned by height and
   slope rules, so a generated terrain comes out textured (sand → grass → rock →
   snow) and ready for the existing slope-aware foliage scatter.

Level/dungeon generation (rooms, prefab stamping) is explicitly **out of
scope** here — this is terrain.

A terrain does not have to be generated at load. One built **from files** sets
`HeightmapPath` (and `ProceduralEnabled: false`, `AutoMaterial: false`) and
names its material maps; see [Terrain from files](#terrain-from-files) below.

---

## Module

[`OloEngine/Terrain/TerrainGenerator.{h,cpp}`](../../OloEngine/src/OloEngine/Terrain/TerrainGenerator.h)
— a stateless utility. The math helpers are pure CPU (unit-tested, no GL); the
two entry points additionally touch the GPU.

### Height field

`TerrainGenerator::GenerateHeightField(out, HeightParams)` (pure) /
`GenerateHeightmap(TerrainData&, HeightParams)` (uploads). `HeightParams`
carries the base fBm knobs (mirroring the existing `TerrainComponent`
procedural fields) plus a `TerrainHeightShaping`:

| Knob | Effect |
|---|---|
| `RidgeBlend` | 0 = rolling fBm hills, 1 = sharp ridged-multifractal mountains (per-sample blend) |
| `WarpStrength` / `WarpFrequency` | Domain warp — displaces sample coords by a second noise field so ridges meander instead of following the lattice |
| `TerraceSteps` / `TerraceSharpness` | Quantize height into flat plateaus (mesa / rice-paddy look); 0 = off |
| `HeightExponent` | Redistribute the normalized field; >1 flattens lowlands and sharpens peaks (islands / deep valleys) |

Every shaping field defaults to an identity transform, so a default
`TerrainHeightShaping{}` reproduces the legacy plain-fBm terrain — existing
scenes are unchanged. Generation is fully deterministic in `Seed`, which is the
precondition for the golden-render evidence test and for reproducible scenes.

### Erosion post-pass

`HeightParams::ErosionIterations` (0 = off) optionally runs a **hydraulic-erosion
post-pass** over the shaped field before it's returned, carving drainage channels
and depositing talus/sediment. `TerrainGenerator::ApplyErosion(heights, res,
iterations, ErosionParams, seed)` is a pure-CPU droplet simulation: each droplet
starts at a seeded random texel, follows the height gradient downhill, erodes when
it has spare sediment capacity and deposits when it's over capacity (the
Sebastian-Lague / "Interactive erosion" droplet model). The physics knobs in
`ErosionParams` mirror the GPU editor brush's `ErosionSettings` one-for-one — the
**difference is determinism**: the editor brush
([`TerrainErosion`](../../OloEngine/src/OloEngine/Terrain/Editor/TerrainErosion.h)) is a
compute shader whose one-thread-per-droplet writes race, so it's non-reproducible;
the generation post-pass runs droplets *sequentially* on the CPU so the same
`(Seed, ErosionIterations)` always yields a bit-identical field (the same
reproducibility contract the rest of generation keeps). Each iteration drops one
droplet per cell (`resolution²`); the field is re-clamped to `[0,1]` on return.
It's off by default and headless-safe (no GL), so it runs in the same CPU
generation path as the noise — no GPU readback required.

### Auto-material (splatmap)

`TerrainGenerator::GenerateSplatmap(material, data, rules, splatRes, worldX,
worldZ, heightScale)` evaluates a list of `TerrainLayerRule`s per splatmap texel
and writes the two RGBA8 splatmaps (layers 0–3 → splatmap 0, 4–7 → splatmap 1).

Each rule maps a **height band × slope band** onto one material layer:

```cpp
struct TerrainLayerRule {
    u32 LayerIndex;
    f32 MinHeight, MaxHeight, HeightBlend;   // normalized [0,1] height + soft edge
    f32 MinSlopeDeg, MaxSlopeDeg, SlopeBlend; // surface slope in degrees + soft edge
    f32 Strength;                             // weight multiplier
    f32 SlopeNoiseDeg;                        // breaks the slope edge into patches; same value on neighbouring bands
};
```

Height comes from `TerrainData::GetHeightAt`, slope from
`TerrainData::GetNormalAt` (`acos(normal.y)`). Overlapping rules sum per layer
then normalize, so transitions blend; a texel that no rule claims falls back to
layer 0 (never an all-zero/black splat weight).

The brush can paint over generated weights. The strokes last until the rules run
again: after a changed height field, rule or resolution. Play and a loaded save
build the terrain in another world, with splatmaps of its own, and keep the
strokes when the ground and the rules are the same
(`TerrainComponent::TakeMaterialOf`). If the strokes cannot be read back from the
GPU, the log says so and the rules write the new world's weights; after Play the
edited terrain still has its strokes. Where the ground of the other world was
edited after it was built (`Scene::EditTerrainHeights`, the sculpt brush and its
undo, erosion), the rules write the weights again for the ground from before, so
strokes on the edited part are lost (`TerrainComponent::m_AutoSplatRefreshRegion`).
The edited part is one rectangle around all edits (`TerrainData::GetReplacedRegion`);
erosion counts as the whole terrain. A grade that comes before the new world has
built its terrain costs only the strokes under it too.

`MakeDefaultLayers()` + `MakeDefaultRules()` provide a ready sand/grass/rock/snow
biome (solid colours — no texture files needed) so "enable procedural + auto
material" yields a textured planet out of the box.

### Virtual texturing (optional surfacing path)

`TerrainComponent::m_VirtualTextureEnabled` swaps the per-pixel splat blend for a
feedback-driven virtual texture (issue #715). The blend itself is
unchanged — it just runs **once per cache tile** in a compute kernel instead of
once per pixel. The *virtual* surface is up to 32 768 texels across the terrain
against the splatmap's 512; only the pages the camera actually asked for are
resident in the physical cache at any moment, which is the whole point of the
indirection map.

It is an alternative, not a replacement: with the flag off, everything above
behaves exactly as it did. Streamed terrain always keeps the splat path (each
streamed tile has its own material and its own `[0,1]` UV space, which one
uniform virtual image cannot address).

The five sizing knobs are a memory/density trade:

| Field | Default | What it costs |
|---|---|---|
| `VTVirtualPagesWide` | 256 | virtual resolution; also the indirection map's size |
| `VTPageTexels` | 128 | unique texels per page edge |
| `VTBorderTexels` | 4 | what keeps a linear filter from bleeding across a page seam |
| `VTCacheTilesWide` | 16 | the residency budget — 16² tiles ≈ 38 MB |
| `VTMaxTileBakesPerFrame` | 8 | convergence speed against frame-time stability |

The terrain inspector shows residency, page requests, tiles baked, deferred
requests and evictions while it runs; `OloEditor/SandboxProject/Assets/Scenes/TerrainVirtualTextureTest.olo`
is the scene that enables it with eight layers.

**Read [`docs/agent-rules/terrain-virtual-texturing.md`](../agent-rules/terrain-virtual-texturing.md)
before changing anything inside the loop** — every defect this subsystem can have
is a wrong address, and a wrong address renders plausible content in the wrong
place rather than an error.

### Terrain from files

The serialized fields of a `TerrainComponent` that take a file are content paths
(project-relative `Assets/...`, or relative to the working directory):

| Field | File | Notes |
|---|---|---|
| `HeightmapPath` | square 16-bit (or 8-bit) grey PNG | 0 is the tile floor, full scale is floor + `HeightScale`. Decoded on the CPU too, so a headless run builds collision from it. |
| `SplatmapPath0` / `SplatmapPath1` | RGBA8, same size as each other | weights of layers 0-3 and 4-7. Linear. Every texel's eight weights should sum to one. |
| `MacroMapPath` | RGBA8 | RGB multiplies the blended albedo, 128 is neutral (ceiling about x2); alpha is dryness, 255 dry. Applied on every render path, after the virtual-texture resolve too. |
| `Layers[].AlbedoPath` / `NormalPath` / `ARMPath` | any image | resampled to `LayerResolution`. Albedo is sRGB. Normals are OpenGL convention. ARM is AO, roughness, metallic, with the layer's height in alpha for the height blend. |

All of them have image row 0 on the tile's z = 0 edge. The height map is a grid of
**samples**: its first and last texels sit on the tile's edges, so an N px map has
a height every `size / (N - 1)` metres, on the CPU, in the collision shape and in
every shader (`include/TerrainHeightUV.glsl`). The splatmaps and the macro map
are grids of **areas**: texel j covers the j-th N-th of the tile. `LayerResolution` (64 to
4096, a power of two, default 512) is the size the layer arrays are built at.
`Layers[].TilingScale` is the number of repeats **across the tile**, on flat
ground and on the triplanar projections alike: for a repeat every 2.4 m on a
420 m tile, write 175. Layers repeat with 16x anisotropic filtering and are
sampled at two scales (a second, coarser one fades in from 40 to 160 m) so a
repeat does not show as a grid at range. Two terrains that name the same layer
files share one set of arrays.

`OloEditor/SandboxProject/Assets/Scenes/Drift.olo` is the scene built this way;
its six islands' maps come from `tools/drift-islands`
([generated-island-height-maps.md](../agent-rules/generated-island-height-maps.md)).

### Foliage auto-population

The foliage scatter already places vegetation by reading a splatmap channel +
slope (`FoliageLayer::SplatmapChannel` / `MinSlopeAngle` / `MaxSlopeAngle`), but
nothing connected it to generation — you hand-authored each layer. `TerrainGenerator::MakeFoliageLayersFromRules(rules)`
closes that loop: it emits a `std::vector<FoliageLayer>` from the *same*
`TerrainLayerRule`s that paint the splatmap, so generating a textured world also
vegetates it.

A small built-in vegetation table (dense grass + sparse wildflowers on the grass
layer, sparse dune grass on the sand layer — the default sand/grass/rock/snow
biome) decides *what* to scatter; the *where* is taken from the matching rule:
each emitted layer's `SplatmapChannel` is the material layer it grows on, and its
slope band is the rule's slope band tightened by the profile's own ceiling — so
vegetation lands exactly on the band the splatmap paints and never climbs the
cliffs above it. A profile whose material layer no rule references is skipped (no
painted texture → no vegetation), and bare rock / snow carry none. The result is
an ordinary serialized `FoliageComponent` layer set — **no new ECS state**, it
round-trips through the existing `FoliageLayer` (de)serializers. `MakeDefaultFoliageLayers()`
is the convenience preset (`MakeFoliageLayersFromRules(MakeDefaultRules())`).

---

## Wiring

- **Component** — [`TerrainComponent`](../../OloEngine/src/OloEngine/Scene/Components.h)
  gains `m_HeightShaping`, `m_AutoMaterial`, `m_LayerRules`,
  `m_SplatmapGenResolution`, `m_ProceduralErosionIterations` (all serialized) and
  a runtime `m_AutoSplatNeedsRebuild` flag.
- **Runtime** — [`Scene::ProcessScene3DSharedLogic`](../../OloEngine/src/OloEngine/Scene/Scene.cpp)
  routes the procedural path through `TerrainGenerator::GenerateHeightmap`, and
  after the material's texture arrays are built, regenerates the splatmap via
  `GenerateSplatmap` whenever the height field or the rules change. Runs on both
  the runtime and editor render paths.
- **Serialization** — `SceneSerializer` (YAML) and `SaveGameComponentSerializer`
  (binary) round-trip the new fields. The save-game format version was bumped
  **2 → 3** for the shaping/auto-material fields and **4 → 5** for
  `ProceduralErosionIterations` (`kSaveGameFormatVersion`); older saves are
  rejected by the header check rather than misread.
- **Editor** — the Terrain inspector
  ([`SceneHierarchyPanel`](../../OloEditor/src/Panels/SceneHierarchyPanel.cpp)) adds
  the shaping sliders under *Procedural Generation* and an *Auto-Material*
  section with an "Apply Default Biome Preset" button, an editable rule list and
  "Generate Splatmap Now". Height-shaping edits apply on **Regenerate** (the
  same deferred-apply model the existing procedural params use). The Foliage
  inspector adds a **"Generate from Terrain Rules"** button that fills the
  layer list from the sibling `TerrainComponent`'s auto-material rules (falling
  back to the default biome when none exist) — the one-click "vegetate this
  world". The sandbox ships a `FoliageGenerationTest.olo` demo scene (rolling
  grassland + auto-material + the emitted foliage) wired as the project's
  `StartScene` so the result is visible on open; the grass renders with the
  stock `assets/textures/grass.png` cutout billboard.

---

## Scripting (C# / Lua)

Implements [issue #293](https://github.com/drsnuggles8/OloEngineBase/issues/293).
The scalar generation params are exposed to **both** scripting layers so gameplay
code can drive procedural worlds at runtime — pick a seed per run, regenerate on
a level transition, scale `HeightScale`/shaping from game state — instead of
terrain being purely editor-authored.

Exposed (read/write) on `TerrainComponent`:

| Script name | Backing field | Type |
|---|---|---|
| `ProceduralEnabled` | `m_ProceduralEnabled` | bool |
| `Seed` | `m_ProceduralSeed` | int |
| `Resolution` | `m_ProceduralResolution` | uint |
| `Octaves` | `m_ProceduralOctaves` | uint |
| `Frequency` / `Lacunarity` / `Persistence` | `m_Procedural*` | float |
| `WorldSizeX` / `WorldSizeZ` / `HeightScale` | `m_WorldSize*` / `m_HeightScale` | float |
| `RidgeBlend` / `WarpStrength` / `WarpFrequency` | `m_HeightShaping.*` | float |
| `TerraceSteps` | `m_HeightShaping.TerraceSteps` | uint |
| `TerraceSharpness` / `HeightExponent` | `m_HeightShaping.*` | float |
| `ErosionIterations` | `m_ProceduralErosionIterations` | int |
| `AutoMaterial` | `m_AutoMaterial` | bool |
| `SplatmapGenResolution` | `m_SplatmapGenResolution` | uint |

The nested `TerrainHeightShaping` scalars are *flattened* onto the component — the
C# bindings come from custom `OLO_PROPERTY` `Get`/`Set` expressions that forward to
`m_HeightShaping.*`, and the Lua usertype does the same. `m_LayerRules`, the
material/layers, the streaming/voxel config and all `Ref<>` runtime handles stay
editor-only (they don't map to the scalar `OLO_PROPERTY` model).

**The regeneration trigger.** `OLO_PROPERTY` only generates field get/set, so
setting `Seed` alone has no way to *re-run* generation. `TerrainComponent::Regenerate()`
is that trigger — it drops the cached `TerrainData` / chunk manager / streamer and
arms `m_NeedsRebuild` / `m_AutoSplatNeedsRebuild`, so the next
`Scene::ProcessScene3DSharedLogic` tick rebuilds the height field from the current
params (reusing the existing rebuild path — no new generation code). It's bound as
a C# method (`TerrainComponent_Regenerate` internal-call) and a Lua usertype
function (`regenerate`). Set the params first, then call `Regenerate()`; the actual
rebuild happens once, on the next render tick. (Just flipping `m_NeedsRebuild`
would *not* work — the rebuild only regenerates the height field when
`m_TerrainData` is null, which is exactly what `Regenerate()` resets.)

C# ([`TerrainController.cs`](../../OloEditor/SandboxProject/Assets/Scripts/Source/TerrainController.cs)):

```csharp
var terrain = GetComponent<TerrainComponent>();
terrain.Seed = new System.Random().Next();  // fresh world each run
terrain.Octaves = 7;
terrain.RidgeBlend = 1.0f;                   // sharp mountains
terrain.HeightScale = 120.0f;
terrain.Regenerate();                        // rebuild on the next tick
```

Lua ([`LuaTerrainController.lua`](../../OloEditor/SandboxProject/Assets/Scripts/LuaScripts/LuaTerrainController.lua)):

```lua
local terrain = entity_utils.get_component(entityID, "TerrainComponent")
terrain.seed = 1337
terrain.octaves = 7
terrain.ridgeBlend = 1.0
terrain.heightScale = 120.0
terrain:regenerate()
```

Lua setters validate finiteness / sane ranges (mirroring the `WaterComponent`
usertype); the C# setters inherit the generated `std::isfinite` guard on floats.

A ready-made demo scene,
[`ScriptedTerrainDemo.olo`](../../OloEditor/SandboxProject/Assets/Scenes/ScriptedTerrainDemo.olo),
wires both scripts onto two side-by-side procedural terrains (left = Lua, right =
C#); each picks a fresh seed on start and regenerates on the **R** key.

---

## Tests

- **CPU contracts** —
  [`TerrainGeneratorTest.cpp`](../../OloEngine/tests/Terrain/TerrainGeneratorTest.cpp)
  (`unit`, runs in CI): determinism, [0,1]/finite range under every shaping
  knob, seed sensitivity, terrace endpoints/monotonicity/plateaus, rule band
  membership + slope selection, weight normalization, the no-match → layer 0
  fallback, and splatmap byte packing. The erosion post-pass adds its own
  contracts: same-`(Seed, ErosionIterations)` determinism, still-[0,1]/finite
  after carving, `ErosionIterations == 0` ≡ the un-eroded field, and the
  standalone `ApplyErosion` guards (seed sensitivity, no-op on 0 iterations or a
  mismatched buffer).
- **Visual evidence** —
  [`TerrainGenerationEvidenceTest.cpp`](../../OloEngine/tests/Rendering/PropertyTests/TerrainGenerationEvidenceTest.cpp)
  (`L8`): renders a generated, auto-materialed terrain through the full editor
  pipeline from an oblique + top-down pose and asserts framing-independent
  *banding* contracts (many distinct colour buckets + a wide luminance spread) —
  i.e. the splatmap actually reached the shader and the terrain is textured, not
  a flat single layer. Writes PNGs to `OloEditor/assets/tests/visual/` under
  `--olo-golden-rebase`. SKIPs cleanly without a GL 4.6 context.
- **Script-driven regeneration** —
  [`LuaDrivesTerrainRegenerationTest.cpp`](../../OloEngine/tests/Functional/Scripting/LuaDrivesTerrainRegenerationTest.cpp)
  (`Functional`, runs in CI): drives a real `Scene::OnUpdateRuntime` tick where a
  Lua script sets `seed` + `octaves` through the usertype and calls `regenerate()`,
  then asserts the params round-tripped, `regenerate()` dropped the cached
  `TerrainData` + armed the rebuild flags, and the script-set params
  deterministically change the `GenerateHeightField` output (the CPU half of the
  Scene's GPU rebuild — the actual heightmap upload only runs from the render path,
  which Functional tests don't drive). The C# binding surface is generated by
  OloHeaderTool and compiled into `OloEngine-ScriptCore`.

---

## Future work

- ~~**Hydraulic/thermal erosion as a generation stage.**~~ **Done** — a
  deterministic CPU hydraulic-erosion post-pass now runs inside
  `GenerateHeightField`, gated on the serialized `ErosionIterations` count (see
  *Erosion post-pass* above). Still open: **thermal** (talus-angle) erosion as a
  distinct mode, and porting the pass to the GPU with a deterministic ordering for
  large heightmaps.
- **Biome masks.** A low-frequency biome noise selecting between rule *sets*
  (desert / alpine / temperate) instead of one global rule list.
- ~~**Foliage auto-population from rules.**~~ **Done** —
  `TerrainGenerator::MakeFoliageLayersFromRules` emits matching `FoliageLayer`s
  from the auto-material rules, and the Foliage inspector's *Generate from
  Terrain Rules* button makes "generate a vegetated world" one click (see
  *Foliage auto-population* above). Still open: per-rule authoring of vegetation
  profiles (the kind/density table is currently built-in for the default biome)
  and mesh-asset foliage (the preset emits billboard-quad grass — assigning real
  plant meshes is still manual).
- **Non-square / streamed generation.** The generator is single-tile; wiring it
  into `TerrainStreamer` would allow infinite procedural worlds.
- ~~**Virtual texturing.**~~ **Done** (#715) — the terrain now runs a full
  feedback-driven virtual texture: a fixed grid with a mip-chained indirection
  map, incremental indirection deltas instead of a whole-map rebuild, adaptive
  variable-size virtual images allocated from the shared power-of-two
  `AtlasAllocator` (#718), and BC7-compressed cache tiles. The invariants and
  the failure modes are in
  [terrain-virtual-texturing.md](../agent-rules/terrain-virtual-texturing.md).

### Ledges on rock

`TerrainLayer::LedgeHeight` (metres, 0 = off) gives a rock layer the form of a cliff: level beds broken into
blocks, with gaps, and turf from the neighbouring layer on some ledges. A tiled photograph alone reads as
wallpaper near by and as smears far off. The pattern is cut out of a solid (`include/TerrainLedges.glsl`), so
no projection stretches it and the same ledge stands there from every distance.

- One height serves all ledged layers of a terrain, the tallest one set.
- On rock steeper than about 30 degrees the beds are also in the surface: the control stages cut the mesh
  finer there, down to 0.055 ledge heights, and the evaluation stages shift it level
  (`include/TerrainLedgeShape.glsl`). The outline breaks up and ledges cast shadows. It needs
  `TessellationEnabled` and a splat map; recipe terrains (`ContinuousLod`) keep the smooth surface. Every pass that draws the terrain must apply the same shift, or shadows and depth
  part from the picture.
- Level rock has blocks and cracks but no risers: a face needs a direction, and they fade in from 3 to 14 degrees.
- Chunks are culled against a frustum grown by `TerrainSurfaceShading::kLedgeReach`. A larger term in
  `oloTerrainLedgeOffset` needs a larger reach.
- Collision, picking and planting use the height map, without the shift.
- A ledged layer takes no part in the enlarged far detail (`oloTerrainApplyFarDetail`).
- If a new layer field seems to do nothing, an older build may have written the scene's `.scenebin` sidecar
  after the edit. Save the scene again or delete the sidecar.

### Rock and other things that are no plants

Two `FoliageLayer` fields let a layer cover steep ground with scanned rock:

- `FaceDownhill`: the mesh's +Z looks downhill, give or take 20 degrees. It wins over `RandomRotation`.
- `FollowsForest: false`: the terrain recipe's forest neither thins nor tints the layer, the far forest map ignores it,
  and snow settles on it by slope (`oloStoneSnowCoverFromUp`) instead of clumping as it does on boughs.

Let the pieces overlap and give them edges that dive into the ground, or the slope shows between them as a flat picture.

### Where single trees become a colour of the ground

Between a layer's `FadeStartDistance` and `ViewDistance` its trees shrink away and the forest's colour takes over
(`oloTerrainApplyMacroMap`). The colour fills exactly what the trees leave open, so it has to know how fast they go:
the exponent 1.8 fits the solid fade (`FoliageLod::SolidShare`). Change one with the other, or the ground shows
through as a ring round the camera. `Forest.TheForestStaysClosedWhereItsTreesBecomeAColour` holds them together.

### Ground cover around the camera

`FoliageLayer::CoverRadius` (metres, 0 = off) turns a layer into ground cover: it grows only within
that distance of the camera, so tens of plants per square metre are affordable on a terrain of
kilometres. A plant stands where the whole layer would have put it, so walking back finds the same
grass. The layer's splatmap channel, slope, moisture and exclusion rules apply unchanged.

- Set `ViewDistance` to the same radius, and `FadeStartDistance` well inside it, or the edge shows.
- Mapped snow presses the plants down and buries those it covers by more than 60 %.
- A plant is lit mostly by the normal of the ground under it, so a meadow and its grass turn dark together. The
  layer's tree table holds that normal at the corners of each chunk
  ([foliage-tree-table-and-cull.md](foliage-tree-table-and-cull.md#ground-cover-has-a-table-of-its-own)).
- The plants are kept in squares of about 8 m, and a view draws only the squares inside it. Each draw starts at
  its first row through `firstInstance`. GL's `gl_InstanceIndex` does not include that, only its vertex streams do.
- Cover plants have no identity in the instance registry: nothing can select, hide or fell one.
