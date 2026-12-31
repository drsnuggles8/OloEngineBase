// OLO_TEST_LAYER: unit

// The frame trace and the speed tour (#2281): what a row calls the clock's state, and that the tour
// shows every state as often as the others.

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"
#include "KestrelVisualCapture.h"

#include "Kestrel/Playtest/FrameTrace.h"
#include "Kestrel/Presentation/WinterLook.h"
#include "Kestrel/Simulation/KestrelWorld.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Renderer/Debug/GPUPassTimerPool.h"
#include "OloEngine/Renderer/Frustum.h"
#include "OloEngine/Renderer/Shadow/CascadeLayout.h"
#include "OloEngine/Renderer/Shadow/FoliageShadowInvalidation.h"
#include "OloEngine/Renderer/Shadow/ShadowPassBrackets.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/SceneTransition.h"
#include "OloEngine/Terrain/TerrainData.h"

#include <glm/gtc/matrix_transform.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <iostream>
#include <limits>
#include <map>
#include <string>
#include <tuple>
#include <vector>

namespace Kestrel::Tests
{
    TEST(KestrelFrameTrace, APauseCarriesTheSpeedItCameFrom)
    {
        KestrelClockComponent clock;
        clock.Pacing.Speed = Clock::kWatchSpeed;
        EXPECT_EQ(SpeedState(clock), "watch");
        clock.Pacing.Speed = 0;
        clock.Pacing.LastRunningSpeed = Clock::kWatchSpeed;
        EXPECT_EQ(SpeedState(clock), "paused from watch");
        clock.Pacing.LastRunningSpeed = 1;
        EXPECT_EQ(SpeedState(clock), "paused from " + std::to_string(clock.Speed1Rate) + " a second");
        clock.Pacing.Speed = 3;
        EXPECT_EQ(SpeedState(clock), std::to_string(clock.Speed3Rate) + " a second");
        clock.Pacing.Advancing = true;
        EXPECT_EQ(SpeedState(clock), "advance");
    }

