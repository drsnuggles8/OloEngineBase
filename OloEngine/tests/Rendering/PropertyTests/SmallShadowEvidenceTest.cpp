// OLO_TEST_LAYER: L8
// =============================================================================
// SmallShadowEvidenceTest.cpp
//
// Small things close to a wall keep their shadow in a scene that is kilometres
// deep (#2215). The KESTREL valley (near 0.5 m, shadows to 1800 m) drew its
// door lamps, skis and signs without one: the first cascade reached 93 m, and
// the bias that cleared its 6 cm texels let half a metre of light through.
//
// THE CLAIMS, on real pixels, on every rendering path and both backends:
//   1. With the valley's old bias a lamp 35 cm in front of its wall throws no
//      shadow (the control: without it, claim 2 could pass on an empty scene).
//   2. With a first cascade of 25 m and an offset in texels it does, where the
//      sun puts it, and so does a ski 20 cm from the wall.
//   3. The small offset leaves flat ground clean under a sun 15 degrees high:
//      the frame is the one without shadows. With no offset it is not.
//
// The numbers behind it are CascadeLayoutTest's.
// =============================================================================

#include "OloEnginePCH.h"

#include "RendererAttachedTest.h"
#include "TestRenderBackend.h"

#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Renderer/Shadow/ShadowMap.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"

