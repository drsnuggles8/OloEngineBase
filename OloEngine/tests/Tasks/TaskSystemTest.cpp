/**
 * @file TaskSystemTest.cpp
 * @brief Unit tests for the OloEngine Task System
 *
 * Ported from UE5.7's Tasks/TasksTest.cpp
 * Tests cover: Launch, Wait, FTaskEvent, FPipe, nested tasks, prerequisites,
 *              FTaskConcurrencyLimiter, WaitAny, deep retraction, CancellationToken,
 *              Worker restart stress tests
 */

#include "OloEnginePCH.h"
#include <gtest/gtest.h>
#include <vector>

#include "OloEngine/Task/Task.h"
#include "OloEngine/Task/Pipe.h"
#include "OloEngine/Task/Scheduler.h"
#include "OloEngine/Task/TaskConcurrencyLimiter.h"
#include "OloEngine/Task/CancellationToken.h"
#include "OloEngine/Task/Oversubscription.h"
#include "OloEngine/Async/Async.h"
#include "OloEngine/HAL/ManualResetEvent.h"
#include "OloEngine/HAL/PlatformProcess.h"
#include "OloEngine/HAL/Thread.h"

#include <atomic>
#include <thread>
#include <chrono>
#include <memory>
#include <type_traits>

using namespace OloEngine;
using namespace OloEngine::Tasks;

// ============================================================================
// Base Fixture for Task Tests - Starts/Stops scheduler for each test
// ============================================================================

class TaskTestBase : public ::testing::Test
{
  protected:
    static void SetUpTestSuite()
    {
        // Start worker threads before any task tests run
        LowLevelTasks::FScheduler::Get().StartWorkers();
    }

    static void TearDownTestSuite()
    {
        // Stop worker threads after all task tests complete
        LowLevelTasks::FScheduler::Get().StopWorkers();
    }

    void SetUp() override {}
    void TearDown() override {}
};

// ============================================================================
// StartWorkers on a running scheduler (#1365)
// ============================================================================

class SchedulerRestartGuardTest : public TaskTestBase
{
};

// A second StartWorkers while workers are running changes nothing. It used to
// write the worker priority/affinity before checking whether workers already
// ran, racing every live worker's read of m_WorkerPriority in ExecuteTask (a
// TSan data race) while the workers themselves kept their old settings.
TEST_F(SchedulerRestartGuardTest, StartWorkersOnARunningSchedulerLeavesItsConfigurationAlone)
{
    auto& scheduler = LowLevelTasks::FScheduler::Get();
    ASSERT_GT(scheduler.GetNumWorkers(), 0u);
    const u32 workers = scheduler.GetNumWorkers();
    const LowLevelTasks::EThreadPriority workerPriority = scheduler.GetWorkerPriority();
    const LowLevelTasks::EThreadPriority backgroundPriority = scheduler.GetBackgroundPriority();
    const LowLevelTasks::EThreadPriority other = workerPriority == LowLevelTasks::EThreadPriority::TPri_Lowest ? LowLevelTasks::EThreadPriority::TPri_Highest
                                                                                                               : LowLevelTasks::EThreadPriority::TPri_Lowest;

    scheduler.StartWorkers(0, 0, LowLevelTasks::EForkable::NonForkable, other, other);

    EXPECT_EQ(scheduler.GetNumWorkers(), workers);
    EXPECT_EQ(scheduler.GetWorkerPriority(), workerPriority);
    EXPECT_EQ(scheduler.GetBackgroundPriority(), backgroundPriority);
}

// ============================================================================
// Basic Task Tests
// ============================================================================

class TaskSystemTest : public TaskTestBase
{
  protected:
};

TEST_F(TaskSystemTest, FireAndForgetTask)
{
    // Basic example: fire and forget a high-pri task
    Launch(
        "FireAndForget",
        [] {},
        ETaskPriority::High);

    // Give it time to execute
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
}

// Regression for the fire-and-forget AsyncTask FTask lifecycle. AsyncTask used to
// `delete Task;` from inside the runnable body while the task was still in the
// Running state, tripping ~FTask()'s IsCompleted() assertion and handing the
// scheduler a freed task — which then crashed StopWorkers / scheduler teardown
// once any AsyncTask had actually run. The fix makes the runnable OWN the heap
// task (deleted after the scheduler marks it Completed). This drives a real
// AsyncTask to completion; the suite's StopWorkers (TearDownTestSuite) is the
// teardown that used to fault.
TEST_F(TaskSystemTest, AsyncTaskFireAndForgetCompletesAndTearsDownCleanly)
{
    // Capture shared state by value, not a stack reference: the bounded wait below
    // can expire and let the test return before the fire-and-forget task runs. With a
    // `&ran` capture that would write to freed stack memory (use-after-free); the
    // shared_ptr keeps the atomic alive for as long as the task body might still run.
    auto ran = std::make_shared<std::atomic<int>>(0);
    AsyncTask([ran]
              { ran->fetch_add(1, std::memory_order_relaxed); });

    for (int i = 0; i < 500 && ran->load(std::memory_order_relaxed) == 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));

    EXPECT_EQ(ran->load(std::memory_order_relaxed), 1);
}

TEST_F(TaskSystemTest, DedicatedAsyncThreadsReturnWithNoSchedulerWorkers)
{
    auto& scheduler = LowLevelTasks::FScheduler::Get();
    scheduler.StopWorkers();
    struct RestoreWorkers
    {
        ~RestoreWorkers()
        {
            LowLevelTasks::FScheduler::Get().StartWorkers();
        }
    } restoreWorkers;

    for (const bool useAsyncThread : { false, true })
    {
        SCOPED_TRACE(useAsyncThread ? "AsyncThread" : "Async(Thread)");
        struct SharedState
        {
            FManualResetEvent AsyncReturned;
            FManualResetEvent ReleaseCallable;
            FManualResetEvent CallbackFinished;
            std::atomic<bool> WatchdogReleasedCallable{ false };
            std::atomic<u32> TaskExecutions{ 0 };
            std::atomic<u32> CallbackExecutions{ 0 };
        };
        auto state = std::make_shared<SharedState>();

        // Recover an inline-join deadlock without leaving a hung test process.
        // This is a liveness budget, not a performance assertion: the callable
        // cannot finish until its caller has received the future and releases it.
        std::thread watchdog([state]
                             {
                                 if (!state->AsyncReturned.WaitFor(FMonotonicTimeSpan::FromSeconds(3.0)))
                                 {
                                     state->WatchdogReleasedCallable.store(true, std::memory_order_relaxed);
                                     state->ReleaseCallable.Notify();
                                 } });
        auto work = [state]
        {
            Launch("DedicatedThreadTaskWithoutWorkers", [state]
                   { state->TaskExecutions.fetch_add(1, std::memory_order_relaxed); })
                .Wait();
            state->ReleaseCallable.Wait();
            return 37;
        };
        TUniqueFunction<void()> callback = [state]
        {
            state->CallbackExecutions.fetch_add(1, std::memory_order_relaxed);
            state->CallbackFinished.Notify();
        };
        auto future = useAsyncThread ? AsyncThread(MoveTemp(work), 0, EThreadPriority::TPri_Normal, MoveTemp(callback))
                                     : Async(EAsyncExecution::Thread, MoveTemp(work), MoveTemp(callback));

        state->AsyncReturned.Notify();
        state->ReleaseCallable.Notify();
        watchdog.join();

        EXPECT_FALSE(state->WatchdogReleasedCallable.load(std::memory_order_relaxed))
            << "dedicated async launch must return without joining a callable that waits for its caller";
        ASSERT_TRUE(future.WaitFor(FMonotonicTimeSpan::FromSeconds(3.0)));
        EXPECT_EQ(future.Get(), 37);
        ASSERT_TRUE(state->CallbackFinished.WaitFor(FMonotonicTimeSpan::FromSeconds(3.0)));
        EXPECT_EQ(state->TaskExecutions.load(std::memory_order_relaxed), 1u);
        EXPECT_EQ(state->CallbackExecutions.load(std::memory_order_relaxed), 1u);
        EXPECT_EQ(scheduler.GetNumWorkers(), 0u);
    }
}

