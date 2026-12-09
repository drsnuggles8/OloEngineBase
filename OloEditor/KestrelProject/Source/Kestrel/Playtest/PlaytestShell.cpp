#include "OloEnginePCH.h"

#include "PlaytestShell.h"

#include "OloEngine/Core/Application.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Core/FileSystem.h"
#include "OloEngine/Core/FrameTimeTail.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Memory/GenericPlatformMemory.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/Debug/RendererMemoryTracker.h"
#include "OloEngine/Renderer/Renderer3D.h"

#if OLO_WITH_VULKAN
#include "Platform/Vulkan/VulkanDevice.h"
#endif

#if __has_include("../Time/KestrelClockSystem.h")
#include "../Time/KestrelClockComponent.h"
#include "../Time/KestrelClockSystem.h"
#define OLO_KESTREL_HAS_CLOCK 1
#endif

#include <algorithm>
#include <cmath>
#include <glad/gl.h>
#include <imgui.h>
#include <nlohmann/json.hpp>
#include <random>
#include <yaml-cpp/yaml.h>

namespace Kestrel
{
    using namespace OloEngine;

    namespace
    {
        constexpr auto kBenchmarkDuration = std::chrono::minutes(2);

        template<typename Host>
        std::string ReadContentFingerprint()
        {
            if constexpr (requires { Host::GetActiveContentFingerprint(); })
            {
                if (const auto fingerprint = Host::GetActiveContentFingerprint())
                    return fingerprint->ToString();
            }
            return {};
        }

        std::string ReadGLString(GLenum token)
        {
            if (const auto* value = glGetString(token))
                return reinterpret_cast<const char*>(value);
            return {};
        }

        nlohmann::json TextOrNull(const std::string& value)
        {
            return value.empty() ? nlohmann::json(nullptr) : nlohmann::json(value);
        }

        nlohmann::json BytesOrNull(u64 value)
        {
            return value == 0 ? nlohmann::json(nullptr) : nlohmann::json(value);
        }
    } // namespace

    void PlaytestShell::Start(std::string buildId, std::string commit, const std::filesystem::path& creditsFile)
    {
        m_BuildId = std::move(buildId);
        m_Commit = std::move(commit);
        m_Fingerprint = ReadContentFingerprint<GameModuleHost>();
        OLO_CORE_INFO("[Playtest] Content fingerprint: {}", m_Fingerprint.empty() ? "unavailable" : m_Fingerprint);
        m_Preset = QualityPresetToString(Project::GetActive()->GetConfig().QualityTiering.Preset);
        if (Renderer::GetAPI() == RendererAPI::API::OpenGL)
        {
            m_Backend = "OpenGL";
            m_GPU = ReadGLString(GL_RENDERER);
            m_Driver = ReadGLString(GL_VERSION);
        }
#if OLO_WITH_VULKAN
        else if (const auto* device = VulkanDevice::Get(); device && Renderer::GetAPI() == RendererAPI::API::Vulkan)
        {
            m_Backend = "Vulkan";
            VkPhysicalDeviceDriverProperties driver{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES };
            VkPhysicalDeviceProperties2 properties{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &driver };
            vkGetPhysicalDeviceProperties2(device->GetPhysicalDevice(), &properties);
            m_GPU = properties.properties.deviceName;
            m_Driver = driver.driverInfo;
            if (m_Driver.empty())
                m_Driver = std::to_string(properties.properties.driverVersion);
        }
#endif

        try
        {
            if (std::filesystem::is_regular_file(creditsFile))
            {
                const auto credits = YAML::LoadFile(creditsFile.string())["Attributions"];
                if (!credits.IsSequence() || credits.size() == 0)
                    throw std::runtime_error("Attributions must be a nonempty sequence");
                for (const auto& entry : credits)
                {
                    Credit credit{ entry["Notice"].as<std::string>(), entry["Disclaimer"].as<std::string>(""),
                                   entry["SourceUrl"].as<std::string>(""), entry["LicenceUrl"].as<std::string>("") };
                    if (credit.Notice.empty())
                        throw std::runtime_error("A credit requires a Notice");
                    m_Credits.push_back(std::move(credit));
                }
                OLO_CORE_INFO("[Playtest] Loaded {} credit entries", m_Credits.size());
            }
        }
        catch (const std::exception& error)
        {
            m_Credits.clear();
            OLO_CORE_ERROR("[Playtest] Credits could not be read: {}", error.what());
        }

        m_Start = Clock::now();
    }

