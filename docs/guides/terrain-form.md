# Terrain form: what a mountain looks like beyond the ground it is played on

A game can stand on one elevation model and look like a better one (issue #2173). A `.terrain.json` recipe names the maps in
`Terrain.Form`. They change light and material only: no height, so collision, picking, placement, digests and saves never see
them, and a server never loads them.

## Use it

```json
"Terrain": { "Form": { "Relief": "X_Relief.png", "Shares": "X_Form.png", "NearMetres": 60, "FarMetres": 320,
                       "RockLayer": "Rock", "ScreeLayer": "Scree" } },
"Crops": { "Horizon": { "Form": true } }
```

| File | Holds | Read by |
|---|---|---|
| `Relief`, 16-bit grey + alpha | the slope along x and z that the finer survey has and the height map has not, in [-4, 4] | the light, and the slope the layer rules see |
| `Shares`, 8-bit RGB | rock, scree, open sky | rock and scree: the layer weights. Open sky: the ambient light |
| `Horizon/form_X_Z.png` | the same three for each mountain tile. A tile needs no relief: its own heights have the slope | same |

`RockLayer` and `ScreeLayer` are names from the terrain's own layer list. A name it does not have is an error in the log, and that
share is not drawn. Leave one out and the height and slope rules keep deciding it. KESTREL's files come from
[build_form.py](../../tools/kestrel-terrain/README.md#what-is-only-drawn).

## How it is drawn

| Part | File | Job |
|---|---|---|
| Relief and open sky | `include/TerrainRelief.glsl` | One evaluation for Terrain_PBR and Terrain_GBuffer. Height-map slope and relief are both averaged over the pixel, so their sum is the surveyed slope at every distance |
| Loading, grading | `Terrain/TerrainForm.h` | `Follow` clears relief, rock and scree where the heights differ from the recipe's own by 2 to 30 cm, and restores them when they agree again. Undo needs nothing more |
| Weights | `TerrainGenerator::GenerateSplatmap` | Rules see the surveyed slope, then the named layers take exactly their share |
| Mountain tiles | `Terrain/TerrainHorizonMesh.h` | Splits right triangles only where the ground leaves them by more than its distance hides |

## Rules

- **Near the eye the relief is off.** Within `NearMetres` the lit slope would visibly part from the ground one stands on.
- **The layers are projected by the height map's normal, not by the relief's.** The virtual texture bakes its tiles that way, and a
  pixel that falls back to the layers must match them. The bake knows nothing of the form.
- **Snow sees the relief's normal and the open sky.** It leaves steep ribs and stays in gullies without a rule of its own. Open sky
  is applied once more after the snow, which fills crevices but not a gully.
- **Build the play area and the tiles around it with one rule at one resolution, then average.** Slope depends on the scale it is
  measured at: rules evaluated at 10 m inside and 39 m outside draw a line at the border.
- **The relief fades to nothing over the last 120 m before the border**, because the ground beyond is lit by its own heights.
- **Two mountain tiles share an edge without knowing each other.** Each places the same 64 steps on it, and a finer vertex lies on
  the straight line between them. The edge to the play area carries every post of its rim.
- The maps sit on `TEX_SPECULAR` and `TEX_NORMAL`, which no material uses under terrain. Bind them tracked, like the macro map.

- **Foliage does not read the form.** Trees are placed by the height map's slope.

## Cost

Two texture reads more per terrain pixel in the play area, one on the mountains. GPU memory: 22 MiB for a 2048 relief (two half
floats, with mips) and 1.3 MiB for open sky at 1024. The mountain tiles stay within the 393,216 triangles of the even grid they replace
(`TerrainHorizonMesh.EveryTileIsOneClosedSheetWithinTodaysTriangles`).

## Tests

`TerrainForm.*` and `TerrainHorizonMesh.*` run without a GPU, on KESTREL's own files.
`KestrelMountainInGame.*` with `OLO_KESTREL_MOUNTAIN=gl` or `vulkan` captures four distances at three hours, with and without
the form, into `OloEditor/assets/tests/visual/mountain/`.
