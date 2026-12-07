// @file NamedThreads.h
// @brief Named thread dispatch system (OloEngine custom implementation)
//
// =============================================================================
// ARCHITECTURE NOTES - OloEngine Named Thread System
// =============================================================================
//
// This is OloEngine's custom named thread dispatch system, inspired by but
// intentionally DECOUPLED from UE5.7's TaskGraph approach.
//
// BACKGROUND - HOW UE5.7 HANDLES NAMED THREADS:
// ---------------------------------------------
// In UE5.7, tasks destined for named threads (GameThread, RenderThread, etc.)
// are still routed through the legacy FTaskGraphInterface system. When you
// create a task with an EExtendedTaskPriority like GameThreadNormalPri:
//
//   1. FTaskBase::Schedule() checks IsNamedThreadTask()
//   2. If true, it calls FTaskGraphInterface::Get().QueueTask(TaskGraphTask)
//   3. TaskGraph maintains separate queues for each named thread
//   4. Named threads call FTaskGraphInterface::ProcessThreadUntilIdle()
//
// This creates a tight coupling between the "new" task system (UE::Tasks)
// and the "legacy" TaskGraph (FTaskGraphInterface), which UE maintains for
// backwards compatibility.
//
// OUR APPROACH - STANDALONE NAMED THREAD DISPATCH:
// ------------------------------------------------
// We've implemented a fully standalone named thread system that:
//
//   1. Does NOT depend on TaskGraph or any legacy dispatch mechanism
//   2. Uses a simple FNamedThreadManager singleton with per-thread queues
//   3. Supports the same priority/queue semantics (Main/Local, High/Normal)
//   4. Can be integrated with the main task scheduler if needed, but doesn't
//      require it
//
// KEY COMPONENTS:
// ---------------
// - ENamedThread: Enum identifying special threads (GameThread, RenderThread, AudioThread)
// - FNamedThreadTask: Wrapper around a callable with priority/debug info
// - FNamedThreadQueue: Per-thread queue with Main/Local and High/Normal priority
// - FNamedThreadManager: Singleton managing all named thread queues
//
// QUEUE STRUCTURE (matching UE semantics):
// ----------------------------------------
// Each named thread has 4 logical queues with priority ordering:
//   1. Main High Priority    - High-pri tasks from any thread
//   2. Local High Priority   - High-pri tasks from the owning thread only
//   3. Main Normal Priority  - Normal-pri tasks from any thread
//   4. Local Normal Priority - Normal-pri tasks from the owning thread only
//
// The "Local" queues are for tasks that should only be processed by the
// thread that owns them (e.g., continuation tasks that must run on GT).
//
// USAGE PATTERN:
// --------------
// // At startup (once per named thread):
// FNamedThreadManager::Get().AttachToThread(ENamedThread::GameThread);
//
// // To enqueue work from anywhere:
// EnqueueGameThreadTask([](){ DoSomething(); });
//
// // On the game thread's tick:
// FNamedThreadManager::Get().ProcessTasks(true); // true = include local queue
//
// DIFFERENCES FROM UE5.7:
// -----------------------
// | Aspect                  | UE5.7                      | OloEngine             |
// |-------------------------|----------------------------|-----------------------|
// | Dispatch mechanism      | Via FTaskGraphInterface    | Direct queue enqueue  |
// | Task wrapper            | FTaskGraphTask             | FNamedThreadTask      |
// | Queue storage           | In TaskGraph               | In FNamedThreadManager|
// | Legacy compatibility    | Full TaskGraph support     | None (clean design)   |
// | Complexity              | High (cross-system)        | Low (standalone)      |
//
// @todo FUTURE ENHANCEMENTS:
// - [ ] Review and optimize lock contention (consider lock-free queues)
// - [ ] Add task stealing from named threads when worker pool is idle
// - [ ] Integrate with Tracy for per-queue profiling
// - [ ] Consider adding WaitForNamedThreadTask() for cross-thread sync
// - [ ] Evaluate whether we need the full Main/Local queue distinction
//       or if a simpler High/Normal split suffices
// - [ ] Add metrics/stats collection for queue depths and processing times
// - [ ] Consider thread affinity hints for better cache behavior
//
// @note This system was designed to be simple and correct first. Once we have
//       real-world usage patterns, we can optimize as needed.
//
// @author OloEngine Team
// @date December 2024
// =============================================================================

