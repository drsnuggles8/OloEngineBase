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
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Utils/PlatformUtils.h"
#include "OloEngine/Wind/WindSystem.h"

#include <gtest/gtest.h>

#include <cmath>
#include <optional>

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
    // editor's panel the renderer's. The last edit is what everybody draws.
    TEST_F(WindFrameOrderTest, TheLastEditOfEitherCopyReachesEveryReader)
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