namespace
{
    template<typename ResultType>
    void CheckRejectedDedicatedThreadPreservesCallableAndPromise()
    {
        struct SharedState
        {
            u32 FactoryCalls = 0;
            u32 WorkCalls = 0;
            u32 CallbackCalls = 0;
            u32 PayloadDestructions = 0;
        };
        auto state = std::make_shared<SharedState>();
        auto destroyPayload = [state](i32* value)
        {
            ++state->PayloadDestructions;
            delete value;
        };
        auto payload = std::unique_ptr<i32, decltype(destroyPayload)>(new i32(73), MoveTemp(destroyPayload));
        TUniqueFunction<ResultType()> work = [state, payload = MoveTemp(payload)]() -> ResultType
        {
            ++state->WorkCalls;
            EXPECT_EQ(*payload, 73);
            if constexpr (!std::is_void_v<ResultType>)
                return *payload;
        };
        TUniqueFunction<void()> callback = [state]
        {
            EXPECT_EQ(state->PayloadDestructions, 0u);
            ++state->CallbackCalls;
        };
        TPromise<ResultType> promise;
        auto originalFuture = promise.GetFuture();

        // Substitute native thread creation only. This exercises the shared
        // ownership/fallback boundary used by both public dedicated-thread APIs;
        // HAL thread tests separately exercise actual OS initialization failure.
        OloEngine::Private::LaunchAsyncThread(
            MoveTemp(work), MoveTemp(promise), MoveTemp(callback),
            "RejectedDedicatedThread", 0, EThreadPriority::TPri_Normal,
            [state](FRunnable*, const char*, u32, EThreadPriority, u64, EThreadCreateFlags)
            {
                ++state->FactoryCalls;
                return false;
            });

        ASSERT_TRUE(originalFuture.IsReady()) << "fallback must fulfill the original promise";
        if constexpr (std::is_void_v<ResultType>)
            originalFuture.Get();
        else
            EXPECT_EQ(originalFuture.Get(), 73);
        EXPECT_EQ(state->FactoryCalls, FPlatformProcess::SupportsMultithreading() ? 1u : 0u);
        EXPECT_EQ(state->WorkCalls, 1u);
        EXPECT_EQ(state->CallbackCalls, 1u);
        EXPECT_EQ(state->PayloadDestructions, 1u);
    }
} // namespace

TEST_F(TaskSystemTest, DedicatedThreadStartFailurePreservesMoveOnlyResultCallable)
{
    CheckRejectedDedicatedThreadPreservesCallableAndPromise<i32>();
}

TEST_F(TaskSystemTest, DedicatedThreadStartFailurePreservesMoveOnlyVoidCallable)
{
    CheckRejectedDedicatedThreadPreservesCallableAndPromise<void>();
}

TEST_F(TaskSystemTest, LaunchAndWait)
{
    // Launch a task and wait till it's executed
    bool executed = false;
    Launch("LaunchAndWait", [&executed]
           { executed = true; })
        .Wait();
    EXPECT_TRUE(executed);
}

TEST_F(TaskSystemTest, TaskWithResult)
{
    // Basic use-case with result
    TTask<int> Task = Launch("TaskWithResult", []
                             { return 42; });
    EXPECT_EQ(Task.GetResult(), 42);
}

TEST_F(TaskSystemTest, TaskWithResultPostponed)
{
    // Postpone waiting so the task is executed first
    TTask<int> Task = Launch("TaskWithResultPostponed", []
                             { return 42; });
    while (!Task.IsCompleted())
    {
        std::this_thread::yield();
    }
    EXPECT_EQ(Task.GetResult(), 42);
}

TEST_F(TaskSystemTest, WaitForCompletion)
{
    std::atomic<bool> Done{ false };
    FTask Task = Launch("WaitForCompletion", [&Done]
                        { Done = true; });
    while (!Task.IsCompleted())
    {
        std::this_thread::yield();
    }
    Task.Wait();
    EXPECT_TRUE(Done);
}

TEST_F(TaskSystemTest, MutableLambda)
{
    // Mutable lambda compilation check
    Launch("MutableLambda", []() mutable {}).Wait();
    Launch("MutableLambdaWithResult", []() mutable
           { return false; })
        .GetResult();
}

TEST_F(TaskSystemTest, FreeTaskMemory)
{
    // Free memory occupied by task
    FTask Task = Launch("FreeTaskMemory", [] {});
    Task.Wait();
    Task = {};
}

TEST_F(TaskSystemTest, WaitingForMultipleTasks)
{
    std::atomic<int> Counter{ 0 };
    TArray<FTask> Tasks{
        Launch("Task1", [&Counter]
               { ++Counter; }),
        Launch("Task2", [&Counter]
               { ++Counter; })
    };
    Wait(Tasks);
    EXPECT_EQ(Counter.load(), 2);
}

// ============================================================================
// FTaskEvent Tests
// ============================================================================

class TaskEventTest : public TaskTestBase
{
  protected:
};

TEST_F(TaskEventTest, BasicTrigger)
{
    FTaskEvent Event{ "BasicTrigger" };
    EXPECT_FALSE(Event.IsCompleted());

    Event.Trigger();
    EXPECT_TRUE(Event.IsCompleted());
    EXPECT_TRUE(Event.Wait(FMonotonicTimeSpan::FromMilliseconds(0)));
}

TEST_F(TaskEventTest, MultipleTriggersAllowed)
{
    FTaskEvent Event{ "MultipleTriggersAllowed" };
    Event.Trigger();
    EXPECT_TRUE(Event.IsCompleted());
    Event.Trigger();
    Event.Trigger();
    EXPECT_TRUE(Event.IsCompleted());
}

TEST_F(TaskEventTest, BlocksUntilTriggered)
{
    FTaskEvent Event{ "BlocksUntilTriggered" };
    EXPECT_FALSE(Event.IsCompleted());

    // Check that waiting blocks
    FTask Task = Launch("WaitOnEvent", [&Event]
                        { Event.Wait(); });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT_FALSE(Task.IsCompleted());

    Event.Trigger();
    EXPECT_TRUE(Event.IsCompleted());
    Task.Wait();
    EXPECT_TRUE(Task.IsCompleted());
}

TEST_F(TaskEventTest, TaskAsPrerequisite)
{
    // A task is not executed until its prerequisite (FTaskEvent) is completed
    FTaskEvent Prereq{ "Prereq" };
    std::atomic<bool> Executed{ false };

    FTask Task = Launch("WaitOnPrereq", [&Executed]
                        { Executed = true; }, Prereq);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT_FALSE(Task.IsCompleted());
    EXPECT_FALSE(Executed.load());

    Prereq.Trigger();
    Task.Wait();
    EXPECT_TRUE(Executed.load());
}

TEST_F(TaskEventTest, EmptyPrerequisite)
{
    // Using an "empty" prerequisite
    FTask EmptyPrereq;
    FTask NonEmptyPrereq = Launch("NonEmptyPrereq", [] {});
    FTask Task = Launch("WithEmptyPrereq", [] {}, Prerequisites(EmptyPrereq, NonEmptyPrereq));
    EXPECT_TRUE(Task.Wait(FMonotonicTimeSpan::FromMilliseconds(1000)));
}

// ============================================================================
// Nested Tasks Tests
// ============================================================================

class NestedTasksTest : public TaskTestBase
{
  protected:
    void SetUp() override {}
    void TearDown() override {}
};

TEST_F(NestedTasksTest, SingleNestedTask)
{
    FTaskEvent FinishSignal{ "FinishSignal" };
    std::atomic<bool> Executed{ false };

    FTask Task = Launch("ParentTask",
                        [&FinishSignal, &Executed]
                        {
                            AddNested(FinishSignal);
                            Executed = true;
                        });

    // Wait a bit - task should execute but not complete until nested is done
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    EXPECT_TRUE(Executed.load());
    EXPECT_FALSE(Task.Wait(FMonotonicTimeSpan::FromMilliseconds(50)));

    FinishSignal.Trigger();
    Task.Wait();
    EXPECT_TRUE(Task.IsCompleted());
}

TEST_F(NestedTasksTest, NestedTaskCompletedDuringParent)
{
    Launch("ParentTask",
           []
           {
               FTask NestedTask = Launch("NestedTask", [] {});
               AddNested(NestedTask);
               NestedTask.Wait();
           })
        .Wait();
}

TEST_F(NestedTasksTest, MultipleNestedTasks)
{
    FTaskEvent Signal1{ "Signal1" };
    FTaskEvent Signal2{ "Signal2" };
    FTaskEvent Signal3{ "Signal3" };

    FTask Task = Launch("ParentTask",
                        [&Signal1, &Signal2, &Signal3]
                        {
                            AddNested(Signal1);
                            AddNested(Signal2);
                            AddNested(Signal3);
                        });

    EXPECT_FALSE(Task.Wait(FMonotonicTimeSpan::FromMilliseconds(50)));
    Signal1.Trigger();
    EXPECT_FALSE(Task.Wait(FMonotonicTimeSpan::FromMilliseconds(50)));
    Signal2.Trigger();
    EXPECT_FALSE(Task.Wait(FMonotonicTimeSpan::FromMilliseconds(50)));
    Signal3.Trigger();
    Task.Wait();
    EXPECT_TRUE(Task.IsCompleted());
}

// ============================================================================
// FPipe Tests
// ============================================================================

class PipeTest : public TaskTestBase
{
  protected:
    void SetUp() override {}
    void TearDown() override {}
};

