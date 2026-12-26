// OLO_TEST_LAYER: Functional
#include "OloEnginePCH.h"

#include "Kestrel/Playtest/KestrelStress.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "OloEngine/Build/GameBuildPipeline.h"
#include "OloEngine/Core/PerformanceProfiler.h"
#include "OloEngine/Core/LaunchProgress.h"
#include "OloEngine/Renderer/ShaderCachePaths.h"
#include "OloEngine/Renderer/Crowd/CrowdGeometry.h"
#include "OloEngine/Task/Scheduler.h"
#include "OloEngine/Terrain/Foliage/ForestCanopy.h"
#include <thread>
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Terrain/TerrainData.h"
#include "KestrelTestSupport.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string_view>
#include <gtest/gtest.h>
#include <yaml-cpp/yaml.h>

#ifdef _WIN32
#include "Kestrel/Playtest/PlaytestShell.h"
#include "Kestrel/Playtest/MenuTheme.h"
#include <GLFW/glfw3.h>
#endif

namespace Kestrel::Tests
{
    using namespace OloEngine;

#ifdef _WIN32
    TEST(KestrelStress, AReportNamesTheComputerItWasMadeOn)
    {
        const MachineIdentity machine = ReadMachineIdentity();
        EXPECT_FALSE(machine.Processor.empty());
        EXPECT_FALSE(machine.Processor.starts_with(' ') || machine.Processor.ends_with(' ')) << '[' << machine.Processor << ']';
        EXPECT_GT(machine.LogicalProcessors, 0u);
        EXPECT_GT(machine.PhysicalRamBytes, 1ull << 30);
        EXPECT_TRUE(machine.Windows.starts_with("10.0.")) << machine.Windows;
    }

    TEST(KestrelStress, EachViewExcludesItsOwnLoadAndWarmupIntervals)
    {
        BenchmarkPass start;
        BenchmarkPass busiest;
        for (auto* view : { &start, &busiest })
        {
            // The first callback follows scene loading. Warm-up draws follow it.
            ASSERT_FALSE(view->Advance(9000.0f));
            for (u32 i = 0; i < BenchmarkPass::Warmup; ++i)
                ASSERT_FALSE(view->Advance(1000.0f));
            for (u32 i = 1; i <= Stress::PassFrames; ++i)
                ASSERT_EQ(view->Advance(static_cast<f32>(i + (view == &start ? 0u : 300u))), i == Stress::PassFrames);
        }
        EXPECT_FLOAT_EQ(start.Samples.front(), 1.0f);
        EXPECT_FLOAT_EQ(start.Samples.back(), 300.0f);
        EXPECT_FLOAT_EQ(busiest.Samples.front(), 301.0f);
        EXPECT_FLOAT_EQ(busiest.Samples.back(), 600.0f);
        BenchmarkPass invalid;
        invalid.Steps = BenchmarkPass::Warmup + 1;
        EXPECT_THROW((void)invalid.Advance(std::numeric_limits<f32>::quiet_NaN()), std::runtime_error);
    }

    TEST(KestrelStress, LauncherUsesTheSelectedMenuThemeBeforeSceneActivation)
    {
        GameModuleRegistry module("Kestrel");
        RegisterPlaytestShell(module);
        const auto* shell = module.GetAppShell();
        ASSERT_NE(shell, nullptr);
        ASSERT_NE(shell->LoadingStyle, nullptr);
        for (const auto& theme : Menu::Themes())
        {
            const auto style = shell->LoadingStyle(theme.Key);
            EXPECT_FLOAT_EQ(style.Radius, theme.PanelRadius);
            for (int i = 0; i < 4; ++i)
            {
                EXPECT_FLOAT_EQ(style.Background[i], theme.SurfaceInset[i]);
                EXPECT_FLOAT_EQ(style.Surface[i], theme.SurfaceRaised[i]);
                EXPECT_FLOAT_EQ(style.Text[i], theme.Text[i]);
                EXPECT_FLOAT_EQ(style.Accent[i], theme.Accent[i]);
            }
            // The poster is the same in every theme (#2208), and its band lies inside it.
            EXPECT_TRUE(std::filesystem::is_regular_file(style.Picture)) << style.Picture.string();
            EXPECT_LT(style.PictureBand.x, style.PictureBand.z);
            EXPECT_LT(style.PictureBand.y, style.PictureBand.w);
            EXPECT_LE(style.PictureBand.w, 1.0f);
        }
    }

