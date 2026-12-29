// OLO_TEST_LAYER: Functional

// The pause menu's named saves and the Load page's Delete (#2163), driven through the menus the
// way a player drives them: keys and typed characters into the styled UI, with the real save
// manager on a temporary folder. The saved world is a scene with one marker, so the test needs
// no game content.

#include "OloEnginePCH.h"

#ifdef OLO_PLATFORM_WINDOWS
#include "KestrelTestSupport.h"
#include "Kestrel/Playtest/MenuFlow.h"
#include "Kestrel/Playtest/PlaytestShell.h"
#include "Kestrel/Playtest/ResortSaves.h"
#include "Kestrel/Playtest/SettingsScreen.h"
#include "Kestrel/Playtest/StyledMenu.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Core/Input.h"
#include "OloEngine/Core/UTF8.h"
#include "OloEngine/SaveGame/SaveGameManager.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Task/NamedThreads.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    namespace
    {
        using namespace std::chrono_literals;

        class KestrelNamedSave : public ::testing::Test
        {
          protected:
            void SetUp() override
            {
                ProjectConfig config;
                config.Name = "kestrel-named-save";
                config.AssetDirectory = "Assets";
                Project::NewInMemory(FreshTempDir("named-save"), config);
                std::filesystem::create_directories(SaveGameManager::GetSaveDirectory());
                m_Scene = Scene::Create();
                m_Scene->SetRenderingEnabled(false);
                m_Scene->CreateEntity("Marker");
                m_Scene->OnRuntimeStart();
                m_Resort.StartNew();
                m_Menu.UseResort(m_Resort, m_Notice);
            }

            void TearDown() override
            {
                m_Scene->SetPaused(false);
                m_Scene->OnRuntimeStop();
                Input::DiscardPendingKeyPresses();
                Project::RestoreActive(m_PreviousProject, m_PreviousAssets);
            }

            void SetMarker(const f32 x)
            {
                m_Scene->FindEntityByName("Marker").GetComponent<TransformComponent>().Translation.x = x;
            }

            [[nodiscard]] f32 LoadedMarker(const std::string& slot)
            {
                auto target = Scene::Create();
                target->SetRenderingEnabled(false);
                EXPECT_EQ(SaveGameManager::Load(*target, slot), SaveLoadResult::Success) << slot;
                const Entity marker = target->FindEntityByName("Marker");
                return marker ? marker.GetComponent<TransformComponent>().Translation.x : -1.0f;
            }

            // One frame of the game: the menu acts on the last frame's choice, then draws.
            void Frame()
            {
                (void)m_Menu.Frame(*m_Scene, /*onShell=*/false, /*onGame=*/true, m_Settings);
                Draw([&]
                     { (void)m_Menu.Draw(m_Ui, /*onGame=*/true, m_Settings); });
                Tasks::FNamedThreadManager::Get().GetQueue(Tasks::ENamedThread::GameThread).ProcessAll(true);
            }

            template<typename Screen>
            void Draw(const Screen& screen)
            {
                m_Ui.Begin(1920, 1080, Menu::Themes()[0], true, { 2.0f, 2.0f });
                screen();
                m_Ui.End();
            }

            void Press(const KeyCode key)
            {
                EXPECT_TRUE(m_Ui.OnKey(key)) << "the screen did not take key " << key;
                Frame();
                Frame();
            }

            void Type(const std::string_view text)
            {
                for (sizet at = 0; at < text.size();)
                {
                    u32 codepoint = 0;
                    sizet advance = 1;
                    UTF8::DecodeCodepoint(text, at, codepoint, advance);
                    at += advance;
                    (void)m_Ui.OnCharacter(codepoint);
                }
                Frame();
            }

            // Esc in the game, then Save on the pause menu (its second button).
            void OpenSavePage()
            {
                Input::OnKeyAction(Key::Escape, true);
                m_Scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
                Input::OnKeyAction(Key::Escape, false);
                Frame();
                ASSERT_TRUE(m_Menu.IsPaused()) << "Esc did not pause the game";
                Frame();
                Press(Key::Down);
                Press(Key::Down);
                Press(Key::Enter);
            }

            void WaitForTheSave()
            {
                const auto deadline = std::chrono::steady_clock::now() + 30s;
                while (m_Notice.Saving() && std::chrono::steady_clock::now() < deadline)
                {
                    Frame();
                    std::this_thread::sleep_for(1ms);
                }
                EXPECT_FALSE(m_Notice.Saving()) << "the save never reported back";
            }

            [[nodiscard]] static std::vector<SaveFileInfo> Saves()
            {
                return SaveGameManager::EnumerateSaves();
            }

            // How many saves the Load page lists, whatever resort they are under.
            [[nodiscard]] static sizet Listed(const PlaytestShell& shell)
            {
                sizet count = 0;
                for (const auto& resort : shell.Resorts())
                    count += resort.Saves.size();
                return count;
            }

            Ref<Scene> m_Scene;
            MenuFlow m_Menu;
            SettingsScreen m_Settings;
            Menu::Ui m_Ui;
            ResortSaves::CurrentResort m_Resort;
            ResortSaves::Notice m_Notice;

          private:
            Ref<Project> m_PreviousProject = Project::GetActive();
            Ref<AssetManagerBase> m_PreviousAssets = Project::HasAssetManager() ? Project::GetAssetManager() : nullptr;
        };
    } // namespace

    TEST_F(KestrelNamedSave, ATypedNameIsSavedAndLoadedBack)
    {
        SetMarker(7.0f);
        ASSERT_NO_FATAL_FAILURE(OpenSavePage());
        // The offered name is selected: typing replaces it.
        Type("Before the new lift");
        Press(Key::Enter);
        WaitForTheSave();
        EXPECT_EQ(m_Notice.Text(), "Saved Before the new lift.");

        const auto saves = Saves();
        ASSERT_EQ(saves.size(), 1u);
        EXPECT_EQ(ResortSaves::CaptionOf(saves[0]).Name, "Before the new lift");
        EXPECT_EQ(saves[0].Metadata.SlotType, SaveSlotType::Manual);
        EXPECT_EQ(saves[0].FilePath.stem().string(), "save_resort-1_1") << "the name must not reach the file name";
        SetMarker(1.0f);
        EXPECT_FLOAT_EQ(LoadedMarker("save_resort-1_1"), 7.0f);

        const auto row = ResortSaves::Describe(saves[0]);
        EXPECT_EQ(row.Label, "Before the new lift");
        EXPECT_TRUE(row.Detail.starts_with("Named save, ")) << row.Detail;
        EXPECT_EQ(ResortSaves::CaptionOf(saves[0]).Resort, "Resort 1");
        ResortSaves::CurrentResort continued;
        continued.Continue("save_resort-1_1");
        EXPECT_EQ(continued.Id(), "resort-1") << "the game continued from it stays in its resort";
    }

    TEST_F(KestrelNamedSave, TheOfferedNameIsTheResortAndEnterTakesIt)
    {
        ASSERT_NO_FATAL_FAILURE(OpenSavePage());
        Press(Key::Enter);
        WaitForTheSave();
        const auto saves = Saves();
        ASSERT_EQ(saves.size(), 1u);
        EXPECT_EQ(ResortSaves::CaptionOf(saves[0]).Name, "Resort 1");
    }

    // The New game page (#2208), driven by keys: what it hands the shell is the resort the game
    // that starts saves under.
    class KestrelNewGame : public KestrelNamedSave
    {
      protected:
        void DrawShell()
        {
            Draw([&]
                 { m_Chosen = std::max(m_Chosen, m_Shell.Draw(m_Ui)); });
        }
        void PressShell(const KeyCode key)
        {
            EXPECT_TRUE(m_Ui.OnKey(key));
            DrawShell();
            DrawShell();
        }
        // From the main page of a launcher without saves: New game is its first entry.
        void OpenNewGame()
        {
            DrawShell();
            PressShell(Key::Down);
            PressShell(Key::Enter);
            ASSERT_EQ(m_Chosen, PlaytestShell::Choice::None) << "New game started without its page";
        }
        void TypeName(const std::string_view name)
        {
            for (const char letter : name)
                ASSERT_TRUE(m_Ui.OnCharacter(static_cast<u32>(letter)));
            DrawShell();
        }
        PlaytestShell m_Shell;
        PlaytestShell::Choice m_Chosen = PlaytestShell::Choice::None;
    };

    TEST_F(KestrelNewGame, TheTypedNameIsTheResortOfItsSaves)
    {
        ASSERT_NO_FATAL_FAILURE(OpenNewGame());
        ASSERT_NO_FATAL_FAILURE(TypeName(" Falken:alm "));
        PressShell(Key::Enter);
        EXPECT_EQ(m_Chosen, PlaytestShell::Choice::NewGame);
        m_Resort.StartNew(m_Shell.TakeNewGame().ResortName);
        m_Resort.AddPlayed(125.0);
        ResortSaves::QuickSave(*m_Scene, m_Resort, m_Notice);
        WaitForTheSave();
        EXPECT_EQ(m_Notice.Text(), "Saved Falkenalm.");
        EXPECT_TRUE(m_Shell.TakeNewGame().ResortName.empty()) << "the next game would get this name too";

        // The menus say it, and the game continued from the save keeps the name and counts on.
        m_Shell.ShowSaves();
        ASSERT_EQ(m_Shell.Resorts().size(), 1u);
        EXPECT_EQ(m_Shell.Resorts()[0].Id, "resort-1");
        EXPECT_EQ(m_Shell.Resorts()[0].Name, "Falkenalm");
        EXPECT_FLOAT_EQ(m_Shell.Resorts()[0].PlayedSeconds, 125.0f);
        ResortSaves::CurrentResort continued;
        continued.Continue("quicksave_resort-1_0");
        EXPECT_EQ(continued.Name(), "Falkenalm");
        continued.AddPlayed(60.0);
        EXPECT_FLOAT_EQ(continued.PlayedSeconds(), 185.0f);
        const std::string slot = continued.NewNamedSlot(); // Before WhenEnded, which settles its reservation.
        (void)SaveGameManager::Save(*m_Scene, slot, continued.NamedSaveText(*m_Scene, "Opening day"), {},
                                    continued.WhenEnded(*m_Scene, m_Notice.Begin("Opening day")), continued.PlayedSeconds());
        WaitForTheSave();
        m_Shell.SavesChanged();
        ASSERT_EQ(m_Shell.Resorts().size(), 1u) << "a named save of the resort is listed under another one";
        EXPECT_EQ(Listed(m_Shell), 2u);
        EXPECT_TRUE(continued.FindNamed("Opening day"));
    }

    TEST_F(KestrelNewGame, TheOfferedNameFollowsTheNumberTheResortGets)
    {
        ASSERT_NO_FATAL_FAILURE(OpenNewGame());
        PressShell(Key::Enter); // The field has the focus, with the offered name in it.
        EXPECT_EQ(m_Chosen, PlaytestShell::Choice::NewGame);
        m_Resort.StartNew(m_Shell.TakeNewGame().ResortName);
        EXPECT_EQ(m_Resort.Name(), "Resort 1");
        // Another game saves first and takes the offered number.
        ResortSaves::CurrentResort other;
        other.StartNew();
        ResortSaves::QuickSave(*m_Scene, other, m_Notice);
        WaitForTheSave();
        ResortSaves::QuickSave(*m_Scene, m_Resort, m_Notice);
        WaitForTheSave();
        EXPECT_EQ(m_Notice.Text(), "Saved Resort 2.");
        m_Shell.ShowSaves();
        ASSERT_EQ(m_Shell.Resorts().size(), 2u);
        EXPECT_NE(m_Shell.Resorts()[0].Name, m_Shell.Resorts()[1].Name);
    }

    TEST_F(KestrelNewGame, AnEmptyNameTakesTheOfferedOneAndEscLeavesThePage)
    {
        ASSERT_NO_FATAL_FAILURE(OpenNewGame());
        EXPECT_TRUE(m_Shell.OnEscape());
        DrawShell();
        EXPECT_FALSE(m_Shell.OnEscape()) << "Esc on the main page belongs to nobody";
        Draw([] {}); // Leave the page, so the focus starts over.
        ASSERT_NO_FATAL_FAILURE(OpenNewGame());
        ASSERT_NO_FATAL_FAILURE(TypeName("   "));
        PressShell(Key::Enter);
        EXPECT_EQ(m_Chosen, PlaytestShell::Choice::NewGame);
        EXPECT_TRUE(m_Shell.TakeNewGame().ResortName.empty());
    }

    TEST_F(KestrelNewGame, ContinueIsTheFirstEntryOnceThereIsASave)
    {
        ResortSaves::QuickSave(*m_Scene, m_Resort, m_Notice);
        WaitForTheSave();
        m_Shell.RefreshSaves();
        DrawShell();
        PressShell(Key::Down);
        PressShell(Key::Enter);
        EXPECT_EQ(m_Chosen, PlaytestShell::Choice::Continue);
        EXPECT_EQ(m_Shell.SaveSlot(), "quicksave_resort-1_0");
    }

    TEST_F(KestrelNewGame, EscGoesBackOnePageAtATime)
    {
        ResortSaves::QuickSave(*m_Scene, m_Resort, m_Notice);
        WaitForTheSave();
        m_Shell.ShowSaves();
        EXPECT_TRUE(m_Shell.IsOnFrontPage());
        m_Shell.OpenResort("resort-1");
        DrawShell();
        PressShell(Key::Down);
        PressShell(Key::Enter); // The newest save is the first control of the resort's page.
        EXPECT_EQ(m_Chosen, PlaytestShell::Choice::Continue);
        EXPECT_TRUE(m_Shell.OnEscape()) << "from the resort to the list";
        EXPECT_TRUE(m_Shell.OnEscape()) << "from the list to the main page";
        EXPECT_FALSE(m_Shell.OnEscape());
        m_Shell.ShowCredits();
        EXPECT_FALSE(m_Shell.IsOnFrontPage()) << "Credits and Settings keep the player's theme";
    }

    TEST_F(KestrelNewGame, AGameThatCouldNotStartSaysSoOnTheMainPage)
    {
        ASSERT_NO_FATAL_FAILURE(OpenNewGame());
        m_Shell.ShowLoadError(/*continued=*/false);
        EXPECT_FALSE(m_Shell.OnEscape()) << "the New game page still hides the reason";
    }

    TEST_F(KestrelNamedSave, AResortFromBeforeTheOneNewGameLoadsAndKeepsItsFiles)
    {
        // Saves as #2163 wrote them: IDs by the kind of game, and its name in the text.
        SetMarker(3.0f);
        const auto write = [&](const std::string& slot, const std::string& name)
        {
            (void)SaveGameManager::Save(*m_Scene, slot, name, {}, m_Notice.Begin(name));
            WaitForTheSave();
        };
        write("save_sandbox-4_1", "Sandbox 4, 3 January 1950, 09:20");
        write("save_lab-5_1", "Before the Zürich lift");
        PlaytestShell shell;
        shell.ShowSaves();
        ASSERT_EQ(shell.Resorts().size(), 2u);
        EXPECT_EQ(shell.Resorts()[0].Name, "Resort 5");
        EXPECT_EQ(shell.Resorts()[1].Name, "Resort 4");
        EXPECT_FLOAT_EQ(LoadedMarker("save_sandbox-4_1"), 3.0f);
        EXPECT_FLOAT_EQ(LoadedMarker("save_lab-5_1"), 3.0f);

        // What the page shows is the name the player can use again.
        m_Resort.Continue("save_sandbox-4_1");
        EXPECT_EQ(m_Resort.Name(), "Resort 4");
        ASSERT_TRUE(m_Resort.FindNamed("3 January 1950, 09:20"));
        EXPECT_FALSE(m_Resort.FindNamed("Sandbox 4, 3 January 1950, 09:20"));
        EXPECT_EQ(m_Resort.NewNamedSlot(), "save_sandbox-4_2") << "the resort keeps its files";
        ResortSaves::QuickSave(*m_Scene, m_Resort, m_Notice);
        WaitForTheSave();
        EXPECT_EQ(m_Notice.Text(), "Saved Resort 4.");
        shell.SavesChanged();
        EXPECT_EQ(shell.Resorts().size(), 2u) << "the old and the new saves of one resort stay together";
        EXPECT_EQ(Listed(shell), 3u);
        // A new game's number comes after theirs.
        ResortSaves::CurrentResort next;
        next.StartNew();
        EXPECT_EQ(next.Id(), "resort-6");
    }

    TEST_F(KestrelNamedSave, AUsedNameIsReplacedOnlyAfterAYes)
    {
        SetMarker(1.0f);
        ASSERT_NO_FATAL_FAILURE(OpenSavePage());
        Type("Opening day");
        Press(Key::Enter);
        WaitForTheSave();
        ASSERT_EQ(Saves().size(), 1u);

        // The same name again, still on the pause menu: a question, and nothing written yet.
        SetMarker(2.0f);
        Press(Key::Down);
        Press(Key::Down);
        Press(Key::Enter);
        Type("  Opening day ");
        Press(Key::Enter);
        EXPECT_FALSE(m_Notice.Saving());
        EXPECT_FLOAT_EQ(LoadedMarker("save_resort-1_1"), 1.0f) << "replaced before the answer";

        // The first answer keeps it, and so does Esc.
        Press(Key::Down);
        Press(Key::Enter);
        EXPECT_FLOAT_EQ(LoadedMarker("save_resort-1_1"), 1.0f);
        Press(Key::Enter);
        (void)m_Menu.KeyPressed(Key::Escape, *m_Scene, true, m_Settings);
        Frame();
        EXPECT_TRUE(m_Menu.IsPaused()) << "Esc on the question goes one page back, not to the game";
        EXPECT_FLOAT_EQ(LoadedMarker("save_resort-1_1"), 1.0f);

        // The second answer replaces that save and only that one.
        Frame();
        Press(Key::Enter);
        Press(Key::Down);
        Press(Key::Down);
        Press(Key::Enter);
        WaitForTheSave();
        ASSERT_EQ(Saves().size(), 1u) << "the replaced save kept its slot";
        EXPECT_FLOAT_EQ(LoadedMarker("save_resort-1_1"), 2.0f);

        // The same name in another resort is another save.
        m_Resort.StartNew();
        EXPECT_FALSE(m_Resort.FindNamed("Opening day"));
    }

    TEST_F(KestrelNamedSave, AQuickSaveNeverTouchesANamedOne)
    {
        SetMarker(3.0f);
        ASSERT_NO_FATAL_FAILURE(OpenSavePage());
        Press(Key::Enter);
        WaitForTheSave();
        SetMarker(4.0f);
        for (int i = 0; i < 4; ++i)
        {
            ResortSaves::QuickSave(*m_Scene, m_Resort, m_Notice);
            WaitForTheSave();
        }
        EXPECT_EQ(Saves().size(), 4u) << "three quick saves and the named one";
        EXPECT_FLOAT_EQ(LoadedMarker("save_resort-1_1"), 3.0f);
    }

    TEST_F(KestrelNamedSave, OddNamesAreKeptAsTextAndNeverReachTheDisk)
    {
        const std::vector<std::string> names{ "CON", "..\\..\\evil", "a/b:c*?\"<>|", "Zürich – Łódź", "nul.olosave", "100% {0} %s" };
        ASSERT_NO_FATAL_FAILURE(OpenSavePage());
        for (sizet i = 0; i < names.size(); ++i)
        {
            if (i > 0)
            {
                Press(Key::Down);
                Press(Key::Down);
                Press(Key::Enter);
            }
            Type(names[i]);
            Press(Key::Enter);
            WaitForTheSave();
            EXPECT_FALSE(m_Notice.Failed()) << names[i];
            const auto saved = m_Resort.FindNamed(names[i]);
            ASSERT_TRUE(saved) << names[i];
            EXPECT_EQ(saved->FilePath, SaveGameManager::GetSaveFilePath("save_resort-1_" + std::to_string(i + 1)));
        }
        EXPECT_EQ(Saves().size(), names.size());
    }

    TEST_F(KestrelNamedSave, ANameIsCleanedAndBounded)
    {
        EXPECT_EQ(ResortSaves::CleanName("  two  words \t\n"), "two  words");
        EXPECT_EQ(ResortSaves::CleanName(" \r\n\x01 "), "");
        EXPECT_EQ(ResortSaves::CleanName("bad \xFF\xC3 bytes"), "bad  bytes");
        const std::string longest = ResortSaves::CleanName(std::string(500, 'x'));
        EXPECT_EQ(longest.size(), ResortSaves::kMaxNameCharacters);

        // The field: nothing but spaces is refused with a reason, and it stops at the longest name.
        ASSERT_NO_FATAL_FAILURE(OpenSavePage());
        Type("   ");
        Press(Key::Enter);
        EXPECT_FALSE(m_Notice.Saving());
        EXPECT_TRUE(Saves().empty());
        (void)m_Ui.OnKey(Key::Delete);
        Frame();
        Type(std::string(200, 'y'));
        Press(Key::Backspace);
        Press(Key::Enter);
        WaitForTheSave();
        ASSERT_EQ(Saves().size(), 1u);
        EXPECT_EQ(ResortSaves::CaptionOf(Saves()[0]).Name, std::string(ResortSaves::kMaxNameCharacters - 1, 'y'));
    }

    TEST_F(KestrelNamedSave, AFolderThatCannotBeWrittenIsReported)
    {
        // A file where the folder belongs: every write into it fails, as on a full or read-only disk.
        const auto folder = SaveGameManager::GetSaveDirectory();
        std::filesystem::remove_all(folder);
        std::ofstream(folder) << "not a folder";
        ASSERT_NO_FATAL_FAILURE(OpenSavePage());
        Press(Key::Enter);
        WaitForTheSave();
        EXPECT_TRUE(m_Notice.Failed());
        EXPECT_NE(m_Notice.Text().find("could not be written"), std::string_view::npos) << m_Notice.Text();
    }

    TEST_F(KestrelNamedSave, TheLoadPageDeletesASaveOnlyAfterAYes)
    {
        ASSERT_NO_FATAL_FAILURE(OpenSavePage());
        Press(Key::Enter);
        WaitForTheSave();
        ASSERT_EQ(Saves().size(), 1u);

        PlaytestShell shell;
        shell.ShowSaves();
        ASSERT_EQ(Listed(shell), 1u);
        PlaytestShell::Choice chosen = PlaytestShell::Choice::None;
        const auto press = [&](const KeyCode key)
        {
            EXPECT_TRUE(m_Ui.OnKey(key));
            for (int i = 0; i < 2; ++i)
            {
                Draw([&]
                     { chosen = std::max(chosen, shell.Draw(m_Ui)); });
            }
        };
        Draw([&]
             { (void)shell.Draw(m_Ui); });
        // The resort, then on its page the save and its Delete.
        press(Key::Down);
        press(Key::Enter);
        press(Key::Down);
        press(Key::Down);
        press(Key::Enter);
        EXPECT_EQ(Saves().size(), 1u) << "deleted before the answer";
        // Keep it is the first answer; Esc keeps it too.
        press(Key::Down);
        press(Key::Enter);
        EXPECT_EQ(Saves().size(), 1u);
        // Both lead back to the resort's page, not to the list.
        press(Key::Down);
        press(Key::Down);
        press(Key::Enter);
        EXPECT_TRUE(shell.OnEscape());
        Draw([&]
             { (void)shell.Draw(m_Ui); });
        EXPECT_EQ(Saves().size(), 1u);
        press(Key::Down);
        press(Key::Down);
        press(Key::Enter);
        press(Key::Down);
        press(Key::Down);
        press(Key::Enter);
        EXPECT_TRUE(Saves().empty());
        EXPECT_TRUE(shell.Resorts().empty()) << "the page still lists the deleted save";
        EXPECT_EQ(chosen, PlaytestShell::Choice::None) << "deleting a save must not load one";
    }

    TEST_F(KestrelNamedSave, AFileTheListingMissedIsNeverOverwritten)
    {
        // Not a readable save, so no list shows it; a failed or partial listing misses good ones the same way.
        const auto hidden = SaveGameManager::GetSaveFilePath("save_resort-1_1");
        std::ofstream(hidden, std::ios::binary) << "precious";
        ASSERT_TRUE(Saves().empty());
        EXPECT_EQ(m_Resort.Id(), "resort-2") << "its resort is not reused either";
        m_Resort.Continue("quicksave_resort-1_0");
        ASSERT_NO_FATAL_FAILURE(OpenSavePage());
        Press(Key::Enter);
        WaitForTheSave();
        EXPECT_FALSE(m_Notice.Failed());
        std::ifstream file(hidden, std::ios::binary);
        const std::string kept{ std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>() };
        EXPECT_EQ(kept, "precious");
        EXPECT_FLOAT_EQ(LoadedMarker("save_resort-1_2"), 0.0f);
    }

    // The Load page with one save open on its question, answered with Delete.
    class KestrelDeleteSave : public KestrelNamedSave
    {
      protected:
        void SetUp() override
        {
            KestrelNamedSave::SetUp();
            ASSERT_NO_FATAL_FAILURE(OpenSavePage());
            Press(Key::Enter);
            WaitForTheSave();
            m_Shell.ShowSaves();
            DrawShell();
            // The resort, then the save's Delete.
            for (const auto key : { Key::Down, Key::Enter, Key::Down, Key::Down, Key::Enter })
                PressShell(key);
        }
        void DrawShell()
        {
            Draw([&]
                 { (void)m_Shell.Draw(m_Ui); });
        }
        void PressShell(const KeyCode key)
        {
            EXPECT_TRUE(m_Ui.OnKey(key));
            DrawShell();
            DrawShell();
        }
        void AnswerDelete()
        {
            for (const auto key : { Key::Down, Key::Down, Key::Enter })
                PressShell(key);
        }
        PlaytestShell m_Shell;
    };

    TEST_F(KestrelDeleteSave, TheYesDeletesTheSaveThatWasShown)
    {
        AnswerDelete();
        EXPECT_TRUE(Saves().empty()) << "positive control";
    }

    TEST_F(KestrelDeleteSave, ASaveReplacedSinceThePageWasReadIsKept)
    {
        SetMarker(9.0f);
        std::this_thread::sleep_for(20ms); // Another write time on any file system.
        (void)SaveGameManager::Save(*m_Scene, "save_resort-1_1", "Resort 1", {}, m_Notice.Begin("Resort 1"));
        WaitForTheSave();
        // WaitForTheSave drew the pause menu; bring the question back up.
        DrawShell();
        DrawShell();
        AnswerDelete();
        ASSERT_EQ(Saves().size(), 1u) << "deleted a save the player never saw";
        EXPECT_FLOAT_EQ(LoadedMarker("save_resort-1_1"), 9.0f);
    }

    TEST_F(KestrelDeleteSave, ASaveReplacedWithinTheFileSystemsTimeStepIsKept)
    {
        // FAT and exFAT count 2 seconds: the other game's save has the same file time.
        const auto shown = Saves().at(0);
        SetMarker(9.0f);
        (void)SaveGameManager::Save(*m_Scene, "save_resort-1_1", "Resort 1", {}, m_Notice.Begin("Resort 1"));
        WaitForTheSave();
        std::filesystem::last_write_time(shown.FilePath, shown.WrittenAt);
        ASSERT_EQ(std::filesystem::last_write_time(shown.FilePath), shown.WrittenAt);
        DrawShell();
        DrawShell();
        AnswerDelete();
        ASSERT_EQ(Saves().size(), 1u) << "deleted a save the player never saw";
        EXPECT_FLOAT_EQ(LoadedMarker("save_resort-1_1"), 9.0f);
    }

    TEST_F(KestrelDeleteSave, KeepingTheSaveReadsTheListAgain)
    {
        ResortSaves::QuickSave(*m_Scene, m_Resort, m_Notice);
        WaitForTheSave();
        m_Shell.SavesChanged();
        EXPECT_EQ(Listed(m_Shell), 1u) << "the question keeps the list it was asked from";
        EXPECT_TRUE(m_Shell.OnEscape());
        EXPECT_EQ(Listed(m_Shell), 2u);
    }

    TEST_F(KestrelNamedSave, LoadingASaveReplacedSinceThePageWasReadReadsTheListAgain)
    {
        const auto save = [&](const std::string& name)
        {
            (void)SaveGameManager::Save(*m_Scene, "save_resort-1_1", name, {}, m_Notice.Begin(name));
            WaitForTheSave();
        };
        save("First");
        PlaytestShell shell;
        shell.ShowSaves();
        PlaytestShell::Choice chosen = PlaytestShell::Choice::None;
        const auto pressLoad = [&](const std::vector<KeyCode>& keys)
        {
            const auto draw = [&]()
            { Draw([&]
                   { chosen = std::max(chosen, shell.Draw(m_Ui)); }); };
            draw();
            draw();
            for (const auto key : keys)
            {
                EXPECT_TRUE(m_Ui.OnKey(key));
                draw();
                draw();
            }
        };
        std::this_thread::sleep_for(20ms);
        save("Second");
        pressLoad({ Key::Down, Key::Enter, Key::Down, Key::Enter }); // The resort, then its save.
        EXPECT_EQ(chosen, PlaytestShell::Choice::None) << "loaded a save the player did not see";
        ASSERT_EQ(Listed(shell), 1u);
        EXPECT_EQ(shell.Resorts()[0].Saves[0].Metadata.DisplayName, "Second");
        Draw([] {}); // Leave the page, so the focus starts over.
        pressLoad({ Key::Down, Key::Enter });
        EXPECT_EQ(chosen, PlaytestShell::Choice::Continue) << "positive control: the save now listed loads";
        EXPECT_EQ(shell.SaveSlot(), "save_resort-1_1");
    }

    TEST_F(KestrelDeleteSave, NothingIsDeletedWhileASaveIsBeingWritten)
    {
        m_Shell.SetSaveRunning(true);
        AnswerDelete();
        EXPECT_EQ(Saves().size(), 1u);
    }

    // Closing the game (#2163): the window's close button and Quit ask MenuFlow::AskToClose. The
    // game loop runs events, then the task queue that ends a save, then the update, then the
    // drawing; while the window is minimized it runs neither of the last two.
    class KestrelCloseGame : public KestrelNamedSave
    {
      protected:
        using Answer = MenuFlow::CloseAnswer;

        void SetUp() override
        {
            KestrelNamedSave::SetUp();
            // What the shell does when a save ends.
            m_Notice.OnEnded([this]()
                             {
                if (m_Menu.WantsToClose())
                    m_Closed = Ask() == Answer::Close; });
        }
        void TearDown() override
        {
            m_Notice.OnEnded({});
            KestrelNamedSave::TearDown();
        }

        [[nodiscard]] Answer Ask(const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now())
        {
            return m_Menu.AskToClose(m_Ui, /*onGame=*/true, m_Settings, now);
        }
        void DrawMenu()
        {
            Draw([&]
                 { (void)m_Menu.Draw(m_Ui, /*onGame=*/true, m_Settings); });
            m_Notice.Drawn();
        }
        void DrawUntilItWasSeen()
        {
            for (int frame = 0; frame < 30; ++frame)
                DrawMenu();
        }
        // Runs what a minimized game runs, until the save has ended.
        void EndTheSaveMinimized()
        {
            const auto deadline = std::chrono::steady_clock::now() + 30s;
            while (m_Notice.Saving() && std::chrono::steady_clock::now() < deadline)
            {
                Tasks::FNamedThreadManager::Get().GetQueue(Tasks::ENamedThread::GameThread).ProcessAll(true);
                std::this_thread::sleep_for(1ms);
            }
            ASSERT_FALSE(m_Notice.Saving()) << "the save never reported back";
        }
        void QuickSave()
        {
            ResortSaves::QuickSave(*m_Scene, m_Resort, m_Notice);
        }
        // Every write into the save folder fails, as on a full or read-only disk.
        static void BreakTheFolder()
        {
            std::filesystem::remove_all(SaveGameManager::GetSaveDirectory());
            std::ofstream(SaveGameManager::GetSaveDirectory()) << "not a folder";
        }

        bool m_Closed = false;
    };

    TEST_F(KestrelCloseGame, WithNothingToSaveItClosesAtOnce)
    {
        EXPECT_EQ(Ask(), Answer::Close);
        QuickSave();
        EndTheSaveMinimized();
        EXPECT_FALSE(m_Closed) << "nobody asked to close";
        EXPECT_EQ(Ask(), Answer::Close) << "a save that worked keeps nobody";
        EXPECT_TRUE(m_Notice.Text(std::chrono::steady_clock::now() + 1h).empty());
    }

    // Autosaves on leaving (#2164): the game started as the shell starts it, with autosaves on.
    class KestrelLeaveAutosave : public KestrelCloseGame
    {
      protected:
        void SetUp() override
        {
            KestrelCloseGame::SetUp();
            m_Menu.SceneStarted(*m_Scene, /*onShell=*/false, /*onGame=*/true);
            m_Menu.SetAutosaveOnLeave(true);
        }
        // Counted from the end, where it stands before Quit to desktop: new entries come above it.
        void FocusReturnToMainMenu()
        {
            Press(Key::Up);
            Press(Key::Up);
        }
        [[nodiscard]] static std::vector<std::string> Autosaves()
        {
            std::vector<std::string> slots;
            for (const auto& save : Saves())
                if (save.Metadata.SlotType == SaveSlotType::AutoSave)
                    slots.push_back(save.FilePath.stem().string());
            return slots;
        }
    };

    TEST_F(KestrelLeaveAutosave, ClosingAnUnsavedGameAutosavesItFirst)
    {
        SetMarker(4.0f);
        EXPECT_EQ(Ask(), Answer::Wait);
        ASSERT_NO_FATAL_FAILURE(EndTheSaveMinimized());
        EXPECT_TRUE(m_Closed);
        ASSERT_EQ(Autosaves(), std::vector<std::string>{ "autosave_resort-1_0" });
        EXPECT_FLOAT_EQ(LoadedMarker("autosave_resort-1_0"), 4.0f);
        EXPECT_TRUE(ResortSaves::Describe(Saves()[0]).Label.starts_with("Autosave, "));
    }

    // The window is closed while the game runs: its clock moves on during every write.
    TEST_F(KestrelLeaveAutosave, ClosingARunningGameAutosavesItOnceAndCloses)
    {
        auto& clock = Clock::Ensure(*m_Scene);
        int ended = 0;
        m_Notice.OnEnded([&]()
                         {
            clock.State.Now += 60;
            // A close that asks for one autosave after another is let go here, so the test ends.
            if (++ended < 5 && m_Menu.WantsToClose())
                m_Closed = Ask() == Answer::Close; });
        EXPECT_EQ(Ask(), Answer::Wait);
        EXPECT_EQ(Ask(), Answer::Wait) << "asked again while the autosave is written";
        ASSERT_NO_FATAL_FAILURE(EndTheSaveMinimized());
        EXPECT_TRUE(m_Closed);
        EXPECT_EQ(ended, 1) << "autosaved again for what the clock did during the write";
    }

    // A quick save was still being written: what changed after it is autosaved before the game goes.
    TEST_F(KestrelLeaveAutosave, ClosingDuringAQuickSaveAutosavesWhatCameAfterIt)
    {
        auto& clock = Clock::Ensure(*m_Scene);
        QuickSave();
        ASSERT_TRUE(m_Notice.Saving());
        clock.State.Now += 60;
        SetMarker(7.0f);
        EXPECT_EQ(Ask(), Answer::Wait);
        ASSERT_NO_FATAL_FAILURE(EndTheSaveMinimized());
        EXPECT_TRUE(m_Closed);
        ASSERT_EQ(Autosaves(), std::vector<std::string>{ "autosave_resort-1_0" });
        EXPECT_FLOAT_EQ(LoadedMarker("autosave_resort-1_0"), 7.0f);
    }

    TEST_F(KestrelLeaveAutosave, AGameSavedSinceItLastChangedClosesAtOnce)
    {
        QuickSave();
        ASSERT_NO_FATAL_FAILURE(EndTheSaveMinimized());
        EXPECT_EQ(Ask(), Answer::Close);
        EXPECT_TRUE(Autosaves().empty());
    }

    TEST_F(KestrelLeaveAutosave, AFailedAutosaveKeepsTheGameOpenAndSaysSo)
    {
        BreakTheFolder();
        // Nothing can even be reserved in a broken folder, so the autosave may fail before the
        // answer: then the game stays to show it, else it waits for it.
        EXPECT_NE(Ask(), Answer::Close);
        ASSERT_NO_FATAL_FAILURE(EndTheSaveMinimized());
        EXPECT_FALSE(m_Closed) << "the player never saw that their game was not saved";
        EXPECT_TRUE(m_Notice.Text().starts_with("Autosave failed. ")) << m_Notice.Text();
        // On the screen for three seconds of frames: read.
        auto now = std::chrono::steady_clock::now();
        for (int frame = 0; frame < 30; ++frame, now += 100ms)
            m_Notice.Drawn(now);
        EXPECT_EQ(Ask(now), Answer::Close) << "once seen, the player may leave without another try";
    }

    // A failed leave lets the player go the next time; back in the game, the next leave tries again.
    TEST_F(KestrelLeaveAutosave, AfterAFailedAutosaveGoingBackToTheGameMakesTheNextLeaveTryAgain)
    {
        BreakTheFolder();
        EXPECT_NE(Ask(), Answer::Close);
        ASSERT_NO_FATAL_FAILURE(EndTheSaveMinimized());
        ASSERT_TRUE(m_Notice.Failed());
        // The player makes room, pauses and goes back to the game.
        std::filesystem::remove(SaveGameManager::GetSaveDirectory());
        std::filesystem::create_directories(SaveGameManager::GetSaveDirectory());
        Input::OnKeyAction(Key::Escape, true);
        m_Scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
        Input::OnKeyAction(Key::Escape, false);
        Frame();
        ASSERT_TRUE(m_Menu.IsPaused());
        Frame();
        Press(Key::Down); // Resume
        Press(Key::Enter);
        ASSERT_FALSE(m_Menu.IsPaused());
        m_Closed = false;
        EXPECT_EQ(Ask(), Answer::Wait) << "the leave did not autosave again";
        ASSERT_NO_FATAL_FAILURE(EndTheSaveMinimized());
        EXPECT_TRUE(m_Closed);
        EXPECT_EQ(Autosaves(), std::vector<std::string>{ "autosave_resort-1_0" });
    }

    // Return to main menu while another save is written: the game waits for it and autosaves
    // after it, rather than leaving with nothing of what came after that save.
    TEST_F(KestrelLeaveAutosave, ReturningToTheMainMenuDuringASaveWaitsForItAndAutosavesAfter)
    {
        Input::OnKeyAction(Key::Escape, true);
        m_Scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
        Input::OnKeyAction(Key::Escape, false);
        Frame();
        ASSERT_TRUE(m_Menu.IsPaused());
        Frame();
        FocusReturnToMainMenu();
        // A save that cannot end yet: until the game thread's queue runs, which the menu's own
        // frame does not do. Its end is refused, as in a broken folder.
        BreakTheFolder();
        QuickSave();
        ASSERT_TRUE(m_Notice.Saving());
        ASSERT_TRUE(m_Ui.OnKey(Key::Enter));
        Draw([&]
             { (void)m_Menu.Draw(m_Ui, /*onGame=*/true, m_Settings); });
        for (int frame = 0; frame < 3; ++frame)
        {
            const auto step = m_Menu.Frame(*m_Scene, /*onShell=*/false, /*onGame=*/true, m_Settings);
            EXPECT_FALSE(step.Request && step.Request->Action == GameAppShellRequest::Kind::OpenScene) << "left while a save was still being written";
        }
        // The save ends (it failed: the folder is broken), and the next frame leaves.
        Tasks::FNamedThreadManager::Get().GetQueue(Tasks::ENamedThread::GameThread).ProcessAll(true);
        ASSERT_FALSE(m_Notice.Saving());
        std::filesystem::remove(SaveGameManager::GetSaveDirectory());
        std::filesystem::create_directories(SaveGameManager::GetSaveDirectory());
        const auto step = m_Menu.Frame(*m_Scene, /*onShell=*/false, /*onGame=*/true, m_Settings);
        EXPECT_TRUE(step.Request && step.Request->Action == GameAppShellRequest::Kind::OpenScene) << "the choice was lost while it waited";
        WaitForTheSave();
        EXPECT_EQ(Autosaves(), std::vector<std::string>{ "autosave_resort-1_0" }) << "left without the autosave";
    }

    TEST_F(KestrelLeaveAutosave, ReturningToTheMainMenuAutosavesTheGameItLeaves)
    {
        SetMarker(9.0f);
        Input::OnKeyAction(Key::Escape, true);
        m_Scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
        Input::OnKeyAction(Key::Escape, false);
        Frame();
        ASSERT_TRUE(m_Menu.IsPaused());
        Frame();
        FocusReturnToMainMenu();
        Press(Key::Enter);
        WaitForTheSave();
        ASSERT_EQ(Autosaves(), std::vector<std::string>{ "autosave_resort-1_0" });
        EXPECT_FLOAT_EQ(LoadedMarker("autosave_resort-1_0"), 9.0f);
    }

    TEST_F(KestrelLeaveAutosave, WithAutosavesOffNothingIsSavedOnLeaving)
    {
        m_Menu.SetAutosaveOnLeave(false);
        EXPECT_EQ(Ask(), Answer::Close);
        EXPECT_TRUE(Autosaves().empty());
    }

    TEST_F(KestrelCloseGame, ASaveClickedJustBeforeIsWrittenFirst)
    {
        SetMarker(5.0f);
        ASSERT_NO_FATAL_FAILURE(OpenSavePage());
        ASSERT_TRUE(m_Ui.OnKey(Key::Enter));
        DrawMenu(); // The menu took the click; the update that would start the save has not run.
        ASSERT_FALSE(m_Notice.Saving());
        EXPECT_EQ(Ask(), Answer::Wait);
        EXPECT_FALSE(m_Closed);
        ASSERT_NO_FATAL_FAILURE(EndTheSaveMinimized());
        EXPECT_TRUE(m_Closed);
        EXPECT_FLOAT_EQ(LoadedMarker("save_resort-1_1"), 5.0f);
        Frame();
        EXPECT_FALSE(m_Notice.Saving()) << "the click saved twice";
    }

    TEST_F(KestrelCloseGame, ASaveClickedInTheSameFrameIsWrittenFirst)
    {
        SetMarker(6.0f);
        ASSERT_NO_FATAL_FAILURE(OpenSavePage());
        for (const char letter : std::string_view("Last run"))
            ASSERT_TRUE(m_Ui.OnCharacter(static_cast<u32>(letter)));
        ASSERT_TRUE(m_Ui.OnKey(Key::Enter)); // No frame has drawn since.
        EXPECT_EQ(Ask(), Answer::Wait);
        ASSERT_NO_FATAL_FAILURE(EndTheSaveMinimized());
        EXPECT_TRUE(m_Closed);
        ASSERT_EQ(Saves().size(), 1u);
        EXPECT_EQ(ResortSaves::CaptionOf(Saves()[0]).Name, "Last run");
        EXPECT_FLOAT_EQ(LoadedMarker("save_resort-1_1"), 6.0f);
    }

    TEST_F(KestrelCloseGame, AMinimizedGameClosesWhenItsSaveIsWritten)
    {
        QuickSave();
        EXPECT_EQ(Ask(), Answer::Wait);
        EXPECT_EQ(Ask(), Answer::Wait) << "asked twice";
        ASSERT_NO_FATAL_FAILURE(EndTheSaveMinimized());
        EXPECT_TRUE(m_Closed);
        EXPECT_FALSE(m_Menu.ClosesAfterSave());
        EXPECT_EQ(Saves().size(), 1u);
    }

    TEST_F(KestrelCloseGame, AMinimizedGameStaysOpenWhenItsSaveFailed)
    {
        BreakTheFolder();
        QuickSave();
        EXPECT_EQ(Ask(), Answer::Wait);
        ASSERT_NO_FATAL_FAILURE(EndTheSaveMinimized());
        EXPECT_FALSE(m_Closed);
        EXPECT_FALSE(m_Menu.ClosesAfterSave());
        // Nothing was drawn, so the reason is still news an hour later, and is shown again.
        const auto later = std::chrono::steady_clock::now() + 1h;
        EXPECT_TRUE(m_Notice.Text(later).empty());
        EXPECT_EQ(Ask(later), Answer::Stay);
        EXPECT_NE(m_Notice.Text(later).find("could not be written"), std::string_view::npos) << m_Notice.Text(later);
    }

    TEST_F(KestrelCloseGame, AFailureBetweenTheClickOnQuitAndTheUpdateKeepsItOpen)
    {
        ASSERT_NO_FATAL_FAILURE(OpenSavePage());
        (void)m_Menu.KeyPressed(Key::Escape, *m_Scene, true, m_Settings); // Back to the pause menu.
        Frame();
        Frame();
        BreakTheFolder();
        QuickSave();
        for (const auto key : { Key::Down, Key::Up, Key::Enter }) // Quit to desktop, the last button.
        {
            ASSERT_TRUE(m_Ui.OnKey(key));
            DrawMenu();
        }
        ASSERT_NO_FATAL_FAILURE(EndTheSaveMinimized()); // The task queue, before the update.
        const auto step = m_Menu.Frame(*m_Scene, /*onShell=*/false, /*onGame=*/true, m_Settings);
        ASSERT_TRUE(step.Request && step.Request->Action == GameAppShellRequest::Kind::Quit) << "the click on Quit was lost";
        EXPECT_EQ(Ask(), Answer::Stay);
        EXPECT_FALSE(m_Notice.Text().empty());

        // Once it has been on screen long enough to read, the next Quit closes the game. The time
        // the window was minimized shows nothing, so it does not count.
        auto now = std::chrono::steady_clock::now();
        m_Notice.Drawn(now);
        now += 5s;
        EXPECT_EQ(Ask(now), Answer::Stay);
        for (int frame = 0; frame < 30; ++frame)
            m_Notice.Drawn(now += 100ms);
        EXPECT_EQ(Ask(now), Answer::Close);
    }

    TEST_F(KestrelCloseGame, AQuitClickedJustBeforeMinimizingClosesWhenTheSaveIsWritten)
    {
        ASSERT_NO_FATAL_FAILURE(OpenSavePage());
        (void)m_Menu.KeyPressed(Key::Escape, *m_Scene, true, m_Settings); // Back to the pause menu.
        Frame();
        Frame();
        QuickSave();
        for (const auto key : { Key::Down, Key::Up, Key::Enter }) // The last button.
        {
            ASSERT_TRUE(m_Ui.OnKey(key));
            DrawMenu();
        }
        ASSERT_NO_FATAL_FAILURE(EndTheSaveMinimized()); // No update has seen the click.
        EXPECT_TRUE(m_Closed);
    }

    TEST_F(KestrelCloseGame, AReplaceKeepsASaveThatAnotherGameWroteOverTheQuestion)
    {
        ASSERT_NO_FATAL_FAILURE(OpenSavePage());
        Type("Opening day");
        Press(Key::Enter);
        WaitForTheSave();
        const auto ask = [&]()
        {
            Press(Key::Down);
            Press(Key::Down);
            Press(Key::Enter);
            Type("Opening day");
            Press(Key::Enter);
        };
        const auto otherGameSaves = [&](const f32 marker)
        {
            SetMarker(marker);
            (void)SaveGameManager::Save(*m_Scene, "save_resort-1_1", "Opening day", {}, m_Notice.Begin("the other game's"));
            ASSERT_NO_FATAL_FAILURE(EndTheSaveMinimized());
            SetMarker(1.0f);
        };
        ask();
        otherGameSaves(8.0f);
        Press(Key::Down);
        Press(Key::Down);
        Press(Key::Enter); // Replace.
        EXPECT_FALSE(m_Notice.Saving());
        EXPECT_FLOAT_EQ(LoadedMarker("save_resort-1_1"), 8.0f) << "replaced a save the player never saw";

        // Asked again from the save page, now about the other game's save. Closing the window right
        // after the answer keeps the game open: what the player wanted saved is not saved.
        Press(Key::Enter);
        otherGameSaves(9.0f);
        ASSERT_TRUE(m_Ui.OnKey(Key::Down));
        DrawMenu();
        ASSERT_TRUE(m_Ui.OnKey(Key::Down));
        DrawMenu();
        ASSERT_TRUE(m_Ui.OnKey(Key::Enter));
        EXPECT_EQ(Ask(), Answer::Stay);
        EXPECT_FLOAT_EQ(LoadedMarker("save_resort-1_1"), 9.0f);

        // The question about the save that is there now replaces it.
        Frame();
        Press(Key::Enter);
        Press(Key::Down);
        Press(Key::Down);
        Press(Key::Enter);
        WaitForTheSave();
        EXPECT_FLOAT_EQ(LoadedMarker("save_resort-1_1"), 1.0f) << "positive control";
    }

    TEST_F(KestrelCloseGame, ANameSubmittedJustBeforeThatNeedsAnAnswerKeepsItOpen)
    {
        ASSERT_NO_FATAL_FAILURE(OpenSavePage());
        Type("Opening day");
        Press(Key::Enter);
        WaitForTheSave();
        Press(Key::Down);
        Press(Key::Down);
        Press(Key::Enter);
        Type("Opening day");
        for (const bool taken : { false, true })
        {
            // The name is used. Either no frame has drawn since Enter, or the one that took it
            // still showed the name field.
            ASSERT_TRUE(m_Ui.OnKey(Key::Enter));
            if (taken)
                DrawMenu();
            EXPECT_EQ(Ask(), Answer::Stay) << "closed before the player saw the question";
            DrawMenu();
            EXPECT_EQ(Ask(), Answer::Stay) << "one frame is too short to see it";
            DrawUntilItWasSeen();
            EXPECT_EQ(Ask(), Answer::Close) << "the question was on screen, and the player closes again";
            (void)m_Menu.KeyPressed(Key::Escape, *m_Scene, true, m_Settings); // Back to the name.
            DrawMenu();
        }
    }

    TEST_F(KestrelCloseGame, AFailureUnderTheFeedbackFormStaysUnread)
    {
        BreakTheFolder();
        QuickSave();
        ASSERT_NO_FATAL_FAILURE(EndTheSaveMinimized());
        auto now = std::chrono::steady_clock::now();
        m_Notice.Drawn(now);
        for (int frame = 0; frame < 18; ++frame)
            m_Notice.Drawn(now += 100ms); // Read for 1.8 seconds.
        for (int frame = 0; frame < 10; ++frame)
        {
            now += 100ms;
            m_Notice.Covered();
        }
        m_Notice.Drawn(now += 100ms);
        EXPECT_EQ(Ask(now), Answer::Stay) << "the covered time was counted";
        for (int frame = 0; frame < 3; ++frame)
            m_Notice.Drawn(now += 100ms);
        EXPECT_EQ(Ask(now), Answer::Close);
    }

    TEST_F(KestrelNamedSave, ASaveOfAGameThatTookTheOfferedNumberIsNotReplaced)
    {
        // Both games offer resort-1; the other one saves first, under the same name.
        EXPECT_EQ(m_Resort.Id(), "resort-1");
        SetMarker(8.0f);
        ResortSaves::CurrentResort other;
        other.StartNew();
        const std::string slot = other.NewNamedSlot();
        ASSERT_EQ(slot, "save_resort-1_1");
        (void)SaveGameManager::Save(*m_Scene, slot, "Opening day", {}, other.WhenEnded(*m_Scene, m_Notice.Begin("the other game's")));
        WaitForTheSave();

        SetMarker(1.0f);
        ASSERT_NO_FATAL_FAILURE(OpenSavePage());
        Type("Opening day");
        Press(Key::Enter);
        WaitForTheSave();
        EXPECT_FLOAT_EQ(LoadedMarker("save_resort-1_1"), 8.0f);
        EXPECT_FLOAT_EQ(LoadedMarker("save_resort-2_1"), 1.0f);
    }

    TEST_F(KestrelCloseGame, AReplaceAnsweredDuringAQuickSaveIsNotLostWhenTheGameCloses)
    {
        SetMarker(1.0f);
        ASSERT_NO_FATAL_FAILURE(OpenSavePage());
        Type("Opening day");
        Press(Key::Enter);
        WaitForTheSave();
        Press(Key::Down);
        Press(Key::Down);
        Press(Key::Enter);
        Type("Opening day");
        Press(Key::Enter);
        SetMarker(2.0f);
        QuickSave(); // F5 over the question.
        ASSERT_TRUE(m_Ui.OnKey(Key::Down));
        DrawMenu();
        ASSERT_TRUE(m_Ui.OnKey(Key::Down));
        DrawMenu();
        ASSERT_TRUE(m_Ui.OnKey(Key::Enter));
        DrawMenu();
        EXPECT_EQ(Ask(), Answer::Wait);
        ASSERT_NO_FATAL_FAILURE(EndTheSaveMinimized());
        EXPECT_FALSE(m_Closed) << "the save the player asked for was not made";
        EXPECT_EQ(m_Notice.Finished(), 2u) << "two saves ran at once";
        DrawMenu();
        EXPECT_EQ(Ask(), Answer::Stay) << "one frame is too short to see it";
        DrawUntilItWasSeen();
        EXPECT_EQ(Ask(), Answer::Close) << "the reason was on screen, and the player closes again";
        EXPECT_FLOAT_EQ(LoadedMarker("quicksave_resort-1_0"), 2.0f);
        EXPECT_FLOAT_EQ(LoadedMarker("save_resort-1_1"), 1.0f);
    }

    TEST_F(KestrelNamedSave, ContinueFollowsASaveThatEndsAfterTheLauncherOpened)
    {
        PlaytestShell shell;
        shell.RefreshSaves(); // The launcher opened with nothing saved yet.
        EXPECT_FALSE(shell.SelectNewestSave());
        ResortSaves::QuickSave(*m_Scene, m_Resort, m_Notice);
        WaitForTheSave();
        EXPECT_EQ(m_Notice.Finished(), 1u);
        shell.SavesChanged();
        ASSERT_TRUE(shell.SelectNewestSave());
        EXPECT_EQ(shell.SaveSlot(), "quicksave_resort-1_0");
    }
} // namespace Kestrel::Tests
#endif
