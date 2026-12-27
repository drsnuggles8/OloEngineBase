// OLO_TEST_LAYER: L8
// One wind per displayed frame (issue #2094): it is published before the frame's
// first reader, and every reader takes the same snapshot. Emitters simulate, a
// game module presents and ray-traced foliage is queued ahead of the render
// graph, which is where the wind used to be published: they read the last
// frame's, or none at all on the first.
#include "OloEnginePCH.h"

#include "RendererAttachedTest.h"
#include "RendererStateCheck.h"

#include "OloEngine/Particle/ParticleSystem.h"
#include "OloEngine/Precipitation/ScreenSpacePrecipitation.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Renderer/Debug/RenderGraphDebugRuntime.h"
#include "OloEngine/Renderer/RenderGraph.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Utils/PlatformUtils.h"
#include "OloEngine/Wind/WindSystem.h"

#include <gtest/gtest.h>

#include <cmath>
#include <optional>
#include <string_view>

namespace OloEngine::Tests
{
    namespace
    {
        // What a game module's frame presentation finds: it runs after the
        // simulation and before the render, so what it reads is also what the
        // ray-traced foliage of the same frame copies.
        struct Presented
        {
            WindField Field;
            WindUBOData Published;
        };
        std::optional<Presented> s_Presented;

        void Present(Scene& scene, f32)
        {
            s_Presented = Presented{ scene.GetWindField(), WindSystem::GetGPUData() };
        }

        void RegisterPresentation(GameModuleRegistry& registry)
        {
            registry.SetFramePresentation(&Present);
        }
    } // namespace

    class WindFrameOrderTest : public RendererAttachedTest
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override
        {
            ASSERT_TRUE(RendererState::Capture(m_SavedState));
            Time::SetMockTime(m_Now);
            EnableRendering(320, 180);
            auto camera = GetScene().CreateEntity("Camera");
            camera.AddComponent<CameraComponent>().Primary = true;
            camera.GetComponent<TransformComponent>().Translation = { 3.0f, 2.0f, 8.0f };
        }

        void TearDown() override
        {
            s_Presented.reset();
            RendererAttachedTest::TearDown();
            RendererState::Restore(m_SavedState);
            Time::ClearMockTime();
        }

        void Frame()
        {
            m_Now += 0.05f;
            Time::SetMockTime(m_Now);
            RunFrames(1);
        }