#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/ThreadSafetyAnnotations.h"
#include "OloEngine/Core/TaskTag.h"
#include "OloEngine/Task/ExtendedTaskPriority.h"
#include "OloEngine/HAL/EventCount.h"
#include "OloEngine/Threading/Mutex.h"
#include "OloEngine/Threading/UniqueLock.h"
#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/Deque.h"
#include "OloEngine/Templates/Function.h"

#include <atomic>
#include <thread>
#include <utility>

namespace OloEngine::Tasks
{
    // Forward declarations
    namespace Private
    {
        class FTaskBase;
    }

    // @enum ENamedThread
    // @brief Named thread identifiers for task dispatch
    //
    // CURRENTLY ACTIVE THREADS:
    // - GameThread:   ✅ Active - Main application thread, attached in Application::Application()
    // - AudioThread:  ✅ Active - Dedicated audio processing thread, attached in AudioEngine::AudioThreadFunc()
    // - NetworkThread: ✅ Active - Dedicated networking thread, attached in NetworkThread::ThreadFunc()
    //
    // RESERVED BUT NOT CURRENTLY USED:
    // - RenderThread: ⚠️ Reserved - Not currently used; rendering runs on GameThread.
    //                 Could be activated for multi-threaded rendering in the future.
    //
    // To activate a new named thread:
    //   1. Create a dedicated thread (using FThread)
    //   2. Call AttachToThread(ENamedThread::YourThread) from that thread
    //   3. Process tasks via GetQueue(thread).ProcessAll() in the thread loop
    //
    // @note issue #611 audit: FNamedThreadManager's m_Queues[]/m_ThreadIds[] are indexed by
    // this enum and guarded only by OLO_CORE_ASSERT (elided in Dist), the same pattern
    // SonarQube (S3519) and LocalQueue.h's TLocalQueueRegistry both flag. Unlike
    // TLocalQueueRegistry's index — a runtime atomic counter that can grow past its array's
    // compile-time size — every value reaching these arrays is either a compile-time-fixed
    // ENamedThread enumerator or the output of GetNamedThread()'s switch, which can only
    // return one of the enumerators below or Invalid (itself asserted against separately).
    // There is no code path that can produce an out-of-range index here, so an assert-only
    // guard is sufficient and this does not need the same bounds-check hardening.
    enum class ENamedThread : i32
    {
        GameThread = 0,    ///< Main application thread (active)
        RenderThread = 1,  ///< Reserved for future multi-threaded rendering
        AudioThread = 2,   ///< Dedicated audio processing thread (active)
        NetworkThread = 3, ///< Dedicated networking thread (active)

        Count,
        Invalid = -1
    };

    // @brief Convert EExtendedTaskPriority to ENamedThread
    // @return ENamedThread::Invalid if not a named thread priority
    inline ENamedThread GetNamedThread(EExtendedTaskPriority Priority)
    {
        switch (Priority)
        {
            case EExtendedTaskPriority::GameThreadNormalPri:
            case EExtendedTaskPriority::GameThreadHiPri:
            case EExtendedTaskPriority::GameThreadNormalPriLocalQueue:
            case EExtendedTaskPriority::GameThreadHiPriLocalQueue:
                return ENamedThread::GameThread;

            case EExtendedTaskPriority::RenderThreadNormalPri:
            case EExtendedTaskPriority::RenderThreadHiPri:
            case EExtendedTaskPriority::RenderThreadNormalPriLocalQueue:
            case EExtendedTaskPriority::RenderThreadHiPriLocalQueue:
                return ENamedThread::RenderThread;

            case EExtendedTaskPriority::NetworkThreadNormalPri:
            case EExtendedTaskPriority::NetworkThreadHiPri:
            case EExtendedTaskPriority::NetworkThreadNormalPriLocalQueue:
            case EExtendedTaskPriority::NetworkThreadHiPriLocalQueue:
                return ENamedThread::NetworkThread;

            default:
                return ENamedThread::Invalid;
        }
    }

