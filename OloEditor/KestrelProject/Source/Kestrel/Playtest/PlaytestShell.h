#pragma once

#include "Kestrel/Playtest/KestrelStress.h"
#include "OloEngine/Containers/Array.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/SaveGame/SaveGameManager.h"

#include "Kestrel/Playtest/SettingsScreen.h"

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
        void ShowLoadError();
        // A game scene started: a return to the launcher opens on the main page, not on the Load
        // page the game was chosen from (its list would be the one from before the game).
        void LeftLauncher();
        // Reads the saves again: Continue offers the newest one this build can load.
        void RefreshSaves();
        // Continue's choice without the click: the newest loadable save. False without one.
        bool SelectNewestSave();
        // Esc on the launcher: leaves Settings, Credits or Load. True when it did.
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
        void ShowSaves()
        {
            m_Saves = OloEngine::SaveGameManager::EnumerateSaves();
            m_ShowSaves = true;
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
        std::string m_Preset;
        std::string m_Path;
        std::string m_SaveSlot;
        std::optional<u32> m_SimulationSpeed;
        std::vector<Credit> m_Credits;
        std::vector<OloEngine::SaveFileInfo> m_Saves;
        std::optional<OloEngine::SaveFileInfo> m_Newest;
        SettingsScreen m_Settings;
        OloEngine::TArray<f32> m_SessionSamples;
        Clock::time_point m_Start{};
        Clock::time_point m_LastFrame{};
        u32 m_Width = 0;
        u32 m_CreditsFrames = 0;
        u32 m_Height = 0;
        bool m_ShowCredits = false;
        bool m_ShowSaves = false;
        bool m_LoadError = false;
        BenchmarkResult m_BenchmarkResult = BenchmarkResult::Idle;
    };
} // namespace Kestrel
