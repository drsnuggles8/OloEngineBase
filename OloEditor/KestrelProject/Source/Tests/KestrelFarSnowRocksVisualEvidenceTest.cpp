// OLO_TEST_LAYER: Functional
// Visual evidence for far-distance rock/dirt showing through snow on pistes and disappearing on zoom.
//
// Captures a groomed piste (First Descent blue run) and an ungroomed piste (black branch) on real
// winter snow from 150, 300, 620, 1200, 2480 and 4000 m on flat ground, a steep part and a ridge,
// keeping the exact same target point at every distance.
//
// Off unless asked for, one process per backend:
//   OLO_KESTREL_FAR_SNOW_ROCKS_VISUAL=vulkan|gl
//   OLO_KESTREL_FAR_SNOW_ROCKS_PREFIX=FarSnowRocks      (optional filename prefix)
//   OLO_KESTREL_FAR_SNOW_ROCKS_PATHS=Forward            (comma-separated: Forward,ForwardPlus,Deferred)
//   OLO_KESTREL_FAR_SNOW_ROCKS_SPOTS=Flat,Steep,Ridge   (optional subset)
//   OLO_KESTREL_FAR_SNOW_ROCKS_DISTS=150,300,...        (optional subset)
//   OLO_KESTREL_FAR_SNOW_ROCKS_ZOOM=1                   (12-step slow zoom from 150 m to 4000 m)
//   OLO_KESTREL_FAR_SNOW_ROCKS_SAVE=<file>              (a saved game; a copy of it is loaded)
//   OLO_KESTREL_FAR_SNOW_ROCKS_UNTIL=4091400            (the simulated second the save is played on to first)
//   OLO_KESTREL_FAR_SNOW_ROCKS_VIEWS=name,x,z,yaw,pitch,distance;...
//                                                       (degrees and metres; default: the save's steepest piste;
//                                                       a name that begins with Crew: x and z beside the grooming crew)
//   OLO_KESTREL_FAR_SNOW_ROCKS_OVERLAY=Quality|Depth    (the save under this map)
//   Kestrel-Tests --gtest_filter=KestrelFarSnowRocksVisualEvidence.*
// PNGs: OloEditor/assets/tests/visual/<Prefix>_<Backend>_<Path>_<Spot>_<Dist>m.png

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"
#include "KestrelVisualCapture.h"
#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Network/KestrelTrailTool.h"
#include "Kestrel/Presentation/GroomingVisuals.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/KestrelOverlays.h"
#include "Kestrel/Presentation/PisteMarks.h"
#include "Kestrel/Presentation/WinterLook.h"
#include "Kestrel/Simulation/FirstDescentLab.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Snow/KestrelSnowOperations.h"
#include "Kestrel/Weather/KestrelMicroclimate.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/SaveGame/SaveGameFile.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/SceneTransition.h"
#include "OloEngine/Scene/TerrainGround.h"
#include "OloEngine/Terrain/TerrainDataOverlay.h"

