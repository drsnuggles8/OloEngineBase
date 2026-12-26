// OLO_TEST_LAYER: Functional

// The goals of a new game's first weeks (#2285): which step shows, that it counts what was
// built before it, that an undo sets it back, and that a save keeps it.

#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"
#include "KestrelSceneSession.h"
#include "KestrelTestSupport.h"

#include "Kestrel/Goals/KestrelGoals.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Simulation/FirstDescentLab.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Simulation/KestrelWorld.h"

#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/SceneSerializer.h"

#include <gtest/gtest.h>

#include <optional>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    using namespace ConstructionFixture;
    using Goals::Next;
    using Goals::Reached;
    using Goals::Step;

    TEST(KestrelGoals, EachStepOpensWhenTheOneBeforeItIsDone)
    {
        EXPECT_EQ(Next(Step::BuildLift, {}), Step::BuildLift);
        EXPECT_EQ(Next(Step::BuildLift, { .LiftStands = true }), Step::OpenLiftAndPiste);
        EXPECT_EQ(Next(Step::OpenLiftAndPiste, { .LiftStands = true, .PisteOpen = true }), Step::OpenLiftAndPiste) << "the lift is not open yet";
        EXPECT_EQ(Next(Step::OpenLiftAndPiste, { .LiftStands = true, .LiftOpen = true }), Step::OpenLiftAndPiste) << "no piste is open yet";
        EXPECT_EQ(Next(Step::OpenLiftAndPiste, { .LiftStands = true, .LiftOpen = true, .PisteOpen = true }), Step::TicketOffice);
        EXPECT_EQ(Next(Step::TicketOffice, { .LiftStands = true, .LiftOpen = true, .PisteOpen = true, .OfficeStands = true }), Step::SeasonStart);
        EXPECT_EQ(Next(Step::SeasonStart, { .SeasonBegan = true }), Step::FeedGuests);
        EXPECT_EQ(Next(Step::FeedGuests, { .SeasonBegan = true, .FoodInReach = true }), Step::Done);

        // What was built early counts at once, and nothing else is skipped with it.
        EXPECT_EQ(Next(Step::BuildLift, { .LiftStands = true, .LiftOpen = true, .PisteOpen = true, .OfficeStands = true }), Step::SeasonStart);
        EXPECT_EQ(Next(Step::BuildLift, { .OfficeStands = true, .SeasonBegan = true }), Step::BuildLift);

        // The lift to test is gone, so the next thing is a lift. Steps that are over stay over.
        EXPECT_EQ(Next(Step::OpenLiftAndPiste, { .PisteOpen = true }), Step::BuildLift);
        EXPECT_EQ(Next(Step::TicketOffice, {}), Step::TicketOffice);
        EXPECT_EQ(Next(Step::SeasonStart, {}), Step::SeasonStart);
        EXPECT_EQ(Next(Step::FeedGuests, {}), Step::FeedGuests);
        EXPECT_EQ(Next(Step::Done, {}), Step::Done);
    }

    namespace
    {
        Ref<Scene> StartScene()
        {
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            EXPECT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
            scene->PinGameContent();
            return scene;
        }

        Ref<Scene> NewGame(const GameNewWorldParams& params = {})
        {
            ResetWaterSystems();
            auto scene = StartScene();
            scene->PrepareNewGameWorld(params);
            GameModuleHost::GetActive()->StartWorld(*scene);
            Clock::Ensure(*scene).StepBudgetMicroseconds = 0;
            scene->OnUpdateRuntime(Timestep{ 0.0f });
            return scene;
        }

        std::optional<Step> StepOf(const Scene& scene)
        {
            const auto* goals = Goals::Find(scene);
            return goals ? std::optional(goals->Step) : std::nullopt;
        }

        // The state a load of this moment gives, in a scene of its own.
        KestrelGoalsComponent Reloaded(Scene& scene)
        {
            const auto save = SaveGameSerializer::CaptureSceneState(scene);
            auto loaded = StartScene();
            EXPECT_TRUE(SaveGameSerializer::RestoreSceneState(*loaded, save));
            loaded->OnUpdateRuntime(Timestep{ 0.0f });
            const auto* goals = Goals::Find(*loaded);
            EXPECT_NE(goals, nullptr);
            return goals ? *goals : KestrelGoalsComponent{};
        }

        C::PlacementCommand TicketOffice(const Scene& scene)
        {
            // On the ground the restaurant of the business lab takes: it is larger.
            auto command = FirstDescent::Restaurant(scene);
            const glm::vec2 at = command.Points[0];
            command = C::BuildingAt(ContentRef::FromId("kestrel.building.ticket_office"), 0, at.x, at.y);
            const auto quote = C::QuotePlacement(scene, command);
            EXPECT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
            command.QuotedCost = quote.Cost;
            command.Uses = quote.Required;
            return command;
        }
    } // namespace

    TEST(KestrelGoals, ANewGameGoesThroughThemUpToItsFirstSeason)
    {
        auto scene = NewGame();
        ASSERT_EQ(StepOf(*scene), Step::BuildLift);
        const auto* site = C::Find(*scene);
        ASSERT_NE(site, nullptr);

        ASSERT_NO_FATAL_FAILURE(Apply(*scene, LiftTool::kBuildCommand, FirstDescent::Tow(*scene)));
        const u64 lift = site->Records.Last().Id;
        EXPECT_EQ(StepOf(*scene), Step::OpenLiftAndPiste);
        EXPECT_EQ(Reloaded(*scene).Step, Step::OpenLiftAndPiste);

        // The clock stands: an undo sets the count back all the same.
        ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kUndo, C::ObjectCommand{}));
        EXPECT_EQ(StepOf(*scene), Step::BuildLift);
        ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kRedo, C::ObjectCommand{}));
        EXPECT_EQ(StepOf(*scene), Step::OpenLiftAndPiste);

        const auto built = LiftTool::FindBuilt(*scene, lift);
        ASSERT_TRUE(built);
        ASSERT_NO_FATAL_FAILURE(Apply(*scene, PisteNetwork::kBuildTrail, FirstDescent::Run(*scene, *built)));
        const u64 piste = site->Records.Last().Id;
        EXPECT_FALSE(Goals::Read(*scene).PisteOpen) << "a piste that is built and closed does not count";
        ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kOpen, C::ObjectCommand{ piste }));
        EXPECT_TRUE(Goals::Read(*scene).PisteOpen);
        ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kTest, C::ObjectCommand{ lift }));
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, Clock::Now(*scene) + site->TestDurationSeconds));
        EXPECT_FALSE(Goals::Read(*scene).LiftOpen) << "a test alone does not open the lift";
        EXPECT_EQ(StepOf(*scene), Step::OpenLiftAndPiste);

        // An office built before its step opens counts when it does; without it the step waits.
        ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kPlace, TicketOffice(*scene)));
        EXPECT_TRUE(Goals::Read(*scene).OfficeStands);
        EXPECT_EQ(StepOf(*scene), Step::OpenLiftAndPiste);
        ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kUndo, C::ObjectCommand{}));
        ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kOpen, C::ObjectCommand{ lift }));
        EXPECT_EQ(StepOf(*scene), Step::TicketOffice);
        ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kPlace, TicketOffice(*scene)));
        EXPECT_EQ(StepOf(*scene), Step::SeasonStart);
        ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kClose, C::ObjectCommand{ piste }));
        EXPECT_EQ(StepOf(*scene), Step::SeasonStart) << "a step that is over stays over";
        ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kOpen, C::ObjectCommand{ piste }));

        // Folded up is saved with the step, and neither is a rule's business.
        const auto digest = StateDigest::Compute(*scene);
        ASSERT_NO_FATAL_FAILURE(Apply(*scene, Goals::kFoldCommand, Goals::FoldCommand{ 1, 0 }));
        EXPECT_EQ(StateDigest::Compute(*scene), digest);
        const auto loaded = Reloaded(*scene);
        EXPECT_EQ(loaded.Step, Step::SeasonStart);
        EXPECT_TRUE(loaded.Folded);
        EXPECT_FALSE(Submit(*scene, Goals::kFoldCommand, Goals::FoldCommand{ 2, 0 }).Accepted);

        ASSERT_NO_FATAL_FAILURE(Apply(*scene, Clock::kAdvanceToCommand, AdvanceToCommand{ 0, ClockEventBit(ClockEventClass::SkiSeasonOpen), 0 }));
        for (u32 i = 0; i < 20'000 && Clock::Find(*scene)->Pacing.Advancing; ++i)
            scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
        EXPECT_EQ(StepOf(*scene), Step::FeedGuests);

        // A restaurant counts once it is open and guests get to it: the piste needs its snow.
        ASSERT_NO_FATAL_FAILURE(CoverWithSnow(*scene));
        ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kPlace, FirstDescent::Restaurant(*scene)));
        const u64 kitchen = site->Records.Last().Id;
        EXPECT_EQ(StepOf(*scene), Step::FeedGuests) << "built and closed";
        ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kTest, C::ObjectCommand{ kitchen }));
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, (Clock::Now(*scene) + site->TestDurationSeconds + 59) / 60 * 60));
        EXPECT_EQ(StepOf(*scene), Step::FeedGuests) << "tested and not open";
        // Closed for the weather before it opens, so that the goal is not reached before the check.
        ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kSetClosures, C::ClosuresCommand{ kitchen, C::Weather }));
        ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kOpen, C::ObjectCommand{ kitchen }));
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, (Clock::Now(*scene) / 3'600 + 2) * 3'600));
        EXPECT_FALSE(Goals::HasFoodInReach(*scene)) << "open, and closed for the weather: nobody eats there";
        EXPECT_EQ(StepOf(*scene), Step::FeedGuests);
        ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kSetClosures, C::ClosuresCommand{ kitchen, 0 }));
        scene->OnUpdateRuntime(Timestep{ 0.0f });
        EXPECT_TRUE(Goals::HasFoodInReach(*scene));
        EXPECT_EQ(StepOf(*scene), Step::Done);
        EXPECT_FALSE(Submit(*scene, Goals::kFoldCommand, Goals::FoldCommand{ 0, 0 }).Accepted) << "there is nothing left to show";
    }

    TEST(KestrelGoals, AWorldThatBeginsInItsSeasonHasNone)
    {
        auto scene = NewGame(BareJanuary());
        EXPECT_EQ(StepOf(*scene), Step::Done);
    }

