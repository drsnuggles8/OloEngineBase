#include "OloEnginePCH.h"
#include "OloEngine/Core/Input.h"
#include "OloEngine/Core/ScopedGameplayInputCapture.h"

#include "OloEngine/Core/Application.h"
#include "OloEngine/Core/SyntheticInput.h"
#include <GLFW/glfw3.h>
#include <optional>
#include <utility>

namespace OloEngine
{
    // Track previous-frame key state for just-pressed / just-released detection
    static constexpr i32 s_MaxKeys = GLFW_KEY_LAST + 1;
    static bool s_CurrentKeys[s_MaxKeys]{};
    static bool s_PreviousKeys[s_MaxKeys]{};
    // Edges since the last script tick (Input::EndScriptTick). Scripts run on the
    // fixed simulation step, so a per-frame edge is missed when frames outpace
    // ticks and repeated when ticks outpace frames; these latch every frame edge
    // until the scripts have had one tick to see it.
    static bool s_PressedSinceScriptTick[s_MaxKeys]{};
    static bool s_ReleasedSinceScriptTick[s_MaxKeys]{};
    // MCP dispatches after the frame snapshot. A fixed step can consume the
    // callback before the next snapshot sees the same transition (#1975).
    // Remember its direction until that snapshot, independently of EndScriptTick.
    static std::optional<bool> s_LastKeyActionSinceUpdate[s_MaxKeys]{};

    static void LatchScriptTickEdges()
    {
        for (i32 key = 0; key < s_MaxKeys; ++key)
        {
            if (std::exchange(s_LastKeyActionSinceUpdate[key], std::nullopt) == s_CurrentKeys[key])
                continue;
            s_PressedSinceScriptTick[key] = s_PressedSinceScriptTick[key] || (s_CurrentKeys[key] && !s_PreviousKeys[key]);
            s_ReleasedSinceScriptTick[key] = s_ReleasedSinceScriptTick[key] || (!s_CurrentKeys[key] && s_PreviousKeys[key]);
        }
    }

    // Typed-character (text-entry) double buffer. The char callback appends to
    // s_TypedCharsPending; Update() rotates it into s_TypedCharsFrame so readers
    // see exactly the codepoints typed during the just-polled frame.
    static std::vector<u32> s_TypedCharsPending;
    static std::vector<u32> s_TypedCharsFrame;

    // Wheel motion, the same pending/frame rotation as the typed characters.
    static glm::vec2 s_ScrollPending{ 0.0f };
    static glm::vec2 s_ScrollFrame{ 0.0f };
    static double s_ScrollYTotal = 0.0;

    namespace
    {
        // Returns the GLFW window if both Application and its Window are
        // available, otherwise nullptr. Functional tests drive Scene ticks
        // without constructing an Application, so Application::s_Instance is
        // null — calling Application::Get() then would dereference a null
        // pointer and Application::GetWindow() would SEGV reading m_Window
        // at a small offset from zero. Routing through TryGet() lets each
        // Input method fall back to its cached / no-input behaviour safely.
        // A headless Application also exists without owning a Window.
        GLFWwindow* TryGetGlfwWindow()
        {
            auto* const app = Application::TryGet();
            if (!app || app->IsHeadless())
                return nullptr;
            return static_cast<GLFWwindow*>(app->GetWindow().GetNativeWindow());
        }

        // Fallback for headless / no-window paths: report the cached
        // s_CurrentKeys state, returning false for out-of-range key codes.
        bool IsKeyCached(const KeyCode key)
        {
            const auto k = static_cast<i32>(key);
            return (k >= 0 && k < s_MaxKeys) && s_CurrentKeys[k];
        }
    } // namespace

    const std::vector<u32>& Input::GetTypedCharacters()
    {
        return s_TypedCharsFrame;
    }

    void Input::OnCharTyped(const u32 codepoint)
    {
        if (ScopedGameplayInputCapture::IsActive())
            return;
        s_TypedCharsPending.push_back(codepoint);
        AppendScriptText(codepoint);
    }

    glm::vec2 Input::GetMouseScrollDelta()
    {
        if (ScopedGameplayInputCapture::IsActive())
            return {};
        return s_ScrollFrame;
    }

    double Input::GetMouseScrollYTotal()
    {
        return s_ScrollYTotal;
    }

    void Input::OnMouseScrolled(const f32 xOffset, const f32 yOffset)
    {
        if (ScopedGameplayInputCapture::IsActive())
            return;
        if (std::isfinite(xOffset) && std::isfinite(yOffset))
        {
            s_ScrollPending += glm::vec2(xOffset, yOffset);
        }
    }

