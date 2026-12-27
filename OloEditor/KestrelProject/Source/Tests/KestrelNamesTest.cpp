// OLO_TEST_LAYER: Functional

// The player's names for lifts, pistes and buildings (#2286): that a new one stands wherever
// the old one did and changes nothing else, that undo, redo and a save keep up with it, and
// that no shortcut of the game reacts while one is typed.

#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"
#include "KestrelSceneSession.h"
#include "KestrelTestSupport.h"

#include "Kestrel/Construction/KestrelTrailLine.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Names/KestrelNames.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Playtest/HiddenInterface.h"
#include "Kestrel/Presentation/KestrelOverlays.h"
#include "Kestrel/Presentation/Problems.h"
#include "Kestrel/Signs/SignLayout.h"
#include "Kestrel/Simulation/FirstDescentLab.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"

#include "OloEngine/Core/Input.h"
#include "OloEngine/Core/SyntheticInput.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Serialization/Archive.h"

#if OLO_ENABLE_CSHARP_SCRIPTING
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#endif

#include <gtest/gtest.h>

#include <algorithm>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    using namespace ConstructionFixture;

    namespace
    {
        Ref<Scene> StartScene()
        {
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            EXPECT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
            // Enough for a lift, a piste and a restaurant, whatever they cost: these tests are about names.
            for (const auto entity : scene->GetAllEntitiesWith<KestrelConstructionComponent>())
                Entity{ entity, scene.Raw() }.GetComponent<KestrelConstructionComponent>().OpeningCapital = 100'000;
            scene->PinGameContent();
            return scene;
        }

        Names::RenameCommand Rename(u64 record, std::string_view name)
        {
            Names::RenameCommand command;
            command.Record = record;
            std::ranges::copy(name.substr(0, command.Name.size()), command.Name.begin());
            return command;
        }

        // A lift, its piste and a restaurant, in the start scene without its scripts.
        class KestrelNames : public ::testing::Test
        {
          protected:
            void SetUp() override
            {
                ResetWaterSystems();
                m_Scene = StartScene();
                m_Scene->PrepareNewGameWorld({});
                GameModuleHost::GetActive()->StartWorld(*m_Scene);
                Clock::Ensure(*m_Scene).StepBudgetMicroseconds = 0;
                m_Scene->OnUpdateRuntime(Timestep{ 0.0f });
                ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, LiftTool::kBuildCommand, FirstDescent::Tow(*m_Scene)));
                m_Lift = Last();
                const auto built = LiftTool::FindBuilt(*m_Scene, m_Lift);
                ASSERT_TRUE(built);
                ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, PisteNetwork::kBuildTrail, FirstDescent::Run(*m_Scene, *built)));
                m_Piste = Last();
                ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kPlace, FirstDescent::Restaurant(*m_Scene)));
                m_Kitchen = Last();
            }

            [[nodiscard]] u64 Last() const
            {
                return C::Find(*m_Scene)->Records.Last().Id;
            }

            [[nodiscard]] bool Stands(u64 record) const
            {
                return C::QueryAvailability(*m_Scene, record).has_value();
            }

            // What Ctrl+Z and Ctrl+Y send (StrategyBuildMode.UndoStep and RedoStep).
            void Undo(u64 selected = 0)
            {
                if (const u64 renamed = Names::NextUndo(*m_Scene, selected))
                    Apply(*m_Scene, Names::kUndoCommand, Names::HistoryCommand{ renamed });
                else
                    Apply(*m_Scene, C::kUndo, C::ObjectCommand{ selected });
            }

            void Redo()
            {
                if (const u64 renamed = Names::NextRedo(*m_Scene))
                    Apply(*m_Scene, Names::kRedoCommand, Names::HistoryCommand{ renamed });
                else
                    Apply(*m_Scene, C::kRedo, C::ObjectCommand{});
            }

            // The piste drawn again, a little wider, as its sketch sends it.
            [[nodiscard]] PisteNetwork::TrailCommand EditedRun(std::string_view name) const
            {
                PisteNetwork::TrailCommand command;
                const auto& record = *std::ranges::find(C::Find(*m_Scene)->Records, m_Piste, &C::Record::Id);
                command.Edit = m_Piste;
                command.Work = ContentRef::FromId(record.Definition.ToView());
                command.Advertised = ContentRef::FromId(record.Trail.Advertised.ToView());
                command.From = record.Trail.From;
                command.To = record.Trail.To;
                command.Flags = C::IsSmoothTrail(record) ? PisteNetwork::kSmoothTrail : 0u;
                command.Count = static_cast<u32>(record.Shape.Points.Num());
                for (i32 i = 0; i < record.Shape.Points.Num(); ++i)
                {
                    const glm::dvec2 centimetres = glm::round(glm::dvec2(record.Shape.Points[i]) * 100.0);
                    command.Points[static_cast<sizet>(i)] = { static_cast<i32>(centimetres.x), static_cast<i32>(centimetres.y) };
                    command.WidthsCm[static_cast<sizet>(i)] = record.Trail.WidthsCm[i] + 100;
                }
                std::ranges::copy(name, command.Name.begin());
                const auto quote = C::GetTrailPreview(*m_Scene, command);
                EXPECT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
                command.QuotedCost = quote.Cost;
                command.TerrainSource = quote.Required.TerrainSource;
                command.ForestSource = quote.Required.ForestSource;
                return command;
            }

            Ref<Scene> m_Scene;
            u64 m_Lift = 0, m_Piste = 0, m_Kitchen = 0;
        };

        bool Says(const TArray<Problems::Problem>& problems, std::string_view words)
        {
            return std::ranges::any_of(problems, [&](const auto& problem)
                                       { return problem.What.ToView().contains(words); });
        }

        std::vector<std::string> BoardsAndMarkers(const Scene& scene)
        {
            std::vector<std::string> words;
            Signs::Layout signs;
            EXPECT_TRUE(Signs::BuildLayout(scene, signs));
            for (const auto& post : signs.Posts)
            {
                for (const auto& board : post.Boards)
                    words.push_back(board.Text.ToStdString());
            }
            for (const auto& marker : signs.Markers)
                words.push_back(marker.Name.ToStdString());
            return words;
        }
    } // namespace

    TEST_F(KestrelNames, ANewNameStandsWhereTheOldOneDidAndChangesNothingElse)
    {
        const std::string lift = std::format("Lift #{}", m_Lift);
        EXPECT_EQ(Names::Of(*m_Scene, m_Lift), lift);
        EXPECT_EQ(Names::Of(*m_Scene, m_Piste), "Larch Meadow");
        const std::string kitchen = Names::Of(*m_Scene, m_Kitchen);
        ASSERT_FALSE(kitchen.empty());
        ASSERT_TRUE(Says(Problems::About(*m_Scene, m_Lift), lift)) << "a lift that is not open yet";
        const auto signs = Signs::SourceKey(*m_Scene);
        const auto grades = Overlays::Revision(*m_Scene, Overlays::Kind::RunDifficulty);
        const auto digest = StateDigest::Compute(*m_Scene);

        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Names::kRenameCommand, Rename(m_Lift, "Bärenlift Süd")));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Names::kRenameCommand, Rename(m_Piste, "Großer Bär")));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Names::kRenameCommand, Rename(m_Kitchen, "Zur schönen Aussicht")));

        EXPECT_EQ(StateDigest::Compute(*m_Scene), digest) << "a name is only a label";
        EXPECT_NE(Signs::SourceKey(*m_Scene), signs) << "the signs are painted again";
        EXPECT_NE(Overlays::Revision(*m_Scene, Overlays::Kind::RunDifficulty), grades) << "and the map's notes written again";
        EXPECT_EQ(Names::Of(*m_Scene, m_Kitchen), "Zur schönen Aussicht");
        EXPECT_TRUE(Says(Problems::About(*m_Scene, m_Lift), "Bärenlift Süd"));
        EXPECT_TRUE(Says(Problems::Collect(*m_Scene), "Bärenlift Süd"));
        EXPECT_FALSE(Says(Problems::Collect(*m_Scene), lift));
        EXPECT_FALSE(Says(Problems::Collect(*m_Scene), "Larch Meadow"));
        const auto words = BoardsAndMarkers(*m_Scene);
        EXPECT_TRUE(std::ranges::contains(words, "Großer Bär"));
        EXPECT_FALSE(std::ranges::contains(words, "Larch Meadow"));
        EXPECT_FALSE(std::ranges::contains(words, lift));

        // The game's own name typed again is its own name again.
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Names::kRenameCommand, Rename(m_Lift, lift)));
        EXPECT_TRUE(Names::GivenTo(*m_Scene, m_Lift).empty());
        EXPECT_EQ(Names::Of(*m_Scene, m_Lift), lift);
    }

    TEST_F(KestrelNames, OnlySomethingToReadIsAName)
    {
        const auto refused = [&](u64 record, std::string_view name)
        {
            const auto receipt = Submit(*m_Scene, Names::kRenameCommand, Rename(record, name));
            EXPECT_FALSE(receipt.Accepted) << name;
            EXPECT_FALSE(receipt.Reason.empty());
        };
        refused(m_Lift, "");
        refused(m_Lift, "   ");
        refused(m_Lift, "two\nlines");
        refused(m_Lift, "\xC3");                                // half of an umlaut
        refused(m_Lift, "\xED\xA0\x80");                        // half of a surrogate pair
        refused(m_Lift, std::string(Names::kNameStorage, 'x')); // no room for its end
        refused(m_Lift, std::string(Names::kMaxLetters + 1, 'x'));
        refused(m_Lift, std::format("Lift #{}", m_Lift));
        refused(0, "Nothing");
        refused(m_Kitchen + 1, "Not built yet");
        EXPECT_EQ(Names::Revision(*m_Scene), 0u);
        // Letters are counted, not bytes.
        std::string longest;
        for (u32 i = 0; i < Names::kMaxLetters; ++i)
            longest += "ü";
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Names::kRenameCommand, Rename(m_Lift, longest)));
        EXPECT_EQ(Names::Of(*m_Scene, m_Lift), longest);
    }

    // Found in review: built again after its name was given, then opened, it cannot be undone any more. Its name can.
    TEST_F(KestrelNames, AnOpenedBuildingGivesItsNameBack)
    {
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Names::kRenameCommand, Rename(m_Kitchen, "Kitchen")));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kUndo, C::ObjectCommand{ m_Kitchen }));
        ASSERT_NO_FATAL_FAILURE(Redo());
        EXPECT_EQ(Names::NextUndo(*m_Scene, m_Kitchen), 0u) << "building it again is the newer step";
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kTest, C::ObjectCommand{ m_Kitchen }));
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*m_Scene, Clock::Now(*m_Scene) + C::Find(*m_Scene)->TestDurationSeconds));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kOpen, C::ObjectCommand{ m_Kitchen }));
        EXPECT_EQ(Names::NextUndo(*m_Scene, m_Kitchen), m_Kitchen);
        ASSERT_NO_FATAL_FAILURE(Undo(m_Kitchen));
        EXPECT_TRUE(Names::GivenTo(*m_Scene, m_Kitchen).empty());
        EXPECT_TRUE(Stands(m_Kitchen));
    }

    TEST_F(KestrelNames, UndoTakesTheNewestStepWhicheverItWas)
    {
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Names::kRenameCommand, Rename(m_Lift, "First")));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Names::kRenameCommand, Rename(m_Lift, "Second")));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Names::kRenameCommand, Rename(m_Kitchen, "Kitchen")));
        ASSERT_NO_FATAL_FAILURE(Undo());
        EXPECT_TRUE(Names::GivenTo(*m_Scene, m_Kitchen).empty());
        EXPECT_TRUE(Stands(m_Kitchen)) << "the name goes, not the building";
        ASSERT_NO_FATAL_FAILURE(Redo());
        EXPECT_EQ(Names::Of(*m_Scene, m_Kitchen), "Kitchen");

        // With the lift selected, its own steps go back, whatever was done elsewhere since.
        ASSERT_NO_FATAL_FAILURE(Undo(m_Lift));
        EXPECT_EQ(Names::Of(*m_Scene, m_Lift), "First");
        ASSERT_NO_FATAL_FAILURE(Undo(m_Lift));
        EXPECT_EQ(Names::Of(*m_Scene, m_Lift), std::format("Lift #{}", m_Lift));
        EXPECT_EQ(Names::NextUndo(*m_Scene, m_Lift), 0u);
        ASSERT_NO_FATAL_FAILURE(Redo());
        ASSERT_NO_FATAL_FAILURE(Redo());
        EXPECT_EQ(Names::Of(*m_Scene, m_Lift), "Second");

        // The names go back first, then the building they came after. It comes back before they do.
        ASSERT_NO_FATAL_FAILURE(Undo(m_Kitchen));
        ASSERT_NO_FATAL_FAILURE(Undo());
        ASSERT_NO_FATAL_FAILURE(Undo());
        EXPECT_TRUE(Stands(m_Kitchen));
        ASSERT_NO_FATAL_FAILURE(Undo());
        EXPECT_FALSE(Stands(m_Kitchen));
        ASSERT_NO_FATAL_FAILURE(Redo());
        EXPECT_TRUE(Stands(m_Kitchen));
        EXPECT_TRUE(Names::GivenTo(*m_Scene, m_Lift).empty());
        ASSERT_NO_FATAL_FAILURE(Redo());
        EXPECT_EQ(Names::Of(*m_Scene, m_Lift), "First");

        // What was built after a name goes before it, and with it what could have come back.
        ASSERT_NO_FATAL_FAILURE(Undo());
        ASSERT_NE(Names::NextRedo(*m_Scene), 0u);
        ASSERT_NO_FATAL_FAILURE(Undo());
        ASSERT_FALSE(Stands(m_Kitchen));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Names::kRenameCommand, Rename(m_Lift, "Third")));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kPlace, FirstDescent::Restaurant(*m_Scene)));
        const u64 second = Last();
        EXPECT_NE(second, m_Kitchen);
        EXPECT_EQ(Names::NextRedo(*m_Scene), 0u);
        EXPECT_EQ(Names::NextUndo(*m_Scene), 0u) << "the restaurant is newer";
        ASSERT_NO_FATAL_FAILURE(Undo());
        EXPECT_FALSE(Stands(second));
        EXPECT_EQ(Names::NextUndo(*m_Scene), m_Lift);
        ASSERT_NO_FATAL_FAILURE(Undo());
        EXPECT_TRUE(Names::GivenTo(*m_Scene, m_Lift).empty());
        EXPECT_TRUE(Stands(m_Lift));
    }

    // Found in review: an entry that leaves the site's stack and comes back is the newest again.
    TEST_F(KestrelNames, WhatTheSiteDoesAgainIsNewerThanAName)
    {
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Names::kRenameCommand, Rename(m_Lift, "Alpha")));
        ASSERT_NO_FATAL_FAILURE(Undo(m_Kitchen));
        ASSERT_FALSE(Stands(m_Kitchen));
        ASSERT_NO_FATAL_FAILURE(Redo());
        ASSERT_TRUE(Stands(m_Kitchen));
        EXPECT_EQ(Names::NextUndo(*m_Scene), 0u) << "the restaurant came back after the name";
        ASSERT_NO_FATAL_FAILURE(Undo());
        EXPECT_FALSE(Stands(m_Kitchen));
        EXPECT_EQ(Names::NextUndo(*m_Scene), m_Lift);

        // What leaves the site's history in between does not change the order: the restaurant came back
        // after the piste's name, and the lift is gone from the list once it opens.
        ASSERT_NO_FATAL_FAILURE(Redo());
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Names::kRenameCommand, Rename(m_Piste, "Beta")));
        ASSERT_NO_FATAL_FAILURE(Undo(m_Kitchen));
        ASSERT_NO_FATAL_FAILURE(Redo());
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kOpen, C::ObjectCommand{ m_Piste }));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kDemolish, C::ObjectCommand{ m_Piste }));
        ASSERT_TRUE(Stands(m_Kitchen));
        EXPECT_EQ(Names::NextUndo(*m_Scene), 0u);
        ASSERT_NO_FATAL_FAILURE(Undo());
        EXPECT_FALSE(Stands(m_Kitchen));
        EXPECT_EQ(Names::NextUndo(*m_Scene), m_Lift) << "the demolished piste's name is no step any more";

        // A name taken back does not return after something else was changed.
        ASSERT_NO_FATAL_FAILURE(Undo());
        ASSERT_EQ(Names::NextRedo(*m_Scene), m_Lift);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kPlace, FirstDescent::Restaurant(*m_Scene)));
        EXPECT_EQ(Names::NextRedo(*m_Scene), 0u);
    }

    TEST_F(KestrelNames, ARenamedPisteKeepsItsNameWhenItIsEdited)
    {
        const auto trailName = [&]()
        { return C::Find(*m_Scene)->Records[1].Trail.Name.ToStdString(); };
        ASSERT_EQ(C::Find(*m_Scene)->Records[1].Id, m_Piste);
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Names::kRenameCommand, Rename(m_Piste, "Bärenpiste")));

        // The sketch opens with the name the player sees, and sends it back.
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, PisteNetwork::kBuildTrail, EditedRun("Bärenpiste")));
        EXPECT_EQ(Names::Of(*m_Scene, m_Piste), "Bärenpiste");
        EXPECT_EQ(trailName(), "Larch Meadow") << "the piste is built as it would be without the label";

        // F2 in the sketch is another way to name it.
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, PisteNetwork::kBuildTrail, EditedRun("Sonnenhang")));
        EXPECT_EQ(Names::Of(*m_Scene, m_Piste), "Sonnenhang");
        EXPECT_EQ(trailName(), "Sonnenhang");
        EXPECT_EQ(Names::NextUndo(*m_Scene, m_Piste), 0u);
    }

    TEST_F(KestrelNames, ASaveKeepsTheNamesAndTheirSteps)
    {
        const auto loaded = [](const std::vector<u8>& save)
        {
            auto scene = StartScene();
            EXPECT_TRUE(SaveGameSerializer::RestoreSceneState(*scene, save));
            scene->OnUpdateRuntime(Timestep{ 0.0f });
            return scene;
        };
        // One without any: everything has the game's own name.
        const auto without = loaded(SaveGameSerializer::CaptureSceneState(*m_Scene));
        EXPECT_EQ(Names::Of(*without, m_Lift), std::format("Lift #{}", m_Lift));
        EXPECT_EQ(Names::Of(*without, m_Piste), "Larch Meadow");

        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Names::kRenameCommand, Rename(m_Lift, "Älplerlift")));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Names::kRenameCommand, Rename(m_Piste, "Großer Bär")));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Names::kRenameCommand, Rename(m_Kitchen, "Stüberl")));
        ASSERT_NO_FATAL_FAILURE(Undo());
        Ref<Scene> kept = m_Scene;
        Scene& original = *kept;
        m_Scene = loaded(SaveGameSerializer::CaptureSceneState(original));
        EXPECT_EQ(StateDigest::Compute(*m_Scene), StateDigest::Compute(original));
        EXPECT_EQ(Names::Of(*m_Scene, m_Lift), "Älplerlift");
        EXPECT_EQ(Names::Of(*m_Scene, m_Piste), "Großer Bär");
        EXPECT_NE(Names::Revision(*m_Scene), 0u);
        ASSERT_NO_FATAL_FAILURE(Redo());
        EXPECT_EQ(Names::Of(*m_Scene, m_Kitchen), "Stüberl");
        ASSERT_NO_FATAL_FAILURE(Undo());
        ASSERT_NO_FATAL_FAILURE(Undo());
        EXPECT_EQ(Names::Of(*m_Scene, m_Piste), "Larch Meadow");
    }

    TEST(KestrelNamesSave, ADamagedListIsRefused)
    {
        const auto& components = GameModuleHost::GetActiveComponents();
        const auto info = std::ranges::find(components, "KestrelNamesComponent", &GameComponentInfo::Name);
        ASSERT_NE(info, components.end());
        const auto reads = [&](KestrelNamesComponent names)
        {
            std::vector<u8> bytes;
            FMemoryWriter writer(bytes);
            writer.ArIsSaveGame = true;
            info->SerializeSaveGame(writer, &names);
            KestrelNamesComponent read;
            FMemoryReader reader(bytes);
            reader.ArIsSaveGame = true;
            info->SerializeSaveGame(reader, &read);
            return !reader.IsError() && read.Given.Num() == names.Given.Num() && read.Undo.Num() == names.Undo.Num();
        };
        KestrelNamesComponent names;
        names.Given.Add({ 3, "Älpler" });
        names.Given.Add({ 5, "Bär" });
        names.Undo.Add({ 3, "", "Älpler", 1 });
        EXPECT_TRUE(reads(names));
        auto unordered = names;
        unordered.Given[1].Record = 3;
        EXPECT_FALSE(reads(unordered));
        auto broken = names;
        broken.Given[0].Name = "\xC3";
        EXPECT_FALSE(reads(broken));
        auto empty = names;
        empty.Given[0].Name = "";
        EXPECT_FALSE(reads(empty));
    }

