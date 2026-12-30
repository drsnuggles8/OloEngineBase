// OLO_TEST_LAYER: Functional

// A picture's own camera, light and weather (Scene::SetPresentationOverride, #2183) across the
// scene, the weather director, the sun and the renderer's settings: it is there while a frame is
// drawn and gone when the frame is over, so nothing the game simulates, saves or scripts sees it.

#include "OloEnginePCH.h"

#include "../FunctionalTest.h"
#include "TestTempDir.h"

#include "OloEngine/Renderer/AutoExposure.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/ScenePresentationOverride.h"
#include "OloEngine/Scene/Streaming/SceneStreamer.h"
#include "OloEngine/Scene/Streaming/StreamingVolumeComponent.h"
#include "OloEngine/Terrain/TerrainData.h"
#include "OloEngine/Terrain/TerrainDataOverlay.h"
#include "OloEngine/UI/UIDataLayer.h"

#include <glm/gtc/matrix_transform.hpp>

#include <cmath>
#include <fstream>
#include <limits>
#include <vector>

namespace OloEngine::Functional
{
    class ScenePresentationOverrideTest : public FunctionalTest
    {
      protected:
        void BuildScene() override
        {
            m_Director = GetScene().CreateEntity("Sky");
            auto& weather = m_Director.AddComponent<WeatherStateComponent>();
            weather.m_CurrentState = weather.m_TargetState = WeatherStateId::Clear;
            auto& clock = m_Director.AddComponent<TimeOfDayComponent>();
            clock.m_TimeOfDayHours = 12.0f;
            clock.m_Paused = true;
            m_Sun = GetScene().CreateEntity("Sun");
            m_Sun.AddComponent<DirectionalLightComponent>().m_Intensity = 2.5f;
            m_Eye = GetScene().CreateEntity("Eye");
            m_Eye.GetComponent<TransformComponent>().Translation = { 1.0f, 2.0f, 3.0f };
            m_Eye.AddComponent<CameraComponent>().Primary = true;
            m_Marker = GetScene().CreateEntity("Marker");
            m_Marker.GetComponent<TransformComponent>().Translation = { 5.0f, 6.0f, 7.0f };
            GetScene().OnViewportResize(1920, 1080);
        }

        void SetUp() override
        {
            FunctionalTest::SetUp();
            m_PostBefore = Renderer3D::GetPostProcessSettings();
        }

        void TearDown() override
        {
            Renderer3D::GetPostProcessSettings() = m_PostBefore;
            Renderer3D::SetFogAirLeft(1.0f);
            FunctionalTest::TearDown();
        }

        static ScenePresentationOverride Everything()
        {
            ScenePresentationOverride look;
            look.Position = { 300.0f, 80.0f, -40.0f };
            look.Orientation = glm::angleAxis(1.0f, glm::vec3(0.0f, 1.0f, 0.0f));
            look.VerticalFovRadians = 0.5f;
            look.TimeOfDayHours = 19.25f;
            look.Weather = PictureSky{ WeatherStateId::Snow, 0.9f, 0.4f, 0.75f };
            look.ExposureStops = 1.0f;
            look.DepthOfField = PictureBlur{ 25.0f, 10.0f, 6.0f };
            look.HiddenEntities.Add("Marker");
            return look;
        }

        // Every byte a save of the scene would hold.
        std::vector<u8> Saved()
        {
            return SaveGameSerializer::CaptureSceneState(GetScene());
        }

        Entity m_Director;
        Entity m_Sun;
        Entity m_Eye;
        Entity m_Marker;
        PostProcessSettings m_PostBefore;
    };

