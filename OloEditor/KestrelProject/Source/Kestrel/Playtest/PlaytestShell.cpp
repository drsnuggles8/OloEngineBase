#include "OloEnginePCH.h"

#include "PlaytestShell.h"
#include "PlaytestFeedback.h"
#include "Kestrel/Playtest/MenuFlow.h"
#include "Kestrel/Playtest/MenuStyle.h"

#include "OloEngine/Core/Application.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Core/FileSystem.h"
#include "OloEngine/Core/FrameTimeTail.h"
#include "OloEngine/Core/Input.h"
#include "OloEngine/Core/KeyCodes.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Memory/GenericPlatformMemory.h"
#include "OloEngine/Project/GameModule/GameAppShell.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/Debug/RendererMemoryTracker.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#include "OloEngine/Task/NamedThreads.h"
#include "OloEngine/Utils/PlatformUtils.h"
#include "Platform/Windows/WindowsHWrapper.h"

#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/Scene.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Simulation/FirstDescent.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#if OLO_WITH_VULKAN
#include "Platform/Vulkan/VulkanDevice.h"
#include "Platform/Vulkan/VulkanCapabilities.h"
#include "Platform/Vulkan/VulkanCapabilityReportText.h"
#endif

#include <algorithm>
#include <cmath>
#include <numeric>
#include <optional>
#include <utility>
#include <glad/gl.h>
#include <GLFW/glfw3.h>
#include <imgui.h>
#include <nlohmann/json.hpp>
#include <random>
#include <yaml-cpp/yaml.h>

namespace Kestrel
{
    using namespace OloEngine;

    namespace
    {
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
            // The credits carry licence notices: a package without them is broken, not quiet.
            if (!std::filesystem::is_regular_file(creditsFile))
                throw std::runtime_error("missing " + creditsFile.string());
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
        catch (const std::exception& error)
        {
            m_Credits.clear();
            OLO_CORE_ERROR("[Playtest] Credits could not be read: {}", error.what());
        }

        m_Start = Clock::now();
    }

    void PlaytestShell::OnFrame(const Scene& scene)
    {
        if (auto content = GameModuleHost::GetSceneContent(scene); content != m_SceneContent)
        {
            m_Fingerprint = content && content->Database ? content->Database->GetFingerprint().ToString() : std::string{};
            m_SceneContent = std::move(content);
            OLO_CORE_INFO("[Playtest] Content fingerprint: {}", m_Fingerprint.empty() ? "unavailable" : m_Fingerprint);
        }
        const auto now = Clock::now();
        const auto& window = Application::Get().GetWindow();
        m_Width = window.GetFramebufferWidth();
        m_Height = window.GetFramebufferHeight();
        m_Path = ToToken(Renderer3D::GetRendererSettings().Path);
        if (const auto* clock = Kestrel::Clock::Find(scene); clock && clock->Pacing.Initialized)
            m_SimulationSpeed = clock->Pacing.Speed;
        if (m_LastFrame != Clock::time_point{})
        {
            m_FrameMs = std::chrono::duration<f32, std::milli>(now - m_LastFrame).count();
            if (m_FrameMs > 0.0f && std::isfinite(m_FrameMs))
                m_SessionSamples.Add(m_FrameMs);
        }
        m_LastFrame = now;
    }

    bool BenchmarkPass::Advance(f32 intervalMs)
    {
        if (Steps > Warmup)
        {
            if (!std::isfinite(intervalMs) || intervalMs <= 0.0f)
                throw std::runtime_error("Invalid benchmark frame interval");
            Samples.at(Steps - Warmup - 1) = intervalMs;
        }
        if (Steps == Warmup + Stress::PassFrames)
            return true;
        ++Steps;
        return false;
    }

    void PlaytestShell::BenchmarkFailed()
    {
        m_Run.reset();
        m_BenchmarkResult = BenchmarkResult::ReportFailed;
    }

