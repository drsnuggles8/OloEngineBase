# Mountain quality standard: ridges, faces, gullies and the horizon

Status: first version, 2026-12-22 (#2173, first round). **Not approved yet**: the owner judges it together with the first
previews of one valley side. Nothing is tuned over the whole map before that. It serves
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
| Mountains cast no shadow on each other | Sun shadows end 1.8 km from the camera | light, **still open** |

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

No photograph of these mountains in deep winter was found under an allowed licence. Linked only:
[the Schmittenhöhe in winter](https://commons.wikimedia.org/wiki/File:Schmitten.jpg).

## What must be true at each distance

Each line is yes or no; one "no" sends the picture back. Morning, noon and evening; snow and bare ground.

**500 m**

1. A slope has ribs, hollows and terraces 10 to 50 m wide, and they run the way water would.
2. Rock is where a real face is, as a band or a headwall. It ends in streaks of debris, not in a soft edge.
3. No lump or step is left where the satellite saw the edge of a forest.
4. Coming closer than about 300 m, the shading eases into the ground one stands on. Nothing jumps.

**2.5 km**

5. Neighbouring gullies can be counted. Each has a lit and a shaded side.
6. A face, a wooded slope and an alp can be told apart without colour, by shape alone.
7. Snow thins on ribs and steep faces and stays in gullies.

**10 km**

8. A summit has its own outline. Somebody who knows the valley names it.
9. The border of the play area cannot be found: no line in light, colour, height or detail.

**Horizon, 15 to 40 km**

10. The skyline is sharp and irregular. No straight piece is longer than a few pixels.
11. Each range is paler and bluer than the one in front, and the last one is close to the sky's own colour at its foot.
12. The lines above hold in dull weather too: ridges separate by haze alone.

**Everywhere**

13. A building, a piste and a lift stand on the drawn ground exactly, because the drawn ground is the simulated one.
14. Map overlays stay readable.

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

Rock and scree limits were set by eye against the official orthophoto of the play area (basemap.at). Not covered: flat pale slabs
just below the crests, which shape alone does not give away.

## Still open after the first round

- **Shadows between mountains.** In low sun a real valley side lies in the shade of the ridge opposite. The previews named
  `far-shadows` show what it would add. It needs a decision on cost first.
- **The forest still follows the old slope.** Trees are planted by the slope of the satellite model, so false steep edges leave
  bald spots in a wood. Planting by the surveyed slope is a change to the forest and belongs to #2166.
- The scree layer: the shares are in the files, and get their own material once #2165 or #2166 brings a scree layer.
- Rock objects (#2166) could stand where the form says rock.
