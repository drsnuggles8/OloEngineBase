#pragma once

#include "Kestrel/Playtest/KestrelStress.h"
#include "OloEngine/Containers/Array.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/SaveGame/SaveGameManager.h"

#include <chrono>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

struct GLFWwindow;

namespace OloEngine
{
    class GameModuleRegistry;
    class Scene;
} // namespace OloEngine

// The KESTREL playtest launcher (issue #1970): build identity, New sandbox,
// Continue, Benchmark, Credits and Quit over Scenes/KestrelShell.olo, plus the
// session and benchmark reports. OloRuntime runs it as this module's app shell
// (GameAppShell.h, issue #1983) when the start scene is the shell scene. Windows
// only, like the package that ships it (scripts/steam).
namespace Kestrel
{
    // Registers the launcher as the module's app shell. Called by
    // RegisterGameModule on Windows.
    void RegisterPlaytestShell(OloEngine::GameModuleRegistry& registry);

    // Keep the launcher's windowed size even when the tour starts maximized.
    class BenchmarkWindow
    {
      public:
        void Enter(GLFWwindow* window);
        void Restore(GLFWwindow* window) const;

      private:
        int m_X = 0;
        int m_Y = 0;
        int m_Width = 0;
        int m_Height = 0;
        bool m_Decorated = false;
        bool m_Maximized = false;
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
        void BenchmarkFrame(OloEngine::Scene& scene);
        void DrawProgress() const;
        void BenchmarkFailed();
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
        // Opens the Credits page; the launcher's --playtest-credits argument uses it
        // so a scripted check can see the credits without clicking.
        void ShowCredits()
        {
            m_ShowCredits = true;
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

        std::optional<Stress::Run> m_Run;
        u32 m_Steps = 0;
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
