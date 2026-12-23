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
} // namespace OloEngine::Tests