    TEST_F(ScenePresentationOverrideTest, ItIsThereWhileAFrameIsDrawnAndGoneAfterwards)
    {
        TickFor(0.5f);
        auto& scene = GetScene();
        const auto& post = Renderer3D::GetPostProcessSettings();
        Renderer3D::GetPostProcessSettings().Exposure = 0.8f;
        Renderer3D::GetPostProcessSettings().VignetteEnabled = true;
        const auto saved = Saved();
        {
            const ScopedScenePresentation shown(scene, Everything(), 2160);
            EXPECT_NEAR(m_Director.GetComponent<TimeOfDayComponent>().m_TimeOfDayHours, 19.25f, 1.0e-5f);
            EXPECT_NEAR(m_Director.GetComponent<WeatherStateComponent>().m_Blended.CloudCoverage, 0.9f, 1.0e-5f);
            EXPECT_TRUE(Renderer3D::GetPrecipitationSettings().Enabled);
            EXPECT_EQ(Renderer3D::GetPrecipitationSettings().Type, PrecipitationType::Snow);
            EXPECT_NEAR(Renderer3D::GetPrecipitationSettings().Intensity, 0.75f, 1.0e-5f);
            EXPECT_FALSE(Renderer3D::GetSnowAccumulationSettings().Enabled) << "a picture's snowfall leaves no snow";
            EXPECT_FALSE(scene.GetUIData().Enabled);
            EXPECT_NEAR(post.Exposure, 1.6f, 1.0e-5f) << "one stop over the scene's own";
            EXPECT_TRUE(post.DOFEnabled);
            EXPECT_NEAR(post.DOFBokehRadius, 12.0f, 1.0e-4f) << "the blur of a 1080-line picture, at 2160 lines";
            EXPECT_FALSE(post.VignetteEnabled);
        }
        EXPECT_NEAR(m_Director.GetComponent<TimeOfDayComponent>().m_TimeOfDayHours, 12.0f, 1.0e-6f);
        EXPECT_NEAR(m_Sun.GetComponent<DirectionalLightComponent>().m_Intensity, 2.5f, 1.0e-6f);
        EXPECT_FALSE(Renderer3D::GetPrecipitationSettings().Enabled);
        EXPECT_FALSE(scene.GetPrecipitationSettings().Enabled);
        EXPECT_TRUE(scene.GetUIData().Enabled);
        EXPECT_NEAR(post.Exposure, 0.8f, 1.0e-6f);
        EXPECT_FALSE(post.DOFEnabled);
        EXPECT_TRUE(post.VignetteEnabled);
        EXPECT_EQ(Saved(), saved);
    }

    // The air the weather leaves is the renderer's, not a setting of the scene, and in a paused
    // scene no weather step puts it right again.
    TEST_F(ScenePresentationOverrideTest, ThePicturesFogTakesNoAirFromTheGames)
    {
        TickFor(0.5f);
        // Only thicker fog than a clear day's own haze takes air.
        auto& clear = m_Director.GetComponent<WeatherStateComponent>().m_PresetClear;
        clear.FogEnabled = true;
        clear.FogDensity = 1.0e-5f;
        Renderer3D::SetFogAirLeft(0.75f);
        auto look = Everything();
        look.Weather = PictureSky{ WeatherStateId::FogBank, {}, {}, {} };
        {
            const ScopedScenePresentation shown(GetScene(), look, 1080);
            EXPECT_LT(Renderer3D::GetFogAirLeft(), 0.7f) << "the control: the picture's fog takes some";
        }
        EXPECT_NEAR(Renderer3D::GetFogAirLeft(), 0.75f, 1.0e-6f);
    }