    TEST(KestrelStress, TourUsesNative1080pAndRestoresLauncherSize)
    {
        ASSERT_TRUE(glfwInit());
        glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
        glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
        GLFWwindow* window = glfwCreateWindow(1280, 720, "Tour", nullptr, nullptr);
        if (window)
        {
            // Exercise the initial geometry and a launcher resized to the CI width.
            for (const int widthRequest : { 1280, 1028 })
            {
                SCOPED_TRACE(widthRequest);
                if (widthRequest == 1028)
                    glfwSetWindowSize(window, widthRequest, 720);
                int originalX = 0, originalY = 0;
                glfwGetWindowPos(window, &originalX, &originalY);
                // Windows can constrain a decorated launcher to a small CI desktop.
                int originalWidth = 0, originalHeight = 0;
                glfwGetFramebufferSize(window, &originalWidth, &originalHeight);
                EXPECT_GT(originalWidth, 0);
                EXPECT_GT(originalHeight, 0);
                EXPECT_EQ(glfwGetWindowAttrib(window, GLFW_DECORATED), GLFW_TRUE);
                BenchmarkWindow tour;
                tour.Enter(window);
                EXPECT_EQ(glfwGetWindowAttrib(window, GLFW_DECORATED), GLFW_FALSE);
                EXPECT_EQ(glfwGetWindowMonitor(window), nullptr);
                int width = 0, height = 0;
                glfwGetFramebufferSize(window, &width, &height);
                EXPECT_EQ(width, 1920);
                EXPECT_EQ(height, 1080);
                tour.Restore(window);
                EXPECT_EQ(glfwGetWindowAttrib(window, GLFW_DECORATED), GLFW_TRUE);
                int x = 0, y = 0;
                glfwGetWindowPos(window, &x, &y);
                EXPECT_EQ(x, originalX);
                EXPECT_EQ(y, originalY);
                glfwGetFramebufferSize(window, &width, &height);
                EXPECT_EQ(width, originalWidth);
                EXPECT_EQ(height, originalHeight);
            }
            glfwDestroyWindow(window);
        }
        else
            ADD_FAILURE() << "Could not create the hidden launcher window";
        glfwTerminate();
    }
#endif

    TEST(KestrelStress, LauncherProgressOnlyCountsReportedWorkOnTheGameThread)
    {
        LaunchProgressChannel channel;
        auto* previous = LaunchProgressChannel::Active;
        LaunchProgressChannel::Active = &channel;
        LaunchProgressChannel::Report({ "Opening scene", 1, 4 });
        std::jthread reader([&]()
                            {
            // A worker compiling an unrelated shader cannot advance the panel.
            LaunchProgressChannel::Report({ "Worker", 4, 4 });
            const auto snapshot = channel.Read();
            EXPECT_STREQ(snapshot.Label, "Opening scene");
            EXPECT_FLOAT_EQ(snapshot.Fraction(), 0.25f); });
        reader.join();
        LaunchProgressChannel::Report({ "Preparing terrain", 72, 80 });
        EXPECT_FLOAT_EQ(channel.Read().Fraction(), 0.9f);
        LaunchProgressChannel::Active = previous;
        EXPECT_FLOAT_EQ((LaunchProgress{ "Empty", 0, 0 }.Fraction()), 0.0f);
        EXPECT_FLOAT_EQ((LaunchProgress{ "Done", 7, 6 }.Fraction()), 1.0f);
    }