TEST_F(PipeTest, BasicPipeUsage)
{
    FPipe Pipe{ "BasicPipe" };
    FTask Task1 = Pipe.Launch("Task1", [] {});
    FTask Task2 = Pipe.Launch("Task2", [] {});
    Task2.Wait();
    Pipe.WaitUntilEmpty();
}

TEST_F(PipeTest, SequentialExecution)
{
    FPipe Pipe{ "SequentialPipe" };
    std::atomic<int> Order{ 0 };

    bool bTask1Done = false;
    FTask Task1 = Pipe.Launch("Task1",
                              [&bTask1Done, &Order]
                              {
                                  std::this_thread::sleep_for(std::chrono::milliseconds(50));
                                  EXPECT_EQ(Order.load(), 0);
                                  Order = 1;
                                  bTask1Done = true;
                              });

    Pipe.Launch("Task2", [&bTask1Done, &Order]
                {
        EXPECT_TRUE(bTask1Done);
        EXPECT_EQ(Order.load(), 1);
        Order = 2; })
        .Wait();

    EXPECT_EQ(Order.load(), 2);
    Pipe.WaitUntilEmpty();
}

TEST_F(PipeTest, MultipleTasksAfterCompletion)
{
    FPipe Pipe{ "MultiCompletePipe" };

    Pipe.Launch("Task1", [] {}).Wait();
    Pipe.Launch("Task2", [] {}).Wait();
    Pipe.WaitUntilEmpty();
}

TEST_F(PipeTest, PipeWithPrerequisites)
{
    FPipe Pipe{ "PrereqPipe" };
    FTaskEvent Prereq{ "Prereq" };

    FTask Task = Pipe.Launch("Task", [] {}, Prereq);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT_FALSE(Task.IsCompleted());

    Prereq.Trigger();
    Task.Wait();
    Pipe.WaitUntilEmpty();
}

TEST_F(PipeTest, WaitUntilEmpty)
{
    // Waiting until an empty pipe is empty
    FPipe Pipe{ "EmptyPipe" };
    Pipe.WaitUntilEmpty();
}

TEST_F(PipeTest, WaitUntilEmptyWithWork)
{
    FPipe Pipe{ "WorkPipe" };
    Pipe.Launch("Task", [] {});
    Pipe.WaitUntilEmpty();
}

TEST_F(PipeTest, WaitUntilEmptyWithPrereq)
{
    FPipe Pipe{ "PrereqPipe" };
    FTaskEvent Prereq{ "Prereq" };

    EXPECT_FALSE(Pipe.HasWork());

    FTask Task1 = Pipe.Launch("Task1", [] {}, Prereq);

    // Make sure the pipe knows about the task even if it has prereq
    EXPECT_TRUE(Pipe.HasWork());
    EXPECT_FALSE(Task1.IsCompleted());
    EXPECT_FALSE(Pipe.WaitUntilEmpty(FMonotonicTimeSpan::FromMilliseconds(50)));

    FTask Task2 = Pipe.Launch("Task2", [] {});
    EXPECT_TRUE(Task2.Wait(FMonotonicTimeSpan::FromMilliseconds(1000)));

    EXPECT_FALSE(Pipe.WaitUntilEmpty(FMonotonicTimeSpan::FromMilliseconds(50)));
    EXPECT_FALSE(Task1.IsCompleted());
    EXPECT_TRUE(Task2.IsCompleted());

    Prereq.Trigger();
    EXPECT_TRUE(Pipe.WaitUntilEmpty(FMonotonicTimeSpan::FromMilliseconds(1000)));
    EXPECT_TRUE(Task1.IsCompleted());
    EXPECT_TRUE(Task2.IsCompleted());
}

// ============================================================================
// Task Dependencies Tests
// ============================================================================

class TaskDependenciesTest : public TaskTestBase
{
  protected:
    void SetUp() override {}
    void TearDown() override {}
};

TEST_F(TaskDependenciesTest, SinglePrerequisite)
{
    FTaskEvent Event{ "Event" };
    std::atomic<bool> TaskExecuted{ false };

    FTask Prereq = Launch("Prereq", [&Event]
                          { Event.Wait(); });
    FTask Task = Launch("Task", [&TaskExecuted]
                        { TaskExecuted = true; }, Prereq);

    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT_FALSE(Task.IsCompleted());
    EXPECT_FALSE(TaskExecuted.load());

    Event.Trigger();
    Task.Wait();
    EXPECT_TRUE(TaskExecuted.load());
}

TEST_F(TaskDependenciesTest, MultiplePrerequisites)
{
    FTaskEvent Prereq1{ "Prereq1" };
    FTaskEvent Event{ "Event" };
    FTask Prereq2 = Launch("Prereq2", [&Event]
                           { Event.Wait(); });
    std::atomic<bool> TaskExecuted{ false };

    TTask<void> Task = Launch("Task", [&TaskExecuted]
                              { TaskExecuted = true; }, Prerequisites(Prereq1, Prereq2));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT_FALSE(Task.IsCompleted());

    Prereq1.Trigger();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT_FALSE(Task.IsCompleted());

    Event.Trigger();
    Task.Wait();
    EXPECT_TRUE(TaskExecuted.load());
}

TEST_F(TaskDependenciesTest, TemporaryPrerequisitesAreReturnedByValue)
{
    using TaskList = std::vector<FTask>;
    static_assert(std::is_same_v<decltype(Prerequisites(TaskList{})), TaskList>);

    FTask Prereq = Launch("Prereq", [] {});
    const auto& PrerequisitesFromTemporary = Prerequisites(TaskList{ Prereq });
    ASSERT_EQ(PrerequisitesFromTemporary.size(), 1u);
    PrerequisitesFromTemporary.front().Wait();
    EXPECT_TRUE(Prereq.IsCompleted());
}

TEST_F(TaskDependenciesTest, PipedTaskWithPrerequisite)
{
    // A piped task blocked by a prerequisite doesn't block the pipe
    FPipe Pipe{ "Pipe" };
    FTaskEvent Prereq{ "Prereq" };

    FTask Task1 = Pipe.Launch("Task1", [] {}, Prereq);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT_FALSE(Task1.IsCompleted());

    FTask Task2 = Pipe.Launch("Task2", [] {});
    Task2.Wait();

    Prereq.Trigger();
    Task1.Wait();

    Pipe.WaitUntilEmpty();
}

// ============================================================================
// Stress Tests
// ============================================================================

class TaskStressTest : public TaskTestBase
{
  protected:
    void SetUp() override {}
    void TearDown() override {}
};

TEST_F(TaskStressTest, ManyTasks)
{
    constexpr int NumTasks = 1000;
    std::atomic<int> Counter{ 0 };

    TArray<FTask> Tasks;
    Tasks.Reserve(NumTasks);

    for (int i = 0; i < NumTasks; ++i)
    {
        Tasks.Add(Launch("StressTask", [&Counter]
                         { ++Counter; }));
    }

    Wait(Tasks);
    EXPECT_EQ(Counter.load(), NumTasks);
}

TEST_F(TaskStressTest, NestedSpawning)
{
    constexpr int NumGroups = 10;
    constexpr int TasksPerGroup = 100;
    std::atomic<int> Counter{ 0 };

    TArray<FTask> Groups;
    Groups.Reserve(NumGroups);

    for (int g = 0; g < NumGroups; ++g)
    {
        Groups.Add(Launch("SpawnerGroup",
                          [&Counter]
                          {
                              TArray<FTask> Tasks;
                              Tasks.Reserve(TasksPerGroup);
                              for (int t = 0; t < TasksPerGroup; ++t)
                              {
                                  Tasks.Add(Launch("NestedTask", [&Counter]
                                                   { ++Counter; }));
                              }
                              Wait(Tasks);
                          }));
    }

    Wait(Groups);
    EXPECT_EQ(Counter.load(), NumGroups * TasksPerGroup);
}

TEST_F(TaskStressTest, PipeStress)
{
    constexpr int NumTasks = 500;
    FPipe Pipe{ "StressPipe" };
    std::atomic<int> Counter{ 0 };
    std::atomic<bool> bConcurrentExecution{ false };
    std::atomic<bool> bExecuting{ false };

    TArray<FTask> Tasks;
    Tasks.Reserve(NumTasks);

    for (int i = 0; i < NumTasks; ++i)
    {
        Tasks.Add(Pipe.Launch("PipeTask",
                              [&Counter, &bConcurrentExecution, &bExecuting]
                              {
                                  if (bExecuting.load())
                                  {
                                      bConcurrentExecution = true;
                                  }
                                  bExecuting = true;
                                  ++Counter;
                                  bExecuting = false;
                              }));
    }

    Wait(Tasks);
    Pipe.WaitUntilEmpty();

    EXPECT_EQ(Counter.load(), NumTasks);
    EXPECT_FALSE(bConcurrentExecution.load()) << "Pipe tasks should not execute concurrently";
}

