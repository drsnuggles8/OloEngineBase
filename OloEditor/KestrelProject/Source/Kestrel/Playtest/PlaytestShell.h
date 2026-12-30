#pragma once

#include "Kestrel/Playtest/FrameTrace.h"
#include "Kestrel/Playtest/KestrelStress.h"
#include "OloEngine/Containers/Array.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Renderer/QualityTiering.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/SaveGame/SaveGameManager.h"

#include "Kestrel/Playtest/ResortSaves.h"
#include "Kestrel/Playtest/SettingsScreen.h"
#include "Kestrel/Playtest/WinterNumber.h"

#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

struct GLFWwindow;
struct GLFWmonitor;

namespace OloEngine
{
    class GameModuleRegistry;
    class Scene;
} // namespace OloEngine

// The KESTREL playtest launcher (issue #1970) and main menu (issues #1759, #2208):
// Continue (the newest save), New game, Load, Settings, Credits, Quit and the
// playtest tools (Benchmark, Feedback) over Scenes/KestrelShell.olo, plus the
// build identity and the session and benchmark reports. The pause menu
// in a running game is MenuFlow's. OloRuntime runs it as this module's app shell
// (GameAppShell.h, issue #1983) when the start scene is the shell scene. Windows
// only, like the package that ships it (scripts/steam).
namespace Kestrel
{
    namespace Menu
    {
        class Ui;
    } // namespace Menu

    // Registers the launcher as the module's app shell. Called by
    // RegisterGameModule on Windows.
    void RegisterPlaytestShell(OloEngine::GameModuleRegistry& registry);

    // Keep the launcher's windowed size even when the tour starts maximized, and its
    // exclusive full-screen mode when it starts in one.
    class BenchmarkWindow
    {
      public:
        void Enter(GLFWwindow* window);
        void Restore(GLFWwindow* window) const;

      private:
        GLFWmonitor* m_Monitor = nullptr;
        int m_ModeWidth = 0;
        int m_ModeHeight = 0;
        int m_ModeRefresh = 0;
        int m_X = 0;
        int m_Y = 0;
        int m_Width = 0;
        int m_Height = 0;
        bool m_Decorated = false;
        bool m_Maximized = false;
    };

    // What a benchmark runs with, whatever the player's settings are (#2163): KESTREL's default
    // tier and no vertical sync, so two reports compare. Between frames only, like any settings
    // change. The player's settings are neither changed nor saved.
    class BenchmarkSettings
    {
      public:
        static constexpr OloEngine::QualityPreset Preset = OloEngine::QualityPreset::High;

        void Enter();
        void Restore() const;

      private:
        OloEngine::QualityTieringSettings m_Tiering;
        bool m_VSync = false;
    };

    // The computer a report was made on: names and sizes, nothing that identifies a person.
    struct MachineIdentity
    {
        std::string Processor;
        u32 LogicalProcessors = 0;
        u64 PhysicalRamBytes = 0;
        // "10.0.19045".
        std::string Windows;
    };
    [[nodiscard]] MachineIdentity ReadMachineIdentity();

    // Frame() runs after rendering. Each call consumes the previous step's
    // interval and prepares the next one. Each scene gets a fresh pass.
    struct BenchmarkPass
    {
        static constexpr u32 Warmup = 12;
        u32 Steps = 0;
        std::array<f32, Stress::PassFrames> Samples{};
        u64 PeakVram = 0;
        std::optional<u32> Speed;

        [[nodiscard]] bool Advance(f32 intervalMs);
    };

    // What the player chose on the New game page. One page, one field for each choice: the
    // winters (#2184), the region and the difficulty join the name here.
    struct NewGameSettings
    {
        // The resort's name. Empty: the player kept the offered one, so it is called by the
        // number it gets when it first saves.
        std::string ResortName;
        // The number of the winter it plays, the seed of its world (#2169). Empty in a scripted
        // check: the scene's own, the same every time.
        std::optional<u64> Winter;
    };

    class PlaytestShell
    {
      public:
        enum class Choice
        {
            None,
            NewGame,
            Continue,
            Feedback,
            Benchmark,
            Quit
        };

        enum class BenchmarkResult
        {
            Idle,
            StartView,
            BusiestView,
            Completed,
            ReportFailed
        };

        static constexpr auto ShellScene = "Scenes/KestrelShell.olo";
        // The scene every game starts in and every save is restored into.
        static constexpr auto GameScene = "Scenes/KestrelStart.olo";

