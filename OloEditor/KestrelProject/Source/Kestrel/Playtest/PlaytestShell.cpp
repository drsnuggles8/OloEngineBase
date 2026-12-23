#include "OloEnginePCH.h"

#include "PlaytestShell.h"
#include "PlaytestFeedback.h"
#include "Kestrel/Playtest/MenuFlow.h"
#include "Kestrel/Playtest/StyledMenu.h"

#include "OloEngine/Core/Application.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Core/FileSystem.h"
#include "OloEngine/Core/FrameTimeTail.h"
#include "OloEngine/Core/Input.h"
#include "OloEngine/Core/KeyCodes.h"
#include "OloEngine/Core/MouseCodes.h"
#include "OloEngine/Events/MouseEvent.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Core/ScopedGameplayInputCapture.h"
#include "OloEngine/Core/UserSettings.h"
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
#include "OloEngine/Scene/SceneTransition.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Simulation/FirstDescent.h"
#include "Kestrel/Simulation/KestrelWorld.h"
#include "Kestrel/Snow/KestrelFairWinter.h"
#include "Kestrel/Snow/KestrelRunSnow.h"
#include "Kestrel/Snow/KestrelSnowpack.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelWeather.h"

#if OLO_WITH_VULKAN
#include "Platform/Vulkan/VulkanDevice.h"
#include "Platform/Vulkan/VulkanCapabilities.h"
#include "Platform/Vulkan/VulkanCapabilityReportText.h"
#endif

#include <algorithm>
#include <cmath>
#include <format>
#include <numeric>
#include <optional>
#include <utility>
#include <glad/gl.h>
#include <GLFW/glfw3.h>
#include <nlohmann/json.hpp>
#include <random>
#include <yaml-cpp/yaml.h>

namespace Kestrel
{
    using namespace OloEngine;