    // @brief Check if priority is high priority variant
    inline bool IsHighPriority(EExtendedTaskPriority Priority)
    {
        switch (Priority)
        {
            case EExtendedTaskPriority::GameThreadHiPri:
            case EExtendedTaskPriority::GameThreadHiPriLocalQueue:
            case EExtendedTaskPriority::RenderThreadHiPri:
            case EExtendedTaskPriority::RenderThreadHiPriLocalQueue:
            case EExtendedTaskPriority::NetworkThreadHiPri:
            case EExtendedTaskPriority::NetworkThreadHiPriLocalQueue:
                return true;
            default:
                return false;
        }
    }

    // @brief Check if priority uses local queue
    inline bool IsLocalQueue(EExtendedTaskPriority Priority)
    {
        switch (Priority)
        {
            case EExtendedTaskPriority::GameThreadNormalPriLocalQueue:
            case EExtendedTaskPriority::GameThreadHiPriLocalQueue:
            case EExtendedTaskPriority::RenderThreadNormalPriLocalQueue:
            case EExtendedTaskPriority::RenderThreadHiPriLocalQueue:
            case EExtendedTaskPriority::NetworkThreadNormalPriLocalQueue:
            case EExtendedTaskPriority::NetworkThreadHiPriLocalQueue:
                return true;
            default:
                return false;
        }
    }

    // @class FNamedThreadTask
    // @brief Wrapper for a task to be executed on a named thread
    class FNamedThreadTask
    {
      public:
        using FTaskFunction = TFunction<void()>;

        FNamedThreadTask() = default;

        FNamedThreadTask(FTaskFunction InTask, EExtendedTaskPriority InPriority, const char* InDebugName = nullptr)
            : m_Task(MoveTemp(InTask)), m_Priority(InPriority), m_DebugName(InDebugName)
        {
        }

        void Execute() const
        {
            if (m_Task)
            {
                m_Task();
            }
        }

        EExtendedTaskPriority GetPriority() const
        {
            return m_Priority;
        }
        const char* GetDebugName() const
        {
            return m_DebugName;
        }
        bool IsValid() const
        {
            return static_cast<bool>(m_Task);
        }

      private:
        FTaskFunction m_Task;
        EExtendedTaskPriority m_Priority = EExtendedTaskPriority::None;
        const char* m_DebugName = nullptr;
    };

    // @class FNamedThreadQueue
    // @brief Task queue for a single named thread
    //
    // Supports two queues per thread:
    // - Main queue: Tasks that can be processed from other threads
    // - Local queue: Tasks that should only be processed by the owning thread
    //
    // Each queue has high and normal priority variants.
    class FNamedThreadQueue
    {
      public:
        FNamedThreadQueue() = default;
        ~FNamedThreadQueue() = default;

        // Non-copyable
        FNamedThreadQueue(const FNamedThreadQueue&) = delete;
        FNamedThreadQueue& operator=(const FNamedThreadQueue&) = delete;