// ============================================================================
// MakeCompletedTask Tests
// ============================================================================

class MakeCompletedTaskTest : public TaskTestBase
{
  protected:
    void SetUp() override {}
    void TearDown() override {}
};

TEST_F(MakeCompletedTaskTest, BasicCompletedTask)
{
    TTask<int> Task = MakeCompletedTask<int>(42);
    EXPECT_TRUE(Task.IsCompleted());
    EXPECT_EQ(Task.GetResult(), 42);
}

TEST_F(MakeCompletedTaskTest, MoveOnlyResult)
{
    TTask<std::unique_ptr<int>> Task = MakeCompletedTask<std::unique_ptr<int>>(std::make_unique<int>(42));
    EXPECT_TRUE(Task.IsCompleted());
    EXPECT_EQ(*Task.GetResult(), 42);
}

// ============================================================================
// IsAwaitable Tests
// ============================================================================

class IsAwaitableTest : public TaskTestBase
{
  protected:
    void SetUp() override {}
    void TearDown() override {}
};

TEST_F(IsAwaitableTest, BasicIsAwaitable)
{
    FTask Task;
    Task.Launch("IsAwaitableTask",
                [&Task]
                {
                    // Task.Wait() would deadlock if called here inside its execution
                    EXPECT_FALSE(Task.IsAwaitable());
                });
    EXPECT_TRUE(Task.IsAwaitable());
    Task.Wait();
}

// ============================================================================
// WaitAny Tests
// ============================================================================

class WaitAnyTest : public TaskTestBase
{
  protected:
};

TEST_F(WaitAnyTest, BlocksIfNoneCompleted)
{
    // blocks if none of tasks is completed
    FTaskEvent Blocker{ "Blocker" }; // blocks all tasks

    TArray<FTask> Tasks;
    Tasks.Add(Launch("Task1", [] {}, Blocker));
    Tasks.Add(Launch("Task2", [] {}, Blocker));

    // Should timeout since no task is complete
    i32 Result = WaitAny(Tasks, FMonotonicTimeSpan::FromMilliseconds(10.0));
    EXPECT_EQ(Result, -1); // INDEX_NONE

    Blocker.Trigger();

    Result = WaitAny(Tasks);
    EXPECT_NE(Result, -1); // Some task completed
}

TEST_F(WaitAnyTest, DoesNotWaitForAllTasks)
{
    // doesn't wait for all tasks
    FTaskEvent Blocker{ "Blocker" };

    TArray<FTask> Tasks;
    Tasks.Add(Launch("Task1", [] {}));
    Tasks.Add(Launch("Task2", [] {}, Blocker)); // is blocked

    i32 Result = WaitAny(Tasks);
    EXPECT_EQ(Result, 0); // First task completed

    Blocker.Trigger();
}

// ============================================================================
// Any Tests (returns a task that completes when any input task completes)
// ============================================================================

class AnyTest : public TaskTestBase
{
  protected:
};

TEST_F(AnyTest, BlocksIfNoneCompleted)
{
    // blocks if none of tasks is completed
    FTaskEvent Blocker{ "Blocker" }; // blocks all tasks

    TArray<FTask> Tasks;
    Tasks.Add(Launch("Task1", [] {}, Blocker));
    Tasks.Add(Launch("Task2", [] {}, Blocker));

    FTask AnyTask = Any(Tasks);
    EXPECT_FALSE(AnyTask.Wait(FMonotonicTimeSpan::FromMilliseconds(10.0)));

    Blocker.Trigger();

    AnyTask.Wait();
    EXPECT_TRUE(AnyTask.IsCompleted());
}

TEST_F(AnyTest, DoesNotWaitForAllTasks)
{
    // doesn't wait for all tasks
    FTaskEvent Blocker{ "Blocker" };

    TArray<FTask> Tasks;
    Tasks.Add(Launch("Task1", [] {}));
    Tasks.Add(Launch("Task2", [] {}, Blocker)); // is blocked

    Any(Tasks).Wait();

    Blocker.Trigger();
}

// ============================================================================
// FTaskConcurrencyLimiter Tests
// ============================================================================
// Tests for the concurrency limiter functionality that ensures a maximum
// number of tasks can run concurrently, with each task receiving a unique slot.

class TaskConcurrencyLimiterTest : public TaskTestBase
{
  protected:
};

TEST_F(TaskConcurrencyLimiterTest, BasicConcurrencyLimit)
{
    constexpr u32 MaxConcurrency = 4;
    constexpr u32 NumItems = 100;

    std::atomic<u32> CurrentConcurrency{ 0 };
    std::atomic<u32> ActualMaxConcurrency{ 0 };
    std::atomic<u32> NumProcessed{ 0 };

    FTaskConcurrencyLimiter Limiter(MaxConcurrency);

    for (u32 i = 0; i < NumItems; ++i)
    {
        Limiter.Push("LimitedTask",
                     [&CurrentConcurrency, &ActualMaxConcurrency, &NumProcessed, MaxConcurrency](u32 Slot)
                     {
                         EXPECT_LT(Slot, MaxConcurrency);

                         u32 Current = CurrentConcurrency.fetch_add(1, std::memory_order_relaxed) + 1;
                         EXPECT_LE(Current, MaxConcurrency);

                         // Track max concurrency reached
                         u32 Max = ActualMaxConcurrency.load(std::memory_order_relaxed);
                         while (Current > Max && !ActualMaxConcurrency.compare_exchange_weak(Max, Current))
                         {
                             // Retry
                         }

                         std::this_thread::yield();

                         CurrentConcurrency.fetch_sub(1, std::memory_order_relaxed);
                         NumProcessed.fetch_add(1, std::memory_order_release);
                     });
    }

    Limiter.Wait();
    EXPECT_EQ(NumProcessed.load(std::memory_order_acquire), NumItems);
}

TEST_F(TaskConcurrencyLimiterTest, MultipleProducers)
{
    constexpr u32 MaxConcurrency = 8;
    constexpr u32 NumItems = 1000;
    constexpr u32 NumPushingTasks = 10;

    std::atomic<u32> CurrentConcurrency{ 0 };
    std::atomic<u32> NumProcessed{ 0 };

    TArray<FTask> PushingTasks;
    PushingTasks.Reserve(NumPushingTasks);

    FTaskConcurrencyLimiter Limiter(MaxConcurrency);

    for (u32 i = 0; i < NumPushingTasks; ++i)
    {
        PushingTasks.Add(Launch("Pusher",
                                [&Limiter, &CurrentConcurrency, &NumProcessed, MaxConcurrency]
                                {
                                    for (u32 j = 0; j < NumItems / NumPushingTasks; ++j)
                                    {
                                        Limiter.Push("LimitedTask",
                                                     [&CurrentConcurrency, &NumProcessed, MaxConcurrency](u32 Slot)
                                                     {
                                                         EXPECT_LT(Slot, MaxConcurrency);

                                                         u32 Current = CurrentConcurrency.fetch_add(1, std::memory_order_relaxed) + 1;
                                                         EXPECT_LE(Current, MaxConcurrency);

                                                         std::this_thread::yield();

                                                         CurrentConcurrency.fetch_sub(1, std::memory_order_relaxed);
                                                         NumProcessed.fetch_add(1, std::memory_order_release);
                                                     });
                                    }
                                }));
    }

    Wait(PushingTasks);
    Limiter.Wait();
    EXPECT_EQ(NumProcessed.load(std::memory_order_acquire), NumItems);
}

TEST_F(TaskConcurrencyLimiterTest, SlotsDoNotOverlap)
{
    constexpr u32 MaxConcurrency = 4;
    constexpr u32 NumItems = 100;

    std::atomic<bool> Slots[MaxConcurrency] = {};
    std::atomic<u32> NumProcessed{ 0 };

    FTaskConcurrencyLimiter Limiter(MaxConcurrency);

    for (u32 i = 0; i < NumItems; ++i)
    {
        Limiter.Push("LimitedTask",
                     [&Slots, &NumProcessed, MaxConcurrency](u32 Slot)
                     {
                         EXPECT_LT(Slot, MaxConcurrency);

                         // Verify slot was not in use
                         bool WasInUse = Slots[Slot].exchange(true, std::memory_order_relaxed);
                         EXPECT_FALSE(WasInUse) << "Slot " << Slot << " was already in use!";

                         std::this_thread::yield();

                         Slots[Slot].store(false, std::memory_order_relaxed);
                         NumProcessed.fetch_add(1, std::memory_order_release);
                     });
    }

    Limiter.Wait();
    EXPECT_EQ(NumProcessed.load(std::memory_order_acquire), NumItems);
}

// ============================================================================
// Deep Retraction Tests
// ============================================================================

