#pragma once

#include <chrono>
#include <string_view>

namespace OloEngine::LaunchTimeline
{
    // Opt-in main thread trace. Durations use one steady clock. The wall anchor
    // lets the launcher include OS loader work before main() in the same table.
    using Clock = std::chrono::steady_clock;
    void Begin(Clock::time_point entry, std::chrono::system_clock::time_point wall);
    void Mark(std::string_view event);
    void PollEvents();
    void ReportPass(std::string_view name, double cpuMs);
    void ReportWork();

    // Overlapping wall times on the launch thread. A preparation may also
    // pump events and present a panel while it waits on workers.
    enum class Activity
    {
        Panel,
        Forest,
        Crowd,
        ComputeWait,
        Count
    };

    class ScopedActivity
    {
      public:
        explicit ScopedActivity(Activity activity);
        ~ScopedActivity();
        ScopedActivity(const ScopedActivity&) = delete;
        ScopedActivity& operator=(const ScopedActivity&) = delete;

      private:
        Activity m_Activity;
        Clock::time_point m_Start{};
    };
    // A draw is not a present. In particular Vulkan can skip a frame on resize.
    enum class Frame
    {
        Other,
        Warmup,
        Loading,
        Shell
    };
    void Drawn(Frame frame);
    void Presented();
    void RequestScene(bool restoring);
    void RefuseScene();
} // namespace OloEngine::LaunchTimeline
