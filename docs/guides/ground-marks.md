# Ground marks

A ground mark is a band along a line, or a round spot, drawn on the ground: a piste, a planned road, a
handle to drag. KESTREL marks its built pistes and draws its piste tool with them. The engine part is
`OloEngine/src/OloEngine/Terrain/GroundMark.h`, the C# part `OloEngine.GroundMark`.

Use a [terrain data overlay](terrain-data-overlay.md) for a value per patch of the whole terrain. Use a
ground mark for one crisp shape that may change every frame.

## The pieces

| Step | API | What it does |
| --- | --- | --- |
| Bake a band | `BakeGroundBand(line, neighbours, style, blend, start)` | An image of the band along `line`, turned along it, with round ends: fill, a line along both edges (dashed if asked), lanes, arrow heads |
| Bake a spot | `BakeGroundDisc(style, blend)` | A round spot of radius 1, scaled by its placement |
| Upload | `CreateGroundMarkTexture(image, reason)` | Null, with the reason, when it fails. Not a scene change |
| Place | `PlacementOf(image, low, high, blend, order)`, `SetGroundMark(scene, id, texture, placement)` | Creates or changes the mark with that ID. A null texture keeps the image, so a spot can follow the pointer for the cost of a transform. A structural scene change |
| Fade | `SetGroundMarkOpacity(scene, id, opacity)` | 0 draws nothing and costs no draw |
| From a script | `Scene::ScriptSetGroundMark`, `ScriptDestroyEntity` | Applied at the next structural drain |

**From C#**, a `GroundMark` object is one mark: `DrawBand(line, first, last, style, start, low, high)`,
`DrawDisc(centre, radius, style)`, `Hide()`. Positions are in the scene's coordinates.

## Rules

- **Cut a long line into pieces, one mark each.** Moving one point then redraws the pieces beside it
  and no other. Give every piece its neighbours: the edge lines follow the outline of all of
  them together, and `OwnsSharedGround` says which one paints ground that two of them cover, so no place is
  painted twice. The C# call does this for the pieces of one line. Junctions work the same way.
- **Lanes run on across the pieces too**, for the same reason: near a join they keep their distance from the nearest
  centre line, and at a free end they run straight out.
- **Open the lines where the band leads into something**, with a `GroundBandOpening` at that place: a free end closes in
  a half circle, which reads as a painted ring round a lift's station. KESTREL opens a run at every station it
  begins or ends at.
- **Choose the blend by who owns the picture.** `Paint` lies over the lit picture and is not lit: right for a
  tool, wrong for the world, because it glows at night. `Dye` tints the ground, which keeps its own light
  and shadow: right for a mark that belongs to the world. A dye can only darken.
- **Order decides what lies on top**, from 0 to 255. Marks are drawn after every other decal. The distance
  to two projection boxes does not say which picture is above the other, so the renderer does not use it.
- **Fade by the camera's distance with two or three marks of the same line**, each with its own line
  width and detail, rather than baking again while the player zooms.

## How it draws

A mark is a transparent projected decal on a runtime-owned entity, so it lies on terrain at any level of
detail and on displaced snow, and a save never contains it. It covers only pixels in which the terrain under its
middle is what one sees, so people, vehicles, stations and trees that stand in its box keep their own colours: the
decal pass compares the entity IDs of the picture, copied before the first decal in a frame that has such a mark
(`Renderer3D::SetDecalReceiver`). Trees are layers of the terrain's own entity, so they write an ID of their own
(`Renderer/PlantEntityID.h`, #2282). Its pixels keep the terrain's entity ID, so a click on a mark selects the terrain. A mark over no terrain covers whatever faces up in its box and has its own ID. It works in Forward, Forward+ and Deferred, on both backends.

`Dye` uses the blend `source * target + target * (1 - alpha)` with a premultiplied image and masks the
scene target's velocity and skin lanes. Weighted-blended transparency (`RendererSettings::OITEnabled`, off by
default) cannot tint, so there a dyed mark is composited as a dark paint.

The image has `Texel` metres a pixel, coarser when a side would pass 4,096 pixels or the whole four
million. A 300 m piece of a 24 m band at 0.25 m is about 1,200 by 100 pixels: half a megabyte.

## Evidence

- `GroundMark.*` (L1): fill, lines and round ends in place on a slanted band; the pieces of one line and the arms
  of a junction give the picture of the whole; limits and bad input.
- `AllPaths/GroundMarkEvidence.*` (L8, both backends): place, blend against a dimmed sun, order, fading,
  the script route, the entity ID under a mark.
- `ChannelMaskTest.ADyeTintsSceneColourAndNothingElse`: the blend state.
