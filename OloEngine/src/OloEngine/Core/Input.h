#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/KeyCodes.h"
#include "OloEngine/Core/MouseCodes.h"

#include <glm/glm.hpp>

#include <array>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace OloEngine
{
    // How the OS mouse cursor behaves. `Locked` is the FPS mode: the cursor is
    // hidden and pinned, and GetMousePosition() reports unbounded virtual motion
    // (no window-edge stall), which is what mouse-look wants.
    enum class CursorMode
    {
        Normal = 0, // visible, moves freely
        Hidden,     // hidden over the window, but not locked
        Locked      // hidden + locked (FPS look)
    };

    // A pointer kept in place (Input::HoldPointer). Outside the class: an optional of a nested type
    // with default values cannot be a member of the class it is nested in.
    struct PointerHold
    {
        glm::vec2 At{};
        // From what the platform reports to where the hand is: putting the pointer at `At` moved it.
        glm::vec2 HandOffset{};
        CursorMode ModeBefore = CursorMode::Normal;
    };

    class Input
    {
      public:
        static bool IsKeyPressed(KeyCode key);
        static bool IsKeyJustPressed(KeyCode key);
        static bool IsKeyJustReleased(KeyCode key);

        // Key edges since the last EndScriptTick(): what a script asks when it says
        // "just pressed". Scripts run on the fixed simulation step, not once per
        // rendered frame, so the per-frame edges above are missed when several
        // frames pass between ticks and repeated when several ticks run in one
        // frame. Scene::UpdateScripts ends the tick once every script has run.
        static bool WasKeyPressedSinceScriptTick(KeyCode key);
        static bool WasKeyReleasedSinceScriptTick(KeyCode key);
        static void EndScriptTick();

        // Who acted on a key press (issue #1759). A script that handles a press it shares with
        // the app around it (Escape closing a panel, which would otherwise also open a game's
        // pause menu) consumes it during its tick. After the tick, the front end asks for the
        // presses nobody consumed. A press the tick saw and nobody consumed is kept until it is
        // taken, so it is not lost when several ticks run in one frame.
        static void ConsumeKeyPress(KeyCode key)
        {
            if (const auto k = static_cast<sizet>(key); k < s_ConsumedThisTick.size())
                s_ConsumedThisTick[k] = true;
        }
        // True once if a completed script tick saw `key` pressed and no script consumed it.
        [[nodiscard]] static bool TakeUnconsumedTickPress(KeyCode key)
        {
            const auto k = static_cast<sizet>(key);
            return k < s_UnconsumedTickPress.size() && std::exchange(s_UnconsumedTickPress[k], false);
        }
        // Forget every press no tick has finished with, without publishing it: the edges latched
        // for the next script tick, its typed text, and the presses nobody took. A front end that
        // paused the scene calls it on resume, so the keys used in its menu reach neither the
        // first tick after it nor TakeUnconsumedTickPress; ScopedGameplayInputCapture calls it
        // when an overlay takes and returns the keys.
        static void DiscardPendingKeyPresses();
        // A key went down or up, from the window's key callback. Latches the script
        // edges at once, so a tap that starts and ends between two frame polls (which
        // the per-frame snapshot cannot see) still reaches the next simulation step.
        static void OnKeyAction(KeyCode key, bool pressed);
        // Text editing repeats, without another physical press edge.
        static void OnKeyRepeat(KeyCode key);

        static bool IsMouseButtonPressed(MouseCode button);
        // Where the pointer is. While it is held (HoldPointer) that is the place it is held at.
        static glm::vec2 GetMousePosition()
        {
            return s_PointerHold ? s_PointerHold->At : GetUnheldMousePosition();
        }
        // Where the hand has moved it, also while it is held: runs on past the window's edges then.
        // Only its changes mean something to whoever holds the pointer.
        static glm::vec2 GetUnheldMousePosition()
        {
            return s_PointerHold ? PlatformMousePosition() + s_PointerHold->HandOffset : PlatformMousePosition();
        }
        static f32 GetMouseX();
        static f32 GetMouseY();

        // Cursor capture (no-op when there is no window, e.g. headless tests).
        static void SetCursorMode(CursorMode mode);
        static CursorMode GetCursorMode();

        // Hide the pointer and keep it at `at` (window coordinates) while a drag turns something,
        // such as a camera (issue #2205). Everybody else sees it resting there: a preview under it
        // stays, a button it would have passed over does not light up. LetPointerGo shows it again,
        // at that place.
        static void HoldPointer(const glm::vec2& at)
        {
            if (s_PointerHold)
                return;
            const glm::vec2 hand = GetUnheldMousePosition();
            const CursorMode before = GetCursorMode();
            // A locked pointer comes back where it was when it was locked, so it goes there first.
            SetMousePosition(at);
            SetCursorMode(CursorMode::Locked);
            s_PointerHold = PointerHold{ at, hand - PlatformMousePosition(), before };
        }
        static void LetPointerGo()
        {
            if (!s_PointerHold)
                return;
            const CursorMode before = s_PointerHold->ModeBefore;
            s_PointerHold.reset();
            // Whoever changed the mode meanwhile (a menu that needs the pointer) keeps their choice.
            if (GetCursorMode() == CursorMode::Locked)
                SetCursorMode(before);
        }
        [[nodiscard]] static bool IsPointerHeld()
        {
            return s_PointerHold.has_value();
        }

        // Unicode codepoints typed (text entry) during the frame that the most
        // recent Update() snapshotted. This is the text-input counterpart to the
        // key-state polling above: GLFW routes printable characters through a
        // separate char callback (which honours layout, modifiers, IME), so they
        // can't be reconstructed from IsKeyPressed. UI text fields consume this.
        static const std::vector<u32>& GetTypedCharacters();

        // Ordered Unicode events for fixed-step consumers, including Backspace,
        // Enter and Escape at their position among typed characters. All scripts
        // see the same events through the end of the tick, even across frames.
        [[nodiscard]] static std::span<const u32> TypedSinceScriptTick()
        {
            return { s_ScriptText.data(), s_ScriptTextLength };
        }

        // Record a typed codepoint. Called by the platform window's char
        // callback; accumulated until the next Update() rotates the buffer.
        static void OnCharTyped(u32 codepoint);

        // The mouse wheel's motion during the frame the most recent Update()
        // snapshotted (issue #1559), in notches: y > 0 is away from the user.
        // Scripts read it the way they read the keys, by polling, so an orbit
        // camera can zoom in Play without owning the event stream.
        static glm::vec2 GetMouseScrollDelta();
        // Cumulative across input frames (signed offsets), for fixed-step consumers
        // that track their own last sample and may skip or repeat an input frame.
        static double GetMouseScrollYTotal();

        // Record wheel motion. Called by the platform window's scroll callback
        // (and the editor's synthetic input); summed until the next Update().
        static void OnMouseScrolled(f32 xOffset, f32 yOffset);

        // Called once per frame from Application::Run() to snapshot keyboard
        // state and rotate the typed-character buffer for this frame.
        static void Update();

      private:
        // EndScriptTick's half of the above, with the presses the finished tick saw. A tick that
        // ends while an overlay captures the keys publishes nothing: the scripts could not see
        // those presses, so they could not consume them either.
        static void RecordTickPresses(std::span<const bool> pressed, const bool captured)
        {
            if (captured)
            {
                s_ConsumedThisTick.fill(false);
                return;
            }
            for (sizet k = 0; k < pressed.size() && k < s_UnconsumedTickPress.size(); ++k)
                s_UnconsumedTickPress[k] = s_UnconsumedTickPress[k] || (pressed[k] && !s_ConsumedThisTick[k]);
            s_ConsumedThisTick.fill(false);
        }

        // DiscardPendingKeyPresses' platform-independent half.
        static void ForgetTickPresses()
        {
            s_UnconsumedTickPress.fill(false);
            s_ConsumedThisTick.fill(false);
            s_ScriptTextLength = 0;
        }

        static void AppendScriptText(u32 codepoint)
        {
            if (s_ScriptTextLength < s_ScriptText.size())
                s_ScriptText[s_ScriptTextLength++] = codepoint;
        }

        static void AppendEditingKey(KeyCode key)
        {
            switch (key)
            {
                case Key::Backspace:
                    AppendScriptText('\b');
                    break;
                case Key::Enter:
                case Key::KPEnter:
                    AppendScriptText('\r');
                    break;
                case Key::Escape:
                    AppendScriptText(0x1B);
                    break;
                default:
                    break;
            }
        }

        // What the platform reports: the hardware's pointer or the injected one, never held.
        static glm::vec2 PlatformMousePosition();
        // Put the pointer somewhere in the window. Nothing without one.
        static void SetMousePosition(const glm::vec2& position);

        static inline std::optional<PointerHold> s_PointerHold;

        // Edit-only sessions may run indefinitely without a script tick.
        static inline std::array<u32, 1024> s_ScriptText{};
        static inline sizet s_ScriptTextLength = 0;
        // GLFW_KEY_LAST is 348.
        static inline std::array<bool, 512> s_ConsumedThisTick{};
        static inline std::array<bool, 512> s_UnconsumedTickPress{};
    };
} // namespace OloEngine
