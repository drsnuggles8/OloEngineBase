// OLO_TEST_LAYER: Functional
// Visual evidence and frame-time benchmark for snow facing low sun (playtest point 1, #2165, #2204).
//
// Captures groomed + ungroomed winter snow at three times of day (LowMorning 08:45, Midday 12:30,
// LowAfternoon 16:00) and three distances (Near 15 m, 60 m, Strategy 500 m), looking toward the
// low sun so specular sheen, micro-relief shadows, and crystal glints are directly exposed.
//
// Off unless asked for, one process per backend:
//   OLO_KESTREL_SNOW_SUN_VISUAL=vulkan|gl
//   OLO_KESTREL_SNOW_SUN_PREFIX=SnowSunBefore
//   OLO_KESTREL_SNOW_SUN_PATHS=Forward          (comma-separated: Forward,ForwardPlus,Deferred)
//   OLO_KESTREL_SNOW_SUN_TIMES=LowMorning,...   (optional subset)
//   OLO_KESTREL_SNOW_SUN_DISTS=Near15m,...      (optional subset; "Piste" looks straight down on the groomed run)
//   OLO_KESTREL_SNOW_SUN_CLOUD=0.95             (share of the sky under cloud, default clear)
//   OLO_KESTREL_SNOW_SUN_STRIP=12               (that many consecutive frames, the camera drifting 1 m/s sideways)
//   OLO_KESTREL_SNOW_SUN_TIMING=1               (the card's own time for 600 frames, median/p95/p99 at 1080p on LowMorning 15 m)
//   Kestrel-Tests --gtest_filter=KestrelSnowSunVisualEvidence.*

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"
#include "KestrelVisualCapture.h"
#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Network/KestrelTrailTool.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/WinterLook.h"
#include "Kestrel/Simulation/FirstDescentLab.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Renderer/Debug/GPUPassTimerPool.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/SceneTransition.h"
#include "OloEngine/Scene/TerrainGround.h"

