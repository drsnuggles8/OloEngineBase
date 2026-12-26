// OLO_TEST_LAYER: L8
// =============================================================================
// MaterialAnisotropyEvidenceTest.cpp — mesh material textures stay sharp at a flat
// angle, and nothing else is filtered differently (issue #2168).
//
// THE SCENE. A camera 1.2 m above a floor of one-metre tiles that runs to the
// horizon, with a wall of boards along its left side and the same boards as a sprite
// along its right. An isotropic sampler picks the mip for the long side of a
// pixel's footprint, so far down the floor the tiles average to grey; an
// anisotropic one keeps the lines that cross the short side.
//
// WHAT THIS PINS.
//   1. Contrast far down the floor and the wall rises with the degree, on every
//      render path, and with virtual geometry on both of its rasters.
//   2. The exceptions keep their samplers. The sprite's pixels do not move although
//      it draws the very texture the wall does, and with maps that have one mip
//      level the whole frame is the same at 1 and 16: sky, image lighting and its
//      lookup table, shadows, post-processing.
//   3. A preset applied while running takes effect in the next frames, going round
//      the presets again creates no new sampler, and no sampler stays on a texture
//      unit after a frame.
//
// Evidence: OloEditor/assets/tests/visual/MaterialAnisotropy_<Backend>_<Path>_<Case>.png.
// Runs in the --olo-rhi=vulkan process too. With OLO_RHI_BINDLESS=1 the same cases
// cover the OpenGL heap arm.
//
// Classification: L8 (full pipeline through the real Scene render path, readback +
// PNG). SKIPs cleanly without a GPU context.
// =============================================================================

#include "OloEnginePCH.h"

#include "RendererAttachedTest.h"
#include "TestRenderBackend.h"
#include "TestTempDir.h"

#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/Material.h"
#include "OloEngine/Renderer/MaterialFiltering.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Renderer/QualityTiering.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Renderer/RHI/RHIDescriptorHeap.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Renderer/Vertex.h"
#include "OloEngine/Renderer/VirtualGeometry/VirtualMeshRegistry.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "Platform/OpenGL/OpenGLDescriptorHeap.h"
#include "Platform/OpenGL/OpenGLSamplers.h"
#if OLO_WITH_VULKAN
#include "Platform/Vulkan/VulkanSamplerHeap.h"
#endif

