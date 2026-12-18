#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/SaveGame/SaveGameManager.h"

#include "Kestrel/Playtest/SettingsScreen.h"

#include <chrono>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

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
    // Registers the launcher as the module's app shell. Called by
    // RegisterGameModule on Windows.
    void RegisterPlaytestShell(OloEngine::GameModuleRegistry& registry);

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
            Quit
        };

        enum class BenchmarkResult
        {
            Pending,
            Completed,
            ReportFailed
        };

        static constexpr auto ShellScene = "Scenes/KestrelShell.olo";
        static constexpr auto SandboxScene = "Scenes/KestrelStart.olo";

        void Start(std::string buildId, std::string commit, const std::filesystem::path& creditsFile);
        void OnFrame(const OloEngine::Scene& scene);
        void Finish();
        void StartBenchmark();
        [[nodiscard]] BenchmarkResult GetBenchmarkResult() const
        {
            return m_BenchmarkResult;
        }
        [[nodiscard]] Choice Draw();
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

        [[nodiscard]] bool WriteReport(std::string_view mode, std::span<f32> samples, f64 seconds) const;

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
        OloEngine::TArray<f32> m_BenchmarkSamples;
        Clock::time_point m_Start{};
        Clock::time_point m_LastFrame{};
        Clock::time_point m_BenchmarkStart{};
        u32 m_Width = 0;
        u32 m_CreditsFrames = 0;
        u32 m_Height = 0;
        bool m_ShowCredits = false;
        bool m_ShowSaves = false;
        bool m_LoadError = false;
        BenchmarkResult m_BenchmarkResult = BenchmarkResult::Pending;
    };
} // namespace Kestrel