#include <gtest/gtest.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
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
        constexpr u32 kSize = 256; // small: this also runs on software Vulkan in CI
        constexpr f32 kNear = 0.5f;
        constexpr f32 kFar = 5000.0f;
        constexpr f32 kFov = 46.0f;
        constexpr u32 kSettleFrames = 4;
        // Late morning in March, as the valley has it: towards the sun.
        const glm::vec3 kMorning = glm::normalize(glm::vec3(0.2575f, 0.5781f, 0.7742f));
        const glm::vec3 kLowSun = glm::normalize(glm::vec3(0.55f, 0.2679f * std::sqrt(0.55f * 0.55f + 0.8f * 0.8f), 0.8f));

        // The wall's face is the plane z = 0. A lamp shade 35 cm in front of it, a ski 20 cm.
        const glm::vec3 kLamp(0.0f, 2.6f, 0.35f);
        const glm::vec3 kSki(1.0f, 1.2f, 0.2f);

        struct Bias
        {
            const char* Name;
            f32 FirstCascade;
            f32 DepthTexels;
            f32 NormalMetres;
            f32 NormalTexels;
        };
        constexpr Bias kOld{ "Off", 0.0f, 8.0f, 0.1f, 0.0f };
        constexpr Bias kNew{ "", 25.0f, 1.0f, 0.0f, 2.5f };
        constexpr Bias kNone{ "NoOffset", 25.0f, 0.0f, 0.0f, 0.0f };

        void WriteEvidence(const std::string& name, const std::vector<u8>& bottomUp)
        {
            const std::filesystem::path dir = std::filesystem::path("assets") / "tests" / "visual";
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            constexpr sizet rowBytes = static_cast<sizet>(kSize) * 4u;
            std::vector<u8> topDown(bottomUp.size());
            for (u32 y = 0; y < kSize; ++y)
                std::copy_n(bottomUp.data() + static_cast<sizet>(kSize - 1u - y) * rowBytes, rowBytes, topDown.data() + y * rowBytes);
            const std::string file = (dir / (name + ".png")).string();
            EXPECT_NE(::stbi_write_png(file.c_str(), static_cast<int>(kSize), static_cast<int>(kSize), 4, topDown.data(),
                                       static_cast<int>(rowBytes)),
                      0)
                << "could not write " << file;
        }
    } // namespace

    class SmallShadowEvidence : public RendererAttachedTest, public ::testing::WithParamInterface<RenderingPath>
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void TearDown() override
        {
            if (m_ShadowsChanged)
                Renderer3D::GetShadowMap().SetSettings(m_ShadowsBefore);
            RendererAttachedTest::TearDown();
        }

        void BuildScene() override
        {
            EnableRendering(kSize, kSize);
            auto& settings = Renderer3D::GetRendererSettings();
            settings.Path = GetParam();
            settings.ShowGrid = false;
            Renderer3D::ApplyRendererSettings();
            // Half the game's resolution, for the software driver: a texel is 3.2 cm instead of 1.6.
            m_ShadowsBefore = Renderer3D::GetShadowMap().GetSettings();
            m_ShadowsChanged = true;
            auto shadows = m_ShadowsBefore;
            shadows.Resolution = 2048;
            shadows.SoftShadows = false;
            Renderer3D::GetShadowMap().SetSettings(shadows);

            m_Camera = GetScene().CreateEntity("Camera");
            auto& camera = m_Camera.AddComponent<CameraComponent>();
            camera.Primary = true;
            camera.Camera.SetPerspective(glm::radians(kFov), kNear, kFar);
            camera.Camera.SetViewportSize(kSize, kSize);

            m_Sun = GetScene().CreateEntity("Sun");
            auto& sun = m_Sun.AddComponent<DirectionalLightComponent>();
            sun.m_Intensity = 3.0f;
            sun.m_CastShadows = true;
            sun.m_MaxShadowDistance = 1800.0f;
            sun.m_CascadeSplitLambda = 0.8f;

            const auto block = [this](const char* name, MeshPrimitive primitive, glm::vec3 at, glm::vec3 scale) -> Material&
            {
                Entity entity = GetScene().CreateEntity(name);
                auto& transform = entity.GetComponent<TransformComponent>();
                transform.Translation = at;
                transform.Scale = scale;
                auto& mesh = entity.AddComponent<MeshComponent>();
                mesh.m_Primitive = primitive;
                if (Ref<Mesh> shape = primitive == MeshPrimitive::Plane ? MeshPrimitives::CreatePlane() : MeshPrimitives::CreateCube())
                    mesh.m_MeshSource = shape->GetMeshSource();
                Material& material = entity.AddComponent<MaterialComponent>().m_Material;
                material.SetBaseColorFactor(glm::vec4(0.7f, 0.7f, 0.7f, 1.0f));
                return material;
            };
            // Both sides cast, as the terrain does: the shadow pass leaves out the lit side of a one-sided thing, and
            // a sheet without a thickness then casts nothing and cannot shade itself either.
            block("Ground", MeshPrimitive::Plane, { 0, 0, 0 }, { 3000, 1, 3000 }).SetFlag(MaterialFlag::TwoSided, true);
            block("Wall", MeshPrimitive::Cube, { 0, 3, -0.2f }, { 12, 6, 0.4f });
            block("Lamp", MeshPrimitive::Cube, kLamp, { 0.3f, 0.08f, 0.3f });
            block("Ski", MeshPrimitive::Cube, kSki, { 0.09f, 1.8f, 0.02f });
        }

        void Aim(glm::vec3 eye, glm::vec3 target)
        {
            const glm::vec3 up(0, 1, 0);
            auto& transform = m_Camera.GetComponent<TransformComponent>();
            transform.Translation = eye;
            transform.SetRotation(glm::quatLookAt(glm::normalize(target - eye), up));
            m_ViewProjection = glm::perspective(glm::radians(kFov), 1.0f, kNear, kFar) * glm::lookAt(eye, target, up);
        }

        [[nodiscard]] std::vector<u8> Render(glm::vec3 towardsSun, const Bias& bias, bool casts = true)
        {
            auto& sun = m_Sun.GetComponent<DirectionalLightComponent>();
            sun.m_Direction = -towardsSun;
            sun.m_CastShadows = casts;
            sun.m_FirstCascadeDistance = bias.FirstCascade;
            sun.m_ShadowDepthBiasTexels = bias.DepthTexels;
            sun.m_ShadowNormalBias = bias.NormalMetres;
            sun.m_ShadowNormalBiasTexels = bias.NormalTexels;
            RunFrames(kSettleFrames);
            std::vector<u8> pixels;
            u32 width = 0;
            u32 height = 0;
            EXPECT_TRUE(ReadbackComposite(pixels, width, height));
            EXPECT_EQ(width, kSize);
            EXPECT_EQ(height, kSize);
            return pixels;
        }

        // The mean level of the five by five pixels round a point of the scene. Rows arrive bottom-up.
        [[nodiscard]] f64 LevelAt(const std::vector<u8>& pixels, glm::vec3 point) const
        {
            const glm::vec4 clip = m_ViewProjection * glm::vec4(point, 1.0f);
            const auto x = static_cast<i32>((clip.x / clip.w * 0.5f + 0.5f) * static_cast<f32>(kSize));
            const auto y = static_cast<i32>((clip.y / clip.w * 0.5f + 0.5f) * static_cast<f32>(kSize));
            EXPECT_TRUE(x >= 2 && y >= 2 && x + 2 < static_cast<i32>(kSize) && y + 2 < static_cast<i32>(kSize)) << "outside the picture";
            f64 sum = 0.0;
            for (i32 dy = -2; dy <= 2; ++dy)
                for (i32 dx = -2; dx <= 2; ++dx)
                    sum += pixels.at((static_cast<sizet>(y + dy) * kSize + static_cast<sizet>(x + dx)) * 4u + 1u);
            return sum / 25.0;
        }

        // Where the sun puts a thing's shadow on the wall.
        [[nodiscard]] static glm::vec3 OnTheWall(glm::vec3 thing, glm::vec3 towardsSun)
        {
            return thing - towardsSun * (thing.z / towardsSun.z);
        }

        // How many pixels of the lower half (all of it ground) differ from the frame without shadows by more than 2 levels.
        [[nodiscard]] static u32 SpotsOnTheGround(const std::vector<u8>& pixels, const std::vector<u8>& unshadowed)
        {
            u32 spots = 0;
            for (sizet i = 1; i < static_cast<sizet>(kSize) * (kSize / 2) * 4u; i += 4)
                spots += std::abs(static_cast<i32>(pixels.at(i)) - static_cast<i32>(unshadowed.at(i))) > 2 ? 1u : 0u;
            return spots;
        }

        Entity m_Camera;
        Entity m_Sun;
        glm::mat4 m_ViewProjection{ 1.0f };
        ShadowSettings m_ShadowsBefore;
        bool m_ShadowsChanged = false;
    };

    TEST_P(SmallShadowEvidence, ALampAndASkiThrowTheirShadowOnTheWall)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const std::string path = ToToken(GetParam());
        Aim({ 0.3f, 1.7f, 5.0f }, { 0.3f, 1.9f, 0.0f });
        const std::vector<u8> before = Render(kMorning, kOld);
        const std::vector<u8> after = Render(kMorning, kNew);
        WriteEvidence(TestRenderBackend::EvidenceName("SmallShadowOff") + path, before);
        WriteEvidence(TestRenderBackend::EvidenceName("SmallShadow") + path, after);

        const glm::vec3 open(-1.2f, 2.3f, 0.0f);
        const glm::vec3 lamp = OnTheWall(kLamp, kMorning), ski = OnTheWall(kSki, kMorning);
        const f64 sunlit = LevelAt(after, open);
        std::cout << "[SmallShadow] " << path << ": sunlit wall " << sunlit << ", lamp's shadow " << LevelAt(before, lamp) << " -> "
                  << LevelAt(after, lamp) << ", ski's " << LevelAt(before, ski) << " -> " << LevelAt(after, ski) << '\n';
        EXPECT_GT(sunlit, 60.0) << "the wall is not lit, so nothing below is measured";
        EXPECT_NEAR(LevelAt(before, open), sunlit, 2.0) << "the open wall changed too";
        EXPECT_GT(LevelAt(before, lamp), 0.95 * sunlit) << "the control: with the old bias the lamp already had its shadow";
        EXPECT_LT(LevelAt(after, lamp), 0.6 * sunlit) << "no shadow where the sun puts the lamp's";
        EXPECT_LT(LevelAt(after, ski), 0.8 * sunlit) << "no shadow beside the ski";
    }

    TEST_P(SmallShadowEvidence, FlatGroundStaysCleanUnderALowSun)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const std::string path = ToToken(GetParam());
        // Away from the wall, so that the sun reaches all the ground in the picture.
        Aim({ 0.0f, 1.7f, 60.0f }, { 0.0f, 0.0f, 66.0f });
        const std::vector<u8> unshadowed = Render(kLowSun, kNew, false);
        const std::vector<u8> clean = Render(kLowSun, kNew);
        const std::vector<u8> striped = Render(kLowSun, kNone);
        WriteEvidence(TestRenderBackend::EvidenceName("SmallShadowGround") + path, clean);
        WriteEvidence(TestRenderBackend::EvidenceName("SmallShadowGroundNoOffset") + path, striped);
        std::cout << "[SmallShadow] " << path << ": ground pixels that shade themselves " << SpotsOnTheGround(clean, unshadowed)
                  << ", without the offset " << SpotsOnTheGround(striped, unshadowed) << '\n';
        EXPECT_EQ(SpotsOnTheGround(clean, unshadowed), 0u) << "the ground shades itself";
        EXPECT_GT(SpotsOnTheGround(striped, unshadowed), 1000u) << "the control: the ground is clean without any offset, so this proves nothing";
    }

    INSTANTIATE_TEST_SUITE_P(AllPaths, SmallShadowEvidence,
                             ::testing::Values(RenderingPath::Forward, RenderingPath::ForwardPlus, RenderingPath::Deferred),
                             [](const ::testing::TestParamInfo<RenderingPath>& path)
                             { return std::string(ToToken(path.param)); });
} // namespace OloEngine::Tests
