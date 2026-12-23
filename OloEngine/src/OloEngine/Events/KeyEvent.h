#pragma once

#include "OloEngine/Events/Event.h"
#include "OloEngine/Core/KeyCodes.h"

namespace OloEngine
{
    class KeyEvent : public Event
    {
      public:
        [[nodiscard("Store this!")]] KeyCode GetKeyCode() const
        {
            return m_KeyCode;
        }

        EVENT_CLASS_CATEGORY(EventCategory::Keyboard | EventCategory::Input)
      protected:
        explicit KeyEvent(const KeyCode keycode)
            : m_KeyCode(keycode) {}

        KeyCode m_KeyCode;
    };

    class KeyPressedEvent : public KeyEvent
    {
      public:
        KeyPressedEvent(const KeyCode keycode, bool isRepeat = false)
            : KeyEvent(keycode), m_IsRepeat(isRepeat) {}

        [[nodiscard("Store this!")]] bool IsRepeat() const
        {
            return m_IsRepeat;
        }

        [[nodiscard("Store this!")]] std::string ToString() const override
        {
            std::stringstream ss;
            ss << "KeyPressedEvent: " << m_KeyCode << " (repeat = " << m_IsRepeat << ")";
            return ss.str();
        }

        EVENT_CLASS_TYPE(KeyPressed)
      private:
        bool m_IsRepeat;
    };

    class KeyReleasedEvent : public KeyEvent
    {
      public:
        explicit KeyReleasedEvent(const KeyCode keycode)
            : KeyEvent(keycode) {}

        [[nodiscard("Store this!")]] std::string ToString() const override
        {
            std::stringstream ss;
            ss << "KeyReleasedEvent: " << m_KeyCode;
            return ss.str();
        }

        EVENT_CLASS_TYPE(KeyReleased)
    };

    // A typed character. It is a Unicode codepoint, not a key: a KeyCode holds 16 bits, and
    // U+20008 cut to them reads as Backspace.
    class KeyTypedEvent : public Event
    {
      public:
        explicit KeyTypedEvent(const u32 codepoint)
            : m_Codepoint(codepoint) {}
        explicit KeyTypedEvent(KeyCode) = delete; // A codepoint already cut to 16 bits.

        [[nodiscard("Store this!")]] u32 GetCodepoint() const
        {
            return m_Codepoint;
        }

        [[nodiscard("Store this!")]] std::string ToString() const override
        {
            std::stringstream ss;
            ss << "KeyTypedEvent: " << m_Codepoint;
            return ss.str();
        }

        EVENT_CLASS_TYPE(KeyTyped)
        EVENT_CLASS_CATEGORY(EventCategory::Keyboard | EventCategory::Input)
      private:
        u32 m_Codepoint;
    };
} // namespace OloEngine