    void PlaytestShell::OnFrame([[maybe_unused]] const Scene& scene)
    {
        const auto now = Clock::now();
        const auto& window = Application::Get().GetWindow();
        m_Width = window.GetFramebufferWidth();
        m_Height = window.GetFramebufferHeight();
        m_Path = ToToken(Renderer3D::GetRendererSettings().Path);
#if OLO_KESTREL_HAS_CLOCK
        if (const auto* clock = Kestrel::Clock::Find(scene); clock && clock->Pacing.Initialized)
            m_SimulationSpeed = clock->Pacing.Speed;
#endif
        if (m_LastFrame != Clock::time_point{})
        {
            const auto ms = std::chrono::duration<f32, std::milli>(now - m_LastFrame).count();
            if (ms > 0.0f && std::isfinite(ms))
            {
                m_SessionSamples.Add(ms);
                if (m_BenchmarkStart != Clock::time_point{})
                    m_BenchmarkSamples.Add(ms);
            }
        }
        m_LastFrame = now;

        if (m_BenchmarkStart != Clock::time_point{} && now - m_BenchmarkStart >= kBenchmarkDuration)
        {
            const bool written = WriteReport("benchmark", { m_BenchmarkSamples.GetData(), static_cast<sizet>(m_BenchmarkSamples.Num()) },
                                             std::chrono::duration<f64>(now - m_BenchmarkStart).count());
            m_BenchmarkSamples.Reset();
            m_BenchmarkStart = {};
            m_BenchmarkResult = written ? BenchmarkResult::Completed : BenchmarkResult::ReportFailed;
        }
    }

    void PlaytestShell::Finish()
    {
        if (m_Start == Clock::time_point{})
            return;
        (void)WriteReport("session", { m_SessionSamples.GetData(), static_cast<sizet>(m_SessionSamples.Num()) },
                          std::chrono::duration<f64>(Clock::now() - m_Start).count());
        m_Start = {};
    }

    void PlaytestShell::StartBenchmark()
    {
        m_BenchmarkResult = BenchmarkResult::Pending;
        m_BenchmarkStart = Clock::now();
        m_LastFrame = m_BenchmarkStart;
        RendererMemoryTracker::GetInstance().BeginPeakWindow();
        OLO_CORE_INFO("[Playtest] Benchmark started on the shell scene");
    }

    bool PlaytestShell::WriteReport(std::string_view mode, std::span<f32> samples, f64 seconds) const
    {
        try
        {
            const auto profile = Env::Get("LOCALAPPDATA");
            if (!profile || profile->empty())
                throw std::runtime_error("LOCALAPPDATA is unavailable");

            const auto directory = std::filesystem::path(*profile) / "KESTREL" / "PlaytestReports";
            std::random_device random;
            const auto reportId = (static_cast<u64>(random()) << 32u) | random();
            const auto name = std::format("{}-{:016x}", mode, reportId);
            const auto destination = directory / (name + ".json");

            std::ranges::sort(samples);
            const auto percentile = [samples](f32 rank)
            {
                return samples.empty() ? nlohmann::json(nullptr) : nlohmann::json(NearestRankPercentile(samples, rank));
            };
            const auto gpu = RendererMemoryTracker::GetInstance().BuildReport().Gpu;
            const bool benchmark = mode == "benchmark";
            const auto peakGPU = benchmark ? gpu.WindowPeakBytes : gpu.PeakBytes;
            const nlohmann::json report{
                { "schemaVersion", 1 },
                { "mode", mode },
                { "benchmarkScene", benchmark ? nlohmann::json("KestrelShell") : nlohmann::json(nullptr) },
                { "elapsedSeconds", seconds },
                { "buildId", m_BuildId },
                { "commit", m_Commit },
                { "contentFingerprint", TextOrNull(m_Fingerprint) },
                { "gpu", TextOrNull(m_GPU) },
                { "driver", TextOrNull(m_Driver) },
                { "backend", TextOrNull(m_Backend) },
                { "preset", TextOrNull(m_Preset) },
                { "renderingPath", TextOrNull(m_Path) },
                { "resolution", { { "width", m_Width }, { "height", m_Height } } },
                { "frameCount", samples.size() },
                { "frameTimeMs", { { "p50", percentile(0.50f) }, { "p95", percentile(0.95f) }, { "p99", percentile(0.99f) } } },
                { "peakTrackedVramBytes", BytesOrNull(peakGPU) },
                { "peakProcessLifetimeRamBytes", BytesOrNull(FPlatformMemory::GetStats().PeakUsedPhysical) },
                { "population", nullptr },
                { "simulationSpeed", m_SimulationSpeed ? nlohmann::json(*m_SimulationSpeed) : nlohmann::json(nullptr) }
            };
            const auto json = report.dump(2, ' ', false, nlohmann::json::error_handler_t::replace) + '\n';
            AtomicWriteOptions options;
            options.CreateParentDirectories = true;
            if (!FileSystem::WriteFileAtomically(destination, json, options))
                return false;
            OLO_CORE_INFO("[Playtest] Wrote {}", destination.filename().string());
            return true;
        }
        catch (const std::exception& error)
        {
            OLO_CORE_WARN("[Playtest] Could not write {} report: {}", mode, error.what());
            return false;
        }
    }

