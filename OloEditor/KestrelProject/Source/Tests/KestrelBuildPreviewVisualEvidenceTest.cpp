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
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Presentation/BuildPreview.h"
#include "Kestrel/Presentation/LiftVisuals.h"
#include "Kestrel/Presentation/WinterLook.h"
#include "Kestrel/Simulation/KestrelWorld.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/SceneTransition.h"

#include <glm/gtc/quaternion.hpp>
#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cmath>
#include <iostream>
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
    } // namespace
} // namespace Kestrel::Tests
