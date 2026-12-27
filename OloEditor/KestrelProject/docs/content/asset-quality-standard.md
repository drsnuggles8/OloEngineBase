# Asset quality standard: what "final quality" means

Status: 2026-12-22 (#2147). **The owner approved the look of the three reference assets** on
2026-12-22, from in-game pictures. The same day the owner asked for sharper surfaces and approved them, from Blender
pictures: **roof, bench and window wood as they are now are the standard for all buildings** ([sharpness](#sharpness),
[surfaces](#what-each-surface-has-to-show)). It serves [U-01](../experience/art-direction.md#u-01) (photoreal,
romantic Alpine realism), [U-13](../experience/art-direction.md#u-13) (researched period identity) and
[U-17](../experience/art-direction.md#u-17) (the expected preset looks amazing). What has to be made:
[asset catalogue](asset-catalogue.md). How it is made and checked:
[art pipeline](../../../../docs/guides/kestrel-art-pipeline.md).

The validator already refuses wrong scale, pivots, budgets, LOD chains and licences. This page is the part a
validator cannot judge.

## The three references

An asset is at the bar when it can stand beside these without looking like it came from another game.

| Reference | Sets the bar for | Model | Measured against |
|---|---|---|---|
| Ticket office, plain and under snow | buildings: walls, roof, joinery, snow | [TicketOffice](../../Assets/Models/Buildings/TicketOffice/README.md) | [boarded front and roof timbers](reference/timber-hut-notices-thurner-1973.jpg), [snow on a hut roof, 1961](reference/ski-hut-engelberg-1961.jpg) |
| Single chairlift: tower, chair, two stations | machinery and steelwork | [SingleChair](../../Assets/Models/Lifts/SingleChair/README.md) | [chair, 1952](reference/single-chair-hirschegg-1952-side.jpg) ([front](reference/single-chair-hirschegg-1952-front.jpg), [another, 1956](reference/single-chair-mittelberg-1956.jpg)), [tower head, 1965](reference/single-chair-tower-seefeld-1965.jpg), [lattice tower](reference/lattice-tower-niederhorn.jpg), [valley station, 1956](reference/single-chair-valley-station-nebelhorn-1956.jpg), [top station, 1977](reference/chairlift-top-station-niederhorn-1977.jpg) |
| Ski rack with skis and poles | props seen from arm's length | [SkiRack](../../Assets/Models/Props/SkiRack/README.md) | [skis at a hut, 1961](reference/skis-at-a-hut-engelberg-1961.jpg) |

The photographs' authors and licences: [reference/NOTICE.md](reference/NOTICE.md).

## The eight tests

Look at the contact sheet, close-ups first. Each test is yes or no; one "no" means the asset goes back.

1. **A photograph stands behind it.** The README names at least one period photograph of the real thing, and the
   model agrees with it in proportion and in how it works. (The #1930 chair hung its rider on a pole through the
   middle of the seat. The photographs show two tubes behind the rider.)
   **How a machine works needs a source that shows that very part**: axles and their angles, what supports them, the way
   a rope runs. A photograph or a drawing of the time counts; old patents have good drawings. Never work an angle or a
   support out from other numbers of ours. What no source shows is *reasoned*: say so in the README, and also in the
   message that comes with the picture. (The rope tow's wheels of 2026-12-22 were tilted by 35 degrees, worked out from
   two rope heights. The README said "reasoned", the message did not. A patent of 1950 shows the wheel level.)
2. **It is built, not extruded.** Parts exist because something holds something: rafters under the boarding, a sill
   under the window, bolts at a base plate, a grip on the rope. Openings have depth; a wall is never a flat
   picture of a wall.
3. **Edges catch light.** Everything a hand could touch has a chamfer with rounded shading (`Builder(finish=True)`).
   No knife edges, no silhouette with visible facets at the asset's nearest distance.
4. **Surfaces are real ones.** Colour, roughness and relief come from scans or from a hand-made equal, at about
   1,000 pixels per metre where a guest stands beside them and at least 500 elsewhere ([sharpness](#sharpness)). Nothing repeats visibly: boards, shingles and stones differ from
   their neighbours, and no stain appears twice in one view.
5. **It has weathered where weather reaches.** Dirt at the foot, drips under the eave, silvered boards on top,
   worn edges, rust at bolts. Never an even layer of noise, and never the same wear on sheltered and exposed parts.
6. **It has been used.** One or two signs of people: a bench, firewood, a notice, slack in a strap. Not clutter.
7. **Snow lies, it does not coat.** Its edge wanders: it hangs over in one place and has pulled back in the next, thins out
   towards the rim and shows two layers where it broke. It is never higher than what it lies on is wide, it has gaps, and
   its grain shows from a metre. It melts at the chimney, drifts against walls, and leaves signs readable. Never a cushion
   with an even rim, never a ball on a post. `kestrel_snow.py` does this for every kit; do not model snow by hand.
8. **It still reads from the lift.** At 50 m the silhouette and two or three tones say what it is; at 250 m it is
   not noise. No level of detail pops or changes the asset's colour.

Also fixed for every asset: 1950 to about 1965 only (no cross-head screws, no plastic, no reflective film); no real
maker's name, badge, protected body shape or emblem; lettering is generated, in German as a valley there would have it
(**P**: the owner decides whether signs are ever translated); no prices or other tunable numbers painted into a texture.

## Ground and snow

The game places a building or a station at the ground height under its pivot and levels nothing (automatic levelling is
#2157). Buildings may stand on slopes up to 18 degrees, single chair towers on 70 %, stations on any slope. So:

- **Everything that touches the ground reaches the lowest ground beside it**: walls, steps, posts, bench ends, rails. Depth
  below the pivot = distance from the pivot to the part's farthest foot x the steepest slope allowed. For the
  references: 1.8 m for the ticket office (2.1 m for the snow round it), up to 4.2 m for the largest buildings (`kestrel_alpine_kit.foundation`), 1.3 m for a tower, 2.1 m for a station (ground up to about 30 %), 0.45 m
  for a prop. The kits do this by default (`kestrel_alpine_kit.FOUNDATION`, `kestrel_lift_kit.TOWER_FOUNDATION` and
  `STATION_FOUNDATION`), and `MaxBelowGround` in [ArtPipeline.yaml](../../Tools/ArtPipeline/ArtPipeline.yaml) is the limit.
- **A foundation looks like one where it shows**: the plinth's stone or the slab's concrete goes on down, leaning out a little.
- **Snow meets a wall as a bank, never as a straight cut.** `kit.snow_bank` lays one bank round the building and over
  its corners, knee-high where nobody walks and trodden down before doors, windows and benches. It runs on below the
  pivot's level, so on a slope it still ends in the ground.
- **Check it on a slope:** `preview.py --slope=18` tilts the ground. Look at the downhill corner.

A model cannot mend the uphill side: there the ground rises over the wall's foot, the door or the loading deck. Only
levelling can.

**Snow on the ground runs out level.** Its slope is nothing where it meets the ground (`kestrel_alpine_kit.run_out`), its outline has no
corner, and only beyond that edge does it bend down for a hillside. A heap that still falls at 20 degrees where it meets the ground
shows a hard rim in low sun.

**A loose thing lies on the snow; it does not stand on a plane.** A sled, a deck chair or a barrel has no foundation, so whoever places it
turns it with the ground under its contact points and sinks it 1 to 3 cm. One that is set level at the height under its middle
floats at one end, and its shadow lies apart from it. The contact points are the vertices within a centimetre of the pivot's level.

**A picture is the front of its board, never a sheet laid on it** (`Builder.picture`). A few millimetres are less than the
depth buffer can tell apart far from the world's origin: at 35 m the piste map vanished behind its own board on Vulkan.

**Nothing stands in front of a door, a gate, steps, a counter or a bench.** Signs, rails and tables go beside the way, on
open ground. The export refuses the rest (`Builder.approach`); the owner found the ski school's sign in the middle of
its steps on 2026-12-22.

**Preview the back of a roof as the game draws it.** Blender shows both sides of a face, the game one. The export refuses a
part that shows more than 1 % backs.

**Scenery is plainer, never emptier.** A valley house is seen from the piste, so it takes the village kit's plain parts
(`plain_window`, `plain_foot`, `shingles(piece=2.2)`): same outline, depth and colours at about a fifth of the
triangles. It still has a complete roof and four finished sides.

## Sharpness

At one metre a 1080p picture shows about 1,000 pixels per metre, so that is what the shared sheets hold (#2147, 2026-12-22):

| Sheet | Colour and relief | Pixels per metre, before → now | Memory, before → now |
|---|---:|---:|---:|
| TrimTimber, TrimJoinery, TrimLift, TrimSki, each; TrimVillage (new) | 2048 | 512 → 1,024 | 4 → 12 MiB |
| BoardWall (new) | 2048 | — → 1,024 across the boards, 683 along them | 12 MiB |
| RubbleStone | 2048 | 512 → 1,024 | 4 → 12 MiB |
| LimeRender | 2048 | 341 → 1,024 along the wall, 683 up it | 4 → 12 MiB |
| ShingleRoof | 2048 | 427 → 853 | 4 → 12 MiB |
| SnowSettled | 2048 | 256 → 1,024 | 1 → 12 MiB |
| TrimWindow (new) | 2048 | — → 1,024 | 12 MiB |
| GravelYard (new) | 2048 | — → 683 | 12 MiB |
| TrimSlope, TrimSigns, TrimBoards, TrimProps, TrimMachine (new), each | 2048 | — → 1,024 (TrimBoards 930) | 12 MiB |
| **All seventeen** | | | **29 → 204 MiB**, 3.3 % of a 6 GB card |

The ORM map (occlusion, roughness, metal) has half the pixels: nobody can see the difference, and it saves 4 MiB a sheet.
Occlusion is 1 on the open surface and lower only in joints and hollows. Blender ignores it and the engine does not, so a wrong
map shows only in the game, as a dull wall; `sky_seen()` in `kestrel_scans.py` measures it for a nearly flat surface, and
`open_to_the_sky()` sets every strip of a trim sheet to it (painted boards and signs said 0.78 until #2215).
Compared from the same camera before choosing: 4096-pixel sheets look the same from 0.85 m and a little crisper from 0.45 m, for
48 MiB a sheet. Detail layers would need a second set of textures in every material shader of the engine, which has none.

**More pixels do not sharpen a soft scan.** The first brown boards came from a scan of varnished planks and stayed soft at any
size; weathered, unpainted boards made the difference. Look at a scan at full size, at the sheet's scale, before using it, take the
version with more pixels per metre than the sheet, and never stretch it: the render had been stretched to three times its size.

## What each surface has to show

Agreed with the owner on 2026-12-22, each from a fault he saw. The kits do all of it; a part made by hand has to as well.

- **Shingle roof:** no two shingles as wide, as long or as flat; ragged lower ends, gaps with their own shadow, some slipped,
  missing or replaced; silver on the sunny side, darker and mossy at the eave. Never a tile that repeats up the roof.
- **Boards:** long straight softwood grain, small knots, tones close together; at most 25 cm wide, so the map is not stretched; silver
  and stained low down, brown under the eave. Oak or veneer figure is wrong here.
- **Bench and planks:** sawn ends, a worn front edge, cracks along the grain, bolts, no two boards alike.
- **Windows and shutters:** the grain under the paint, paint worn at edges and lower ends, sashes with joints, a weathered sill.
- **Stone foot:** stones stand 2 to 5 cm out of recessed mortar, warm and cool greys, moss; the corners are single stones that wrap
  round; the top edge is uneven. A flat picture of masonry is wrong. (Not judged by the owner yet.)
- **Snow edges:** soft. A blanket rolls over the eave, a bank has a hollow at the wall, a round crest and a long run-out.

## Budgets

LOD 0 triangles, memory of a part's own maps and LOD levels per kind, in
[ArtPipeline.yaml](../../Tools/ArtPipeline/ArtPipeline.yaml). Re-checked against the three references on 2026-12-22:

| Kind | Triangles | Reference uses | Own maps | Library maps the reference names | LOD levels | Change from #1930 |
|---|---:|---:|---:|---:|---:|---|
| Building | 80,000 | 22,286; snow 30,393 | 24 MiB | 84; snow 96 MiB | 3 (had 5; not measured since) | triangles 40,000 → 80,000 for the closest level only (owner, 2026-12-22: more finish up close). With snow: Gasthof 79,809, restaurant 53,462, ski school 46,895, church 40,227, farmhouses up to 26,855. Their cost and their far levels are not measured yet |
| LiftStation | 48,000 | 29,860 and 25,402; snow 47,588 | 24 MiB | 84 MiB; snow 96 MiB | 3 (had 4) | 24,000 → 48,000 for the closest level only (owner's quality pass, 2026-12-22): wheels, joints and snow at arm's length |
| LiftTower | 12,000 | 8,722 | 12 MiB | 12 MiB | 3 (has 6) | none |
| LiftCarrier | 3,000 | 1,766 | 12 MiB | 12 MiB | 2 (has 4) | none |
| LargeCarrier | 9,000 | 4,152; with hood 5,612 | 12 MiB | 12 MiB | 3 | new (#2353): four seats, bar, footrests, hood and a grip that lets go; at most a dozen within the closest level's reach |
| LargeCabin, Carriage | 16,000; 7,000 | 15,088, snow 15,686; 6,156 | 12; 8 MiB | see its spec | 3; 2 | new (#2353): a cable car's cabin for 25, and the eight wheels that carry it; a lift has two |
| CarpetPiece, CarpetPart | 4,500; 2,500 | 1,424–3,876; 408–2,252 | 8 MiB | see its spec | 2; 2 | new (#2353): a moving carpet's pieces, and its belt and flap |
| Prop | 16,000 | 13,336 | 8 MiB | 12 MiB | 3 (has 6) | new; a rack full of skis is the ceiling, most props stay under 5,000 |
| SmallProp | 2,500 | 2,484 (firewood stack) | 8 MiB | 24 MiB | 2 (have 2) | new (#2147 part 2): closed boards, discs and logs the simplifier halves once and not twice |
| Character | 9,000 | — | 4 MiB | — | 3 | none (#1748) |
| AnchoredProp, Mast | 15,000; 9,000 | 14,300 (SnowGunIced); 8,418 (FloodlightMastSnow) | 8 MiB | 36 MiB | 2 | new (#2147 part 2): stands on its pivot, not round it |
| Stake | 80 | 42 (edge pole) | 8 MiB | 12 MiB | 1 | new: hundreds in one view, too few triangles for a chain |
| WallProp, WireSpan, SignBoard | 2,500; 1,000; 600 | 2,044; 864; 478 | 8 MiB | 36; 12; 24 MiB | 1 | new: hangs on a wall, between two poles, or goes through a post |
| Vehicle, Drag, Hose | 60,000; 14,000; 5,400 | 48,200, snow 59,200; 13,900; 5,200 | 8 MiB | 24; 36; 24 MiB | 3; 3; 2 | new: groomer (twenty tyres and ninety track bars seen up close), what it pulls, what lies on the snow |
| Car, HeavyVehicle | 36,000; 60,000 | 35,936, snow 35,975; coach 57,502, snow 59,880 | 8 MiB | 15; with snow 27 MiB | 3 | new (#2147 part 2): 200 parked cars, one to four coaches, lorries and tractors |
| VehicleDoor, VehicleLoad, Wheel | 1,500; 8,000; 8,500 | 1,012; 7,965; 8,206 (tractor, with its snow chain) | 8 MiB | 12 to 24 MiB | 1; 2; 2 | new: what is taken off a vehicle, by itself |

**The library's maps are counted once, for all parts together:** at most 288 MiB for everything in `Materials/Library`, 4.7 % of a
6 GB card (240 until 2026-12-23, when the vehicles came to it). On 2026-12-27 it holds 287 MiB; of the 255 MiB in #2147 the eighteen scan-based sets were 216, the vehicles' ten paints 14 and the older
sets 25. That is what the packed game holds; runs from
loose files load more ([why](../../../../docs/guides/kestrel-art-pipeline.md#budgets)). A new asset that needs a new set has to say why the existing ones will not do. The seven
newest: TrimVillage holds what only some buildings carry (red shutters, copper, awning, painted window surrounds, signs, the church
clock), and BoardWall is a boarded wall whose weathering follows its height, which a strip that repeats every 2 m cannot do. TrimSlope, TrimSigns, TrimBoards, TrimProps
and TrimMachine serve the piste, the painted signs, the signs the game writes on, the terrace and the groomer; a post, a marker or a flag takes everything from one of them, so the game can draw all of a kind in one batch.

**Triangles at the planned counts** (all instances in view, before culling, from the validator's LOD chains):

| Asset | Count | All at LOD 0 | All at LOD 1 | All at LOD 2 | Note |
|---|---:|---:|---:|---:|---|
| Ticket office | 40 | 1.17 M | 0.54 M | 0.21 M | the stress scene's 40 buildings |
| Tower | 190 | 1.66 M | 0.87 M | 0.49 M | **the game draws all of them at LOD 0** |
| Chair | 800 | 1.41 M | 0.71 M | 0.40 M | **the game draws all of them at LOD 0** |
| Valley station | 10 | 0.16 M | 0.09 M | 0.03 M | one per lift |
| Top station | 10 | 0.13 M | 0.05 M | 0.03 M | one per lift |
| Ski rack | 60 | 0.80 M | 0.40 M | 0.22 M | |

The lift renderer batches towers and chairs as one mesh without levels of detail or shadows
(`Source/Kestrel/Presentation/LiftVisuals.cpp`), so for lifts the LOD 0 column is what the card draws. Giving those
batches the LOD chain the models already have would cut about 3 million triangles in the busiest view to under one.
It is #1744's to decide, and no measurement says yet what it saves in time; until then the tower and carrier budgets are not raised.

**GPU time on the target class** (the [frame budget](../../../../docs/analysis/kestrel-performance-budget.md) allows 1.5 ms for
lifts and 1.0 ms for buildings): `KestrelArtCost.ReferenceAssetCost` measures each reference at the counts above, on
its own and beside the older hut. Measured on the RX 5600 XT on 2026-12-22 (OpenGL, Forward, 1920 x 1080, Release,
[run 51064157196](https://github.com/drsnuggles8/OloEngineBase/actions/runs/51064157196)). Milliseconds of median GPU
time over the empty scene, mean of two repeats that differ by less than 0.1:

| Asset | 14 m | 50 m | 250 m | 1 km |
|---|---:|---:|---:|---:|
| 40 older huts | 0.47 | 0.49 | 0.24 | 0.29 |
| 40 ticket offices | 0.90 | 0.89 | 0.67 | 0.58 |
| 40 ticket offices under snow | 0.96 | 0.98 | 0.77 | 0.54 |
| 190 towers, one batch as the game draws them | 0.37 | 0.05 | 0.20 | 0.40 |
| 190 towers as separate models with levels of detail | 0.20 | 0.05 | 0.13 | 0.03 |
| 800 chairs, one batch as the game draws them | 0.46 | 0.30 | 0.46 | 0.55 |
| 800 chairs as separate models with levels of detail | 0.73 | 0.34 | 0.59 | 0.66 |
| 20 stations (measured before the game drew them) | 0.37 | 0.38 | 0.23 | 0.21 |
| 60 ski racks | 0.49 | 0.36 | 0.16 | 0.11 |

- **Buildings fit, with nothing to spare.** 40 snowy offices take 0.98 of the 1.0 ms, twice the older hut. The slowest
  frames do not fit: at 50 m the 95th percentile is 1.4 ms above the empty scene's, 1.7 ms under snow. So a building
  heavier than this one needs another to be lighter, and the 40,000 triangles of that
  measurement are what one can afford forty times. Above it now are Gasthof, restaurant and ski school, each a few times in a valley.
- **Lifts fit.** Towers, chairs and stations add up to about 1.2 ms of the 1.5 ms at worst. The sum is an estimate: each was
  measured alone, and the batches cast no shadows yet.
- **Splitting the batch pays for towers, not for chairs.** As separate models with levels of detail, towers cost less than
  one batch at full detail and chairs cost more. A batch that has levels of detail itself was not measured.
- Ski racks have no line of their own in the frame budget; they come out of its margin.

## Making an asset to this standard

1. Collect photographs. Store one only if its licence is on the allowlist; otherwise link it.
2. Use the kits: `kestrel_alpine_kit.py` and `kestrel_village_kit.py` (buildings), `kestrel_lift_kit.py` (lifts), `kestrel_ski_kit.py` (skis). Extend a
   kit rather than writing a part twice.
3. Use the scan-based sets and trim sheets (`kestrel_scans.TRIMS`). Lift parts use one sheet, so they draw as one batch.
4. Iterate with `preview.py --shot=...` in Blender, against the photograph, until the eight tests pass.
   Then look for what is still missing (the owner on 2026-12-22: "only 75 % there"): put it beside a period photograph from
   the same angle, list the five biggest differences, fix them, and repeat at least three times. After that let an AI agent
   that has seen only the pictures say what gives it away as a computer model. That finds faults; it approves nothing: only
   the owner approves. On the Gasthof the agents named snow with a clean outline and unconvincing windows every time.
5. Write the spec with two or three `CloseUps`, validate, and make the contact sheet with
   `contact_sheet.py --capture`. The sheet, on both backends, is what gets approved.