        // @brief Enqueue a task
        // @param Task The task to enqueue
        void Enqueue(FNamedThreadTask Task)
        {
            bool bHighPri = IsHighPriority(Task.GetPriority());
            bool bLocal = IsLocalQueue(Task.GetPriority());

            {
                TUniqueLock<FMutex> Lock(m_Mutex);
                if (bLocal)
                {
                    if (bHighPri)
                    {
                        m_LocalHighPriQueue.PushLast(MoveTemp(Task));
                    }
                    else
                    {
                        m_LocalNormalPriQueue.PushLast(MoveTemp(Task));
                    }
                }
                else
                {
                    if (bHighPri)
                    {
                        m_MainHighPriQueue.PushLast(MoveTemp(Task));
                    }
                    else
                    {
                        m_MainNormalPriQueue.PushLast(MoveTemp(Task));
                    }
                }
            }

            m_TaskAvailable.Notify();
        }

        // @brief Try to dequeue and execute a task
        // @param bIncludeLocalQueue Whether to process local queue tasks
        // @return true if a task was executed
        bool TryExecuteOne(bool bIncludeLocalQueue = false)
        {
            FNamedThreadTask Task;
            {
                TUniqueLock<FMutex> Lock(m_Mutex);

                // Priority order: MainHigh > LocalHigh (if included) > MainNormal > LocalNormal (if included)
                if (!m_MainHighPriQueue.IsEmpty())
                {
                    m_MainHighPriQueue.TryPopFirst(Task);
                }
                else if (bIncludeLocalQueue && !m_LocalHighPriQueue.IsEmpty())
                {
                    m_LocalHighPriQueue.TryPopFirst(Task);
                }
                else if (!m_MainNormalPriQueue.IsEmpty())
                {
                    m_MainNormalPriQueue.TryPopFirst(Task);
                }
                else if (bIncludeLocalQueue && !m_LocalNormalPriQueue.IsEmpty())
                {
                    m_LocalNormalPriQueue.TryPopFirst(Task);
                }
                else
                {
                    // No additional handling required.
                }
            }

            if (Task.IsValid())
            {
                Task.Execute();
                return true;
            }
            return false;
        }

        // @brief Process all available tasks
        // @param bIncludeLocalQueue Whether to process local queue tasks
        // @return Number of tasks processed
        u32 ProcessAll(bool bIncludeLocalQueue = false)
        {
            u32 Count = 0;
            while (TryExecuteOne(bIncludeLocalQueue))
            {
                ++Count;
            }
            return Count;
        }

        // @brief Process tasks until a condition is met or idle
        // @param ShouldStop Predicate that returns true when processing should stop
        // @param bIncludeLocalQueue Whether to process local queue tasks
        template<typename Predicate>
        void ProcessUntil(Predicate&& ShouldStop, bool bIncludeLocalQueue = false)
        {
            while (!ShouldStop())
            {
                if (!TryExecuteOne(bIncludeLocalQueue))
                {
                    // No tasks available, wait for more
                    FEventCountToken Token = m_TaskAvailable.PrepareWait();
                    if (!HasPendingTasks(bIncludeLocalQueue) && !ShouldStop())
                    {
                        m_TaskAvailable.Wait(Token);
                    }
                }
            }
        }

        // @brief Process tasks until idle, then return
        // @param bIncludeLocalQueue Whether to process local queue tasks
        void ProcessUntilIdle(bool bIncludeLocalQueue = false)
        {
            while (TryExecuteOne(bIncludeLocalQueue))
            {
                // Keep processing
            }
        }

        // @brief Check if there are pending tasks
        bool HasPendingTasks(bool bIncludeLocalQueue = false) const
        {
            TUniqueLock<FMutex> Lock(m_Mutex);
            if (!m_MainHighPriQueue.IsEmpty() || !m_MainNormalPriQueue.IsEmpty())
            {
                return true;
            }
            if (bIncludeLocalQueue)
            {
                return !m_LocalHighPriQueue.IsEmpty() || !m_LocalNormalPriQueue.IsEmpty();
            }
            return false;
        }

        // @brief Prepare to wait for tasks (for external use by thread loops)
        FEventCountToken PrepareWait()
        {
            return m_TaskAvailable.PrepareWait();
        }

