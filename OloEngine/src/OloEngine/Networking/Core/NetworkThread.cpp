#include "OloEnginePCH.h"
#include "OloEngine/Networking/Core/NetworkThread.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Core/PlatformTLS.h"
#include "OloEngine/Debug/Profiler.h"
#include "OloEngine/Task/NamedThreads.h"

#include <steam/steamnetworkingsockets.h>

#include <cstdlib>

namespace OloEngine
{
    FThread NetworkThread::s_Thread;
    std::atomic<bool> NetworkThread::s_Running{ false };
    std::atomic<u32> NetworkThread::s_TickRateHz{ 60 };

    namespace
    {
        // True on the network thread, so the atexit handler never joins the thread
        // that is running it.
        thread_local bool t_OnNetworkThread = false;
    } // namespace

    void NetworkThread::Start(u32 tickRateHz)
    {
        OLO_PROFILE_FUNCTION();

        if (s_Running.load(std::memory_order_acquire))
        {
            OLO_CORE_WARN("NetworkThread::Start() called when already running");
            return;
        }

        if (tickRateHz == 0)
        {
            OLO_CORE_ERROR("NetworkThread::Start() called with tickRateHz=0, using default 60");
            tickRateHz = 60;
        }

        s_TickRateHz.store(tickRateHz, std::memory_order_release);
        s_Running.store(true, std::memory_order_release);

        // An exit() that skips NetworkManager::Shutdown still destroys s_Thread, and
        // FThread's destructor asserts on a thread that was never joined: in Debug a
        // message box then blocks the exit forever. Mono's fatal handler does exactly
        // that when mscorlib is missing (an app started from the wrong directory).
        // Registered here, after the log and the named-thread manager exist, so it
        // runs before they are torn down; after a normal Shutdown, Stop is a no-op.
        static const bool s_StopRegisteredAtExit = std::atexit(
                                                       []
                                                       {
                                                           // exit() called on the network thread itself
                                                           // cannot join it. Clear the flag and move the
                                                           // handle into a deliberately leaked FThread, so
                                                           // static teardown finds nothing joinable to
                                                           // assert on; the process is exiting anyway.
                                                           if (t_OnNetworkThread)
                                                           {
                                                               s_Running.store(false, std::memory_order_release);
                                                               static_cast<void>(new FThread(std::move(s_Thread)));
                                                               return;
                                                           }
                                                           NetworkThread::Stop();
                                                       }) == 0;
        (void)s_StopRegisteredAtExit;

        s_Thread = FThread(
            "OloEngine::NetworkThread",
            &NetworkThread::ThreadFunc,
            0,
            EThreadPriority::TPri_AboveNormal,
            FThreadAffinity{},
            FThread::NonForkable);

        OLO_CORE_INFO("NetworkThread started (tick rate: {} Hz)", tickRateHz);
    }

    void NetworkThread::Stop()
    {
        OLO_PROFILE_FUNCTION();

        if (!s_Running.load(std::memory_order_acquire))
        {
            return;
        }

        s_Running.store(false, std::memory_order_release);

        // Wake the thread so it can notice the stop flag
        Tasks::FNamedThreadManager::Get().WakeThread(Tasks::ENamedThread::NetworkThread);

        if (s_Thread.IsJoinable())
        {
            s_Thread.Join();
        }

        OLO_CORE_INFO("NetworkThread stopped");
    }

    bool NetworkThread::IsRunning()
    {
        return s_Running.load(std::memory_order_acquire);
    }

    u32 NetworkThread::GetTickRate()
    {
        return s_TickRateHz.load(std::memory_order_acquire);
    }

    void NetworkThread::ThreadFunc()
    {
        OLO_PROFILE_FUNCTION();
        OLO_CORE_TRACE("[NetworkThread] Thread started (ID: {})", FPlatformTLS::GetCurrentThreadId());
        t_OnNetworkThread = true;

        Tasks::FNamedThreadManager::Get().AttachToThread(Tasks::ENamedThread::NetworkThread);

        while (s_Running.load(std::memory_order_acquire))
        {
            OLO_PROFILE_SCOPE("NetworkThread::Tick");

            // Run GNS callbacks (connection status changes, etc.)
            if (ISteamNetworkingSockets* pSockets = SteamNetworkingSockets(); pSockets)
            {
                pSockets->RunCallbacks();
            }

            // Process tasks queued to the network thread
            auto& Queue = Tasks::FNamedThreadManager::Get().GetQueue(Tasks::ENamedThread::NetworkThread);
            u32 tasksProcessed = Queue.ProcessAll(true);

            // If no tasks were processed, wait briefly for new ones
            if (tasksProcessed == 0 && s_Running.load(std::memory_order_acquire))
            {
                FEventCountToken token = Queue.PrepareWait();
                if (!Queue.HasPendingTasks(true) && s_Running.load(std::memory_order_acquire))
                {
                    u32 const hz = s_TickRateHz.load(std::memory_order_acquire);
                    u32 sleepMs = (hz > 0) ? std::max(1u, 1000 / hz) : 16;
                    Queue.WaitFor(token, FMonotonicTimeSpan::FromMilliseconds(sleepMs));
                }
            }
        }

        // Process remaining tasks before exit
        auto& Queue = Tasks::FNamedThreadManager::Get().GetQueue(Tasks::ENamedThread::NetworkThread);
        Queue.ProcessUntilIdle(true);
        Tasks::FNamedThreadManager::Get().DetachFromThread(Tasks::ENamedThread::NetworkThread);

        OLO_CORE_TRACE("[NetworkThread] Thread exiting");
    }
} // namespace OloEngine
