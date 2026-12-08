# Clang thread-safety coverage

Use `TUniqueLock<FMutex>` for code that accesses an `OLO_GUARDED_BY` field. Name the
specific mutex instance in the annotation and audit every reader and writer before
adding it. The attributes in `Core/ThreadSafetyAnnotations.h` are active in Clang
and clang-cl and expand to nothing in GCC and MSVC.

Use `OLO_RELEASE_CAPABILITY` for lock release annotations. CMake defines
`OLO_RELEASE` for the Release configuration, and thread-safety headers must
preserve that setting.

## Task dispatch and scheduler

| Mutex | State it protects | Accessing threads | Coverage |
| --- | --- | --- | --- |
| `FNamedThreadQueue::m_Mutex` | Main and local deques at both priorities | Any producer enqueues. The named thread drains its own work, and cross-thread consumers can drain the main queues. Pending checks also take the mutex. | Annotated |
| `FScheduler::m_WorkerThreadsCS` | Worker lifecycle, including the thread array and setup and teardown of worker storage | Lifecycle callers take it to start, stop, or restart. Workers also access their own published storage during execution. | Unannotated. Restart takes the recursive mutex across stop and start. |
| `FSchedulerTls::FImpl::s_ThreadTlsValuesMutex` | Live TLS registry and application of pending inserts and deletes | Participating threads update on first use and exit. The restart path walks the registry. A failed try-lock puts work on a lock-free pending queue. | Unannotated |
| `FOversubscriptionLimitReached::m_CriticalSection` | Callback list | Registrants and clearers modify it. A thread entering oversubscription can broadcast while waiting. | Unannotated. The ParkingLot wait path requires an OS lock here. |
| `TPrerequisites::m_Mutex` | Per-task prerequisite array | Dependency setup and execution or retraction access it. The task starts with the mutex held and explicitly hands off ownership. | Unannotated |
| `TSubsequents::m_Close.Mutex` | Per-task subsequent array and closure transition | Threads attaching a dependency add to the array. Task completion closes and takes it. The `IsClosed` fast path reads the atomic outside the mutex. | Unannotated |
| `GameThreadCall::Mutex` | Call state, queued work, result and exception after publication | The waiting caller can abandon pending work. The game thread claims the work and publishes completion. | Unannotated |
| `FPostedWorkRegistry::Mutex` | Pending registry and the claim and move of each posted operation | Posting threads add entries. The game-thread queue or teardown drains them. | Unannotated |

Named-thread task bodies execute after the queue lock is released. The queue's
event count and return flag synchronize independently of the deques. The worker
queues use separate lock-free protocols.

## Asset loading and streaming

| Mutex | State it protects | Accessing threads | Coverage |
| --- | --- | --- | --- |
| `RuntimeAssetSystem::m_StateMutex` | Running flag, live and abandoned load records, load-set counters, stopped-request count and test hooks | Callers queue, cancel, query, stop and collect. The game thread integrates results. Workers use the atomic load ticket and callbacks captured at launch. | Annotated |
| `EditorAssetSystem::m_LoadTasksMutex` | Task handles and ordering of queue submission against stopping | Submitters and shutdown callers take it. Workers read the atomic running flag independently. | Unannotated |
| `EditorAssetSystem::m_ReadyAssetsMutex` | Ready assets | Worker tasks publish completed one-phase load results. The game thread drains them. | Unannotated |
| `EditorAssetSystem::m_PendingRawAssetsMutex` | Pending raw assets | Workers publish prepared data. The game thread drains and finalizes it. | Unannotated |
| `EditorAssetSystem::m_LoadedAssetsMutex` | Loaded-asset snapshot | The asset manager replaces the snapshot. The former scan has no active reader. | Unannotated |
| `EditorAssetSystem::m_PendingAssetsMutex` | Set of handles used to suppress duplicate queued requests | Submitters insert a handle. The load task removes it when processing begins. | Unannotated |
| `RuntimeAssetManager::m_AssetsMutex` | Loaded and memory asset caches, scene texture cache and pack revision | Asset callers read the caches. Cancellation and game-thread integration hold it across the load-state call. Pack eviction and shutdown update the caches. | Unannotated |
| `RuntimeAssetManager::m_PacksMutex` | Loaded packs and their metadata index | Packed load workers and synchronous callers snapshot metadata and open independent readers under a shared lock. Pack registration, eviction and shutdown write under an exclusive lock. | Unannotated |

The audit includes manager locks taken directly by cooked load workers and by
cancellation and integration. Representation stream admission and residency
accounting are game-thread-owned. Workers update its atomic telemetry.

## Compiler check

Clang builds enable `-Wthread-safety` on all three engine libraries. On Linux
Clang with `BUILD_TESTS` enabled, CMake compiles `cmake/CompileChecks/ThreadSafety.cpp`
using the engine mutex and scoped lock. Clang's diagnostic verifier requires the
unguarded write warning and rejects a warning on the guarded write. The check
runs during configure in CI.

This pass models scoped ownership. Raw `Lock` and `TryLock`, dynamic guards,
recursive and shared ownership, and cross-thread handoffs still need an explicit
analysis model before adding guarded fields to code that uses them.
