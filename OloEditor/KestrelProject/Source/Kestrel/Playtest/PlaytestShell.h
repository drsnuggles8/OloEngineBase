#pragma once

#include "Kestrel/Playtest/KestrelStress.h"
#include "OloEngine/Containers/Array.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Renderer/QualityTiering.h"
#include "OloEngine/SaveGame/SaveGameManager.h"

#include "Kestrel/Playtest/ResortSaves.h"
#include "Kestrel/Playtest/SettingsScreen.h"
#include "Kestrel/Playtest/WinterNumber.h"

#include <array>
#include <chrono>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

struct GLFWwindow;
struct GLFWmonitor;

namespace OloEngine
{
    class GameModuleRegistry;
    class Scene;
} // namespace OloEngine

// The KESTREL playtest launcher (issue #1970) and main menu (issue #1759): New
// sandbox, First Descent lab, Continue (the newest save), Load, Settings, Credits,
// the playtest tools (Benchmark, Feedback) and Quit over Scenes/KestrelShell.olo,
// plus the build identity and the session and benchmark reports. The pause menu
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

    class PlaytestShell
    {
      public:
        enum class Choice
        {
            None,
            FirstDescent,
            NewSandbox,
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
        static constexpr auto SandboxScene = "Scenes/KestrelStart.olo";

        void Start(std::string buildId, std::string commit, const std::filesystem::path& creditsFile);
        void OnFrame(const OloEngine::Scene& scene);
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
        // Draws the main menu (or its Credits, Load or Settings page) in the styled UI.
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
        // The game asked for could not start. `continued`: a save could not be loaded, and the
        // save manager knows why.
        void ShowLoadError(bool continued);
        // A game scene started: a return to the launcher opens on the main page, not on the Load
        // page the game was chosen from (its list would be the one from before the game).
        void LeftLauncher();
        // Reads the saves again: Continue offers the newest one this build can load.
        void RefreshSaves();
        // Continue's choice without the click: the newest loadable save. False without one.
        bool SelectNewestSave();
        // Opens the New sandbox page with a winter number to play or change
        // (--playtest-page=new).
        void ShowNewSandbox();
        // The number of the winter a new sandbox plays.
        [[nodiscard]] u64 Winter() const
        {
            return m_Winter;
        }
        // Esc on the launcher: leaves New sandbox, Settings, Credits or Load. True when it did.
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
        // Opens the Load page (--playtest-page=load).
        void ShowSaves();
        // The same with a fixed list instead of the save folder: for the menu captures.
        void ShowSaves(std::vector<OloEngine::SaveFileInfo> saves);
        // A save ended while the launcher was up: Continue and an open Load page read the saves
        // again.
        void SavesChanged();
        // Whether a save is still being written: nothing is deleted meanwhile, because it may be
        // about to replace the save the player is looking at.
        void SetSaveRunning(bool running)
        {
            m_SaveRunning = running;
        }
        // The Load page's saves, newest resort first.
        [[nodiscard]] const std::vector<OloEngine::SaveFileInfo>& Saves() const
        {
            return m_Saves;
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
        [[nodiscard]] Choice DrawNewSandbox(Menu::Ui& ui);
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
        std::vector<OloEngine::SaveFileInfo> m_Saves;
        std::optional<OloEngine::SaveFileInfo> m_Newest;
        std::optional<OloEngine::SaveFileInfo> m_Deleting;
        std::string m_DeleteResult;
        bool m_DeleteFailed = false;
        bool m_SaveRunning = false;
        SettingsScreen m_Settings;
        OloEngine::TArray<f32> m_SessionSamples;
        Clock::time_point m_Start{};
        Clock::time_point m_LastFrame{};
        u32 m_Width = 0;
        u32 m_CreditsFrames = 0;
        u32 m_Height = 0;
        // As the last frame was drawn; a session's report is written while the app shuts down.
        OloEngine::QualityPreset m_Preset = OloEngine::QualityPreset::High;
        bool m_VSync = false;
        bool m_ShowCredits = false;
        bool m_ShowSaves = false;
        bool m_ShowNewSandbox = false;
        // Any save is in the folder, readable or not: this is not the player's first game.
        bool m_PlayedBefore = false;
        u64 m_Winter = WinterNumber::kFirst;
        std::string m_WinterText;
        bool m_WinterSelected = false;
        bool m_WinterInvalid = false;
        bool m_LoadError = false;
        bool m_LoadErrorFromSave = false;
        BenchmarkResult m_BenchmarkResult = BenchmarkResult::Idle;
    };
} // namespace Kestrel