    TEST(KestrelStress, LauncherKeepsBootFrameUntilPresenterIsReady)
    {
        auto* previous = LaunchProgressChannel::Active;
        LaunchProgressChannel::Clock::time_point now{};
        LaunchProgressChannel channel([&]()
                                      { return now; });
        LaunchProgressChannel::Active = &channel;
        bool attached = false;
        int pumps = 0;
        channel.Present = [&]()
        { ++pumps; };
        channel.PresenterReady = [&]()
        { return attached; };
        LaunchProgressChannel::Report({ "Preparing shaders", 1, 4 });
        EXPECT_EQ(pumps, 1);
        EXPECT_TRUE(LaunchProgressChannel::BootFrameDue());
        now += std::chrono::milliseconds(20); // Slow swap.
        LaunchProgressChannel::BootFramePresented();
        now += std::chrono::milliseconds(15);
        LaunchProgressChannel::Report({ "Linking shaders", 2, 4 });
        EXPECT_FALSE(LaunchProgressChannel::BootFrameDue());
        now += std::chrono::milliseconds(1);
        EXPECT_TRUE(LaunchProgressChannel::BootFrameDue());
        attached = true;
        LaunchProgressChannel::Report({ "Linking shaders", 3, 4 });
        EXPECT_EQ(pumps, 2);
        EXPECT_FALSE(LaunchProgressChannel::BootFrameDue());
        channel.Present = nullptr;
        EXPECT_TRUE(LaunchProgressChannel::BootFrameDue());
        LaunchProgressChannel::Active = previous;
    }

    TEST(KestrelStress, LauncherPresentationCannotReenterOrOutliveItsChannel)
    {
        auto* previous = LaunchProgressChannel::Active;
        int draws = 0;
        {
            LaunchProgressChannel::Clock::time_point now{};
            LaunchProgressChannel channel([&]()
                                          { return now; });
            LaunchProgressChannel::Active = &channel;
            channel.Present = [&]()
            {
                ++draws;
                LaunchProgressChannel::Pulse();
                now += std::chrono::milliseconds(20);
            };
            LaunchProgressChannel::Report({ "Opening scene", 1, 4 });
            LaunchProgressChannel::Pulse(); // The slow present did not consume the next work slice.
            EXPECT_EQ(draws, 1);
            now += std::chrono::milliseconds(16);
            LaunchProgressChannel::Pulse();
            EXPECT_EQ(draws, 2);
            EXPECT_FLOAT_EQ(channel.Read().Fraction(), 0.25f);
        }
        EXPECT_EQ(LaunchProgressChannel::Active, nullptr);
        LaunchProgressChannel::Pulse();
        EXPECT_EQ(draws, 2);
        LaunchProgressChannel::Active = previous;
    }

    TEST(KestrelStress, LauncherPumpsWhileReusingAnUnchangedLoadingFrame)
    {
        LaunchProgressChannel::Clock::time_point now{};
        LaunchProgressChannel channel([&]()
                                      { return now; });
        auto* previous = LaunchProgressChannel::Active;
        LaunchProgressChannel::Active = &channel;
        int pumps = 0;
        int swaps = 0;
        channel.Present = [&]()
        {
            ++pumps;
            if (channel.NeedsRedraw())
            {
                ++swaps;
                channel.DidRedraw();
            }
        };
        LaunchProgressChannel::Report({ "Placing trees", 0, 2 });
        for (int i = 0; i < 6; ++i)
        {
            now += std::chrono::milliseconds(16);
            LaunchProgressChannel::Pulse();
        }
        EXPECT_EQ(pumps, 7);
        EXPECT_EQ(swaps, 1);
        now += std::chrono::milliseconds(16);
        LaunchProgressChannel::Pulse();
        EXPECT_EQ(swaps, 2);
        now += std::chrono::milliseconds(16);
        LaunchProgressChannel::Report({ "Building canopy", 0, 2 });
        now += std::chrono::milliseconds(16);
        LaunchProgressChannel::Report({ "Building canopy", 1, 2 });
        now += std::chrono::milliseconds(16);
        LaunchProgressChannel::Report({ "Building canopy", 1, 3 });
        EXPECT_EQ(swaps, 5);
        LaunchProgressChannel::Active = previous;
    }

