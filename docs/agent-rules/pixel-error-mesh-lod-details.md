# Pixel-error mesh LOD (generation + selection)

> The rules from this guide, without the stories: [pixel-error-mesh-lod.md](pixel-error-mesh-lod.md).

The classic-mesh LOD path: `Renderer/LOD.{h,cpp}` for selection,
`MeshOptimization::BuildAutoLODChain` / `GenerateAutoLODGroup` for generation. From issue #711,
which replaced hand-authored distance thresholds with a generated per-level error measure and a
view-independent screen-size estimate.

Design reference: `Timberdoodle/src/scene/mesh_lod.hpp` (Apache-2.0) — rationale at `:13-41`,
selection at `:45-120`, generation in `src/scene/asset_processor.cpp`.

---

## 1. The projection plane faces the MESH, not the camera — and the wrong one passes every test

`EstimateProjectedPixelSize` takes the camera POSITION, the field of view and the render height.
It never touches the view matrix. That is the entire trick, and it is the one thing here that a
plausible-looking reimplementation gets wrong.

Projecting the AABB through the real view-projection — the obvious implementation — makes the
estimated size depend on **where on screen** the mesh happens to land, because a perspective
projection stretches away from the centre. Then:

- the level flips as the camera merely **sways**, which is exactly the popping the issue removed;
- geometry **off-screen or behind the camera** projects to garbage or to nothing, so shadow casters
  (and any future ray tracing) pick a level from a number that means nothing.

Neither failure shows up in a value test. `SelectLODByPixelError` is a pure function of one float,
so every test that feeds it a pixel size passes identically under both implementations. The tests
that separate them are the invariance ones — `LODGroup.PixelSizeIsInvariantToCameraOrbit` and
`AutoMeshLODScene.LODOrbitDoesNotSwitchLevels` — and they only work because they hold the
camera-to-subject **distance** fixed while changing the direction. An orbit test around a *field*
of subjects does not do that: orbiting genuinely changes each individual member's distance, so it
would fail on a correct implementation. Orbit a single subject at the orbit centre.

The same reasoning bans re-fitting an AABB around a rotated one. `EstimateProjectedPixelSize`
takes the per-axis extent as `length(modelMatrix[i]) * localSize[i]`; a refit box grows by up to
sqrt(3) at 45 degrees and would pump the level as the OBJECT spins.
`LODGroup.PixelSizeIsInvariantToObjectRotation` pins that.

## 2. The error is a RATIO, and meshoptimizer is why

`meshopt_simplify*` rescales positions to unit extent internally (`simplifier.cpp`,
`rescalePositions`) and returns `result_error` relative to that extent. Attributes get no such
treatment: `rescaleAttributes` just multiplies each attribute by its weight. So **an attribute
weight is expressed in normalized-position units**, and a normal weight has to be
`importance * (averageVertexDistance / modelExtent)` or it means a different thing on every mesh.

Get this wrong — use a raw model-space vertex distance — and nothing fails loudly. The chain still
generates, the errors are still monotone, the renderer still selects. What breaks is that the same
model authored in centimetres rather than metres produces a different chain, so one pixel-error
threshold cannot serve a scene with mixed authoring scales.
`MeshOptimization.AutoLODChainIsInvariantToModelScale` is the discriminator: the same mesh at 1x
and 100x, asserting the same chain length, triangle counts within 2% and accumulated errors within
10%.

**The ERROR assertion is the discriminating half, and the triangle counts are nearly worthless
here.** With `target_error = FLT_MAX` the simplifier collapses until it hits the triangle target, so
the counts come out the same under *any* weighting — measured within one triangle per level at a
100x weight. Weights decide **which** edges collapse, not how many. An unnormalized weight instead
shows up in the accumulated error (measured 41-72% apart at the deeper levels) and in the surviving
index buffers.

The tolerances are loose because the two runs genuinely are not bit-identical: f32 positions 100x
apart round differently, that flips the occasional quadric tie, and a one-triangle difference at
level 1 propagates down a nine-level chain. Measured drift is ~0.1% on counts and a few percent on
error. Because "within 10%" could be satisfied by accident, a companion case —
`MeshOptimization.NormalWeightMustBeNormalizedByModelExtent` — simulates the missing division and
asserts both that the chain lands outside that band **and that the index buffers differ**. Keep the
pair together, and keep the geometry half: the error gap alone is partly produced by how the error
is reported, so on its own it would be measuring the reporting rather than the simplifier. The
stored step error is meshoptimizer's `result_error` as returned. It used to be divided by
`(1 + normalWeight)` to undo the normal boost, but `meshopt_SimplifyErrorClamped` (on since the
meshoptimizer 1.3 adoption) caps each vertex's attribute error at its triangle area, the scale of
position error, and the divisor would understate a step whose error hit that cap.

