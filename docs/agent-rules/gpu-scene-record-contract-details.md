# GPU Scene records: one key, one generation, one layout on both sides

> The rules from this guide, without the stories: [gpu-scene-record-contract.md](gpu-scene-record-contract.md).

**Change a GPU Scene record on the C++ side and the GLSL side in the same commit, address it only by
its key, and advance its generation only for an incompatible edit or a removal.** The rules below
are the contract behind the material, light and environment records (issues #992 and #993, children
of #977; #994 adds the raster consumer, §7). Read this before adding a field to any `GPUScene*`
record, before changing what counts as a compatible edit, and before binding a GPU Scene buffer in a
pass.

Code: `Renderer/GPUScene/GPUSceneTypes.h` (records, encoders, identity rules in the header
comment), `GPUScene.h` / `GPUScene.cpp` (the registry), `GPUSceneLightAdapter.h`,
`Renderer3DGPUScene.cpp` (extraction), `HeapBindingSeam.h`, and the GLSL mirror
`include/GPUScene.glsl`.

## 1. Identity: a stable key, a generation that moves only for a reason

The full rule set is the comment at the top of `GPUSceneTypes.h`; it is not repeated here. The
parts that decide behaviour:

- Material key: (owner, slot, source). `Imported` is owned by the mesh source's asset handle, or
  by its vertex-buffer identity for a procedural source; `EntityOverride` is owned by the stable
  entity id and its slot is the override lane, so an entity that carries both a `MaterialComponent`
  and an instanced override keeps two records. A source with neither an asset handle nor GPU
  buffers gets `Unresolvable`, which extracts nothing. Light key: (entity id, light type).
  Environment key: owner, where 0 is the global IBL.
- Compatible edits keep the generation. Incompatible edits advance it in place: a material's
  closure version, alpha mode, PBR flag or any texture identity (`GPUSceneMaterialTextureIdentity`,
  compared by `IsCompatibleGPUSceneMaterialEdit`); an environment texture swap. A light type change
  is a new key. Removal always advances and retires the slot for `RetirementFrameCount` frames.
- A slot whose generation would wrap keeps its last generation on the tombstone and is never
  reused, so a consumer must test the record's `Active` flag as well as its generation.
- An owner-token change (scene reload, backend switch) resets every kind at once and drops every
  resolved heap offset; the next extraction re-resolves.

Pinned by `GPUSceneMaterialRecordPropertyTests.cpp`, `GPUSceneLightRecordPropertyTests.cpp` and
`GPUSceneEnvironmentAndLifecyclePropertyTests.cpp`; the instance and geometry half by
`GPUScenePropertyTests.cpp`.

## 2. Layout parity: two mechanisms

**Update the struct, its `static_assert` lines, the GLSL struct and the pin table in
`GPUSceneLayoutTest.cpp` together.** Mechanism A is the `static_assert` block in `GPUSceneTypes.h`
(size, alignment, standard layout, trivial copyability, the offset of every lane boundary).
Mechanism B is `GPUSceneLayoutTest.ShaderStorageLayoutsMatchCppRecords`: it compiles a kernel that
includes `include/GPUScene.glsl`, reflects it through SPIRV-Cross, and compares member count,
names, offsets, struct size and the std430 runtime-array stride against the C++ `offsetof` table for
every record. A rename on one side fails B; a pad on one side fails A and B.

## 3. The binding namespace is full: take one kind at a time, pass-locally

**Bind a GPU Scene buffer immediately before its consumer, never as global sticky state, and take
only the kinds you read.** The GL 4.6 SSBO namespace has no free number
(`gpu-readback-stats-channel.md` §8), so `GPUSceneBindingLayout` aliases pass-local slots: instances,
geometries and materials take 15, 16 and 17 (the instance-cull trio); lights and environments take 9
and 10 (the Forward+ per-type light buffers). Buffer growth rebinds and unbinds the aliased slot
inside `EndScene`, which is why every consumer of those numbers already binds per pass.

On the GLSL side (#994) `include/GPUScene.glsl` is the record contract and declares **no** storage
block; each kind has its own one-line declaration file — `include/GPUSceneMaterials.glsl` and its
four siblings. On the C++ side `GPUScene::BindMaterials()` and its siblings take one slot;
`GPUScene::Bind()` takes all five and is only for a consumer that reads all five. That is what lets
`PBR_GBuffer.glsl` read the canonical material table at 17 while it still reads per-draw
`InstanceData` at 15.

Slot 17 is shared with the instance cull's draw-indirect buffer, so `GPUFrustumCuller` calls
`CommandDispatch::InvalidateGPUSceneMaterialBinding()` whenever it takes the slot; without that the
next linked draw would read draw-indirect commands as material records.

Inside one shader the alias is a real collision on both backends.
`GPUSceneLayoutTest.NoBindingCarriesTwoDifferentStorageBlocksInOneShader` follows every shader's
include closure and fails when one binding carries two *differently named* storage blocks. The name
is what makes it checkable: `InstanceBlock.glsl` and `InstanceBlock_Vertex.glsl` both declare
`InstanceBuffer` at 15 and a shader legitimately includes both, one per stage. If it fails, split
the includes or renumber; do not delete the test. The layout test's own output block uses 19, a leaf
the include does not alias.

## 4. Textures: an RHI handle plus a persistent heap offset, no bindless promise

**A record carries each texture as an RHI handle (index and generation) and a heap offset; a
consumer that reads `GPUSceneHeapOffsetUnresolved` binds through the slot path.** The offset comes
from `HeapBinding::ResolveRecordTextureOffset`, which forks on heap enablement alone because no
consumer is bound at extraction time. It is persistent, so a re-resolve after a reset lands on the
same descriptor; it is skipped entirely when the heap is disabled. Compatibility compares texture
identity, never the offset. Material 2D textures are minted with the isotropic
`HeapBinding::MaterialTexture2DSampler`: the record's readers fetch at an explicit level. The
per-draw material UBO mints a mipped map with `MaterialSurfaceSampler` (#2168), a second descriptor
per anisotropy degree in use. With the heap enabled, every extracted material texture becomes
resident, not only the drawn ones. #805 (shader-side bindless) is not assumed anywhere.

## 5. Extraction: each record kind has one producer

**Do not add a second extraction site for a kind that already has one.** Materials are visited from
the mesh submission path: `Renderer3D::ResolveGPUSceneMaterialKey` derives the key from the same
`ResolveSubmeshMaterialOrigin` decision that picks the drawn material, and
`Renderer3D::ExtractGPUSceneMaterial` returns early once `GPUScene::IsMaterialStaged` is true, so a
material shared by many submeshes is encoded once per frame. Instances carry `MaterialIndex` and
`MaterialGeneration` of the canonical slot; materials commit before instances. Lights come from
`Scene::ProcessScene3DSharedLogic` through one `MakeGPUSceneLightInput` per component type, every
light regardless of `MultiLightUBO::MAX_LIGHTS`. The environment comes from
`Renderer3D::ExtractGPUSceneEnvironment` at `EndScene`, read from the published global IBL;
no published environment means no record. Every record's comment in `GPUSceneTypes.h` is a field
inventory, carried and excluded; a new field extends that comment.

## 6. The raster light adapter

**Read the authored light once into `GPUSceneLight`, and derive every raster struct from it through
`GPUSceneLightAdapter`.** Scene encodes with a zero render origin, so the positions are still
world-space for the two raster upload sites, which shift them as before; the registry's stored
record is render-relative like instance transforms. `ToMultiLightData` and the three
`ToForwardPlus*` functions return the same bytes the hand-packing produced, including the
`kNoShadowEntry` sentinel; `GPUSceneLightAdapterTest.cpp` pins that per type. The shadow atlas / VSM
layer base is a per-frame allocation, patched into the raster structs afterwards as before. A new
light field goes into `GPUSceneLightInput`, `EncodeGPUSceneLight`, the record, the GLSL mirror and
the adapter, never into the raster packing alone (`light-path-photometric-parity.md`, rule 2).
The adapter stays for now: #994 migrated the raster path's transform and material
consumption (§7) and left the clustered light evaluator on the per-type buffers, because retiring
those is what a shader needs before it can take the canonical light table at 9.

## 7. The raster consumer: a draw link, resolved once, per frame

**A migrated draw carries a LINK to its record, never a copy of it, and the link is resolved exactly
once — after the registry commits and before any pass reads a buffer.** The migrated path (#994) is
the classic ordinary-mesh path: `Scene::SubmitMeshSourceClassic` → `Renderer3D::DrawMesh` →
`DrawMeshCommand` → `CommandDispatch`. It is shared by OpenGL and Vulkan and by all three rendering
paths.

The ordering is the ownership boundary, and it is stated in `GPUScene/GPUSceneDrawLink.h`:

| step | what happens |
|---|---|
| `BeginGPUSceneExtraction` | this frame's link table is cleared |
| `ExtractGPUSceneMesh` | stages a record, appends its key, returns a link index |
| `DrawMesh` | carries that index in the command packet |
| `EndScene` | `EndExtraction` → `Upload` → `ResolveGPUSceneDrawLinks` |
| dispatch | reads resolved links only; it never resolves a key itself |

Extraction and submission are interleaved, so a draw cannot know its slot at submit time — slots are
assigned at commit, in key order. Hence an index into a per-frame table, not the slot itself.

- **A link that does not resolve must still draw.** Both generation lanes of
  `InstanceData::GPUSceneRef` read zero, which `GPUSceneTypes.h` reserves as invalid, and the
  consumer falls back to what it used before. `RendererProfiler` shows resolved and unresolved
  counts, so a path that quietly stops producing links is visible.
- **A resolved record's transforms are already render-relative.** `DecodeGPUSceneTransform` is the
  one place the three affine rows become a `glm::mat4`; shifting the result again puts the mesh at
  twice the distance from the camera.
- **A shader validates the generation before it reads the slot.** `oloGPUSceneMaterial`
  (`include/GPUSceneMaterialResolve.glsl`) is the only way a raster stage reads a material record:
  an index without its generation is a stale-slot read, since a retired slot is reused after
  `RetirementFrameCount` frames.

**Everything else still duplicates, and is named.** `GPUScene/GPUSceneLegacyAdapters.h` lists every
source file that assembles previous-frame transform truth outside the records, with its exit
condition. `GPUSceneAntiDuplicationRatchetTest` enforces the list both ways — an unnamed duplicator
fails, and so does a named file that stopped duplicating — so the list shrinks as paths migrate.
Adding an entry is the deliberate act; ask first whether the path can take a link instead.

### Checking motion after reordering placements (#2110)

Keep the link with its placement through CPU culling and batching. Project the previous pose
with `u_PrevViewProjection` from `CameraCommon.glsl`. Both use the current render origin.
At `20a9d35af`, the absolute previous matrix in `MotionBlurMatrices` gave a peak velocity of
65504 on all three Deferred captures on both backends, even when the placements stood still.
The failure reproduced both in the full rebase suite and in isolation.

Run `OloEngine-Tests --gtest_filter=AllPaths/InstancedRebaseVisualEvidence.*` from the repository
root, then repeat with `--olo-rhi=vulkan`. In `ReorderedPlacementsKeepMotionByStableIdentity`,
the test reverses the order of the left wall's 64 placements at world X = 50 km, moves them
0.25 units right, then holds them still. It removes the GPU-culled right wall first, so every
consumed draw it counts comes from the CPU route.
Inspect `InstanceHistory_{GL,Vulkan}_{Forward,ForwardPlus,Deferred}_{Reordered,Moved,Held}.png`
under `OloEditor/assets/tests/visual/`, including `InstanceHistory_GL_Deferred_Held.png`.
The separate rebase case compares both walls before and after shifting the world origin.

At `f24cecc1b` on an RTX 4090, all six backend and path combinations gave the same peak
absolute UV velocity component in the sampled region with TAA enabled. Reordering gave
0.0003221, motion 0.0281677 and holding 0.0003221. The Deferred reorder test also passed
in isolation on both backends. Each TAA capture passed the checks for consumed links and zero
fallback draws. Those captures still included the right wall, which did not move. A thin line
remains on it in the OpenGL held frames on all three paths. The velocity check does not test that colour difference.

| Backend | Path | Rebase RGB RMSE | Peak velocity after rebase |
|---|---|---:|---:|
| OpenGL | Forward | 0.006 | 0.000000 |
| OpenGL | Forward+ | 0.006 | 0.000000 |
| OpenGL | Deferred | 0.230 | 0.000000 |
| Vulkan | Forward | 0.006 | 0.000000 |
| Vulkan | Forward+ | 0.006 | 0.000000 |
| Vulkan | Deferred | 0.276 | 0.000000 |

## 8. The instance tint

**A per-instance colour goes on the instance record, and every hit shader multiplies it into the
base colour.** `GPUSceneInstance::Tint` (offset 144, the record is 160 bytes) holds the rgb an
instance multiplies into its material's base colour; alpha is reserved and 1. N instances of an
`InstancedMeshComponent` share one material record and differ only in their colour, so the material
record cannot carry it and a ray that hits one has nothing else to tell them apart by.

Raster reads the same value from `InstanceData::Color`
([glsl-shaders-details.md §6a](glsl-shaders-details.md#6a-instancing-is-shader-transparent--dont-write-a-separate-_instanced-variant)).
The two are filled from one authored value in `Scene.cpp`'s instanced loop: the draw takes the
`InstanceData` span and `Renderer3D::ExtractGPUSceneMesh` takes `InstanceTint(instance.Color)`. A new
producer with a per-instance colour has to pass both, or a hybrid frame and a raster frame disagree
on its geometry. Every other producer leaves the tint at white, and a multiply by white is exact.

`InstanceTint` (`InstanceData.h`) is what every CPU consumer of the colour multiplies with: the rgb
with each channel clamped to zero from below, and white when a channel is not finite. A path tracer
handed a negative or NaN albedo does not draw that surface black; every path that touches it is lost.

The readers are `OloRtTraceHit` in `include/RayTracedSurfaceHit.glsl` (the path tracer, ReSTIR GI
and PT) and the hit shading in `RayTracedReflection.glsl`. Until #1691 the record had no such lane
and both shaded an instanced mesh with its untinted material.

The CPU reference path tracer meets instanced geometry in one place, the lightmap bake:
`GatherLightmapReceivers` emits one receiver per instance of a `LightmapStatic`
`InstancedMeshComponent`, and `ReferenceSceneBuilder::AddLightmapReceivers` traces against that list.
The receiver carries the tint (`LightmapReceiver::Tint`), the builder multiplies it into the
reference material's base colour (one material entry per distinct material and tint), and
`SceneLightmapRuntime::ComputeBakeKey` mixes it when it is not white, so a tinted instance bounces
its own colour and editing a tint stales the bake. `ReferenceSceneBuilder::AddScene`, the path the
parity fixtures use, walks `MeshComponent` entities only and has no instance to tint. The first
version of this change missed the bake: it bounced white off instances that every frame drew red.
Pinned by `ReferenceSceneBuilderMaps.AnInstanceTintMultipliesTheBaseColourOfItsOwnInstanceOnly`,
`SceneLightmapGather.InstanceReceiversCarryTheInstancesTint` and
`SceneLightmapStaleness.TintingOneInstanceChangesTheKeyAndItsAlphaDoesNot`.

## 9. A slot count is a high-water mark

**Draw or walk lights through the live light list, never over the slot range.** A record table's
`m_Slots` only grows. A killed slot waits `RetirementFrameCount` frames before it can be reused, and
a scene switch kills every light in the same frame its successor's lights are acquired, so the new
lights append past the old ones. Nothing truncates the table: `ResetGPUScene`, which a mesh reload and a
scene reset run, kills the lights and keeps their slots. So `GetLightSlotCount()` is the most lights any earlier scene in the process held, plus
whatever churn it saw.

ReSTIR DI's candidate draw, ReSTIR GI's bounce-vertex NEE and ReSTIR PT's NEE picked a light uniformly
over that range and counted a dead slot as a rejected draw. That is unbiased in expectation, so no
oracle test noticed, but the resampled image is not a function of the expectation alone: with M-caps,
clamps and temporal and spatial reuse, a draw diluted eightfold produced a stronger, noisier, wider
bounce. The DI+GI render-scale cell (4 lights) failed after the two virtual shadow map suites had left
32 slots, and passed alone (#1897). The bisect first pointed at uninitialised memory and at the
virtual mesh. Neither: switching off temporal or spatial reuse closed the gap, the slot count was 32
against 4, and spawning then destroying 60 lights in the cell's own scene reproduced it with no other
suite run. The walkers had the same root with a different symptom: the GPU path tracer's light loops,
the sphere-light intersection and ReSTIR PT's engagement check stopped at slot 256, so a long process
could leave live lights unreachable, and PT stood down for good.

`GPUScene::GetLiveLightSlots()` is the ascending list of live slots, rebuilt at each commit and
reset. `Upload()` publishes it as a by-address buffer (a fresh allocation per change, like the
emissive table), and `GetLiveLightListLane(maxLights)` is the `uvec4` every consumer's params block
carries: xy address, z reachable count, w live lights past the bound. Slots stay stable, so a
reservoir that names a slot across frames still resolves it; only the draw goes through the list.
ReSTIR PT pays for that once per light-set change. Its NEE shift replays the selection random
number against the current list and refuses the shift when the slot at the replayed position is
not the stored identity (`p.Endpoint.Identity.x != slot` in `ReSTIRPTTransport.glsl`). That also
covers a change that keeps the count, such as `[0, 1]` becoming `[1, 2]`. DI stores the slot in its
reservoir and is unaffected.
Pinned by `GPUScene.LiveLightSlotsHoldTheCurrentLightsWhateverEarlierScenesLeft` and
`ReSTIRLiveLightEvidenceTest.LightsAnEarlierSceneHadDoNotChangeTheFrame`, which measured 0 px of drift
with the list and fails with the slot range published in its place.

**Publish one zero-filled backing slot for an empty Vulkan light list.** Keep the reachable count
at zero. On Windows lavapipe 26.2.0, 26.2.8 and 26.3.1, the shader load added by #1910 could run
with no active lanes. The Cornell frame-graph crash dump showed a 32-bit read from address zero
in JIT-generated code called by `vulkan_lvp.dll` (#1939). Removing just the device-address load in
a diagnostic shader made both Cornell and `ReSTIRPTDevice.InitialRecordsAndDisabledTemporalCopyPreserveTheDeviceABI`
finish. The fix keeps live slot lookup and publishes the buffer and its logical count together.
