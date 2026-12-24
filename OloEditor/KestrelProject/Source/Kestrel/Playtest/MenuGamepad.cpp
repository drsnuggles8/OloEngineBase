#include "OloEnginePCH.h"

#include "Kestrel/Playtest/MenuGamepad.h"

#include "OloEngine/Core/Gamepad.h"
#include "OloEngine/Core/GamepadManager.h"

namespace Kestrel::Menu
{
    using namespace OloEngine;

    namespace
    {
        // Far enough that a stick at rest, or one that is only leant on, moves nothing.
        constexpr f32 kStickThreshold = 0.55f;

        // The one direction held; Up and Down before Left and Right, so a slanted stick moves the focus.
        [[nodiscard]] KeyCode DirectionOf(const PadKeys::State& held)
        {
            if (held.Up != held.Down)
                return held.Up ? Key::Up : Key::Down;
            if (held.Left != held.Right)
                return held.Left ? Key::Left : Key::Right;
            return 0;
        }
    } // namespace

    PadKeys::State PadKeys::Read()
    {
        const auto pads = GamepadManager::GetAllConnected();
        if (pads.empty())
            return {};
        const OloEngine::Gamepad& pad = *pads.front();
        const glm::vec2 stick = pad.GetLeftStick(); // y grows downwards.
        State held;
        held.Up = pad.IsButtonPressed(GamepadButton::DPadUp) || stick.y < -kStickThreshold;
        held.Down = pad.IsButtonPressed(GamepadButton::DPadDown) || stick.y > kStickThreshold;
        held.Left = pad.IsButtonPressed(GamepadButton::DPadLeft) || stick.x < -kStickThreshold;
        held.Right = pad.IsButtonPressed(GamepadButton::DPadRight) || stick.x > kStickThreshold;
        held.Accept = pad.IsButtonPressed(GamepadButton::South);
        held.Back = pad.IsButtonPressed(GamepadButton::East);
        return held;
    }

    TArray<KeyCode> PadKeys::Press(const State& held, const f64 seconds)
    {
        TArray<KeyCode> keys;
        const KeyCode direction = DirectionOf(held);
        if (direction != DirectionOf(m_Held))
        {
            if (direction != 0)
                keys.Add(direction);
            m_UntilRepeat = kFirstRepeat;
        }
        else if (direction != 0 && (m_UntilRepeat -= seconds) <= 0.0)
        {
            // Once a frame at most, however long the frame was: a slow frame skips nothing.
            keys.Add(direction);
            m_UntilRepeat = kNextRepeat;
        }
        if (held.Accept && !m_Held.Accept)
            keys.Add(Key::Enter);
        if (held.Back && !m_Held.Back)
            keys.Add(Key::Escape);
        m_Held = held;
        return keys;
    }
} // namespace Kestrel::Menu