        // @brief Wait for tasks with timeout (for external use by thread loops)
        bool WaitFor(FEventCountToken Token, FMonotonicTimeSpan Timeout)
        {
            return m_TaskAvailable.WaitFor(Token, Timeout);
        }

        // @brief Request the thread to return from ProcessUntil
        void RequestReturn()
        {
            m_ReturnRequested.store(true, std::memory_order_release);
            m_TaskAvailable.Notify();
        }

        // @brief Clear the return request flag
        void ClearReturnRequest()
        {
            m_ReturnRequested.store(false, std::memory_order_release);
        }

        // @brief Check if return has been requested
        bool IsReturnRequested() const
        {
            return m_ReturnRequested.load(std::memory_order_acquire);
        }

        // @brief Notify waiting threads (for waking up thread without enqueuing task)
        void Notify()
        {
            m_TaskAvailable.Notify();
        }

      private:
        mutable FMutex m_Mutex;
        TDeque<FNamedThreadTask> m_MainHighPriQueue OLO_GUARDED_BY(m_Mutex);
        TDeque<FNamedThreadTask> m_MainNormalPriQueue OLO_GUARDED_BY(m_Mutex);
        TDeque<FNamedThreadTask> m_LocalHighPriQueue OLO_GUARDED_BY(m_Mutex);
        TDeque<FNamedThreadTask> m_LocalNormalPriQueue OLO_GUARDED_BY(m_Mutex);
        FEventCount m_TaskAvailable;
        std::atomic<bool> m_ReturnRequested{ false };
    };

    // @class FNamedThreadManager
    // @brief Singleton manager for named thread task dispatch
    //
    // This is OloEngine's custom implementation that replaces UE's approach of
    // routing named thread tasks through FTaskGraphInterface. See file header
    // for detailed architecture notes.
    //
    // @note Unlike UE5.7 which couples to TaskGraph, we use direct queue dispatch.
    //
    // Usage:
    // 1. On the main thread at startup: AttachToThread(ENamedThread::GameThread)
    // 2. On render thread (if any): AttachToThread(ENamedThread::RenderThread)
    // 3. To queue a task: EnqueueTask(ENamedThread::GameThread, []{ ... })
    // 4. On each named thread's tick: ProcessTasks(thread)
    class FNamedThreadManager
    {
      public:
        static FNamedThreadManager& Get()
        {
            static FNamedThreadManager Instance;
            return Instance;
        }

        // @brief Attach the current thread as a named thread
        // @param Thread The named thread type
        //
        // Call this once per named thread at startup.
        void AttachToThread(ENamedThread Thread)
        {
            OLO_CORE_ASSERT(Thread != ENamedThread::Invalid && Thread < ENamedThread::Count,
                            "Invalid named thread");

            u32 Index = static_cast<u32>(std::to_underlying(Thread));
            // Record the real OS thread id so this registration can be cross-referenced
            // with FThreadManager / FRunnableThread::GetThreadID(), which key threads by
            // the same FPlatformTLS::GetCurrentThreadId() value. (This slot used to hold a
            // task-tag enum or a hashed std::thread::id, which agreed with nothing else.)
            m_ThreadIds[Index].store(GetCurrentThreadIdInternal(), std::memory_order_release);

            s_CurrentNamedThread = Thread;
        }

        // @brief Detach the current thread from named thread role
        void DetachFromThread(ENamedThread Thread)
        {
            OLO_CORE_ASSERT(Thread != ENamedThread::Invalid && Thread < ENamedThread::Count,
                            "Invalid named thread");

            u32 Index = static_cast<u32>(std::to_underlying(Thread));
            m_ThreadIds[Index].store(0, std::memory_order_release);

            if (s_CurrentNamedThread == Thread)
            {
                s_CurrentNamedThread = ENamedThread::Invalid;
            }
        }

        // @brief Get the current thread if it's a named thread
        // @return ENamedThread::Invalid if not a named thread
        ENamedThread GetCurrentThreadIfKnown() const
        {
            return s_CurrentNamedThread;
        }