    TEST_F(ScenePresentationOverrideTest, AFrameDrawnWithItLeavesTheSceneAsItWasAndMovesNoCamera)
    {
        TickFor(0.5f);
        auto& scene = GetScene();
        scene.SetPaused(true);
        const auto saved = Saved();
        ASSERT_TRUE(scene.SetPresentationOverride(Everything()));
        for (int i = 0; i < 5; ++i)
            scene.OnUpdateRuntimeFixed(Timestep{ 1.0f / 60.0f }, 1.0f / 60.0f);
        EXPECT_EQ(Saved(), saved);
        EXPECT_LT(glm::distance(m_Marker.GetComponent<TransformComponent>().Translation, glm::vec3(5.0f, 6.0f, 7.0f)), 1.0e-6f)
            << "a hidden entity is back in its place";
        EXPECT_LT(glm::distance(glm::vec3(scene.GetWorldTransform(static_cast<entt::entity>(m_Marker))[3]), glm::vec3(5.0f, 6.0f, 7.0f)), 1.0e-6f);

        // It was drawn from the picture's camera, though.
        const auto look = Everything();
        const glm::mat4 expected = look.Projection(1920.0f / 1080.0f) * glm::inverse(look.CameraTransform(scene));
        for (int column = 0; column < 4; ++column)
            EXPECT_LT(glm::distance(scene.GetCameraViewProjection()[column], expected[column]), 1.0e-3f);

        ASSERT_TRUE(scene.SetPresentationOverride(std::nullopt));
        scene.OnUpdateRuntimeFixed(Timestep{ 1.0f / 60.0f }, 1.0f / 60.0f);
        EXPECT_GT(glm::distance(scene.GetCameraViewProjection()[3], expected[3]), 1.0f) << "the scene's own camera again";
        EXPECT_EQ(Saved(), saved);
    }