    TEST(KestrelStress, LauncherLooksUpOnlyTheExactDeviceTierAndStageInThePackage)
    {
        for (const auto* backend : { "opengl", "vulkan" })
        {
            const std::filesystem::path cache = std::filesystem::path("private/cache") / backend;
            const auto baked = std::filesystem::path("assets/LaunchShaders") / backend;
            const auto stage = "Terrain_PBR.glsl.0123456789abcdef.cached_vulkan14.vert";
            EXPECT_EQ(ShaderCachePaths::PackagedPath(cache / stage), baked / stage);
            EXPECT_NE(ShaderCachePaths::PackagedPath(cache / "Terrain_PBR.glsl.other.cached_vulkan14.vert"), baked / stage);
        }
    }

    namespace
    {
        // The windowless host normally runs ParallelFor inline. Leave any
        // pre-existing worker pool alone and join ours even on ASSERT failure.
        struct LaunchWorkers
        {
            bool Started = LowLevelTasks::FScheduler::Get().GetNumWorkers() == 0;
            LaunchWorkers()
            {
                if (Started)
                    LowLevelTasks::FScheduler::Get().StartWorkers(2, 1);
            }
            ~LaunchWorkers()
            {
                if (Started)
                    LowLevelTasks::FScheduler::Get().StopWorkers();
            }
            LaunchWorkers(const LaunchWorkers&) = delete;
            LaunchWorkers& operator=(const LaunchWorkers&) = delete;
        };
    } // namespace

    TEST(KestrelStress, LaunchCanopyMatchesSingleBandAcrossOverlappingCrownsAndClearings)
    {
        FoliageLayer layer;
        layer.Density = 0.1f;
        layer.BaseColor = glm::vec3(0.6f);
        const auto bake = [&](u32 size, f32 centre)
        {
            ForestPlacements trees;
            trees.SetNum(1);
            for (const f32 offset : { -3.0f, 3.0f, -3.0f })
            {
                FoliagePlacement::Placement tree{};
                tree.m_Row.PositionScale = { centre + offset, 0, centre, 1 };
                tree.m_Row.RotationHeight = { 0, 24, 0, 0 };
                tree.m_Row.ColorAlpha = { trees[0].IsEmpty() ? 0.3f : 0.9f, 0.6f, 0.6f, 1 };
                trees[0].Add(tree);
            }
            const ForestCorridor clearing{ { centre, 0 }, { centre, static_cast<f32>(size) }, 2 };
            return ForestImage::FromTrees(size, glm::vec2(size), { layer }, trees, { &clearing, 1 });
        };
        const auto reference = bake(64, 32);
        const LaunchWorkers workers;
        const auto split = bake(129, 64);
        ASSERT_EQ(reference.Size, 64u);
        ASSERT_EQ(split.Size, 129u);
        for (u32 row = 0; row < 64; ++row)
            EXPECT_EQ(std::memcmp(reference.Pixels.GetData() + row * 64 * 4,
                                  split.Pixels.GetData() + ((row + 32) * 129 + 32) * 4, 64 * 4),
                      0)
                << row;
        for (const u32 row : { 63u, 64u })
        {
            EXPECT_GT(split.Pixels[(row * 129 + 61) * 4 + 3], 0);
            EXPECT_EQ(split.Pixels[(row * 129 + 64) * 4 + 3], 0);
        }
    }

