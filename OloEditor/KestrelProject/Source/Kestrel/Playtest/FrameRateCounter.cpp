#include "OloEnginePCH.h"

#include "Kestrel/Playtest/FrameRateCounter.h"

#include "OloEngine/Accessibility/AccessibilitySettings.h"

#include <cmath>
#include <format>

#ifndef KESTREL_PLAYTEST_BUILD
#error "Source/CMakeLists.txt sets KESTREL_PLAYTEST_BUILD to 1 or 0 for this file"
#endif

namespace Kestrel
{
    using OloEngine::FrameRateDisplay;

    bool IsPlaytestBuild()
    {
        return KESTREL_PLAYTEST_BUILD != 0;
    }

    FrameRateDisplay FrameRateCounter::Shown(const FrameRateDisplay choice, const bool playtest)
    {
        if (choice != FrameRateDisplay::GameDefault)
            return choice;
        return playtest ? FrameRateDisplay::Fps : FrameRateDisplay::Off;
    }

    FrameRateDisplay FrameRateCounter::Next(const FrameRateDisplay shown)
    {
        switch (shown)
        {
            case FrameRateDisplay::Fps:
                return FrameRateDisplay::FpsAndTime;
            case FrameRateDisplay::FpsAndTime:
                return FrameRateDisplay::Off;
            case FrameRateDisplay::GameDefault:
            case FrameRateDisplay::Off:
                break;
        }
        return FrameRateDisplay::Fps;
    }

    std::string_view FrameRateCounter::Label(const FrameRateDisplay shown)
    {
        switch (shown)
        {
            case FrameRateDisplay::Fps:
                return "FPS";
            case FrameRateDisplay::FpsAndTime:
                return "FPS with frame time";
            case FrameRateDisplay::GameDefault:
            case FrameRateDisplay::Off:
                break;
        }
        return "Off";
    }

    f32 FrameRateCounter::BoxHeight()
    {
        return OloEngine::Accessibility::ResolveFontSize(kType) * 1.5f;
    }

    void FrameRateCounter::Add(const f32 ms)
    {
        if (!std::isfinite(ms) || ms <= 0.0f)
            return;
        m_Ms += ms;
        ++m_Frames;
        if (m_Ms < kWindowMs)
            return;
        const f32 mean = m_Ms / static_cast<f32>(m_Frames);
        m_Rate = std::format("{:.0f} FPS", 1000.0f / mean);
        m_RateAndTime = std::format("{}   {:.1f} ms", m_Rate, mean);
        m_Ms = 0.0f;
        m_Frames = 0;
    }

    std::string_view FrameRateCounter::Text(const FrameRateDisplay shown) const
    {
        switch (shown)
        {
            case FrameRateDisplay::Fps:
                return m_Rate;
            case FrameRateDisplay::FpsAndTime:
                return m_RateAndTime;
            case FrameRateDisplay::GameDefault:
            case FrameRateDisplay::Off:
                break;
        }
        return {};
    }
} // namespace Kestrel
