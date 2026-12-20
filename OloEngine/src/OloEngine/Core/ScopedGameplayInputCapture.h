#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Input.h"

namespace OloEngine
{
    // An overlay can consume polled keyboard and mouse controls while simulation
    // continues. Window events still reach the overlay's UI backend. Taking and returning the
    // keys discards the pending presses rather than publishing them (Input::
    // DiscardPendingKeyPresses), so a key used in the overlay never reaches a script tick or the
    // game's front end.
    class ScopedGameplayInputCapture
    {
      public:
        ScopedGameplayInputCapture()
        {
            ++s_Count;
            Input::DiscardPendingKeyPresses();
        }

        ~ScopedGameplayInputCapture()
        {
            --s_Count;
            Input::DiscardPendingKeyPresses();
        }

        ScopedGameplayInputCapture(const ScopedGameplayInputCapture&) = delete;
        ScopedGameplayInputCapture& operator=(const ScopedGameplayInputCapture&) = delete;

        [[nodiscard]] static bool IsActive()
        {
            return s_Count > 0;
        }

      private:
        inline static u32 s_Count = 0;
    };
} // namespace OloEngine
