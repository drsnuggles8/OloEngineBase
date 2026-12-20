#pragma once

#include <algorithm>
#include <cstdint>
#include <mutex>

namespace OloEngine
{
    // One writer, the game thread. The native loading window only reads
    // snapshots. Labels have static storage. No elapsed-time estimates.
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

        static void Report(LaunchProgress progress)
        {
            if (Active)
            {
                const std::scoped_lock lock(Active->m_Mutex);
                Active->m_Progress = progress;
            }
        }

        [[nodiscard]] LaunchProgress Read() const
        {
            const std::scoped_lock lock(m_Mutex);
            return m_Progress;
        }

      private:
        mutable std::mutex m_Mutex;
        LaunchProgress m_Progress;
    };
} // namespace OloEngine