    TEST(KestrelFrameTrace, ASlowSecondIsOneThatIsSlowThroughout)
    {
        const auto second = [](SlowSeconds& watch, f32 ms)
        {
            std::optional<bool> done;
            for (u32 i = 0; i < 2'000 && !done; ++i)
                done = watch.Add(ms);
            return done;
        };
        SlowSeconds watch;
        EXPECT_EQ(second(watch, 18.0f), false);
        EXPECT_EQ(second(watch, 66.0f), true) << "15 frames a second";
        EXPECT_EQ(second(watch, 30.0f), false);
        // One long frame, a load, is none.
        EXPECT_EQ(watch.Add(4'000.0f), false);
        // Nor is a hitch among fast frames.
        std::optional<bool> done = watch.Add(300.0f);
        while (!done)
            done = watch.Add(16.0f);
        EXPECT_EQ(done, false);
        EXPECT_EQ(watch.Add(0.0f), std::nullopt);
        EXPECT_EQ(watch.Add(-1.0f), std::nullopt);
    }

    TEST(KestrelFrameTrace, AStretchSaysWhatWasOpenAndWhereTheTimeWent)
    {
        SlowStretch stretch;
        stretch.Seconds = 2.0;
        stretch.Frames = 40;
        stretch.Asked = 30; // the fast ones between them have no share in what the slow ones took
        stretch.States = { { "paused from watch", 2.0 } };
        stretch.Doings = { { "tool=piste overlay=Slope", 2.0 } };
        stretch.Steps = 120.0f;
        stretch.StepsMs = 1'440.0f;
        stretch.Scopes = { { "Scene::UpdateScripts", 1'350.0f }, { "Small", 3.0f } };
        const std::string text = stretch.Text();
        for (const char* part : { "20 frames a second", "30 of 40 frames", "paused from watch", "4.0 steps a frame of 12.0 ms", "tool=piste overlay=Slope", "Scene::UpdateScripts=45.0" })
            EXPECT_NE(text.find(part), std::string::npos) << part << " in: " << text;
        stretch.Doings.clear();
        EXPECT_NE(stretch.Text().find("open: unknown"), std::string::npos);
    }

    TEST(KestrelFrameTrace, ALongStretchSaysHowLongEachStateLasted)
    {
        SlowStretch stretch;
        stretch.Seconds = 58.0;
        stretch.Frames = 1'000;
        stretch.States = { { "10 a second", 41.0 }, { "paused from 10 a second", 17.0 } };
        stretch.Doings = { { "a", 1.0 }, { "b", 2.0 }, { "c", 3.0 }, { "d", 4.0 }, { "e", 48.0 } };
        const std::string text = stretch.Text();
        EXPECT_NE(text.find("10 a second 41 s, paused from 10 a second 17 s"), std::string::npos) << text;
        EXPECT_NE(text.find("open: e 48 s, d 4 s, c 3 s, b 2 s, others;"), std::string::npos) << text;
    }

    TEST(KestrelFrameTrace, ASlowSecondIsSharedOutByWhatItsFramesDid)
    {
        SlowFrames slow;
        const auto frame = [&slow](f32 ms, const char* state, const char* open)
        {
            if (ms > SlowSeconds::kSlowMs)
                slow.Saw(ms, state, open);
            return slow.Ended(ms);
        };
        // Two seconds of 50 ms a frame; the last frame of each is another state and tool.
        for (u32 i = 1; i <= 40; ++i)
        {
            const bool last = i % 20 == 0;
            EXPECT_EQ(frame(50.0f, last ? "paused" : "watch", last ? "piste" : "none"), last) << i;
        }
        // One with fast frames in it, which nobody asks what they did.
        for (u32 i = 1; i <= 10; ++i)
        {
            EXPECT_FALSE(frame(20.0f, "", ""));
            EXPECT_EQ(frame(80.0f, "watch", "none"), i == 10) << i;
        }
        slow.Close();
        ASSERT_EQ(slow.Count(), 1u);
        const SlowStretch& stretch = slow.Longest()[0];
        EXPECT_NEAR(stretch.Seconds, 3.0, 1e-3);
        EXPECT_EQ(stretch.Frames, 60u);
        EXPECT_EQ(stretch.Asked, 50u);
        ASSERT_EQ(stretch.States.size(), 2u);
        EXPECT_NEAR(stretch.States.at("watch"), 2.9, 1e-3);
        EXPECT_NEAR(stretch.States.at("paused"), 0.1, 1e-3);
        ASSERT_EQ(stretch.Doings.size(), 2u);
        EXPECT_NEAR(stretch.Doings.at("none"), 2.9, 1e-3);
        EXPECT_NEAR(stretch.Doings.at("piste"), 0.1, 1e-3);
    }

    TEST(KestrelFrameTrace, AMinimizedGameIsNoPlayAndNotSlow)
    {
        constexpr f32 hour = 3'600'000.0f;
        EXPECT_FLOAT_EQ(PlayedMs(16.0f), 16.0f);
        EXPECT_FLOAT_EQ(PlayedMs(hour), kLongestPlayedMs);
        EXPECT_FLOAT_EQ(PlayedMs(-1.0f), 0.0f);
        EXPECT_FLOAT_EQ(PlayedMs(std::numeric_limits<f32>::quiet_NaN()), 0.0f);

        SlowFrames slow;
        // Enough frames before it for a second that counts.
        for (u32 i = 0; i < 10; ++i)
            EXPECT_FALSE(slow.Ended(16.0f));
        EXPECT_FALSE(slow.Ended(hour));
        slow.Close();
        EXPECT_EQ(slow.Count(), 0u);
        for (u32 i = 1; i <= 20; ++i)
            EXPECT_EQ(slow.Ended(50.0f), i == 20) << i;
        slow.Close();
        ASSERT_EQ(slow.Count(), 1u);
        EXPECT_NEAR(slow.Longest()[0].At, 1.16, 1e-3) << "the hour counts as a second";
    }

    TEST(KestrelFrameTrace, TheReportKeepsTheLongestStretchesAndCountsAll)
    {
        SlowFrames slow;
        f64 total = 0.0;
        constexpr u32 count = static_cast<u32>(SlowFrames::kMost) + 10;
        for (u32 i = 0; i < count; ++i)
        {
            SlowStretch stretch;
            // The shortest are neither the first nor the last to come.
            stretch.Seconds = 1.0 + static_cast<f64>((i + 5) % count);
            stretch.At = static_cast<f64>(i);
            total += stretch.Seconds;
            slow.Keep(stretch);
        }
        EXPECT_EQ(slow.Count(), count);
        EXPECT_DOUBLE_EQ(slow.Seconds(), total);
        ASSERT_EQ(slow.Longest().size(), SlowFrames::kMost);
        for (sizet i = 0; i < slow.Longest().size(); ++i)
        {
            EXPECT_GT(slow.Longest()[i].Seconds, 10.0);
            if (i > 0)
            {
                EXPECT_GT(slow.Longest()[i].At, slow.Longest()[i - 1].At) << "in the order they came";
            }
        }
    }

    TEST(KestrelFrameTrace, TheTourShowsEveryStateTwiceInEveryPicture)
    {
        // Speed, the running speed before a pause, distance, weather.
        std::map<std::tuple<u32, u32, bool, bool>, u32> shown;
        u32 running = 0;
        bool snowed = false;
        // Whatever the numbers of the speeds stand for: one of 10 and one of 60 a second.
        KestrelClockComponent clock;
        clock.Speed1Rate = 10;
        clock.Speed2Rate = 30;
        clock.Speed3Rate = 60;
        for (const auto& leg : SpeedTour::Plan(clock))
        {
            if (leg.Speed != 0)
                running = leg.Speed;
            ++shown[{ leg.Speed, running, leg.Far, leg.Snowfall }];
            EXPECT_TRUE(leg.Snowfall || !snowed) << "the day is only ever moved on";
            snowed = leg.Snowfall;
        }
        EXPECT_EQ(shown.size(), 24u) << "watch, 10 and 60 a second and a pause of each; near and far; with and without snowfall";
        EXPECT_FALSE(shown.contains({ 2, 2, false, false })) << "30 a second is not in it";
        for (const auto& [state, times] : shown)
            EXPECT_EQ(times, 2u);
    }

    TEST(KestrelFrameTrace, ShadowCacheSummaryShowsRebuildsAndReasonsWithoutCommas)
    {
        OloEngine::CascadeShadowCache::Stats stats;
        EXPECT_EQ(FormatShadowCache(stats), "off");

        stats.CachedCascades = 3;
        stats.Rebuilt = 2;
        stats.Restored = 1;
        stats.Reused = 0;
        stats.Held = 0;
        stats.TexelsRestored = 16'777'216;
        stats.RebuiltMask = (1u << 1) | (1u << 3);
        stats.RebuildReason[1] = "cascade moved (sun, camera cell or settings)";
        stats.RebuildReason[3] = "static foliage changed";

        const std::string line = FormatShadowCache(stats);
        EXPECT_EQ(line.find(','), std::string::npos) << "CSV column must contain no comma: " << line;
        EXPECT_NE(line.find("2/3 rest=1 reuse=0 hold=0 tx_rest=16777216"), std::string::npos) << line;
        EXPECT_NE(line.find("why=c1:cascade moved (sun  camera cell or settings)|c3:static foliage changed"), std::string::npos)
            << line;
    }

    TEST(KestrelFrameTrace, SlowStretchSummarisesShadowCacheRebuildsAndReasons)
    {
        SlowFrames slow;
        OloEngine::CascadeShadowCache::Stats steady;
        steady.CachedCascades = 3;
        steady.Restored = 3;

        OloEngine::CascadeShadowCache::Stats rebuilt;
        rebuilt.CachedCascades = 3;
        rebuilt.Rebuilt = 2;
        rebuilt.Restored = 1;
        rebuilt.RebuiltMask = (1u << 1) | (1u << 2);
        rebuilt.RebuildReason[1] = "cascade moved (sun, camera cell or settings)";
        rebuilt.RebuildReason[2] = "static foliage changed";

        for (u32 i = 1; i <= 20; ++i)
        {
            slow.Saw(50.0f, "10 a second", "none");
            slow.SawShadowCache(i % 2 == 0 ? rebuilt : steady);
            EXPECT_EQ(slow.Ended(50.0f), i == 20);
        }
        slow.Close();
        ASSERT_EQ(slow.Count(), 1u);
        const std::string text = slow.Longest()[0].Text();
        EXPECT_NE(text.find("shadow cache: 1.0/3 rebuilt a frame ("), std::string::npos) << text;
        EXPECT_NE(text.find("cascade moved (sun, camera cell or settings) 10"), std::string::npos) << text;
        EXPECT_NE(text.find("static foliage changed 10"), std::string::npos) << text;
    }

    TEST(KestrelFrameTrace, ShadowBracketsProvidePerCascadeNamesAtDepthThree)
    {
        EXPECT_GE(OloEngine::GPUPassTimerPool::kMaxSubPassDepth, 3u);
        EXPECT_STREQ(OloEngine::ShadowBrackets::CsmCascadeName(0), "Cascade0");
        EXPECT_STREQ(OloEngine::ShadowBrackets::CsmCascadeName(1), "Cascade1");
        EXPECT_STREQ(OloEngine::ShadowBrackets::CsmCascadeName(2), "Cascade2");
        EXPECT_STREQ(OloEngine::ShadowBrackets::CsmCascadeName(3), "Cascade3");
        EXPECT_STREQ(OloEngine::ShadowBrackets::CsmCascadeName(9), "CascadeN");
    }

    TEST(KestrelFrameTrace, StillCascadeReusesLiveLayerWholeOnlyWhenNothingChanges)
    {
        namespace CSC = OloEngine::CascadeShadowCache;
        CSC::StillCascadeInputs still;
        still.PreviouslyValid = true;
        still.ConsecutiveFrame = true;
        still.ResourcesUnchanged = true;
        still.MatrixUnchanged = true;
        still.OriginUnchanged = true;
        still.ProgramsUnchanged = true;
        still.NoStaticEdits = true;
        still.MeshesUnchanged = true;
        still.NoMovingFamilies = true;
        still.FoliageUnchanged = true;
        still.NotForced = true;

        EXPECT_TRUE(CSC::CanReuseStillCascade(still));
        // Even with LiveDirty=true (foliage drew last frame), a still frame reuses without CacheCopy.
        EXPECT_EQ(CSC::Decide({ .Invalid = false, .LiveDirty = true, .HoldThisFrame = false, .Still = true }),
                  CSC::Action::Reuse);
        // Unpausing (Still=false) immediately restores the static cache under last frame's moving foliage.
        EXPECT_EQ(CSC::Decide({ .Invalid = false, .LiveDirty = true, .HoldThisFrame = false, .Still = false }),
                  CSC::Action::Restore);
        // Invalid always wins over Still.
        EXPECT_EQ(CSC::Decide({ .Invalid = true, .LiveDirty = true, .HoldThisFrame = false, .Still = true }),
                  CSC::Action::Rebuild);

        // Dropping any single condition prevents still reuse.
        auto without = [still](auto member)
        {
            CSC::StillCascadeInputs copy = still;
            copy.*member = false;
            return CSC::CanReuseStillCascade(copy);
        };
        EXPECT_FALSE(without(&CSC::StillCascadeInputs::PreviouslyValid));
        EXPECT_FALSE(without(&CSC::StillCascadeInputs::ConsecutiveFrame));
        EXPECT_FALSE(without(&CSC::StillCascadeInputs::ResourcesUnchanged));
        EXPECT_FALSE(without(&CSC::StillCascadeInputs::MatrixUnchanged));
        EXPECT_FALSE(without(&CSC::StillCascadeInputs::OriginUnchanged));
        EXPECT_FALSE(without(&CSC::StillCascadeInputs::ProgramsUnchanged));
        EXPECT_FALSE(without(&CSC::StillCascadeInputs::NoStaticEdits));
        EXPECT_FALSE(without(&CSC::StillCascadeInputs::MeshesUnchanged));
        EXPECT_FALSE(without(&CSC::StillCascadeInputs::NoMovingFamilies));
        EXPECT_FALSE(without(&CSC::StillCascadeInputs::FoliageUnchanged));
        EXPECT_FALSE(without(&CSC::StillCascadeInputs::NotForced));
    }

    TEST(KestrelFrameTrace, CascadeShadowDetailSelectsCoarserMeshOrImpostorOnlyBelowOneTexelError)
    {
        namespace FSI = OloEngine::FoliageShadowInvalidation;
        // 25 m spruce: middle error = 0.375 m, impostor error = 1.25 m.
        EXPECT_EQ(FSI::SelectCascadeShadowDetail(0.05f, 25.0f, true, true), FSI::CascadeShadowDetail::Full);
        EXPECT_EQ(FSI::SelectCascadeShadowDetail(0.30f, 25.0f, true, true), FSI::CascadeShadowDetail::Full);
        EXPECT_EQ(FSI::SelectCascadeShadowDetail(0.50f, 25.0f, true, true), FSI::CascadeShadowDetail::MiddleOnly);
        // Without a middle mesh, never drops to impostor while impostor error >= 1 texel.
        EXPECT_EQ(FSI::SelectCascadeShadowDetail(1.00f, 25.0f, false, true), FSI::CascadeShadowDetail::Full);
        EXPECT_EQ(FSI::SelectCascadeShadowDetail(1.30f, 25.0f, false, true), FSI::CascadeShadowDetail::CardsOnly);
        // 9 m young spruce: impostor error = 0.45 m < 1.0 m cascade 3 texel.
        EXPECT_EQ(FSI::SelectCascadeShadowDetail(1.00f, 9.0f, false, true), FSI::CascadeShadowDetail::CardsOnly);
        // Without an impostor, stays on middle mesh even at coarse texels.
        EXPECT_EQ(FSI::SelectCascadeShadowDetail(2.00f, 9.0f, true, false), FSI::CascadeShadowDetail::MiddleOnly);
        // Zero/invalid texel size always keeps full detail.
        EXPECT_EQ(FSI::SelectCascadeShadowDetail(0.0f, 25.0f, true, true), FSI::CascadeShadowDetail::Full);
    }

    TEST(KestrelFrameTrace, VisibleCascadeCullRejectsBehindCameraAndKeepsOffscreenShadowCaster)
    {
        const glm::vec3 eye(0.0f, 50.0f, 0.0f);
        const glm::mat4 camView = glm::lookAt(eye, eye + glm::vec3(0.0f, 0.0f, -100.0f), glm::vec3(0.0f, 1.0f, 0.0f));
        const glm::mat4 camProj = glm::perspective(glm::radians(45.0f), 16.0f / 9.0f, 0.5f, 5000.0f);
        // Low sun shining from (+X, +Y, +Z) toward (-X, -Y, -Z).
        const glm::vec3 lightDir = glm::normalize(glm::vec3(-0.85f, -0.35f, -0.40f));
        const glm::mat4 lightView = glm::lookAt(eye - lightDir * 1000.0f, eye, glm::vec3(0.0f, 1.0f, 0.0f));
        const glm::mat4 lightProj = glm::ortho(-300.0f, 300.0f, -300.0f, 300.0f, 500.0f, 1500.0f);
        const glm::mat4 lightVP = lightProj * lightView;

        const glm::mat4 cullVP =
            OloEngine::CascadeLayout::BuildVisibleCascadeCullVP(lightVP, camView, camProj, 0.5f, 120.0f, 4096u, 24.0f);
        const OloEngine::Frustum fullFrustum(lightVP);
        const OloEngine::Frustum tightFrustum(cullVP);
        const OloEngine::Frustum camFrustum(camProj * camView);

        // 1. A tree behind the camera (+Z) whose shadow falls even further behind (+Z/-X):
        //    present in the untightened full-sphere cascade, culled by visible-slice culling.
        const OloEngine::BoundingBox behindTree(glm::vec3(-5.0f, 30.0f, 95.0f), glm::vec3(5.0f, 55.0f, 105.0f));
        EXPECT_TRUE(fullFrustum.IsBoxVisible(behindTree.Min, behindTree.Max));
        EXPECT_FALSE(tightFrustum.IsBoxVisible(behindTree.Min, behindTree.Max));

        // 2. A tree OUTSIDE the camera's view frustum, upstream toward the sun from a visible
        //    receiver at (0, 40, -60): its shadow falls into the visible slice, so it MUST be kept.
        const glm::vec3 visibleReceiver(0.0f, 40.0f, -60.0f);
        const glm::vec3 offscreenCasterCenter = visibleReceiver - lightDir * 100.0f;
        const OloEngine::BoundingBox offscreenTree(offscreenCasterCenter - glm::vec3(3.0f, 0.0f, 3.0f),
                                                   offscreenCasterCenter + glm::vec3(3.0f, 25.0f, 3.0f));
        EXPECT_FALSE(camFrustum.IsBoxVisible(offscreenTree.Min, offscreenTree.Max))
            << "test setup: tree must sit outside camera frustum";
        EXPECT_TRUE(tightFrustum.IsBoxVisible(offscreenTree.Min, offscreenTree.Max))
            << "a tree outside the view whose shadow falls into the visible slice must be kept";
    }

    // Visual A/B evidence test (#2091): renders KestrelStart near view at the forest edge with a
    // low sun and a turning camera, savings OFF vs ON, and writes the pair + 10x difference PNGs
    // to OloEditor/assets/tests/visual/. Run via card.sh with OLO_KESTREL_SHADOW_SAVINGS_VISUAL=vulkan.
    TEST(KestrelFrameTrace, ShadowSavingsMatchBaselineVisually)
    {
        using namespace OloEngine;
        const auto mode = Env::Get("OLO_KESTREL_SHADOW_SAVINGS_VISUAL");
        if (!mode || (*mode != "vulkan" && *mode != "gl"))
            GTEST_SKIP() << "Set OLO_KESTREL_SHADOW_SAVINGS_VISUAL=vulkan|gl to run the GPU visual A/B";

        const bool vulkan = (*mode == "vulkan");
        constexpr u32 kW = 1280;
        constexpr u32 kH = 720;

        VisualCaptureDevice device;
        ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KestrelShadowSavings", kW, kH));

        auto scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets" / "Scenes" / "KestrelStart.olo"));

        std::vector<Entity> canvases;
        for (const auto entity : scene->GetAllEntitiesWith<UICanvasComponent>())
            canvases.emplace_back(entity, scene.get());
        for (Entity canvas : canvases)
            canvas.RemoveComponent<UICanvasComponent>();

        scene->SetIs3DModeEnabled(true);
        scene->OnViewportResize(kW, kH);
        Renderer3D::OnWindowResize(kW, kH);
        SceneTransition::ApplySceneRenderSettings(*scene);
        scene->PinGameContent();
        scene->PrepareNewGameWorld({ .Seed = std::nullopt, .Data = World::MidwinterStart() });
        scene->OnRuntimeStart();
        struct StopOnExit
        {
            Ref<Scene>& Target;
            ~StopOnExit()
            {
                FoliageShadowInvalidation::SetShadowSavingsOverride(-1);
                Target->OnRuntimeStop();
            }
        } guard{ scene };

        auto* clock = Clock::Find(*scene);
        ASSERT_NE(clock, nullptr);
        clock->StepBudgetMicroseconds = 0;
        clock->Pacing.Speed = 0;

        const auto tick = [&](u32 frames, f32 dt = 1.0f / 60.0f)
        {
            for (u32 i = 0; i < frames; ++i)
                scene->OnUpdateRuntime(Timestep{ dt });
        };

        // Low afternoon sun (~15:00) casting long tree shadows across the forest edge.
        const u64 lowSunTime = Clock::Now(*scene) + 7u * 3600u;
        ASSERT_TRUE(scene->GetGameState().Commands.Submit(*scene, Clock::kAdvanceToCommand, AdvanceToCommand{ lowSunTime, 0, 0 }).Accepted);
        for (u32 i = 0; i < 20'000 && Clock::Now(*scene) < lowSunTime; ++i)
            tick(1);
        tick(64, 0.25f);

        const auto terrains = scene->GetAllEntitiesWith<TransformComponent, TerrainComponent, FoliageComponent>();
        ASSERT_NE(terrains.begin(), terrains.end());
        const auto massif = *terrains.begin();
        const auto groundAt = [&](glm::vec2 xz) -> f32
        {
            const auto& terrain = terrains.get<TerrainComponent>(massif);
            if (!terrain.m_TerrainData)
                return 150.0f;
            const glm::vec3 origin = scene->RebasedToAbsolute(terrains.get<TransformComponent>(massif).Translation);
            const glm::vec2 at = (xz - glm::vec2(origin.x, origin.z)) / glm::vec2(terrain.m_WorldSizeX, terrain.m_WorldSizeZ);
            return origin.y + terrain.m_TerrainData->GetHeightAt(at.x, at.y) * terrain.m_HeightScale;
        };

        Entity camera = scene->GetPrimaryCameraEntity();
        ASSERT_TRUE(camera);
        const glm::vec2 forestEdge{ 341.0f, -1791.0f };
        const auto look = [&](f32 yaw, f32 distance, f32 pitch)
        {
            const glm::vec3 target(forestEdge.x, groundAt(forestEdge) + 2.0f, forestEdge.y);
            const glm::vec3 offset(std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch));
            auto& transform = camera.GetComponent<TransformComponent>();
            transform.Translation = scene->AbsoluteToRebased(target + distance * offset);
            transform.SetRotationEuler({ -pitch, yaw, 0.0f });
        };

        // Warm up terrain, foliage, and auto-exposure before A/B capture.
        look(0.0f, 180.0f, 0.55f);
        scene->SetRenderingEnabled(true);
        for (u32 i = 0; i < 8; ++i)
            device.Frame([&]
                         { Kestrel::WinterLook::Present(*scene, 1.0f / 60.0f); tick(1); });

        const auto outDir = ProjectDirectory().parent_path() / "assets" / "tests" / "visual";
        std::filesystem::create_directories(outDir);

        auto renderArm = [&](bool savingsOn, const char* tag) -> std::vector<std::vector<u8>>
        {
            FoliageShadowInvalidation::SetShadowSavingsOverride(savingsOn ? 1 : 0);
            Renderer3D::ResetFrameSequences();
            std::vector<std::vector<u8>> frames;
            const std::array<std::pair<const char*, f32>, 3> poses{ {
                { "Near", 0.0f },
                { "Turned", 0.65f },
                { "Paused", 0.65f },
            } };
            for (const auto& [name, yaw] : poses)
            {
                look(yaw, 180.0f, 0.55f);
                // Render 2 frames at each pose so Paused exercises still-cascade reuse on frame 2.
                for (u32 f = 0; f < 2; ++f)
                    device.Frame([&]
                                 { Kestrel::WinterLook::Present(*scene, 1.0f / 60.0f); tick(1); });
                frames.push_back(CaptureUIComposite(outDir / std::format("ShadowSavings_{}_{}.png", name, tag), kW, kH));
            }
            return frames;
        };

        const auto offFrames = renderArm(false, "Off");
        const auto onFrames = renderArm(true, "On");
        ASSERT_EQ(offFrames.size(), onFrames.size());

        const std::array<const char*, 3> names{ "Near", "Turned", "Paused" };
        for (sizet idx = 0; idx < names.size(); ++idx)
        {
            const auto& a = offFrames[idx];
            const auto& b = onFrames[idx];
            ASSERT_EQ(a.size(), static_cast<sizet>(kW) * kH * 4);
            ASSERT_EQ(b.size(), a.size());
            std::vector<u8> diff(a.size(), 255u);
            u32 maxDelta = 0;
            u64 sumDelta = 0;
            u64 gt2 = 0;
            for (sizet i = 0; i < a.size(); i += 4)
            {
                u32 pxMax = 0;
                for (sizet c = 0; c < 3; ++c)
                {
                    const u32 d = static_cast<u32>(std::abs(static_cast<int>(a[i + c]) - static_cast<int>(b[i + c])));
                    pxMax = std::max(pxMax, d);
                    sumDelta += d;
                    diff[i + c] = static_cast<u8>(std::min<u32>(d * 10u, 255u));
                }
                maxDelta = std::max(maxDelta, pxMax);
                if (pxMax > 2u)
                    ++gt2;
            }
            const f64 meanDelta = static_cast<f64>(sumDelta) / (static_cast<f64>(kW) * kH * 3.0);
            const auto diffPath = outDir / std::format("ShadowSavings_{}_Diff10x.png", names[idx]);
            EXPECT_NE(stbi_write_png(diffPath.string().c_str(), static_cast<int>(kW), static_cast<int>(kH), 4, diff.data(),
                                     static_cast<int>(kW * 4)),
                      0);
            std::cout << std::format("[ShadowSavings] {} {}: maxDelta={} meanDelta={:.4f} differing(>2)={}\n", *mode,
                                     names[idx], maxDelta, meanDelta, gt2);
            EXPECT_LE(maxDelta, 4u) << names[idx] << " differed visually";
            EXPECT_LT(meanDelta, 0.05) << names[idx] << " mean difference too high";
        }
    }
} // namespace Kestrel::Tests