class DeepRetractionTest : public TaskTestBase
{
  protected:
};

TEST_F(DeepRetractionTest, TwoLevelsDeep)
{
    // Two levels of prerequisites and two levels of nested tasks
    FTask P11 = Launch("P11", [] {});
    FTask P12 = Launch("P12", [] {});
    FTask P21 = Launch("P21", [] {}, Prerequisites(P11, P12));
    FTask P22 = Launch("P22", [] {});
    FTask N11, N12, N21, N22;

    FTask Task = Launch("MainTask", [&N11, &N12, &N21, &N22]
                        {
            AddNested(N11 = Launch("N11",
                [&N21, &N22]
                {
                    AddNested(N21 = Launch("N21", [] {}));
                    AddNested(N22 = Launch("N22", [] {}));
                }
            ));
            AddNested(N12 = Launch("N12", [] {})); }, Prerequisites(P21, P22));

    Task.Wait();

    EXPECT_TRUE(P11.IsCompleted());
    EXPECT_TRUE(P12.IsCompleted());
    EXPECT_TRUE(P21.IsCompleted());
    EXPECT_TRUE(P22.IsCompleted());
    EXPECT_TRUE(N11.IsCompleted());
    EXPECT_TRUE(N12.IsCompleted());
    EXPECT_TRUE(N21.IsCompleted());
    EXPECT_TRUE(N22.IsCompleted());
}

// ============================================================================
// Inline Task Priority Tests
// ============================================================================

class InlineTaskTest : public TaskTestBase
{
  protected:
};

TEST_F(InlineTaskTest, InlineExecution)
{
    FTaskEvent Block{ "Block" };
    bool bFirstDone = false;
    bool bSecondDone = false;

    // Launch tasks with inline priority - they execute when their prereqs complete
    FTask Task1 = Launch("Task1", [&bFirstDone, &bSecondDone]
                         {
            EXPECT_FALSE(bSecondDone);
            bFirstDone = true; }, Block, ETaskPriority::Normal, EExtendedTaskPriority::Inline);

    FTask Task2 = Launch("Task2", [&bFirstDone, &bSecondDone]
                         {
            EXPECT_TRUE(bFirstDone);
            bSecondDone = true; }, Prerequisites(Block, Task1), ETaskPriority::Normal, EExtendedTaskPriority::Inline);

    Block.Trigger();
    Wait(TArray<FTask>{ Task1, Task2 });

    EXPECT_TRUE(bFirstDone);
    EXPECT_TRUE(bSecondDone);
}

// ============================================================================
// Move-Only Result Type Tests
// ============================================================================

class MoveOnlyResultTest : public TaskTestBase
{
  protected:
};

TEST_F(MoveOnlyResultTest, UniquePtr)
{
    TTask<std::unique_ptr<int>> Task = Launch("MoveOnlyTask",
                                              []
                                              { return std::make_unique<int>(42); });

    std::unique_ptr<int> Result = std::move(Task.GetResult());
    EXPECT_EQ(*Result, 42);
}

TEST_F(MoveOnlyResultTest, MoveConstructableOnly)
{
    static std::atomic<u32> ConstructionsNum{ 0 };
    static std::atomic<u32> DestructionsNum{ 0 };

    struct FMoveConstructable
    {
        FMoveConstructable()
        {
            ConstructionsNum.fetch_add(1, std::memory_order_relaxed);
        }

        FMoveConstructable(FMoveConstructable&&)
            : FMoveConstructable()
        {
        }

        FMoveConstructable(const FMoveConstructable&) = delete;
        FMoveConstructable& operator=(FMoveConstructable&&) = delete;
        FMoveConstructable& operator=(const FMoveConstructable&) = delete;

        ~FMoveConstructable()
        {
            DestructionsNum.fetch_add(1, std::memory_order_relaxed);
        }
    };

    {
        Launch("MoveConstructableTask", []
               { return FMoveConstructable{}; })
            .GetResult();
    }

    // Wait for any background destructions
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    // At least one construction and destruction should have occurred
    EXPECT_GE(ConstructionsNum.load(), 1u);
}

// ============================================================================
// Accessing Task From Inside Its Execution
// ============================================================================

class TaskSelfAccessTest : public TaskTestBase
{
  protected:
};

TEST_F(TaskSelfAccessTest, AccessTaskDuringExecution)
{
    // accessing the task from inside its execution
    FTask Task;
    Task.Launch("SelfAccessTask", [&Task]
                { EXPECT_FALSE(Task.IsCompleted()); });
    Task.Wait();
    EXPECT_TRUE(Task.IsCompleted());
}

// ============================================================================
// Nested Task Stress Test
// ============================================================================

class NestedTaskStressTest : public TaskTestBase
{
  protected:
};

TEST_F(NestedTaskStressTest, ManyNestedTasks)
{
    constexpr u64 Num = 1000;

    for (u64 i = 0; i < Num; ++i)
    {
        FTask Nested;
        FTask Parent = Launch("Parent",
                              [&Nested]
                              {
                                  AddNested(Nested = Launch("Nested", [] {}));
                              });
        Parent.Wait();
        EXPECT_TRUE(Nested.IsCompleted());
        EXPECT_TRUE(Parent.IsCompleted());
    }
}

// ============================================================================
// Triggering FTaskEvent Concurrently Test
// ============================================================================

class ConcurrentEventTriggerTest : public TaskTestBase
{
  protected:
};

TEST_F(ConcurrentEventTriggerTest, TriggerFromMultipleThreads)
{
    // Regression test to ensure we do not assert when triggering an event from more than one thread at a time.
    for (int i = 0; i < 1000; ++i)
    {
        FTaskEvent Event{ "ConcurrentTriggerEvent" };
        FTask DeferredTask = Launch("DeferredTask", [] {}, Event);

        constexpr int NumThreads = 8;
        std::vector<std::thread> Threads;
        Threads.reserve(NumThreads);

        for (int t = 0; t < NumThreads; ++t)
        {
            Threads.emplace_back([&Event, &DeferredTask]
                                 {
                Event.Trigger();
                DeferredTask.Wait(); });
        }

        for (auto& Thread : Threads)
        {
            Thread.join();
        }
    }
}

// ============================================================================
// LowLevelTask UserData Tests
// ============================================================================
// These tests verify that UserData works correctly with LowLevelTasks,
// which is the foundation for FTaskConcurrencyLimiter.

class LowLevelTaskUserDataTest : public TaskTestBase
{
  protected:
};

TEST_F(LowLevelTaskUserDataTest, SetUserDataBeforeLaunch)
{
    // Test that SetUserData works when called before TryLaunch
    std::atomic<void*> ReceivedUserData{ nullptr };
    std::atomic<bool> TaskExecuted{ false };

    LowLevelTasks::FTask Task;
    void* ExpectedUserData = reinterpret_cast<void*>(static_cast<uptr>(42));

    Task.Init("UserDataTest", LowLevelTasks::ETaskPriority::Default,
              [&ReceivedUserData, &TaskExecuted, &Task]()
              {
                  ReceivedUserData.store(Task.GetUserData(), std::memory_order_release);
                  TaskExecuted.store(true, std::memory_order_release);
              });

    // Set user data BEFORE launching
    Task.SetUserData(ExpectedUserData);

    LowLevelTasks::TryLaunch(Task, LowLevelTasks::EQueuePreference::GlobalQueuePreference, true);

    // Spin-wait for completion
    while (!Task.IsCompleted())
    {
        std::this_thread::yield();
    }

    EXPECT_TRUE(TaskExecuted.load());
    EXPECT_EQ(ReceivedUserData.load(), ExpectedUserData);
}

TEST_F(LowLevelTaskUserDataTest, SetUserDataWithSharedTask)
{
    // Test that mirrors FTaskConcurrencyLimiter's pattern:
    // TSharedPtr<FTask> with lambda capturing the shared ptr
    std::atomic<u32> ReceivedSlot{ 0xFFFFFFFF };
    std::atomic<bool> TaskExecuted{ false };

    TSharedPtr<LowLevelTasks::FTask> Task = MakeShared<LowLevelTasks::FTask>();
    constexpr u32 ExpectedSlot = 7;

    Task->Init("SharedUserDataTest", LowLevelTasks::ETaskPriority::Default,
               [&ReceivedSlot, &TaskExecuted, Task]() // Capture Task by value (TSharedPtr copy)
               {
                   u32 Slot = static_cast<u32>(reinterpret_cast<uptr>(Task->GetUserData()));
                   ReceivedSlot.store(Slot, std::memory_order_release);
                   TaskExecuted.store(true, std::memory_order_release);
               });

    // Set user data BEFORE launching (same pattern as TaskConcurrencyLimiter)
    Task->SetUserData(reinterpret_cast<void*>(static_cast<uptr>(ExpectedSlot)));

    LowLevelTasks::TryLaunch(*Task, LowLevelTasks::EQueuePreference::GlobalQueuePreference, true);

    // Spin-wait for completion
    while (!Task->IsCompleted())
    {
        std::this_thread::yield();
    }

    EXPECT_TRUE(TaskExecuted.load());
    EXPECT_EQ(ReceivedSlot.load(), ExpectedSlot);
}

