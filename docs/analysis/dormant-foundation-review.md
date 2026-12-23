# Dormant foundation review

Keep the current implementations in place until the owner decides. Of 30 proposals, 15 reserve a distinct
capability for a specific need, nine consolidate overlapping contracts and six retire a redundant path.
None has enough evidence for immediate integration. The first measurements worth collecting are CPU time
spent finishing abandoned loads and the gap between allocated and used array storage during resort reloads.

## Scope and evidence

This is the dormant part of the [capability register](engine-capability-register.md) at `4e1394156e`.
The unit of review is a capability. A file can contain both an inactive operation and a live type or symbol.
The table accounts for 40 files (9,333 physical lines, including comments and blanks). The
[dependency inventory](#dependency-inventory) accounts for the other 131. Together they cover all 171 tracked
files (64,594 lines) in the eleven folders under `OloEngine/src/OloEngine/`. Line totals measure review scope.
They are **not** estimates of removable code.

- Enumerate the files with `git ls-files`. Search tracked code for declarations, aliases, factories, macros
  and member calls, then follow the return type through templates, `auto`, accessors and range loops.
  For example, `CrowdMidGeometry.cpp:27` iterates mesh slots without naming the map.
- Check engine, editor, runtime, server, KestrelProject and UIDataProject, including generated component,
  scene, save and script bindings, OloHeaderTool, audit tools and tests. The container audit mentions types
  as search terms. No generated binding or tool supplied a missing production caller for the rows below.
- Compare `OloEngine/src/CMakeLists.txt:350–365,605–694,1716–1768` with includes and definitions.
  Fifteen headers have no explicit entry, including live `Async.h` and unused `Queue.h`. Windows and Linux
  select their own events, semaphores and memory backends at lines 2298–2319. Check both branches and the
  defaults in headers against presets and `CommonProperties.cmake:270–272`. A compiled function can still have no caller.
- This is static evidence from this checkout. Test names identify contracts, not results from this review.
  No timing, memory saving, external client coverage or behaviour under private build overrides is assumed.
  Confidence rates the recommendation. Risk describes what an uncoordinated removal could break.

## Proposals

| Capability | Files | Lines | Who uses it | Proposal | Reason | Confidence | Risk of removal |
|---|---|---:|---|---|---|---|---|
| [Range heaps](#range-heaps) | `Algo/Heapify.h`, `Algo/HeapSort.h`, `Algo/IsHeap.h` | 245 | No caller or test | Consolidate | Standard heap algorithms already serve every open queue. | High | Low for wrappers, high for BinaryHeap |
| [Stable range sorting](#stable-range-sorting) | `Algo/StableSort.h`, `Algo/Rotate.h` | 243 | Only uncalled view and sparse sort methods | Consolidate | The live stable sorts already preserve ties through the standard library. | Medium | Medium for pointer order and scratch space |
| [Reverse and duplicate lookup](#reverse-and-duplicate-lookup) | `Algo/Reverse.h` | 64 | Multi-value lookup bodies only | Consolidate | Existing range reversal can restore insertion order. | High | Medium if duplicate order changes |
| [Reverse iteration](#reverse-iteration) | `Containers/ReverseIterate.h` | 144 | View and fixed-array declarations, no adapter call | Consolidate | Standard reverse iterators cover the backward walks. | Medium | High if the header simply disappears |
| [Fixed task arrays](#fixed-task-arrays) | `Containers/StaticArray.h` | 194 | Compiled load gates and task tests | Consolidate | A standard fixed array supports indexed writes and traversal. | Medium | High for the task API |
| [General queue](#general-queue) | `Containers/Queue.h` | 341 | No include, type use or test | Retire | Each of its three modes has an existing answer. | High | Low for tracked callers |
| [Single producer](#single-producer) | `Containers/SpscQueue.h` | 282 | ConcurrentQueuesTest only | Reserve | A dedicated input thread could benefit if its handoff starts blocking. | Medium | Loss of tested move-only delivery |
| [Many producers](#many-producers) | `Containers/MpscQueue.h` | 169 | ConcurrentQueuesTest only | Reserve | Editor load completions have many writers and a possible single drain. | Medium | Loss of tested per-item delivery |
| [Closing a queue](#closing-a-queue) | `Containers/ClosableMpscQueue.h` | 250 | ConcurrentQueuesTest only | Reserve | A final drain is useful when producers race shutdown. | Medium | Loss of tested close semantics |
| [Task pipe](#task-pipe) | `Task/Pipe.h` | 283 | TaskSystemTest constructs it, task internals refer to it | Reserve | A series of writes to the same destination may need ordering. | Medium | High for task linkage |
| [Cooperative cancellation](#cooperative-cancellation) | `Task/CancellationToken.h` | 161 | TaskSystemTest only | Reserve | An already running job could stop at a cheap checkpoint. | Medium | Loss of tested cancellation |
| [Task concurrency cap](#task-concurrency-cap) | `Task/TaskConcurrencyLimiter.h` | 531 | TaskSystemTest only | Reserve | A count limit may prevent simultaneous large decodes. | Medium | Loss of tested slot release |
| [Task shared pointers](#task-shared-pointers) | `Templates/SharedPointer.h` | 346 | WaitAny and limiter, exercised by TaskSystemTest | Consolidate | The wrappers already store standard shared and weak pointers. | Medium | High for non-null and lifetime rules |
| [Borrowed references](#borrowed-references) | `Templates/RetainedRef.h` | 108 | No caller or test | Consolidate | A reference wrapper already expresses a stored non-owning reference. | High | Low if temporary rejection survives |
| [Optional sentinel](#optional-sentinel) | `Misc/IntrusiveUnsetOptionalState.h` | 117 | Container and callable signatures only | Retire | An ordinary optional already represents absence without reserving a special value. | Medium | High for dependent declarations |
| [External lock state](#external-lock-state) | `Threading/ExternalMutex.h` | 100 | ExternalMutexTest and MutexLockRateTest | Reserve | A shared state word matters only when a record cannot hold a separate lock. | Medium | Loss of tested bit sharing |
| [Recursive reader lock](#recursive-reader-lock) | `Threading/SharedRecursiveMutex.h`, `Threading/SharedRecursiveMutex.cpp` | 563 | SharedRecursiveMutexTest and MutexLockRateTest | Reserve | Only unavoidable re-entry under shared access needs both properties. | Medium | Loss of linked reader tracking |
| [Counting permits](#counting-permits) | `HAL/Semaphore.h` | 16 | SemaphoreTest only, both platform aliases | Reserve | Permits fit a fixed number of reusable resources. | Medium | Loss of platform timeout tests |
| [Process forking](#process-forking) | `Misc/Fork.h` | 334 | Scheduler and parallel loops query a flag, no transition | Retire | Ordinary thread startup covers both supported systems. | High | High for the two callers if detached blindly |
| [Fill allocated memory](#fill-allocated-memory) | `HAL/MallocPoisonProxy.h` | 236 | Uncalled EnablePoisonTests | Reserve | Byte patterns can expose reads of unwritten data. | Medium | Loss of a diagnostic |
| [Delay reuse](#delay-reuse) | `HAL/MallocPurgatoryProxy.h` | 295 | Uncalled EnablePurgatoryTests | Reserve | Holding freed blocks can expose late writes. | Medium | Loss of delayed reuse |
| [Verify allocations](#verify-allocations) | `HAL/MallocVerifyProxy.h` | 242 | Header included, no instance | Reserve | Checking the live pointer set can localize a bad free. | Medium | Loss of a targeted check |
| [Memory by owner](#memory-by-owner) | `HAL/LowLevelMemTracker.h`, `HAL/LowLevelMemTracker.cpp`, `HAL/LowLevelMemTrackerDefines.h` | 887 | No outside tags or allocation events | Reserve | Process totals cannot explain which subsystem retains memory. | Medium | Loss of attribution infrastructure |
| [Unused array capacity](#unused-array-capacity) | `Memory/ArraySlackTracking.h`, `Memory/ArraySlackTracking.cpp` | 407 | Allocator branches switched off | Reserve | Array capacity can explain a gap between live data and allocated bytes. | Medium | High if the opt-in allocator path is left behind |
| [Emergency allocation](#emergency-allocation) | `Memory/PlatformMallocCrash.h`, `Memory/PlatformMallocCrash.cpp` | 834 | Scheduler reads IsActive, no activation | Reserve | Reporting after heap failure may require separate storage. | Medium | High for scheduler linkage |
| [Scratch copies](#scratch-copies) | `Memory/MemStackUtility.h` | 148 | No calls to MemStackUtils | Retire | Local strings and spans cover current copy lifetimes. | Medium | Low for helpers, high for stack itself |
| [Platform memory include](#platform-memory-include) | `Memory/PlatformMemory.h` | 21 | MemoryCeiling test helper only | Consolidate | The generic header already provides the platform alias. | High | Low after redirecting the include |
| [Byte views](#byte-views) | `Memory/MemoryFwd.h`, `Memory/MemoryView.h` | 329 | MemoryViewTest only | Consolidate | A checked span covers the bytes borrowed by codecs and saves. | Medium | Medium for slicing semantics |
| [Memory images](#memory-images) | `Serialization/MemoryLayout.h` | 1309 | Archive and container declarations, no image producer | Retire | Explicit fields already carry persistent data across builds. | Medium | High for templates and layout macros |
| [Allocator commands](#allocator-commands) | `Misc/Exec.h`, `Misc/Exec.cpp` | 134 | Live allocator base, unused command dispatch | Retire | The server already registers and dispatches text commands. | Medium | High for the base class and destructor |

## Evidence and trade-offs

### Range heaps

The three headers export range and projection overloads. No call to those, to `TArray` heap members or to
their validation helpers turned up. `Array.h:2097–2489` implements its own sifts. `IntroSort.h:58` does call
`BinaryHeap.h:182` at its depth limit, so preserve that fallback. `GoapPlanner.cpp:88` and
`KestrelGuestRouting.cpp:202,264` order the cheapest entry first. `KestrelPisteRouting.cpp:107,168` needs both
directions. `KestrelGuests.cpp:259–265,629` also pushes and pops wakes with a comparator. Keep the existing
standard queues and range operations, including their tie rules.

**Strongest objection.** A future indexed erase could justify the array's index-returning push. None of these
callers asks for it.

### Stable range sorting

`ArrayView.h:865,883` and `SparseArray.h:1045` reach the merge in `StableSort.h:36` and its internal rotation.
No view sort, stable key or value sort, or standalone rotation surfaced. `NavigationSystem.cpp:69` sorts an
owning array through `Array.h:2079–2086`. `KestrelGuests.cpp:413` and `KestrelOverlays.cpp:336` use
`std::stable_sort` directly. Use that contract for equal keys and keep the view's pointer dereference adapter
if exposed.

**Strongest objection.** In-place rotation avoids a potentially large temporary allocation. Recheck if the
guest sort hits a scratch limit.

### Reverse and duplicate lookup

`Map.h:1800,1820,1834` reverses collected matches when order matters. `ContainerTest.cpp:118` inserts
duplicate keys but does not request that reversal. No production `TMultiMap` lookup surfaced.
`VisualScriptVM.cpp:758` reverses part of a stack and `KestrelConstructionShape.cpp:196` flips a footprint
with `std::reverse`. The same iterator operation suffices on the collected values.

**Strongest objection.** A future multi-value reader could rely on the current order, so pin it before
changing the implementation.

### Reverse iteration

`ArrayView.h:810–818` and `StaticArray.h:130–144` name `TReversePointerIterator`. The free `ReverseIterate`
adapter at line 141 has no caller. `GoapPlanner.cpp:210` and `KestrelTrailTool.cpp:40` already use reverse
iterators. Keep `Array.h:1980–1986` mutation checks separate.

**Strongest objection.** The small pointer iterator works for ranges with fewer iterator operations than
standard adaptors require. Check those signatures first.

### Fixed task arrays

`Task.h:301–321` fills a `TStaticArray` of prerequisite pointers. `TaskPrivate.h:274` iterates it.
`CancellableLoadSet.h:133–136` passes the returned value directly, but only when a start gate is supplied.
`RuntimeAssetSystem.cpp:112` and `SceneStreamer.cpp:682` take it from test hooks.
`RuntimeAssetLoadCancelTest.cpp:154` and `TaskSystemTest.cpp:408` exercise those paths. The same fixed-count
contract fits `std::array` as in `KestrelConstruction.h:85`.

**Strongest objection.** External users could rely on the exact return type, `Num()` or in-place construction.
Keep the existing interface until those dependencies are checked.

### General queue

`EQueueMode` includes single-threaded, one producer (default) and many producers at lines 35–62. The header
has no build-list entry either. `ShaderGraphEditorPanel.cpp:1180` uses a local FIFO. The next two rows cover
concurrent delivery. KESTREL's wake order depends on time, so a FIFO would lose information.

**Strongest objection.** One API would let a generic client switch producers at compile time. No client
switches modes.

### Single producer

`ConcurrentQueuesTest.cpp:41–121,475` covers `TSpscQueue` including move-only values.
`ServerConsole.cpp:94–96,132–148` swaps a whole batch under a lock. Try this queue if that lock delays input
and one writer and one reader can be guaranteed. Preserve the batch boundary. KESTREL's routing work is
ordered by cost and has no such boundary.

**Strongest objection.** Individual pops may cost more than one swap.

### Many producers

`TMpscQueue` offers dequeue and peek at lines 95–136. `EditorAssetSystem.cpp:84,159–160,214–224` launches
jobs, pushes responses under a mutex and drains them together. Compare only if workers stall there during a
large project load and a single consumer is confirmed. Include a KESTREL project load.

**Strongest objection.** `InterZoneMessageBus.h:64–102` moves a snapshot and rejoins leftovers ahead of new
traffic. Per-item dequeue alone cannot preserve that contract.

### Closing a queue

`Enqueue` can fail and `Close` consumes accepted items (`ClosableMpscQueue.h:95,153,232`, tests at
`ConcurrentQueuesTest.cpp:242–294`). Revisit if editor shutdown must accept results until one cut-off while
closing a KESTREL project.

**Strongest objection.** `EditorAssetSystem.cpp:25–45` already tracks pending work. A terminal close does not
replace routine frame drains or joining workers.

### Task pipe

`TaskPrivate.cpp:113,118` calls into the pipe. Only `Pipe.h:157,182` sets it on a task.
`TaskSystemTest.cpp:494–566` exercises the serial path. `SaveGameManager.cpp:788–810,1457` tracks busy slots
and launches writes. Revisit for ordered saves to one resort slot if two submissions can finish in reverse
order. Compare with an explicit prerequisite between writes.

**Strongest objection.** Serializing every slot together would delay independent work, and order alone does
not make writes atomic.

### Cooperative cancellation

`CancellationToken.h:57–78` holds a flag. `CancellableLoadSet.h:123,166–186,219` cancels queued work or
abandons a running result and tracks it to completion. If a cancelled region load during a resort switch keeps
spending CPU time, test polling between decode blocks. Keep ticket state, lifetime and byte accounting.

**Strongest objection.** No polling point helps an indivisible read, and a second cancellation state can
disagree with the ticket.

### Task concurrency cap

`Push` and `Wait` at lines 510–522 govern tasks. `RuntimeAssetSystem.cpp:198–213` reports pending sizes and
`SceneStreamer.cpp:538` counts bytes. Revisit if concurrent loads still exhaust temporary memory when opening
a resort under those budgets. Compare peak bytes and completion time for bounded batches.

**Strongest objection.** Tasks of different sizes use the same slot. A byte budget may be more accurate.

### Task shared pointers

`Task.h:396` uses `auto` with `MakeShared`. `TaskSystemTest.cpp:833–851` calls that wait, and the limiter at
lines 136,499,528 needs shared-from-this and a non-null reference. Neither path has a production caller. Use
standard shared ownership as in `Pipe.h:252` and KESTREL's `GroundCache`
(`KestrelConstructionComponent.h:302`), keeping the non-null check at construction.

**Strongest objection.** A nullable handle weakens that guarantee. The live intrusive `TRefCountPtr` has a
different release protocol.

### Borrowed references

`TRetainedRef` rejects temporaries even for const borrows (lines 55–57,91–92). `NodeProcessor.h:225,504`
stores `std::ref` in a reference-wrapper map. That covers stable lvalues. KESTREL construction holds on to its
ground cache through shared ownership, which a borrow cannot provide.

**Strongest objection.** A named borrow can make a lifetime obligation more obvious at an API boundary.

### Optional sentinel

The tag constructor is private. Its two friends are only declared (`IntrusiveUnsetOptionalState.h:70–91`).
Arrays, views, sparse storage, maps and functions expose hooks but no optional implementation selects them.
`RuntimeAssetSystem.h:86` and `KestrelConstruction.cpp:121` use `std::optional`. Retire only the unused
protocol together with those signatures.

**Strongest objection.** A packed array of optional values might save one flag and padding per element.

### External lock state

`TExternalMutex` locks through caller-owned state (`ExternalMutexTest.cpp:57–65,201–202`). `Mutex.cpp:17`
already uses the underlying intrusive mechanism. Revisit for a dense table of individually locked asset
records if lock storage dominates memory. KESTREL's `GroundCache` has one mutex beside a height array
(`KestrelConstructionGround.cpp:90–91`).

**Strongest objection.** Sharing bits couples lock operations to unrelated state changes.

### Recursive reader lock

`SharedRecursiveMutex.h:59–65` passes a per-acquisition link. `AssetManagerBase.h:341–383` already separates
readers and writers. `Scheduler.cpp:444,643` uses exclusive recursion. Revisit if an asset callback must
reacquire a shared lock while reading the same registry. No nested reader requirement emerged in the resort
ground cache.

**Strongest objection.** Splitting locked helpers can avoid recursion and keep self-deadlock diagnostics.

### Counting permits

`WindowsSemaphore.h:59–69,145,196` uses a system handle. `LinuxSemaphore.h:25,55,74–77` wraps
`std::counting_semaphore` and ignores the second count. `VirtualGeometryPageStore.cpp:544–551,909–912` waits
for work **or** stop. Revisit if resort streaming needs a hard cap on borrowed buffers.

**Strongest objection.** Permit counts cannot encode shutdown by themselves. Check maximum count and timeout
semantics on both systems first.

### Process forking

`Scheduler.cpp:438` short-circuits on `PlatformProcess.h:70–74` returning true. `ParallelFor.h:91` can read
the flag but no code outside the helper sets it. `Thread.h:222–225` ignores forkability and creates a runnable
thread. Neither the server nor a KESTREL job restarts workers in a forked child. Keep normal startup and
remove the conditional protocol only as a unit if approved.

**Strongest objection.** A future Linux server that forks after loading shared data would need explicit child
initialization.

### Fill allocated memory

`UnrealMemory.cpp:101–129` installs this wrapper only on request. The fill switch defaults on in Debug and
Release (lines 24–29 of the header). Revisit for a repeatable KESTREL load discrepancy that depends on prior
heap contents.

**Strongest objection.** Filling changes the evidence and can hide the original symptom. Start with a small
deterministic reproduction.

### Delay reuse

`OLO_MALLOC_PURGATORY` defaults on in Debug and Release, but `UnrealMemory.cpp:65–97` still needs a caller to
install it. Revisit for a stale asset write after resort unload that cannot be reproduced under
AddressSanitizer.

**Strongest objection.** Retaining freed blocks increases peak memory during the very unload being
investigated.

### Verify allocations

`OLO_MALLOC_VERIFY` defaults on in Debug. Lines 53–78 check duplicate allocations and unknown frees.
`UnrealMemory.cpp:8–10,158–163` includes the header and installs the base allocator without a verify switch.
Revisit if the task allocator reports a mismatched free during a resort reload and the sanitizer misses it.

**Strongest objection.** Per-allocation locking would distort a concurrency failure. A narrow allocator test
may be enough.

### Memory by owner

`ENABLE_LOW_LEVEL_MEM_TRACKER` normally permits compilation outside Dist (defines, lines 44–52). No external
scope or call feeds lines 217 and 287. `InheritedContext.h:32–33` has a separate, off-by-default switch.
`GameFixture.cpp:318` samples process stats and `RendererMemoryBudget.cpp:722–727` records a graphics budget.
Revisit when repeated resort loads grow CPU memory beyond what those counters explain.

**Strongest objection.** Uninstrumented third-party and standard allocations could dominate the increase.

### Unused array capacity

Both defaults in `ArraySlackTracking.h:29–33` are zero. No tracked preset enables the switch.
`ContainerAllocationPolicies.h:382–427,718–728` gates free, resize and usage reporting. Compare capacity and
count first on KESTREL construction records and undo history (`KestrelConstructionComponent.h:269–271`).
Revisit if retained capacity accounts for a material share of a memory overrun.

**Strongest objection.** Local counts may answer the question without changing allocation headers throughout a
build.

### Emergency allocation

`Scheduler.cpp:199,224` checks the flag on thread entry and exit. `PlatformMallocCrash.cpp:199,304–315` reads
and sets it, but no caller invokes `SetAsGMalloc`. Its body marks the thread and flag. It does not itself
install a replacement. `GenericPlatformMemory.cpp:260–291` already reports exhaustion. Revisit if a failed
resort load loses that report because allocation fails again.

**Strongest objection.** A preallocated fixed report might need no emergency allocator.

### Scratch copies

Lines 25–143 copy strings and spans into a stack. Formatting first builds a `std::string` at line 91.
`KestrelConstruction.cpp:401,441` formats a message or borrows points. Neither needs a stack-bound copy.
Preserve the mark in `ParallelFor.h:296`.

**Strongest objection.** If a worker needs thousands of temporary strings with the same lifetime, allocating
together could help.

### Platform memory include

Lines 6–21 forward to `GenericPlatformMemory.h:748`. `GameFixture.cpp:82,318` uses the same constants and
statistics directly, also useful for a resort stress run. Both platforms still need their own backend
implementations.

**Strongest objection.** A stable include insulates tests from future backend selection changes.

### Byte views

`MemoryFwd.h:15` aliases `TMemoryView`. No production factory, mutable alias or copy surfaced.
`ImportedMaterialCodec.cpp:498` and `SaveGameManager.cpp:457,527` accept `std::span<const u8>`. Preserve
bounds checks at the reader, including for resort saves.

**Strongest objection.** Clamped slices, intersection and byte comparison (`MemoryView.h:89–196`) need
explicit helpers or tests. Plain `subspan` requires valid bounds.

### Memory images

`Archive.h:33–35` and the layout declarations in bit and set storage keep these names visible. `Map.h:1260`
and `SparseArray.h:1352–1361` expose image writers, but `MemoryLayout.h:471` discards the bytes. No production
call initiates a freeze or restore. `KestrelConstructionSave.cpp:36` serializes bounded rows and
`ImportedMaterialCodec.cpp:498` reads an explicit format. Preserve the archive and container contracts.

**Strongest objection.** A measured startup bottleneck could justify a separate, directly mapped cache with
validated layouts.

### Allocator commands

`MemoryBase.h:63–64,188–190` makes `FMalloc` an `FExec`. Its destructor is defined at `Exec.cpp:10`. The
editor, development and runtime dispatch at lines 16–30 defaults off in Dist. Proxy forwarding has no
initiating caller. If approved, retire that dispatch together with the overrides.
`ServerConsole.cpp:176,243,290–296` can register an explicit diagnostic if a resort server needs one.

**Strongest objection.** A crash path may need diagnostics without the console, and changing a virtual base
affects every allocator.

## Dependency inventory

These files support a production path or its compilation. The evidence identifies the dependency that kept
each group out of the proposals. It does not imply every overload runs. A mark can exist without a scratch
allocation and an internal heap can run without a public heap call.

| Capability | Files | Evidence |
|---|---|---|
| Sorting and search | `Algo/Sort.h`, `Algo/IntroSort.h`, `Algo/BinaryHeap.h`, `Algo/BinarySearch.h`, `Templates/IdentityFunctor.h`, `Templates/Invoke.h`, `Templates/Less.h`, `Templates/Projection.h`, `Templates/ReversePredicate.h`, `Templates/Sorting.h` | ParticleEmitter.cpp:64 and ParkingLot.cpp:592 sort. Sort.h:24–61 calls introsort. Its depth fallback uses projection and reversed comparison in BinaryHeap.h:81,194. EmissionShape.h:254,341,370 uses lower bounds. Less forwards the trait and HazardPointer.h:615 sorts a range. |
| Sequences and strings | `Containers/Array.h`, `Containers/ArrayView.h`, `Containers/ContainerElementTypeCompatibility.h`, `Containers/ContainerFwd.h`, `Containers/ContainerAllocationPolicies.h`, `Containers/String.h` | Renderer3DMeshSubmission.cpp:2353 passes a worker view. ArrayView.h:84,114 checks compatibility. GPUFluidSolver.h:144 and GPUFluidSolver.cpp:731–734,793 write and read the inline array alias from Array.h:2634. KestrelResearch.cpp:99 reads string references. Forward aliases and allocator defaults are compile dependencies. |
| Integer sequences | `Templates/IntegerSequence.h` | Tuple.h expands tuple elements. StaticArray.h:52 also uses the sequence for in-place construction. |
| Maps and sets | `Containers/BitArray.h`, `Containers/Map.h`, `Containers/Set.h`, `Containers/SetUtilities.h`, `Containers/SparseArray.h`, `Containers/SparseSet.h`, `Containers/SparseSetElement.h`, `Templates/Tuple.h`, `Templates/TypeHash.h` | Scene's entity index and material maps store pairs in a set. Set.h:24 selects sparse storage and SparseArray.h:598 selects bit flags. Hashing, element IDs and pair layout support lookup and iteration. ContainerTest.cpp:37–120 exercises the layers independently. See the register for the six owners. |
| Lists and deques | `Containers/Deque.h`, `Containers/IntrusiveLinkedList.h`, `Containers/LinkedList.h` | VirtualGeometryPageStore.cpp:550–551,806 drains and appends requests. Scheduler.h:93 embeds links in thread state and Scheduler.cpp:718 walks them. DialogueTreeAsset.h:27,86 exposes its double list through GetNodes(). |
| Worker queues | `Containers/ConsumeAllMpmcQueue.h`, `Containers/FAAArrayQueue.h`, `Containers/HazardPointer.h`, `Task/LocalQueue.h` | Scheduler.cpp:155–175 drains thread registration changes in batches. LocalQueue.h:190 selects the overflow queue whose enqueue and dequeue protect nodes at FAAArrayQueue.h:146,247. Neither path uses the three test-only queues. |
| Task execution | `Task/Scheduler.h`, `Task/Scheduler.cpp`, `Task/LowLevelTask.h`, `Task/Task.h`, `Task/TaskPrivate.h`, `Task/TaskPrivate.cpp`, `Task/ExtendedTaskPriority.h`, `Task/TaskShared.h`, `Task/WaitingQueue.h`, `Task/WaitingQueue.cpp`, `Task/Oversubscription.h`, `Task/InheritedContext.h`, `Task/ParallelFor.h`, `Task/ParallelFor.cpp` | Application.cpp:101 starts workers. TaskPrivate.h:450,800,940 handles priority, routing and state changes. Scheduler.h:295 owns the aligned wait nodes. ParallelFor.h:295–296 restores context. ManualResetEvent.cpp:27 accounts for a blocked worker. |
| Named threads | `Task/NamedThreads.h`, `Task/NamedThreads.cpp`, `Task/GameThreadCall.h` | AssetPackBuilder.cpp:238 posts a callback. NamedThreads.h:376,494 waits and records the thread ID via NamedThreads.cpp:22. AudioEngine.cpp:238 and NetworkThread.cpp:117 get tokens through a queue. |
| Futures and callables | `Async/Async.h`, `Async/Future.h`, `Templates/Function.h`, `Templates/FunctionWithContext.h` | ShaderWarmup.cpp:412–429 obtains and retains a future from task execution. ParkingLot.h:101,166 takes callbacks with context. A header include in ComputeShader.cpp alone would not demonstrate an async launch. |
| Task storage | `Experimental/ConcurrentLinearAllocator.h`, `Task/TaskDelegate.h`, `Task/SmallTaskAllocator.h`, `Misc/Launder.h` | LowLevelTask.h stores a task delegate. Oversized captures allocate and free at TaskDelegate.h:262,299. Lines 421–426 recover the stored object. TaskPrivate.h:1183–1198,1234–1249 allocates small tasks and events. |
| Reference counts and traits | `Templates/RefCounting.h`, `Templates/RefCounting.cpp`, `Templates/UnrealTemplate.h`, `Templates/UnrealTypeTraits.h`, `Misc/EnumClassFlags.h` | Task.h:169 and ParallelFor.h:212,258 retain task data. RefCounting.h:97–100 calls the assertion helper. Forwarding, relocation checks and flag operators are compiled into task and array code. ParkingLot.cpp:60 defines its own pointer of the same name. |
| General memory | `Memory/AlignmentTemplates.h`, `Memory/FMemory.inl`, `Memory/GenericPlatformMemory.h`, `Memory/GenericPlatformMemory.cpp`, `Memory/MallocAnsi.h`, `Memory/MallocAnsi.cpp`, `Memory/Memory.h`, `Memory/MemoryBase.h`, `Memory/MemoryOps.h`, `Memory/Platform.h`, `Memory/PlatformMemoryBackend.h`, `Memory/UnrealMemory.h`, `Memory/UnrealMemory.cpp` | Container growth and element relocation reach the inline allocation API. UnrealMemory.cpp:158–163 chooses the base allocator. MallocAnsi.cpp:199,227 reports exhaustion. GenericPlatformMemory.cpp:147 reads platform stats, also consumed by GameFixture.cpp:318. |
| Scratch lifetime | `Memory/MemStack.h`, `Memory/MemStack.cpp`, `Memory/PageAllocator.h` | ParallelFor.h:296 creates a mark and MemStack.cpp:20 initializes the page pool. The allocation paths at lines 48–65 need a push. No production scratch payload was found. A live mark does not establish a saving. |
| Block reuse | `Memory/LockFreeList.h`, `Memory/LockFreeList.cpp`, `Memory/LockFreeFixedSizeAllocator.h`, `Memory/NoopCounter.h` | EventPool.h:118 recycles events. SmallTaskAllocator.h:66 uses the thread cache. PageAllocator.h:50–52 selects the counter. The limiter's separate FIFO would not prove production use. |
| Events and parking | `HAL/Event.h`, `HAL/Event.cpp`, `HAL/EventCount.h`, `HAL/EventPool.h`, `HAL/ManualResetEvent.h`, `HAL/ManualResetEvent.cpp`, `HAL/ParkingLot.h`, `HAL/ParkingLot.cpp`, `Misc/LazySingleton.h`, `Threading/WordMutex.h` | ParallelFor.h:412 owns a pooled signal. EventPool.h:90 reaches the singleton. NamedThreads.h:453 uses counted wakeups. Shared and intrusive locks park at an address. ParkingLot.cpp:289,375 locks the bucket. |
| Thread startup | `HAL/PlatformMisc.h`, `HAL/PlatformProcess.h`, `HAL/Runnable.h`, `HAL/RunnableThread.h`, `HAL/RunnableThread.cpp`, `HAL/Thread.h`, `HAL/ThreadManager.h` | Scheduler.cpp:410 starts workers through Thread.h:222–236, which creates runnable threads and applies affinity. RunnableThread.cpp:30,61 registers threads with the manager. Platform calls select the host implementation. |
| Locks | `Threading/IntrusiveMutex.h`, `Threading/LockDebug.h`, `Threading/LockDebug.cpp`, `Threading/LockTags.h`, `Threading/Mutex.h`, `Threading/Mutex.cpp`, `Threading/RecursiveMutex.h`, `Threading/RecursiveMutex.cpp`, `Threading/SharedLock.h`, `Threading/SharedMutex.h`, `Threading/UniqueLock.h` | Mutex.cpp:17 enters the slow path. Scheduler.cpp:444 locks recursively. AssetManagerBase.h:341–383 takes read and write guards. SharedMutex.h:78,139 calls the debug checks when enabled. |
| Archives and streams | `Serialization/Archive.h`, `Serialization/ArchiveExtensions.h`, `Serialization/AssetPackFile.h`, `Serialization/FileStream.h`, `Serialization/FileStream.cpp`, `Serialization/StreamReader.h`, `Serialization/StreamReader.cpp`, `Serialization/StreamWriter.h`, `Serialization/StreamWriter.cpp` | ClientReplicationDriver.cpp:194,238 writes and reads memory archives. KestrelConstructionSave.cpp:36 serializes records. AssetPackBuilder.cpp:901,1090 writes through a file stream with the pack header. |
| Asset formats | `Serialization/GroomBinaryFormat.h`, `Serialization/GroomBindingBinaryFormat.h`, `Serialization/ImportedMaterialCodec.h`, `Serialization/ImportedMaterialCodec.cpp`, `Serialization/LightmapBinaryFormat.h`, `Serialization/MeshBinaryFormat.h`, `Serialization/MeshBinarySerializer.h`, `Serialization/MeshBinarySerializer.cpp`, `Serialization/VolumeBinaryFormat.h`, `Serialization/ZlibSection.h`, `Serialization/ZlibSection.cpp` | GroomSerializer.cpp, GroomBindingSerializer.cpp, LightmapSerializer.cpp, AssetSerializer.cpp and VolumeSerializer.cpp use their binary layouts. MeshBinarySerializer.cpp uses section compression and the imported-material codec. These formats survive independently of memory images. |
