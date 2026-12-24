// =============================================================================
// FoliageGenerationEvidenceTest.cpp
//
// Visual + integration evidence for foliage auto-population from terrain
// generation rules. Builds a scene with a procedural TerrainComponent whose
// splatmap is auto-generated from the default sand/grass/rock/snow rules, plus a
// FoliageComponent whose layers come straight from
// TerrainGenerator::MakeFoliageLayersFromRules() — i.e. the foliage the generator
// emits to match those rules — and drives the FULL editor render pipeline
// (Scene::ProcessScene3DSharedLogic builds the height field, the auto-splat, and
// the foliage instances on a live GL context). Two things are checked:
//
//   1. The generated FoliageLayers scatter instances on the *generated* terrain
//      (FoliageRenderer::GetTotalInstanceCount() > 0) — the closed loop
//      "rules → matching FoliageLayers → placed vegetation", exercised against a
//      real GL TerrainData + splatmap. Camera-independent; this is the CI gate.
//
//   2. The grass billboards actually composite into the SceneColor render target
//      (the auto-material terrain + the grass.png cutout). We read SceneColor
//      directly — the foliage draw pass writes there before the post/UI composite
//      — and assert the frame contains a non-trivial number of "grass-green"
//      pixels (a framing-tolerant contract, not a brittle golden RMSE). In
//      --olo-golden-rebase mode the frame is written to
//      OloEditor/assets/tests/visual/FoliageGen_grassland.png for a human to
//      eyeball.
//
// Runs in the normal suite and SKIPs cleanly (not fails) when there is no GL 4.6
// context — mirrors TerrainGenerationEvidenceTest / WaterVisualEvidenceTest.
//
// OLO_TEST_LAYER: L8
// =============================================================================

#include "OloEnginePCH.h"
#include <span>
#include "OloEngine/Containers/Array.h"
#include "../../TestOptions.h"

#include "RendererAttachedTest.h"
#include "RenderPropertyTest.h"
#include "TestRenderBackend.h"

#include "OloEngine/Renderer/Camera/EditorCamera.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/ResourceHandle.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Snow/SnowSurfaceMap.h"
#include "OloEngine/Terrain/Foliage/FoliageRenderer.h"
#include "OloEngine/Terrain/TerrainGenerator.h"
#include "OloEngine/Terrain/TerrainMaterial.h"
#include "OloEngine/Utils/PlatformUtils.h"