#include <glm/gtc/quaternion.hpp>
#include <gtest/gtest.h>
#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <format>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    namespace
    {
        using namespace OloEngine;

        constexpr u64 kDay = 86'400;

        std::string SnowSunWorldOnly()
        {
            const YAML::Node source = YAML::LoadFile((ProjectDirectory() / "Assets/Scenes/KestrelStart.olo").string());
            YAML::Node world;
            for (const char* key : { "Scene", "Version", "GameModule", "FogSettings", "PostProcessSettings", "SnowSettings" })
                world[key] = source[key];
            YAML::Node kept(YAML::NodeType::Sequence);
            for (const auto& entity : source["Entities"])
            {
                const auto tag = entity["TagComponent"]["Tag"].as<std::string>("");
                if (tag != "Strategy Camera" && tag != "Prototype Massif" && tag != "Construction Site" && tag != "Resort Economy" && tag != "Sun")
                    continue;
                YAML::Node copy = YAML::Clone(entity);
                copy.remove("ScriptComponent");
                kept.push_back(copy);
            }
            world["Entities"] = kept;
            YAML::Emitter out;
            out << world;
            return out.c_str();
        }

        void AdvanceToTime(Scene& scene, u64 target)
        {
            ASSERT_TRUE(scene.GetGameState().Commands.Submit(scene, Clock::kAdvanceToCommand, AdvanceToCommand{ target, 0, 0 }).Accepted);
            for (u32 step = 0; step < 200'000 && Clock::Now(scene) < target; ++step)
                scene.OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
            ASSERT_EQ(Clock::Now(scene), target);
        }

        template<typename T>
        void ApplyCmd(Scene& scene, std::string_view name, const T& command)
        {
            const auto receipt = scene.GetGameState().Commands.Submit(scene, name, command);
            ASSERT_TRUE(receipt.Accepted) << name << ": " << receipt.Reason;
            for (i32 frame = 0; frame < 3; ++frame)
                scene.OnUpdateRuntime(Timestep{ 0.0f });
            const auto outcome = scene.GetGameState().Commands.GetOutcome(receipt.Id);
            ASSERT_EQ(outcome.Status, GameCommandStatus::Applied) << name << ": " << outcome.Reason;
        }

        void ColdWinterDays(Scene& scene, u32 days, u32 hour, u32 minute, f32 cloud)
        {
            for (u32 day = 0; day <= days; ++day)
            {
                const u64 midnight = Clock::Now(scene) / kDay * kDay;
                auto& today = Weather::Find(scene)->Today;
                today.Station.TemperatureC = -7.0f;
                today.Summit.TemperatureC = -13.0f;
                for (auto* sky : { &today.Station, &today.Summit })
                {
                    sky->PrecipitationMm = 0.0f;
                    sky->CloudFraction = cloud;
                    sky->WindMetresPerSecond = 2.0f;
                }
                today.PrecipitationStartHour = 0;
                today.PrecipitationHours = 1;
                const u64 target = day == days ? midnight + hour * 3'600ull + minute * 60ull : midnight + kDay;
                if (target > Clock::Now(scene))
                    ASSERT_NO_FATAL_FAILURE(AdvanceToTime(scene, target));
            }
        }

        bool CsvAllows(const std::optional<std::string>& csv, std::string_view item)
        {
            if (!csv || csv->empty())
                return true;
            const std::string padded = "," + *csv + ",";
            return padded.find("," + std::string(item) + ",") != std::string::npos;
        }

        void AimAt(Scene& scene, const glm::vec3& eye, const glm::vec3& target)
        {
            Entity camera = scene.GetPrimaryCameraEntity();
            ASSERT_TRUE(camera);
            auto& transform = camera.GetComponent<TransformComponent>();
            transform.Translation = scene.AbsoluteToRebased(eye);
            transform.SetRotation(glm::quatLookAt(glm::normalize(target - eye), glm::vec3(0.0f, 1.0f, 0.0f)));
        }

        struct TimeShot
        {
            const char* Name;
            u32 Hour;
            u32 Minute;
        };

        struct DistShot
        {
            const char* Name;
            glm::vec3 EyeOffset; // from piste target, metres
        };
    } // namespace

    TEST(KestrelSnowSunVisualEvidence, ThreeTimesOfDayAndThreeDistances)
    {
        const auto mode = Env::Get("OLO_KESTREL_SNOW_SUN_VISUAL");
        if (!mode || mode->empty())
            GTEST_SKIP() << "Set OLO_KESTREL_SNOW_SUN_VISUAL=vulkan or gl to capture snow-in-the-sun evidence";
        const bool vulkan = *mode == "vulkan";
        const std::string backend = vulkan ? "Vulkan" : "OpenGL";
        const std::string prefix = Env::Get("OLO_KESTREL_SNOW_SUN_PREFIX").value_or("SnowSun");
        const auto wantedPaths = Env::Get("OLO_KESTREL_SNOW_SUN_PATHS");
        const auto wantedTimes = Env::Get("OLO_KESTREL_SNOW_SUN_TIMES");
        const auto wantedDists = Env::Get("OLO_KESTREL_SNOW_SUN_DISTS");
        const f32 cloud = std::stof(Env::Get("OLO_KESTREL_SNOW_SUN_CLOUD").value_or("0.02"));
        const u32 stripFrames = static_cast<u32>(std::stoul(Env::Get("OLO_KESTREL_SNOW_SUN_STRIP").value_or("0")));
        const bool timingMode = Env::Get("OLO_KESTREL_SNOW_SUN_TIMING").value_or("0") == "1";

        const std::filesystem::path editorRoot = ProjectDirectory().parent_path();
        struct RestoreCwd
        {
            std::filesystem::path Path = std::filesystem::current_path();
            ~RestoreCwd()
            {
                std::error_code ignored;
                std::filesystem::current_path(Path, ignored);
            }
        } restoreCwd;
        std::filesystem::current_path(editorRoot);

        VisualCaptureDevice device;
        ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL snow-in-the-sun capture"));

        auto scene = Scene::Create();
        ASSERT_TRUE(SceneSerializer(scene).DeserializeFromYAML(SnowSunWorldOnly()));
        scene->SetIs3DModeEnabled(true);
        scene->SetRenderingEnabled(false);
        scene->OnViewportResize(kCaptureWidth, kCaptureHeight);
        Renderer3D::OnWindowResize(kCaptureWidth, kCaptureHeight);
        SceneTransition::ApplySceneRenderSettings(*scene);
        for (const auto entity : scene->GetAllEntitiesWith<KestrelConstructionComponent>())
            scene->GetAllEntitiesWith<KestrelConstructionComponent>().get<KestrelConstructionComponent>(entity).OpeningCapital = 1'000'000;
        scene->PinGameContent();
        auto& clock = Clock::Ensure(*scene);
        clock.StartMonth = 11;
        scene->OnRuntimeStart();
        struct StopRuntimeOnExit
        {
            Scene& Target;
            ~StopRuntimeOnExit()
            {
                Target.OnRuntimeStop();
            }
        } stopRuntime{ *scene };
        auto* running = Clock::Find(*scene);
        ASSERT_NE(running, nullptr);
        running->StepBudgetMicroseconds = 0;
        running->Pacing.Speed = 0;

        // Midwinter snowpack, groomed blue run + untouched snow beside it.
        ASSERT_NO_FATAL_FAILURE(AdvanceToTime(*scene, 74 * kDay + 8 * 3'600));
        ASSERT_NO_FATAL_FAILURE(ApplyCmd(*scene, LiftTool::kBuildCommand, FirstDescent::Tow(*scene)));
        const u64 lift = Construction::Find(*scene)->Records.Last().Id;
        ASSERT_NO_FATAL_FAILURE(ApplyCmd(*scene, Construction::kTest, Construction::ObjectCommand{ lift }));
        const auto built = LiftTool::FindBuilt(*scene, lift);
        ASSERT_TRUE(built);
        const auto trail = FirstDescent::Run(*scene, *built);
        ASSERT_NO_FATAL_FAILURE(ApplyCmd(*scene, PisteNetwork::kBuildTrail, trail));
        const u64 groomedId = Construction::Find(*scene)->Records.Last().Id;
        ASSERT_NO_FATAL_FAILURE(ApplyCmd(*scene, Construction::kOpen, Construction::ObjectCommand{ groomedId }));

        // Two cold days (1 night shift) so the run is groomed and dry powder lies beside it.
        ASSERT_NO_FATAL_FAILURE(ColdWinterDays(*scene, 2, 8, 45, cloud));

        const TerrainGroundSampler ground(*scene);
        const auto toMetres = [](PisteNetwork::Point p) -> glm::vec2
        { return glm::vec2(static_cast<f32>(p.X), static_cast<f32>(p.Z)) * 0.01f; };
        // Middle of the groomed run, looking south-southeast (toward the low winter sun, matching 2.png).
        const glm::vec2 midXZ = (toMetres(trail.Points[1]) + toMetres(trail.Points[2])) * 0.5f;
        const glm::vec3 target(midXZ.x, ground.HeightAt(midXZ.x, midXZ.y).value_or(0.0f), midXZ.y);

        // Camera behind/upslope looking down-slope toward the low winter sun (+z / +x) so specular
        // reflection on the snow faces the camera, just like playtest picture 2.png.
        const std::array<DistShot, 4> dists{ {
            { "Near15m", glm::vec3(-4.0f, 5.5f, -14.0f) },
            { "Mid60m", glm::vec3(-16.0f, 22.0f, -54.0f) },
            { "Strategy", glm::vec3(-160.0f, 260.0f, -400.0f) },
            { "Piste", glm::vec3(3.0f, 9.0f, 6.0f) },
        } };
        const std::array<TimeShot, 3> times{ {
            { "LowMorning", 8, 45 },
            { "Midday", 12, 30 },
            { "LowAfternoon", 16, 0 },
        } };

        const std::array<std::pair<RenderingPath, const char*>, 3> allPaths{ {
            { RenderingPath::Forward, "Forward" },
            { RenderingPath::ForwardPlus, "ForwardPlus" },
            { RenderingPath::Deferred, "Deferred" },
        } };
        const std::optional<std::string> pathFilter = wantedPaths ? wantedPaths : std::optional<std::string>("Forward");

        const auto outDir = editorRoot / "assets" / "tests" / "visual";
        auto& settings = Renderer3D::GetRendererSettings();

        const auto frames = [&](u32 count)
        {
            for (u32 frame = 0; frame < count; ++frame)
                device.Frame([&]()
                             {
                                 WinterLook::Present(*scene, 1.0f / 60.0f);
                                 GuestCrowd::Present(*scene, 1.0f / 60.0f, true);
                                 scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f }); });
        };

        if (timingMode)
        {
            settings.Path = RenderingPath::Forward;
            Renderer3D::ApplyRendererSettings();
            glm::vec3 eye = target + dists[0].EyeOffset;
            if (const auto gy = ground.HeightAt(eye.x, eye.z))
                eye.y = std::max(eye.y, *gy + 3.0f);
            ASSERT_NO_FATAL_FAILURE(AimAt(*scene, eye, target));
            scene->SetRenderingEnabled(true);
            frames(2);
            for (u32 waited = 0; waited < 900 && Clock::Find(*scene)->Rate.SolarHandoff; ++waited)
                frames(1);
            frames(90); // warm up
            // The card's time comes from its own timestamps, a few frames after the frame itself: the
            // clock around a frame sees only the processor's share of it.
            std::vector<f64> gpu;
            std::vector<f64> wall;
            u64 lastFrame = GPUPassTimerPool::GetInstance().GetLastFrameTimings().FrameNumber;
            for (u32 i = 0; i < 600; ++i)
            {
                const auto start = std::chrono::steady_clock::now();
                frames(1);
                wall.push_back(std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - start).count());
                const auto timings = GPUPassTimerPool::GetInstance().GetLastFrameTimings();
                if (timings.FrameNumber <= lastFrame || timings.IsStale() || !timings.Frame.IsValid())
                    continue;
                lastFrame = timings.FrameNumber;
                gpu.push_back(timings.Frame.GpuMs);
            }
            ASSERT_GE(gpu.size(), 500u) << "the card reported too few of its frames";
            const auto print = [&](std::string_view what, std::vector<f64>& ms)
            {
                std::ranges::sort(ms);
                std::cout << "[SnowSunTiming] " << prefix << " " << backend << " Forward Near15m 1080p " << what << ": median="
                          << ms[ms.size() / 2] << " ms, p95=" << ms[ms.size() * 95 / 100] << " ms, p99=" << ms[ms.size() * 99 / 100]
                          << " ms, n=" << ms.size() << '\n';
            };
            print("card", gpu);
            print("whole frame", wall);
            scene->SetRenderingEnabled(false);
            return;
        }

        const u64 baseMidnight = Clock::Now(*scene) / kDay * kDay;
        for (const TimeShot& ts : times)
        {
            if (!CsvAllows(wantedTimes, ts.Name))
                continue;
            const u64 targetSec = baseMidnight + ts.Hour * 3'600ull + ts.Minute * 60ull;
            if (targetSec > Clock::Now(*scene))
                ASSERT_NO_FATAL_FAILURE(AdvanceToTime(*scene, targetSec));
            bool settledSun = false;

            for (const auto& [path, pathName] : allPaths)
            {
                if (!CsvAllows(pathFilter, pathName))
                    continue;
                settings.Path = path;
                Renderer3D::ApplyRendererSettings();

                for (const DistShot& ds : dists)
                {
                    if (!CsvAllows(wantedDists, ds.Name))
                        continue;
                    glm::vec3 eye = target + ds.EyeOffset;
                    if (const auto gy = ground.HeightAt(eye.x, eye.z))
                        eye.y = std::max(eye.y, *gy + 3.0f);
                    ASSERT_NO_FATAL_FAILURE(AimAt(*scene, eye, target));
                    scene->SetRenderingEnabled(true);
                    if (!settledSun)
                    {
                        frames(2);
                        for (u32 waited = 0; waited < 900 && Clock::Find(*scene)->Rate.SolarHandoff; ++waited)
                            frames(1);
                        ASSERT_FALSE(Clock::Find(*scene)->Rate.SolarHandoff);
                        frames(150);
                        settledSun = true;
                    }
                    frames(60);

                    const std::string filename = std::format("{}_{}_{}_{}_{}.png", prefix, backend, pathName, ts.Name, ds.Name);
                    const auto pixels = CaptureUIComposite(outDir / filename);
                    ASSERT_EQ(pixels.size(), static_cast<sizet>(kCaptureWidth) * kCaptureHeight * 4);
                    const f64 luma = MeanLuminance(pixels, kCaptureWidth / 2 - 200, kCaptureHeight / 2 - 120,
                                                   kCaptureWidth / 2 + 200, kCaptureHeight / 2 + 120);
                    std::cout << "[SnowSun] " << filename << " centerLuma=" << luma << '\n';
                    EXPECT_GT(luma, 5.0) << filename << " is black";
                    const glm::vec3 right = glm::normalize(glm::cross(target - eye, glm::vec3(0.0f, 1.0f, 0.0f)));
                    for (u32 step = 0; step < stripFrames; ++step)
                    {
                        const glm::vec3 drift = right * (static_cast<f32>(step + 1) / 60.0f);
                        ASSERT_NO_FATAL_FAILURE(AimAt(*scene, eye + drift, target + drift));
                        frames(1);
                        (void)CaptureUIComposite(outDir / std::format("{}_{}_{}_{}_{}_Strip{:02}.png", prefix, backend, pathName, ts.Name, ds.Name, step));
                    }
                    scene->SetRenderingEnabled(false);
                }
            }
        }
    }
} // namespace Kestrel::Tests
