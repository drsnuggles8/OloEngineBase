// OLO_TEST_LAYER: L8
// =============================================================================
// ComputedSkySceneTest.cpp — what a scene hands to the fog and the clouds under
// a computed sky (issue #2190).
//
// The sky, the fog, the clouds and the surfaces share one sun and one sky. The
// light of each is chosen in Scene.cpp, at its own place, so each case renders
// one frame of a small scene and reads what the frame published. The light
// itself is pinned by ClearAirTest and AtmosphereSkyMathTest.
//
// Classification: L8 (the real Scene render path; reads the published state).
// SKIPs cleanly without a GPU context. Runs in the --olo-rhi=vulkan process too.
// =============================================================================

#include "OloEnginePCH.h"

#include "RendererAttachedTest.h"

#include "OloEngine/Atmosphere/TimeOfDaySystem.h"
#include "OloEngine/Renderer/Camera/EditorCamera.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"

#include <gtest/gtest.h>
#include <glm/glm.hpp>

namespace OloEngine::Tests
{
    class ComputedSkyScene : public RendererAttachedTest
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override
        {
            EnableRendering(64, 64);

            m_World = GetScene().CreateEntity("World");
            auto& sky = m_World.AddComponent<ProceduralSkyComponent>();
            sky.m_CubemapResolution = 32;
            auto& clouds = m_World.AddComponent<CloudscapeComponent>();
            clouds.m_Enabled = true;
            clouds.m_AffectIBL = false;
        }

        // A clock at 47 N in March that stands at this hour.
        TimeOfDayComponent& AddClock(f32 hours)
        {
            auto& clock = m_World.AddComponent<TimeOfDayComponent>();
            clock.m_Paused = true;
            clock.m_DayOfYear = 80;
            clock.m_LatitudeDegrees = 47.0f;
            clock.m_TimeOfDayHours = hours;
            return clock;
        }

        void RenderOneFrame()
        {
            EditorCamera camera(60.0f, 1.0f, 0.1f, 1000.0f);
            camera.SetViewportSize(64.0f, 64.0f);
            camera.SetPose({ 0.0f, 2.0f, 6.0f }, 0.0f, 0.0f);
            RunEditorFrames(camera, 1);
        }

        Entity m_World;
    };

    TEST_F(ComputedSkyScene, TheClocksLightIsTheOneThatLightsFogAndClouds)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        AddClock(12.0f);
        // The sun first and a fill light after it: a view yields the newest first.
        Entity sun = GetScene().CreateEntity("Sun");
        sun.AddComponent<DirectionalLightComponent>().m_CastShadows = true;
        Entity fill = GetScene().CreateEntity("Fill");
        auto& fillLight = fill.AddComponent<DirectionalLightComponent>();
        fillLight.m_CastShadows = false;
        fillLight.m_Direction = glm::vec3(1.0f, 0.0f, 0.0f);
        fillLight.m_Intensity = 0.25f;
        RenderOneFrame();

        const glm::vec3 towardSun = m_World.GetComponent<TimeOfDayComponent>().m_SunDirection;
        ASSERT_GT(towardSun.y, 0.5f);
        EXPECT_GT(glm::dot(-sun.GetComponent<DirectionalLightComponent>().m_Direction, towardSun), 0.999f) << "the clock drives the sun";
        EXPECT_FLOAT_EQ(fill.GetComponent<DirectionalLightComponent>().m_Intensity, 0.25f) << "and leaves the fill light as authored";
        EXPECT_GT(glm::dot(Renderer3D::GetCloudscapeState().SunDirection, towardSun), 0.999f) << "the clouds' sun";
        EXPECT_GT(glm::dot(-Renderer3D::GetPrimaryDirectionalLightDirection(), towardSun), 0.999f) << "the fog's sun";
    }

    // A sky without a clock, in a scene without a directional light.
    TEST_F(ComputedSkyScene, WithoutASunNothingGlowsInTheFogOrOnTheClouds)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        auto& sky = m_World.GetComponent<ProceduralSkyComponent>();
        sky.m_SunDirection = glm::vec3(0.6f, 0.8f, 0.0f);
        RenderOneFrame();
        ASSERT_TRUE(Renderer3D::GetSkyLight().Active);
        EXPECT_GT(Renderer3D::GetSkyLight().SunShare, 0.75f) << "a high sun at sea level";
        EXPECT_GT(glm::dot(-Renderer3D::GetPrimaryDirectionalLightDirection(), glm::vec3(0.6f, 0.8f, 0.0f)), 0.999f)
            << "the fog glows where the sky's sun stands";

        sky.m_SunStrength = 0.0f;
        RenderOneFrame();
        ASSERT_TRUE(Renderer3D::GetSkyLight().Active);
        EXPECT_FLOAT_EQ(Renderer3D::GetSkyLight().SunShare, 0.0f);
        FogSettings fog;
        fog.EnableScattering = true;
        fog.EnableVolumetric = true;
        FogUBOData gpu;
        gpu.PackColour(fog, Renderer3D::GetSkyLight());
        EXPECT_FLOAT_EQ(gpu.ScatterParams.w, 0.0f) << "sunlight in the fog under a black sky";
        EXPECT_FLOAT_EQ(glm::length(Renderer3D::GetCloudscapeState().SunColor), 0.0f);
        EXPECT_FLOAT_EQ(glm::length(Renderer3D::GetCloudscapeState().AmbientColor), 0.0f);
    }

    TEST_F(ComputedSkyScene, NightCloudsHaveTheNightSkysLight)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        GetScene().CreateEntity("Sun").AddComponent<DirectionalLightComponent>();
        AddClock(0.0f);
        RenderOneFrame();
        const glm::vec3 night = Renderer3D::GetCloudscapeState().AmbientColor;
        EXPECT_GT(night.b, 0.01f);
        EXPECT_LT(night.b, 0.2f);
        EXPECT_FLOAT_EQ(Renderer3D::GetCloudscapeState().NightBlend, 1.0f);

        auto& clock = m_World.GetComponent<TimeOfDayComponent>();
        clock.m_SkyExposureNight *= 0.5f;
        RenderOneFrame();
        EXPECT_NEAR(Renderer3D::GetCloudscapeState().AmbientColor.b, 0.5f * night.b, 1.0e-4f) << "half the night, half its light on the clouds";

        clock.m_SkyExposureNight = 0.0f;
        clock.m_MoonIntensityMax = 0.0f;
        RenderOneFrame();
        EXPECT_FLOAT_EQ(glm::length(Renderer3D::GetCloudscapeState().AmbientColor), 0.0f) << "clouds that glow in a black sky";
        EXPECT_FLOAT_EQ(glm::length(Renderer3D::GetCloudscapeState().SunColor), 0.0f);
    }
} // namespace OloEngine::Tests
