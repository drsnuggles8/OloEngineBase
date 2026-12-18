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

#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/Scene.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Simulation/FirstDescent.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#if OLO_WITH_VULKAN
#include "Platform/Vulkan/VulkanDevice.h"
#endif

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>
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
                    StartBenchmark();
                ImGui::SameLine();
                if (ImGui::Button("Feedback (F8)", half))
                    choice = Choice::Feedback;
                if (m_BenchmarkResult == BenchmarkResult::Completed)
                    Menu::Note("Benchmark finished. See the local playtest reports folder.");
                if (m_BenchmarkResult == BenchmarkResult::ReportFailed)
                    Menu::Warning("The benchmark report could not be saved. See OloEngine.log for details.");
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

    // ── The module's app shell (GameAppShell.h, issue #1983) ───────────────
    // OloRuntime calls these through the active module. The session below is the
    // shell's whole state between Start and Close; game thread only.
    namespace
    {
        struct PlaytestSession
        {
            PlaytestShell Shell;
            MenuFlow Menu;
            std::unique_ptr<FeedbackPanel> Feedback;
            // What the launcher drew last frame; the next Frame acts on it.
            PlaytestShell::Choice LastChoice = PlaytestShell::Choice::None;
            u32 LauncherFrames = 0;
            bool OnShell = false;
            bool OnSandbox = false;
            bool Smoke = false;
            bool SmokeDescent = false;
            bool StartDescent = false;
            bool LoadFailed = false;
            u32 DescentFrames = 0;
            bool Benchmark = false;
        };

        std::optional<PlaytestSession> s_Session;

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
            if (!started)
            {
                // Only a scene the launcher asked for is reported refused.
                s_Session->Shell.ShowLoadError();
                s_Session->StartDescent = false;
                s_Session->LoadFailed = true;
                return;
            }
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
                return GameAppShellRequest::Fail("[Playtest] The benchmark report could not be saved.");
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
            if (!session.OnShell)
            {
                if (session.OnSandbox && session.SmokeDescent)
                    ++session.DescentFrames;
                (void)session.Menu.Draw(session.OnSandbox, session.Shell.Settings());
                session.Feedback->Draw(session.Shell.BuildId(), session.Shell.ContentFingerprint());
                return;
            }
            if (session.Benchmark && session.LauncherFrames == 0)
                session.Shell.StartBenchmark();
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