TEST_F(LowLevelTaskUserDataTest, SetUserDataWithQueuedTask)
{
    // Test that exactly mirrors FTaskConcurrencyLimiter's pattern:
    // Task is queued, then later popped and launched with SetUserData
    std::atomic<u32> ReceivedSlot{ 0xFFFFFFFF };
    std::atomic<bool> TaskExecuted{ false };

    TSharedPtr<LowLevelTasks::FTask> Task = MakeShared<LowLevelTasks::FTask>();
    constexpr u32 ExpectedSlot = 3;

    Task->Init("QueuedUserDataTest", LowLevelTasks::ETaskPriority::Default,
               [&ReceivedSlot, &TaskExecuted, Task]() // Capture Task by value (TSharedPtr copy)
               {
                   u32 Slot = static_cast<u32>(reinterpret_cast<uptr>(Task->GetUserData()));
                   ReceivedSlot.store(Slot, std::memory_order_release);
                   TaskExecuted.store(true, std::memory_order_release);
               });

    // Simulate queue: store raw pointer, then retrieve and set user data
    TLockFreePointerListFIFO<LowLevelTasks::FTask, OLO_PLATFORM_CACHE_LINE_SIZE> WorkQueue;
    WorkQueue.Push(Task.Get());

    // Pop from queue and set user data before launching (same as ProcessQueue)
    LowLevelTasks::FTask* PoppedTask = WorkQueue.Pop();
    ASSERT_NE(PoppedTask, nullptr);

    PoppedTask->SetUserData(reinterpret_cast<void*>(static_cast<uptr>(ExpectedSlot)));
    LowLevelTasks::TryLaunch(*PoppedTask, LowLevelTasks::EQueuePreference::GlobalQueuePreference, true);

    // Spin-wait for completion
    while (!Task->IsCompleted())
    {
        std::this_thread::yield();
    }

    EXPECT_TRUE(TaskExecuted.load());
    EXPECT_EQ(ReceivedSlot.load(), ExpectedSlot);
}

TEST_F(LowLevelTaskUserDataTest, ConcurrencyLimiterSimulation)
{
    // Full simulation of FTaskConcurrencyLimiter with multiple tasks
    constexpr u32 MaxConcurrency = 4;
    constexpr u32 NumTasks = 20;

    std::atomic<u32> CompletedCount{ 0 };
    std::atomic<bool> AnyFailure{ false };

    TLockFreePointerListFIFO<LowLevelTasks::FTask, OLO_PLATFORM_CACHE_LINE_SIZE> WorkQueue;
    // TSharedPtr wraps std::shared_ptr and requires normal move construction.
    std::vector<TSharedPtr<LowLevelTasks::FTask>> Tasks;
    Tasks.reserve(NumTasks);

    // Create and queue all tasks (similar to Push)
    for (u32 i = 0; i < NumTasks; ++i)
    {
        TSharedPtr<LowLevelTasks::FTask> Task = MakeShared<LowLevelTasks::FTask>();
        Tasks.push_back(Task);

        Task->Init("SimTask", LowLevelTasks::ETaskPriority::Default,
                   [&CompletedCount, &AnyFailure, Task, MaxConcurrency]()
                   {
                       if (u32 Slot = static_cast<u32>(reinterpret_cast<uptr>(Task->GetUserData())); Slot >= MaxConcurrency)
                       {
                           AnyFailure.store(true, std::memory_order_release);
                       }
                       CompletedCount.fetch_add(1, std::memory_order_release);
                   });

        WorkQueue.Push(Task.Get());
    }

    // Pop and launch all tasks with slots (similar to ProcessQueue)
    u32 SlotCounter = 0;
    while (LowLevelTasks::FTask* PoppedTask = WorkQueue.Pop())
    {
        u32 Slot = SlotCounter % MaxConcurrency;
        ++SlotCounter;

        PoppedTask->SetUserData(reinterpret_cast<void*>(static_cast<uptr>(Slot)));
        LowLevelTasks::TryLaunch(*PoppedTask, LowLevelTasks::EQueuePreference::GlobalQueuePreference, true);
    }

    // Wait for all tasks
    for (const auto& Task : Tasks)
    {
        while (!Task->IsCompleted())
        {
            std::this_thread::yield();
        }
    }

    EXPECT_FALSE(AnyFailure.load());
    EXPECT_EQ(CompletedCount.load(), NumTasks);
}

TEST_F(LowLevelTaskUserDataTest, SimpleFTaskConcurrencyLimiterTest)
{
    // Simplest possible test of FTaskConcurrencyLimiter
    constexpr u32 MaxConcurrency = 2;
    std::atomic<u32> ReceivedSlots{ 0 };
    std::atomic<bool> AnyBadSlot{ false };

    FTaskConcurrencyLimiter Limiter(MaxConcurrency);

    // Push a single task
    Limiter.Push("SingleTask",
                 [&ReceivedSlots, &AnyBadSlot, MaxConcurrency](u32 Slot)
                 {
                     if (Slot >= MaxConcurrency)
                     {
                         AnyBadSlot.store(true, std::memory_order_release);
                     }
                     ReceivedSlots.fetch_add(1, std::memory_order_release);
                 });

    Limiter.Wait();

    EXPECT_FALSE(AnyBadSlot.load());
    EXPECT_EQ(ReceivedSlots.load(), 1u);
}

TEST_F(LowLevelTaskUserDataTest, MultipleFTaskConcurrencyLimiterTest)
{
    // Test with multiple tasks
    constexpr u32 MaxConcurrency = 4;
    constexpr u32 NumTasks = 100;
    std::atomic<u32> CompletedCount{ 0 };
    std::atomic<bool> AnyBadSlot{ false };

    FTaskConcurrencyLimiter Limiter(MaxConcurrency);

    for (u32 i = 0; i < NumTasks; ++i)
    {
        Limiter.Push("MultiTask",
                     [&CompletedCount, &AnyBadSlot, MaxConcurrency](u32 Slot)
                     {
                         if (Slot >= MaxConcurrency)
                         {
                             AnyBadSlot.store(true, std::memory_order_release);
                         }
                         CompletedCount.fetch_add(1, std::memory_order_release);
                     });
    }

    Limiter.Wait();

    EXPECT_FALSE(AnyBadSlot.load());
    EXPECT_EQ(CompletedCount.load(), NumTasks);
}

// ============================================================================
// Cancellation Token Tests (ported from UE5.7)
// ============================================================================

class CancellationTokenTest : public TaskTestBase
{
  protected:
};

TEST_F(CancellationTokenTest, BasicCancellation)
{
    // Test that a task can see the cancellation request
    FCancellationToken CancellationToken;
    FManualResetEvent BlockExecution;

    std::atomic<bool> TaskSawCancellation{ false };
    std::atomic<bool> Task2Executed{ false };

    // Check that a task sees cancellation request
    FTask Task1 = Launch("CancellationTest1",
                         [&CancellationToken, &BlockExecution, &TaskSawCancellation]
                         {
                             BlockExecution.Wait();
                             TaskSawCancellation = CancellationToken.IsCanceled();
                         });

    // Same token can be used with multiple tasks to cancel them all
    // A task can ignore cancellation request
    FTask Task2 = Launch("CancellationTest2",
                         [&CancellationToken, &Task2Executed]
                         {
                             Task2Executed = true;
                         });

    CancellationToken.Cancel();
    BlockExecution.Notify();

    Task1.Wait();
    Task2.Wait();

    EXPECT_TRUE(TaskSawCancellation.load());
    EXPECT_TRUE(Task2Executed.load());
}

TEST_F(CancellationTokenTest, MultipleTasks)
{
    // Test multiple tasks observing the same cancellation token
    FCancellationToken CancellationToken;
    constexpr u32 NumTasks = 10;
    std::atomic<u32> TasksSawCancellation{ 0 };
    FManualResetEvent StartEvent;

    TArray<FTask> Tasks;
    for (u32 i = 0; i < NumTasks; ++i)
    {
        Tasks.Add(Launch("MultiCancelTest",
                         [&CancellationToken, &TasksSawCancellation, &StartEvent]
                         {
                             StartEvent.Wait();
                             if (CancellationToken.IsCanceled())
                             {
                                 TasksSawCancellation.fetch_add(1, std::memory_order_relaxed);
                             }
                         }));
    }

    // Cancel before releasing the tasks
    CancellationToken.Cancel();
    StartEvent.Notify();

    Wait(Tasks);

    EXPECT_EQ(TasksSawCancellation.load(), NumTasks);
}

