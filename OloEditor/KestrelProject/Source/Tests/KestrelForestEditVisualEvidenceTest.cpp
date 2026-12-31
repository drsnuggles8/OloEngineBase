// OLO_TEST_LAYER: L6
//
// GPU timing and visual parity evidence for incremental forest & terrain edits (#2233):
// loads KestrelStart at 1920x1080 on Vulkan or OpenGL (gated by OLO_KESTREL_FOREST_EDIT_VISUAL=vulkan|gl),
// waits for the forest to settle (with the start-valley access road already crossing the terrain edge),
// then places: ticket office, rope tow, longer lift, piste, restaurant, undo, and removal — once
// incrementally and once with the pre-#2233 full-rebuild control lever. Records the longest wall-clock
// frame (waiting for the GPU) of the next 120 frames for every step, prints both columns, and captures
// Near and Strategy PNGs of incremental vs full rebuild with pixel-difference stats.
#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"
#include "KestrelVisualCapture.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Presentation/WinterLook.h"
#include "Kestrel/Simulation/FirstDescentLab.h"
#include "Kestrel/Simulation/KestrelWorld.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Core/PerformanceProfiler.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Renderer/QualityTiering.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/SceneTransition.h"
#include "OloEngine/Terrain/Foliage/FoliageRenderer.h"
#include "OloEngine/Terrain/Foliage/ForestCanopy.h"
#include "OloEngine/Terrain/TerrainChunkManager.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <format>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace Kestrel::Tests
{
    namespace
    {
        using namespace OloEngine;

        struct ScopedForceFullRebuild
        {
            explicit ScopedForceFullRebuild(bool force)
            {
                ForestCanopy::SetForceFullRebuildForTesting(force);
                TerrainChunkManager::SetForceFullRebuildForTesting(force);
            }
            ~ScopedForceFullRebuild()
            {
                ForestCanopy::SetForceFullRebuildForTesting(false);
                TerrainChunkManager::SetForceFullRebuildForTesting(false);
            }
        };

        struct StepMeasurement
        {
            std::string Name;
            f64 CommandAndTickMs = 0.0;
            f64 FirstFrameMs = 0.0;
            f64 MaxFrameMs = 0.0;
            f64 CombinedFirstMs = 0.0; // CommandAndTickMs + FirstFrameMs
            u32 SettleFrames = 0;
            u64 ClearingEditsDelta = 0;
        };

        struct DiffStats
        {
            u64 TotalPixels = 0;
            u64 DifferOver8 = 0;
            u32 MaxChannelDiff = 0;
            f64 MeanChannelDiff = 0.0;
        };

        DiffStats CompareImages(const std::vector<u8>& a, const std::vector<u8>& b)
        {
            DiffStats stats;
            if (a.size() != b.size() || a.empty())
                return stats;
            stats.TotalPixels = a.size() / 4;
            u64 sumDiff = 0;
            for (sizet i = 0; i < a.size(); i += 4)
            {
                u32 maxC = 0;
                for (sizet c = 0; c < 3; ++c)
                {
                    const u32 d = static_cast<u32>(std::abs(static_cast<int>(a[i + c]) - static_cast<int>(b[i + c])));
                    maxC = std::max(maxC, d);
                    sumDiff += d;
                }
                stats.MaxChannelDiff = std::max(stats.MaxChannelDiff, maxC);
                if (maxC > 8)
                    ++stats.DifferOver8;
            }
            stats.MeanChannelDiff = static_cast<f64>(sumDiff) / static_cast<f64>(stats.TotalPixels * 3);
            return stats;
        }

        // Place a building near kBase on the clear side away from FirstDescent::kRun.
        Construction::PlacementCommand PlaceBuildingNearBase(const Scene& scene, std::string_view building)
        {
            const auto definition = ContentRef::FromId(building);
            const glm::vec2 base = FirstDescent::Metres(FirstDescent::kBase);
            std::string reason;
            for (const f32 z : { 35.0f, 50.0f, 65.0f, 20.0f, -20.0f, 80.0f })
            {
                for (const f32 x : { 35.0f, 55.0f, 75.0f, 95.0f, 115.0f, -80.0f, -100.0f })
                {
                    auto cmd = Construction::BuildingAt(definition, 0, base.x + x, base.y + z);
                    const auto quote = Construction::QuotePlacement(scene, cmd);
                    if (!quote.Verdict.Accepted)
                    {
                        reason = quote.Verdict.Reason;
                        continue;
                    }
                    cmd.QuotedCost = quote.Cost;
                    cmd.Uses = quote.Required;
                    return cmd;
                }
            }
            throw std::runtime_error(std::format("no ground near kBase for {}: {}", building, reason));
        }

        // Find a valid longer lift (T-bar, else single chair, else longer rope tow) near the valley slope.
        std::optional<Construction::PlacementCommand> FindLongerLift(const Scene& scene)
        {
            struct Candidate
            {
                std::string_view Type;
                f32 HalfWidth;
                f32 Length;
            };
            constexpr std::array<Candidate, 3> kCandidates{ {
                { "kestrel.lift.t_bar", 3.0f, 380.0f },
                { "kestrel.lift.single_chair", 3.0f, 450.0f },
                { "kestrel.lift.rope_tow", 2.0f, 240.0f },
            } };
            const glm::vec2 base = FirstDescent::Metres(FirstDescent::kBase);
            const glm::vec2 top = FirstDescent::Metres(FirstDescent::kTowTop);
            const glm::vec2 up = glm::normalize(top - base);
            const glm::vec2 right(up.y, -up.x);
            for (const auto& c : kCandidates)
            {
                for (f32 offset = 120.0f; offset <= 420.0f; offset += 25.0f)
                {
                    for (const f32 sign : { 1.0f, -1.0f })
                    {
                        const glm::vec2 p0 = base + sign * offset * right;
                        const glm::vec2 p1 = p0 + c.Length * up;
                        const std::array line{ p0, p1 };
                        auto cmd = Construction::ShapeAt(Construction::Kind::Lift, ContentRef::FromId(c.Type), 0, line, c.HalfWidth);
                        const auto quote = Construction::QuotePlacement(scene, cmd);
                        if (quote.Verdict.Accepted)
                        {
                            cmd.QuotedCost = quote.Cost;
                            cmd.Uses = quote.Required;
                            return cmd;
                        }
                    }
                }
            }
            return std::nullopt;
        }

        struct RunResult
        {
            std::vector<StepMeasurement> Steps;
            std::vector<u8> NearPixels;
            std::vector<u8> StrategyPixels;
            std::vector<u8> PostEditBeforePixels; // frame right before Longer lift
            u64 PostEditBeforeFrame = 0;
            std::array<std::vector<u8>, 4> PostEditPixels; // frames 1, 2, 5, 30 after Longer lift
            std::array<u64, 4> PostEditFrameNumbers{};     // renderer frame numbers for frames 1, 2, 5, 30
            std::vector<u8> PostEditSettledPixels;         // settled frame after Longer lift
        };

        void RunScenario(VisualCaptureDevice& device, const std::filesystem::path& directory,
                         std::string_view backend, bool forceFullControl, RunResult& out)
        {
            ScopedForceFullRebuild control(forceFullControl);
            const std::string tag = forceFullControl ? "Full" : "Incremental";

            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets" / "Scenes" / "KestrelStart.olo"));
            for (const auto entity : scene->GetAllEntitiesWith<ScriptComponent>())
                scene->GetAllEntitiesWith<ScriptComponent>().get<ScriptComponent>(entity).ClassName.clear();
            std::vector<Entity> canvases;
            for (const auto entity : scene->GetAllEntitiesWith<UICanvasComponent>())
                canvases.emplace_back(entity, scene.get());
            for (Entity canvas : canvases)
                canvas.RemoveComponent<UICanvasComponent>();

            scene->SetIs3DModeEnabled(true);
            scene->OnViewportResize(kCaptureWidth, kCaptureHeight);
            Renderer3D::OnWindowResize(kCaptureWidth, kCaptureHeight);
            SceneTransition::ApplySceneRenderSettings(*scene);
            scene->PinGameContent();
            auto startData = World::MidwinterStart();
            startData["opening_capital_minor"] = 50'000'000; // generous capital so every building/lift quotes cleanly
            scene->PrepareNewGameWorld({ .Seed = 1, .Data = startData });
            scene->OnRuntimeStart();
            struct StopRuntimeOnExit
            {
                Ref<Scene>& Target;
                ~StopRuntimeOnExit()
                {
                    Target->OnRuntimeStop();
                }
            } stopRuntime{ scene };

            auto* clock = Clock::Find(*scene);
            ASSERT_NE(clock, nullptr);
            clock->StepBudgetMicroseconds = 0;
            clock->Pacing.Speed = 0;

            const auto tick = [&](f32 dt = 1.0f / 60.0f)
            { scene->OnUpdateRuntime(Timestep{ dt }); };

            PerformanceProfiler profiler;
            ScopedHeadlessProfiler bindProfiler(profiler);
            f64 lastCpuFrameMs = 0.0;
            f64 lastGpuWaitMs = 0.0;

            const auto renderOneFrameMs = [&](f32 dt = 1.0f / 60.0f) -> f64
            {
                scene->SetRenderingEnabled(true);
                const auto t0 = std::chrono::steady_clock::now();
                device.Frame([&]
                             {
                                 WinterLook::Present(*scene, dt);
                                 tick(dt); });
                const auto t1 = std::chrono::steady_clock::now();
                RenderCommand::WaitForDeviceIdle();
                const auto t2 = std::chrono::steady_clock::now();
                scene->SetRenderingEnabled(false);
                profiler.EndFrame();
                lastCpuFrameMs = std::chrono::duration<f64, std::milli>(t1 - t0).count();
                lastGpuWaitMs = std::chrono::duration<f64, std::milli>(t2 - t1).count();
                return std::chrono::duration<f64, std::milli>(t2 - t0).count();
            };

            const auto dumpScopes = [&](std::string_view label, f64 totalMs)
            {
                std::vector<std::pair<std::string, f32>> entries;
                for (const auto& [k, v] : profiler.GetPreviousFrameData())
                    if (v.Time >= 0.4f)
                        entries.emplace_back(k, v.Time);
                std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b)
                          { return a.second > b.second; });
                std::cout << std::format("[FrameProfile:{}:{}] {}: total={:.2f} ms (cpu+submit={:.2f}, gpuWait={:.2f})",
                                         backend, tag, label, totalMs, lastCpuFrameMs, lastGpuWaitMs);
                for (const auto& [k, ms] : entries)
                    std::cout << std::format(" | {}={:.2f}", k, ms);
                std::cout << "\n";
            };

            const auto apply = [&](std::string_view command, const auto& payload)
            {
                const auto receipt = scene->GetGameState().Commands.Submit(*scene, command, payload);
                ASSERT_TRUE(receipt.Accepted) << command << ": " << receipt.Reason;
                tick();
                const auto outcome = scene->GetGameState().Commands.GetOutcome(receipt.Id);
                ASSERT_EQ(outcome.Status, GameCommandStatus::Applied) << command << ": " << outcome.Reason;
            };

            // Advance to noon (12:00) so daylight pictures are bright and clear.
            constexpr u64 kNoonSecond = 12 * 3600;
            if (Clock::Now(*scene) < kNoonSecond)
            {
                ASSERT_NO_FATAL_FAILURE(apply(Clock::kAdvanceToCommand, AdvanceToCommand{ kNoonSecond, 0, 0 }));
                for (u32 i = 0; i < 20'000 && Clock::Now(*scene) < kNoonSecond; ++i)
                    tick();
                ASSERT_EQ(Clock::Now(*scene), kNoonSecond);
            }
            for (u32 i = 0; i < 64; ++i)
                tick(0.25f); // let the sun catch up to noon

            SceneTransition::ApplyQualityTier(GetPresetSettings(QualityPreset::High));
            auto& post = Renderer3D::GetPostProcessSettings();
            post.AutoExposureEnabled = false;
            post.BloomEnabled = false;

            Entity terrain = *scene->TryGetEntityWithUUID(OloEngine::UUID(FirstDescent::kParcel));
            ASSERT_TRUE(terrain.HasComponent<TerrainComponent>());
            ASSERT_TRUE(terrain.HasComponent<FoliageComponent>());
            Entity camera = scene->GetPrimaryCameraEntity();
            ASSERT_TRUE(camera);

            const auto groundAt = [&](glm::vec2 xz) -> f32
            {
                const auto& surface = terrain.GetComponent<TerrainComponent>();
                if (!surface.m_TerrainData)
                    return FirstDescent::kOverlook.y - 100.0f;
                const glm::vec3 origin = scene->RebasedToAbsolute(terrain.GetComponent<TransformComponent>().Translation);
                const glm::vec2 at = (xz - glm::vec2(origin.x, origin.z)) / glm::vec2(surface.m_WorldSizeX, surface.m_WorldSizeZ);
                return origin.y + surface.m_TerrainData->GetHeightAt(at.x, at.y) * surface.m_HeightScale;
            };
            const auto lookAt = [&](glm::vec2 focus, f32 distance, f32 pitch = 0.65f)
            {
                const glm::vec3 target(focus.x, groundAt(focus) + 4.0f, focus.y);
                auto& transform = camera.GetComponent<TransformComponent>();
                transform.Translation = scene->AbsoluteToRebased(target + distance * glm::vec3(0.0f, std::sin(pitch), std::cos(pitch)));
                transform.SetRotationEuler({ -pitch, 0.0f, 0.0f });
            };

            const glm::vec2 base = FirstDescent::Metres(FirstDescent::kBase);
            lookAt(base, 260.0f, 0.60f);

            // Settle initial forest, canopy, and horizon tiles before measuring any edit.
            const auto isSettled = [&]() -> bool
            {
                const auto& foliage = terrain.GetComponent<FoliageComponent>();
                return foliage.m_Renderer && foliage.m_Renderer->GetTotalInstanceCount() > 0 &&
                       !foliage.m_Renderer->IsRebuilding() && !foliage.m_Renderer->NeedsCanopyResync() &&
                       !foliage.m_Renderer->GetCanopy().IsEmpty();
            };
            bool initialSettled = false;
            const auto warmupDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            for (u32 i = 0; i < 600 && std::chrono::steady_clock::now() < warmupDeadline; ++i)
            {
                (void)renderOneFrameMs();
                if (i >= 15 && isSettled())
                {
                    initialSettled = true;
                    break;
                }
            }
            ASSERT_TRUE(initialSettled) << "initial forest/canopy did not settle within bounded wait";
            for (u32 i = 0; i < 10; ++i)
                (void)renderOneFrameMs();
            if (!forceFullControl)
                dumpScopes("OrdinaryFrame", renderOneFrameMs());

            // Verify KestrelStart already has the access road clearing crossing the terrain edge.
            const auto& surface = terrain.GetComponent<TerrainComponent>();
            ASSERT_TRUE(surface.m_TerrainData);
            const glm::vec3 dims(surface.m_WorldSizeX, surface.m_WorldSizeZ, surface.m_HeightScale);
            ASSERT_TRUE(ForestCanopy::ClearingReachesHorizon(surface.m_TerrainData->GetForestClearings(), dims))
                << "KestrelStart must have an existing exterior clearing (valley road) crossing the terrain edge";

            auto measureStep = [&](std::string_view name, auto&& action, bool capturePostEdit = false)
            {
                const auto& foliage = terrain.GetComponent<FoliageComponent>();
                const u64 editsBefore = foliage.m_Renderer ? foliage.m_Renderer->GetClearingEditCount() : 0;
                OLO_CORE_INFO("[ForestEditEvidence:{}:{}] === Step: {} ===", backend, tag, name);
                if (capturePostEdit && !forceFullControl)
                {
                    out.PostEditBeforeFrame = Renderer3D::GetFrameGraphDeclarationStats().Frames;
                    out.PostEditBeforePixels = CaptureUIComposite(
                        directory / std::format("KestrelForestEdit_{}_PostEdit_Before_{}.png", backend, tag));
                }

                // Measure synchronous command submit + applying tick.
                profiler.EndFrame();
                const auto cmdStart = std::chrono::steady_clock::now();
                action();
                const auto cmdEnd = std::chrono::steady_clock::now();
                profiler.EndFrame();
                const f64 cmdMs = std::chrono::duration<f64, std::milli>(cmdEnd - cmdStart).count();
                if (!forceFullControl)
                {
                    lastCpuFrameMs = cmdMs;
                    lastGpuWaitMs = 0.0;
                    dumpScopes(std::format("{} (cmdTick)", name), cmdMs);
                }

                // Render at least 120 frames and continue until foliage rebuild + canopy settle (bounded).
                std::vector<f64> times;
                times.reserve(180);
                bool settled = false;
                u32 settleFrames = 0;
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
                constexpr std::array<u32, 4> kPostEditFrames = { 0u, 1u, 4u, 29u }; // frames 1, 2, 5, 30
                for (u32 f = 0; f < 600 && std::chrono::steady_clock::now() < deadline; ++f)
                {
                    const f64 ms = renderOneFrameMs();
                    if (!forceFullControl && (f <= 1 || ms >= 48.0))
                        dumpScopes(std::format("{} (f{})", name, f), ms);
                    times.push_back(ms);
                    if (capturePostEdit && !forceFullControl)
                    {
                        for (sizet idx = 0; idx < kPostEditFrames.size(); ++idx)
                        {
                            if (f == kPostEditFrames[idx])
                            {
                                out.PostEditFrameNumbers[idx] = Renderer3D::GetFrameGraphDeclarationStats().Frames;
                                out.PostEditPixels[idx] = CaptureUIComposite(
                                    directory / std::format("KestrelForestEdit_{}_PostEdit_f{}_{}.png", backend, f + 1u, tag));
                            }
                        }
                    }
                    if (!settled && isSettled())
                    {
                        settled = true;
                        settleFrames = f + 1;
                    }
                    if (settled && f + 1 >= 120)
                        break;
                }
                ASSERT_TRUE(settled) << "step '" << name << "' did not settle (IsRebuilding/canopy) within bounded wait";
                if (capturePostEdit)
                {
                    out.PostEditSettledPixels = CaptureUIComposite(
                        directory / std::format("KestrelForestEdit_{}_PostEdit_Settled_{}.png", backend, tag));
                }
                const f64 firstMs = times.front();
                const f64 maxFrameMs = *std::max_element(times.begin(), times.end());
                const u64 editsAfter = foliage.m_Renderer ? foliage.m_Renderer->GetClearingEditCount() : 0;
                out.Steps.push_back(StepMeasurement{ std::string(name), cmdMs, firstMs, maxFrameMs, cmdMs + firstMs, settleFrames,
                                                     editsAfter - editsBefore });
            };

            u64 ticketOfficeId = 0;
            u64 towId = 0;
            u64 restaurantId = 0;

            // 1. Ticket office
            measureStep("Ticket office", [&]
                        {
                ASSERT_NO_FATAL_FAILURE(apply(Construction::kPlace, PlaceBuildingNearBase(*scene, "kestrel.building.ticket_office")));
                ticketOfficeId = Construction::Find(*scene)->Records.Last().Id; });

            // 2. Rope tow
            measureStep("Rope tow", [&]
                        {
                ASSERT_NO_FATAL_FAILURE(apply(LiftTool::kBuildCommand, FirstDescent::Tow(*scene)));
                towId = Construction::Find(*scene)->Records.Last().Id; });

            // 3. Longer lift (aim camera at the lift corridor and capture before + frames 1, 2, 5, 30)
            const auto longerLift = FindLongerLift(*scene);
            ASSERT_TRUE(longerLift.has_value()) << "could not find a valid longer lift placement on KestrelStart";
            if (longerLift->PointCount >= 2u)
            {
                const glm::vec2 liftMid = 0.5f * (longerLift->Points[0] + longerLift->Points[longerLift->PointCount - 1u]);
                lookAt(liftMid, 220.0f, 0.55f);
                for (u32 i = 0; i < 4; ++i)
                    (void)renderOneFrameMs();
            }
            measureStep("Longer lift", [&]
                        { ASSERT_NO_FATAL_FAILURE(apply(LiftTool::kBuildCommand, *longerLift)); }, /*capturePostEdit=*/true);
            lookAt(base, 260.0f, 0.60f);
            for (u32 i = 0; i < 2; ++i)
                (void)renderOneFrameMs();

            // 4. Piste
            const auto builtTow = LiftTool::FindBuilt(*scene, towId);
            ASSERT_TRUE(builtTow.has_value());
            measureStep("Piste", [&]
                        { ASSERT_NO_FATAL_FAILURE(apply(PisteNetwork::kBuildTrail, FirstDescent::Run(*scene, *builtTow))); });

            // 5. Restaurant
            measureStep("Restaurant", [&]
                        {
                ASSERT_NO_FATAL_FAILURE(apply(Construction::kPlace, PlaceBuildingNearBase(*scene, "kestrel.building.restaurant")));
                restaurantId = Construction::Find(*scene)->Records.Last().Id; });

            // 6. Undo (restaurant)
            measureStep("Undo", [&]
                        { ASSERT_NO_FATAL_FAILURE(apply(Construction::kUndo, Construction::ObjectCommand{ restaurantId })); });

            // 7. Removal (open the ticket office first, then demolish it)
            ASSERT_NO_FATAL_FAILURE(apply(Construction::kTest, Construction::ObjectCommand{ ticketOfficeId }));
            const u64 readyAt = Clock::Now(*scene) + Construction::Find(*scene)->TestDurationSeconds;
            ASSERT_NO_FATAL_FAILURE(apply(Clock::kAdvanceToCommand, AdvanceToCommand{ readyAt, 0, 0 }));
            for (u32 i = 0; i < 10'000 && Clock::Now(*scene) < readyAt; ++i)
                tick();
            ASSERT_NO_FATAL_FAILURE(apply(Construction::kOpen, Construction::ObjectCommand{ ticketOfficeId }));
            // Settle the clock-advance sky keyframe before timing demolition itself.
            for (u32 i = 0; i < 4; ++i)
                (void)renderOneFrameMs();
            measureStep("Removal", [&]
                        { ASSERT_NO_FATAL_FAILURE(apply(Construction::kDemolish, Construction::ObjectCommand{ ticketOfficeId })); });

            // Capture Near view (close-up of tow + piste + forest edge)
            const glm::vec2 nearFocus = 0.5f * (base + FirstDescent::Metres(FirstDescent::kTowTop));
            lookAt(nearFocus, 140.0f, 0.52f);
            for (u32 i = 0; i < 12; ++i)
                (void)renderOneFrameMs();
            out.NearPixels = CaptureUIComposite(directory / std::format("KestrelForestEdit_{}_Near_{}.png", backend, tag));
            ASSERT_FALSE(out.NearPixels.empty());

            // Capture Strategy view (high overlook showing central valley + horizon)
            lookAt(nearFocus, 1400.0f, 0.72f);
            for (u32 i = 0; i < 12; ++i)
                (void)renderOneFrameMs();
            out.StrategyPixels = CaptureUIComposite(directory / std::format("KestrelForestEdit_{}_Strategy_{}.png", backend, tag));
            ASSERT_FALSE(out.StrategyPixels.empty());
        }
    } // namespace

    TEST(KestrelForestEditVisualEvidence, IncrementalVsFullRebuildOnKestrelStart)
    {
        const std::optional<std::string> requested = OloEngine::Env::Get("OLO_KESTREL_FOREST_EDIT_VISUAL");
        if (!requested || requested->empty())
            GTEST_SKIP() << "set OLO_KESTREL_FOREST_EDIT_VISUAL=vulkan or gl to run GPU evidence";

        ASSERT_TRUE(*requested == "vulkan" || *requested == "gl")
            << "OLO_KESTREL_FOREST_EDIT_VISUAL must be 'vulkan' or 'gl', got '" << *requested << "'";
        const bool vulkan = (*requested == "vulkan");
        const std::string backend = vulkan ? "Vulkan" : "OpenGL";
        u32 incrementalRuns = 1;
        if (const auto runsEnv = OloEngine::Env::Get("OLO_KESTREL_FOREST_EDIT_RUNS"); runsEnv && !runsEnv->empty())
            incrementalRuns = static_cast<u32>(std::clamp(std::stoi(*runsEnv), 1, 5));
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
        ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL forest edit evidence", kCaptureWidth, kCaptureHeight));

        const std::filesystem::path directory = editorRoot / "assets" / "tests" / "visual";
        std::filesystem::create_directories(directory);

        std::vector<RunResult> incrementalAll(incrementalRuns);
        for (u32 r = 0; r < incrementalRuns; ++r)
        {
            OLO_CORE_INFO("[ForestEditEvidence:{}] === Incremental run {}/{} ===", backend, r + 1u, incrementalRuns);
            ASSERT_NO_FATAL_FAILURE(RunScenario(device, directory, backend, /*forceFullControl=*/false, incrementalAll[r]));
        }
        const RunResult& incremental = incrementalAll.back();
        if (OloEngine::Env::IsTruthy("OLO_KESTREL_FOREST_EDIT_PROFILE_ONLY"))
            return;
        RunResult fullControl;
        ASSERT_NO_FATAL_FAILURE(RunScenario(device, directory, backend, /*forceFullControl=*/true, fullControl));

        ASSERT_EQ(incremental.Steps.size(), fullControl.Steps.size());
        std::cout << "\n=== KestrelForestEditVisualEvidence (" << backend << ", 1920x1080, noon, " << incrementalRuns << " run(s)) ===\n";
        std::cout << "| Step | Inc cmd+tick (ms) | Inc max frame (ms) | Inc cmd+1st (ms) | Inc worst-of-" << incrementalRuns
                  << " max (ms) | Control cmd+tick (ms) | Control max frame (ms) | Control cmd+1st (ms) | Local edits |\n";
        std::cout << "|---|---:|---:|---:|---:|---:|---:|---:|---:|\n";
        for (sizet i = 0; i < incremental.Steps.size(); ++i)
        {
            const auto& inc = incremental.Steps[i];
            const auto& ctl = fullControl.Steps[i];
            f64 worstMax = 0.0;
            for (const auto& run : incrementalAll)
                worstMax = std::max(worstMax, run.Steps[i].MaxFrameMs);
            std::cout << std::format("| {} | {:.2f} | {:.2f} | {:.2f} | {:.2f} | {:.2f} | {:.2f} | {:.2f} | {} |\n",
                                     inc.Name, inc.CommandAndTickMs, inc.MaxFrameMs, inc.CombinedFirstMs, worstMax,
                                     ctl.CommandAndTickMs, ctl.MaxFrameMs, ctl.CombinedFirstMs, inc.ClearingEditsDelta);
        }
        if (incrementalRuns > 1)
        {
            std::cout << "\nPer-run Incremental longest frame (ms) (" << backend << "):\n";
            for (sizet i = 0; i < incremental.Steps.size(); ++i)
            {
                std::cout << "  " << incremental.Steps[i].Name << ":";
                for (u32 r = 0; r < incrementalRuns; ++r)
                    std::cout << std::format(" r{}={:.2f} (cmd+1st={:.2f})", r + 1u,
                                             incrementalAll[r].Steps[i].MaxFrameMs, incrementalAll[r].Steps[i].CombinedFirstMs);
                std::cout << "\n";
            }
        }

        const DiffStats nearDiff = CompareImages(incremental.NearPixels, fullControl.NearPixels);
        const DiffStats stratDiff = CompareImages(incremental.StrategyPixels, fullControl.StrategyPixels);
        std::cout << std::format("\nPixel diff Near ({}): mean={:.3f}, max={}, >8={}/{} ({:.4f}%)\n",
                                 backend, nearDiff.MeanChannelDiff, nearDiff.MaxChannelDiff,
                                 nearDiff.DifferOver8, nearDiff.TotalPixels,
                                 100.0 * static_cast<f64>(nearDiff.DifferOver8) / static_cast<f64>(std::max<u64>(nearDiff.TotalPixels, 1)));
        std::cout << std::format("Pixel diff Strategy ({}): mean={:.3f}, max={}, >8={}/{} ({:.4f}%)\n",
                                 backend, stratDiff.MeanChannelDiff, stratDiff.MaxChannelDiff,
                                 stratDiff.DifferOver8, stratDiff.TotalPixels,
                                 100.0 * static_cast<f64>(stratDiff.DifferOver8) / static_cast<f64>(std::max<u64>(stratDiff.TotalPixels, 1)));

        const DiffStats beforeVsF1 = CompareImages(incremental.PostEditBeforePixels, incremental.PostEditPixels[0]);
        std::cout << std::format("Post-edit Longer lift Before (rendererFrame={}) vs frame 1 (rendererFrame={}) ({}): mean={:.3f}, max={}, >8={}/{} ({:.4f}%)\n",
                                 incremental.PostEditBeforeFrame, incremental.PostEditFrameNumbers[0], backend,
                                 beforeVsF1.MeanChannelDiff, beforeVsF1.MaxChannelDiff,
                                 beforeVsF1.DifferOver8, beforeVsF1.TotalPixels,
                                 100.0 * static_cast<f64>(beforeVsF1.DifferOver8) / static_cast<f64>(std::max<u64>(beforeVsF1.TotalPixels, 1)));
        EXPECT_LT(incremental.PostEditBeforeFrame, incremental.PostEditFrameNumbers[0]);
        EXPECT_LT(incremental.PostEditFrameNumbers[0], incremental.PostEditFrameNumbers[1]);
        EXPECT_LT(incremental.PostEditFrameNumbers[1], incremental.PostEditFrameNumbers[2]);
        EXPECT_LT(incremental.PostEditFrameNumbers[2], incremental.PostEditFrameNumbers[3]);
        EXPECT_GT(beforeVsF1.DifferOver8, 0u) << "frame 1 after Longer lift must differ from the frame before the edit";

        constexpr std::array<u32, 4> kPostEditFrameNumbers = { 1u, 2u, 5u, 30u };
        for (sizet k = 0; k < kPostEditFrameNumbers.size(); ++k)
        {
            const DiffStats d = CompareImages(incremental.PostEditPixels[k], fullControl.PostEditSettledPixels);
            std::cout << std::format("Post-edit Longer lift frame {} (rendererFrame={}) vs Full settled ({}): mean={:.3f}, max={}, >8={}/{} ({:.4f}%)\n",
                                     kPostEditFrameNumbers[k], incremental.PostEditFrameNumbers[k], backend,
                                     d.MeanChannelDiff, d.MaxChannelDiff, d.DifferOver8, d.TotalPixels,
                                     100.0 * static_cast<f64>(d.DifferOver8) / static_cast<f64>(std::max<u64>(d.TotalPixels, 1)));
        }
    }

    TEST(KestrelForestEditVisualEvidence, TaaRemovalLeavesNoGhostOnFrames1_2_5)
    {
        const std::optional<std::string> requested = OloEngine::Env::Get("OLO_KESTREL_FOREST_EDIT_VISUAL");
        if (!requested || requested->empty())
            GTEST_SKIP() << "set OLO_KESTREL_FOREST_EDIT_VISUAL=vulkan or gl to run GPU evidence";
        ASSERT_TRUE(*requested == "vulkan" || *requested == "gl")
            << "OLO_KESTREL_FOREST_EDIT_VISUAL must be 'vulkan' or 'gl', got '" << *requested << "'";
        const bool vulkan = (*requested == "vulkan");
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
        ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL forest edit TAA check", kCaptureWidth, kCaptureHeight));
        const std::filesystem::path directory = editorRoot / "assets" / "tests" / "visual";
        std::filesystem::create_directories(directory);

        auto scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets" / "Scenes" / "KestrelStart.olo"));
        for (const auto entity : scene->GetAllEntitiesWith<ScriptComponent>())
            scene->GetAllEntitiesWith<ScriptComponent>().get<ScriptComponent>(entity).ClassName.clear();
        std::vector<Entity> canvases;
        for (const auto entity : scene->GetAllEntitiesWith<UICanvasComponent>())
            canvases.emplace_back(entity, scene.get());
        for (Entity canvas : canvases)
            canvas.RemoveComponent<UICanvasComponent>();

        scene->SetIs3DModeEnabled(true);
        scene->OnViewportResize(kCaptureWidth, kCaptureHeight);
        Renderer3D::OnWindowResize(kCaptureWidth, kCaptureHeight);
        SceneTransition::ApplySceneRenderSettings(*scene);
        scene->PinGameContent();
        auto startData = World::MidwinterStart();
        startData["opening_capital_minor"] = 50'000'000;
        scene->PrepareNewGameWorld({ .Seed = 1, .Data = startData });
        scene->OnRuntimeStart();
        struct StopRuntimeOnExit
        {
            Ref<Scene>& Target;
            ~StopRuntimeOnExit()
            {
                Target->OnRuntimeStop();
            }
        } stopRuntime{ scene };

        auto* clock = Clock::Find(*scene);
        ASSERT_NE(clock, nullptr);
        clock->StepBudgetMicroseconds = 0;
        clock->Pacing.Speed = 0;
        const auto tick = [&](f32 dt = 1.0f / 60.0f)
        { scene->OnUpdateRuntime(Timestep{ dt }); };
        const auto renderOneFrame = [&](f32 dt = 1.0f / 60.0f)
        {
            scene->SetRenderingEnabled(true);
            device.Frame([&]
                         {
                             WinterLook::Present(*scene, dt);
                             tick(dt); });
            RenderCommand::WaitForDeviceIdle();
            scene->SetRenderingEnabled(false);
        };
        const auto apply = [&](std::string_view command, const auto& payload)
        {
            const auto receipt = scene->GetGameState().Commands.Submit(*scene, command, payload);
            ASSERT_TRUE(receipt.Accepted) << command << ": " << receipt.Reason;
            tick();
            const auto outcome = scene->GetGameState().Commands.GetOutcome(receipt.Id);
            ASSERT_EQ(outcome.Status, GameCommandStatus::Applied) << command << ": " << outcome.Reason;
        };

        constexpr u64 kNoonSecond = 12 * 3600;
        if (Clock::Now(*scene) < kNoonSecond)
        {
            ASSERT_NO_FATAL_FAILURE(apply(Clock::kAdvanceToCommand, AdvanceToCommand{ kNoonSecond, 0, 0 }));
            for (u32 i = 0; i < 20'000 && Clock::Now(*scene) < kNoonSecond; ++i)
                tick();
            ASSERT_EQ(Clock::Now(*scene), kNoonSecond);
        }
        for (u32 i = 0; i < 64; ++i)
            tick(0.25f);

        SceneTransition::ApplyQualityTier(GetPresetSettings(QualityPreset::High));
        auto& post = Renderer3D::GetPostProcessSettings();
        post.AutoExposureEnabled = false;
        post.BloomEnabled = false;
        post.TAAEnabled = true;
        post.TAAFeedback = 0.9f;

        Entity terrain = *scene->TryGetEntityWithUUID(OloEngine::UUID(FirstDescent::kParcel));
        Entity camera = scene->GetPrimaryCameraEntity();
        ASSERT_TRUE(terrain && camera);
        const auto& surface = terrain.GetComponent<TerrainComponent>();
        const auto longerLift = FindLongerLift(*scene);
        ASSERT_TRUE(longerLift.has_value() && longerLift->PointCount >= 2u);
        const glm::vec2 liftMid = 0.5f * (longerLift->Points[0] + longerLift->Points[longerLift->PointCount - 1u]);
        const glm::vec3 origin = scene->RebasedToAbsolute(terrain.GetComponent<TransformComponent>().Translation);
        const glm::vec2 at = (liftMid - glm::vec2(origin.x, origin.z)) / glm::vec2(surface.m_WorldSizeX, surface.m_WorldSizeZ);
        const f32 groundY = origin.y + surface.m_TerrainData->GetHeightAt(at.x, at.y) * surface.m_HeightScale;
        const glm::vec3 target(liftMid.x, groundY + 4.0f, liftMid.y);
        auto& camTransform = camera.GetComponent<TransformComponent>();
        camTransform.Translation = scene->AbsoluteToRebased(target + 220.0f * glm::vec3(0.0f, std::sin(0.55f), std::cos(0.55f)));
        camTransform.SetRotationEuler({ -0.55f, 0.0f, 0.0f });

        // Settle forest, canopy, and TAA history before removal.
        for (u32 i = 0; i < 60; ++i)
        {
            renderOneFrame();
            const auto& foliage = terrain.GetComponent<FoliageComponent>();
            if (i >= 20 && foliage.m_Renderer && foliage.m_Renderer->GetTotalInstanceCount() > 0 &&
                !foliage.m_Renderer->IsRebuilding() && !foliage.m_Renderer->NeedsCanopyResync() &&
                !foliage.m_Renderer->GetCanopy().IsEmpty())
                break;
        }
        for (u32 i = 0; i < 10; ++i)
            renderOneFrame();

        const u64 beforeFrame = Renderer3D::GetFrameGraphDeclarationStats().Frames;
        const auto beforePixels = CaptureUIComposite(directory / std::format("KestrelForestEdit_{}_TAA_Before.png", backend));
        ASSERT_FALSE(beforePixels.empty());

        ASSERT_NO_FATAL_FAILURE(apply(LiftTool::kBuildCommand, *longerLift));

        std::array<std::vector<u8>, 3> taaPixels;
        std::array<u64, 3> taaFrames{};
        constexpr std::array<u32, 3> kCaptureFrames = { 0u, 1u, 4u }; // frames 1, 2, 5
        for (u32 f = 0; f < 5; ++f)
        {
            renderOneFrame();
            for (sizet idx = 0; idx < kCaptureFrames.size(); ++idx)
            {
                if (f == kCaptureFrames[idx])
                {
                    taaFrames[idx] = Renderer3D::GetFrameGraphDeclarationStats().Frames;
                    taaPixels[idx] = CaptureUIComposite(directory / std::format("KestrelForestEdit_{}_TAA_f{}.png", backend, f + 1u));
                    ASSERT_FALSE(taaPixels[idx].empty());
                }
            }
        }

        EXPECT_LT(beforeFrame, taaFrames[0]);
        EXPECT_LT(taaFrames[0], taaFrames[1]);
        EXPECT_LT(taaFrames[1], taaFrames[2]);
        const DiffStats beforeVsF1 = CompareImages(beforePixels, taaPixels[0]);
        const DiffStats f1VsF2 = CompareImages(taaPixels[0], taaPixels[1]);
        const DiffStats f1VsF5 = CompareImages(taaPixels[0], taaPixels[2]);
        std::cout << std::format("TAA ({}) Before (rf={}) vs f1 (rf={}): mean={:.3f}, max={}, >8={}/{} ({:.4f}%)\n",
                                 backend, beforeFrame, taaFrames[0], beforeVsF1.MeanChannelDiff, beforeVsF1.MaxChannelDiff,
                                 beforeVsF1.DifferOver8, beforeVsF1.TotalPixels,
                                 100.0 * static_cast<f64>(beforeVsF1.DifferOver8) / static_cast<f64>(std::max<u64>(beforeVsF1.TotalPixels, 1)));
        std::cout << std::format("TAA ({}) f1 (rf={}) vs f2 (rf={}): mean={:.3f}, max={}, >8={}/{} ({:.4f}%)\n",
                                 backend, taaFrames[0], taaFrames[1], f1VsF2.MeanChannelDiff, f1VsF2.MaxChannelDiff,
                                 f1VsF2.DifferOver8, f1VsF2.TotalPixels,
                                 100.0 * static_cast<f64>(f1VsF2.DifferOver8) / static_cast<f64>(std::max<u64>(f1VsF2.TotalPixels, 1)));
        std::cout << std::format("TAA ({}) f1 (rf={}) vs f5 (rf={}): mean={:.3f}, max={}, >8={}/{} ({:.4f}%)\n",
                                 backend, taaFrames[0], taaFrames[2], f1VsF5.MeanChannelDiff, f1VsF5.MaxChannelDiff,
                                 f1VsF5.DifferOver8, f1VsF5.TotalPixels,
                                 100.0 * static_cast<f64>(f1VsF5.DifferOver8) / static_cast<f64>(std::max<u64>(f1VsF5.TotalPixels, 1)));
        EXPECT_GT(beforeVsF1.DifferOver8, 0u) << "TAA frame 1 must show removed trees immediately";
    }
} // namespace Kestrel::Tests
