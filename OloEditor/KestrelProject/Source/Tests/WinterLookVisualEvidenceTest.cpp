// OLO_TEST_LAYER: Functional
// The winter look on the real mountain (#2165), 1920x1080, offscreen. A winter is played through
// the simulation from November, the first tow and run are built and groomed, and the valley is
// photographed from four distances: before a snowfall, during it, the morning after, and in a thaw.
//
// Off unless asked for, one process per backend:
//   OLO_KESTREL_WINTER_VISUAL=gl|vulkan        the captures, on every rendering path
//   OLO_KESTREL_WINTER_DEFERRED_ONLY=1         one path, for a quick look
//   OLO_KESTREL_WINTER_SHOTS=After_EyeHeight,Thaw_25m   these pictures alone
//   OLO_KESTREL_WINTER_FIRST_VIEW=1            a player's first game instead (#2169): the first
//                                              morning of November and the first snow in the valley
//   Kestrel-Tests --gtest_filter=KestrelWinterLookVisualEvidence.*
// PNGs: OloEditor/assets/tests/visual/KestrelWinter[Off]_<Backend>_<Path>_<Weather>_<Distance>.png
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
#include "Kestrel/Snow/KestrelSnowOperations.h"
#include "Kestrel/Weather/KestrelMicroclimate.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/SceneTransition.h"
#include "OloEngine/Scene/TerrainGround.h"

#include <gtest/gtest.h>
#include <yaml-cpp/yaml.h>

