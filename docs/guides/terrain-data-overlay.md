# Terrain data overlay

A terrain data overlay shows one value per patch of ground on the whole terrain: slope bands, run
grades, snow depth, avalanche danger, guest density. The engine part is
`OloEngine/src/OloEngine/Terrain/TerrainDataOverlay.h`. The game computes the field from its own
authoritative state, and the layer draws it with a legend. KESTREL's slope and run-difficulty overlays
are the first users ([kestrel-game-ui.md](kestrel-game-ui.md#build-menu-and-map-overlays)).

## The pieces

| Step | API | What it does |
| --- | --- | --- |
| Field | `TerrainOverlayField` | One class index per cell over the terrain's `[0, 1]²` UV square, row-major. Row 0 lies along the terrain's local z = 0 edge and column 0 along x = 0. `kTerrainOverlayNoData` (255) leaves a cell uncovered |
| Scalar to classes | `ClassifyScalarField(width, height, values, upperBounds)` | Bands a scalar field. A value at or below `upperBounds[i]` is class `i`, a value above every bound is the last class, and a non-finite value is no data. The bounds must be finite and ascending |
| Shapes to classes | `PaintStrip(field, from, to, fromHalfWidth, toHalfWidth, class, cellToMetric)` | Paints a tapered strip in cell coordinates, for a run's corridor between two samples. Widths and distances are measured through `cellToMetric`, the map from a cell offset into the widths' unit (world metres, say), so a field whose cells are not square in the world still paints the true width; the identity measures in cells. A later strip paints over an earlier one, so paint the most important class last. False for a singular metric or bad input |
| Legend | `TerrainOverlayLegend`, `TerrainOverlayClass` | A label, a colour and a `TerrainOverlayPattern` per class. `DescribePattern` names the pattern for the legend ("diagonal stripes") |
| Image | `BakeTerrainOverlay(field, legend, settings)` | RGBA8 sRGB. Each class is filled in its colour and outlined at every class boundary. The low three bits of a covered texel's alpha name its class's pattern; the marks themselves are drawn on screen ([below](#the-patterns)) |
| Crop | `CropTerrainOverlay(field)` | The bake settings of a square window of the whole image around the covered cells, and that window's `TerrainOverlayRegion` on the terrain. `BakeTerrainOverlay(field, legend, crop.Settings)` then gives the texels the whole field's default bake has there, for a field of any shape. The whole image when the field is mostly covered |
| Upload | `CreateTerrainOverlayTexture(image, reason)` | The image as a texture. Null, with the reason, if the image is malformed or the upload failed (`Texture2D::TrySetData`). Not a scene change |
| Draw | `PlaceTerrainOverlay(scene, terrain, texture, presentation)`, `ShowTerrainOverlay(scene, terrain, image, presentation)` (upload then place), `HideTerrainOverlay`, `IsTerrainOverlayShown`, `CanPlaceTerrainOverlay` | Projects the texture over the whole terrain entity. These are structural scene changes: call them outside every registry iteration |
| From a script | `Scene::ScriptSetTerrainOverlay(terrain, texture, presentation)` | Queues the placement (or, with a null texture, the hide) for the scene's next structural drain. A script never changes the registry inline ([script-structural-command-safe-point.md](../agent-rules/script-structural-command-safe-point.md)) |

**From C#**, `OloEngine.TerrainOverlay.Show(terrain, classes, width, height, legend)` crops, bakes and uploads
the field at once and queues its placement. A field that maps a few runs on a mountain costs what the runs
cover, so a game may show it again every few seconds while what it maps moves. Pass the class bytes and a `TerrainOverlayClass` (colour
and pattern) per legend entry. It returns null when queued, or why the field cannot be shown: a malformed
field, a terrain without a usable size, or a failed upload. The overlay appears at the scene's next
structural drain, so `IsShown` turns true from the next update. A caller that must know it was drawn
checks `IsShown` then; KESTREL's `MapOverlayControl` does. `Hide` is queued behind any earlier `Show`.
A native game module computes the field and hands it over through a read-only getter. Its script
bindings never draw. KESTREL does this.

`ResampleScalarField` resamples a coarse scalar grid bilinearly before banding, so band boundaries
follow the data rather than stepping with its cells. KESTREL's slope overlay resamples a 30 m
elevation grid to the bake resolution (2048 across), so a boundary steps by one texel and the
texture's filtering softens it.

**Never colour alone.** Every class has a pattern as well as a colour, and the legend gives each a
label. Give classes that a player must tell apart different patterns. There are seven patterns; a
legend with more classes than that repeats some, so its labels must carry the difference.

## The patterns

The marks are drawn by the decal shader in the pixels of the frame (`include/DecalPattern.glsl`, called by
`Decal.glsl` and `Decal_OIT.glsl`), not baked into the image. A texel of an image over 10 km is 5 m wide, so a
baked dot was a 15 m square every 59 m (#2207). On screen a mark has one size and one spacing at any distance,
on any slope and at any resolution, so patterns stay fine and even and a legend can show the same marks. They
keep to the screen, so the map moves under them.

`TerrainOverlayPresentation::PatternPeriod` is the spacing in pixels of a 1080-line frame (9 by default, 0 for no
marks); it grows with the frame's height and never falls below 5 pixels of the rendered frame. A mark moves its
class's colour 45 % towards black, or towards white on a dark colour. The colour is read from the filtered image,
the pattern from the texel under the fragment. `DecalComponent::m_ClassPatternPeriod` switches this on and is
never saved: only code that baked such an image may set it.

## How it draws

`ShowTerrainOverlay` creates one projected decal (`DecalComponent`) as a child of the terrain entity.
The decal spans the terrain's local `[0, WorldSize]` in x and z, and in y the heights its samples
really span (they may leave `[0, 1]`) times `HeightScale`, plus a margin. A terrain whose GPU heights
are not mirrored yet is read back once; if its range is still unknown, placement is refused. A terrain
with no height data yet (an overlay shown before its first frame) gets a box over `[0, HeightScale]`.
`RefreshTerrainOverlays`, which the scene runs before submitting decals, grows a box about its centre
whenever the terrain's known heights leave it, so later `SetHeights` or arriving data need no new
placement. A terrain of another scene is refused before either scene changes.
It is transparent, so it composites over the lit scene on every rendering path: Forward, Forward+ and
Deferred, in both backends. It is not lit itself, which keeps its colours the same on every path, while
the terrain's shading shows through the uncovered part of each texel. Because it is a child, it follows
the terrain's transform and any floating-origin rebase.

The entity is runtime-owned, so a save never contains it. Show it again after a load if the player had
it on. A second `ShowTerrainOverlay` on the same terrain replaces the image in place.

`TerrainOverlayPresentation`:

- `NormalThreshold`, by default `0.2`, is the decal's `NormalAngleThreshold`. A surface turned more
  than about 78° from vertical (a wall, the side of a building) is not covered. Real slopes are, so the
  steep classes stay visible.
- `HeightMargin` is the extra projection depth above and below the terrain's heights.

The texture is uploaded with `Texture2D::TrySetData`: on OpenGL it fails for a texture whose storage
allocation failed and for a GL error during the upload; on Vulkan, for a failed staging upload.

The decal's silhouette test, which keeps the overlay on a surface edge it cannot measure, compares a
pixel step's depth change along the view ray with its footprint across it, so it works the same with an
orthographic camera.

The decal colours whatever faces up inside its box, not only the terrain: a flat roof takes the class of
the ground under it, while walls are left clear. KESTREL keeps that (its decision D-17, #2008).

Plants are the exception: an overlay leaves out the terrain's foliage, at every distance and on every path. A
crown cannot be judged by the direction of its faces. The shader takes the direction from the depth of a 2x2 pixel
quad, whose four pixels lie on four leaves, so parts of a crown took the overlay and others did not, and
others again with each step of the camera (#2282). The renderer tells plants from ground by their entity ID:
foliage writes `PlantEntityID(terrain)` (`Renderer/PlantEntityID.h`), and `Renderer3D::SetDecalLeavesOutPlants` names the
terrain whose plants a decal leaves out. A ground pixel that shares its quad with a plant skips the direction test and
reads the image's full detail, so no bare rim is left round a trunk (`include/DecalReceiverEntity.glsl`). A frame with an overlay copies
the picture's entity IDs once. Its pixels keep those IDs, so a click selects the ground or roof under the overlay.

- `Brightness` multiplies the image's colour, for a scene whose exposure darkens it.
- `Region` is the part of the terrain the image covers, the whole of it by default: a crop's region.

MSAA and upscaling: the decal reconstructs world position from the scene depth like every decal, so it
follows the decal pass on those paths. The decal projects a texture top-down. `Resolution` is the
side of the whole terrain's image, so a texel covers the terrain's size over `Resolution` of ground. A crop's
image has fewer texels of that same size. KESTREL's slope and snow maps bake 2048² over 10 km, about 5 m per
texel. Its runs and guests are sparse fields of 2.4 m and 4 m cells, baked a texel to a cell around what they cover.

## Evidence

- `DecalPattern.*` (L1) mirrors the shader's marks: each pattern its own, no 16-pixel square without one, the same
  share of the frame at every resolution, `/` rising to the right on both backends.
- `TerrainDataOverlay.*` (L1) pins banding, strips, the bake's colours, pattern codes, outlines and
  orientation, and that a crop's image is the whole field's image at its region.
- `AllPaths/TerrainDataOverlayEvidence.*` (L8) renders it on every path, and
  `DeferredOnly/TerrainDataOverlayMsaaEvidence.*` under Deferred MSAA (the only path with an MSAA
  setting). Run both in the default process and with `--olo-rhi=vulkan`. It checks that each class lands in its quadrant with its pattern, its stripes rising as the legend shows them, and that
  hiding the overlay restores the terrain, and that a cropped picture draws the whole field's frame. A wall shows that the threshold keeps the overlay off
  vertical faces, with threshold 0 as the negative control, from a perspective and from a close
  orthographic camera. Pines keep every pixel of their picture while the camera moves, and the ground beside them takes the
  overlay. Placement refuses another scene's terrain and spans heights beyond `[0, 1]`.
- `KestrelOverlayTreesVisualEvidence.*` (`OLO_KESTREL_OVERLAY_TREES_VISUAL=gl` or `vulkan`, alone in its process) checks
  the same on KESTREL's first slope under all five overlays at 3840x2160.
- `VulkanPassSuite.DecalGBufferModeMatrixMasksItsTargetRenderTargets` pins the decal normal threshold
  at pass level.

```powershell
build-cached\OloEngine\tests\Debug\OloEngine-Tests.exe --gtest_filter=TerrainDataOverlay*:DecalPattern*:AllPaths/TerrainDataOverlayEvidence.*:DeferredOnly/TerrainDataOverlayMsaaEvidence.*
build-cached\OloEngine\tests\Debug\OloEngine-Tests.exe --olo-rhi=vulkan --gtest_filter=AllPaths/TerrainDataOverlayEvidence.*:DeferredOnly/TerrainDataOverlayMsaaEvidence.*
```
