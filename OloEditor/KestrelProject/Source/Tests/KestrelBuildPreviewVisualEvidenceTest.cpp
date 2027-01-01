// OLO_TEST_LAYER: L6

// Placement preview of a building (ticket office, valid on a slope and refused over an
// existing building) and a rope tow (valid and refused) (#2287 item 3):
// real models in transparent grey/red with faint covered-part pass, seen from the game's
// strategy camera (40-80 m above) at noon, with snow and without, across Forward,
// Forward+ and Deferred on OpenGL and Vulkan.
// Run in its own process with OLO_KESTREL_PREVIEW=vulkan or gl.
// Writes PNGs into git-ignored OloEditor/assets/tests/visual/build_preview/.

#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"
#include "KestrelVisualCapture.h"
#include "Kestrel/Arrival/KestrelArrival.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Network/KestrelTrailFit.h"
#include "Kestrel/Network/KestrelTrailTool.h"
#include "Kestrel/Presentation/BuildPreview.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/LiftVisuals.h"
#include "Kestrel/Presentation/WinterLook.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/Simulation/KestrelWorld.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/SaveGame/SaveGameManager.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/SceneTransition.h"
#include "OloEngine/Terrain/Foliage/FoliageRenderer.h"

#include <glm/gtc/quaternion.hpp>
#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <numbers>
#include <set>
#include <string>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#endif

namespace Kestrel::Tests
{
    namespace
    {
        using namespace OloEngine;
        using namespace ConstructionFixture;

        constexpr int kInitialWarmupFrames = 90; // sky, sun at noon, terrain pages and foliage settle
        constexpr int kShotWarmupFrames = 12;
        constexpr glm::vec2 kOfficeValidAt{ 366.0f, -1822.0f };
        constexpr glm::vec2 kOfficeOverlapAt{ 430.0f, -1822.0f };
        constexpr glm::vec2 kTowBottom{ 322.0f, -1816.0f };
        constexpr glm::vec2 kTowTop{ 322.0f, -1960.0f };

        void OpenValley(Ref<Scene>& scene)
        {
            scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
            TArray<Entity> canvases;
            for (const auto entity : scene->GetAllEntitiesWith<UICanvasComponent>())
                canvases.Add(Entity{ entity, scene.Raw() });
            for (Entity canvas : canvases)
                scene->DestroyEntity(canvas);
            auto sites = scene->GetAllEntitiesWith<KestrelConstructionComponent>();
            ASSERT_NE(sites.begin(), sites.end());
            sites.get<KestrelConstructionComponent>(*sites.begin()).OpeningCapital = 10'000'000;
            scene->PinGameContent();
            // Midwinter with real snowpack on the ground (matching KestrelPisteVisualEvidenceTest).
            scene->PrepareNewGameWorld({ .Seed = std::nullopt, .Data = World::MidwinterStart() });
            auto& clock = Clock::Ensure(*scene);
            clock.Pacing.Speed = 0;
            clock.StepBudgetMicroseconds = 0;
            scene->OnUpdateRuntime(Timestep{ 0.0f });
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, 12 * 3600, 0)); // noon daylight
            if (auto* weather = Weather::Find(*scene))
            {
                for (auto* sky : { &weather->Today.Station, &weather->Today.Summit })
                {
                    sky->TemperatureC = -8.0f;
                    sky->PrecipitationMm = 0.0f;
                    sky->CloudFraction = 0.05f;
                    sky->RelativeHumidity = 0.5f;
                    sky->WindMetresPerSecond = 2.0f;
                }
            }
        }

        void ShowScene(Scene& scene)
        {
            scene.SetGridVisible(false);
            scene.SetWorldAxisHelperVisible(false);
            scene.SetLightGizmosVisible(false);
            scene.SetIs3DModeEnabled(true);
            scene.OnViewportResize(kCaptureWidth, kCaptureHeight);
            Renderer3D::OnWindowResize(kCaptureWidth, kCaptureHeight);
            SceneTransition::ApplySceneRenderSettings(scene);
            scene.SetRenderingEnabled(true);
        }

        TEST(KestrelBuildPreviewVisualEvidence, BuildingAndRopeTowValidAndInvalid)
        {
            const auto mode = Env::Get("OLO_KESTREL_PREVIEW");
            if (!mode || mode->empty())
                GTEST_SKIP() << "Set OLO_KESTREL_PREVIEW=vulkan or gl to capture build previews";
            ASSERT_TRUE(*mode == "vulkan" || *mode == "gl") << *mode;
            const bool vulkan = *mode == "vulkan";
            VisualCaptureDevice device;
            ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL build preview"));

            Ref<Scene> scene;
            ASSERT_NO_FATAL_FAILURE(OpenValley(scene));

            // Place a real ticket office at kOfficeOverlapAt so we can verify a refused preview
            // overlapping an existing building reads clearly.
            const ContentRef officeRef = ContentRef::FromId("kestrel.building.ticket_office");
            auto existingCmd = C::BuildingAt(officeRef, 0, kOfficeOverlapAt.x, kOfficeOverlapAt.y);
            const auto existingQuote = C::QuotePlacement(*scene, existingCmd);
            ASSERT_TRUE(existingQuote.Verdict.Accepted) << existingQuote.Verdict.Reason;
            existingCmd.QuotedCost = existingQuote.Cost;
            existingCmd.Uses = existingQuote.Required;
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kPlace, existingCmd));
            C::DrawBuildings(*scene);

            ShowScene(*scene);

            Entity camera = scene->GetPrimaryCameraEntity();
            ASSERT_TRUE(camera);
            const auto directory = ProjectDirectory().parent_path() / "assets/tests/visual/build_preview";
            const std::string backend = vulkan ? "Vulkan" : "OpenGL";

            const auto ground = [&](glm::vec2 at)
            { return C::GroundHeight(*scene, at).value_or(0.0f); };
            const auto onGround = [&](glm::vec2 at, f32 above)
            { return glm::vec3(at.x, ground(at) + above, at.y); };

            const auto content = GameModuleHost::GetActiveContent();
            ASSERT_TRUE(content && content->Database);
            const auto officeSize = content->Database->Find("kestrel.building.ticket_office")->GetVec3("Size").value_or(glm::dvec3(10.0, 5.0, 8.0));

            const auto officeValidCmd = C::BuildingAt(officeRef, 0, kOfficeValidAt.x, kOfficeValidAt.y);
            const auto officeValidQuote = C::QuotePlacement(*scene, officeValidCmd);
            ASSERT_TRUE(officeValidQuote.Verdict.Accepted) << officeValidQuote.Verdict.Reason;
            const glm::vec3 officeValidBase{ kOfficeValidAt.x, officeValidQuote.CenterY - static_cast<f32>(officeSize.y) * 0.5f, kOfficeValidAt.y };
            // Strategy camera view from above, ~58 m away looking down at the slope.
            const glm::vec3 officeValidEye = onGround(kOfficeValidAt + glm::vec2(34.0f, 38.0f), 32.0f);
            const glm::vec3 officeValidTarget = officeValidBase + glm::vec3(0.0f, 2.5f, 0.0f);

            const glm::vec3 officeOverlapBase{ kOfficeOverlapAt.x, existingQuote.CenterY - static_cast<f32>(officeSize.y) * 0.5f, kOfficeOverlapAt.y };
            const glm::vec3 officeOverlapEye = onGround(kOfficeOverlapAt + glm::vec2(34.0f, 38.0f), 32.0f);
            const glm::vec3 officeOverlapTarget = officeOverlapBase + glm::vec3(0.0f, 2.5f, 0.0f);

            const ContentRef towRef = ContentRef::FromId("kestrel.lift.rope_tow");
            const auto towCmd = Shaped(*scene, C::Kind::Lift, "kestrel.lift.rope_tow", { kTowBottom, kTowTop }, kLiftCorridor);
            const auto towQuote = C::QuotePlacement(*scene, towCmd);
            ASSERT_TRUE(towQuote.Verdict.Accepted && towQuote.Line.has_value()) << towQuote.Verdict.Reason;
            std::vector<BuildPreview::LiftSupport> towSupports;
            const f32 heading = static_cast<f32>(towQuote.Line->Heading());
            for (const auto& support : towQuote.Line->Supports)
            {
                const auto p = towQuote.Line->PointAt(support.Distance);
                towSupports.push_back({ { static_cast<f32>(p.x), static_cast<f32>(support.Ground), static_cast<f32>(p.y) },
                                        static_cast<f32>(support.Height),
                                        heading });
            }
            // Strategy camera view from above, ~72 m away showing bottom station, towers and line.
            const glm::vec2 towMid = glm::mix(kTowBottom, kTowTop, 0.35f);
            const glm::vec3 towEye = onGround(towMid + glm::vec2(48.0f, 40.0f), 40.0f);
            const glm::vec3 towTarget = onGround(towMid, 1.5f);

            // Settle noon sky, winter snowpack, terrain pages and foliage before the first capture.
            for (int i = 0; i < kInitialWarmupFrames; ++i)
            {
                AssetManager::SyncWithAssetThread();
                device.Frame([&]()
                             {
                    auto& transform = camera.GetComponent<TransformComponent>();
                    transform.Translation = scene->AbsoluteToRebased(officeValidEye);
                    transform.SetRotation(glm::quatLookAt(glm::normalize(officeValidTarget - officeValidEye), glm::vec3(0, 1, 0)));
                    WinterLook::Present(*scene, 1.0f / 60.0f);
                    scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f }); });
            }

            const auto measureWorkingSetMb = []() -> f64
            {
#ifdef _WIN32
                PROCESS_MEMORY_COUNTERS pmc{};
                if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc)))
                    return static_cast<f64>(pmc.WorkingSetSize) / (1024.0 * 1024.0);
