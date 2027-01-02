#pragma once

// What the player's hands mean to the strategy camera (issue #2205): buttons, pointer, wheel and
// keys of one displayed frame become one StrategyCameraIntent. No window and no input system, so
// each rule can be tested on its own; StrategyCameraDriver fills the sample.

#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/KeyCodes.h"
#include "OloEngine/Core/MouseCodes.h"
#include "OloEngine/Gameplay/Strategy/StrategyCameraRig.h"

#include <array>
#include <glm/glm.hpp>

namespace OloEngine
{
    // Every key and button the camera reads, in one place: rebinding (#2083) changes these. A
    // direction has two keys, which may be the same.
    struct StrategyCameraBindings
    {
        using Keys = std::array<KeyCode, 2>;
        MouseCode Turn = Mouse::ButtonRight;
        MouseCode Grab = Mouse::ButtonMiddle;
        Keys Left{ Key::A, Key::Left };
        Keys Right{ Key::D, Key::Right };
        Keys Forward{ Key::W, Key::Up };
        Keys Back{ Key::S, Key::Down };
        Keys TurnLeft{ Key::Q, Key::Q };
        Keys TurnRight{ Key::E, Key::E };
        Keys ZoomIn{ Key::PageUp, Key::PageUp };
        Keys ZoomOut{ Key::PageDown, Key::PageDown };
    };

    struct StrategyCameraOptions
    {
        // 1 turns the view a quarter for half a screen height.
        f32 TurnSpeed = 1.0f;
        bool InvertTurn = false; // sideways
        bool InvertTilt = false; // up and down
    };

    // The state of the player's hands on one displayed frame.
    struct StrategyCameraSample
    {
        // Viewport pixels. Runs on past the edges while the pointer is held.
        glm::vec2 Pointer{};
        glm::vec2 Viewport{};
        bool TurnButton = false;
        bool GrabButton = false;
        // The pointer is on the world: over the viewport, and over no panel.
        bool OverWorld = false;
        // Something else turns with the wheel: a scrolling panel under the pointer.
        bool WheelTaken = false;
        // The keys and the screen's edge belong to the camera: no text field has them.
        bool Keyboard = false;
        // The edge alone: false while the camera is lent, when a pointer at rest there means nothing.
        bool EdgeMoves = true;
        // Notches since the game started, away from the player counting up.
        f64 WheelTotal = 0.0;
        // Each -1 to 1.
        f32 Right = 0.0f;
        f32 Forward = 0.0f;
        f32 TurnRight = 0.0f;
        f32 ZoomOut = 0.0f;
    };

    class StrategyCameraControls
    {
      public:
        [[nodiscard]] StrategyCameraIntent Read(const StrategyCameraSample& sample, const StrategyCameraOptions& options = {});
        // Let go of everything, as if the buttons had been released.
        void Release();

        [[nodiscard]] StrategyCameraGesture GetGesture() const
        {
            return m_Gesture;
        }
        // The pointer is hidden and kept in place: from the first movement of a turn to its end.
        [[nodiscard]] bool HoldsPointer() const
        {
            return m_Turning;
        }
        // Where the button went down, in viewport pixels: the place a held pointer keeps.
        [[nodiscard]] const glm::vec2& GetPressed() const
        {
            return m_Pressed;
        }

      private:
        [[nodiscard]] glm::vec2 EdgePan(const StrategyCameraSample& sample);

        StrategyCameraGesture m_Gesture = StrategyCameraGesture::None;
        // The turn button is down and the pointer has moved: a click alone turns nothing.
        bool m_Turning = false;
        bool m_HadTurnButton = false;
        bool m_HadGrabButton = false;
        // The edge moves the camera only once the pointer has been away from it since the last drag.
        bool m_EdgeArmed = false;
        bool m_HasWheel = false;
        f64 m_WheelTotal = 0.0;
        glm::vec2 m_Pointer{};
        glm::vec2 m_Pressed{};
    };
} // namespace OloEngine
