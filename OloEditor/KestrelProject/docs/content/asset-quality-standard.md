# Asset quality standard: what "final quality" means

Status: first version, 2026-12-22 (#2147 part 1). **Proposed**: the owner approves it together with the three
reference assets; until then nothing else is produced. It serves [U-01](../experience/art-direction.md#u-01) (photoreal,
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
2. **It is built, not extruded.** Parts exist because something holds something: rafters under the boarding, a sill
   under the window, bolts at a base plate, a grip on the rope. Openings have depth; a wall is never a flat
   picture of a wall.
3. **Edges catch light.** Everything a hand could touch has a chamfer with rounded shading (`Builder(finish=True)`).
   No knife edges, no silhouette with visible facets at the asset's nearest distance.
4. **Surfaces are real ones.** Colour, roughness and relief come from scans or from a hand-made equal, at about
   350 pixels per metre or better. Nothing repeats visibly: boards, shingles and stones differ from
   their neighbours, and no stain appears twice in one view.
5. **It has weathered where weather reaches.** Dirt at the foot, drips under the eave, silvered boards on top,
   worn edges, rust at bolts. Never an even layer of noise, and never the same wear on sheltered and exposed parts.
6. **It has been used.** One or two signs of people: a bench, firewood, a notice, slack in a strap. Not clutter.
7. **Snow lies, it does not coat.** On outdoor assets the snow variant has thickness, round edges and a reason for
   its shape: it stays on roofs, sills and rails, melts at the chimney, drifts against walls.
8. **It still reads from the lift.** At 50 m the silhouette and two or three tones say what it is; at 250 m it is
   not noise. No level of detail pops or changes the asset's colour.

Also fixed for every asset: 1950 to about 1965 only (no cross-head screws, no plastic, no reflective film); no real
maker's name, badge, protected body shape or emblem; lettering is generated, in German as a valley there would have it
(**P**: the owner decides whether signs are ever translated); no prices or other tunable numbers painted into a texture.

## Budgets

LOD 0 triangles, texture memory and LOD levels per kind, in
[ArtPipeline.yaml](../../Tools/ArtPipeline/ArtPipeline.yaml). Re-checked against the three references on 2026-12-22:

| Kind | Triangles | Reference uses | Maps | Reference uses | LOD levels | Change from #1930 |
|---|---:|---:|---:|---:|---:|---|
| Building | 40,000 | 28,056; snow 32,650 | 24 MiB | 20; snow 21 MiB | 3 (has 5) | triangles 30,000 → 40,000 for the snow variant; maps 40 → 24 MiB |
| LiftStation | 24,000 | 14,764 and 12,174 | 24 MiB | 20 MiB | 3 (has 4) | maps 40 → 24 MiB |
| LiftTower | 12,000 | 8,694 | 12 MiB | 4 MiB | 3 (has 6) | none; one trim sheet is the new norm |
| LiftCarrier | 3,000 | 1,752 | 12 MiB | 4 MiB | 2 (has 4) | none |
| Prop | 15,000 | 13,288 | 8 MiB | 4 MiB | 3 (has 6) | new; a rack full of skis is the ceiling, most props stay under 2,000 |
| Character | 9,000 | — | 4 MiB | — | 3 | none (#1748) |

**Texture memory is shared.** All eight scan-based sets together take 29 MiB, however many assets use them. A new
asset that needs a new set has to say why the existing ones will not do.

**Triangles at the planned counts** (all instances in view, before culling, from the validator's LOD chains):

| Asset | Count | All at LOD 0 | All at LOD 1 | All at LOD 2 | Note |
|---|---:|---:|---:|---:|---|
| Ticket office | 40 | 1.12 M | 0.54 M | 0.20 M | the stress scene's 40 buildings |
| Tower | 190 | 1.65 M | 0.86 M | 0.49 M | **the game draws all of them at LOD 0** |
| Chair | 800 | 1.40 M | 0.70 M | 0.39 M | **the game draws all of them at LOD 0** |
| Valley station | 10 | 0.15 M | 0.08 M | 0.03 M | one per lift |
| Top station | 10 | 0.12 M | 0.05 M | 0.03 M | one per lift |
| Ski rack | 60 | 0.80 M | 0.40 M | 0.22 M | |

The lift renderer batches towers and chairs as one mesh without levels of detail or shadows
(`Source/Kestrel/Presentation/LiftVisuals.cpp`), so for lifts the LOD 0 column is what the card draws. Giving those
batches the LOD chain the models already have would cut about 3 million triangles in the busiest view to under one.
That is #1744's to decide; until then the tower and carrier budgets are not raised.

**GPU time on the target class** (the [frame budget](../../../../docs/analysis/kestrel-performance-budget.md) allows 1.5 ms for
lifts and 1.0 ms for buildings): `KestrelArtCost.ReferenceAssetCost` measures each reference at the counts above, on
its own and beside the older hut. Result on the RX 5600 XT: **owed** — the runner builds a pushed branch, so it runs
when this one is.

## Making an asset to this standard

1. Collect photographs. Store one only if its licence is on the allowlist; otherwise link it.
2. Use the kits: `kestrel_alpine_kit.py` (buildings), `kestrel_lift_kit.py` (lifts), `kestrel_ski_kit.py` (skis). Extend a
   kit rather than writing a part twice.
3. Use the scan-based sets and trim sheets (`kestrel_scans.TRIMS`). Lift parts use one sheet, so they draw as one batch.
4. Iterate with `preview.py --shot=...` in Blender, against the photograph, until the eight tests pass.
5. Write the spec with two or three `CloseUps`, validate, and make the contact sheet with
   `contact_sheet.py --capture`. The sheet, on both backends, is what gets approved.