        // @brief Check if we're currently on a named thread
        bool IsOnNamedThread() const
        {
            return s_CurrentNamedThread != ENamedThread::Invalid;
        }

        // @brief Get the OS thread id currently attached as the given named thread
        // @return The real OS thread id (FPlatformTLS::GetCurrentThreadId), or 0 if no
        //         thread is attached to that role. Comparable with FThreadManager and
        //         FRunnableThread::GetThreadID(), which use the same id space.
        u32 GetThreadId(ENamedThread Thread) const
        {
            OLO_CORE_ASSERT(Thread != ENamedThread::Invalid && Thread < ENamedThread::Count,
                            "Invalid named thread");
            return m_ThreadIds[static_cast<u32>(std::to_underlying(Thread))].load(std::memory_order_acquire);
        }

        // @brief Whether a live thread is currently attached to the given role
        bool IsThreadAttached(ENamedThread Thread) const
        {
            return GetThreadId(Thread) != 0;
        }

        // @brief Enqueue a task to a named thread
        void EnqueueTask(ENamedThread Thread, FNamedThreadTask Task)
        {
            OLO_CORE_ASSERT(Thread != ENamedThread::Invalid && Thread < ENamedThread::Count,
                            "Invalid named thread");

            m_Queues[static_cast<u32>(std::to_underlying(Thread))].Enqueue(MoveTemp(Task));
        }

        // @brief Enqueue a task using extended priority
        void EnqueueTask(EExtendedTaskPriority Priority, FNamedThreadTask::FTaskFunction Task, const char* DebugName = nullptr)
        {
            ENamedThread Thread = GetNamedThread(Priority);
            OLO_CORE_ASSERT(Thread != ENamedThread::Invalid, "Priority is not for a named thread");

            EnqueueTask(Thread, FNamedThreadTask(MoveTemp(Task), Priority, DebugName));
        }

        // @brief Process tasks on the current named thread
        // @param bIncludeLocalQueue Whether to process local queue tasks
        // @return Number of tasks processed
        u32 ProcessTasks(bool bIncludeLocalQueue = true)
        {
            ENamedThread Thread = s_CurrentNamedThread;
            if (Thread == ENamedThread::Invalid)
            {
                return 0;
            }
            return m_Queues[static_cast<u32>(std::to_underlying(Thread))].ProcessAll(bIncludeLocalQueue);
        }

        // @brief Process tasks on a specific named thread
        // @note Should only be called from that thread
        u32 ProcessTasks(ENamedThread Thread, bool bIncludeLocalQueue = true)
        {
            OLO_CORE_ASSERT(Thread != ENamedThread::Invalid && Thread < ENamedThread::Count,
                            "Invalid named thread");
            return m_Queues[static_cast<u32>(std::to_underlying(Thread))].ProcessAll(bIncludeLocalQueue);
        }

        // @brief Process tasks until a return is requested
        void ProcessUntilRequestReturn(ENamedThread Thread)
        {
            OLO_CORE_ASSERT(Thread != ENamedThread::Invalid && Thread < ENamedThread::Count,
                            "Invalid named thread");

            FNamedThreadQueue& Queue = m_Queues[static_cast<u32>(std::to_underlying(Thread))];
            Queue.ClearReturnRequest();
            Queue.ProcessUntil([&Queue]()
                               { return Queue.IsReturnRequested(); }, true);
        }

        // @brief Request a named thread to return from ProcessUntilRequestReturn
        void RequestReturn(ENamedThread Thread)
        {
            OLO_CORE_ASSERT(Thread != ENamedThread::Invalid && Thread < ENamedThread::Count,
                            "Invalid named thread");
            m_Queues[static_cast<u32>(std::to_underlying(Thread))].RequestReturn();
        }