    TEST(KestrelStress, LaunchCrowdKeepsFrameOffsetsAndRejectsOneBadPose)
    {
        constexpr u32 verticesPerFrame = 1024;
        constexpr u32 stride = 1 + verticesPerFrame / 4;
        TArray<Vertex> vertices;
        for (u32 v = 0; v < verticesPerFrame; ++v)
            vertices.Emplace(glm::vec3(v, 0, 0), glm::vec3(1, 0, 0), glm::vec2(0));
        auto mesh = Ref<MeshSource>::Create(MoveTemp(vertices), TArray<u32>{ 0, 1, 2 });
        Submesh part;
        part.m_VertexCount = verticesPerFrame;
        part.m_IndexCount = 3;
        mesh->SetSubmeshes({ part });
        for (auto& weights : mesh->GetBoneInfluences())
            weights.SetBoneData(0, 0, 1.0f);
        CrowdClip clip;
        clip.BoneCount = 1;
        clip.FrameCount = 32;
        clip.Atlas.SetNum(clip.FrameCount);
        for (u32 i = 0; i < clip.FrameCount; ++i)
            clip.Atlas[i].Transform[3].x = static_cast<f32>(i);
        const LaunchWorkers workers;
        const auto frames = BakeCrowdVertexFrames(*mesh, 0, clip, stride * clip.FrameCount);
        ASSERT_EQ(frames.Records.Num(), stride * clip.FrameCount);
        for (u32 i = 0; i < clip.FrameCount; ++i)
        {
            EXPECT_EQ(frames.Records[i * stride].CrowdPose.y, stride);
            EXPECT_FLOAT_EQ(frames.Records[(i + 1) * stride - 1].Transform[3].x, static_cast<f32>(verticesPerFrame - 1 + i));
        }
        clip.Atlas[17].Transform[3].x = std::numeric_limits<f32>::quiet_NaN();
        EXPECT_TRUE(BakeCrowdVertexFrames(*mesh, 0, clip, stride * clip.FrameCount).Records.IsEmpty());
    }

    TEST(KestrelStress, LaunchHorizonPreservesCoverageAcrossEveryRowAndClearing)
    {
        // A 257-post horizon tile produces a 256-square canopy. A clearing
        // crosses every job boundary. Adjacent columns must keep their trees.
        TArray<f32> heights;
        heights.Init(0.25f, 257 * 257);
        const auto tile = TerrainData::FromCPUHeights(257, std::move(heights));
        ASSERT_TRUE(tile);
        TArray<FoliageLayer> layers;
        FoliageLayer trees;
        trees.Density = 0.1f;
        trees.MinHeight = 12.0f;
        trees.MaxHeight = 18.0f;
        layers.Add(trees);
        const ForestCorridor clearing{ { 128, 0 }, { 128, 256 }, 16 };
        const auto image = ForestImage::FromHabitat(256, *tile, {}, { 256, 256, 1500 }, layers, {}, { &clearing, 1 });
        ASSERT_EQ(image.Size, 256u);
        for (u32 z = 0; z < image.Size; ++z)
        {
            const auto alpha = [&](u32 x)
            { return image.Pixels[(z * image.Size + x) * 4 + 3]; };
            EXPECT_EQ(alpha(128), 0);
            EXPECT_GT(alpha(119), 0);
            EXPECT_EQ(alpha(136), alpha(119));
        }
    }

    TEST(KestrelStress, TourDrawsLivePosesWithoutChangingTheSimulationScene)
    {
        auto view = Scene::Create();
        view->SetRenderingEnabled(false);
        view->SetRenderInterpolationEnabled(true);
        // The terrain arm exercises Run::Start without loading GPU assets.
        auto valley = view->CreateEntity("Slice Valley");
        valley.GetComponent<TransformComponent>().Translation = { -2048, 0, -2048 };
        auto& surface = valley.AddComponent<TerrainComponent>();
        surface.m_WorldSizeX = 4096.0f;
        surface.m_WorldSizeZ = 4096.0f;
        surface.m_TerrainData = TerrainData::FromCPUHeights(2, { 0.f, 0.f, 0.f, 0.f });
        valley.AddComponent<FoliageComponent>();
        view->CreateEntity("Sun").AddComponent<CloudscapeComponent>();
        view->CreateEntity("Stress HUD").AddComponent<UICanvasComponent>();
        auto camera = view->CreateEntity("Tour camera");
        camera.AddComponent<CameraComponent>().Primary = true;

        Stress::Run run;
        run.Start(*view, { .Arm = "Terrain" });
        EXPECT_FALSE(view->IsRenderInterpolationEnabled());
        ASSERT_NE(run.World(), nullptr);
        EXPECT_TRUE(run.World()->IsRenderInterpolationEnabled());
        for (const u32 frame : { 239u, 240u })
        {
            const auto pose = Stress::Camera("tour", frame, Stress::PassFrames);
            run.Step(*view, pose, Stress::FixedStep);
            EXPECT_NEAR(glm::distance(camera.GetComponent<TransformComponent>().Translation, pose.Position), 0.0f, 0.001f);
        }
    }