// ============================================================================
// Worker Restart Tests (ported from UE5.7)
// ============================================================================

class WorkerRestartTest : public TaskTestBase
{
  protected:
};

TEST_F(WorkerRestartTest, LoneStandbyWorker)
{
    // We absolutely need oversubscription to kick in to test this.
    // So only use a single worker to make sure that happens.
    LowLevelTasks::FScheduler::Get().RestartWorkers(1, 0);

    FManualResetEvent OversubscribeeReadyEvent;
    FManualResetEvent OversubscriberReadyEvent;
    FManualResetEvent OversubscribeeDoneEvent;
    FManualResetEvent OversubscriberDoneEvent;
    FManualResetEvent LocalQueueEvent;

    FTask Oversubscriber = Launch("Oversubscriber",
                                  [&]()
                                  {
                                      LowLevelTasks::FOversubscriptionScope _;
                                      OversubscriberReadyEvent.Notify();
                                      OversubscriberDoneEvent.Wait();
                                  });

    // Wait until the oversubscription scope is active
    OversubscriberReadyEvent.Wait();

    FTask Oversubscribee = Launch("Oversubscribee",
                                  [&]()
                                  {
                                      OversubscribeeReadyEvent.Notify();
                                      OversubscribeeDoneEvent.Wait();
                                  });

    // The first subsequent of a task is sent to the local queue
    // so setup ourself to be the subsequent of the oversubscribee.
    Launch("LocalQueueTask", [&]()
           { LocalQueueEvent.Notify(); }, Prerequisites(Oversubscribee));

    // Wait until the oversubscribee task is launched.
    OversubscribeeReadyEvent.Wait();
    // Now close the oversubscription scope while the oversubcribee is still executing.
    OversubscriberDoneEvent.Notify();
    // Wait until the oversubscriber has closed its oversubscription scope.
    Oversubscriber.Wait();
    // Now release the oversubscribee so it finishes executing and release its subsequent.
    OversubscribeeDoneEvent.Notify();

    // Verify that we did not timeout (i.e. deadlock).
    // Wait for up to 5 seconds
    bool Completed = LocalQueueEvent.WaitFor(FMonotonicTimeSpan::FromSeconds(5.0));
    EXPECT_TRUE(Completed) << "Test likely deadlocked - LoneStandbyWorker bug";

    // Restore workers
    LowLevelTasks::FScheduler::Get().RestartWorkers();
}

TEST_F(WorkerRestartTest, RestartWorkersAndOversubscription)
{
    // Stress test RestartWorkers while having task performing oversubscription
    constexpr i32 NumIterations = 100; // Reduced from 10000 for faster test execution

    for (i32 Index = 0; Index < NumIterations; ++Index)
    {
        FTask Task = Launch("OversubTask",
                            [&]()
                            {
                                // Just trigger oversubscription
                                LowLevelTasks::FOversubscriptionScope _;
                            });

        // For the repro to work we need to trigger oversubscription right between the time
        // we acquire the critical section and before the waiting queues are shut down.
        LowLevelTasks::FScheduler::Get().RestartWorkers(0, 4);

        Task.Wait();
    }

    // Restore original worker count
    LowLevelTasks::FScheduler::Get().RestartWorkers();
}

TEST_F(WorkerRestartTest, RestartWorkersAndExternalThreads)
{
    // Stress test RestartWorkers while having a thread trying to launch tasks on workers
    struct SharedState
    {
        std::atomic<bool> Exit{ false };
        std::atomic<u32> TaskExecutions{ 0 };
        std::atomic<u32> CallbackExecutions{ 0 };
        std::atomic<u32> TasksReleased{ 0 };
        FManualResetEvent Started;
        FManualResetEvent Done;
        FManualResetEvent CallbackFinished;
    };
    auto state = std::make_shared<SharedState>();

    // Wait() retracts the task and runs it on the launching thread, but the
    // task's entry stays in the scheduler's queue, and keeps the task object
    // alive, until a worker dequeues it. The launcher makes such entries as
    // fast as it can loop, and workers that are being restarted on a starved
    // machine discard them more slowly. With nothing to hold the launcher back,
    // 660,000 finished tasks were queued at once on four cores shared with five
    // busy processes, and a CI runner that shares four cores between six test
    // processes reached the 6 GB memory ceiling. The task's result is destroyed
    // with the task object, so it counts the releases, and the launcher waits
    // while too many of its tasks are still queued.
    struct FCountsItsRelease
    {
        std::shared_ptr<SharedState> State;

        explicit FCountsItsRelease(std::shared_ptr<SharedState> InState) : State(std::move(InState)) {}
        FCountsItsRelease(FCountsItsRelease&&) noexcept = default;
        FCountsItsRelease& operator=(FCountsItsRelease&&) noexcept = default;
        FCountsItsRelease(const FCountsItsRelease&) = delete;
        FCountsItsRelease& operator=(const FCountsItsRelease&) = delete;
        ~FCountsItsRelease()
        {
            if (State)
            {
                State->TasksReleased.fetch_add(1, std::memory_order_relaxed);
            }
        }
    };
    static constexpr u32 MaxTasksStillQueued = 4096;
    struct ExitAndRestoreWorkers
    {
        std::shared_ptr<SharedState> State;
        ~ExitAndRestoreWorkers()
        {
            State->Exit.store(true, std::memory_order_relaxed);
            LowLevelTasks::FScheduler::Get().RestartWorkers();
        }
    } cleanup{ state };

    // Use Async(EAsyncExecution::Thread, ...) like UE5.7 does
    auto future = Async(EAsyncExecution::Thread, [state]()
                        {
                            while (!state->Exit.load(std::memory_order_relaxed))
                            {
                                Launch("ExternalTask", [state]()
                                       { return FCountsItsRelease(state); })
                                    .Wait();
                                const u32 launched = state->TaskExecutions.fetch_add(1, std::memory_order_relaxed) + 1;
                                state->Started.Notify();

                                while (launched - state->TasksReleased.load(std::memory_order_relaxed) > MaxTasksStillQueued &&
                                       !state->Exit.load(std::memory_order_relaxed))
                                {
                                    // Sleep, not yield: the workers need the core to catch up.
                                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                                }
                            }
                            state->Done.Notify(); }, [state]
                        {
                            state->CallbackExecutions.fetch_add(1, std::memory_order_relaxed);
                            state->CallbackFinished.Notify(); });
    ASSERT_TRUE(state->Started.WaitFor(FMonotonicTimeSpan::FromSeconds(5.0)))
        << "external thread must execute real task work before the restart stress begins";
    const u32 executionsBeforeRestarts = state->TaskExecutions.load(std::memory_order_relaxed);

    constexpr i32 NumIterations = 1000; // Match UE5.7's iteration count

    for (i32 Index = 0; Index < NumIterations; ++Index)
    {
        // For the repro to work we need to launch tasks to try to start new workers while
        // we're shutting down and restarting workers.
        LowLevelTasks::FScheduler::Get().RestartWorkers(0, 4);
    }

    EXPECT_GT(state->TaskExecutions.load(std::memory_order_relaxed), executionsBeforeRestarts)
        << "external task work must continue while scheduler workers restart";
    state->Exit.store(true, std::memory_order_relaxed);
    ASSERT_TRUE(state->Done.WaitFor(FMonotonicTimeSpan::FromSeconds(5.0)));
    ASSERT_TRUE(future.WaitFor(FMonotonicTimeSpan::FromSeconds(5.0)));
    future.Get();
    ASSERT_TRUE(state->CallbackFinished.WaitFor(FMonotonicTimeSpan::FromSeconds(5.0)));
    EXPECT_GT(state->TaskExecutions.load(std::memory_order_relaxed), 0u);
    EXPECT_EQ(state->CallbackExecutions.load(std::memory_order_relaxed), 1u);
}

