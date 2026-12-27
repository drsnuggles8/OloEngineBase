# Asset catalogue: what the slice needs through about 1965

Status: 2026-12-22 (#2147). The owner approved hut, first-aid hut, ski school and restaurant that evening, with the new stone foot, once the ski school's sign stood clear of its door.
The owner then asked for more finish on every asset. All buildings have been reworked since. The owner has been sent pictures of that version for the
Gasthof and the ski school only, and has not approved it yet. An asset may now take up to twice the triangles below close up. The owner approved the three references that day, making the rest, and the proposals marked
*approved* below; everything else marked **P** is still **proposed**. Rows whose *Basis*
names a decision, an issue or a content definition follow from the design; rows marked **P** are proposals of this
catalogue and need the owner's yes before anyone makes them. A row that says *approved* with a date has that yes. How good each asset has to be:
[asset quality standard](asset-quality-standard.md). How an asset is made and checked:
[art pipeline](../../../../docs/guides/kestrel-art-pipeline.md).


## How to read the tables

- **From**: the year an asset is first needed. A year after 1950 is the `Year` of the technology that unlocks it in
  [TechTree.olocontent](../../Assets/Content/TechTree.olocontent), whose years are still placeholders; 1950 means from the
  first day. Every asset stays in use to the end of the slice (about 1965).
  [What each era adds](#what-each-era-adds) sums this up.
- **Prio**: P0 the checkpoint fails without it; P1 the slice looks unfinished without it; P2 variety; P3 later.
- **Needed by**: the [checkpoint](../validation/production-checkpoints.md) that first shows it (CP1 to CP6).
- **Count**: instances in the busiest view the slice plans for. The
  [stress scene](../../Benchmarks/README.md) draws 10 lifts with 190 towers and 800 carriers, and 40 buildings.
- **Distance**: *close* 3–15 m (a guest's view, a screenshot), *station* 50 m, *slope* 250 m and beyond (the strategy
  camera's [poses](../../Benchmarks/mountain.yaml)). An asset is judged at the nearest one named.
- **State**: *reference* (made to the standard by #2147, approved by the owner), *made* (to the same standard, by #2147 part 2
  unless another issue is named), *below bar* (a #1930 model exists, see
  [the audit](#how-far-the-existing-models-are)), *stand-in* (the game draws another model or a box), *none*.
- **Source**: *kit* (Blender generator from the shared kits), *CC0* (scan or model under CC0, may be committed),
  *buy* (needs an owner decision, see [sources](#sources-and-what-they-cost)).
- **Effort**: S, M or L, sized in [effort](#effort).
- Budgets are LOD 0 triangles; textures and LOD levels per kind are in the standard's
  [budget table](asset-quality-standard.md#budgets).

## What each era adds

A new game starts in 1950, so the first row has to be complete before the later ones matter.

| From | Lifts | Buildings | Snow and slopes |
|---|---|---|---|
| **1950, the start** | rope tow; T-bar once researched | ticket office, hut, restaurant, parking; ski school and first-aid hut once researched | packing by foot, which needs no model; all piste furniture |
| 1952 | — | groomer depot | snow roller |
| 1955 | **single chair**; tall, short and hold-down towers | — | — |
| 1958 | **double chair** | — | — |
| 1962 | — | — | tracked groomer |
| 1963 | — | pump house | snow gun, hydrant |

On the first day a resort can build only the rope tow; the T-bar can be researched at once (5,000). The single chair is a
reference asset because its kit serves the double chair and the T-bar, not because a 1950 start shows it. In part 2
the rope tow and the T-bar therefore come before the double chair. CP1 asks for one surface lift, so no chairlift is
needed before CP3.

Props, vehicles, vegetation and people have no technology: they are needed from 1950. Their fashion changes slowly
enough that one set serves to 1965; the outfits' variants carry the later look.

## Buildings

Every building has three states that are the same model with a part added or a material changed: bare, **snow**, and
**lit windows** for the night. *Worn* means a visibly neglected version, wanted by [D-003](../VISION.md#d-003)'s run-down resorts
and not by the slice.

| Asset | Basis | From | Prio | Needed by | Count | Distance | Variants | Animation | Source | Budget | Effort | State |
|---|---|---:|---|---|---:|---|---|---|---|---:|---|---|
| Ticket office | `kestrel.building.ticket_office` | 1950 | P0 | CP1 | 1–4 | close | snow, lit | none | kit | 40,000 | M | **reference** |
| Hut (shelter) | `kestrel.building.hut`; [warm-up stops](../gameplay/guests.md) | 1950 | P0 | CP1 | 5–20 | close | snow, lit; log and stone versions | chimney smoke (effect) | kit | 40,000 | M | **made**: log and stone, each with snow |
| Restaurant with sun terrace | `kestrel.building.restaurant` | 1950 | P0 | CP2 | 2–6 | close | snow, lit; summer terrace | smoke, terrace guests | kit | 40,000 | L | **made**, with snow |
| Parking | `kestrel.building.parking` | 1950 | P1 | CP2 | 1–4 | station | snow-cleared, full and empty | none | kit | 8,000 | S | **made**, gravel and ploughed; empty, cars are their own rows |
| Ski school with meeting place | `kestrel.building.ski_school`; [lessons](../gameplay/ski-school.md) (#1859) | 1950 | P1 | CP5 | 1–3 | close | snow, lit | none | kit | 40,000 | M | **made**, with snow |
| First-aid hut | `kestrel.building.first_aid_hut`; #1857 | 1950 | P1 | CP4 | 2–6 | close | snow, lit | none | kit | 30,000 | S | **made**, with snow |
| Groomer depot | `kestrel.building.groomer_depot`; #1738 | 1952 | P1 | CP4 | 1–2 | station | snow, lit, doors open | doors | kit | 40,000 | M | **made**: closed, open and with snow |
| Pump house | `kestrel.building.reservoir`; [W-06](../gameplay/snow-and-weather.md#w-06) | 1963 | P1 | CP4 | 1–3 | station | snow | none | kit | 25,000 | S | **made**, with snow |
| Maintenance workshop | #1856 (pool only, no building decided) **P** | 1950 | P2 | CP4 | 1 | station | snow, lit | none | kit | 40,000 | M | none |
| Ski rental shop | **P** | 1950 | P2 | CP5 | 1–2 | close | snow, lit | none | kit | 30,000 | S | none |
| Kiosk (tea, sausages) | approved 2026-12-22 | 1950 | P2 | CP3 | 2–6 | close | snow, lit | none | kit | 15,000 | S | **made**, with snow; no definition yet |
| Patrol lookout at the summit | #1857, **P** | 1950 | P2 | CP4 | 1–3 | slope | snow | none | kit | 15,000 | S | none |
| Farmhouses (3) | the valley is inhabited, approved 2026-12-22 ([D-001](../VISION.md#d-001), [U-01](../experience/art-direction.md#u-01)) | 1950 | P1 | CP5 | 30–80 | slope | snow, lit | none | kit | 15,000 | M for three | **made**: log, rendered, with barn, each with snow |
| Hay barns (2) | approved 2026-12-22; on every slope in the period photographs | 1950 | P1 | CP5 | 40–120 | station | snow | none | kit | 5,000 | S | **made**: log and boards, each with snow |
| Village church | approved 2026-12-22 | 1950 | P2 | CP5 | 1–2 | slope | snow, lit | none | kit | 20,000 | M | **made**, with snow |
| Gasthof (scenery only) | approved 2026-12-22; functional hotels are full-game ([C-05](../gameplay/construction.md#c-05)) | 1950 | P2 | CP5 | 2–5 | station | snow, lit | none | kit | 40,000 | M | **made**, with snow |

## Lifts and carriers

Interface (pivots, gauges, rope heights): [Lifts/README.md](../../Assets/Models/Lifts/README.md). A lift part uses **one material**
(the TrimLift sheet), because the game draws carriers and towers in instanced batches of one material each.

| Asset | Basis | From | Prio | Needed by | Count | Distance | Variants | Animation | Source | Budget | Effort | State |
|---|---|---:|---|---|---:|---|---|---|---|---:|---|---|
| Single chair: tower | `kestrel.lift.single_chair`; #1744 | 1955 | P0 | CP3 | 190 (all types) | close | snow on the arms | sheaves turn (#1744) | kit | 12,000 | M | **reference** |
| Single chair: chair | same | 1955 | P0 | CP3 | 800 (all types) | close | snow on the seat, blanket | swing (#1744) | kit | 2,500 | S | **reference** |
| Single chair: valley and top station | same | 1955 | P0 | CP3 | 2 per lift | close | snow, lit | bullwheel turns | kit | 48,000 | L for two | **reference**, with snow |
| Rope tow: drive, posts, return, handle | `kestrel.lift.rope_tow` | 1950 | P0 | CP1 | 1–3 lifts | close | snow | pulley, handles | kit | 48,000 / 12,000 / 48,000 / 1,200 | M | **made**, with snow |
| T-bar: tower, bar, two stations | `kestrel.lift.t_bar` | 1950 | P0 | CP1 | 2–4 lifts | close | snow | spring box, bar | kit | 12,000 / 2,500 / 48,000 | M | **made**: tower and carrier #2150, stations with snow #2147 |
| Platter lift: tower, pole with disc, two stations | #2147; no lift type in the game yet | 1955 | P1 | — | 2–4 lifts | close | snow | pole lengthens | kit | 12,000 / 3,000 / 48,000 | M | **sample made**, with snow; waits for the owner's word on the look. The numbers its rope needs: [README](../../Assets/Models/Lifts/Platter/README.md) |
| Fast chairlift for four: chair, hood, tower, two stations | #2353; no lift type in the game yet (#2340) | 1981; hood 1985 | P2 | — | 1–3 lifts, 60–130 chairs each | close | snow, bar, hood | bar, hood, tyres, chain, wheel | kit | 12,000 / 9,000 / 48,000 | L | **made**, with snow and hood; waits for the owner's word on the look; how it works and its measures: [reference](reference/fast-chairlift-1981.md) |
| Small gondola for four: cabin, tower, two stations | #2353; no lift type in the game yet | 1954 | P2 | — | 1–2 lifts, 20–60 cabins each | close | snow, door, paint | door, wheel | kit | 12,000 / 14,000 / 48,000 | M | in work; [README](../../Assets/Models/Lifts/Gondola1954/README.md) |
| Gondola with egg-shaped cabins for four: cabin, tower, two stations | #2353; no lift type in the game yet | 1972 | P2 | — | 1–2 lifts, 30–80 cabins each | close | snow, doors | doors with the ski boxes, wheel | kit | 12,000 / 14,000 / 48,000 | M | in work; [README](../../Assets/Models/Lifts/Gondola1972/README.md) |
| Gondola for eight: cabin, tower, two stations | #2353; no lift type in the game yet | 1986 | P2 | — | 1–2 lifts, 40–100 cabins each | close | snow, doors | doors with the ski boxes, tyres, chain, wheel | kit | 21,000 / 14,000 / 56,000 | L | in work; [README](../../Assets/Models/Lifts/Gondola1986/README.md) |
| [Small cable car](../../Assets/Models/Lifts/CableCar1950/README.md), `CableCar1950`: cabin, tower, two stations; [stations, measures and design](reference/cable-car-1950.md) | #2353; owner, 2026-12-26: lifts before more cars | 1950 | P2 | — | 1–2 lifts, 2 cabins each | close | snow | doors, cabin swings, wheel | kit | 16,000 / 21,000 / 56,000 | L | made (#2353), not yet judged by the owner |
| [Moving carpet for beginners](../../Assets/Models/Lifts/MovingCarpet1996/README.md), `MovingCarpet1996`; [measures and design](reference/moving-carpet-1996.md) | #2353; owner, 2026-12-26 | 1996 | P2 | — | 1–4, 12–40 m each | close | summer, snow | belt, flap | kit | 4,500 a piece, 2,500 its belt | S | made (#2353), not yet judged by the owner |
| Double chair: tower, chair, two stations | `kestrel.lift.double_chair` | 1958 | P0 | CP3 | 2–4 lifts | close | snow | as the single | kit | 12,000 / 3,000 / 48,000 | M | **made**: tower and carrier #2150, stations with snow #2147 |
| Tall and short tower heads | [lift tool](../gameplay/lift-tool.md) stretches 7–20 m | 1955 | P1 | CP3 | in the 190 | station | — | — | kit | 12,000 | S | none; one mast is stretched |
| Compression (hold-down) tower | real lines need one under a convex rope, **P** | 1955 | P2 | CP5 | 10–20 | station | snow | — | kit | 12,000 | S | none |
| Material ropeway with a goods basket | **P**, period supply of huts | 1950 | P3 | — | 1–2 | slope | snow | basket | kit | 8,000 | M | none |

## Groomers and snowmaking

| Asset | Basis | From | Prio | Needed by | Count | Distance | Variants | Animation | Source | Budget | Effort | State |
|---|---|---:|---|---|---:|---|---|---|---|---:|---|---|
| Wooden snow roller, drawn by hand | `kestrel.tech.roller_packing` (1952) | 1952 | P1 | CP4 | 2–8 | close | — | roller turns, crew (#1748) | kit | 6,000 | S | **made**; drum and frame also apart |
| Tracked groomer with slatted drag | `kestrel.tech.machine_grooming` (1962); [W-07](../gameplay/snow-and-weather.md#w-07) | 1962 | P1 | CP4 | 2–8 | close | headlamps on | tracks, drag | kit (own design, no maker's shape) | 60,000 / 14,000 | L | **made**, clean and covered in snow; without headlamps on |
| Snow gun of the early 1960s (compressed air and water, on a tripod) | `kestrel.tech.snow_guns` (1963); [W-06](../gameplay/snow-and-weather.md#w-06) | 1963 | P1 | CP4 | 10–60 | close | running (plume effect), iced up | none | kit | 7,500 | S | **made**, bare and iced up; the game still draws a **hut** |
| Hydrant and hose run | [W-06](../gameplay/snow-and-weather.md#w-06) keeps pipes abstract, approved 2026-12-22 | 1963 | P3 | CP4 | 10–60 | station | snow | none | kit | 7,500 / 2,000 | S | **made**, with snow |

## Piste furniture

It is what makes a slope read as a piste rather than a white field. The game places none of it yet.

| Asset | Basis | From | Prio | Needed by | Count | Distance | Variants | Animation | Source | Budget | Effort | State |
|---|---|---:|---|---|---:|---|---|---|---|---:|---|---|
| Piste marker (disc on a pole: blue, red, black) | [named pistes](../gameplay/piste-network.md#building-a-named-trail), `PisteRules.olocontent` | 1950 | P0 | CP3 | 300–1,000 | station | 3 colours, snowed | none | kit | 450; snow 900 | S | **made**; the game places the blank ones and writes on them ([rules](../gameplay/piste-network.md#signs)) |
| Bamboo edge pole | same | 1950 | P1 | CP3 | 1,000–3,000 | station | — | sway | kit | 60 | S | **made**, red and blue |
| Signpost with arrow boards | same | 1950 | P0 | CP3 | 20–60 | close | text per piste, snow | none | kit | 900; a blank board 230 | S | **made**: junction, to the lift, way off; pole and blank boards, which the game places and writes on ([rules](../gameplay/piste-network.md#signs)) |
| Closed-run rope and board | [AUD-24](../gameplay/snow-and-weather.md#aud-24); #1739 | 1950 | P1 | CP4 | 5–30 | close | — | rope sags | kit | 1,800 | S | **made**, with snow |
| Avalanche warning board and flag | #1739, #1857 | 1950 | P1 | CP4 | 5–20 | close | danger levels | flag | kit | 1,500 | S | **made**, three dangers, with snow |
| Snow fence (slatted, on the ridges) | wind-blown snow, approved 2026-12-22 | 1950 | P1 | CP5 | 50–300 m | slope | half buried | none | kit | 800 per 3 m; drift 2,700 | S | **made**, bare and drifted in |
| Queue fence and rope lanes | #1861's queues | 1950 | P1 | CP3 | 10–40 | close | snow | none | kit | 1,000; snow 2,000 | S | **made**, with snow, and the lift's painted rail |
| Safety net and straw bales at towers | **P**, period practice | 1950 | P2 | CP5 | 20–60 | station | snow | none | kit + CC0 straw | 1,200 | S | none |
| Panorama board with the piste map | **P** ([W-15](../gameplay/snow-and-weather.md#w-15) shows maps in the UI) | 1950 | P2 | CP3 | 2–6 | close | snow | none | kit | 2,000 | S | none |
| Race gates and finish banner | [D-009](../VISION.md#d-009), later | 1950 | P3 | — | 30 | station | — | flags | kit | 300 | S | none |

## Props

| Asset | Basis | From | Prio | Needed by | Count | Distance | Variants | Animation | Source | Budget | Effort | State |
|---|---|---:|---|---|---:|---|---|---|---|---:|---|---|
| Ski rack with skis and poles | **P**; [U-15](../experience/art-direction.md#u-15), [U-13](../experience/art-direction.md#u-13) | 1950 | P0 | CP2 | 20–60 | close | empty, half full, full | none | kit | 15,000 | M | **reference** |
| Skis stuck in the snow, singles and pairs | approved 2026-12-22 | 1950 | P1 | CP2 | 50–200 | close | 5 lacquers | none | kit (the rack's skis) | 2,600 a pair | S | **made**: a pair in each lacquer and a group of three |
| Terrace table and benches | restaurant terrace, approved 2026-12-22 | 1950 | P1 | CP2 | 20–80 | close | snow, laid | none | kit | 1,200; snow 3,100; laid 4,100 | S | **made** |
| Deck chair | approved 2026-12-22, the period's sun terrace | 1950 | P1 | CP2 | 20–100 | close | 3 canvases, folded | none | kit | 1,900 | S | **made** |
| Bench | approved 2026-12-22 | 1950 | P1 | CP1 | 20–60 | close | snow | none | kit | 1,000; snow 1,900 | S | **made**: slatted and of a halved log |
| Lamp post, floodlight mast | [W-13](../gameplay/snow-and-weather.md#w-13) night skiing | 1950 | P1 | CP5 | 10–60 | station | lit | none | kit | 6,500 | S | **made**: wooden post with a swan neck, cast-iron post with a crook, mast, with snow; none lights yet |
| Telephone and power poles with wire | approved 2026-12-22; beside every lift in the photographs | 1950 | P1 | CP5 | 50–150 | slope | snow | wire sags | kit | 2,000; snow 3,100 | S | **made**: pole, pole with strut, 40 m of wire |
| Rescue sled | #1857 | 1950 | P1 | CP4 | 2–10 | close | with patient | follows patrol | kit | 4,000 | S | **made**, empty and packed; not with a patient |
| Wooden sled | sledding, [U-15](../experience/art-direction.md#u-15) | 1950 | P2 | CP5 | 10–40 | close | — | — | kit | 2,900 | S | **made**, two kinds |
| Flagpole and flags | approved 2026-12-22 | 1950 | P2 | CP3 | 5–15 | station | own designs, no real emblems | cloth | kit | 2,200 | S | **made**: flying, still, bare |
| Firewood, barrels, crates, milk cans, tools | firewood, barrels and milk cans approved 2026-12-22; crates and tools **P** | 1950 | P2 | CP5 | 50–150 | close | snow | none | kit | 800–15,000 | S | **made**, with snow: firewood, barrels (with two bottle crates), milk cans; no tools |
| Loudspeaker, station clock, weather box | loudspeaker and clock approved 2026-12-22; weather box **P** | 1950 | P2 | CP5 | 5–20 | close | — | clock hands | kit | 2,500 | S | **made**, but no weather box |

## Vehicles

| Asset | Basis | From | Prio | Needed by | Count | Distance | Variants | Animation | Source | Budget | Effort | State |
|---|---|---:|---|---|---:|---|---|---|---|---:|---|---|
| [Small cars of the 1950s](../../Assets/Models/Vehicles/README.md) (4 shapes: round saloon, bubble car, family saloon, estate) | parking fills with arrivals, **P** | 1950 | P1 | CP2 | 40–200 | station | 6 paints, snow, skis on the roof; no chains yet | wheels (P3) | kit, own shapes | 36,000 | L for four | made (#2147), accepted by the owner on 2026-12-23 |
| [Cars from 1975 to 2015](../../Assets/Models/Vehicles/README.md) (6 shapes: saloon and fastback of 1975, small hatchback of the 1980s, estate and saloon of 1990, tall five-door of 2015) | #2353; the car park's cars by year | 1975, 1990, 2015 | P2 | — | 40–200 | station | 3 paints, snow, skis on the roof | wheels (P3) | kit, own shapes | 36,000 | M | made (#2353); the owner has judged the saloon of 1975 and the estate |
| [Touring coach](../../Assets/Models/Vehicles/TouringCoach/README.md) of about 1975, `TouringCoach`; [measures and design](reference/coach-1975.md) | #2353, #2380; the coach a ski club hires | 1975 | P2 | — | 1–10 | close | snow; hold full of skis and cases (a part of its own) | wheels, door, flaps of the hold (P3) | kit | 60,000 | L | made (#2353), not yet judged by the owner |
| [Post coach](../../Assets/Models/Vehicles/PostCoach/README.md) | **P**, how most guests arrived | 1950 | P1 | CP2 | 1–4 | close | snow; roof rack empty or full (a part of its own); not lit yet | wheels, door, load (separate parts; in the start valley the wheels turn and the door opens, #2209) | kit, own shape | 60,000 | L | made (#2147), accepted by the owner on 2026-12-23 |
| [Delivery lorry](../../Assets/Models/Vehicles/DeliveryLorry/README.md) | **P** | 1950 | P2 | CP5 | 1–4 | station | snow; bed empty or full (a part of its own) | wheels, load (separate parts, nothing moves them yet) | kit, own shape | 60,000 | M | made (#2147), not yet judged by the owner |
| [Farm tractor](../../Assets/Models/Vehicles/FarmTractor/README.md) | **P** | 1950 | P3 | CP5 | 1–5 | station | snow; always in chains | wheels (separate parts, nothing moves them yet) | kit, own shape | 60,000 | M | made (#2147), not yet judged by the owner |
| Horse sledge | **P** | 1950 | P3 | CP5 | 1–5 | station | — | — | buy | 12,000 | M | none: it needs an animated horse |

No vehicle copies a real maker's body or badge: those shapes are protected ([D-009](../VISION.md#d-009) leaves licensed branding
undecided), so each needs an invented body in period proportions.

## Vegetation and rocks

Forest placement and its levels of detail are #1734's, the seasonal look #1736's; the models are this catalogue's.

| Asset | Basis | From | Prio | Needed by | Count | Distance | Variants | Animation | Source | Budget | Effort | State |
|---|---|---:|---|---|---:|---|---|---|---|---:|---|---|
| Spruce, larch, stone pine (3 each) | [distant forest](../../../../docs/guides/terrain-at-scale.md#forest-at-strategy-distance) | 1950 | P0 | CP3 | 100,000s | station | snow-laden; larch gold and bare | wind | CC0 scan reduced, or buy | 6,000 + impostor | L | below bar (one of each, no snow) |
| Young trees and forest edge (3) | same | 1950 | P1 | CP5 | 10,000s | station | snow | wind | as above | 2,500 | M | none |
| Mountain pine scrub (2) | tree line, **P** | 1950 | P1 | CP5 | 10,000s | station | snow-covered humps | — | CC0 or buy | 2,000 | M | none |
| Stumps, felled trunks, log piles | trails cut through forest, #1742 | 1950 | P1 | CP3 | 100s | close | snow | — | CC0 (Poly Haven `tree_stump_01`, `tree_stump_02`) | 1,500 | S | none |
| Alpine meadow: grass, flowers, rust-leaved alpenrose | [U-01](../experience/art-direction.md#u-01), a full year | 1950 | P1 | CP5 | 10,000s | close | summer, autumn | wind | CC0 or buy | 300 | M | none |
| Boulders (5) and scree (2) | **P** | 1950 | P0 | CP3 | 1,000s | close | snow-capped | — | CC0 (Poly Haven `boulder_01`, `rock_moss_set_01/02`) | 1,500 | M | none |
| Outcrops and cliff pieces (3) | steep ground the 30 m elevation data cannot show, **P** | 1950 | P1 | CP5 | 100s | station | snow ledges | — | CC0 | 6,000 | M | none |
| Dry-stone walls, pasture fences | **P** | 1950 | P2 | CP5 | 100s of metres | station | snow | — | kit | 600 per 3 m | S | none |

## People

Made by [#1748](https://github.com/drsnuggles8/OloEngineBase/issues/1748) (character and clips); who is drawn is #1863's. The rows
say what the slice needs from them. Budgets are LOD 0 triangles for the body with its skis; crowd tiers come on top.

| Asset | Basis | From | Prio | Needed by | Count | Distance | Variants | Animation | Source | Budget | State |
|---|---|---:|---|---|---:|---|---|---|---|---:|---|
| Day skiers, women and men (6 outfits) | [U-15](../experience/art-direction.md#u-15) | 1950 | P0 | CP1 | 20,000 | close | 5+ colours; 1950s wool and gabardine, a sleeker 1960s cut | straight run, snowplough, parallel turn, carve, fall, get up, queue, ride chair and T-bar, walk in boots (#1748's list) | kit: [`Models/People`](../../Assets/Models/People/README.md), body from MakeHuman's CC0 data | 9,000 + crowd tiers | all six in the game since 2026-12-24; all of these clips exist |
| Lift attendant, patroller, instructor, groomer crew | #1750, #1857, #1859, #1738 | 1950; crew 1952 | P1 | CP2 attendant, CP4, CP5 instructor | 20–80 | close | winter, rain cape | the skier's; plus help a guest on, stop signal, pull the rescue sled, show an exercise, pull the roller | kit: the skier's body and rig, new clothes and clips | 9,000 | the lift attendant is made and waits for the owner's word; the others follow it |
| Seated and standing visitors on foot | restaurant terrace, **P** | 1950 | P1 | CP2 | 50–200 | close | sun, winter coat | sit, eat and drink, talk, stand, walk in shoes | kit: as above, without skis | 6,000 | none |
| Children | **P** | 1950 | P2 | CP5 | 1,000s | station | 3 outfits | the skier's clips fitted to a shorter body; sledding | kit: as above, own proportions | 6,000 | none |

**Where the people come from.** #1748 took the proposed way: one base body per sex from MakeHuman's data, whose licence
is CC0 ([notice](../../Assets/Models/People/NOTICE.txt)), dressed in clothes KESTREL's own generators cut, drape and paint, on the
unchanged 22-joint rig, so every clip still plays. `Assets/Models/People/build_people.py` makes them;
`Assets/Models/Skier` stays the source of the clips. Buying characters has the same problem as buying anything else here:
[they could not be committed](#sources-and-what-they-cost).

## Not models

| Need | Owner | Note |
|---|---|---|
| Avalanche slide, powder cloud, debris | #1858 | effects |
| Snow-gun plume, chimney smoke, breath | **P** | particle presets; none planned in an issue yet |
| Haul rope, telephone wires | #1744 | drawn by code; the TrimLift sheet has a rope strip for them |

## How far the existing models are

Judged on 2026-12-22 against the [eight tests](asset-quality-standard.md#the-eight-tests), from close previews of every model.
All of them pass the validator; that is a different question. Part 2 of #2147 replaces them one group at a time.

| Model (#1930) | Distance from the bar | Why |
|---|---|---|
| Hut | replaced | New at the bar (#2147 part 2). |
| Restaurant | replaced | New at the bar (#2147 part 2). |
| Ski school | replaced | New at the bar (#2147 part 2). |
| First-aid hut | replaced | New at the bar (#2147 part 2). |
| Parking | replaced | New at the bar (#2147 part 2). Its vehicles are made and in no scene yet. |
| Ticket office | replaced | Now a reference. |
| Single chair | replaced | Now a reference. The old chair's pole went through the rider's place. |
| Double chair, T-bar | replaced | Towers and carriers come from the lift kit (#2150), the stations are new (#2147 part 2). |
| Rope tow | replaced | New at the bar (#2147 part 2). The game still draws the handle as three boxes. |
| Conifers | far | One of each species, no snow. Good enough at 250 m, not at 50 m. |
| Skier | replaced | A jointed mannequin; faceless, no folds, no hair or gloves. Its successors in `Models/People` (#1748) took its place in the crowd. |

Beyond the models, one thing in the game itself keeps lifts from looking finished (#1744): towers and chairs have no
levels of detail and cast no shadows. The stations are drawn with their models since #2175.

## Sources and what they cost

**This repository is public.** Anything committed here is redistributed to everyone, so a file may be stored here only
if its licence allows passing it on by itself. That decides most of the table:

| Source | Licence | May be committed here? | Price | Good for |
|---|---|---|---|---|
| Our kits and generators | KESTREL's own | yes | session time | buildings, lifts, machines, furniture, props |
| [Poly Haven](https://polyhaven.com/license) scans and models | CC0 1.0 | yes | 0 | every surface; stumps, boulders, moss rocks, crates, barrels, a picnic table |
| [ambientCG](https://docs.ambientcg.com/license/) surfaces | CC0 1.0 | yes | 0 | surfaces Poly Haven lacks |
| [Quixel Megascans on Fab](https://www.cgchannel.com/?p=179945) | [Fab Standard](https://dev.epicgames.com/documentation/en-us/fab/licenses-and-pricing-in-fab): in a product yes, standalone redistribution no | **no** | reported free since 12 November 2026 | rocks, meadow plants, trees |
| CGTrader, TurboSquid, Fab sellers | royalty-free, in a product only; many vintage models are "editorial use only", which rules a game out | **no** | see below | vehicles, trees |
| Own photogrammetry | ours | yes | a day in the mountains and a camera | the rocks, walls and barns of the real valley |

Candidates found on 2026-12-22, **not bought**; prices as listed or as a search result reported them, licence to be read
on the listing before any purchase:

| For | Candidate | Listed price | Catch |
|---|---|---:|---|
| Post coach | [vintage bus pack](https://www.cgtrader.com/3d-models/vehicle/bus/vintage-bus-d-model-pack) (three detail levels) | $60 | not an Alpine coach; no 1950s post bus turned up |
| Post coach | [Saurer C type of 1934](https://cgtrader.com/3d-models/vehicle/bus/saurer-autobus-1930s) | not shown | a real maker's vehicle |
| Cars | [five classic cars](https://www.cgtrader.com/3d-models/car/antique-car/5-in-1-classic-cars-collection-game-ready-3d-models) | $7 | quality and brands to be checked |
| Cars | [generic 1950s car](https://www.cgtrader.com/3d-models/vehicle/other/saturn-1950s-car) | not shown | 57,000 polygons, needs reduction |
| Groomer | [generic snowcat](https://www.cgtrader.com/3d-models/vehicle/industrial-vehicle/snowy-snowcat-generic) | $15 to $179 for this kind | all found are modern shapes; build our own |

**Decisions for the owner:**

1. **Where licensed files live.** Buying anything, or using Megascans, needs a private place for the files (a private
   repository or storage the build reads) and a build that says clearly when they are missing. Without that, the slice
   stays on our kits plus CC0. Recommendation: stay on kits plus CC0 through CP3, and decide when trees and vehicles are due.
2. **Vehicles: buy or build.** Recommendation: build invented bodies from a small vehicle kit; nothing found fits the
   period, the region and a public repository.
3. **Trees.** The Poly Haven spruce and pine scans hold 8 to 17 million triangles and would need heavy reduction.
   Recommendation: a tree generator with scanned bark and needle photographs, tried on one spruce first.

## Effort

Measured while making the three references on 2026-12-22, as the wall clock of one agent session (Opus 5.6), without
the waits for the build queue and the GPU. No person's modelling time went into them; a human artist's hours would be a
different number, and this page has none.

| Made | Session time | What it bought |
|---|---:|---|
| Foundations: finding and checking photographs and scans, the eight material sets, the builder's trim sheets, preview | about 35 min | used by every later asset; not paid again |
| Ticket office, plain and snow, with the Alpine kit | about 17 min | most of the kit for every other building |
| Single chairlift, four parts, with the lift kit | about 12 min | most of the kit for the double chair and the T-bar |
| Ski rack, with the ski kit | about 6 min | the skis and poles for other props |

Three assets are a small sample, all made while the maker had the whole problem in mind. The estimate below therefore
does not multiply those minutes. It allows for writing, validating, capturing on both backends, looking, and **one round
of the owner's corrections** per asset:

| Size | Meaning | Allowed per row | Rows left before part 2 | of them P0 and P1 |
|---|---|---:|---:|---:|
| S | reuses kit parts, one new idea | 20 min | 35 | 22 |
| M | a new building or machine from the kits | 45 min | 18 | 12 |
| L | new technique, or several models in one row | 90 min | 5 | 5 |
| **Total** | | | **about 33 h** | **about 24 h** |

This is session time, not calendar time: each batch also waits for a GPU slot and for the owner's eye. Not included: people
(#1748), anything bought, and the risk in the two rows without a proven method, trees and tracked vehicles, which could
each take several times their allowance. Re-measure after the first batch and replace these figures.
