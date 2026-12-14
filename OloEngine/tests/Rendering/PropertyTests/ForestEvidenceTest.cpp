// OLO_TEST_LAYER: L8
#include "OloEnginePCH.h"
#include "RendererAttachedTest.h"
#include "RenderPropertyTest.h"
#include "TestRenderBackend.h"
#include "MountainEvidence.h"
#include "StrategyCameraSequence.h"
#include "OloEngine/Renderer/Debug/GPUReadbackStats.h"
#include "OloEngine/Terrain/Foliage/FoliageRenderer.h"
#include "OloEngine/Terrain/TerrainStreamer.h"

#include "OloEngine/Renderer/Camera/EditorCamera.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/Shadow/ShadowMap.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/SceneSerializer.h"

#if OLO_WITH_VULKAN
#include "Platform/Vulkan/VulkanFrameArena.h"
#include "Platform/Vulkan/VulkanStorageBuffer.h"
#endif

#include <gtest/gtest.h>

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

        using MountainEvidence::ChangedPixels;
        using MountainEvidence::PathName;
    } // namespace

    class ForestEvidence : public RendererAttachedTest, public ::testing::WithParamInterface<RenderingPath>
    {
      protected:
        bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override
        {
            EnableRendering(kWidth, kHeight);
            const auto file = std::filesystem::path(OLO_TEST_EDITOR_ROOT) / "KestrelProject/Benchmarks/Forest.olo";
            ASSERT_TRUE(SceneSerializer(GetSceneRef()).Deserialize(file));
            auto view = GetScene().GetAllEntitiesWith<TerrainComponent>();
            ASSERT_EQ(view.size(), 1u);
            m_Terrain = Entity{ *view.begin(), &GetScene() };
            auto& settings = Renderer3D::GetRendererSettings();
            settings.Path = GetParam();
            settings.ShowGrid = false;
            settings.Deferred.MSAASampleCount = 1;
            auto& post = Renderer3D::GetPostProcessSettings();
            post.AutoExposureEnabled = false;
            post.Exposure = 1.0f;
            post.TAAEnabled = false;
            Renderer3D::ApplyRendererSettings();
            m_Camera.SetViewportSize(kWidth, kHeight);
        }

        void Save(const std::string& angle, std::vector<u8>& image, bool off = false)
        {
            u32 w = 0, h = 0;
            ASSERT_TRUE(ReadbackComposite(image, w, h));
            ASSERT_EQ(w, kWidth);
            ASSERT_EQ(h, kHeight);
            ASSERT_EQ(image.size(), kWidth * kHeight * 4u);
            const auto name = TestRenderBackend::EvidenceName(off ? "ForestOff" : "Forest") + PathName(GetParam()) + "_" + angle;
            MountainEvidence::WriteFrame(name, image, w, h, Renderer3D::GetRenderScale());
        }

        void Look(const StrategyPose& pose, u32 frames)
        {
            m_Camera.SetPose(pose.Eye, glm::radians(pose.Yaw), glm::radians(pose.Pitch));
            RunEditorFrames(m_Camera, frames);
        }

        void CheckCuts(FoliageRenderer& renderer)
        {
            const u32 grows = renderer.GetCullStreamGrowCount();
            auto& enabled = Renderer3D::GetRendererSettings().GPUReadbackStatsEnabled;
            struct Restore
            {
                bool& Flag;
                bool Was;
                ~Restore()
                {
                    Flag = Was;
                }
            } restore{ enabled, enabled };
            enabled = true;
            Look(kStrategyPoses[4], 8);
            u64 last = GPUReadbackStats::GetLatest().FrameIndex;
            u32 valid = 0, frames = 0, submitted = 0, shadows = 0, overflow = 0;
            const auto stats = [&]()
            {
                const auto& counters = GPUReadbackStats::GetLatest();
                if (counters.Valid && counters.FrameIndex > last)
                {
                    last = counters.FrameIndex;
                    ++valid;
                    EXPECT_EQ(counters.Get(GPUStatCounter::FoliageCullDropped), 0u);
                    EXPECT_FALSE(counters.Overflowed(GPUStatFlag::FoliageCullOutput));
                }
            };
            ReplayStrategyCuts([&](const StrategyPose& pose)
                               {
                SCOPED_TRACE(std::format("{} frame {}", pose.Name, frames));
                Look(pose, 1);
                ++frames;
                // Inspect the actual streams this frame, including the first
                // frame after each cut. The asynchronous stats ring can skip
                // captures when full, so its latest sample alone is insufficient.
                bool dropped = false;
                for (u32 layer = 0; layer < renderer.GetLayerCount(); ++layer)
                    for (u32 slot = 0; slot < FoliageGPUCuller::kViewSlotCount; ++slot)
                    {
                        FoliageGPUCuller::Readback rows;
                        if (!renderer.IsCullViewActive(layer, slot))
                        {
                            EXPECT_NE(slot, 0u) << "main cull absent";
                            continue;
                        }
                        ASSERT_TRUE(renderer.ReadbackCull(layer, static_cast<FoliageGPUCuller::ViewSlot>(slot), rows));
                        const auto capacity = renderer.GetCullStreamCapacity(layer, slot);
                        dropped |= rows.Reserved > capacity.List || rows.Visible != rows.Submitted ||
                                   rows.ListDemand > 0u || rows.MeshDemand > 0u;
                        if (slot == 0)
                            submitted += rows.Submitted;
                        else
                            shadows += rows.Submitted;
                    }
                overflow += dropped;
                stats(); });
            for (u32 i = 0; i <= GPUReadbackStats::kRingSlots; ++i)
            {
                RunEditorFrames(m_Camera, 1);
                stats();
            }
            std::cout << "[Forest cuts] " << PathName(GetParam()) << " frames=" << frames << " overflow=" << overflow
                      << " stats=" << valid << " main=" << submitted << " shadows=" << shadows << '\n';
            EXPECT_GT(submitted, 0u);
            EXPECT_GT(shadows, 0u);
            EXPECT_GT(valid, 0u);
            EXPECT_EQ(overflow, 0u);
            EXPECT_EQ(renderer.GetCullStreamGrowCount(), grows);
        }

        Entity m_Terrain;
        EditorCamera m_Camera{ 70.0f, static_cast<f32>(kWidth) / kHeight, 0.5f, 60000.0f };
    };

    TEST_P(ForestEvidence, CoverSurvivesCutsAndFollowsConstruction)
    {
        OLO_ENSURE_GPU_OR_SKIP();
#if OLO_WITH_VULKAN
        const u64 snapshots = VulkanStorageBuffer::GetSnapshotRefusedCount();
        const u64 transfers = VulkanStorageBuffer::GetTransferRefusedCount();
        const u64 overflows = TestRenderBackend::IsVulkanProcess() ? VulkanFrameArena::Get().GetOverflowCount() : 0;
#endif
        auto& shadow = Renderer3D::GetShadowMap();
        struct RestoreShadow
        {
            ShadowSettings Previous;
            ~RestoreShadow()
            {
                Renderer3D::GetShadowMap().SetSettings(Previous);
            }
        } shadowRestore{ shadow.GetSettings() };
        auto settings = shadow.GetSettings();
        settings.VSM.Enabled = false;
        shadow.SetSettings(settings);
        ASSERT_FALSE(shadow.IsVirtualShadowMapActive());
        ASSERT_TRUE(m_Terrain.HasComponent<FoliageComponent>());
        auto& foliage = m_Terrain.GetComponent<FoliageComponent>();
        foliage.m_Enabled = false;
        std::array<std::vector<u8>, kStrategyPoses.size()> controls;
        for (sizet i = 0; i < kStrategyPoses.size(); ++i)
        {
            Look(kStrategyPoses[i], i == 0 ? 24 : 6);
            ASSERT_NO_FATAL_FAILURE(Save(kStrategyPoses[i].Name, controls[i], true));
        }
        foliage.m_Enabled = true;
        Look(kStrategyPoses[0], 24);
        ASSERT_EQ(Renderer3D::GetRendererSettings().Path, GetParam());
        ASSERT_TRUE(foliage.m_Renderer);
        auto& renderer = *foliage.m_Renderer;
        const auto initial = renderer.GetTotalInstanceCount();
        std::cout << "[Forest] " << PathName(GetParam()) << " roots=" << initial << '\n';
        ASSERT_GT(initial, 200000u);
        u32 meshes = 0, impostors = 0;
        for (const auto& draw : renderer.GetActiveLayerDrawInfo())
        {
            meshes += draw.IsAuthoredMesh;
            impostors += draw.UseImpostor;
        }
        EXPECT_GE(meshes, 3u);
        EXPECT_GE(impostors, 3u);
        const auto& terrain = m_Terrain.GetComponent<TerrainComponent>();
        ASSERT_TRUE(terrain.m_TerrainData && terrain.m_Streamer);
        EXPECT_TRUE(renderer.GetCanopy().Find(terrain.m_TerrainData.get()));
        TArray<Ref<TerrainTile>> tiles;
        terrain.m_Streamer->GetReadyTiles(tiles);
        ASSERT_EQ(tiles.Num(), 48);
        for (const auto& tile : tiles)
            EXPECT_TRUE(renderer.GetCanopy().Find(tile->GetTerrainData().get()));
        for (sizet i = 0; i < kStrategyPoses.size(); ++i)
        {
            const auto& pose = kStrategyPoses[i];
            Look(pose, 6);
            std::vector<u8> frame;
            ASSERT_NO_FATAL_FAILURE(Save(pose.Name, frame));
            const auto changed = ChangedPixels(frame, controls[i]);
            std::cout << "[Forest] " << pose.Name << " changed=" << changed << '\n';
            EXPECT_GT(changed, 1000u) << pose.Name;
            if (i == 4)
            {
                u32 horizon = 0;
                for (u32 y = kHeight / 3; y < 2 * kHeight / 3; ++y)
                    for (u32 x = 0; x < kWidth; ++x)
                    {
                        if (x >= kWidth / 10 && x < 9 * kWidth / 10)
                            continue;
                        const u32 index = 4 * (y * kWidth + x) + 1;
                        horizon += std::abs(static_cast<int>(frame[index]) - controls[i][index]) > 8;
                    }
                std::cout << "[Forest] horizon=" << horizon << '\n';
                EXPECT_GT(horizon, 1000u);
            }
        }
        ASSERT_NO_FATAL_FAILURE(CheckCuts(renderer));
        auto& surface = m_Terrain.GetComponent<TerrainComponent>();
        const std::array cuts{ ForestCorridor{ { 5050, 4300 }, { 5050, 5700 }, 30 } };
        // Look almost vertically down the strip. Its axis stays on the
        // centre column across the height range. No tree can be close enough
        // to draw a card, so this measures just the coverage layer.
        const StrategyPose overhead{ "Corridor", { 50, 1650, 0 }, 0, 89.9f };
        Look(overhead, 24);
        std::vector<u8> before;
        ASSERT_NO_FATAL_FAILURE(Save("ValleyBefore", before));
        const auto neighbour = renderer.GetCanopy().Find(tiles[0]->GetTerrainData().get());
        const auto published = renderer.GetPublishedRebuildSerial();
        const auto oldCanopy = renderer.GetCanopy().Find(surface.m_TerrainData.get());
        auto superseded = cuts;
        superseded[0].Width = 24;
        ASSERT_TRUE(surface.m_TerrainData->SetForestClearings(superseded));
        renderer.RefuseNextCanopyUploadForTesting();
        Look(overhead, 1);
        EXPECT_EQ(renderer.GetPublishedRebuildSerial(), published);
        EXPECT_EQ(renderer.GetTotalInstanceCount(), initial);
        EXPECT_EQ(renderer.GetCanopy().Find(surface.m_TerrainData.get()), oldCanopy);
        ASSERT_TRUE(foliage.m_NeedsRebuild);
        // A scale edit alone must reach the uploader during backoff. An
        // unchanged retry leaves the injected refusal armed. The edit
        // consumes it, otherwise the real replacement below cannot succeed.
        const auto request = [&](f32 scale)
        {
            return renderer.RequestRebuild(foliage.m_Layers, *surface.m_TerrainData, surface.m_Material.get(),
                                           surface.m_WorldSizeX, surface.m_WorldSizeZ, scale, surface.m_Streamer.get());
        };
        renderer.RefuseNextCanopyUploadForTesting();
        RunInFrame([&]()
                   {
                       EXPECT_FALSE(request(surface.m_HeightScale));
                       EXPECT_FALSE(request(surface.m_HeightScale + 1.0f)); });
        EXPECT_EQ(renderer.GetPublishedRebuildSerial(), published);
        // Reject the second species after the first has uploaded. No draw
        // from the partially staged generation may escape either.
        // This newer projection bypasses the failed one's cooldown.
        ASSERT_TRUE(surface.m_TerrainData->SetForestClearings(cuts));
        const auto oldDraws = renderer.GetActiveLayerDrawInfo();
        renderer.RefuseForestLayerForTesting(1);
        Look(overhead, 1);
        EXPECT_EQ(renderer.GetPublishedRebuildSerial(), published);
        EXPECT_EQ(renderer.GetTotalInstanceCount(), initial);
        EXPECT_EQ(renderer.GetCanopy().Find(surface.m_TerrainData.get()), oldCanopy);
        const auto retained = renderer.GetActiveLayerDrawInfo();
        ASSERT_EQ(retained.Num(), oldDraws.Num());
        for (i32 i = 0, count = retained.Num(); i < count; ++i)
            EXPECT_EQ(retained[i].VertexArrayID, oldDraws[i].VertexArrayID);
        ASSERT_TRUE(foliage.m_NeedsRebuild);
        Look(overhead, 1);
        EXPECT_GT(renderer.GetPublishedRebuildSerial(), published);
        EXPECT_GT(renderer.GetRebuildTimings().PlacementMs, 0.0);
        EXPECT_GE(renderer.GetRebuildTimings().TotalMs, renderer.GetRebuildTimings().PlacementMs);
        EXPECT_GE(renderer.GetRebuildLatencyMs(), renderer.GetRebuildTimings().PlacementMs);
        EXPECT_NE(renderer.GetCanopy().Find(surface.m_TerrainData.get()), oldCanopy);
        EXPECT_LT(renderer.GetTotalInstanceCount(), initial);
        for (const auto& tree : renderer.GetInstanceRegistry().GetRecords())
            ASSERT_FALSE(cuts[0].Contains({ tree.m_Position.x, tree.m_Position.z }));
        EXPECT_EQ(renderer.GetCanopy().Find(tiles[0]->GetTerrainData().get()), neighbour);
        Look(overhead, 23);
        std::vector<u8> cleared;
        ASSERT_NO_FATAL_FAILURE(Save("ValleyCleared", cleared));
        const auto clearedPixels = ChangedPixels(before, cleared);
        const auto strip = [&](u32 middle)
        {
            u32 changed = 0;
            for (u32 y = kHeight / 4; y < 3 * kHeight / 4; ++y)
                for (u32 x = middle - 5; x < middle + 5; ++x)
                {
                    const u32 green = 4 * (y * kWidth + x) + 1;
                    changed += std::abs(static_cast<int>(before[green]) - cleared[green]) > 8;
                }
            return changed;
        };
        const auto centre = strip(kWidth / 2);
        const auto outside = strip(kWidth / 2 + 64);
        EXPECT_GT(centre, outside + 100u);
        std::cout << "[Forest strip] centre=" << centre << " outside=" << outside << '\n';
        std::cout << "[Forest] removed=" << initial - renderer.GetTotalInstanceCount()
                  << " cleared pixels=" << clearedPixels << '\n';
        EXPECT_GT(clearedPixels, 100u);
        Look(kStrategyPoses[1], 6);
        ASSERT_NO_FATAL_FAILURE(Save("SlopeCleared", cleared));
        Look(kStrategyPoses[5], 6);
        ASSERT_NO_FATAL_FAILURE(Save("CloseCleared", cleared));
        ASSERT_TRUE(surface.m_TerrainData->SetForestClearings({}));
        Look(kStrategyPoses[1], 1);
        EXPECT_EQ(renderer.GetTotalInstanceCount(), initial);

        struct Restore
        {
            f32 Scale = Renderer3D::GetRenderScale();
            UpscaleMode Upscale = Renderer3D::GetPostProcessSettings().Upscale;
            u32 Samples = Renderer3D::GetRendererSettings().Deferred.MSAASampleCount;
            ~Restore()
            {
                Renderer3D::GetPostProcessSettings().Upscale = Upscale;
                Renderer3D::SetRenderScale(Scale);
                Renderer3D::GetRendererSettings().Deferred.MSAASampleCount = Samples;
                Renderer3D::ApplyRendererSettings();
            }
        } restore;
        Renderer3D::SetRenderScale(0.6f);
        Look(kStrategyPoses[1], 6);
        ASSERT_NO_FATAL_FAILURE(Save("SlopeScale60", cleared));
        Renderer3D::SetRenderScale(restore.Scale);
        Renderer3D::GetPostProcessSettings().Upscale = UpscaleMode::Quality;
        Look(kStrategyPoses[1], 8);
        const auto target = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::SceneColor);
        ASSERT_TRUE(target);
        EXPECT_GT(target->GetActiveViewportWidth(), 0u);
        EXPECT_LT(target->GetActiveViewportWidth(), kWidth);
        ASSERT_NO_FATAL_FAILURE(Save("SlopeQuality", cleared));
        Renderer3D::GetPostProcessSettings().Upscale = UpscaleMode::Off;
        if (GetParam() == RenderingPath::Deferred)
        {
            Renderer3D::GetRendererSettings().Deferred.MSAASampleCount = 4;
            Renderer3D::ApplyRendererSettings();
            ASSERT_EQ(Renderer3D::GetRendererSettings().Deferred.MSAASampleCount, 4u);
            Look(kStrategyPoses[1], 6);
            ASSERT_NO_FATAL_FAILURE(Save("SlopeMsaa4", cleared));
        }
        foliage.m_Layers.Reset();
        Look(kStrategyPoses[4], 2);
        EXPECT_FALSE(renderer.GetCanopy().Find(surface.m_TerrainData.get()));
        EXPECT_FALSE(renderer.GetCanopy().Find(tiles[0]->GetTerrainData().get()));
#if OLO_WITH_VULKAN
        if (TestRenderBackend::IsVulkanProcess())
        {
            EXPECT_EQ(VulkanStorageBuffer::GetSnapshotRefusedCount(), snapshots);
            EXPECT_EQ(VulkanStorageBuffer::GetTransferRefusedCount(), transfers);
            EXPECT_EQ(VulkanFrameArena::Get().GetOverflowCount(), overflows);
        }
#endif
    }

    INSTANTIATE_TEST_SUITE_P(AllPaths, ForestEvidence,
                             ::testing::Values(RenderingPath::Forward, RenderingPath::ForwardPlus, RenderingPath::Deferred),
                             [](const ::testing::TestParamInfo<RenderingPath>& info)
                             { return std::string(PathName(info.param)); });
} // namespace OloEngine::Tests
