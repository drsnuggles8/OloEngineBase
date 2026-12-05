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
