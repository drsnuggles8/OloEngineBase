// OLO_TEST_LAYER: Functional

// The running game with nothing drawn over it (issue #2347): what goes, what the keys do meanwhile,
// what brings it back, that the game knows nothing of it, and that the real HUD's scripts keep what
// is open and miss nothing. What it looks like is KestrelUiThemeVisualEvidenceTest's
// (OLO_KESTREL_THEME_HIDDEN).

#include "OloEnginePCH.h"

#include "KestrelSceneSession.h"
#include "KestrelTestSupport.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Picture/PictureMode.h"
#include "Kestrel/Playtest/FrameTrace.h"
#include "Kestrel/Playtest/HiddenInterface.h"
#include "Kestrel/Presentation/PisteMarks.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Simulation/KestrelWorld.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Core/Input.h"
#include "OloEngine/Core/SyntheticInput.h"
#include "OloEngine/Gameplay/Strategy/StrategyCameraDriver.h"
#include "OloEngine/Project/GameModule/GameFixture.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Scene/ScenePresentationOverride.h"

#if OLO_ENABLE_CSHARP_SCRIPTING
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#endif

#include <nlohmann/json.hpp>

#include <gtest/gtest.h>

#include <cmath>
#include <format>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    namespace
    {
        constexpr f32 kFrame = 1.0f / 60.0f;

        nlohmann::json LoadDocument(const char* name)
        {
            std::ifstream input(ProjectDirectory() / "Fixtures" / name);
            return nlohmann::json::parse(input);
        }

        void Play(Scene& scene, const u32 frames)
        {
            for (u32 i = 0; i < frames; ++i)
                scene.OnUpdateRuntimeFixed(Timestep{ kFrame }, kFrame);
        }

        // The guests' fixture with its smallest crowd, at half past ten in the morning; no scripts.
        Ref<Scene> BusyResort()
        {
            auto scene = PrepareGameFixtureScene(LoadDocument("cp1-guests.json"), LoadDocument("cp1-guests-ladder.json").at("configurations").at(0), 42);
            scene->OnViewportResize(1920, 1080);
            Clock::Find(*scene)->StepBudgetMicroseconds = 0;
            while (Clock::Now(*scene) < 10 * 3'600 + 1'800)
                scene->OnUpdateRuntimeFixed(Timestep{ kFrame }, kFrame);
            return scene;
        }

        bool Submit(Scene& scene, const u32 speed)
        {
            return scene.GetGameState().Commands.Submit(scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ speed, 0 }).Accepted;
        }
    } // namespace

    TEST(KestrelHiddenInterface, TheGameRunsOnAndNeitherItsStateNorASaveKnowsOfIt)
    {
        auto scene = BusyResort();
        auto twin = BusyResort();
        const auto saved = SaveGameSerializer::CaptureSceneState(*scene);
        HiddenInterface hidden;
        ASSERT_TRUE(hidden.Hide(*scene));
        EXPECT_FALSE(hidden.Hide(*scene)) << "it is hidden already";
        EXPECT_EQ(SaveGameSerializer::CaptureSceneState(*scene), saved) << "a save made now is the save made before";
        EXPECT_FALSE(scene->IsPaused());

        const auto before = StateDigest::Compute(*scene);
        for (const u32 speed : { 2u, 0u, 3u })
        {
            ASSERT_TRUE(Submit(*scene, speed));
            ASSERT_TRUE(Submit(*twin, speed));
            for (u32 i = 0; i < 120; ++i)
            {
                Play(*scene, 1);
                Play(*twin, 1);
                hidden.Frame(*scene, kFrame, {});
            }
        }
        EXPECT_TRUE(hidden.IsActive()) << "the player's own pause brings nothing back";
        EXPECT_EQ(StateDigest::Compute(*scene), StateDigest::Compute(*twin));
        EXPECT_NE(StateDigest::Compute(*scene), before) << "the control: the game went on";
        hidden.Show();
        EXPECT_EQ(scene->GetPresentationOverride(), nullptr);
        EXPECT_EQ(StateDigest::Compute(*scene), StateDigest::Compute(*twin));
        EXPECT_EQ(SaveGameSerializer::CaptureSceneState(*scene), SaveGameSerializer::CaptureSceneState(*twin));
    }

    // The interface goes whole; what stands on the mountain goes by its name. Everything picture mode
    // leaves out goes here too, so its test of every kind (KestrelPictureModeTest) covers both.
    TEST(KestrelHiddenInterface, NothingTheGameDrawsOverTheMountainStays)
    {
        const auto look = HiddenInterface::Look();
        EXPECT_FALSE(look.OwnView) << "the game's own camera, light and lens";
        EXPECT_TRUE(look.HideUI);
        const auto goes = [&look](const std::string_view name)
        { return look.HiddenEntities.ContainsByPredicate([name](const FString& entry)
                                                         { return entry.ToView() == name; }); };
        ASSERT_FALSE(Picture::WorkingMarks().empty());
        for (const std::string_view name : Picture::WorkingMarks())
            EXPECT_TRUE(goes(name)) << name;
        EXPECT_TRUE(goes(PisteMarks::kMarkName)) << "a built piste's lines, which a picture can keep";
    }

    TEST(KestrelHiddenInterface, F10AndEscBringItBackAndOtherKeysStartNothingUnseen)
    {
        auto scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        HiddenInterface hidden;
        for (const KeyCode key : { Key::F10, Key::Escape })
            EXPECT_FALSE(hidden.KeyPressed(key)) << "not its key while everything is shown";
        for (const KeyCode key : { Key::F10, Key::Escape })
        {
            ASSERT_TRUE(hidden.Hide(*scene));
            EXPECT_TRUE(hidden.KeyPressed(key));
            EXPECT_FALSE(hidden.IsActive());
            EXPECT_EQ(scene->GetPresentationOverride(), nullptr);
        }
        ASSERT_TRUE(hidden.Hide(*scene));
        EXPECT_TRUE(hidden.KeyPressed(Key::F3)) << "a setting nobody sees change";
        EXPECT_TRUE(hidden.IsActive());
        EXPECT_FALSE(hidden.KeyPressed(Key::F5)) << "a quick save goes on";
        EXPECT_TRUE(hidden.IsActive());
        for (const KeyCode key : { Key::F8, Key::F9 })
        {
            EXPECT_FALSE(hidden.KeyPressed(key)) << "the feedback form and picture mode open";
            EXPECT_FALSE(hidden.IsActive()) << "over the game as it was";
            ASSERT_TRUE(hidden.Hide(*scene));
        }
        // Picture mode shows the scene its own way, and the scene can go while it is hidden.
        hidden.SceneEnded();
        EXPECT_FALSE(hidden.IsActive());
        EXPECT_FALSE(hidden.Hide(*scene)) << "somebody else's override is not replaced";
    }

    TEST(KestrelHiddenInterface, TheKeyIsNamedOnceForTwoSeconds)
    {
        auto scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        HiddenInterface hidden;
        EXPECT_TRUE(hidden.Hint().empty());
        ASSERT_TRUE(hidden.Hide(*scene));
        hidden.Frame(*scene, 1.9f, {});
        EXPECT_NE(hidden.Hint().find("F10"), std::string_view::npos);
        hidden.Frame(*scene, 0.2f, {});
        EXPECT_TRUE(hidden.Hint().empty());
        hidden.Show();
        ASSERT_TRUE(hidden.Hide(*scene));
        EXPECT_TRUE(hidden.Hint().empty()) << "only the first time";
        hidden.Show();

        // Gone at once with the second press.
        HiddenInterface other;
        ASSERT_TRUE(other.Hide(*scene));
        EXPECT_FALSE(other.Hint().empty());
        EXPECT_TRUE(other.KeyPressed(Key::F10));
        EXPECT_TRUE(other.Hint().empty());
    }

    TEST(KestrelHiddenInterface, AFailedSaveAndAClockThatStoppedByItselfBringItBack)
    {
        auto scene = BusyResort();
        HiddenInterface hidden;
        // A failure of before is known; a save that ends well is no reason.
        ASSERT_TRUE(hidden.Hide(*scene, 3));
        hidden.Frame(*scene, kFrame, { 3, true });
        EXPECT_TRUE(hidden.IsActive());
        hidden.Frame(*scene, kFrame, { 4, false });
        EXPECT_TRUE(hidden.IsActive());
        hidden.Frame(*scene, kFrame, { 5, true });
        EXPECT_FALSE(hidden.IsActive());

        // An advance the player chose reaches its time.
        const auto advance = [&]
        {
            const auto sent = scene->GetGameState().Commands.Submit(*scene, Clock::kAdvanceToCommand, AdvanceToCommand{ Clock::Now(*scene) + 600, 0, 1 });
            ASSERT_TRUE(sent.Accepted) << sent.Reason;
            for (u32 i = 0; i < 2'000 && (i == 0 || Clock::Find(*scene)->Pacing.Advancing); ++i)
            {
                Play(*scene, 1);
                hidden.Frame(*scene, kFrame, { 5, true });
            }
            ASSERT_EQ(Clock::Find(*scene)->Pacing.LastStop.Reason, ClockStopReason::Target);
        };
        ASSERT_TRUE(hidden.Hide(*scene, 5));
        ASSERT_NO_FATAL_FAILURE(advance());
        EXPECT_TRUE(hidden.IsActive()) << "the next part of a long way starts a frame later";
        hidden.Frame(*scene, HiddenInterface::kStopSeconds, { 5, true });
        EXPECT_FALSE(hidden.IsActive());

        EXPECT_TRUE(hidden.TakeCameBack());
        EXPECT_FALSE(hidden.TakeCameBack()) << "once";

        // Hidden after it has stood there for a while: the player knows. The next stop is news again.
        hidden.Frame(*scene, HiddenInterface::kStopSeconds, { 5, true });
        ASSERT_TRUE(hidden.Hide(*scene, 5));
        hidden.Frame(*scene, 10.0f, { 5, true });
        EXPECT_TRUE(hidden.IsActive());
        ASSERT_NO_FATAL_FAILURE(advance());
        hidden.Frame(*scene, HiddenInterface::kStopSeconds, { 5, true });
        EXPECT_FALSE(hidden.IsActive());

        // It stopped a moment before the player hid the interface: they cannot have read why.
        ASSERT_NO_FATAL_FAILURE(advance());
        ASSERT_TRUE(hidden.Hide(*scene, 5));
        hidden.Frame(*scene, HiddenInterface::kStopSeconds, { 5, true });
        EXPECT_FALSE(hidden.IsActive());
    }

#if OLO_ENABLE_CSHARP_SCRIPTING
    // The start scene's real HUD and build mode, a few business days in; no GPU.
    class KestrelHiddenHud : public ::testing::Test
    {
      protected:
        static constexpr u32 kWidth = 1280, kHeight = 720; // the HUD canvas' reference: one unit is one pixel

        void SetUp() override
        {
            ASSERT_TRUE(StartScriptRuntimeOnce());
            m_Scene = PrepareGameFixtureScene(LoadDocument("cp2-first-business.json"),
                                              LoadDocument("cp2-first-business-season.json").at("configurations").at(0), 42);
            ResetWaterSystems();
            m_Scene->OnViewportResize(kWidth, kHeight);
            m_Session.emplace(*m_Scene);
            World::OpenResort(*m_Scene);
            Play(*m_Scene, 3 * 24 + 4);
            // Nothing happens by itself while a test counts what is open.
            ASSERT_TRUE(Submit(*m_Scene, 0));
            SyntheticInput::SetMousePosition({ 0.5f * kWidth, 0.5f * kHeight });
            Play(*m_Scene, 2);
        }

        void TearDown() override
        {
            SyntheticInput::Reset();
            Input::DiscardPendingKeyPresses();
            m_Hidden.Show();
            if (m_Session)
                Open(14);
            m_Session.reset();
            m_Scene.Reset();
        }

        // KestrelHud.SetVisualStage's numbers.
        void Open(i32 stage)
        {
            u64 lift = 0;
            if (const auto* site = Construction::Find(*m_Scene); site && !site->Records.IsEmpty())
                lift = site->Records[0].Id;
            ScriptClass checks("Kestrel.UI", "ThemeChecks");
            MonoMethod* prepare = checks.GetMethod("PrepareVisualStage", 3);
            ASSERT_NE(prepare, nullptr);
            i32 theme = 0;
            void* arguments[3] = { &lift, &theme, &stage };
            bool threw = false;
            (void)checks.InvokeMethod(nullptr, prepare, arguments, &threw);
            ASSERT_FALSE(threw);
            Play(*m_Scene, 4);
        }

        void Down(const KeyCode key)
        {
            SyntheticInput::SetKey(key, true);
            Input::OnKeyAction(key, true);
        }

        void Up(const KeyCode key)
        {
            SyntheticInput::SetKey(key, false);
            Input::OnKeyAction(key, false);
        }

        // As the running game gives a key: the front end first, then the scripts' next steps.
        void Press(const KeyCode key)
        {
            Down(key);
            (void)m_Hidden.KeyPressed(key);
            Play(*m_Scene, 2);
            Up(key);
            Play(*m_Scene, 2);
        }

        void Click()
        {
            SyntheticInput::SetMouseButton(Mouse::ButtonLeft, true);
            Play(*m_Scene, 2);
            SyntheticInput::SetMouseButton(Mouse::ButtonLeft, false);
            Play(*m_Scene, 2);
        }

        // The tool, panels and overlay.
        [[nodiscard]] static std::string IsOpen()
        {
            std::string said = WhatIsOpen();
            for (const std::string_view pointer : { " pointer-on-ground=True", " pointer-on-ground=False" })
            {
                if (const auto at = said.find(pointer); at != std::string::npos)
                    said.erase(at, pointer.size());
            }
            return said;
        }

        [[nodiscard]] u32 Messages()
        {
            u32 shown = 0;
            for (u32 row = 0; row < 5; ++row)
            {
                // WidgetVisibility parks what it hides far to the right.
                if (Entity entity = m_Scene->FindEntityByName(std::format("Feed Row {}", row)))
                    shown += entity.GetComponent<UIRectTransformComponent>().m_AnchoredPosition.x < 50'000.0f ? 1u : 0u;
            }
            return shown;
        }

        Ref<Scene> m_Scene;
        std::optional<SceneSession> m_Session;
        HiddenInterface m_Hidden;
    };

    TEST_F(KestrelHiddenHud, WhatWasOpenIsOpenAgainWhateverWasPressedMeanwhile)
    {
        // The build menu with a lift, a tool in hand beside messages, a map overlay with research, finance, problems.
        for (const i32 stage : { 0, 16, 1, 5, 13 })
        {
            for (const KeyCode back : { Key::F10, Key::Escape })
            {
                SCOPED_TRACE(std::format("stage {}, back with {}", stage, back == Key::F10 ? "F10" : "Esc"));
                ASSERT_NO_FATAL_FAILURE(Open(stage));
                const std::string before = IsOpen();
                ASSERT_FALSE(before.empty());
                const auto records = Construction::Find(*m_Scene)->Records.Num();
                ASSERT_TRUE(m_Hidden.Hide(*m_Scene));
                Play(*m_Scene, 2);
                for (const KeyCode key : { Key::T, Key::L, Key::D1, Key::N, Key::Backspace, Key::Enter, Key::Home })
                    Press(key);
                Click();
                Click();
                EXPECT_EQ(IsOpen(), before);

                // Held for a while, as a finger does, over the moment everything is back.
                Down(back);
                ASSERT_TRUE(m_Hidden.KeyPressed(back));
                Play(*m_Scene, 5);
                EXPECT_FALSE(Input::TakeUnconsumedTickPress(Key::Escape)) << "the pause menu would open";
                Up(back);
                Play(*m_Scene, 5);
                EXPECT_EQ(IsOpen(), before);
                EXPECT_EQ(Construction::Find(*m_Scene)->Records.Num(), records);
            }
            // The control: with everything shown Esc puts something away.
            const std::string before = IsOpen();
            Press(Key::Escape);
            EXPECT_NE(IsOpen(), before) << "stage " << stage;
        }
    }

    // A key and F10 between two steps of the simulation: whichever comes first, the key acts on nothing.
    TEST_F(KestrelHiddenHud, AKeyPressedJustBeforeTheInterfaceGoesOrComesDoesNothing)
    {
        ASSERT_NO_FATAL_FAILURE(Open(14));
        const std::string before = IsOpen();
        Down(Key::Escape);
        ASSERT_TRUE(m_Hidden.Hide(*m_Scene));
        Play(*m_Scene, 2);
        EXPECT_FALSE(Input::TakeUnconsumedTickPress(Key::Escape)) << "the pause menu would open over the hidden interface";
        Up(Key::Escape);
        Play(*m_Scene, 2);

        Down(Key::T);
        ASSERT_TRUE(m_Hidden.KeyPressed(Key::T));
        ASSERT_TRUE(m_Hidden.KeyPressed(Key::F10));
        Play(*m_Scene, 2);
        Up(Key::T);
        Play(*m_Scene, 2);
        EXPECT_EQ(IsOpen(), before);
        Press(Key::T);
        EXPECT_NE(IsOpen(), before) << "the control: T is the piste tool";
    }

    TEST_F(KestrelHiddenHud, ThePauseTheSpeedsAndTheCameraWorkOverWhereThePanelsAre)
    {
        const auto pacing = [this]() -> const KestrelClockPacing&
        { return Clock::Find(*m_Scene)->Pacing; };
        const auto* driver = StrategyCameraDriver::Find(*m_Scene);
        ASSERT_NE(driver, nullptr);
        const auto turned = [&](const f32 notches)
        {
            const f32 before = driver->GetRig().GetDistance();
            Input::OnMouseScrolled(0.0f, notches);
            Input::Update();
            Play(*m_Scene, 60);
            return std::abs(driver->GetRig().GetDistance() / before - 1.0f);
        };
        ASSERT_NO_FATAL_FAILURE(Open(5)); // finance
        Entity panel = m_Scene->FindEntityByName("Finance Panel");
        ASSERT_TRUE(panel);
        const auto& rect = panel.GetComponent<UIResolvedRectComponent>();
        SyntheticInput::SetMousePosition(rect.m_Position + 0.5f * rect.m_Size);
        Play(*m_Scene, 60);
        EXPECT_LT(turned(2.0f), 0.01f) << "the control: over an open panel the wheel is not the camera's";

        ASSERT_TRUE(m_Hidden.Hide(*m_Scene));
        Play(*m_Scene, 2);
        EXPECT_GT(turned(2.0f), 0.05f) << "nothing is there any more";
        const u32 speed = pacing().Speed;
        Press(Key::Space);
        const u32 other = pacing().Speed;
        EXPECT_NE(other, speed);
        if (other == 0)
            Press(Key::Space);
        ASSERT_GT(pacing().Speed, 0u);
        const u32 running = pacing().Speed;
        Press(Key::Equal);
        Press(Key::Equal);
        EXPECT_NE(pacing().Speed, running) << "faster";
        Press(Key::Space);
        EXPECT_EQ(pacing().Speed, 0u);
        EXPECT_TRUE(m_Hidden.IsActive());
    }

    TEST_F(KestrelHiddenHud, NoMessageRunsOutUnseen)
    {
        const auto wait = [this]
        { Play(*m_Scene, 25 * 60); }; // seconds of real time: a plain message stands for twenty
        ASSERT_NO_FATAL_FAILURE(Open(15));
        const u32 before = Messages();
        ASSERT_GE(before, 3u);
        ASSERT_TRUE(m_Hidden.Hide(*m_Scene));
        wait();
        m_Hidden.Show();
        Play(*m_Scene, 2);
        EXPECT_EQ(Messages(), before);
        wait();
        EXPECT_LT(Messages(), before) << "the control: seen for that long it goes";
    }
#endif
} // namespace Kestrel::Tests
