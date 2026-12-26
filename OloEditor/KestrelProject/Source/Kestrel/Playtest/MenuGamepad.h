#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/KeyCodes.h"

// A gamepad on the menus (issue #2208): the D-pad or the left stick moves the focus and steps a
// value, A (South) activates and B (East) goes back. It presses the keys the menus already take,
// so every screen that works with the keyboard works with a gamepad.
namespace Kestrel::Menu
{
    class PadKeys
    {
      public:
        // What a gamepad holds down now.
        struct State
        {
            bool Up = false;
            bool Down = false;
            bool Left = false;
            bool Right = false;
            bool Accept = false;
            bool Back = false;
        };
        // Of the first connected gamepad; nothing held without one.
        [[nodiscard]] static State Read();

        // The keys that `held` presses in this frame, `seconds` after the last. A button presses once;
        // a direction repeats while it is held. Call it every frame, with or without a menu, and drop
        // the keys no menu wants: a button held since before a menu opened is then not a press on it.
        [[nodiscard]] OloEngine::TArray<OloEngine::KeyCode> Press(const State& held, f64 seconds);

        // What is on the screen, for HasListener.
        struct Listeners
        {
            bool Controls = false;        // a screen with controls
            bool PictureMode = false;     // with its panel or without: Back is the way out of a hidden one
            bool HiddenInterface = false; // Back brings it back (#2347)
            bool Feedback = false;        // the feedback form, which takes no gamepad
            bool Focused = false;         // unlike keys, a gamepad reaches a window without focus
        };
        // Whether anything takes the keys of this frame.
        [[nodiscard]] static bool HasListener(const Listeners& shown)
        {
            return (shown.Controls || shown.PictureMode || shown.HiddenInterface) && !shown.Feedback && shown.Focused;
        }

        static constexpr f64 kFirstRepeat = 0.40;
        static constexpr f64 kNextRepeat = 0.12;

      private:
        State m_Held;
        f64 m_UntilRepeat = 0.0;
    };
} // namespace Kestrel::Menu
