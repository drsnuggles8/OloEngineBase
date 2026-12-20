#pragma once

#include <algorithm>
#include <cstdint>
#include <chrono>
#include <functional>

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

        ~LaunchProgressChannel()
        {
            if (Active == this)
                Active = nullptr;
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
            const auto now = std::chrono::steady_clock::now();
            if (now < channel.m_NextFrame)
                return;
            channel.m_NextFrame = now + std::chrono::milliseconds(16);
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
        }

        [[nodiscard]] LaunchProgress Read() const
        {
            return m_Progress;
        }

      private:
        std::chrono::steady_clock::time_point m_NextFrame{};
        LaunchProgress m_Progress;
        bool m_Presenting = false;
    };
} // namespace OloEngine
