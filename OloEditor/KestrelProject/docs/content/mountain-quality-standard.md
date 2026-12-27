# Mountain quality standard: ridges, faces, gullies and the horizon

Status: **direction approved by the owner on 2026-12-22** (#2173), on previews drawn without the engine. After the first round he
asked for less haze at noon, for the shadows between mountains, and for bare ground that is less grainy and more real. The second
round he called an "overall good improvement", with the stones low on the slopes still "a bit flat". **He approved the look
in the game on 2026-12-25**, on bare ground, in rain and in winter. The page serves
[U-01](../experience/art-direction.md#u-01) (photoreal, romantic Alpine realism) and
[U-17](../experience/art-direction.md#u-17) (the expected preset looks amazing). It extends the environment quality standard for
trees, rock and ground (`environment-quality-standard.md`, #2166), which covers what stands on the mountain and the ground within
about 500 m. The snow on it is the winter look (`winter-look.md`, #2165). How it is drawn:
[terrain form](../../../../docs/guides/terrain-form.md).

## What was wrong

From the in-game pictures of 2026-12-22, the terrain files and the code:

| Seen | Cause | Kind |
|---|---|---|
| Smooth hills, soft lumps, no ribs or gullies | The ground comes from a satellite model with one height every 30 m that measures the **treetops**. On steep ground, which is mostly forest, it stands 6 to 10 m too high, and its slope is wrong by 7° in the median and by 24° or more on every twentieth spot | data |
| Grey "rock" patches on wooded slopes and none on the real headwalls | Rock follows the slope of that model. What it calls steep is mostly the edge of a forest | data, material |
| Rounded, facetted skyline | The mountains beyond the play area were drawn with one point every 156 m. That cut 16 to 30 m off a typical summit and 50 to 70 m off one in twenty | mesh |
| The highest peaks too low | The satellite model is typically 3 m too low on a summit, and 66 m or more on one in twenty | data |
| Every range equally far away | On a clear day the scene had **no haze at all**. In other weather it stopped at 35 to 58 %, reached within 2 to 5 km, so each ridge behind that got the same veil | haze |
| Shape vanishes in dull light | Nothing told a gully from a rib except direct sun | light |
| Mountains cast no shadow on each other | Sun shadows end 1.8 km from the camera | light |
| Far mountains grey instead of blue | The haze took every colour alike. Clean air scatters blue four times as much as red | haze |
| Bare slopes "grainy": soft blotches of light and dark, no grass, no paths, no stones | Past a hundred metres a ground layer averages out to one colour, and only the shading is left. Its contrast grew from 1.5 % at one metre to 15 % at 26 m; a photograph's falls from 16 to 35 % at the finest detail to 7 to 20 % at 13 to 16 m | material |

## The photographs

All show the Kitzbühel Alps and the Hohe Tauern around the slice's valley. Authors and licences:
[NOTICE](reference/mountain/NOTICE.md).

| Shows | Sets the bar for |
|---|---|
| [turf at the Resterhöhe](reference/mountain/resterhoehe-alpine-turf.jpg) | 500 m, bare: these mountains are green or brown to the top. Rock is the exception |
| [Gamshag](reference/mountain/gamshag-snow-in-gullies.jpg) | 2.5 km: ribs side by side, gullies running straight down between them, snow in the gullies and none on the ribs |
| [Geißstein](reference/mountain/geissstein-from-gampenkogel.jpg) | 10 km: one mountain with faces of its own, sharp against the sky, its detail still readable |
| [Rettenstein and Großvenediger](reference/mountain/grosser-rettenstein-and-grossvenediger.jpg) | depth: dark forest, then blue-grey rock, then white glaciers that are nearly sky |
| [south from the Kitzbüheler Horn](reference/mountain/kitzbueheler-horn-to-the-south.jpg) | depth in soft light: four ridges, each paler than the one before |
| [Hohe Tauern from the Schmittenhöhe](reference/mountain/schmittenhoehe-to-the-hohe-tauern.jpg) | horizon: a flat blue shape with a sharp edge, bright only where snow lies |
| [heath in sweeps, Schmittenhöhe](reference/mountain/schmittenhoehe-heath-in-sweeps.jpg) | bare ground at 200 to 700 m: brown-red mats that follow the slope, straw and green between them, hardly any broad light and dark |
| [tussocks and heath, Schmittenhöhe](reference/mountain/schmittenhoehe-tussocks-and-heath.jpg) | bare ground at 100 to 300 m: rough at half a metre everywhere, thin crooked tracks, bushes in the gullies |
| [clear day, near turf](reference/mountain/schmittenhoehe-clear-day-and-near-turf.jpg) | turf from 5 m on; and a clear day's air at 8 and at 19 km |

| [Königsleiten in February](reference/mountain/koenigsleiten-in-february.jpg) | winter: forest nearly black, open ground white, the high faces streaked with rock, their shade blue |
| [Kitzsteinhorn](reference/mountain/kitzsteinhorn-snow-on-ledges.jpg) | where snow ends on rock: hard-edged slivers along the ledges, never a fade |
| [Zauchensee](reference/mountain/zauchensee-forest-edges.jpg) | where a forest ends: jagged tongues along the gullies, then groups, then single trees |

Linked only, for its licence: [the Schmittenhöhe in winter](https://commons.wikimedia.org/wiki/File:Schmitten.jpg).

## What must be true at each distance

Each line is yes or no; one "no" sends the picture back. Morning, noon and evening; snow and bare ground.

**500 m**

1. A slope has ribs, hollows and terraces 10 to 50 m wide, and they run the way water would.
2. Rock is where a real face is, as a band or a headwall. It ends in streaks of debris, not in a soft edge. Debris has pale chutes
   of gravel, stones lying in them, the largest blocks at its foot, clumps of turf in its edge, and dark gaps in the shade too.
3. No lump or step is left where the satellite saw the edge of a forest.
4. Coming closer than about 300 m, the shading eases into the ground one stands on. Nothing jumps.
5. Bare ground has more contrast at one metre than at ten, as the photographs have, and no spot of light or dark that is not a shape.
6. Turf, heath, stones, debris and rock can be told apart, each with an edge of its own kind: ragged mats, whole stones, streaks.
7. Heath lies on the shaded and steep sides, straw on the sunny and high ones, green in the hollows.

**2.5 km**

8. Neighbouring gullies can be counted. Each has a lit and a shaded side.
9. A face, a wooded slope and an alp can be told apart without colour, by shape alone.
10. Snow thins on ribs and steep faces and stays in gullies. Where it ends it has an outline that follows the ground. No round
    patch, no half-transparent band.
11. In low sun a ridge throws its shade across the valley onto the slope opposite. The border is soft, and softer the farther the
    ridge.

**10 km**

12. A summit has its own outline. Somebody who knows the valley names it.
13. The border of the play area cannot be found: no line in light, colour, height or detail.
14. At noon on a clear day the near and middle mountains keep their colours; only the shaded sides turn blue.

**Horizon, 15 to 40 km**

15. The skyline is sharp and irregular. No straight piece is longer than a few pixels.
16. Each range is paler and bluer than the one in front, and the last one is close to the sky's own colour at its foot.
17. The lines above hold in dull weather too: ridges separate by haze alone.
18. Morning and evening have more haze than noon, and a valley more than a summit.

**Everywhere**

19. A building, a piste and a lift stand on the drawn ground exactly, because the drawn ground is the simulated one.
20. Map overlays stay readable.

## The haze in numbers

Measured on five clear-day photographs whose mountains and distances are known, and on the previews at noon. **Contrast**: how much
darker the darkest twelfth of the ground is than the sky above it. **Saturation**: how colourful the ground looks, 0 for grey.

| Distance | Photographs: contrast, saturation | Round one | Now |
|---|---|---|---|
| 2 to 3.5 km | 0.79 to 0.97, 0.05 to 0.32 | 0.88, 0.16 | 0.93, 0.24 |
| 8 to 11 km | 0.48 to 0.85, 0.08 to 0.48 | 0.72, 0.17 | 0.86, 0.43 |
| 16 to 19 km | 0.39 to 0.60, 0.18 to 0.48 | 0.48, 0.15 | 0.72, 0.41 |

Now has half the haze of round one, as the owner asked. That is the clear end of the photographs, and past 16 km clearer than the
clearest. The settings: 1.75 · 10⁻⁵ per metre at 1500 m, three times that on the valley floor, up to 2.2 times that with the sun
below 25°, and 55 % of it clean air (`KestrelStart.olo`; 35 % since 2026-12-26, see below).

**Changed since that table was measured**: the haze by distance alone is off. On 2026-12-24 the owner saw a haze by distance in the game and
allowed at most 8 % of it, because more hid the valley from high above. What is left lies in the valleys. Share of the ground it covers in green light on
a clear day (blue light: 1.4 times that):

| Sight line | Noon | Low sun |
|---|---:|---:|
| 5 km up, down to the valley floor, 8 km | 5 % | 10 % |
| first view of a new game, to a ridge 5 km / 10 km away | 4 % / 8 % | 8 % / 16 % |
| same, to a summit 20 km away | 9 % | 19 % |
| along the valley floor, 3 km | 14 % | 28 % |

The far ranges get less than the previews showed (30 % at 20 km). **Approved by the owner on 2026-12-25** from pictures of the game, with half the
haze under cloud (3.5 · 10⁻⁵ per metre at 1500 m), in rain (7.5 · 10⁻⁵) and in snowfall (1.1 · 10⁻⁴), green far slopes, and rock where the survey found it.

**Less blue since 2026-12-26** (owner: "halfway"): the sky computed from the air (#2190) lights the haze with its own blue, and with 55 % clean air the
shaded mountains behind the first view were much bluer than in the pictures he had approved. At 35 % they are halfway back, and trees up to 700 m stay green.

## Sun and sky

**This was the proposal; both steps are in the game now.** The settings came with #2166 and #2215, the sky computed from the air with #2190
([how it works](../../../../docs/guides/clear-air-sky.md), [design note](../../../../docs/design/clear-air-sky.md)). What follows is why.

What the start scene used on 2026-12-23, before #2215 gave it a stronger sun, another tone curve and an automatic exposure: the engine's day sky (Preetham's formulas of 1999) with its default
turbidity 2.5 and sky exposure 0.1, a sun of strength 2.1, and no tone curve or exposure of its own, so the engine's
defaults: the Reinhard curve at exposure 1. Worked out from those formulas for a sun 27° high:

| | On 2026-12-23 | A clear day | Proposal |
|---|---|---|---|
| Snow facing the sun: light from the sun over light from the sky | 0.9 | 7 to 10 | 9 |
| Sky 15° up, away from the sun, on screen | 139, 157, 175 | 68 to 98, 122 to 141, 163 to 226 in three photographs | 89, 134, 181 |
| Sky at the horizon | grey with a pink edge | bright, white to pale blue | bright, pale blue |

7 is the photographers' [rule](https://en.wikipedia.org/wiki/Sunny_16_rule) that open shade is three stops darker than sunlight. 10 follows from a
[measurement at the Jungfraujoch](https://link.springer.com/article/10.1007/BF00864899): 11 % of a clear day's radiation comes from the sky with the sun
at 50°.

So the snow looks flat because the sun is about eight times too weak against the sky, and the sky looks pale because the curve lifts it
and the formulas have no deep blue. Two steps, each useful alone:

1. **Settings.** Sun 6.5, turbidity 2, sky exposure 0.07, ACES curve, exposure 0.75. Light and shade come back at once. The sky stays pale
   and keeps its pink edge: no setting of this model removes it. Every material in the game gets more sun, so all of them need a look.
2. **A sky computed from the air**, as in `tools/kestrel-terrain/clear_air.py`: light scattered by air, haze and ozone along the line
   of sight. One formula gives the blue overhead, the bright horizon, the glow round the sun, the evening colours and the sun's own strength and colour.
   The engine paints its sky into a cube map of 6 × 128 × 128 pixels in every frame while
   the clock runs, so what it costs there has to be measured first.

With either, the haze must take the sky's colour in its own direction. One fixed `FogColor` leaves far mountains brighter than the sky behind
them opposite a low sun.

## Bare ground

What grows where follows rules measured on the real mountain: the survey office's orthophoto, sorted by colour and infrared into
turf, shrubs and bare stone, against the slopes of the laser survey (333,000 open cells above 1600 m). Shrubs hold 20 % of the
shaded slopes and 5 % of the sunny ones, 4 % of flat ground and 25 % at 40°. Turf is driest on high, flat, sunny ground. No path,
road or run of today's valley is taken over: the game's valley starts empty.

### Who draws which distance

| Distance | What the ground is | Drawn by |
|---|---|---|
| 0 to 40 m | ground layers with grass, heath plants and stones standing on them | #2166 |
| 40 to 120 m | the one fades into the other | both |
| 120 m to the horizon | open ground: turf, heath, stones, tracks, debris and rock by the maps | #2173 |

### Debris

Measured from above on a debris fan of the slice, against one on the orthophoto. Contrast at each size:

| Size | 0.5 m | 1 m | 2 m | 4 m | 8 m |
|---|---:|---:|---:|---:|---:|
| Orthophoto, 0.2 m a pixel (softens the finest) | 7 % | 10 % | 10 % | 11 % | 13 % |
| Now | 14 % | 13 % | 11 % | 9 % | 7 % |

Four metres and less is close to the photograph. At eight metres the fan is still too even: the real one has broader streaks of old
and fresh gravel.

### What #2166 must deliver near the camera

The change at 40 to 120 m cannot be seen only if both sides agree. So, up close:

Built since. Points 2 and 7 did not come out as asked: the meadow of `KestrelStart.olo` has a mean of 0.070, 0.094, 0.021, half as bright
and greener. Open ground now takes its turf's mean from that layer, so there is no edge, and the far slopes are greener than in the
previews. Rock and scree have 0.104, 0.097, 0.076 and 0.122, 0.119, 0.090, a fifth darker than open ground's.

1. **A terrain layer named `Meadow`.** Open ground is drawn only for a terrain that has it; until then the log has a warning and the
   layers stay at every distance. Rock and scree layers keep the names in the recipe (`RockLayer`, `ScreeLayer`).
2. **The same mean colours**, linear: meadow 0.138, 0.122, 0.055 (as built today: 0.135, 0.118, 0.055). The shader already tints the layers by the
   place, from straw to green, so the maps themselves stay neutral.
3. **Grass that stands**, 5 to 25 cm in tussocks half a metre wide, dense to 40 m and gone by 120 m. Without it the first forty metres
   are the flattest part of the picture.
4. **Heath plants**: bilberry and heather in mats, alpenrose and juniper as cushions of 0.5 to 1.5 m, where the cover map has them. Brown-red from
   September on.
5. **Stones** of 0.2 to 2 m, sunk into the turf by a third, and blocks at the foot of a face.
6. **One source for all of it**: `TerrainForm::CoverAt(x, z)` gives dry turf, heath, stones and tracks, `SharesAt(x, z)` rock and scree, both
   with graded ground already cleared. A plant placed by another rule stands in the wrong patch.
7. **Scree and rock layers of the same mean**, linear: scree 0.161, 0.153, 0.131, rock 0.095, 0.087, 0.073. As built today they
   are 0.175, 0.170, 0.155, which fits, and 0.138, 0.131, 0.116, which is 1.4 times too light.

## Snow

How much lies is the simulation's, how it looks is the winter look's (#2165). This page adds **where on a slope it stays**: the
[drift](../../../../docs/guides/terrain-form.md#snow-drift) in the alpha of the shares, from the same survey. In the previews a full gully
holds five times what fell and a scoured rib a fifth. Snow slides off what is steeper than 49 to 60° at the finest slope there is,
and needs more depth to bury a block than to bury turf.

The game does the same (`OloSnowPlace` in `include/SnowSurface.glsl`), with one exception: on a groomed run lies what the simulation says, because
a machine spreads what the wind piled up. No picture of it from the game exists yet.

## The choice: how to add shape

Measured on the play area against the 1 m laser survey of the Austrian survey office (BEV, CC BY 4.0), which became
available for this work. "Error" is the angle between the lit slope and the true one, median and 95th percentile.

| Way | Error | Cost per frame | Rule "the simulated ground does not move" |
|---|---:|---|---|
| Today: slope of the 30 m model | 6.6° / 23.9° | — | kept |
| Erosion computed on the 30 m model | 10.4° / 32.8°: it digs channels into treetops | one texture read | kept |
| **Slope, rock and open sky from the survey** | 0° by construction, at 4.9 m | one or two texture reads | kept |
| Drawing the survey's heights | 0° | four times the terrain triangles | **broken**: up to 31 m between the drawn and the simulated ground |
| Drawing only its detail finer than 30 m, on ground over 45° | — | the same | kept if nothing is ever built there; that ground is 0.6 % of the map and the detail 1.7 m, one pixel at 2.5 km |

Chosen: **the light and the material follow the survey, the ground stays.** Beyond the play area nobody builds or skis, so there
the survey's heights are drawn themselves, with triangles spent on crests instead of evenly.

### Shade between mountains

The height of every ridge's shade over every place is worked out on the processor from the drawn ground, for the sun as it stands, and read by
everything that is lit: ground, trees, buildings, people. So it holds at any hour of any day of the year. How, and what it costs:
[terrain form](../../../../docs/guides/terrain-form.md#shade-between-mountains). The cheaper level has half the resolution (20 m instead of 10 m) and a quarter
of the memory. It is presentation only. Its interface, `TerrainSunVisibility`, is one a snow simulation could ask for shade with its own
heights and hours; nothing simulated does so today.

### Limits

Rock and scree limits were set by eye against the official orthophoto of the play area (basemap.at). Since #2166 a hard layer of the
mountain shows rock on ground 7° less steep than that and a soft one 1.5° later, so steps lie at one height, one above the other.
That holds above the forest only, from 1650 to 1900 m on. The survey
still decides: a slope it has smooth gets no rock. Where the layers lie is computed, not surveyed. Not covered: flat pale slabs
just below the crests, which shape alone does not give away.

## Still open

- **Broad light and dark on a near slope.** At 26 m across its contrast is 16 %; the one photograph that could be measured at that
  size has 7 %.
- **The forest in the previews is a stand-in**: cones placed by a rule of their own. The real one belongs to #2092 and #2093.
- **Snow edges in the game**: written, [not seen yet](#snow).
- **The forest still follows the old slope.** Trees are planted by the slope of the satellite model, so false steep edges leave
  bald spots in a wood. Planting by the surveyed slope is a change to the forest and belongs to #2166.
- **Far mountains** are surveyed every 39 m. Their ledges and snow edges below that size are a pattern, not the place.
- **Rock objects** (#2166) stand where the `Cliff` layer has weight and the ground of the simulation is steeper than 34°. That layer now has the
  form's rock, so false rock on wooded slopes loses its blocks, and a real face on ground the satellite model has too flat gets none.
- **Dry meadow and heath** are ground layers of their own up close (#2166); from 120 m on, open ground draws both from the cover map. Whether
  the change between 40 and 120 m can be seen is judged in the game.
