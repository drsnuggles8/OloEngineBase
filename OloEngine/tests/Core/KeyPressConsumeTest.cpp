// OLO_TEST_LAYER: unit
//
// Guards Input::ConsumeKeyPress / TakeUnconsumedTickPress (issue #1759), the hook between a
// game's scripts and the front end around them: a script that closes a panel on Escape consumes
// the press, and the game's pause menu opens only on an Escape no script used. The answer is per
// simulation tick, because scripts see keys per tick (Input::WasKeyPressedSinceScriptTick), not
// per rendered frame.

#include "OloEngine/Core/Input.h"
#include "OloEngine/Core/ScopedGameplayInputCapture.h"
#include "OloEngine/Core/SyntheticInput.h"
#include "OloEngine/Events/KeyEvent.h"

#include <gtest/gtest.h>

namespace OloEngine::Tests
{
    namespace
    {
        // Input's script-tick state is process-global: start and end every case clean.
        class KeyPressConsumeTest : public ::testing::Test
        {
          protected:
            void SetUp() override
            {
                Clean();
            }
            void TearDown() override
            {
                Clean();
            }

            static void Clean()
            {
                SyntheticInput::Reset();
                Input::Update();
                Input::EndScriptTick();
                Input::DiscardPendingKeyPresses();
            }

            // A tap the window reports between two ticks, then the tick that sees it.
            static void TapThenTick(const KeyCode key, const bool consumedByAScript)
            {
                Input::OnKeyAction(key, true);
                Input::OnKeyAction(key, false);
                ASSERT_TRUE(Input::WasKeyPressedSinceScriptTick(key));
                if (consumedByAScript)
                    Input::ConsumeKeyPress(key);
                Input::EndScriptTick();
            }
        };
    } // namespace

    TEST_F(KeyPressConsumeTest, AnUnconsumedPressIsTheFrontEndsOnce)
    {
        TapThenTick(Key::Escape, /*consumedByAScript=*/false);
        EXPECT_TRUE(Input::TakeUnconsumedTickPress(Key::Escape));
        EXPECT_FALSE(Input::TakeUnconsumedTickPress(Key::Escape)) << "a press is taken once";
    }

    TEST_F(KeyPressConsumeTest, APressAScriptConsumedNeverReachesTheFrontEnd)
    {
        TapThenTick(Key::Escape, /*consumedByAScript=*/true);
        EXPECT_FALSE(Input::TakeUnconsumedTickPress(Key::Escape));
        // The consumption ends with its tick: the next press is the front end's again.
        TapThenTick(Key::Escape, /*consumedByAScript=*/false);
        EXPECT_TRUE(Input::TakeUnconsumedTickPress(Key::Escape));
    }

    TEST_F(KeyPressConsumeTest, NothingIsTakenBeforeATickHasSeenThePress)
    {
        // Frames outpace ticks: a frame with no tick must not decide before the scripts could.
        Input::OnKeyAction(Key::Escape, true);
        Input::OnKeyAction(Key::Escape, false);
        EXPECT_FALSE(Input::TakeUnconsumedTickPress(Key::Escape));
        Input::EndScriptTick();
        EXPECT_TRUE(Input::TakeUnconsumedTickPress(Key::Escape));
    }

    TEST_F(KeyPressConsumeTest, APressIsKeptWhenSeveralTicksRunBeforeTheFrontEndAsks)
    {
        TapThenTick(Key::Escape, /*consumedByAScript=*/false);
        Input::EndScriptTick(); // a second tick in the same frame saw nothing
        EXPECT_TRUE(Input::TakeUnconsumedTickPress(Key::Escape));
    }

    TEST_F(KeyPressConsumeTest, ConsumingOneKeyLeavesTheOthers)
    {
        Input::OnKeyAction(Key::Escape, true);
        Input::OnKeyAction(Key::Enter, true);
        Input::ConsumeKeyPress(Key::Enter);
        Input::EndScriptTick();
        Input::OnKeyAction(Key::Escape, false);
        Input::OnKeyAction(Key::Enter, false);
        EXPECT_TRUE(Input::TakeUnconsumedTickPress(Key::Escape));
        EXPECT_FALSE(Input::TakeUnconsumedTickPress(Key::Enter));
    }

    TEST_F(KeyPressConsumeTest, DiscardForgetsPressesNobodyTook)
    {
        TapThenTick(Key::Escape, /*consumedByAScript=*/false);
        Input::DiscardPendingKeyPresses();
        EXPECT_FALSE(Input::TakeUnconsumedTickPress(Key::Escape));
    }

    TEST_F(KeyPressConsumeTest, DiscardAlsoForgetsAPressNoTickHasSeenYet)
    {
        // A front end resuming its scene: the Esc that closed its menu is latched for the next
        // tick, which must neither see it nor hand it back to the front end.
        Input::OnKeyAction(Key::Escape, true);
        Input::OnKeyAction(Key::Escape, false);
        Input::DiscardPendingKeyPresses();
        EXPECT_FALSE(Input::WasKeyPressedSinceScriptTick(Key::Escape));
        Input::EndScriptTick();
        EXPECT_FALSE(Input::TakeUnconsumedTickPress(Key::Escape));
    }

    TEST_F(KeyPressConsumeTest, AnOverlayTakingTheKeysDiscardsThePendingPresses)
    {
        Input::OnKeyAction(Key::Escape, true);
        Input::OnKeyAction(Key::Escape, false);
        {
            const ScopedGameplayInputCapture overlay;
        }
        Input::EndScriptTick();
        EXPECT_FALSE(Input::TakeUnconsumedTickPress(Key::Escape)) << "the capture published the press it took over";
    }

    TEST_F(KeyPressConsumeTest, APolledPressUnderAnOverlayNeverReachesTheFrontEnd)
    {
        // The frame snapshot latches raw edges also while an overlay holds the keys; scripts
        // cannot see those presses, so a tick that ends under the capture publishes none.
        {
            const ScopedGameplayInputCapture overlay;
            SyntheticInput::SetKey(Key::Escape, true);
            Input::Update();
            Input::EndScriptTick();
            // Asked while the overlay still holds the keys: its own drain on leaving must not be
            // what hides the press.
            EXPECT_FALSE(Input::TakeUnconsumedTickPress(Key::Escape));
            SyntheticInput::SetKey(Key::Escape, false);
            Input::Update();
            Input::EndScriptTick();
        }
        EXPECT_FALSE(Input::TakeUnconsumedTickPress(Key::Escape));

        // Control: the same polled press with no overlay is the front end's.
        SyntheticInput::SetKey(Key::Escape, true);
        Input::Update();
        Input::EndScriptTick();
        SyntheticInput::SetKey(Key::Escape, false);
        Input::Update();
        EXPECT_TRUE(Input::TakeUnconsumedTickPress(Key::Escape));
    }

    TEST(KeyTypedEventTest, ACharacterBeyond16BitsReachesTheReceiverWhole)
    {
        // Cut to a KeyCode's 16 bits, U+20008 is 8: Backspace.
        KeyTypedEvent typed(0x20008u);
        u32 received = 0;
        EventDispatcher dispatcher(typed);
        EXPECT_TRUE(dispatcher.Dispatch<KeyTypedEvent>([&](const KeyTypedEvent& event)
                                                       {
            received = event.GetCodepoint();
            return true; }));
        EXPECT_EQ(received, 0x20008u);
        EXPECT_TRUE(typed.IsInCategory(EventCategory::Keyboard));
    }
} // namespace OloEngine::Tests