**The average vertex distance is recomputed from the level being simplified**, not estimated as
`sqrt(2)^level`. The estimate assumes every step really halved; the moment a step is
topology-limited it stops being true and the levels quietly stop being mutually consistent. Since
the measurement is a single pass over an index buffer that the simplifier is about to walk many
times, the estimate buys nothing worth that risk.

## 3. Two selection paths coexist, and `HasErrorData()` is the switch

A group with any level carrying `Error > 0` selects by pixel error. A group with none — every
hand-authored group, and every scene or save-game written before #711 — keeps the legacy
`MaxDistance` thresholds. This is deliberate: an authored chain's distances are a designer's
decision, and a generated chain's `MaxDistance` values are nominal (derived from the errors at a
reference 1080p / 90° camera purely so the inspector reads sensibly).

The consequence for serialization: **`Error` defaulting to 0 must stay meaningful**, because that
is what a version-gated read leaves behind. It does — 0 means "no measurement", which routes the
group to the distance path it was authored for. A sentinel like -1 would have been worse.

## 4. `LODLevel::Error` is a serialized field in four places

`LODGroupComponent` is in `kComponentsCustomSerialize`, so nothing generated guards it:

- `Scene/SceneSerializer.cpp` — both the emit and the read, with an `std::isfinite` check.
- `SaveGame/SaveGameComponentSerializer.cpp::SerializeLODLevel` — read unconditionally; a
  layout change bumps `kSaveGameFormatVersion` and older saves are rejected
  (`binary-format-versioning.md`).
- `LODLevel::operator==` — bitwise, per `cpp-coding-quality.md` §2a. Miss it and an inspector edit
  to the field records no change and cannot be undone.
- `OloEngine/tests/Serialization/NestedStructSerializerCodegenTest.cpp` mirrors the generator's
  emit for this exact struct; keep the mirror faithful.

## 4a. A generated chain is DERIVED data and is not persisted level by level

Every generated level is a **memory-only** `Mesh` asset, and a memory-only handle is dead the
moment the process exits. Writing those handles into a scene file stores a reference nothing can
ever resolve — the archetype in
[cache-stored-unresolvable-reference.md](cache-stored-unresolvable-reference.md), and its failure
only shows on the SECOND load, which no CI run performs.

The emit path tests **two independent facts**, and treats the group as derived if either holds:

| | what it means | why the other one cannot replace it |
|---|---|---|
| `m_AutoGenerated` | **provenance** — the generator made this | still true after the chain's memory-only assets have been *released*, which no handle check can see |
| any level is a memory-only asset | **persistability** — this handle is dead next process | catches a half-edited chain whose flag was already cleared |

Both directions were tried and both are wrong alone. Trusting only the flag wrote dead handles for a
chain that was hand-edited in the inspector. Trusting only the handles — which is what a reviewer
suggested and I briefly applied — made a *released* generated chain read as authored, and a test
caught it only because an unrelated suite had left an asset manager installed in the process. Keep
the union.

The panel keeps the flag honest at the source: **only the two actions that change where a level's
geometry came from touch it.** Generate LODs sets it; re-pointing a level at a real asset clears it.
Distance drags, adds and removes deliberately do not — they change nothing about persistability, and
a flag maintained on every edit is a second source of truth that can only drift.

Three consequences worth not re-deriving:

- **Regeneration can decline** — auto-LOD off, no graphics device, no asset manager, or a mesh the
  simplifier cannot reduce. The component is still added, **empty**, carrying `Enabled`, `Bias` and
  the marker. Dropping it instead loses the authored settings and erases the marker on the next
  save, silently converting the entity to "no LOD" for everyone who opens the scene afterwards. An
  empty group is inert: `SelectLODMesh` returns early and the base mesh draws at full detail.
- **Save-games never carry a generated chain either.** A save is restored *into* an
  already-loaded scene, so restoring stale handles would clobber the chain the scene load just
  rebuilt with the live one. `Serialize(FArchive&, LODGroupComponent&)` writes zero levels for a
  derived group and, on load, keeps the live levels rather than the archived ones.
