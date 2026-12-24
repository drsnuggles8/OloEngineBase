// OLO_TEST_LAYER: integration
// =============================================================================
// NormalMapReliefTest.cpp
//
// A relief in a normal map must shade like the same relief in triangles, on BOTH backends (#1748).
//
// Until #1748 the raster tangent frame lost the sign of the UV Jacobian: every relief was upside down on OpenGL and
// mirrored left to right on Vulkan. PbrNormalMapTest checks the frame's axes, but it draws with raw OpenGL calls, so
// nothing would have noticed the Vulkan half coming back. This test goes through the renderer and runs in either
// process (--olo-rhi=vulkan for Vulkan).
//
// Three panels face the camera: a dome painted in a normal map, the same with mirrored U, and a dome of triangles. The
// light comes from the upper right and front. Each dome's four quarters are averaged; the painted domes' light and
// dark quarters must lie where the real one's do.
// =============================================================================

#include "OloEnginePCH.h"

#include "RendererAttachedTest.h"
#include "TestRenderBackend.h"
#include "VisualEvidenceGuards.h"

#include "OloEngine/Renderer/Camera/EditorCamera.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Renderer/Vertex.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"

#include <gtest/gtest.h>
#include <stb_image/stb_image_write.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <format>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        constexpr u32 kWidth = 480;
        constexpr u32 kHeight = 240;
        constexpr f32 kPanelHalf = 0.5f;
        constexpr f32 kDomeRadius = 0.7f; // of the panel's half size
        constexpr f32 kPanelSpacing = 1.2f;
        constexpr f32 kCameraDistance = 3.0f;
        constexpr f32 kFovDegrees = 45.0f;

        // The dome's unit normal at (a, b) in -1..1 across the panel: a cap of the unit sphere, flat outside it.
        glm::vec3 DomeNormal(f32 a, f32 b)
        {
            const f32 squared = a * a + b * b;
            if (squared >= kDomeRadius * kDomeRadius)
                return { 0.0f, 0.0f, 1.0f };
            return { a, b, std::sqrt(1.0f - squared) };
        }

        Ref<Texture2D> MakeDomeMap()
        {
            constexpr u32 kSize = 256;
            std::vector<u8> texels(static_cast<sizet>(kSize) * kSize * 4);
            for (u32 y = 0; y < kSize; ++y)
            {
                for (u32 x = 0; x < kSize; ++x)
                {
                    // SetData's first row is V = 0, the bottom of the picture.
                    const f32 u = (static_cast<f32>(x) + 0.5f) / kSize * 2.0f - 1.0f;
                    const f32 v = (static_cast<f32>(y) + 0.5f) / kSize * 2.0f - 1.0f;
                    const glm::vec3 encoded = DomeNormal(u, v) * 0.5f + 0.5f;
                    u8* texel = &texels[(static_cast<sizet>(y) * kSize + x) * 4];
                    texel[0] = static_cast<u8>(encoded.x * 255.0f + 0.5f);
                    texel[1] = static_cast<u8>(encoded.y * 255.0f + 0.5f);
                    texel[2] = static_cast<u8>(encoded.z * 255.0f + 0.5f);
                    texel[3] = 255;
                }
            }
            TextureSpecification spec;
            spec.Width = kSize;
            spec.Height = kSize;
            spec.Format = ImageFormat::RGBA8;
            spec.SRGB = false;
            auto texture = Texture2D::Create(spec);
            texture->SetData(texels.data(), static_cast<u32>(texels.size()));
            return texture;
        }

        // A square panel facing +Z. `real` raises the dome in triangles, `mirrored` runs U from right to left.
        Ref<MeshSource> MakePanel(bool real, bool mirrored)
        {
            const u32 steps = real ? 64u : 1u;
            const f32 rim = std::sqrt(1.0f - kDomeRadius * kDomeRadius);
            TArray<Vertex> vertices;
            TArray<u32> indices;
            for (u32 j = 0; j <= steps; ++j)
            {
                for (u32 i = 0; i <= steps; ++i)
                {
                    const f32 a = static_cast<f32>(i) / static_cast<f32>(steps) * 2.0f - 1.0f;
                    const f32 b = static_cast<f32>(j) / static_cast<f32>(steps) * 2.0f - 1.0f;
                    const f32 squared = a * a + b * b;
                    const bool onDome = real && squared < kDomeRadius * kDomeRadius;
                    const f32 rise = onDome ? std::sqrt(1.0f - squared) - rim : 0.0f;
                    Vertex vertex;
                    vertex.Position = glm::vec3(a, b, rise) * kPanelHalf;
                    vertex.Normal = real ? DomeNormal(a, b) : glm::vec3(0.0f, 0.0f, 1.0f);
                    vertex.TexCoord = { mirrored ? (1.0f - a) * 0.5f : (1.0f + a) * 0.5f, (1.0f + b) * 0.5f };
                    vertices.Add(vertex);
                }
            }
            const u32 row = steps + 1u;
            for (u32 j = 0; j < steps; ++j)
            {
                for (u32 i = 0; i < steps; ++i)
                {
                    const u32 corner = j * row + i;
                    for (const u32 index : { corner, corner + 1u, corner + row + 1u, corner, corner + row + 1u, corner + row })
                        indices.Add(index);
                }
            }
            Submesh submesh;
            submesh.m_VertexCount = static_cast<u32>(vertices.Num());
            submesh.m_IndexCount = static_cast<u32>(indices.Num());
            submesh.m_BoundingBox = BoundingBox(glm::vec3(-kPanelHalf, -kPanelHalf, -0.01f), glm::vec3(kPanelHalf));
            auto source = Ref<MeshSource>::Create(MoveTemp(vertices), MoveTemp(indices));
            source->AddSubmesh(submesh);
            source->Build();
            return source;
        }

        // Mean brightness of a dome's quarters (upper right, upper left, lower left, lower right), away from its middle
        // and its rim. `pixels` is top row first.
        std::array<f64, 4> Quarters(const std::vector<u8>& pixels, f32 centreX)
        {
            const f32 perMetre = static_cast<f32>(kHeight) * 0.5f / (std::tan(glm::radians(kFovDegrees) * 0.5f) * kCameraDistance);
            const f32 radius = kDomeRadius * kPanelHalf * perMetre;
            const f32 cx = static_cast<f32>(kWidth) * 0.5f + centreX * perMetre;
            const f32 cy = static_cast<f32>(kHeight) * 0.5f;
            std::array<f64, 4> sum{};
            std::array<u32, 4> count{};
            for (u32 y = 0; y < kHeight; ++y)
            {
                for (u32 x = 0; x < kWidth; ++x)
                {
                    const f32 a = (static_cast<f32>(x) + 0.5f - cx) / radius;
                    const f32 b = (cy - static_cast<f32>(y) - 0.5f) / radius;
                    const f32 distance = std::sqrt(a * a + b * b);
                    if (distance < 0.3f || distance > 0.8f || std::abs(a) < 0.15f || std::abs(b) < 0.15f)
                        continue;
                    const sizet quarter = b > 0.0f ? (a > 0.0f ? 0u : 1u) : (a > 0.0f ? 3u : 2u);
                    const u8* pixel = &pixels[(static_cast<sizet>(y) * kWidth + x) * 4];
                    sum[quarter] += 0.2126 * pixel[0] + 0.7152 * pixel[1] + 0.0722 * pixel[2];
                    ++count[quarter];
                }
            }
            for (sizet i = 0; i < sum.size(); ++i)
                sum[i] /= std::max(count[i], 1u);
            return sum;
        }

        // 1 when both have the same light and dark quarters, -1 when they are opposite.
        f64 Likeness(const std::array<f64, 4>& a, const std::array<f64, 4>& b)
        {
            const f64 meanA = (a[0] + a[1] + a[2] + a[3]) / 4.0;
            const f64 meanB = (b[0] + b[1] + b[2] + b[3]) / 4.0;
            f64 dot = 0.0;
            f64 lengthA = 0.0;
            f64 lengthB = 0.0;
            for (sizet i = 0; i < a.size(); ++i)
            {
                dot += (a[i] - meanA) * (b[i] - meanB);
                lengthA += (a[i] - meanA) * (a[i] - meanA);
                lengthB += (b[i] - meanB) * (b[i] - meanB);
            }
            return dot / std::max(std::sqrt(lengthA * lengthB), 1e-9);
        }
    } // namespace

    class NormalMapReliefTest : public RendererAttachedTest, public ::testing::WithParamInterface<RenderingPath>
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override
        {
            EnableRendering(kWidth, kHeight);
            RunInFrame([this]
                       {
                const auto map = MakeDomeMap();
                AddPanel("Painted dome", -kPanelSpacing, MakePanel(false, false), map);
                AddPanel("Painted dome, mirrored U", 0.0f, MakePanel(false, true), map);
                AddPanel("Real dome", kPanelSpacing, MakePanel(true, false), nullptr);

                Entity sun = GetScene().CreateEntity("Sun");
                auto& light = sun.AddComponent<DirectionalLightComponent>();
                light.m_Direction = glm::normalize(glm::vec3(-0.55f, -0.60f, -0.58f)); // from the upper right and front
                light.m_Intensity = 2.0f;
                light.m_CastShadows = false; });
        }

        void AddPanel(const char* name, f32 x, const Ref<MeshSource>& mesh, const Ref<Texture2D>& normalMap)
        {
            Entity entity = GetScene().CreateEntity(name);
            entity.GetComponent<TransformComponent>().Translation = { x, 0.0f, 0.0f };
            entity.AddComponent<MeshComponent>(mesh);
            auto& material = entity.AddComponent<MaterialComponent>().m_Material;
            material.SetBaseColorFactor(glm::vec4(0.5f, 0.5f, 0.5f, 1.0f));
            material.SetMetallicFactor(0.0f);
            material.SetRoughnessFactor(0.8f);
            if (normalMap)
                material.SetNormalMap(normalMap);
        }
    };

    TEST_P(NormalMapReliefTest, APaintedDomeShadesLikeARealOne)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        Renderer3D::GetRendererSettings().Path = GetParam();
        RunInFrame([]
                   { Renderer3D::ApplyRendererSettings(); });
        GetScene().SetGridVisible(false);
        GetScene().SetWorldAxisHelperVisible(false);
        GetScene().SetLightGizmosVisible(false);

        EditorCamera camera(kFovDegrees, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.1f, 50.0f);
        camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
        camera.SetPose(glm::vec3(0.0f, 0.0f, kCameraDistance), 0.0f, 0.0f);
        RunEditorFrames(camera, 4);

        std::vector<u8> pixels;
        u32 width = 0;
        u32 height = 0;
        ASSERT_TRUE(ReadbackComposite(pixels, width, height));
        ASSERT_EQ(width, kWidth);
        ASSERT_EQ(height, kHeight);
        VisualEvidence::FlipRgbaRowsInPlace(pixels, width, height); // top row first
        std::filesystem::create_directories("assets/tests/visual");
        const auto file = std::format("assets/tests/visual/{}_{}.png", TestRenderBackend::EvidenceName("NormalMapRelief"), ToToken(GetParam()));
        EXPECT_NE(::stbi_write_png(file.c_str(), static_cast<int>(width), static_cast<int>(height), 4, pixels.data(), static_cast<int>(width) * 4), 0);

        const auto real = Quarters(pixels, kPanelSpacing);
        // The reference itself has to show the light, or likeness to it means nothing.
        ASSERT_GT(real[0], real[2] + 8.0) << "the real dome is not lit from the upper right";
        const auto painted = Quarters(pixels, -kPanelSpacing);
        const auto mirrored = Quarters(pixels, 0.0f);
        EXPECT_GT(Likeness(painted, real), 0.9) << "quarters " << painted[0] << ' ' << painted[1] << ' ' << painted[2] << ' ' << painted[3];
        EXPECT_GT(Likeness(mirrored, real), 0.9) << "quarters " << mirrored[0] << ' ' << mirrored[1] << ' ' << mirrored[2] << ' ' << mirrored[3];
        // As deep as the real one, not a hint of it.
        EXPECT_GT(painted[0] - painted[2], 0.5 * (real[0] - real[2]));
        EXPECT_GT(mirrored[0] - mirrored[2], 0.5 * (real[0] - real[2]));
    }

    INSTANTIATE_TEST_SUITE_P(Paths, NormalMapReliefTest, ::testing::ValuesIn(kRenderingPaths));
} // namespace OloEngine::Tests