#endif
                return 0.0;
            };

            const auto rmsePixels = [](const std::vector<u8>& a, const std::vector<u8>& b) -> f64
            {
                if (a.size() != b.size() || a.empty())
                    return 0.0;
                const sizet count = a.size() / 4;
                f64 sqSum = 0.0;
                for (sizet i = 0; i < count; ++i)
                {
                    const f64 dr = static_cast<f64>(a[i * 4 + 0]) - static_cast<f64>(b[i * 4 + 0]);
                    const f64 dg = static_cast<f64>(a[i * 4 + 1]) - static_cast<f64>(b[i * 4 + 1]);
                    const f64 db = static_cast<f64>(a[i * 4 + 2]) - static_cast<f64>(b[i * 4 + 2]);
                    sqSum += (dr * dr + dg * dg + db * db) / 3.0;
                }
                return std::sqrt(sqSum / static_cast<f64>(count));
            };

            // Measure first-load vs second-load (cached) timings for every building and lift preview model.
            if (const auto content = Content::ForScene(*scene))
            {
                BuildPreview::ClearCache(*scene);
                const f64 memBefore = measureWorkingSetMb();
                const auto tAll0 = std::chrono::steady_clock::now();
                std::set<u64> seenHandles;
                const auto measureOne = [&](const std::string& label, u64 handle)
                {
                    if (handle == 0 || !seenHandles.insert(handle).second)
                        return;
                    const auto t0 = std::chrono::steady_clock::now();
                    const auto r1 = AssetManager::GetAssetAsync<MeshSource>(AssetHandle(handle));
                    const auto t1 = std::chrono::steady_clock::now();
                    const auto r2 = AssetManager::GetAssetAsync<MeshSource>(AssetHandle(handle));
                    const auto t2 = std::chrono::steady_clock::now();
                    const f64 ms1 = std::chrono::duration<f64, std::milli>(t1 - t0).count();
                    const f64 ms2 = std::chrono::duration<f64, std::milli>(t2 - t1).count();
                    std::cout << "[BuildPreviewLoad] " << backend << " " << label << " handle=" << handle
                              << " ready=" << (r1.IsReady && r1.Ptr ? 1 : 0)
                              << " first_ms=" << ms1 << " second_ms=" << ms2 << '\n';
                    (void)r2;
                };
                for (const ContentDefinition* def : content->GetDefinitions(Content::kBuilding))
                {
                    if (!def)
                        continue;
                    measureOne(std::string(def->Id.ToView()) + ".Mesh", BuildPreview::ParseMeshHandle(*def, "Mesh"));
                    measureOne(std::string(def->Id.ToView()) + ".SnowMesh", BuildPreview::ParseMeshHandle(*def, "SnowMesh"));
                }
                for (const ContentDefinition* def : content->GetDefinitions(Content::kLiftType))
                {
                    if (!def)
                        continue;
                    if (const auto machine = Lifts::MachineOf(*def))
                    {
                        const LiftVisuals::SupportParts parts = LiftVisuals::SupportPartsFor(*machine);
                        measureOne(std::string(def->Id.ToView()) + ".BottomStation", parts.StationAsset[0]);
                        measureOne(std::string(def->Id.ToView()) + ".TopStation", parts.StationAsset[1]);
                        measureOne(std::string(def->Id.ToView()) + ".Tower", parts.TowerAsset);
                    }
                }
                const auto tPre0 = std::chrono::steady_clock::now();
                const u32 preloaded = BuildPreview::PreloadModels(*scene);
                const auto tPre1 = std::chrono::steady_clock::now();
                const f64 totalMs = std::chrono::duration<f64, std::milli>(tPre1 - tAll0).count();
                const f64 preloadMs = std::chrono::duration<f64, std::milli>(tPre1 - tPre0).count();
                const f64 memAfter = measureWorkingSetMb();
                std::cout << "[BuildPreviewLoad] " << backend << " TOTAL unique=" << seenHandles.size()
                          << " preloaded=" << preloaded << " first_load_total_ms=" << totalMs
                          << " cached_preload_ms=" << preloadMs
                          << " mem_before_mb=" << memBefore << " mem_after_mb=" << memAfter
                          << " mem_delta_mb=" << (memAfter - memBefore) << '\n';
            }

            const bool forcePreviewOff = Env::IsTruthy("OLO_KESTREL_PREVIEW_FORCE_OFF");

            const auto capture = [&](const std::string& label, const glm::vec3& eye, const glm::vec3& target, auto updatePreview, bool savePng = true) -> std::vector<u8>
            {
                for (int i = 0; i < kShotWarmupFrames; ++i)
                {
                    AssetManager::SyncWithAssetThread();
                    updatePreview();
                    device.Frame([&]()
                                 {
                        auto& transform = camera.GetComponent<TransformComponent>();
                        transform.Translation = scene->AbsoluteToRebased(eye);
                        transform.SetRotation(glm::quatLookAt(glm::normalize(target - eye), glm::vec3(0, 1, 0)));
                        WinterLook::Present(*scene, 1.0f / 60.0f);
                        scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f }); });
                }
                const auto file = savePng
                                      ? (directory / ("BuildPreview_" + label + "_" + backend + "_" +
                                                      std::string(ToToken(Renderer3D::GetRendererSettings().Path)) + ".png"))
                                      : std::filesystem::path{};
                auto pixels = CaptureUIComposite(file);
                const f64 luminance = MeanLuminance(pixels, 0, 0, kCaptureWidth, kCaptureHeight);
                if (savePng)
                    std::cout << "[BuildPreview] " << file.filename().string() << " mean_luminance=" << luminance << '\n';
                EXPECT_GT(luminance, 25.0) << label << " is too dark (night?)";
                EXPECT_LT(luminance, 250.0) << label << " is blown out";
                return pixels;
            };

            const auto countNamed = [&](const char* name) -> u32
            {
                u32 n = 0;
                for (auto e : scene->GetAllEntitiesWith<TagComponent>())
                {
                    if (Entity(e, scene.Raw()).GetName() == name)
                        ++n;
                }
                return n;
            };

            for (const RenderingPath path : { RenderingPath::Forward, RenderingPath::ForwardPlus, RenderingPath::Deferred })
            {
                Renderer3D::GetRendererSettings().Path = path;
                Renderer3D::ApplyRendererSettings();
                const std::string pathName(ToToken(path));

                BuildPreview::Hide(*scene);
                // Settle path-switch auto-exposure before measuring the identical-pose noise floor.
                (void)capture("PathWarmup", officeValidEye, officeValidTarget, [&]() {}, false);
                const auto bldgNone = capture("BuildingNone_Snow", officeValidEye, officeValidTarget, [&]() {}, false);
                const auto bldgNoneRepeat = capture("BuildingNoneRepeat_Snow", officeValidEye, officeValidTarget, [&]() {}, false);
                const f64 bldgNoise = rmsePixels(bldgNone, bldgNoneRepeat);
                const f64 bldgMinRmse = std::max(0.5, bldgNoise * 3.0);
                const auto bldgValid = capture("BuildingValid_Snow", officeValidEye, officeValidTarget, [&]()
                                               {
                            if (!forcePreviewOff)
                                ASSERT_TRUE(BuildPreview::ShowBuilding(*scene, officeRef, officeValidBase, 0.0f, true)); });
                if (!forcePreviewOff)
                    EXPECT_GE(countNamed("Placement preview"), 1u) << pathName;
                const auto bldgInvalidSameCam = capture("BuildingInvalidSameCam_Snow", officeValidEye, officeValidTarget, [&]()
                                                        {
                            if (!forcePreviewOff)
                                ASSERT_TRUE(BuildPreview::ShowBuilding(*scene, officeRef, officeValidBase, 0.0f, false)); }, false);
                EXPECT_GT(rmsePixels(bldgValid, bldgNone), bldgMinRmse)
                    << pathName << " BuildingValid must visibly differ from no-preview control (noise=" << bldgNoise << ")";
                EXPECT_GT(rmsePixels(bldgValid, bldgInvalidSameCam), bldgMinRmse)
                    << pathName << " BuildingValid must visibly differ from refused red preview (noise=" << bldgNoise << ")";

                (void)capture("BuildingInvalidOverlap_Snow", officeOverlapEye, officeOverlapTarget, [&]()
                              {
                            if (!forcePreviewOff)
                                ASSERT_TRUE(BuildPreview::ShowBuilding(*scene, officeRef, officeOverlapBase, 0.0f, false)); });
                BuildPreview::HideBuilding(*scene);

                const auto towNone = capture("RopeTowNone_Snow", towEye, towTarget, [&]() {}, false);
                const auto towNoneRepeat = capture("RopeTowNoneRepeat_Snow", towEye, towTarget, [&]() {}, false);
                const f64 towNoise = rmsePixels(towNone, towNoneRepeat);
                const f64 towMinRmse = std::max(0.25, towNoise * 3.0);
                const auto towValid = capture("RopeTowValid_Snow", towEye, towTarget, [&]()
                                              {
                            if (!forcePreviewOff)
                                ASSERT_GE(BuildPreview::ShowLift(*scene, towRef, towSupports, true), 2); });
                if (!forcePreviewOff)
                    EXPECT_GE(countNamed("Lift preview"), 2u) << pathName;
                const auto towInvalid = capture("RopeTowInvalid_Snow", towEye, towTarget, [&]()
                                                {
                            if (!forcePreviewOff)
                                ASSERT_GE(BuildPreview::ShowLift(*scene, towRef, towSupports, false), 2); });
                EXPECT_GT(rmsePixels(towValid, towNone), towMinRmse)
                    << pathName << " RopeTowValid must visibly differ from no-preview control (noise=" << towNoise << ")";
                EXPECT_GT(rmsePixels(towValid, towInvalid), towMinRmse)
                    << pathName << " RopeTowValid must visibly differ from RopeTowInvalid (noise=" << towNoise << ")";
                BuildPreview::HideLift(*scene);
            }

            BuildPreview::Hide(*scene);
            BuildPreview::ClearCache(*scene);
        }

        TEST(KestrelBuildPreviewVisualEvidence, OwnerSaveBuildingVerification)
        {
            const auto mode = Env::Get("OLO_KESTREL_BUILDING_EVIDENCE");
            if (!mode || mode->empty())
                GTEST_SKIP() << "Set OLO_KESTREL_BUILDING_EVIDENCE=vulkan or gl to capture owner-save building verification";
            ASSERT_TRUE(*mode == "vulkan" || *mode == "gl") << *mode;
            const bool vulkan = *mode == "vulkan";

            const auto repoRoot = ProjectDirectory().parent_path().parent_path();
            const auto sourceSave = repoRoot / "build-cached/review/night/evidence/Saves/save_resort-1_1.olosave";
            ASSERT_TRUE(std::filesystem::exists(sourceSave)) << sourceSave.string();
            const auto copyDir = FreshTempDir("OwnerSaveCopy");
            const auto copySave = copyDir / "save_resort-1_1.olosave";
            std::filesystem::copy_file(sourceSave, copySave, std::filesystem::copy_options::overwrite_existing);

            const auto outDir = repoRoot / "build-cached/review/shots";
            std::filesystem::create_directories(outDir);

            VisualCaptureDevice device;
            ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL owner save building verification"));

            Ref<Scene> scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
            TArray<Entity> canvases;
            for (const auto entity : scene->GetAllEntitiesWith<UICanvasComponent>())
                canvases.Add(Entity{ entity, scene.Raw() });
            for (Entity canvas : canvases)
                scene->DestroyEntity(canvas);
            scene->PinGameContent();
            ASSERT_EQ(SaveGameManager::LoadFile(*scene, copySave), SaveLoadResult::Success)
                << SaveGameManager::GetLastLoadFailure().Message;

            // Remove restored HUD canvases so we inspect the clean 3D resort.
            {
                TArray<Entity> loadedCanvases;
                for (const auto entity : scene->GetAllEntitiesWith<UICanvasComponent>())
                    loadedCanvases.Add(Entity{ entity, scene.Raw() });
                for (Entity canvas : loadedCanvases)
                    scene->DestroyEntity(canvas);
            }

            // Ensure clear noon daylight and ample capital for verification builds.
            auto& clock = Clock::Ensure(*scene);
            clock.Pacing.Speed = 0;
            clock.StepBudgetMicroseconds = 0;
            const u64 secOfDay = clock.State.Now % 86400;
            const u64 targetNoon = clock.State.Now - secOfDay + (secOfDay <= 12 * 3600 ? 12 * 3600 : 36 * 3600);
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, targetNoon, 0));
            if (auto* weather = Weather::Find(*scene))
            {
                for (auto* sky : { &weather->Today.Station, &weather->Today.Summit })
                {
                    sky->TemperatureC = -6.0f;
                    sky->PrecipitationMm = 0.0f;
                    sky->CloudFraction = 0.05f;
                    sky->RelativeHumidity = 0.5f;
                    sky->WindMetresPerSecond = 2.0f;
                }
            }
            if (auto* ledger = Ledger::Find(*scene))
            {
                const auto date = Calendar::DateOf(clock.State.Now, Clock::ConfigOf(clock));
                (void)Ledger::ContributeCapital(*ledger, C::kBook, { date.Year, date.Month }, 10'000'000);
            }
            if (const auto content = Content::ForScene(*scene))
            {
                if (const auto* tech = content->Find("kestrel.tech.t_bar"))
                    (void)Submit(*scene, Research::kResearchCommand, Research::ResearchCommand{ ContentRef::FromId("kestrel.tech.t_bar"), tech->GetInteger("ResearchCost").value() });
            }

            C::DrawBuildings(*scene);
            Entity camera = scene->GetPrimaryCameraEntity();
            ASSERT_TRUE(camera);
            ShowScene(*scene);
            Renderer3D::GetRendererSettings().Path = RenderingPath::Forward;
            Renderer3D::ApplyRendererSettings();

            const auto groundAt = [&](glm::vec2 p) -> f32
            { return C::GroundHeight(*scene, p).value_or(0.0f); };

            const auto foliageReady = [&]() -> bool
            {
                for (const auto e : scene->GetAllEntitiesWith<FoliageComponent>())
                {
                    const auto& f = scene->GetAllEntitiesWith<FoliageComponent>().get<FoliageComponent>(e);
                    if (f.m_Renderer && (f.m_Renderer->IsRebuilding() || f.m_Renderer->NeedsCanopyResync()))
                        return false;
                }
                return true;
            };

            const auto captureShot = [&](const std::string& filename, const glm::vec3& eye, const glm::vec3& target, int frames = 30)
            {
                for (int i = 0; i < frames || (i < frames + 90 && !foliageReady()); ++i)
                {
                    AssetManager::SyncWithAssetThread();
                    device.Frame([&]()
                                 {
                        auto& transform = camera.GetComponent<TransformComponent>();
                        transform.Translation = scene->AbsoluteToRebased(eye);
                        transform.SetRotation(glm::quatLookAt(glm::normalize(target - eye), glm::vec3(0, 1, 0)));
                        GuestCrowd::Present(*scene, 1.0f / 60.0f, true);
                        WinterLook::Present(*scene, 1.0f / 60.0f);
                        scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f }); });
                }
                const auto file = outDir / filename;
                auto pixels = CaptureUIComposite(file);
                const f64 lum = MeanLuminance(pixels, 0, 0, kCaptureWidth, kCaptureHeight);
                std::cout << "[OwnerSaveShot] " << filename << " mean_luminance=" << lum << '\n';
            };

            const auto* site = C::Find(*scene);
            ASSERT_NE(site, nullptr);
            const auto content = Content::ForScene(*scene);
            ASSERT_TRUE(content);

            const C::Record* firstLift = nullptr;
            const C::Record* busyTow = nullptr;
            const C::Record* ownerTbar = nullptr;
            std::vector<const C::Record*> tows;
            for (const auto& rec : site->Records)
            {
                if (!rec.Present)
                    continue;
                if (rec.Kind == C::Kind::Lift && rec.Definition.ToView() == "kestrel.lift.rope_tow")
                {
                    if (!firstLift)
                        firstLift = &rec;
                    tows.push_back(&rec);
                }
                if (rec.Id == 13 && rec.Kind == C::Kind::Lift)
                    busyTow = &rec;
                if (rec.Id == 20 && rec.Kind == C::Kind::Lift)
                    ownerTbar = &rec;
            }
            ASSERT_NE(firstLift, nullptr);
            ASSERT_NE(ownerTbar, nullptr) << "expected owner's T-bar #20 in save";
            // Copy coordinates before mutating site->Records (which may reallocate).
            const glm::vec2 tbBot = ownerTbar->Shape.Points[0];
            const glm::vec2 tbTop = ownerTbar->Shape.Points.Last();
            const u64 oldTbarId = ownerTbar->Id;
            const C::Record* hutRefTow = busyTow ? busyTow : firstLift;
            const glm::vec2 hb = hutRefTow->Shape.Points[0];
            const glm::vec2 ht = hutRefTow->Shape.Points.Last();
            struct TowSpec
            {
                u64 Id;
                glm::vec2 Bottom;
                glm::vec2 Top;
            };
            std::vector<TowSpec> towSpecs;
            for (const C::Record* r : tows)
                towSpecs.push_back({ r->Id, r->Shape.Points[0], r->Shape.Points.Last() });

            // 1. Second rope tow right beside the first tow at minimum people-safe spacing (place of 5.png).
            const auto* towDef = content->Find("kestrel.lift.rope_tow");
            ASSERT_NE(towDef, nullptr);
            const auto towGeom = LiftLine::GeometryOf(*towDef);
            ASSERT_TRUE(towGeom.has_value());
            const f32 towHalf = static_cast<f32>(towGeom->CorridorHalfWidth);
            const f32 towSpacing = static_cast<f32>(std::max(
                                       2.0 * LiftLine::SweptHalfWidth(*towGeom, towHalf) + LiftLine::kSideBySideMargin,
                                       std::max(towGeom->BottomStation.Left + towGeom->BottomStation.Right,
                                                towGeom->TopStation.Left + towGeom->TopStation.Right))) +
                                   0.25f;

            glm::vec2 b1 = towSpecs[0].Bottom;
            glm::vec2 t1 = towSpecs[0].Top;
            glm::vec2 dir1 = glm::normalize(t1 - b1);
            glm::vec2 right1(-dir1.y, dir1.x);
            glm::vec2 b2 = b1 + right1 * towSpacing;
            glm::vec2 t2 = t1 + right1 * towSpacing;
            bool builtSideTow = false;
            for (const f32 candSpacing : { towSpacing, 10.0f, 12.0f })
            {
                for (const f32 botShift : { 0.0f, 18.0f, 25.0f, -15.0f })
                {
                    for (const f32 topShift : { 0.0f, -15.0f, -30.0f, 15.0f })
                    {
                        for (const TowSpec& candTow : towSpecs)
                        {
                            const glm::vec2 cb1 = candTow.Bottom;
                            const glm::vec2 ct1 = candTow.Top;
                            const glm::vec2 cdir = glm::normalize(ct1 - cb1);
                            const glm::vec2 cright(-cdir.y, cdir.x);
                            for (const f32 sideSign : { -1.0f, 1.0f })
                            {
                                const glm::vec2 candB = cb1 + cdir * botShift + cright * (sideSign * candSpacing);
                                const glm::vec2 candT = ct1 + cdir * topShift + cright * (sideSign * candSpacing);
                                const std::array line{ candB, candT };
                                auto cmd = C::ShapeAt(C::Kind::Lift, ContentRef::FromId("kestrel.lift.rope_tow"), 0, line, towHalf);
                                const auto q = C::QuotePlacement(*scene, cmd);
                                if (candSpacing == towSpacing && botShift == 0.0f && topShift == 0.0f)
                                    std::cout << "[OwnerSaveShot] Side-by-side probe lift #" << candTow.Id
                                              << " side=" << sideSign << " spacing=" << candSpacing << "m accepted=" << q.Verdict.Accepted
                                              << " reason=" << q.Verdict.Reason << "\n";
                                if (q.Verdict.Accepted)
                                {
                                    b1 = cb1;
                                    t1 = ct1;
                                    dir1 = cdir;
                                    right1 = cright;
                                    b2 = candB;
                                    t2 = candT;
                                    cmd.QuotedCost = q.Cost;
                                    cmd.Uses = q.Required;
                                    std::cout << "[OwnerSaveShot] Side-by-side tow built beside lift #" << candTow.Id
                                              << " side=" << sideSign << " spacing=" << candSpacing << "m botShift=" << botShift
                                              << "m topShift=" << topShift << "m cost=" << q.Cost
                                              << " clearing=" << q.Clearing << " area=" << q.ClearedArea << "\n";
                                    Apply(*scene, LiftTool::kBuildCommand, cmd);
                                    builtSideTow = true;
                                    break;
                                }
                            }
                            if (builtSideTow)
                                break;
                        }
                        if (builtSideTow)
                            break;
                    }
                    if (builtSideTow)
                        break;
                }
                if (builtSideTow)
                    break;
            }
            if (!builtSideTow)
            {
                // Existing lifts' pistes/buildings crowd both sides of their stations; build a fresh
                // pair of parallel rope tows at exact minimum people-safe spacing (8.55 m) in the
                // open snowfield immediately left of Lift #1 (place of 5.png).
                const glm::vec2 baseB = towSpecs[0].Bottom;
                const glm::vec2 baseT = towSpecs[0].Top;
                const glm::vec2 baseDir = glm::normalize(baseT - baseB);
                const glm::vec2 baseRight(-baseDir.y, baseDir.x);
                for (const f32 lat : { -28.0f, -36.0f, -44.0f })
                {
                    const glm::vec2 p1b = baseB + baseDir * 22.0f + baseRight * lat;
                    const glm::vec2 p1t = p1b + baseDir * 110.0f;
                    const std::array l1{ p1b, p1t };
                    auto c1 = C::ShapeAt(C::Kind::Lift, ContentRef::FromId("kestrel.lift.rope_tow"), 0, l1, towHalf);
                    const auto q1 = C::QuotePlacement(*scene, c1);
                    if (!q1.Verdict.Accepted)
                        continue;
                    c1.QuotedCost = q1.Cost;
                    c1.Uses = q1.Required;
                    Apply(*scene, LiftTool::kBuildCommand, c1);
                    const u64 id1 = site->Records.Last().Id;
                    const glm::vec2 p2b = p1b - baseRight * towSpacing;
                    const glm::vec2 p2t = p1t - baseRight * towSpacing;
                    const std::array l2{ p2b, p2t };
                    auto c2 = C::ShapeAt(C::Kind::Lift, ContentRef::FromId("kestrel.lift.rope_tow"), 0, l2, towHalf);
                    const auto q2 = C::QuotePlacement(*scene, c2);
                    std::cout << "[OwnerSaveShot] Open-field pair lat=" << lat << " spacing=" << towSpacing
                              << "m q2.accepted=" << q2.Verdict.Accepted << " reason=" << q2.Verdict.Reason << "\n";
                    if (q2.Verdict.Accepted)
                    {
                        c2.QuotedCost = q2.Cost;
                        c2.Uses = q2.Required;
                        Apply(*scene, LiftTool::kBuildCommand, c2);
                        b1 = p1b;
                        t1 = p1t;
                        b2 = p2b;
                        t2 = p2t;
                        dir1 = baseDir;
                        right1 = baseRight;
                        builtSideTow = true;
                        break;
                    }
                    Apply(*scene, C::kUndo, C::ObjectCommand{ id1 });
                }
            }
            EXPECT_TRUE(builtSideTow) << "second rope tow beside existing tow must be accepted";

            // Warmup & Shot 1: both bottom stations + both parallel lines clearly in frame.
            const glm::vec2 sMid2 = 0.5f * (b1 + b2);
            const glm::vec2 lMid2 = 0.5f * (0.5f * (b1 + b2) + 0.5f * (t1 + t2));
            const glm::vec3 stationMid(sMid2.x, groundAt(sMid2), sMid2.y);
            const glm::vec3 lineMid(lMid2.x, groundAt(lMid2), lMid2.y);
            const glm::vec3 towEye = stationMid - glm::vec3(dir1.x, 0.0f, dir1.y) * 34.0f + glm::vec3(0, 22, 0);
            const glm::vec3 towTarget = glm::mix(stationMid, lineMid, 0.30f) + glm::vec3(0, 1.5f, 0);
            captureShot("0_warmup.png", towEye, towTarget, kInitialWarmupFrames);
            captureShot("1_side_by_side_tow.png", towEye, towTarget, 24);

            // 2. Owner's T-bar #20 into the trees (exact place of 12.png), BEFORE and AFTER.
            const glm::vec2 tbDir = glm::normalize(tbTop - tbBot);
            const auto* tbarDef = content->Find("kestrel.lift.t_bar");
            ASSERT_NE(tbarDef, nullptr);
            const auto tbarGeom = LiftLine::GeometryOf(*tbarDef);
            ASSERT_TRUE(tbarGeom.has_value());
            const f32 tbarHalf = static_cast<f32>(tbarGeom->CorridorHalfWidth);

            // Remove any trail attached to T-bar #20 (e.g. Record 21) so T-bar #20 can be demolished cleanly.
            if (const auto* net0 = PisteNetwork::Find(*scene))
            {
                std::vector<u64> attachedTrails;
                for (const auto& [nid, node] : net0->GetNodes())
                {
                    if (node.ConstructionObject != oldTbarId)
                        continue;
                    for (const auto& [pid, piste] : net0->GetPistes())
                    {
                        bool touches = false;
                        for (const PisteNetwork::Id sid : piste.Segments)
                        {
                            if (const auto it = net0->GetGraph().Segments.find(sid);
                                it != net0->GetGraph().Segments.end() && (it->second.From == nid || it->second.To == nid))
                            {
                                touches = true;
                                break;
                            }
                        }
                        if (!touches)
                            continue;
                        for (const auto& rec : site->Records)
                        {
                            if (rec.Present && rec.Kind == C::Kind::Trail && rec.Trail.Piste == pid)
                            {
                                if (std::ranges::find(attachedTrails, rec.Id) == attachedTrails.end())
                                    attachedTrails.push_back(rec.Id);
                            }
                        }
                    }
                }
                for (const u64 tid : attachedTrails)
                {
                    std::cout << "[OwnerSaveShot] Removing attached trail #" << tid << " before demolishing T-bar #" << oldTbarId << "\n";
                    (void)Submit(*scene, C::kClose, C::ObjectCommand{ tid });
                    scene->OnUpdateRuntime(Timestep{ 0.0f });
                    Apply(*scene, C::kDemolish, C::ObjectCommand{ tid });
                }
            }
            (void)Submit(*scene, C::kClose, C::ObjectCommand{ oldTbarId });
            scene->OnUpdateRuntime(Timestep{ 0.0f });
            Apply(*scene, C::kDemolish, C::ObjectCommand{ oldTbarId });
            const glm::vec3 tbBot3(tbBot.x, groundAt(tbBot), tbBot.y);
            const glm::vec3 tbMid3(0.5f * (tbBot.x + tbTop.x), groundAt(0.5f * (tbBot + tbTop)), 0.5f * (tbBot.y + tbTop.y));
            const glm::vec3 tbEye = tbBot3 - glm::vec3(tbDir.x, 0.0f, tbDir.y) * 42.0f + glm::vec3(0, 44, 0);
            const glm::vec3 tbTarget = glm::mix(tbBot3, tbMid3, 0.55f);
            captureShot("2a_tbar_trees_before.png", tbEye, tbTarget, 40);

            // Rebuild the exact same T-bar: now clears trees along its line and charges for them.
            const std::array tbLine{ tbBot, tbTop };
            auto tbarCmd = C::ShapeAt(C::Kind::Lift, ContentRef::FromId("kestrel.lift.t_bar"), 0, tbLine, tbarHalf);
            const auto tbarQuote = C::QuotePlacement(*scene, tbarCmd);
            ASSERT_TRUE(tbarQuote.Verdict.Accepted) << tbarQuote.Verdict.Reason;
            EXPECT_GT(tbarQuote.Clearing, 0) << "T-bar into trees must charge for cleared forest";
            EXPECT_GT(tbarQuote.ClearedArea, 0.0);
            tbarCmd.QuotedCost = tbarQuote.Cost;
            tbarCmd.Uses = tbarQuote.Required;
            std::cout << "[OwnerSaveShot] T-bar #20 rebuilt into trees: cost=" << tbarQuote.Cost
                      << " clearing=" << tbarQuote.Clearing << " area=" << tbarQuote.ClearedArea << "\n";
            Apply(*scene, LiftTool::kBuildCommand, tbarCmd);
            const u64 tbarRecordId = site->Records.Last().Id;
            captureShot("2b_tbar_trees_after.png", tbEye, tbTarget, 44);

            // 3. Connect nearest existing piste to the rebuilt T-bar #20's bottom station (exact place of 13.png).
            const auto* net = PisteNetwork::Find(*scene);
            ASSERT_NE(net, nullptr);
            PisteNetwork::Id tbarBottomNode = 0;
            for (const auto& [nid, node] : net->GetNodes())
            {
                if (node.ConstructionObject == tbarRecordId && node.Kind == PisteNetwork::NodeKind::LiftStation)
                {
                    const glm::vec2 np(node.Position.X / 100.0f, node.Position.Z / 100.0f);
                    if (glm::distance(np, tbBot) < 2.0f)
                        tbarBottomNode = nid;
                }
            }
            ASSERT_NE(tbarBottomNode, 0u);
            // Find the closest point along any existing open piste corridor to tbBot.
            glm::vec2 bestHit = tbBot;
            f32 bestDist = 1e9f;
            for (const auto& rec : site->Records)
            {
                if (!rec.Present || rec.Kind != C::Kind::Trail || !rec.Trail.Piste || rec.Shape.Points.Num() < 2)
                    continue;
                for (i32 i = 0; i + 1 < rec.Shape.Points.Num(); ++i)
                {
                    const glm::vec2 a = rec.Shape.Points[i];
                    const glm::vec2 b = rec.Shape.Points[i + 1];
                    const glm::vec2 ab = b - a;
                    const f32 len2 = glm::dot(ab, ab);
                    if (len2 < 1.0f)
                        continue;
                    const f32 t = std::clamp(glm::dot(tbBot - a, ab) / len2, 0.15f, 0.85f);
                    const glm::vec2 p = a + ab * t;
                    const f32 d = glm::distance(p, tbBot);
                    if (d > 12.0f && d < bestDist)
                    {
                        bestDist = d;
                        bestHit = p;
                    }
                }
            }
            glm::vec3 pisteHit(bestHit.x, groundAt(bestHit), bestHit.y);
            const PisteNetwork::Id snapId = PisteNetwork::SnapTrailPoint(*scene, pisteHit);
            ASSERT_NE(snapId, 0u) << "must snap to existing piste corridor";
            PisteNetwork::TrailCommand link;
            link.Work = ContentRef::FromId("kestrel.work.trail");
            link.Advertised = ContentRef::FromId("kestrel.piste_rule.eu_red");
            link.Flags = PisteNetwork::kSmoothTrail | PisteNetwork::kChooseRating;
            link.From = snapId;
            link.To = tbarBottomNode;
            link.Count = 2;
            link.Points[0] = { static_cast<i32>(std::lround(pisteHit.x * 100.0f)), static_cast<i32>(std::lround(pisteHit.z * 100.0f)) };
            link.Points[1] = { static_cast<i32>(std::lround(tbBot.x * 100.0f)), static_cast<i32>(std::lround(tbBot.y * 100.0f)) };
            link.WidthsCm[0] = 1200;
            link.WidthsCm[1] = 1200;
            std::ranges::copy(std::string_view("T-bar Link"), link.Name.begin());
            const auto fit = PisteNetwork::FitTrail(*scene, link);
            std::cout << "[OwnerSaveShot] Piste link dist=" << bestDist << "m accepted=" << fit.Quote.Verdict.Accepted
                      << " reason=" << fit.Quote.Verdict.Reason << "\n";
            EXPECT_TRUE(fit.Quote.Verdict.Accepted) << fit.Quote.Verdict.Reason;
            if (fit.Quote.Verdict.Accepted)
            {
                Apply(*scene, PisteNetwork::kBuildTrail, fit.Sketch);
                Apply(*scene, C::kOpen, C::ObjectCommand{ site->Records.Last().Id });
            }
            const glm::vec2 linkMid2 = 0.5f * (bestHit + tbBot);
            const glm::vec3 linkMid(linkMid2.x, groundAt(linkMid2), linkMid2.y);
            captureShot("3_piste_to_tbar.png",
                        linkMid - glm::vec3(tbDir.x, 0.0f, tbDir.y) * 44.0f + glm::vec3(0, 38, 0),
                        linkMid, 36);

            // 4. Hut turned 45 degrees on a slope beside Lift #1's busy station, opened with guests.
            for (const auto& rec : site->Records)
            {
                if (rec.Present && rec.Kind == C::Kind::Building &&
                    (rec.Definition.ToView() == "kestrel.building.hut" || rec.Definition.ToView() == "kestrel.building.restaurant"))
                {
                    (void)Submit(*scene, C::kClose, C::ObjectCommand{ rec.Id });
                }
            }
            scene->OnUpdateRuntime(Timestep{ 0.0f });
            const f32 heading45 = static_cast<f32>(std::numbers::pi_v<f64> / 4.0);
            glm::vec2 hutPos = hb;
            bool builtHut = false;
            for (const TowSpec& refTow : { towSpecs[0], TowSpec{ 0, hb, ht } })
            {
                const glm::vec2 rdir = glm::normalize(refTow.Top - refTow.Bottom);
                const glm::vec2 rright(-rdir.y, rdir.x);
                for (const f32 dy : { 4.0f, -4.0f, 12.0f, -12.0f, 20.0f, 0.0f })
                {
                    for (const f32 dx : { -18.0f, 18.0f, -24.0f, 24.0f, -30.0f, 30.0f })
                    {
                        const glm::vec2 cand = refTow.Bottom + rright * dx + rdir * dy;
                        auto cmd = C::BuildingAt(ContentRef::FromId("kestrel.building.hut"), 0, cand.x, cand.y, heading45);
                        const auto q = C::QuotePlacement(*scene, cmd);
                        if (q.Verdict.Accepted && q.Earthworks > 0)
                        {
                            hutPos = cand;
                            cmd.QuotedCost = q.Cost;
                            cmd.Uses = q.Required;
                            Apply(*scene, C::kPlace, cmd);
                            const u64 hutId = site->Records.Last().Id;
                            Apply(*scene, C::kOpen, C::ObjectCommand{ hutId });
                            C::DrawBuildings(*scene);
                            std::cout << "[OwnerSaveShot] Rotated 45deg hut placed at (" << cand.x << "," << cand.y
                                      << ") earthworks=" << q.Earthworks << "\n";
                            builtHut = true;
                            break;
                        }
                    }
                    if (builtHut)
                        break;
                }
                if (builtHut)
                    break;
            }
            EXPECT_TRUE(builtHut) << "45-degree rotated hut must place on slope";
            // Advance in 60s steps until guests are near the hut (or 30 min max).
            for (int step = 0; step < 30; ++step)
            {
                ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, clock.State.Now + 60, 0));
                u32 nearHut = 0;
                if (const auto* g = Guests::Find(*scene))
                {
                    for (const auto& guest : g->Present)
                    {
                        if (guest.Act == Guests::Activity::Resting || guest.Act == Guests::Activity::Walking)
                            ++nearHut;
                    }
                }
                if (nearHut >= 3 && step >= 3)
                    break;
            }
            const glm::vec3 hut3(hutPos.x, groundAt(hutPos), hutPos.y);
            captureShot("4_hut_45deg_guests.png", hut3 + glm::vec3(15.0f, 11.0f, 17.0f), hut3 + glm::vec3(0.0f, 1.5f, 0.0f), 60);

            // 5. A ticket office turned by 75 degrees, with a coachload that came there twenty seconds ago.
            const f32 turned = glm::radians(75.0f);
            const glm::vec2 front(std::sin(turned), std::cos(turned)), across(std::cos(turned), -std::sin(turned));
            const glm::vec2 stop = glm::vec2(static_cast<f32>(Arrival::Places::kStop.X), static_cast<f32>(Arrival::Places::kStop.Z)) * 0.01f;
            bool builtOffice = false;
            for (f32 away = 25.0f; away < 160.0f && !builtOffice; away += 9.0f)
            {
                for (i32 direction = 0; direction < 16 && !builtOffice; ++direction)
                {
                    const f32 angle = static_cast<f32>(direction) * std::numbers::pi_v<f32> / 8.0f;
                    const glm::vec2 at = stop + away * glm::vec2(std::sin(angle), std::cos(angle));
                    auto cmd = C::BuildingAt(ContentRef::FromId(Arrival::kTicketOffice), 0, at.x, at.y, turned);
                    const auto q = C::QuotePlacement(*scene, cmd);
                    if (!q.Verdict.Accepted)
                        continue;
                    cmd.QuotedCost = q.Cost;
                    cmd.Uses = q.Required;
                    Apply(*scene, C::kPlace, cmd);
                    Apply(*scene, C::kOpen, C::ObjectCommand{ site->Records.Last().Id });
                    builtOffice = true;
                }
            }
            ASSERT_TRUE(builtOffice) << "no room for a turned ticket office round the coach stop";
            const auto& office = site->Records.Last();
            auto& guests = Guests::Ensure(*scene);
            for (u32 i = 0; i < 14; ++i)
            {
                Guests::Guest guest;
                guest.Id = Lifts::kGuestRiderBit | (900'001 + i);
                guest.Act = Guests::Activity::Waiting;
                guest.About = Guests::Errand::Paying;
                guest.Where = Arrival::Pack(Arrival::DoorOf(office));
                guest.Since = clock.State.Now - 20;
                guest.WakeAt = guest.Since + Arrival::Tuning::kPaySeconds;
                guests.Present.Add(guest);
            }
            ++guests.Revision;
            C::DrawBuildings(*scene);
            const glm::vec3 office3 = office.Center;
            const glm::vec2 inFront = 13.0f * front + 9.0f * across, line = 4.0f * front;
            captureShot("5_ticket_office_75deg_line.png", office3 + glm::vec3(inFront.x, 5.0f, inFront.y), office3 + glm::vec3(line.x, -0.5f, line.y), 60);

            BuildPreview::Hide(*scene);
            BuildPreview::ClearCache(*scene);
        }
    } // namespace
} // namespace Kestrel::Tests