    void PlaytestShell::BenchmarkFrame(Scene& scene)
    {
        // OnFrame sampled the actual framebuffer for the frame just drawn.
        if (m_Width != Stress::Width || m_Height != Stress::Height)
            throw std::runtime_error(std::format("Expected a 1920x1080 framebuffer, got {}x{}. Keep the benchmark window at its original size.", m_Width, m_Height));

        const bool start = m_BenchmarkResult == BenchmarkResult::StartView;
        auto& pass = start ? m_StartView : m_BusiestView;
        if (!start && !m_Run)
            m_Run.emplace().Start(scene, {});

        const u32 step = pass.Steps;
        if (pass.Advance(m_FrameMs))
        {
            pass.PeakVram = RendererMemoryTracker::GetInstance().BuildReport().Gpu.WindowPeakBytes;
            if (start)
            {
                pass.Speed = m_SimulationSpeed;
                m_BenchmarkResult = BenchmarkResult::BusiestView;
                OLO_CORE_INFO("[Playtest] Start view complete, opening KestrelStress");
                return;
            }
            pass.Speed = 1;
            m_BenchmarkResult = WriteReport(true) ? BenchmarkResult::Completed : BenchmarkResult::ReportFailed;
            m_Run.reset();
            return;
        }
        if (step == BenchmarkPass::Warmup)
            RendererMemoryTracker::GetInstance().BeginPeakWindow();
        if (start)
            return;

        const u32 index = step < BenchmarkPass::Warmup ? 0u : step - BenchmarkPass::Warmup;
        const auto pose = Stress::Camera("tour", index, Stress::PassFrames);
        if (step < BenchmarkPass::Warmup)
            m_Run->Prime(scene, pose);
        else
        {
            m_Run->Step(scene, pose, Stress::FixedStep);
            m_MinActive = std::min(m_MinActive, m_Run->Counts().Active());
            m_SimulationTotal += m_Run->SimulationMs();
        }
    }

    void PlaytestShell::DrawProgress() const
    {
        const bool start = m_BenchmarkResult == BenchmarkResult::StartView;
        const auto steps = start ? m_StartView.Steps : m_BusiestView.Steps;
        ImGui::SetNextWindowPos({ 16, 94 }, ImGuiCond_Always);
        ImGui::Begin("Slice Valley", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoDecoration);
        ImGui::Text("Benchmark   %s   %u / %u", start ? "1/2 Start view" : "2/2 Busiest view",
                    steps > BenchmarkPass::Warmup ? steps - BenchmarkPass::Warmup : 0u, Stress::PassFrames);
        ImGui::End();
    }

    void PlaytestShell::Finish()
    {
        if (m_Start == Clock::time_point{})
            return;
        (void)WriteReport(false);
        m_Start = {};
    }

    void PlaytestShell::StartBenchmark()
    {
        m_BenchmarkResult = BenchmarkResult::StartView;
        m_StartView = {};
        m_BusiestView = {};
        m_SimulationSpeed.reset();
        m_ReportPath.clear();
        m_ReportText.clear();
        m_LoadError = false;
        m_MinActive = std::numeric_limits<u32>::max();
        m_SimulationTotal = 0;
        // Never start the headless device probe over a running Vulkan device.
#if OLO_WITH_VULKAN
        if (Renderer::GetAPI() == RendererAPI::API::Vulkan)
        {
            const auto report = VulkanCapabilities::Evaluate(VulkanDevice::Get()->GetPhysicalDevice());
            m_Capability = std::format("{} API {}.{}.{}; ADR 0010 {}", report.DeviceName, VK_API_VERSION_MAJOR(report.ApiVersion),
                                       VK_API_VERSION_MINOR(report.ApiVersion), VK_API_VERSION_PATCH(report.ApiVersion), report.Satisfied);
            for (const auto& requirement : report.Requirements)
                m_Capability += std::format("\n{} {}", requirement.Name, requirement.Met);
        }
        else
            m_Capability = VulkanCapabilityReportText::Build();
#else
        m_Capability = "Unavailable in this build";
#endif
        OLO_CORE_INFO("[Playtest] Capability check complete, opening KestrelStart");
    }

    namespace
    {
        nlohmann::json FrameSummary(std::span<f32> samples, f64 seconds, u64 peak, std::optional<u32> speed)
        {
            std::ranges::sort(samples);
            const auto percentile = [samples](f32 rank)
            {
                return samples.empty() ? nlohmann::json(nullptr) : nlohmann::json(NearestRankPercentile(samples, rank));
            };
            return {
                { "elapsedSeconds", seconds },
                { "frameCount", samples.size() },
                { "frameTimeMs", { { "p50", percentile(0.50f) }, { "p95", percentile(0.95f) }, { "p99", percentile(0.99f) } } },
                { "peakTrackedVramBytes", BytesOrNull(peak) },
                { "population", nullptr },
                { "simulationSpeed", speed ? nlohmann::json(*speed) : nlohmann::json(nullptr) }
            };
        }

        nlohmann::json ViewSummary(const char* scene, BenchmarkPass& pass)
        {
            const f64 seconds = std::accumulate(pass.Samples.begin(), pass.Samples.end(), 0.0) / 1000.0;
            auto view = FrameSummary(pass.Samples, seconds, pass.PeakVram, pass.Speed);
            view["benchmarkScene"] = scene;
            return view;
        }
    } // namespace

