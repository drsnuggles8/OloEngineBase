# Snow surface map

Draws the snow a game simulates: how deep, how powdery, how skied, per patch of ground, on terrain
and in the trees (issue #2165). A game that has no simulation keeps using the procedural cover
(`SnowSettings.Enabled`, by height and slope). The two are independent.

## Use it

1. Fill a `SnowSurfaceMap` (`OloEngine/src/OloEngine/Snow/SnowSurfaceMap.h`): `Configure` its grid and
   its place, `SetTarget` one encoded `State` per cell, `SetRuns` for groomed runs, `SetOutside` for
   terrain beyond the grid. A side has at most 8192 cells.
2. Publish it with `Scene::SetSnowSurface`. It is runtime state: never saved, copied or digested.
3. Set `SnowSettings.Surface.Enabled` in the scene. The six looks and the shape settings are beside it.
4. Each frame call `Advance(seconds)` so a new target eases in, or `Settle()` to show it at once. After a
   floating-origin rebase call `Configure` again, and `SetOutside` too: its heights are the scene's own.
   Loading a save drops the published map, so the game publishes one for the world it loaded.

5. While a machine combs a run, call `SetCombFront` each frame with the place of its comb and its heading, and
   `ClearCombFront` after it. Ahead of that line this run is drawn without comb lines, though its cells say groomed.

A cell can be far larger than what is drawn: KESTREL's are 62.5 m. The shader adds everything finer.

## What each part does

| Part | File | Job |
|---|---|---|
| State map | `include/SnowSurfaceMap.glsl` | Two RGBA8 images side by side, read with a cubic spline. The plain interpolation bounds the depth, so a bare cell stays bare |
| Run map | same C++ class | RGBA16F, 2048 across: signed distance from the centre line, half width, distance inside the edge, a seed. A negative seed means no machine works the run |
| Relief | `Snow/SnowRelief.h` | Four tileable half-float textures baked once: soft, wind, tracks, pits. Alpha holds the squared slope, so detail a mip loses comes back as roughness |
| Terrain | `include/SnowSurface.glsl` | One evaluation for Terrain_PBR and Terrain_GBuffer, after the virtual texture resolves |
| Trees | `include/FoliageSnow.glsl` | One rule for mesh, card and impostor: the visible side's normal and the place's canopy load. No extra draw and nothing extra baked |
| Glints | `include/SnowLayer.glsl` | Single crystals per directional light, on every path |

## Rules

- **Terrain layers describe ground without snow.** A white layer shows through where snow should end.
- **Deferred knows a snow pixel's weight, roughness and lost gloss, nothing else.** Glints therefore follow the
  roughness on every path. A look that needs another number needs another G-Buffer lane.
- **Snow has glints, not a highlight.** `oloTerrainMatte` takes nearly all of the lights' smooth highlight away, on a
  crust and wet snow too: against a low sun it is one plastic sheet, and its burnt-out middle darkens the whole picture
  through the exposure. The light comes back as `oloSnowGlints`: cells on the ground plane, not cubes, and a lobe of several
  degrees. A narrower one flashes while the camera moves.
- **The map is exact up to its edge.** Beyond it the edge cells fade into `SetOutside`'s depth over three cells.
  A blend inside the map would lay the horizon's snow on a cell the game calls bare. On the CPU read
  `SampleDepth`, which makes the same blend.
- **A cell's grooming is not the run's.** A cell is wider than a run and the spline mixes in its neighbours, so
  a freshly groomed run reads as a half. The run map says where, the cell only whether the combed snow lies open.
- **Steep rock gets an outline.** Between `SlopeFull` and `SlopeStart` snow holds in places and has slid off in
  others. A share of snow over the whole face is a grey smear.
- **Compare revisions, not maps.** No two maps share a revision, so a cache that remembers one also
  notices that the map was replaced.
- **Read the run map's lateral distance with `oloSnowRunLateral`.** Hardware filtering places a sample
  to 1/256 of a texel, two centimetres here, and tears comb lines of 4.5 cm.
- **Read the way people ski with `oloSnowRunTravel`.** The gradient of the lateral distance is constant between four
  texels, so a direction taken straight from it jumps every 4.9 m where a run bends, and is meaningless between two runs.
  Each jump cut the ski tracks along a straight line.
- **The line half way between two runs is no run's edge.** There the lateral distance jumps from one run to the other and
  filtering invents a place in between. The length of its gradient tells: 1 on a run, far from 1 on that line.
  `oloSnowRunTrust` and `SnowSurfaceMap::SampleRun` fade the bank and the bend by it.
- **A lift's track is a run with 2 added to its seed** (`Run::Trodden`). It looks firm whatever its cells say, since a
  cell is thirty times as wide as the track.
- **Never turn a relief by a direction that changes across the ground.** It smears far from the origin.
  Cross-fade two fixed directions, as the tracks do, and let each direction read the tile from its own
  place: a place that belongs to the first or second of the pair jumps where the pair moves on.
- **Never lay a relief tile of a few metres side by side.** Smooth snow shows the repeat as a grid of
  squares. Read it with `oloSnowReliefScattered`, and fade a tile out before it is a few pixels wide.
- **A far crown needs its own snow pattern.** Boughs smaller than a pixel average to one grey, so the distance
  impostor puts more snow on the open top, less low down, in lumps, and varies it by tree (`oloImpostorCrownSnow`).
- **Count a far crown's shade from the tree's foot.** `v_PivotWorld` is the middle of the impostor. Counted from there,
  `oloImpostorCrownShade` gave nearly the whole crown its darkest, bluest value and sunlit trees turned grey (#2345). The
  snow share does count from the middle: from the foot up, far trees were whiter than the near ones.
- **Check the trees from the side as well as from above.** A far texel holds many boughs and one level normal,
  which holds no snow, so a forest across the valley turned green. Where a pixel holds many boughs the impostor
  shows at least `oloSnowMeanTreeCover`, in patches. The load also cuts the light that shines through a crown from behind.
- **Keep the relief in half floats.** Eight bits step the slope, and a low sun draws the steps as facets.
- **A leaf thickness map also carries snow catch in green** ([foliage-leaf-material.md](foliage-leaf-material.md)).
- The far forest is a colour on the terrain. `oloSnowMeanTreeCover` keeps it as white as the trees in
  front of it: change it together with `oloFoliageSnowCoverFromUp`.
- The maps sit on `TEX_HEIGHT`, `TEX_AMBIENT` and `TEX_EMISSIVE`, which no material uses under terrain or foliage.

## Cost and presets

`SnowDetail` in the quality tier: 0 (Low) draws colour and cover, 1 (Medium) adds relief without melt pits
and glints at one scale, 2 (High, Ultra) draws everything.

## Tests

`SnowSurfaceMap.*`, `SnowRelief.*`, `SnowSurfaceShader.*` and `SnowSurfaceSettings.*` run without a GPU.
`AllPaths/SnowSurfaceEvidence.*` renders on every path and both backends: bare ground equals the frame
without snow, Forward+ and Deferred match Forward, and a stand of trees gains the same brightness as meshes
and as impostors.
