# Winter look

How the mountain's snow must look at each distance, and how the simulation's snow becomes the
picture (#2165). Presentation only ([G-17](../gameplay/guests-and-networks.md#g-17)): it reads the
[snowpack](../gameplay/snowpack.md) and never changes it, the digest or a save. The thresholds are
[EXP-06](../OPEN_QUESTIONS.md) presentation bands. The look itself is the owner's to judge.

## What real snow does

Photographs looked at, linked and not stored here:

| Snow | Photograph | What it shows |
|---|---|---|
| Untouched powder | [Rainier back country](https://commons.wikimedia.org/wiki/File:05_MORA_BackcountrySkiing_-_30270774897.jpg) (CC BY 2.0), [Wildhaus](https://commons.wikimedia.org/wiki/File:2015-01-01_11-41-49_1026.0_Switzerland_Kanton_St._Gallen_Wildhaus_Wildhaus_SG.jpg) (CC BY-SA 3.0) | Almost no texture. Swells several metres wide, buried stones as smooth domes, deep blue shade |
| New snow close up | [on a roof](https://commons.wikimedia.org/wiki/File:Newly_fallen_snow_on_a_roof.jpg) (public domain) | Single bright glints, far apart, on a matte surface |
| Wind-packed | [sastrugi 1](https://commons.wikimedia.org/wiki/File:Arct0017_-_Flickr_-_NOAA_Photo_Library.jpg), [2](https://commons.wikimedia.org/wiki/File:Arct0057_-_Flickr_-_NOAA_Photo_Library.jpg) (public domain) | Sharp crests, long in the wind's direction, lit on one side and blue on the other |
| A few tracks | [Wildhaus slope](https://commons.wikimedia.org/wiki/File:2015-01-01_11-28-58_1029.4_Switzerland_Kanton_St._Gallen_Wildhaus_Wildhaus_SG.JPG) (CC BY-SA 3.0) | Separate swinging lines on smooth ground, readable from 50 m |
| Skied out | [mogul run](https://commons.wikimedia.org/wiki/File:Ben_Cavet_(FRA)_2010.jpg) (CC BY 2.0) | Crescent cuts one to three metres long, crossing each other, each with a blue shadow |
| Groomed, from afar | [Zauchensee](https://commons.wikimedia.org/wiki/File:2017-18_Skigebiet_Zauchensee_(41).jpg) (CC BY-SA 4.0) | A smooth ribbon beside rougher ground |
| Forest after a snowfall | [Alpendorf](https://commons.wikimedia.org/wiki/File:Alpendorf_Gernkogel_Winter_hoch.jpg) (CC BY-SA 3.0) | Trees white on top with dark undersides, runs the brightest shapes |
| Wet and old | [Schladming glacier](https://commons.wikimedia.org/wiki/File:2022-08-14_Obertraun_SchladmingerGletscher1.jpg) (CC BY-SA 4.0) | Grey, pitted, no sparkle |
| Where snow ends | [Speer in May](https://commons.wikimedia.org/wiki/File:Alp_Oberk%C3%A4seren_on_Speer_mountain_in_May_2026.jpg), [Wetterstein](https://commons.wikimedia.org/wiki/File:2019-07-02_Wettersteingebirge_12.jpg) (CC BY-SA 4.0) | A hard outline round patches that lie in hollows. Never a half-transparent band |

No free photograph of fresh corduroy at close range was found. Its line spacing (4.5 cm) and pass
width (5.5 m) are the usual dimensions of a machine's comb and blade, and are settings.

## What must be true

| Distance | True |
|---|---|
| Eye height | Comb lines on a groomed run and none beside it. Powder smooth with single glints. Cuts and banks where people skied. Shade blue from the sky, not from a painted colour |
| 25 m | Lanes and seams of the groomer. Separate tracks. Snow on boughs, their undersides dark |
| 100 m | A groomed run, a skied-out run and untouched powder told apart without a map overlay |
| 500 m | Runs as clean ribbons. A snow edge with an outline, following height and hollows. Rock faces bare |
| 2.5 km | The mountain keeps its relief: snow never flattens a slope. The forest as white as its trees are. The horizon wears the snow of its height |

Snow ends along the mountain, never in a straight line. Bare ground shows no snow, except near a tile
that has some: there [the snow passes over](#between-the-tiles).

## From the snowpack to the picture

`Source/Kestrel/Presentation/WinterLook.cpp` turns each column into shares and fills the engine's
[snow surface map](../../../../docs/guides/snow-surface-map.md). The palette and the shape settings are
`SnowSettings.Surface` in `KestrelStart.olo`.

| The picture shows | From |
|---|---|
| Depth, and so where snow ends | The column's depth |
| Powder | Fresh mass while it is still light |
| Wet | Liquid share of the column |
| Ice | Refrozen crust with little new snow on it, or a lane worn to its bed |
| Tracks | Wear, strongest inside runs |
| Lift tracks | The track of a running surface lift, two ski grooves for each rider |
| Comb lines | Old snow packed past 295 to 318 kg/m³ with little wear, only in a run whose last shift worked cells. While a crew works there, only behind it |
| Wind crests | Snow carried out of the sector in the last 72 hours |
| Snow in the trees | Fresh mass, so it settles, blows out and melts with the column. A thaw drops it sooner. In lasting cold a trace stays |

In the hour before the lifts open the crews are on the pistes: the groomer with its drag, or the snow roller with two men
in boots at its crossbar, one for each crew and at most four. They are drawn where the simulation has them
([how the shift works](../gameplay/snowpack.md#night-shifts-and-snow-guns)), and the comb lines begin behind the first
one. One pass combs the whole width. Where the piste ends at a lift they keep 12 m away from its station. Crews on foot are not drawn. At a high clock speed they are as fast as the clock, and
when the hour is skipped only the finished piste is seen: nothing is played afterwards.

The simulation steps once an hour, and every minute while the crews work. The picture moves to each new state over a second or two, and jumps
only when more than twelve hours pass at once, or a save loads. Mountains outside the parcel take the average
depth of ground at their height. Ground materials carry no snow colour of their own.

### Between the tiles

The snowpack is one column for each 250 m tile until people ski, groom or make snow there. Then the tile splits into
16 cells of 62.5 m. Painted as they are, two tiles meet in a straight line
([#2240](https://github.com/drsnuggles8/OloEngineBase/issues/2240)). `SpreadTiles` therefore gives each cell of the picture:

- the snow of the nine tiles around it, weighted smoothly by distance;
- more or less of it by its own height and slope, as far as those explain the difference between the nine tiles, and
  never by more than the nine differ;
- half of what its tile lost to the tiles around, so that a lone patch of snow does not fade out;
- in a split tile, its own difference from that tile on top. What its cells have grown by height and slope themselves is
  not added twice.

Grooming and tracks are not spread: they belong to single cells, so a run keeps its edge. A run that people have skied or
groomed shows no grass that the simulation does not have: up to 15 cm, its own depth is the least it shows.

**A new game in January starts on bare ground**, because the snowpack
[invents no autumn history](../gameplay/snowpack.md#clock-and-water). Before #2165 the painted material hid that.

## Haze

Every weather of `KestrelStart.olo` has a haze (`WeatherStateComponent`, the four `Preset…` blocks), a clear day a thin one:
from the first view about 4 % at 5 km and 8 % at 10 km, along the valley floor 14 % at 3 km. Without it the mountains behind the valley
are black in the morning (owner, 2026-12-24). It is far brighter than the ground, and at 35 % it hid the valley from high above. So it
lies low: by height, not by distance (`FogSettings`, Mode 0 with a far `Start`), which leaves about 5 % for an eye 5 km up at noon. With the
sun low it is 2.2 times as thick. The sums behind it: [mountain quality standard](../content/mountain-quality-standard.md#the-haze-in-numbers).
Under cloud, in rain and in snowfall it was halved on 2026-12-25 (owner): a slope 6 km away and 300 m below the eye is covered to 15 % under cloud,
29 % in rain and 40 % in snowfall, where the first version had 28 %, 50 % and 64 %. Its colour is that of the computed sky behind it
([clear-air-sky.md](../../../../docs/guides/clear-air-sky.md)): on a clear day bright toward a low sun and blue away from it, under
cloud grey, at night dark. The presets have no `FogColor`, because it has no effect in this scene. Clean air also takes blue sooner
than red (`AirShare`), so far mountains turn blue before they turn pale; what bad weather adds takes all colours alike.
A save keeps the haze it was made with.

`KestrelShell.olo` must carry the same `FogSettings`: the runtime keeps the menu on screen while the game loads only if both scenes' render
settings are equal (`KestrelCloudFade.TheGameSceneAsksForTheFadeAndTheShellMatchesIt`).

## Buildings

A placed building is drawn as its model with snow, `SnowMesh` in
[Buildings.olocontent](../../Assets/Content/Buildings.olocontent), while snow lies where it stands: from 8 cm on, until
less than 4 cm are left, so that a thaw does not make roofs flicker (`Construction::KeepsRoofSnow`). The game looks once
for every hour of snow. Both models of a building are loaded when it is placed or its save is loaded, not with the
first snowfall in the middle of the game. No save and no digest holds the choice: a loaded save decides afresh, so between
4 and 8 cm its roofs are bare.

All or nothing, for now: no slow growing, no slope limit, no warm roof that stays bare. The snow on it is part of the
model and does not follow the depth.

## What lifts would need

Not built: snow on the top of towers, sheaves and parked chairs, shaken off the moving ones, and on the roofs of the
stations. The map already holds a depth and a canopy load at any place.

## Evidence

`KestrelWinterLook*` checks the mapping, five spot depths, the steps between cells where tiles differ, the snow line against
one simulated for every cell, the digest, the save and the run after its night shift.
`KestrelEnvironmentInGame.*` with `OLO_KESTREL_ENVIRONMENT_TILES=1` measures the tile borders in a picture.
`KestrelWinterLookVisualEvidence.*` with `OLO_KESTREL_WINTER_VISUAL=gl` or `vulkan` plays a winter from
November and writes `OloEditor/assets/tests/visual/KestrelWinter_*` at 1920 × 1080, offscreen: six distances, before,
during and after a snowfall and in a thaw.