#include <glm/gtc/quaternion.hpp>
#include <gtest/gtest.h>
#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <array>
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

        bool ListContains(const std::optional<std::string>& csv, std::string_view item)
        {
            if (!csv || csv->empty())
                return true;
            const std::string padded = "," + *csv + ",";
            return padded.find("," + std::string(item) + ",") != std::string::npos;
        }

        struct Spot
        {
            const char* Name;
            glm::vec3 Target;
            glm::vec3 ViewDir; // unit vector from Target toward Camera
        };

        void Aim(Scene& scene, const glm::vec3& eye, const glm::vec3& target)
        {
            Entity camera = scene.GetPrimaryCameraEntity();
            ASSERT_TRUE(camera);
            auto& transform = camera.GetComponent<TransformComponent>();
            transform.Translation = scene.AbsoluteToRebased(eye);
            transform.SetRotation(glm::quatLookAt(glm::normalize(target - eye), glm::vec3(0.0f, 1.0f, 0.0f)));
        }
    } // namespace

    TEST(KestrelFarSnowRocksVisualEvidence, GroomedAndUngroomedPistesAcrossDistances)
    {
        const auto mode = Env::Get("OLO_KESTREL_FAR_SNOW_ROCKS_VISUAL");
        if (!mode || mode->empty())
            GTEST_SKIP() << "Set OLO_KESTREL_FAR_SNOW_ROCKS_VISUAL=vulkan or gl to capture far snow/rock evidence";
        const bool vulkan = *mode == "vulkan";
        const std::string backend = vulkan ? "Vulkan" : "OpenGL";
        const std::string prefix = Env::Get("OLO_KESTREL_FAR_SNOW_ROCKS_PREFIX").value_or("FarSnowRocks");
        const auto wantedPaths = Env::Get("OLO_KESTREL_FAR_SNOW_ROCKS_PATHS");
        const auto wantedSpots = Env::Get("OLO_KESTREL_FAR_SNOW_ROCKS_SPOTS");
        const auto wantedDists = Env::Get("OLO_KESTREL_FAR_SNOW_ROCKS_DISTS");
        const bool zoomMode = Env::Get("OLO_KESTREL_FAR_SNOW_ROCKS_ZOOM").value_or("0") == "1";
        const std::string disablePart = Env::Get("OLO_KESTREL_FAR_SNOW_ROCKS_DISABLE").value_or("");
        const u64 simDays = static_cast<u64>(std::stoull(Env::Get("OLO_KESTREL_FAR_SNOW_ROCKS_DAY").value_or("74")));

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
        ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL far snow rocks capture"));

        auto scene = Scene::Create();
        ASSERT_TRUE(SceneSerializer(scene).DeserializeFromYAML(WorldOnly()));
        scene->SetIs3DModeEnabled(true);
        scene->SetRenderingEnabled(false);
        scene->OnViewportResize(kCaptureWidth, kCaptureHeight);
        Renderer3D::OnWindowResize(kCaptureWidth, kCaptureHeight);
        SceneTransition::ApplySceneRenderSettings(*scene);
        // Ensure plenty of opening capital to build both runs.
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

        // Midwinter (or custom day via OLO_KESTREL_FAR_SNOW_ROCKS_DAY): real simulated snowpack.
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, simDays * kDay + 9 * 3'600));

        // Build tow + groomed blue run (open).
        ASSERT_NO_FATAL_FAILURE(Command(*scene, LiftTool::kBuildCommand, FirstDescent::Tow(*scene)));
        const u64 lift = Construction::Find(*scene)->Records.Last().Id;
        ASSERT_NO_FATAL_FAILURE(Command(*scene, Construction::kTest, Construction::ObjectCommand{ lift }));
        const auto built = LiftTool::FindBuilt(*scene, lift);
        ASSERT_TRUE(built);
        const auto trail = FirstDescent::Run(*scene, *built);
        ASSERT_NO_FATAL_FAILURE(Command(*scene, PisteNetwork::kBuildTrail, trail));
        const u64 groomedId = Construction::Find(*scene)->Records.Last().Id;

        // Build ungroomed black branch (closed so no groomer touches it).
        PisteNetwork::TrailCommand branch;
        branch.Work = trail.Work;
        branch.Advertised = ContentRef::FromId("kestrel.piste_rule.eu_black");
        branch.From = Construction::Find(*scene)->Records.Last().Trail.FirstNode + 1;
        branch.Count = 3;
        branch.Points[0] = trail.Points[1];
        branch.Points[1] = { trail.Points[1].X - 6'000, trail.Points[1].Z + 7'000 };
        branch.Points[2] = { trail.Points[1].X - 8'000, trail.Points[1].Z + 18'000 };
        std::fill_n(branch.WidthsCm.begin(), branch.Count, 1'400u);
        std::ranges::copy(std::string_view("Steep Larch"), branch.Name.begin());
        const auto quote = Construction::GetTrailPreview(*scene, branch);
        ASSERT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
        branch.QuotedCost = quote.Cost;
        branch.TerrainSource = quote.Required.TerrainSource;
        branch.ForestSource = quote.Required.ForestSource;
        ASSERT_NO_FATAL_FAILURE(Command(*scene, PisteNetwork::kBuildTrail, branch));

        // Open only the blue run so it gets groomed during the night shift; leave Steep Larch ungroomed.
        ASSERT_NO_FATAL_FAILURE(Command(*scene, Construction::kOpen, Construction::ObjectCommand{ groomedId }));

        // Two clear cold days + night shift: groomed blue run, real ungroomed snow on Steep Larch.
        ASSERT_NO_FATAL_FAILURE(Play(*scene, 2, 11, -6.0f, 0.0f, 0.05f, 0, 1, 2.0f));

        const TerrainGroundSampler ground(*scene);
        const auto groundAt = [&](glm::vec2 xz) -> glm::vec3
        { return glm::vec3(xz.x, ground.HeightAt(xz.x, xz.y).value_or(0.0f), xz.y); };
        const auto toMetres = [](PisteNetwork::Point p) -> glm::vec2
        { return glm::vec2(static_cast<f32>(p.X), static_cast<f32>(p.Z)) * 0.01f; };

        // Three spots:
        // 1) Flat: lower groomed blue run & ungroomed branch on Larch Meadow (gentle slope ~7-15 deg).
        // 2) Steep: steep rocky/alpine slope above Larch Meadow (~35 deg, rock=0.44, drift=0.22).
        // 3) Ridge: high alpine rocky ridge above treeline (~29 deg, h=1360 m, rock=0.83, drift=0.37).
        const glm::vec2 flatXZ = (toMetres(trail.Points[2]) + toMetres(trail.Points[3])) * 0.5f;
        const glm::vec2 steepXZ(2871.0f, -3740.0f);
        const glm::vec2 ridgeXZ(-1982.0f, 2988.0f);

        const std::array<Spot, 3> spots{ {
            { "Flat", groundAt(flatXZ), glm::normalize(glm::vec3(0.38f, 0.52f, 0.765f)) },
            { "Steep", groundAt(steepXZ), glm::normalize(glm::vec3(0.76f, 0.54f, -0.36f)) },
            { "Ridge", groundAt(ridgeXZ), glm::normalize(glm::vec3(0.82f, 0.54f, -0.18f)) },
        } };

        if (disablePart == "tessellation")
        {
            for (const auto e : scene->GetAllEntitiesWith<TerrainComponent>())
                scene->GetAllEntitiesWith<TerrainComponent>().get<TerrainComponent>(e).m_TessellationEnabled = false;
        }
        else if (disablePart == "foliage")
        {
            for (const auto e : scene->GetAllEntitiesWith<FoliageComponent>())
                scene->GetAllEntitiesWith<FoliageComponent>().get<FoliageComponent>(e).m_Enabled = false;
        }

        for (const Spot& spot : spots)
        {
            const f32 slopeDeg = ground.SlopeDegreesAt(spot.Target.x, spot.Target.z).value_or(-1.0f);
            std::cout << "[FarSnowRocks] Spot " << spot.Name
                      << " pos=(" << spot.Target.x << ", " << spot.Target.y << ", " << spot.Target.z << ")"
                      << " slope=" << slopeDeg << " deg\n";
        }

        const std::array<f32, 6> fixedDistances{ 150.0f, 300.0f, 620.0f, 1200.0f, 2480.0f, 4000.0f };
        std::vector<f32> distances;
        if (zoomMode)
        {
            constexpr u32 kSteps = 12;
            for (u32 i = 0; i < kSteps; ++i)
            {
                const f32 t = static_cast<f32>(i) / static_cast<f32>(kSteps - 1);
                distances.push_back(150.0f * std::pow(4000.0f / 150.0f, t));
            }
        }
        else if (wantedDists && !wantedDists->empty())
        {
            sizet start = 0;
            while (start < wantedDists->size())
            {
                const sizet comma = wantedDists->find(',', start);
                const std::string token = wantedDists->substr(start, comma == std::string::npos ? std::string::npos : comma - start);
                if (!token.empty())
                    distances.push_back(std::stof(token));
                if (comma == std::string::npos)
                    break;
                start = comma + 1;
            }
        }
        else
        {
            distances.assign(fixedDistances.begin(), fixedDistances.end());
        }

        const std::array<std::pair<RenderingPath, const char*>, 3> allPaths{ {
            { RenderingPath::Forward, "Forward" },
            { RenderingPath::ForwardPlus, "ForwardPlus" },
            { RenderingPath::Deferred, "Deferred" },
        } };
        const std::optional<std::string> pathFilter = wantedPaths ? wantedPaths : std::optional<std::string>("Forward");

        const auto outDir = editorRoot / "assets" / "tests" / "visual";
        auto& settings = Renderer3D::GetRendererSettings();
        bool daylight = false;

        for (const auto& [path, pathName] : allPaths)
        {
            if (!ListContains(pathFilter, pathName))
                continue;
            settings.Path = path;
            Renderer3D::ApplyRendererSettings();

            for (const Spot& spot : spots)
            {
                if (!ListContains(wantedSpots, spot.Name))
                    continue;
                for (u32 idx = 0; idx < distances.size(); ++idx)
                {
                    const f32 dist = distances[idx];
                    const std::string distLabel = std::to_string(static_cast<i32>(std::round(dist)));

                    glm::vec3 eye = spot.Target + spot.ViewDir * dist;
                    if (const auto groundY = ground.HeightAt(eye.x, eye.z))
                        eye.y = std::max(eye.y, *groundY + 15.0f);

                    ASSERT_NO_FATAL_FAILURE(Aim(*scene, eye, spot.Target));
                    scene->SetRenderingEnabled(true);
                    const auto frames = [&](u32 count)
                    {
                        for (u32 frame = 0; frame < count; ++frame)
                            device.Frame([&]()
                                         {
                                             WinterLook::Present(*scene, 1.0f / 60.0f);
                                             GuestCrowd::Present(*scene, 1.0f / 60.0f, true);
                                             GroomingVisuals::Present(*scene);
                                             scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f }); });
                    };
                    if (!daylight)
                    {
                        frames(2);
                        for (u32 waited = 0; waited < 900 && Clock::Find(*scene)->Rate.SolarHandoff; ++waited)
                            frames(1);
                        ASSERT_FALSE(Clock::Find(*scene)->Rate.SolarHandoff) << "the sun never reached the calendar's hour";
                        frames(180);
                        daylight = true;
                    }
                    frames(60); // settle VT, streamed trees, and exposure

                    const std::string shotTag = zoomMode
                                                    ? std::format("{}_Step{:02}_{}m", spot.Name, idx, distLabel)
                                                    : std::format("{}_{}m", spot.Name, distLabel);
                    const std::string filename = std::format("{}_{}_{}_{}.png", prefix, backend, pathName, shotTag);
                    const auto pixels = CaptureUIComposite(outDir / filename);
                    ASSERT_EQ(pixels.size(), static_cast<sizet>(kCaptureWidth) * kCaptureHeight * 4);
                    const f64 centerLuma = MeanLuminance(pixels, kCaptureWidth / 2 - 160, kCaptureHeight / 2 - 90,
                                                         kCaptureWidth / 2 + 160, kCaptureHeight / 2 + 90);
                    std::cout << "[FarSnowRocks] " << filename << " centerLuma=" << centerLuma << '\n';
                    EXPECT_GT(centerLuma, 5.0) << filename << " is black";
                    scene->SetRenderingEnabled(false);
                }
            }
        }
    }

    // Loads a copy of a saved game and photographs it from the given views, by default the
    // steepest built piste near (35 m) and far (150 m, 300 m).
    TEST(KestrelFarSnowRocksVisualEvidence, OwnerPlaytestSaveNearAndFar)
    {
        const auto mode = Env::Get("OLO_KESTREL_FAR_SNOW_ROCKS_VISUAL");
        const auto saveEnv = Env::Get("OLO_KESTREL_FAR_SNOW_ROCKS_SAVE");
        if (!mode || mode->empty() || !saveEnv || saveEnv->empty())
            GTEST_SKIP() << "Set OLO_KESTREL_FAR_SNOW_ROCKS_VISUAL and OLO_KESTREL_FAR_SNOW_ROCKS_SAVE";
        const bool vulkan = *mode == "vulkan";
        const std::string backend = vulkan ? "Vulkan" : "OpenGL";
        const std::string prefix = Env::Get("OLO_KESTREL_FAR_SNOW_ROCKS_PREFIX").value_or("OwnerSave");

        const std::filesystem::path sourceSave(*saveEnv);
        ASSERT_TRUE(std::filesystem::exists(sourceSave)) << sourceSave.string();
        const std::filesystem::path copiedSave = FreshTempDir("far-snow-rocks-owner") / "owner.olosave";
        std::filesystem::copy_file(sourceSave, copiedSave, std::filesystem::copy_options::overwrite_existing);
        struct RemoveCopy
        {
            std::filesystem::path Path;
            ~RemoveCopy()
            {
                std::error_code ignored;
                std::filesystem::remove(Path, ignored);
            }
        } removeCopy{ copiedSave };

        std::vector<u8> payload;
        ASSERT_TRUE(SaveGameFile::ReadPayload(copiedSave, payload)) << copiedSave.string();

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
        ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL owner save far snow rocks"));

        auto scene = Scene::Create();
        ASSERT_TRUE(SceneSerializer(scene).DeserializeFromYAML(WorldOnly()));
        scene->SetIs3DModeEnabled(true);
        scene->SetRenderingEnabled(false);
        scene->OnViewportResize(kCaptureWidth, kCaptureHeight);
        Renderer3D::OnWindowResize(kCaptureWidth, kCaptureHeight);
        SceneTransition::ApplySceneRenderSettings(*scene);
        scene->PinGameContent();
        scene->OnRuntimeStart();
        struct StopRuntimeOnExit
        {
            Scene& Target;
            ~StopRuntimeOnExit()
            {
                Target.OnRuntimeStop();
            }
        } stopRuntime{ *scene };

        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*scene, payload));
        auto* running = Clock::Find(*scene);
        ASSERT_NE(running, nullptr);
        running->StepBudgetMicroseconds = 0;
        running->Pacing.Speed = 0;
        if (const auto until = Env::Get("OLO_KESTREL_FAR_SNOW_ROCKS_UNTIL"); until && !until->empty())
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, std::stoull(*until)));

        // Clear sky so we see the piste clearly at every distance.
        if (auto* weather = Weather::Find(*scene))
        {
            for (auto* sky : { &weather->Today.Station, &weather->Today.Summit })
            {
                sky->PrecipitationMm = 0.0f;
                sky->CloudFraction = 0.05f;
            }
        }

        const TerrainGroundSampler ground(*scene);
        const auto* site = Construction::Find(*scene);
        ASSERT_NE(site, nullptr);
        glm::vec2 bestXZ(3514.0f, -2804.5f);
        f32 bestSlope = -1.0f;
        u64 bestId = 0;
        for (const auto& rec : site->Records)
        {
            if (rec.Kind != Construction::Kind::Trail || rec.Shape.Points.IsEmpty())
                continue;
            std::cout << "[OwnerSave] piste #" << rec.Id << ':';
            for (const glm::vec2 xz : rec.Shape.Points)
            {
                std::cout << " (" << xz.x << ", " << xz.y << ')';
                const f32 slope = ground.SlopeDegreesAt(xz.x, xz.y).value_or(0.0f);
                if (slope > bestSlope)
                {
                    bestSlope = slope;
                    bestXZ = xz;
                    bestId = rec.Id;
                }
            }
            std::cout << '\n';
        }
        const auto onGround = [&](glm::vec2 xz)
        {
            return glm::vec3(xz.x, ground.HeightAt(xz.x, xz.y).value_or(0.0f), xz.y);
        };
        const glm::vec3 target = onGround(bestXZ);
        std::cout << "[OwnerSave] Steepest piste point on trail #" << bestId << " pos=("
                  << target.x << ", " << target.y << ", " << target.z << ") slope=" << bestSlope << " deg\n";

        auto& settings = Renderer3D::GetRendererSettings();
        settings.Path = RenderingPath::Forward;
        Renderer3D::ApplyRendererSettings();

        struct View
        {
            std::string Name;
            glm::vec3 Target;
            glm::vec3 Direction; // from the target to the eye
            f32 Distance;
        };
        std::vector<View> views;
        if (const auto wanted = Env::Get("OLO_KESTREL_FAR_SNOW_ROCKS_VIEWS"); wanted && !wanted->empty())
        {
            std::istringstream list(*wanted);
            for (std::string entry; std::getline(list, entry, ';');)
            {
                std::ranges::replace(entry, ',', ' ');
                std::istringstream fields(entry);
                std::string name;
                f32 x = 0.0f;
                f32 z = 0.0f;
                f32 yaw = 0.0f;
                f32 pitch = 0.0f;
                f32 distance = 0.0f;
                ASSERT_TRUE(fields >> name >> x >> z >> yaw >> pitch >> distance) << "not a view: " << entry;
                if (name.starts_with("Crew"))
                {
                    const auto crews = GroomingVisuals::Place(*scene, GuestCrowd::PresentationSeconds(*scene));
                    ASSERT_FALSE(crews.IsEmpty()) << "nobody grooms at this time";
                    x += crews[0].Position.x;
                    z += crews[0].Position.z;
                    // 0 degrees: from ahead of them.
                    yaw += glm::degrees(crews[0].Yaw);
                }
                yaw = glm::radians(yaw);
                pitch = glm::radians(pitch);
                views.push_back({ name, onGround({ x, z }), { std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch) }, distance });
            }
        }
        else
        {
            for (const f32 distance : { 35.0f, 150.0f, 300.0f })
                views.push_back({ "Piste", target, glm::normalize(glm::vec3(0.45f, 0.48f, 0.75f)), distance });
        }

        if (const auto overlay = Env::Get("OLO_KESTREL_FAR_SNOW_ROCKS_OVERLAY"); overlay && !overlay->empty())
        {
            // As TerrainOverlay.Show does it for the game (ScriptGlue).
            const auto kind = *overlay == "Depth" ? Overlays::Kind::SnowDepth : Overlays::Kind::SnowQuality;
            Overlays::Description description;
            TerrainOverlayField field;
            u64 covered = 0;
            std::string reason;
            ASSERT_TRUE(Overlays::Describe(*scene, kind, description, reason)) << reason;
            ASSERT_TRUE(Overlays::BuildField(*scene, kind, field, covered, reason)) << reason;
            const auto crop = CropTerrainOverlay(field);
            TerrainOverlayPresentation presentation;
            presentation.Region = crop.Region;
            auto terrain = scene->TryGetEntityWithUUID(OloEngine::UUID(covered));
            ASSERT_TRUE(terrain);
            ASSERT_TRUE(ShowTerrainOverlay(*scene, *terrain, BakeTerrainOverlay(field, description.Legend, crop.Settings), presentation));
        }

        const auto outDir = editorRoot / "assets" / "tests" / "visual";
        bool daylight = false;
        for (const View& view : views)
        {
            glm::vec3 eye = view.Target + view.Direction * view.Distance;
            if (const auto gy = ground.HeightAt(eye.x, eye.z))
                eye.y = std::max(eye.y, *gy + 12.0f);
            ASSERT_NO_FATAL_FAILURE(Aim(*scene, eye, view.Target));
            scene->SetRenderingEnabled(true);
            const auto frames = [&](u32 count)
            {
                for (u32 frame = 0; frame < count; ++frame)
                    device.Frame([&]()
                                 {
                                     WinterLook::Present(*scene, 1.0f / 60.0f);
                                     GuestCrowd::Present(*scene, 1.0f / 60.0f, true);
                                     GroomingVisuals::Present(*scene);
                                     scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f }); });
            };
            if (!daylight)
            {
                frames(2);
                for (u32 waited = 0; waited < 900 && Clock::Find(*scene)->Rate.SolarHandoff; ++waited)
                    frames(1);
                frames(120);
                daylight = true;
            }
            frames(60);
            const std::string filename = std::format("{}_{}_Forward_{}_{}m.png", prefix, backend, view.Name, static_cast<i32>(view.Distance));
            const auto pixels = CaptureUIComposite(outDir / filename);
            ASSERT_EQ(pixels.size(), static_cast<sizet>(kCaptureWidth) * kCaptureHeight * 4);
            const f64 centerLuma = MeanLuminance(pixels, kCaptureWidth / 2 - 160, kCaptureHeight / 2 - 90,
                                                 kCaptureWidth / 2 + 160, kCaptureHeight / 2 + 90);
            std::cout << "[OwnerSave] " << filename << " centerLuma=" << centerLuma << '\n';
            EXPECT_GT(centerLuma, 5.0);
            scene->SetRenderingEnabled(false);
        }
    }
} // namespace Kestrel::Tests