    bool PlaytestShell::WriteReport(bool benchmark)
    {
        const auto* mode = benchmark ? "benchmark" : "session";
        try
        {
            const auto profile = Env::Get("LOCALAPPDATA");
            if (!profile || profile->empty())
                throw std::runtime_error("LOCALAPPDATA is unavailable");

            const auto directory = std::filesystem::absolute(*profile) / "KESTREL" / "PlaytestReports";
            std::random_device random;
            const auto reportId = (static_cast<u64>(random()) << 32u) | random();
            const auto name = std::format("{}-{:016x}", mode, reportId);
            const auto destination = directory / (name + ".json");

            nlohmann::json report{
                { "schemaVersion", benchmark ? 3 : 1 },
                { "mode", mode },
                { "buildId", m_BuildId },
                { "commit", m_Commit },
                { "contentFingerprint", TextOrNull(m_Fingerprint) },
                { "gpu", TextOrNull(m_GPU) },
                { "driver", TextOrNull(m_Driver) },
                { "backend", TextOrNull(m_Backend) },
                { "preset", TextOrNull(m_Preset) },
                { "renderingPath", TextOrNull(m_Path) },
                { "resolution", { { "width", m_Width }, { "height", m_Height } } },
                { "peakProcessLifetimeRamBytes", BytesOrNull(FPlatformMemory::GetStats().PeakUsedPhysical) }
            };
            if (benchmark)
            {
                report["capability"] = m_Capability;
                report["startView"] = ViewSummary("KestrelStart", m_StartView);
                auto& busiest = report["busiestView"];
                busiest = ViewSummary("KestrelStress", m_BusiestView);
                busiest["population"] = m_MinActive;
                const auto& work = m_Run->Counts();
                busiest["work"] = { { "fixture", "kestrel.cp1.guests" }, { "seed", Stress::Seed }, { "arm", "Full" }, { "camera", "tour" }, { "simulatedSecond", work.Second }, { "events", work.Events }, { "rides", work.Rides }, { "queued", work.Queued }, { "riding", work.Riding }, { "revenueMinor", work.Revenue }, { "submittedToCrowd", m_Run->Members() }, { "simulationCpuMs", m_SimulationTotal } };
            }
            else
            {
                report["benchmarkScene"] = nullptr;
                report.update(FrameSummary({ m_SessionSamples.GetData(), static_cast<sizet>(m_SessionSamples.Num()) },
                                           std::chrono::duration<f64>(Clock::now() - m_Start).count(),
                                           RendererMemoryTracker::GetInstance().BuildReport().Gpu.PeakBytes, m_SimulationSpeed));
            }
            const auto json = report.dump(2, ' ', false, nlohmann::json::error_handler_t::replace) + '\n';
            AtomicWriteOptions options;
            options.CreateParentDirectories = true;
            if (!FileSystem::WriteFileAtomically(destination, json, options))
                return false;
            const auto utf8 = destination.u8string();
            const std::string path(utf8.begin(), utf8.end());
            OLO_CORE_INFO("[Playtest] Wrote {}", path);
            if (benchmark)
            {
                m_ReportPath = destination;
                m_ReportText = path;
            }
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
        if (m_Settings.IsOpen())
        {
            m_Settings.Draw();
            return Choice::None;
        }
        const auto* viewport = ImGui::GetMainViewport();
        Menu::ScopedStyle style(viewport->WorkSize.y);
        const f32 scale = style.Scale();
        ImGui::SetNextWindowPos(viewport->GetWorkCenter(), ImGuiCond_Always, { 0.5f, 0.5f });
        // The Credits page is wider and uses the window's height, so every licence notice
        // fits without scrolling; the text scales with the window, so this holds at any size.
        const bool page = m_ShowCredits || m_ShowSaves;
        const f32 width = m_ShowCredits ? 1100.0f * scale : (page ? 760.0f : 520.0f) * scale;
        const f32 height = m_ShowCredits ? viewport->WorkSize.y * 0.94f : 0.0f;
        ImGui::SetNextWindowSize({ std::min(width, viewport->WorkSize.x * 0.95f), std::min(height, viewport->WorkSize.y) });
        constexpr auto flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse |
                               ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings;
        // A height of 0 fits the window to its content each frame; the width stays fixed so
        // full-width buttons and wrapped notes have a width to fill.
        Choice choice = Choice::None;
        if (ImGui::Begin("##KestrelPlaytest", nullptr, flags))
        {
            Menu::Heading(m_ShowCredits ? "Credits" : m_ShowSaves ? "Load"
                                                                  : "KESTREL",
                          page ? 1.6f : 2.6f);
            if (!page)
                Menu::Note("Vertical slice playtest");
            ImGui::Spacing();

            if (m_ShowCredits)
            {
                if (ImGui::Button("Back"))
                    m_ShowCredits = false;
                if (m_Credits.empty())
                    ImGui::TextWrapped("The credits could not be read. See OloEngine.log for details.");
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
                // The scroll range comes from the previous frame's layout, so report on the second frame.
                if (++m_CreditsFrames == 2)
                    OLO_CORE_INFO("[Playtest] Credits page shows {} entries, {}", m_Credits.size(),
                                  ImGui::GetScrollMaxY() > 0.5f ? "scrolling" : "all visible");
            }
            else if (m_ShowSaves)
            {
                if (ImGui::Button("Back"))
                    m_ShowSaves = false;
                if (m_LoadError)
                {
                    // The manager's reason names the versions and where the save was
                    // copied (#1755); the generic line covers a failure it did not see.
                    const std::string& reason = SaveGameManager::GetLastLoadFailure().Message;
                    ImGui::TextWrapped("%s Choose another save or start a new sandbox.",
                                       reason.empty() ? "This save could not be restored." : reason.c_str());
                }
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
                    const char* name = save.Metadata.DisplayName.empty() ? slot.c_str() : save.Metadata.DisplayName.c_str();
                    if (save.Compatible)
                        ImGui::TextWrapped("%s", name);
                    else
                        ImGui::TextWrapped("%s: cannot be loaded (%s)", name, save.IncompatibleReason.c_str());
                    ImGui::PopID();
                }
            }
            else
            {
                const ImVec2 button{ -1.0f, 0.0f };
                if (ImGui::Button("New sandbox", button))
                    choice = Choice::NewSandbox;
                if (ImGui::Button("First Descent lab", button))
                    choice = Choice::FirstDescent;
                Menu::Note("The lab starts in 1950 with test operators provided. F5 quick-saves in game.");
                if (m_LoadError)
                    Menu::Warning("The game could not be started. See OloEngine.log for details.");
                ImGui::BeginDisabled(!m_Newest);
                if (ImGui::Button("Continue", button) && m_Newest)
                {
                    m_SaveSlot = m_Newest->FilePath.stem().string();
                    choice = Choice::Continue;
                }
                ImGui::EndDisabled();
                if (m_Newest)
                {
                    const auto& name = m_Newest->Metadata.DisplayName;
                    Menu::Note(("Newest save: " + (name.empty() ? m_Newest->FilePath.stem().string() : name)).c_str());
                }
                if (ImGui::Button("Load", button))
                {
                    m_Saves = SaveGameManager::EnumerateSaves();
                    m_ShowSaves = true;
                    m_LoadError = false;
                }
                if (ImGui::Button("Settings", button))
                    m_Settings.Open();
                if (ImGui::Button("Credits", button))
                    m_ShowCredits = true;
                if (ImGui::Button("Quit", button))
                    choice = Choice::Quit;

                ImGui::Spacing();
                ImGui::Separator();
                Menu::Note("Playtest tools");
                const ImVec2 half{ (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f, 0.0f };
                if (ImGui::Button("Benchmark", half))
                    choice = Choice::Benchmark;
                ImGui::SameLine();
                if (ImGui::Button("Feedback (F8)", half))
                    choice = Choice::Feedback;
                if (m_BenchmarkResult == BenchmarkResult::Completed)
                {
                    if (ImGui::Button("Open folder", half))
                        FileDialogs::ShowInFileManager(m_ReportPath);
                    Menu::Note("Benchmark finished. Report saved to:");
                    Menu::Note(m_ReportText.c_str());
                }
                if (m_BenchmarkResult == BenchmarkResult::ReportFailed)
                    Menu::Warning("Benchmark failed. Keep the window at 1920x1080 and check OloEngine.log for details.");
                Menu::Note(std::format("Build {}  |  commit {}  |  content {}", m_BuildId, m_Commit,
                                       m_Fingerprint.empty() ? "unavailable" : m_Fingerprint)
                               .c_str());
            }
        }
        ImGui::End();
        return choice;
    }

    void PlaytestShell::RefreshSaves()
    {
        m_Newest.reset();
        for (auto& save : SaveGameManager::EnumerateSaves())
        {
            if (save.Compatible && (!m_Newest || save.Metadata.TimestampUTC > m_Newest->Metadata.TimestampUTC))
                m_Newest = std::move(save);
        }
    }

    bool PlaytestShell::SelectNewestSave()
    {
        if (!m_Newest)
            return false;
        m_SaveSlot = m_Newest->FilePath.stem().string();
        return true;
    }

    bool PlaytestShell::OnEscape()
    {
        if (m_Settings.IsOpen())
            m_Settings.OnEscape();
        else if (m_ShowCredits)
            m_ShowCredits = false;
        else if (m_ShowSaves)
            m_ShowSaves = false;
        else
            return false;
        return true;
    }

    void PlaytestShell::ShowLoadError()
    {
        m_LoadError = true;
    }

    void BenchmarkWindow::Enter(GLFWwindow* window)
    {
        // An exclusive full-screen window (#1759) would take the size below as a new monitor
        // mode. Leave the monitor first, which gives it back its desktop mode, and take the
        // exclusive mode back in Restore.
        m_Monitor = glfwGetWindowMonitor(window);
        if (m_Monitor)
        {
            // A full-screen window's size is its mode; the rate needs the monitor's answer.
            glfwGetWindowSize(window, &m_ModeWidth, &m_ModeHeight);
            const GLFWvidmode* mode = glfwGetVideoMode(m_Monitor);
            m_ModeRefresh = mode ? mode->refreshRate : GLFW_DONT_CARE;
            int monitorX = 0;
            int monitorY = 0;
            glfwGetMonitorPos(m_Monitor, &monitorX, &monitorY);
            glfwSetWindowMonitor(window, nullptr, monitorX, monitorY, Stress::Width, Stress::Height, GLFW_DONT_CARE);
        }
        m_Maximized = glfwGetWindowAttrib(window, GLFW_MAXIMIZED) == GLFW_TRUE;
        if (m_Maximized)
            glfwRestoreWindow(window);
        glfwGetWindowPos(window, &m_X, &m_Y);
        glfwGetWindowSize(window, &m_Width, &m_Height);
        m_Decorated = glfwGetWindowAttrib(window, GLFW_DECORATED) == GLFW_TRUE;

        // A 1080p desktop has no spare height for the caption and borders.
        // Stay windowed so the benchmark never changes the user's display mode.
        const POINT center{ m_X + m_Width / 2, m_Y + m_Height / 2 };
        MONITORINFO display{};
        display.cbSize = sizeof(display);
        glfwSetWindowAttrib(window, GLFW_DECORATED, GLFW_FALSE);
        if (GetMonitorInfoW(MonitorFromPoint(center, MONITOR_DEFAULTTONEAREST), &display))
        {
            const auto& bounds = display.rcMonitor;
            const int x = bounds.left + std::max(0L, bounds.right - bounds.left - static_cast<int>(Stress::Width)) / 2;
            const int y = bounds.top + std::max(0L, bounds.bottom - bounds.top - static_cast<int>(Stress::Height)) / 2;
            glfwSetWindowPos(window, x, y);
        }
        glfwSetWindowSize(window, Stress::Width, Stress::Height);
    }

    void BenchmarkWindow::Restore(GLFWwindow* window) const
    {
        if (glfwGetWindowAttrib(window, GLFW_MAXIMIZED) == GLFW_TRUE)
            glfwRestoreWindow(window);
        glfwSetWindowAttrib(window, GLFW_DECORATED, m_Decorated ? GLFW_TRUE : GLFW_FALSE);
        glfwSetWindowPos(window, m_X, m_Y);
        glfwSetWindowSize(window, m_Width, m_Height);
        if (m_Maximized)
            glfwMaximizeWindow(window);
        if (!m_Monitor)
            return;
        // A monitor unplugged during the benchmark is gone, and so is its handle.
        int count = 0;
        GLFWmonitor** monitors = glfwGetMonitors(&count);
        if (std::find(monitors, monitors + count, m_Monitor) != monitors + count)
            glfwSetWindowMonitor(window, m_Monitor, 0, 0, m_ModeWidth, m_ModeHeight, m_ModeRefresh);
        else
            OLO_CORE_WARN("[Playtest] The benchmark's full-screen monitor is gone; the window stays windowed");
    }

    // ── The module's app shell (GameAppShell.h, issue #1983) ───────────────
    // OloRuntime calls these through the active module. The session below is the
    // shell's whole state between Start and Close; game thread only.
    namespace
    {
        struct PlaytestSession
        {
            PlaytestShell Shell;
            MenuFlow Menu;
            std::optional<BenchmarkWindow> PreviousWindow;
            std::unique_ptr<FeedbackPanel> Feedback;
            // What the launcher drew last frame; the next Frame acts on it.
            PlaytestShell::Choice LastChoice = PlaytestShell::Choice::None;
            u32 LauncherFrames = 0;
            bool OnShell = false;
            bool OnSandbox = false;
            bool OnStress = false;
            bool Opening = false;
            bool Smoke = false;
            bool SmokeDescent = false;
            bool StartDescent = false;
            bool LoadFailed = false;
            u32 DescentFrames = 0;
            bool Benchmark = false;
            bool ReturnToLauncher = false;
            bool LauncherFailed = false;
        };

        std::optional<PlaytestSession> s_Session;

        // GLFW calls the resize callbacks synchronously on Windows. Run them
        // between frames, outside Vulkan's command recording for the current scene.
        void QueueBenchmarkResize(bool entering)
        {
            Tasks::EnqueueGameThreadTask([entering]()
                                         {
                if (!s_Session)
                    return;
                auto& previous = s_Session->PreviousWindow;
                auto* window = static_cast<GLFWwindow*>(Application::Get().GetWindow().GetNativeWindow());
                if (entering)
                {
                    previous.emplace().Enter(window);
                }
                else if (previous)
                {
                    previous->Restore(window);
                    previous.reset();
                } }, "KestrelBenchmarkResize");
        }

        [[nodiscard]] bool IsScene(const std::filesystem::path& path, const char* scene)
        {
            return path.filename() == std::filesystem::path(scene).filename();
        }

        GameAppShellStart StartPlaytest(const GameAppShellLaunch& launch, FString& outReason)
        {
            if (!IsScene(launch.StartScene, PlaytestShell::ShellScene))
                return GameAppShellStart::Inactive;
            if (!launch.ScriptAssemblyLoaded || !ScriptEngine::EntityClassExists("Kestrel.StartupSmoke"))
            {
                outReason = "[Playtest] Cannot initialize the KESTREL script assembly.";
                return GameAppShellStart::Refused;
            }
            if (!launch.Interactive)
                return GameAppShellStart::Inactive;

            auto& session = s_Session.emplace();
            session.Shell.Start(std::string(launch.BuildId), std::string(launch.Commit),
                                Project::GetAssetDirectory() / "Credits" / "Credits.yaml");
            session.Feedback = CreatePlaytestFeedback();
            session.Menu.Start(launch);
            session.Shell.RefreshSaves();
            session.Smoke = launch.HasArgument("--playtest-smoke");
            session.SmokeDescent = launch.HasArgument("--playtest-cp1");
            session.Benchmark = launch.HasArgument("--playtest-benchmark");
            if (launch.HasArgument("--playtest-credits"))
                session.Shell.ShowCredits();
            // --playtest-page=<screen> opens the launcher on one screen, for captures (#1759):
            // credits, load, settings-<graphics|display|audio|controls|interface>. The pause
            // menu is MenuFlow's (--playtest-page=pause).
            for (const auto argument : launch.Arguments)
            {
                constexpr std::string_view prefix = "--playtest-page=";
                if (!argument.starts_with(prefix))
                    continue;
                const auto page = argument.substr(prefix.size());
                if (page == "credits")
                    session.Shell.ShowCredits();
                else if (page == "load")
                    session.Shell.ShowSaves();
                else if (page.starts_with("settings-") && SettingsScreen::TabNamed(page.substr(9)))
                    session.Shell.Settings().Open(SettingsScreen::TabNamed(page.substr(9)));
                else if (page != "pause" && page != "main")
                    OLO_CORE_WARN("[Menu] Unknown --playtest-page {}", page);
            }
            return GameAppShellStart::Active;
        }

        void PlaytestSceneChanged(const std::filesystem::path& scene, Scene* started)
        {
            if (!s_Session)
                return;
            s_Session->Opening = false;
            if (!started)
            {
                // Only a scene the launcher asked for is reported refused.
                if (s_Session->Shell.BenchmarkActive())
                {
                    s_Session->Shell.BenchmarkFailed();
                    if (!s_Session->Benchmark)
                    {
                        QueueBenchmarkResize(false);
                        s_Session->ReturnToLauncher = !s_Session->OnShell;
                    }
                    return;
                }
                // A player's return from the pause menu keeps the paused game; only the
                // benchmark's and the scripted checks' returns end the client.
                if (IsScene(scene, PlaytestShell::ShellScene) && s_Session->Menu.ReturnRefused())
                    return;
                if (IsScene(scene, PlaytestShell::ShellScene))
                {
                    s_Session->LauncherFailed = true;
                    return;
                }
                s_Session->Shell.ShowLoadError();
                s_Session->StartDescent = false;
                s_Session->LoadFailed = true;
                return;
            }
            s_Session->OnStress = IsScene(scene, Stress::ScenePath);
            s_Session->OnShell = IsScene(scene, PlaytestShell::ShellScene);
            s_Session->OnSandbox = IsScene(scene, PlaytestShell::SandboxScene);
            if (s_Session->OnShell)
                s_Session->Shell.RefreshSaves();
            s_Session->Menu.SceneStarted(*started, s_Session->OnShell, s_Session->OnSandbox);
        }

        GameAppShellRequest PlaytestFrame(Scene& running)
        {
            if (!s_Session)
                return {};
            auto& session = *s_Session;
            session.Shell.OnFrame(running);
            using Choice = PlaytestShell::Choice;
            using Result = PlaytestShell::BenchmarkResult;
            auto choice = std::exchange(session.LastChoice, Choice::None);
            // An Esc pressed while a scene opens is dropped by MenuFlow::SceneStarted, so it never
            // pauses the scene that opens.
            if (session.Opening)
                return {};
            if (choice == Choice::Benchmark)
            {
                session.Shell.StartBenchmark();
                QueueBenchmarkResize(true);
                session.Opening = true;
                return GameAppShellRequest::Open(PlaytestShell::SandboxScene);
            }
            if (session.LauncherFailed)
                return GameAppShellRequest::Fail("[Playtest] Could not return to the launcher. See OloEngine.log for the report path.");
            if (session.Shell.BenchmarkActive())
            {
                const bool start = session.Shell.GetBenchmarkResult() == Result::StartView;
                try
                {
                    if (start ? !session.OnSandbox : !session.OnStress)
                        throw std::runtime_error("Unexpected scene during benchmark");
                    session.Shell.BenchmarkFrame(running);
                }
                catch (const std::exception& e)
                {
                    OLO_CORE_ERROR("[Playtest] Benchmark failed: {}", e.what());
                    session.Shell.BenchmarkFailed();
                }
                if (start && session.Shell.GetBenchmarkResult() == Result::BusiestView)
                {
                    session.Opening = true;
                    return GameAppShellRequest::Open(Stress::ScenePath);
                }
                if (session.Shell.BenchmarkActive())
                    return {};
                if (!session.Benchmark)
                {
                    QueueBenchmarkResize(false);
                    session.ReturnToLauncher = true;
                }
            }
            if (std::exchange(session.ReturnToLauncher, false))
            {
                session.Opening = true;
                return GameAppShellRequest::Open(PlaytestShell::ShellScene);
            }
            // The pause menu, and the scripted menu checks, which choose like a click would.
            const auto menu = session.Menu.Frame(running, session.OnShell, session.OnSandbox, session.Shell.Settings());
            if (menu.Request)
                return *menu.Request;
            if (menu.Choose == MenuFlow::Choice::NewSandbox)
                choice = Choice::NewSandbox;
            else if (menu.Choose == MenuFlow::Choice::FirstDescent)
                choice = Choice::FirstDescent;
            else if (menu.Choose == MenuFlow::Choice::Continue)
            {
                if (!session.Shell.SelectNewestSave())
                    return GameAppShellRequest::Fail("[Menu] Continue found no save this build can load");
                choice = Choice::Continue;
            }
            const auto benchmark = session.Shell.GetBenchmarkResult();
            if (session.Benchmark && benchmark == Result::ReportFailed)
                return GameAppShellRequest::Fail("[Playtest] Benchmark failed. See OloEngine.log for details.");
            if (choice == Choice::Quit || (session.Benchmark && benchmark == Result::Completed))
                return GameAppShellRequest::Quit();
            if (session.SmokeDescent && session.LoadFailed)
                return GameAppShellRequest::Fail("[Playtest] First Descent could not load.");
            if (session.OnSandbox && std::exchange(session.StartDescent, false))
            {
                // Only an explicit lab start bypasses paid staffing. Continue restores
                // the saved policy. Advance through the night with all listeners.
                auto& commands = running.GetGameState().Commands;
                const auto staff = commands.Submit(running, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 });
                const auto morning = commands.Submit(running, Clock::kAdvanceToCommand, AdvanceToCommand{ FirstDescent::kMorning, 0, 0 });
                if (!staff.Accepted || !morning.Accepted)
                    return GameAppShellRequest::Fail("[Playtest] First Descent lab setup refused.");
            }
            if (session.OnSandbox && session.SmokeDescent)
            {
                const auto* site = Construction::Find(running);
                const auto* lifts = Lifts::Find(running);
                if (session.DescentFrames >= SmokeTestTickCount && site && site->Parcel == FirstDescent::kParcel &&
                    site->TerrainFingerprint && site->Records.IsEmpty() && lifts && lifts->Staffing == Lifts::StaffingPolicy::FixtureSatisfied &&
                    Clock::Now(running) == FirstDescent::kMorning)
                {
                    OLO_CORE_INFO("[Playtest] First Descent rendered and exiting");
                    return GameAppShellRequest::Quit();
                }
            }
            if (choice == Choice::FirstDescent)
            {
                session.StartDescent = true;
                return GameAppShellRequest::Open(PlaytestShell::SandboxScene, {});
            }
            if (choice == Choice::NewSandbox || choice == Choice::Continue)
                return GameAppShellRequest::Open(PlaytestShell::SandboxScene,
                                                 choice == Choice::Continue ? FString(std::string_view(session.Shell.SaveSlot())) : FString{});
            return {};
        }

        void PlaytestDraw()
        {
            if (!s_Session)
                return;
            auto& session = *s_Session;
            if (session.Shell.BenchmarkActive())
            {
                session.Shell.DrawProgress();
                return;
            }
            if (!session.OnShell)
            {
                if (session.OnSandbox && session.SmokeDescent)
                    ++session.DescentFrames;
                (void)session.Menu.Draw(session.OnSandbox, session.Shell.Settings());
                session.Feedback->Draw(session.Shell.BuildId(), session.Shell.ContentFingerprint());
                return;
            }
            if (session.Benchmark && session.LauncherFrames == 0)
                session.LastChoice = PlaytestShell::Choice::Benchmark;
            else if (!session.Opening)
                session.LastChoice = session.Shell.Draw();
            if (session.LastChoice == PlaytestShell::Choice::Feedback)
                session.Feedback->Open();
            session.Feedback->Draw(session.Shell.BuildId(), session.Shell.ContentFingerprint());
            ++session.LauncherFrames;
            if (session.LauncherFrames == SmokeTestTickCount && session.SmokeDescent)
                session.LastChoice = PlaytestShell::Choice::FirstDescent;
            else if (session.LauncherFrames == SmokeTestTickCount && session.Smoke)
            {
                OLO_CORE_INFO("[Playtest] Launcher rendered and exiting");
                session.LastChoice = PlaytestShell::Choice::Quit;
            }
        }

        bool PlaytestKeyPressed(KeyCode key, Scene& running)
        {
            if (s_Session && (s_Session->Shell.BenchmarkActive() || s_Session->Opening || s_Session->ReturnToLauncher))
                return true;
            if (s_Session && key == Key::F8)
            {
                s_Session->Feedback->Open();
                return true;
            }
            if (s_Session && s_Session->Feedback->IsOpen())
                return true;
            if (s_Session && s_Session->Menu.KeyPressed(key, running, s_Session->OnSandbox, s_Session->Shell.Settings()))
                return true;
            if (s_Session && key == Key::Escape && s_Session->OnShell && s_Session->Shell.OnEscape())
                return true;
            if (!s_Session || key != Key::F5 || !s_Session->OnSandbox)
                return false;
            const auto queued = SaveGameManager::QuickSave(running, {},
                                                           [](SaveLoadResult result, const std::string&)
                                                           {
                                                               if (result == SaveLoadResult::Success)
                                                                   OLO_CORE_INFO("[Playtest] Quick save written");
                                                               else
                                                                   OLO_CORE_WARN("[Playtest] Quick save failed ({})", static_cast<int>(result));
                                                           });
            if (queued != SaveLoadResult::Pending)
                OLO_CORE_WARN("[Playtest] Could not queue quick save ({})", static_cast<int>(queued));
            return true;
        }

        void ClosePlaytest()
        {
            if (!s_Session)
                return;
            if (!s_Session->Benchmark)
                s_Session->Shell.Finish();
            s_Session.reset();
        }
    } // namespace

    void RegisterPlaytestShell(GameModuleRegistry& registry)
    {
        GameAppShellHooks hooks;
        hooks.Start = &StartPlaytest;
        hooks.SceneChanged = &PlaytestSceneChanged;
        hooks.Frame = &PlaytestFrame;
        hooks.Draw = &PlaytestDraw;
        hooks.KeyPressed = &PlaytestKeyPressed;
        hooks.Close = &ClosePlaytest;
        registry.SetAppShell(hooks);
    }
} // namespace Kestrel