        // The scene that opens next was chosen as this.
        void Chose(Choice choice)
        {
            m_Opened = choice;
        }
        // It opened, or was refused (null). A new game gets what World::OpenResort gives it; the
        // First Descent check, a loaded save, the benchmark and every other scene stay as they are.
        void SceneStarted(OloEngine::Scene* started, bool game);

        void Start(std::string buildId, std::string commit, const std::filesystem::path& creditsFile);
        void OnFrame(const OloEngine::Scene& scene);
        // The same frame as one that was played, not a menu, a load or the benchmark: the report's
        // `play`, and are these seconds slow?
        void WatchFrame(OloEngine::Scene& scene)
        {
            if (const f32 played = PlayedMs(m_FrameMs); played > 0.0f)
                m_PlaySamples.Add(played);
            m_SlowFrames.Add(scene, m_FrameMs);
        }
        // The wall-clock time from the frame before last to the last one; 0 before there were two.
        [[nodiscard]] f32 FrameMs() const
        {
            return m_FrameMs;
        }
        void Finish();
        void StartBenchmark();
        void BenchmarkFrame(OloEngine::Scene& scene);
        void DrawProgress(Menu::Ui& ui) const;
        void BenchmarkFailed();
        [[nodiscard]] BenchmarkResult GetBenchmarkResult() const
        {
            return m_BenchmarkResult;
        }
        [[nodiscard]] bool BenchmarkActive() const
        {
            return m_BenchmarkResult == BenchmarkResult::StartView || m_BenchmarkResult == BenchmarkResult::BusiestView;
        }
        // Draws the main menu (or its New game, Load, Settings or Credits page) in the styled UI.
        [[nodiscard]] Choice Draw(Menu::Ui& ui);
        [[nodiscard]] const std::string& BuildId() const
        {
            return m_BuildId;
        }
        [[nodiscard]] const std::string& ContentFingerprint() const
        {
            return m_Fingerprint;
        }
        [[nodiscard]] const std::string& SaveSlot() const
        {
            return m_SaveSlot;
        }
        // What Choice::NewGame starts, once: a game a scripted check starts without the page has
        // no settings of an earlier one.
        [[nodiscard]] NewGameSettings TakeNewGame()
        {
            return std::exchange(m_NewGame, {});
        }
        // The time the last frame took, for the time played.
        [[nodiscard]] f64 FrameSeconds() const
        {
            return static_cast<f64>(m_FrameMs) / 1000.0;
        }
        // The game asked for could not start. `continued`: a save could not be loaded, and the
        // save manager knows why.
        void ShowLoadError(bool continued);
        // A game scene started: a return to the launcher opens on the main page, not on the Load
        // page the game was chosen from (its list would be the one from before the game).
        void LeftLauncher();
        // Reads the saves again: Continue offers the newest one this build can load.
        void RefreshSaves();
        // The same with a fixed list instead of the save folder: for the menu captures.
        void RefreshSaves(std::vector<OloEngine::SaveFileInfo> saves);
        // Continue's choice without the click: the newest loadable save. False without one.
        bool SelectNewestSave();
        // Esc on the launcher: leaves New game, Settings, Credits or Load. True when it did.
        bool OnEscape();
        [[nodiscard]] SettingsScreen& Settings()
        {
            return m_Settings;
        }
        // Opens the Credits page; the launcher's --playtest-credits argument uses it
        // so a scripted check can see the credits without clicking.
        void ShowCredits()
        {
            m_ShowCredits = true;
        }
        // Opens the New game page (--playtest-page=new).
        void ShowNewGame();
        // Opens the Load page (--playtest-page=load).
        void ShowSaves();
        // The same with a fixed list instead of the save folder: for the menu captures.
        void ShowSaves(std::vector<OloEngine::SaveFileInfo> saves);
        // Opens the saves of the resort `id` on the Load page: for the menu captures.
        void OpenResort(const std::string& id);
        // Whether the page that shows has the main menu's own style (Menu::FrontTheme): all but
        // Settings and Credits, which are the same screens as in the game.
        [[nodiscard]] bool IsOnFrontPage() const
        {
            return !m_Settings.IsOpen() && !m_ShowCredits;
        }
        // A save ended while the launcher was up: Continue and an open Load page read the saves
        // again.
        void SavesChanged();
        // Whether a save is still being written: nothing is deleted meanwhile, because it may be
        // about to replace the save the player is looking at.
        void SetSaveRunning(bool running)
        {
            m_SaveRunning = running;
        }
        // The Load page's resorts with their saves, the resort saved last first.
        [[nodiscard]] const std::vector<ResortSaves::Resort>& Resorts() const
        {
            return m_Resorts;
        }

