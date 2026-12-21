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