    TEST(KestrelStress, PreservesStrategyCamerasAndCutEndpoints)
    {
        const auto cameras = YAML::LoadFile((ProjectDirectory() / "Benchmarks/mountain.yaml").string())["Cameras"];
        ASSERT_EQ(cameras.size(), 5u);
        for (u32 i = 0; i < cameras.size(); ++i)
        {
            const auto pose = Stress::Camera("cuts", i, 5);
            const auto reference = cameras[i];
            EXPECT_EQ(pose.Name, reference["Id"].as<std::string>());
            for (int j = 0; j < 3; ++j)
                EXPECT_NEAR(pose.Position[j], reference["Position"][j].as<f32>(), 0.01f);
            EXPECT_NEAR(pose.Pitch, reference["PitchDegrees"].as<f32>(), 0.001f);
            EXPECT_NEAR(pose.Yaw, reference["YawDegrees"].as<f32>(), 0.001f);
        }
        EXPECT_NEAR(Stress::Camera("zoom", 0, 100).Position.y, 644.3f, 0.01f);
        EXPECT_NEAR(Stress::Camera("zoom", 99, 100).Position.y, 8566.75f, 0.01f);
        EXPECT_THROW((void)Stress::Camera("missing", 0, 1), std::invalid_argument);
    }

    TEST(KestrelStress, LooseSceneAndManifestShareThePackagedFixture)
    {
        const auto root = ProjectDirectory() / "Assets";
        const auto scene = YAML::LoadFile((root / Stress::ScenePath).string());
        const auto manifest = YAML::LoadFile((RepositoryRoot() / "OloEditor/assets/benchmark/manifests/kestrel-stress.yaml").string());
        EXPECT_EQ(manifest["Scene"].as<std::string>(), Stress::ScenePath);
        const auto resolution = manifest["Output"]["Resolution"];
        ASSERT_EQ(resolution.size(), 2u);
        EXPECT_EQ(resolution[0].as<u32>(), Stress::Width);
        EXPECT_EQ(resolution[1].as<u32>(), Stress::Height);
        EXPECT_EQ(manifest["Determinism"]["Seed"].as<u64>(), Stress::Seed);
        EXPECT_GE(manifest["Measurement"]["Frames"].as<u32>(), 1000u);
        EXPECT_EQ(scene["Scene"].as<std::string>(), "KestrelStress");
        EXPECT_TRUE(scene["SnowAccumulationSettings"]["Enabled"].as<bool>());
        EXPECT_TRUE(scene["PrecipitationSettings"]["Enabled"].as<bool>());
        u32 panels = 0, cameras = 0, trees = 0;
        for (const auto& entity : scene["Entities"])
        {
            if (entity["UIPanelComponent"])
                ++panels;
            if (entity["CameraComponent"])
                ++cameras;
            if (const auto layers = entity["FoliageComponent"])
                for (const auto& layer : layers["Layers"])
                {
                    ++trees;
                    EXPECT_TRUE(std::filesystem::is_regular_file(ProjectDirectory() / layer["MeshPath"].as<std::string>()));
                }
        }
        EXPECT_EQ(panels, 3u);
        EXPECT_EQ(cameras, 1u);
        EXPECT_EQ(trees, 3u);
        EXPECT_THROW((void)Stress::BusyWorld(0), std::invalid_argument);
        EXPECT_THROW((void)Stress::BusyWorld(6), std::invalid_argument);
    }