    TEST_F(ScenePresentationOverrideTest, ItsCameraNeitherMovesTheWorldsOriginNorStreamsTheWorld)
    {
        // Both are in a save: the origin and every root's position, and what is streamed in.
        const auto regions = OloEngine::Tests::TempDir("picture-regions");
        std::ofstream(regions / "far.oloregion") << "Region: far\nRegionID: 7\nEntities: []\n";
        const glm::vec3 farAway{ 9'000.0f, 80.0f, -40.0f };
        auto& scene = GetScene();
        Entity volume = scene.CreateEntity("Far volume");
        volume.GetComponent<TransformComponent>().Translation = farAway;
        volume.AddComponent<StreamingVolumeComponent>().RegionAssetHandle = AssetHandle(7);
        scene.GetStreamingSettings().RegionDirectory = regions.string();
        scene.InitializeEditorStreamer();
        const auto* streamer = scene.GetSceneStreamer();
        ASSERT_NE(streamer, nullptr);
        ASSERT_EQ(streamer->GetRegions().size(), 1u);
        scene.GetWorldOriginSettings().Enabled = true;
        const auto frames = [&scene](const int count)
        {
            for (int i = 0; i < count; ++i)
                scene.OnUpdateRuntimeFixed(Timestep{ 1.0f / 60.0f }, 1.0f / 60.0f);
        };
        frames(3);
        scene.SetPaused(true);
        const auto saved = Saved();
        const auto streamed = [streamer]
        { return streamer->GetPendingLoadCount() + streamer->GetLoadedRegionCount(); };
        ASSERT_EQ(streamed(), 0u);

        auto look = Everything();
        look.Position = farAway;
        ASSERT_TRUE(scene.SetPresentationOverride(look));
        frames(5);
        EXPECT_LT(glm::length(scene.GetWorldOrigin()), 1.0e-6f);
        EXPECT_EQ(streamed(), 0u) << "the picture's camera loaded a part of the world";
        ASSERT_TRUE(scene.SetPresentationOverride(std::nullopt));
        EXPECT_EQ(Saved(), saved);

        // The control: the game's own camera there does both.
        scene.SetPaused(false);
        m_Eye.GetComponent<TransformComponent>().Translation = farAway;
        frames(3);
        EXPECT_GT(glm::length(scene.GetWorldOrigin()), 1'000.0f);
        EXPECT_GT(streamed(), 0u);
        scene.ShutdownEditorStreamer();
    }

    // A pause menu made of the scene's own widgets has no simulation step to wait for (#2347).
    TEST_F(ScenePresentationOverrideTest, HiddenAndShownWhilePausedTheButtonsWorkAgainWithoutAStep)
    {
        auto& scene = GetScene();
        TickFor(0.1f);
        const auto frame = [&scene]
        { scene.OnUpdateRuntimeFixed(Timestep{ 1.0f / 60.0f }, 1.0f / 60.0f); };
        scene.SetPaused(true);
        auto look = Everything();
        look.OwnView = false;
        ASSERT_TRUE(scene.SetPresentationOverride(look));
        EXPECT_TRUE(scene.HoldsUIButtons());
        frame();
        EXPECT_TRUE(scene.HoldsUIButtons()) << "the hidden interface has not seen the mouse button up";
        ASSERT_TRUE(scene.SetPresentationOverride(std::nullopt));
        frame();
        EXPECT_FALSE(scene.HoldsUIButtons());
    }

    // The scene leaves an entity out by moving it far below the world for the drawing, and a map
    // overlay's box is fitted over its terrain in the middle of that drawing (#2183, #2347).
    TEST_F(ScenePresentationOverrideTest, AMapOverlayLeftOutIsNotFittedOverItsTerrainAgain)
    {
        auto& scene = GetScene();
        Entity ground = scene.CreateEntity("Ground");
        auto& surface = ground.AddComponent<TerrainComponent>();
        surface.m_HeightScale = 100.0f;
        surface.m_TerrainData = Ref<TerrainData>::Create();
        surface.m_TerrainData->CreateFlat(5, 0.5f);
        ASSERT_TRUE(surface.m_TerrainData->GetHeightRange());
        Entity overlay = scene.CreateEntity(std::string(kTerrainOverlayEntityName));
        scene.MarkRuntimeOwned(overlay);
        overlay.SetParent(ground);
        overlay.AddComponent<DecalComponent>().m_Size = { 100.0f, 20.0f, 100.0f };
        const auto box = [&overlay]
        { return overlay.GetComponent<DecalComponent>().m_Size.y; };
        // As the scene does it round the drawing of a frame.
        const auto draw = [&](const f32 height)
        {
            auto& at = overlay.GetComponent<TransformComponent>().Translation.y;
            at = height;
            RefreshTerrainOverlays(scene);
            at = 50.0f;
        };
        draw(50.0f);
        ASSERT_NEAR(box(), 20.0f, 1.0e-4f) << "it covers the ground as it is";

        auto look = Everything();
        look.HiddenEntities.Add(FString(kTerrainOverlayEntityName));
        ASSERT_TRUE(scene.SetPresentationOverride(look));
        draw(-1.0e6f);
        EXPECT_NEAR(box(), 20.0f, 1.0e-4f) << "it reaches the ground from down there: it is in the picture";
        ASSERT_TRUE(scene.SetPresentationOverride(std::nullopt));
        draw(50.0f);
        EXPECT_NEAR(box(), 20.0f, 1.0e-4f) << "afterwards it is what it was before";

        // The control: an overlay that is shown follows its ground.
        surface.m_TerrainData->CreateFlat(5, 1.0f);
        draw(50.0f);
        EXPECT_GT(box(), 100.0f);
    }

    TEST_F(ScenePresentationOverrideTest, BrightnessWorksOnAMeasuredExposureAtItsLimitsToo)
    {
        PostProcessSettings scene;
        scene.AutoExposureEnabled = true;
        scene.AutoExposureCompensation = 3.6f;
        scene.AutoExposureMinExposure = 0.7f;
        scene.AutoExposureMaxExposure = 2.5f;
        const auto exposure = [](const PostProcessSettings& post, const f32 luminance)
        { return AutoExposure::ComputeExposure(luminance, post.AutoExposureCompensation, post.AutoExposureMinExposure, post.AutoExposureMaxExposure); };
        // A dark, an ordinary and a bright scene: the first and the last one stand at a limit.
        ASSERT_NEAR(exposure(scene, 0.001f), 2.5f, 1.0e-4f);
        ASSERT_NEAR(exposure(scene, 100.0f), 0.7f, 1.0e-4f);
        for (const f32 stops : { -2.0f, 1.0f })
        {
            auto shown = scene;
            ScenePresentationOverride look;
            look.ExposureStops = stops;
            look.ApplyTo(shown, 1080);
            for (const f32 luminance : { 0.001f, 0.8f, 100.0f })
                EXPECT_NEAR(exposure(shown, luminance) / exposure(scene, luminance), std::exp2(stops), 1.0e-3f) << luminance;
        }
    }

    // The game as it is, without its interface: for a player who records it (#2347).
    TEST_F(ScenePresentationOverrideTest, WithoutAViewOfItsOwnOnlyTheInterfaceAndTheNamedEntitiesGo)
    {
        auto& scene = GetScene();
        TickFor(0.5f);
        Renderer3D::GetPostProcessSettings().Exposure = 0.8f;
        Renderer3D::GetPostProcessSettings().VignetteEnabled = true;
        Renderer3D::GetPostProcessSettings().DOFEnabled = true;
        Entity button = scene.CreateEntity("Button");
        button.AddComponent<UIButtonComponent>().m_State = UIButtonState::Pressed;
        Entity slider = scene.CreateEntity("Slider");
        slider.AddComponent<UISliderComponent>().m_IsDragging = true;
        const glm::mat4 before = scene.GetCameraViewProjection();

        auto look = Everything();
        look.OwnView = false;
        look.Position.y = std::numeric_limits<f32>::quiet_NaN(); // not read
        ASSERT_TRUE(scene.SetPresentationOverride(look));
        EXPECT_EQ(button.GetComponent<UIButtonComponent>().m_State, UIButtonState::Normal) << "its click would complete when it is back";
        EXPECT_FALSE(slider.GetComponent<UISliderComponent>().m_IsDragging) << "it would follow the pointer without a press";
        {
            const ScopedScenePresentation shown(scene, look, 1080);
            const auto& post = Renderer3D::GetPostProcessSettings();
            EXPECT_FALSE(scene.GetUIData().Enabled);
            EXPECT_NEAR(post.Exposure, 0.8f, 1.0e-6f);
            EXPECT_TRUE(post.VignetteEnabled);
            EXPECT_TRUE(post.DOFEnabled);
            EXPECT_NEAR(m_Director.GetComponent<TimeOfDayComponent>().m_TimeOfDayHours, 12.0f, 1.0e-6f);
            EXPECT_FALSE(Renderer3D::GetPrecipitationSettings().Enabled);
        }
        EXPECT_TRUE(scene.GetUIData().Enabled);
        scene.OnUpdateRuntimeFixed(Timestep{ 1.0f / 60.0f }, 1.0f / 60.0f);
        for (int column = 0; column < 4; ++column)
            EXPECT_LT(glm::distance(scene.GetCameraViewProjection()[column], before[column]), 1.0e-4f) << "the game's own camera";
        EXPECT_LT(glm::distance(m_Marker.GetComponent<TransformComponent>().Translation, glm::vec3(5.0f, 6.0f, 7.0f)), 1.0e-6f);
    }

    TEST_F(ScenePresentationOverrideTest, RefusesWhatCannotBeDrawnAndKeepsTheLastOne)
    {
        auto& scene = GetScene();
        ASSERT_TRUE(scene.SetPresentationOverride(Everything()));
        const f32 nan = std::numeric_limits<f32>::quiet_NaN();
        std::vector<ScenePresentationOverride> bad(6, Everything());
        bad[0].Position.y = nan;
        bad[1].Orientation = glm::quat(0.0f, 0.0f, 0.0f, 0.0f);
        bad[2].FarClip = bad[2].NearClip;
        bad[3].TimeOfDayHours = 25.0f;
        bad[4].DepthOfField->RangeMetres = 0.0f;
        bad[5].Weather->Precipitation = 1.5f;
        for (const auto& look : bad)
            EXPECT_FALSE(scene.SetPresentationOverride(look));
        ASSERT_NE(scene.GetPresentationOverride(), nullptr);
        EXPECT_NEAR(scene.GetPresentationOverride()->Position.y, 80.0f, 1.0e-6f);
    }
} // namespace OloEngine::Functional
