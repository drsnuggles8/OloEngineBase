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
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/LiftVisuals.h"
#include "Kestrel/Presentation/WinterLook.h"
#include "Kestrel/Simulation/FirstDescentLab.h"
#include "Kestrel/Simulation/KestrelWorld.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Core/DebugLevers.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Precipitation/PrecipitationSystem.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Renderer/Debug/GPUPassTimerPool.h"
#include "OloEngine/Renderer/Frustum.h"
#include "OloEngine/Renderer/Shadow/CascadeLayout.h"
#include "OloEngine/Renderer/Shadow/ShadowPassBrackets.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/SceneTransition.h"
#include "OloEngine/Snow/SnowSurfaceMap.h"
#include "OloEngine/Terrain/Foliage/FoliageInstanceRegistry.h"
#include "OloEngine/Terrain/Foliage/FoliageRenderer.h"
#include "OloEngine/Terrain/TerrainData.h"
#include "OloEngine/Utils/PlatformUtils.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <span>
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

    // PBRCommon.glsl fades into the next cascade before the split: a caster whose shadow falls
    // there must be in both.
    TEST(KestrelFrameTrace, VisibleCascadeCullKeepsWhatTheCrossFadeReads)
    {
        namespace Layout = OloEngine::CascadeLayout;
        std::ifstream file(ProjectDirectory().parent_path() / "assets/shaders/include/PBRCommon.glsl");
        const std::string shader{ std::istreambuf_iterator<char>(file), {} };
        EXPECT_NE(shader.find("float blendZone = cascadeFar * 0.1;"), std::string::npos)
            << "the cross-fade changed: check CascadeLayout::kVisibleSliceNear";
        EXPECT_LE(Layout::kVisibleSliceNear, 0.9f);

        constexpr f32 kSplit = 100.0f;
        constexpr f32 kFar = 300.0f;
        const glm::mat4 camView = glm::lookAt(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f), glm::vec3(0.0f, 1.0f, 0.0f));
        const glm::mat4 camProj = glm::perspective(glm::radians(45.0f), 16.0f / 9.0f, 0.5f, 5000.0f);
        // The sun straight above: a caster shades what is under it.
        const glm::mat4 lightVP = glm::ortho(-kFar, kFar, -kFar, kFar, 0.0f, 1000.0f) *
                                  glm::lookAt(glm::vec3(0.0f, 500.0f, 0.0f), glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
        const auto sees = [&](const f32 nearFactor)
        {
            const OloEngine::Frustum slice(Layout::BuildVisibleCascadeCullVP(lightVP, camView, camProj, kSplit * nearFactor, kFar, 4096u,
                                                                             Layout::ReceiverPadTexels(false, 1.0f, 0.0f, 0.0f, 0.15f)));
            const glm::vec3 centre(0.0f, 20.0f, -0.905f * kSplit);
            return slice.IsBoxVisible(centre - glm::vec3(0.3f), centre + glm::vec3(0.3f));
        };
        EXPECT_TRUE(sees(Layout::kVisibleSliceNear));
        EXPECT_FALSE(sees(0.95f)) << "the caster stands where the slice's near edge makes no difference";
        // A soft light samples further than the usual margin.
        EXPECT_GT(Layout::ReceiverPadTexels(true, 3.0f, 0.0f, 0.0f, 0.15f), 48.0f);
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
    namespace
    {
        // The engine's clock, stepped with the frames. TimeOfDaySky paints its next sky picture and
        // blends its ambient light by real time, so without this the light of a paused scene changes
        // some frames after a step of the game clock, in one of two compared pictures only.
        struct SteppedTime
        {
            f32 Now = OloEngine::Time::GetTime();

            SteppedTime()
            {
                Step(0.0f);
            }
            SteppedTime(const SteppedTime&) = delete;
            SteppedTime& operator=(const SteppedTime&) = delete;
            ~SteppedTime()
            {
                OloEngine::Time::ClearMockTime();
            }
            void Step(f32 seconds)
            {
                Now += seconds;
                OloEngine::Time::SetMockTime(Now);
            }
        };
    } // namespace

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
            bool RebuildWas = Levers::CsmStaticCacheRebuildEveryFrame();
            Levers::Tristate SavingsWas = Levers::ShadowSavings();
            MountainShadeQuality ShadeWas = Renderer3D::GetRendererSettings().MountainShade;
            ~StopOnExit()
            {
                Renderer3D::GetRendererSettings().MountainShade = ShadeWas;
                Levers::SetShadowSavings(SavingsWas);
                Levers::SetCsmStaticCacheRebuildEveryFrame(RebuildWas);
                Target->OnRuntimeStop();
            }
        } guard{ scene };
        // Two things reach the picture from worker threads, in whatever frame they are ready: the tiles
        // of the ground's virtual texture and the mountain's own shade. Either would part two pictures
        // of one instant, and neither is a shadow map.
        Renderer3D::GetRendererSettings().MountainShade = MountainShadeQuality::Off;
        for (const auto entity : scene->GetAllEntitiesWith<TerrainComponent>())
            scene->GetAllEntitiesWith<TerrainComponent>().get<TerrainComponent>(entity).m_VirtualTextureEnabled = false;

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

        SteppedTime time;
        Kestrel::LiftVisuals::World liftWorld;
        u32 shownSpeed = 0;
        // The same instant again (repeat): the lift stays as it was placed, for the time before the
        // frame's step, and a running clock must stay running, because a pause drops the part of a
        // tick it still owes and with that moves the sun back.
        const auto presentAndTick = [&](u32 frames, u32 speed = 0, f32 dt = 1.0f / 60.0f, bool repeat = false)
        {
            if (repeat)
                speed = shownSpeed;
            shownSpeed = speed;
            scene->SetRenderingEnabled(true);
            clock->Pacing.Speed = speed;
            for (u32 i = 0; i < frames; ++i)
            {
                time.Step(dt);
                device.Frame([&]
                             {
                                 if (!repeat)
                                 {
                                     Kestrel::LiftVisuals::Present(*scene, liftWorld, GuestCrowd::PresentationSeconds(*scene), true);
                                     Kestrel::WinterLook::Present(*scene, dt);
                                 }
                                 scene->OnUpdateRuntime(Timestep{ dt }); });
            }
            clock->Pacing.Speed = 0;
        };
        // A minute of the running resort, and some frames more: the compared one lies between two
        // ticks (a tick is that minute). The sun and the chairs must have moved, or the comparison
        // after it says nothing about them.
        const auto sunDirection = [&]
        {
            const auto suns = scene->GetAllEntitiesWith<DirectionalLightComponent>();
            return suns.get<DirectionalLightComponent>(*suns.begin()).m_Direction;
        };
        const auto firstGrip = [&]
        {
            for (const auto& [record, line] : liftWorld.Lines)
            {
                if (!line.Grips.IsEmpty())
                    return glm::vec3(line.Grips[0][3]);
            }
            return glm::vec3(0.0f);
        };
        const auto runAMinute = [&](f32 dt)
        {
            constexpr u32 kSpeed = 1;
            constexpr u64 kMinute = 60;
            const u64 start = Clock::Now(*scene);
            const f64 rate = static_cast<f64>(Clock::RateOf(*clock, kSpeed));
            ASSERT_GT(rate, 0.0) << "speed " << kSpeed << " is a pause";
            const glm::vec3 sunBefore = sunDirection();
            const auto frames = static_cast<u32>(std::ceil(static_cast<f64>(kMinute) / (rate * static_cast<f64>(dt)))) + 2u;
            presentAndTick(frames - 1u, kSpeed, dt);
            const glm::vec3 gripBefore = firstGrip();
            presentAndTick(1, kSpeed, dt);
            const auto stats = Renderer3D::GetCascadeCacheStats();
            const f32 chair = glm::distance(gripBefore, firstGrip());
            const f32 sun = glm::distance(sunBefore, sunDirection());
            std::cout << std::format("[ShadowProof] a minute in {} frames: clock +{} s, sun moved {:.5f}, a chair {:.3f} m in the last frame, "
                                     "{} moving mesh casters, cascades kept whole {:#x}\n",
                                     frames, Clock::Now(*scene) - start, sun, chair, stats.DynamicMeshCasters, stats.StillReusedMask);
            ASSERT_EQ(Clock::Now(*scene) - start, kMinute);
            EXPECT_GT(sun, 1.0e-4f) << "the sun stood still";
            EXPECT_GT(chair, 0.01f) << "the lift stood still";
            EXPECT_NE(stats.StillReusedMask, 0xfu) << "every cascade was kept whole while the resort ran";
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

            const auto captureWith = [&](Levers::Tristate savings, const std::filesystem::path& png)
            {
                Levers::SetShadowSavings(savings);
                Renderer3D::ResetFrameSequences();
                presentFrozen(2);
                return CaptureUIComposite(png, kW, kH);
            };
            const auto oldImg = captureWith(Levers::Tristate::Off, outDir / std::format("ShadowProof_{}_Old.png", v.Name));
            const auto newImg = captureWith(Levers::Tristate::On, outDir / std::format("ShadowProof_{}_New.png", v.Name));
            ASSERT_EQ(newImg.size(), oldImg.size()) << v.Name;

            Levers::SetShadowSavings(Levers::Tristate::Off);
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
            EXPECT_EQ(abDiff.MaxDelta, 0u) << v.Name << " differed between old and new";
        }

        // What the frames before left in the cascades must not show: the last frame of `body` with the
        // savings, then that same instant with them off and every static layer drawn anew. Running the
        // body twice would compare two different winds and crowds.
        const auto runDynamicPair = [&](const char* label, const std::function<void()>& body)
        {
            Levers::SetShadowSavings(Levers::Tristate::On);
            Renderer3D::ResetFrameSequences();
            body();
            const auto newImg = CaptureUIComposite(outDir / std::format("ShadowProof_{}_New.png", label), kW, kH);

            Levers::SetShadowSavings(Levers::Tristate::Off);
            Levers::SetCsmStaticCacheRebuildEveryFrame(true);
            presentAndTick(1, 0, 0.0f, true);
            const auto oldImg = CaptureUIComposite(outDir / std::format("ShadowProof_{}_Old.png", label), kW, kH);
            Levers::SetCsmStaticCacheRebuildEveryFrame(guard.RebuildWas);

            const auto d = compare(oldImg, newImg, outDir / std::format("ShadowProof_{}_Diff8x.png", label));
            std::cout << std::format("[ShadowProof] {} {}: maxDelta={} meanDelta={:.4f} diff(>2)={} ({:.4f}%)\n", *mode, label,
                                     d.MaxDelta, d.MeanDelta, d.DifferingGt2, d.DifferingPct);
            EXPECT_EQ(d.MaxDelta, 0u) << label << " differed";
        };

        runDynamicPair("SlowPan", [&]
                       {
                           for (int step = 0; step < 6; ++step)
                           {
                               look(liftBottom + glm::vec2(step * 4.0f, -20.0f), 0.15f + step * 0.08f, 110.0f, 0.42f);
                               presentFrozen(1);
                           } });

        runDynamicPair("PauseResume", [&]
                       {
                           look(liftBottom + glm::vec2(10.0f, -30.0f), 0.55f, 115.0f, 0.38f);
                           presentFrozen(3);
                           EXPECT_EQ(Renderer3D::GetCascadeCacheStats().StillReusedMask, 0xFu);
                           // Advance 3 frames at speed 1 (wind/sun/cabins move) then freeze on the target frame.
                           presentAndTick(3, 1); });

        // The sun moves on.
        runDynamicPair("SunMove60s", [&]
                       {
                           look(liftBottom + glm::vec2(-20.0f, -25.0f), 0.35f, 130.0f, 0.40f);
                           ASSERT_NO_FATAL_FAILURE(runAMinute(0.5f)); });

        // A minute of the running chairlift at the frame rate of the game, seen from beside it.
        runDynamicPair("MovingLift60s", [&]
                       {
                           look(0.5f * (liftBottom + liftTop), 0.9f, 110.0f, 0.38f);
                           ASSERT_NO_FATAL_FAILURE(runAMinute(1.0f / 60.0f)); });

        runDynamicPair("OriginRebase", [&]
                       {
                           look(liftBottom, 0.25f, 120.0f, 0.42f);
                           presentFrozen(2);
                           scene->RebaseOrigin(glm::vec3(256.0f, 0.0f, -256.0f));
                           presentFrozen(2);
                           scene->RebaseOrigin(glm::vec3(-256.0f, 0.0f, 256.0f));
                           presentFrozen(1); });
    }

    // The first frame after an edit is the picture of a full redraw, to the bit (#2091, #2426):
    // pistes cut through meadow and forest and undone, a lift corridor, a building placed, undone and
    // torn down, a building preview, a turning camera and an hour's snow on the trees, in full sun. Paused edits start from four cascades kept whole. With the edits ignored
    // (the negative control at the end) the old shadow stays, and the comparison sees it.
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
            bool RebuildWas = Levers::CsmStaticCacheRebuildEveryFrame();
            Levers::Tristate SavingsWas = Levers::ShadowSavings();
            MountainShadeQuality ShadeWas = Renderer3D::GetRendererSettings().MountainShade;
            ~ResetOnExit()
            {
                Renderer3D::GetRendererSettings().MountainShade = ShadeWas;
                Levers::SetFaultCsmStaticCacheNoInvalidation(false);
                Levers::SetShadowSavings(SavingsWas);
                Levers::SetCsmStaticCacheRebuildEveryFrame(RebuildWas);
                Target->OnRuntimeStop();
            }
        } guard{ scene };
        // Two things reach the picture from worker threads, in whatever frame they are ready: the tiles
        // of the ground's virtual texture and the mountain's own shade. Either would part two pictures
        // of one instant, and neither is a shadow map.
        Renderer3D::GetRendererSettings().MountainShade = MountainShadeQuality::Off;
        for (const auto entity : scene->GetAllEntitiesWith<TerrainComponent>())
            scene->GetAllEntitiesWith<TerrainComponent>().get<TerrainComponent>(entity).m_VirtualTextureEnabled = false;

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

        SteppedTime time;
        Kestrel::LiftVisuals::World liftWorld;
        u32 shownSpeed = 0;
        // The same instant again (repeat): the lift stays as it was placed, for the time before the
        // frame's step, and a running clock must stay running, because a pause drops the part of a
        // tick it still owes and with that moves the sun back.
        const auto renderFrame = [&](u32 speed, f32 dt, bool repeat = false)
        {
            if (repeat)
                speed = shownSpeed;
            shownSpeed = speed;
            scene->SetRenderingEnabled(true);
            clock->Pacing.Speed = speed;
            time.Step(dt);
            device.Frame([&]
                         {
                             if (!repeat)
                             {
                                 Kestrel::LiftVisuals::Present(*scene, liftWorld, GuestCrowd::PresentationSeconds(*scene), true);
                                 Kestrel::WinterLook::Present(*scene, dt);
                             }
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
        Levers::SetShadowSavings(Levers::Tristate::Off);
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

        const auto outDir = ProjectDirectory().parent_path() / "assets" / "tests" / "visual";
        // This instant again, every cascade cleared and drawn whole: nothing kept from any frame
        // before. OLO_SHADOW_SAVINGS=0 alone would not do as a reference: it still reads the
        // static layers of the cached cascades (#2091).
        const auto fullRedraw = [&](const std::filesystem::path& file = {})
        {
            Levers::SetCsmStaticCacheRebuildEveryFrame(true);
            renderFrame(0, 0.0f, true);
            const auto stats = Renderer3D::GetCascadeCacheStats();
            EXPECT_EQ(stats.StillReusedMask, 0u);
            EXPECT_EQ(stats.Rebuilt, stats.CachedCascades);
            Levers::SetCsmStaticCacheRebuildEveryFrame(false);
            return CaptureUIComposite(file, kW, kH);
        };

        // The sun's shadow maps themselves, cascade after cascade.
        const auto readShadowMaps = [&]
        {
            const auto maps = Renderer3D::GetShadowMap().GetCSMTextureArray();
            const u32 w = maps->GetWidth();
            const u32 h = maps->GetHeight();
            std::vector<std::vector<f32>> cascades(ShadowMap::MAX_CSM_CASCADES, std::vector<f32>(static_cast<sizet>(w) * h));
            for (u32 layer = 0; layer < cascades.size(); ++layer)
            {
                auto& depth = cascades[layer];
                EXPECT_TRUE(RenderCommand::ReadTextureSubImage(maps->GetRHIHandle(), 0, 0, 0, static_cast<i32>(layer), w, h, 1,
                                                               RHI::Format::D32Float, depth.size() * sizeof(f32), depth.data()))
                    << "cascade " << layer;
            }
            return cascades;
        };
        // How many texels part two readings, and by how much at most, per cascade.
        const auto compareMaps = [&](const std::vector<std::vector<f32>>& a, const std::vector<std::vector<f32>>& b, u64& differing)
        {
            std::string text;
            differing = 0;
            for (sizet layer = 0; layer < a.size(); ++layer)
            {
                u64 count = 0;
                u64 drawn = 0;
                f32 most = 0.0f;
                for (sizet i = 0; i < a[layer].size(); ++i)
                {
                    const f32 d = std::abs(a[layer][i] - b[layer][i]);
                    count += d > 0.0f ? 1u : 0u;
                    drawn += a[layer][i] < 1.0f ? 1u : 0u;
                    most = std::max(most, d);
                }
                differing += count;
                text += std::format(" [{}] {} of {} drawn, max {:.6f};", layer, count, drawn, most);
            }
            return text;
        };
        // What the shading reads beside the maps: where each cascade lies and ends, from where the picture
        // is measured and where the sun stands. The biases, the softness and the reach are settings, which
        // nothing here changes.
        const auto readShadowPlaces = [&]
        {
            const auto& shadows = Renderer3D::GetShadowMap();
            std::vector<f32> places;
            const auto add = [&](const f32* values, int count)
            { places.insert(places.end(), values, values + count); };
            for (u32 c = 0; c < ShadowMap::MAX_CSM_CASCADES; ++c)
            {
                add(glm::value_ptr(shadows.GetCSMMatrix(c)), 16);
                places.push_back(shadows.GetCascadeTexelWorldSize(c));
            }
            add(glm::value_ptr(shadows.GetCascadePlaneDistances()), 4);
            const glm::vec3 origin = Renderer3D::GetRenderOrigin();
            add(glm::value_ptr(origin), 3);
            add(glm::value_ptr(sunEntity.GetComponent<DirectionalLightComponent>().m_Direction), 3);
            return places;
        };
        // The frame just drawn against a full redraw of its instant: the shadow maps, texel for texel,
        // and the picture. The clouds are drawn where the frame before left them (RenderPipeline advances
        // their wind after it packed it), so a frame in which time passed and its repetition differ by a
        // step of their shadows on the far mountains. After such a frame the picture is that of its
        // repetition, with the sun's shadows still kept.
        const auto judge = [&](std::string_view label, bool timePassed)
        {
            const auto file = [&](const char* kind)
            { return outDir / std::format("ShadowEdit_{}_{}.png", label, kind); };
            auto newImg = CaptureUIComposite(file("New"), kW, kH);
            const auto newMaps = readShadowMaps();
            const auto newPlaces = readShadowPlaces();
            DiffMetrics step;
            if (timePassed)
            {
                renderFrame(0, 0.0f, true);
                auto repeated = CaptureUIComposite(file("New"), kW, kH);
                step = compare(newImg, repeated);
                newImg = std::move(repeated);
            }
            const auto redrawn = fullRedraw(file("Redrawn"));
            const auto picture = compare(redrawn, newImg);
            u64 texels = 0;
            const auto maps = compareMaps(newMaps, readShadowMaps(), texels);
            std::cout << std::format("[ShadowForestEdit] {}: picture vs redrawn max={} diff(>2)={} | its own repetition max={} | shadow maps{}\n", label,
                                     picture.MaxDelta, picture.DifferingGt2, step.MaxDelta, maps);
            EXPECT_TRUE(std::ranges::equal(newPlaces, readShadowPlaces(), [](f32 a, f32 b)
                                           { return std::bit_cast<u32>(a) == std::bit_cast<u32>(b); }))
                << label << ": the cascades do not lie where those of a full redraw do";
            EXPECT_EQ(texels, 0u) << label << ": the shadow maps are not those of a full redraw";
            EXPECT_EQ(picture.MaxDelta, 0u) << label << ": the picture is not that of a full redraw";
            return newImg;
        };

        // Warm up still-reuse (StillReusedMask == 0xf) before a paused edit, then verify that the
        // VERY FIRST frame after `editAction()` equals a full redraw of the same instant.
        const auto verifyFirstFrame = [&](std::string_view label, bool pausedMode, auto&& editAction)
        {
            Levers::SetShadowSavings(Levers::Tristate::On);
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
            const auto newImg = judge(label, false);

            // The savings off, at the same instant.
            Levers::SetShadowSavings(Levers::Tristate::Off);
            renderFrame(0, 0.0f, true);
            const auto fullImg = CaptureUIComposite({}, kW, kH);
            Levers::SetShadowSavings(Levers::Tristate::On);

            const auto m = compare(fullImg, newImg);
            std::cout << "[ShadowForestEdit] " << label << (pausedMode ? " [paused]" : " [running]")
                      << ": postStillMask=0x" << std::hex << static_cast<u32>(postMask) << std::dec
                      << " vs savings off maxDelta=" << m.MaxDelta << " diff(>2)=" << m.DifferingGt2 << "\n";
            EXPECT_EQ(m.MaxDelta, 0u) << label << ": the first frame is not the one with the savings off";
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

        // The game's building views need a running Application, so the test stands the model there
        // and takes it away: a mesh that joins or leaves the shadow casters with the edit.
        const auto showOffice = [&](glm::vec2 at)
        {
            ASSERT_NO_FATAL_FAILURE(PlaceModel(*scene, *device.Assets, "Assets/Models/Buildings/TicketOffice/TicketOffice.gltf",
                                               glm::vec3(at.x, groundAt(at), at.y), 0.0f));
        };
        const auto hideOffice = [&]
        {
            const Entity office = scene->FindEntityByName("TicketOffice");
            ASSERT_TRUE(office);
            scene->DestroyEntity(office);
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

        // Where the trees stand. Most of the 1.5 million plants are grass, so the edits below are
        // placed where they fell the most trees, not where a building fits first.
        constexpr f32 kTreeHeight = 4.0f;
        std::vector<glm::vec2> trees;
        {
            const glm::vec3 origin = scene->RebasedToAbsolute(massif.GetComponent<TransformComponent>().Translation);
            for (const auto& plant : foliage.m_Renderer->GetInstanceRegistry().GetRecords())
            {
                const glm::vec2 at(origin.x + plant.m_Position.x, origin.z + plant.m_Position.z);
                if (plant.m_Height * plant.m_Scale >= kTreeHeight && glm::distance(at, base) < 900.0f)
                    trees.push_back(at);
            }
            std::cout << "[ShadowForestEdit] trees within 900 m of the base: " << trees.size() << "\n";
            ASSERT_GT(trees.size(), 1000u);
        }
        const auto treesAlong = [&](std::span<const glm::vec2> line, f32 halfWidth)
        {
            u32 count = 0;
            for (const glm::vec2 tree : trees)
            {
                for (sizet k = 1; k < line.size(); ++k)
                {
                    const glm::vec2 along = line[k] - line[k - 1];
                    const f32 t = std::clamp(glm::dot(tree - line[k - 1], along) / glm::dot(along, along), 0.0f, 1.0f);
                    if (glm::distance(tree, line[k - 1] + t * along) <= halfWidth)
                    {
                        ++count;
                        break;
                    }
                }
            }
            return count;
        };
        const auto plantCount = [&]
        { return foliage.m_Renderer->GetTotalInstanceCount(); };

        // A second piste from the tow, bowed out into the forest (PAUSED).
        std::optional<PisteNetwork::TrailCommand> forestRun;
        std::vector<glm::vec2> forestRunLine;
        u32 forestRunTrees = 0;
        {
            const glm::vec2 down = base - towTop;
            const glm::vec2 side = glm::normalize(glm::vec2(down.y, -down.x));
            for (f32 bow = 30.0f; bow <= 240.0f; bow += 15.0f)
            {
                for (const f32 sign : { 1.0f, -1.0f })
                {
                    // Straight away from both stations, as the first piste leaves them.
                    const glm::vec2 out = sign * bow * side;
                    const std::vector<glm::vec2> line{ towTop, towTop + out, towTop + 0.5f * down + 1.1f * out, base + out, base };
                    const u32 count = treesAlong(line, 10.0f);
                    if (count <= forestRunTrees)
                        continue;
                    PisteNetwork::TrailCommand command;
                    command.Work = ContentRef::FromId("kestrel.work.trail");
                    command.Advertised = ContentRef::FromId("kestrel.piste_rule.eu_black");
                    command.From = builtTow->Top;
                    command.To = builtTow->Bottom;
                    command.Count = static_cast<u32>(line.size());
                    for (sizet k = 0; k < line.size(); ++k)
                        command.Points[k] = { static_cast<i32>(std::lround(line[k].x * 100.0f)), static_cast<i32>(std::lround(line[k].y * 100.0f)) };
                    command.Points[0] = FirstDescent::kTowTop;
                    command.Points[line.size() - 1] = FirstDescent::kBase;
                    std::fill_n(command.WidthsCm.begin(), command.Count, 2'000u);
                    std::ranges::copy(std::string_view("Spruce Run"), command.Name.begin());
                    const auto quote = C::GetTrailPreview(*scene, command);
                    std::cout << "[ShadowForestEdit] forest piste bow " << sign * bow << " trees " << count << ": " << (quote.Verdict.Accepted ? "ok" : quote.Verdict.Reason) << "\n";
                    if (!quote.Verdict.Accepted)
                        continue;
                    command.QuotedCost = quote.Cost;
                    command.TerrainSource = quote.Required.TerrainSource;
                    command.ForestSource = quote.Required.ForestSource;
                    forestRun = command;
                    forestRunLine = line;
                    forestRunTrees = count;
                }
            }
        }
        ASSERT_TRUE(forestRun.has_value()) << "no piste through the forest was accepted";
        look(forestRunLine[2], 0.25f, 140.0f, 0.45f);
        for (u32 i = 0; i < 6; ++i)
            renderFrame(0, 0.0f);
        const u32 plantsBeforeRun = plantCount();
        verifyFirstFrame("ForestPiste", true, [&]
                         { ASSERT_NO_FATAL_FAILURE(apply(PisteNetwork::kBuildTrail, *forestRun)); });
        std::cout << "[ShadowForestEdit] ForestPiste plants " << plantsBeforeRun << "->" << plantCount() << " trees on the line " << forestRunTrees << "\n";
        EXPECT_GE(plantsBeforeRun - plantCount(), 20u) << "the piste must fell trees";

        // The same piste undone (PAUSED): the trees are back, and so are their shadows.
        const u64 forestRunRecord = C::Find(*scene)->Records.Last().Id;
        verifyFirstFrame("UndoForestPiste", true, [&]
                         { ASSERT_NO_FATAL_FAILURE(apply(C::kUndo, C::ObjectCommand{ forestRunRecord })); });
        EXPECT_EQ(plantCount(), plantsBeforeRun);

        // A lift corridor through dense forest (PAUSED): real trees go, and their shadows with them.
        std::optional<C::PlacementCommand> forestLift;
        {
            struct Candidate
            {
                u32 Trees;
                glm::vec2 From;
                glm::vec2 To;
            };
            std::vector<Candidate> candidates;
            const glm::vec2 up = glm::normalize(towTop - base);
            const glm::vec2 right(up.y, -up.x);
            for (f32 across = -480.0f; across <= 480.0f; across += 40.0f)
            {
                for (f32 along = -300.0f; along <= 300.0f; along += 60.0f)
                {
                    const std::array line{ base + across * right + along * up, base + across * right + (along + 240.0f) * up };
                    candidates.emplace_back(treesAlong(line, 2.0f), line[0], line[1]);
                }
            }
            std::ranges::sort(candidates, std::greater{}, &Candidate::Trees);
            std::map<std::string, u32> refusals;
            for (const auto& c : candidates)
            {
                const std::array line{ c.From, c.To };
                auto cmd = C::ShapeAt(C::Kind::Lift, ContentRef::FromId("kestrel.lift.rope_tow"), 0, line, 2.0f);
                const auto q = C::QuotePlacement(*scene, cmd);
                if (!q.Verdict.Accepted)
                {
                    ++refusals[std::string(q.Verdict.Reason)];
                    continue;
                }
                std::cout << "[ShadowForestEdit] forest lift through " << c.Trees << " trees\n";
                cmd.QuotedCost = q.Cost;
                cmd.Uses = q.Required;
                forestLift = cmd;
                break;
            }
            for (const auto& [reason, count] : refusals)
                std::cout << "[ShadowForestEdit] forest lift refused " << count << " x: " << reason << "\n";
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
            const auto office = placeBuildingCmd("kestrel.building.ticket_office");
            ASSERT_NO_FATAL_FAILURE(apply(C::kPlace, office));
            ASSERT_NO_FATAL_FAILURE(showOffice(office.Points[0]));
            ticketId = C::Find(*scene)->Records.Last().Id; });

        // 3. Undo the building (PAUSED).
        verifyFirstFrame("UndoBuilding", true, [&]
                         {
            ASSERT_NO_FATAL_FAILURE(apply(C::kUndo, C::ObjectCommand{ ticketId }));
            ASSERT_NO_FATAL_FAILURE(hideOffice()); });

        // 4. Place + open + demolish a building (RUNNING).
        const auto secondOffice = placeBuildingCmd("kestrel.building.ticket_office");
        ASSERT_NO_FATAL_FAILURE(apply(C::kPlace, secondOffice));
        ASSERT_NO_FATAL_FAILURE(showOffice(secondOffice.Points[0]));
        ticketId = C::Find(*scene)->Records.Last().Id;
        ASSERT_NO_FATAL_FAILURE(apply(C::kOpen, C::ObjectCommand{ ticketId }));
        for (u32 i = 0; i < 4; ++i)
            renderFrame(1, 1.0f / 60.0f);
        verifyFirstFrame("DemolishBuilding", false, [&]
                         {
            ASSERT_NO_FATAL_FAILURE(apply(C::kDemolish, C::ObjectCommand{ ticketId }));
            ASSERT_NO_FATAL_FAILURE(hideOffice()); });

        // 5. Preview shown and hidden (PAUSED, #2427). It casts no shadow, so every cascade stays.
        Levers::SetShadowSavings(Levers::Tristate::On);
        for (u32 i = 0; i < 4; ++i)
            renderFrame(0, 0.0f);
        const auto beforePreview = CaptureUIComposite({}, kW, kH);
        const auto previewCmd = placeBuildingCmd("kestrel.building.restaurant");
        const glm::vec3 previewBase(previewCmd.Points[0].x, groundAt(previewCmd.Points[0]), previewCmd.Points[0].y);
        ASSERT_TRUE(Kestrel::BuildPreview::ShowBuilding(*scene, previewCmd.Definition, previewBase, 0.0f, true));
        renderFrame(0, 0.0f);
        EXPECT_EQ(Renderer3D::GetCascadeCacheStats().StillReusedMask, 0xfu) << "the preview casts no shadow";
        const auto previewShown = judge("PreviewShown", false);
        for (u32 i = 0; i < 4; ++i)
            renderFrame(0, 0.0f);
        Kestrel::BuildPreview::HideBuilding(*scene);
        renderFrame(0, 0.0f);
        EXPECT_EQ(Renderer3D::GetCascadeCacheStats().StillReusedMask, 0xfu) << "the preview cast no shadow";
        const auto hiddenDiff = compare(beforePreview, CaptureUIComposite(outDir / "ShadowEdit_PreviewHidden_New.png", kW, kH));
        const auto previewSignal = compare(beforePreview, previewShown);
        std::cout << std::format("[ShadowForestEdit] Preview: signal n={} | hidden vs before max={}\n",
                                 previewSignal.DifferingGt2, hiddenDiff.MaxDelta);
        EXPECT_GT(previewSignal.DifferingGt2, 100u) << "the preview is not in the picture";
        EXPECT_EQ(hiddenDiff.MaxDelta, 0u) << "the preview left something behind";

        // The camera turns and moves on while the resort runs: what the visible slice left out of a
        // cascade must be there when the view reaches it.
        Levers::SetShadowSavings(Levers::Tristate::On);
        for (u32 stop = 0; stop < 4; ++stop)
        {
            for (u32 i = 0; i < 10; ++i)
            {
                const f32 t = static_cast<f32>(stop * 10 + i);
                look(focus + glm::vec2(1.5f * t, 0.0f), 0.25f + 0.05f * t, 110.0f, 0.36f);
                renderFrame(1, 1.0f / 60.0f);
            }
            const auto panned = CaptureUIComposite(outDir / std::format("ShadowEdit_Pan{}_New.png", stop), kW, kH);
            const auto d = compare(panned, fullRedraw(outDir / std::format("ShadowEdit_Pan{}_Redrawn.png", stop)));
            std::cout << std::format("[ShadowForestEdit] Pan stop {}: max={} n={}\n", stop, d.MaxDelta, d.DifferingGt2);
            EXPECT_EQ(d.MaxDelta, 0u) << "pan stop " << stop;
        }

        // 6. An hour of snow on the trees: it lies in them when the hour's snowpack is worked out, and
        //    the picture takes it up over the frames after that.
        const auto snowInTheTrees = [&]
        {
            const auto map = scene->GetSnowSurface();
            f64 total = 0.0;
            if (map)
            {
                for (const auto& cell : map->GetPresented())
                    total += static_cast<f64>(SnowSurfaceMap::Decode(cell).Canopy);
            }
            return total;
        };
        setWeather(0.35f, 60.0f, -6.0f);
        auto* const weather = Weather::Find(*scene);
        ASSERT_NE(weather, nullptr);
        weather->Today.PrecipitationStartHour = 0;
        weather->Today.PrecipitationHours = 24;
        const f64 treesBare = snowInTheTrees();
        scene->SetRenderingEnabled(false);
        ASSERT_NO_FATAL_FAILURE(Film::AdvanceTo(*scene, Clock::Now(*scene) + 3600u, 0));
        for (u32 i = 0; i < 20; ++i)
            renderFrame(1, 1.0f / 60.0f);
        const f64 treesSnowed = snowInTheTrees();
        std::cout << "[ShadowForestEdit] snow in the trees: " << treesBare << " -> " << treesSnowed << "\n";
        EXPECT_GT(treesSnowed, treesBare) << "no snow fell on the trees";
        Levers::SetShadowSavings(Levers::Tristate::On);
        renderFrame(1, 1.0f / 60.0f);
        judge("SnowHour", true);
        // The picture's own weather turns over some seconds: then the flakes are in the air. Next the same
        // without a flake, and last with the snowfall over and the snow still in the trees.
        for (u32 i = 0; i < 400; ++i)
            renderFrame(1, 0.05f);
        ASSERT_TRUE(scene->GetPrecipitationSettings().Enabled) << "it does not snow";
        const auto air = PrecipitationSystem::GetStatistics();
        EXPECT_GT(air.NearFieldAlive + air.FarFieldAlive, 0u) << "no flake is in the air";
        judge("SnowFalling", true);
        for (u32 i = 0; i < 20; ++i)
            renderFrame(1, 1.0f / 60.0f);
        PrecipitationSystem::Reset();
        judge("SnowNoFlakes", true);
        setWeather(0.05f, 0.0f, -8.0f);
        for (u32 i = 0; i < 400; ++i)
            renderFrame(1, 0.05f);
        EXPECT_GT(snowInTheTrees(), treesBare);
        judge("SnowOnTrees", true);

        // 7. NEGATIVE CONTROL: prove the test FAILS when edit invalidation is removed.
        //    Place a building in sunlight, warm still-reuse to 0xf, disable invalidation,
        //    undo the building while paused, and verify the stale shadow stays behind!
        look(base + glm::vec2(45.0f, 35.0f), 0.25f, 95.0f, 0.42f);
        const auto staleOffice = placeBuildingCmd("kestrel.building.ticket_office");
        ASSERT_NO_FATAL_FAILURE(apply(C::kPlace, staleOffice));
        ASSERT_NO_FATAL_FAILURE(showOffice(staleOffice.Points[0]));
        const u64 negId = C::Find(*scene)->Records.Last().Id;
        Levers::SetShadowSavings(Levers::Tristate::On);
        for (u32 i = 0; i < 4; ++i)
            renderFrame(0, 0.0f);
        ASSERT_EQ(Renderer3D::GetCascadeCacheStats().StillReusedMask, 0xfu);

        Levers::SetFaultCsmStaticCacheNoInvalidation(true);
        ASSERT_NO_FATAL_FAILURE(apply(C::kUndo, C::ObjectCommand{ negId }));
        ASSERT_NO_FATAL_FAILURE(hideOffice());
        renderFrame(0, 0.0f);
        const u8 staleMask = Renderer3D::GetCascadeCacheStats().StillReusedMask;
        const auto staleImg = CaptureUIComposite({}, kW, kH);
        Levers::SetFaultCsmStaticCacheNoInvalidation(false);

        Levers::SetShadowSavings(Levers::Tristate::Off);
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