#include <gtest/gtest.h>
#include <glad/gl.h>
#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>
#include <stb_image/stb_image_write.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        constexpr u32 kSize = 384;
        constexpr f32 kEyeHeight = 1.2f;
        constexpr f32 kWallX = 1.5f;
        constexpr f32 kLength = 80.0f;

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

        // A flat rectangle from `origin` along `uAxis` and `vAxis`, whose texcoords
        // count metres, split into cells so a cluster build has something to do.
        [[nodiscard]] Ref<MeshSource> MakeRectangle(const glm::vec3& origin, const glm::vec3& uAxis, const glm::vec3& vAxis)
        {
            constexpr u32 kCells = 32;
            constexpr u32 kVerts = kCells + 1u;
            const glm::vec3 normal = glm::normalize(glm::cross(uAxis, vAxis));
            const glm::vec2 metres(glm::length(uAxis), glm::length(vAxis));
            TArray<Vertex> vertices;
            TArray<u32> indices;
            for (u32 y = 0; y < kVerts; ++y)
            {
                for (u32 x = 0; x < kVerts; ++x)
                {
                    const glm::vec2 t(static_cast<f32>(x) / kCells, static_cast<f32>(y) / kCells);
                    vertices.Add(Vertex(origin + uAxis * t.x + vAxis * t.y, normal, t * metres));
                }
            }
            for (u32 y = 0; y < kCells; ++y)
            {
                for (u32 x = 0; x < kCells; ++x)
                {
                    const u32 i0 = y * kVerts + x;
                    for (const u32 index : { i0, i0 + 1u, i0 + kVerts + 1u, i0, i0 + kVerts + 1u, i0 + kVerts })
                        indices.Add(index);
                }
            }
            Submesh submesh;
            submesh.m_IndexCount = static_cast<u32>(indices.Num());
            submesh.m_VertexCount = static_cast<u32>(vertices.Num());
            submesh.m_NodeName = "Rectangle";
            auto source = Ref<MeshSource>::Create(MoveTemp(vertices), MoveTemp(indices));
            source->AddSubmesh(submesh);
            source->Build(); // an unbuilt mesh is skipped without a word
            return source;
        }

        // Light squares with dark joints on every edge (a tile), or on the horizontal
        // edges only and three times a metre (boards).
        [[nodiscard]] Ref<Texture2D> MakePattern(bool boards, bool mipped)
        {
            constexpr u32 kTexels = 256;
            TextureSpecification spec;
            spec.Width = kTexels;
            spec.Height = kTexels;
            spec.Format = ImageFormat::RGBA8;
            spec.SRGB = true;
            spec.GenerateMips = mipped;
            Ref<Texture2D> texture = Texture2D::Create(spec);
            std::vector<u8> pixels(static_cast<sizet>(kTexels) * kTexels * 4u);
            for (u32 y = 0; y < kTexels; ++y)
            {
                for (u32 x = 0; x < kTexels; ++x)
                {
                    const bool joint = boards ? (y % 64u) < 16u : (x < 24u || y < 24u);
                    const sizet i = (static_cast<sizet>(y) * kTexels + x) * 4u;
                    const u8 value = joint ? 25u : 215u;
                    pixels[i + 0] = value;
                    pixels[i + 1] = value;
                    pixels[i + 2] = value;
                    pixels[i + 3] = 255u;
                }
            }
            texture->SetData(pixels.data(), static_cast<u32>(pixels.size()));
            return texture;
        }

        struct Region
        {
            u32 X0, X1, Y0, Y1;
        };

        [[nodiscard]] f32 Luma(const std::vector<u8>& rgba, u32 x, u32 y)
        {
            const sizet i = (static_cast<sizet>(y) * kSize + x) * 4u;
            return 0.2126f * rgba[i] + 0.7152f * rgba[i + 1] + 0.0722f * rgba[i + 2];
        }

        // Mean brightness step between neighbours, across the pattern's short side.
        [[nodiscard]] f32 Contrast(const std::vector<u8>& rgba, const Region& r, bool vertical)
        {
            f64 sum = 0.0;
            u32 count = 0;
            for (u32 y = r.Y0; y < r.Y1; ++y)
            {
                for (u32 x = r.X0; x < r.X1; ++x)
                {
                    sum += std::abs(Luma(rgba, x, y) - (vertical ? Luma(rgba, x, y + 1u) : Luma(rgba, x + 1u, y)));
                    ++count;
                }
            }
            return static_cast<f32>(sum / static_cast<f64>(count));
        }

        [[nodiscard]] u32 ChangedPixels(const std::vector<u8>& a, const std::vector<u8>& b, const Region& r)
        {
            u32 changed = 0;
            for (u32 y = r.Y0; y < r.Y1; ++y)
            {
                for (u32 x = r.X0; x < r.X1; ++x)
                {
                    const sizet i = (static_cast<sizet>(y) * kSize + x) * 4u;
                    if (a[i] != b[i] || a[i + 1] != b[i + 1] || a[i + 2] != b[i + 2])
                        ++changed;
                }
            }
            return changed;
        }

        // Rows count up from the bottom of the frame. The camera looks straight ahead,
        // so the horizon is the middle row. 14 to 34 rows below it the floor is 16 to
        // 40 m away and a pixel's footprint is 13 to 33 times longer than wide.
        constexpr Region kFarFloor{ 176u, 208u, kSize / 2u - 34u, kSize / 2u - 14u };
        // The walls, seen as flat: 20 to 60 columns either side of the vanishing point,
        // at heights between the eye and the ceiling.
        constexpr Region kFarWall{ kSize / 2u - 60u, kSize / 2u - 24u, kSize / 2u + 2u, kSize / 2u + 14u };
        constexpr Region kSprite{ kSize / 2u + 24u, kSize - 40u, kSize / 2u + 2u, kSize / 2u + 14u };
        constexpr Region kWholeFrame{ 0u, kSize, 0u, kSize };
    } // namespace

    class MaterialAnisotropyEvidence : public RendererAttachedTest, public ::testing::WithParamInterface<RenderingPath>
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override
        {
            // Virtual geometry reads its mesh through the asset manager.
            if (!Project::GetActive() || !Project::HasAssetManager())
            {
                const std::filesystem::path projectDir = TempDir("project");
                std::error_code ec;
                std::filesystem::create_directories(projectDir / "Assets", ec);
                ASSERT_FALSE(ec) << "failed to create temp project dir";
                {
                    std::ofstream project(projectDir / "Anisotropy.oloproj");
                    project << "Project:\n"
                               "  Name: MaterialAnisotropy\n"
                               "  StartScene: \"\"\n"
                               "  AssetDirectory: \"Assets\"\n"
                               "  ScriptModulePath: \"\"\n";
                }
                ASSERT_TRUE(Project::Load(projectDir / "Anisotropy.oloproj"));
                auto assetManager = Ref<EditorAssetManager>::Create();
                assetManager->Initialize(false);
                Project::SetAssetManager(assetManager);
            }

            EnableRendering(kSize, kSize);

            auto& settings = Renderer3D::GetRendererSettings();
            m_SavedAnisotropy = settings.MaterialAnisotropy;
            settings.Path = GetParam();
            settings.ShowGrid = false;
            auto& pp = Renderer3D::GetPostProcessSettings();
            pp.AutoExposureEnabled = false;
            pp.Exposure = 1.0f;
            Renderer3D::ApplyRendererSettings();

            Entity camera = GetScene().CreateEntity("Camera");
            camera.GetComponent<TransformComponent>().Translation = { 0.0f, kEyeHeight, 0.0f };
            auto& cam = camera.AddComponent<CameraComponent>();
            cam.Primary = true;
            cam.Camera.SetPerspective(glm::radians(45.0f), 0.05f, 200.0f);
            cam.Camera.SetViewportSize(kSize, kSize);

            Entity sun = GetScene().CreateEntity("Sun");
            auto& light = sun.AddComponent<DirectionalLightComponent>();
            light.m_Direction = glm::normalize(glm::vec3(-0.6f, -1.0f, -0.3f));
            light.m_Color = glm::vec3(1.0f);
            light.m_Intensity = 2.0f;
            light.m_CastShadows = true;
        }

        void TearDown() override
        {
            Renderer3D::GetRendererSettings().MaterialAnisotropy = m_SavedAnisotropy;
            VirtualMeshRegistry::Get().SetSwRasterMode(VirtualSwRasterMode::Auto);
            RendererAttachedTest::TearDown();
        }

        void AddSurface(const Ref<MeshSource>& mesh, const Ref<Texture2D>& texture, bool isVirtual)
        {
            Entity entity = GetScene().CreateEntity("Surface");
            if (isVirtual)
                entity.AddComponent<VirtualMeshComponent>().m_MeshSource = AssetManager::AddMemoryOnlyAsset(mesh);
            else
                entity.AddComponent<MeshComponent>().m_MeshSource = mesh;
            Material material;
            material.SetAlbedoMap(texture);
            material.SetMetallicFactor(0.0f);
            material.SetRoughnessFactor(0.9f);
            entity.AddComponent<MaterialComponent>().m_Material = material;
        }

        // The floor, the board wall on the left and the boards as a sprite on the right.
        void AddCorridor(bool mipped, bool isVirtual)
        {
            const Ref<Texture2D> tiles = MakePattern(false, mipped);
            const Ref<Texture2D> boards = MakePattern(true, mipped);
            AddSurface(MakeRectangle({ -6.0f, 0.0f, 0.0f }, { 12.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, -kLength }), tiles,
                       isVirtual);
            AddSurface(MakeRectangle({ -kWallX, 0.0f, 0.0f }, { 0.0f, 0.0f, -kLength }, { 0.0f, 3.0f, 0.0f }), boards,
                       isVirtual);

            Entity sprite = GetScene().CreateEntity("Sprite");
            auto& transform = sprite.GetComponent<TransformComponent>();
            transform.Translation = { kWallX, 1.5f, -0.5f * kLength };
            transform.SetRotationEuler({ 0.0f, -glm::half_pi<f32>(), 0.0f });
            transform.Scale = { kLength, 3.0f, 1.0f };
            auto& renderer = sprite.AddComponent<SpriteRendererComponent>();
            renderer.Texture = boards;
            renderer.TilingFactor = 3.0f;
        }

        void Capture(const std::string& name, std::vector<u8>& out)
        {
            RunFrames(6);
            u32 width = 0;
            u32 height = 0;
            ASSERT_TRUE(ReadbackComposite(out, width, height)) << "no composited frame to read back";
            ASSERT_EQ(width, kSize);
            ASSERT_EQ(height, kSize);
            if (name.empty())
                return;

            const std::filesystem::path dir = std::filesystem::path("assets") / "tests" / "visual";
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            const std::string file =
                (dir / (TestRenderBackend::EvidenceName("MaterialAnisotropy") + PathName(GetParam()) + "_" + name + ".png"))
                    .string();
            const sizet rowBytes = static_cast<sizet>(kSize) * 4u;
            std::vector<u8> topDown(out.size());
            for (u32 y = 0; y < kSize; ++y)
                std::copy_n(out.data() + static_cast<sizet>(kSize - 1u - y) * rowBytes, rowBytes,
                            topDown.data() + static_cast<sizet>(y) * rowBytes);
            EXPECT_NE(::stbi_write_png(file.c_str(), static_cast<int>(kSize), static_cast<int>(kSize), 4, topDown.data(),
                                       static_cast<int>(rowBytes)),
                      0)
                << "could not write " << file;
        }

        void CaptureAt(u32 degree, const std::string& name, std::vector<u8>& out)
        {
            Renderer3D::GetRendererSettings().MaterialAnisotropy = degree;
            Capture(name.empty() ? name : name + "_" + std::to_string(degree) + "x", out);
        }

        void ExpectSharperWithTheDegree(const std::string& subject)
        {
            std::vector<u8> one;
            std::vector<u8> eight;
            std::vector<u8> sixteen;
            ASSERT_NO_FATAL_FAILURE(CaptureAt(1u, subject, one));
            ASSERT_NO_FATAL_FAILURE(CaptureAt(8u, subject, eight));
            ASSERT_NO_FATAL_FAILURE(CaptureAt(16u, subject, sixteen));

            const struct
            {
                const char* Name;
                Region Where;
                bool Vertical;
            } surfaces[] = { { "floor", kFarFloor, false }, { "wall", kFarWall, true } };
            for (const auto& surface : surfaces)
            {
                const f32 at1 = Contrast(one, surface.Where, surface.Vertical);
                const f32 at8 = Contrast(eight, surface.Where, surface.Vertical);
                const f32 at16 = Contrast(sixteen, surface.Where, surface.Vertical);
                std::cout << "[anisotropy] " << PathName(GetParam()) << " " << subject << " " << surface.Name
                          << ": contrast 1x " << at1 << " 8x " << at8 << " 16x " << at16 << "\n";
                EXPECT_GT(at8, 1.5f * at1) << surface.Name << " at 8x is no sharper than isotropic";
                EXPECT_GE(at16, 0.98f * at8) << surface.Name << " lost contrast from 8x to 16x";
            }

            // The sprite draws the wall's texture and must not inherit its sampler.
            EXPECT_GT(Contrast(one, kSprite, true), 1.0f) << "the sprite is not in the frame, so it proves nothing";
            EXPECT_EQ(ChangedPixels(one, sixteen, kSprite), 0u)
                << "the material anisotropy changed how a sprite is filtered";
        }

        u32 m_SavedAnisotropy = kMaterialAnisotropyDefault;
    };

    TEST_P(MaterialAnisotropyEvidence, AFlatAngleKeepsItsDetailWithTheDegree)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        AddCorridor(true, false);
        ExpectSharperWithTheDegree("Static");
    }

    // Virtual geometry draws on the Deferred path only, so its case has no Forward arms: a
    // case that always skips fails the lavapipe job, which requires every case to run.
    class MaterialAnisotropyVirtualEvidence : public MaterialAnisotropyEvidence
    {
    };

    TEST_P(MaterialAnisotropyVirtualEvidence, VirtualGeometryIsFilteredLikeAPlainMesh)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        AddCorridor(true, true);
        VirtualMeshRegistry::Get().SetSwRasterMode(VirtualSwRasterMode::Disabled);
        ASSERT_NO_FATAL_FAILURE(ExpectSharperWithTheDegree("VirtualHardware"));
        VirtualMeshRegistry::Get().SetSwRasterMode(VirtualSwRasterMode::ForceSoftware);
        ExpectSharperWithTheDegree("VirtualSoftware");
    }

    TEST_P(MaterialAnisotropyEvidence, AMapWithOneLevelAndEverythingElseIsUntouched)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        AddCorridor(false, false);
        std::vector<u8> one;
        std::vector<u8> again;
        std::vector<u8> sixteen;
        ASSERT_NO_FATAL_FAILURE(CaptureAt(1u, "SingleLevel", one));
        EXPECT_GT(Contrast(one, kFarFloor, false), 1.0f) << "the floor is not in the frame, so it proves nothing";
        EXPECT_GT(Contrast(one, kFarWall, true), 1.0f) << "the wall is not in the frame, so it proves nothing";
        ASSERT_NO_FATAL_FAILURE(CaptureAt(1u, "", again));
        ASSERT_EQ(ChangedPixels(one, again, kWholeFrame), 0u)
            << "two captures with nothing changed differ, so this test cannot attribute a difference";
        ASSERT_NO_FATAL_FAILURE(CaptureAt(16u, "SingleLevel", sixteen));
        EXPECT_EQ(ChangedPixels(one, sixteen, kWholeFrame), 0u)
            << "no material map here has a mip chain, so the material anisotropy must not change a pixel";
    }

    TEST_P(MaterialAnisotropyEvidence, APresetTakesEffectWhileRunningAndLeaksNoSampler)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        AddCorridor(true, false);
        [[maybe_unused]] const bool vulkan = TestRenderBackend::IsVulkanProcess();
        const auto samplerCount = [vulkan]() -> sizet
        {
#if OLO_WITH_VULKAN
            if (vulkan)
                return VulkanSamplerHeap::Get().GetLiveSlotCount();
#endif
            // The slot path and the bindless heap (OLO_RHI_BINDLESS=1) each keep their own.
            sizet count = OpenGLSamplers::ObjectCount();
            if (const auto* heap = dynamic_cast<const OpenGLDescriptorHeapBackend*>(RHI::DescriptorHeap::Get().GetBackend()))
                count += heap->GetStats().SamplerObjects;
            return count;
        };

        constexpr std::array<QualityPreset, 4> kPresets{ QualityPreset::Low, QualityPreset::Medium,
                                                         QualityPreset::High, QualityPreset::Ultra };
        auto& settings = Renderer3D::GetRendererSettings();
        const RendererSettings saved = settings;
        std::array<f32, 4> contrast{};
        sizet afterFirstRound = 0;
        for (u32 round = 0; round < 3u; ++round)
        {
            for (sizet i = 0; i < kPresets.size(); ++i)
            {
                // The one field, so the picture cannot move because a preset also
                // changes another tiered setting.
                settings.MaterialAnisotropy = GetPresetSettings(kPresets[i]).MaterialAnisotropy;
                std::vector<u8> frame;
                ASSERT_NO_FATAL_FAILURE(Capture("", frame));
                const f32 value = Contrast(frame, kFarFloor, false);
                if (round == 0u)
                    contrast[i] = value;
                else
                    EXPECT_FLOAT_EQ(value, contrast[i]) << QualityPresetToString(kPresets[i]) << " in round " << round;
            }
            if (round == 0u)
            {
                afterFirstRound = samplerCount();
                ASSERT_GT(afterFirstRound, 0u) << "the count does not see this arm's samplers";
            }
            else
                EXPECT_EQ(samplerCount(), afterFirstRound) << "round " << round << " created samplers";
        }
        settings = saved;
        EXPECT_GT(contrast[2], contrast[0]) << "High is no sharper than Low, so the preset did not take effect";

        if (!vulkan)
        {
            GLint units = 0;
            ::glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &units);
            for (GLint unit = 0; unit < units; ++unit)
            {
                GLint sampler = 0;
                ::glGetIntegeri_v(GL_SAMPLER_BINDING, static_cast<GLuint>(unit), &sampler);
                EXPECT_EQ(sampler, 0) << "a sampler object is still on texture unit " << unit << " after the frame";
            }
        }
    }

    INSTANTIATE_TEST_SUITE_P(AllPaths, MaterialAnisotropyEvidence,
                             ::testing::Values(RenderingPath::Forward, RenderingPath::ForwardPlus,
                                               RenderingPath::Deferred),
                             [](const ::testing::TestParamInfo<RenderingPath>& info)
                             { return std::string(PathName(info.param)); });
    INSTANTIATE_TEST_SUITE_P(DeferredOnly, MaterialAnisotropyVirtualEvidence, ::testing::Values(RenderingPath::Deferred),
                             [](const ::testing::TestParamInfo<RenderingPath>& info)
                             { return std::string(PathName(info.param)); });
} // namespace OloEngine::Tests
