#pragma once

#include "OloEngine/Renderer/Debug/GPUPassTimerPool.h"

#include <functional>
#include <utility>

namespace OloEngine::Benchmark
{
    // BeginFrame can retire multiple query slots. Polling its latest result
    // loses all but the last one. Observe each retirement on the render thread
    // during a capture, without polling, waiting or copying frames otherwise.
    class ResolvedFrameTrace
    {
      public:
        using Observer = std::function<void(const GPUPassTimerPool::FrameTimings&)>;

        explicit ResolvedFrameTrace(Observer observer)
            : m_Previous(std::exchange(s_Observer, std::move(observer))) {}
        ~ResolvedFrameTrace()
        {
            s_Observer = std::move(m_Previous);
        }

        ResolvedFrameTrace(const ResolvedFrameTrace&) = delete;
        ResolvedFrameTrace& operator=(const ResolvedFrameTrace&) = delete;

        static void Publish(const GPUPassTimerPool& pool)
        {
            if (s_Observer)
                s_Observer(pool.GetLastFrameTimings());
        }

      private:
        inline static thread_local Observer s_Observer;
        Observer m_Previous;
    };
} // namespace OloEngine::Benchmark