// A worker that waits for a task parks through the ParkingLot, and opens an
// oversubscription scope from inside it, after its wait node was queued. When
// that reaches the oversubscription limit, the limit event is broadcast under a
// lock, and that lock must not park the thread through the ParkingLot a second
// time: the second park overwrote the queued node. Here the first broadcast
// holds the lock (its callback sleeps) while another worker reaches the limit
// again. The workers block on task events because those park through the
// ParkingLot; an FManualResetEvent waits on its own futex and queues no node.
TEST_F(WorkerRestartTest, ReachingTheOversubscriptionLimitWhileParkedDoesNotParkAgain)
{
    LowLevelTasks::FScheduler& scheduler = LowLevelTasks::FScheduler::Get();
    scheduler.RestartWorkers(2, 0);
    struct RestoreWorkers
    {
        ~RestoreWorkers()
        {
            LowLevelTasks::FScheduler::Get().GetOversubscriptionLimitReachedEvent().Clear();
            LowLevelTasks::FScheduler::Get().RestartWorkers();
        }
    } restore;

    constexpr i32 MaxTasks = 32;
    struct SharedState
    {
        std::atomic<i32> Broadcasts{ 0 };
        std::atomic<bool> FirstBroadcastDone{ false };
        std::atomic<bool> SecondWaitBeganDuringFirstBroadcast{ false };
        std::atomic<i32> Started{ 0 };
        std::atomic<i32> Finished{ 0 };
        std::vector<FTaskEvent> Release;
        FTaskEvent SecondRelease{ "SecondRelease" };
    };
    auto state = std::make_shared<SharedState>();
    for (i32 index = 0; index < MaxTasks; ++index)
    {
        state->Release.emplace_back("Release");
    }

    scheduler.GetOversubscriptionLimitReachedEvent().Add(
        [state]
        {
            if (state->Broadcasts.fetch_add(1, std::memory_order_relaxed) == 0)
            {
                // Hold the event's lock while another worker reaches the limit.
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
                state->FirstBroadcastDone.store(true, std::memory_order_release);
            }
        });

    // Block one worker after another until the limit is reached.
    i32 launched = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (state->Broadcasts.load(std::memory_order_relaxed) == 0 && launched < MaxTasks &&
           std::chrono::steady_clock::now() < deadline)
    {
        const i32 index = launched++;
        Launch("BlocksAWorker", [state, index]
               {
                   state->Started.fetch_add(1, std::memory_order_relaxed);
                   state->Release[static_cast<sizet>(index)].Wait();
                   if (index == 0)
                   {
                       state->SecondWaitBeganDuringFirstBroadcast.store(
                           !state->FirstBroadcastDone.load(std::memory_order_acquire), std::memory_order_relaxed);
                       state->SecondRelease.Wait();
                   }
                   state->Finished.fetch_add(1, std::memory_order_relaxed); });
        while (state->Started.load(std::memory_order_relaxed) < launched && state->Broadcasts.load(std::memory_order_relaxed) == 0 &&
               std::chrono::steady_clock::now() < deadline)
        {
            std::this_thread::yield();
        }
        // Give the task time to block, which is what counts towards the limit.
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }

    // Every blocked task is released before the test ends, on every path:
    // RestoreWorkers stops the workers, which joins them.
    const auto releaseAll = [&state]
    {
        for (i32 index = 0; index < MaxTasks; ++index)
        {
            state->Release[static_cast<sizet>(index)].Trigger();
        }
        state->SecondRelease.Trigger();
    };
    const bool bReachedTheLimit = state->Broadcasts.load() > 0;
    if (bReachedTheLimit)
    {
        // The first broadcast is asleep under the lock. Wake the first task: it
        // blocks again at once, reaches the limit again and has to wait for that lock.
        state->Release[0].Trigger();
        while (!state->FirstBroadcastDone.load(std::memory_order_acquire))
        {
            std::this_thread::yield();
        }
    }
    releaseAll();

    const auto finishDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (state->Finished.load(std::memory_order_relaxed) < launched && std::chrono::steady_clock::now() < finishDeadline)
    {
        std::this_thread::yield();
    }
    EXPECT_EQ(state->Finished.load(), launched) << "a blocked task never woke";
    ASSERT_TRUE(bReachedTheLimit) << "blocking " << launched << " workers never reached the oversubscription limit";
    EXPECT_TRUE(state->SecondWaitBeganDuringFirstBroadcast.load())
        << "the second limit was not reached while the first broadcast held the lock, so nothing was tested";
}

// RestartWorkers has to wake a worker for a task that was queued while it ran.
// A thread launching during the restart queues its task and wakes no one; the
// new workers scan the queues once when they start, and a task queued after
// that scan sat there until some unrelated launch woke a worker.
//
// The launcher never waits on its task through the scheduler: Wait() retracts
// the task and runs it inline, which hides a missed wake-up. That is why
// RestartWorkersAndExternalThreads above cannot see this.
TEST_F(WorkerRestartTest, ATaskLaunchedDuringARestartRunsWithoutAnotherLaunch)
{
    struct SharedState
    {
        std::atomic<bool> Exit{ false };
        std::atomic<u32> Launched{ 0 };
        std::atomic<u32> Executed{ 0 };
    };
    auto state = std::make_shared<SharedState>();
    struct RestoreWorkers
    {
        ~RestoreWorkers()
        {
            LowLevelTasks::FScheduler::Get().RestartWorkers();
        }
    } restore;

    // One task at a time, so a task that is not woken for stays the only one.
    std::thread launcher(
        [state]
        {
            while (!state->Exit.load(std::memory_order_relaxed))
            {
                state->Launched.fetch_add(1, std::memory_order_relaxed);
                Launch("FireAndForget", [state]
                       { state->Executed.fetch_add(1, std::memory_order_relaxed); });
                while (state->Executed.load(std::memory_order_relaxed) != state->Launched.load(std::memory_order_relaxed) &&
                       !state->Exit.load(std::memory_order_relaxed))
                {
                    std::this_thread::yield();
                }
            }
        });

    constexpr i32 NumIterations = 1000;
    i32 stalledAfterRestart = -1;
    for (i32 Index = 0; Index < NumIterations && stalledAfterRestart < 0; ++Index)
    {
        LowLevelTasks::FScheduler::Get().RestartWorkers(0, 4);

        // Whatever was launched during this restart has to run before the next
        // one, whose fresh workers would find it in their first scan.
        const u32 launched = state->Launched.load(std::memory_order_relaxed);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (state->Executed.load(std::memory_order_relaxed) < launched)
        {
            if (std::chrono::steady_clock::now() > deadline)
            {
                stalledAfterRestart = Index;
                break;
            }
            std::this_thread::yield();
        }
    }

    state->Exit.store(true, std::memory_order_relaxed);
    launcher.join();
    EXPECT_EQ(stalledAfterRestart, -1)
        << "a task launched while the workers restarted was still queued 2 s after restart " << stalledAfterRestart
        << " returned, with every worker asleep";
}

TEST_F(WorkerRestartTest, BackgroundWithNormalAsPrereq)
{
    // This test will force the scheduling of a background task from the normal task
    // which exercises some code in the scheduler to send the task to the global queue
    // and always wake up a worker since background tasks can't run on normal threads.
    constexpr i32 NumIterations = 100;

    for (i32 Index = 0; Index < NumIterations; ++Index)
    {
        // Launch Normal task first and use it as prereq for the background one
        FTask NormalTask = Launch("NormalTask", []() {});

        FTask BackgroundTask = Launch("BackgroundTask", []() {}, Prerequisites(NormalTask), LowLevelTasks::ETaskPriority::BackgroundNormal);

        // Wait with timeout to detect deadlocks
        auto StartTime = std::chrono::steady_clock::now();
        while (!BackgroundTask.IsCompleted())
        {
            if (auto Elapsed = std::chrono::steady_clock::now() - StartTime; std::chrono::duration_cast<std::chrono::seconds>(Elapsed).count() > 10)
            {
                FAIL() << "Test is likely deadlocked, aborting.";
                return;
            }
            std::this_thread::yield();
        }
    }
}

// ============================================================================
// Scheduler state at thread exit
// ============================================================================

class SchedulerThreadExitTest : public TaskTestBase
{
};

namespace
{
    struct FAsksWhetherItIsAWorkerWhenDestroyed
    {
        std::atomic<i32>* Answer = nullptr;

        ~FAsksWhetherItIsAWorkerWhenDestroyed()
        {
            Answer->store(LowLevelTasks::FScheduler::Get().IsWorkerThread() ? 1 : 0, std::memory_order_relaxed);
        }
    };
} // namespace

// Code that runs after a thread's scheduler values are destroyed still asks
// whether it is on a worker: a task drained by ~FScheduler does, from
// ExecuteTask and from IsInWorkerThread or ParallelFor in its body. The answer
// is no, not a read through the destroyed holder.
//
// thread_local destructors run in reverse order of construction, so the object
// below, constructed before the thread first uses the scheduler, is destroyed
// after the scheduler's values where thread_locals are constructed on first
// use (Linux). Under the MSVC ABI the scheduler's holder is constructed when
// the thread starts, and this is the plain case.
TEST_F(SchedulerThreadExitTest, IsWorkerThreadAnswersAfterTheThreadsSchedulerValuesAreGone)
{
    std::atomic<i32> answer{ -1 };
    std::thread thread(
        [&answer]
        {
            thread_local FAsksWhetherItIsAWorkerWhenDestroyed asksWhenDestroyed;
            asksWhenDestroyed.Answer = &answer;
            Launch("UsesTheSchedulerValues", []() {}).Wait();
        });
    thread.join();
    EXPECT_EQ(answer.load(), 0);
}