#if OLO_ENABLE_CSHARP_SCRIPTING
    // The HUD's side of it: the words, no text about the first steps, and the title that folds
    // the list up through its command.
    TEST(KestrelGoals, TheHudShowsTheStepAndItsTitleFoldsTheListUp)
    {
        ASSERT_TRUE(StartScriptRuntimeOnce());
        ResetWaterSystems();
        auto scene = StartScene();
        scene->PrepareNewGameWorld({});
        scene->OnViewportResize(1280, 720);
        const SceneSession session(*scene);
        const auto frames = [&](u32 count)
        {
            for (u32 i = 0; i < count; ++i)
                scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
        };
        // WidgetVisibility parks what it hides far to the right.
        const auto shown = [&](const char* name)
        { return scene->FindEntityByName(name).GetComponent<UIRectTransformComponent>().m_AnchoredPosition.x < 50'000.0f; };
        const auto words = [&](const char* name)
        { return scene->FindEntityByName(name).GetComponent<UITextComponent>().m_Text; };
        const auto click = [&]()
        {
            auto& button = scene->FindEntityByName("Goals Button").GetComponent<UIButtonComponent>();
            for (const auto state : { UIButtonState::Pressed, UIButtonState::Hovered, UIButtonState::Normal })
            {
                button.m_State = state;
                frames(1);
            }
            frames(3);
        };

        frames(10);
        ASSERT_TRUE(shown("HUD Goals"));
        EXPECT_EQ(words("Goal Text 0"), "Build a lift");
        EXPECT_EQ(words("Goal Count 0"), "0/1");
        EXPECT_TRUE(shown("Goal Text 0"));
        EXPECT_FALSE(shown("Goal Text 1")) << "a new game shows one goal and nothing else";
        EXPECT_FALSE(shown("Feed Row 0")) << "and no text about its first steps";

        click();
        EXPECT_TRUE(Goals::Find(*scene)->Folded);
        EXPECT_TRUE(shown("HUD Goals")) << "the title stays, to show them again";
        EXPECT_FALSE(shown("Goal Text 0"));
        EXPECT_EQ(words("Goals Share"), "0/1");
        click();
        EXPECT_FALSE(Goals::Find(*scene)->Folded);
        EXPECT_TRUE(shown("Goal Text 0"));

        ASSERT_NO_FATAL_FAILURE(Apply(*scene, LiftTool::kBuildCommand, FirstDescent::Tow(*scene)));
        frames(3);
        EXPECT_EQ(words("Goal Text 0"), "Build a piste and open it");
        EXPECT_EQ(words("Goal Text 1"), "Test the lift and open it");
        EXPECT_TRUE(shown("Goal Text 1"));
    }
#endif
} // namespace Kestrel::Tests