- **`AssetManager::IsMemoryAsset` asserts without an asset manager**, so every call on these paths
  is guarded by `Project::HasAssetManager()` first. Headless serialization has no memory-only
  assets to find anyway.

`m_AutoGenerated` carries `OLO_SERIALIZE(Skip)` purely for the tag's *other* effect. The component's
scene serializer is hand-written, so the tag changes nothing there — but the same field scan feeds
the MCP writable-field registry, and flipping this flag from a debug tool would change what the next
save does. It is a provenance record, not a knob.

## 4b. The generated meshes have an owner, and it is `OnComponentRemoved`

Every level past LOD 0 is a memory-only `Mesh` asset in the process-global `AssetManager`, and
making load regenerate means a scene reopened ten times would strand ten full sets of CPU + GPU
buffers. `Scene::OnComponentRemoved<LODGroupComponent>` calls
`ModelImporter::ReleaseGeneratedLODAssets`, which frees exactly the handles in
`m_GeneratedLODHandles` that are *still* memory-only — a level the user re-pointed at a real asset
is not ours to remove. `LODGroupComponent` is therefore in `kComponentsCustomOnRemove`
(`tools/OloHeaderTool/main.cpp`) and in `ComponentHandlerCoverageTest`'s mirror of that set; the two
must stay in sync.

**The hook alone is not enough, and this is the part that bites.** `OnComponentRemoved` in this
engine is **not** an entt signal — `Entity::RemoveComponent<T>` calls it by hand, so
`m_Registry.destroy()` never fires it. Destroying an entity therefore has to release the chain
explicitly, which `Scene::DestroyEntity` now does alongside the same manual teardown vehicles,
physics bodies and crowd agents already needed. Grep `m_Registry.destroy() does NOT fire` in
`Scene.cpp` for the other members of that club before assuming a removal hook covers you.

