#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/UserSettings.h"

#include <string>
#include <string_view>

// The small frame-rate display in the lower left corner (#2207): off, the frame rate, or the frame
// rate and the frame time. The player's choice is UserSettings' Interface.FrameRate; the app shell
// feeds the counter one interval a frame and draws its text (Menu::Ui::Corner). The HUD keeps the
// corner free for it (HudLayout.CornerBand in C#).
namespace Kestrel
{
    // A playtest build shows the frame rate until the player says otherwise; a release does not
    // (the KESTREL_PLAYTEST_BUILD option in Source/CMakeLists.txt).
    [[nodiscard]] bool IsPlaytestBuild();

    class FrameRateCounter
    {
      public:
        // The type size and the distance from the window's edges, in mockup pixels at 1080 lines.
        static constexpr f32 kType = 13.0f;
        static constexpr f32 kInset = 6.0f;
        // Frames are averaged over this long and the text changes once in it, so it can be read.
        static constexpr f32 kWindowMs = 500.0f;

        // What is shown for the player's choice: the build's own default where there is none.
        [[nodiscard]] static OloEngine::FrameRateDisplay Shown(OloEngine::FrameRateDisplay choice, bool playtest = IsPlaytestBuild());
        // The next one for the key that switches it: off, frame rate, with time, off.
        [[nodiscard]] static OloEngine::FrameRateDisplay Next(OloEngine::FrameRateDisplay shown);
        // As the Settings screen names it.
        [[nodiscard]] static std::string_view Label(OloEngine::FrameRateDisplay shown);
        // The height of the counter's box in mockup pixels, at the player's text size.
        [[nodiscard]] static f32 BoxHeight();

        // A frame took `ms` milliseconds. An interval that is no time (the first frame, a clock that
        // stood still) is left out.
        void Add(f32 ms);
        // What to draw for `shown`; empty while it is off and until the first window is full.
        [[nodiscard]] std::string_view Text(OloEngine::FrameRateDisplay shown) const;

      private:
        f32 m_Ms = 0.0f;
        u32 m_Frames = 0;
        std::string m_Rate;
        std::string m_RateAndTime;
    };
} // namespace Kestrel