#include <array>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace Kestrel::Tests
{
    namespace
    {
        using namespace OloEngine;

        constexpr u64 kDay = 86'400;

        // The start scene's world without its HUD and scripts: they need the C# runtime
        // and would cover the mountain.
        std::string WorldOnly()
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

        void AdvanceTo(Scene& scene, u64 target)
        {
            ASSERT_TRUE(scene.GetGameState().Commands.Submit(scene, Clock::kAdvanceToCommand, AdvanceToCommand{ target, 0, 0 }).Accepted);
            for (u32 step = 0; step < 200'000 && Clock::Now(scene) < target; ++step)
                scene.OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
            ASSERT_EQ(Clock::Now(scene), target);
        }

        template<typename T>
        void Command(Scene& scene, std::string_view name, const T& command)
        {
            const auto receipt = scene.GetGameState().Commands.Submit(scene, name, command);
            ASSERT_TRUE(receipt.Accepted) << name << ": " << receipt.Reason;
            for (i32 frame = 0; frame < 3; ++frame)
                scene.OnUpdateRuntime(Timestep{ 0.0f });
            const auto outcome = scene.GetGameState().Commands.GetOutcome(receipt.Id);
            ASSERT_EQ(outcome.Status, GameCommandStatus::Applied) << name << ": " << outcome.Reason;
        }

        // Plays from the current midnight to `hour`, `days` later, under one kind of weather.
        void Play(Scene& scene, u32 days, u32 hour, f32 temperature, f32 snowMillimetres, f32 cloud, u8 start, u8 hours, f32 wind)
        {
            for (u32 day = 0; day <= days; ++day)
            {
                const u64 midnight = Clock::Now(scene) / kDay * kDay;
                auto& today = Weather::Find(scene)->Today;
                today.Station.TemperatureC = temperature;
                today.Summit.TemperatureC = temperature - 6.0f;
                for (auto* sky : { &today.Station, &today.Summit })
                {
                    sky->PrecipitationMm = snowMillimetres;
                    sky->CloudFraction = cloud;
                    sky->WindMetresPerSecond = wind;
                }
                today.PrecipitationStartHour = start;
                today.PrecipitationHours = hours;
                const u64 target = day == days ? midnight + hour * 3'600ull : midnight + kDay;
                if (target > Clock::Now(scene))
                    ASSERT_NO_FATAL_FAILURE(AdvanceTo(scene, target));
            }
        }

        struct Shot
        {
            const char* Name;
            glm::vec3 Eye;
            glm::vec3 Target;
        };

        void Aim(Scene& scene, const Shot& shot)
        {
            Entity camera = scene.GetPrimaryCameraEntity();
            ASSERT_TRUE(camera);
            auto& transform = camera.GetComponent<TransformComponent>();
            transform.Translation = shot.Eye;
            transform.SetRotationEuler(glm::eulerAngles(glm::quatLookAt(glm::normalize(shot.Target - shot.Eye), glm::vec3(0.0f, 1.0f, 0.0f))));
        }
    } // namespace

    TEST(KestrelWinterLookVisualEvidence, FourDistancesThroughASnowfallAndAThaw)
    {
        const auto mode = Env::Get("OLO_KESTREL_WINTER_VISUAL");
        if (!mode || mode->empty())
            GTEST_SKIP() << "Set OLO_KESTREL_WINTER_VISUAL=gl or vulkan to photograph the winter";
        const bool vulkan = *mode == "vulkan";
        const std::string backend = vulkan ? "Vulkan" : "OpenGL";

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
        ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL winter capture"));

        auto scene = Scene::Create();
        ASSERT_TRUE(SceneSerializer(scene).DeserializeFromYAML(WorldOnly()));
        scene->SetIs3DModeEnabled(true);
        scene->SetRenderingEnabled(false);
        scene->OnViewportResize(kCaptureWidth, kCaptureHeight);
        Renderer3D::OnWindowResize(kCaptureWidth, kCaptureHeight);
        // The scene's tone curve and exposure, as the runtime applies them when it opens a scene.
        SceneTransition::ApplySceneRenderSettings(*scene);
        scene->PinGameContent();
        auto& clock = Clock::Ensure(*scene);
        clock.StartMonth = 11;
        const bool firstView = Env::Get("OLO_KESTREL_WINTER_FIRST_VIEW").has_value();
        if (firstView)
            scene->PrepareNewGameWorld({ .Seed = 1908, .Data = {} });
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

        // November to mid January: the snowpack is the simulation's own. A new game opens at
        // midnight, so its first view waits for daylight.
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, (firstView ? 0 : 74 * kDay) + 9 * 3'600));
        ASSERT_NO_FATAL_FAILURE(Command(*scene, LiftTool::kBuildCommand, FirstDescent::Tow(*scene)));
        const u64 lift = Construction::Find(*scene)->Records.Last().Id;
        ASSERT_NO_FATAL_FAILURE(Command(*scene, Construction::kTest, Construction::ObjectCommand{ lift }));
        const auto built = LiftTool::FindBuilt(*scene, lift);
        ASSERT_TRUE(built);
        const auto trail = FirstDescent::Run(*scene, *built);
        ASSERT_NO_FATAL_FAILURE(Command(*scene, PisteNetwork::kBuildTrail, trail));
        ASSERT_NO_FATAL_FAILURE(Command(*scene, Construction::kOpen, Construction::ObjectCommand{ Construction::Find(*scene)->Records.Last().Id }));

        // Where to stand: beside the middle of the run's first leg, looking down it. The run
        // bends, so the middle between its two ends lies off it.
        const TerrainGroundSampler ground(*scene);
        const auto at = [&](glm::vec2 xz, f32 above)
        { return glm::vec3(xz.x, ground.HeightAt(xz.x, xz.y).value_or(0.0f) + above, xz.y); };
        const auto point = [&](u32 index)
        { return glm::vec2(static_cast<f32>(trail.Points[index].X), static_cast<f32>(trail.Points[index].Z)) * 0.01f; };
        const glm::vec2 top = point(0);
        const glm::vec2 bottom = point(1);
        const glm::vec2 down = glm::normalize(bottom - top);
        const glm::vec2 side(-down.y, down.x);
        const glm::vec2 middle = (top + bottom) * 0.5f;
        const std::array<Shot, 7> shots{ {
            { "EyeHeight", at(middle + side * 5.0f - down * 6.0f, 1.8f), at(middle + down * 14.0f, 0.5f) },
            { "25m", at(middle + side * 22.0f - down * 12.0f, 9.0f), at(middle, 0.0f) },
            { "100m", at(middle + side * 60.0f - down * 40.0f, 65.0f), at(middle, 0.0f) },
            { "Trees120m", at(middle + side * 190.0f, 30.0f), at(middle + side * 310.0f, 6.0f) },
            { "500m", at(middle, 0.0f) + glm::vec3(side.x * 330.0f, 350.0f, side.y * 330.0f), at(middle, 0.0f) },
            // What the strategy camera shows when the scene opens.
            { "FirstView", FirstDescent::kOverlook, FirstDescent::OverlookTarget() },
            { "2500m", at(middle, 0.0f) + glm::vec3(side.x * 2'000.0f, 1'450.0f, side.y * 2'000.0f), at(middle, 0.0f) },
        } };

        const auto outDir = editorRoot / "assets" / "tests" / "visual";
        auto& settings = Renderer3D::GetRendererSettings();
        const auto photograph = [&](const std::string& weather, bool everyPath)
        {
            bool daylight = false;
            for (const auto& [path, pathName] : { std::pair{ RenderingPath::Deferred, "Deferred" }, { RenderingPath::Forward, "Forward" }, { RenderingPath::ForwardPlus, "ForwardPlus" } })
            {
                if (path != RenderingPath::Deferred && !everyPath)
                    continue;
                settings.Path = path;
                Renderer3D::ApplyRendererSettings();
                for (const Shot& shot : shots)
                {
                    if (const auto wanted = Env::Get("OLO_KESTREL_WINTER_SHOTS");
                        wanted && ("," + *wanted + ",").find("," + weather + "_" + shot.Name + ",") == std::string::npos)
                        continue;
                    ASSERT_NO_FATAL_FAILURE(Aim(*scene, shot));
                    scene->SetRenderingEnabled(true);
                    const auto frames = [&](u32 count)
                    {
                        for (u32 frame = 0; frame < count; ++frame)
                            device.Frame([&]()
                                         {
                                             WinterLook::Present(*scene, 1.0f / 60.0f);
                                             // The run's marks (#2206): the player never sees the snow without them.
                                             GuestCrowd::Present(*scene, 1.0f / 60.0f, true);
                                             scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f }); });
                    };
                    // After an advance the shown sun follows the calendar's hour over some
                    // seconds, and the exposure follows the sun.
                    if (!daylight)
                    {
                        frames(2);
                        for (u32 waited = 0; waited < 900 && Clock::Find(*scene)->Rate.SolarHandoff; ++waited)
                            frames(1);
                        ASSERT_FALSE(Clock::Find(*scene)->Rate.SolarHandoff) << "the sun never reached the calendar's hour";
                        frames(240);
                        daylight = true;
                    }
                    frames(90); // the virtual texture, the streamed trees and the exposure settle
                    const std::string name = "_" + backend + "_" + pathName + "_" + weather + "_" + shot.Name + ".png";
                    const auto on = CaptureUIComposite(outDir / ("KestrelWinter" + name));
                    ASSERT_EQ(on.size(), static_cast<sizet>(kCaptureWidth) * kCaptureHeight * 4);
                    const f64 light = MeanLuminance(on, 0, kCaptureHeight / 3, kCaptureWidth, kCaptureHeight);
                    std::cout << "[KestrelWinter] " << name << " ground luminance " << light << '\n';
                    EXPECT_GT(light, 10.0) << "a black frame";
                    if (weather == "Before" && everyPath)
                    {
                        scene->GetSnowSettings().Surface.Enabled = Renderer3D::GetSnowSettings().Surface.Enabled = false;
                        frames(12);
                        const auto off = CaptureUIComposite(outDir / ("KestrelWinterOff" + name));
                        scene->GetSnowSettings().Surface.Enabled = Renderer3D::GetSnowSettings().Surface.Enabled = true;
                        EXPECT_GT(DifferingPixels(on, off), kCaptureWidth * kCaptureHeight / 10u) << name << ": the snow map draws nothing";
                    }
                    scene->SetRenderingEnabled(false);
                }
            }
        };

        if (firstView)
        {
            ASSERT_NO_FATAL_FAILURE(photograph("FirstMorning", !Env::Get("OLO_KESTREL_WINTER_DEFERRED_ONLY")));
            const auto* field = Snow::Find(*scene);
            const auto uv = Weather::TerrainUV(*Weather::Find(*scene)->Microclimate, bottom);
            ASSERT_TRUE(uv);
            const auto depth = [&]
            { return field->Grid[field->Grid.Index(static_cast<i32>(uv->x * Snow::kResolution), static_cast<i32>(uv->y * Snow::kResolution))].Snow.DepthMm(); };
            for (u32 day = 1; day < 100 && depth() < 50; ++day)
                ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, day * kDay + 10 * 3'600));
            ASSERT_GE(depth(), 50) << "no snow in the valley until February";
            std::cout << "[KestrelWinter] first snow in the valley on day " << Clock::Now(*scene) / kDay << ", " << depth() << " mm\n";
            ASSERT_NO_FATAL_FAILURE(photograph("FirstSnow", false));
            return;
        }

        // Two clear cold days, one night shift: groomed run, settled snow, little on the trees.
        ASSERT_NO_FATAL_FAILURE(Play(*scene, 2, 10, -6.0f, 0.0f, 0.05f, 0, 1, 2.0f));
        ASSERT_NO_FATAL_FAILURE(photograph("Before", !Env::Get("OLO_KESTREL_WINTER_DEFERRED_ONLY")));
        ASSERT_NO_FATAL_FAILURE(Play(*scene, 0, 15, -6.0f, 24.0f, 0.95f, 10, 10, 2.0f));
        ASSERT_NO_FATAL_FAILURE(photograph("During", false));
        ASSERT_NO_FATAL_FAILURE(Play(*scene, 1, 10, -8.0f, 0.0f, 0.05f, 0, 1, 2.0f));
        ASSERT_NO_FATAL_FAILURE(photograph("After", false));
        ASSERT_NO_FATAL_FAILURE(Play(*scene, 5, 14, 9.0f, 0.0f, 0.1f, 0, 1, 2.0f));
        ASSERT_NO_FATAL_FAILURE(photograph("Thaw", false));
    }
} // namespace Kestrel::Tests
