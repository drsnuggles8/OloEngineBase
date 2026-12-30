#include "OloEnginePCH.h"

#include "PlaytestShell.h"
#include "PlaytestFeedback.h"
#include "Kestrel/Playtest/FrameRateCounter.h"
#include "Kestrel/Playtest/FrameTrace.h"
#include "Kestrel/Playtest/HiddenInterface.h"
#include "Kestrel/Playtest/MenuBackdrop.h"
#include "Kestrel/Playtest/MenuFiles.h"
#include "Kestrel/Playtest/MenuFlow.h"
#include "Kestrel/Playtest/MenuGamepad.h"
#include "Kestrel/Playtest/NewGameMorning.h"
#include "Kestrel/Playtest/PictureScreen.h"
#include "Kestrel/Playtest/PlayLog.h"
#include "Kestrel/Playtest/StyledMenu.h"
#include "Kestrel/Presentation/PointerShapes.h"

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
#include "OloEngine/Renderer/Texture.h"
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
#include <charconv>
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
            OLO_INFO("[Playtest] Loaded {} credit entries", m_Credits.size());
        }
        catch (const std::exception& error)
        {
            m_Credits.clear();
            OLO_ERROR("[Playtest] Credits could not be read: {}", error.what());
        }

        m_Start = Clock::now();
    }

    void PlaytestShell::SceneStarted(Scene* started, bool game)
    {
        // The new scene's slow seconds are not the last one's.
        m_SlowFrames.Close();
        const Choice opened = std::exchange(m_Opened, Choice::None);
        if (started && game && opened == Choice::NewGame)
            World::OpenResort(*started);
    }

    void PlaytestShell::OnFrame(const Scene& scene)
    {
        if (auto content = GameModuleHost::GetSceneContent(scene); content != m_SceneContent)
        {
            m_Fingerprint = content && content->Database ? content->Database->GetFingerprint().ToString() : std::string{};
            m_SceneContent = std::move(content);
            OLO_INFO("[Playtest] Content fingerprint: {}", m_Fingerprint.empty() ? "unavailable" : m_Fingerprint);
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
                OLO_INFO("[Playtest] Start view complete, opening KestrelStress");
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
        OLO_INFO("[Playtest] Capability check complete, opening KestrelStart");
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
                m_SlowFrames.Close();
                auto& slow = report["slowStretches"] = nlohmann::json::array();
                for (const SlowStretch& stretch : m_SlowFrames.Longest())
                    slow.push_back(stretch.Text());
                // The figures above hold every frame since the start, the menus' and a benchmark's too.
                const std::span<f32> played{ m_PlaySamples.GetData(), static_cast<sizet>(m_PlaySamples.Num()) };
                const auto summary = FrameSummary(played, std::accumulate(played.begin(), played.end(), 0.0) / 1000.0, 0, std::nullopt);
                report["play"] = { { "elapsedSeconds", summary["elapsedSeconds"] }, { "frameCount", summary["frameCount"] }, { "frameTimeMs", summary["frameTimeMs"] }, { "slowSeconds", m_SlowFrames.Seconds() }, { "slowStretchCount", m_SlowFrames.Count() } };
                // What "Custom" stands for.
                const auto& graphics = UserSettings::Get().Graphics;
                report["graphics"] = { { "shadows", graphics.Shadows }, { "softShadows", graphics.SoftShadows }, { "ambientOcclusion", graphics.AmbientOcclusion }, { "bloom", graphics.Bloom }, { "antialiasing", graphics.Antialiasing }, { "globalIllumination", graphics.GlobalIllumination } };
            }
            const auto json = report.dump(2, ' ', false, nlohmann::json::error_handler_t::replace) + '\n';
            AtomicWriteOptions options;
            options.CreateParentDirectories = true;
            if (!FileSystem::WriteFileAtomically(destination, json, options))
                return false;
            const auto utf8 = destination.u8string();
            const std::string path(utf8.begin(), utf8.end());
            OLO_INFO("[Playtest] Wrote {}", path);
            if (benchmark)
            {
                m_ReportPath = destination;
                m_ReportText = path;
            }
            return true;
        }
        catch (const std::exception& error)
        {
            OLO_WARN("[Playtest] Could not write {} report: {}", mode, error.what());
            return false;
        }
    }

    namespace
    {
        // Where the main menu's text stands on the evening picture, in units of a 1920 x 1080 screen.
        constexpr glm::vec2 kMenuCorner{ 124.0f, 80.0f };
        constexpr f32 kPageHeadline = 64.0f;
        constexpr glm::vec2 kContinuePicture{ 300.0f, 169.0f };
        constexpr glm::vec2 kListPicture{ 266.0f, 150.0f };

        // What the menus say under a resort's name: what is in it, and how long it was played.
        [[nodiscard]] std::vector<std::string> ResortLines(const ResortSaves::Resort& resort)
        {
            std::vector<std::string> lines;
            for (auto line : { resort.State, ResortSaves::PlayedText(resort.PlayedSeconds) })
            {
                if (!line.empty())
                    lines.push_back(std::move(line));
            }
            return lines;
        }

        // The picture of a resort: the one in its newest save that has one.
        [[nodiscard]] Ref<Texture2D> ResortPicture(const ResortSaves::Resort& resort)
        {
            const auto save = std::ranges::find_if(resort.Saves, [](const SaveFileInfo& info)
                                                   { return info.HasThumbnail; });
            if (save == resort.Saves.end())
                return {};
            const std::string slot = save->FilePath.stem().string();
            std::vector<u8> png;
            if (SaveGameManager::ReadThumbnail(slot, png))
            {
                // Plain, not sRGB, like every picture of the menu (MenuBackdrop).
                if (auto picture = Texture2D::CreateFromEncodedImage(png, /*srgb=*/false, /*generateMips=*/true, slot); picture && picture->IsLoaded())
                    return picture;
            }
            OLO_WARN("[Playtest] The picture in {} could not be read", slot);
            return {};
        }
    } // namespace

    PlaytestShell::Choice PlaytestShell::Draw(Menu::Ui& ui)
    {
        if (m_Settings.IsOpen())
        {
            m_Settings.Draw(ui, /*overGame=*/false);
            return Choice::None;
        }
        if (m_ShowCredits)
        {
            DrawCredits(ui);
            return Choice::None;
        }
        if (m_ShowSaves && m_Deleting)
        {
            DrawDelete(ui);
            return Choice::None;
        }
        if (m_ShowSaves)
        {
            const auto open = std::ranges::find(m_Resorts, m_OpenResort.value_or(std::string{}), &ResortSaves::Resort::Id);
            return m_OpenResort && open != m_Resorts.end() ? DrawResort(ui, *open) : DrawLoad(ui);
        }
        if (m_ShowNewGame)
            return DrawNewGame(ui);
        return DrawMain(ui);
    }

    void PlaytestShell::DrawCredits(Menu::Ui& ui)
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
            OLO_INFO("[Playtest] Credits page shows {} entries, {}", m_Credits.size(), ui.LastScrollOverflowed() ? "scrolling" : "all visible");
    }

    void PlaytestShell::DrawLoadMessages(Menu::Ui& ui) const
    {
        if (m_LoadError)
        {
            // The manager's reason names the versions and where the save was
            // copied (#1755); the generic line covers a failure it did not see.
            ui.Warning(LoadFailure() + " Choose another save or start a new game.");
        }
        if (m_DeleteResult.empty())
            return;
        if (m_DeleteFailed)
            ui.Warning(m_DeleteResult);
        else
            ui.Note(m_DeleteResult);
    }

    PlaytestShell::Choice PlaytestShell::DrawLoad(Menu::Ui& ui)
    {
        ui.BeginColumn("Load", kMenuCorner, 1180.0f);
        ui.Headline("Load", kPageHeadline);
        ui.Spacing(12.0f);
        DrawLoadMessages(ui);
        ui.BeginScroll("Resorts", 700.0f);
        if (m_Resorts.empty())
            ui.Text("There are no saves yet. Start a new game, or put saves from another copy of KESTREL into the Saves folder.");
        for (const auto& resort : m_Resorts)
        {
            auto lines = ResortLines(resort);
            lines.push_back(std::format("{} save{}, the last on {}", resort.Saves.size(), resort.Saves.size() == 1 ? "" : "s",
                                        ResortSaves::LocalTime(resort.Saves.front().ShownTimestampUTC())));
            const auto picture = m_Pictures.find(resort.Id);
            if (ui.PictureEntry(resort.Name, {}, lines, picture == m_Pictures.end() ? Ref<Texture2D>{} : picture->second, kListPicture))
            {
                m_OpenResort = resort.Id;
                m_DeleteResult.clear();
            }
            ui.Separator();
        }
        ui.EndScroll();
        if (ui.Entry("Back", 34.0f))
            m_ShowSaves = false;
        ui.EndWindow();
        return Choice::None;
    }

    PlaytestShell::Choice PlaytestShell::DrawResort(Menu::Ui& ui, const ResortSaves::Resort& resort)
    {
        Choice choice = Choice::None;
        ui.BeginColumn("Resort", kMenuCorner, 1100.0f);
        ui.Headline(resort.Name, kPageHeadline);
        for (const auto& line : ResortLines(resort))
            ui.Note(line);
        ui.Spacing(12.0f);
        DrawLoadMessages(ui);
        ui.BeginScroll("Saves", 620.0f);
        bool changed = false;
        for (const auto& save : resort.Saves)
        {
            const auto row = ResortSaves::Describe(save);
            ui.BeginRow(2, 0.8f);
            // The newest one comes first and is the one most players want.
            if (ui.Button(save.Compatible ? row.Label : row.Label + ": cannot be loaded", save.Compatible, /*primary=*/&save == &resort.Saves.front()))
            {
                // A save that ended since the list was read can have replaced it under the same name.
                if (save.IsUnchanged())
                {
                    m_SaveSlot = save.FilePath.stem().string();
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
        const bool back = ui.Entry("Back", 34.0f);
        ui.EndWindow();
        // `resort` is gone after these.
        if (back)
        {
            m_OpenResort.reset();
            m_DeleteResult.clear();
        }
        else if (changed)
        {
            ReadSaves();
            m_DeleteFailed = true;
            m_DeleteResult = "That save has changed since this page was opened. The list is up to date now.";
        }
        return choice;
    }

    PlaytestShell::Choice PlaytestShell::DrawNewGame(Menu::Ui& ui)
    {
        ui.BeginColumn("NewGame", kMenuCorner, 860.0f);
        ui.Headline("New game", kPageHeadline);
        ui.Spacing(28.0f);
        bool start = ui.TextField("Resort", m_TypedName, m_NameSelected, ResortSaves::kMaxResortNameCharacters);
        ui.Note("The name of your resort. You find its saves under this name.");
        ui.Spacing(20.0f);
        start |= ui.TextField("Winter", m_WinterText, m_WinterSelected, WinterNumber::kMaxDigits);
        if (m_WinterInvalid)
            ui.Warning("Type a number, for example 1950.");
        ui.Note(WinterNumber::Describe(m_WinterGood));
        ui.Spacing(20.0f);
        ui.Note("You start on 1 November 1950, in an empty valley. The lifts open on 15 December, and a run opens when it has enough snow. "
                "In the game, F5 makes a quick save and Esc opens the menu.");
        ui.Spacing(28.0f);
        start |= ui.Entry("Start");
        const bool back = ui.Entry("Back");
        ui.EndWindow();
        if (back)
        {
            m_ShowNewGame = false;
            return Choice::None;
        }
        if (!start)
            return Choice::None;
        const auto winter = WinterNumber::Parse(m_WinterText);
        m_WinterInvalid = !winter;
        if (!winter)
            return Choice::None;
        m_NewGame.Winter = winter;
        // The offered name is the number, which another game can take before this one saves.
        const std::string name = ResortSaves::CleanResortName(m_TypedName);
        m_NewGame.ResortName = name == m_OfferedName ? std::string{} : name;
        return Choice::NewGame;
    }

    PlaytestShell::Choice PlaytestShell::DrawMain(Menu::Ui& ui)
    {
        Choice choice = Choice::None;
        ui.BeginColumn("Main", kMenuCorner, 940.0f);
        ui.Headline("KESTREL", 122.0f, 0.15f);
        ui.Spacing(34.0f);
        if (m_LoadError)
            ui.Warning(m_LoadErrorFromSave ? LoadFailure() + " Open Load to choose another save."
                                           : std::string("The game could not be started. See OloEngine.log for details."));
        // The first entry is what most players want now: their resort, or their first one.
        if (m_Newest)
        {
            if (ui.PictureEntry("Continue", m_Newest->Name, ResortLines(*m_Newest), m_NewestPicture, kContinuePicture))
            {
                // The newest save now, not when the launcher opened.
                RefreshSaves();
                if (SelectNewestSave())
                    choice = Choice::Continue;
            }
            ui.Spacing(8.0f);
        }
        if (ui.Entry("New game"))
            ShowNewGame();
        if (ui.Entry("Load"))
        {
            ShowSaves();
            m_LoadError = false;
        }
        if (ui.Entry("Settings"))
            m_Settings.Open();
        if (ui.Entry("Credits"))
            m_ShowCredits = true;
        if (ui.Entry("Quit"))
            choice = Choice::Quit;
        ui.EndWindow();

        // The playtest's own tools, small under the menu, where the picture is dark, and over the frame rate's
        // corner. The column grows upwards.
        ui.BeginColumn("Tools", { kMenuCorner.x, -44.0f }, 540.0f);
        if (m_BenchmarkResult == BenchmarkResult::Completed)
        {
            ui.Note("Benchmark finished. Report saved to:");
            ui.Note(m_ReportText);
            if (ui.Entry("Open folder", 21.0f))
                FileDialogs::ShowInFileManager(m_ReportPath);
        }
        if (m_BenchmarkResult == BenchmarkResult::ReportFailed)
            ui.Warning("Benchmark failed. Keep the window at 1920x1080 and check OloEngine.log for details.");
        ui.BeginRow(2);
        if (ui.Entry("Benchmark", 21.0f))
            choice = Choice::Benchmark;
        if (ui.Entry("Feedback (F8)", 21.0f))
            choice = Choice::Feedback;
        ui.EndRow();
        ui.Fine(std::format("Playtest build {}, commit {}, content {}", m_BuildId, m_Commit, m_Fingerprint.empty() ? "unavailable" : m_Fingerprint));
        ui.EndWindow();
        return choice;
    }

    void PlaytestShell::ShowNewGame()
    {
        m_OfferedName = ResortSaves::NextDefaultName();
        m_TypedName = m_OfferedName;
        m_NameSelected = true;
        // Which winter is offered is the player's luck, outside the simulation, and always a
        // good one (#2169).
        std::random_device device;
        const auto content = GameModuleHost::GetActiveContent();
        const auto* database = content ? content->Database.get() : nullptr;
        const auto normals = database ? Weather::ReadSliceNormals(*database) : std::nullopt;
        if (!normals)
            OLO_ERROR("[Playtest] The climate content is not loaded: the offered winter is any winter, not a good one");
        const auto need = Snow::NeedOf(database, "kestrel.piste_rule.eu_blue");
        const auto offered = WinterNumber::Offer([&device]() -> u32
                                                 { return device(); },
                                                 [&](u64 number)
                                                 { return normals && Snow::IsGoodFirstWinter(*normals, number, FirstDescent::kBaseAltitudeMetres, need); });
        m_WinterText = std::to_string(offered.Number);
        m_WinterGood = offered.Good;
        m_WinterSelected = true;
        m_WinterInvalid = false;
        m_ShowNewGame = true;
        m_LoadError = false;
    }

    void PlaytestShell::ShowSaves()
    {
        ShowSaves(SaveGameManager::EnumerateSaves());
    }

    void PlaytestShell::ShowSaves(std::vector<SaveFileInfo> saves)
    {
        m_OpenResort.reset();
        TakeSaves(std::move(saves));
    }

    void PlaytestShell::OpenResort(const std::string& id)
    {
        m_OpenResort = id;
    }

    void PlaytestShell::ReadSaves()
    {
        TakeSaves(SaveGameManager::EnumerateSaves());
    }

    void PlaytestShell::TakeSaves(std::vector<SaveFileInfo> saves)
    {
        m_Resorts = ResortSaves::ByResort(std::move(saves));
        m_Pictures.clear();
        for (const auto& resort : m_Resorts)
        {
            if (auto picture = ResortPicture(resort))
                m_Pictures.emplace(resort.Id, std::move(picture));
        }
        m_ShowSaves = true;
        m_Deleting.reset();
        m_DeleteResult.clear();
        // The last save of the open resort is gone, and the resort with it.
        if (m_OpenResort && std::ranges::find(m_Resorts, *m_OpenResort, &ResortSaves::Resort::Id) == m_Resorts.end())
            m_OpenResort.reset();
    }

    void PlaytestShell::DrawDelete(Menu::Ui& ui)
    {
        const auto row = ResortSaves::Describe(*m_Deleting);
        ui.BeginWindow("DeleteSave", 760.0f);
        ui.Title("Delete this save?");
        ui.Text(ResortSaves::CaptionOf(*m_Deleting).Resort, Menu::Ink::Accent);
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
            ReadSaves();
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
        ReadSaves();
        RefreshSaves();
        m_DeleteFailed = failed;
        m_DeleteResult = failed ? std::move(result) : std::format("Deleted {}.", label);
    }

    void PlaytestShell::SavesChanged()
    {
        RefreshSaves();
        // An open question keeps the save it asks about; its answer compares it with the file.
        if (m_ShowSaves && !m_Deleting)
            ReadSaves();
    }

    void PlaytestShell::LeftLauncher()
    {
        m_ShowNewGame = false;
        m_ShowSaves = false;
        m_Deleting.reset();
        m_ShowCredits = false;
        m_LoadError = false;
    }

    void PlaytestShell::RefreshSaves()
    {
        RefreshSaves(SaveGameManager::EnumerateSaves());
    }

    void PlaytestShell::RefreshSaves(std::vector<SaveFileInfo> saves)
    {
        std::optional<SaveFileInfo> newest;
        for (auto& save : saves)
        {
            if (save.Compatible && (!newest || save.IsNewerThan(*newest)))
                newest = std::move(save);
        }
        m_Newest.reset();
        m_NewestPicture = nullptr;
        if (!newest)
            return;
        std::vector<SaveFileInfo> one;
        one.push_back(std::move(*newest));
        m_Newest = std::move(ResortSaves::ByResort(std::move(one)).front());
        m_NewestPicture = ResortPicture(*m_Newest);
    }

    bool PlaytestShell::SelectNewestSave()
    {
        if (!m_Newest)
            return false;
        m_SaveSlot = m_Newest->Saves.front().FilePath.stem().string();
        return true;
    }

    bool PlaytestShell::OnEscape()
    {
        if (m_Settings.IsOpen())
            m_Settings.OnEscape();
        else if (m_ShowCredits)
            m_ShowCredits = false;
        else if (m_ShowSaves && m_Deleting)
            ReadSaves();
        else if (m_ShowSaves && m_OpenResort)
            m_OpenResort.reset();
        else if (m_ShowSaves)
            m_ShowSaves = false;
        else if (m_ShowNewGame)
            m_ShowNewGame = false;
        else
            return false;
        return true;
    }

    void PlaytestShell::ShowLoadError(const bool continued)
    {
        m_LoadError = true;
        m_LoadErrorFromSave = continued;
        // The main page says why a new game did not start.
        m_ShowNewGame = false;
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
        OLO_INFO("[Playtest] The benchmark uses the {} preset with vsync off (settings: {}, vsync {})", QualityPresetToString(Preset),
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
            OLO_WARN("[Playtest] The benchmark's full-screen monitor is gone; the window stays windowed");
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
            Kestrel::Menu::PadKeys Pad;
            // What the main menu stands on, and since when it moves.
            Kestrel::Menu::Backdrop Evening;
            std::chrono::steady_clock::time_point Opened = std::chrono::steady_clock::now();
            // Held while a screen with controls is up: the game under it sees no polled click,
            // key or wheel (the wheel would otherwise zoom the camera on resume).
            std::optional<ScopedGameplayInputCapture> ScreenCapture;
            std::optional<BenchmarkWindow> PreviousWindow;
            std::optional<BenchmarkSettings> PreviousSettings;
            std::unique_ptr<FeedbackPanel> Feedback;
            // Picture mode (#2183), over the running or the paused game.
            PictureScreen Pictures;
            // The running game with nothing over it (#2347).
            HiddenInterface Hidden;
            // Whose slots F5 saves to, and what it did (#2163).
            ResortSaves::CurrentResort Resort;
            ResortSaves::Notice SaveNotice;
            // When the next autosave is due (#2164).
            ResortSaves::AutoSaveTimer AutoSaves;
            FrameRateCounter FrameRate;
            // What happens in the game, for the log.
            PlayLog Play;
            // The frame that ends next also holds the load before it.
            bool FirstFrame = false;
            // --playtest-frame-trace and --playtest-speed-tour (#2281).
            std::optional<FrameTrace> Trace;
            std::optional<SpeedTour> Tour;
            // How many saves had ended when the launcher last read them.
            u32 SavesSeen = 0;
            // The scene being opened restores a save.
            bool OpeningSave = false;
            // What the launcher drew last frame; the next Frame acts on it.
            PlaytestShell::Choice LastChoice = PlaytestShell::Choice::None;
            u32 LauncherFrames = 0;
            bool OnShell = false;
            bool OnGame = false;
            bool OnStress = false;
            bool Opening = false;
            bool Smoke = false;
            // --playtest-cp1: the first new game starts with test operators at opening time.
            bool SmokeDescent = false;
            bool StartDescent = false;
            NewGameMorning NewGame;
            bool LoadFailed = false;
            u32 DescentFrames = 0;
            bool Benchmark = false;
            bool ReturnToLauncher = false;
            bool LauncherFailed = false;
        };

        std::optional<PlaytestSession> s_Session;

        // The most one frame adds to the time played: a minimized game or a computer that slept
        // was not played.
        constexpr f64 kLongestPlayedFrame = 1.0;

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
            session.Evening.Load();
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
            // new, load, credits, settings-<graphics|display|audio|controls|interface>. The pause
            // menu is MenuFlow's (--playtest-page=pause).
            for (const auto argument : launch.Arguments)
            {
                constexpr std::string_view trace = "--playtest-frame-trace=";
                constexpr std::string_view tour = "--playtest-speed-tour=";
                if (argument.starts_with(trace))
                {
                    if (!session.Trace.emplace().Open(std::filesystem::path(argument.substr(trace.size()))))
                    {
                        outReason = "[Playtest] The frame trace cannot be written.";
                        return GameAppShellStart::Refused;
                    }
                }
                else if (argument.starts_with(tour))
                {
                    const auto text = argument.substr(tour.size());
                    f32 seconds = 0.0f;
                    if (const auto read = std::from_chars(text.data(), text.data() + text.size(), seconds);
                        read.ec != std::errc{} || read.ptr != text.data() + text.size() || !std::isfinite(seconds) || seconds <= 0.0f)
                    {
                        outReason = "[Playtest] --playtest-speed-tour needs the seconds each speed is shown.";
                        return GameAppShellStart::Refused;
                    }
                    session.Tour.emplace(seconds);
                }
                constexpr std::string_view prefix = "--playtest-page=";
                if (!argument.starts_with(prefix))
                    continue;
                const auto page = argument.substr(prefix.size());
                if (page == "credits")
                    session.Shell.ShowCredits();
                else if (page == "new")
                    session.Shell.ShowNewGame();
                else if (page == "load")
                    session.Shell.ShowSaves();
                else if (page.starts_with("settings-") && SettingsScreen::TabNamed(page.substr(9)))
                    session.Shell.Settings().Open(SettingsScreen::TabNamed(page.substr(9)));
                else if (page != "pause" && page != "main")
                    OLO_WARN("[Menu] Unknown --playtest-page {}", page);
            }
            return GameAppShellStart::Active;
        }

        void PlaytestSceneChanged(const std::filesystem::path& scene, Scene* started)
        {
            if (!s_Session)
                return;
            s_Session->Opening = false;
            s_Session->Shell.SceneStarted(started, IsScene(scene, PlaytestShell::GameScene));
            if (started)
            {
                s_Session->Pictures.SceneEnded();
                s_Session->Hidden.SceneEnded();
            }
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
                s_Session->NewGame.Cancel();
                s_Session->LoadFailed = true;
                return;
            }
            s_Session->OnStress = IsScene(scene, Stress::ScenePath);
            s_Session->OnShell = IsScene(scene, PlaytestShell::ShellScene);
            s_Session->OnGame = IsScene(scene, PlaytestShell::GameScene);
            if (s_Session->OnShell)
                s_Session->Shell.RefreshSaves();
            else
                s_Session->Shell.LeftLauncher();
            s_Session->Menu.SceneStarted(*started, s_Session->OnShell, s_Session->OnGame);
            if (s_Session->OnGame)
            {
                // A game starts with a full interval before its first autosave, and a continued one
                // holds nothing that is not in its save yet.
                s_Session->AutoSaves.Restart();
                if (s_Session->OpeningSave)
                    s_Session->Resort.Loaded(*started);
            }
            s_Session->FirstFrame = true;
            s_Session->Play.Stop();
            if (s_Session->OnGame && !s_Session->Benchmark && !s_Session->Shell.BenchmarkActive())
            {
                s_Session->Play.Start(*started, std::format("{} '{}'", s_Session->OpeningSave ? "continues" : "a new game,", s_Session->Resort.Name()));
                // The scene's own, so it goes with the scene.
                (void)started->GetGameState().Commands.AddObserver([](const Scene& scene, const GameCommandRecord& record)
                                                                   {
                    if (s_Session)
                        s_Session->Play.Command(scene, record); });
            }
        }

        GameAppShellRequest NextRequest(Scene& running)
        {
            auto& session = *s_Session;
            session.Shell.OnFrame(running);
            const bool stopped = session.Menu.IsPaused() || (session.Pictures.IsActive() && !session.Pictures.Mode().IsRunning());
            const bool first = std::exchange(session.FirstFrame, false);
            if (session.OnGame && !session.Opening && !session.Benchmark && !session.Shell.BenchmarkActive())
            {
                const bool played = !stopped && !first;
                if (played)
                    session.Shell.WatchFrame(running);
                session.Play.Frame(running, session.Shell.FrameMs(), played);
            }
            if (session.Trace && session.OnGame && !session.Opening)
                session.Trace->Write(running, session.Shell.FrameMs());
            using Choice = PlaytestShell::Choice;
            using Result = PlaytestShell::BenchmarkResult;
            // A save the player did not wait for can end after the launcher opened.
            session.Shell.SetSaveRunning(session.SaveNotice.Saving());
            if (session.OnShell && std::exchange(session.SavesSeen, session.SaveNotice.Finished()) != session.SaveNotice.Finished())
                session.Shell.SavesChanged();
            auto choice = std::exchange(session.LastChoice, Choice::None);
            // The benchmark's runs are not the player's, and neither is the time in the pause menu or
            // with the mountain stopped for a picture. The autosave's minutes run in those stops too, as
            // many build while paused, but only a world that changed since its last save is saved.
            session.AutoSaves.SetMinutes(UserSettings::Get().Interface.AutosaveMinutes);
            const bool benchmarking = session.Benchmark || session.Shell.BenchmarkActive();
            session.Menu.SetAutosaveOnLeave(session.AutoSaves.Enabled() && !benchmarking);
            if (session.OnGame && !benchmarking)
            {
                const f64 played = std::min(session.Shell.FrameSeconds(), kLongestPlayedFrame);
                if (!stopped)
                    session.Resort.AddPlayed(played);
                // Never while a scene opens, nor in a scripted check, which counts its own saves.
                if (session.AutoSaves.Due(played, session.Resort.ChangedSinceSave(running)) && !session.Opening && !session.Menu.IsScripted() &&
                    !session.SaveNotice.Saving())
                {
                    session.AutoSaves.Restart();
                    ResortSaves::AutoSave(running, session.Resort, session.SaveNotice);
                }
            }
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
                return GameAppShellRequest::OpenNewGame(PlaytestShell::GameScene, World::MidwinterStart());
            }
            if (session.LauncherFailed)
                return GameAppShellRequest::Fail("[Playtest] Could not return to the launcher. See OloEngine.log for the report path.");
            if (session.Shell.BenchmarkActive())
            {
                const bool start = session.Shell.GetBenchmarkResult() == Result::StartView;
                try
                {
                    if (start ? !session.OnGame : !session.OnStress)
                        throw std::runtime_error("Unexpected scene during benchmark");
                    session.Shell.BenchmarkFrame(running);
                }
                catch (const std::exception& e)
                {
                    OLO_ERROR("[Playtest] Benchmark failed: {}", e.what());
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
            session.Hidden.Frame(running, static_cast<f32>(session.Shell.FrameSeconds()), { session.SaveNotice.Finished(), session.SaveNotice.Failed() });
            // A failed save that could not be read, before the interface went or meanwhile, is said now.
            if (session.Hidden.TakeCameBack())
                (void)session.SaveNotice.ShowUnseenFailure();
            // Picture mode has the game to itself: the pause menu under it waits.
            if (session.Pictures.IsActive())
            {
                session.Pictures.Frame();
                // The picture's own view comes and goes between frames, outside Vulkan's command
                // recording for the current scene.
                if (session.Pictures.Mode().NeedsBetweenFrames())
                {
                    Tasks::EnqueueGameThreadTask([]
                                                 {
                        if (s_Session)
                            s_Session->Pictures.Mode().BetweenFrames(); },
                                                 "KestrelPicture");
                }
                return {};
            }
            // The pause menu, and the scripted menu checks, which choose like a click would.
            const auto menu = session.Menu.Frame(running, session.OnShell, session.OnGame, session.Shell.Settings());
            if (menu.Request)
                return *menu.Request;
            if (menu.OpenPictureMode)
            {
                if (!session.NewGame.IsPending())
                    (void)session.Pictures.Enter(running);
                return {};
            }
            if (menu.HideInterface && !session.NewGame.IsPending())
                (void)session.Hidden.Hide(running, session.SaveNotice.Finished());
            if (menu.Choose == MenuFlow::Choice::NewGame)
                choice = Choice::NewGame;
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
            if (session.OnGame && std::exchange(session.StartDescent, false))
            {
                // Only this check bypasses paid staffing: a player's new game hires its operators.
                // Advance through the night with all listeners.
                auto& commands = running.GetGameState().Commands;
                const auto staff = commands.Submit(running, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 });
                const auto morning = commands.Submit(running, Clock::kAdvanceToCommand, AdvanceToCommand{ FirstDescent::kMorning, 0, 0 });
                if (!staff.Accepted || !morning.Accepted)
                    return GameAppShellRequest::Fail("[Playtest] The First Descent check's start was refused.");
            }
            if (session.OnGame && !session.NewGame.Frame(running))
                return GameAppShellRequest::Fail("[Playtest] The new game could not start in the morning.");
            if (session.Tour && session.LoadFailed)
                return GameAppShellRequest::Fail("[Playtest] The speed tour's game could not load.");
            if (session.OnGame && session.Tour && !session.NewGame.IsPending() &&
                session.Tour->Frame(running, session.Shell.FrameMs() / 1000.0f))
                return GameAppShellRequest::Quit();
            if (session.OnGame && session.SmokeDescent)
            {
                const auto* site = Construction::Find(running);
                const auto* lifts = Lifts::Find(running);
                const auto* clock = Clock::Find(running);
                if (session.DescentFrames >= SmokeTestTickCount && site && site->Parcel == FirstDescent::kParcel &&
                    site->TerrainFingerprint && site->Records.IsEmpty() && lifts && lifts->Staffing == Lifts::StaffingPolicy::FixtureSatisfied &&
                    clock && clock->StartMonth == 1 && clock->State.Now == FirstDescent::kMorning && Snow::Find(running))
                {
                    OLO_INFO("[Playtest] First Descent rendered and exiting");
                    return GameAppShellRequest::Quit();
                }
            }
            if (choice == Choice::NewGame)
            {
                const auto game = session.Shell.TakeNewGame();
                session.OpeningSave = false;
                session.Resort.StartNew(game.ResortName);
                if (session.SmokeDescent)
                {
                    // The First Descent check plays the fixed reference: January, without rating and patrol.
                    session.StartDescent = true;
                    session.NewGame.Cancel();
                    session.Shell.Chose(Choice::None);
                    return GameAppShellRequest::OpenNewGame(PlaytestShell::GameScene, World::MidwinterStart());
                }
                session.NewGame.Await();
                session.Shell.Chose(choice);
                return GameAppShellRequest::OpenNewGame(PlaytestShell::GameScene, nlohmann::json::object(), game.Winter);
            }
            if (choice == Choice::Continue)
            {
                session.OpeningSave = true;
                session.NewGame.Cancel();
                session.Shell.Chose(choice);
                session.Resort.Continue(session.Shell.SaveSlot());
                return GameAppShellRequest::Open(PlaytestShell::GameScene, FString(std::string_view(session.Shell.SaveSlot())));
            }
            return {};
        }

        // Whether the game may close now (MenuFlow::AskToClose). False while a save is written,
        // which asks again when it ends, and when one failed unread: closing would lose what the
        // player meant to keep.
        [[nodiscard]] bool MayClose(PlaytestSession& session)
        {
            // What the player may have to read or answer is on the menus, not on a picture.
            session.Pictures.Leave();
            session.Hidden.Show();
            const auto answer = session.Menu.AskToClose(session.Screens, session.OnGame, session.Shell.Settings());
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

        bool PlaytestKeyPressed(KeyCode key, Scene& running);

        // A gamepad on a screen with controls, in picture mode and while the interface is hidden. Every
        // frame, so a button held from before the screen opened never reads as a press on it.
        void TakeGamepad(PlaytestSession& session, Scene& running)
        {
            const auto keys = session.Pad.Press(Kestrel::Menu::PadKeys::Read(), session.Shell.FrameSeconds());
            auto* window = static_cast<GLFWwindow*>(Application::Get().GetWindow().GetNativeWindow());
            if (!Kestrel::Menu::PadKeys::HasListener({ .Controls = session.Screens.WantsInput(),
                                                       .PictureMode = session.Pictures.IsActive(),
                                                       .HiddenInterface = session.Hidden.IsActive(),
                                                       .Feedback = session.Feedback->IsOpen(),
                                                       .Focused = window && glfwGetWindowAttrib(window, GLFW_FOCUSED) == GLFW_TRUE }))
                return;
            for (const KeyCode key : keys)
                (void)PlaytestKeyPressed(key, running);
        }

        GameAppShellRequest PlaytestFrame(Scene& running)
        {
            if (!s_Session)
                return {};
            TakeGamepad(*s_Session, running);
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
            if (session.Pictures.IsActive())
            {
                session.Pictures.Draw(session.Screens);
                return;
            }
            if (!session.OnShell)
            {
                if (session.OnGame && session.SmokeDescent)
                    ++session.DescentFrames;
                (void)session.Menu.Draw(session.Screens, session.OnGame, session.Shell.Settings());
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
                session.LastChoice = PlaytestShell::Choice::NewGame;
            else if (session.LauncherFrames == SmokeTestTickCount && session.Tour)
                session.LastChoice = session.Shell.SelectNewestSave() ? PlaytestShell::Choice::Continue : PlaytestShell::Choice::NewGame;
            else if (session.LauncherFrames == SmokeTestTickCount && session.Smoke)
            {
                OLO_INFO("[Playtest] Launcher rendered and exiting");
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
            // No notice over a picture or a film: it counts as unread and shows again afterwards.
            const bool picture = session.Pictures.IsActive();
            const bool hidden = session.Hidden.IsActive();
            // While the mouse turns the picture mode's camera it points at nothing.
            const glm::vec2 cursor = session.Pictures.IsLooking() ? glm::vec2(-1.0f) : CursorPosition();
            // The main menu has its own style and the evening behind it; Settings and Credits stand on
            // the same evening in the player's theme.
            const bool launcher = session.OnShell && !session.Shell.BenchmarkActive();
            const auto& chosen = Kestrel::Menu::ThemeFor(UserSettings::Get().Interface.Theme);
            const auto& theme = launcher && session.Shell.IsOnFrontPage() ? Kestrel::Menu::FrontTheme() : chosen;
            session.Screens.Begin(window.GetFramebufferWidth(), window.GetFramebufferHeight(), theme, input, cursor);
            if (launcher)
                session.Evening.Draw(session.Screens, std::chrono::duration<f64>(std::chrono::steady_clock::now() - session.Opened).count());
            // KESTREL's own pointer in the player's theme (#2205). In the game the build mode says
            // which one fits; on a menu and on the picture mode's panel it selects.
            Pointers::Follow(chosen);
            if (session.Screens.WantsInput() || session.OnShell || !input || picture)
                GamePointer::Show(static_cast<u32>(Pointers::Shape::Select));
            DrawScreens(session);
            if (hidden)
                session.Screens.Toast(session.Hidden.Hint(), false);
            else if (!picture)
            {
                if (session.Menu.ClosesAfterSave())
                    session.Screens.Toast("Saving... KESTREL closes when the save is written.", false);
                else
                    session.Screens.Toast(session.SaveNotice.Text(), session.SaveNotice.Failed());
            }
            // The feedback form can cover the notice, so what is shown under it counts as unread.
            if (session.Feedback->IsOpen() || picture || hidden)
                session.SaveNotice.Covered();
            else
                session.SaveNotice.Drawn();
            // Not in a benchmark, whose report and pictures are its own, nor over a picture, a film or a recording.
            session.FrameRate.Add(session.Shell.FrameMs());
            if (!session.Shell.BenchmarkActive() && !picture && !hidden)
                session.Screens.Corner(session.FrameRate.Text(FrameRateCounter::Shown(UserSettings::Get().Interface.FrameRate)));
            session.Screens.End();
            // Held while a screen with controls is up, the feedback form open over it included: a
            // gap when the form closes would let the wheel reach the camera. Picture mode holds it
            // with its panel hidden too: its keys must not build a lift.
            if (session.Screens.WantsInput() || session.Pictures.IsActive())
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
            if (session.Pictures.IsActive())
            {
                // Beside the panel the wheel is the lens.
                dispatcher.Dispatch<MouseScrolledEvent>([&](const MouseScrolledEvent& e)
                                                        {
                    if (session.Pictures.IsLooking() || !screens.IsOverWindow(CursorPosition()))
                    {
                        session.Pictures.Zoom(e.GetYOffset());
                        handled = true;
                    }
                    return handled; });
                if (handled)
                    return true;
            }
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
            if (s_Session && s_Session->Pictures.IsActive())
            {
                s_Session->Pictures.KeyPressed(key, s_Session->Screens);
                return true;
            }
            if (s_Session && s_Session->Hidden.KeyPressed(key))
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
            if (s_Session && key == Key::F9 && s_Session->OnGame)
            {
                // Not in the first frames of a new game, while its night is still being run.
                if (!s_Session->NewGame.IsPending())
                    (void)s_Session->Pictures.Enter(running);
                return true;
            }
            // From the pause menu it is the menu's own entry (MenuFlow::KeyPressed).
            if (s_Session && key == Key::F10 && s_Session->OnGame && !s_Session->Menu.IsPaused())
            {
                if (!s_Session->NewGame.IsPending())
                    (void)s_Session->Hidden.Hide(running, s_Session->SaveNotice.Finished());
                return true;
            }
            if (s_Session && key == Key::F3)
            {
                auto choice = UserSettings::Get().Interface;
                choice.FrameRate = FrameRateCounter::Next(FrameRateCounter::Shown(choice.FrameRate));
                (void)UserSettings::SaveInterface(choice); // a failed save is logged, and the choice still applies
                // An open Settings screen edits a copy: it must not put the old choice back.
                if (auto& settings = s_Session->Shell.Settings(); settings.IsOpen())
                    settings.Edited().Interface.FrameRate = choice.FrameRate;
                return true;
            }
            // Up / Down / Tab / Enter / Space / Left / Right on a screen with controls (Esc keeps
            // its layered meaning below).
            if (s_Session && s_Session->Screens.OnKey(key))
                return true;
            if (s_Session && s_Session->Menu.KeyPressed(key, running, s_Session->OnGame, s_Session->Shell.Settings()))
                return true;
            if (s_Session && key == Key::Escape && s_Session->OnShell && s_Session->Shell.OnEscape())
                return true;
            if (!s_Session || key != Key::F5 || !s_Session->OnGame)
                return false;
            // One save at a time: the notice on screen says the last one is still being written.
            if (s_Session->SaveNotice.Saving())
                return true;
            // A quick save is as fresh as an autosave: the next one is due a full interval later.
            s_Session->AutoSaves.Restart();
            ResortSaves::QuickSave(running, s_Session->Resort, s_Session->SaveNotice);
            return true;
        }

        void ClosePlaytest()
        {
            if (!s_Session)
                return;
            s_Session->ScreenCapture.reset();
            s_Session->Pictures.SceneEnded();
            s_Session->Hidden.SceneEnded();
            s_Session->Play.Stop();
            Pointers::Clear();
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
            GameLoadingStyle style{ theme.SurfaceInset, theme.SurfaceRaised, theme.Text, theme.Accent, theme.PanelRadius };
            // The poster (#2208), with the progress in the free band under it. Its file is looked for
            // until it is found, not with every frame the loading screen draws.
            static std::filesystem::path s_Poster;
            if (s_Poster.empty())
                s_Poster = Kestrel::Menu::MenuFile("Poster.jpg");
            style.Picture = s_Poster;
            style.PictureBand = { 0.052f, 0.826f, 0.948f, 0.972f };
            style.PictureText = { 0.106f, 0.184f, 0.298f, 1.0f };
            style.PictureAccent = { 0.784f, 0.271f, 0.184f, 1.0f };
            style.PictureTrack = { 0.106f, 0.184f, 0.298f, 0.22f };
            return style;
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
