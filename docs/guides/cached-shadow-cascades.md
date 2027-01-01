# Cached shadow cascades

The directional cascaded shadow map (CSM) keeps the depth of its **static** casters in a private
layer per cascade and redraws that layer only when it is invalid (#2091). Each frame the cascade
copies the layer back over the texels last frame's **moving** casters drew, and draws the moving
casters on top. Receivers sample the live cascades exactly as before. This does not apply while the
Virtual Shadow Map owns the sun: the VSM has its own page cache.

Code: `Renderer/Shadow/CascadeShadowCache.h` (settings, the stable matrix, the bookkeeping),
`ShadowMap::ComputeCSMCascades` (the matrices), `ShadowRenderPass` (`ClassifyCascadeCasters`,
`PrepareCachedCascades`, `FinishCachedCascades`).

## What is cached

`ShadowSettings::CascadeCache` (engine defaults; no scene or project field):

| field | default | meaning |
|---|---|---|
| `Enabled` | true | off is the pre-#2091 path, matrices included |
| `FirstCachedCascade` | 1 | cascades `[first, 4)` are cached; cascade 0, the near and most dynamic one, is redrawn as before |
| `SunAngleThresholdDegrees` | 0.1 | how far the sun moves before the cached cascades follow it |
| `SnapTexels` | 16 | the light-space grid the cached cascades' centre is quantised to |
| `StaticAfterFrames` | 100 | a mesh caster unchanged this many frames running joins the static layer |
| `RefreshPeriodFrames` | 0 | redraw one cached cascade every N frames even without an invalidation (0: off) |
| `FarCascadeUpdatePeriod` | 1 | draw the last cascade's moving casters every N frames only (1: every frame) |

Memory: one DEPTH32F layer per cached cascade at the CSM resolution, owned by `ShadowMap` and listed
in the renderer memory report as *Directional CSM static cache*: 4 MiB per layer at 1024, 16 MiB at
2048, 64 MiB at 4096. It is released while the VSM owns the sun, while shadows are off or no light
requests them, and when no cascade is cached. A failed allocation logs an error once; that frame
draws every cascade uncached, and later frames retry with a doubling pause (1, 2, 4 ... frames, at
most 1024), so the texture's own error line does not repeat every frame. A new size retries at once.

## Stable matrices

An uncached cascade's matrix changes every frame the camera moves or turns: its depth range follows
the rotated frustum corners and its centre is re-snapped one texel at a time. A cached cascade is
built from inputs that change only on purpose:

- a **latched** sun direction, re-latched when the live sun leaves a `SunAngleThresholdDegrees` cone
  around it (0.1 degrees moves a 30 m caster's shadow by 5 cm);
- the camera position **quantised** in light space, on all three axes, to `SnapTexels` texels. The
  cell is kept until the camera is 0.75 cells from its centre, so a camera resting on a boundary
  does not flip between two cells;
- a cover radius with **hysteresis**: it grows at once with 1 % headroom and shrinks only below
  90 %, so float noise in the frustum corners cannot flip it;
- a depth range taken from the cover sphere plus the 200 m caster padding. Terrain further toward the
  light than that is pressed onto the near plane instead of clipped
  ([why](../agent-rules/cascades-keep-a-mountain-beyond-their-depth-range.md)).

The half-extent is padded by 0.75 cells for the camera's offset, which costs
`1.5 * SnapTexels / resolution` of resolution (2.3 % at 1024). Any bitwise change of the matrix
redraws the cascade: a sun step, a camera move of one cell, a changed FOV, near or far plane,
`MaxShadowDistance` or resolution.

## Static or moving

| caster family | static when | otherwise |
|---|---|---|
| mesh | a cached cascade draws it, its geometry, index range, two-sidedness, cached cascades of its mask (#2086) and transform have been submitted `StaticAfterFrames` frames running, and no morph target set deforms it (the morph pass rewrites its vertex buffer under the same identity) | drawn every frame |
| skinned, groom | never | drawn every frame. A skinned caster's bounds hold its posed mesh, not its rest pose (`SkinnedPoseBounds`: the rest box under every bone of the palette), so the texels a restore copies back cover every pose it drew. A mesh a morph target set deforms pads its rest box by the set's `GetMaxDisplacement` first (`MorphPaddedBounds`), rigid ones too |
| crowd (#2085) | never | drawn every frame with the moving casters; the static rebuild culls none of it. Its guests' envelope, under the crowd's cascade mask, joins the texels a restore copies back |
| terrain, voxel | not deforming by the VSM family rule (snow accumulation on, no bounds, an unversioned instanced voxel mesh) | drawn every frame |
| foliage | the cascade's texel is at least the layer's declared wind displacement (plus the interaction push while an influence is live), the #1580 bound applied per cascade | drawn every frame in the finer cascades |
| virtual geometry | always | — |

A mesh with a generated LOD chain is one caster per level its cascades use (#2196,
[pixel-error-mesh-lod-details.md §9](../agent-rules/pixel-error-mesh-lod-details.md#9-shadow-casters)).
The level follows from the cascade's texel size, so it changes only in a frame in which a cascade changes size:
a zoom, a new shadow distance, or a height step of an authored first cascade (#2215). A static mesh that
changes its level in that frame stays static, and the cached cascades it meets are redrawn once, in that frame.

A moved mesh caster is a new identity, so it draws with the moving casters until it has rested
`StaticAfterFrames` frames. The one exception is a frame in which a cached cascade changes size: a caster new in exactly
the bounds of a static one counts as its other level and is static at once, even if it is another mesh. Changing `StaticAfterFrames` forgets every caster's age and redraws
every static layer: the old ages counted towards the old threshold.

## What redraws a static layer

1. The cascade's matrix changed (above), or the render origin moved, or a depth program a static
   layer draws with was hot-reloaded (mesh, voxel, terrain, foliage and its impostors, virtual
   geometry), or a cull kernel that picks what it draws (the virtual-geometry cluster cull, the
   foliage view cull). A reload keeps the program's identity, so the pass compares each one's
   `GetReloadRevision` (`Shader` and `ComputeShader`) with the one it last saw; a failed reload
   keeps the old program and its revision, and the layers stay.
2. The cascade or the cache texture was recreated, or the cascade was not drawn cached last frame
   (the VSM had the sun, shadows were off, the cascade was skipped), or the frame sequence restarted
   (`Renderer3D::ResetFrameSequences`). A restart also forgets the matrices' hysteresis (latched
   sun, cells, cover radii; `ShadowMap::ResetCachedCascadeState`) and the caster ages and sets the
   static/moving split is made from (`DropCascadeCache`): a static layer holds its foliage
   at the wind time of the frame that drew it, and a kept cell or radius is chosen by the cameras
   before the restart, so either would make the frames after it depend on what ran before it.
3. A static-set change whose box meets the cascade: a mesh caster joining or leaving the static set
   (moved, removed); a terrain, voxel or virtual-geometry revision, bounds, arrival or departure.
   A terrain box meets the cascade from any distance toward the light.
   Unknown bounds redraw every cascade. A terrain or voxel caster's revision also covers what its
   draw reads (the VAO, the index and instance counts, a terrain patch's vertex count), so a
   producer that changes those without bumping its own revision still redraws: the marching-cubes
   mesher submits revision 0, and a terrain chunk keeps its key across a LOD switch. A
   virtual-geometry page upload or eviction redraws every cascade a virtual caster meets, because
   the static layer holds the cut that was resident when it was drawn. A virtual instance whose
   effective LOD error threshold changed (`ShadowCasterBounds::CutRevision`) counts as moved, for
   the VSM too: the shadow cull picks another cut. A skinned virtual instance
   whose bone palette changed, or whose skeleton has no bone history (created, swapped or reset in
   place: the scene then submits no previous palette), counts as moved (`FrameInstance::PoseMoved`),
   as it does for the VSM: its padded bounds can stay bit-identical while a bone swings.
4. The static foliage's signature changed: a renderer's shadow revision (regeneration, edited layer,
   removed plants), a shadow cull slot's overflow the readback reported (#1581; each new or raised
   one, also while another slot's grow still waits: the redraw is the shadow cull that applies the
   grow), or one of the main view's eyes moved: the culling
   eye picks the density fades and impostor hand-overs, and the depth draw faces the cards and
   blends mesh coverage from the drawing eye and its previous position. The two differ while
   culling is frozen. The VSM's foliage refresh watches the same three.
5. `RefreshPeriodFrames`, when set.
6. Its last rebuild was not recorded completely: the cascade's depth layer could not be selected
   as the target (`Framebuffer::AttachDepthTextureArrayLayer` returned false: a failed Vulkan
   attachment view, an incomplete GL framebuffer), or the backend threw recorded work away during
   the rebuild region (`RenderCommand::GetRecordingFaultCount` rose: a draw or compute dispatch
   Vulkan dropped, for example because its pipeline failed or its index buffer was missing, or an
   item whose secondary command buffer could not be completed). That frame
   the cascade draws every caster uncached and stores nothing, so no unwritten layer is ever reused
   (`RebuildFailedMask` in the stats). A fault is not attributed to an item, so it loses every
   rebuild of that region.
7. Its moving casters were not recorded completely in the main region, by the same two tests or
   because a crowd with guests could not be culled (`MovingLostMask`). The restore had already removed last frame's moving casters, so the cascade
   is invalidated and rebuilt on the next frame, even a `FarCascadeUpdatePeriod` hold frame.

The same rule holds outside the cache: a view whose target was not selected records nothing, counts
no draws in the profiler or the groom tally, and gets no opaque copy. When a view's target was not
selected in the groom split's opaque half, the split publishes no opaque copy for that frame, and
the grooms use the light-exit receiver instead. A failure in the grooms-only half leaves the copy
valid: the opaque casters were drawn and copied before it.

Piste clearing, building placement and forest transactions reach rule 3 or 4 through the revisions
and caster lists they already change. No separate invalidation call exists.

## Levers and evidence

- `OLO_CSM_STATIC_CACHE=0|1` forces the cache off (the old path) or on.
- `OLO_CSM_STATIC_CACHE_REBUILD_EVERY_FRAME=1` keeps the stable matrices and the split but redraws
  every static layer every frame: the A/B control. A steady frame must be byte-identical to the
  cached one.
- `OLO_FAULT_CSM_STATIC_CACHE_NO_INVALIDATION=1` ignores static edits: the negative control.
- `OLO_FAULT_CSM_STATIC_REBUILD_TARGET_LOST=1` makes every static-layer rebuild draw nothing and
  report its target lost, as a failed attachment view does (rule 6).
- `OLO_FAULT_CSM_MOVING_TARGET_LOST=1` does the same to every cached cascade's moving half in the
  main region (rule 7).
- `Renderer3D::GetCascadeCacheStats()` reports, for the last frame, how many cached cascades were
  rebuilt (and why), restored, reused or held, the texels copied, the static and moving mesh
  casters, the cascades reused whole while still (`StillReusedMask`), and the rebuilds and moving
  halves that lost recorded work.
- GPU brackets: `ShadowPass/Csm/StaticRebuild` (the redrawn static layers, caster classes nested),
  `ShadowPass/Csm/CacheCopy`, and in the main region `ShadowPass/Csm/<Class>/Cascade0..3` per
  cascade (`FoliageCasters`, `TerrainCasters`, `MeshCasters`, etc.). With the cache on,
  `ShadowPass/Csm/<Class>` counts only the moving casters and the uncached cascade.
- Still frames: when a cascade's matrix, render origin, programs, meshes, static families, foliage
  revisions, eyes, wind time, and wind parameters are unchanged from the previous frame and no
  skinned, crowd, groom, deforming, or interaction caster is active in it, its live depth layer is
  reused whole (cascade 0 included) with no clear, copy, or foliage cull. Cached cascades keep
  their dirty rect so unpausing restores underneath the last active frame's moving casters.
  A layer drawn while such a caster was in the cascade is never reused: none of them is in a
  signature, so a guest who leaves a still picture would leave the shadow behind.
- Visible-slice culling: for uncached cascades and dynamic halves (`All` / `DynamicOnly`, never
  `StaticOnly` static cache rebuilds), `CascadeLayout::BuildVisibleCascadeCullVP` tightens the
  culling frustum to the light-space XY footprint of the camera's sub-frustum slice. Light-space Z
  stays open, so off-screen casters toward the sun still cast into the view.
  - The slice starts at `kVisibleSliceNear` (0.89) of the previous split: `PBRCommon.glsl` blends
    into the next cascade over the last 10 % of a split, so 0.95 loses shadows in half that band.
  - It ends at the cascade's own split, beyond which no surface is shadowed. The fog's light shafts
    sample the last cascade further out, so with them on its slice ends where the froxel volume does
    (`Renderer3D::GetLightShaftReach`).
  - `ReceiverPadTexels` widens the footprint by the filter's reach and the normal bias.
  - The moving half of a cached cascade is scissored to the rect `DynamicTexelRect` gives, and the
    next frame restores exactly that rect. So no caster leaves depth outside it, whatever its bounds
    say and whether or not its GPU cull ran. The rect holds the whole box of every caster the CPU
    culls (a mesh is drawn whole when its box touches the footprint), and plants and guests only up
    to the footprint's edge, because nothing in the picture samples beyond it.
  - It is off while culling is frozen, with `OLO_SHADOW_SAVINGS=0`, and while something samples the
    cascades outside the view: a DDGI volume or a planar mirror
    (`Renderer3D::HasOffscreenShadowReceivers`).
- `OLO_SHADOW_SAVINGS=0` turns off the reuse of still frames and the visible slice. It still reads the
  static layers, so it is no full redraw: that is `OLO_CSM_STATIC_CACHE_REBUILD_EVERY_FRAME=1`.
- A picture comparison needs a mocked clock (`Time::SetMockTime`): `TimeOfDaySky` paints its next
  picture by real time, so the light of a paused scene changes some frames after a step.
- Tests: `CascadeShadowCacheTest` (the matrices and the bookkeeping),
  `CachedShadowCascadeEvidenceTest` (cached against rebuild-every-frame, byte for byte, on every
  path and both backends, with the negative control; a moving caster that leaves a still picture;
  one that reached over the edge of the visible slice, guests, and plants drawn without a GPU cull,
  each gone before a turn of the camera), and
  `VulkanPassSuite.ACachedCascadeRestoresItsStaticLayerUnderTheMovingCasters`. No test covers the
  light shaft of a caster beyond the last split.

## Limits

- A static layer is redrawn whole; an edit in one corner costs a full cascade redraw.
- Foliage wind is frozen in a cascade where the foliage is static. The displacement bound keeps
  that under one texel.
- While the camera moves, the cascades holding static foliage are redrawn every frame, because the
  foliage's distance LOD follows the eye. A steady camera is fully cached once virtual-geometry
  streaming settles: every page upload or eviction redraws the cascades holding virtual casters,
  whether the camera moves or not.
- A held cascade (`FarCascadeUpdatePeriod`) keeps its moving casters up to N-1 frames late. No
  cascade is held while the groom split (#1533) runs: the split marks the array's opaque copy
  written, and a held cascade's opaque texels were not copied that frame.
