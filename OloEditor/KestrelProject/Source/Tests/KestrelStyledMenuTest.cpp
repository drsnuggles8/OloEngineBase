// OLO_TEST_LAYER: unit

// The styled front-end kit's input (#1759): clicks come from the mouse's events, so a press and
// release between two frames is still a click; a press from before a screen opened is not; the
// keyboard moves a focus over the controls and activates or steps them.

#include "OloEnginePCH.h"

#ifdef OLO_PLATFORM_WINDOWS
#include "Kestrel/Playtest/StyledMenu.h"

#include <gtest/gtest.h>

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

    TEST(KestrelStyledMenu, TheKeyboardMovesTheFocusAndActivatesOrSteps)
    {
        Menu::Ui ui;
        const glm::vec2 away{ 2.0f, 2.0f };
        (void)Draw(ui, away);
        EXPECT_TRUE(ui.WantsInput()) << "a screen with buttons takes input";
        EXPECT_FALSE(ui.OnKey(Key::Escape)) << "Esc keeps its layered meaning";

        EXPECT_TRUE(ui.OnKey(Key::Down));
        EXPECT_TRUE(ui.OnKey(Key::Enter));
        EXPECT_EQ(Draw(ui, away).Clicked, 1u) << "Down focuses the first control, Enter activates it";

        EXPECT_TRUE(ui.OnKey(Key::Down));
        EXPECT_TRUE(ui.OnKey(Key::Space));
        EXPECT_EQ(Draw(ui, away).Clicked, 2u);

        EXPECT_TRUE(ui.OnKey(Key::Down));
        EXPECT_TRUE(ui.OnKey(Key::Left));
        EXPECT_EQ(Draw(ui, away).Step, -1) << "the stepper is one focus stop; Left steps it";
        EXPECT_TRUE(ui.OnKey(Key::Right));
        EXPECT_EQ(Draw(ui, away).Step, 1);

        EXPECT_TRUE(ui.OnKey(Key::Down));
        EXPECT_TRUE(ui.OnKey(Key::Enter));
        EXPECT_EQ(Draw(ui, away).Clicked, 1u) << "the focus wraps to the first control";

        EXPECT_TRUE(ui.OnKey(Key::Up));
        EXPECT_TRUE(ui.OnKey(Key::Right));
        EXPECT_EQ(Draw(ui, away).Step, 1) << "Up wraps back to the stepper";

        (void)Draw(ui, away, /*screen=*/false);
        EXPECT_FALSE(ui.WantsInput());
        EXPECT_FALSE(ui.OnKey(Key::Down)) << "with no screen the game keeps its keys";
    }
    TEST(KestrelStyledMenu, AKeyActsOnTheControlFocusedWhenItWasPressed)
    {
        Menu::Ui ui;
        const glm::vec2 away{ 2.0f, 2.0f };
        (void)Draw(ui, away);
        ASSERT_TRUE(ui.OnKey(Key::Down));
        EXPECT_EQ(Draw(ui, away).Clicked, 0u) << "Down only moves the focus";

        // Enter, then Down, between two frames: Enter is the first button's.
        ASSERT_TRUE(ui.OnKey(Key::Enter));
        ASSERT_TRUE(ui.OnKey(Key::Down));
        EXPECT_EQ(Draw(ui, away).Clicked, 1u);
        EXPECT_EQ(Draw(ui, away).Clicked, 0u) << "the Down that followed only moved the focus";

        // Two Rights on the stepper are two steps, one a frame.
        ASSERT_TRUE(ui.OnKey(Key::Down));
        ASSERT_TRUE(ui.OnKey(Key::Right));
        ASSERT_TRUE(ui.OnKey(Key::Right));
        EXPECT_EQ(Draw(ui, away).Step, 1);
        EXPECT_EQ(Draw(ui, away).Step, 1) << "the second Right is not merged into the first";
        EXPECT_EQ(Draw(ui, away).Step, 0);
    }

    TEST(KestrelStyledMenu, AKeyMeantForOneScreenDoesNothingOnTheNext)
    {
        Menu::Ui ui;
        const glm::vec2 away{ 2.0f, 2.0f };
        (void)Draw(ui, away);
        ASSERT_TRUE(ui.OnKey(Key::Down));
        ASSERT_TRUE(ui.OnKey(Key::Down));
        (void)Draw(ui, away); // the second button is focused
        ASSERT_TRUE(ui.OnKey(Key::Enter));

        // The screen changed before the Enter was taken (as an Esc to another screen does).
        u32 clicked = 0;
        ui.Begin(kWidth, kHeight, Menu::Themes()[0], true, away);
        ui.BeginWindow("Another", 600.0f);
        if (ui.Button("Other first"))
            clicked = 1;
        if (ui.Button("Other second"))
            clicked = 2;
        ui.EndWindow();
        ui.End();
        EXPECT_EQ(clicked, 0u) << "a new screen starts with no focus and no pending action";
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
} // namespace Kestrel::Tests
#endif
