#include "OloEnginePCH.h"

// OLO_TEST_LAYER: Functional
// =============================================================================
// ScriptInputTickTest — Functional Test.
//
// Cross-subsystem seam under test: Input's script-tick edge latches ×
// Scene's simulation step. Scripts (C# and Lua, and the visual-script bridges
// that call them) see key edges latched since the previous simulation step.
// The step ends after every system has run, and a paused frame that runs no
// step drops the latches, so keys typed while paused are not replayed on
// resume (#1753).
// =============================================================================

#include "Functional/FunctionalTest.h"

#include "OloEngine/Core/Input.h"
#include "OloEngine/Core/SyntheticInput.h"
#include "OloEngine/Scene/Scene.h"

namespace OloEngine::Functional
{
    class ScriptInputTickTest : public FunctionalTest
    {
      protected:
        void BuildScene() override {}

        void TearDown() override
        {
            SyntheticInput::Reset();
            Input::Update();
            Input::EndScriptTick();
            FunctionalTest::TearDown();
        }

        static void TapSpace()
        {
            SyntheticInput::SetKey(Key::Space, true);
            Input::Update();
            SyntheticInput::SetKey(Key::Space, false);
            Input::Update();
        }
    };

    TEST_F(ScriptInputTickTest, ATapIsLatchedUntilTheNextSimulationStepEnds)
    {
        Input::EndScriptTick();
        TapSpace();
        EXPECT_TRUE(Input::WasKeyPressedSinceScriptTick(Key::Space)) << "latched for the next step's scripts";
        RunFrames(1);
        EXPECT_FALSE(Input::WasKeyPressedSinceScriptTick(Key::Space)) << "the step ended; the next one starts clean";
    }

    // Application snapshots first. The editor then applies each MCP event to the
    // overlay and chains the GLFW callback, before running zero or more fixed steps.
    // Drive both inputs to the latch here. The live editor checks the callback wiring.
    TEST_F(ScriptInputTickTest, McpTapReachesScriptsOnceAcrossFrameSnapshots)
    {
        for (const int pressTicks : { 0, 1, 2 })
        {
            for (const int releaseTicks : { 0, 1, 2 })
            {
                SCOPED_TRACE(::testing::Message() << "press ticks " << pressTicks << ", release ticks " << releaseTicks);
                Input::Update();
                Input::EndScriptTick();
                int presses = 0;
                int releases = 0;
                auto tick = [&]()
                {
                    presses += Input::WasKeyPressedSinceScriptTick(Key::Space);
                    releases += Input::WasKeyReleasedSinceScriptTick(Key::Space);
                    RunFrames(1);
                };

                SyntheticInput::SetKey(Key::Space, true);
                Input::OnKeyAction(Key::Space, true);
                EXPECT_TRUE(Input::WasKeyPressedSinceScriptTick(Key::Space));
                for (int i = 0; i < pressTicks; ++i)
                    tick();
                Input::Update();
                EXPECT_TRUE(Input::IsKeyJustPressed(Key::Space));
                EXPECT_TRUE(Input::IsKeyPressed(Key::Space));
                tick(); // the tap plan holds the key across an idle frame
                Input::Update();
                EXPECT_TRUE(Input::IsKeyPressed(Key::Space));
                EXPECT_FALSE(Input::IsKeyJustPressed(Key::Space));

                SyntheticInput::SetKey(Key::Space, false);
                Input::OnKeyAction(Key::Space, false);
                EXPECT_TRUE(Input::WasKeyReleasedSinceScriptTick(Key::Space));
                for (int i = 0; i < releaseTicks; ++i)
                    tick();
                Input::Update();
                EXPECT_TRUE(Input::IsKeyJustReleased(Key::Space));
                EXPECT_FALSE(Input::IsKeyPressed(Key::Space));
                tick();
                EXPECT_EQ(presses, 1);
                EXPECT_EQ(releases, 1);
            }
        }
    }

    TEST_F(ScriptInputTickTest, APausedFrameDropsLatchedEdges)
    {
        Input::EndScriptTick();
        GetScene().SetPaused(true);
        TapSpace();
        RunFrames(1); // paused: no simulation step runs
        EXPECT_FALSE(Input::WasKeyPressedSinceScriptTick(Key::Space)) << "a key typed while paused must not replay on resume";
        GetScene().SetPaused(false);
    }
} // namespace OloEngine::Functional