        // @brief Wake a waiting named thread (sends notification without enqueuing task)
        void WakeThread(ENamedThread Thread)
        {
            OLO_CORE_ASSERT(Thread != ENamedThread::Invalid && Thread < ENamedThread::Count,
                            "Invalid named thread");
            m_Queues[static_cast<u32>(std::to_underlying(Thread))].Notify();
        }

        // @brief Check if a named thread is currently processing tasks
        //
        // Uses TLS to track when a named thread is actively processing its queue.
        // This is used to prevent re-entrancy in TryWaitOnNamedThread.
        //
        // @param Thread The named thread to check
        // @return true if the thread is currently inside ProcessTasks/ProcessUntilRequestReturn
        bool IsThreadProcessingTasks(ENamedThread Thread) const
        {
            // Use TLS tracking for accurate detection
            return s_CurrentNamedThread == Thread && s_IsProcessingTasks;
        }

        // @brief RAII scope guard for tracking when we're processing tasks
        //
        // Used internally by ProcessUntilRequestReturn and TryWaitOnNamedThread
        // to prevent re-entrancy.
        class FProcessingScope
        {
          public:
            FProcessingScope()
            {
                m_WasProcessing = FNamedThreadManager::s_IsProcessingTasks;
                FNamedThreadManager::s_IsProcessingTasks = true;
            }
            ~FProcessingScope()
            {
                FNamedThreadManager::s_IsProcessingTasks = m_WasProcessing;
            }

            // Non-copyable
            FProcessingScope(const FProcessingScope&) = delete;
            FProcessingScope& operator=(const FProcessingScope&) = delete;

          private:
            bool m_WasProcessing;
        };

        // @brief Get the queue for a named thread
        FNamedThreadQueue& GetQueue(ENamedThread Thread)
        {
            OLO_CORE_ASSERT(Thread != ENamedThread::Invalid && Thread < ENamedThread::Count,
                            "Invalid named thread");
            return m_Queues[static_cast<u32>(std::to_underlying(Thread))];
        }

      private:
        FNamedThreadManager() = default;
        ~FNamedThreadManager() = default;

        // Defined in NamedThreads.cpp to keep the platform TLS header (and Windows.h)
        // out of this widely-included header. Returns FPlatformTLS::GetCurrentThreadId().
        static u32 GetCurrentThreadIdInternal();

        FNamedThreadQueue m_Queues[static_cast<u32>(std::to_underlying(ENamedThread::Count))];
        std::atomic<u32> m_ThreadIds[static_cast<u32>(std::to_underlying(ENamedThread::Count))] = {};

        static thread_local ENamedThread s_CurrentNamedThread;
        static thread_local bool s_IsProcessingTasks;
    };

    // ============================================================================
    // Convenience functions for named thread dispatch
    // ============================================================================

    // @brief Enqueue a task to the game thread
    template<typename TaskBody>
    void EnqueueGameThreadTask(TaskBody&& Task, const char* DebugName = "GameThreadTask",
                               bool bHighPriority = false, bool bLocalQueue = false)
    {
        EExtendedTaskPriority Priority;
        if (bLocalQueue)
        {
            Priority = bHighPriority ? EExtendedTaskPriority::GameThreadHiPriLocalQueue
                                     : EExtendedTaskPriority::GameThreadNormalPriLocalQueue;
        }
        else
        {
            Priority = bHighPriority ? EExtendedTaskPriority::GameThreadHiPri
                                     : EExtendedTaskPriority::GameThreadNormalPri;
        }

        FNamedThreadManager::Get().EnqueueTask(Priority, Forward<TaskBody>(Task), DebugName);
    }

    // Dependent always-false constant so the static_assert in EnqueueRenderThreadTask
    // only fires when the function is actually instantiated (i.e. a caller exists),
    // not merely when this header is included.
    template<typename>
    inline constexpr bool kRenderThreadTaskUnavailable = false;

