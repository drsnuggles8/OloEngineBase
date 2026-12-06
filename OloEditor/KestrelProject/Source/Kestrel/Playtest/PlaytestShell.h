#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/SaveGame/SaveGameManager.h"

#include <chrono>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace OloEngine
{
    class Scene;
}

namespace Kestrel
{
    class PlaytestShell
    {
      public:
        enum class Choice
        {
            None,
            NewSandbox,
            Continue,
            Quit
        };

        static constexpr auto ShellScene = "Scenes/KestrelShell.olo";
        static constexpr auto SandboxScene = "Scenes/KestrelStart.olo";

        void Start(std::string buildId, std::string commit, const std::filesystem::path& creditsFile);
        void OnFrame(const OloEngine::Scene& scene);
        void Finish();
        void StartBenchmark();
        [[nodiscard]] bool BenchmarkComplete() const
        {
            return m_BenchmarkComplete;
        }
        [[nodiscard]] Choice Draw();
        [[nodiscard]] const std::string& SaveSlot() const
        {
            return m_SaveSlot;
        }
        void ShowLoadError();

      private:
        using Clock = std::chrono::steady_clock;

        struct Credit
        {
            std::string Notice;
            std::string Disclaimer;
        };

        void WriteReport(std::string_view mode, std::span<f32> samples, f64 seconds) const;

        std::string m_BuildId;
        std::string m_Commit;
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
        u32 m_Height = 0;
        bool m_ShowCredits = false;
        bool m_ShowSaves = false;
        bool m_LoadError = false;
        bool m_BenchmarkComplete = false;
    };
} // namespace Kestrel
