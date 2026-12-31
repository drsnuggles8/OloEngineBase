// OLO_TEST_LAYER: unit

// The frame trace and the speed tour (#2281): what a row calls the clock's state, and that the tour
// shows every state as often as the others.

#include "OloEnginePCH.h"

#include "KestrelFilmTestSupport.h"
#include "KestrelTestSupport.h"
#include "KestrelVisualCapture.h"

#include "Kestrel/Playtest/FrameTrace.h"
#include "Kestrel/Presentation/LiftVisuals.h"
#include "Kestrel/Presentation/WinterLook.h"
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
} // namespace Kestrel::Tests
