#pragma once

#include "OloEngine/Core/LaunchProgress.h"
#include "OloEngine/Task/Scheduler.h"
#include "OloEngine/Task/Task.h"

#include <chrono>
#include <exception>
#include <thread>

namespace OloEngine
{
    // Only for CPU work on stable inputs. The caller still publishes the
    // complete result synchronously, including on a close or a failed draw.
    template<typename Work>
    void RunForestPreparation(Work&& work)
    {
        if (!LaunchProgressChannel::Active || LowLevelTasks::FScheduler::Get().GetNumWorkers() == 0)
        {
            work();
            return;
        }

        std::exception_ptr failure;
        auto task = Tasks::Launch("ForestPreparation", [&]()
                                  {
            try
            {
                work();
            }
            catch (...)
            {
                failure = std::current_exception();
            } });
        struct Join
        {
            decltype(task)& Task;
            ~Join()
            {
                (void)Task.Wait();
            }
        } join{ task };
        while (!task.IsCompleted())
        {
            LaunchProgressChannel::Pulse();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        if (failure)
            std::rethrow_exception(failure);
    }
} // namespace OloEngine