    namespace
    {
        // Why the last load failed, as the save manager worded it.
        [[nodiscard]] std::string LoadFailure()
        {
            const std::string& reason = SaveGameManager::GetLastLoadFailure().Message;
            return reason.empty() ? std::string("This save could not be restored.") : reason;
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
        m_VSync = window.IsVSync();
        m_Preset = Project::GetActive()->GetConfig().QualityTiering.Preset;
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

    void PlaytestShell::DrawProgress(Menu::Ui& ui) const
    {
        const bool start = m_BenchmarkResult == BenchmarkResult::StartView;
        const auto steps = start ? m_StartView.Steps : m_BusiestView.Steps;
        ui.BeginWindow("Benchmark", 560.0f);
        ui.Text(std::format("Benchmark   {}   {} / {}", start ? "1/2 Start view" : "2/2 Busiest view",
                            steps > BenchmarkPass::Warmup ? steps - BenchmarkPass::Warmup : 0u, Stress::PassFrames));
        ui.EndWindow();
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

            // As the frames were drawn: a benchmark's own preset and vsync, not the saved ones.
            const auto machine = ReadMachineIdentity();
            nlohmann::json report{
                // Fields may be added without a new version: the feedback form and its service
                // read only the version and the mode, and refuse a version they do not know.
                { "schemaVersion", benchmark ? 3 : 1 },
                { "mode", mode },
                { "buildId", m_BuildId },
                { "commit", m_Commit },
                { "contentFingerprint", TextOrNull(m_Fingerprint) },
                { "gpu", TextOrNull(m_GPU) },
                { "driver", TextOrNull(m_Driver) },
                { "backend", TextOrNull(m_Backend) },
                { "preset", QualityPresetToString(m_Preset) },
                { "vsync", m_VSync },
                { "machine",
                  { { "processor", TextOrNull(machine.Processor) },
                    { "logicalProcessors", machine.LogicalProcessors },
                    { "physicalRamBytes", BytesOrNull(machine.PhysicalRamBytes) },
                    { "windows", TextOrNull(machine.Windows) } } },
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

    PlaytestShell::Choice PlaytestShell::Draw(Menu::Ui& ui)
    {
        if (m_Settings.IsOpen())
        {
            m_Settings.Draw(ui, /*overGame=*/false);
            return Choice::None;
        }
        Choice choice = Choice::None;
        if (m_ShowCredits)
        {
            // The Credits page uses the screen's height and scrolls when the notices do not fit.
            ui.BeginWindow("Credits", 1280.0f, /*fillHeight=*/true);
            ui.Title("Credits");
            ui.BeginRow(4);
            if (ui.Button("Back"))
                m_ShowCredits = false;
            ui.EndRow();
            ui.BeginScroll("Notices");
            if (m_Credits.empty())
                ui.Text("The credits could not be read. See OloEngine.log for details.");
            for (const auto& credit : m_Credits)
            {
                ui.Text(credit.Notice);
                if (!credit.Disclaimer.empty())
                    ui.Note(credit.Disclaimer);
                if (!credit.SourceUrl.empty())
                    ui.Note("Source: " + credit.SourceUrl);
                if (!credit.LicenceUrl.empty())
                    ui.Note("Licence: " + credit.LicenceUrl);
                ui.Separator();
            }
            ui.EndScroll();
            ui.EndWindow();
            // The scroll range comes from the previous frame's layout, so report on the second frame.
            if (++m_CreditsFrames == 2)
                OLO_CORE_INFO("[Playtest] Credits page shows {} entries, {}", m_Credits.size(), ui.LastScrollOverflowed() ? "scrolling" : "all visible");
            return choice;
        }
        if (m_ShowSaves && m_Deleting)
        {
            DrawDelete(ui);
            return choice;
        }
        if (m_ShowSaves)
        {
            ui.BeginWindow("Load", 900.0f);
            ui.Title("Load");
            ui.BeginRow(4);
            if (ui.Button("Back"))
                m_ShowSaves = false;
            ui.EndRow();
            if (m_LoadError)
            {
                // The manager's reason names the versions and where the save was
                // copied (#1755); the generic line covers a failure it did not see.
                ui.Warning(LoadFailure() + " Choose another save or start a new sandbox.");
            }
            if (!m_DeleteResult.empty())
            {
                if (m_DeleteFailed)
                    ui.Warning(m_DeleteResult);
                else
                    ui.Note(m_DeleteResult);
            }
            ui.BeginScroll("Saves", 560.0f);
            if (m_Saves.empty())
                ui.Text("No readable saves found. Start a new sandbox or place a supported save in the Saves folder.");
            std::string resort;
            bool changed = false;
            for (const auto& save : m_Saves)
            {
                const auto slot = save.FilePath.stem().string();
                if (std::string name = ResortSaves::ResortName(slot); name != resort)
                {
                    if (!resort.empty())
                        ui.Spacing();
                    resort = std::move(name);
                    ui.Caps(resort);
                }
                const auto row = ResortSaves::Describe(save);
                ui.BeginRow(2, 0.8f);
                if (ui.Button(save.Compatible ? row.Label : row.Label + ": cannot be loaded", save.Compatible))
                {
                    // A save that ended since the list was read can have replaced it under the same name.
                    if (save.IsUnchanged())
                    {
                        m_SaveSlot = slot;
                        choice = Choice::Continue;
                    }
                    else
                    {
                        changed = true;
                    }
                }
                if (ui.Button("Delete"))
                    m_Deleting = save;
                ui.EndRow();
                if (!row.Detail.empty())
                    ui.Note(row.Detail);
                if (!save.Compatible)
                    ui.Note(save.IncompatibleReason);
                // The lines above belong to the save over them, not to the next one.
                ui.Spacing(8.0f);
            }
            ui.EndScroll();
            ui.EndWindow();
            if (changed)
            {
                ShowSaves();
                m_DeleteFailed = true;
                m_DeleteResult = "That save has changed since this page was opened. The list is up to date now.";
            }
            return choice;
        }
        if (m_ShowNewSandbox)
            return DrawNewSandbox(ui);

        ui.BeginWindow("Main", 620.0f);
        ui.Title("KESTREL", 1.6f);
        ui.Caps("Vertical slice playtest");
        ui.Spacing();
        if (ui.Button("New sandbox", true, /*primary=*/true))
            ShowNewSandbox();
        if (ui.Button("First Descent lab"))
            choice = Choice::FirstDescent;
        ui.Note("A new sandbox starts on 1 November 1950: build before the lifts open on 15 December. "
                "The lab starts in January with snow and test operators. F5 quick-saves in game.");
        if (m_LoadError)
            ui.Warning(m_LoadErrorFromSave ? LoadFailure() + " Open Load to choose another save."
                                           : std::string("The game could not be started. See OloEngine.log for details."));
        if (ui.Button("Continue", m_Newest.has_value()))
        {
            // The newest save now, not when the launcher opened.
            RefreshSaves();
            if (SelectNewestSave())
                choice = Choice::Continue;
        }
        if (m_Newest)
        {
            const std::string resort = ResortSaves::ResortName(m_Newest->FilePath.stem().string());
            const auto row = ResortSaves::Describe(*m_Newest);
            ui.Note(std::format("{}: {}{}{}", resort, row.Label, row.Detail.empty() ? "" : ". ", row.Detail));
        }
        if (ui.Button("Load"))
        {
            ShowSaves();
            m_LoadError = false;
        }
        if (ui.Button("Settings"))
            m_Settings.Open();
        if (ui.Button("Credits"))
            m_ShowCredits = true;
        if (ui.Button("Quit"))
            choice = Choice::Quit;

        ui.Spacing();
        ui.Separator();
        ui.Caps("Playtest tools");
        ui.BeginRow(2);
        if (ui.Button("Benchmark"))
            choice = Choice::Benchmark;
        if (ui.Button("Feedback (F8)"))
            choice = Choice::Feedback;
        ui.EndRow();
        if (m_BenchmarkResult == BenchmarkResult::Completed)
        {
            ui.BeginRow(2);
            if (ui.Button("Open folder"))
                FileDialogs::ShowInFileManager(m_ReportPath);
            ui.EndRow();
            ui.Note("Benchmark finished. Report saved to:");
            ui.Note(m_ReportText);
        }
        if (m_BenchmarkResult == BenchmarkResult::ReportFailed)
            ui.Warning("Benchmark failed. Keep the window at 1920x1080 and check OloEngine.log for details.");
        ui.Note(std::format("Build {}  |  commit {}  |  content {}", m_BuildId, m_Commit, m_Fingerprint.empty() ? "unavailable" : m_Fingerprint));
        ui.EndWindow();
        return choice;
    }

    void PlaytestShell::ShowNewSandbox()
    {
        RefreshSaves();
        // Which winter is offered is the player's luck, outside the simulation, and always a
        // good one (#2169).
        std::random_device device;
        const auto content = GameModuleHost::GetActiveContent();
        const auto* database = content ? content->Database.get() : nullptr;
        const auto normals = database ? Weather::ReadSliceNormals(*database) : std::nullopt;
        if (!normals)
            OLO_CORE_ERROR("[Playtest] The climate content is not loaded: the offered winter is any winter, not a good one");
        const auto need = Snow::NeedOf(database, "kestrel.piste_rule.eu_blue");
        m_Winter = WinterNumber::Offer([&device]() -> u32
                                       { return device(); },
                                       [&](u64 number)
                                       { return !normals || Snow::IsGoodFirstWinter(*normals, number, FirstDescent::kBaseAltitudeMetres, need); });
        m_WinterText = std::to_string(m_Winter);
        m_WinterSelected = true;
        m_WinterInvalid = false;
        m_ShowNewSandbox = true;
    }

    PlaytestShell::Choice PlaytestShell::DrawNewSandbox(Menu::Ui& ui)
    {
        ui.BeginWindow("NewSandbox", 760.0f);
        ui.Title("New sandbox");
        ui.Text("1 November 1950. The lifts open on 15 December. Runs open when they have enough snow.");
        ui.Spacing();
        bool start = ui.TextField("Winter number", m_WinterText, m_WinterSelected, WinterNumber::kMaxDigits);
        if (m_WinterInvalid)
            ui.Warning("Type a number, for example 1950.");
        ui.Note("The offered number starts with a snowy winter. Any other number is left to chance.\nThe same number always brings the same weather.");
        ui.Spacing();
        ui.BeginRow(2);
        start |= ui.Button("Start", true, /*primary=*/true);
        const bool back = ui.Button("Back");
        ui.EndRow();
        ui.EndWindow();
        if (back)
        {
            m_ShowNewSandbox = false;
            return Choice::None;
        }
        if (!start)
            return Choice::None;
        const auto winter = WinterNumber::Parse(m_WinterText);
        m_WinterInvalid = !winter;
        if (!winter)
            return Choice::None;
        m_Winter = *winter;
        return Choice::NewSandbox;
    }

    void PlaytestShell::ShowSaves()
    {
        ShowSaves(SaveGameManager::EnumerateSaves());
    }

    void PlaytestShell::ShowSaves(std::vector<SaveFileInfo> saves)
    {
        m_Saves = std::move(saves);
        ResortSaves::SortByResort(m_Saves);
        m_ShowSaves = true;
        m_Deleting.reset();
        m_DeleteResult.clear();
    }

    void PlaytestShell::DrawDelete(Menu::Ui& ui)
    {
        const std::string slot = m_Deleting->FilePath.stem().string();
        const auto row = ResortSaves::Describe(*m_Deleting);
        ui.BeginWindow("DeleteSave", 760.0f);
        ui.Title("Delete this save?");
        ui.Caps(ResortSaves::ResortName(slot));
        ui.Text(row.Label);
        if (!row.Detail.empty())
            ui.Note(row.Detail);
        ui.Text("The save is removed from the Saves folder. This cannot be undone.");
        ui.Spacing();
        ui.BeginRow(2);
        // The safe answer comes first, so Enter pressed once too often deletes nothing.
        const bool keep = ui.Button("Keep it");
        const bool remove = ui.Button("Delete");
        ui.EndRow();
        ui.EndWindow();
        if (keep)
        {
            // Read again: a save may have ended while the question was open.
            ShowSaves();
        }
        else if (remove)
        {
            DeleteConfirmed();
        }
    }

    void PlaytestShell::DeleteConfirmed()
    {
        const SaveFileInfo shown = std::move(*m_Deleting);
        const std::string slot = shown.FilePath.stem().string();
        const std::string label = ResortSaves::Describe(shown).Label;
        std::string result;
        // The yes was for the save on the screen.
        if (m_SaveRunning)
            result = "Nothing was deleted: a save is still being written. Try again in a moment.";
        else if (!shown.IsUnchanged())
            result = std::format("Nothing was deleted: {} has changed since this page was opened.", label);
        else if (!SaveGameManager::DeleteSave(slot))
            result = std::format("{} could not be deleted. See OloEngine.log.", label);
        const bool failed = !result.empty();
        ShowSaves();
        RefreshSaves();
        m_DeleteFailed = failed;
        m_DeleteResult = failed ? std::move(result) : std::format("Deleted {}.", label);
    }

    void PlaytestShell::SavesChanged()
    {
        RefreshSaves();
        // An open question keeps the save it asks about; its answer compares it with the file.
        if (m_ShowSaves && !m_Deleting)
            ShowSaves();
    }

    void PlaytestShell::LeftLauncher()
    {
        m_ShowSaves = false;
        m_ShowNewSandbox = false;
        m_Deleting.reset();
        m_ShowCredits = false;
        m_LoadError = false;
    }

    void PlaytestShell::RefreshSaves()
    {
        m_Newest.reset();
        auto saves = SaveGameManager::EnumerateSaves();
        for (auto& save : saves)
        {
            if (save.Compatible && (!m_Newest || save.IsNewerThan(*m_Newest)))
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
        else if (m_ShowNewSandbox)
            m_ShowNewSandbox = false;
        else if (m_ShowCredits)
            m_ShowCredits = false;
        else if (m_ShowSaves && m_Deleting)
            ShowSaves();
        else if (m_ShowSaves)
            m_ShowSaves = false;
        else
            return false;
        return true;
    }

    void PlaytestShell::ShowLoadError(const bool continued)
    {
        m_LoadError = true;
        m_LoadErrorFromSave = continued;
    }

    void BenchmarkSettings::Enter()
    {
        auto& window = Application::Get().GetWindow();
        auto& tiering = Project::GetActive()->GetConfig().QualityTiering;
        m_Tiering = tiering;
        m_VSync = window.IsVSync();
        // The scenes the benchmark opens take their tier from the project's configuration.
        tiering = GetPresetSettings(Preset);
        SceneTransition::ApplyQualityTier(tiering);
        window.SetVSync(false);
        OLO_CORE_INFO("[Playtest] The benchmark uses the {} preset with vsync off (settings: {}, vsync {})", QualityPresetToString(Preset),
                      QualityPresetToString(m_Tiering.Preset), m_VSync ? "on" : "off");
    }

    void BenchmarkSettings::Restore() const
    {
        Project::GetActive()->GetConfig().QualityTiering = m_Tiering;
        SceneTransition::ApplyQualityTier(m_Tiering);
        Application::Get().GetWindow().SetVSync(m_VSync);
    }

    MachineIdentity ReadMachineIdentity()
    {
        MachineIdentity machine;
        machine.PhysicalRamBytes = FPlatformMemory::GetConstants().TotalPhysical;

        SYSTEM_INFO system{};
        GetNativeSystemInfo(&system);
        machine.LogicalProcessors = system.dwNumberOfProcessors;

        std::array<wchar_t, 128> name{};
        DWORD size = sizeof(name);
        if (RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString", RRF_RT_REG_SZ, nullptr,
                         name.data(), &size) == ERROR_SUCCESS)
        {
            const std::u8string utf8 = std::filesystem::path(name.data()).u8string();
            machine.Processor.assign(utf8.begin(), utf8.end());
            // Intel pads its names with spaces.
            machine.Processor.erase(machine.Processor.find_last_not_of(' ') + 1);
            machine.Processor.erase(0, machine.Processor.find_first_not_of(' '));
        }

        // Not GetVersionEx, which answers what the manifest declares support for.
        OSVERSIONINFOW version{};
        version.dwOSVersionInfoSize = sizeof(version);
        using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
        if (const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll"))
        {
            if (const auto rtlGetVersion = reinterpret_cast<RtlGetVersionFn>(GetProcAddress(ntdll, "RtlGetVersion"));
                rtlGetVersion && rtlGetVersion(&version) == 0)
                machine.Windows = std::format("{}.{}.{}", version.dwMajorVersion, version.dwMinorVersion, version.dwBuildNumber);
        }
        return machine;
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
            // The styled screens: recorded in PlaytestDraw, drawn in each scene's UI pass.
            Kestrel::Menu::Ui Screens;
            // Held while a screen with controls is up: the game under it sees no polled click,
            // key or wheel (the wheel would otherwise zoom the camera on resume).
            std::optional<ScopedGameplayInputCapture> ScreenCapture;
            std::optional<BenchmarkWindow> PreviousWindow;
            std::optional<BenchmarkSettings> PreviousSettings;
            std::unique_ptr<FeedbackPanel> Feedback;
            // Whose slots F5 saves to, and what it did (#2163).
            ResortSaves::CurrentResort Resort;
            ResortSaves::Notice SaveNotice;
            // How many saves had ended when the launcher last read them.
            u32 SavesSeen = 0;
            // The scene being opened restores a save.
            bool OpeningSave = false;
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
            enum class Morning : u8
            {
                None,
                Due,     // a new sandbox opens: run its clock to the morning
                Running, // then let time go on
            };
            Morning NewGame = Morning::None;
            u32 StepBudget = 0; // the clock's own, while the night runs
            bool LoadFailed = false;
            u32 DescentFrames = 0;
            bool Benchmark = false;
            bool ReturnToLauncher = false;
            bool LauncherFailed = false;
        };

        std::optional<PlaytestSession> s_Session;

        // The window and the settings a benchmark runs with, or the player's again.
        // GLFW calls the resize callbacks synchronously on Windows. Run them
        // between frames, outside Vulkan's command recording for the current scene.
        void QueueBenchmarkSetup(bool entering)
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
                    s_Session->PreviousSettings.emplace().Enter();
                }
                else if (previous)
                {
                    previous->Restore(window);
                    previous.reset();
                    if (auto settings = std::exchange(s_Session->PreviousSettings, std::nullopt))
                        settings->Restore();
                } }, "KestrelBenchmarkSetup");
        }