`ModelImporter::DiscardGeneratedLODGroup` handles the re-import case, and it runs **before** the
eligibility gate, not inside it. Both halves are load-bearing: the editor's "Import Model" buttons
assign a new `m_MeshSource` onto an **existing** entity, so a chain generated for the previous mesh
is stale whatever the new mesh is — and it must be discarded even on a re-import that then declines
to generate anything at all, or the stale chain outlives the mesh that produced it forever.
`ModelImporterTest.StaticToAnimatedReimportDiscardsTheGeneratedLODGroup` pins exactly that ordering
(before #1227 the declining branch was the skinned refusal; now it is the empty-source one). An
*authored* group still wins and is never discarded.

**Known residual: a duplicated entity shares the original's chain without owning it.** The copy
constructor deliberately does not copy `m_GeneratedLODHandles` (ownership is not duplicable), so
deleting the original releases assets the duplicate still names. That degrades gracefully — an
unresolvable handle makes `SelectLODMesh` fall back to the base mesh, so the duplicate simply
renders at full detail — and `Scene::Copy` (Play) is unaffected, since the editor scene outlives the
runtime one and keeps owning the assets. The proper fix is the shared, refcounted per-mesh chain
cache in §5.

## 4c. A zero-error level past index 0 is UNMEASURED, not free

`SelectLODByPixelError` stops the scan at any level whose `Error` is not finite and positive. This
matters because the inspector's "Add LOD Level" button appends a level with `Error = 0`, and
`pixelSize * 0` satisfies every budget — so a blank level would have been selected at *every*
distance, which reads on screen as "LOD is dead" or, once a mesh is assigned to it, a coarse mesh
drawn point-blank. There is nothing to judge an unmeasured level on, so the scan keeps the last
measured one.

## 5. What this does NOT cover

- ~~**Multi-submesh sources are rejected.**~~ Lifted by #1927; see
  [§7](#7-multi-submesh-sources).
- ~~**Skinned and morph-target sources are rejected.**~~ Lifted by #1227: the generators now carry
  bone influences and morph deltas through the same vertex-fetch remap the positions take
  (`MeshOptimization::CopyDeformationStreams`), and `Scene::SelectAnimatedSurfaceLOD` resolves an
  animated entity's level once per frame and treats a switch as a deformation-history
  discontinuity. See
  [morph-and-lod-in-the-animated-surface.md](morph-and-lod-in-the-animated-surface.md).
- ~~**Shadow casters always draw LOD 0.**~~ Lifted for the directional cascades by #2196; see
  [§9](#9-shadow-casters).
- **No cross-entity sharing.** Two entities importing the same model each generate and own their
  own chain, and a scene load regenerates one per entity. The editor's "Generate LODs" button has
  always behaved this way; import-time generation and regenerate-on-load make it more visible. A
  cache keyed by the source mesh would fix both the duplicate cook and the duplicate memory.

## 6. Auto-generation at import is guarded on the graphics device

`ModelImporter::EnsureAutoLODGroup` skips generation when
`AutoLODImportConfig::RequireGraphicsDevice` is set (the default) and
`RenderCommand::IsDeviceAvailable()` is false. The generated levels are `Mesh` assets whose GPU
buffers a headless process can never create, so generating them there is cook cost for something
nothing can draw. A test that wants the chain without a device clears the flag.

It also never touches an entity that already has a `LODGroupComponent` — an authored chain always
wins — and it drops the whole group when the chain comes back as LOD 0 alone, so a mesh the
simplifier cannot reduce does not pay a per-draw selection cost for nothing.

## 7. Multi-submesh sources

Before #1927 every generator refused a mesh with more than one submesh and returned LOD 0, because
a single `meshopt_simplify` over the whole index buffer loses which material each output triangle
had. Every multi-material building therefore drew at full density at every distance.

The generators now simplify one submesh at a time (`PrepareSimplifyLayout` in
`MeshOptimization.cpp`). Four details carry the correctness:

- **Weld each submesh against itself only.** The weld (#653) picks one representative
  vertex per (position, UV). Over the whole mesh, a border triangle of submesh A could be pointed at
  submesh B's coincident vertex, which holds B's UVs and normal: A's material drawn with B's
  texture coordinates. Per-submesh welding keeps every index inside its own submesh.
- **Lock the vertices whose position more than one submesh uses** (`meshopt_SimplifyVertex_Lock`).
  Those vertices are where submeshes meet. Locked, both sides keep the identical border polyline
  at every level, so no crack opens; the cost is that the border stays dense.
- **Convert every error to the whole mesh's extent.** `meshopt_SimplifySparse` rescales positions
  over the vertices it was handed, so a submesh's reported error is relative to that submesh.
  Selection multiplies a level's error by the projected size of the whole mesh, so each step error
  is multiplied by `partExtent / wholeExtent` before it is compared with `MaxStepError` or stored.
  Skip that and a small detailed submesh (a window frame) reports a large error for a deviation the
  building would never show, and its step is refused.
- **One error per level, the worst part's.** All submeshes of a level switch together, so the level
  is as wrong as its worst submesh. A submesh that cannot step further (topology-limited, or over
  the step budget) keeps its last indices while the others go on; the chain ends when none can.

Selection is the other half. `SubmitMeshSourceClassic` draws a multi-submesh mesh one submesh at a
time, each calling `SelectLODMesh`. Measured on each submesh's own bounds, the walls and the window
frames would pick different levels. `SelectLODMesh` therefore measures a multi-submesh mesh on
`MeshSource::GetBoundingBox()`, and when the level's source has the same submesh count it draws the
level's submesh N for submesh N (the group names each level by submesh 0).

The negative controls: whole-mesh welding fails
`MeshOptimization.AutoLODChainOnTwoSubmeshesKeepsEveryIndexInItsSubmesh`, dropping the lock
fails `...KeepsTheSharedBorderIntact`, and storing raw per-submesh errors fails
`...SharesOneErrorBudget`.

### Authored proxies (#1933)

A hand-made LOD group often names a single-submesh proxy for a multi-material building. Such a
level cannot map submesh N to submesh N, so it stands for the whole entity: `SelectLODMesh` hands
it to submesh 0's draw and marks every other submesh's draw `CoveredByProxy`, which `DrawMesh` and
`SubmitMeshesParallel` drop without drawing. The proxy is shaded with submesh 0's material. Before
#1933 every submesh drew the proxy, so an N-material building drew it N times.

A level with **several** submeshes but not one per base submesh is refused: one draw per base
submesh can neither carry two proxy submeshes nor leave one out, so drawing it would lose part of
the proxy. `SelectLODMesh` warns once per level mesh and returns no level, and the base mesh draws.

`Renderer3D::SelectMeshDraw`, which both draw paths run, selects the level **before** frustum culling and culls on the mesh that will draw.
A proxy is modelled independently of the base and can reach outside the base's bounds; culled on
the base, it would vanish at the frustum edge (`AProxyOutsideTheBaseBoundsIsCulledOnItsOwnGeometry`
places it 30 m from the base's origin). For generated levels the drawn submesh has the base
submesh's extent, so nothing changes there.

The **temporal occlusion query** is the entity's, shared by its submesh draws, so each draw adds
the box of the drawn level's whole mesh source (the proxy, or the level that holds every submesh),
not the base mesh's. An answer hides only geometry inside the box it was tested on, so a level that
reaches outside the last tested box is drawn
([mesh-submission-and-retained-records.md](mesh-submission-and-retained-records.md) rule 5). The
offset-proxy test above runs with occlusion culling on as well.

Selecting before culling means **every off-screen entity reaches the level lookup**, and
`SubmitMeshesParallel` runs it on render workers. `AssetManager::GetAsset` loads a level that is not
resident, which builds GPU buffers and belongs to the game thread
([asset-loads-belong-to-the-game-thread.md](asset-loads-belong-to-the-game-thread.md)). Off the game
thread `SelectLODMesh` therefore never loads. Inside a parallel batch (`Begin/EndParallelSubmission`
bracket `Begin/EndLODLevelResidencyBatch`) the game thread does not load either, because it draws
submeshes of the same batch: a load part-way through would let one submesh of an entity select the
level and another the base. Whether a level is resident is decided once per batch. A level that is
neither a memory asset nor loaded gets one load queued on the game thread for the next frame, and
the base draws until then. A load that fails is retried at most every 2 s; the editor caches no
failure, so a per-frame retry would re-import a broken file every frame. A serial draw on the game
thread loads inline, as before. Generated levels are memory assets and always resident. Pinned by
`AWorkerDoesNotLoadALevelThatIsNotResident` and `ABatchNeverLoadsALevelAndRetriesAFailedLoadSparingly`.

The one-entity-per-submesh `SubmeshComponent` that made this rule ambiguous was removed in the
same change. Nothing built it with a mesh, so its draw loop never drew.

### The weld key is position and UV

The #653 weld exists because a flat-normal import splits every vertex, and meshoptimizer, which
reads adjacency from shared indices, sees a triangle soup it cannot collapse. Until the #1927 live
check it welded on **position** alone, which also merged the two sides of every UV seam: each
simplified triangle took whichever side's UVs the representative vertex had. A model textured from
one atlas (Kenney's `sedan-sports.glb`: 6 submeshes, one `colormap` texture) lost its windshield and
headlights from LOD 1 on, sampling the neighbouring atlas cells, and the generated levels logged
most of their triangles as zero-UV-area.

`GenerateWeldRemap` keys on position and texture coordinate (`meshopt_generateVertexRemapMulti`),
plus every other per-vertex stream the source carries: the lightmap UV (a chart seam is a UV seam),
the bone influence and a 64-bit hash of the vertex's morph deltas. A merged vertex drops its
duplicate's streams, so two vertices weld only when all of them match
(`LODGenerationKeepsSkinningSeamsAndLightmapUVs`). Every level also carries the lightmap UV stream
through the same vertex remap as the bone influences, so a baked receiver keeps its lightmap at
every level.
A flat-normal split shares its UV, so it still welds; a seam keeps distinct indices, and
meshoptimizer collapses only along it. The lock between submeshes still keys on position alone,
because a shared border is shared whatever its UVs. The price is chain quality on seamed meshes:
the capped sphere's cap, whose UV seam runs to the pole, now drops to a cone in one step (L5: 666
triangles at error 0.29, against 782 at 0.03), and that error is stored, so selection uses the level
only when it is that coarse on screen. `LODGenerationKeepsBothSidesOfAUVSeam` fails on a
position-only weld: up to 10 of 32 triangles span both atlas cells.

The virtualized-geometry builder (`VirtualMeshBuilder`, #651) keeps UV seams in its main rung with
`meshopt_SimplifyPermissive` and protected seam wedges. Its welded fallback (rung 2) welds on position,
UV and lightmap UV for the same reason as the classic chain, and a skinned cook also on the skin
binding, so wedges bound to different bones keep their own bone (builder version 6). Pinned by
`VirtualMeshBuilder.WeldedFallbackKeepsUvSeamsOnSimplifiedLevels` and
`WeldedFallbackKeepsSkinBindingSeamsOnSimplifiedLevels`.

### A level's error covers the colour it loses

The step error is meshoptimizer's: a mean deviation of the vertices one step moves. Three changes
that show on screen cost almost nothing in it:

- **A texture region disappears.** An atlas model paints its windshield and headlights as UV islands
  on a flat body, and collapsing an island along its seam costs almost no geometry: the sedan lost
  its windshield from LOD 3 at an error a few pixels hide (#1927).
- **Small parts go together.** With `PruneIslands`, each shingle and board of KESTREL's church goes
  at its own small error. The first level kept 24 of 44 square metres of shingles at the foot of the
  spire, a hole of about four metres stored as 0.38 m.
- **Shading turns.** A few large triangles interpolate normals no vertex had there. The post coach's
  third level stored 0.28 m and changed 15 % of the coach's pixels at the switch.

`LODVisibleError` measures the level's surface against LOD 0's (#2196) and returns two lengths:

- **`ColourWidth`**: the distance from every vertex on a UV island's border in LOD 0 to what is left
  of that island, never more than the island's own width. An island is a set of triangles joined
  through shared welded vertices, so it is one region of the texture.
- **`LostSurface`**: the side of the largest cube that is a third full of LOD 0 surface with no
  counterpart: none of the same part, within 45 degrees of its facing, within half that side. The
  search starts at twice the error already charged. Started lower, it charged the ordinary spread of
  a coarser surface a second time, on single samples, and the same mesh at 100 times the size stored
  40 % less.

The stored error is the largest of these two, the sum of the step errors and the parent level's
stored error. The two are measured against LOD 0, so adding them into the sum would count them again
at each level. `AutoLODChainEntry::StepErrorSum` keeps the sum on its own.

**The charge was an area before, and an area cannot answer the question.** The first version (#1927)
charged `sqrt(|change of the island's share| x total area)`, the side of a square. It is right for a
lost windshield and wrong for a border: a millimetre along a panel of five metres counted as seven
centimetres, so KESTREL's saloon (34,748 triangles) kept LOD 0 to 83 m and LOD 1 to 211 m. The first
proposal for #2196 divided the changed area by the island's longest side. That is right for the border
and wrong for a loss in one place: a square of 30 cm at the end of a five-metre stripe counted as
under 2 cm. Neither saw the church's hole. With the two measures the round saloon changes at 8 m and 56 m, the family
saloon at 19 m and 61 m, the post coach at 31 m and 129 m, and the church, whose first level does have
a hole, at 4,037 m (3,644 m before).

What it does not see:

- **A cluster of differently coloured small islands within one material.** Each is charged with its
  own width. The geometry cannot say whether the neighbour that grows over a patch has another
  colour, and charging every cluster would keep detailed models at LOD 0 again: their small parts
  are clustered and of one material.
- **Surface a level adds**, such as a triangle across a gap. The step error covers its position.
- **Alpha cut-outs**, except that a card that goes is a lost island. The mask is texture, and what it
  cuts away counts as surface.
- **A texture that slides inside an island**, and the relief of a normal map with it. A level keeps
  the texture coordinates of the vertices it keeps. Where they were spread unevenly between those, the larger
  triangle spreads them evenly, and the picture on it moves while border, surface and vertex normals
  stay. Both measures report 0 (`LODVisibleError.ATextureThatSlidesInsideAnIslandIsNotMeasured`).
  Only the simplifier's step error charges it, through its texture coordinate weight
  (`MeshOptimization.AutoLODChainChargesATextureThatSlidesInsideAnIsland`), and that is a mean, not a
  bound.

The slide was measured with a scratch copy of the chain at 1,500 points per model, levels 1 to 4 (#2196).
On the church, the first-aid hut, the valley station, the restaurant, a crag and a flagpole at most
0.1 % of the points slide further than the stored error, which holes and lost parts dominate there. On two smooth
car bodies (#2147) 1 to 6 % do and up to 2.3 % by more than three times, so at the switch a small part of their
texture can move by a few pixels. A third measure for it would move the levels of every model again. It
was not added: look at a smooth model with a strong normal map or lettering before trusting its levels.

**Time a change to these measures under TSan, in a Debug build.** `KestrelArtPipeline.*` builds the levels of a
lift some thirty times and has 1,800 s there. The simplifier comes from vcpkg and is not
instrumented, so in a Windows Debug build it hides the measures' cost: the chair lift was cheaper than before #2196
on Windows and twice as slow under TSan. Copies of a part in one place are the worst case (`RejectsOverBudgetTriangles`
stacks 61 towers): a search there meets thousands of triangles that face the wrong way, which is why the tree of
the level's surface groups them by facing.

The search takes samples from LOD 0 (one per triangle) and a tree over each level, about 0.4 s for a
35,000-triangle car next to 0.6 s for its simplification, once per generated chain (a scratch build
of the same code on a busy machine).

## 8. Merged far-field geometry

Retain the selected geometry and merge only compatible draws. At 1 km in the #2030 village,
OpenGL and Vulkan selected the same mixture of levels. The original OpenGL capture contained
145 draws in each of the depth and colour passes, even though the benchmark reported 11 draws
for both the village and its empty control. The frame profiler missed draws from already-bound
geometry. Count calls where the backend issues them. One instanced draw counts once per replay.

`FarFieldHLOD` works on a view's surviving rigid, opaque PBR mesh sections with measured LOD
chains. From 500 m it joins different geometry groups in the same kilometre cell when their
materials and render state match. It keeps existing instance groups whole. A group straddling
the cut or a cell boundary remains instanced. Skinned, morphing, lightmapped and conditionally
rendered geometry stays on its original path. A draw without a depth test stays in sort order.
Shadow, GI and ray tracing records are unchanged.

Merge only consecutive groups in the order ordinary batching would draw them. Sort the
first packet of each group by draw key, breaking ties by submission index. Keep submission
order inside each group. An intervening draw breaks the run. Buckets with explicit ordering
or dependency boundaries keep ordinary batches. Even opaque faces can coincide, so changing
which one passes the depth test first can change the picking ID when the cache warms up.

The first observation records the ordered vertex array handles and index ranges. A repeat can
build a shared vertex and index buffer. A change of level, membership or array generation
requires a fresh match. The cache belongs to the scene pass and releases unused clusters on
the next view after a miss. The vertex and index budget is 4 MiB per cluster and 16 MiB per
view. A refusal leaves the original draws in the bucket. Cache the failed budget with the
ranges so an oversized cluster cannot trigger an index scan every frame. No proxy data is serialized.

Every section occupies a power-of-two vertex block in its original model space. The high bits
of each index give the source ordinal in the ordinary instance stream. Keep that order through
batching and skip vertex-fetch reordering on the merged buffer. One hardware instance draws
all the blocks. `FarFieldLOD.glsl` reads the shift from record zero's unused rigid pose lane.
Both opaque depth variants and both PBR programs use that ordinal, so transforms, previous
poses, material links and picking IDs follow the source even while the proxy stays cached.

Compare against `CommandBucketConfig::EnableFarFieldHLOD = false` with ordinary batching still
enabled. `FarFieldLODScene.MergesByMaterialWithoutChangingCoverageOrPicking` checks the same
pixels and three IDs on either backend. The forward normal comparison enables SSAO to select
the depth-normal program. `VulkanPassSuite.FarFieldDepthPrepassReadsEachVertexBlockTransform`
checks the depth shader in isolation.

### Instance uploads during replay

Give each GL mesh draw its own range at storage binding 15. Issue that draw before binding
another range. The last draw on a page must precede its fence. Reuse a page only once that
fence signals. The stream has three 1 MiB pages. When a page is busy, the upload is too large
or mapping fails, use the existing instance buffer. Vulkan already takes an exact per-draw
snapshot in its recording context. GPU-culled draws bind their own output on either backend.

Separating the ranges while still calling `glNamedBufferSubData` per draw did little for #2030.
In an isolated 1080p Release valley frame on the RTX 4090, the depth and colour replays made
290 instance uploads. With ordinary batching unchanged, copying the same bytes into coherent
mapped storage took the frame median from 2.71 to 1.72 ms. Moving only the material uploads
gave 2.74 ms. Each control rendered the same pixels. Keep controls for the other source of
cost too. Reducing the scene meshes to one triangle per draw removed about 0.57 ms across the
two GL passes. A high count of sub-pixel triangles alone cannot attribute a pass's time.

Use distinct resolved GPU frame IDs for both frame and pass summaries. Reading the latest
timer result once per tick can count an old sample twice, particularly on Vulkan.

## 9. Shadow casters

A rigid mesh with a generated chain casts into each directional cascade with the coarsest level whose
error is under half a texel of that cascade (`SelectShadowCasterLevels`, `kShadowCasterErrorTexels`,
#2196). Before, every cascade drew LOD 0: a car park of 200 cars was seven million triangles in each
cascade that held it, however coarse its texels.

**Why LOD 0 at first.** No reason was recorded beyond "correct but not free" (#711): the caster was added
from the mesh and not from the level the camera had chosen. Casting with the *camera's* level would
have been wrong, for three reasons:

- **Shadows jump.** The camera's level changes with its distance, so a shadow edge would move when the
  camera walks, with nothing else in the picture moving.
- **Cached cascades are redrawn.** A static layer identifies a caster by its geometry (#2091). A new
  level is a new caster: each switch redraws every cached cascade the caster meets, and then draws
  the caster with the moving ones for 100 frames.
- **Casters off screen have no level.** A tree behind the camera casts into the picture.

The texel of a cascade depends on `MaxShadowDistance`, the split, the resolution and the field of view,
never on the distance to a caster. With an authored first cascade (#2215) it also depends on the
camera's **height over the terrain**: the first cascade grows in steps of √2, and the two after it with it.
So a level can change while the camera climbs or zooms, but only in a frame in which its cascade
changes size. That frame moves every shadow edge by up to a texel and redraws a cached cascade anyway.
A caster that takes another level then stays static (`StaticCasterTracker::BeginFrame`,
`levelsMayChange`): it takes over from the caster that filled the same bounds the frame before. As a
new caster it was drawn with the moving ones for 100 frames, and the layers were redrawn a second time when it
aged in. A cached cascade that kept its size is redrawn once too, when a caster it holds is regrouped.
Pinned by `CascadeShadowCacheTest.ACasterThatChangesItsLevelInPlaceStaysStatic` and
`ShadowCasterLODScene.TheCachedCascadesHoldTheLevelsAndRedrawOnceWhenACascadeGrows`.

**A caster's size is its longest side times `MaxStretch`,** not times the longest column of its matrix. A child turned
by 45 degrees under a parent scaled (10, 1, 1) has columns of about 7 and stretches by 10, so a level 0.7 texels
off passed as under half of one (`ShadowCasterLevelsTest.AShearedCasterCountsWithItsWholeStretch`).

**Why half a texel is safe.** The depth bias is two texels and the shadow filter spreads an edge over
more than one. A caster's surface may lie half a texel in front of the one the camera sees without
shadowing it, and its lower edge half a texel higher without showing light below it, which the bias
does by more. This holds only if a level's error is true. Before `LODVisibleError` it was not: the
church's first level stored 0.38 m with a hole of four metres in the roof, and light would have come
through.

**How it is submitted.** One caster per distinct level, each with the mask of its cascades, plus the
mesh itself for the rest. The coarser ones are `cascadesOnly`: the local-light atlas ignores cascade
masks and must draw one caster per mesh. Cached and uncached cascades never share an entry. The
uncached cascade's texel follows the field of view, and a zoom that changes its level would otherwise
redraw the cached cascades. For the same reason a caster in no cached cascade is not tracked as static,
and one in some is identified by its cached cascades only.

**What still casts with LOD 0:**

- **Local lights.** A perspective tile's texel grows with the distance from the light, so one level
  per tile is not enough. These casters are near and few.
- **The virtual shadow map.** Its invalidation compares a caster with the one at the same place in last
  frame's list by transform only, and one record serves all sixteen clip levels.
- **Skinned and morphed meshes**, whose drawn surface already is a level (#1227), model components and
  other meshes without a LOD group, and authored levels, whose deviation nobody measured.

`OLO_SHADOW_CASTER_FULL_DETAIL=1` casts with LOD 0 everywhere: the A/B control.

## 10. Instanced batches

An entity with an `InstancedMeshComponent` and a `LODGroupComponent` chooses a level per instance
(#2354). On screen `DrawMeshInstanced` sorts the instances by level and submits one instanced draw per
level in use. In the sun's cascades each instance casts as a single mesh does (§9). GPU scene records
are made from the batch's own mesh before the sort, so ID, motion history and colour outlast a change
of level. Crowds, DDGI and the path tracer keep the mesh itself.

- **Nothing gives a batch levels by itself.** The code that builds it calls
  `ModelImporter::GeneratePartLODGroups` and `AttachGeneratedLODGroup`. A shared copy of the group must
  have `m_AutoGenerated = false`, and its owner must outlive every batch that uses it.
- **A batch draws one material, so a model with several is several batches.** Pass all its parts in one
  call. Simplified one by one, they gape where two materials meet.
- **Small models do not pay.** Every level in use is another draw.

`OLO_INSTANCED_FULL_DETAIL=1` draws and casts with the mesh itself everywhere: the A/B control.