    TEST(KestrelStress, CookStagesSceneAndModuleReferencesWithoutSourceTreeFallback)
    {
        const auto output = FreshTempDir("stress-staging");
        const auto root = ProjectDirectory();
        const auto file = root / "Assets" / Stress::ScenePath;
        const auto* module = GameModuleHost::GetActive();
        ASSERT_NE(module, nullptr);
        const auto extras = module->GetPackagedContent();
        sizet copied = 0;
        std::string error;
        std::vector<std::string> unresolved;
        ASSERT_TRUE(StageSceneReferencedContent({ file }, root, "Assets", RepositoryRoot() / "OloEditor",
                                                output, copied, unresolved, error, extras))
            << error;
        ASSERT_TRUE(unresolved.empty()) << unresolved.front();
        EXPECT_GT(copied, extras.size());
        const auto check = [&](const std::filesystem::path& relative)
        {
            SCOPED_TRACE(relative.generic_string());
            std::ifstream original(root / "Assets" / relative, std::ios::binary);
            std::ifstream staged(output / "Assets" / relative, std::ios::binary);
            ASSERT_TRUE(original);
            ASSERT_TRUE(staged);
            const std::string source{ std::istreambuf_iterator<char>(original), {} };
            const std::string packaged{ std::istreambuf_iterator<char>(staged), {} };
            EXPECT_TRUE(source == packaged);
        };
        for (const auto& extra : extras)
            check(extra);
        for (const char* path : { "Benchmarks/stress-guests.json", "Benchmarks/stress-speeds.json",
                                  "Terrain/SliceValley/SliceValley_Height.png", "Models/Conifers/Larch.obj",
                                  "Models/Lifts/DoubleChair/DoubleChairCarrier.bin", "Models/Buildings/Hut/Hut.bin",
                                  "Audio/Beds/Wind.wav", "Audio/Beds/Groomer.wav" }) // named by Audio/ResortSound.yaml
            check(path);
    }

    TEST(KestrelStress, MovingLadderIsSeededAndIndependentOfStepCount)
    {
        Stress::Pistes paths;
        paths.Build([](f32 x, f32 z)
                    { return x * 0.1f - z * 0.25f; });
        for (u32 line = 0; line < Stress::Lines; ++line)
            for (u32 chair = 0; chair < Stress::Chairs; ++chair)
                EXPECT_GT(glm::distance(paths.Carrier(line, chair, 0), paths.Carrier(line, chair, 1)), 3.9f);
        for (const u32 count : Stress::Ladder)
        {
            u32 moved = 0;
            for (u32 i = 0; i < count; ++i)
            {
                const auto a = paths.Skier(42, i, 0.0f);
                const auto b = paths.Skier(42, i, 1.0f);
                if (glm::distance(a.Position, b.Position) > 1.0f)
                    ++moved;
            }
            EXPECT_EQ(moved, count);
            const auto onePass = paths.Skier(42, count, 10.0f).Position;
            const auto anotherPass = paths.Skier(42, count, 110.0f).Position;
            EXPECT_NEAR(glm::distance(onePass, anotherPass), 0.0f, 0.001f);
            EXPECT_GT(glm::distance(paths.Skier(42, count, 10.0f).Position, paths.Skier(43, count, 10.0f).Position), 0.1f);
        }
    }

