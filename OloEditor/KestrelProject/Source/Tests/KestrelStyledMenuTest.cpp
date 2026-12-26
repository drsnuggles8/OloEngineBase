// OLO_TEST_LAYER: unit

// The styled front-end kit's input (#1759): clicks come from the mouse's events, so a press and
// release between two frames is still a click; a press from before a screen opened is not; the
// keyboard moves a focus over the controls and activates or steps them.

#include "OloEnginePCH.h"

#ifdef OLO_PLATFORM_WINDOWS
#include "KestrelTestSupport.h"
#include "Kestrel/Playtest/MenuGamepad.h"
#include "Kestrel/Playtest/StyledMenu.h"
#include "Kestrel/Playtest/WinterNumber.h"

#include <gtest/gtest.h>

#include <fstream>
#include <iterator>
#include <string>
#include <vector>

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

    TEST(KestrelStyledMenu, ATextFieldTakesKeysAndCharactersInTheOrderTheyCame)
    {
        Menu::Ui ui;
        std::string name = "Hill";
        bool selected = false;
        bool submitted = false;
        bool other = false;
        const auto draw = [&]()
        {
            ui.Begin(kWidth, kHeight, Menu::Themes()[0], true, { 2.0f, 2.0f });
            ui.BeginWindow("Name", 600.0f);
            submitted = ui.TextField("Name", name, selected, 12);
            other = ui.Button("Other");
            ui.EndWindow();
            ui.End();
        };
        draw(); // The field takes the focus as its screen opens.

        // A correction between two frames.
        ASSERT_TRUE(ui.OnKey(Key::Backspace));
        ASSERT_TRUE(ui.OnCharacter('s'));
        draw();
        EXPECT_EQ(name, "Hils");
        EXPECT_FALSE(submitted);

        // The wheel moves no focus, so it stops no letter, and Space stays a space.
        ui.OnScroll(1.0f, { 5.0f, 5.0f });
        ASSERT_TRUE(ui.OnKey(Key::Space));
        ASSERT_TRUE(ui.OnCharacter(' '));
        draw();
        EXPECT_EQ(name, "Hils ");
        EXPECT_FALSE(submitted);
        ASSERT_TRUE(ui.OnKey(Key::Backspace));

        // Enter takes the name as it was then.
        ASSERT_TRUE(ui.OnCharacter('!'));
        ASSERT_TRUE(ui.OnKey(Key::Enter));
        ASSERT_TRUE(ui.OnCharacter('x'));
        draw();
        EXPECT_EQ(name, "Hils!");
        EXPECT_TRUE(submitted);
        draw();
        EXPECT_FALSE(submitted) << "one Enter submits once";

        // A selected text is replaced by the first character, and Space is a character here.
        selected = true;
        ASSERT_TRUE(ui.OnCharacter('A'));
        ASSERT_TRUE(ui.OnKey(Key::Space));
        ASSERT_TRUE(ui.OnCharacter(' '));
        ASSERT_TRUE(ui.OnCharacter(0xFC)); // u umlaut
        draw();
        EXPECT_EQ(name, "A \xC3\xBC");
        ASSERT_TRUE(ui.OnKey(Key::Backspace));
        draw();
        EXPECT_EQ(name, "A ") << "Backspace takes a whole character";

        // A click after the character ends the selection only once the character has replaced it.
        glm::vec2 field{ kWidth * 0.5f, 0.0f };
        selected = true;
        for (; selected && field.y < static_cast<f32>(kHeight); field.y += selected ? 4.0f : 0.0f)
        {
            ui.OnMouseButton(true, field);
            ui.OnMouseButton(false, field);
            draw();
        }
        ASSERT_FALSE(selected) << "no point on the centre line clicks the field";
        selected = true;
        ASSERT_TRUE(ui.OnCharacter('A'));
        ui.OnMouseButton(true, field);
        ui.OnMouseButton(false, field);
        draw();
        EXPECT_EQ(name, "A");
        EXPECT_FALSE(selected);
        ASSERT_TRUE(ui.OnCharacter(' '));
        draw();
        EXPECT_EQ(name, "A ");

        // A character typed before Down still counts; Enter after it is the button's.
        ASSERT_TRUE(ui.OnCharacter('b'));
        ASSERT_TRUE(ui.OnKey(Key::Down));
        ASSERT_TRUE(ui.OnKey(Key::Enter));
        EXPECT_FALSE(ui.OnCharacter('z'));
        draw();
        EXPECT_EQ(name, "A b");
        EXPECT_FALSE(submitted);
        draw();
        EXPECT_FALSE(submitted);
        EXPECT_TRUE(other) << "Enter after Down belongs to the control Down moved to";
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

    TEST(KestrelWinterNumber, TheOfferIsTheFirstRandomNumberWithAGoodWinter)
    {
        u32 next = 0;
        const auto roll = [&next]
        { return next++; };
        const auto tenth = WinterNumber::Offer(roll, [](u64 number)
                                               { return number % 10 == 0; });
        EXPECT_EQ(tenth.Number, 10u);
        EXPECT_TRUE(tenth.Good);
        EXPECT_EQ(WinterNumber::Offer([]
                                      { return ~0u; }, [](u64)
                                      { return true; })
                      .Number,
                  1 + ~0u % WinterNumber::kLargestOffered);
        next = 0;
        const auto any = WinterNumber::Offer(roll, [](u64)
                                             { return false; });
        EXPECT_EQ(any.Number, WinterNumber::kMostRolls) << "it gives up and still offers a number";
        // The New game page promises snow only when a check has confirmed it.
        EXPECT_FALSE(any.Good);
        EXPECT_TRUE(WinterNumber::Describe(tenth.Good).contains("snowy"));
        EXPECT_FALSE(WinterNumber::Describe(any.Good).contains("snowy"));
        EXPECT_FALSE(WinterNumber::Describe(any.Good).empty());
    }

    TEST(KestrelWinterNumber, ATypedNumberIsDigitsOnly)
    {
        EXPECT_EQ(WinterNumber::Parse("1950"), 1950u);
        EXPECT_EQ(WinterNumber::Parse(" 123 456 "), 123'456u);
        EXPECT_EQ(WinterNumber::Parse("18446744073709551615"), ~0ull);
        for (const auto* wrong : { "", " ", "-1", "12a", "1.5", "18446744073709551616" })
            EXPECT_FALSE(WinterNumber::Parse(wrong)) << wrong;
    }

    TEST(KestrelStyledMenu, TheMenuFontsCarryEveryCharacterOfTheCredits)
    {
        // The theme fonts as the shell loads them (glyph data only; the GPU upload waits for a
        // frame), and the credits, which the screen shows verbatim.
        Menu::Ui ui;
        ASSERT_TRUE(ui.LoadFonts()) << "a theme font could not be loaded";
        EXPECT_TRUE(ui.MissingGlyphs("1961\xE2\x80\x93"
                                     "1990")
                        .IsEmpty())
            << "the en dash (U+2013) of a year range";

        std::ifstream file(ProjectDirectory() / "Assets" / "Credits" / "Credits.yaml", std::ios::binary);
        ASSERT_TRUE(file.is_open());
        const std::string text{ std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>() };
        ASSERT_FALSE(text.empty());
        for (const u32 codepoint : ui.MissingGlyphs(text))
            ADD_FAILURE() << "U+" << std::hex << codepoint << " in Credits.yaml has no glyph in a theme font";
    }

    TEST(KestrelMenuGamepad, AButtonPressesOnceAndADirectionRepeats)
    {
        using Pad = Menu::PadKeys;
        using Keys = std::vector<KeyCode>;
        const auto list = [](const TArray<KeyCode>& pressed)
        {
            Keys keys;
            for (const KeyCode key : pressed)
                keys.push_back(key);
            return keys;
        };
        Pad pad;
        EXPECT_EQ(list(pad.Press({}, 0.016)), Keys{});
        EXPECT_EQ(list(pad.Press({ .Down = true }, 0.016)), Keys{ Key::Down });
        EXPECT_EQ(list(pad.Press({ .Down = true }, 0.1)), Keys{}) << "a short press moves one entry";
        EXPECT_EQ(list(pad.Press({ .Down = true }, Pad::kFirstRepeat)), Keys{ Key::Down });
        EXPECT_EQ(list(pad.Press({ .Down = true }, Pad::kNextRepeat / 2)), Keys{});
        EXPECT_EQ(list(pad.Press({ .Down = true }, 5.0)), Keys{ Key::Down }) << "one step a frame, however long it was";
        EXPECT_EQ(list(pad.Press({ .Up = true }, 0.016)), Keys{ Key::Up }) << "the other way counts at once";
        EXPECT_EQ(list(pad.Press({ .Up = true, .Down = true }, 0.016)), Keys{});
        EXPECT_EQ(list(pad.Press({ .Up = true, .Right = true }, 0.016)), Keys{ Key::Up }) << "a slanted stick moves the focus";

        EXPECT_EQ(list(pad.Press({ .Accept = true }, 0.016)), Keys{ Key::Enter });
        EXPECT_EQ(list(pad.Press({ .Accept = true }, 5.0)), Keys{}) << "a held A answered the next question too";
        EXPECT_EQ(list(pad.Press({ .Back = true }, 0.016)), Keys{ Key::Escape });
        EXPECT_EQ(list(pad.Press({}, 0.016)), Keys{});
    }

    TEST(KestrelMenuGamepad, ItsKeysReachTheFocusedControl)
    {
        Menu::Ui ui;
        for (int i = 0; i < 3; ++i)
            (void)Draw(ui, { 0, 0 });
        Menu::PadKeys pad;
        const auto press = [&](const Menu::PadKeys::State& held)
        {
            for (const KeyCode key : pad.Press(held, 0.016))
                EXPECT_TRUE(ui.OnKey(key));
            (void)pad.Press({}, 0.016);
            return Draw(ui, { 0, 0 });
        };
        (void)press({ .Down = true });
        (void)press({ .Down = true });
        EXPECT_EQ(press({ .Accept = true }).Clicked, 2u);
        (void)press({ .Down = true });
        EXPECT_EQ(press({ .Right = true }).Step, 1);
    }
} // namespace Kestrel::Tests
#endif