      private:
        using Clock = std::chrono::steady_clock;

        struct Credit
        {
            std::string Notice;
            std::string Disclaimer;
            std::string SourceUrl;
            std::string LicenceUrl;
        };

        [[nodiscard]] bool WriteReport(bool benchmark);
        [[nodiscard]] Choice DrawMain(Menu::Ui& ui);
        [[nodiscard]] Choice DrawNewGame(Menu::Ui& ui);
        [[nodiscard]] Choice DrawLoad(Menu::Ui& ui);
        // One resort's saves: load one, or delete it after a question.
        [[nodiscard]] Choice DrawResort(Menu::Ui& ui, const ResortSaves::Resort& resort);
        void DrawLoadMessages(Menu::Ui& ui) const;
        // Reads the save folder again and stays on the page that is open.
        void ReadSaves();
        void TakeSaves(std::vector<OloEngine::SaveFileInfo> saves);
        void DrawCredits(Menu::Ui& ui);
        // "Delete this save?" on the Load page, and what happens after the yes.
        void DrawDelete(Menu::Ui& ui);
        void DeleteConfirmed();

        std::optional<Stress::Run> m_Run;
        BenchmarkPass m_StartView;
        BenchmarkPass m_BusiestView;
        std::filesystem::path m_ReportPath;
        std::string m_ReportText;
        f32 m_FrameMs = 0;
        u32 m_MinActive = 0;
        f64 m_SimulationTotal = 0;
        std::string m_Capability;
        std::string m_BuildId;
        std::string m_Commit;
        OloEngine::Ref<OloEngine::GameContentState> m_SceneContent;
        std::string m_Fingerprint;
        std::string m_GPU;
        std::string m_Driver;
        std::string m_Backend;
        std::string m_Path;
        std::string m_SaveSlot;
        std::optional<u32> m_SimulationSpeed;
        std::vector<Credit> m_Credits;
        std::vector<ResortSaves::Resort> m_Resorts;
        // The resort whose saves the Load page shows, by ID; none: it lists the resorts.
        std::optional<std::string> m_OpenResort;
        // The resorts' pictures by ID, read when the page opens.
        std::unordered_map<std::string, OloEngine::Ref<OloEngine::Texture2D>> m_Pictures;
        OloEngine::Ref<OloEngine::Texture2D> m_NewestPicture;
        // The resort Continue goes on with: its newest save this build can load, and that alone.
        std::optional<ResortSaves::Resort> m_Newest;
        std::optional<OloEngine::SaveFileInfo> m_Deleting;
        std::string m_DeleteResult;
        bool m_DeleteFailed = false;
        bool m_SaveRunning = false;
        SettingsScreen m_Settings;
        OloEngine::TArray<f32> m_SessionSamples;
        OloEngine::TArray<f32> m_PlaySamples; // those of them that were played (WatchFrame)
        Clock::time_point m_Start{};
        Clock::time_point m_LastFrame{};
        u32 m_Width = 0;
        u32 m_CreditsFrames = 0;
        u32 m_Height = 0;
        SlowFrames m_SlowFrames;
        // As the last frame was drawn; a session's report is written while the app shuts down.
        OloEngine::QualityPreset m_Preset = OloEngine::QualityPreset::High;
        bool m_VSync = false;
        bool m_ShowCredits = false;
        bool m_ShowSaves = false;
        bool m_ShowNewGame = false;
        NewGameSettings m_NewGame;
        // The New game page's field, and the name it opened with.
        std::string m_TypedName;
        std::string m_OfferedName;
        bool m_NameSelected = false;
        // The page's winter number: what is typed, and what was offered (#2169).
        std::string m_WinterText;
        bool m_WinterSelected = false;
        bool m_WinterInvalid = false;
        bool m_WinterGood = false; // the offered number, not what was typed since
        bool m_LoadError = false;
        bool m_LoadErrorFromSave = false;
        BenchmarkResult m_BenchmarkResult = BenchmarkResult::Idle;
        Choice m_Opened = Choice::None;
    };
} // namespace Kestrel