    PlaytestShell::Choice PlaytestShell::Draw()
    {
        const auto* viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(viewport->GetWorkCenter(), ImGuiCond_Always, { 0.5f, 0.5f });
        ImGui::SetNextWindowSize({ std::min(620.0f, viewport->WorkSize.x), std::min(490.0f, viewport->WorkSize.y) });
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, { 24.0f, 20.0f });
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, { 10.0f, 10.0f });
        ImGui::PushStyleColor(ImGuiCol_WindowBg, { 0.06f, 0.09f, 0.13f, 1.0f });
        constexpr auto flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse |
                               ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings;

        Choice choice = Choice::None;
        if (ImGui::Begin("##KestrelPlaytest", nullptr, flags))
        {
            ImGui::PushFont(nullptr, 25.0f);
            ImGui::TextUnformatted("KESTREL Playtest");
            ImGui::PopFont();
            ImGui::TextWrapped("Build %s", m_BuildId.c_str());
            ImGui::TextWrapped("Commit %s", m_Commit.c_str());
            ImGui::TextWrapped("Content %s", m_Fingerprint.empty() ? "unavailable" : m_Fingerprint.c_str());
            ImGui::Separator();

            if (m_BenchmarkStart != Clock::time_point{})
            {
                const auto remaining = kBenchmarkDuration - (Clock::now() - m_BenchmarkStart);
                const auto seconds = std::chrono::ceil<std::chrono::seconds>(remaining).count();
                ImGui::Text("Benchmark in progress. %lld seconds remaining.", std::max(0LL, static_cast<long long>(seconds)));
            }
            else if (m_ShowCredits)
            {
                if (ImGui::Button("Back"))
                    m_ShowCredits = false;
                if (m_Credits.empty())
                    ImGui::TextUnformatted("No terrain credits were supplied with this build.");
                for (const auto& credit : m_Credits)
                {
                    ImGui::TextWrapped("%s", credit.Notice.c_str());
                    if (!credit.Disclaimer.empty())
                        ImGui::TextWrapped("%s", credit.Disclaimer.c_str());
                    if (!credit.SourceUrl.empty())
                        ImGui::TextWrapped("Source: %s", credit.SourceUrl.c_str());
                    if (!credit.LicenceUrl.empty())
                        ImGui::TextWrapped("Licence: %s", credit.LicenceUrl.c_str());
                    ImGui::Separator();
                }
            }
            else if (m_ShowSaves)
            {
                if (ImGui::Button("Back"))
                    m_ShowSaves = false;
                if (m_LoadError)
                    ImGui::TextWrapped("This save could not be restored. Choose another save or start a new sandbox.");
                if (m_Saves.empty())
                    ImGui::TextWrapped("No readable saves found. Start a new sandbox or place a supported save in the Saves folder.");
                for (const auto& save : m_Saves)
                {
                    const auto slot = save.FilePath.stem().string();
                    ImGui::PushID(slot.c_str());
                    if (ImGui::Button("Load"))
                    {
                        m_SaveSlot = slot;
                        choice = Choice::Continue;
                    }
                    ImGui::SameLine();
                    ImGui::TextWrapped("%s", save.Metadata.DisplayName.empty() ? slot.c_str() : save.Metadata.DisplayName.c_str());
                    ImGui::PopID();
                }
            }
            else
            {
                constexpr ImVec2 buttonSize{ 220.0f, 34.0f };
                if (ImGui::Button("New sandbox", buttonSize))
                    choice = Choice::NewSandbox;
                ImGui::SameLine();
                ImGui::TextUnformatted("F5 to quick-save in game");
                if (m_LoadError)
                    ImGui::TextWrapped("The sandbox could not be started. See OloEngine.log for details.");
                if (ImGui::Button("Continue", buttonSize))
                {
                    m_Saves = SaveGameManager::EnumerateSaves();
                    m_ShowSaves = true;
                    m_LoadError = false;
                }
                if (ImGui::Button("Benchmark", buttonSize))
                    StartBenchmark();
                if (m_BenchmarkResult == BenchmarkResult::Completed)
                    ImGui::TextUnformatted("Benchmark finished. See the local playtest reports folder.");
                if (m_BenchmarkResult == BenchmarkResult::ReportFailed)
                    ImGui::TextWrapped("The benchmark report could not be saved. See OloEngine.log for details.");
                if (ImGui::Button("Credits", buttonSize))
                    m_ShowCredits = true;
                if (ImGui::Button("Quit", buttonSize))
                    choice = Choice::Quit;
            }
        }
        ImGui::End();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(2);
        return choice;
    }

    void PlaytestShell::ShowLoadError()
    {
        m_LoadError = true;
    }
} // namespace Kestrel
