#pragma once

#include <algorithm>
#include <cstdint>
#include <chrono>
#include <functional>
#include <string_view>
#include <utility>

namespace OloEngine
{
    // Game-thread checkpoints. Labels have static storage.
    struct LaunchProgress
    {
        const char* Label = "Starting";
        std::uint64_t Completed = 0;
        std::uint64_t Total = 1;

        [[nodiscard]] float Fraction() const
        {
            return Total ? static_cast<float>(std::min(Completed, Total)) / static_cast<float>(Total) : 0.0f;
        }
    };

    class LaunchProgressChannel
    {
      public:
        inline static thread_local LaunchProgressChannel* Active = nullptr;
        std::function<void()> Present;
        std::function<bool()> PresenterReady;
        using Clock = std::chrono::steady_clock;

        explicit LaunchProgressChannel(std::function<Clock::time_point()> now = Clock::now)
            : m_Now(std::move(now)) {}
        LaunchProgressChannel(const LaunchProgressChannel&) = delete;
        LaunchProgressChannel& operator=(const LaunchProgressChannel&) = delete;

        ~LaunchProgressChannel()
        {
            if (Active == this)
                Active = nullptr;
        }

        // The callback pumps events before it owns the display. Give the
        // first boot draw its own deadline so a recent pump cannot hide it.
        [[nodiscard]] static bool BootFrameDue()
        {
            if (!Active || !Active->Present)
                return true;
            return !Active->m_Presenting && !(Active->PresenterReady && Active->PresenterReady()) &&
                   Active->m_Now() >= Active->m_NextBootFrame;
        }

        static void BootFramePresented()
        {
            if (Active)
                Active->m_NextBootFrame = Active->m_Now() + FrameInterval;
        }

        static void Report(LaunchProgress progress)
        {
            if (Active && !Active->m_Presenting)
            {
                Active->m_Progress = progress;
                Pulse();
            }
        }

        // Bound each slice by elapsed work, never advance the displayed
        // counter on a timer. Workers have no presenter or graphics context.
        static void Pulse()
        {
            if (!Active || !Active->Present || Active->m_Presenting)
                return;
            auto& channel = *Active;
            const auto now = channel.m_Now();
            if (now < channel.m_NextFrame)
                return;
            struct Reset
            {
                bool& Flag;
                ~Reset()
                {
                    Flag = false;
                }
            } reset{ channel.m_Presenting };
            channel.m_Presenting = true;
            channel.Present();
            // A vsync-bound swap can itself exceed a slice. Always give
            // the next batch a full slice of work after it returns.
            channel.m_NextFrame = channel.m_Now() + FrameInterval;
        }

        [[nodiscard]] LaunchProgress Read() const
        {
            return m_Progress;
        }

        // Poll events on every pulse, even when the previous image can stay
        // on screen. Swapping the same panel while a worker runs can block
        // the game thread on the driver just as that worker finishes.
        [[nodiscard]] bool NeedsRedraw() const
        {
            return !m_LastDraw.Label || m_Progress.Completed != m_LastDraw.Completed ||
                   m_Progress.Total != m_LastDraw.Total ||
                   std::string_view(m_Progress.Label) != m_LastDraw.Label ||
                   m_Now() >= m_Refresh;
        }

        void DidRedraw()
        {
            m_LastDraw = m_Progress;
            m_Refresh = m_Now() + std::chrono::milliseconds(100);
        }

      private:
        static constexpr auto FrameInterval = std::chrono::milliseconds(16);
        std::function<Clock::time_point()> m_Now;
        Clock::time_point m_NextFrame{};
        Clock::time_point m_NextBootFrame{};
        Clock::time_point m_Refresh{};
        LaunchProgress m_LastDraw{ nullptr };
        LaunchProgress m_Progress;
        bool m_Presenting = false;
    };
} // namespace OloEngine
