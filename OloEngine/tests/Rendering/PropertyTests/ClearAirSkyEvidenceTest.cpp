// OLO_TEST_LAYER: L8
// =============================================================================
// ClearAirSkyEvidenceTest.cpp — a day lit by the air, in the finished frame
// (issue #2190).
//
// A snow field with a wall, a hut and hills at two and nine kilometres, under a
// clock at 47 N in March. Per rendering path, on the backend of the process:
//
//   1. THE RATIO. Snow in the sun against snow in the shade, read from the frame
//      through a linear curve. On a clear alpine day the sun gives a surface that
//      faces it 7 to 10 times what the sky sheds on level ground: measured on the
//      level snow round the wall. Then on a board that faces the sun, half of it in
//      the shade: that one sees the glow round the sun and the lit land, and must
//      get what the model's light adds up to on it. This is the whole chain at once:
//      directional light, cube map, convolution and shading.
//   2. THE PICTURES at noon, in the evening, under an overcast sky and at night,
//      with ACES at the strength and exposure the guide names. Loose contracts on
//      what must be true of any clear day: blue overhead, no pink edge at noon,
//      warm toward a low sun, grey and shadowless when overcast, and far hills
//      that end in the colour of the sky behind them.
//
//   3. THE CLOUDS under a closed cover are as bright as the light they send down: the sky
//      looks the same with the volumetric deck before it as without.
//
// Evidence: OloEditor/assets/tests/visual/ClearAirSky_<Backend>_<Path>_<cell>.png
// (git-ignored). Look at them beside photographs. Runs in the --olo-rhi=vulkan
// process too.
//
// Classification: L8 (full pipeline through the real Scene render path, readback
// + PNG). SKIPs cleanly without a GPU context.
// =============================================================================

#include "OloEnginePCH.h"

#include "RendererAttachedTest.h"
#include "TestRenderBackend.h"

#include "OloEngine/Atmosphere/ClearAir.h"
#include "OloEngine/Atmosphere/TimeOfDaySystem.h"
#include "OloEngine/Atmosphere/WeatherSystem.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Utils/PlatformUtils.h"

