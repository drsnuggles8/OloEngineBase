# Engine capability register

One row per capability of the foundation layer: what it guarantees, who uses it, what else in the engine answers the
same question, how it is measured and what was decided. It is the working list of
[#2159](https://github.com/drsnuggles8/OloEngineBase/issues/2159); each capability is worked in its own issue. Maps and
sets ([#2162](https://github.com/drsnuggles8/OloEngineBase/issues/2162)) are the pilot.
The [dormant foundation review](dormant-foundation-review.md) traces all 171 files in eleven folders and
proposes 30 decisions for the owner. Nothing has been approved for removal.

**Checked against `585b0ede2` (2026-12-22).** Line numbers below are at that commit.

**How users are counted.** Files whose code, with comments removed, names one of the capability's types or functions,
over `OloEngine/`, `OloEditor/`, `OloRuntime/`, `OloServer/` and the game modules, without vendor code and without the
capability's own files. `production / foundation / tests`: *foundation* is another file in `Containers/`, `Templates/`,
`Algo/`, `Memory/`, `Task/`, `Threading/`, `HAL/`, `Misc/` or `Serialization/`. The count is by name only: a file that
reaches a type through an accessor or `auto` is missed, and a zero is a reason to look, not a finding of "unused". Maps
and sets were traced further, by hand.

## The register

`open` means no decision has been prepared yet. The files counted under *Other answers in the engine* are also the ones
that could use the capability. *Measured by* names a benchmark or an instrument that exists; behaviour tests are not
listed there. *Look again when* says what brings the row back before or after its decision.

| Capability | What users rely on | Users | Other answers in the engine | Measured by | Decision | Look again when |
|---|---|---|---|---|---|---|
| **Maps and sets** (`TMap`, `TSet`) | [below](#maps-and-sets-2162): six owners with different needs | 6 / 0 / 2 by name; 17 production files traced | `std::unordered_map` / `_set` 374 / 4 / 52, `std::map` / `set` 55 / 1 / 134 | `AssociativeWorkloadBenchmark`; [no baseline yet](#measurements) | **recommendation below; the owner decides after the measurements** | entity lookup shows up in a frame profile, or a user needs to walk thousands of entries |
| Bit arrays (`TBitArray`) | nothing outside the map and set library | 0 / 0 / 1 | `std::bitset`, `std::vector<bool>` 14 / 0 / 12 | nothing | follows maps and sets | maps and sets are decided |
| Sparse storage (`TSparseArray`) | nothing outside the map and set library | 0 / 0 / 1 | none | nothing | follows maps and sets | maps and sets are decided |
| Sequences (`TArray`, `TArrayView`) | growable contiguous storage; elements must be bitwise relocatable | 516 / 13 / 193 | `std::vector` 663 / 18 / 849 | nothing | in use, stays as CLAUDE.md says (#2159) | a type that must live in an array cannot be made relocatable, or growth shows up in a profile |
| Inline storage (`TInlineAllocator` and relatives) | no heap block below a fixed count | 0 / 2 / 2 | `std::array` 340 / 5 / 340 | nothing | open | allocation count in a hot loop shows up in a profile |
| Fixed arrays (`TStaticArray`) | a count known at compile time | 0 / 1 / 0 | `std::array` | nothing | open | its one user changes |
| Strings (`FString`) | UTF-8 text that is bitwise relocatable | 223 / 1 / 65 | `std::string` 921 / 16 / 811 | nothing | in use, stays as CLAUDE.md says (#2159) | string allocation shows up in a load or frame profile |
| Double-ended queues (`TDeque`) | push and pop at both ends | 3 / 1 / 0 | `std::deque`, `std::queue` 21 / 0 / 2 | nothing | open | one of its users changes |
| Linked lists (`TDoubleLinkedList`) | elements keep their address, so they may hold types that cannot be relocated | 16 / 0 / 6 | none | nothing | open | a list walk shows up in a profile, or an element type becomes relocatable |
| Intrusive list (`TIntrusiveLinkedList` family) | scheduler bookkeeping without allocation | 0 / 1 / 0 | none | nothing | open | tasks and scheduling are worked (#2159, order 3) |
| Queue for two threads (`TSpscQueue`, `TQueue`) | one producer, one consumer | 0 / 0 / 1 and 0 / 0 / 0 | none | nothing | open | a producer and a consumer thread need a queue without a lock |
| Many-producer queues (`TMpscQueue`, `TClosableMpscQueue`, `TConsumeAllMpmcQueue`, `FAAArrayQueue`) | the task scheduler uses the last two | 0 / 0 / 1, 0 / 0 / 1, 0 / 1 / 1, 0 / 1 / 0 | mutex plus `std::queue` | nothing | open | queues and synchronization are worked (#2159, order 3) |
| Safe reclamation (hazard pointers) | blocks of the scheduler's local queue | 0 / 0 / 1, and `FAAArrayQueue` | none | nothing | open | queues and synchronization are worked (#2159, order 3) |
| Heaps and priority queues (`Algo` heap functions) | reached through `TArray`'s heap members | 0 / 1 / 0 | `std::priority_queue` and heap algorithms 4 / 0 / 0 | nothing | open | heaps are worked (#2159, order 3, first) |
| Sorting (`Algo::Sort` family) | unstable and stable sort over a range | 2 / 8 / 0 | `std::sort` family 140 / 1 / 101 | nothing | open | a sort shows up in a frame profile, or two platforms must give equal order for equal keys |
| Binary search (`Algo::LowerBound` family) | position in a sorted range | 1 / 0 / 0 | `std::lower_bound` family 32 / 0 / 5 | nothing | open | sorting is worked |
| Cancellable loads (`TCancellableLoadSet`) | one load per key, cancel, byte budget | 4 / 0 / 0 | none | nothing | open | asset packing or streaming needs cancellation (#2159, order 3) |
| Cancellation tokens (`FCancellationToken`) | ask a running task to stop | 0 / 0 / 1 | `std::stop_token` in tests only (7) | nothing | open | asset packing or streaming needs cancellation (#2159, order 3) |
| Concurrency limit (`FTaskConcurrencyLimiter`) | at most N tasks of a kind | 0 / 0 / 1 | none | nothing | open | asset packing or streaming needs a limit (#2159, order 3) |
| Locks (`FMutex` family) | mutual exclusion, shared and recursive forms | 91 / 8 / 6 | `std::mutex` family 85 / 5 / 10 | `MutexLockRateTest`, five disabled benchmarks of lock rate by thread count; no `std::` row | open | a contended lock shows up in a profile |
| Waiting and signalling (`FEvent`, `FManualResetEvent`, `FSemaphore`, `FEventCount`) | block until signalled | 5 / 7 / 6 | `std::condition_variable` and relatives 11 / 1 / 9 | nothing | open | queues and synchronization are worked (#2159, order 3) |
| Address-based waiting (`ParkingLot`) | the locks above are built on it | 0 / 1 / 1, and `Threading/` | none | through `MutexLockRateTest` | open | locks are decided |
| Threads (`FThread`, `FRunnableThread`) | named threads with a priority | 13 / 3 / 2 | `std::thread`, `std::async` 13 / 1 / 54 | nothing | open | tasks and scheduling are worked (#2159, order 3) |
| Tasks (`Tasks::`, `ParallelFor`) | run work on the scheduler's workers | 59 / 6 / 38 (`ParallelFor` 23 / 0 / 3) | none | nothing by itself; frame profiles show its scopes | open | worker idle time or launch cost shows up in a frame profile |
| Named-thread work (`FNamedThreadManager`, game-thread calls) | run a function on the game or render thread | 21 / 0 / 22 | none | nothing | open | a frame waits for work queued to the game thread |
| Per-tick order (`SystemScheduler`) | order from declared reads and writes | 8 / 0 / 6 | none | nothing by itself; frame profiles show each system | open | a system that runs in parallel gains nothing over the sequential switch |
| General allocator (`FMemory`) | allocation behind the containers | 1 / 9 / 1 | global `operator new` | allocation counts in `AssociativeWorkloadBenchmark` | open | memory is worked (#2159, order 3) |
| Allocator checks (poison, purgatory and verify proxies) | find memory errors | 0 / 1 / 0 | AddressSanitizer build | nothing | open | a memory error that AddressSanitizer does not catch |
| Allocation tracking (`FLowLevelMemTracker`) | memory by tag | 0 / 0 / 0 | renderer memory accounting | nothing | open | a memory budget needs CPU memory by owner |
| Stack memory (`FMemStack`) | scratch freed as one | 0 / 2 / 0 | none | nothing | open | memory is worked (#2159, order 3) |
| Page allocator (`FPageAllocator`) | pages for stack memory | 0 / 0 / 0, and `FMemStack` | none | nothing | open | stack memory is decided |
| Lock-free lists and fixed-size allocators | recycled small blocks | 0 / 5 / 4 | none | nothing | open | memory is worked (#2159, order 3) |
| Memory views (`FMemoryView`) | a pointer with a size | 0 / 1 / 1 | `std::span` | nothing | open | archives are worked (#2159, order 3) |
| Archives (`FArchive`) | one function that reads and writes | 48 / 6 / 53 | `StreamReader` / `StreamWriter` 27 / 0 / 20 | `SceneBinarySidecarTest`, a disabled benchmark of loading 100,000 entities | open | archives are worked (#2159, order 3) |
| Callables (`TUniqueFunction`, `TFunctionRef`, `TFunction`) | move-only and borrowed callables | 9 / 6 / 2 | `std::function`, `std::move_only_function` 192 / 4 / 89 | nothing | open | a stored callable allocates in a hot loop |
| Shared ownership (`TSharedPtr` family, `TRefCountPtr`) | used by the task code | 0 / 4 / 1 | `Ref` 745 / 4 / 603; `std::` smart pointers and `Scope` 155 / 9 / 68 | nothing | open | tasks and scheduling are worked (#2159, order 3) |
| Tuples (`TTuple`, `TPair`) | key and value of a map element | 0 / 2 / 1 | `std::tuple`, `std::pair` | nothing | follows maps and sets | maps and sets are decided |
| Command execution, lazy singleton, process forking (`Misc/`) | allocator interface, event pool, thread start | 0 / 0 / 0, 0 / 1 / 0, 0 / 3 / 0 | none | nothing | open | the allocator, events or threads are decided |
| Occlusion culling | hide draws behind others: `OcclusionCuller` + `OcclusionQueryPool` (hardware queries), `GPUDrivenOcclusionPass`, `DeferredGPUOcclusionPass`, over the shared `HZBGenerator` | 4 / 0 / 0, 9 / 0 / 1, 9 / 0 / 3, 6 / 0 / 2, 8 / 0 / 3 | each other | GPU time per pass (`olo_perf_pass_timings`); no run compares the passes | open | one of the passes is changed, or a frame profile shows occluded draws as a cost |

Still to be covered for #2159: `Templates/` type traits and hashing, `HAL/` platform queries, the shared parts of
`Core/`, and the file-by-file check that nothing in the folders above is missing here.

## Maps and sets (#2162)

### Who uses them

| Owner | Key to value | Filled by | Read by | Size today |
|---|---|---|---|---|
| **Entity index**, `Scene::m_EntityMap` (`Scene.h:2751`) and the copy's own map (`Scene.cpp:604`) | `UUID` to `entt::entity` | entity creation (`Scene.cpp:672`), removal on destroy (`:1057`); swapped whole on save restore (`SaveGameSerializer.cpp:1455`) | `Contains` / `Find` on 12 lines of `Scene.cpp` and `SceneSerializer.cpp:7799`; every `GetEntityByUUID` / `TryGetEntityWithUUID` call and every walk to a transform parent | committed scenes: median 8, largest 412, `KestrelStart` 351, plus what a game spawns |
| **Snow deformer history**, `m_RuntimeSnowPrevPositions`, `m_EditorSnowPrevPositions` (`Scene.h:1969`) | `u64` to `glm::vec3` | `ProcessSnowDeformers` (`Scene.cpp:10192`), removal on destroy (`:1059`) | the same loop; `RebaseOrigin` walks all (`:4818`) | at most 2 deformers in a committed scene |
| **Boat wake history**, `m_RuntimeBoatWakeTrails`, `m_EditorBoatWakeTrails` (`Scene.h:1975`) | `u64` to `BoatWakeTrail`, about 11 KB | `BoatWakeSystem::OnUpdate` (`BoatWakeSystem.cpp:227`), removal on destroy (`Scene.cpp:1065`) | the same loop | at most 2 boats in a committed scene |
| **Material uniforms**, 14 maps in every `Material` (`Material.h:682`) | `FString` to a scalar, vector, matrix or texture `Ref` | `CreatePBR` and the import codec (1 vec3, 3 floats), `MaterialAsset` setters, the `.olomaterial` reader | `MaterialAsset` getters for the asset thumbnail; the `.olomaterial` writer | 4 to 10 entries, in 2 to 4 of the 14 maps |
| **Mesh material slots**, `MeshSource::m_Materials` (`MeshSource.h:687`) | `u32` slot to `AssetHandle` | only the `.omesh` and asset-pack readers, and copies from another `MeshSource` | both writers, `StaticMesh::SetupStaticMesh`, four copy loops | **always empty**: no import or editor path sets a slot |
| **Live bodies**, `liveEntities` (`Scene.cpp:19976`), a set | `u32` | filled and dropped once per editor frame while collider gizmos are on | three `Contains` loops after it | the scene's rigid bodies |

Reached without naming the type: `Material.cpp`, `MaterialAsset.cpp:76`, `AssetSerializer.cpp:1113`, `:1152`, `:1162`,
`:3005`, `MeshBinarySerializer.cpp:174`, `Mesh.cpp:346`, `MeshOptimization.cpp:762`, `:1240`,
`CrowdFarGeometry.cpp:276`, `CrowdMidGeometry.cpp:27`, `MeshSource.cpp:502`, `SaveGameSerializer.cpp:1455`.
`MaterialTable::GetMaterials()` (`MaterialAsset.h:135`) looks the same at a call site but is a `std::map`.

Other dependencies:

- **Build lists**: `OloEngine/src/CMakeLists.txt:626` to `:633`. No build option selects a variant.
- **Bit arrays and sparse storage** have no user of their own. Only the map and set library includes them, and
  `ContainerTest.cpp` names them.
- **Type traits**: `Material`'s relocation trait is derived from its maps' (`Material.h:750`).
- **Tests**: `ContainerTest.cpp`, `WaterWakeBuoyancyTest.cpp:292` and `:319`. `OwnedContainerInvariantsTest.cpp` pins
  `TArray` and `FString` rules only.
- **Tools**: `tools/container-audit/run.py` searches for the names. No generated code, script binding or debugger
  visualiser refers to them.
- **Docs**: ADR 0012, `engine-owned-containers.md` and CLAUDE.md say every map is `std::`. The users above are the
  exceptions; the set in `Scene.cpp` was added on 2026-11-23, after that rule.

### What each user needs

| Need | Entity index | Snow history | Wake history | Uniforms | Mesh slots | Live bodies |
|---|---|---|---|---|---|---|
| A reference stays valid across an insert | no: each result is read before anything is added | no: written through at once | within one loop turn, which inserts nothing | no: see below | no | no |
| Order of a walk is visible | never walked | no: each value gets the same shift | no: each value gets the same shift | **yes: `.olomaterial` files and packs** | **yes: `.omesh` files and packs** | never walked |
| Owner may be moved bitwise | no | no | no | **yes: `TArray<Material>`** (`AnimatedModel.h:174`, `Components.h:8020`) | no | no |
| Value is expensive to move | no | no | **yes, about 11 KB** | no | no | no |
| Reads from several threads at once | **yes**: audio, CPU particles and flocking compose world positions side by side | no | no | no | no | no |
| Any `u64` is a legal key | yes: scenes contain hand-numbered IDs as well as random ones | yes | yes | not applicable | keys 0 to 65535 with gaps | not applicable |
| Typical change | grows entity by entity, one removal per destroy | stable | stable | written once at load | written once at load | rebuilt each frame |
| Cheap whole-map swap | yes, save restore | no | no | copied with every by-value `Material` | copied per overlay and LOD | no |

- **References that leave the owner.** Eight `Material` getters return a reference into a map
  (`GetVector2` to `GetMatrix4`). Their only production caller, `MaterialAsset.cpp:76`, copies the value at once. The
  reference is good until the next `Set` of a uniform of the same type; nothing states that in the header.
- **Uniforms are not read when drawing.** The comment at `Material.h:680` says every draw call reads them. No draw,
  sort or upload path does: the renderer uses the typed factors and texture members. The maps cost memory and time in
  each `Material` made or copied, not in lookup.
- **Ten of the 14 uniform maps have no production writer** except the `.olomaterial` reader, and `TextureCubemap`
  uniforms have none at all.

### Order that reaches a file

Three writers walk a map and write what they meet, without sorting: the `.olomaterial` text, also stored in packs
(`AssetSerializer.cpp:1113` on), the pack's mesh record (`AssetSerializer.cpp:3302`) and `.omesh`
(`MeshBinarySerializer.cpp:314`). Readers look entries up by key, so any order loads correctly. What depends on order:

1. loading a file and saving it unchanged must not change it, and
2. one input must cook to the same bytes on Windows and Linux.

With a container whose order depends on hashing, neither holds by itself. **The writers should sort by key**, whichever
container is chosen. That moves entries once in existing `.olomaterial` files when they are next saved. It changes no
`.omesh` file or pack, since mesh slots are always empty.

Save games and replays do not depend on any of these maps: the entity index is rebuilt on load and never walked, and
the histories are not saved.

### Tests

[`AssociativeCallerContractsTest.cpp`](../../OloEngine/tests/Containers/AssociativeCallerContractsTest.cpp) checks the
needs above through `Material`, `MeshSource` and `Scene`;
[`BoatWakeTrailHistoryTest.cpp`](../../OloEngine/tests/Functional/AnimationPhysics/BoatWakeTrailHistoryTest.cpp) through
the published wake;
[`MaterialAssetRoundTripTest.cpp`](../../OloEngine/tests/Rendering/PropertyTests/MaterialAssetRoundTripTest.cpp) through
a saved material. None names a container type, so they judge a replacement as well. Snow history has no test of its
own: its output exists only on the GPU, and its need (find, overwrite, remove) is a subset of the others'.

### Measurements

[`AssociativeWorkloadBenchmark.cpp`](../../OloEngine/tests/Containers/AssociativeWorkloadBenchmark.cpp) runs the four
workloads: material lookup, scene copying, snow deformation and boat wakes. Per row it prints median and minimum time
per operation, allocation count, bytes and peak bytes. One run measures one build; the header of the file says how a
candidate build is made.

Protocol for the comparison: Release, one worktree per candidate, configured with
`-DOLO_TESTS_COUNT_OPERATOR_NEW=ON` so that candidates allocating through `operator new` are counted too. Run the builds
in alternating order at least five times on an idle machine, with one pair of identical builds as the control.

**Baseline: not run yet.** No row in this section is filled until it comes from a run.

### Recommendation

Provisional until the measurements are in. The owner decides.

1. **Entity index, snow history, live bodies: `std::unordered_map` / `std::unordered_set`.** They need nothing special,
   374 production files already use these types, and no code has to be written. An engine-owned table would have to
   show a frame-time gain in `Scene::Copy`, `PropagateWorldTransforms` or lookup that is above noise at 412 entities, not
   only at 10,000.
2. **Wake history: the same type.** It adds a requirement the others lack, that adding a boat does not move 11 KB
   values, and node-based storage meets it.
3. **Material uniforms: not a hash map.** With 4 to 10 entries, a need for bitwise relocation (which libstdc++'s
   `std::unordered_map` does not meet) and an order that reaches files, a `TArray` of name and value kept sorted by name
   fits all three. Decide first whether the maps nothing writes should exist.
4. **Mesh slots: decide whether to keep the feature.** Nothing fills them. If they stay, a sorted `TArray` gives the
   writers their order. If not, removing them changes the `.omesh` and pack formats.

This gives two paths: a hash map for lookup by ID, and a sorted array for a few named values whose order is saved. If
the owner accepts it, the map and set library, bit arrays and sparse storage lose their last users.

**Look again when** a measured frame shows entity lookup as a cost, or a new user needs iteration speed over thousands
of entries.