#if OLO_ENABLE_CSHARP_SCRIPTING
    // The panel of a running game: the title takes the keyboard, and nothing else hears it.
    class KestrelNamesHud : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            ASSERT_TRUE(StartScriptRuntimeOnce());
            ResetWaterSystems();
            m_Scene = StartScene();
            m_Scene->PrepareNewGameWorld({});
            m_Scene->OnViewportResize(1280, 720);
            m_Session.emplace(*m_Scene);
            Input::Update();
            Input::EndScriptTick();
            Frames(5);
            ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, LiftTool::kBuildCommand, FirstDescent::Tow(*m_Scene)));
            m_Lift = C::Find(*m_Scene)->Records.Last().Id;
            const auto built = LiftTool::FindBuilt(*m_Scene, m_Lift);
            ASSERT_TRUE(built);
            ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, PisteNetwork::kBuildTrail, FirstDescent::Run(*m_Scene, *built)));
            m_Piste = C::Find(*m_Scene)->Records.Last().Id;
            ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, C::kPlace, FirstDescent::Restaurant(*m_Scene)));
            m_Kitchen = C::Find(*m_Scene)->Records.Last().Id;
            Frames(3);
        }

        void TearDown() override
        {
            if (m_Session)
                Select(0, 0, 14);
            m_Session.reset();
            m_Scene.Reset();
            SyntheticInput::Reset();
            Input::DiscardPendingKeyPresses();
        }

        void Frames(u32 count)
        {
            for (u32 i = 0; i < count; ++i)
                m_Scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
        }

        void Select(u64 record, i32 theme, i32 stage = 4)
        {
            ScriptClass checks("Kestrel.UI", "ThemeChecks");
            MonoMethod* prepare = checks.GetMethod("PrepareVisualStage", 3);
            ASSERT_NE(prepare, nullptr);
            void* args[3] = { &record, &theme, &stage };
            bool threw = false;
            (void)checks.InvokeMethod(nullptr, prepare, args, &threw);
            ASSERT_FALSE(threw);
            Frames(3);
        }

        void Click(const char* name)
        {
            for (const auto state : { UIButtonState::Pressed, UIButtonState::Hovered, UIButtonState::Normal })
            {
                m_Scene->FindEntityByName(name).GetComponent<UIButtonComponent>().m_State = state;
                Frames(1);
            }
        }

        // A key as the window reports it, with the letter it types; one frame each.
        void Tap(KeyCode key, u32 letter = 0)
        {
            SyntheticInput::SetKey(key, true);
            Input::OnKeyAction(key, true);
            if (letter != 0)
                Input::OnCharTyped(letter);
            Input::Update();
            Frames(1);
            SyntheticInput::SetKey(key, false);
            Input::OnKeyAction(key, false);
            Input::Update();
            Frames(1);
        }

        void Type(std::u32string_view text)
        {
            for (const char32_t letter : text)
                Input::OnCharTyped(static_cast<u32>(letter));
            Frames(1);
        }

        [[nodiscard]] std::string Title() const
        {
            return m_Scene->FindEntityByName("Lift Title").GetComponent<UITextComponent>().m_Text;
        }

        [[nodiscard]] bool Shown(const char* name) const
        {
            return m_Scene->FindEntityByName(name).GetComponent<UIRectTransformComponent>().m_AnchoredPosition.x < 50'000.0f;
        }

        Ref<Scene> m_Scene;
        std::optional<SceneSession> m_Session;
        u64 m_Lift = 0, m_Piste = 0, m_Kitchen = 0;
    };

    TEST_F(KestrelNamesHud, EveryPanelTakesANameInAllFourLooks)
    {
        for (i32 theme = 0; theme < 4; ++theme)
        {
            for (const u64 thing : { m_Lift, m_Piste, m_Kitchen })
            {
                SCOPED_TRACE(std::format("theme {}, record {}", theme, thing));
                ASSERT_NO_FATAL_FAILURE(Select(thing, theme));
                const std::string old = Names::Of(*m_Scene, thing);
                EXPECT_EQ(Title(), old);
                ASSERT_TRUE(Shown("Lift Rename"));
                EXPECT_TRUE(Shown("Lift Rename Icon"));

                Click("Lift Rename");
                EXPECT_FALSE(Shown("Lift Rename Icon"));
                EXPECT_EQ(Title(), old) << "the old name stands there until something is typed";
                Type(U"Bär ");
                EXPECT_EQ(Title(), "Bär _");
                Type(U"7");
                Input::OnKeyAction(Key::Enter, true);
                Input::OnKeyAction(Key::Enter, false);
                Frames(1);
                EXPECT_EQ(Title(), "Bär 7") << "at once";
                Frames(3);
                EXPECT_EQ(Names::Of(*m_Scene, thing), "Bär 7");
                EXPECT_EQ(Title(), "Bär 7");

                // Nothing typed, and only spaces: the old name.
                for (const std::u32string_view typed : { std::u32string_view{}, std::u32string_view(U"   ") })
                {
                    Click("Lift Rename");
                    Type(typed);
                    Tap(Key::Enter);
                    Frames(2);
                    EXPECT_EQ(Names::Of(*m_Scene, thing), "Bär 7");
                }

                Click("Undo Button");
                Frames(3);
                EXPECT_EQ(Names::Of(*m_Scene, thing), old);
                EXPECT_EQ(Title(), old);
            }
        }
    }

    TEST_F(KestrelNamesHud, NoShortcutReactsWhileANameIsTyped)
    {
        ASSERT_NO_FATAL_FAILURE(Select(m_Lift, 0));
        const u32 speed = Clock::Ensure(*m_Scene).Pacing.Speed;
        const auto digest = StateDigest::Compute(*m_Scene);
        const auto camera = m_Scene->GetPrimaryCameraEntity().GetComponent<TransformComponent>().Translation;
        Click("Lift Rename");
        Tap(Key::D1, '1');
        Tap(Key::T, 't');
        Tap(Key::L, 'l');
        Tap(Key::N, 'n');
        Tap(Key::W, 'w');
        Tap(Key::Space, ' ');
        Tap(Key::Minus, '-');
        Tap(Key::Equal, '=');
        EXPECT_EQ(Title(), "1tlnw -=_");
        EXPECT_EQ(Clock::Ensure(*m_Scene).Pacing.Speed, speed);
        EXPECT_FALSE(Shown("Build Readout")) << "no build tool";
        EXPECT_EQ(StateDigest::Compute(*m_Scene), digest);
        EXPECT_EQ(m_Scene->GetPrimaryCameraEntity().GetComponent<TransformComponent>().Translation, camera);

        // Esc keeps the old name and the panel, and the pause menu does not hear it either.
        Input::OnKeyAction(Key::Escape, true);
        Input::OnKeyAction(Key::Escape, false);
        Input::Update();
        Frames(1);
        EXPECT_FALSE(Input::TakeUnconsumedTickPress(Key::Escape));
        Frames(3);
        EXPECT_EQ(Title(), std::format("Lift #{}", m_Lift));
        EXPECT_TRUE(Shown("Lift Panel"));
        EXPECT_EQ(Names::Revision(*m_Scene), 0u);

        // Afterwards the keys are the game's again: Space changes the speed.
        Tap(Key::Space, ' ');
        Frames(3);
        EXPECT_NE(Clock::Ensure(*m_Scene).Pacing.Speed, speed);
        Tap(Key::Escape);
        Frames(2);
        EXPECT_FALSE(Shown("Lift Panel"));
    }

    // While nothing is drawn over the mountain (#2347) nobody sees what they would type.
    TEST_F(KestrelNamesHud, AHalfTypedNameWaitsWhileTheInterfaceIsHidden)
    {
        ASSERT_NO_FATAL_FAILURE(Select(m_Lift, 0));
        const u32 speed = Clock::Ensure(*m_Scene).Pacing.Speed;
        HiddenInterface hidden;
        for (const KeyCode back : { Key::F10, Key::Escape })
        {
            SCOPED_TRACE(back == Key::F10 ? "back with F10" : "back with Esc");
            Click("Lift Rename");
            Type(U"Gams");
            ASSERT_EQ(Title(), "Gams_");
            ASSERT_TRUE(hidden.Hide(*m_Scene));
            Frames(2);

            // Letters, a finished name, a name given up and a click: the field hears none of it.
            const auto press = [&](KeyCode key, u32 letter = 0)
            {
                (void)hidden.KeyPressed(key);
                Tap(key, letter);
            };
            press(Key::T, 't');
            press(Key::Backspace);
            press(Key::Enter);
            Input::OnCharTyped('y');
            Frames(2);
            SyntheticInput::SetMouseButton(Mouse::ButtonLeft, true);
            Frames(2);
            EXPECT_EQ(Names::Revision(*m_Scene), 0u);
            // The clock's keys are the game's meanwhile.
            press(Key::Space, ' ');
            EXPECT_NE(Clock::Ensure(*m_Scene).Pacing.Speed, speed);
            press(Key::Space, ' ');

            // A last letter in the same step as the return, with the mouse button still down.
            Input::OnCharTyped('z');
            Input::OnKeyAction(Key::Enter, true);
            Input::OnKeyAction(back, true);
            ASSERT_TRUE(hidden.KeyPressed(back));
            Frames(3);
            Input::OnKeyAction(back, false);
            Input::OnKeyAction(Key::Enter, false);
            Frames(2);
            EXPECT_EQ(Names::Revision(*m_Scene), 0u) << "nothing half typed is kept by itself";
            EXPECT_EQ(Title(), "Gams_") << "it stands there as it was";
            SyntheticInput::SetMouseButton(Mouse::ButtonLeft, false);
            Frames(2);

            // A button that goes down just before the return, in the same step, is no click beside the field either.
            ASSERT_TRUE(hidden.Hide(*m_Scene));
            Frames(2);
            SyntheticInput::SetMouseButton(Mouse::ButtonLeft, true);
            hidden.Show();
            Frames(3);
            EXPECT_EQ(Title(), "Gams_");
            SyntheticInput::SetMouseButton(Mouse::ButtonLeft, false);
            Frames(2);

            // The keyboard is the field's again, and Esc gives up the name as ever.
            Type(U"e");
            EXPECT_EQ(Title(), "Gamse_");
            Tap(Key::Escape);
            Frames(2);
            EXPECT_EQ(Title(), std::format("Lift #{}", m_Lift));
            EXPECT_TRUE(Shown("Lift Panel"));
            EXPECT_EQ(Names::Revision(*m_Scene), 0u);
        }

        // Without a field open, the name takes no click while it is hidden.
        ASSERT_TRUE(hidden.Hide(*m_Scene));
        Click("Lift Rename");
        hidden.Show();
        Frames(2);
        EXPECT_EQ(Title(), std::format("Lift #{}", m_Lift));
        EXPECT_TRUE(Shown("Lift Rename Icon"));
    }

    // Found in review: the row on the screen kept the old name until another message came or one went.
    TEST_F(KestrelNamesHud, AMessageOnTheScreenFollowsTheNewName)
    {
        const auto says = [this](const std::string& words)
        {
            for (u32 row = 0; row < 5; ++row)
            {
                if (Shown(std::format("Feed Row {}", row).c_str()) &&
                    m_Scene->FindEntityByName(std::format("Feed Text {}", row)).GetComponent<UITextComponent>().m_Text.contains(words))
                    return true;
            }
            return false;
        };
        const std::string old = Names::Of(*m_Scene, m_Kitchen);
        ASSERT_TRUE(says(old + " built"));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Names::kRenameCommand, Rename(m_Kitchen, "St. Bernhard")));
        Frames(3);
        EXPECT_TRUE(says("St. Bernhard built"));
        EXPECT_FALSE(says(old));
        ASSERT_NO_FATAL_FAILURE(Apply(*m_Scene, Names::kUndoCommand, Names::HistoryCommand{ m_Kitchen }));
        Frames(3);
        EXPECT_TRUE(says(old + " built")) << "undo takes it back there too";
    }

    TEST_F(KestrelNamesHud, BackspaceTakesTheOldNameUp)
    {
        ASSERT_NO_FATAL_FAILURE(Select(m_Kitchen, 0));
        const std::string old = Names::Of(*m_Scene, m_Kitchen);
        Click("Lift Rename");
        Tap(Key::Backspace);
        EXPECT_EQ(Title(), old.substr(0, old.size() - 1) + "_");
        Type(U"X");
        Tap(Key::Enter);
        Frames(3);
        EXPECT_EQ(Names::Of(*m_Scene, m_Kitchen), old.substr(0, old.size() - 1) + "X");
    }
#endif
} // namespace Kestrel::Tests