#include <gtest/gtest.h>
#include <stb_image/stb_image_write.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        namespace fs = std::filesystem;

        constexpr u32 kWidth = 1280;
        constexpr u32 kHeight = 720;
        constexpr f32 kCaptureTime = 4.0f;

        [[nodiscard]] bool GoldenRebaseRequested()
        {
            return OloEngine::Tests::Options().GoldenRebase;
        }

        // A pixel that reads as foliage/grass green: clearly green-dominant and
        // not near-black background. The grass.png blades + grass material both
        // land here; bare rock/snow/sand do not.
        [[nodiscard]] bool IsGrassGreen(u8 r, u8 g, u8 b)
        {
            const int ri = r;
            const int gi = g;
            const int bi = b;
            return gi > 40 && gi > ri + 12 && gi > bi + 12;
        }
    } // namespace

    static void WritePng(const std::string& name, const std::vector<u8>& px)
    {
        std::vector<u8> flipped(px); // GL readback is bottom-up
        const std::size_t rowBytes = static_cast<std::size_t>(kWidth) * 4u;
        for (u32 y = 0; y < kHeight / 2u; ++y)
        {
            u8* a = flipped.data() + static_cast<std::size_t>(y) * rowBytes;
            u8* b = flipped.data() + static_cast<std::size_t>(kHeight - 1u - y) * rowBytes;
            std::vector<u8> tmp(a, a + rowBytes);
            std::memcpy(a, b, rowBytes);
            std::memcpy(b, tmp.data(), rowBytes);
        }
        const fs::path dir = fs::path("assets") / "tests" / "visual";
        std::error_code ec;
        fs::create_directories(dir, ec);
        ::stbi_write_png((dir / name).string().c_str(), static_cast<int>(kWidth), static_cast<int>(kHeight), 4,
                         flipped.data(), static_cast<int>(kWidth) * 4);
    }

    class FoliageGenerationEvidenceTest : public RendererAttachedTest
    {
      protected:
        void BuildScene() override
        {
            Scene& scene = GetScene();
            EnableRendering(kWidth, kHeight);

            {
                Entity light = scene.CreateEntity("Sun");
                auto& dl = light.AddComponent<DirectionalLightComponent>();
                dl.m_Direction = glm::normalize(glm::vec3(-0.4f, -0.8f, -0.3f));
                dl.m_Color = glm::vec3(1.0f, 0.97f, 0.92f);
                dl.m_Intensity = 3.0f;
            }

            // Procedural terrain with auto-material default biome (sand/grass/rock/
            // snow). Gentle relief (low ridge, modest height) so a large grass band
            // exists for the foliage to land on — the same recipe as the
            // FoliageGenerationTest.olo sandbox demo scene.
            m_TerrainEntity = scene.CreateEntity("Terrain");
            {
                auto& terrain = m_TerrainEntity.AddComponent<TerrainComponent>();
                terrain.m_ProceduralEnabled = true;
                terrain.m_ProceduralSeed = 7;
                terrain.m_ProceduralResolution = 192;
                terrain.m_ProceduralOctaves = 5;
                terrain.m_ProceduralFrequency = 2.0f;
                terrain.m_HeightShaping.HeightExponent = 1.3f;
                terrain.m_WorldSizeX = 256.0f;
                terrain.m_WorldSizeZ = 256.0f;
                terrain.m_HeightScale = 28.0f;
                terrain.m_TessellationEnabled = false;

                terrain.m_AutoMaterial = true;
                terrain.m_SplatmapGenResolution = 256;
                terrain.m_Material = Ref<TerrainMaterial>::Create();
                for (const auto& layer : TerrainGenerator::MakeDefaultLayers())
                    terrain.m_Material->AddLayer(layer);
                terrain.m_LayerRules = TerrainGenerator::MakeDefaultRules();
                terrain.m_MaterialNeedsRebuild = true;
                terrain.m_AutoSplatNeedsRebuild = true;

                // Foliage emitted from the SAME rules — the feature under test.
                auto& foliage = m_TerrainEntity.AddComponent<FoliageComponent>();
                foliage.m_Enabled = true;
                foliage.m_Layers = TerrainGenerator::MakeFoliageLayersFromRules(terrain.m_LayerRules);
                foliage.m_NeedsRebuild = true;
            }
        }

        // Read the SceneColor render target (where the foliage pass composites,
        // before post/UI). Returns RGBA8.
        void CaptureSceneColor(std::vector<u8>& outPixels)
        {
            EditorCamera camera(60.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.5f, 2000.0f);
            camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
            // Close, low oblique skimming just over the grassland surface so the
            // individual grass.png billboards stand against the ground (not just
            // the green auto-material seen from altitude).
            camera.SetPose(glm::vec3(128.0f, 34.0f, 162.0f), 0.0f, 0.2f);

            // Several ticks: build terrain + auto-splat + foliage instances, then
            // let the frame graph settle so the foliage pass composites.
            RunEditorFrames(camera, 4);

            auto fb = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::SceneColor);
            ASSERT_TRUE(fb) << "No SceneColor framebuffer";
            ReadbackRgba8(fb->GetColorAttachmentHandle(0), kWidth, kHeight, outPixels);
            ASSERT_EQ(outPixels.size(), static_cast<std::size_t>(kWidth) * kHeight * 4u);
        }

        [[nodiscard]] static int CountGrassGreen(const std::vector<u8>& px)
        {
            int n = 0;
            for (std::size_t i = 0; i + 3 < px.size(); i += 4)
                if (IsGrassGreen(px[i + 0], px[i + 1], px[i + 2]))
                    ++n;
            return n;
        }

        Entity m_TerrainEntity;
    };

    TEST_F(FoliageGenerationEvidenceTest, GeneratedFoliageScattersAndRenders)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        struct ScopedMockTime
        {
            explicit ScopedMockTime(f32 t)
            {
                Time::SetMockTime(t);
            }
            ~ScopedMockTime()
            {
                Time::ClearMockTime();
            }
        } scopedMockTime(kCaptureTime);

        std::vector<u8> frame;
        CaptureSceneColor(frame);

        // (1) The generator emitted layers and they placed instances on the real
        // generated terrain — the closed loop, camera-independent CI gate.
        ASSERT_TRUE(m_TerrainEntity && m_TerrainEntity.HasComponent<FoliageComponent>());
        auto& foliage = m_TerrainEntity.GetComponent<FoliageComponent>();
        ASSERT_FALSE(foliage.m_Layers.IsEmpty()) << "MakeFoliageLayersFromRules emitted no layers for the default biome";
        ASSERT_TRUE(foliage.m_Renderer) << "foliage renderer was never created on the editor render path";
        EXPECT_GT(foliage.m_Renderer->GetTotalInstanceCount(), 0u)
            << "generated FoliageLayers scattered zero instances on the generated terrain — "
               "the rule→layer→scatter loop is broken";

        if (GoldenRebaseRequested())
            WritePng("FoliageGen_grassland.png", frame);

        // (2) The vegetated frame shows real grass-green coverage (foliage blades +
        // the grass auto-material both contribute). A flat/untextured terrain or a
        // frame where nothing composited collapses this to ~0.
        const int grassPixels = CountGrassGreen(frame);
        EXPECT_GT(grassPixels, static_cast<int>(kWidth * kHeight) / 200)
            << "only " << grassPixels << " grass-green pixels — the generated world did not come out vegetated";
    }

    // Ground cover grows around the camera and each view draws only the squares it
    // sees. A draw that lost its first row would show another square's plants, so
    // the plants would be missing in some of the four directions.
    class GroundCoverViewTest : public RendererAttachedTest
    {
      protected:
        // Both ways a plant row reaches the vertex stage: GL streams it, Vulkan pulls it.
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override
        {
            Scene& scene = GetScene();
            EnableRendering(kWidth, kHeight);
            Entity light = scene.CreateEntity("Sun");
            auto& sun = light.AddComponent<DirectionalLightComponent>();
            sun.m_Direction = glm::normalize(glm::vec3(-0.3f, -0.9f, -0.2f));
            sun.m_Intensity = 3.0f;
            sun.m_CastShadows = true;

            m_TerrainEntity = scene.CreateEntity("Terrain");
            auto& terrain = m_TerrainEntity.AddComponent<TerrainComponent>();
            terrain.m_ProceduralEnabled = true;
            terrain.m_ProceduralResolution = 64;
            terrain.m_WorldSizeX = 256.0f;
            terrain.m_WorldSizeZ = 256.0f;
            terrain.m_HeightScale = 1.0f;
            terrain.m_TessellationEnabled = false;

            FoliageLayer layer;
            layer.Name = "Cover";
            layer.CoverRadius = 40.0f;
            layer.Density = 1.0f;
            layer.ViewDistance = 60.0f;
            layer.FadeStartDistance = 50.0f;
            layer.AlbedoPath = "assets/textures/grass.png";
            layer.BaseColor = glm::vec3(4.0f, 0.0f, 4.0f); // no green at all
            auto& foliage = m_TerrainEntity.AddComponent<FoliageComponent>();
            foliage.m_Enabled = true;
            foliage.m_Layers.Add(layer);
            foliage.m_NeedsRebuild = true;
        }

        Entity m_TerrainEntity;
    };

    TEST_F(GroundCoverViewTest, EveryDirectionDrawsItsOwnSquaresAndNotTheOnesBehind)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        EditorCamera camera(60.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.1f, 500.0f);
        camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
        const glm::vec3 eye(128.0f, 3.0f, 128.0f);
        camera.SetPose(eye, 0.0f, 0.1f);
        auto& foliage = m_TerrainEntity.GetComponent<FoliageComponent>();
        for (int i = 0; i < 60 && (!foliage.m_Renderer || foliage.m_Renderer->GetTotalInstanceCount() == 0u); ++i)
            RunEditorFrames(camera, 1);
        ASSERT_TRUE(foliage.m_Renderer);
        const u32 plants = foliage.m_Renderer->GetTotalInstanceCount();
        ASSERT_GT(plants, 1000u);

        for (int quarter = 0; quarter < 4; ++quarter)
        {
            camera.SetPose(eye, static_cast<f32>(quarter) * glm::half_pi<f32>(), 0.1f);
            RunEditorFrames(camera, 3);
            const glm::mat4 view = camera.GetViewProjection();
            u32 drawn = 0;
            u32 next = 0;
            for (const auto& draw : foliage.m_Renderer->GetActiveLayerDrawInfo(&view))
            {
                EXPECT_GE(draw.FirstInstance, next) << "two draws share a plant";
                next = draw.FirstInstance + draw.InstanceCount;
                drawn += draw.InstanceCount;
            }
            EXPECT_LE(next, plants);
            EXPECT_GT(drawn, plants / 8u) << "quarter " << quarter;
            EXPECT_LT(drawn, plants * 3u / 4u) << "quarter " << quarter << " also draws the plants behind the camera";

            auto fb = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::SceneColor);
            ASSERT_TRUE(fb);
            std::vector<u8> pixels;
            ReadbackRgba8(fb->GetColorAttachmentHandle(0), kWidth, kHeight, pixels);
            if (GoldenRebaseRequested())
                WritePng(TestRenderBackend::EvidenceName("GroundCoverView") + std::to_string(quarter) + ".png", pixels);
            // The plants are red and the ground is green. Both halves of the picture need some.
            std::array<int, 2> plantPixels{};
            for (sizet i = 0; i + 3 < pixels.size(); i += 4)
                if (pixels[i] > pixels[i + 1] + 8)
                    ++plantPixels[(i / 4u) % kWidth < kWidth / 2u ? 0u : 1u];
            EXPECT_GT(plantPixels[0], 20000) << "quarter " << quarter;
            EXPECT_GT(plantPixels[1], 20000) << "quarter " << quarter;
        }

        u32 whole = 0;
        for (const auto& draw : foliage.m_Renderer->GetActiveLayerDrawInfo())
            whole += draw.InstanceCount;
        EXPECT_EQ(whole, plants) << "without a view the layer is whole";
    }

    // Ground cover is in no GPU cull. Beside a layer that is, its shadows once took that layer's draws.
    TEST_F(GroundCoverViewTest, TheCoverCastsItsOwnShadowsBesideALayerThatIsCulled)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        EditorCamera camera(60.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.1f, 500.0f);
        camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
        camera.SetPose({ 128.0f, 6.0f, 128.0f }, 0.0f, 0.5f);
        auto& foliage = m_TerrainEntity.GetComponent<FoliageComponent>();
        const auto frame = [&](bool casts)
        {
            foliage.m_Layers[0].CastShadows = casts;
            foliage.m_NeedsRebuild = true;
            for (int i = 0; i < 60 && (i < 4 || !foliage.m_Renderer || foliage.m_Renderer->IsRebuilding()); ++i)
                RunEditorFrames(camera, 1);
            RunEditorFrames(camera, 4);
            EXPECT_GT(foliage.m_Renderer->GetTotalInstanceCount(), 1000u);
            std::vector<u8> pixels;
            auto fb = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::SceneColor);
            if (fb)
                ReadbackRgba8(fb->GetColorAttachmentHandle(0), kWidth, kHeight, pixels);
            return pixels;
        };
        const auto shadowed = [&]()
        {
            const auto with = frame(true);
            const auto without = frame(false);
            EXPECT_EQ(with.size(), without.size());
            int darker = 0;
            for (sizet i = 0; i + 3 < std::min(with.size(), without.size()); i += 4)
                darker += with[i + 1] + 6 < without[i + 1] ? 1 : 0;
            return darker;
        };
        const int alone = shadowed();
        ASSERT_GT(alone, 1000) << "the cover casts no shadow that shows, so this proves nothing";
        FoliageLayer sparse = foliage.m_Layers[0];
        sparse.Name = "Culled";
        sparse.CoverRadius = 0.0f;
        sparse.Density = 0.002f;
        foliage.m_Layers.Add(sparse);
        const int beside = shadowed();
        EXPECT_NEAR(static_cast<f32>(beside), static_cast<f32>(alone), 0.25f * static_cast<f32>(alone));
    }

    // Deep snow takes the plants away, and they come back with the ground: when the snow map
    // is switched off, and when another map takes its place.
    TEST_F(GroundCoverViewTest, SnowBuriesThePlantsOnlyWhereAndWhileItIsDrawn)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const auto filled = [](f32 depth)
        {
            auto map = Ref<SnowSurfaceMap>::Create();
            EXPECT_TRUE(map->Configure(4, 4, {}, { 256.0f, 0.0f }, { 0.0f, 256.0f }));
            std::array<SnowSurfaceMap::Cell, 16> cells;
            cells.fill(SnowSurfaceMap::Encode({ .DepthMetres = depth }));
            EXPECT_TRUE(map->SetTarget(cells));
            map->Settle();
            return map;
        };
        const auto deep = filled(3.0f);
        const auto dusting = filled(0.01f);

        EditorCamera camera(60.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.1f, 500.0f);
        camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
        camera.SetPose({ 128.0f, 3.0f, 128.0f }, 0.0f, 0.1f);
        auto& foliage = m_TerrainEntity.GetComponent<FoliageComponent>();
        for (int i = 0; i < 60 && (!foliage.m_Renderer || foliage.m_Renderer->GetTotalInstanceCount() == 0u); ++i)
            RunEditorFrames(camera, 1);
        ASSERT_TRUE(foliage.m_Renderer);
        const u32 plants = foliage.m_Renderer->GetTotalInstanceCount();
        ASSERT_GT(plants, 1000u);

        struct KeepSnowSettings
        {
            SnowSettings Saved = Renderer3D::GetSnowSettings();
            ~KeepSnowSettings()
            {
                Renderer3D::GetSnowSettings() = Saved;
            }
        } keepSnowSettings;
        const auto shown = [&](const Ref<SnowSurfaceMap>& map, bool enabled)
        {
            GetScene().SetSnowSurface(map);
            Renderer3D::GetSnowSettings().Surface.Enabled = enabled;
            RunEditorFrames(camera, 2);
            return foliage.m_Renderer->GetTotalInstanceCount();
        };
        EXPECT_EQ(shown(deep, true), 0u) << "three metres of snow cover every plant";
        EXPECT_EQ(shown(deep, false), plants) << "the ground is drawn without the map, so its plants are too";
        EXPECT_EQ(shown(deep, true), 0u);
        EXPECT_EQ(shown(dusting, true), plants) << "the plants of the old map's snow stayed buried";
    }
} // namespace OloEngine::Tests
