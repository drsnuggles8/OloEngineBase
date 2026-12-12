// OLO_TEST_LAYER: L8
#include "OloEnginePCH.h"
#include "RendererAttachedTest.h"
#include "TestRenderBackend.h"
#include "../../TestOptions.h"
#include "OloEngine/Math/Math.h"

#include "OloEngine/Renderer/Camera/EditorCamera.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/TerrainGround.h"
#include "OloEngine/Terrain/TerrainDataOverlay.h"
#include "OloEngine/Terrain/VirtualTexture/TerrainVirtualTexture.h"

#include <gtest/gtest.h>
#include <stb_image/stb_image_write.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <format>
#include <iostream>
#include <string>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        // The viewport height controls the split distance. A half-size
        // capture would exercise different transitions from the benchmark.
        constexpr u32 kWidth = 1920;
        constexpr u32 kHeight = 1080;

        const char* PathName(RenderingPath path)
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
                    return "Unknown";
            }
        }

        u32 ChangedPixels(const std::vector<u8>& before, const std::vector<u8>& after)
        {
            u32 changed = 0;
            for (sizet i = 0; i < before.size(); i += 4)
                for (u32 c = 0; c < 3; ++c)
                    if (std::abs(static_cast<int>(before[i + c]) - after[i + c]) > 12)
                    {
                        ++changed;
                        break;
                    }
            return changed;
        }
    } // namespace

    class MountainTerrainEvidence : public RendererAttachedTest, public ::testing::WithParamInterface<RenderingPath>
    {
      protected:
        bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override
        {
            EnableRendering(kWidth, kHeight);
            const auto file = std::filesystem::path(OLO_TEST_EDITOR_ROOT) / "KestrelProject/Benchmarks/Mountain.olo";
            ASSERT_TRUE(SceneSerializer(GetSceneRef()).Deserialize(file));
            auto view = GetScene().GetAllEntitiesWith<TerrainComponent>();
            ASSERT_EQ(view.size(), 1u);
            m_Terrain = Entity{ *view.begin(), &GetScene() };
            auto& settings = Renderer3D::GetRendererSettings();
            settings.Path = GetParam();
            settings.ShowGrid = false;
            auto& post = Renderer3D::GetPostProcessSettings();
            post.AutoExposureEnabled = false;
            post.Exposure = 1.0f;
            post.TAAEnabled = false;
            Renderer3D::ApplyRendererSettings();
            m_Camera.SetViewportSize(kWidth, kHeight);
        }

        void Save(const std::string& angle, std::vector<u8>& image)
        {
            u32 w = 0, h = 0;
            ASSERT_TRUE(ReadbackComposite(image, w, h));
            ASSERT_EQ(w, kWidth);
            ASSERT_EQ(h, kHeight);
            ASSERT_EQ(image.size(), kWidth * kHeight * 4u);
            const auto dir = std::filesystem::path("assets/tests/visual");
            std::filesystem::create_directories(dir);
            const auto name = TestRenderBackend::EvidenceName("Mountain") + PathName(GetParam()) + "_" + angle;
            ::stbi_flip_vertically_on_write(0);
            constexpr i32 rowBytes = kWidth * 4;
            ASSERT_NE(::stbi_write_png((dir / (name + ".png")).string().c_str(), kWidth, kHeight, 4,
                                       image.data() + (kHeight - 1) * rowBytes, -rowBytes),
                      0);
        }

        void FarView(const std::string& variant)
        {
            m_Camera.SetPose({ 0, 8566.75f, 739.96f }, 0, glm::radians(84.693f));
            RunEditorFrames(m_Camera, 6);
            std::vector<u8> before, after;
            ASSERT_NO_FATAL_FAILURE(Save("Massif" + variant, before));
            TerrainOverlayLegend legend;
            legend.Title = "Grade";
            legend.Classes.Add({ "West", { 1, 0, 1 }, TerrainOverlayPattern::Solid });
            legend.Classes.Add({ "East", { 0, 1, 1 }, TerrainOverlayPattern::Solid });
            auto field = TerrainOverlayField::Empty(2, 1);
            field.Classes[0] = 0;
            field.Classes[1] = 1;
            const auto overlay = BakeTerrainOverlay(field, legend);
            RunInFrame([&]()
                       { ASSERT_TRUE(ShowTerrainOverlay(GetScene(), m_Terrain, overlay)); });
            RunEditorFrames(m_Camera, 6);
            ASSERT_NO_FATAL_FAILURE(Save("Overlay" + variant, after));
            const u32 pixels = ChangedPixels(before, after);
            std::cout << "[Mountain] " << PathName(GetParam()) << " " << variant << " overlay pixels " << pixels << '\n';
            EXPECT_GT(pixels, 10000u);
            EXPECT_LT(pixels, kWidth * kHeight * 3 / 4);
            if (variant == "Native")
            {
                // At a height of 8 km a 70-degree frustum spans about
                // 20 km across. The middle quarter lies inside the 10 km
                // field. The outermost tenth on either side is horizon.
                u32 inside = 0, outside = 0;
                for (u32 y = kHeight / 3; y < 2 * kHeight / 3; ++y)
                    for (u32 x = 0; x < kWidth; ++x)
                    {
                        const auto i = (y * kWidth + x) * 4;
                        if (std::abs(static_cast<int>(before[i]) - after[i]) <= 20)
                            continue;
                        if (x > 3 * kWidth / 8 && x < 5 * kWidth / 8)
                            ++inside;
                        if (x < kWidth / 10 || x > 9 * kWidth / 10)
                            ++outside;
                    }
                EXPECT_GT(inside, kWidth * kHeight / 30);
                EXPECT_LT(outside, kWidth * kHeight / 500);
            }
            HideTerrainOverlay(GetScene(), m_Terrain);
        }

        Entity m_Terrain;
        EditorCamera m_Camera{ 70.0f, static_cast<f32>(kWidth) / kHeight, 0.5f, 60000.0f };
    };

    TEST_P(MountainTerrainEvidence, GameplaySurfaceSurvivesZoomStreamingAndGrading)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        auto& surface = m_Terrain.GetComponent<TerrainComponent>();
        surface.m_TerrainData = TerrainData::LoadResident(surface.m_HeightmapPath);
        const auto data = surface.m_TerrainData;
        ASSERT_TRUE(data && data->GetRecipe());
        ASSERT_FALSE(data->GetGPUHeightmap());
        const auto gameplay = [this]()
        {
            const TerrainGroundSampler ground(GetScene());
            EXPECT_FALSE(ground.HeightAt(5500, 0));
            EXPECT_FALSE(ground.SlopeDegreesAt(5500, 0));
            return std::pair{ ground.HeightAt(1000, -500), ground.SlopeDegreesAt(1000, -500) };
        };
        const auto headless = gameplay();
        ASSERT_TRUE(headless.first && headless.second);
        EXPECT_GT(*headless.second, 0.0f);
        const auto verifyGameplay = [&]()
        {
            const auto actual = gameplay();
            ASSERT_TRUE(actual.first && actual.second);
            EXPECT_TRUE(Math::BitwiseEqual(*actual.first, *headless.first));
            EXPECT_TRUE(Math::BitwiseEqual(*actual.second, *headless.second));
        };
        m_Camera.SetPose({ 0, 2601, -3464.10f }, glm::radians(180.0f), glm::radians(30.0f));
        RunEditorFrames(m_Camera, 1);
        ASSERT_TRUE(surface.m_Streamer);
        auto streamer = surface.m_Streamer;
        for (u32 i = 0; i < 120 && streamer->GetLoadingTileCount() > 0; ++i)
            RunEditorFrames(m_Camera, 1);
        ASSERT_EQ(streamer->GetLoadedTileCount(), 48u);
        EXPECT_FALSE(streamer->GetTile(0, 0));
        const auto south = streamer->GetTile(0, 1);
        ASSERT_TRUE(south && south->GetMaterial() && south->GetMaterial()->GetSplatmap(0));
        EXPECT_NE(south->GetMaterial()->GetSplatmap(0), surface.m_Material->GetSplatmap(0));
        EXPECT_EQ(south->GetMaterial()->GetSplatmap(0)->GetWidth(), 257u);
        verifyGameplay();
        RunEditorFrames(m_Camera, 24);
        ASSERT_EQ(Renderer3D::GetRendererSettings().Path, GetParam());
        ASSERT_TRUE(surface.m_ChunkManager && surface.m_ChunkManager->GetGPUQuadtree());
        if (TerrainChunkManager::IsGpuDrivenLODEnabled())
            EXPECT_TRUE(surface.m_ChunkManager->GetGPUQuadtree()->HasDispatched());
        else
            EXPECT_FALSE(surface.m_ChunkManager->GetSelectedChunks().IsEmpty());
        ASSERT_TRUE(surface.m_VirtualTexture);
        const auto& stats = surface.m_VirtualTexture->GetStats();
        std::cout << "[Mountain] VT pages " << stats.m_ResidentTiles << ", bytes " << stats.m_CacheBytes << '\n';
        EXPECT_LE(stats.m_ResidentTiles, 16u * 16u);
        EXPECT_GT(stats.m_ResidentTiles, 0u);
        EXPECT_TRUE(surface.m_VirtualTexture->IsReadyForShading());
        std::vector<u8> ridge;
        ASSERT_NO_FATAL_FAILURE(Save("Ridge", ridge));
        ASSERT_NO_FATAL_FAILURE(FarView("Native"));
        verifyGameplay();
        {
            struct Restore
            {
                f32 Scale = Renderer3D::GetRenderScale();
                u32 Samples = Renderer3D::GetRendererSettings().Deferred.MSAASampleCount;
                ~Restore()
                {
                    Renderer3D::SetRenderScale(Scale);
                    Renderer3D::GetRendererSettings().Deferred.MSAASampleCount = Samples;
                    Renderer3D::ApplyRendererSettings();
                }
            } restore;
            Renderer3D::SetRenderScale(0.6f);
            ASSERT_NO_FATAL_FAILURE(FarView("Scale60"));
            Renderer3D::SetRenderScale(restore.Scale);
            if (GetParam() == RenderingPath::Deferred)
            {
                Renderer3D::GetRendererSettings().Deferred.MSAASampleCount = 4;
                Renderer3D::ApplyRendererSettings();
                ASSERT_EQ(Renderer3D::GetRendererSettings().Deferred.MSAASampleCount, 4u);
                ASSERT_NO_FATAL_FAILURE(FarView("Msaa4"));
            }
        }

        const bool zoom = GetParam() == RenderingPath::Forward && Options().MountainZoom;
        const u32 steps = zoom ? 240u : 2u;
        for (u32 i = 0; i <= steps; ++i)
        {
            const f32 t = static_cast<f32>(i) / static_cast<f32>(steps);
            const f32 distance = 50.0f * std::pow(160.0f, t);
            const f32 pitch = glm::radians(60.0f + 24.693f * t);
            m_Camera.SetPose({ 0, 601.0f + distance * std::sin(pitch), distance * std::cos(pitch) }, 0, pitch);
            RunEditorFrames(m_Camera, i == 0 ? 16 : 1);
            verifyGameplay();
            if (zoom || i == 0)
            {
                std::vector<u8> frame;
                ASSERT_NO_FATAL_FAILURE(Save(std::format("Zoom{:03}", i), frame));
            }
        }

        // A corner belongs to three surrounding tiles. Edits must update
        // all three as well as both LOD trees and the live height texture.
        const std::array<f32, 1> peak{ 1.0f };
        RunInFrame([&]()
                   { ASSERT_TRUE(GetScene().EditTerrainHeights(m_Terrain, 0, 0, 1, 1, peak)); });
        RunInFrame([&]()
                   { ASSERT_TRUE(GetScene().EditTerrainHeights(m_Terrain, 8, 0, 1, 1, peak)); });
        RunEditorFrames(m_Camera, 2);
        const auto north = streamer->GetTile(0, -1);
        ASSERT_TRUE(north);
        ASSERT_EQ(north->CentreEdgeMetres().size(), 1025u);
        EXPECT_FLOAT_EQ(north->CentreEdgeMetres()[8], 1500.0f);
        ASSERT_EQ(data.Raw(), surface.m_TerrainData.Raw());
        const auto& pyramid = surface.m_ChunkManager->GetQuadtree().GetNodeHeightPyramid();
        ASSERT_FALSE(pyramid.IsEmpty());
        EXPECT_FLOAT_EQ(pyramid[0].y, 1500.0f);
        for (const auto& [x, z] : { std::pair{ -1, 0 }, std::pair{ 0, -1 }, std::pair{ -1, -1 } })
        {
            const auto tile = streamer->GetTile(x, z);
            ASSERT_TRUE(tile);
            EXPECT_FLOAT_EQ(tile->GetTerrainData()->GetHeightAt(static_cast<f32>(-x), static_cast<f32>(-z)), 1.0f);
        }
        m_Camera.SetPose({ 0, 2601, -3464.10f }, glm::radians(180.0f), glm::radians(30.0f));
        RunEditorFrames(m_Camera, 6);
        ASSERT_NO_FATAL_FAILURE(Save("RidgeGraded", ridge));
        streamer->UnloadAll();
        RunEditorFrames(m_Camera, 6);
        verifyGameplay();
        EXPECT_EQ(streamer->GetLoadedTileCount(), 0u);
        std::vector<u8> bare;
        ASSERT_NO_FATAL_FAILURE(Save("RidgeNoHorizon", bare));
        const auto delta = ChangedPixels(bare, ridge);
        std::cout << "[Mountain] " << PathName(GetParam()) << " horizon pixels " << delta << '\n';
        EXPECT_GT(delta, 5000u);
    }

    INSTANTIATE_TEST_SUITE_P(AllPaths, MountainTerrainEvidence,
                             ::testing::Values(RenderingPath::Forward, RenderingPath::ForwardPlus, RenderingPath::Deferred),
                             [](const ::testing::TestParamInfo<RenderingPath>& info)
                             { return std::string(PathName(info.param)); });
} // namespace OloEngine::Tests
