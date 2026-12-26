// OLO_TEST_LAYER: L6
// =============================================================================
// WetGroundEvidenceTest.cpp — rain on turf, on asphalt and on snow (#2266).
//
// A flat terrain without materials, which its shaders draw as grass, and a slab of
// dark asphalt on its right half, under a low sun the camera looks into: where the
// sun mirrors, asphalt must blaze when it is wet and grass must not. With the sun
// behind the camera both only turn darker. Rain is the scene's WeatherStateComponent.
//
// This is what the callers of atmosphereApplyWetness say about their surface; the
// function itself is pinned by WetSurfaceTest in PbrPropertyTests.cpp.
//
// Evidence PNGs: WetGround_<Backend>_<Path>_<Ground>_<Dry|Wet>_<IntoSun|SunBehind>.png
// under OloEditor/assets/tests/visual/.
// =============================================================================
#include "OloEnginePCH.h"

#include "RendererAttachedTest.h"
#include "RenderPropertyTest.h"
#include "TestPaths.h"
#include "TestRenderBackend.h"

#include "OloEngine/Renderer/Camera/EditorCamera.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Terrain/TerrainData.h"
#include "OloEngine/Terrain/TerrainMaterial.h"

#include <gtest/gtest.h>
#include <stb_image/stb_image_write.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <numeric>
#include <string>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        constexpr u32 kWidth = 480;
        constexpr u32 kHeight = 360;
        constexpr f32 kPitch = 0.4f; // of the camera and of the sun

        // Mean Rec. 709 luma, 0..255, of the ground left (turf) and right (asphalt) of the
        // picture's middle, where the sun mirrors.
        // The brightest are the glints of a rough film: a hundredth of the pixels is brighter still.
        struct Sides
        {
            f64 Turf = 0.0;
            f64 Asphalt = 0.0;
            f64 TurfBrightest = 0.0;
            f64 AsphaltBrightest = 0.0;
        };

        void Measure(const std::vector<u8>& rgba, u32 x0, u32 x1, f64& mean, f64& brightest)
        {
            std::vector<f64> lumas;
            for (u32 y = kHeight / 2 - 30; y < kHeight / 2 + 30; ++y)
            {
                for (u32 x = x0; x < x1; ++x)
                {
                    const sizet i = (static_cast<sizet>(y) * kWidth + x) * 4;
                    lumas.push_back(0.2126 * rgba[i] + 0.7152 * rgba[i + 1] + 0.0722 * rgba[i + 2]);
                }
            }
            mean = std::accumulate(lumas.begin(), lumas.end(), 0.0) / static_cast<f64>(lumas.size());
            std::ranges::sort(lumas);
            brightest = lumas[lumas.size() * 99 / 100];
        }
    } // namespace

    class WetGroundEvidence : public RendererAttachedTest, public ::testing::WithParamInterface<RenderingPath>
    {
      protected:
        Entity m_Sun;
        Entity m_Weather;
        EditorCamera m_Camera{ 50.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.1f, 300.0f };

        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override
        {
            EnableRendering(kWidth, kHeight);
            Renderer3D::GetPostProcessSettings() = PostProcessSettings{};
            auto& pp = Renderer3D::GetPostProcessSettings();
            pp.BloomEnabled = false;
            pp.AutoExposureEnabled = false;
            pp.SSAOEnabled = false;
            pp.GTAOEnabled = false;
            auto& rs = Renderer3D::GetRendererSettings();
            rs.Path = GetParam();
            rs.ForwardPlusAutoSwitch = false;
            rs.EditorDebugDrawsEnabled = false;
            rs.ShowGrid = false;
            rs.ShowWorldAxisHelper = false;
            rs.ShowCameraFrustums = false;
            Renderer3D::ApplyRendererSettings();

            m_Sun = GetScene().CreateEntity("Sun");
            auto& light = m_Sun.AddComponent<DirectionalLightComponent>();
            light.m_Intensity = 1.0f;
            light.m_CastShadows = false;

            m_Weather = GetScene().CreateEntity("Weather");
            auto& weather = m_Weather.AddComponent<WeatherStateComponent>();
            weather.m_WetnessRiseRate = 0.0f; // holds what the test sets
            weather.m_WetnessDryRate = 0.0f;

            Entity ground = GetScene().CreateEntity("Turf");
            auto& terrain = ground.AddComponent<TerrainComponent>();
            terrain.m_WorldSizeX = 64.0f;
            terrain.m_WorldSizeZ = 64.0f;
            terrain.m_HeightScale = 1.0f;
            terrain.m_CollisionEnabled = false;
            terrain.m_TerrainData = Ref<TerrainData>::Create();
            terrain.m_TerrainData->CreateFlat(65, 0.0f);
            terrain.m_Material = Ref<TerrainMaterial>::Create();
            ground.GetComponent<TransformComponent>().Translation = { -32.0f, 0.0f, -32.0f };

            Entity slab = GetScene().CreateEntity("Asphalt");
            auto& transform = slab.GetComponent<TransformComponent>();
            transform.Translation = { 16.0f, 0.0f, 0.0f };
            transform.Scale = { 32.0f, 0.1f, 64.0f };
            auto& mesh = slab.AddComponent<MeshComponent>();
            mesh.m_Primitive = MeshPrimitive::Cube;
            mesh.m_MeshSource = MeshPrimitives::CreateCube()->GetMeshSource();
            auto& material = slab.AddComponent<MaterialComponent>().m_Material;
            material.SetBaseColorFactor(glm::vec4(0.06f, 0.06f, 0.06f, 1.0f));
            material.SetMetallicFactor(0.0f);
            material.SetRoughnessFactor(0.9f);

            m_Camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
            m_Camera.SetPose({ 0.0f, 6.0f, 14.0f }, 0.0f, kPitch); // along -Z
        }

        [[nodiscard]] Sides Capture(const std::string& ground, bool wet, bool intoSun)
        {
            m_Weather.GetComponent<WeatherStateComponent>().m_Wetness = wet ? 1.0f : 0.0f;
            m_Sun.GetComponent<DirectionalLightComponent>().m_Direction = { 0.0f, -std::sin(kPitch), std::cos(kPitch) * (intoSun ? 1.0f : -1.0f) };
            RunEditorFrames(m_Camera, 8, 0.0f);
            std::vector<u8> pixels;
            u32 width = 0;
            u32 height = 0;
            EXPECT_TRUE(ReadbackComposite(pixels, width, height));
            EXPECT_EQ(width, kWidth);
            EXPECT_EQ(height, kHeight);
            if (width != kWidth || height != kHeight || pixels.size() < static_cast<sizet>(kWidth) * kHeight * 4)
                return {};
            const std::string name = TestRenderBackend::EvidenceName("WetGround") + ToToken(GetParam()) + "_" + ground +
                                     (wet ? "_Wet" : "_Dry") + (intoSun ? "_IntoSun" : "_SunBehind");
            const auto directory = std::filesystem::path(OLO_TEST_EDITOR_ROOT) / "assets/tests/visual";
            std::filesystem::create_directories(directory);
            stbi_flip_vertically_on_write(1);
            EXPECT_NE(stbi_write_png((directory / (name + ".png")).string().c_str(), static_cast<int>(width), static_cast<int>(height), 4,
                                     pixels.data(), static_cast<int>(width * 4)),
                      0);
            stbi_flip_vertically_on_write(0);
            Sides sides;
            Measure(pixels, kWidth / 2 - 70, kWidth / 2 - 10, sides.Turf, sides.TurfBrightest);
            Measure(pixels, kWidth / 2 + 10, kWidth / 2 + 70, sides.Asphalt, sides.AsphaltBrightest);
            std::cout << "[WetGround] " << name << " turf=" << sides.Turf << " asphalt=" << sides.Asphalt << " brightest=" << sides.TurfBrightest << '/' << sides.AsphaltBrightest << '\n';
            return sides;
        }
    };

    TEST_P(WetGroundEvidence, AsphaltShinesAndTurfOnlyDarkens)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const Sides dry = Capture("Bare", false, true);
        const Sides wet = Capture("Bare", true, true);
        ASSERT_GT(dry.Turf, 5.0) << "nothing was drawn";
        ASSERT_GT(dry.Asphalt, 5.0) << "nothing was drawn";
        EXPECT_GT(wet.Asphalt, dry.Asphalt * 1.5) << "wet asphalt does not mirror the sun";
        EXPECT_LT(wet.Turf, dry.Turf * 1.05) << "wet turf shines";

        const Sides dryBehind = Capture("Bare", false, false);
        const Sides wetBehind = Capture("Bare", true, false);
        EXPECT_LT(wetBehind.Turf, dryBehind.Turf * 0.98) << "wet turf is as light as dry turf";
        EXPECT_LT(wetBehind.Asphalt, dryBehind.Asphalt * 0.95) << "wet asphalt is as light as dry asphalt";
    }

    // Snow covers both: neither may shine, though asphalt lies under one of them.
    TEST_P(WetGroundEvidence, SnowSoaksOnWhateverItLies)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const SnowSettings saved = Renderer3D::GetSnowSettings();
        auto& snow = Renderer3D::GetSnowSettings();
        snow = SnowSettings{};
        snow.Enabled = true;
        snow.HeightStart = -20.0f;
        snow.HeightFull = -10.0f;
        snow.SparkleIntensity = 0.0f;
        const Sides dry = Capture("Snow", false, true);
        const Sides wet = Capture("Snow", true, true);
        Renderer3D::GetSnowSettings() = saved;
        ASSERT_GT(dry.Turf, 60.0) << "no snow was drawn";
        ASSERT_GT(dry.Asphalt, 60.0) << "no snow was drawn";
        EXPECT_LT(wet.TurfBrightest, dry.TurfBrightest * 1.15) << "wet snow on turf glitters";
        EXPECT_LT(wet.AsphaltBrightest, dry.AsphaltBrightest * 1.15) << "wet snow on asphalt glitters";
    }

    INSTANTIATE_TEST_SUITE_P(AllPaths, WetGroundEvidence,
                             ::testing::Values(RenderingPath::Forward, RenderingPath::ForwardPlus, RenderingPath::Deferred),
                             [](const ::testing::TestParamInfo<RenderingPath>& info)
                             { return std::string(ToToken(info.param)); });
} // namespace OloEngine::Tests
