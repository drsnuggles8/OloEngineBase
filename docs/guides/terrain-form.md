# Terrain form: what a mountain looks like beyond the ground it is played on

A game can stand on one elevation model and look like a better one (issue #2173). A `.terrain.json` recipe names the maps in
`Terrain.Form`. They change light and material only: no height, so collision, picking, placement, digests and saves never see
them, and a server never loads them.

## Use it

```json
"Terrain": { "Form": { "Relief": "X_Relief.png", "Shares": "X_Form.png", "NearMetres": 60, "FarMetres": 320,
                       "RockLayer": "Rock", "ScreeLayer": "Scree",
                       "Ground": { "Cover": "X_Cover.png", "Fields": "Ground_Fields.png", "Slopes": "Ground_Slopes.png",
                                   "NearMetres": 40, "FarMetres": 120, "TurfLayer": "Meadow" } } },
"Crops": { "Horizon": { "Form": true } }
```

| File | Holds | Read by |
|---|---|---|
| `Relief`, 16-bit grey + alpha | the slope along x and z that the finer survey has and the height map has not, in [-4, 4] | the light, and the slope the layer rules see |
| `Shares`, 8-bit RGBA | rock, scree, open sky, snow drift | rock and scree: the layer weights. Open sky: the ambient light. Snow drift: [below](#snow-drift) |
| `Horizon/form_X_Z.png` | the same four for each mountain tile. A tile needs no relief: its own heights have the slope | same |
| `Cover`, `Horizon/cover_X_Z.png`, 8-bit RGBA | dry turf, heath, loose stones, cattle tracks. On rock and debris the last holds the streaks down the fall line, 0.5 for neither light nor dark | open ground |
| `Fields`, `Slopes`, 8-bit RGBA | one repeating tile: turf tone, shrubs, stones, patches; and the slopes of shrubs and stones | open ground |

`RockLayer` and `ScreeLayer` are names from the terrain's own layer list. A name it does not have is an error in the log, and that
share is not drawn. Leave one out and the height and slope rules keep deciding it. A terrain without the `TurfLayer` keeps its
layers at every distance, with a warning: open ground continues that layer and must match it. The names are looked up again
whenever the terrain's list of layers changes (`TerrainData::ResolveFormLayers`), not when the weights are generated: a loaded game can keep its weights. KESTREL's files come from
[build_form.py](../../tools/kestrel-terrain/README.md#what-is-only-drawn).

## How it is drawn

| Part | File | Job |
|---|---|---|
| Relief and open sky | `include/TerrainRelief.glsl` | One evaluation for Terrain_PBR and Terrain_GBuffer. Height-map slope and relief are both averaged over the same run, so their sum is the surveyed slope at every distance |
| Open ground | `include/TerrainOpenGround.glsl`, `Terrain/TerrainOpenGround.h` | Takes the layers' place from 40 to 120 m on, whether they came from the blend or the virtual texture. Forest and snow lie on top |
| Shade between mountains | `Terrain/TerrainSunVisibility.h`, `Renderer/MountainShadeMap.h`, `include/AtmosphereShading.glsl` | [Below](#shade-between-mountains) |
| Loading, grading | `Terrain/TerrainForm.h` | `Follow` clears relief, rock and scree where the heights differ from the recipe's own by 2 to 30 cm, and restores them when they agree again. Undo needs nothing more |
| Weights | `TerrainGenerator::GenerateSplatmap` | Rules see the surveyed slope, then the named layers take exactly their share |
| Mountain tiles | `Terrain/TerrainHorizonMesh.h` | Splits right triangles only where the ground leaves them by more than its distance hides |

## Rules

- **Near the eye the relief is off.** Within `NearMetres` the lit slope would visibly part from the ground one stands on.
- **Up to 300 m only the broad shape of a slope is lit**, averaged over 90 m, and the finer shape comes in towards 2.5 km. A bump ten
  metres wide that the drawn ground has not looks like a stain on it.
- **Cut a share out of a field, never fade by it.** A field holds its own rank, so a share of 0.1 takes the tenth of it that stands
  highest: whole stones with an edge. Where a pixel covers many of them the share itself is the answer, and the colour stays the same.
- **The mean of two fields is no rank any more.** Spread it evenly with `Even` before cutting, or small shares vanish.
- **The turf takes its mean from the `TurfLayer`**, whatever colour a scene gives that. Rock, debris and heath have colours of their own.
- **A stone needs its gap.** Stones, blocks and ledges take sky from each other (`ao`) and darken what they lie in. Without that,
  debris in the shade is flat paint.
- **Where the survey is coarse, one more reading of the tile stands in for it.** On tiles with cells over 12 m, faces break up into
  ledges of 5 to 60 m once a pixel is wider than 2 m.
- **Give the ground contrast at every size.** Real turf has about 5 % in each octave from half a metre to 16 m. Contrast only at ten
  metres and more reads as stains, however right the slope is.
- **The layers are projected by the height map's normal, not by the relief's.** The virtual texture bakes its tiles that way, and a
  pixel that falls back to the layers must match them. The bake knows nothing of the form. Every layer read in both programs takes `layerN`.
- **Snow sees the relief's normal and the open sky.** It leaves steep ribs and stays in gullies without a rule of its own. Open sky
  is applied once more after the snow, which fills crevices but not a gully.
- **Build the play area and the tiles around it with one rule at one resolution, then average.** Slope depends on the scale it is
  measured at: rules evaluated at 10 m inside and 39 m outside draw a line at the border.
- **The relief fades to nothing over the last 120 m before the border**, because the ground beyond is lit by its own heights.
- **Two mountain tiles share an edge without knowing each other.** Each places the same 64 steps on it, and a finer vertex lies on
  the straight line between them. The edge to the play area carries every post of its rim.
- The maps sit on material slots, which no material uses under terrain: `TEX_SPECULAR`, `TEX_NORMAL`, `TEX_ROUGHNESS` and
  `TEX_METALLIC`. Bind them tracked, like the macro map. `TEX_HEIGHT` to `TEX_EMISSIVE` are the snow surface's.

- **Foliage does not read the form.** Trees are placed by the height map's slope.
- OpenGL gives a fragment stage 32 textures, and `Terrain_PBR.glsl` uses all of them. It would read 34, so on that route it compares
  shadows from the raw depth arrays and leaves the two comparison samplers out (`OLO_SHADOW_COMPARE_FROM_RAW` in `include/PBRCommon.glsl`;
  `ShadowCompareTest.FromTheRawArrayIsWhatTheHardwareAnswers`). One more texture in that shader fails
  `ShaderReflectionBinding.AllProductionShaderBindingsMatchCppLayout`: take another out on that route.

## Snow drift

The alpha of the shares: where wind and gravity leave snow. 0 is blown bare, 0.5 holds as much as fell, 1 is filled. Ribs and
crests lose snow, gullies and the lee of a ridge keep it, all combed down the fall line. Levelled ground has 0.5.
`TerrainForm::DriftAt` reads it on the processor. It says how snow is spread, never how much there is: that is the simulation's.

The snow surface reads it as `OloSnowPlace` (`include/SnowSurface.glsl`), in both terrain programs:

- The depth is multiplied by `exp2(4.6 * (drift - 0.5))`: a full gully holds five times what fell, a scoured rib a fifth. A bare
  cell stays bare, and a groomed run keeps the simulated depth.
- Snow slides off by the height map's own normal (`layerN`), not by the view-distance-dependent relief or open-ground normals, and
  open ground does not raise `Stand`: otherwise rocks and dirt punch out of snow past 40–120 m and disappear when zooming in.
  The snow's lighting still takes the surveyed normal (`geometricN`) so far slopes stay readable.

Its twin is `snow_cover` in `tools/kestrel-terrain/preview_form.py`. The procedural snow layer without a published map ignores all three.

## Shade between mountains

Shadow maps end a kilometre or two from the eye. In low sun a whole valley side lies in the shade of a ridge ten kilometres away.

1. `TerrainStreamer::GetMountainGround` gives the terrain's heights and the mountains' as two square fields.
2. On a worker, `TerrainSunVisibility` walks both along the light, away from the sun, and carries the height of the shade from post to
   post: one subtraction and one maximum each, however long the shadow. It does so for the upper and the lower edge of the sun; between the
   two heights part of the disc shows. That is the soft border.
3. `MountainShadeMap` copies the result into a texture, an eighth a frame, and fades from the state before. A new state starts when the sun
   has moved 0.34°. A jump of more than 3° shows without a fade. The first picture, and the first after a menu or a load, waits for its own shade.
4. `atmosphereSunVisibility` compares it with a place's own height and multiplies the directional light, on every render path. A tree top
   leaves the shade before the ground under it.

- **A terrain that is turned, mirrored or not square casts none**, with an error in the log. Neither do terrains without a recipe.
- **Fur and the bounce light of realtime GI ignore it**, as they ignore the clouds' shadow.
- **For a simulation**: `TerrainSunVisibility::Compute` and `ShareAt` need no renderer and give the same answer everywhere. Pass the
  simulated heights and hours of your own choosing, never what the picture shows: that lags by a fade.
- The slot number is also the fluid composite's. A pass that lights surfaces calls `MountainShadeMap::BindForShading` itself.

## Rain on the ground

Rain darkens every surface, turf and plants a little less, and glosses only what does not soak it up (issue #2266). `atmosphereApplyWetness` takes that as a
shine from 0 to 1, and `include/WetShine.glsl` holds the values:

| Surface | Shine |
|---|---|
| meshes: roads, roofs, machines | 1 |
| meshes of gravel: a material the model's `.oloimport` lists under `StonyMaterials` | 0.45 |
| meshes of snow: one listed under `SoakingMaterials` | 0.07 |
| rock: the shares' rock and half of their scree, voxel terrain, foliage layers that do not follow the forest | 0.45, falling to a third of that where a pixel is wider than some decimetres and holds many slopes |
| turf, forest floor, plants, snow on anything | 0.07 |

- **A terrain without a form has its rock where it is steep**, as its fallback material does. Its layers' names are not read: a layer of
  asphalt soaks like turf. Lay a road as a mesh.
- On the deferred path the shine travels in the G-Buffer's flags lane, so the lighting pass, SSGI and the ray tiers see the same one.
- Tests: `WetSurfaceTest.*` on the function, `AllPaths/WetGroundEvidence.*` on turf, asphalt and snow. KESTREL's rain:
  `KestrelMountainInGame.*` with `OLO_KESTREL_MOUNTAIN_SHOTS=5_FirstView_Noon_Rain,12_Road_Noon_Rain,13_Roof_Noon_Rain`.

## Haze over kilometres

`FogSettings` in the scene, on top of each weather's density:

| Setting | What it does |
|---|---|
| `AirShare` | the share of the haze that is clean air, which takes blue four times faster than red. A mountain ten kilometres away turns blue, one at one kilometre keeps its colour. It is a clear day's share: what a `WeatherStateComponent` adds in rain or snowfall is grey (`WeatherSystem::CleanAirLeft`). No effect with volumetric fog |
| `LowSunDensity` | times the density with the sun below 25°, whole at 4° and through the night. Needs a `TimeOfDayComponent` |
| `Mode: 0` with a `Start` past every sight line | no haze by distance alone. The thicker of the two is drawn, and the one by distance turns a valley seen from high above white |
| `HeightOffset`, a weather's `FogHeightFalloff` | below that height the haze thickens. Falloffs made for a scene of a few hundred metres fill a valley solid |

## Cost

Measured in the game: nothing yet. By construction: two texture reads more per terrain pixel in the play area, one on the mountains;
past 40 m five more for open ground, two more on rock and debris, and two more on the mountains' rock. Where open ground stands alone, from 120 m on, the layers, their far detail and their ledges are not read; the virtual
texture still is, so that its pages are ready when the eye comes closer. The shade is one or two reads for every lit pixel.

| GPU memory | MiB |
|---|---:|
| relief, 2048, two half floats with mips | 22 |
| shares, 1024 | 5 |
| cover, 2048 | 22 |
| the tile of open ground, 2 × 1024 | 11 |
| shares and cover of 48 mountain tiles | 32 |
| shade, High (10 m) / Low (20 m) | 24 / 6 |

A state of the shade takes a worker about 0.2 s (1025² and 1793² posts). The Low and Medium quality tiers use the Low level. The mountain tiles stay within the 393,216 triangles of the even grid they replace
(`TerrainHorizonMesh.EveryTileIsOneClosedSheetWithinTodaysTriangles`).

## Tests

`TerrainForm.*`, `TerrainOpenGround.*`, `TerrainHorizonMesh.*` and `TerrainSunVisibility.*` run without a GPU, on KESTREL's own files.
`KestrelMountainInGame.*` with `OLO_KESTREL_MOUNTAIN=gl` or `vulkan` captures four distances at three hours: with the
form, without its shade, with the snow layer off, and without the form, into `OloEditor/assets/tests/visual/mountain/`.