    TEST(KestrelStress, ProfiledTickPreservesBusyWorldAtNormalAndMaximumSpeed)
    {
        for (const u32 speed : { 1u, 5u })
        {
            // Two simulated seconds a step at speed 1, a tick at speed 5.
            const f32 step = speed == 1 ? 0.2f : Stress::FixedStep;
            auto world = Stress::BusyWorld(speed);
            const auto target = Stress::Observe(*world).Second + 60;
            auto* clock = Clock::Find(*world);
            ASSERT_NE(clock, nullptr);
            clock->Rate.DriveLimit = target;
            PerformanceProfiler profiler;
            auto& ring = profiler.GetCpuScopeRing();
            ring.Arm(120, 128);
            {
                ScopedHeadlessProfiler binding(profiler);
                for (u32 i = 0; i < 120 && Clock::Now(*world) < target; ++i)
                {
                    ring.BeginFrame(CpuScopeRing::NowNs());
                    world->OnUpdateRuntimeFixed(Timestep(step), step);
                    ring.EndFrame(CpuScopeRing::NowNs(), {});
                    profiler.EndFrame();
                }
            }
            ASSERT_EQ(Clock::Now(*world), target);
            EXPECT_GE(Stress::Observe(*world).Active(), 20'000u);
            const auto trace = ring.Capture();
            for (const std::string_view name : { "Guests::Tick", "Guests::RefreshRouting", "Lifts::Tick" })
                EXPECT_TRUE(std::ranges::any_of(trace.Events, [name](const auto& event)
                                                { return event.Complete && event.Name.data() == name; }))
                    << name;
            const auto digest = StateDigest::Compute(*world).ToString();
            auto control = Stress::BusyWorld(speed);
            auto* controlClock = Clock::Find(*control);
            ASSERT_NE(controlClock, nullptr);
            controlClock->Rate.DriveLimit = target;
            for (u32 i = 0; i < 120 && Clock::Now(*control) < target; ++i)
                control->OnUpdateRuntimeFixed(Timestep(step), step);
            ASSERT_EQ(Clock::Now(*control), target);
            EXPECT_EQ(StateDigest::Compute(*control).ToString(), digest);
        }
    }

    TEST(KestrelStress, BusyWorldAdvancesRealGuestsAndPausesAtTheSameCheckpoint)
    {
        std::string digest;
        u64 events = 0;
        for (u32 speed : { 1u, 2u, 3u, 4u, 5u, 1u })
        {
            auto world = Stress::BusyWorld(speed);
            const auto start = Stress::Observe(*world);
            EXPECT_GE(start.Active(), 20'000u);
            EXPECT_GT(start.Queued, 0u);
            EXPECT_GT(start.Riding, 0u);
            EXPECT_GT(start.Revenue, 0);
            auto* clock = Clock::Find(*world);
            ASSERT_NE(clock, nullptr);
            // A tick can deliver no calendar event between 11:30 and
            // 11:32. Put an explicit probe between two tick boundaries.
            (void)Clock::Schedule(clock->State, start.Second + 73, ClockEventClass::Scheduled, 1757);
            const auto target = start.Second + 120;
            clock->Rate.DriveLimit = target;
            const f32 step = speed == 1 ? 0.2f : speed <= 3 ? 0.1f
                                                            : 1.0f / 30;
            for (u32 i = 0; i < 180 && Clock::Now(*world) < target; ++i)
                world->OnUpdateRuntimeFixed(Timestep(step), step);
            const auto end = Stress::Observe(*world);
            ASSERT_EQ(end.Second, target);
            EXPECT_GE(end.Active(), 20'000u);
            EXPECT_GT(end.Rides, start.Rides);
            EXPECT_GT(end.Events, start.Events);
            const auto actual = StateDigest::Compute(*world).ToString();
            if (!digest.empty())
            {
                EXPECT_EQ(actual, digest);
                EXPECT_EQ(end.Events, events);
            }
            digest = actual;
            events = end.Events;
            clock->Rate.DriveLimit = AdvanceRequest::kUnlimited;
            ASSERT_TRUE(world->GetGameState().Commands.Submit(*world, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{}).Accepted);
            for (u32 i = 0; i < 65; ++i)
                world->OnUpdateRuntimeFixed(Timestep(step), step);
            EXPECT_EQ(Clock::Now(*world), target);
        }
    }
} // namespace Kestrel::Tests