        void PlaytestSaveEnded();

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
            session.Screens.LoadFonts();
            session.Shell.Start(std::string(launch.BuildId), std::string(launch.Commit),
                                Project::GetAssetDirectory() / "Credits" / "Credits.yaml");
            session.Feedback = CreatePlaytestFeedback();
            session.Menu.Start(launch);
            session.Menu.UseResort(session.Resort, session.SaveNotice);
            session.SaveNotice.OnEnded(&PlaytestSaveEnded);
            session.Shell.RefreshSaves();
            session.Smoke = launch.HasArgument("--playtest-smoke");
            session.SmokeDescent = launch.HasArgument("--playtest-cp1");
            session.Benchmark = launch.HasArgument("--playtest-benchmark");
            if (launch.HasArgument("--playtest-credits"))
                session.Shell.ShowCredits();
            // --playtest-page=<screen> opens the launcher on one screen, for captures (#1759):
            // credits, load, new, settings-<graphics|display|audio|controls|interface>. The pause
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
                else if (page == "new")
                    session.Shell.ShowNewSandbox();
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
                        QueueBenchmarkSetup(false);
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
                s_Session->Shell.ShowLoadError(s_Session->OpeningSave);
                s_Session->StartDescent = false;
                s_Session->NewGame = PlaytestSession::Morning::None;
                s_Session->LoadFailed = true;
                return;
            }
            s_Session->OnStress = IsScene(scene, Stress::ScenePath);
            s_Session->OnShell = IsScene(scene, PlaytestShell::ShellScene);
            s_Session->OnSandbox = IsScene(scene, PlaytestShell::SandboxScene);
            if (s_Session->OnShell)
                s_Session->Shell.RefreshSaves();
            else
                s_Session->Shell.LeftLauncher();
            s_Session->Menu.SceneStarted(*started, s_Session->OnShell, s_Session->OnSandbox);
        }

        GameAppShellRequest NextRequest(Scene& running)
        {
            auto& session = *s_Session;
            session.Shell.OnFrame(running);
            using Choice = PlaytestShell::Choice;
            using Result = PlaytestShell::BenchmarkResult;
            // A save the player did not wait for can end after the launcher opened.
            session.Shell.SetSaveRunning(session.SaveNotice.Saving());
            if (session.OnShell && std::exchange(session.SavesSeen, session.SaveNotice.Finished()) != session.SaveNotice.Finished())
                session.Shell.SavesChanged();
            auto choice = std::exchange(session.LastChoice, Choice::None);
            // An Esc pressed while a scene opens is dropped by MenuFlow::SceneStarted, so it never
            // pauses the scene that opens.
            if (session.Opening)
                return {};
            if (choice == Choice::Benchmark)
            {
                session.Shell.StartBenchmark();
                QueueBenchmarkSetup(true);
                session.Opening = true;
                // Midwinter: the view the reports have always measured, with snow on it.
                return GameAppShellRequest::OpenNewGame(PlaytestShell::SandboxScene, World::MidwinterStart());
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
                    QueueBenchmarkSetup(false);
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
            if (session.OnSandbox && session.NewGame != PlaytestSession::Morning::None)
            {
                auto& commands = running.GetGameState().Commands;
                auto& clock = Clock::Ensure(running);
                if (session.NewGame == PlaytestSession::Morning::Due)
                {
                    session.NewGame = PlaytestSession::Morning::Running;
                    // The whole night in one step, so no dark frame is drawn.
                    session.StepBudget = std::exchange(clock.StepBudgetMicroseconds, 0u);
                    if (!commands.Submit(running, Clock::kAdvanceToCommand, AdvanceToCommand{ FirstDescent::kNewGameMorning, 0, 0 }).Accepted)
                        return GameAppShellRequest::Fail("[Playtest] The new sandbox could not start in the morning.");
                }
                else if (clock.State.Now >= FirstDescent::kNewGameMorning && !clock.Pacing.Advancing)
                {
                    // An advance ends paused; a new game runs.
                    session.NewGame = PlaytestSession::Morning::None;
                    clock.StepBudgetMicroseconds = session.StepBudget;
                    const auto run = commands.Submit(running, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ clock.StartSpeed, 0 });
                    OLO_CORE_INFO("[Playtest] The new sandbox starts at second {} at speed {} ({})", clock.State.Now, clock.StartSpeed, run.Accepted ? "running" : run.Reason);
                }
            }
            if (session.OnSandbox && session.SmokeDescent)
            {
                const auto* site = Construction::Find(running);
                const auto* lifts = Lifts::Find(running);
                const auto* clock = Clock::Find(running);
                if (session.DescentFrames >= SmokeTestTickCount && site && site->Parcel == FirstDescent::kParcel &&
                    site->TerrainFingerprint && site->Records.IsEmpty() && lifts && lifts->Staffing == Lifts::StaffingPolicy::FixtureSatisfied &&
                    clock && clock->StartMonth == 1 && clock->State.Now == FirstDescent::kMorning && Snow::Find(running))
                {
                    OLO_CORE_INFO("[Playtest] First Descent rendered and exiting");
                    return GameAppShellRequest::Quit();
                }
            }
            if (choice == Choice::NewSandbox || choice == Choice::FirstDescent || choice == Choice::Continue)
            {
                session.OpeningSave = choice == Choice::Continue;
                session.NewGame = choice == Choice::NewSandbox ? PlaytestSession::Morning::Due : PlaytestSession::Morning::None;
            }
            if (choice == Choice::Continue)
                session.Resort.Continue(session.Shell.SaveSlot());
            else if (choice == Choice::NewSandbox || choice == Choice::FirstDescent)
                session.Resort.StartNew(choice == Choice::FirstDescent ? ResortSaves::Kind::Lab : ResortSaves::Kind::Sandbox);
            if (choice == Choice::FirstDescent)
            {
                session.StartDescent = true;
                return GameAppShellRequest::OpenNewGame(PlaytestShell::SandboxScene, World::MidwinterStart());
            }
            if (choice == Choice::NewSandbox)
                return GameAppShellRequest::OpenNewGame(PlaytestShell::SandboxScene, nlohmann::json::object(), session.Shell.Winter());
            if (choice == Choice::Continue)
                return GameAppShellRequest::Open(PlaytestShell::SandboxScene, FString(std::string_view(session.Shell.SaveSlot())));
            return {};
        }

        // Whether the game may close now (MenuFlow::AskToClose). False while a save is written,
        // which asks again when it ends, and when one failed unread: closing would lose what the
        // player meant to keep.
        [[nodiscard]] bool MayClose(PlaytestSession& session)
        {
            const auto answer = session.Menu.AskToClose(session.Screens, session.OnSandbox, session.Shell.Settings());
            if (answer == MenuFlow::CloseAnswer::Stay)
            {
                // A minimized game draws nothing: bring it back, so the reason can be read. No frame
                // runs while minimized, so this is never inside one.
                auto* window = static_cast<GLFWwindow*>(Application::Get().GetWindow().GetNativeWindow());
                if (window && glfwGetWindowAttrib(window, GLFW_ICONIFIED) == GLFW_TRUE)
                    glfwRestoreWindow(window);
            }
            return answer == MenuFlow::CloseAnswer::Close;
        }

        GameAppShellRequest PlaytestFrame(Scene& running)
        {
            if (!s_Session)
                return {};
            auto request = NextRequest(running);
            if (request.Action == GameAppShellRequest::Kind::Quit && !MayClose(*s_Session))
                return {};
            return request;
        }

        bool PlaytestCloseRequested()
        {
            return !s_Session || MayClose(*s_Session);
        }

        // On the game thread's task queue, which also runs while the window is minimized.
        void PlaytestSaveEnded()
        {
            if (!s_Session)
                return;
            const bool wanted = s_Session->Menu.WantsToClose() || s_Session->LastChoice == PlaytestShell::Choice::Quit;
            if (wanted && MayClose(*s_Session))
                Application::Get().Close();
        }

        void DrawScreens(PlaytestSession& session)
        {
            if (session.Shell.BenchmarkActive())
            {
                session.Shell.DrawProgress(session.Screens);
                return;
            }
            if (!session.OnShell)
            {
                if (session.OnSandbox && session.SmokeDescent)
                    ++session.DescentFrames;
                (void)session.Menu.Draw(session.Screens, session.OnSandbox, session.Shell.Settings());
                return;
            }
            if (session.Benchmark && session.LauncherFrames == 0)
                session.LastChoice = PlaytestShell::Choice::Benchmark;
            else if (!session.Opening)
                session.LastChoice = session.Shell.Draw(session.Screens);
            if (session.LastChoice == PlaytestShell::Choice::Feedback)
                session.Feedback->Open();
            ++session.LauncherFrames;
            if (session.LauncherFrames == SmokeTestTickCount && session.SmokeDescent)
                session.LastChoice = PlaytestShell::Choice::FirstDescent;
            else if (session.LauncherFrames == SmokeTestTickCount && session.Smoke)
            {
                OLO_CORE_INFO("[Playtest] Launcher rendered and exiting");
                session.LastChoice = PlaytestShell::Choice::Quit;
            }
        }

        // The cursor in framebuffer pixels, read from the window itself: Input hides it while
        // the screens capture gameplay input.
        [[nodiscard]] glm::vec2 CursorPosition()
        {
            auto& window = Application::Get().GetWindow();
            auto* native = static_cast<GLFWwindow*>(window.GetNativeWindow());
            f64 x = 0.0;
            f64 y = 0.0;
            if (native)
                glfwGetCursorPos(native, &x, &y);
            // Window coordinates to framebuffer pixels (they differ under display scaling).
            const f32 sx = window.GetWidth() > 0 ? static_cast<f32>(window.GetFramebufferWidth()) / static_cast<f32>(window.GetWidth()) : 1.0f;
            const f32 sy = window.GetHeight() > 0 ? static_cast<f32>(window.GetFramebufferHeight()) / static_cast<f32>(window.GetHeight()) : 1.0f;
            return { static_cast<f32>(x) * sx, static_cast<f32>(y) * sy };
        }

        void PlaytestDraw()
        {
            if (!s_Session)
                return;
            auto& session = *s_Session;
            const auto& window = Application::Get().GetWindow();
            // Every frame, with or without a screen, so a mouse button held before a screen opened
            // never reads as a click on it. The feedback form (ImGui) keeps the mouse while open.
            const bool input = !session.Feedback->IsOpen();
            session.Screens.Begin(window.GetFramebufferWidth(), window.GetFramebufferHeight(),
                                  Kestrel::Menu::ThemeFor(UserSettings::Get().Interface.Theme), input, CursorPosition());
            DrawScreens(session);
            if (session.Menu.ClosesAfterSave())
                session.Screens.Toast("Saving... KESTREL closes when the save is written.", false);
            else
                session.Screens.Toast(session.SaveNotice.Text(), session.SaveNotice.Failed());
            // The feedback form can cover the notice, so what is shown under it counts as unread.
            if (session.Feedback->IsOpen())
                session.SaveNotice.Covered();
            else
                session.SaveNotice.Drawn();
            session.Screens.End();
            // Held while a screen with controls is up, the feedback form open over it included: a
            // gap when the form closes would let the wheel reach the camera.
            if (session.Screens.WantsInput())
            {
                if (!session.ScreenCapture)
                    session.ScreenCapture.emplace();
            }
            else
            {
                session.ScreenCapture.reset();
            }
            session.Feedback->Draw(session.Shell.BuildId(), session.Shell.ContentFingerprint());
        }

        bool PlaytestMouseEvent(Event& event)
        {
            if (!s_Session)
                return false;
            auto& session = *s_Session;
            auto& screens = session.Screens;
            const bool owned = screens.WantsInput() && !session.Feedback->IsOpen();
            bool handled = false;
            EventDispatcher dispatcher(event);
            dispatcher.Dispatch<MouseButtonPressedEvent>([&](const MouseButtonPressedEvent& e)
                                                         {
                if (owned && e.GetMouseButton() == Mouse::ButtonLeft)
                {
                    screens.OnMouseButton(true, CursorPosition());
                    handled = true;
                }
                return handled; });
            // A release always reaches the screens, so a press held while a screen closed ends.
            dispatcher.Dispatch<MouseButtonReleasedEvent>([&](const MouseButtonReleasedEvent& e)
                                                          {
                if (e.GetMouseButton() == Mouse::ButtonLeft)
                {
                    screens.OnMouseButton(false, CursorPosition());
                    handled = owned;
                }
                return handled; });
            dispatcher.Dispatch<MouseScrolledEvent>([&](const MouseScrolledEvent& e)
                                                    {
                if (owned)
                {
                    screens.OnScroll(e.GetYOffset(), CursorPosition());
                    handled = true;
                }
                return handled; });
            return handled;
        }

        bool PlaytestTextTyped(const u32 codepoint)
        {
            return s_Session && !s_Session->Feedback->IsOpen() && s_Session->Screens.OnCharacter(codepoint);
        }

        void PlaytestDrawOverlay(const u32 width, const u32 height)
        {
            if (s_Session)
                s_Session->Screens.Render(width, height);
        }

        bool PlaytestKeyPressed(KeyCode key, Scene& running)
        {
            if (s_Session && (s_Session->Shell.BenchmarkActive() || s_Session->Opening || s_Session->ReturnToLauncher))
                return true;
            // The engine's rebind panel edits input actions, which KESTREL does not read until
            // #2083: opening it would offer keys that change nothing.
            if (s_Session && key == Key::F1)
                return true;
            if (s_Session && key == Key::F8)
            {
                s_Session->Feedback->Open();
                return true;
            }
            if (s_Session && s_Session->Feedback->IsOpen())
                return true;
            // Up / Down / Tab / Enter / Space / Left / Right on a screen with controls (Esc keeps
            // its layered meaning below).
            if (s_Session && s_Session->Screens.OnKey(key))
                return true;
            if (s_Session && s_Session->Menu.KeyPressed(key, running, s_Session->OnSandbox, s_Session->Shell.Settings()))
                return true;
            if (s_Session && key == Key::Escape && s_Session->OnShell && s_Session->Shell.OnEscape())
                return true;
            if (!s_Session || key != Key::F5 || !s_Session->OnSandbox)
                return false;
            // One save at a time: the notice on screen says the last one is still being written.
            if (s_Session->SaveNotice.Saving())
                return true;
            ResortSaves::QuickSave(running, s_Session->Resort, s_Session->SaveNotice);
            return true;
        }

        void ClosePlaytest()
        {
            if (!s_Session)
                return;
            s_Session->ScreenCapture.reset();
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
        hooks.LoadingStyle = [](std::string_view key) -> GameLoadingStyle
        {
            const auto& theme = Kestrel::Menu::ThemeFor(key);
            return { theme.SurfaceInset, theme.SurfaceRaised, theme.Text, theme.Accent, theme.PanelRadius };
        };
        hooks.DrawOverlay = &PlaytestDrawOverlay;
        hooks.MouseEvent = &PlaytestMouseEvent;
        hooks.TextTyped = &PlaytestTextTyped;
        hooks.KeyPressed = &PlaytestKeyPressed;
        hooks.CloseRequested = &PlaytestCloseRequested;
        hooks.Close = &ClosePlaytest;
        registry.SetAppShell(hooks);
    }
} // namespace Kestrel
