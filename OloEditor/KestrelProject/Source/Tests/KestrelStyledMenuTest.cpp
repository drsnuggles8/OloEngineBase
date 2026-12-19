// OLO_TEST_LAYER: unit

// The styled front-end kit's input (#1759): clicks come from the mouse's events, so a press and
// release between two frames is still a click; a press from before a screen opened is not; the
// keyboard moves a focus over the controls and activates or steps them.

#include "OloEnginePCH.h"

#ifdef OLO_PLATFORM_WINDOWS
#include "KestrelTestSupport.h"
#include "Kestrel/Playtest/StyledMenu.h"

#include <gtest/gtest.h>

#include <fstream>
#include <iterator>
#include <string>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    namespace
    {
        constexpr u32 kWidth = 1920;
        constexpr u32 kHeight = 1080;

        // One frame of a screen with two buttons and a stepper, as the shell draws it. Returns
        // which button was clicked (0 none, 1 or 2) and the stepper's step.
        struct Frame
        {
            u32 Clicked = 0;
            i32 Step = 0;
        };

        Frame Draw(Menu::Ui& ui, const glm::vec2 cursor, const bool screen = true)
        {
            Frame frame;
            ui.Begin(kWidth, kHeight, Menu::Themes()[0], true, cursor);
            if (screen)
            {
                ui.BeginWindow("Test", 600.0f);
                if (ui.Button("First"))
                    frame.Clicked = 1;
                if (ui.Button("Second"))
                    frame.Clicked = 2;
                frame.Step = ui.Stepper("Size", "Medium", true, true);
                ui.EndWindow();
            }
            ui.End();
            return frame;
        }

        // The first button's centre: drawn once to learn where the window put it, by probing
        // down the window's centre line until a click lands.
        glm::vec2 FindFirstButton(Menu::Ui& ui)
        {
            for (int i = 0; i < 3; ++i)
                (void)Draw(ui, { 0, 0 });
            for (f32 y = 0.0f; y < static_cast<f32>(kHeight); y += 4.0f)
            {
                const glm::vec2 at{ kWidth * 0.5f, y };
                ui.OnMouseButton(true, at);
                ui.OnMouseButton(false, at);
                if (Draw(ui, at).Clicked == 1)
                    return at;
            }
            ADD_FAILURE() << "no point on the centre line clicks the first button";
            return { 0, 0 };
        }
    } // namespace

    TEST(KestrelStyledMenu, APressAndReleaseBetweenTwoFramesIsAClick)
    {
        Menu::Ui ui;
        const glm::vec2 first = FindFirstButton(ui);
        ui.OnMouseButton(true, first);
        ui.OnMouseButton(false, first);
        EXPECT_EQ(Draw(ui, first).Clicked, 1u) << "both events in one frame";
        EXPECT_EQ(Draw(ui, first).Clicked, 0u) << "a click is one frame's";
    }

    TEST(KestrelStyledMenu, APressOutsideOrBeforeTheScreenIsNoClick)
    {
        Menu::Ui ui;
        const glm::vec2 first = FindFirstButton(ui);

        // Pressed with no screen up, released once the screen is: no click.
        ui.OnMouseButton(true, first);
        EXPECT_EQ(Draw(ui, first, /*screen=*/false).Clicked, 0u);
        ui.OnMouseButton(false, first);
        EXPECT_EQ(Draw(ui, first).Clicked, 0u) << "the press came before the screen";

        // Pressed off the button, released on it: no click.
        ui.OnMouseButton(true, { 2.0f, 2.0f });
        ui.OnMouseButton(false, first);
        EXPECT_EQ(Draw(ui, first).Clicked, 0u);

        // Pressed on it and released off it: no click.
        ui.OnMouseButton(true, first);
        EXPECT_EQ(Draw(ui, first).Clicked, 0u) << "a press alone is no click";
        ui.OnMouseButton(false, { 2.0f, 2.0f });
        EXPECT_EQ(Draw(ui, first).Clicked, 0u);
    }

    // A key, then the frame that takes it.
    Frame PressKey(Menu::Ui& ui, const KeyCode key)
    {
        EXPECT_TRUE(ui.OnKey(key)) << "the screen takes the key";
        return Draw(ui, { 2.0f, 2.0f });
    }

    TEST(KestrelStyledMenu, TheKeyboardMovesTheFocusAndActivatesOrSteps)
    {
        Menu::Ui ui;
        const glm::vec2 away{ 2.0f, 2.0f };
        (void)Draw(ui, away);
        EXPECT_TRUE(ui.WantsInput()) << "a screen with buttons takes input";
        EXPECT_FALSE(ui.OnKey(Key::Escape)) << "Esc keeps its layered meaning";

        EXPECT_EQ(PressKey(ui, Key::Down).Clicked, 0u) << "Down only moves the focus";
        EXPECT_EQ(PressKey(ui, Key::Enter).Clicked, 1u) << "Down focused the first control, Enter activates it";
        EXPECT_EQ(PressKey(ui, Key::Down).Clicked, 0u);
        EXPECT_EQ(PressKey(ui, Key::Space).Clicked, 2u);
        EXPECT_EQ(PressKey(ui, Key::Down).Step, 0);
        EXPECT_EQ(PressKey(ui, Key::Left).Step, -1) << "the stepper is one focus stop; Left steps it";
        EXPECT_EQ(PressKey(ui, Key::Right).Step, 1);
        EXPECT_EQ(PressKey(ui, Key::Down).Clicked, 0u);
        EXPECT_EQ(PressKey(ui, Key::Enter).Clicked, 1u) << "the focus wraps to the first control";
        EXPECT_EQ(PressKey(ui, Key::Up).Step, 0);
        EXPECT_EQ(PressKey(ui, Key::Right).Step, 1) << "Up wraps back to the stepper";

        (void)Draw(ui, away, /*screen=*/false);
        EXPECT_FALSE(ui.WantsInput());
        EXPECT_FALSE(ui.OnKey(Key::Down)) << "with no screen the game keeps its keys";
    }

    TEST(KestrelStyledMenu, KeysAndClicksBetweenFramesActOneAFrameInTheirOrder)
    {
        Menu::Ui ui;
        const glm::vec2 first = FindFirstButton(ui);
        const glm::vec2 away{ 2.0f, 2.0f };
        EXPECT_EQ(PressKey(ui, Key::Down).Clicked, 0u);
        EXPECT_EQ(PressKey(ui, Key::Down).Clicked, 0u); // the second button is focused

        // Enter, a click on the first button, then Right, all between two frames.
        ASSERT_TRUE(ui.OnKey(Key::Enter));
        ui.OnMouseButton(true, first);
        ui.OnMouseButton(false, first);
        ASSERT_TRUE(ui.OnKey(Key::Right));
        EXPECT_EQ(Draw(ui, away).Clicked, 2u) << "the Enter came first, on the focused second button";
        EXPECT_EQ(Draw(ui, away).Clicked, 1u) << "then the click";
        EXPECT_EQ(Draw(ui, away).Step, 0) << "the click took the focus, so the Right only focuses a control";
        EXPECT_EQ(Draw(ui, away).Clicked, 0u);

        // Two Rights on the stepper are two steps, one a frame.
        EXPECT_EQ(PressKey(ui, Key::Down).Step, 0);
        EXPECT_EQ(PressKey(ui, Key::Down).Step, 0);
        ASSERT_TRUE(ui.OnKey(Key::Right));
        ASSERT_TRUE(ui.OnKey(Key::Right));
        EXPECT_EQ(Draw(ui, away).Step, 1);
        EXPECT_EQ(Draw(ui, away).Step, 1) << "the second Right is not merged into the first";
        EXPECT_EQ(Draw(ui, away).Step, 0);
    }

    TEST(KestrelStyledMenu, InputMeantForOneScreenDoesNothingOnTheNext)
    {
        Menu::Ui ui;
        const glm::vec2 first = FindFirstButton(ui);
        const glm::vec2 away{ 2.0f, 2.0f };
        EXPECT_EQ(PressKey(ui, Key::Down).Clicked, 0u);
        EXPECT_EQ(PressKey(ui, Key::Down).Clicked, 0u); // the second button is focused

        // Enter, Enter and a click, all queued when the screen changes (as an Esc to another
        // screen does): none of them acts on the new screen's buttons.
        ASSERT_TRUE(ui.OnKey(Key::Enter));
        ASSERT_TRUE(ui.OnKey(Key::Enter));
        ui.OnMouseButton(true, first);
        ui.OnMouseButton(false, first);
        u32 clicked = 0;
        for (int frame = 0; frame < 4; ++frame)
        {
            ui.Begin(kWidth, kHeight, Menu::Themes()[0], true, first);
            ui.BeginWindow("Another", 600.0f);
            if (ui.Button("Other first"))
                clicked = 1;
            if (ui.Button("Other second"))
                clicked = 2;
            ui.EndWindow();
            ui.End();
        }
        EXPECT_EQ(clicked, 0u) << "a new screen starts with no focus and no pending input";
    }

    TEST(KestrelStyledMenu, AQuickClickOnTheSliderSetsItsValue)
    {
        Menu::Ui ui;
        i32 volume = 0;
        const auto draw = [&](const glm::vec2 cursor)
        {
            ui.Begin(kWidth, kHeight, Menu::Themes()[0], true, cursor);
            ui.BeginWindow("Audio", 600.0f);
            (void)ui.Slider("Volume", volume, 0, 100, " %");
            ui.EndWindow();
            ui.End();
        };
        for (int i = 0; i < 3; ++i)
            draw({ 0, 0 });
        // A press and release between two frames, somewhere along the window's centre line.
        for (f32 y = 0.0f; y < static_cast<f32>(kHeight) && volume == 0; y += 4.0f)
        {
            const glm::vec2 at{ kWidth * 0.5f + 60.0f, y };
            ui.OnMouseButton(true, at);
            ui.OnMouseButton(false, at);
            draw(at);
        }
        EXPECT_GT(volume, 0) << "a click that never showed as held still sets the value";
        EXPECT_LT(volume, 100);
    }
    TEST(KestrelStyledMenu, ASliderGestureThatEndsWhereItStartedChangesNothing)
    {
        Menu::Ui ui;
        i32 volume = 0;
        bool changed = false;
        const auto draw = [&](const glm::vec2 cursor)
        {
            ui.Begin(kWidth, kHeight, Menu::Themes()[0], true, cursor);
            ui.BeginWindow("Audio", 600.0f);
            changed = ui.Slider("Volume", volume, 0, 100, " %");
            ui.EndWindow();
            ui.End();
        };
        for (int i = 0; i < 3; ++i)
            draw({ 0, 0 });
        glm::vec2 at{ 0, 0 };
        for (f32 y = 0.0f; y < static_cast<f32>(kHeight) && volume == 0; y += 4.0f)
        {
            at = { kWidth * 0.5f + 60.0f, y };
            ui.OnMouseButton(true, at);
            ui.OnMouseButton(false, at);
            draw(at);
        }
        ASSERT_GT(volume, 0) << "no point on the centre line is on the slider";
        const i32 set = volume;
        const glm::vec2 elsewhere{ at.x + 120.0f, at.y };

        // Pressed elsewhere on the track, let go where it was: the value is where it started.
        ui.OnMouseButton(true, elsewhere);
        ui.OnMouseButton(false, at);
        draw(at);
        EXPECT_EQ(volume, set);
        EXPECT_FALSE(changed) << "a gesture that ends on the starting value is no change";

        // Let go elsewhere: a change.
        ui.OnMouseButton(true, elsewhere);
        ui.OnMouseButton(false, elsewhere);
        draw(elsewhere);
        EXPECT_NE(volume, set);
        EXPECT_TRUE(changed);
    }

    TEST(KestrelStyledMenu, PageUpAndPageDownScrollALongPage)
    {
        Menu::Ui ui;
        bool topClicked = false;
        const auto draw = [&](const glm::vec2 cursor)
        {
            topClicked = false;
            ui.Begin(kWidth, kHeight, Menu::Themes()[0], true, cursor);
            ui.BeginWindow("Controls", 600.0f);
            ui.BeginScroll("Keys", 240.0f);
            topClicked = ui.Button("Top");
            for (int row = 0; row < 40; ++row)
                ui.TableRow("A key", "What it does");
            ui.EndScroll();
            ui.EndWindow();
            ui.End();
        };
        for (int i = 0; i < 3; ++i)
            draw({ 0, 0 });
        ASSERT_TRUE(ui.LastScrollOverflowed());
        // The top button's place: a click there clicks it.
        glm::vec2 top{ 0, 0 };
        bool found = false;
        for (f32 y = 0.0f; y < static_cast<f32>(kHeight) && !found; y += 4.0f)
        {
            top = { kWidth * 0.5f, y };
            ui.OnMouseButton(true, top);
            ui.OnMouseButton(false, top);
            draw(top);
            found = topClicked;
        }
        ASSERT_TRUE(found) << "no point on the centre line clicks the top button";
        const glm::vec2 away{ 2.0f, 2.0f };

        ASSERT_TRUE(ui.OnKey(Key::PageDown));
        draw(away);
        ui.OnMouseButton(true, top);
        ui.OnMouseButton(false, top);
        draw(top);
        EXPECT_FALSE(topClicked) << "Page Down scrolled the button out of its place";

        ASSERT_TRUE(ui.OnKey(Key::PageUp));
        draw(away);
        ui.OnMouseButton(true, top);
        ui.OnMouseButton(false, top);
        draw(top);
        EXPECT_TRUE(topClicked) << "Page Up scrolled it back";
    }
    TEST(KestrelStyledMenu, TheMenuFontsCarryEveryCharacterOfTheCredits)
    {
        const auto covered = [](const u32 codepoint)
        {
            for (const auto& range : Menu::FontRanges())
            {
                if (codepoint >= range.First && codepoint <= range.Last)
                    return true;
            }
            return false;
        };
        EXPECT_TRUE(covered(0x2013)) << "U+2013, the en dash of a year range in the credits";

        // The credits are data the screen shows verbatim: decode them and check each character.
        std::ifstream file(ProjectDirectory() / "Assets" / "Credits" / "Credits.yaml", std::ios::binary);
        ASSERT_TRUE(file.is_open());
        const std::string text{ std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>() };
        ASSERT_FALSE(text.empty());
        for (sizet i = 0; i < text.size();)
        {
            const auto lead = static_cast<unsigned char>(text[i]);
            const sizet length = lead < 0x80 ? 1 : (lead >> 5) == 0x6 ? 2 : (lead >> 4) == 0xE ? 3 : (lead >> 3) == 0x1E ? 4 : 0;
            ASSERT_NE(length, 0u) << "invalid UTF-8 at byte " << i;
            ASSERT_LE(i + length, text.size());
            u32 codepoint = length == 1 ? lead : lead & (0xFFu >> (length + 1));
            for (sizet k = 1; k < length; ++k)
                codepoint = (codepoint << 6) | (static_cast<unsigned char>(text[i + k]) & 0x3Fu);
            if (codepoint >= 0x20)
                EXPECT_TRUE(covered(codepoint)) << "U+" << std::hex << codepoint << " at byte " << std::dec << i << " has no glyph in the menu fonts";
            i += length;
        }
    }
} // namespace Kestrel::Tests
#endif