    void Input::Update()
    {
        // Rotate the typed-character buffer: codepoints accumulated since the
        // previous Update() (i.e. during the poll that just ran) become this
        // frame's text input. Done before the window check so headless ticks
        // and tests that pump OnCharTyped/Update directly behave identically.
        s_TypedCharsFrame.swap(s_TypedCharsPending);
        s_TypedCharsPending.clear();
        s_ScrollFrame = s_ScrollPending;
        s_ScrollYTotal += static_cast<double>(s_ScrollFrame.y);
        s_ScrollPending = glm::vec2(0.0f);

        auto* const window = TryGetGlfwWindow();
        if (!window)
        {
            std::memcpy(s_PreviousKeys, s_CurrentKeys, sizeof(s_CurrentKeys));
            std::memset(s_CurrentKeys, 0, sizeof(s_CurrentKeys));
            // Even with no window a synthetic key can be held (a headless host
            // driving the injection overlay), so it must still show up in the
            // just-pressed / just-released edges below.
            if (SyntheticInput::AnyKeyDown())
            {
                for (i32 key = 0; key < s_MaxKeys; ++key)
                {
                    s_CurrentKeys[key] = SyntheticInput::IsKeyDown(static_cast<KeyCode>(key));
                }
            }
            LatchScriptTickEdges();
            return;
        }

        std::memcpy(s_PreviousKeys, s_CurrentKeys, sizeof(s_CurrentKeys));
        // Synthetic-down is OR'd over the hardware state (issue #607): an injected
        // key is logically held even though GLFW sees no physical press. Never the
        // reverse — a synthetic "up" must not mask a real key a human is holding.
        const bool anySynthetic = SyntheticInput::AnyKeyDown();
        for (i32 key = GLFW_KEY_SPACE; key < s_MaxKeys; ++key)
        {
            s_CurrentKeys[key] = (GLFWAPI::glfwGetKey(window, key) == GLFW_PRESS) ||
                                 (anySynthetic && SyntheticInput::IsKeyDown(static_cast<KeyCode>(key)));
        }
        LatchScriptTickEdges();
    }

    bool Input::IsKeyPressed(const KeyCode key)
    {
        if (ScopedGameplayInputCapture::IsActive())
            return false;
        if (SyntheticInput::IsKeyDown(key))
            return true;
        auto* const window = TryGetGlfwWindow();
        if (!window)
            return IsKeyCached(key);
        const auto state = GLFWAPI::glfwGetKey(window, static_cast<i32>(key));
        return GLFW_PRESS == state;
    }

    bool Input::IsKeyJustPressed(const KeyCode key)
    {
        if (ScopedGameplayInputCapture::IsActive())
            return false;
        const auto k = static_cast<i32>(key);
        if (k < 0 || k >= s_MaxKeys)
        {
            return false;
        }
        return s_CurrentKeys[k] && !s_PreviousKeys[k];
    }

    bool Input::IsKeyJustReleased(const KeyCode key)
    {
        if (ScopedGameplayInputCapture::IsActive())
            return false;
        const auto k = static_cast<i32>(key);
        if (k < 0 || k >= s_MaxKeys)
        {
            return false;
        }
        return !s_CurrentKeys[k] && s_PreviousKeys[k];
    }

    bool Input::WasKeyPressedSinceScriptTick(const KeyCode key)
    {
        if (ScopedGameplayInputCapture::IsActive())
            return false;
        const auto k = static_cast<i32>(key);
        return k >= 0 && k < s_MaxKeys && s_PressedSinceScriptTick[k];
    }

    bool Input::WasKeyReleasedSinceScriptTick(const KeyCode key)
    {
        if (ScopedGameplayInputCapture::IsActive())
            return false;
        const auto k = static_cast<i32>(key);
        return k >= 0 && k < s_MaxKeys && s_ReleasedSinceScriptTick[k];
    }

    void Input::OnKeyAction(const KeyCode key, const bool pressed)
    {
        if (ScopedGameplayInputCapture::IsActive())
            return;
        const auto k = static_cast<i32>(key);
        if (k < 0 || k >= s_MaxKeys)
            return;
        s_LastKeyActionSinceUpdate[k] = pressed;
        if (pressed)
        {
            s_PressedSinceScriptTick[k] = true;
            AppendEditingKey(key);
        }
        else
            s_ReleasedSinceScriptTick[k] = true;
    }

    void Input::OnKeyRepeat(const KeyCode key)
    {
        if (!ScopedGameplayInputCapture::IsActive())
            AppendEditingKey(key);
    }

    void Input::EndScriptTick()
    {
        // Update() latches raw edges also while an overlay captures the keys; the scripts never
        // saw those, so they are not the front end's either.
        RecordTickPresses(s_PressedSinceScriptTick, ScopedGameplayInputCapture::IsActive());
        s_ScriptTextLength = 0;
        std::memset(s_PressedSinceScriptTick, 0, sizeof(s_PressedSinceScriptTick));
        std::memset(s_ReleasedSinceScriptTick, 0, sizeof(s_ReleasedSinceScriptTick));
    }