    // @brief Enqueue a task to the render thread — INTENTIONALLY DISABLED (hard compile error).
    //
    // ENamedThread::RenderThread is *reserved* but not activated: no thread is attached to
    // it and nothing drains its queue (rendering runs on the GameThread), so a task enqueued
    // here would be silently lost. To make that trap impossible, calling this function is a
    // compile error rather than a silent no-op.
    //
    // To enable multi-threaded rendering in the future: create a dedicated render thread,
    // AttachToThread(ENamedThread::RenderThread) from it, pump its queue (e.g. via
    // ProcessUntilRequestReturn), then restore this function's body to mirror
    // EnqueueGameThreadTask. Until then, run rendering work via EnqueueGameThreadTask.
    //
    // @see ENamedThread for thread activation status
    //
    template<typename TaskBody>
    void EnqueueRenderThreadTask(TaskBody&& /*Task*/, const char* /*DebugName*/ = "RenderThreadTask",
                                 bool /*bHighPriority*/ = false, bool /*bLocalQueue*/ = false)
    {
        static_assert(kRenderThreadTaskUnavailable<TaskBody>,
                      "EnqueueRenderThreadTask is disabled: ENamedThread::RenderThread is reserved but "
                      "not attached, so nothing drains its queue and the task would be silently dropped. "
                      "Run rendering work on the GameThread via EnqueueGameThreadTask, or first create "
                      "and attach a real RenderThread (and pump its queue) before restoring this body. "
                      "See ENamedThread in NamedThreads.h.");
    }

    // @brief Enqueue a task to the Audio thread
    template<typename TaskBody>
    void EnqueueAudioThreadTask(TaskBody&& Task, const char* DebugName = "AudioThreadTask")
    {
        // Audio thread currently only supports one priority queue via named thread manager
        // We map it to "Normal" priority internally, but the thread itself runs at high priority
        FNamedThreadManager::Get().EnqueueTask(ENamedThread::AudioThread, FNamedThreadTask(MoveTemp(Task), EExtendedTaskPriority::None, DebugName));
    }

    // @brief Enqueue a task to the Network thread
    template<typename TaskBody>
    void EnqueueNetworkThreadTask(TaskBody&& Task, const char* DebugName = "NetworkThreadTask",
                                  bool bHighPriority = false)
    {
        EExtendedTaskPriority Priority = bHighPriority
                                             ? EExtendedTaskPriority::NetworkThreadHiPri
                                             : EExtendedTaskPriority::NetworkThreadNormalPri;

        FNamedThreadManager::Get().EnqueueTask(Priority, Forward<TaskBody>(Task), DebugName);
    }

    // ============================================================================
    // Global Configuration
    // ============================================================================

    // @brief Global configuration for named thread wait behavior
    //
    // When true, waiting on any task will automatically process named thread
    // tasks if the current thread is a named thread. This helps prevent deadlocks
    // where a named thread waits on a task that might schedule work back to
    // that same thread.
    //
    // This mirrors UE5.7's GTaskGraphAlwaysWaitWithNamedThreadSupport.
    //
    // Default is false for backwards compatibility, but production code should
    // consider enabling this to avoid subtle deadlock scenarios.
    //
    // @see ShouldForceWaitWithNamedThreadsSupport
    extern bool GTaskGraphAlwaysWaitWithNamedThreadSupport;

    // @brief Check if extended priority should force named thread wait support
    //
    // @param Priority The extended priority to check
    // @return true if this priority should always use named thread wait support
    bool ShouldForceWaitWithNamedThreadsSupport(EExtendedTaskPriority Priority);

} // namespace OloEngine::Tasks

namespace OloEngine
{
    // Callable storage is relocation-checked; other fields are external pointers/scalars.
    template<>
    struct TIsTriviallyRelocatable<Tasks::FNamedThreadTask>
    {
        static constexpr bool Value = TIsTriviallyRelocatable_V<TFunction<void()>>;
    };
} // namespace OloEngine