#include <gtest/gtest.h>
#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>
#include <stb_image/stb_image_write.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        constexpr u32 kWidth = 640;
        constexpr u32 kHeight = 360;
        constexpr f32 kStrength = 5.9f; // times an exposure of 0.75: 4.4
        constexpr glm::vec3 kSnow(0.9f, 0.915f, 0.935f);

        [[nodiscard]] const char* PathName(RenderingPath path)
        {
            switch (path)
            {
                case RenderingPath::Forward:
                    return "Forward";
                case RenderingPath::ForwardPlus:
                    return "ForwardPlus";
                case RenderingPath::Deferred:
                    return "Deferred";
                default:
                    return "Other";
            }
        }

        struct Region
        {
            u32 X0, Y0, X1, Y1; // of the picture as it is seen: row 0 is the top
        };

        [[nodiscard]] glm::dvec3 Mean(const std::vector<u8>& topDown, const Region& r)
        {
            glm::dvec3 sum(0.0);
            for (u32 y = r.Y0; y < r.Y1; ++y)
                for (u32 x = r.X0; x < r.X1; ++x)
                {
                    const sizet at = (static_cast<sizet>(y) * kWidth + x) * 4u;
                    sum += glm::dvec3(topDown[at], topDown[at + 1], topDown[at + 2]);
                }
            return sum / (static_cast<f64>(r.X1 - r.X0) * static_cast<f64>(r.Y1 - r.Y0));
        }

        [[nodiscard]] f64 Luma(const glm::dvec3& c)
        {
            return 0.2126 * c.r + 0.7152 * c.g + 0.0722 * c.b;
        }

        void WriteEvidence(const std::string& name, const std::vector<u8>& topDown)
        {
            const std::filesystem::path dir = std::filesystem::path("assets") / "tests" / "visual";
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            const std::string file = (dir / (name + ".png")).string();
            EXPECT_NE(::stbi_write_png(file.c_str(), static_cast<int>(kWidth), static_cast<int>(kHeight), 4, topDown.data(), static_cast<int>(kWidth) * 4), 0)
                << "could not write " << file;
        }
    } // namespace

    class ClearAirSkyEvidence : public RendererAttachedTest, public ::testing::WithParamInterface<RenderingPath>
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void SetUp() override
        {
            // The weather director writes the process-wide renderer settings.
            m_SavedFog = Renderer3D::GetFogSettings();
            m_SavedWind = Renderer3D::GetWindSettings();
            m_SavedPrecipitation = Renderer3D::GetPrecipitationSettings();
            m_SavedSnowAccumulation = Renderer3D::GetSnowAccumulationSettings();
            RendererAttachedTest::SetUp();
        }

        void TearDown() override
        {
            Time::ClearMockTime();
            RendererAttachedTest::TearDown();
            Renderer3D::GetFogSettings() = m_SavedFog;
            Renderer3D::GetWindSettings() = m_SavedWind;
            Renderer3D::GetPrecipitationSettings() = m_SavedPrecipitation;
            Renderer3D::GetSnowAccumulationSettings() = m_SavedSnowAccumulation;
        }

        void BuildScene() override
        {
            EnableRendering(kWidth, kHeight);

            auto& rs = Renderer3D::GetRendererSettings();
            rs.Path = GetParam();
            rs.ShowGrid = false;
            auto& pp = Renderer3D::GetPostProcessSettings();
            pp.AutoExposureEnabled = false;
            pp.BloomEnabled = false;
            Renderer3D::ApplyRendererSettings();
            Time::SetMockTime(10.0f);

            m_Camera = GetScene().CreateEntity("Camera");
            auto& cam = m_Camera.AddComponent<CameraComponent>();
            cam.Primary = true;
            cam.Camera.SetPerspective(glm::radians(50.0f), 0.5f, 60000.0f);
            cam.Camera.SetViewportSize(kWidth, kHeight);

            m_Sun = GetScene().CreateEntity("Sun");
            auto& light = m_Sun.AddComponent<DirectionalLightComponent>();
            light.m_CastShadows = true;
            light.m_MaxShadowDistance = 200.0f;
            auto& sky = m_Sun.AddComponent<ProceduralSkyComponent>();
            sky.m_CubemapResolution = 128;
            sky.m_Turbidity = 2.2f;
            sky.m_GroundBrightness = 0.6f;
            sky.m_AltitudeMetres = 1500.0f;
            auto& tod = m_Sun.AddComponent<TimeOfDayComponent>();
            tod.m_Paused = true;
            tod.m_DayOfYear = 80;
            tod.m_LatitudeDegrees = 47.0f;
            tod.m_TimeOfDayHours = 12.0f;
            tod.m_SunIntensityMax = kStrength;

            AddShape("Snow", MeshPrimitive::Plane, { 0, 0, 0 }, { 60000, 1, 60000 }, kSnow);
            AddShape("Wall", MeshPrimitive::Cube, { 0, 5, 0 }, { 24, 10, 1 }, { 0.45f, 0.42f, 0.38f });
            AddShape("Hut", MeshPrimitive::Cube, { 34, 4, 26 }, { 10, 8, 8 }, { 0.30f, 0.17f, 0.10f });
            // Hills to the south (under the noon sun is -Z) and to the west.
            // The west hill stands beside the evening sun, not before it.
            AddShape("Near hill", MeshPrimitive::Sphere, { -900, -650, -2000 }, { 900, 900, 900 }, kSnow);
            AddShape("Far hill", MeshPrimitive::Sphere, { 2600, -3400, -9000 }, { 4300, 4300, 4300 }, kSnow);
            AddShape("West hill", MeshPrimitive::Sphere, { -9000, -3400, -5500 }, { 4300, 4300, 4300 }, kSnow);
        }

        Entity AddShape(const char* name, MeshPrimitive primitive, const glm::vec3& at, const glm::vec3& scale, const glm::vec3& colour)
        {
            Entity entity = GetScene().CreateEntity(name);
            auto& transform = entity.GetComponent<TransformComponent>();
            transform.Translation = at;
            transform.Scale = scale;
            auto& mesh = entity.AddComponent<MeshComponent>();
            mesh.m_Primitive = primitive;
            Ref<Mesh> source = primitive == MeshPrimitive::Plane ? MeshPrimitives::CreatePlane()
                                                                 : (primitive == MeshPrimitive::Sphere ? MeshPrimitives::CreateSphere() : MeshPrimitives::CreateCube());
            if (source)
                mesh.m_MeshSource = source->GetMeshSource();
            auto& material = entity.AddComponent<MaterialComponent>().m_Material;
            material.SetBaseColorFactor(glm::vec4(colour, 1.0f));
            material.SetMetallicFactor(0.0f);
            material.SetRoughnessFactor(1.0f);
            return entity;
        }

        void Aim(const glm::vec3& eye, const glm::vec3& target, const glm::vec3& up = glm::vec3(0.0f, 1.0f, 0.0f))
        {
            auto& transform = m_Camera.GetComponent<TransformComponent>();
            transform.Translation = eye;
            transform.SetRotation(glm::quatLookAt(glm::normalize(target - eye), up));
        }

        // Top-down rows of the frame after `frames` frames.
        void Render(std::vector<u8>& out, u32 frames = 4)
        {
            RunFrames(frames);
            std::vector<u8> bottomUp;
            u32 width = 0;
            u32 height = 0;
            ASSERT_TRUE(ReadbackComposite(bottomUp, width, height));
            ASSERT_EQ(width, kWidth);
            ASSERT_EQ(height, kHeight);
            const sizet row = static_cast<sizet>(kWidth) * 4u;
            out.resize(bottomUp.size());
            for (u32 y = 0; y < kHeight; ++y)
                std::copy_n(bottomUp.data() + static_cast<sizet>(kHeight - 1u - y) * row, row, out.data() + static_cast<sizet>(y) * row);
        }

        void Haze(f32 density)
        {
            FogSettings fog;
            fog.Enabled = density > 0.0f;
            fog.Mode = FogMode::Exponential;
            fog.Density = density;
            fog.HeightFalloff = 0.0f;
            GetScene().GetFogSettings() = fog;
            Renderer3D::GetFogSettings() = fog;
        }

        Entity m_Camera;
        Entity m_Sun;
        FogSettings m_SavedFog;
        WindSettings m_SavedWind;
        PrecipitationSettings m_SavedPrecipitation;
        SnowAccumulationSettings m_SavedSnowAccumulation;
    };

    TEST_P(ClearAirSkyEvidence, TheSunGivesSevenToTenTimesTheSkysLight)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        auto& pp = Renderer3D::GetPostProcessSettings();
        pp.Tonemap = TonemapOperator::None; // clamp, then gamma 2.2: what was drawn can be read back
        pp.Exposure = 0.35f;
        Haze(0.0f);
        // Straight down on the wall. Up in the picture is -Z, where the noon sun stands.
        Aim({ 0.0f, 60.0f, 0.0f }, { 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, -1.0f });
        std::vector<u8> picture;
        ASSERT_NO_FATAL_FAILURE(Render(picture, 6));

        const auto& tod = m_Sun.GetComponent<TimeOfDayComponent>();
        const f32 elevation = glm::radians(tod.m_SunElevationDegrees);
        ASSERT_NEAR(tod.m_SunElevationDegrees, 43.0f, 3.0f);
        const bool sunIsUpInThePicture = tod.m_SunDirection.z < 0.0f;
        // 60 m up with 50 degrees of view: 360 rows are 56 m.
        const f32 rowsPerMetre = static_cast<f32>(kHeight) / (2.0f * 60.0f * std::tan(glm::radians(25.0f)));
        const auto rowAt = [&](f32 metresTowardTheSun)
        { return static_cast<u32>(static_cast<f32>(kHeight) * 0.5f - (sunIsUpInThePicture ? 1.0f : -1.0f) * metresTowardTheSun * rowsPerMetre); };
        const auto strip = [&](f32 metres)
        { return Region{ kWidth / 2u - 30u, rowAt(metres) - 4u, kWidth / 2u + 30u, rowAt(metres) + 4u }; };
        // The wall is 10 m high: its shade reaches 10.7 m at 43 degrees.
        const auto linear = [](const glm::dvec3& c)
        { return glm::pow(c / 255.0, glm::dvec3(2.2)); };
        const f64 lit = Luma(linear(Mean(picture, strip(16.0f))));
        const f64 shade = Luma(linear(Mean(picture, strip(-5.0f))));
        const std::string name = TestRenderBackend::EvidenceName("ClearAirSky") + PathName(GetParam());
        WriteEvidence(name + "_Ratio", picture);
        ASSERT_GT(shade, 0.001) << "no light in the shade";
        ASSERT_LT(lit, 0.95) << "the lit snow is clipped, so its brightness is not known";
        const f64 ratio = (lit / shade - 1.0) / std::sin(elevation);
        std::cout << "[ClearAirSky] " << name << ": lit " << lit << ", shade " << shade << ", sun on a surface facing it over the sky on level ground " << ratio << '\n';
        EXPECT_GE(ratio, 7.0);
        EXPECT_LE(ratio, 10.0);

        // ---- The board that faces the sun ----
        // 8 m up beside the wall. A second one, 14 m toward the sun, shades its right half.
        const glm::vec3 towardSun = tod.m_SunDirection;
        const glm::vec3 board(-34.0f, 8.0f, 0.0f);
        const glm::quat facing = glm::quatLookAt(-towardSun, glm::vec3(0.0f, 1.0f, 0.0f)); // local +Z toward the sun
        AddShape("Board", MeshPrimitive::Cube, board, { 12.0f, 12.0f, 0.4f }, kSnow).GetComponent<TransformComponent>().SetRotation(facing);
        AddShape("Shade", MeshPrimitive::Cube, board + towardSun * 14.0f + glm::vec3(6.0f, 0.0f, 0.0f), { 12.0f, 16.0f, 0.4f }, kSnow)
            .GetComponent<TransformComponent>()
            .SetRotation(facing);
        Aim({ board.x, 60.0f, 0.0f }, { board.x, 0.0f, 0.0f }, { 0.0f, 0.0f, -1.0f });
        ASSERT_NO_FATAL_FAILURE(Render(picture, 6));
        WriteEvidence(name + "_RatioFacingTheSun", picture);
        const f32 columnsPerMetre = static_cast<f32>(kHeight) / (2.0f * (60.0f - board.y) * std::tan(glm::radians(25.0f)));
        const auto patch = [&](f32 metresRight)
        {
            const auto column = static_cast<u32>(static_cast<f32>(kWidth) * 0.5f + metresRight * columnsPerMetre);
            return Region{ column - 7u, kHeight / 2u - 7u, column + 7u, kHeight / 2u + 7u };
        };
        const f64 boardLit = Luma(linear(Mean(picture, patch(-3.0f))));
        const f64 boardShade = Luma(linear(Mean(picture, patch(3.0f))));
        ASSERT_GT(boardShade, 0.001) << "no light in the shade";
        ASSERT_LT(boardLit, 0.95) << "clipped";
        const f64 boardRatio = boardLit / boardShade - 1.0;

        // What the model sheds on it, added up over the sky and over the land.
        const ClearAir::Air air = TimeOfDaySystem::GatherAir(GetScene(), 60.0f);
        const ClearAir::SkyTable table = ClearAir::MixSkyTable(air, elevation);
        constexpr u32 kDirections = 8192;
        f64 fromSky = 0.0;
        f64 fromLand = 0.0;
        for (u32 i = 0; i < kDirections; ++i)
        {
            const f32 up = 1.0f - 2.0f * (static_cast<f32>(i) + 0.5f) / static_cast<f32>(kDirections);
            const f32 turn = (static_cast<f32>(i) + 0.5f) * glm::pi<f32>() * (3.0f - std::sqrt(5.0f));
            const f32 level = std::sqrt(1.0f - up * up);
            const glm::vec3 direction(level * std::cos(turn), up, level * std::sin(turn));
            const f64 light = Luma(glm::dvec3(ClearAir::SkyRadiance(table, direction, towardSun))) * std::max(glm::dot(direction, towardSun), 0.0f);
            (up > 0.0f ? fromSky : fromLand) += light * 4.0 * glm::pi<f64>() / kDirections;
        }
        const f64 fromSun = Luma(glm::dvec3(ClearAir::Sunlight(air, elevation)));
        const f64 expected = fromSun / (fromSky + fromLand);
        std::cout << "[ClearAirSky] " << name << ": on a board facing the sun, sun over everything else " << boardRatio << " (the model: " << expected
                  << "; over the sky without the land " << fromSun / fromSky << ")\n";
        EXPECT_NEAR(boardRatio, expected, 0.12 * expected);
    }

    TEST_P(ClearAirSkyEvidence, NoonEveningOvercastAndNight)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const std::string name = TestRenderBackend::EvidenceName("ClearAirSky") + PathName(GetParam());
        auto& pp = Renderer3D::GetPostProcessSettings();
        pp.Tonemap = TonemapOperator::ACES;
        pp.Exposure = 0.75f;
        auto& tod = m_Sun.GetComponent<TimeOfDayComponent>();
        constexpr Region kTop{ 60, 4, 580, 44 };
        constexpr Region kLowSky{ 60, 118, 200, 132 };
        constexpr Region kSnow{ 20, 320, 620, 356 };

        // Noon, away from the sun and toward it, with the haze of a clear day.
        Haze(4.0e-5f);
        std::vector<u8> noon;
        Aim({ -20.0f, 9.0f, -46.0f }, { 6.0f, 9.0f, 0.0f });
        ASSERT_NO_FATAL_FAILURE(Render(noon));
        WriteEvidence(name + "_NoonFromTheSun", noon);
        const glm::dvec3 top = Mean(noon, kTop);
        const glm::dvec3 low = Mean(noon, kLowSky);
        EXPECT_GT(top.b, 1.35 * top.r) << "blue overhead";
        EXPECT_GE(low.b, low.g) << "no pink edge at noon";
        EXPECT_GE(low.g, low.r) << "no pink edge at noon";
        EXPECT_GT(Luma(low), Luma(top)) << "brighter at the horizon";
        EXPECT_GT(Luma(Mean(noon, kSnow)), 185.0) << "snow in the noon sun is white";

        std::vector<u8> hills;
        Aim({ 30.0f, 12.0f, 46.0f }, { 2.0f, 40.0f, -400.0f });
        ASSERT_NO_FATAL_FAILURE(Render(hills));
        WriteEvidence(name + "_NoonTowardTheSun", hills);

        // Evening: the sun three degrees up in the west.
        std::vector<u8> evening;
        tod.m_TimeOfDayHours = 17.7f;
        Aim({ 40.0f, 9.0f, 18.0f }, { 0.0f, 12.0f, 14.0f });
        ASSERT_NO_FATAL_FAILURE(Render(evening));
        WriteEvidence(name + "_Evening", evening);
        const glm::dvec3 toward = Mean(evening, { 260, 110, 380, 150 });
        EXPECT_GT(toward.r, 1.1 * toward.b) << "warm toward a low sun";
        EXPECT_LT(Luma(Mean(evening, kSnow)), Luma(Mean(noon, kSnow))) << "and darker than noon";

        // Overcast at noon: the clouds keep nine tenths of the sun.
        std::vector<u8> overcast;
        tod.m_TimeOfDayHours = 12.0f;
        auto& weather = m_Sun.AddComponent<WeatherStateComponent>();
        weather.m_PresetOvercast.SunDimming = 0.92f;
        weather.m_PresetOvercast.FogDensity = 1.2e-4f;
        weather.m_PresetOvercast.FogHeightFalloff = 0.0f;
        weather.m_CurrentState = weather.m_TargetState = WeatherStateId::Overcast;
        WeatherSystem::ApplyImmediate(GetScene());
        Aim({ -20.0f, 9.0f, -46.0f }, { 6.0f, 9.0f, 0.0f });
        ASSERT_NO_FATAL_FAILURE(Render(overcast));
        WriteEvidence(name + "_Overcast", overcast);
        const glm::dvec3 grey = Mean(overcast, kTop);
        // Light under clouds is that of a body at 6000 to 7500 K. A camera set to 5500 K shows it a
        // little cool: 7 to 22 % between red and blue. The clear sky above shows 30 % and more.
        EXPECT_LT(std::abs(grey.b - grey.r), 0.22 * Luma(grey)) << "a grey sky";
        EXPECT_LT((grey.b - grey.r) / Luma(grey), 0.6 * (top.b - top.r) / Luma(top)) << "and much greyer than the clear one";
        EXPECT_LT(Luma(Mean(overcast, kSnow)), Luma(Mean(noon, kSnow)));
        EXPECT_GT(Luma(Mean(overcast, kSnow)), 60.0) << "an overcast noon is still day";
        GetScene().GetAllEntitiesWith<WeatherStateComponent>().get<WeatherStateComponent>(m_Sun).m_Enabled = false;

        std::vector<u8> night;
        tod.m_TimeOfDayHours = 0.0f;
        Haze(4.0e-5f);
        ASSERT_NO_FATAL_FAILURE(Render(night));
        WriteEvidence(name + "_Night", night);
        EXPECT_LT(Luma(Mean(night, kTop)), 0.5 * Luma(top));
        EXPECT_LT(Luma(Mean(night, kLowSky)), 0.5 * Luma(low)) << "the haze is the night's, not a daylight grey";
        std::cout << "[ClearAirSky] " << name << ": noon sky " << top.r << ',' << top.g << ',' << top.b << ", horizon " << low.r << ',' << low.g << ','
                  << low.b << ", snow " << Luma(Mean(noon, kSnow)) << "; evening toward the sun " << toward.r << ',' << toward.g << ',' << toward.b
                  << "; overcast " << grey.r << ',' << grey.g << ',' << grey.b << ", snow " << Luma(Mean(overcast, kSnow)) << "; night sky "
                  << Luma(Mean(night, kTop)) << '\n';
    }

    TEST_P(ClearAirSkyEvidence, AClosedDeckIsAsBrightAsTheLightItSendsDown)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        auto& pp = Renderer3D::GetPostProcessSettings();
        pp.Tonemap = TonemapOperator::None; // clamp, then gamma 2.2: what was drawn can be read back
        pp.Exposure = 0.3f;
        auto& weather = m_Sun.AddComponent<WeatherStateComponent>();
        weather.m_PresetOvercast.SunDimming = 0.95f;
        weather.m_PresetOvercast.CloudCoverage = 1.0f;
        weather.m_PresetOvercast.FogEnabled = false;
        weather.m_CurrentState = weather.m_TargetState = WeatherStateId::Overcast;
        WeatherSystem::ApplyImmediate(GetScene());
        Aim({ -20.0f, 9.0f, -46.0f }, { 6.0f, 24.0f, 0.0f });
        const auto linear = [](const glm::dvec3& c)
        { return Luma(glm::pow(c / 255.0, glm::dvec3(2.2))); };
        constexpr Region kSky{ 60, 4, 580, 80 };
        constexpr Region kGround{ 20, 340, 620, 358 };

        std::vector<u8> picture;
        ASSERT_NO_FATAL_FAILURE(Render(picture, 6));
        const f64 without = linear(Mean(picture, kSky));
        const f64 snow = linear(Mean(picture, kGround));
        auto& clouds = m_Sun.AddComponent<CloudscapeComponent>();
        clouds.m_Enabled = true;
        clouds.m_AffectIBL = false;
        ASSERT_NO_FATAL_FAILURE(Render(picture, 12)); // the temporal blend settles
        const f64 with = linear(Mean(picture, kSky));
        const std::string name = TestRenderBackend::EvidenceName("ClearAirSky") + PathName(GetParam());
        WriteEvidence(name + "_ClosedDeck", picture);
        std::cout << "[ClearAirSky] " << name << ": closed cover " << without << ", with the deck before it " << with << ", snow " << snow << '\n';
        ASSERT_GT(without, 0.02);
        ASSERT_LT(with, 0.95) << "clipped";
        EXPECT_GT(with, 0.75 * without);
        EXPECT_LT(with, 1.35 * without) << "a deck brighter than its light makes the snow below look dark";
        EXPECT_NE(with, without) << "no deck was drawn";
    }

    INSTANTIATE_TEST_SUITE_P(AllPaths, ClearAirSkyEvidence,
                             ::testing::Values(RenderingPath::Forward, RenderingPath::ForwardPlus, RenderingPath::Deferred),
                             [](const ::testing::TestParamInfo<RenderingPath>& info)
                             { return std::string(PathName(info.param)); });
} // namespace OloEngine::Tests