    void Input::DiscardPendingKeyPresses()
    {
        ForgetTickPresses();
        std::memset(s_PressedSinceScriptTick, 0, sizeof(s_PressedSinceScriptTick));
        std::memset(s_ReleasedSinceScriptTick, 0, sizeof(s_ReleasedSinceScriptTick));
    }

    bool Input::IsMouseButtonPressed(const MouseCode button)
    {
        if (ScopedGameplayInputCapture::IsActive())
            return false;
        if (SyntheticInput::IsMouseButtonDown(button))
            return true;
        auto* const window = TryGetGlfwWindow();
        if (!window)
            return false;
        const auto state = GLFWAPI::glfwGetMouseButton(window, static_cast<i32>(button));
        return GLFW_PRESS == state;
    }

    void Input::SetMousePosition(const glm::vec2& position)
    {
        if (auto* const window = TryGetGlfwWindow())
            GLFWAPI::glfwSetCursorPos(window, static_cast<f64>(position.x), static_cast<f64>(position.y));
    }

    glm::vec2 Input::PlatformMousePosition()
    {
        if (ScopedGameplayInputCapture::IsActive())
        {
            if (auto* const window = TryGetGlfwWindow())
            {
                i32 width = 0;
                i32 height = 0;
                GLFWAPI::glfwGetWindowSize(window, &width, &height);
                return { static_cast<f32>(width) * 0.5f, static_cast<f32>(height) * 0.5f };
            }
        }

        // A synthetic cursor override wins outright (it is only ever set while an
        // injected input plan is in flight): the physical cursor is somewhere else
        // entirely, and every consumer here wants the position the editor is being
        // driven from. Deliberately BEFORE the relative offset below and returning
        // immediately — an absolute injection names an exact pixel and must resolve
        // to it, or an injected click would land somewhere the tool never asked for.
        if (glm::vec2 synthetic{ 0.0f }; SyntheticInput::TryGetMousePosition(synthetic))
            return synthetic;

        auto* const window = TryGetGlfwWindow();
        glm::vec2 position{ 0.0f, 0.0f };
        if (window)
        {
            f64 xpos{};
            f64 ypos{};
            GLFWAPI::glfwGetCursorPos(window, &xpos, &ypos);
            position = { static_cast<f32>(xpos), static_cast<f32>(ypos) };
        }

        // The accumulated RELATIVE displacement injected by olo_input_inject's
        // "mouseDelta" action (issue #607). Unlike the override above this persists
        // past the plan, which is the whole point: a consumer that integrates
        // `mouse - lastMousePos` across frames only registers a displacement that is
        // never taken back. Hardware motion still passes through unchanged — the
        // reported cursor is simply shifted, exactly as a real mouse movement would
        // have left it. Zero (and one relaxed load) whenever nothing was injected.
        if (glm::vec2 offset{ 0.0f }; SyntheticInput::TryGetMouseOffset(offset))
            position += offset;

        return position;
    }

    f32 Input::GetMouseX()
    {
        return GetMousePosition().x;
    }

    f32 Input::GetMouseY()
    {
        return GetMousePosition().y;
    }

    void Input::SetCursorMode(const CursorMode mode)
    {
        auto* const window = TryGetGlfwWindow();
        if (!window)
            return;
        i32 glfwMode = GLFW_CURSOR_NORMAL;
        switch (mode)
        {
            case CursorMode::Normal:
                glfwMode = GLFW_CURSOR_NORMAL;
                break;
            case CursorMode::Hidden:
                glfwMode = GLFW_CURSOR_HIDDEN;
                break;
            case CursorMode::Locked:
                glfwMode = GLFW_CURSOR_DISABLED;
                break;
            default:
                // A future CursorMode must be handled explicitly rather than
                // silently falling through to the GLFW_CURSOR_NORMAL fallback.
                OLO_CORE_ASSERT(false, "Input::SetCursorMode: unhandled CursorMode {}", static_cast<int>(mode));
                glfwMode = GLFW_CURSOR_NORMAL;
                break;
        }
        GLFWAPI::glfwSetInputMode(window, GLFW_CURSOR, glfwMode);
    }

    CursorMode Input::GetCursorMode()
    {
        auto* const window = TryGetGlfwWindow();
        if (!window)
            return CursorMode::Normal;
        switch (GLFWAPI::glfwGetInputMode(window, GLFW_CURSOR))
        {
            case GLFW_CURSOR_DISABLED:
                return CursorMode::Locked;
            case GLFW_CURSOR_HIDDEN:
                return CursorMode::Hidden;
            default:
                return CursorMode::Normal;
        }
    }
} // namespace OloEngine
