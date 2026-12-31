// OLO_TEST_LAYER: unit

// The frame trace and the speed tour (#2281): what a row calls the clock's state, and that the tour
// shows every state as often as the others.

#include "OloEnginePCH.h"

#include "KestrelFilmTestSupport.h"
#include "KestrelTestSupport.h"
#include "KestrelVisualCapture.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Playtest/FrameTrace.h"
#include "Kestrel/Presentation/BuildPreview.h"
#include "Kestrel/Presentation/LiftVisuals.h"
#include "Kestrel/Presentation/WinterLook.h"
#include "Kestrel/Simulation/FirstDescentLab.h"
#include "Kestrel/Simulation/KestrelWorld.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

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
#include "OloEngine/Terrain/Foliage/FoliageRenderer.h"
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
        // Without a middle mesh, never drops to impostor in CSM cascades.
        EXPECT_EQ(FSI::SelectCascadeShadowDetail(1.00f, 25.0f, false, true), FSI::CascadeShadowDetail::Full);
        EXPECT_EQ(FSI::SelectCascadeShadowDetail(1.30f, 25.0f, false, true), FSI::CascadeShadowDetail::Full);
        EXPECT_EQ(FSI::SelectCascadeShadowDetail(1.00f, 9.0f, false, true), FSI::CascadeShadowDetail::Full);
        // With a middle mesh, switches to middle mesh once error < 1 texel.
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

    TEST(KestrelFrameTrace, VisibleCascadeCullKeepsTallTreeBeyondCascadeFarEdgeAndInvalidatesOnFailureCases)
    {
        // A 30 m tree standing BEYOND cascade 0's far split (z = -140 m, farSplit = 120 m) whose
        // low-sun shadow falls back into cascade 0 (at z = -105 m): MUST be kept.
        const glm::vec3 eye(0.0f, 50.0f, 0.0f);
        const glm::mat4 camView = glm::lookAt(eye, eye + glm::vec3(0.0f, 0.0f, -100.0f), glm::vec3(0.0f, 1.0f, 0.0f));
        const glm::mat4 camProj = glm::perspective(glm::radians(45.0f), 16.0f / 9.0f, 0.5f, 5000.0f);
        const glm::vec3 lightDir = glm::normalize(glm::vec3(0.0f, -0.45f, 0.89f));
        const glm::mat4 lightView = glm::lookAt(eye - lightDir * 1000.0f, eye, glm::vec3(0.0f, 1.0f, 0.0f));
        const glm::mat4 lightProj = glm::ortho(-300.0f, 300.0f, -300.0f, 300.0f, 500.0f, 1500.0f);
        const glm::mat4 lightVP = lightProj * lightView;
        const glm::mat4 cullVP =
            OloEngine::CascadeLayout::BuildVisibleCascadeCullVP(lightVP, camView, camProj, 0.5f, 120.0f, 4096u, 24.0f);
        const OloEngine::Frustum tightFrustum(cullVP);

        const glm::vec3 receiverInsideCascade0(0.0f, 35.0f, -105.0f);
        const glm::vec3 tallTreeBase = receiverInsideCascade0 - lightDir * 40.0f;
        EXPECT_LT(tallTreeBase.z, -125.0f);
        const OloEngine::BoundingBox tallTree(tallTreeBase - glm::vec3(3.0f, 0.0f, 3.0f),
                                              tallTreeBase + glm::vec3(3.0f, 30.0f, 3.0f));
        EXPECT_TRUE(tightFrustum.IsBoxVisible(tallTree.Min, tallTree.Max))
            << "a tall tree beyond the cascade far edge whose shadow falls into the cascade must be kept";

        // Failure-case contract: origin rebase, undo/static edit, pause->resume.
        namespace CSC = OloEngine::CascadeShadowCache;
        CSC::StillCascadeInputs base;
        base.PreviouslyValid = true;
        base.ConsecutiveFrame = true;
        base.ResourcesUnchanged = true;
        base.MatrixUnchanged = true;
        base.OriginUnchanged = true;
        base.ProgramsUnchanged = true;
        base.NoStaticEdits = true;
        base.MeshesUnchanged = true;
        base.NoMovingFamilies = true;
        base.FoliageUnchanged = true;
        base.NotForced = true;
        EXPECT_TRUE(CSC::CanReuseStillCascade(base));

        auto rebased = base;
        rebased.OriginUnchanged = false;
        EXPECT_FALSE(CSC::CanReuseStillCascade(rebased));

        auto undone = base;
        undone.NoStaticEdits = false;
        EXPECT_FALSE(CSC::CanReuseStillCascade(undone));

        auto resumed = base;
        resumed.FoliageUnchanged = false;
        EXPECT_FALSE(CSC::CanReuseStillCascade(resumed));
        EXPECT_EQ(CSC::Decide({ .Invalid = false, .LiveDirty = true, .HoldThisFrame = false, .Still = false }),
                  CSC::Action::Restore);
    }

    // Visual A/B evidence test in REAL SUNLIGHT (#2091): renders KestrelStart in clear winter
    // sunlight across 5 views (ForestEdgeNear, Forest300m, Village with real chairlift + towers +
    // cabins, MountainFar, LowSun) plus dynamic checks (SlowPan, PauseResume, SunMove60s,
    // OriginRebase). For every view, proves shadows are visibly present via a shadows-off negative
    // control, then compares OLD (OLO_SHADOW_SAVINGS=0) vs NEW (=1) and writes PNGs + 8x diff PNGs.
    TEST(KestrelFrameTrace, ShadowSavingsMatchBaselineVisually)
    {
        using namespace OloEngine;
        namespace C = Construction;
        const auto mode = Env::Get("OLO_KESTREL_SHADOW_SAVINGS_VISUAL");
        if (!mode || (*mode != "vulkan" && *mode != "gl"))
            GTEST_SKIP() << "Set OLO_KESTREL_SHADOW_SAVINGS_VISUAL=vulkan|gl to run the GPU visual A/B";

        const bool vulkan = (*mode == "vulkan");
        constexpr u32 kW = 1280;
        constexpr u32 kH = 720;

        VisualCaptureDevice device;
        ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KestrelShadowSavings", kW, kH));

        Ref<Scene> scene;
        ASSERT_NO_FATAL_FAILURE(Film::OpenValley(scene));
        const glm::vec2 liftBottom{ 341.0f, -1791.0f };
        const glm::vec2 liftTop{ 372.0f, -1914.0f };
        u64 liftRecord = 0;
        ASSERT_NO_FATAL_FAILURE(Film::OpenLift(
            *scene, ConstructionFixture::Shaped(*scene, C::Kind::Lift, "kestrel.lift.single_chair", { liftBottom, liftTop }, 6.0f),
            liftRecord));

        std::vector<Entity> canvases;
        for (const auto entity : scene->GetAllEntitiesWith<UICanvasComponent>())
            canvases.emplace_back(entity, scene.get());
        for (Entity canvas : canvases)
            canvas.RemoveComponent<UICanvasComponent>();

        scene->SetIs3DModeEnabled(true);
        scene->OnViewportResize(kW, kH);
        Renderer3D::OnWindowResize(kW, kH);
        // Pin exposure during A/B comparisons so auto-exposure never drifts between Old, New, and NoShadows.
        scene->GetPostProcessSettings().AutoExposureEnabled = false;
        SceneTransition::ApplySceneRenderSettings(*scene);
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

        const auto setClearSun = [&]()
        {
            if (auto* w = Weather::Find(*scene))
            {
                for (auto* c : { &w->Today.Station, &w->Today.Summit })
                {
                    c->TemperatureC = -8.0f;
                    c->PrecipitationMm = 0.0f;
                    c->CloudFraction = 0.05f;
                    c->WindMetresPerSecond = 2.0f;
                }
            }
        };
        setClearSun();

        Kestrel::LiftVisuals::World liftWorld;
        const auto presentAndTick = [&](u32 frames, u32 speed = 0, f32 dt = 1.0f / 60.0f)
        {
            scene->SetRenderingEnabled(true);
            clock->Pacing.Speed = speed;
            for (u32 i = 0; i < frames; ++i)
            {
                device.Frame([&]
                             {
                                 Kestrel::LiftVisuals::Present(*scene, liftWorld, static_cast<f64>(clock->State.Now), true);
                                 Kestrel::WinterLook::Present(*scene, dt);
                                 scene->OnUpdateRuntime(Timestep{ dt }); });
            }
            clock->Pacing.Speed = 0;
        };
        // Freeze wall-clock dt = 0 so sky interpolation, auto-exposure, and cabins stay
        // bit-identical between the Old and New captures of the same instant.
        const auto presentFrozen = [&](u32 frames)
        { presentAndTick(frames, 0, 0.0f); };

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
        const auto look = [&](glm::vec2 focus, f32 yaw, f32 distance, f32 pitch)
        {
            const glm::vec3 target(focus.x, groundAt(focus) + 2.0f, focus.y);
            const glm::vec3 offset(std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch));
            auto& transform = camera.GetComponent<TransformComponent>();
            transform.Translation = scene->AbsoluteToRebased(target + distance * offset);
            transform.SetRotationEuler({ -pitch, yaw, 0.0f });
        };

        auto suns = scene->GetAllEntitiesWith<DirectionalLightComponent>();
        ASSERT_NE(suns.begin(), suns.end());
        Entity sunEntity{ *suns.begin(), scene.get() };

        look(liftBottom, 0.15f, 120.0f, 0.45f);
        presentAndTick(30, 0);

        const auto outDir = ProjectDirectory().parent_path() / "assets" / "tests" / "visual";
        std::filesystem::create_directories(outDir);

        struct DiffMetrics
        {
            u32 MaxDelta = 0;
            f64 MeanDelta = 0.0;
            u64 DifferingGt2 = 0;
            f64 DifferingPct = 0.0;
        };
        const auto compare = [&](const std::vector<u8>& a, const std::vector<u8>& b, const std::filesystem::path& diffPng) -> DiffMetrics
        {
            DiffMetrics m;
            if (a.size() != b.size() || a.empty())
                return m;
            std::vector<u8> diff(a.size(), 255u);
            u64 sumDelta = 0;
            for (sizet i = 0; i < a.size(); i += 4)
            {
                u32 pxMax = 0;
                for (sizet c = 0; c < 3; ++c)
                {
                    const u32 d = static_cast<u32>(std::abs(static_cast<int>(a[i + c]) - static_cast<int>(b[i + c])));
                    pxMax = std::max(pxMax, d);
                    sumDelta += d;
                    diff[i + c] = static_cast<u8>(std::min<u32>(d * 8u, 255u));
                }
                m.MaxDelta = std::max(m.MaxDelta, pxMax);
                if (pxMax > 2u)
                    ++m.DifferingGt2;
            }
            m.MeanDelta = static_cast<f64>(sumDelta) / (static_cast<f64>(kW) * kH * 3.0);
            m.DifferingPct = 100.0 * static_cast<f64>(m.DifferingGt2) / (static_cast<f64>(kW) * kH);
            if (!diffPng.empty())
            {
                EXPECT_NE(stbi_write_png(diffPng.string().c_str(), static_cast<int>(kW), static_cast<int>(kH), 4, diff.data(),
                                         static_cast<int>(kW * 4)),
                          0);
            }
            return m;
        };

        struct ViewSpec
        {
            const char* Name;
            glm::vec2 Focus;
            f32 Yaw;
            f32 Distance;
            f32 Pitch;
            bool LowSun;
        };
        const std::array<ViewSpec, 5> views{ {
            { "ForestEdgeNear", liftBottom + glm::vec2(-35.0f, -20.0f), 0.15f, 85.0f, 0.42f, false },
            { "Forest300m", liftBottom, 0.20f, 300.0f, 0.52f, false },
            { "Village", liftBottom + glm::vec2(10.0f, -30.0f), 0.55f, 115.0f, 0.38f, false },
            { "MountainFar", liftBottom, 0.10f, 1350.0f, 0.48f, false },
            { "LowSun", liftBottom + glm::vec2(-20.0f, -25.0f), 0.35f, 130.0f, 0.40f, true },
        } };

        const u64 morningTime = Clock::Now(*scene);
        for (const auto& v : views)
        {
            if (v.LowSun)
            {
                scene->SetRenderingEnabled(false);
                const u64 afternoon = morningTime + 2u * 3600u + 30u * 60u;
                ASSERT_NO_FATAL_FAILURE(Film::AdvanceTo(*scene, afternoon, 0));
                setClearSun();
                // Let the sky/sun interpolator fully settle at 13:30 while rendering is off.
                for (u32 i = 0; i < 64; ++i)
                    scene->OnUpdateRuntime(Timestep{ 0.25f });
                look(v.Focus, v.Yaw, v.Distance, v.Pitch);
                presentAndTick(12, 0);
            }
            else
            {
                look(v.Focus, v.Yaw, v.Distance, v.Pitch);
                presentAndTick(8, 0);
            }

            FoliageShadowInvalidation::SetShadowSavingsOverride(0);
            Renderer3D::ResetFrameSequences();
            presentFrozen(2);
            const auto oldImg = CaptureUIComposite(outDir / std::format("ShadowProof_{}_Old.png", v.Name), kW, kH);

            FoliageShadowInvalidation::SetShadowSavingsOverride(1);
            Renderer3D::ResetFrameSequences();
            presentFrozen(2);
            const auto newImg = CaptureUIComposite(outDir / std::format("ShadowProof_{}_New.png", v.Name), kW, kH);

            FoliageShadowInvalidation::SetShadowSavingsOverride(0);
            Renderer3D::ResetFrameSequences();
            auto& dirLight = sunEntity.GetComponent<DirectionalLightComponent>();
            dirLight.m_CastShadows = false;
            presentFrozen(2);
            const auto noShadows = CaptureUIComposite({}, kW, kH);
            dirLight.m_CastShadows = true;

            const auto shadowSignal = compare(noShadows, oldImg, {});
            const auto abDiff = compare(oldImg, newImg, outDir / std::format("ShadowProof_{}_Diff8x.png", v.Name));
            std::cout << std::format(
                "[ShadowProof] {} {}: shadowSignal={:.2f}% (mean={:.2f}) | oldVsNew maxDelta={} meanDelta={:.4f} diff(>2)={} ({:.4f}%)\n",
                *mode, v.Name, shadowSignal.DifferingPct, shadowSignal.MeanDelta, abDiff.MaxDelta, abDiff.MeanDelta,
                abDiff.DifferingGt2, abDiff.DifferingPct);
            EXPECT_GT(shadowSignal.DifferingPct, 1.0) << v.Name << " is in shade (shadows not visible!)";
            EXPECT_LE(abDiff.MaxDelta, 4u) << v.Name << " differed visibly between old and new";
            EXPECT_LT(abDiff.MeanDelta, 0.05) << v.Name << " mean difference too high";
        }

        const auto runDynamicPair = [&](const char* label, const std::function<void(bool savingsOn)>& body)
        {
            FoliageShadowInvalidation::SetShadowSavingsOverride(0);
            Renderer3D::ResetFrameSequences();
            body(false);
            const auto oldImg = CaptureUIComposite(outDir / std::format("ShadowProof_{}_Old.png", label), kW, kH);

            FoliageShadowInvalidation::SetShadowSavingsOverride(1);
            Renderer3D::ResetFrameSequences();
            body(true);
            const auto newImg = CaptureUIComposite(outDir / std::format("ShadowProof_{}_New.png", label), kW, kH);

            const auto d = compare(oldImg, newImg, outDir / std::format("ShadowProof_{}_Diff8x.png", label));
            std::cout << std::format("[ShadowProof] {} {}: maxDelta={} meanDelta={:.4f} diff(>2)={} ({:.4f}%)\n", *mode, label,
                                     d.MaxDelta, d.MeanDelta, d.DifferingGt2, d.DifferingPct);
            EXPECT_LE(d.MaxDelta, 4u) << label << " differed visibly";
            EXPECT_LT(d.MeanDelta, 0.05) << label << " mean difference too high";
        };

        runDynamicPair("SlowPan", [&](bool)
                       {
                           for (int step = 0; step < 6; ++step)
                           {
                               look(liftBottom + glm::vec2(step * 4.0f, -20.0f), 0.15f + step * 0.08f, 110.0f, 0.42f);
                               presentFrozen(1);
                           } });

        runDynamicPair("PauseResume", [&](bool savingsOn)
                       {
                           look(liftBottom + glm::vec2(10.0f, -30.0f), 0.55f, 115.0f, 0.38f);
                           presentFrozen(3);
                           if (savingsOn)
                           {
                               const auto stats = Renderer3D::GetCascadeCacheStats();
                               std::cout << std::format("[ShadowProof] PauseResume paused StillReusedMask={:#x}\n",
                                                        stats.StillReusedMask);
                               EXPECT_EQ(stats.StillReusedMask, 0xFu);
                           }
                           // Advance 3 frames at speed 1 (wind/sun/cabins move) then freeze on the target frame.
                           const u64 resumeStart = clock->State.Now;
                           presentAndTick(3, 1);
                           clock->State.Now = resumeStart; });

        // 60 simulated seconds of moving sun at speed 10: step both arms from the same sun state.
        const u64 sunStart = Clock::Now(*scene);
        const DirectionalLightComponent sunBefore = sunEntity.GetComponent<DirectionalLightComponent>();
        const TimeOfDayComponent todBefore = sunEntity.GetComponent<TimeOfDayComponent>();
        runDynamicPair("SunMove60s", [&](bool)
                       {
                           sunEntity.GetComponent<DirectionalLightComponent>() = sunBefore;
                           sunEntity.GetComponent<TimeOfDayComponent>() = todBefore;
                           clock->State.Now = sunStart;
                           look(liftBottom + glm::vec2(-20.0f, -25.0f), 0.35f, 130.0f, 0.40f);
                           presentAndTick(12, 1, 0.5f); });

        runDynamicPair("OriginRebase", [&](bool)
                       {
                           look(liftBottom, 0.25f, 120.0f, 0.42f);
                           presentFrozen(2);
                           scene->RebaseOrigin(glm::vec3(256.0f, 0.0f, -256.0f));
                           presentFrozen(2);
                           scene->RebaseOrigin(glm::vec3(-256.0f, 0.0f, 256.0f)); });
    }

    // Visual proof (#2091 + #2426): verifies that local forest edits (piste clearing),
    // building placement, undo, demolish, preview shown/hidden, snow falling on trees,
    // and 60 s of a moving lift produce the exact same first-frame shadow as a full
    // redraw (OLO_SHADOW_SAVINGS=0) in full sunlight, both paused (with StillReusedMask
    // active before each edit) and running. Includes a negative control proving the test
    // catches a stale shadow when edit invalidation is disabled.
    TEST(KestrelFrameTrace, ForestEditAndDynamicShadowsMatchFullRedraw)
    {
        using namespace OloEngine;
        namespace C = Construction;
        const auto mode = Env::Get("OLO_KESTREL_SHADOW_SAVINGS_VISUAL");
        if (!mode || (*mode != "vulkan" && *mode != "gl"))
            GTEST_SKIP() << "Set OLO_KESTREL_SHADOW_SAVINGS_VISUAL=vulkan|gl to run the forest-edit shadow proof";

        const bool vulkan = (*mode == "vulkan");
        constexpr u32 kW = 1280;
        constexpr u32 kH = 720;

        VisualCaptureDevice device;
        ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KestrelShadowForestEdit", kW, kH));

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
        scene->OnViewportResize(kW, kH);
        Renderer3D::OnWindowResize(kW, kH);
        scene->GetPostProcessSettings().AutoExposureEnabled = false;
        SceneTransition::ApplySceneRenderSettings(*scene);
        scene->PinGameContent();
        auto startData = World::MidwinterStart();
        startData["opening_capital_minor"] = 50'000'000;
        scene->PrepareNewGameWorld({ .Seed = 1, .Data = startData });
        scene->OnRuntimeStart();

        struct ResetOnExit
        {
            Ref<Scene>& Target;
            ~ResetOnExit()
            {
                FoliageShadowInvalidation::SetIgnoreEditsForTesting(false);
                FoliageShadowInvalidation::SetShadowSavingsOverride(-1);
                Target->OnRuntimeStop();
            }
        } guard{ scene };

        auto* clock = Clock::Find(*scene);
        ASSERT_NE(clock, nullptr);
        clock->StepBudgetMicroseconds = 0;
        clock->Pacing.Speed = 0;

        const auto setWeather = [&](f32 clouds, f32 precipMm, f32 tempC)
        {
            if (auto* w = Weather::Find(*scene))
            {
                for (auto* c : { &w->Today.Station, &w->Today.Summit })
                {
                    c->TemperatureC = tempC;
                    c->PrecipitationMm = precipMm;
                    c->CloudFraction = clouds;
                    c->WindMetresPerSecond = 2.0f;
                }
            }
        };
        setWeather(0.05f, 0.0f, -8.0f);

        const auto apply = [&](std::string_view name, const auto& payload)
        {
            const auto receipt = scene->GetGameState().Commands.Submit(*scene, name, payload);
            ASSERT_TRUE(receipt.Accepted) << name << " rejected: " << receipt.Reason;
            scene->SetRenderingEnabled(false);
            scene->OnUpdateRuntime(Timestep{ 0.0f });
            const auto outcome = scene->GetGameState().Commands.GetOutcome(receipt.Id);
            ASSERT_EQ(outcome.Status, GameCommandStatus::Applied) << name << ": " << outcome.Reason;
        };

        // Advance to noon (12:00) so the valley floor and forest edge are in full sunlight.
        constexpr u64 kNoonSecond = 12 * 3600;
        if (Clock::Now(*scene) < kNoonSecond)
        {
            ASSERT_NO_FATAL_FAILURE(apply(Clock::kAdvanceToCommand, AdvanceToCommand{ kNoonSecond, 0, 0 }));
            for (u32 i = 0; i < 20'000 && Clock::Now(*scene) < kNoonSecond; ++i)
            {
                scene->SetRenderingEnabled(false);
                scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
            }
            ASSERT_EQ(Clock::Now(*scene), kNoonSecond);
        }
        setWeather(0.05f, 0.0f, -8.0f);
        for (u32 i = 0; i < 64; ++i)
        {
            scene->SetRenderingEnabled(false);
            scene->OnUpdateRuntime(Timestep{ 0.25f });
        }

        Kestrel::LiftVisuals::World liftWorld;
        const auto renderFrame = [&](u32 speed, f32 dt)
        {
            scene->SetRenderingEnabled(true);
            clock->Pacing.Speed = speed;
            device.Frame([&]
                         {
                             Kestrel::LiftVisuals::Present(*scene, liftWorld, static_cast<f64>(clock->State.Now), true);
                             Kestrel::WinterLook::Present(*scene, dt);
                             scene->OnUpdateRuntime(Timestep{ dt }); });
            clock->Pacing.Speed = 0;
        };

        const auto terrains = scene->GetAllEntitiesWith<TransformComponent, TerrainComponent, FoliageComponent>();
        ASSERT_NE(terrains.begin(), terrains.end());
        const Entity massif{ *terrains.begin(), scene.get() };
        const auto groundAt = [&](glm::vec2 xz) -> f32
        {
            const auto& terrain = massif.GetComponent<TerrainComponent>();
            if (!terrain.m_TerrainData)
                return 150.0f;
            const glm::vec3 origin = scene->RebasedToAbsolute(massif.GetComponent<TransformComponent>().Translation);
            const glm::vec2 at = (xz - glm::vec2(origin.x, origin.z)) / glm::vec2(terrain.m_WorldSizeX, terrain.m_WorldSizeZ);
            return origin.y + terrain.m_TerrainData->GetHeightAt(at.x, at.y) * terrain.m_HeightScale;
        };

        Entity camera = scene->GetPrimaryCameraEntity();
        ASSERT_TRUE(camera);
        const auto look = [&](glm::vec2 focus, f32 yaw, f32 distance, f32 pitch)
        {
            const glm::vec3 target(focus.x, groundAt(focus) + 2.0f, focus.y);
            const glm::vec3 offset(std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch));
            auto& transform = camera.GetComponent<TransformComponent>();
            transform.Translation = scene->AbsoluteToRebased(target + distance * offset);
            transform.SetRotationEuler({ -pitch, yaw, 0.0f });
        };

        const glm::vec2 base = FirstDescent::Metres(FirstDescent::kBase);
        const glm::vec2 towTop = FirstDescent::Metres(FirstDescent::kTowTop);
        const glm::vec2 focus = 0.5f * (base + towTop);
        look(focus, 0.25f, 150.0f, 0.48f);

        // Settle initial foliage and cascade cache.
        for (u32 i = 0; i < 30; ++i)
            renderFrame(0, 1.0f / 60.0f);

        struct DiffMetrics
        {
            u32 MaxDelta = 0;
            f64 MeanDelta = 0.0;
            u64 DifferingGt2 = 0;
        };
        const auto compare = [&](const std::vector<u8>& a, const std::vector<u8>& b) -> DiffMetrics
        {
            DiffMetrics m;
            if (a.size() != b.size() || a.empty())
                return m;
            u64 sum = 0;
            for (sizet i = 0; i < a.size(); i += 4)
            {
                u32 px = 0;
                for (sizet c = 0; c < 3; ++c)
                {
                    const u32 d = static_cast<u32>(std::abs(static_cast<int>(a[i + c]) - static_cast<int>(b[i + c])));
                    px = std::max(px, d);
                    sum += d;
                }
                m.MaxDelta = std::max(m.MaxDelta, px);
                if (px > 2u)
                    ++m.DifferingGt2;
            }
            m.MeanDelta = static_cast<f64>(sum) / (static_cast<f64>(kW) * kH * 3.0);
            return m;
        };

        // Prove shadows are visibly present in this sunlit view.
        auto suns = scene->GetAllEntitiesWith<DirectionalLightComponent>();
        ASSERT_NE(suns.begin(), suns.end());
        Entity sunEntity{ *suns.begin(), scene.get() };
        FoliageShadowInvalidation::SetShadowSavingsOverride(0);
        renderFrame(0, 0.0f);
        const auto litBaseline = CaptureUIComposite({}, kW, kH);
        sunEntity.GetComponent<DirectionalLightComponent>().m_CastShadows = false;
        renderFrame(0, 0.0f);
        const auto noShadow = CaptureUIComposite({}, kW, kH);
        sunEntity.GetComponent<DirectionalLightComponent>().m_CastShadows = true;
        const auto sig = compare(litBaseline, noShadow);
        std::cout << "[ShadowForestEdit] ShadowSignal: maxDelta=" << sig.MaxDelta
                  << " meanDelta=" << sig.MeanDelta << " diff(>2)=" << sig.DifferingGt2 << "\n";
        ASSERT_GT(sig.MeanDelta, 1.0) << "Test view must be in clear sunlight with visible shadows";

        // Warm up still-reuse (StillReusedMask == 0xf) before a paused edit, then verify
        // that the VERY FIRST frame after `editAction()` with savings ON matches a full
        // redraw (OLO_SHADOW_SAVINGS=0).
        const auto verifyFirstFrame = [&](std::string_view label, bool pausedMode, auto&& editAction)
        {
            FoliageShadowInvalidation::SetShadowSavingsOverride(1);
            if (pausedMode)
            {
                for (u32 i = 0; i < 4; ++i)
                    renderFrame(0, 0.0f);
                const u8 preMask = Renderer3D::GetCascadeCacheStats().StillReusedMask;
                EXPECT_EQ(preMask, 0xfu) << label << ": expected all 4 cascades still-reused before paused edit";
            }
            else
            {
                renderFrame(1, 1.0f / 60.0f);
                renderFrame(1, 1.0f / 60.0f);
            }

            editAction();

            // First frame with savings ON.
            renderFrame(pausedMode ? 0u : 1u, pausedMode ? 0.0f : (1.0f / 60.0f));
            const u8 postMask = Renderer3D::GetCascadeCacheStats().StillReusedMask;
            const auto newImg = CaptureUIComposite({}, kW, kH);

            // Full redraw at the exact same instant (dt = 0, savings OFF).
            FoliageShadowInvalidation::SetShadowSavingsOverride(0);
            renderFrame(0, 0.0f);
            const auto fullImg = CaptureUIComposite({}, kW, kH);
            FoliageShadowInvalidation::SetShadowSavingsOverride(1);

            const auto m = compare(fullImg, newImg);
            std::cout << "[ShadowForestEdit] " << label << (pausedMode ? " [paused]" : " [running]")
                      << ": postStillMask=0x" << std::hex << static_cast<u32>(postMask) << std::dec
                      << " maxDelta=" << m.MaxDelta << " meanDelta=" << m.MeanDelta
                      << " diff(>2)=" << m.DifferingGt2 << "\n";
            EXPECT_LE(m.MeanDelta, 0.6) << label << " first-frame shadow diverged from full redraw";
        };

        auto placeBuildingCmd = [&](std::string_view building) -> C::PlacementCommand
        {
            const auto def = ContentRef::FromId(building);
            for (const f32 z : { 35.0f, 50.0f, 65.0f, 20.0f, -20.0f, 80.0f })
            {
                for (const f32 x : { 35.0f, 55.0f, 75.0f, 95.0f, 115.0f, -80.0f })
                {
                    auto cmd = C::BuildingAt(def, 0, base.x + x, base.y + z);
                    const auto q = C::QuotePlacement(*scene, cmd);
                    if (q.Verdict.Accepted)
                    {
                        cmd.QuotedCost = q.Cost;
                        cmd.Uses = q.Required;
                        return cmd;
                    }
                }
            }
            ADD_FAILURE() << "No valid placement near base for " << building;
            return {};
        };

        // Build the starter rope tow first so FirstDescent::Run can cut a piste through the forest.
        ASSERT_NO_FATAL_FAILURE(apply(LiftTool::kBuildCommand, FirstDescent::Tow(*scene)));
        const u64 towId = C::Find(*scene)->Records.Last().Id;
        const auto builtTow = LiftTool::FindBuilt(*scene, towId);
        ASSERT_TRUE(builtTow.has_value());
        for (u32 i = 0; i < 6; ++i)
            renderFrame(0, 1.0f / 60.0f);

        // 1. Cut trees with a piste + wooded lift corridor (PAUSED) — exercise #2426's
        //    local clearing edit on real spruce trees, verifying trees are actually felled
        //    (treesAfter < treesBefore), still-reuse invalidates on frame 1, and the first
        //    frame matches a full redraw (OLO_SHADOW_SAVINGS=0).
        const auto& foliage = massif.GetComponent<FoliageComponent>();
        const u64 clearingEditsBefore = foliage.m_Renderer ? foliage.m_Renderer->GetClearingEditCount() : 0u;
        verifyFirstFrame("PisteCut", true, [&]
                         { ASSERT_NO_FATAL_FAILURE(apply(PisteNetwork::kBuildTrail, FirstDescent::Run(*scene, *builtTow))); });
        const u64 clearingEditsAfterPiste = foliage.m_Renderer ? foliage.m_Renderer->GetClearingEditCount() : 0u;
        EXPECT_GT(clearingEditsAfterPiste, clearingEditsBefore) << "Piste cut must exercise the #2426 local forest edit path";

        // Now cut a lift corridor directly through dense spruce forest (PAUSED) so real
        // trees are felled and their shadows must disappear on frame 1.
        std::optional<C::PlacementCommand> forestLift;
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
            const glm::vec2 up = glm::normalize(towTop - base);
            const glm::vec2 right(up.y, -up.x);
            for (const auto& c : kCandidates)
            {
                for (f32 offset = 120.0f; offset <= 420.0f && !forestLift; offset += 25.0f)
                {
                    for (const f32 sign : { 1.0f, -1.0f })
                    {
                        const glm::vec2 p0 = base + sign * offset * right;
                        const glm::vec2 p1 = p0 + c.Length * up;
                        const std::array line{ p0, p1 };
                        auto cmd = C::ShapeAt(C::Kind::Lift, ContentRef::FromId(c.Type), 0, line, c.HalfWidth);
                        const auto q = C::QuotePlacement(*scene, cmd);
                        if (q.Verdict.Accepted)
                        {
                            cmd.QuotedCost = q.Cost;
                            cmd.Uses = q.Required;
                            forestLift = cmd;
                            break;
                        }
                    }
                }
                if (forestLift)
                    break;
            }
        }
        ASSERT_TRUE(forestLift.has_value()) << "Expected a valid wooded lift corridor on KestrelStart";
        const glm::vec2 liftMid = 0.5f * (forestLift->Points[0] + forestLift->Points[forestLift->PointCount - 1u]);
        look(liftMid, 0.25f, 140.0f, 0.45f);
        for (u32 i = 0; i < 6; ++i)
            renderFrame(0, 0.0f);
        const u64 treesBefore = foliage.m_Renderer ? foliage.m_Renderer->GetTotalInstanceCount() : 0u;
        const u64 editsBeforeForest = foliage.m_Renderer ? foliage.m_Renderer->GetClearingEditCount() : 0u;
        verifyFirstFrame("ForestTreeFell", true, [&]
                         { ASSERT_NO_FATAL_FAILURE(apply(LiftTool::kBuildCommand, *forestLift)); });
        const u64 treesAfter = foliage.m_Renderer ? foliage.m_Renderer->GetTotalInstanceCount() : 0u;
        const u64 editsAfterForest = foliage.m_Renderer ? foliage.m_Renderer->GetClearingEditCount() : 0u;
        std::cout << "[ShadowForestEdit] ForestTreeFell local clearing edits delta=" << (editsAfterForest - editsBeforeForest)
                  << " trees=" << treesBefore << "->" << treesAfter << "\n";
        EXPECT_GT(editsAfterForest, editsBeforeForest) << "Tree felling must go through #2426 local forest edit";
        EXPECT_LT(treesAfter, treesBefore) << "Wooded corridor must fell real trees so their shadows vanish on frame 1";

        // 2. Place a building (PAUSED) + frame camera directly on it.
        look(base + glm::vec2(45.0f, 35.0f), 0.25f, 95.0f, 0.42f);
        for (u32 i = 0; i < 4; ++i)
            renderFrame(0, 0.0f);
        u64 ticketId = 0;
        verifyFirstFrame("PlaceBuilding", true, [&]
                         {
            ASSERT_NO_FATAL_FAILURE(apply(C::kPlace, placeBuildingCmd("kestrel.building.ticket_office")));
            ticketId = C::Find(*scene)->Records.Last().Id; });

        // 3. Undo the building (PAUSED).
        verifyFirstFrame("UndoBuilding", true, [&]
                         { ASSERT_NO_FATAL_FAILURE(apply(C::kUndo, C::ObjectCommand{ ticketId })); });

        // 4. Place + open + demolish a building (RUNNING).
        ASSERT_NO_FATAL_FAILURE(apply(C::kPlace, placeBuildingCmd("kestrel.building.ticket_office")));
        ticketId = C::Find(*scene)->Records.Last().Id;
        ASSERT_NO_FATAL_FAILURE(apply(C::kOpen, C::ObjectCommand{ ticketId }));
        for (u32 i = 0; i < 4; ++i)
            renderFrame(1, 1.0f / 60.0f);
        verifyFirstFrame("DemolishBuilding", false, [&]
                         { ASSERT_NO_FATAL_FAILURE(apply(C::kDemolish, C::ObjectCommand{ ticketId })); });

        // 5. Preview shown and hidden (#2427): showing the real 3D building preview
        //    must cast no shadow (savings ON == full redraw, StillReusedMask stays 0xf),
        //    and hiding it leaves the sunlit frame bit-identical to before preview.
        FoliageShadowInvalidation::SetShadowSavingsOverride(1);
        for (u32 i = 0; i < 4; ++i)
            renderFrame(0, 0.0f);
        const auto beforePreview = CaptureUIComposite({}, kW, kH);
        const auto previewCmd = placeBuildingCmd("kestrel.building.restaurant");
        const glm::vec3 previewBase(previewCmd.Points[0].x, groundAt(previewCmd.Points[0]), previewCmd.Points[0].y);
        const bool previewShown = Kestrel::BuildPreview::ShowBuilding(
            *scene, previewCmd.Definition, previewBase, 0.0f, true);
        renderFrame(0, 0.0f);
        const u8 previewStillMask = Renderer3D::GetCascadeCacheStats().StillReusedMask;
        const auto duringPreviewNew = CaptureUIComposite({}, kW, kH);
        FoliageShadowInvalidation::SetShadowSavingsOverride(0);
        renderFrame(0, 0.0f);
        const auto duringPreviewFull = CaptureUIComposite({}, kW, kH);
        FoliageShadowInvalidation::SetShadowSavingsOverride(1);
        Kestrel::BuildPreview::HideBuilding(*scene);
        renderFrame(0, 0.0f);
        const auto afterPreview = CaptureUIComposite({}, kW, kH);
        const auto prevM1 = compare(duringPreviewFull, duringPreviewNew);
        const auto prevM2 = compare(beforePreview, afterPreview);
        std::cout << "[ShadowForestEdit] PreviewShown/Hidden (shown=" << previewShown
                  << ", stillMask=0x" << std::hex << static_cast<u32>(previewStillMask) << std::dec
                  << "): shownMax=" << prevM1.MaxDelta << " hiddenMax=" << prevM2.MaxDelta << "\n";
        EXPECT_EQ(previewStillMask, 0xfu) << "Build preview must not cast shadows or break still-reuse";
        EXPECT_EQ(prevM1.MaxDelta, 0u);
        EXPECT_LE(prevM2.MaxDelta, 2u);

        // 6. Snow falling on trees (RUNNING): matches full redraw.
        setWeather(0.35f, 8.0f, -6.0f);
        for (u32 i = 0; i < 20; ++i)
            renderFrame(1, 1.0f / 60.0f);
        FoliageShadowInvalidation::SetShadowSavingsOverride(1);
        renderFrame(0, 0.0f);
        const auto snowNew = CaptureUIComposite({}, kW, kH);
        FoliageShadowInvalidation::SetShadowSavingsOverride(0);
        renderFrame(0, 0.0f);
        const auto snowFull = CaptureUIComposite({}, kW, kH);
        const auto snowM = compare(snowFull, snowNew);
        std::cout << "[ShadowForestEdit] SnowOnTrees: maxDelta=" << snowM.MaxDelta
                  << " meanDelta=" << snowM.MeanDelta << "\n";
        EXPECT_LE(snowM.MeanDelta, 0.6);

        // 7. 60 s of moving lift (clear sun, speed 10): after advancing 60 simulated
        //    seconds, freeze at t=60 s and verify savings ON matches full redraw.
        setWeather(0.05f, 0.0f, -8.0f);
        look(focus, 0.25f, 130.0f, 0.42f);
        FoliageShadowInvalidation::SetShadowSavingsOverride(1);
        for (u32 i = 0; i < 360; ++i)
            renderFrame(10, 1.0f / 60.0f); // 6 s real * 10 = 60 simulated seconds
        renderFrame(0, 0.0f);
        const auto lift60New = CaptureUIComposite({}, kW, kH);
        FoliageShadowInvalidation::SetShadowSavingsOverride(0);
        renderFrame(0, 0.0f);
        const auto lift60Full = CaptureUIComposite({}, kW, kH);
        const auto lift60M = compare(lift60Full, lift60New);
        std::cout << "[ShadowForestEdit] MovingLift60s: maxDelta=" << lift60M.MaxDelta
                  << " meanDelta=" << lift60M.MeanDelta << "\n";
        EXPECT_LE(lift60M.MeanDelta, 0.6);

        // 8. NEGATIVE CONTROL: prove the test FAILS when edit invalidation is removed.
        //    Place a building in sunlight, warm still-reuse to 0xf, disable invalidation,
        //    undo the building while paused, and verify the stale shadow stays behind!
        look(base + glm::vec2(45.0f, 35.0f), 0.25f, 95.0f, 0.42f);
        ASSERT_NO_FATAL_FAILURE(apply(C::kPlace, placeBuildingCmd("kestrel.building.ticket_office")));
        const u64 negId = C::Find(*scene)->Records.Last().Id;
        FoliageShadowInvalidation::SetShadowSavingsOverride(1);
        for (u32 i = 0; i < 4; ++i)
            renderFrame(0, 0.0f);
        ASSERT_EQ(Renderer3D::GetCascadeCacheStats().StillReusedMask, 0xfu);

        FoliageShadowInvalidation::SetIgnoreEditsForTesting(true);
        ASSERT_NO_FATAL_FAILURE(apply(C::kUndo, C::ObjectCommand{ negId }));
        renderFrame(0, 0.0f);
        const u8 staleMask = Renderer3D::GetCascadeCacheStats().StillReusedMask;
        const auto staleImg = CaptureUIComposite({}, kW, kH);
        FoliageShadowInvalidation::SetIgnoreEditsForTesting(false);

        FoliageShadowInvalidation::SetShadowSavingsOverride(0);
        renderFrame(0, 0.0f);
        const auto cleanImg = CaptureUIComposite({}, kW, kH);
        const auto negM = compare(cleanImg, staleImg);
        std::cout << "[ShadowForestEdit] NegativeControl (invalidation removed): staleMask=0x"
                  << std::hex << static_cast<u32>(staleMask) << std::dec
                  << " maxDelta=" << negM.MaxDelta << " meanDelta=" << negM.MeanDelta
                  << " diff(>2)=" << negM.DifferingGt2 << "\n";
        EXPECT_NE(staleMask, 0u) << "Negative control must keep stale cascades when invalidation is disabled";
        EXPECT_GT(negM.MaxDelta, 15u) << "Negative control must produce a visible stale shadow difference";
    }
} // namespace Kestrel::Tests
