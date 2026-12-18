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
// resume (#1753). A resume holds the UI buttons until a step has run and the
// mouse is up, so neither scripts nor click delegates take a press from
// across the pause for a click (#1759).
// =============================================================================

#include "Functional/FunctionalTest.h"
#include "TestTempDir.h"

#include "OloEngine/Core/Input.h"
#include "OloEngine/Core/ScopedGameplayInputCapture.h"
#include "OloEngine/Core/SyntheticInput.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Scripting/VisualScript/VisualScriptGraph.h"
#include "OloEngine/Scripting/VisualScript/VisualScriptNodeRegistry.h"
#include "OloEngine/Scripting/VisualScript/VisualScriptSystem.h"
#include "OloEngine/UI/UIInputSystem.h"
#include "OloEngine/UI/UINavigationSystem.h"

#include <sol/sol.hpp>

#include <fstream>
#include <string>
#include <vector>

namespace OloEngine::Scripting
{
    sol::state* GetState();
}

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

    TEST_F(ScriptInputTickTest, WheelOverScrollViewReachesRuntimeUIOnce)
    {
        auto& scene = GetScene();
        scene.OnViewportResize(800, 600);
        auto canvas = scene.CreateEntity("Canvas");
        canvas.AddComponent<UICanvasComponent>();
        canvas.AddComponent<UIRectTransformComponent>();
        auto list = scene.CreateEntity("List");
        list.SetParent(canvas);
        list.AddComponent<UIRectTransformComponent>();
        auto& scroll = list.AddComponent<UIScrollViewComponent>();
        scroll.m_ContentSize.y = 500.0f;
        SyntheticInput::SetMousePosition({ 400.0f, 300.0f });
        Input::OnMouseScrolled(0.0f, -2.0f);
        Input::Update();
        RunFrames(1);
        EXPECT_FLOAT_EQ(scroll.m_ScrollPosition.y, 2.0f * scroll.m_ScrollSpeed);
        Input::Update();
        RunFrames(1);
        EXPECT_FLOAT_EQ(scroll.m_ScrollPosition.y, 2.0f * scroll.m_ScrollSpeed);
    }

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

    TEST_F(ScriptInputTickTest, AButtonReleasedDuringAPauseIsNoClickAfterTheResume)
    {
        // Scripts read a click as Pressed on one step and Hovered on the next (KESTREL's
        // ButtonClick). No step runs while paused, so the UI input must not show the release
        // made during the pause as Hovered before a step has seen another state.
        Entity entity = GetScene().CreateEntity("Button");
        auto& button = entity.AddComponent<UIButtonComponent>();
        auto& rect = entity.AddComponent<UIResolvedRectComponent>();
        rect.m_Position = { 10.0f, 10.0f };
        rect.m_Size = { 100.0f, 40.0f };
        const glm::vec2 over{ 50.0f, 30.0f };

        UIInputSystem::ProcessInput(GetScene(), over, /*mouseDown=*/true, /*mousePressed=*/true);
        ASSERT_EQ(button.m_State, UIButtonState::Pressed);
        GetScene().SetPaused(true);
        UIInputSystem::ProcessInput(GetScene(), over, false, false);
        EXPECT_EQ(button.m_State, UIButtonState::Hovered) << "the UI stays live while the scene is paused";
        GetScene().SetPaused(false);
        // The first resumed frame may step before its UI input runs: the state is Normal at once.
        EXPECT_EQ(button.m_State, UIButtonState::Normal) << "a script's first step after the resume would read Pressed -> Hovered as a click";
        ASSERT_TRUE(GetScene().HoldsUIButtons());
        UIInputSystem::ProcessInput(GetScene(), over, false, false);
        EXPECT_EQ(button.m_State, UIButtonState::Normal) << "the UI input re-hovered the button before a step saw Normal";

        RunFrames(1); // one step: the scripts have seen the Normal state
        UIInputSystem::ProcessInput(GetScene(), over, false, false);
        EXPECT_FALSE(GetScene().HoldsUIButtons()) << "the step has run and the mouse is up";
        EXPECT_EQ(entity.GetComponent<UIButtonComponent>().m_State, UIButtonState::Hovered);
    }

    namespace
    {
        // A 100x40 button at (10, 10) whose OnClick delegate counts into `clicks`.
        Entity CountedButton(Scene& scene, int& clicks)
        {
            Entity entity = scene.CreateEntity("Button");
            entity.AddComponent<UIButtonComponent>();
            auto& rect = entity.AddComponent<UIResolvedRectComponent>();
            rect.m_Position = { 10.0f, 10.0f };
            rect.m_Size = { 100.0f, 40.0f };
            scene.GetUINavigation().OnClick(entity.GetUUID(), [&clicks]
                                            { ++clicks; });
            return entity;
        }

        // One frame of the runtime UI: mouse input, then the click dispatch (RenderRuntime's order).
        void UIFrame(Scene& scene, const glm::vec2 mouse, const bool down, const bool pressed)
        {
            UIInputSystem::ProcessInput(scene, mouse, down, pressed);
            UINavigationSystem::Update(scene, UINavInput{});
        }
    } // namespace

    TEST_F(ScriptInputTickTest, APressShownWhenThePauseBeganIsNoDelegateClickAfterTheResume)
    {
        // The click delegates compare each button with its state at the last UI frame. A release
        // and a resume can both come before another paused UI frame, so that snapshot still says
        // Pressed when the first resumed frame steps and the hold ends.
        int clicks = 0;
        const Entity entity = CountedButton(GetScene(), clicks);
        const glm::vec2 over{ 50.0f, 30.0f };

        UIFrame(GetScene(), over, /*down=*/true, /*pressed=*/true);
        ASSERT_EQ(entity.GetComponent<UIButtonComponent>().m_State, UIButtonState::Pressed);
        GetScene().SetPaused(true);
        GetScene().SetPaused(false); // released and resumed with no paused UI frame between
        RunFrames(1);                // the resumed frame steps before its UI input runs
        UIFrame(GetScene(), over, false, false);
        EXPECT_EQ(entity.GetComponent<UIButtonComponent>().m_State, UIButtonState::Hovered);
        EXPECT_EQ(clicks, 0) << "the snapshot's Pressed from before the pause read the first Hovered as a click";

        UIFrame(GetScene(), over, true, true);
        UIFrame(GetScene(), over, false, false);
        EXPECT_EQ(clicks, 1) << "a fresh press and release after the resume clicks";
    }

    TEST_F(ScriptInputTickTest, AMouseButtonHeldThroughTheResumeNeedsAFreshPressToClick)
    {
        // A press made over a game button during the pause and held while Esc resumes: the
        // first step ends the step hold, but the button must not turn Pressed from the held
        // mouse, or its release would click it.
        int clicks = 0;
        const Entity entity = CountedButton(GetScene(), clicks);
        const glm::vec2 over{ 50.0f, 30.0f };

        GetScene().SetPaused(true);
        UIFrame(GetScene(), over, /*down=*/true, /*pressed=*/true);
        GetScene().SetPaused(false);
        RunFrames(1);
        UIFrame(GetScene(), over, true, false); // still held after the step
        EXPECT_TRUE(GetScene().HoldsUIButtons()) << "the hold lasts until the mouse is up";
        EXPECT_EQ(entity.GetComponent<UIButtonComponent>().m_State, UIButtonState::Normal);
        UIFrame(GetScene(), over, false, false);
        EXPECT_FALSE(GetScene().HoldsUIButtons());
        EXPECT_EQ(entity.GetComponent<UIButtonComponent>().m_State, UIButtonState::Hovered);
        EXPECT_EQ(clicks, 0) << "the press held through the resume clicked on its release";

        UIFrame(GetScene(), over, true, true);
        UIFrame(GetScene(), over, false, false);
        EXPECT_EQ(clicks, 1) << "a fresh press and release after the resume clicks";
    }

    TEST_F(ScriptInputTickTest, AFreshPressAfterAResumedFrameWithNoStepIsNotHeld)
    {
        // At a high frame rate the resumed frame may run no step: its UI input sees the mouse up
        // first, and a fresh press on the next frame, which steps, is a new press, not one held
        // through the resume.
        int clicks = 0;
        const Entity entity = CountedButton(GetScene(), clicks);
        const glm::vec2 over{ 50.0f, 30.0f };

        GetScene().SetPaused(true);
        GetScene().SetPaused(false);
        UIFrame(GetScene(), over, /*down=*/false, /*pressed=*/false); // the resumed frame, no step
        EXPECT_TRUE(GetScene().HoldsUIButtons()) << "no step has run since the resume";
        RunFrames(1);
        EXPECT_FALSE(GetScene().HoldsUIButtons()) << "the step has run and the mouse has been up";
        UIFrame(GetScene(), over, true, true);
        EXPECT_EQ(entity.GetComponent<UIButtonComponent>().m_State, UIButtonState::Pressed);
        UIFrame(GetScene(), over, false, false);
        EXPECT_EQ(clicks, 1) << "a press made after the mouse was up since the resume was swallowed";
    }

    TEST_F(ScriptInputTickTest, AFrameUnderAnOverlaysInputCaptureIsNoMouseUpForTheResumeHold)
    {
        // An overlay's capture reads every mouse button as up, so the button may still be held.
        int clicks = 0;
        (void)CountedButton(GetScene(), clicks);
        const glm::vec2 over{ 50.0f, 30.0f };

        GetScene().SetPaused(true);
        GetScene().SetPaused(false);
        {
            const ScopedGameplayInputCapture capture;
            UIFrame(GetScene(), over, /*down=*/false, /*pressed=*/false);
        }
        RunFrames(1);
        EXPECT_TRUE(GetScene().HoldsUIButtons()) << "a captured frame ended the hold while the button may be held";
        UIFrame(GetScene(), over, false, false);
        EXPECT_FALSE(GetScene().HoldsUIButtons()) << "an uncaptured mouse-up after the step ends it";
    }

    // Both readers run inside the same scene step. Reading an edge in one
    // script must leave it available to the other until the step ends (#1975).
    class ScriptInputBindingsTest : public ScriptInputTickTest
    {
      protected:
        void BuildScene() override
        {
            using namespace VisualScript;
            auto reader = GetScene().CreateEntity("Key reader");
            EnableLua();
            NodeRegistry::EnsureStandardLibrary();
            EnableVisualScripting();

            const auto path = Tests::TempFile("read_space.lua");
            std::ofstream script(path);
            script << R"(
                local function sample()
                    return (Input.IsKeyJustPressed(KeyCode.Space) and "P" or "-")
                        .. (Input.IsKeyJustReleased(KeyCode.Space) and "R" or "-")
                        .. (Input.IsKeyDown(KeyCode.Space) and "D" or "-")
                end
                ScriptInputProbe = {}
                function ScriptInputProbe.fromGraph() ScriptInputProbe.graph = sample() end
                return { OnUpdate = function() ScriptInputProbe.lua = sample() end }
            )";
            script.close();
            ASSERT_TRUE(script.good());
            RegisterLuaScript(reader, path);

            auto asset = Ref<VisualScriptAsset>::Create();
            auto& graph = asset->m_EventGraph;
            const NodeId update = graph.AddNode(std::string(NodeTypes::kOnUpdate)).m_Id;
            const NodeId call = graph.AddNode("Script.CallLuaFunction").m_Id;
            graph.FindNode(call)->m_PinDefaults["Function"] = PinValue::MakeString("ScriptInputProbe.fromGraph");
            graph.AddLink(update, "Then", call, "Enter");
            std::vector<CompileDiagnostic> errors;
            const auto plan = VisualScriptPlan::Compile(*asset, errors);
            ASSERT_TRUE(plan) << (errors.empty() ? "graph failed to compile" : errors.front().m_Message);
            reader.AddComponent<VisualScriptComponent>();
            GetScene().GetVisualScripts()->InstallInstanceForTesting(reader.GetUUID(), plan);

            SyntheticInput::Reset();
            Input::Update();
            Input::EndScriptTick();
        }

        void TearDown() override
        {
            if (auto* lua = Scripting::GetState())
                (*lua)["ScriptInputProbe"] = sol::nil;
            ScriptInputTickTest::TearDown();
        }

        void ExpectTick(const char* expected)
        {
            SCOPED_TRACE(GetScene().GetSimulationTick());
            auto* lua = Scripting::GetState();
            ASSERT_NE(lua, nullptr);
            const sol::object reader = (*lua)["ScriptInputProbe"];
            ASSERT_TRUE(reader.is<sol::table>());
            sol::table probe = reader.as<sol::table>();
            // A missing update must fail even on two identical held ticks.
            probe["lua"] = sol::nil;
            probe["graph"] = sol::nil;
            RunFrames(1);
            EXPECT_EQ(probe.get_or("lua", std::string{}), expected);
            EXPECT_EQ(probe.get_or("graph", std::string{}), expected);
        }
    };

    TEST_F(ScriptInputBindingsTest, ShortTapBetweenPollsReachesBothReaders)
    {
        Input::OnKeyAction(Key::Space, true);
        Input::OnKeyAction(Key::Space, false);
        Input::Update();
        ExpectTick("PR-");
        ExpectTick("---");
    }

    TEST_F(ScriptInputBindingsTest, McpTapAndHoldReachBothReadersOnce)
    {
        for (const int heldFrames : { 1, 5 })
        {
            SCOPED_TRACE(heldFrames);
            SyntheticInput::SetKey(Key::Space, true);
            Input::OnKeyAction(Key::Space, true);
            ExpectTick("P-D");
            for (int i = 0; i < heldFrames; ++i)
            {
                Input::Update();
                ExpectTick("--D");
            }
            SyntheticInput::SetKey(Key::Space, false);
            Input::OnKeyAction(Key::Space, false);
            // Without a window IsKeyDown falls back to the last snapshot
            // once the synthetic overlay is up. Poll before checking it.
            Input::Update();
            ExpectTick("-R-");
            ExpectTick("---");
        }
    }
    // A script that acts on a press the game's front end also uses consumes it in its step, and
    // the front end then leaves that press alone (#1759): KESTREL's HUD closing a panel on Esc
    // keeps the pause menu shut. The consumption is the script's, through the Lua binding.
    class ScriptConsumeKeyPressTest : public ScriptInputTickTest
    {
      protected:
        void BuildScene() override
        {
            auto consumer = GetScene().CreateEntity("Esc consumer");
            EnableLua();
            const auto path = Tests::TempFile("consume_escape.lua");
            std::ofstream script(path);
            script << R"(
                ConsumeProbe = { consume = false, seen = 0 }
                return { OnUpdate = function()
                    if Input.IsKeyJustPressed(KeyCode.Escape) then
                        ConsumeProbe.seen = ConsumeProbe.seen + 1
                        if ConsumeProbe.consume then Input.ConsumeKeyPress(KeyCode.Escape) end
                    end
                end }
            )";
            script.close();
            ASSERT_TRUE(script.good());
            RegisterLuaScript(consumer, path);

            SyntheticInput::Reset();
            Input::Update();
            Input::EndScriptTick();
            Input::DiscardPendingKeyPresses();
        }

        void TearDown() override
        {
            if (auto* lua = Scripting::GetState())
                (*lua)["ConsumeProbe"] = sol::nil;
            Input::DiscardPendingKeyPresses();
            ScriptInputTickTest::TearDown();
        }

        // One Esc tap through one simulation step; whether the front end may take it after.
        [[nodiscard]] bool TapReachesTheFrontEnd(const bool scriptConsumes)
        {
            auto* lua = Scripting::GetState();
            EXPECT_NE(lua, nullptr);
            sol::table probe = (*lua)["ConsumeProbe"];
            probe["consume"] = scriptConsumes;
            const int seen = probe.get_or("seen", 0);
            Input::OnKeyAction(Key::Escape, true);
            Input::OnKeyAction(Key::Escape, false);
            Input::Update();
            RunFrames(1);
            EXPECT_EQ(probe.get_or("seen", 0), seen + 1) << "the script's step must have seen the tap";
            return Input::TakeUnconsumedTickPress(Key::Escape);
        }
    };

    TEST_F(ScriptConsumeKeyPressTest, ALuaScriptThatConsumesEscapeKeepsItFromTheFrontEnd)
    {
        EXPECT_TRUE(TapReachesTheFrontEnd(/*scriptConsumes=*/false));
        EXPECT_FALSE(TapReachesTheFrontEnd(/*scriptConsumes=*/true));
        EXPECT_TRUE(TapReachesTheFrontEnd(/*scriptConsumes=*/false)) << "a consumption ends with its step";
    }
} // namespace OloEngine::Functional