        RendererState::Snapshot m_SavedState;
        f32 m_Now = 100.0f;
    };

    TEST_F(WindFrameOrderTest, TheWindIsThisFramesBeforeItsFirstReader)
    {
        const GameModuleHost::ScopedModuleForTesting module("WindFrameOrder", &RegisterPresentation);
        ASSERT_TRUE(module.IsInstalled());
        auto& settings = GetScene().GetWindSettings();
        settings.Enabled = true;
        settings.GustFrequency = 0.4f;
        for (u32 frame = 0; frame < 4; ++frame)
        {
            SCOPED_TRACE(frame);
            // A script turns the wind between two frames, through the scene alone.
            const f32 angle = 0.7f * static_cast<f32>(frame);
            settings.Direction = { std::cos(angle), 0.0f, std::sin(angle) };
            settings.Speed = 4.0f + static_cast<f32>(frame);
            s_Presented.reset();
            Frame();
            if (HasFatalFailure())
                return;
            ASSERT_TRUE(s_Presented) << "the frame presented nothing";
            const auto& before = s_Presented->Published;
            EXPECT_NEAR(s_Presented->Field.Time, m_Now, 1e-4f) << "the game sways at another instant";
            EXPECT_NEAR(before.TimeAndFlags.x, m_Now, 1e-4f) << "the renderer's wind is not this frame's yet";
            EXPECT_NEAR(before.TimeAndFlags.w, frame == 0 ? m_Now : m_Now - 0.05f, 1e-4f);
            EXPECT_GT(before.TimeAndFlags.y, 0.5f);
            EXPECT_LT(glm::distance(glm::vec3(before.DirectionAndSpeed), settings.Direction), 1e-5f);
            EXPECT_NEAR(before.DirectionAndSpeed.w, settings.Speed, 1e-5f);
            // The render did not publish a second wind.
            const auto after = WindSystem::GetGPUData();
            EXPECT_LT(glm::distance(after.TimeAndFlags, before.TimeAndFlags), 1e-5f);
            EXPECT_LT(glm::distance(after.DirectionAndSpeed, before.DirectionAndSpeed), 1e-5f);
            EXPECT_LT(glm::distance(after.GridMinAndSize, before.GridMinAndSize), 1e-5f);
        }
    }

    // The settings have two copies: scripts and saves write the scene's, the
    // editor's panel the renderer's. An edit of either is what everybody draws.
    TEST_F(WindFrameOrderTest, AnEditOfEitherCopyReachesEveryReader)
    {
        auto& scene = GetScene();
        const auto expectSpeed = [&](f32 speed)
        {
            Frame();
            EXPECT_NEAR(WindSystem::GetGPUData().DirectionAndSpeed.w, speed, 1e-5f) << "foliage and particles";
            EXPECT_NEAR(Renderer3D::GetWindSettings().Speed, speed, 1e-5f) << "precipitation and clouds";
            EXPECT_NEAR(scene.GetWindField().Speed, speed, 1e-5f) << "what a game sways";
        };
        scene.GetWindSettings().Enabled = true;
        scene.GetWindSettings().Speed = 7.0f;
        expectSpeed(7.0f);
        expectSpeed(7.0f);
        Renderer3D::GetWindSettings().Speed = 3.0f;
        expectSpeed(3.0f);
        expectSpeed(3.0f);
        EXPECT_NEAR(scene.GetWindSettings().Speed, 7.0f, 1e-5f) << "drawing changed what the simulation reads";
        scene.GetWindSettings().Speed = 9.0f;
        expectSpeed(9.0f);
    }

    // A frame without a camera draws nothing. It must not leave an instant behind
    // for the next render to take as its own.
    TEST_F(WindFrameOrderTest, AFrameWithoutACameraStepsNothing)
    {
        auto& scene = GetScene();
        scene.GetWindSettings().Enabled = true;
        Frame();
        const auto steps = Renderer3D::GetSceneAdvanceCounters().SceneClockSteps;
        scene.GetPrimaryCameraEntity().GetComponent<CameraComponent>().Primary = false;
        Frame();
        EXPECT_EQ(Renderer3D::GetSceneAdvanceCounters().SceneClockSteps, steps);
        for (auto entity : scene.GetAllEntitiesWith<CameraComponent>())
            Entity{ entity, &scene }.GetComponent<CameraComponent>().Primary = true;
        Frame();
        EXPECT_EQ(Renderer3D::GetSceneAdvanceCounters().SceneClockSteps, steps + 1);
        EXPECT_NEAR(scene.GetWindField().Time, m_Now, 1e-4f);
    }

    // A picture is taken from a camera of its own (#2183). The turbulence round the flakes
    // it shows is centred there, not on the game's camera, and the instant is still one.
    TEST_F(WindFrameOrderTest, APicturesOwnCameraHasTheWindAroundIt)
    {
        auto& scene = GetScene();
        scene.GetWindSettings().Enabled = true;
        const auto centre = []
        {
            const auto published = WindSystem::GetGPUData();
            return glm::vec3(published.GridMinAndSize) + 0.5f * published.GridMinAndSize.w;
        };
        Frame();
        const glm::vec3 game = scene.GetPrimaryCameraEntity().GetComponent<TransformComponent>().Translation;
        EXPECT_LT(glm::distance(centre(), game), 1e-3f);
        ScenePresentationOverride picture;
        picture.Position = { 400.0f, 60.0f, -250.0f };
        ASSERT_TRUE(scene.SetPresentationOverride(picture));
        const auto steps = Renderer3D::GetSceneAdvanceCounters().SceneClockSteps;
        Frame();
        EXPECT_LT(glm::distance(centre(), picture.Position), 1e-3f);
        EXPECT_EQ(Renderer3D::GetSceneAdvanceCounters().SceneClockSteps, steps + 1);
        // One that only leaves the interface out has no camera of its own (#2347).
        picture.OwnView = false;
        ASSERT_TRUE(scene.SetPresentationOverride(picture));
        Frame();
        EXPECT_LT(glm::distance(centre(), game), 1e-3f);
        ASSERT_TRUE(scene.SetPresentationOverride(std::nullopt));
        Frame();
        EXPECT_LT(glm::distance(centre(), game), 1e-3f);
    }

    // Foliage places its previous position by the previous eye. A reset of the
    // motion history has to forget that eye with the camera matrices.
    TEST_F(WindFrameOrderTest, AMotionHistoryResetForgetsThePreviousEye)
    {
        auto camera = GetScene().GetPrimaryCameraEntity();
        Frame();
        auto* graph = const_cast<RenderGraph*>(RenderGraphDebugRuntime::GetActiveGraph().Raw());
        ASSERT_NE(graph, nullptr);
        f32 eyeMoved = -1.0f;
        constexpr std::string_view kHook = "WindFrameOrder";
        graph->AddPostPassHook(kHook, [&eyeMoved, camera](std::string_view, RenderGraph&) mutable
                               { eyeMoved = glm::distance(Renderer3D::GetPreviousViewPosition(), camera.GetComponent<TransformComponent>().Translation); });
        camera.GetComponent<TransformComponent>().Translation.x += 40.0f;
        Frame();
        EXPECT_NEAR(eyeMoved, 40.0f, 1e-3f) << "the control: an ordinary cut keeps last frame's eye";
        camera.GetComponent<TransformComponent>().Translation.x += 40.0f;
        Renderer3D::ResetFrameSequences();
        Frame();
        EXPECT_NEAR(eyeMoved, 0.0f, 1e-3f);
        graph->RemovePostPassHook(kHook);
    }

    // The streaks and the flakes' launch used the speed of a wind that was
    // switched off, over trees that stood still.
    TEST_F(WindFrameOrderTest, PrecipitationFallsWithoutAWindThatIsSwitchedOff)
    {
        auto& wind = GetScene().GetWindSettings();
        auto& rain = Renderer3D::GetPrecipitationSettings();
        rain = PrecipitationSettings::GetDefaultsForType(PrecipitationType::Rain);
        rain.Enabled = true;
        ASSERT_TRUE(rain.ScreenStreaksEnabled);
        wind.Speed = 20.0f; // the speed at which a streak has its full length
        for (const bool enabled : { true, false })
        {
            wind.Enabled = enabled;
            Frame();
            EXPECT_NEAR(ScreenSpacePrecipitation::GetStreakParams().w, rain.ScreenStreakLength * (enabled ? 1.0f : 0.5f), 1e-5f)
                << (enabled ? "wind on" : "wind off");
        }
    }

    TEST_F(WindFrameOrderTest, AnEmitterAndTheSnowShareOneTurbulenceVolume)
    {
        auto& scene = GetScene();
        auto emitter = scene.CreateEntity("Emitter");
        auto& system = emitter.AddComponent<ParticleSystemComponent>().System;
        system.UseGPU = true;
        system.WindInfluence = 1.0f;
        system.Playing = true;
        scene.GetWindSettings().Enabled = true;
        ASSERT_GT(scene.GetWindSettings().TurbulenceIntensity, 0.0f);
        auto& snow = Renderer3D::GetPrecipitationSettings();
        snow = PrecipitationSettings::GetDefaultsForType(PrecipitationType::Snow);
        snow.Intensity = 1.0f;
        for (u32 frame = 0; frame < 4; ++frame)
        {
            // The snow starts on the third frame, over a running emitter.
            snow.Enabled = frame >= 2;
            const u64 before = WindSystem::GetTurbulenceGenerations();
            Frame();
            EXPECT_EQ(WindSystem::GetTurbulenceGenerations() - before, 1u) << "frame " << frame;
        }
    }
} // namespace OloEngine::Tests
